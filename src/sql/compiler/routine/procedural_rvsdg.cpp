// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/compiler/procedural_rvsdg.hpp"
#include "quesail/sql/compiler/dialect_routine_traits.hpp"
#include "quesail/sql/compiler/dialect_semantic_traits.hpp"
#include "quesail/sql/compiler/dialect_spec.hpp"
#include <algorithm>
#include <cctype>
#include <initializer_list>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace quesail::sql::compiler {
namespace {

enum class Role { Unknown, Oracle, Dameng, Postgres, SqlServer, MySql };

Role classifyRole(DialectProfile p) noexcept {
  const auto rt = dialectRoutineTraits(p);
  const auto st = dialectSemanticTraits(p);
  if (rt.isOracleEngine) return rt.supportsOracleExistenceGuard ? Role::Oracle : Role::Dameng;
  if (rt.isPostgresEngine || st.isPostgresFamily) return Role::Postgres;
  if (rt.isSqlServerEngine || st.isSqlServerFamily) return Role::SqlServer;
  if (rt.isMySqlFamilyEngine || st.isMySqlFamily) return Role::MySql;
  return Role::Unknown;
}

inline char upCh(char c) noexcept { return static_cast<char>(std::toupper(static_cast<unsigned char>(c))); }
inline char loCh(char c) noexcept { return static_cast<char>(std::tolower(static_cast<unsigned char>(c))); }
std::string toUpper(std::string_view sv) { std::string o(sv); for (char &c : o) c = upCh(c); return o; }
std::string toLower(std::string_view sv) { std::string o(sv); for (char &c : o) c = loCh(c); return o; }
std::string trim(std::string_view sv) {
  std::size_t b = 0, e = sv.size();
  while (b < e && std::isspace(static_cast<unsigned char>(sv[b]))) ++b;
  while (e > b && std::isspace(static_cast<unsigned char>(sv[e - 1]))) --e;
  return std::string(sv.substr(b, e - b));
}
inline bool isIdCh(char c) noexcept { return std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '$' || c == '#' || c == '@'; }
bool kwAt(std::string_view s, std::size_t pos, std::string_view kw) noexcept {
  if (pos + kw.size() > s.size() || (pos > 0 && isIdCh(s[pos - 1])) || (pos + kw.size() < s.size() && isIdCh(s[pos + kw.size()]))) return false;
  for (std::size_t i = 0; i < kw.size(); ++i) if (upCh(s[pos + i]) != upCh(kw[i])) return false;
  return true;
}
bool afterEnd(std::string_view s, std::size_t p) noexcept {
  while (p > 0 && std::isspace(static_cast<unsigned char>(s[p - 1]))) --p;
  return p >= 3 && kwAt(s, p - 3, "END");
}

std::size_t skipProt(std::string_view s, std::size_t p) noexcept {
  if (p >= s.size()) return p;
  const char c = s[p];
  if (c == '-' && p + 1 < s.size() && s[p + 1] == '-') { std::size_t i = p + 2; while (i < s.size() && s[i] != '\n') ++i; return i; }
  if (c == '/' && p + 1 < s.size() && s[p + 1] == '*') {
    std::size_t i = p + 2; while (i + 1 < s.size() && !(s[i] == '*' && s[i + 1] == '/')) ++i;
    return (i + 1 < s.size()) ? i + 2 : s.size();
  }
  if (c == '\'' || c == '"' || c == '`') {
    for (std::size_t i = p + 1; i < s.size(); ++i) {
      if (s[i] == c && i + 1 < s.size() && s[i + 1] == c) { ++i; continue; }
      if (s[i] == c) return i + 1;
    }
    return s.size();
  }
  if (c == '[') { std::size_t i = p + 1; while (i < s.size() && s[i] != ']') ++i; return i < s.size() ? i + 1 : s.size(); }
  return p;
}

std::size_t skipWs(std::string_view s, std::size_t p) noexcept {
  while (p < s.size()) {
    if (std::isspace(static_cast<unsigned char>(s[p]))) { ++p; continue; }
    if ((s[p] == '-' && p + 1 < s.size() && s[p + 1] == '-') || (s[p] == '/' && p + 1 < s.size() && s[p + 1] == '*')) {
      const std::size_t n = skipProt(s, p); if (n > p) { p = n; continue; }
    }
    break;
  }
  return p;
}

std::string stripClientTerm(std::string s) {
  auto rt = [](std::string &x) { while (!x.empty() && std::isspace(static_cast<unsigned char>(x.back()))) x.pop_back(); };
  auto chop = [&](std::size_t len) {
    std::size_t b = s.size() - len;
    while (b > 0 && (s[b - 1] == ' ' || s[b - 1] == '\t')) --b;
    if (b == 0 || s[b - 1] == '\n' || s[b - 1] == '\r') s.resize(b);
  };
  rt(s); if (!s.empty() && s.back() == '/') chop(1);
  rt(s); if (s.size() >= 2 && upCh(s[s.size() - 2]) == 'G' && upCh(s[s.size() - 1]) == 'O') chop(2);
  return trim(s);
}

std::string readIdent(std::string_view s, std::size_t &p) {
  p = skipWs(s, p); const std::size_t st = p;
  while (p < s.size()) {
    if (s[p] == '"' || s[p] == '`' || s[p] == '[') {
      const char cl = (s[p] == '[') ? ']' : s[p];
      ++p; while (p < s.size() && s[p] != cl) ++p; if (p < s.size()) ++p;
    } else if (isIdCh(s[p])) { while (p < s.size() && isIdCh(s[p])) ++p; } else break;
    const std::size_t af = skipWs(s, p);
    if (af < s.size() && s[af] == '.') p = skipWs(s, af + 1); else break;
  }
  return trim(s.substr(st, p - st));
}

std::size_t findSemi(std::string_view s, std::size_t p) noexcept {
  for (int pd = 0; p < s.size(); ++p) {
    const std::size_t n = skipProt(s, p); if (n > p) { p = n - 1; continue; }
    if (s[p] == '(') ++pd; else if (s[p] == ')' && pd > 0) --pd; else if (s[p] == ';' && pd == 0) return p;
  }
  return s.size();
}

std::size_t findTopKw(std::string_view s, std::size_t p, std::string_view kw) noexcept {
  for (int pd = 0; p < s.size(); ++p) {
    const std::size_t n = skipProt(s, p); if (n > p) { p = n - 1; continue; }
    if (s[p] == '(') ++pd; else if (s[p] == ')' && pd > 0) --pd; else if (pd == 0 && kwAt(s, p, kw)) return p;
  }
  return std::string_view::npos;
}

std::string stripLead(std::string_view s) { return trim(s.substr(skipWs(s, 0))); }
std::string stripSemi(std::string s) { s = trim(s); if (!s.empty() && s.back() == ';') { s.pop_back(); s = trim(s); } return s; }

bool getGotoTgt(std::string_view stmt, std::string &out) {
  const std::size_t p = skipWs(stmt, 0);
  if (!kwAt(stmt, p, "GOTO")) return false;
  std::size_t q = skipWs(stmt, p + 4);
  const std::string n = readIdent(stmt, q);
  if (n.empty()) return false;
  out = toLower(n);
  return true;
}

bool anyPrefix(const std::string &u, std::initializer_list<const char *> kws) noexcept {
  for (const char *k : kws) if (kwAt(u, 0, k)) return true;
  return false;
}
bool stmtIsTxCtrl(std::string_view s) {
  const std::string u = toUpper(stripLead(s));
  return anyPrefix(u, {"COMMIT", "ROLLBACK", "SAVEPOINT", "START TRANSACTION", "BEGIN TRAN", "BEGIN TRANSACTION"});
}
bool stmtTouchesTx(std::string_view s) {
  const std::string u = toUpper(stripLead(s));
  return stmtIsTxCtrl(u) || kwAt(u, 0, "SET TRANSACTION") ||
         (kwAt(u, 0, "SET") && u.find("AUTOCOMMIT") != std::string::npos) ||
         (kwAt(u, 0, "PRAGMA") && u.find("AUTONOMOUS_TRANSACTION") != std::string::npos);
}
bool stmtIsDdlOrAutoCommit(std::string_view s) {
  const std::string u = toUpper(stripLead(s));
  return anyPrefix(u, {"CREATE", "ALTER", "DROP", "TRUNCATE", "RENAME", "GRANT", "REVOKE"}) ||
         (kwAt(u, 0, "SET") && u.find("AUTOCOMMIT") != std::string::npos);
}
bool stmtTouchesSess(std::string_view s) {
  const std::string u = toUpper(stripLead(s));
  if (kwAt(u, 0, "ALTER") && u.find("SESSION") != std::string::npos) return true;
  if (kwAt(u, 0, "SET")) {
    for (const char *k : {"AUTOCOMMIT", "NOCOUNT", "SEARCH_PATH", "SCHEMA", "ROLE",
                          "TIME ZONE", "TRANSACTION", "LOCAL ", "SQL_MODE", "NAMES ", "ISOLATION"})
      if (u.find(k) != std::string::npos) return true;
  }
  return u.find("DBMS_SESSION") != std::string::npos || u.find("SET_CONFIG") != std::string::npos;
}
bool stmtIsRaise(std::string_view s) {
  return anyPrefix(toUpper(stripLead(s)), {"RAISE", "RAISE_APPLICATION_ERROR", "THROW", "RAISERROR", "SIGNAL", "RESIGNAL"});
}
bool stmtIsRet(std::string_view s) { return kwAt(stripLead(s), 0, "RETURN"); }
bool isStateMark(std::string_view t) noexcept {
  return trim(t).compare(0, 21, "__RVSDG_GOTO_STATE__:") == 0;
}

bool parseMysqlHandler(std::string_view stmt, std::string &condOut, std::string &bodyOut) {
  const std::string c = stripLead(stmt);
  const std::string u = toUpper(c);
  if (!kwAt(u, 0, "DECLARE") || u.find("HANDLER") == std::string::npos) return false;
  const std::size_t hp = findTopKw(c, 0, "HANDLER");
  const std::size_t fp = (hp == std::string_view::npos) ? std::string_view::npos : findTopKw(c, hp + 7, "FOR");
  if (fp == std::string_view::npos) return false;
  const std::size_t p = skipWs(c, fp + 3);
  const std::size_t bp = findTopKw(c, p, "BEGIN");
  if (bp != std::string_view::npos) {
    condOut = trim(c.substr(p, bp - p)); bodyOut = stripSemi(c.substr(bp)); return !condOut.empty();
  }
  std::size_t best = std::string_view::npos;
  for (const char *kw : {"SET", "SELECT", "INSERT", "UPDATE", "DELETE", "CALL", "SIGNAL",
                         "RESIGNAL", "ROLLBACK", "COMMIT", "LEAVE", "ITERATE", "CLOSE", "OPEN", "GET", "IF", "RETURN"}) {
    const std::size_t hit = findTopKw(c, p, kw);
    if (hit != std::string_view::npos && hit > p && hit < best) best = hit;
  }
  if (best == std::string_view::npos) return false;
  condOut = trim(c.substr(p, best - p)); bodyOut = stripSemi(c.substr(best)); return !condOut.empty();
}

std::string cursorDeclName(std::string_view d) {
  const std::string c = stripLead(d);
  if (kwAt(c, 0, "CURSOR")) { std::size_t p = skipWs(c, 6); return toLower(readIdent(c, p)); }
  if (kwAt(c, 0, "DECLARE")) {
    std::size_t p = skipWs(c, 7);
    const std::string n = readIdent(c, p);
    p = skipWs(c, p);
    if (kwAt(c, p, "CURSOR") || kwAt(c, p, "INSENSITIVE") || kwAt(c, p, "SCROLL")) return toLower(n);
  }
  return {};
}

std::string cursorOpName(std::string_view s, std::string_view kw) {
  const std::size_t p = skipWs(s, 0);
  if (!kwAt(s, p, kw)) return {};
  std::size_t q = skipWs(s, p + kw.size());
  if (kw == "FETCH") {
    for (const char *d : {"NEXT", "PRIOR", "FIRST", "LAST", "ABSOLUTE", "RELATIVE"})
      if (kwAt(s, q, d)) { q = skipWs(s, q + std::string_view(d).size()); break; }
    if (kwAt(s, q, "FROM")) q = skipWs(s, q + 4);
  }
  return toLower(readIdent(s, q));
}

class RvsdgBuilder {
public:
  RvsdgBuilder(DialectProfile profile, std::string_view src)
      : source_(profile), role_(classifyRole(profile)), fullText_(src) {
    graph_.sourceProfile = profile;
    lineStarts_.push_back(0);
    for (std::size_t i = 0; i < src.size(); ++i)
      if (src[i] == '\n') lineStarts_.push_back(i + 1);
  }

  RvsdgRoutineGraph build() {
    const std::string cleaned = stripClientTerm(std::string(fullText_));
    if (cleaned.empty()) return graph_;
    std::string declSec, bodySec;
    std::size_t bodyOff = 0;
    splitHeaderDeclBody(cleaned, declSec, bodySec, bodyOff);
    for (std::size_t p = 0; p < declSec.size();) {
      p = skipWs(declSec, p);
      if (p >= declSec.size()) break;
      const std::size_t semi = findSemi(declSec, p);
      const std::string item = trim(declSec.substr(p, semi - p));
      if (!item.empty()) {
        const std::string cur = cursorDeclName(item);
        if (!cur.empty()) declaredCursors_.insert(cur);
        graph_.declarations.push_back(item + ";");
      }
      p = semi < declSec.size() ? semi + 1 : declSec.size();
    }
    if (!bodySec.empty()) {
      std::vector<std::uint32_t> top;
      std::vector<RvsdgExceptionBranch> handlers;
      parseBlock(bodySec, bodyOff, top, &handlers, true);
      if (!handlers.empty()) {
        const std::uint32_t tc = alloc(RvsdgNodeKind::TryCatch, 1);
        nodes_[tc].children = std::move(top);
        nodes_[tc].exceptionBranches = std::move(handlers);
        graph_.rootChildren.push_back(tc);
      } else {
        graph_.rootChildren = std::move(top);
      }
    }
    structurizeList(graph_.rootChildren, 1);
    std::unordered_set<std::uint32_t> visited;
    auto visitStruct = [&](auto &&self, std::uint32_t id) -> void {
      if (id >= nodes_.size() || !visited.insert(id).second || nodes_[id].kind == RvsdgNodeKind::GotoStateMachine) return;
      const int ln = nodes_[id].line;
      std::vector<std::uint32_t> ch = nodes_[id].children, ec = nodes_[id].elseChildren;
      if (!ch.empty()) { structurizeList(ch, ln); nodes_[id].children = std::move(ch); }
      if (!ec.empty()) { structurizeList(ec, ln); nodes_[id].elseChildren = std::move(ec); }
      for (std::size_t b = 0; b < nodes_[id].exceptionBranches.size(); ++b) {
        std::vector<std::uint32_t> bc = nodes_[id].exceptionBranches[b].bodyNodes;
        if (!bc.empty()) { structurizeList(bc, ln); nodes_[id].exceptionBranches[b].bodyNodes = std::move(bc); }
      }
      ch = nodes_[id].children; ec = nodes_[id].elseChildren;
      for (std::uint32_t c : ch) self(self, c);
      for (std::uint32_t c : ec) self(self, c);
      for (std::size_t b = 0; b < nodes_[id].exceptionBranches.size(); ++b) {
        std::vector<std::uint32_t> b2 = nodes_[id].exceptionBranches[b].bodyNodes;
        for (std::uint32_t c : b2) self(self, c);
      }
    };
    const std::vector<std::uint32_t> roots = graph_.rootChildren;
    for (std::uint32_t r : roots) visitStruct(visitStruct, r);
    promoteCursorLoops();
    graph_.nodes = std::move(nodes_);
    buildStateEdges();
    runStateAudits();
    return graph_;
  }

private:
  DialectProfile source_{};
  Role role_ = Role::Unknown;
  std::string_view fullText_;
  std::vector<std::size_t> lineStarts_;
  std::vector<RvsdgNode> nodes_;
  std::unordered_set<std::string> declaredCursors_;
  RvsdgRoutineGraph graph_;

  int lineOf(std::size_t off) const noexcept {
    const auto it = std::upper_bound(lineStarts_.begin(), lineStarts_.end(), off);
    return static_cast<int>(it == lineStarts_.begin() ? 1 : std::distance(lineStarts_.begin(), it));
  }
  std::uint32_t alloc(RvsdgNodeKind k, int line) {
    const std::uint32_t id = static_cast<std::uint32_t>(nodes_.size());
    RvsdgNode n; n.id = id; n.kind = k; n.line = line > 0 ? line : 1;
    nodes_.push_back(std::move(n));
    return id;
  }
  std::uint32_t makeSimple(const std::string &raw, int line) {
    const std::uint32_t id = alloc(RvsdgNodeKind::Simple, line);
    RvsdgNode &n = nodes_[id];
    n.text = stripSemi(raw);
    n.touchesTx = stmtTouchesTx(n.text);
    n.touchesSession = stmtTouchesSess(n.text);
    const std::string op = cursorOpName(n.text, "OPEN");
    if (!op.empty()) n.cursorsOpened.push_back(op);
    std::string cl = cursorOpName(n.text, "CLOSE");
    if (cl.empty()) cl = cursorOpName(n.text, "DEALLOCATE");
    if (!cl.empty()) n.cursorsClosed.push_back(cl);
    return id;
  }

  std::size_t findMatchEnd(std::string_view s, std::size_t beg) const noexcept {
    for (int d = 0; beg < s.size();) {
      const std::size_t n = skipProt(s, beg); if (n > beg) { beg = n; continue; }
      if (kwAt(s, beg, "BEGIN")) { ++d; beg += 5; continue; }
      if (kwAt(s, beg, "CASE")) { ++d; beg += 4; continue; }
      if (role_ != Role::SqlServer && kwAt(s, beg, "IF") && !afterEnd(s, beg)) { ++d; beg += 2; continue; }
      if (role_ != Role::SqlServer && kwAt(s, beg, "LOOP") && !afterEnd(s, beg)) { ++d; beg += 4; continue; }
      if (role_ == Role::MySql && kwAt(s, beg, "WHILE") && !afterEnd(s, beg)) { ++d; beg += 5; continue; }
      if (role_ == Role::MySql && kwAt(s, beg, "REPEAT") && !afterEnd(s, beg)) { ++d; beg += 6; continue; }
      if (kwAt(s, beg, "END")) {
        const std::size_t af = skipWs(s, beg + 3);
        if ((role_ != Role::SqlServer && (kwAt(s, af, "IF") || kwAt(s, af, "LOOP"))) ||
            kwAt(s, af, "CASE") ||
            (role_ == Role::MySql && (kwAt(s, af, "WHILE") || kwAt(s, af, "REPEAT")))) {
          if (d > 0) --d; beg = af + 2; continue;
        }
        if (role_ == Role::SqlServer && (kwAt(s, af, "TRY") || kwAt(s, af, "CATCH"))) {
          if (d > 0) --d; beg = af + (kwAt(s, af, "TRY") ? 3 : 5); continue;
        }
        if (--d == 0) return beg;
        beg += 3; continue;
      }
      ++beg;
    }
    return std::string_view::npos;
  }

  std::size_t findMatchEndKw(std::string_view s, std::size_t p,
                             std::string_view openKw, std::string_view endKw) const noexcept {
    for (int d = 0; p < s.size();) {
      const std::size_t n = skipProt(s, p); if (n > p) { p = n; continue; }
      if (kwAt(s, p, "END") && kwAt(s, skipWs(s, p + 3), endKw)) {
        if (--d == 0) return p;
        p = skipWs(s, p + 3) + endKw.size(); continue;
      }
      if (kwAt(s, p, openKw) && !afterEnd(s, p)) { ++d; p += openKw.size(); continue; }
      ++p;
    }
    return std::string_view::npos;
  }

  void sliceBegin(std::string_view s, std::size_t bp, std::size_t base,
                  std::string &body, std::size_t &off) const {
    const std::size_t ep = findMatchEnd(s, bp);
    off = base + bp + 5;
    body = (ep == std::string_view::npos) ? trim(s.substr(bp + 5)) : trim(s.substr(bp + 5, ep - (bp + 5)));
  }

  void splitHeaderDeclBody(const std::string &s, std::string &declOut,
                           std::string &bodyOut, std::size_t &bodyOff) {
    const std::size_t p = skipWs(s, 0);
    if (kwAt(s, p, "DECLARE")) {
      const std::size_t bp = findTopKw(s, p + 7, "BEGIN");
      if (bp != std::string_view::npos) {
        declOut = trim(s.substr(p + 7, bp - (p + 7))); sliceBegin(s, bp, 0, bodyOut, bodyOff);
        graph_.routineName = "anonymous_block"; graph_.headerSql = "PROCEDURE anonymous_block()"; return;
      }
    }
    if (kwAt(s, p, "BEGIN")) {
      sliceBegin(s, p, 0, bodyOut, bodyOff);
      graph_.routineName = "anonymous_block"; graph_.headerSql = "PROCEDURE anonymous_block()"; return;
    }
    if (kwAt(s, p, "CREATE")) {
      std::size_t q = skipWs(s, p + 6);
      if (kwAt(s, q, "OR")) { q = skipWs(s, q + 2); if (kwAt(s, q, "REPLACE")) q = skipWs(s, q + 7); else if (kwAt(s, q, "ALTER")) q = skipWs(s, q + 5); }
      for (int g = 0; g < 6 && q < s.size(); ++g) {
        if (kwAt(s, q, "DEFINER")) {
          q = skipWs(s, q + 7); if (q < s.size() && s[q] == '=') q = skipWs(s, q + 1);
          while (q < s.size() && !std::isspace(static_cast<unsigned char>(s[q]))) { const std::size_t n = skipProt(s, q); q = n > q ? n : q + 1; }
          q = skipWs(s, q);
        } else if (kwAt(s, q, "EDITIONABLE") || kwAt(s, q, "NONEDITIONABLE") || kwAt(s, q, "TEMP") || kwAt(s, q, "TEMPORARY")) {
          while (q < s.size() && isIdCh(s[q])) ++q; q = skipWs(s, q);
        } else break;
      }
      for (const char *kw : {"PROCEDURE", "FUNCTION", "TRIGGER", "PROC"})
        if (kwAt(s, q, kw)) { std::size_t np = skipWs(s, q + std::string_view(kw).size()); graph_.routineName = readIdent(s, np); break; }
    }
    // Dollar-quoted body (PostgreSQL PL/pgSQL).
    for (std::size_t i = 0; i < s.size();) {
      const std::size_t n = skipProt(s, i); if (n > i) { i = n; continue; }
      if (s[i] == '$') {
        std::size_t j = i + 1;
        while (j < s.size() && (std::isalnum(static_cast<unsigned char>(s[j])) || s[j] == '_')) ++j;
        if (j < s.size() && s[j] == '$') {
          const std::string tag = s.substr(i, j - i + 1);
          const std::size_t cl = s.find(tag, j + 1);
          if (cl != std::string_view::npos) {
            std::size_t he = i;
            while (he > 0 && std::isspace(static_cast<unsigned char>(s[he - 1]))) --he;
            if (he >= 2 && kwAt(s, he - 2, "AS")) he -= 2;
            graph_.headerSql = trim(s.substr(0, he));
            const std::string in = trim(s.substr(j + 1, cl - (j + 1)));
            const std::size_t i0 = skipWs(in, 0);
            if (kwAt(in, i0, "DECLARE")) {
              const std::size_t bp = findTopKw(in, i0 + 7, "BEGIN");
              if (bp != std::string_view::npos) {
                declOut = trim(in.substr(i0 + 7, bp - (i0 + 7)));
                sliceBegin(in, bp, j + 1, bodyOut, bodyOff); return;
              }
            }
            const std::size_t bp = findTopKw(in, i0, "BEGIN");
            if (bp != std::string_view::npos) sliceBegin(in, bp, j + 1, bodyOut, bodyOff);
            else { bodyOff = j + 1; bodyOut = in; }
            return;
          }
        }
      }
      ++i;
    }
    const auto skipParens = [&](std::size_t &i, std::size_t lim) {
      for (int pd = 1; ++i < lim && pd > 0;) {
        const std::size_t n2 = skipProt(s, i); if (n2 > i) { i = n2 - 1; continue; }
        if (s[i] == '(') ++pd; else if (s[i] == ')') --pd;
      }
    };
    const std::size_t bp = findTopKw(s, 0, "BEGIN"), se = (bp == std::string_view::npos) ? s.size() : bp;
    std::size_t ia = std::string_view::npos;
    for (std::size_t i = 0; i < se;) {
      const std::size_t n = skipProt(s, i); if (n > i) { i = n; continue; }
      if (s[i] == '(') { skipParens(i, se); continue; }
      if (kwAt(s, i, "IS") || kwAt(s, i, "AS")) { ia = i; break; }
      ++i;
    }
    if (ia != std::string_view::npos) {
      graph_.headerSql = trim(s.substr(0, ia));
      const std::size_t af = skipWs(s, ia + 2);
      if (bp != std::string_view::npos && af <= bp) { declOut = trim(s.substr(af, bp - af)); sliceBegin(s, bp, 0, bodyOut, bodyOff); }
      else { bodyOff = af; bodyOut = trim(s.substr(af)); }
    } else if (bp != std::string_view::npos) {
      graph_.headerSql = trim(s.substr(0, bp)); sliceBegin(s, bp, 0, bodyOut, bodyOff);
    } else graph_.headerSql = s;
  }

  bool consumeLabel(std::string_view s, std::size_t &pos, std::string &lbl) const {
    const std::size_t p = skipWs(s, pos);
    if (p + 2 < s.size() && s[p] == '<' && s[p + 1] == '<') {
      std::size_t q = skipWs(s, p + 2), st = q;
      while (q < s.size() && isIdCh(s[q])) ++q;
      const std::size_t en = q; q = skipWs(s, q);
      if (en > st && q + 1 < s.size() && s[q] == '>' && s[q + 1] == '>') {
        lbl = toLower(s.substr(st, en - st)); pos = q + 2; return true;
      }
    }
    std::size_t q = p;
    while (q < s.size() && (std::isalnum(static_cast<unsigned char>(s[q])) || s[q] == '_')) ++q;
    if (q > p && q < s.size() && s[q] == ':' && !(q + 1 < s.size() && s[q + 1] == '=')) {
      const std::string c = toUpper(s.substr(p, q - p));
      if (c != "WHEN" && c != "ELSE" && c != "THEN" && c != "DEFAULT") {
        lbl = toLower(s.substr(p, q - p)); pos = q + 1; return true;
      }
    }
    return false;
  }

  std::uint32_t parseThenIf(std::string_view s, std::size_t &pos, std::size_t baseOff, int line) {
    const std::size_t tp = findTopKw(s, pos + 2, "THEN"), ei = findMatchEndKw(s, pos, "IF", "IF");
    const std::string_view cond = s.substr(pos + 2, tp - (pos + 2));
    const std::size_t be = (ei == std::string_view::npos) ? s.size() : ei;
    const std::string_view full = s.substr(tp + 4, be - (tp + 4));
    std::string_view first = full, elsePart;
    std::vector<std::pair<std::string, std::string_view>> elsifs;
    std::size_t elseOff = baseOff + tp + 4, seg = 0; std::string curCond; int d = 0; bool inF = true, inE = false;
    auto flushSeg = [&](std::size_t end) {
      if (inF) { first = full.substr(seg, end - seg); inF = false; }
      else if (inE) elsifs.emplace_back(curCond, full.substr(seg, end - seg));
    };
    for (std::size_t i = 0; i < full.size();) {
      const std::size_t n = skipProt(full, i); if (n > i) { i = n; continue; }
      if (kwAt(full, i, "IF") && !afterEnd(full, i)) { ++d; i += 2; continue; }
      if (kwAt(full, i, "END") && kwAt(full, skipWs(full, i + 3), "IF")) { if (d > 0) --d; i = skipWs(full, i + 3) + 2; continue; }
      if (d == 0 && (kwAt(full, i, "ELSIF") || kwAt(full, i, "ELSEIF"))) {
        const std::size_t kl = kwAt(full, i, "ELSEIF") ? 6 : 5;
        flushSeg(i);
        const std::size_t t2 = findTopKw(full, i + kl, "THEN"); if (t2 == std::string_view::npos) break;
        curCond = trim(full.substr(i + kl, t2 - (i + kl))); seg = t2 + 4; inE = true; i = seg; continue;
      }
      if (d == 0 && kwAt(full, i, "ELSE")) { flushSeg(i); inE = false; elsePart = full.substr(i + 4); elseOff = baseOff + tp + 4 + i + 4; seg = full.size(); break; }
      ++i;
    }
    flushSeg(full.size());
    const std::uint32_t root = alloc(RvsdgNodeKind::Gamma, line);
    nodes_[root].condition = trim(cond);
    { std::vector<std::uint32_t> k; parseBlock(first, baseOff + tp + 4, k, nullptr, false); nodes_[root].children = std::move(k); }
    std::uint32_t cur = root;
    for (const auto &el : elsifs) {
      const std::uint32_t n = alloc(RvsdgNodeKind::Gamma, line); nodes_[n].condition = el.first;
      std::vector<std::uint32_t> k; parseBlock(el.second, baseOff + tp + 4, k, nullptr, false);
      nodes_[n].children = std::move(k); nodes_[cur].elseChildren.push_back(n); cur = n;
    }
    if (!trim(elsePart).empty()) {
      std::vector<std::uint32_t> k; parseBlock(elsePart, elseOff, k, nullptr, false); nodes_[cur].elseChildren = std::move(k);
    }
    pos = (ei == std::string_view::npos) ? s.size() : skipWs(s, ei + 3); if (kwAt(s, pos, "IF")) pos += 2;
    return root;
  }

  void parseBlock(std::string_view s, std::size_t baseOff, std::vector<std::uint32_t> &out,
                  std::vector<RvsdgExceptionBranch> *hoisted, bool allowDecls) {
    std::size_t pos = 0;
    std::string pending;
    auto put = [&](std::uint32_t id) {
      if (!pending.empty() && nodes_[id].label.empty()) { nodes_[id].label = pending; pending.clear(); }
      out.push_back(id);
    };
    while (pos < s.size()) {
      pos = skipWs(s, pos);
      if (pos >= s.size()) break;
      if (s[pos] == ';') { ++pos; continue; }
      std::string lbl;
      if (consumeLabel(s, pos, lbl)) { pending = lbl; continue; }
      const int line = lineOf(baseOff + pos);

      if (allowDecls && kwAt(s, pos, "DECLARE")) {
        const std::size_t semi = findSemi(s, pos);
        const std::string d = trim(s.substr(pos, semi - pos));
        std::string hc, hb;
        if (parseMysqlHandler(d, hc, hb)) {
          if (hoisted) {
            RvsdgExceptionBranch br; br.condition = hc;
            if (kwAt(hb, 0, "BEGIN")) {
              const std::size_t ep = findMatchEnd(hb, 0);
              hb = (ep == std::string_view::npos) ? trim(hb.substr(5)) : trim(hb.substr(5, ep - 5));
            }
            parseBlock(hb, baseOff + pos, br.bodyNodes, nullptr, false);
            hoisted->push_back(std::move(br));
          }
        } else {
          const std::string cur = cursorDeclName(d);
          if (!cur.empty()) declaredCursors_.insert(cur);
          graph_.declarations.push_back(d + ";");
        }
        pos = semi < s.size() ? semi + 1 : s.size(); continue;
      }

      if (kwAt(s, pos, "BEGIN")) {
        const std::size_t ab = skipWs(s, pos + 5);
        if (kwAt(s, ab, "TRY")) {
          const std::size_t et = findMatchEndKw(s, pos, "BEGIN", "TRY");
          const std::uint32_t tc = alloc(RvsdgNodeKind::TryCatch, line);
          std::vector<std::uint32_t> tk; parseBlock(s.substr(ab + 3, (et == std::string_view::npos ? s.size() : et) - (ab + 3)), baseOff + ab + 3, tk, nullptr, false); nodes_[tc].children = std::move(tk);
          std::size_t af = (et == std::string_view::npos) ? s.size() : skipWs(s, et + 3); if (kwAt(s, af, "TRY")) af = skipWs(s, af + 3);
          if (kwAt(s, af, "BEGIN") && kwAt(s, skipWs(s, af + 5), "CATCH")) {
            const std::size_t ck = skipWs(s, af + 5), ec = findMatchEndKw(s, af, "BEGIN", "CATCH");
            RvsdgExceptionBranch br; br.condition = "OTHERS";
            parseBlock(s.substr(ck + 5, (ec == std::string_view::npos ? s.size() : ec) - (ck + 5)), baseOff + ck + 5, br.bodyNodes, nullptr, false);
            nodes_[tc].exceptionBranches.push_back(std::move(br));
            pos = (ec == std::string_view::npos) ? s.size() : skipWs(s, ec + 3); if (kwAt(s, pos, "CATCH")) pos += 5;
          } else pos = af;
          put(tc); continue;
        }
        const std::size_t ep = findMatchEnd(s, pos), is = pos + 5, ie = (ep == std::string_view::npos) ? s.size() : ep;
        const std::string_view in = s.substr(is, ie - is); std::size_t exc = std::string_view::npos;
        for (std::size_t i = 0, d = 0; i < in.size();) {
          const std::size_t n = skipProt(in, i); if (n > i) { i = n; continue; }
          if (kwAt(in, i, "BEGIN")) { ++d; i += 5; continue; }
          if (kwAt(in, i, "END")) {
            const std::size_t af = skipWs(in, i + 3);
            if (!kwAt(in, af, "IF") && !kwAt(in, af, "LOOP") && !kwAt(in, af, "CASE") && !kwAt(in, af, "WHILE") && !kwAt(in, af, "REPEAT") && d > 0) --d;
            i += 3; continue;
          }
          if (d == 0 && kwAt(in, i, "EXCEPTION")) { exc = i; break; }
          ++i;
        }
        if (exc != std::string_view::npos) {
          const std::uint32_t tc = alloc(RvsdgNodeKind::TryCatch, line);
          std::vector<std::uint32_t> tk; parseBlock(in.substr(0, exc), baseOff + is, tk, nullptr, false); nodes_[tc].children = std::move(tk);
          for (std::size_t q = exc + 9; q < in.size();) {
            const std::size_t wp = findTopKw(in, q, "WHEN"), tp = (wp == std::string_view::npos) ? std::string_view::npos : findTopKw(in, wp + 4, "THEN");
            if (tp == std::string_view::npos) break;
            const std::size_t bs = tp + 4, nw = findTopKw(in, bs, "WHEN"), be = (nw == std::string_view::npos) ? in.size() : nw;
            RvsdgExceptionBranch br; br.condition = trim(in.substr(wp + 4, tp - (wp + 4)));
            parseBlock(in.substr(bs, be - bs), baseOff + is + bs, br.bodyNodes, nullptr, false);
            nodes_[tc].exceptionBranches.push_back(std::move(br)); q = be;
          }
          put(tc);
        } else {
          const std::uint32_t reg = alloc(RvsdgNodeKind::Region, line);
          std::vector<RvsdgExceptionBranch> lh; std::vector<std::uint32_t> k;
          parseBlock(in, baseOff + is, k, &lh, role_ == Role::MySql); nodes_[reg].children = std::move(k);
          if (!lh.empty()) { nodes_[reg].kind = RvsdgNodeKind::TryCatch; nodes_[reg].exceptionBranches = std::move(lh); }
          put(reg);
        }
        pos = (ep == std::string_view::npos) ? s.size() : skipWs(s, ep + 3);
        if (pos < s.size() && s[pos] == ';') ++pos;
        else if (pos < s.size() && isIdCh(s[pos])) {
          std::size_t sc = pos; while (sc < s.size() && isIdCh(s[sc])) ++sc;
          const std::size_t af = skipWs(s, sc);
          if (af < s.size() && s[af] == ';') {
            const std::string w = toUpper(s.substr(pos, sc - pos));
            if (w != "END" && w != "ELSE" && w != "ELSIF" && w != "ELSEIF" && w != "WHEN" && w != "RETURN" && w != "COMMIT" && w != "ROLLBACK" && w != "NULL") pos = af + 1;
          }
        }
        continue;
      }

      if (kwAt(s, pos, "IF")) {
        if (role_ != Role::SqlServer && findTopKw(s, pos + 2, "THEN") != std::string_view::npos) {
          put(parseThenIf(s, pos, baseOff, line)); continue;
        }
        const std::size_t bi = findTopKw(s, pos + 2, "BEGIN"), si = findSemi(s, pos + 2);
        if (bi != std::string_view::npos && bi < si) {
          const std::uint32_t g = alloc(RvsdgNodeKind::Gamma, line);
          nodes_[g].condition = trim(s.substr(pos + 2, bi - (pos + 2)));
          const std::size_t ep = findMatchEnd(s, bi);
          { std::vector<std::uint32_t> k; parseBlock(s.substr(bi + 5, (ep == std::string_view::npos ? s.size() : ep) - (bi + 5)), baseOff + bi + 5, k, nullptr, false); nodes_[g].children = std::move(k); }
          pos = (ep == std::string_view::npos) ? s.size() : skipWs(s, ep + 3);
          if (kwAt(s, pos, "ELSE")) {
            const std::size_t e0 = skipWs(s, pos + 4);
            if (kwAt(s, e0, "BEGIN")) {
              const std::size_t ee = findMatchEnd(s, e0);
              std::vector<std::uint32_t> ek; parseBlock(s.substr(e0 + 5, (ee == std::string_view::npos ? s.size() : ee) - (e0 + 5)), baseOff + e0 + 5, ek, nullptr, false);
              nodes_[g].elseChildren = std::move(ek); pos = (ee == std::string_view::npos) ? s.size() : ee + 3;
            } else {
              const std::size_t es = findSemi(s, e0);
              const std::uint32_t ec = makeSimple(std::string(s.substr(e0, es - e0)), lineOf(baseOff + e0));
              nodes_[g].elseChildren.push_back(ec); pos = es < s.size() ? es + 1 : s.size();
            }
          }
          put(g); continue;
        }
        std::size_t ap = std::string_view::npos;
        for (const char *kw : {"GOTO", "RETURN", "SET", "SELECT", "INSERT", "UPDATE", "DELETE", "EXEC", "EXECUTE",
                               "PRINT", "THROW", "RAISERROR", "BREAK", "CONTINUE", "OPEN", "CLOSE", "FETCH",
                               "DEALLOCATE", "COMMIT", "ROLLBACK", "SAVEPOINT", "DROP", "CREATE", "ALTER"}) {
          const std::size_t h = findTopKw(s, pos + 2, kw);
          if (h != std::string_view::npos && h < si && h < ap) ap = h;
        }
        if (ap != std::string_view::npos) {
          const std::uint32_t g = alloc(RvsdgNodeKind::Gamma, line);
          nodes_[g].condition = trim(s.substr(pos + 2, ap - (pos + 2)));
          const std::uint32_t c = makeSimple(std::string(s.substr(ap, si - ap)), lineOf(baseOff + ap));
          nodes_[g].children.push_back(c); pos = si < s.size() ? si + 1 : s.size();
          put(g); continue;
        }
      }

      auto emitLoop = [&](std::size_t matchFrom, std::size_t bodyStart,
                            std::string_view openKw, std::string_view endKw, std::string cond) {
        const std::uint32_t t = alloc(RvsdgNodeKind::Theta, line);
        nodes_[t].condition = std::move(cond);
        const std::size_t el = (endKw == "BEGIN") ? findMatchEnd(s, matchFrom)
                                                  : findMatchEndKw(s, matchFrom, openKw, endKw);
        std::vector<std::uint32_t> k;
        parseBlock(s.substr(bodyStart, (el == std::string_view::npos ? s.size() : el) - bodyStart),
                   baseOff + bodyStart, k, nullptr, false);
        nodes_[t].children = std::move(k);
        if (endKw == "BEGIN") pos = (el == std::string_view::npos) ? s.size() : el + 3;
        else { pos = (el == std::string_view::npos) ? s.size() : skipWs(s, el + 3); if (kwAt(s, pos, endKw)) pos += endKw.size(); }
        put(t);
      };
      if (kwAt(s, pos, "WHILE")) {
        const std::size_t lp = findTopKw(s, pos + 5, "LOOP"), dp = findTopKw(s, pos + 5, "DO"),
                          bp = findTopKw(s, pos + 5, "BEGIN"), sp = findSemi(s, pos + 5);
        if (lp != std::string_view::npos && lp < sp && role_ != Role::MySql && role_ != Role::SqlServer) {
          emitLoop(pos, lp + 4, "LOOP", "LOOP", trim(s.substr(pos + 5, lp - (pos + 5)))); continue;
        }
        if (dp != std::string_view::npos && dp < sp) {
          emitLoop(pos, dp + 2, "WHILE", "WHILE", trim(s.substr(pos + 5, dp - (pos + 5)))); continue;
        }
        if (bp != std::string_view::npos && bp < sp) {
          emitLoop(bp, bp + 5, "BEGIN", "BEGIN", trim(s.substr(pos + 5, bp - (pos + 5)))); continue;
        }
      }
      if (kwAt(s, pos, "FOR")) {
        const std::size_t lp = findTopKw(s, pos + 3, "LOOP");
        if (lp != std::string_view::npos) {
          emitLoop(lp, lp + 4, "LOOP", "LOOP", "FOR " + trim(s.substr(pos + 3, lp - (pos + 3)))); continue;
        }
      }
      if (kwAt(s, pos, "LOOP")) { emitLoop(pos, pos + 4, "LOOP", "LOOP", "TRUE"); continue; }

      if (kwAt(s, pos, "REPEAT")) {
        const std::size_t er = findMatchEndKw(s, pos, "REPEAT", "REPEAT");
        const std::string_view rb = s.substr(pos + 6, (er == std::string_view::npos ? s.size() : er) - (pos + 6));
        const std::size_t up = findTopKw(rb, 0, "UNTIL");
        const std::uint32_t t = alloc(RvsdgNodeKind::Theta, line);
        nodes_[t].condition = (up == std::string_view::npos) ? "TRUE" : ("UNTIL " + trim(rb.substr(up + 5)));
        std::vector<std::uint32_t> k;
        parseBlock(up == std::string_view::npos ? rb : rb.substr(0, up), baseOff + pos + 6, k, nullptr, false);
        nodes_[t].children = std::move(k);
        pos = (er == std::string_view::npos) ? s.size() : skipWs(s, er + 3); if (kwAt(s, pos, "REPEAT")) pos += 6;
        put(t); continue;
      }

      const std::size_t semi = findSemi(s, pos);
      const std::string raw = trim(s.substr(pos, semi - pos));
      if (!raw.empty()) put(makeSimple(raw, line));
      pos = semi < s.size() ? semi + 1 : s.size();
    }
    if (!pending.empty()) {
      const std::uint32_t sid = alloc(RvsdgNodeKind::Simple, lineOf(baseOff + s.size()));
      nodes_[sid].label = pending;
      out.push_back(sid);
    }
  }

  void rewriteGotos(std::uint32_t id, const std::unordered_map<std::string, std::uint32_t> &lmap) {
    RvsdgNode &n = nodes_[id];
    std::string tgt;
    if (n.kind == RvsdgNodeKind::Simple && getGotoTgt(n.text, tgt)) {
      const auto it = lmap.find(tgt);
      n.text = (it != lmap.end()) ? ("__RVSDG_GOTO_STATE__:" + std::to_string(it->second)) : "__RVSDG_GOTO_STATE__:-1";
      return;
    }
    for (std::uint32_t c : n.children) rewriteGotos(c, lmap);
    for (std::uint32_t c : n.elseChildren) rewriteGotos(c, lmap);
    for (auto &br : n.exceptionBranches) for (std::uint32_t c : br.bodyNodes) rewriteGotos(c, lmap);
  }

  void addAudit(const std::string &code, const std::string &msg, std::uint32_t id, int line, bool warn) {
    RvsdgStateAudit a; a.code = code; a.message = msg; a.nodeId = id; a.line = line > 0 ? line : 1; a.isWarning = warn;
    graph_.audits.push_back(std::move(a));
  }

  void structurizeList(std::vector<std::uint32_t> &list, int fbLine) {
    if (list.empty()) return;
    std::unordered_map<std::string, std::size_t> labels;
    for (std::size_t i = 0; i < list.size(); ++i)
      if (!nodes_[list[i]].label.empty()) labels[nodes_[list[i]].label] = i;
    struct Jmp { std::size_t from = 0, to = 0; bool guarded = false; std::string cond, target; };
    std::vector<Jmp> jmps;
    bool unres = false;
    for (std::size_t i = 0; i < list.size(); ++i) {
      std::string tgt;
      const RvsdgNode &n = nodes_[list[i]];
      if (n.kind == RvsdgNodeKind::Simple && getGotoTgt(n.text, tgt)) {
        const auto it = labels.find(tgt);
        if (it == labels.end()) unres = true; else jmps.push_back({i, it->second, false, {}, tgt});
      } else if (n.kind == RvsdgNodeKind::Gamma && n.elseChildren.empty() && n.children.size() == 1 &&
                 nodes_[n.children[0]].kind == RvsdgNodeKind::Simple &&
                 getGotoTgt(nodes_[n.children[0]].text, tgt)) {
        const auto it = labels.find(tgt);
        if (it == labels.end()) unres = true; else jmps.push_back({i, it->second, true, n.condition, tgt});
      }
    }
    if (jmps.empty() && !unres) return;
    graph_.hadGoto = true;
    if (jmps.size() == 1 && !unres && jmps[0].to != jmps[0].from) {
      const Jmp &j = jmps[0];
      const bool fwd = j.to > j.from;
      const std::size_t lo = fwd ? j.from : j.to, hi = fwd ? j.to : j.from;
      std::vector<std::uint32_t> out(list.begin(), list.begin() + static_cast<std::ptrdiff_t>(lo));
      const std::uint32_t nid = alloc(fwd ? RvsdgNodeKind::Gamma : RvsdgNodeKind::Theta, nodes_[list[lo]].line);
      nodes_[nid].condition = fwd ? (j.guarded ? ("NOT (" + j.cond + ")") : "FALSE") : (j.guarded ? j.cond : "TRUE");
      if (!fwd) nodes_[nid].label = "rvsdg_post_loop";
      for (std::size_t i = fwd ? (j.from + 1) : j.to; i < hi; ++i) nodes_[nid].children.push_back(list[i]);
      out.push_back(nid);
      for (std::size_t i = fwd ? j.to : (j.from + 1); i < list.size(); ++i) out.push_back(list[i]);
      list = std::move(out);
      addAudit("rvsdg.goto_structured", (fwd ? "Forward" : "Backward") + std::string(" jump to label '") + j.target +
               (fwd ? "' lowered to guarded Gamma skip." : "' lowered to Theta loop."), nid, nodes_[nid].line, false);
      return;
    }
    std::set<std::size_t> bounds{0};
    for (const auto &kv : labels) bounds.insert(kv.second);
    for (const auto &j : jmps) if (j.from + 1 < list.size()) bounds.insert(j.from + 1);
    std::vector<std::size_t> st(bounds.begin(), bounds.end());
    std::unordered_map<std::string, std::uint32_t> lmap;
    for (std::size_t s = 0; s < st.size(); ++s)
      if (!nodes_[list[st[s]]].label.empty()) lmap[nodes_[list[st[s]]].label] = static_cast<std::uint32_t>(s);
    const std::uint32_t sm = alloc(RvsdgNodeKind::GotoStateMachine, fbLine);
    nodes_[sm].label = "v_rvsdg_state";
    for (std::size_t s = 0; s < st.size(); ++s) {
      const std::size_t a = st[s], b = (s + 1 < st.size()) ? st[s + 1] : list.size();
      const std::uint32_t blk = alloc(RvsdgNodeKind::Region, nodes_[list[a]].line);
      nodes_[blk].label = !nodes_[list[a]].label.empty() ? nodes_[list[a]].label : ("state_" + std::to_string(s));
      bool endsUn = false;
      for (std::size_t i = a; i < b; ++i) {
        rewriteGotos(list[i], lmap);
        nodes_[blk].children.push_back(list[i]);
        if (i + 1 == b && (isStateMark(nodes_[list[i]].text) || stmtIsRet(nodes_[list[i]].text) || stmtIsRaise(nodes_[list[i]].text)))
          endsUn = true;
      }
      if (!endsUn) {
        const std::uint32_t f = alloc(RvsdgNodeKind::Simple, nodes_[blk].line);
        nodes_[f].text = "__RVSDG_GOTO_STATE__:" + ((s + 1 < st.size()) ? std::to_string(s + 1) : "-1");
        nodes_[blk].children.push_back(f);
      }
      nodes_[sm].children.push_back(blk);
    }
    list = {sm};
    graph_.usedStateMachine = true;
    addAudit("rvsdg.goto_structured", "Irreducible jump control flow lowered to GotoStateMachine (v_rvsdg_state).", sm, nodes_[sm].line, true);
  }

  std::string findFetch(std::uint32_t id) const {
    const RvsdgNode &n = nodes_[id];
    if (n.kind == RvsdgNodeKind::Simple) {
      const std::string c = cursorOpName(n.text, "FETCH");
      if (!c.empty()) return c;
    }
    for (std::uint32_t c : n.children) { const std::string f = findFetch(c); if (!f.empty()) return f; }
    for (std::uint32_t c : n.elseChildren) { const std::string f = findFetch(c); if (!f.empty()) return f; }
    return {};
  }

  void promoteCursorLoops() {
    for (auto &n : nodes_) {
      if (n.kind != RvsdgNodeKind::Theta) continue;
      if (toUpper(n.condition).compare(0, 4, "FOR ") == 0) {
        const std::size_t ip = findTopKw(n.condition, 4, "IN");
        if (ip != std::string_view::npos) {
          const std::string rhs = trim(n.condition.substr(ip + 2)); std::size_t rp = 0;
          if (toUpper(rhs).find("SELECT") != std::string::npos || declaredCursors_.count(toLower(readIdent(rhs, rp)))) { n.kind = RvsdgNodeKind::CursorLoop; continue; }
        }
      }
      const std::string fc = findFetch(n.id);
      if (!fc.empty()) { n.kind = RvsdgNodeKind::CursorLoop; if (n.label.empty()) n.label = fc; }
    }
  }
  void buildStateEdges() {
    std::optional<std::uint32_t> lastTx, lastSess; std::unordered_map<std::string, std::uint32_t> lastCur;
    auto push = [&](StateEdgeKind k, const std::string &nm, std::uint32_t f, std::uint32_t t, bool r, bool w) {
      StateEdge e; e.kind = k; e.name = nm; e.fromNode = f; e.toNode = t; e.reads = r; e.writes = w; graph_.stateEdges.push_back(std::move(e));
    };
    auto walk = [&](auto &&self, std::uint32_t id) -> void {
      if (id >= graph_.nodes.size()) return;
      const RvsdgNode &n = graph_.nodes[id];
      if (n.touchesTx || stmtIsDdlOrAutoCommit(n.text)) { if (lastTx) push(StateEdgeKind::TxState, "transaction", *lastTx, id, true, true); lastTx = id; }
      if (n.touchesSession) { if (lastSess) push(StateEdgeKind::SessionState, "session", *lastSess, id, true, true); lastSess = id; }
      for (const auto &c : n.cursorsOpened) { if (lastCur.count(c)) push(StateEdgeKind::CursorState, c, lastCur[c], id, false, true); lastCur[c] = id; }
      if (n.kind == RvsdgNodeKind::Simple) {
        const std::string fc = cursorOpName(n.text, "FETCH");
        if (!fc.empty() && lastCur.count(fc)) { push(StateEdgeKind::CursorState, fc, lastCur[fc], id, true, true); lastCur[fc] = id; }
      }
      for (const auto &c : n.cursorsClosed) { if (lastCur.count(c)) push(StateEdgeKind::CursorState, c, lastCur[c], id, true, true); lastCur[c] = id; }
      if (n.kind == RvsdgNodeKind::TryCatch) {
        for (std::uint32_t ch : n.children) self(self, ch);
        for (const auto &br : n.exceptionBranches) {
          if (!br.bodyNodes.empty())
            push(StateEdgeKind::ExceptionState, br.condition, n.children.empty() ? id : n.children.back(), br.bodyNodes.front(), true, true);
          for (std::uint32_t ch : br.bodyNodes) self(self, ch);
        }
        return;
      }
      for (std::uint32_t ch : n.children) self(self, ch);
      for (std::uint32_t ch : n.elseChildren) self(self, ch);
    };
    for (std::uint32_t r : graph_.rootChildren) walk(walk, r);
  }

  void runStateAudits() {
    const bool srcNoTxDdl = !dialectSpecFor(source_).supportsTransactionalDdl;
    std::map<std::string, std::pair<std::uint32_t, int>> openCur;
    std::unordered_set<std::string> seen;
    auto leak = [&](const std::string &c, std::uint32_t nid, int ln, const std::string &w) {
      if (seen.insert(c + ":" + w).second)
        addAudit("rvsdg.cursor_leak", "Cursor '" + c + "' may leak (" + w + ").", nid, ln, true);
    };
    auto collectOp = [&](auto &&self, std::uint32_t id, std::map<std::string, std::pair<std::uint32_t, int>> &dst) -> void {
      if (id >= graph_.nodes.size()) return;
      const RvsdgNode &n = graph_.nodes[id];
      for (const auto &c : n.cursorsOpened) dst[c] = {id, n.line};
      for (std::uint32_t ch : n.children) self(self, ch, dst);
      for (std::uint32_t ch : n.elseChildren) self(self, ch, dst);
    };
    auto audit = [&](auto &&self, std::uint32_t id, bool inH, bool inCL, bool &inTx) -> void {
      if (id >= graph_.nodes.size()) return;
      const RvsdgNode &n = graph_.nodes[id];
      if (n.kind == RvsdgNodeKind::Simple) {
        for (const auto &c : n.cursorsOpened) openCur[c] = {id, n.line};
        for (const auto &c : n.cursorsClosed) openCur.erase(c);
        if (stmtIsTxCtrl(n.text)) {
          if (inH) addAudit("rvsdg.tx_in_handler_or_cursor", "Transaction control inside exception handler: " + n.text, id, n.line, true);
          else if (inCL || !openCur.empty())
            addAudit("rvsdg.tx_in_handler_or_cursor", "Transaction control inside active cursor scope: " + n.text, id, n.line, true);
          inTx = true;
        }
        if (stmtIsDdlOrAutoCommit(n.text) && (inTx || inCL || !openCur.empty() || srcNoTxDdl))
          addAudit("rvsdg.implicit_commit_risk", "DDL or AUTOCOMMIT change risks implicit commit: " + n.text, id, n.line, true);
        if (stmtIsRet(n.text) && !openCur.empty())
          for (const auto &kv : openCur) leak(kv.first, id, n.line, "early RETURN while cursor is open");
        return;
      }
      if (n.kind == RvsdgNodeKind::CursorLoop) {
        for (std::uint32_t ch : n.children) self(self, ch, inH, true, inTx);
        return;
      }
      if (n.kind == RvsdgNodeKind::TryCatch) {
        const auto before = openCur; std::map<std::string, std::pair<std::uint32_t, int>> opened;
        for (std::uint32_t ch : n.children) { collectOp(collectOp, ch, opened); self(self, ch, inH, inCL, inTx); }
        const auto after = openCur; const bool txAfter = inTx;
        for (const auto &br : n.exceptionBranches) {
          openCur = before; for (const auto &kv : opened) openCur[kv.first] = kv.second;
          bool hTx = txAfter; for (std::uint32_t ch : br.bodyNodes) self(self, ch, true, inCL, hTx);
          for (const auto &kv : opened) if (openCur.count(kv.first) && !before.count(kv.first))
            leak(kv.first, kv.second.first, kv.second.second, "opened in TRY/BEGIN block without closing in exception handler '" + br.condition + "'");
        }
        openCur = after; return;
      }
      for (std::uint32_t ch : n.children) self(self, ch, inH, inCL, inTx);
      for (std::uint32_t ch : n.elseChildren) self(self, ch, inH, inCL, inTx);
    };
    bool inTx = false;
    for (std::uint32_t r : graph_.rootChildren) audit(audit, r, false, false, inTx);
    for (const auto &kv : openCur) leak(kv.first, kv.second.first, kv.second.second, "not closed before routine exit");
  }
};

} // namespace

bool proceduralTextContainsGoto(std::string_view sql) {
  for (std::size_t i = 0; i < sql.size(); ++i) {
    const std::size_t n = skipProt(sql, i); if (n > i) { i = n - 1; continue; }
    if (kwAt(sql, i, "GOTO")) return true;
  }
  return false;
}
RvsdgRoutineGraph buildProceduralRvsdg(DialectProfile source, std::string_view sql) { RvsdgBuilder b(source, sql); return b.build(); }

} // namespace quesail::sql::compiler
