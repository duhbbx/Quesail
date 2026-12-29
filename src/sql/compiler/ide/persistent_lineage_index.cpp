// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/compiler/persistent_lineage_index.hpp"

#include "quesail/sql/compiler/dialect_registry.hpp"
#include "quesail/sql/compiler/lexer_bridge.hpp"
#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <fstream>
#include <sstream>
#include <unordered_set>

#if defined(__MINGW32__) && defined(__GNUC__) && __GNUC__ < 9
#define QUESAIL_LINEAGE_NO_STD_FS 1
#include <dirent.h>
#include <sys/stat.h>
#else
#include <filesystem>
#endif

namespace quesail::sql::compiler {
namespace {

constexpr std::size_t kMaxSnippet = 140;
constexpr std::size_t kMaxImpactPaths = 512;
constexpr std::size_t kMaxBfsDepth = 16;

constexpr std::array<std::pair<LineageSourceKind, const char *>, 9> kSourceKindTable = {{
    {LineageSourceKind::DatabaseView, "database_view"}, {LineageSourceKind::MaterializedView, "materialized_view"},
    {LineageSourceKind::DatabaseRoutine, "database_routine"}, {LineageSourceKind::DatabaseTrigger, "database_trigger"},
    {LineageSourceKind::DatabaseEvent, "database_event"}, {LineageSourceKind::GitSqlFile, "git_sql_file"},
    {LineageSourceKind::MyBatisMapperXml, "mybatis_mapper_xml"}, {LineageSourceKind::MigrationSql, "migration_sql"},
    {LineageSourceKind::QueryTab, "query_tab"},
}};
std::string caseAscii(std::string_view s, bool upper) {
  std::string out(s);
  for (char &c : out) c = static_cast<char>(upper ? std::toupper(static_cast<unsigned char>(c)) : std::tolower(static_cast<unsigned char>(c)));
  return out;
}
std::string lowerAscii(std::string_view s) { return caseAscii(s, false); }
std::string upperAscii(std::string_view s) { return caseAscii(s, true); }
std::string stripQuotes(std::string_view r) {
  if (r.size() >= 2 && ((r.front() == '"' && r.back() == '"') ||
                        (r.front() == '`' && r.back() == '`') ||
                        (r.front() == '[' && r.back() == ']')))
    return std::string(r.substr(1, r.size() - 2));
  return std::string(r);
}
std::string normIdent(std::string_view raw) { return lowerAscii(stripQuotes(raw)); }
bool sameName(std::string_view a, std::string_view b) {
  return !a.empty() && !b.empty() && normIdent(a) == normIdent(b);
}
bool keysMatch(const LineageColumnKey &a, const LineageColumnKey &b) {
  return (a.schema.empty() || b.schema.empty() || normIdent(a.schema) == normIdent(b.schema)) &&
         sameName(a.objectName, b.objectName) && sameName(a.columnName, b.columnName);
}
std::uint64_t fnv1a(std::uint64_t h, std::string_view s) noexcept {
  for (unsigned char c : s) { h ^= c; h *= 1099511628211ULL; }
  return (h ^ 0xffu) * 1099511628211ULL;
}
std::string lineSnippet(std::string_view text, std::size_t off) {
  if (text.empty()) return {};
  std::size_t s = std::min(off, text.size() - 1), e = s;
  while (s > 0 && text[s - 1] != '\n' && text[s - 1] != '\r') --s;
  while (e < text.size() && text[e] != '\n' && text[e] != '\r') ++e;
  while (s < e && (text[s] == ' ' || text[s] == '\t')) ++s;
  return std::string(text.substr(s, std::min<std::size_t>(e - s, kMaxSnippet)));
}
std::string formatNewIdentifier(Dialect d, const std::string &newName) {
  const std::string unq = stripQuotes(newName);
  bool needQ = unq.empty() || (!std::isalpha(static_cast<unsigned char>(unq[0])) && unq[0] != '_');
  for (std::size_t i = 1; !needQ && i < unq.size(); ++i)
    needQ = !std::isalnum(static_cast<unsigned char>(unq[i])) && unq[i] != '_';
  const bool hadQ = newName.size() >= 2 && newName != unq;
  if (!hadQ && !needQ) return unq;
  const auto qs = dialectDescriptor(DialectProfile{d, SqlExtension::None}).quoteStyle;
  if (qs == IdentifierQuoteStyle::Backtick) return "`" + unq + "`";
  if (qs == IdentifierQuoteStyle::Bracket) return "[" + unq + "]";
  return "\"" + unq + "\"";
}
WorkspaceDocKind toDocKind(LineageSourceKind k) noexcept {
  if (k == LineageSourceKind::DatabaseView || k == LineageSourceKind::MaterializedView) return WorkspaceDocKind::DatabaseView;
  if (k == LineageSourceKind::DatabaseRoutine || k == LineageSourceKind::DatabaseEvent) return WorkspaceDocKind::DatabaseRoutine;
  return k == LineageSourceKind::DatabaseTrigger ? WorkspaceDocKind::DatabaseTrigger : (k == LineageSourceKind::QueryTab ? WorkspaceDocKind::QueryTab : WorkspaceDocKind::ScriptFile);
}
std::string escapeField(std::string_view s) {
  std::string o; o.reserve(s.size());
  for (char c : s) { if (c == '\\') o += "\\\\"; else if (c == '\t') o += "\\t"; else if (c == '\n') o += "\\n"; else if (c == '\r') o += "\\r"; else o.push_back(c); }
  return o;
}
std::string unescapeField(std::string_view s) {
  std::string o; o.reserve(s.size());
  for (std::size_t i = 0; i < s.size(); ++i)
    if (s[i] == '\\' && i + 1 < s.size()) { const char n = s[++i]; o.push_back(n == 't' ? '\t' : n == 'n' ? '\n' : n == 'r' ? '\r' : n); } else o.push_back(s[i]);
  return o;
}
std::vector<std::string_view> splitTabs(std::string_view line) {
  std::vector<std::string_view> c; std::size_t s = 0;
  for (std::size_t p = line.find('\t'); p != std::string_view::npos; p = line.find('\t', s)) {
    c.push_back(line.substr(s, p - s)); s = p + 1;
  }
  c.push_back(line.substr(s));
  return c;
}
void blankSpan(std::string &buf, std::size_t b, std::size_t e) {
  for (std::size_t i = b, stop = std::min(e, buf.size()); i < stop; ++i)
    if (buf[i] != '\n' && buf[i] != '\r') buf[i] = ' ';
}
std::size_t skipXmlTrivia(std::string_view xml, std::size_t pos) {
  if (xml.compare(pos, 4, "<!--") == 0) {
    const std::size_t e = xml.find("-->", pos + 4);
    return (e == std::string_view::npos) ? xml.size() : e + 3;
  }
  if (xml.compare(pos, 9, "<![CDATA[") == 0) {
    const std::size_t e = xml.find("]]>", pos + 9);
    return (e == std::string_view::npos) ? xml.size() : e + 3;
  }
  return pos;
}
std::string extractXmlAttr(std::string_view attrs, std::string_view name) {
  const std::string low = lowerAscii(attrs), needle = lowerAscii(name);
  for (std::size_t p = low.find(needle); p != std::string::npos; p = low.find(needle, p + needle.size())) {
    if (p > 0 && !std::isspace(static_cast<unsigned char>(low[p - 1]))) continue;
    std::size_t a = p + needle.size();
    while (a < low.size() && std::isspace(static_cast<unsigned char>(low[a]))) ++a;
    if (a >= low.size() || low[a++] != '=') continue;
    while (a < attrs.size() && std::isspace(static_cast<unsigned char>(attrs[a]))) ++a;
    if (a < attrs.size() && (attrs[a] == '"' || attrs[a] == '\'')) {
      const char q = attrs[a++];
      if (const std::size_t c = attrs.find(q, a); c != std::string_view::npos)
        return std::string(attrs.substr(a, c - a));
    }
  }
  return {};
}
std::string neutralizeMapperBody(std::string_view raw) {
  std::string out(raw);
  for (std::size_t i = 0; i < out.size(); ) {
    if (out.compare(i, 4, "<!--") == 0) {
      const std::size_t stop = skipXmlTrivia(out, i); blankSpan(out, i, stop); i = stop;
    } else if (out.compare(i, 9, "<![CDATA[") == 0) {
      blankSpan(out, i, i + 9);
      const std::size_t e = out.find("]]>", i + 9);
      if (e == std::string::npos) { i += 9; continue; }
      for (i += 9; i < e; ) {
        if ((out[i] == '#' || out[i] == '$') && i + 1 < e && out[i + 1] == '{') {
          if (const std::size_t c = out.find('}', i + 2); c != std::string::npos && c < e) {
            blankSpan(out, i, c + 1); i = c + 1; continue;
          }
        }
        ++i;
      }
      blankSpan(out, e, e + 3); i = e + 3;
    } else if (out[i] == '<') {
      char q = 0; std::size_t j = i + 1;
      for (; j < out.size(); ++j) {
        if (q) { if (out[j] == q) q = 0; }
        else if (out[j] == '"' || out[j] == '\'') q = out[j];
        else if (out[j] == '>') { ++j; break; }
      }
      blankSpan(out, i, j); i = j;
    } else if ((out[i] == '#' || out[i] == '$') && i + 1 < out.size() && out[i + 1] == '{') {
      const std::size_t c = out.find('}', i + 2);
      const std::size_t stop = (c == std::string::npos) ? out.size() : c + 1;
      blankSpan(out, i, stop); i = stop;
    } else if (out.compare(i, 4, "&lt;") == 0 || out.compare(i, 4, "&gt;") == 0) {
      out[i] = (out[i + 1] == 'l') ? '<' : '>'; out[i + 1] = out[i + 2] = out[i + 3] = ' '; i += 4;
    } else if (out.compare(i, 5, "&amp;") == 0) {
      out[i + 1] = out[i + 2] = out[i + 3] = out[i + 4] = ' '; i += 5;
    } else ++i;
  }
  return out;
}

bool isSqlKw(std::string_view u) noexcept {
  static const std::unordered_set<std::string_view> kKw = {
      "SELECT","DISTINCT","ALL","FROM","WHERE","GROUP","BY","HAVING","ORDER","LIMIT","OFFSET","FETCH",
      "UNION","INTERSECT","EXCEPT","JOIN","INNER","LEFT","RIGHT","FULL","OUTER","CROSS","NATURAL",
      "LATERAL","ON","USING","AS","SET","VALUES","INTO","INSERT","UPDATE","DELETE","MERGE","WITH",
      "RECURSIVE","AND","OR","NOT","IS","NULL","TRUE","FALSE","IN","EXISTS","BETWEEN","LIKE","ILIKE",
      "CASE","WHEN","THEN","ELSE","END","CAST","RETURNING","CONFLICT","DO","NOTHING","WINDOW","OVER",
      "PARTITION","ASC","DESC","NULLS","FIRST","LAST","FOR","BEGIN","DECLARE","IF","ELSIF","WHILE",
      "LOOP","RETURN","RETURNS","LANGUAGE","CREATE","REPLACE","ALTER","DROP","TABLE","VIEW",
      "MATERIALIZED","FUNCTION","PROCEDURE","TRIGGER","EVENT","TEMP","TEMPORARY","CONSTRAINT","BEFORE",
      "AFTER","INSTEAD","OF","EACH","ROW","STATEMENT","EXECUTE","DEFINER","INDEX","QUALIFY","COALESCE",
      "COUNT","SUM","AVG","MIN","MAX","LOWER","UPPER","TRIM","CONCAT","SUBSTR","SUBSTRING","NOW",
      "CURRENT_TIMESTAMP","CURRENT_DATE","DEFAULT","PRIMARY","FOREIGN","KEY","REFERENCES","CHECK",
      "UNIQUE","COLLATE","ESCAPE","ANY","SOME","ONLY","ROWS","RANGE","UNBOUNDED","PRECEDING","FOLLOWING"};
  return kKw.find(u) != kKw.end();
}
bool isIdentTok(const Token &t) noexcept { return t.kind == TokenKind::Word || t.kind == TokenKind::Identifier; }
bool isSym(const Token &t, std::string_view v) noexcept { return t.kind == TokenKind::Symbol && t.value == v; }
bool isWord(const Token &t, std::string_view u) noexcept { return t.kind == TokenKind::Word && upperAscii(t.value) == u; }
bool isAnyWord(const Token &t, std::initializer_list<std::string_view> ws) noexcept {
  if (t.kind != TokenKind::Word) return false;
  const std::string u = upperAscii(t.value);
  for (auto w : ws) if (u == w) return true;
  return false;
}

struct TableBinding { std::string schema, table, alias; };
struct QualifiedName { std::string schema, name; SourceRange lastRange{}; bool lastQuoted = false; std::size_t next = 0; };
using CteMap = std::unordered_map<std::string, std::vector<std::pair<std::string, LineageColumnKey>>>;

bool readQualified(const std::vector<Token> &toks, const std::vector<std::size_t> &act,
                   std::size_t pos, QualifiedName &out) {
  if (pos >= act.size() || !isIdentTok(toks[act[pos]])) return false;
  std::vector<const Token *> parts{&toks[act[pos]]};
  std::size_t cur = pos + 1;
  while (cur + 1 < act.size() && isSym(toks[act[cur]], ".") && isIdentTok(toks[act[cur + 1]])) {
    parts.push_back(&toks[act[cur + 1]]); cur += 2;
  }
  out = {parts.size() >= 2 ? stripQuotes(parts[parts.size() - 2]->value) : std::string{},
         stripQuotes(parts.back()->value), parts.back()->range, parts.back()->kind == TokenKind::Identifier, cur};
  return true;
}
std::size_t readOptionalAlias(const std::vector<Token> &toks, const std::vector<std::size_t> &act,
                              std::size_t p, std::size_t end, std::string &aliasOut) {
  if (p < end && isWord(toks[act[p]], "AS")) ++p;
  if (p < end && isIdentTok(toks[act[p]]) &&
      !isAnyWord(toks[act[p]], {"WHERE","GROUP","HAVING","ORDER","LIMIT","OFFSET","FETCH","UNION",
                                "INTERSECT","EXCEPT","SET","VALUES","RETURNING","WINDOW","QUALIFY",
                                "INTO","FOR","ON","USING","JOIN","INNER","LEFT","RIGHT","FULL",
                                "OUTER","CROSS","NATURAL","AND","OR"})) {
    aliasOut = stripQuotes(toks[act[p++]].value);
  }
  return p;
}
std::size_t matchParen(const std::vector<Token> &toks, const std::vector<std::size_t> &act, std::size_t open) {
  for (std::size_t i = open, d = 0; i < act.size(); ++i) {
    if (isSym(toks[act[i]], "(")) ++d;
    else if (isSym(toks[act[i]], ")") && --d == 0) return i;
  }
  return act.size();
}
bool extractDollarBody(std::string_view raw, std::string_view &delim, std::string_view &body) {
  if (raw.size() < 4 || raw.front() != '$') return false;
  const std::size_t s = raw.find('$', 1);
  if (s == std::string_view::npos) return false;
  delim = raw.substr(0, s + 1);
  if (raw.size() < delim.size() * 2 || raw.substr(raw.size() - delim.size()) != delim) return false;
  body = raw.substr(delim.size(), raw.size() - delim.size() * 2);
  return true;
}

struct ExtractContext {
  std::string uri;
  LineageSourceKind sourceKind = LineageSourceKind::GitSqlFile;
  Dialect dialect{};
  std::string_view source;
  std::size_t baseOffset = 0;
  std::string activeSchema, activeName, trigSchema, trigTable;
  std::vector<PersistentLineageEdge> *edges = nullptr;
  std::vector<WorkspaceReferenceHit> *refs = nullptr;
  std::string *defSchema = nullptr, *defName = nullptr;
};

void pushRef(ExtractContext &ctx, WorkspaceRefRole role, SourceRange r,
             const std::string &obj, const std::string &col, bool quoted) {
  if (obj.empty() || r.end <= r.begin) return;
  const SourceRange abs{r.begin + ctx.baseOffset, r.end + ctx.baseOffset};
  for (const auto &e : *ctx.refs)
    if (e.range.begin == abs.begin && e.range.end == abs.end && sameName(e.objectName, obj) &&
        ((e.columnName.empty() && col.empty()) || sameName(e.columnName, col))) return;
  ctx.refs->push_back({ctx.uri, toDocKind(ctx.sourceKind), role, abs, obj, col, lineSnippet(ctx.source, r.begin), quoted});
}
void pushEdge(ExtractContext &ctx, const LineageColumnKey &from, const LineageColumnKey &to,
              const std::string &xf, SourceRange r) {
  if (from.objectName.empty() || from.columnName.empty() || to.objectName.empty() ||
      to.columnName.empty() || from.columnName == "*" || to.columnName == "*") return;
  const SourceRange abs{r.begin + ctx.baseOffset, r.end + ctx.baseOffset};
  for (const auto &e : *ctx.edges)
    if (keysMatch(e.from, from) && keysMatch(e.to, to) && e.range.begin == abs.begin && e.range.end == abs.end) return;
  ctx.edges->push_back({from, to, ctx.uri, ctx.sourceKind, xf.substr(0, std::min(xf.size(), kMaxSnippet)), abs});
}
const TableBinding *resolveAlias(const std::vector<TableBinding> &bs, std::string_view q) {
  for (const auto &b : bs) if (!b.alias.empty() && sameName(b.alias, q)) return &b;
  for (const auto &b : bs) if (sameName(b.table, q)) return &b;
  return nullptr;
}

void collectColRefs(ExtractContext &ctx, const std::vector<Token> &toks,
                    const std::vector<std::size_t> &act, std::size_t beg, std::size_t end,
                    const std::vector<TableBinding> &bs, WorkspaceRefRole role,
                    std::vector<std::pair<LineageColumnKey, SourceRange>> *out = nullptr) {
  for (std::size_t i = beg; i < end && i < act.size(); ++i) {
    const Token &tk = toks[act[i]];
    if (isWord(tk, "AS")) { ++i; continue; }
    if (!isIdentTok(tk) || (i + 1 < end && isSym(toks[act[i + 1]], "("))) continue;
    if (i + 2 < end && isSym(toks[act[i + 1]], ".") && isIdentTok(toks[act[i + 2]])) {
      std::size_t d = i;
      while (d + 2 < end && isSym(toks[act[d + 1]], ".") && isIdentTok(toks[act[d + 2]])) d += 2;
      const Token &colTk = toks[act[d]];
      const std::string col = stripQuotes(colTk.value), qual = stripQuotes(toks[act[d - 2]].value);
      const std::string qUp = upperAscii(qual);
      std::string oSch, oTbl;
      if ((qUp == "NEW" || qUp == "OLD") && !ctx.trigTable.empty()) { oSch = ctx.trigSchema; oTbl = ctx.trigTable; }
      else if (const auto *b = resolveAlias(bs, qual)) { oSch = b->schema; oTbl = b->table; }
      else {
        oTbl = qual;
        if (d >= 4 && isSym(toks[act[d - 3]], ".") && isIdentTok(toks[act[d - 4]]))
          oSch = stripQuotes(toks[act[d - 4]].value);
      }
      if (!oTbl.empty() && !col.empty() && col != "*") {
        pushRef(ctx, role, colTk.range, oTbl, col, colTk.kind == TokenKind::Identifier);
        if (out) out->push_back({{oSch, oTbl, col}, colTk.range});
      }
      i = d;
    } else if (!(tk.kind == TokenKind::Word && isSqlKw(upperAscii(tk.value)))) {
      const std::string col = stripQuotes(tk.value);
      if (col.empty()) continue;
      if (bs.size() == 1) {
        pushRef(ctx, role, tk.range, bs[0].table, col, tk.kind == TokenKind::Identifier);
        if (out) out->push_back({{bs[0].schema, bs[0].table, col}, tk.range});
      } else if (bs.empty() && !ctx.trigTable.empty()) {
        pushRef(ctx, role, tk.range, ctx.trigTable, col, tk.kind == TokenKind::Identifier);
        if (out) out->push_back({{ctx.trigSchema, ctx.trigTable, col}, tk.range});
      }
    }
  }
}

void analyzeStmt(ExtractContext &ctx, const std::vector<Token> &toks,
                 const std::vector<std::size_t> &act, const std::string &vSch = {},
                 const std::string &vName = {}, const std::vector<std::string> &vCols = {});

void analyzeSelect(ExtractContext &ctx, const std::vector<Token> &toks,
                   const std::vector<std::size_t> &act, std::size_t selPos, std::size_t end,
                   const std::string &tSch, const std::string &tName,
                   const std::vector<std::string> &outCols, const CteMap &ctes) {
  std::size_t itStart = selPos + 1;
  if (itStart < end && isAnyWord(toks[act[itStart]], {"DISTINCT", "ALL"})) ++itStart;
  std::size_t fromPos = end;
  for (std::size_t i = itStart, d = 0; i < end; ++i) {
    if (isSym(toks[act[i]], "(")) ++d;
    else if (isSym(toks[act[i]], ")") && d > 0) --d;
    else if (d == 0 && isWord(toks[act[i]], "FROM")) { fromPos = i; break; }
  }
  std::vector<TableBinding> bs;
  std::vector<std::pair<std::size_t, std::size_t>> onRanges;
  std::size_t postFrom = end;
  for (std::size_t i = (fromPos < end ? fromPos + 1 : end); i < end; ++i) {
    const Token &tk = toks[act[i]];
    if (isSym(tk, "(")) {
      const std::size_t c = matchParen(toks, act, i);
      if (i + 1 < c && isWord(toks[act[i + 1]], "SELECT")) analyzeSelect(ctx, toks, act, i + 1, c, {}, {}, {}, ctes);
      i = c; continue;
    }
    if (isAnyWord(tk, {"WHERE","GROUP","HAVING","ORDER","LIMIT","OFFSET","UNION","INTERSECT",
                       "EXCEPT","WINDOW","QUALIFY","RETURNING","AND","OR"})) { postFrom = i; break; }
    if (isWord(tk, "ON")) {
      std::size_t oe = i + 1;
      for (int od = 0; oe < end; ++oe) {
        const Token &ot = toks[act[oe]];
        if (isSym(ot, "(")) ++od;
        else if (isSym(ot, ")")) od = std::max(0, od - 1);
        else if (od == 0 && (isSym(ot, ",") || isAnyWord(ot, {"JOIN","INNER","LEFT","RIGHT","FULL",
                             "CROSS","WHERE","GROUP","HAVING","ORDER","LIMIT","UNION","QUALIFY"}))) break;
      }
      if (oe > i + 1) onRanges.push_back({i + 1, oe});
      i = oe - 1; continue;
    }
    QualifiedName qn;
    if (!(i == fromPos + 1 || isSym(toks[act[i - 1]], ",") || isWord(toks[act[i - 1]], "JOIN")) ||
        !readQualified(toks, act, i, qn) || (qn.schema.empty() && isSqlKw(upperAscii(qn.name)))) continue;
    TableBinding b{qn.schema, qn.name, {}};
    const std::size_t a = readOptionalAlias(toks, act, qn.next, end, b.alias);
    pushRef(ctx, WorkspaceRefRole::Read, qn.lastRange, b.table, {}, qn.lastQuoted);
    bs.push_back(std::move(b)); i = a - 1;
  }

  std::vector<std::pair<std::size_t, std::size_t>> items;
  std::size_t is = itStart;
  for (std::size_t i = itStart, d = 0; i < fromPos; ++i) {
    if (isSym(toks[act[i]], "(")) ++d;
    else if (isSym(toks[act[i]], ")") && d > 0) --d;
    else if (d == 0 && isSym(toks[act[i]], ",")) { if (i > is) items.push_back({is, i}); is = i + 1; }
  }
  if (fromPos > is) items.push_back({is, fromPos});

  const WorkspaceRefRole colRole =
      (ctx.sourceKind == LineageSourceKind::DatabaseView || ctx.sourceKind == LineageSourceKind::MaterializedView)
          ? WorkspaceRefRole::ViewDependency : WorkspaceRefRole::Read;
  const std::string eSch = !tSch.empty() ? tSch : ctx.activeSchema;
  const std::string eName = !tName.empty() ? tName : ctx.activeName;

  for (std::size_t idx = 0; idx < items.size(); ++idx) {
    const auto [bPos, ePos] = items[idx];
    std::vector<std::pair<LineageColumnKey, SourceRange>> found;
    collectColRefs(ctx, toks, act, bPos, ePos, bs, colRole, &found);
    std::string outCol, xf = "direct";
    if (idx < outCols.size() && !outCols[idx].empty()) outCol = outCols[idx];
    else if (ePos >= bPos + 2 && isWord(toks[act[ePos - 2]], "AS") && isIdentTok(toks[act[ePos - 1]])) {
      outCol = stripQuotes(toks[act[ePos - 1]].value); xf = "alias";
    } else if (isIdentTok(toks[act[ePos - 1]]) && !isSqlKw(upperAscii(toks[act[ePos - 1]].value)))
      outCol = stripQuotes(toks[act[ePos - 1]].value);
    if (ePos - bPos > 3 || found.size() > 1) {
      const std::size_t rb = toks[act[bPos]].range.begin, re = toks[act[ePos - 1]].range.end;
      if (re > rb && re <= ctx.source.size()) xf = "expr: " + std::string(ctx.source.substr(rb, std::min<std::size_t>(re - rb, 80)));
    }
    if (!eName.empty()) {
      for (const auto &[sk, sr] : found) {
        const std::string dc = outCol.empty() ? sk.columnName : outCol;
        if (auto it = ctes.find(normIdent(sk.objectName)); it != ctes.end())
          for (const auto &[ca, co] : it->second) if (sameName(ca, sk.columnName)) pushEdge(ctx, co, {eSch, eName, dc}, xf, sr);
        pushEdge(ctx, sk, {eSch, eName, dc}, xf, sr);
      }
    }
  }
  std::vector<std::pair<LineageColumnKey, SourceRange>> clauseCols;
  auto *ccPtr = eName.empty() ? nullptr : &clauseCols;
  for (const auto &[ob, oe] : onRanges) collectColRefs(ctx, toks, act, ob, oe, bs, colRole, ccPtr);
  if (postFrom < end) collectColRefs(ctx, toks, act, postFrom, end, bs, colRole, ccPtr);
  if (!eName.empty() && (ctx.sourceKind == LineageSourceKind::DatabaseRoutine ||
                         ctx.sourceKind == LineageSourceKind::DatabaseTrigger ||
                         ctx.sourceKind == LineageSourceKind::DatabaseEvent)) {
    for (const auto &[sk, sr] : clauseCols) pushEdge(ctx, sk, {eSch, eName, sk.columnName}, "routine_ref", sr);
  }
}

void analyzeStmt(ExtractContext &ctx, const std::vector<Token> &toks,
                 const std::vector<std::size_t> &act, const std::string &vSch,
                 const std::string &vName, const std::vector<std::string> &vCols) {
  if (act.empty()) return;
  if (isWord(toks[act[0]], "CREATE")) {
    std::size_t i = 1; bool isMat = false;
    while (i < act.size() && toks[act[i]].kind == TokenKind::Word) {
      const std::string u = upperAscii(toks[act[i]].value);
      if (u == "OR" && i + 1 < act.size() && isWord(toks[act[i + 1]], "REPLACE")) i += 2;
      else if (u == "MATERIALIZED") { isMat = true; ++i; }
      else if (u == "TEMP" || u == "TEMPORARY" || u == "CONSTRAINT" || u == "RECURSIVE" || u.rfind("DEFINER", 0) == 0) ++i;
      else break;
    }
    if (i >= act.size()) return;
    const std::string ku = upperAscii(toks[act[i++]].value);
    if (i + 2 < act.size() && isWord(toks[act[i]], "IF") && isWord(toks[act[i + 1]], "NOT")) i += 3;
    QualifiedName qn;
    if (ku == "VIEW" && readQualified(toks, act, i, qn)) {
      if (ctx.defName && ctx.defName->empty()) { *ctx.defSchema = qn.schema; *ctx.defName = qn.name; }
      if (isMat) ctx.sourceKind = LineageSourceKind::MaterializedView;
      i = qn.next; std::vector<std::string> oc;
      if (i < act.size() && isSym(toks[act[i]], "(")) {
        const std::size_t c = matchParen(toks, act, i);
        for (std::size_t p = i + 1; p < c; ++p) if (isIdentTok(toks[act[p]])) oc.push_back(stripQuotes(toks[act[p]].value));
        i = (c < act.size()) ? c + 1 : act.size();
      }
      for (; i < act.size(); ++i) if (isWord(toks[act[i]], "AS") && i + 1 < act.size()) {
        analyzeStmt(ctx, toks, {act.begin() + static_cast<std::ptrdiff_t>(i + 1), act.end()}, qn.schema, qn.name, oc); break;
      }
      return;
    }
    if (ku == "FUNCTION" || ku == "PROCEDURE" || ku == "TRIGGER" || ku == "EVENT") {
      if (readQualified(toks, act, i, qn)) {
        if (ctx.defName && ctx.defName->empty()) { *ctx.defSchema = qn.schema; *ctx.defName = qn.name; }
        ctx.activeSchema = qn.schema; ctx.activeName = qn.name; i = qn.next;
      }
      if (ku == "TRIGGER") {
        for (std::size_t j = i; j < act.size(); ++j) if (isWord(toks[act[j]], "ON")) {
          if (QualifiedName tbl; readQualified(toks, act, j + 1, tbl)) {
            ctx.trigSchema = tbl.schema; ctx.trigTable = tbl.name;
            pushRef(ctx, WorkspaceRefRole::DdlDefinition, tbl.lastRange, tbl.name, {}, tbl.lastQuoted);
          }
          break;
        }
      }
      for (std::size_t j = i; j < act.size(); ++j) if (isAnyWord(toks[act[j]], {"BEGIN", "DO"})) {
        const std::size_t bs = j + 1; std::size_t be = act.size();
        if (isWord(toks[act[j]], "BEGIN")) for (std::size_t k = act.size(); k > bs; --k) if (isWord(toks[act[k - 1]], "END")) { be = k - 1; break; }
        for (std::size_t ss = bs, k = bs; k <= be; ++k) if (k == be || isSym(toks[act[k]], ";")) {
          if (k > ss) analyzeStmt(ctx, toks, {act.begin() + static_cast<std::ptrdiff_t>(ss), act.begin() + static_cast<std::ptrdiff_t>(k)});
          ss = k + 1;
        }
        break;
      }
      return;
    }
  }

  CteMap ctes; std::size_t sp = 0;
  if (isWord(toks[act[0]], "WITH")) {
    std::size_t p = (act.size() > 1 && isWord(toks[act[1]], "RECURSIVE")) ? 2 : 1;
    while (p < act.size() && isIdentTok(toks[act[p]])) {
      const std::string cn = stripQuotes(toks[act[p++]].value);
      if (p < act.size() && isSym(toks[act[p]], "(")) p = matchParen(toks, act, p) + 1;
      if (p < act.size() && isWord(toks[act[p]], "AS")) ++p;
      if (p < act.size() && isSym(toks[act[p]], "(")) {
        const std::size_t c = matchParen(toks, act, p);
        if (p + 1 < c && isWord(toks[act[p + 1]], "SELECT")) {
          const std::size_t eb = ctx.edges->size();
          analyzeSelect(ctx, toks, act, p + 1, c, {}, cn, {}, ctes);
          for (std::size_t ei = eb; ei < ctx.edges->size(); ++ei)
            if (sameName((*ctx.edges)[ei].to.objectName, cn))
              ctes[normIdent(cn)].push_back({(*ctx.edges)[ei].to.columnName, (*ctx.edges)[ei].from});
        }
        p = (c < act.size()) ? c + 1 : act.size();
      }
      if (p < act.size() && isSym(toks[act[p]], ",")) ++p; else break;
    }
    sp = p;
  }
  if (sp >= act.size()) return;
  if (isWord(toks[act[sp]], "SELECT")) { analyzeSelect(ctx, toks, act, sp, act.size(), vSch, vName, vCols, ctes); return; }

  QualifiedName tgt;
  if (isWord(toks[act[sp]], "INSERT")) {
    std::size_t p = sp + 1 + (sp + 1 < act.size() && isWord(toks[act[sp + 1]], "INTO") ? 1 : 0);
    if (!readQualified(toks, act, p, tgt)) return;
    pushRef(ctx, WorkspaceRefRole::Write, tgt.lastRange, tgt.name, {}, tgt.lastQuoted);
    p = tgt.next; std::vector<std::string> tc;
    if (p < act.size() && isSym(toks[act[p]], "(")) {
      const std::size_t c = matchParen(toks, act, p);
      for (std::size_t k = p + 1; k < c; ++k) if (isIdentTok(toks[act[k]])) {
        tc.push_back(stripQuotes(toks[act[k]].value));
        pushRef(ctx, WorkspaceRefRole::Write, toks[act[k]].range, tgt.name, tc.back(), toks[act[k]].kind == TokenKind::Identifier);
      }
      p = (c < act.size()) ? c + 1 : act.size();
    }
    for (std::size_t i = p; i < act.size(); ++i)
      if (isWord(toks[act[i]], "SELECT")) { analyzeSelect(ctx, toks, act, i, act.size(), tgt.schema, tgt.name, tc, ctes); return; }
  } else if (isWord(toks[act[sp]], "UPDATE") && readQualified(toks, act, sp + 1, tgt)) {
    pushRef(ctx, WorkspaceRefRole::Write, tgt.lastRange, tgt.name, {}, tgt.lastQuoted);
    TableBinding tb{tgt.schema, tgt.name, {}}; std::size_t p = readOptionalAlias(toks, act, tgt.next, act.size(), tb.alias);
    std::vector<TableBinding> bs{tb}; std::size_t setP = act.size();
    for (std::size_t i = p; i < act.size(); ++i) if (isWord(toks[act[i]], "SET")) { setP = i; break; }
    for (std::size_t i = setP + 1; i < act.size(); ++i) if (isWord(toks[act[i]], "FROM")) {
      if (QualifiedName src; readQualified(toks, act, i + 1, src)) {
        TableBinding sb{src.schema, src.name, {}}; readOptionalAlias(toks, act, src.next, act.size(), sb.alias);
        bs.push_back(std::move(sb));
      }
      break;
    }
    if (setP < act.size()) {
      std::size_t setE = act.size();
      for (std::size_t i = setP + 1; i < act.size(); ++i)
        if (isAnyWord(toks[act[i]], {"FROM","WHERE","RETURNING"})) { setE = i; break; }
      if (bs.size() > 1) for (std::size_t i = setP + 1; i + 1 < setE; ++i)
        if ((i == setP + 1 || isSym(toks[act[i - 1]], ",")) && isIdentTok(toks[act[i]]) && isSym(toks[act[i + 1]], "="))
          if (const std::string lc = stripQuotes(toks[act[i]].value); !lc.empty() && !isSqlKw(upperAscii(lc)))
            pushRef(ctx, WorkspaceRefRole::Write, toks[act[i]].range, tgt.name, lc, toks[act[i]].kind == TokenKind::Identifier);
      collectColRefs(ctx, toks, act, setP + 1, setE, bs, WorkspaceRefRole::Write);
      if (setE < act.size()) collectColRefs(ctx, toks, act, setE + 1, act.size(), bs, WorkspaceRefRole::Read);
    }
  } else if (isWord(toks[act[sp]], "DELETE")) {
    const std::size_t p = sp + 1 + (sp + 1 < act.size() && isWord(toks[act[sp + 1]], "FROM") ? 1 : 0);
    if (!readQualified(toks, act, p, tgt)) return;
    pushRef(ctx, WorkspaceRefRole::Write, tgt.lastRange, tgt.name, {}, tgt.lastQuoted);
    TableBinding tb{tgt.schema, tgt.name, {}};
    collectColRefs(ctx, toks, act, readOptionalAlias(toks, act, tgt.next, act.size(), tb.alias), act.size(), {tb}, WorkspaceRefRole::Read);
  }
}

void indexSqlText(ExtractContext &ctx, std::string_view sql, int depth = 0) {
  if (sql.empty() || depth > 2) return;
  const auto lexed = lexer_bridge::lexForClient(sql, DialectProfile{ctx.dialect, SqlExtension::None});
  std::vector<Token> toks; toks.reserve(lexed.tokens.size());
  using BTK = lexer_bridge::BridgeTokenKind;
  for (const auto &bt : lexed.tokens) {
    const std::string val = (bt.end <= sql.size() && bt.begin <= bt.end) ? std::string(sql.substr(bt.begin, bt.end - bt.begin)) : std::string{};
    const TokenKind tk = bt.kind == BTK::Word ? TokenKind::Word : bt.kind == BTK::Identifier ? TokenKind::Identifier
                       : bt.kind == BTK::Number ? TokenKind::Number : bt.kind == BTK::String ? TokenKind::String
                       : bt.kind == BTK::Comment ? TokenKind::Comment : TokenKind::Symbol;
    Token t; t.kind = tk; t.value = val; t.range = {bt.begin, bt.end}; toks.push_back(std::move(t));
  }
  std::vector<std::size_t> act;
  for (std::size_t i = 0; i < toks.size(); ++i)
    if (toks[i].kind != TokenKind::Comment && toks[i].kind != TokenKind::End) act.push_back(i);
  for (std::size_t i = 0, ss = 0, pd = 0, bd = 0; i <= act.size(); ++i) {
    bool split = (i == act.size());
    if (!split) {
      const Token &tk = toks[act[i]];
      if (isSym(tk, "(")) ++pd;
      else if (isSym(tk, ")") && pd > 0) --pd;
      else if (isWord(tk, "BEGIN")) ++bd;
      else if (isWord(tk, "END") && bd > 0) --bd;
      else if (isSym(tk, ";") && pd == 0 && bd == 0) split = true;
    }
    if (!split) continue;
    if (i > ss) {
      std::vector<std::size_t> stmt(act.begin() + static_cast<std::ptrdiff_t>(ss), act.begin() + static_cast<std::ptrdiff_t>(i));
      ExtractContext sc = ctx;
      analyzeStmt(sc, toks, stmt);
      if (sc.sourceKind == LineageSourceKind::MaterializedView) ctx.sourceKind = LineageSourceKind::MaterializedView;
      if (depth < 2) {
        const std::size_t sb = toks[stmt.front()].range.begin, se = toks[stmt.back()].range.end;
        for (const auto &tk : toks) {
          if (tk.kind != TokenKind::String || tk.range.begin < sb || tk.range.end > se || tk.range.end <= tk.range.begin || tk.range.end > sql.size()) continue;
          std::string_view delim, body;
          if (!extractDollarBody(sql.substr(tk.range.begin, tk.range.end - tk.range.begin), delim, body)) continue;
          ExtractContext sub = sc; sub.source = body; sub.baseOffset = ctx.baseOffset + tk.range.begin + delim.size();
          indexSqlText(sub, body, depth + 1);
        }
      }
    }
    ss = i + 1;
  }
}

std::string uriToLocalPath(std::string_view uri) {
  constexpr std::string_view kP = "file://";
  if (uri.compare(0, kP.size(), kP) != 0)
    return uri.find("://") == std::string_view::npos ? std::string(uri) : std::string{};
  std::string_view r = uri.substr(kP.size());
  if (r.size() >= 3 && r[0] == '/' && std::isalpha(static_cast<unsigned char>(r[1])) && r[2] == ':') r.remove_prefix(1);
  auto hx = [](char c) { return (c >= '0' && c <= '9') ? c - '0' : (c >= 'a' && c <= 'f') ? c - 'a' + 10 : (c >= 'A' && c <= 'F') ? c - 'A' + 10 : -1; };
  std::string dec; dec.reserve(r.size());
  for (std::size_t i = 0; i < r.size(); ++i) {
    if (r[i] == '%' && i + 2 < r.size() && hx(r[i + 1]) >= 0 && hx(r[i + 2]) >= 0) {
      dec.push_back(static_cast<char>((hx(r[i + 1]) << 4) | hx(r[i + 2]))); i += 2;
    } else dec.push_back(r[i]);
  }
  return dec;
}
std::string localPathToUri(const std::string &path) {
  std::string n = path; std::replace(n.begin(), n.end(), '\\', '/');
  return n.empty() ? std::string{} : (n.front() == '/' ? "file://" + n : "file:///" + n);
}
bool isSkippedDir(const std::string &n) {
  const std::string l = lowerAscii(n);
  return l == ".git" || l == "build" || l == "node_modules" || l == "_deps" || l == "dist";
}
bool isMigrationPath(const std::string &path) {
  const std::string l = lowerAscii(path);
  if (l.find("migration") != std::string::npos || l.find("flyway") != std::string::npos || l.find("liquibase") != std::string::npos) return true;
  const std::size_t s = l.find_last_of("/\\");
  const std::string b = (s == std::string::npos) ? l : l.substr(s + 1);
  if (b.size() < 4 || b[0] != 'v' || !std::isdigit(static_cast<unsigned char>(b[1]))) return false;
  std::size_t p = 2; while (p < b.size() && std::isdigit(static_cast<unsigned char>(b[p]))) ++p;
  return p + 1 < b.size() && b[p] == '_' && b[p + 1] == '_';
}
bool looksLikeMapperXml(std::string_view c) {
  const std::string l = lowerAscii(c.substr(0, std::min<std::size_t>(c.size(), 8192)));
  return l.find("<mapper") != std::string::npos || (l.find("id=") != std::string::npos &&
         (l.find("<select") != std::string::npos || l.find("<insert") != std::string::npos ||
          l.find("<update") != std::string::npos || l.find("<delete") != std::string::npos));
}
bool writeFileAtomic(const std::string &target, const std::string &data, std::string *err) {
  const std::string tmp = target + ".tmp";
  {
    std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
    if (!out) { if (err) *err = "Failed to open temp file: " + tmp; return false; }
    out.write(data.data(), static_cast<std::streamsize>(data.size())); out.flush();
    if (!out.good()) { if (err) *err = "Failed to write temp file: " + tmp; return false; }
  }
#if defined(_WIN32)
  std::remove(target.c_str());
#endif
  if (std::rename(tmp.c_str(), target.c_str()) != 0) {
    std::remove(tmp.c_str()); if (err) *err = "Failed to replace file atomically: " + target; return false;
  }
  return true;
}
bool readFileBounded(const std::string &path, std::size_t maxBytes, std::string &out) {
  std::ifstream in(path, std::ios::binary); if (!in) return false;
  in.seekg(0, std::ios::end); const auto sz = in.tellg();
  if (sz < 0 || static_cast<std::size_t>(sz) > maxBytes) return false;
  in.seekg(0, std::ios::beg); out.resize(static_cast<std::size_t>(sz));
  if (sz > 0) in.read(&out[0], sz);
  return in.good() || in.eof();
}

struct ScannedFile { std::string path; std::int64_t mtimeNs = 0; };
void collectFiles(const std::string &dir, std::size_t d, std::size_t maxD, std::size_t maxF, std::vector<ScannedFile> &out) {
  if (d > maxD || out.size() >= maxF) return;
#ifndef QUESAIL_LINEAGE_NO_STD_FS
  namespace fs = std::filesystem; std::error_code ec;
  for (const auto &ent : fs::directory_iterator(dir, fs::directory_options::skip_permission_denied, ec)) {
    if (ec || out.size() >= maxF) break;
    if (ent.is_directory(ec)) { if (!ec && !isSkippedDir(ent.path().filename().string())) collectFiles(ent.path().string(), d + 1, maxD, maxF, out); continue; }
    if (!ent.is_regular_file(ec) || ec) continue;
    const std::string ext = lowerAscii(ent.path().extension().string());
    if (ext != ".sql" && ext != ".ddl" && ext != ".xml") continue;
    const auto ft = fs::last_write_time(ent.path(), ec);
    out.push_back({ent.path().lexically_normal().string(), ec ? 0 : static_cast<std::int64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(ft.time_since_epoch()).count())});
  }
#else
  if (DIR *dp = opendir(dir.c_str())) {
    while (dirent *ent = readdir(dp)) {
      if (out.size() >= maxF) break;
      const std::string n = ent->d_name; if (n == "." || n == "..") continue;
      const std::string f = dir + "/" + n; struct stat st {};
      if (stat(f.c_str(), &st) != 0) continue;
      if (S_ISDIR(st.st_mode)) { if (!isSkippedDir(n)) collectFiles(f, d + 1, maxD, maxF, out); continue; }
      const std::size_t dot = n.find_last_of('.');
      if (dot != std::string::npos) if (const auto e = lowerAscii(n.substr(dot)); e == ".sql" || e == ".ddl" || e == ".xml")
        out.push_back({f, static_cast<std::int64_t>(st.st_mtime) * 1000000000LL});
    }
    closedir(dp);
  }
#endif
}

} // namespace

LineageColumnKey LineageColumnKey::normalized() const { return {normIdent(schema), normIdent(objectName), normIdent(columnName)}; }
bool LineageColumnKey::equalsNormalized(const LineageColumnKey &o) const {
  return normIdent(schema) == normIdent(o.schema) && normIdent(objectName) == normIdent(o.objectName) && normIdent(columnName) == normIdent(o.columnName);
}
bool LineageColumnKey::operator==(const LineageColumnKey &o) const { return equalsNormalized(o); }
std::size_t LineageColumnKey::hash() const noexcept {
  const auto n = normalized();
  auto mix = [](std::size_t s, std::size_t v) { return s ^ (v + 0x9e3779b97f4a7c15ULL + (s << 6) + (s >> 2)); };
  return mix(mix(std::hash<std::string>{}(n.schema), std::hash<std::string>{}(n.objectName)), std::hash<std::string>{}(n.columnName));
}
std::string LineageColumnKey::format() const { return (schema.empty() ? std::string{} : schema + ".") + objectName + "." + columnName; }
const char *lineageSourceKindName(LineageSourceKind k) noexcept { for (const auto &p : kSourceKindTable) if (p.first == k) return p.second; return "git_sql_file"; }
std::optional<LineageSourceKind> parseLineageSourceKind(std::string_view n) noexcept { const std::string l = lowerAscii(n); for (const auto &p : kSourceKindTable) if (l == p.second) return p.first; return std::nullopt; }
const char *columnSchemaChangeKindName(ColumnSchemaChangeKind k) noexcept { return k == ColumnSchemaChangeKind::Drop ? "drop" : k == ColumnSchemaChangeKind::NarrowTypeOrLength ? "narrow" : "rename"; }
std::optional<ColumnSchemaChangeKind> parseColumnSchemaChangeKind(std::string_view n) noexcept {
  const std::string l = lowerAscii(n);
  return l == "rename" ? std::optional(ColumnSchemaChangeKind::Rename)
       : l == "drop" ? std::optional(ColumnSchemaChangeKind::Drop)
       : (l == "narrow" || l == "narrow_type_or_length") ? std::optional(ColumnSchemaChangeKind::NarrowTypeOrLength) : std::nullopt;
}
std::uint64_t PersistentLineageIndex::computeHash(LineageSourceKind sk, Dialect d, std::string_view c) {
  return fnv1a(fnv1a(fnv1a(14695981039346656037ULL, lineageSourceKindName(sk)), dialectName(d)), c);
}
std::vector<XmlSqlFragment> PersistentLineageIndex::extractSqlFragmentsFromMapperXml(std::string_view xml) {
  std::vector<XmlSqlFragment> out;
  for (std::size_t pos = 0; pos < xml.size(); ) {
    const std::size_t lt = xml.find('<', pos); if (lt == std::string_view::npos) break;
    if (const std::size_t sk = skipXmlTrivia(xml, lt); sk != lt) { pos = sk; continue; }
    if (lt + 1 >= xml.size() || xml[lt + 1] == '/' || xml[lt + 1] == '?' || xml[lt + 1] == '!') { pos = lt + 1; continue; }
    std::size_t ne = lt + 1;
    while (ne < xml.size() && (std::isalnum(static_cast<unsigned char>(xml[ne])) || xml[ne] == '_' || xml[ne] == '-' || xml[ne] == ':')) ++ne;
    const std::string tag = lowerAscii(xml.substr(lt + 1, ne - lt - 1));
    if (tag != "select" && tag != "insert" && tag != "update" && tag != "delete" && tag != "sql") { pos = ne; continue; }
    char q = 0; std::size_t gt = ne;
    for (; gt < xml.size(); ++gt) {
      if (q) { if (xml[gt] == q) q = 0; } else if (xml[gt] == '"' || xml[gt] == '\'') q = xml[gt]; else if (xml[gt] == '>') break;
    }
    if (gt >= xml.size()) break;
    if (gt > ne && xml[gt - 1] == '/') { pos = gt + 1; continue; }
    const std::size_t bStart = gt + 1; const std::string closeNeedle = "</" + tag;
    std::size_t bEnd = std::string_view::npos;
    for (std::size_t s = bStart; s < xml.size(); ) {
      const std::size_t cp = xml.find('<', s); if (cp == std::string_view::npos) break;
      if (const std::size_t sk = skipXmlTrivia(xml, cp); sk != cp) { s = sk; continue; }
      if (cp + closeNeedle.size() <= xml.size() && lowerAscii(xml.substr(cp, closeNeedle.size())) == closeNeedle) {
        std::size_t a = cp + closeNeedle.size();
        while (a < xml.size() && std::isspace(static_cast<unsigned char>(xml[a]))) ++a;
        if (a < xml.size() && xml[a] == '>') { bEnd = cp; pos = a + 1; break; }
      }
      s = cp + 1;
    }
    if (bEnd == std::string_view::npos) { pos = bStart; continue; }
    out.push_back({extractXmlAttr(xml.substr(ne, gt - ne), "id"), tag, bStart, neutralizeMapperBody(xml.substr(bStart, bEnd - bStart))});
  }
  return out;
}

LineageDocumentRecord PersistentLineageIndex::buildRecord(const std::string &uri, LineageSourceKind sk,
    Dialect dialect, std::string_view content, std::int64_t mtimeNs, std::uint64_t hash, std::size_t *xmlCount) {
  LineageDocumentRecord rec{uri, sk, dialect, hash, mtimeNs, {}, {}, {}, {}};
  if (xmlCount) *xmlCount = 0;
  if (sk == LineageSourceKind::MyBatisMapperXml) {
    const auto frags = extractSqlFragmentsFromMapperXml(content);
    if (xmlCount) *xmlCount = frags.size();
    for (const auto &f : frags) {
      ExtractContext ctx{uri, sk, dialect, f.normalizedSql, f.bodyOffset, {}, {}, {}, {}, &rec.edges, &rec.references, &rec.definedObjectSchema, &rec.definedObjectName};
      indexSqlText(ctx, f.normalizedSql);
    }
  } else {
    ExtractContext ctx{uri, sk, dialect, content, 0, {}, {}, {}, {}, &rec.edges, &rec.references, &rec.definedObjectSchema, &rec.definedObjectName};
    indexSqlText(ctx, content);
    rec.sourceKind = ctx.sourceKind;
  }
  return rec;
}

bool PersistentLineageIndex::upsertDocument(const std::string &uri, LineageSourceKind sk, Dialect dialect, std::string_view content, std::int64_t mtimeNs) {
  if (uri.empty()) return false;
  const std::uint64_t h = computeHash(sk, dialect, content);
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (auto it = docs_.find(uri); it != docs_.end() && it->second.contentHash == h) {
      if (mtimeNs != 0) it->second.mtimeNs = mtimeNs;
      return false;
    }
  }
  auto rec = buildRecord(uri, sk, dialect, content, mtimeNs, h);
  std::lock_guard<std::mutex> lock(mutex_);
  docs_[uri] = std::move(rec); return true;
}
bool PersistentLineageIndex::removeDocument(std::string_view uri) { std::lock_guard<std::mutex> lock(mutex_); return docs_.erase(std::string(uri)) > 0; }
void PersistentLineageIndex::clear() { std::lock_guard<std::mutex> lock(mutex_); docs_.clear(); }
LineageScanStats PersistentLineageIndex::scanDirectoryIncremental(const std::string &rootDir, Dialect defaultDialect, const WorkspaceScanOptions &opt) {
  LineageScanStats stats; if (rootDir.empty()) return stats;
  std::vector<ScannedFile> files;
  collectFiles(rootDir, 0, opt.maxDepth ? opt.maxDepth : 8, opt.maxFiles ? opt.maxFiles : 512, files);
  std::sort(files.begin(), files.end(), [](const auto &a, const auto &b) { return a.path < b.path; });
  const std::size_t maxBytes = opt.maxFileBytes ? opt.maxFileBytes : (512 * 1024);
  for (const auto &sf : files) {
    const std::string uri = localPathToUri(sf.path); if (uri.empty()) continue;
    ++stats.scannedFiles;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      if (auto it = docs_.find(uri); it != docs_.end() && sf.mtimeNs != 0 && it->second.mtimeNs == sf.mtimeNs) { ++stats.skippedUnchanged; continue; }
    }
    std::string content; if (!readFileBounded(sf.path, maxBytes, content)) continue;
    const std::string lp = lowerAscii(sf.path);
    LineageSourceKind kind = LineageSourceKind::GitSqlFile;
    if (lp.size() >= 4 && lp.compare(lp.size() - 4, 4, ".xml") == 0) {
      if (!looksLikeMapperXml(content)) continue;
      kind = LineageSourceKind::MyBatisMapperXml;
    } else if (isMigrationPath(sf.path)) kind = LineageSourceKind::MigrationSql;
    const std::uint64_t h = computeHash(kind, defaultDialect, content);
    {
      std::lock_guard<std::mutex> lock(mutex_);
      if (auto it = docs_.find(uri); it != docs_.end() && it->second.contentHash == h) { it->second.mtimeNs = sf.mtimeNs; ++stats.skippedUnchanged; continue; }
    }
    std::size_t xf = 0; auto rec = buildRecord(uri, kind, defaultDialect, content, sf.mtimeNs, h, &xf);
    stats.xmlFragmentsExtracted += xf;
    std::lock_guard<std::mutex> lock(mutex_); docs_[uri] = std::move(rec); ++stats.updatedFiles;
  }
  stats.totalEdges = edgeCount();
  return stats;
}

bool PersistentLineageIndex::saveSnapshot(const std::string &filePath) const {
  if (filePath.empty()) return false;
  std::ostringstream os; os << "QUESAIL_LINEAGE_V1\n";
  {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<const LineageDocumentRecord *> sorted; sorted.reserve(docs_.size());
    for (const auto &kv : docs_) sorted.push_back(&kv.second);
    std::sort(sorted.begin(), sorted.end(), [](const auto *a, const auto *b) { return a->uri < b->uri; });
    for (const auto *r : sorted) {
      os << "D\t" << escapeField(r->uri) << '\t' << lineageSourceKindName(r->sourceKind) << '\t' << dialectName(r->dialect)
         << '\t' << r->contentHash << '\t' << r->mtimeNs << '\t' << escapeField(r->definedObjectSchema) << '\t' << escapeField(r->definedObjectName) << '\n';
      for (const auto &e : r->edges)
        os << "E\t" << escapeField(e.from.schema) << '\t' << escapeField(e.from.objectName) << '\t' << escapeField(e.from.columnName) << '\t' << escapeField(e.to.schema) << '\t' << escapeField(e.to.objectName) << '\t' << escapeField(e.to.columnName) << '\t' << lineageSourceKindName(e.sourceKind) << '\t' << escapeField(e.transform) << '\t' << e.range.begin << '\t' << e.range.end << '\n';
      for (const auto &h : r->references)
        os << "R\t" << static_cast<int>(h.docKind) << '\t' << static_cast<int>(h.role) << '\t' << h.range.begin << '\t' << h.range.end << '\t' << escapeField(h.objectName) << '\t' << escapeField(h.columnName) << '\t' << (h.quoted ? 1 : 0) << '\t' << escapeField(h.previewLine) << '\n';
    }
  }
  return writeFileAtomic(filePath, os.str(), nullptr);
}

bool PersistentLineageIndex::loadSnapshot(const std::string &filePath) {
  std::string raw; if (!readFileBounded(filePath, 64ULL * 1024 * 1024, raw)) return false;
  std::istringstream is(raw); std::string line;
  if (!std::getline(is, line)) return false;
  if (!line.empty() && line.back() == '\r') line.pop_back();
  if (line != "QUESAIL_LINEAGE_V1") return false;
  std::unordered_map<std::string, LineageDocumentRecord> loaded; LineageDocumentRecord *cur = nullptr;
  auto u64 = [](std::string_view v) { return static_cast<std::size_t>(std::strtoull(std::string(v).c_str(), nullptr, 10)); };
  while (std::getline(is, line)) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (line.empty()) continue;
    const auto c = splitTabs(line);
    if (c[0] == "D" && c.size() >= 8) {
      const auto sk = parseLineageSourceKind(c[2]); const auto dl = parseDialect(c[3]); const std::string uri = unescapeField(c[1]);
      if (!sk || !dl || uri.empty()) return false;
      cur = &(loaded[uri] = {uri, *sk, *dl, std::strtoull(std::string(c[4]).c_str(), nullptr, 10), std::strtoll(std::string(c[5]).c_str(), nullptr, 10), {}, {}, unescapeField(c[6]), unescapeField(c[7])});
    } else if (c[0] == "E" && c.size() >= 11 && cur) {
      const auto sk = parseLineageSourceKind(c[7]); if (!sk) return false;
      cur->edges.push_back({{unescapeField(c[1]), unescapeField(c[2]), unescapeField(c[3])}, {unescapeField(c[4]), unescapeField(c[5]), unescapeField(c[6])}, cur->uri, *sk, unescapeField(c[8]), {u64(c[9]), u64(c[10])}});
    } else if (c[0] == "R" && c.size() >= 9 && cur) {
      cur->references.push_back({cur->uri, static_cast<WorkspaceDocKind>(std::atoi(std::string(c[1]).c_str())), static_cast<WorkspaceRefRole>(std::atoi(std::string(c[2]).c_str())), {u64(c[3]), u64(c[4])}, unescapeField(c[5]), unescapeField(c[6]), unescapeField(c[8]), c[7] == "1"});
    }
  }
  std::lock_guard<std::mutex> lock(mutex_); docs_ = std::move(loaded); return true;
}
ColumnImpactGraphReport PersistentLineageIndex::analyzeColumnImpact(
    std::string_view schema, std::string_view table, std::string_view column,
    ColumnSchemaChangeKind changeKind, std::string_view proposedNewName) const {
  ColumnImpactGraphReport rep;
  rep.target = {std::string(schema), std::string(table), std::string(column)};
  rep.changeKind = changeKind; rep.proposedNewName = std::string(proposedNewName);
  rep.renamePlan.oldName = rep.target.columnName; rep.renamePlan.newName = rep.proposedNewName;

  std::lock_guard<std::mutex> lock(mutex_);
  std::vector<const LineageDocumentRecord *> docs; docs.reserve(docs_.size());
  for (const auto &kv : docs_) docs.push_back(&kv.second);
  std::sort(docs.begin(), docs.end(), [](const auto *a, const auto *b) { return a->uri < b->uri; });

  std::unordered_set<std::string> seenUris;
  auto countUri = [&](const std::string &uri, LineageSourceKind sk) {
    if (!seenUris.insert(uri).second) return;
    rep.affectedUris.push_back(uri);
    switch (sk) {
    case LineageSourceKind::DatabaseView: ++rep.viewCount; break; case LineageSourceKind::MaterializedView: ++rep.materializedViewCount; break;
    case LineageSourceKind::DatabaseRoutine: ++rep.routineCount; break; case LineageSourceKind::DatabaseTrigger: ++rep.triggerCount; break;
    case LineageSourceKind::DatabaseEvent: ++rep.eventCount; break; case LineageSourceKind::GitSqlFile: ++rep.repoSqlFileCount; break;
    case LineageSourceKind::MyBatisMapperXml: ++rep.mapperXmlFileCount; break; case LineageSourceKind::MigrationSql: ++rep.migrationFileCount; break;
    case LineageSourceKind::QueryTab: ++rep.queryTabCount; break;
    }
  };

  std::deque<std::pair<LineageColumnKey, std::vector<LineageColumnKey>>> q{{rep.target, {rep.target}}};
  std::unordered_set<LineageColumnKey, LineageColumnKeyHash> visited{rep.target.normalized()};
  std::unordered_map<LineageColumnKey, std::vector<LineageColumnKey>, LineageColumnKeyHash> chains{{rep.target.normalized(), {rep.target}}};
  std::vector<LineageColumnKey> closure{rep.target};
  while (!q.empty()) {
    auto [key, chain] = std::move(q.front()); q.pop_front();
    if (chain.size() > kMaxBfsDepth) continue;
    for (const auto *doc : docs) for (const auto &e : doc->edges) {
      if (!keysMatch(e.from, key)) continue;
      countUri(doc->uri, doc->sourceKind);
      auto next = chain; next.push_back(e.to);
      if (rep.impactPaths.size() < kMaxImpactPaths) rep.impactPaths.push_back({next, doc->uri, doc->sourceKind, e.range, e.transform});
      if (const auto nt = e.to.normalized(); visited.insert(nt).second) {
        chains[nt] = next; closure.push_back(e.to); q.push_back({e.to, std::move(next)});
      }
    }
  }
  for (const auto *doc : docs) {
    bool added = false;
    for (const auto &r : doc->references) if (!r.columnName.empty()) {
      for (const auto &ck : closure) if (sameName(r.objectName, ck.objectName) && sameName(r.columnName, ck.columnName)) {
        countUri(doc->uri, doc->sourceKind);
        if (!added && rep.impactPaths.size() < kMaxImpactPaths) {
          const auto cit = chains.find(ck.normalized());
          rep.impactPaths.push_back({cit != chains.end() ? cit->second : std::vector<LineageColumnKey>{ck}, doc->uri, doc->sourceKind, r.range, r.previewLine});
          added = true;
        }
        break;
      }
    }
  }
  std::sort(rep.affectedUris.begin(), rep.affectedUris.end());
  if (changeKind == ColumnSchemaChangeKind::Rename) {
    const std::string nn(proposedNewName);
    if (nn.empty()) { rep.renamePlan.error = "Proposed new column name is empty."; return rep; }
    for (const auto *doc : docs) {
      std::vector<TextEdit> edits, dedup; const std::string fmt = formatNewIdentifier(doc->dialect, nn);
      for (const auto &r : doc->references) if (!r.columnName.empty() && sameName(r.objectName, table) && sameName(r.columnName, column)) edits.push_back({r.range, fmt});
      std::sort(edits.begin(), edits.end(), [](const auto &a, const auto &b) { return a.range.begin != b.range.begin ? a.range.begin < b.range.begin : a.range.end < b.range.end; });
      for (auto &e : edits) if (dedup.empty() || e.range.begin >= dedup.back().range.end) dedup.push_back(std::move(e));
      if (!dedup.empty()) { rep.renamePlan.totalReplacements += dedup.size(); rep.renamePlan.fileEdits.push_back({doc->uri, doc->dialect, std::move(dedup)}); }
      if (!sameName(column, nn)) for (const auto &r : doc->references) if (!r.columnName.empty() && sameName(r.objectName, table) && sameName(r.columnName, nn)) {
        rep.renamePlan.conflicts.push_back(doc->uri + ": column '" + nn + "' already referenced on '" + std::string(table) + "'"); break;
      }
    }
    rep.renamePlan.ok = !rep.renamePlan.fileEdits.empty();
    if (!rep.renamePlan.ok && rep.renamePlan.error.empty()) rep.renamePlan.error = "No direct column references found for rename.";
  }
  return rep;
}
bool PersistentLineageIndex::applyCrossFileRenamePlan(const WorkspaceRenamePlan &plan, bool dryRun,
    std::vector<std::string> *modifiedOut, std::string *errOut) {
  if (modifiedOut) modifiedOut->clear();
  if (!plan.ok || plan.fileEdits.empty()) { if (errOut) *errOut = plan.error.empty() ? "Rename plan has no edits." : plan.error; return false; }
  if (plan.hasConflicts()) { if (errOut) *errOut = "Rename plan has unresolved conflicts."; return false; }
  std::vector<std::pair<std::string, std::string>> staged;
  for (const auto &fe : plan.fileEdits) {
    const std::string path = uriToLocalPath(fe.uri); if (path.empty()) continue;
    std::string content; if (!readFileBounded(path, 16ULL * 1024 * 1024, content)) { if (errOut) *errOut = "Failed to read file: " + path; return false; }
    auto sorted = fe.edits;
    std::sort(sorted.begin(), sorted.end(), [](const auto &a, const auto &b) { return a.range.begin != b.range.begin ? a.range.begin < b.range.begin : a.range.end < b.range.end; });
    for (std::size_t i = 0; i < sorted.size(); ++i) {
      if (sorted[i].range.begin > sorted[i].range.end || sorted[i].range.end > content.size()) { if (errOut) *errOut = "Edit out of bounds in file: " + path; return false; }
      if (i > 0 && sorted[i].range.begin < sorted[i - 1].range.end) { if (errOut) *errOut = "Overlapping edits detected in file: " + path; return false; }
    }
    std::string patched = content;
    for (std::size_t i = sorted.size(); i > 0; --i) patched.replace(sorted[i - 1].range.begin, sorted[i - 1].range.end - sorted[i - 1].range.begin, sorted[i - 1].replacement);
    if (patched != content) staged.push_back({path, std::move(patched)});
  }
  if (dryRun) { if (modifiedOut) for (const auto &s : staged) modifiedOut->push_back(s.first); return true; }
  for (const auto &s : staged) { if (!writeFileAtomic(s.first, s.second, errOut)) return false; if (modifiedOut) modifiedOut->push_back(s.first); }
  return true;
}
std::size_t PersistentLineageIndex::documentCount() const { std::lock_guard<std::mutex> lock(mutex_); return docs_.size(); }
std::size_t PersistentLineageIndex::edgeCount() const {
  std::lock_guard<std::mutex> lock(mutex_); std::size_t n = 0; for (const auto &kv : docs_) n += kv.second.edges.size(); return n;
}
bool PersistentLineageIndex::hasDocument(std::string_view uri) const { std::lock_guard<std::mutex> lock(mutex_); return docs_.find(std::string(uri)) != docs_.end(); }
std::optional<LineageDocumentRecord> PersistentLineageIndex::getDocument(std::string_view uri) const {
  std::lock_guard<std::mutex> lock(mutex_); auto it = docs_.find(std::string(uri));
  return it == docs_.end() ? std::nullopt : std::optional<LineageDocumentRecord>(it->second);
}

} // namespace quesail::sql::compiler
