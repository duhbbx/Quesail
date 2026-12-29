// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/compiler/procedural_rvsdg.hpp"
#include "quesail/sql/compiler/dialect_routine_traits.hpp"
#include "quesail/sql/compiler/dialect_semantic_traits.hpp"
#include "quesail/sql/compiler/dialect_spec.hpp"
#include <cctype>
#include <sstream>
#include <string>
#include <string_view>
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

bool oracleLike(Role r) noexcept { return r == Role::Oracle || r == Role::Dameng; }
const char *roleLabel(Role r) noexcept {
  switch (r) {
  case Role::Oracle: return "Oracle";
  case Role::Dameng: return "Dameng";
  case Role::Postgres: return "PostgreSQL";
  case Role::SqlServer: return "SQL Server";
  case Role::MySql: return "MySQL";
  case Role::Unknown: break;
  }
  return "Unknown";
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

std::string replaceWord(std::string_view src, std::string_view from, std::string_view to) {
  std::string out;
  out.reserve(src.size() + 16);
  for (std::size_t i = 0; i < src.size();) {
    if (src[i] == '\'') {
      std::size_t j = i + 1;
      while (j < src.size()) {
        if (src[j] == '\'' && j + 1 < src.size() && src[j + 1] == '\'') { j += 2; continue; }
        if (src[j] == '\'') { ++j; break; }
        ++j;
      }
      out.append(src.data() + i, j - i); i = j; continue;
    }
    if (kwAt(src, i, from)) { out.append(to.data(), to.size()); i += from.size(); continue; }
    out.push_back(src[i++]);
  }
  return out;
}

std::string mapTypes(std::string text, Role dst) {
  if (oracleLike(dst)) {
    text = replaceWord(text, "VARCHAR", "VARCHAR2");
    text = replaceWord(text, "NVARCHAR", "NVARCHAR2");
    text = replaceWord(text, "BIGINT", "NUMBER(19)");
    text = replaceWord(text, "INT", "NUMBER(10)");
    text = replaceWord(text, "INTEGER", "NUMBER(10)");
    text = replaceWord(text, "TEXT", "CLOB");
    text = replaceWord(text, "DATETIME2", "TIMESTAMP");
    text = replaceWord(text, "DATETIME", "DATE");
    text = replaceWord(text, "BIT", "NUMBER(1)");
  } else if (dst == Role::Postgres) {
    text = replaceWord(text, "VARCHAR2", "VARCHAR");
    text = replaceWord(text, "NVARCHAR2", "VARCHAR");
    text = replaceWord(text, "NVARCHAR", "VARCHAR");
    text = replaceWord(text, "NUMBER", "NUMERIC");
    text = replaceWord(text, "CLOB", "TEXT");
    text = replaceWord(text, "DATETIME2", "TIMESTAMP");
    text = replaceWord(text, "DATETIME", "TIMESTAMP");
    text = replaceWord(text, "SYSDATE", "CURRENT_TIMESTAMP");
    text = replaceWord(text, "SYSTIMESTAMP", "CURRENT_TIMESTAMP");
  } else if (dst == Role::MySql) {
    text = replaceWord(text, "VARCHAR2", "VARCHAR");
    text = replaceWord(text, "NVARCHAR2", "VARCHAR");
    text = replaceWord(text, "NUMBER", "DECIMAL");
    text = replaceWord(text, "INTEGER", "INT");
    text = replaceWord(text, "CLOB", "LONGTEXT");
    text = replaceWord(text, "DATETIME2", "DATETIME");
    text = replaceWord(text, "BOOLEAN", "TINYINT(1)");
    text = replaceWord(text, "SYSDATE", "NOW()");
    text = replaceWord(text, "SYSTIMESTAMP", "NOW()");
  } else if (dst == Role::SqlServer) {
    text = replaceWord(text, "VARCHAR2", "NVARCHAR");
    text = replaceWord(text, "NUMBER", "DECIMAL");
    text = replaceWord(text, "INTEGER", "INT");
    text = replaceWord(text, "CLOB", "NVARCHAR(MAX)");
    text = replaceWord(text, "TEXT", "NVARCHAR(MAX)");
    text = replaceWord(text, "BOOLEAN", "BIT");
    text = replaceWord(text, "TIMESTAMP", "DATETIME2");
    text = replaceWord(text, "SYSDATE", "GETDATE()");
  }
  return text;
}

std::string mapExcCond(std::string_view raw, Role dst) {
  const std::string u = toUpper(trim(raw));
  if (u == "OTHERS" || u == "SQLEXCEPTION" || u == "SQLWARNING") {
    if (dst == Role::MySql) return "SQLEXCEPTION";
    return "OTHERS";
  }
  if (u.find("NO_DATA_FOUND") != std::string::npos) {
    if (oracleLike(dst)) return "NO_DATA_FOUND";
    if (dst == Role::Postgres) return "NO_DATA_FOUND";
    if (dst == Role::MySql) return "NOT FOUND";
    return "100";
  }
  if (u.find("TOO_MANY_ROWS") != std::string::npos) {
    if (oracleLike(dst) || dst == Role::Postgres) return "TOO_MANY_ROWS";
    if (dst == Role::MySql) return "SQLEXCEPTION";
    return "512";
  }
  if (u.find("DUP_VAL_ON_INDEX") != std::string::npos || u.find("UNIQUE_VIOLATION") != std::string::npos) {
    if (oracleLike(dst)) return "DUP_VAL_ON_INDEX";
    if (dst == Role::Postgres) return "UNIQUE_VIOLATION";
    if (dst == Role::MySql) return "1062";
    return "2627";
  }
  if (u.find("ZERO_DIVIDE") != std::string::npos || u.find("DIVISION_BY_ZERO") != std::string::npos) {
    if (oracleLike(dst)) return "ZERO_DIVIDE";
    if (dst == Role::Postgres) return "DIVISION_BY_ZERO";
    if (dst == Role::MySql) return "1365";
    return "8134";
  }
  if (u.find("NOT FOUND") != std::string::npos) {
    if (dst == Role::MySql) return "NOT FOUND";
    return "NO_DATA_FOUND";
  }
  return trim(raw);
}

std::string ensureSemi(std::string s) {
  s = trim(s);
  if (s.empty()) return {};
  if (s.back() != ';') s.push_back(';');
  return s;
}

std::string varName(std::string_view base, Role dst) {
  std::string s(base);
  if (!s.empty() && s[0] == '@') s.erase(0, 1);
  return (dst == Role::SqlServer) ? ("@" + s) : s;
}

std::string extractStateTarget(std::string_view text) {
  constexpr std::string_view kPrefix = "__RVSDG_GOTO_STATE__:";
  const std::string t = trim(text);
  if (t.compare(0, kPrefix.size(), kPrefix) != 0) return {};
  return trim(t.substr(kPrefix.size()));
}

std::string emitAssign(const std::string &lhs, const std::string &rhs, Role dst) {
  const std::string v = varName(trim(lhs), dst);
  if (oracleLike(dst) || dst == Role::Postgres) return v + " := " + trim(rhs) + ";";
  return "SET " + v + " = " + trim(rhs) + ";";
}

std::string normalizeExpr(std::string expr, Role dst) {
  expr = replaceWord(expr, "SYSDATE", oracleLike(dst) ? "SYSDATE" : (dst == Role::MySql ? "NOW()" : (dst == Role::SqlServer ? "GETDATE()" : "CURRENT_TIMESTAMP")));
  if (dst == Role::MySql || dst == Role::SqlServer) {
    // Strip leading @ only when targeting non-SQL Server; add nothing blindly to columns.
  } else {
    std::string out;
    out.reserve(expr.size());
    for (std::size_t i = 0; i < expr.size(); ++i) {
      if (expr[i] == '@' && i + 1 < expr.size() && (std::isalpha(static_cast<unsigned char>(expr[i + 1])) || expr[i + 1] == '_')) {
        if (i + 1 < expr.size() && expr[i + 1] == '@') { out.push_back(expr[i]); continue; }
        continue;
      }
      out.push_back(expr[i]);
    }
    expr = std::move(out);
  }
  return trim(expr);
}

bool stmtIsSession(const std::string &u) noexcept {
  for (const char *k : {"AUTOCOMMIT", "NOCOUNT", "SEARCH_PATH", "SCHEMA", "ROLE", "TIME ZONE",
                        "TRANSACTION", "LOCAL ", "SQL_MODE", "NAMES ", "ISOLATION"})
    if (u.find(k) != std::string::npos) return true;
  return false;
}

std::string normalizeStmt(std::string_view raw, Role dst, const std::string &curLoopName) {
  std::string s = trim(raw);
  if (s.empty()) return {};
  if (s.back() == ';') s.pop_back();
  s = trim(s);
  if (s.empty()) return {};

  const std::string stTarget = extractStateTarget(s);
  if (!stTarget.empty()) {
    return emitAssign("v_rvsdg_state", stTarget, dst);
  }

  const std::string u = toUpper(s);
  // Safe: never emit raw jump keyword even from an unresolved simple statement.
  if (kwAt(u, 0, "GOTO")) {
    return "/* unstructured jump removed by RVSDG */";
  }

  // NULL; no-op statement
  if (u == "NULL") {
    if (oracleLike(dst) || dst == Role::Postgres) return "NULL;";
    return "/* no-op */";
  }

  // EXIT WHEN <cond>
  if (kwAt(u, 0, "EXIT")) {
    std::size_t p = 4;
    while (p < s.size() && std::isspace(static_cast<unsigned char>(s[p]))) ++p;
    if (kwAt(s, p, "WHEN")) {
      std::string cond = normalizeExpr(s.substr(p + 4), dst);
      if (toUpper(cond).find("%NOTFOUND") != std::string::npos) {
        if (dst == Role::Postgres) cond = "NOT FOUND";
        else if (dst == Role::MySql) cond = "q_done_" + (curLoopName.empty() ? "cur" : curLoopName) + " = 1";
        else if (dst == Role::SqlServer) cond = "@@FETCH_STATUS <> 0";
      }
      if (oracleLike(dst) || dst == Role::Postgres) return "EXIT WHEN " + cond + ";";
      if (dst == Role::MySql) return "IF " + cond + " THEN LEAVE q_rvsdg_loop; END IF;";
      return "IF " + cond + " BREAK;";
    }
    if (oracleLike(dst) || dst == Role::Postgres) return "EXIT;";
    if (dst == Role::MySql) return "LEAVE q_rvsdg_loop;";
    return "BREAK;";
  }

  // DBMS_OUTPUT.PUT_LINE(...)
  if (u.find("DBMS_OUTPUT.PUT_LINE") == 0) {
    const std::size_t lp = s.find('(');
    const std::size_t rp = s.rfind(')');
    const std::string arg = (lp != std::string::npos && rp != std::string::npos && rp > lp)
                                ? normalizeExpr(s.substr(lp + 1, rp - lp - 1), dst)
                                : "''";
    if (oracleLike(dst)) return "DBMS_OUTPUT.PUT_LINE(" + arg + ");";
    if (dst == Role::Postgres) return "RAISE NOTICE '%', " + arg + ";";
    if (dst == Role::MySql) return "SELECT " + arg + ";";
    return "PRINT " + arg + ";";
  }

  // RAISE_APPLICATION_ERROR(code, msg)
  if (kwAt(u, 0, "RAISE_APPLICATION_ERROR")) {
    const std::size_t lp = s.find('('), rp = s.rfind(')');
    if (lp != std::string::npos && rp != std::string::npos && rp > lp) {
      const std::string args = s.substr(lp + 1, rp - lp - 1);
      const std::size_t comma = args.find(',');
      const std::string msg = (comma != std::string::npos) ? normalizeExpr(args.substr(comma + 1), dst) : "'Error'";
      if (oracleLike(dst)) return s + ";";
      if (dst == Role::Postgres) return "RAISE EXCEPTION '%', " + msg + ";";
      if (dst == Role::MySql) return "SIGNAL SQLSTATE '45000' SET MESSAGE_TEXT = " + msg + ";";
      return "THROW 50000, " + msg + ", 1;";
    }
  }

  // FETCH normalization
  if (kwAt(u, 0, "FETCH")) {
    if (dst == Role::SqlServer && u.find(" FROM ") == std::string::npos) {
      const std::string rest = trim(s.substr(5));
      return "FETCH NEXT FROM " + normalizeExpr(rest, dst) + ";";
    }
    return ensureSemi(normalizeExpr(s, dst));
  }

  // Transaction control normalization
  if (kwAt(u, 0, "COMMIT") && dst == Role::SqlServer && u.find("TRAN") == std::string::npos) return "COMMIT TRANSACTION;";
  if (kwAt(u, 0, "ROLLBACK") && dst == Role::SqlServer && u.find("TRAN") == std::string::npos && u.find("TO ") == std::string::npos) return "ROLLBACK TRANSACTION;";
  if (kwAt(u, 0, "ROLLBACK") && u.find("TO") != std::string::npos && dst == Role::SqlServer) {
    return "ROLLBACK TRANSACTION " + trim(s.substr(u.find("TO") + 2)) + ";";
  }
  if (kwAt(u, 0, "SAVEPOINT") && dst == Role::SqlServer) {
    return "SAVE TRANSACTION " + trim(s.substr(9)) + ";";
  }

  // SET x = expr  ->  x := expr (Oracle/Dameng/PG)
  if (kwAt(u, 0, "SET") && !stmtIsSession(u)) {
    const std::size_t eq = s.find('=');
    if (eq != std::string::npos) {
      const std::string lhs = trim(s.substr(3, eq - 3));
      const std::string rhs = normalizeExpr(s.substr(eq + 1), dst);
      if (oracleLike(dst) || dst == Role::Postgres) return varName(lhs, dst) + " := " + rhs + ";";
      return "SET " + varName(lhs, dst) + " = " + rhs + ";";
    }
  }

  // x := expr  ->  SET x = expr (MySQL / SQL Server)
  const std::size_t colEq = s.find(":=");
  if (colEq != std::string::npos) {
    const std::string lhs = trim(s.substr(0, colEq));
    const std::string rhs = normalizeExpr(s.substr(colEq + 2), dst);
    if (oracleLike(dst) || dst == Role::Postgres) return varName(lhs, dst) + " := " + rhs + ";";
    return "SET " + varName(lhs, dst) + " = " + rhs + ";";
  }

  return ensureSemi(normalizeExpr(s, dst));
}

bool isDdlText(std::string_view s) {
  const std::string u = toUpper(trim(s));
  for (const char *k : {"CREATE", "ALTER", "DROP", "TRUNCATE", "RENAME", "GRANT", "REVOKE"})
    if (kwAt(u, 0, k)) return true;
  return kwAt(u, 0, "SET") && u.find("AUTOCOMMIT") != std::string::npos;
}

struct ParsedHdr {
  std::string kind = "PROCEDURE";
  std::string name = "sp_converted";
  std::string params;
  std::string returnType;
};

ParsedHdr parseHeader(const RvsdgRoutineGraph &g) {
  ParsedHdr h;
  if (!g.routineName.empty()) h.name = g.routineName;
  const std::string &hdr = g.headerSql;
  const std::string u = toUpper(hdr);
  if (u.find("FUNCTION") != std::string::npos) h.kind = "FUNCTION";
  else if (u.find("TRIGGER") != std::string::npos) h.kind = "TRIGGER";
  else h.kind = "PROCEDURE";

  const std::size_t lp = hdr.find('(');
  if (lp != std::string::npos) {
    int d = 0;
    std::size_t rp = std::string::npos;
    for (std::size_t i = lp; i < hdr.size(); ++i) {
      if (hdr[i] == '(') ++d;
      else if (hdr[i] == ')' && --d == 0) { rp = i; break; }
    }
    if (rp != std::string::npos) {
      h.params = trim(hdr.substr(lp + 1, rp - lp - 1));
      const std::string tail = trim(hdr.substr(rp + 1));
      const std::string tu = toUpper(tail);
      if (kwAt(tu, 0, "RETURNS")) h.returnType = trim(tail.substr(7));
      else if (kwAt(tu, 0, "RETURN")) h.returnType = trim(tail.substr(6));
    }
  } else if (!g.routineName.empty()) {
    const std::size_t np = hdr.find(g.routineName);
    if (np != std::string::npos) {
      const std::string tail = trim(hdr.substr(np + g.routineName.size()));
      if (!tail.empty()) h.params = tail;
    }
  }
  return h;
}

std::string convertDecl(const std::string &raw, Role dst, std::vector<std::string> &mysqlCursors,
                        std::vector<std::string> &mysqlCursorDoneVars) {
  std::string d = trim(raw);
  if (d.empty()) return {};
  if (d.back() == ';') d.pop_back();
  d = trim(d);
  const std::string u = toUpper(d);
  if (kwAt(u, 0, "PRAGMA")) return {};

  // Cursor declarations
  if (kwAt(u, 0, "CURSOR") || u.find(" CURSOR ") != std::string::npos) {
    std::string cName, cQuery;
    if (kwAt(u, 0, "CURSOR")) {
      std::size_t p = 6;
      while (p < d.size() && std::isspace(static_cast<unsigned char>(d[p]))) ++p;
      std::size_t st = p;
      while (p < d.size() && isIdCh(d[p])) ++p;
      cName = d.substr(st, p - st);
      const std::size_t isPos = [&]() {
        for (std::size_t i = p; i < u.size(); ++i) if (kwAt(u, i, "IS")) return i;
        return std::string::npos;
      }();
      if (isPos != std::string::npos) cQuery = trim(d.substr(isPos + 2));
    } else if (kwAt(u, 0, "DECLARE")) {
      std::size_t p = 7;
      while (p < d.size() && std::isspace(static_cast<unsigned char>(d[p]))) ++p;
      std::size_t st = p;
      while (p < d.size() && isIdCh(d[p])) ++p;
      cName = d.substr(st, p - st);
      const std::size_t forPos = [&]() {
        for (std::size_t i = p; i < u.size(); ++i) if (kwAt(u, i, "FOR")) return i;
        return std::string::npos;
      }();
      if (forPos != std::string::npos) cQuery = trim(d.substr(forPos + 3));
    }
    if (!cName.empty() && !cQuery.empty()) {
      if (oracleLike(dst)) return "CURSOR " + cName + " IS " + cQuery + ";";
      if (dst == Role::Postgres) return cName + " CURSOR FOR " + cQuery + ";";
      if (dst == Role::SqlServer) return "DECLARE " + cName + " CURSOR FOR " + cQuery + ";";
      mysqlCursorDoneVars.push_back("DECLARE q_done_" + toLower(cName) + " INT DEFAULT 0;");
      mysqlCursors.push_back("DECLARE " + cName + " CURSOR FOR " + cQuery + ";");
      mysqlCursors.push_back("DECLARE CONTINUE HANDLER FOR NOT FOUND SET q_done_" + toLower(cName) + " = 1;");
      return {};
    }
  }

  // Variable declaration: strip leading DECLARE for Oracle/Dameng/PG.
  std::string body = kwAt(u, 0, "DECLARE") ? trim(d.substr(7)) : d;
  body = mapTypes(body, dst);
  if (oracleLike(dst) || dst == Role::Postgres) {
    // Convert "DEFAULT" or "=" initializer to ":=" when safe.
    if (body.find(":=") == std::string::npos) {
      const std::size_t eq = body.find('=');
      if (eq != std::string::npos) body = trim(body.substr(0, eq)) + " := " + trim(body.substr(eq + 1));
    }
    return normalizeExpr(body, dst) + ";";
  }
  if (dst == Role::MySql) {
    const std::size_t ce = body.find(":=");
    if (ce != std::string::npos) body = trim(body.substr(0, ce)) + " DEFAULT " + trim(body.substr(ce + 2));
    return "DECLARE " + normalizeExpr(body, dst) + ";";
  }
  // SQL Server
  if (body.find(":=") != std::string::npos) {
    const std::size_t ce = body.find(":=");
    body = trim(body.substr(0, ce)) + " = " + trim(body.substr(ce + 2));
  }
  if (!body.empty() && body[0] != '@') body = "@" + body;
  return "DECLARE " + body + ";";
}

class RvsdgEmitter {
public:
  RvsdgEmitter(const RvsdgRoutineGraph &g, DialectProfile target)
      : g_(g), target_(target), role_(classifyRole(target)) {}

  RvsdgEmitResult emit() {
    RvsdgEmitResult res;
    res.audits = g_.audits;
    if (role_ == Role::Unknown) {
      res.ok = false;
      res.notes.push_back("Unsupported target dialect for RVSDG procedural emission.");
      return res;
    }

    // Add target-specific implicit commit risk audit if target lacks transactional DDL.
    if (!dialectSpecFor(target_).supportsTransactionalDdl) {
      std::unordered_set<std::uint32_t> already;
      for (const auto &a : res.audits)
        if (a.code == "rvsdg.implicit_commit_risk") already.insert(a.nodeId);
      for (const auto &n : g_.nodes) {
        if (n.kind == RvsdgNodeKind::Simple && isDdlText(n.text) && !already.count(n.id)) {
          RvsdgStateAudit a;
          a.code = "rvsdg.implicit_commit_risk";
          a.message = std::string("Target dialect ") + roleLabel(role_) +
                      " implicitly commits on DDL/AUTOCOMMIT: " + n.text;
          a.nodeId = n.id; a.line = n.line; a.isWarning = true;
          res.audits.push_back(std::move(a));
        }
      }
    }

    const ParsedHdr hdr = parseHeader(g_);
    std::vector<std::string> varDecls, curDecls, curDoneDecls;
    for (const auto &d : g_.declarations) {
      const std::string c = convertDecl(d, role_, curDecls, curDoneDecls);
      if (!c.empty()) varDecls.push_back(c);
    }

    bool needsAgainFlag = false;
    for (const auto &n : g_.nodes)
      if (n.kind == RvsdgNodeKind::Theta && n.label == "rvsdg_post_loop") needsAgainFlag = true;

    if (g_.usedStateMachine) {
      if (oracleLike(role_) || role_ == Role::Postgres) varDecls.push_back("v_rvsdg_state INT := 0;");
      else if (role_ == Role::MySql) varDecls.push_back("DECLARE v_rvsdg_state INT DEFAULT 0;");
      else varDecls.push_back("DECLARE @v_rvsdg_state INT = 0;");
    }
    if (needsAgainFlag) {
      if (oracleLike(role_) || role_ == Role::Postgres) varDecls.push_back("v_rvsdg_again INT := 1;");
      else if (role_ == Role::MySql) varDecls.push_back("DECLARE v_rvsdg_again INT DEFAULT 1;");
      else varDecls.push_back("DECLARE @v_rvsdg_again INT = 1;");
    }

    std::ostringstream bodyStream;
    emitChildren(g_.rootChildren, bodyStream, "  ", "");

    const std::string params = normalizeExpr(mapTypes(hdr.params, role_), role_);
    const std::string retType = mapTypes(hdr.returnType, role_);
    const bool isFunc = (hdr.kind == "FUNCTION");

    std::ostringstream out;
    auto emitDecls = [&]() {
      for (const auto &d : varDecls) out << "  " << d << "\n";
      for (const auto &d : curDoneDecls) out << "  " << d << "\n";
      for (const auto &d : curDecls) out << "  " << d << "\n";
      if (role_ == Role::MySql)
        for (const auto &h : mysqlHandlers_) out << "  " << h << "\n";
    };

    if (role_ == Role::Postgres) {
      out << "CREATE OR REPLACE " << hdr.kind << " " << hdr.name << "(" << params << ")\n";
      if (isFunc) out << "RETURNS " << (retType.empty() ? "VOID" : retType) << "\n";
      out << "AS $$\n";
      if (!varDecls.empty() || !curDoneDecls.empty() || !curDecls.empty()) { out << "DECLARE\n"; emitDecls(); }
      out << "BEGIN\n" << bodyStream.str() << "END;\n$$ LANGUAGE plpgsql;";
    } else if (oracleLike(role_)) {
      out << "CREATE OR REPLACE " << hdr.kind << " " << hdr.name << "(" << params << ")\n";
      if (isFunc) out << "RETURN " << (retType.empty() ? "NUMBER" : retType) << "\n";
      out << "IS\n";
      emitDecls();
      out << "BEGIN\n" << bodyStream.str() << "END;\n/";
    } else if (role_ == Role::MySql) {
      out << "CREATE " << hdr.kind << " " << hdr.name << "(" << params << ")\n";
      if (isFunc) out << "RETURNS " << (retType.empty() ? "INT" : retType) << "\n";
      out << "BEGIN\n";
      emitDecls();
      out << bodyStream.str() << "END;";
    } else {
      out << "CREATE OR ALTER " << hdr.kind << " " << hdr.name;
      if (!params.empty()) out << " (" << params << ")";
      out << "\n";
      if (isFunc) out << "RETURNS " << (retType.empty() ? "INT" : retType) << "\n";
      out << "AS\nBEGIN\n";
      emitDecls();
      out << bodyStream.str() << "END;\nGO";
    }

    res.ok = true;
    res.sql = out.str();
    res.notes.push_back(std::string("Emitted structured RVSDG procedural SQL for ") + roleLabel(role_) + ".");
    if (g_.hadGoto) res.notes.push_back(g_.usedStateMachine ? "Lowered irreducible jump control flow to state machine." : "Lowered structured jump control flow without raw jumps.");
    return res;
  }

private:
  const RvsdgRoutineGraph &g_;
  DialectProfile target_{};
  Role role_ = Role::Unknown;
  std::vector<std::string> mysqlHandlers_;

  const RvsdgNode *node(std::uint32_t id) const noexcept {
    return id < g_.nodes.size() ? &g_.nodes[id] : nullptr;
  }

  void emitChildren(const std::vector<std::uint32_t> &ids, std::ostringstream &out,
                    const std::string &ind, const std::string &curLoop) {
    for (std::uint32_t id : ids) emitNode(id, out, ind, curLoop);
  }

  void emitGamma(const RvsdgNode &n, std::ostringstream &out, const std::string &ind,
                 const std::string &curLoop, bool isElsif) {
    const std::string cond = normalizeExpr(n.condition.empty() ? "1 = 1" : n.condition, role_);
    if (role_ == Role::SqlServer) {
      out << ind << (isElsif ? "ELSE IF " : "IF ") << cond << "\n" << ind << "BEGIN\n";
      emitChildren(n.children, out, ind + "  ", curLoop);
      out << ind << "END\n";
      if (!n.elseChildren.empty()) {
        if (n.elseChildren.size() == 1 && node(n.elseChildren[0]) && node(n.elseChildren[0])->kind == RvsdgNodeKind::Gamma) {
          emitGamma(*node(n.elseChildren[0]), out, ind, curLoop, true);
        } else {
          out << ind << "ELSE\n" << ind << "BEGIN\n";
          emitChildren(n.elseChildren, out, ind + "  ", curLoop);
          out << ind << "END\n";
        }
      }
      return;
    }
    const char *kw = isElsif ? (role_ == Role::MySql ? "ELSEIF " : "ELSIF ") : "IF ";
    out << ind << kw << cond << " THEN\n";
    emitChildren(n.children, out, ind + "  ", curLoop);
    if (!n.elseChildren.empty()) {
      if (n.elseChildren.size() == 1 && node(n.elseChildren[0]) && node(n.elseChildren[0])->kind == RvsdgNodeKind::Gamma) {
        emitGamma(*node(n.elseChildren[0]), out, ind, curLoop, true);
        return;
      }
      out << ind << "ELSE\n";
      emitChildren(n.elseChildren, out, ind + "  ", curLoop);
    }
    out << ind << "END IF;\n";
  }

  void emitStateMachine(const RvsdgNode &n, std::ostringstream &out, const std::string &ind, const std::string &curLoop) {
    const std::string sv = varName("v_rvsdg_state", role_);
    out << ind << emitAssign("v_rvsdg_state", "0", role_) << "\n";
    if (role_ == Role::SqlServer) out << ind << "WHILE " << sv << " >= 0\n" << ind << "BEGIN\n";
    else if (role_ == Role::MySql) out << ind << "WHILE " << sv << " >= 0 DO\n";
    else out << ind << "WHILE " << sv << " >= 0 LOOP\n";

    for (std::size_t i = 0; i < n.children.size(); ++i) {
      const RvsdgNode *blk = node(n.children[i]);
      if (!blk) continue;
      if (role_ == Role::SqlServer) {
        out << ind << "  " << (i == 0 ? "IF " : "ELSE IF ") << sv << " = " << i << "\n" << ind << "  BEGIN\n";
        emitChildren(blk->children, out, ind + "    ", curLoop);
        out << ind << "  END\n";
      } else {
        const char *kw = (i == 0) ? "IF " : (role_ == Role::MySql ? "ELSEIF " : "ELSIF ");
        out << ind << "  " << kw << sv << " = " << i << " THEN\n";
        emitChildren(blk->children, out, ind + "    ", curLoop);
      }
    }
    if (role_ == Role::SqlServer) {
      out << ind << "  ELSE\n" << ind << "  BEGIN\n" << ind << "    " << emitAssign("v_rvsdg_state", "-1", role_) << "\n" << ind << "  END\n" << ind << "END\n";
    } else {
      out << ind << "  ELSE\n" << ind << "    " << emitAssign("v_rvsdg_state", "-1", role_) << "\n" << ind << "  END IF;\n";
      out << ind << (role_ == Role::MySql ? "END WHILE;\n" : "END LOOP;\n");
    }
  }

  void emitNode(std::uint32_t id, std::ostringstream &out, const std::string &ind, const std::string &curLoop) {
    const RvsdgNode *np = node(id);
    if (!np) return;
    const RvsdgNode &n = *np;
    switch (n.kind) {
    case RvsdgNodeKind::Simple: {
      const std::string line = normalizeStmt(n.text, role_, curLoop);
      if (!line.empty()) out << ind << line << "\n";
      return;
    }
    case RvsdgNodeKind::Region:
      emitChildren(n.children, out, ind, curLoop);
      return;
    case RvsdgNodeKind::Gamma:
      emitGamma(n, out, ind, curLoop, false);
      return;
    case RvsdgNodeKind::Theta:
    case RvsdgNodeKind::CursorLoop: {
      const std::string activeCur = (n.kind == RvsdgNodeKind::CursorLoop) ? n.label : curLoop;
      if (n.label == "rvsdg_post_loop") {
        const std::string flag = varName("v_rvsdg_again", role_);
        const std::string cond = normalizeExpr(n.condition.empty() ? "1 = 1" : n.condition, role_);
        out << ind << emitAssign("v_rvsdg_again", "1", role_) << "\n";
        if (role_ == Role::SqlServer) out << ind << "WHILE " << flag << " = 1\n" << ind << "BEGIN\n";
        else if (role_ == Role::MySql) out << ind << "WHILE " << flag << " = 1 DO\n";
        else out << ind << "WHILE " << flag << " = 1 LOOP\n";
        emitChildren(n.children, out, ind + "  ", activeCur);
        if (role_ == Role::SqlServer) {
          out << ind << "  IF " << cond << " " << emitAssign("v_rvsdg_again", "1", role_) << " ELSE " << emitAssign("v_rvsdg_again", "0", role_) << "\n" << ind << "END\n";
        } else {
          out << ind << "  IF " << cond << " THEN " << emitAssign("v_rvsdg_again", "1", role_) << " ELSE " << emitAssign("v_rvsdg_again", "0", role_) << " END IF;\n";
          out << ind << (role_ == Role::MySql ? "END WHILE;\n" : "END LOOP;\n");
        }
        return;
      }
      const std::string cu = toUpper(n.condition);
      if (cu.compare(0, 4, "FOR ") == 0) {
        if (oracleLike(role_) || role_ == Role::Postgres) {
          out << ind << n.condition << " LOOP\n";
          emitChildren(n.children, out, ind + "  ", activeCur);
          out << ind << "END LOOP;\n";
        } else {
          out << ind << "/* " << n.condition << " */\n";
          emitChildren(n.children, out, ind, activeCur);
        }
        return;
      }
      if (cu.compare(0, 6, "UNTIL ") == 0) {
        const std::string cond = normalizeExpr(n.condition.substr(6), role_);
        if (role_ == Role::MySql) {
          out << ind << "REPEAT\n";
          emitChildren(n.children, out, ind + "  ", activeCur);
          out << ind << "UNTIL " << cond << " END REPEAT;\n";
        } else if (role_ == Role::SqlServer) {
          out << ind << "WHILE 1 = 1\n" << ind << "BEGIN\n";
          emitChildren(n.children, out, ind + "  ", activeCur);
          out << ind << "  IF " << cond << " BREAK;\n" << ind << "END\n";
        } else {
          out << ind << "LOOP\n";
          emitChildren(n.children, out, ind + "  ", activeCur);
          out << ind << "  EXIT WHEN " << cond << ";\n" << ind << "END LOOP;\n";
        }
        return;
      }
      const bool bare = (cu.empty() || cu == "TRUE");
      const std::string cond = normalizeExpr(bare ? "1 = 1" : n.condition, role_);
      if (role_ == Role::SqlServer) {
        out << ind << "WHILE " << cond << "\n" << ind << "BEGIN\n";
        emitChildren(n.children, out, ind + "  ", activeCur);
        out << ind << "END\n";
      } else if (role_ == Role::MySql) {
        out << ind << (bare ? "q_rvsdg_loop: LOOP\n" : ("WHILE " + cond + " DO\n"));
        emitChildren(n.children, out, ind + "  ", activeCur);
        out << ind << (bare ? "END LOOP;\n" : "END WHILE;\n");
      } else {
        out << ind << (bare ? "LOOP\n" : ("WHILE " + cond + " LOOP\n"));
        emitChildren(n.children, out, ind + "  ", activeCur);
        out << ind << "END LOOP;\n";
      }
      return;
    }
    case RvsdgNodeKind::TryCatch: {
      if (role_ == Role::MySql) {
        for (const auto &br : n.exceptionBranches) {
          std::ostringstream hb;
          emitChildren(br.bodyNodes, hb, "    ", curLoop);
          mysqlHandlers_.push_back("DECLARE EXIT HANDLER FOR " + mapExcCond(br.condition, role_) +
                                   " BEGIN\n" + hb.str() + "  END;");
        }
        emitChildren(n.children, out, ind, curLoop);
        return;
      }
      if (role_ == Role::SqlServer) {
        out << ind << "BEGIN TRY\n";
        emitChildren(n.children, out, ind + "  ", curLoop);
        out << ind << "END TRY\n" << ind << "BEGIN CATCH\n";
        for (const auto &br : n.exceptionBranches) {
          const std::string mc = mapExcCond(br.condition, role_);
          if (toUpper(mc) == "OTHERS") {
            emitChildren(br.bodyNodes, out, ind + "  ", curLoop);
          } else {
            out << ind << "  IF ERROR_NUMBER() = " << mc << "\n" << ind << "  BEGIN\n";
            emitChildren(br.bodyNodes, out, ind + "    ", curLoop);
            out << ind << "  END\n";
          }
        }
        out << ind << "END CATCH;\n";
        return;
      }
      out << ind << "BEGIN\n";
      emitChildren(n.children, out, ind + "  ", curLoop);
      out << ind << "EXCEPTION\n";
      for (const auto &br : n.exceptionBranches) {
        out << ind << "  WHEN " << mapExcCond(br.condition, role_) << " THEN\n";
        emitChildren(br.bodyNodes, out, ind + "    ", curLoop);
      }
      out << ind << "END;\n";
      return;
    }
    case RvsdgNodeKind::GotoStateMachine:
      emitStateMachine(n, out, ind, curLoop);
      return;
    }
  }
};

} // namespace

RvsdgEmitResult emitProceduralRvsdg(const RvsdgRoutineGraph &graph, DialectProfile target) {
  RvsdgEmitter em(graph, target);
  return em.emit();
}

RvsdgEmitResult convertProceduralViaRvsdg(DialectProfile source,
                                          DialectProfile target,
                                          std::string_view sql) {
  const RvsdgRoutineGraph graph = buildProceduralRvsdg(source, sql);
  return emitProceduralRvsdg(graph, target);
}

} // namespace quesail::sql::compiler
