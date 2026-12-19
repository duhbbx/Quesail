#include "procedural_portable_converter.hpp"
#include "conversion_internal.hpp"
#include <algorithm>
#include <cctype>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace quesail::sql::compiler::procedural_portable_detail {
namespace {

bool equalsNoCase(std::string_view a, std::string_view b) {
  if (a.size() != b.size()) return false;
  for (std::size_t i = 0; i < a.size(); ++i)
    if (toUpperChar(a[i]) != toUpperChar(b[i])) return false;
  return true;
}

bool containsCursorName(const std::vector<std::string> &names, std::string_view name) {
  return std::any_of(names.begin(), names.end(), [&](const std::string &n) { return equalsNoCase(n, name); });
}

std::string stripQuotes(std::string_view s) {
  std::string t = trim(s);
  if (t.size() >= 2 && ((t.front() == '"' && t.back() == '"') || (t.front() == '\'' && t.back() == '\'') ||
                        (t.front() == '`' && t.back() == '`') || (t.front() == '[' && t.back() == ']')))
    return t.substr(1, t.size() - 2);
  return t;
}

std::string sanitizeIdentLower(std::string_view s) {
  std::string out;
  for (char c : stripQuotes(s))
    out.push_back((std::isalnum(static_cast<unsigned char>(c)) || c == '_') ? toLowerChar(c) : '_');
  return out.empty() ? std::string("item") : out;
}

std::string stripLeadingAt(std::string_view s) {
  std::string t = trim(s);
  if (!t.empty() && t.front() == '@') t.erase(0, 1);
  return t;
}

std::string ensureLeadingAt(std::string_view s) {
  std::string t = trim(s);
  return (!t.empty() && t.front() != '@' && std::isalpha(static_cast<unsigned char>(t.front()))) ? "@" + t : t;
}

void splitSchemaAndObject(std::string_view qualified, std::string &schemaOut, std::string &objOut) {
  schemaOut.clear();
  objOut.clear();
  std::size_t lastDot = std::string_view::npos;
  for (std::size_t i = 0; i < qualified.size();) {
    const std::size_t next = skipProtectedSpan(qualified, i, false);
    if (next > i) { i = next; continue; }
    if (qualified[i] == '.') lastDot = i;
    ++i;
  }
  if (lastDot == std::string_view::npos) objOut = stripQuotes(qualified);
  else { schemaOut = trim(qualified.substr(0, lastDot)); objOut = stripQuotes(qualified.substr(lastDot + 1)); }
}

void ensureMysqlDoneVarAndHandler(CursorContext &ctx, const std::string &curName) {
  const std::string safe = sanitizeIdentLower(curName);
  const std::string doneDecl = "DECLARE q_done_" + safe + " INT DEFAULT 0;";
  const std::string handlerDecl = "DECLARE CONTINUE HANDLER FOR NOT FOUND SET q_done_" + safe + " = 1;";
  if (ctx.mysqlDoneVarDecls.find(doneDecl) == std::string::npos)
    ctx.mysqlDoneVarDecls += (ctx.mysqlDoneVarDecls.empty() ? "  " : "\n  ") + doneDecl;
  if (ctx.mysqlCursorHandlers.find(handlerDecl) == std::string::npos)
    ctx.mysqlCursorHandlers += (ctx.mysqlCursorHandlers.empty() ? "  " : "\n  ") + handlerDecl;
}

std::string rewriteFetchTargetList(std::string_view rawTargets, ProcFamily target) {
  const auto parts = splitTopLevelArgs(rawTargets);
  std::string joined;
  for (std::size_t i = 0; i < parts.size(); ++i) {
    if (i) joined += ", ";
    joined += target == ProcFamily::SQLServer ? ensureLeadingAt(parts[i]) : stripLeadingAt(parts[i]);
  }
  return joined;
}

std::size_t findTopLevelKeyword(std::string_view s, std::size_t from, std::string_view kw) {
  int depth = 0;
  for (std::size_t i = from; i < s.size();) {
    const std::size_t next = skipProtectedSpan(s, i, false);
    if (next > i) { i = next; continue; }
    if (s[i] == '(') ++depth;
    else if (s[i] == ')' && depth > 0) --depth;
    else if (depth == 0 && matchKeywordAt(s, i, kw)) return i;
    ++i;
  }
  return std::string_view::npos;
}

std::string stripOracleBindMode(std::string_view arg, bool &isOut) {
  isOut = false;
  std::string t = trim(arg);
  if (matchKeywordAt(t, 0, "IN")) {
    std::size_t p = skipWsAndComments(t, 2);
    if (matchKeywordAt(t, p, "OUT")) { isOut = true; return trim(t.substr(p + 3)); }
    return trim(t.substr(p));
  }
  if (matchKeywordAt(t, 0, "OUT")) { isOut = true; return trim(t.substr(3)); }
  return t;
}

bool sqlExprHasPlaceholder(std::string_view expr, char marker) {
  for (std::size_t i = 0; i < expr.size(); ++i) {
    if (marker == ':' && expr[i] == ':' && i + 1 < expr.size() &&
        (std::isalnum(static_cast<unsigned char>(expr[i + 1])) || expr[i + 1] == '_')) return true;
    if (marker == '$' && expr[i] == '$' && i + 1 < expr.size() &&
        std::isdigit(static_cast<unsigned char>(expr[i + 1]))) return true;
    if (marker == '?' && expr[i] == '?') return true;
  }
  return false;
}

std::string mapTriggerOpToTarget(std::string_view op, ProcFamily target, FidelityTracker &ft, const std::string &srcLabel) {
  if (target == ProcFamily::PostgreSQL) {
    ft.add(FidelityLevel::SemanticallyEquivalent, "trigger", srcLabel, "TG_OP = '" + std::string(op) + "'",
           "Converted trigger DML predicate to PostgreSQL TG_OP check");
    return "TG_OP = '" + std::string(op) + "'";
  }
  if (isOracleLike(target)) {
    const std::string kw = op == "INSERT" ? "INSERTING" : (op == "UPDATE" ? "UPDATING" : "DELETING");
    ft.add(FidelityLevel::SemanticallyEquivalent, "trigger", srcLabel, kw,
           "Converted PostgreSQL TG_OP check to Oracle/Dameng trigger predicate");
    return kw;
  }
  if (target == ProcFamily::SQLServer) {
    ft.add(FidelityLevel::SemanticallyEquivalent, "trigger", srcLabel, "EXISTS(SELECT 1 FROM INSERTED/DELETED)",
           "Converted trigger DML predicate to SQL Server INSERTED/DELETED existence check");
    if (op == "INSERT") return "(EXISTS(SELECT 1 FROM INSERTED) AND NOT EXISTS(SELECT 1 FROM DELETED))";
    if (op == "UPDATE") return "(EXISTS(SELECT 1 FROM INSERTED) AND EXISTS(SELECT 1 FROM DELETED))";
    return "(EXISTS(SELECT 1 FROM DELETED) AND NOT EXISTS(SELECT 1 FROM INSERTED))";
  }
  ft.add(FidelityLevel::ManualReviewRequired, "trigger", srcLabel, "(split trigger per DML event)",
         "MySQL does not support multi-event triggers or DML predicates; split trigger per DML event");
  return "/* [Quesail Migration: split trigger for " + std::string(op) + "] */ TRUE";
}

std::string mapCursorStatus(bool wantFound,
                            bool isImplicitSql,
                            const std::string &curName,
                            const std::string &srcLabel,
                            ProcFamily target,
                            CursorContext &ctx,
                            FidelityTracker &ft) {
  if (target == ProcFamily::PostgreSQL) {
    ft.add(isImplicitSql ? FidelityLevel::SemanticallyEquivalent : FidelityLevel::Approximate,
           "cursor", srcLabel, wantFound ? "FOUND" : "NOT FOUND",
           isImplicitSql ? "Converted implicit SQL status to PL/pgSQL FOUND"
                         : "Converted cursor status to PL/pgSQL FOUND (shared across statements)");
    return wantFound ? std::string("FOUND") : std::string("(NOT FOUND)");
  }
  if (isOracleLike(target)) {
    const std::string dst = curName + (wantFound ? "%FOUND" : "%NOTFOUND");
    ft.add(FidelityLevel::Approximate, "cursor", srcLabel, dst, "Mapped cursor status to %FOUND/%NOTFOUND attribute");
    return dst;
  }
  if (target == ProcFamily::MySQL) {
    ensureMysqlDoneVarAndHandler(ctx, curName);
    ft.add(FidelityLevel::Approximate, "cursor", srcLabel, wantFound ? "q_done = 0" : "q_done = 1",
           "Converted cursor status to MySQL CONTINUE HANDLER FOR NOT FOUND flag");
    return "(q_done_" + sanitizeIdentLower(curName) + (wantFound ? " = 0)" : " = 1)");
  }
  const std::string dst = isImplicitSql ? (wantFound ? "(@@ROWCOUNT > 0)" : "(@@ROWCOUNT = 0)")
                                        : (wantFound ? "(@@FETCH_STATUS = 0)" : "(@@FETCH_STATUS <> 0)");
  ft.add(FidelityLevel::Approximate, "cursor", srcLabel, dst, "Converted cursor status to SQL Server status check");
  return dst;
}

std::string formatDynamicTarget(const std::string &sqlExpr,
                                const std::string &intoTargets,
                                bool intoStrict,
                                const std::vector<std::string> &usingArgs,
                                bool hasOutBind,
                                ProcFamily source,
                                ProcFamily target,
                                FidelityTracker &ft) {
  const bool hasInto = !intoTargets.empty();
  const bool hasUsing = !usingArgs.empty();
  const std::string srcLabel =
      source == ProcFamily::PostgreSQL ? "EXECUTE"
      : source == ProcFamily::MySQL ? "PREPARE / EXECUTE / DEALLOCATE"
      : source == ProcFamily::SQLServer ? "EXEC sp_executesql" : "EXECUTE IMMEDIATE";
  const bool phMismatch =
      hasUsing && ((isOracleLike(source) && !isOracleLike(target) && sqlExprHasPlaceholder(sqlExpr, ':')) ||
                   (source == ProcFamily::PostgreSQL && target != ProcFamily::PostgreSQL && sqlExprHasPlaceholder(sqlExpr, '$')) ||
                   (source == ProcFamily::MySQL && target != ProcFamily::MySQL && sqlExprHasPlaceholder(sqlExpr, '?')));

  if (target == ProcFamily::PostgreSQL || isOracleLike(target)) {
    const bool pg = target == ProcFamily::PostgreSQL;
    std::string res = (pg ? "EXECUTE " : "EXECUTE IMMEDIATE ") + sqlExpr;
    if (hasInto) res += (pg && intoStrict ? " INTO STRICT " : " INTO ") + intoTargets;
    if (hasUsing) {
      res += " USING ";
      for (std::size_t k = 0; k < usingArgs.size(); ++k) res += (k ? ", " : "") + usingArgs[k];
    }
    const bool manual = (pg && hasOutBind) || phMismatch;
    ft.add(manual ? FidelityLevel::ManualReviewRequired
                  : (!hasInto && !hasUsing ? FidelityLevel::SemanticallyEquivalent : FidelityLevel::Approximate),
           "dynamic_sql", srcLabel, pg ? "EXECUTE" : "EXECUTE IMMEDIATE",
           (pg && hasOutBind) ? "PostgreSQL EXECUTE USING does not support OUT binds; use INTO with RETURNING"
           : phMismatch ? (pg ? "Convert dynamic SQL placeholders to PostgreSQL $1, $2 markers"
                              : "Convert dynamic SQL placeholders to Oracle/Dameng :1, :2 markers")
                        : "Converted dynamic SQL statement to target dialect");
    return res;
  }

  if (target == ProcFamily::MySQL) {
    if (!hasInto && !hasUsing) {
      ft.add(FidelityLevel::Approximate, "dynamic_sql", srcLabel, "PREPARE / EXECUTE / DEALLOCATE",
             "Converted dynamic SQL to MySQL prepared dynamic SQL");
      return "SET @q_dyn_sql = " + sqlExpr +
             "; PREPARE q_dyn_stmt FROM @q_dyn_sql; EXECUTE q_dyn_stmt; DEALLOCATE PREPARE q_dyn_stmt";
    }
    std::ostringstream oss;
    if (hasInto)
      oss << "/* [Quesail Migration: Manual review - MySQL prepared EXECUTE does not support INTO ("
          << intoTargets << "); rewrite query with SELECT ... INTO or session variable] */\n  ";
    if (phMismatch)
      oss << "/* [Quesail Migration: Manual review - replace bind placeholders with MySQL '?' markers] */\n  ";
    oss << "SET @q_dyn_sql = " << sqlExpr << ";";
    std::vector<std::string> mysqlVars;
    for (std::size_t k = 0; k < usingArgs.size(); ++k) {
      const std::string arg = trim(usingArgs[k]);
      if (!arg.empty() && arg.front() == '@') mysqlVars.push_back(arg);
      else {
        const std::string v = "@q_dyn_p" + std::to_string(k + 1);
        oss << " SET " << v << " = " << arg << ";";
        mysqlVars.push_back(v);
      }
    }
    oss << " PREPARE q_dyn_stmt FROM @q_dyn_sql; EXECUTE q_dyn_stmt";
    if (!mysqlVars.empty()) {
      oss << " USING ";
      for (std::size_t k = 0; k < mysqlVars.size(); ++k) oss << (k ? ", " : "") << mysqlVars[k];
    }
    oss << "; DEALLOCATE PREPARE q_dyn_stmt";
    ft.add((hasInto || hasOutBind || phMismatch) ? FidelityLevel::ManualReviewRequired : FidelityLevel::Approximate,
           "dynamic_sql", srcLabel, "PREPARE / EXECUTE / DEALLOCATE",
           hasInto ? "MySQL prepared EXECUTE does not support INTO; rewrite target capture manually"
                   : "Converted dynamic SQL with USING bindings to MySQL session variables and PREPARE/EXECUTE");
    return oss.str();
  }

  if (!hasInto && !hasUsing) {
    ft.add(FidelityLevel::Approximate, "dynamic_sql", srcLabel, "EXEC sp_executesql",
           "Converted dynamic SQL to SQL Server EXEC sp_executesql");
    return "EXEC sp_executesql " + sqlExpr;
  }
  std::ostringstream oss;
  if (hasInto)
    oss << "/* [Quesail Migration: Manual review - capture INTO (" << intoTargets
        << ") via OUTPUT parameters or SELECT @var = col inside sp_executesql] */\n  ";
  if (phMismatch)
    oss << "/* [Quesail Migration: Manual review - replace bind placeholders with @p1, @p2 parameters] */\n  ";
  oss << "EXEC sp_executesql " << sqlExpr;
  if (hasUsing) {
    oss << ", N'";
    for (std::size_t k = 0; k < usingArgs.size(); ++k) oss << (k ? ", " : "") << "@p" << (k + 1) << " SQL_VARIANT";
    oss << "'";
    for (std::size_t k = 0; k < usingArgs.size(); ++k)
      oss << ", @p" << (k + 1) << " = " << ensureLeadingAt(usingArgs[k]);
  }
  ft.add((hasInto || hasOutBind || phMismatch) ? FidelityLevel::ManualReviewRequired : FidelityLevel::Approximate,
         "dynamic_sql", srcLabel, "EXEC sp_executesql",
         hasInto ? "SQL Server sp_executesql requires OUTPUT parameters or inner SELECT @var assignment for INTO"
                 : "Converted dynamic SQL to SQL Server EXEC sp_executesql with parameterized bindings");
  return oss.str();
}

std::size_t advanceBlockDepth(std::string_view s, std::size_t i, int &depth, bool &closedOut) {
  closedOut = false;
  if (matchKeywordAt(s, i, "BEGIN") || matchKeywordAt(s, i, "CASE")) {
    ++depth;
    return matchKeywordAt(s, i, "BEGIN") ? 5 : 4;
  }
  if (matchKeywordAt(s, i, "IF") || matchKeywordAt(s, i, "LOOP")) {
    const bool isIf = matchKeywordAt(s, i, "IF");
    std::size_t back = i;
    while (back > 0 && std::isspace(static_cast<unsigned char>(s[back - 1]))) --back;
    if (!(back >= 3 && matchKeywordAt(s, back - 3, "END"))) ++depth;
    return isIf ? 2 : 4;
  }
  if (matchKeywordAt(s, i, "END")) {
    std::size_t after = skipWsAndComments(s, i + 3);
    if (matchKeywordAt(s, after, "IF") || matchKeywordAt(s, after, "LOOP") || matchKeywordAt(s, after, "CASE")) {
      if (depth > 0) --depth;
      return (after - i) + (matchKeywordAt(s, after, "IF") ? 2 : 4);
    }
    closedOut = (depth == 0);
    if (depth > 0) --depth;
    return 3;
  }
  return 0;
}

std::size_t findPackageMemberEnd(std::string_view body, std::size_t start) {
  bool seenIsAs = false;
  for (std::size_t p = start; p < body.size();) {
    const std::size_t nx = skipProtectedSpan(body, p, false);
    if (nx > p) { p = nx; continue; }
    if (!seenIsAs && (matchKeywordAt(body, p, "IS") || matchKeywordAt(body, p, "AS"))) { seenIsAs = true; p += 2; continue; }
    if (!seenIsAs && body[p] == ';') return p + 1;
    if (seenIsAs && matchKeywordAt(body, p, "BEGIN")) {
      int depth = 0;
      for (std::size_t i = p; i < body.size();) {
        const std::size_t s2 = skipProtectedSpan(body, i, false);
        if (s2 > i) { i = s2; continue; }
        bool wasZero = false;
        const std::size_t step = advanceBlockDepth(body, i, depth, wasZero);
        if (step > 0) {
          if (matchKeywordAt(body, i, "END") && !wasZero && depth == 0) {
            std::size_t after = skipWsAndComments(body, i + 3);
            if (!matchKeywordAt(body, after, "IF") && !matchKeywordAt(body, after, "LOOP") &&
                !matchKeywordAt(body, after, "CASE")) {
              const std::size_t semi = findStatementSemi(body, after);
              return semi < body.size() ? semi + 1 : semi;
            }
          }
          i += step;
          continue;
        }
        ++i;
      }
      return body.size();
    }
    ++p;
  }
  return body.size();
}

std::string stripTrailingPkgEnd(std::string_view inner) {
  std::size_t lastEnd = std::string_view::npos;
  int depth = 0;
  for (std::size_t i = 0; i < inner.size();) {
    const std::size_t nx = skipProtectedSpan(inner, i, false);
    if (nx > i) { i = nx; continue; }
    bool wasZero = false;
    const std::size_t step = advanceBlockDepth(inner, i, depth, wasZero);
    if (step > 0) {
      if (wasZero) lastEnd = i;
      i += step;
      continue;
    }
    ++i;
  }
  return trim(lastEnd != std::string_view::npos ? inner.substr(0, lastEnd) : inner);
}

std::string buildScopedMemberName(std::string_view schema, std::string_view pkgShort,
                                  std::string_view memberName, ProcFamily dstFam) {
  const std::string scoped = std::string(pkgShort) + "__" + stripQuotes(memberName);
  return (dstFam == ProcFamily::MySQL || schema.empty()) ? scoped : std::string(schema) + "." + scoped;
}

} // namespace

bool isPackageDdlText(std::string_view sql) {
  std::size_t p = skipWsAndComments(sql, 0);
  if (!matchKeywordAt(sql, p, "CREATE")) return false;
  p = skipWsAndComments(sql, p + 6);
  if (matchKeywordAt(sql, p, "OR")) {
    std::size_t p2 = skipWsAndComments(sql, p + 2);
    if (matchKeywordAt(sql, p2, "REPLACE") || matchKeywordAt(sql, p2, "ALTER"))
      p = skipWsAndComments(sql, p2 + (matchKeywordAt(sql, p2, "REPLACE") ? 7 : 5));
  }
  while (matchKeywordAt(sql, p, "EDITIONABLE") || matchKeywordAt(sql, p, "NONEDITIONABLE") ||
         matchKeywordAt(sql, p, "FORCE")) {
    while (p < sql.size() && isIdentChar(sql[p])) ++p;
    p = skipWsAndComments(sql, p);
  }
  return matchKeywordAt(sql, p, "PACKAGE");
}

bool convertPackagePortable(DialectProfile source, DialectProfile target, ProcFamily srcFam,
                            ProcFamily dstFam, const std::string &sql,
                            const ConversionOptions &options, ConversionResult &out) {
  if (!isPackageDdlText(sql)) return false;
  std::string cleaned = trim(sql);
  const std::size_t lastNl = cleaned.find_last_of("\r\n");
  if (lastNl != std::string::npos && trim(cleaned.substr(lastNl + 1)) == "/")
    cleaned = trim(cleaned.substr(0, lastNl));

  std::size_t p = skipWsAndComments(cleaned, 0);
  if (!matchKeywordAt(cleaned, p, "CREATE")) return false;
  p = skipWsAndComments(cleaned, p + 6);
  if (matchKeywordAt(cleaned, p, "OR")) {
    std::size_t p2 = skipWsAndComments(cleaned, p + 2);
    if (matchKeywordAt(cleaned, p2, "REPLACE")) p = skipWsAndComments(cleaned, p2 + 7);
    else if (matchKeywordAt(cleaned, p2, "ALTER")) p = skipWsAndComments(cleaned, p2 + 5);
  }
  while (matchKeywordAt(cleaned, p, "EDITIONABLE") || matchKeywordAt(cleaned, p, "NONEDITIONABLE")) {
    while (p < cleaned.size() && isIdentChar(cleaned[p])) ++p;
    p = skipWsAndComments(cleaned, p);
  }
  if (!matchKeywordAt(cleaned, p, "PACKAGE")) return false;
  p = skipWsAndComments(cleaned, p + 7);
  const bool isBody = matchKeywordAt(cleaned, p, "BODY");
  if (isBody) p = skipWsAndComments(cleaned, p + 4);

  const std::string qualifiedPkg = readQualifiedIdent(cleaned, p);
  if (qualifiedPkg.empty()) return false;
  std::string schemaName, pkgName;
  splitSchemaAndObject(qualifiedPkg, schemaName, pkgName);
  while (p < cleaned.size()) {
    const std::size_t nx = skipProtectedSpan(cleaned, p, false);
    if (nx > p) { p = nx; continue; }
    if (matchKeywordAt(cleaned, p, "IS") || matchKeywordAt(cleaned, p, "AS")) { p = skipWsAndComments(cleaned, p + 2); break; }
    ++p;
  }

  FidelityTracker ft;
  if (isOracleLike(dstFam)) {
    std::string bodyOut = mapDataTypes(cleaned, dstFam);
    ft.add(FidelityLevel::SemanticallyEquivalent, "package", isBody ? "PACKAGE BODY" : "PACKAGE",
           isBody ? "PACKAGE BODY" : "PACKAGE", "Preserved Oracle/Dameng package definition with data type normalization");
    if (!bodyOut.empty() && bodyOut.back() != '/') bodyOut += "\n/";
    out.source = source.dialect;
    out.target = target.dialect;
    out.sql = std::move(bodyOut);
    out.targetValidated = true;
    out.equivalentStatements = 1;
    out.notes = std::move(ft.notes);
    detail::finalizeConversionFidelity(out, std::move(ft.entries));
    return true;
  }

  const std::string pkgInner = stripTrailingPkgEnd(cleaned.substr(p));
  std::vector<std::string> globalVars, constants, typesOrExc, pkgCursors, exported, routines;
  bool hasInitBlock = false;
  for (std::size_t i = 0; i < pkgInner.size();) {
    i = skipWsAndComments(pkgInner, i);
    if (i >= pkgInner.size()) break;
    if (matchKeywordAt(pkgInner, i, "PROCEDURE") || matchKeywordAt(pkgInner, i, "FUNCTION")) {
      const bool isFn = matchKeywordAt(pkgInner, i, "FUNCTION");
      const std::size_t kwLen = isFn ? 8 : 9;
      std::size_t namePos = skipWsAndComments(pkgInner, i + kwLen);
      const std::string memberName = readQualifiedIdent(pkgInner, namePos);
      const std::size_t endPos = findPackageMemberEnd(pkgInner, i + kwLen);
      const std::string memberSrc = trim(pkgInner.substr(i, endPos - i));
      const std::string scoped = buildScopedMemberName(schemaName, pkgName, memberName, dstFam);
      exported.push_back((isFn ? "FUNCTION " : "PROCEDURE ") + scoped);
      if (isBody) {
        const std::size_t relNameStart = namePos - memberName.size() - i;
        std::string renamed = "CREATE OR REPLACE " + memberSrc.substr(0, relNameStart) + scoped + memberSrc.substr(namePos - i);
        ConversionResult mr;
        if (tryConvertProceduralPortable(source, target, renamed, options, mr)) {
          routines.push_back(std::move(mr.sql));
          for (auto &fe : mr.fidelity.entries) ft.entries.push_back(std::move(fe));
          for (auto &n : mr.notes) ft.notes.push_back(std::move(n));
        } else {
          routines.push_back("/* [Quesail Migration: Failed to lower package member " + scoped + "] */\n" + memberSrc);
          ft.add(FidelityLevel::ManualReviewRequired, "package", pkgName + "." + memberName, scoped,
                 "Package member could not be lowered automatically; convert manually");
        }
      }
      i = endPos;
      continue;
    }
    if (matchKeywordAt(pkgInner, i, "BEGIN")) { hasInitBlock = true; break; }
    const std::size_t semi = findStatementSemi(pkgInner, i);
    const std::string decl = trim(pkgInner.substr(i, semi - i));
    i = semi < pkgInner.size() ? semi + 1 : semi;
    if (decl.empty()) continue;
    if (matchKeywordAt(decl, 0, "TYPE") || matchKeywordAt(decl, 0, "SUBTYPE") ||
        matchKeywordAt(decl, 0, "PRAGMA") || findTopLevelKeyword(decl, 0, "EXCEPTION") != std::string_view::npos)
      typesOrExc.push_back(decl);
    else if (matchKeywordAt(decl, 0, "CURSOR")) pkgCursors.push_back(decl);
    else if (findTopLevelKeyword(decl, 0, "CONSTANT") != std::string_view::npos) constants.push_back(decl);
    else globalVars.push_back(decl);
  }

  const bool hasStateRisk = !globalVars.empty() || !pkgCursors.empty() || hasInitBlock;
  if (!globalVars.empty()) {
    ft.add(FidelityLevel::ManualReviewRequired, "package_state", pkgName + " global variable(s)", "(no native equivalent)",
           "Package declares " + std::to_string(globalVars.size()) +
               " session-scoped global variable(s); replace with temp table, PostgreSQL set_config/current_setting, "
               "MySQL @user_var, or SQL Server SESSION_CONTEXT");
    ft.notes.push_back("Package " + pkgName + " contains mutable global state; refactor session state before cutover.");
  }
  if (!constants.empty())
    ft.add(FidelityLevel::ManualReviewRequired, "package_state", pkgName + " constant(s)", "(inline or config helper)",
           "Package declares " + std::to_string(constants.size()) + " constant(s); inline or expose via helper functions");
  if (!typesOrExc.empty())
    ft.add(FidelityLevel::ManualReviewRequired, "package", pkgName + " types/exceptions", "(schema-level definitions)",
           "Package declares types, subtypes, exceptions, or pragmas requiring schema-level recreation");
  if (!pkgCursors.empty())
    ft.add(FidelityLevel::ManualReviewRequired, "package_state", pkgName + " package cursor(s)", "(per-routine cursor)",
           "Package-level cursors retain state across calls; move cursor declarations into calling routines");
  if (hasInitBlock)
    ft.add(FidelityLevel::ManualReviewRequired, "package_state", pkgName + " init BEGIN..END", "(explicit init routine)",
           "Package initialization block has no automatic equivalent; run explicitly at session startup");

  ft.add((hasStateRisk || !isBody || !constants.empty() || !typesOrExc.empty())
             ? FidelityLevel::ManualReviewRequired : FidelityLevel::Approximate,
         "package", std::string(isBody ? "PACKAGE BODY " : "PACKAGE ") + qualifiedPkg,
         "schema-scoped routines (" + pkgName + "__*)",
         "Split package into schema-scoped routines; consider moving into dedicated schema '" + pkgName + "'");

  std::ostringstream outSql;
  outSql << "-- [Quesail Migration: Lowered " << (srcFam == ProcFamily::Dameng ? "Dameng" : "Oracle")
         << " " << (isBody ? "PACKAGE BODY" : "PACKAGE") << " " << qualifiedPkg
         << " into schema-scoped routines (" << pkgName << "__*)]\n";
  auto emitCommentGroup = [&](const char *title, const std::vector<std::string> &items) {
    if (items.empty()) return;
    outSql << "-- [" << title << "]:\n";
    for (const auto &it : items) outSql << "--   " << it << ";\n";
  };
  if (!globalVars.empty()) {
    outSql << "-- [WARNING - Package State]: " << globalVars.size()
           << " global variable(s) require session-scoped replacement (temp table / config setting / @var / SESSION_CONTEXT):\n";
    for (const auto &g : globalVars) outSql << "--   " << g << ";\n";
  }
  emitCommentGroup("Package Constants", constants);
  emitCommentGroup("Package Types / Exceptions / Pragmas", typesOrExc);
  emitCommentGroup("WARNING - Package Cursors", pkgCursors);
  if (hasInitBlock) outSql << "-- [WARNING - Package Initialization Block]: move BEGIN..END init logic to an explicit startup routine\n";
  if (isBody) {
    for (const auto &r : routines) outSql << "\n" << r << "\n";
  } else {
    outSql << "-- [Exported Package Spec Members]:\n";
    for (const auto &m : exported) outSql << "--   " << m << "\n";
  }

  out.source = source.dialect;
  out.target = target.dialect;
  out.sql = outSql.str();
  out.targetValidated = true;
  out.equivalentStatements = routines.empty() ? 1 : routines.size();
  out.notes = std::move(ft.notes);
  detail::finalizeConversionFidelity(out, std::move(ft.entries));
  return true;
}

void extractAndRewriteCursorDecls(std::string &declSection, ProcFamily source, ProcFamily target,
                                  CursorContext &ctx, FidelityTracker &ft) {
  (void)source;
  if (trim(declSection).empty()) return;
  std::string kept;
  for (std::size_t i = 0; i < declSection.size();) {
    const std::size_t semi = findStatementSemi(declSection, i);
    const std::string stmt = trim(declSection.substr(i, semi - i));
    i = semi < declSection.size() ? semi + 1 : semi;
    if (stmt.empty()) continue;

    std::string work = matchKeywordAt(stmt, 0, "DECLARE") ? trim(stmt.substr(7)) : stmt;
    std::string curName, curParams, curQuery;
    bool isCur = false;
    if (matchKeywordAt(work, 0, "CURSOR")) {
      std::size_t p = skipWsAndComments(work, 6);
      curName = readQualifiedIdent(work, p);
      p = skipWsAndComments(work, p);
      if (p < work.size() && work[p] == '(') {
        const std::size_t close = findMatchingParen(work, p);
        if (close != std::string_view::npos) { curParams = trim(work.substr(p + 1, close - p - 1)); p = skipWsAndComments(work, close + 1); }
      }
      if (!curName.empty() && (matchKeywordAt(work, p, "IS") || matchKeywordAt(work, p, "FOR"))) {
        curQuery = trim(work.substr(p + (matchKeywordAt(work, p, "FOR") ? 3 : 2)));
        isCur = true;
      }
    } else {
      std::size_t p = 0;
      const std::string cand = readQualifiedIdent(work, p);
      p = skipWsAndComments(work, p);
      if (!cand.empty() && matchKeywordAt(work, p, "CURSOR")) {
        curName = cand;
        p = skipWsAndComments(work, p + 6);
        if (p < work.size() && work[p] == '(') {
          const std::size_t close = findMatchingParen(work, p);
          if (close != std::string_view::npos) { curParams = trim(work.substr(p + 1, close - p - 1)); p = skipWsAndComments(work, close + 1); }
        }
        const std::size_t forPos = findTopLevelKeyword(work, p, "FOR");
        if (forPos != std::string::npos) { curQuery = trim(work.substr(forPos + 3)); isCur = true; }
      }
    }

    if (!isCur) { kept += (kept.empty() ? "" : "\n") + stmt + ";"; continue; }
    ctx.declaredCursors.push_back(curName);
    const std::string mappedQuery = mapDataTypes(curQuery, target);
    const bool hasParams = !curParams.empty();
    if (hasParams && (target == ProcFamily::MySQL || target == ProcFamily::SQLServer))
      ft.add(FidelityLevel::ManualReviewRequired, "cursor", "Parameterized cursor " + curName, "Unparameterized CURSOR",
             "Target dialect does not support cursor parameters; pass values via procedure variables");
    const std::string paramPart = hasParams ? "(" + mapDataTypes(curParams, target) + ")" : "";
    if (target == ProcFamily::PostgreSQL) {
      kept += (kept.empty() ? "" : "\n") + curName + " CURSOR" + paramPart + " FOR " + mappedQuery + ";";
      ft.add(FidelityLevel::SemanticallyEquivalent, "cursor", "CURSOR declaration", "PL/pgSQL CURSOR FOR",
             "Converted cursor declaration to PostgreSQL syntax");
    } else if (isOracleLike(target)) {
      kept += (kept.empty() ? "" : "\n") + std::string("CURSOR ") + curName + paramPart + " IS " + mappedQuery + ";";
      ft.add(FidelityLevel::SemanticallyEquivalent, "cursor", "CURSOR declaration", "Oracle/Dameng CURSOR IS",
             "Converted cursor declaration to Oracle/Dameng syntax");
    } else if (target == ProcFamily::MySQL) {
      ctx.mysqlCursorDecls += (ctx.mysqlCursorDecls.empty() ? "  DECLARE " : "\n  DECLARE ") + curName + " CURSOR FOR " + mappedQuery + ";";
      ft.add(hasParams ? FidelityLevel::ManualReviewRequired : FidelityLevel::Approximate,
             "cursor", "CURSOR declaration", "MySQL DECLARE CURSOR FOR",
             "Lowered cursor declaration into MySQL declaration order (variables -> cursors -> handlers)");
    } else if (target == ProcFamily::SQLServer) {
      kept += (kept.empty() ? "" : "\n") + std::string("DECLARE ") + curName + " CURSOR LOCAL FAST_FORWARD FOR " + mappedQuery + ";";
      ft.add(hasParams ? FidelityLevel::ManualReviewRequired : FidelityLevel::Approximate,
             "cursor", "CURSOR declaration", "T-SQL DECLARE CURSOR LOCAL FAST_FORWARD FOR",
             "Converted cursor declaration to SQL Server LOCAL FAST_FORWARD cursor");
    }
  }
  declSection = kept;
}

std::string rewriteCursorForNamedLoops(std::string_view body, ProcFamily target, CursorContext &ctx,
                                       std::string &extraDecls, FidelityTracker &ft) {
  std::string out;
  out.reserve(body.size() + 64);
  for (std::size_t i = 0; i < body.size();) {
    const std::size_t next = skipProtectedSpan(body, i, false);
    if (next > i) { out.append(body.data() + i, next - i); i = next; continue; }
    if (matchKeywordAt(body, i, "FOR")) {
      std::size_t p = skipWsAndComments(body, i + 3);
      const std::string recName = readQualifiedIdent(body, p);
      p = skipWsAndComments(body, p);
      if (!recName.empty() && matchKeywordAt(body, p, "IN")) {
        std::size_t q = skipWsAndComments(body, p + 2);
        if (q < body.size() && body[q] != '(' && !matchKeywordAt(body, q, "SELECT") &&
            !matchKeywordAt(body, q, "WITH") && !matchKeywordAt(body, q, "REVERSE")) {
          const std::string curName = readQualifiedIdent(body, q);
          std::size_t afterCur = skipWsAndComments(body, q);
          if (!curName.empty() && matchKeywordAt(body, afterCur, "LOOP")) {
            const std::size_t bStart = afterCur + 4;
            int depth = 1;
            std::size_t endLoopStart = body.size(), afterEndLoop = body.size();
            for (std::size_t k = bStart; k < body.size();) {
              const std::size_t nx = skipProtectedSpan(body, k, false);
              if (nx > k) { k = nx; continue; }
              if (matchKeywordAt(body, k, "LOOP")) {
                std::size_t back = k;
                while (back > 0 && std::isspace(static_cast<unsigned char>(body[back - 1]))) --back;
                if (back >= 3 && matchKeywordAt(body, back - 3, "END")) {
                  if (--depth == 0) {
                    endLoopStart = back - 3;
                    afterEndLoop = skipWsAndComments(body, k + 4);
                    if (afterEndLoop < body.size() && body[afterEndLoop] == ';') ++afterEndLoop;
                    break;
                  }
                } else ++depth;
                k += 4;
                continue;
              }
              ++k;
            }
            const std::string loopBody = trim(body.substr(bStart, endLoopStart - bStart));
            if (target == ProcFamily::PostgreSQL) {
              if (extraDecls.find(recName + " RECORD") == std::string::npos)
                extraDecls += (extraDecls.empty() ? "  " : "\n  ") + recName + " RECORD;";
              ft.add(FidelityLevel::SemanticallyEquivalent, "cursor_loop", "FOR rec IN cursor LOOP",
                     "FOR rec IN cursor LOOP", "Preserved named cursor FOR loop in PL/pgSQL with RECORD declaration");
              out += "FOR " + recName + " IN " + curName + " LOOP\n    " + loopBody + "\n  END LOOP;";
            } else if (isOracleLike(target)) {
              out += "FOR " + recName + " IN " + curName + " LOOP\n    " + loopBody + "\n  END LOOP;";
            } else if (target == ProcFamily::MySQL) {
              ensureMysqlDoneVarAndHandler(ctx, curName);
              const std::string safe = sanitizeIdentLower(curName), safeRec = sanitizeIdentLower(recName);
              ft.add(FidelityLevel::ManualReviewRequired, "cursor_loop", "FOR rec IN cursor LOOP",
                     "OPEN / FETCH / LEAVE / CLOSE", "Lowered named cursor FOR loop to MySQL explicit cursor loop; specify FETCH INTO variables");
              out += "/* [Quesail Migration: Manual review - declare FETCH INTO variables matching cursor " + curName + "] */\n"
                     "  SET q_done_" + safe + " = 0;\n  OPEN " + curName + ";\n  q_loop_" + safeRec + ": LOOP\n"
                     "    FETCH " + curName + " INTO /* TODO: target variables */ @q_row_" + safeRec + ";\n"
                     "    IF q_done_" + safe + " = 1 THEN LEAVE q_loop_" + safeRec + "; END IF;\n    " + loopBody +
                     "\n  END LOOP q_loop_" + safeRec + ";\n  CLOSE " + curName + ";";
            } else if (target == ProcFamily::SQLServer) {
              const std::string safeRec = sanitizeIdentLower(recName);
              ft.add(FidelityLevel::ManualReviewRequired, "cursor_loop", "FOR rec IN cursor LOOP",
                     "OPEN / FETCH NEXT / WHILE @@FETCH_STATUS = 0", "Lowered named cursor FOR loop to SQL Server cursor loop; bind @variables");
              out += "/* [Quesail Migration: Manual review - bind @variables matching cursor " + curName + "] */\n"
                     "  OPEN " + curName + ";\n  FETCH NEXT FROM " + curName + " INTO /* TODO: @variables */ @q_row_" + safeRec + ";\n"
                     "  WHILE @@FETCH_STATUS = 0\n  BEGIN\n    " + loopBody + "\n    FETCH NEXT FROM " + curName + " INTO @q_row_" + safeRec + ";\n"
                     "  END;\n  CLOSE " + curName + ";\n  DEALLOCATE " + curName + ";";
            }
            i = afterEndLoop;
            continue;
          }
        }
      }
    }
    out.push_back(body[i++]);
  }
  return out;
}

std::string rewriteCursorOperationsAndAttrs(std::string_view body, ProcFamily source, ProcFamily target,
                                            CursorContext &ctx, FidelityTracker &ft) {
  return rewriteOutsideStrings(body, [&](std::string_view s, std::size_t i, std::size_t &end) -> std::optional<std::string> {
    if (source == ProcFamily::SQLServer && startsWithNoCase(s, i, "@@FETCH_STATUS") && isWordBoundaryAfter(s, i + 14)) {
      std::size_t op = skipWsAndComments(s, i + 14);
      bool eqZero = (op < s.size() && s[op] == '=');
      bool neZero = (op + 1 < s.size() && ((s[op] == '<' && s[op + 1] == '>') || (s[op] == '!' && s[op + 1] == '=')));
      if (eqZero || neZero) {
        std::size_t rhs = skipWsAndComments(s, op + (eqZero ? 1 : 2));
        if (rhs < s.size() && s[rhs] == '0' && isWordBoundaryAfter(s, rhs + 1)) {
          end = rhs + 1;
          const std::string cName = ctx.declaredCursors.empty() ? (target == ProcFamily::MySQL ? "cur" : "SQL") : ctx.declaredCursors.front();
          return mapCursorStatus(eqZero, false, cName, eqZero ? "@@FETCH_STATUS = 0" : "@@FETCH_STATUS <> 0", target, ctx, ft);
        }
      }
    }

    if (isIdentChar(s[i])) {
      std::size_t idEnd = i;
      while (idEnd < s.size() && isIdentChar(s[idEnd])) ++idEnd;
      if (idEnd < s.size() && s[idEnd] == '%') {
        const std::string curName(s.substr(i, idEnd - i));
        const bool isImplicit = equalsNoCase(curName, "SQL");
        const std::size_t attr = idEnd + 1;
        if (startsWithNoCase(s, attr, "NOTFOUND") && isWordBoundaryAfter(s, attr + 8)) {
          end = attr + 8;
          return mapCursorStatus(false, isImplicit, curName, curName + "%NOTFOUND", target, ctx, ft);
        }
        if (startsWithNoCase(s, attr, "FOUND") && isWordBoundaryAfter(s, attr + 5)) {
          end = attr + 5;
          return mapCursorStatus(true, isImplicit, curName, curName + "%FOUND", target, ctx, ft);
        }
        if (!isImplicit && startsWithNoCase(s, attr, "ROWCOUNT") && isWordBoundaryAfter(s, attr + 8)) {
          end = attr + 8;
          ft.add(FidelityLevel::ManualReviewRequired, "cursor", curName + "%ROWCOUNT", "manual counter",
                 "Target dialect does not expose cumulative per-cursor %ROWCOUNT; maintain a counter variable");
          if (target == ProcFamily::PostgreSQL) return "v_rowcount /* TODO: track " + curName + "%ROWCOUNT via counter */";
          if (target == ProcFamily::MySQL) return "ROW_COUNT() /* TODO: track " + curName + "%ROWCOUNT via counter */";
          if (target == ProcFamily::SQLServer) return "@@ROWCOUNT /* TODO: track " + curName + "%ROWCOUNT via counter */";
        }
        if (startsWithNoCase(s, attr, "ISOPEN") && isWordBoundaryAfter(s, attr + 6)) {
          end = attr + 6;
          if (target == ProcFamily::SQLServer) {
            ft.add(FidelityLevel::Approximate, "cursor", curName + "%ISOPEN", "CURSOR_STATUS('local', ...) >= 0",
                   "Converted %ISOPEN to SQL Server CURSOR_STATUS check");
            return "(CURSOR_STATUS('local', '" + curName + "') >= 0)";
          }
          if (target == ProcFamily::PostgreSQL || target == ProcFamily::MySQL) {
            ft.add(FidelityLevel::ManualReviewRequired, "cursor", curName + "%ISOPEN", "(manual state flag)",
                   "Target dialect has no %ISOPEN attribute; track open state with a boolean flag");
            return "FALSE /* TODO: track " + curName + "%ISOPEN manually */";
          }
        }
      }
    }

    if (matchKeywordAt(s, i, "FETCH")) {
      std::size_t p = skipWsAndComments(s, i + 5);
      bool hadNextFrom = false;
      if (matchKeywordAt(s, p, "NEXT")) {
        std::size_t q = skipWsAndComments(s, p + 4);
        if (matchKeywordAt(s, q, "FROM")) { p = skipWsAndComments(s, q + 4); hadNextFrom = true; }
      }
      const std::string curName = readQualifiedIdent(s, p);
      std::size_t intoPos = skipWsAndComments(s, p);
      if (!curName.empty() && matchKeywordAt(s, intoPos, "INTO")) {
        const std::size_t semi = findStatementSemi(s, intoPos + 4);
        const std::string targets = trim(s.substr(intoPos + 4, semi - (intoPos + 4)));
        end = semi;
        if (target == ProcFamily::SQLServer) {
          ft.add(FidelityLevel::SemanticallyEquivalent, "cursor", "FETCH ... INTO", "FETCH NEXT FROM ... INTO",
                 "Converted FETCH statement to SQL Server FETCH NEXT FROM syntax");
          return "FETCH NEXT FROM " + curName + " INTO " + rewriteFetchTargetList(targets, target);
        }
        if (hadNextFrom || source == ProcFamily::SQLServer) {
          ft.add(FidelityLevel::SemanticallyEquivalent, "cursor", "FETCH NEXT FROM ... INTO", "FETCH ... INTO",
                 "Normalized SQL Server FETCH NEXT FROM to target FETCH syntax");
          return "FETCH " + curName + " INTO " + rewriteFetchTargetList(targets, target);
        }
        if (target == ProcFamily::MySQL && containsCursorName(ctx.declaredCursors, curName))
          ensureMysqlDoneVarAndHandler(ctx, curName);
      }
    }

    if (matchKeywordAt(s, i, "CLOSE") && target == ProcFamily::SQLServer) {
      std::size_t p = skipWsAndComments(s, i + 5);
      const std::string curName = readQualifiedIdent(s, p);
      std::size_t after = skipWsAndComments(s, p);
      if (!curName.empty() && (after >= s.size() || s[after] == ';')) {
        end = after < s.size() ? after + 1 : after;
        ft.add(FidelityLevel::SemanticallyEquivalent, "cursor", "CLOSE", "CLOSE + DEALLOCATE",
               "Appended SQL Server DEALLOCATE after CLOSE cursor");
        return "CLOSE " + curName + ";\n  DEALLOCATE " + curName + ";";
      }
    }

    if (source == ProcFamily::SQLServer && target != ProcFamily::SQLServer && matchKeywordAt(s, i, "DEALLOCATE")) {
      std::size_t p = skipWsAndComments(s, i + 10);
      if (!matchKeywordAt(s, p, "PREPARE") && !readQualifiedIdent(s, p).empty()) {
        const std::size_t semi = findStatementSemi(s, p);
        end = semi < s.size() ? semi + 1 : semi;
        return std::string("");
      }
    }

    if (source == ProcFamily::PostgreSQL && matchKeywordAt(s, i, "FOUND") && isWordBoundaryAfter(s, i + 5)) {
      std::size_t back = i;
      while (back > 0 && std::isspace(static_cast<unsigned char>(s[back - 1]))) --back;
      if (!(back >= 3 && matchKeywordAt(s, back - 3, "NOT"))) {
        end = i + 5;
        if (isOracleLike(target)) return (ctx.declaredCursors.empty() ? "SQL" : ctx.declaredCursors.front()) + "%FOUND";
        if (target == ProcFamily::SQLServer) return ctx.declaredCursors.empty() ? std::string("(@@ROWCOUNT > 0)") : std::string("(@@FETCH_STATUS = 0)");
      }
    }
    return std::nullopt;
  });
}

std::string rewriteExceptionInspection(std::string_view body, ProcFamily source, ProcFamily target, FidelityTracker &ft) {
  (void)source;
  auto emitCode = [&](const char *src) -> std::optional<std::string> {
    if (target == ProcFamily::PostgreSQL) {
      ft.add(FidelityLevel::Approximate, "exception", src, "SQLSTATE", "PostgreSQL uses text SQLSTATE instead of numeric error code");
      return std::string("SQLSTATE");
    }
    if (target == ProcFamily::SQLServer) {
      ft.add(FidelityLevel::SemanticallyEquivalent, "exception", src, "ERROR_NUMBER()", "Mapped error code to SQL Server ERROR_NUMBER()");
      return std::string("ERROR_NUMBER()");
    }
    if (isOracleLike(target)) {
      ft.add(FidelityLevel::SemanticallyEquivalent, "exception", src, "SQLCODE", "Mapped error code to Oracle/Dameng SQLCODE");
      return std::string("SQLCODE");
    }
    ft.add(FidelityLevel::ManualReviewRequired, "exception", src, "GET DIAGNOSTICS CONDITION 1 @errno = MYSQL_ERRNO",
           "MySQL requires GET DIAGNOSTICS inside a handler instead of inline error code");
    return std::string("0 /* TODO: GET DIAGNOSTICS CONDITION 1 @errno = MYSQL_ERRNO */");
  };
  auto emitMsg = [&](const char *src) -> std::optional<std::string> {
    if (target == ProcFamily::SQLServer) {
      ft.add(FidelityLevel::SemanticallyEquivalent, "exception", src, "ERROR_MESSAGE()", "Mapped error message to SQL Server ERROR_MESSAGE()");
      return std::string("ERROR_MESSAGE()");
    }
    if (isOracleLike(target) || target == ProcFamily::PostgreSQL) {
      ft.add(FidelityLevel::SemanticallyEquivalent, "exception", src, "SQLERRM", "Mapped error message to SQLERRM");
      return std::string("SQLERRM");
    }
    ft.add(FidelityLevel::ManualReviewRequired, "exception", src, "GET DIAGNOSTICS CONDITION 1 @msg = MESSAGE_TEXT",
           "MySQL requires GET DIAGNOSTICS inside a handler instead of inline error message");
    return std::string("'' /* TODO: GET DIAGNOSTICS CONDITION 1 @msg = MESSAGE_TEXT */");
  };
  return rewriteOutsideStrings(body, [&](std::string_view s, std::size_t i, std::size_t &end) -> std::optional<std::string> {
    if (matchKeywordAt(s, i, "SQLCODE") && !isOracleLike(target)) { end = i + 7; return emitCode("SQLCODE"); }
    if (matchKeywordAt(s, i, "SQLERRM") && (target == ProcFamily::SQLServer || target == ProcFamily::MySQL)) { end = i + 7; return emitMsg("SQLERRM"); }
    if (matchKeywordAt(s, i, "ERROR_NUMBER")) {
      std::size_t p = skipWsAndComments(s, i + 12);
      if (p + 1 < s.size() && s[p] == '(' && s[p + 1] == ')' && target != ProcFamily::SQLServer) { end = p + 2; return emitCode("ERROR_NUMBER()"); }
    }
    if (matchKeywordAt(s, i, "ERROR_MESSAGE")) {
      std::size_t p = skipWsAndComments(s, i + 13);
      if (p + 1 < s.size() && s[p] == '(' && s[p + 1] == ')' && target != ProcFamily::SQLServer) { end = p + 2; return emitMsg("ERROR_MESSAGE()"); }
    }
    return std::nullopt;
  });
}

std::string mapExceptionConditionList(std::string_view rawCond, ProcFamily target, FidelityTracker &ft) {
  std::vector<std::string> parts;
  std::size_t start = 0;
  for (std::size_t i = 0; i < rawCond.size();) {
    const std::size_t nx = skipProtectedSpan(rawCond, i, false);
    if (nx > i) { i = nx; continue; }
    if (matchKeywordAt(rawCond, i, "OR")) { parts.push_back(trim(rawCond.substr(start, i - start))); start = i + 2; i += 2; continue; }
    ++i;
  }
  parts.push_back(trim(rawCond.substr(start)));
  std::string out;
  for (const auto &part : parts) {
    if (part.empty()) continue;
    const std::string up = upperStr(part);
    if (up == "NO_DATA_FOUND" || up == "NOT FOUND") {
      if (target == ProcFamily::SQLServer)
        ft.add(FidelityLevel::ManualReviewRequired, "exception", "NO_DATA_FOUND", "BEGIN CATCH",
               "SQL Server SELECT returning 0 rows does not enter CATCH; check @@ROWCOUNT = 0 explicitly");
      else if (target == ProcFamily::MySQL)
        ft.add(FidelityLevel::Approximate, "exception", "NO_DATA_FOUND", "DECLARE EXIT HANDLER FOR NOT FOUND",
               "MySQL EXIT HANDLER exits the BEGIN block immediately and NOT FOUND also fires on cursor exhaustion");
    }
    if (!out.empty()) out += (target == ProcFamily::MySQL ? ", " : " OR ");
    out += mapExceptionName(part, target);
  }
  return out.empty() ? mapExceptionName(rawCond, target) : out;
}

std::string rewriteDynamicSqlAdvanced(std::string_view body, ProcFamily source, ProcFamily target, FidelityTracker &ft) {
  auto parseTail = [](std::string_view clause, std::string &sqlExpr, std::string &intoTargets,
                      bool &intoStrict, std::vector<std::string> &usingArgs, bool &hasOutBind) {
    const std::size_t intoPos = findTopLevelKeyword(clause, 0, "INTO");
    const std::size_t usingPos = findTopLevelKeyword(clause, 0, "USING");
    const std::size_t sqlEnd = std::min(intoPos, usingPos);
    sqlExpr = trim(clause.substr(0, sqlEnd == std::string_view::npos ? clause.size() : sqlEnd));
    if (intoPos != std::string_view::npos) {
      std::size_t tStart = skipWsAndComments(clause, intoPos + 4);
      if (matchKeywordAt(clause, tStart, "STRICT")) { intoStrict = true; tStart = skipWsAndComments(clause, tStart + 6); }
      const std::size_t tEnd = (usingPos != std::string_view::npos && usingPos > intoPos) ? usingPos : clause.size();
      intoTargets = trim(clause.substr(tStart, tEnd - tStart));
    }
    if (usingPos != std::string_view::npos) {
      for (const auto &a : splitTopLevelArgs(clause.substr(usingPos + 5))) {
        bool outFlag = false;
        std::string clean = stripOracleBindMode(a, outFlag);
        if (outFlag) hasOutBind = true;
        if (!clean.empty()) usingArgs.push_back(std::move(clean));
      }
    }
  };
  return rewriteOutsideStrings(body, [&](std::string_view s, std::size_t i, std::size_t &end) -> std::optional<std::string> {
    if (matchKeywordAt(s, i, "EXECUTE")) {
      std::size_t q = skipWsAndComments(s, i + 7);
      const bool isImm = matchKeywordAt(s, q, "IMMEDIATE");
      if (isImm || (source == ProcFamily::PostgreSQL && !matchKeywordAt(s, q, "FUNCTION") && !matchKeywordAt(s, q, "PROCEDURE"))) {
        const std::size_t start = isImm ? q + 9 : q;
        const std::size_t semi = findStatementSemi(s, start);
        std::string sqlExpr, intoTargets;
        bool strict = false, hasOut = false;
        std::vector<std::string> usingArgs;
        parseTail(s.substr(start, semi - start), sqlExpr, intoTargets, strict, usingArgs, hasOut);
        end = semi;
        return formatDynamicTarget(sqlExpr, intoTargets, strict, usingArgs, hasOut, source, target, ft);
      }
    }
    if (source == ProcFamily::SQLServer && (matchKeywordAt(s, i, "EXEC") || matchKeywordAt(s, i, "EXECUTE"))) {
      std::size_t q = skipWsAndComments(s, i + (matchKeywordAt(s, i, "EXECUTE") ? 7 : 4));
      if (matchKeywordAt(s, q, "SP_EXECUTESQL")) {
        q = skipWsAndComments(s, q + 13);
        const std::size_t semi = findStatementSemi(s, q);
        const auto args = splitTopLevelArgs(s.substr(q, semi - q));
        if (!args.empty()) {
          std::vector<std::string> usingArgs;
          for (std::size_t k = 2; k < args.size(); ++k) {
            const std::size_t eq = args[k].find('=');
            usingArgs.push_back(eq == std::string::npos ? trim(args[k]) : trim(args[k].substr(eq + 1)));
          }
          end = semi;
          return formatDynamicTarget(args[0], "", false, usingArgs, false, source, target, ft);
        }
      }
    }
    if (source == ProcFamily::MySQL && matchKeywordAt(s, i, "PREPARE")) {
      std::size_t q = skipWsAndComments(s, i + 7);
      const std::string stmtName = readQualifiedIdent(s, q);
      q = skipWsAndComments(s, q);
      if (!stmtName.empty() && matchKeywordAt(s, q, "FROM")) {
        const std::size_t semi = findStatementSemi(s, q + 4);
        const std::string expr = trim(s.substr(q + 4, semi - (q + 4)));
        std::vector<std::string> usingArgs;
        std::size_t nextPos = semi < s.size() ? skipWsAndComments(s, semi + 1) : semi;
        if (matchKeywordAt(s, nextPos, "EXECUTE")) {
          std::size_t ex = skipWsAndComments(s, nextPos + 7);
          if (equalsNoCase(readQualifiedIdent(s, ex), stmtName)) {
            const std::size_t exSemi = findStatementSemi(s, ex);
            const std::size_t up = findTopLevelKeyword(s.substr(ex, exSemi - ex), 0, "USING");
            if (up != std::string_view::npos) usingArgs = splitTopLevelArgs(s.substr(ex + up + 5, exSemi - (ex + up + 5)));
            nextPos = exSemi < s.size() ? skipWsAndComments(s, exSemi + 1) : exSemi;
          }
        }
        if (matchKeywordAt(s, nextPos, "DEALLOCATE")) {
          std::size_t dp = skipWsAndComments(s, nextPos + 10);
          if (matchKeywordAt(s, dp, "PREPARE") && equalsNoCase(readQualifiedIdent(s, dp = skipWsAndComments(s, dp + 7)), stmtName))
            nextPos = findStatementSemi(s, dp);
        }
        end = nextPos;
        return formatDynamicTarget(expr, "", false, usingArgs, false, source, target, ft);
      }
    }
    return std::nullopt;
  });
}

std::string rewriteTriggerPredicates(std::string_view text, ProcFamily source, ProcFamily target, FidelityTracker &ft) {
  return rewriteOutsideStrings(text, [&](std::string_view s, std::size_t i, std::size_t &end) -> std::optional<std::string> {
    if (source == ProcFamily::PostgreSQL && matchKeywordAt(s, i, "TG_OP")) {
      std::size_t eq = skipWsAndComments(s, i + 5);
      if (eq < s.size() && s[eq] == '=') {
        std::size_t lit = skipWsAndComments(s, eq + 1);
        std::size_t litEnd = skipProtectedSpan(s, lit, false);
        const std::string op = upperStr(stripQuotes(s.substr(lit, litEnd - lit)));
        if (litEnd > lit && (op == "INSERT" || op == "UPDATE" || op == "DELETE")) {
          end = litEnd;
          return mapTriggerOpToTarget(op, target, ft, "TG_OP = '" + op + "'");
        }
      }
    }
    if (matchKeywordAt(s, i, "UPDATING")) {
      std::size_t p = skipWsAndComments(s, i + 8);
      if (p < s.size() && s[p] == '(') {
        const std::size_t close = findMatchingParen(s, p);
        if (close != std::string_view::npos) {
          const std::string col = stripQuotes(s.substr(p + 1, close - p - 1));
          end = close + 1;
          if (target == ProcFamily::PostgreSQL) {
            ft.add(FidelityLevel::Approximate, "trigger", "UPDATING('" + col + "')",
                   "TG_OP = 'UPDATE' AND NEW." + col + " IS DISTINCT FROM OLD." + col,
                   "Converted UPDATING(col) to value-change check (differs when column is set to same value)");
            return "(TG_OP = 'UPDATE' AND NEW." + col + " IS DISTINCT FROM OLD." + col + ")";
          }
          if (target == ProcFamily::SQLServer) {
            ft.add(FidelityLevel::SemanticallyEquivalent, "trigger", "UPDATING('" + col + "')",
                   "UPDATE(" + col + ")", "Converted UPDATING(col) to SQL Server UPDATE(col)");
            return "UPDATE(" + col + ")";
          }
          if (target == ProcFamily::MySQL) {
            ft.add(FidelityLevel::ManualReviewRequired, "trigger", "UPDATING('" + col + "')",
                   "NEW." + col + " <=> OLD." + col, "MySQL lacks UPDATING(col); compare NOT (NEW.col <=> OLD.col)");
            return "(NOT (NEW." + col + " <=> OLD." + col + "))";
          }
        }
      }
      end = i + 8;
      if (!isOracleLike(target)) return mapTriggerOpToTarget("UPDATE", target, ft, "UPDATING");
    }
    if (matchKeywordAt(s, i, "INSERTING") && !isOracleLike(target)) {
      end = i + 9;
      return mapTriggerOpToTarget("INSERT", target, ft, "INSERTING");
    }
    if (matchKeywordAt(s, i, "DELETING") && !isOracleLike(target)) {
      end = i + 8;
      return mapTriggerOpToTarget("DELETE", target, ft, "DELETING");
    }
    return std::nullopt;
  });
}

void recordTriggerCompatibilityWarnings(const std::string &triggerTiming, const std::string &triggerEvents,
                                        bool forEachRow, ProcFamily source, ProcFamily target,
                                        std::string &extraHeaderComment, FidelityTracker &ft) {
  (void)source;
  if (target != ProcFamily::MySQL) return;
  const std::string evUp = upperStr(triggerEvents);
  if (evUp.find(" OR ") != std::string::npos || evUp.find(',') != std::string::npos) {
    ft.add(FidelityLevel::ManualReviewRequired, "trigger", "Combined trigger events (" + triggerEvents + ")",
           "Separate MySQL triggers per event",
           "MySQL supports only one DML event per trigger; split into separate INSERT/UPDATE/DELETE triggers");
    extraHeaderComment += "-- [Quesail Migration: Manual review - MySQL does not support combined DML event triggers (" +
                          triggerEvents + "); split into separate INSERT/UPDATE/DELETE triggers]\n";
  }
  if (upperStr(triggerTiming) == "INSTEAD OF") {
    ft.add(FidelityLevel::ManualReviewRequired, "trigger", "INSTEAD OF trigger", "(unsupported in MySQL)",
           "MySQL does not support INSTEAD OF triggers; refactor via updatable view or stored procedure");
    extraHeaderComment += "-- [Quesail Migration: Manual review - MySQL does not support INSTEAD OF triggers]\n";
  }
  if (!forEachRow)
    ft.add(FidelityLevel::ManualReviewRequired, "trigger", "FOR EACH STATEMENT trigger", "FOR EACH ROW",
           "MySQL supports FOR EACH ROW triggers only; verify statement-level semantics");
}

void rewriteTransactionBoundaries(std::string &declSection, std::string &bodySection, ProcFamily source,
                                  ProcFamily target, bool isTrigger, bool isFunction, FidelityTracker &ft) {
  auto process = [&](std::string &text) {
    text = rewriteOutsideStrings(text, [&](std::string_view s, std::size_t i, std::size_t &end) -> std::optional<std::string> {
      if (matchKeywordAt(s, i, "PRAGMA") && matchKeywordAt(s, skipWsAndComments(s, i + 6), "AUTONOMOUS_TRANSACTION")) {
        const std::size_t semi = findStatementSemi(s, skipWsAndComments(s, i + 6) + 22);
        end = semi < s.size() ? semi + 1 : semi;
        if (isOracleLike(target)) {
          ft.add(FidelityLevel::SemanticallyEquivalent, "transaction", "PRAGMA AUTONOMOUS_TRANSACTION",
                 "PRAGMA AUTONOMOUS_TRANSACTION", "Preserved autonomous transaction pragma for Oracle/Dameng");
          return std::string("PRAGMA AUTONOMOUS_TRANSACTION;");
        }
        const std::string g = target == ProcFamily::PostgreSQL ? "use dblink / postgres_fdw side-session or external worker connection"
                            : target == ProcFamily::MySQL ? "use a separate client connection / side-session (MySQL has no autonomous transactions)"
                            : "use a loopback linked server, separate connection, or Service Broker side-session";
        ft.add(FidelityLevel::ManualReviewRequired, "transaction", "PRAGMA AUTONOMOUS_TRANSACTION", "(removed - HIGH RISK)",
               "HIGH RISK: autonomous transactions have no native equivalent in target dialect; " + g);
        ft.notes.push_back("HIGH RISK: PRAGMA AUTONOMOUS_TRANSACTION removed; " + g + ".");
        return "/* [Quesail Migration: HIGH RISK - PRAGMA AUTONOMOUS_TRANSACTION removed; " + g + "] */";
      }
      if (matchKeywordAt(s, i, "SAVEPOINT")) {
        std::size_t q = skipWsAndComments(s, i + 9);
        const std::string sp = readQualifiedIdent(s, q);
        if (!sp.empty()) {
          end = q;
          if (target == ProcFamily::SQLServer) {
            ft.add(FidelityLevel::SemanticallyEquivalent, "transaction", "SAVEPOINT", "SAVE TRANSACTION",
                   "Converted SAVEPOINT to SQL Server SAVE TRANSACTION");
            return "SAVE TRANSACTION " + sp;
          }
          if (target == ProcFamily::PostgreSQL)
            ft.add(FidelityLevel::ManualReviewRequired, "transaction", "SAVEPOINT", "BEGIN ... EXCEPTION (subtransaction)",
                   "PL/pgSQL forbids explicit SAVEPOINT inside routines; rewrite with nested BEGIN..EXCEPTION block");
          else ft.add(FidelityLevel::SemanticallyEquivalent, "transaction", "SAVEPOINT", "SAVEPOINT", "Preserved SAVEPOINT");
          return "SAVEPOINT " + sp;
        }
      }
      if (source == ProcFamily::SQLServer && matchKeywordAt(s, i, "SAVE")) {
        std::size_t q = skipWsAndComments(s, i + 4);
        if (matchKeywordAt(s, q, "TRANSACTION") || matchKeywordAt(s, q, "TRAN")) {
          q = skipWsAndComments(s, q + (matchKeywordAt(s, q, "TRANSACTION") ? 11 : 4));
          const std::string sp = readQualifiedIdent(s, q);
          if (!sp.empty() && target != ProcFamily::SQLServer) {
            end = q;
            ft.add(target == ProcFamily::PostgreSQL ? FidelityLevel::ManualReviewRequired : FidelityLevel::SemanticallyEquivalent,
                   "transaction", "SAVE TRANSACTION", "SAVEPOINT", "Converted SQL Server SAVE TRANSACTION to SAVEPOINT");
            return "SAVEPOINT " + sp;
          }
        }
      }
      if (matchKeywordAt(s, i, "ROLLBACK")) {
        std::size_t q = skipWsAndComments(s, i + 8);
        const bool hadWork = matchKeywordAt(s, q, "WORK");
        if (hadWork) q = skipWsAndComments(s, q + 4);
        if (matchKeywordAt(s, q, "TO")) {
          q = skipWsAndComments(s, q + 2);
          if (matchKeywordAt(s, q, "SAVEPOINT")) q = skipWsAndComments(s, q + 9);
          const std::string sp = readQualifiedIdent(s, q);
          if (!sp.empty()) {
            end = q;
            if (target == ProcFamily::SQLServer) {
              ft.add(FidelityLevel::Approximate, "transaction", "ROLLBACK TO SAVEPOINT", "ROLLBACK TRANSACTION",
                     "Converted ROLLBACK TO SAVEPOINT to SQL Server ROLLBACK TRANSACTION");
              return "ROLLBACK TRANSACTION " + sp;
            }
            if (target == ProcFamily::PostgreSQL)
              ft.add(FidelityLevel::ManualReviewRequired, "transaction", "ROLLBACK TO SAVEPOINT", "BEGIN ... EXCEPTION",
                     "PL/pgSQL forbids explicit ROLLBACK TO SAVEPOINT inside routines; use nested BEGIN..EXCEPTION");
            else ft.add(FidelityLevel::SemanticallyEquivalent, "transaction", "ROLLBACK TO SAVEPOINT",
                        "ROLLBACK TO SAVEPOINT", "Preserved savepoint rollback");
            return "ROLLBACK TO SAVEPOINT " + sp;
          }
        }
        if (source == ProcFamily::SQLServer && (matchKeywordAt(s, q, "TRANSACTION") || matchKeywordAt(s, q, "TRAN"))) {
          const std::size_t kwLen = matchKeywordAt(s, q, "TRANSACTION") ? 11 : 4;
          std::size_t spPos = skipWsAndComments(s, q + kwLen), spEnd = spPos;
          const std::string sp = readQualifiedIdent(s, spEnd);
          if (!sp.empty() && !matchKeywordAt(sp, 0, "END") && !matchKeywordAt(sp, 0, "IF") && !matchKeywordAt(sp, 0, "BEGIN")) {
            if (target != ProcFamily::SQLServer) {
              end = spEnd;
              ft.add(target == ProcFamily::PostgreSQL ? FidelityLevel::ManualReviewRequired : FidelityLevel::Approximate,
                     "transaction", "ROLLBACK TRANSACTION <savepoint>", "ROLLBACK TO SAVEPOINT",
                     "Converted named SQL Server ROLLBACK TRANSACTION to ROLLBACK TO SAVEPOINT");
              return "ROLLBACK TO SAVEPOINT " + sp;
            }
          } else if (target != ProcFamily::SQLServer) {
            end = q + kwLen;
            if (isFunction || isTrigger)
              ft.add(FidelityLevel::ManualReviewRequired, "transaction", "ROLLBACK", "ROLLBACK",
                     "Target dialect forbids ROLLBACK inside functions or triggers");
            return std::string("ROLLBACK");
          }
        }
        if (q >= s.size() || s[q] == ';') {
          end = q;
          if (isTrigger || (isFunction && (target == ProcFamily::PostgreSQL || target == ProcFamily::MySQL)))
            ft.add(FidelityLevel::ManualReviewRequired, "transaction", "ROLLBACK",
                   target == ProcFamily::SQLServer ? "ROLLBACK TRANSACTION" : "ROLLBACK",
                   "ROLLBACK inside a function or trigger is forbidden or rolls back the outer statement");
          if (target == ProcFamily::SQLServer) return std::string("ROLLBACK TRANSACTION");
          if (hadWork) return std::string("ROLLBACK");
        }
      }
      if (matchKeywordAt(s, i, "COMMIT")) {
        std::size_t q = skipWsAndComments(s, i + 6);
        if (matchKeywordAt(s, q, "WORK") || matchKeywordAt(s, q, "TRANSACTION") || matchKeywordAt(s, q, "TRAN"))
          q = skipWsAndComments(s, q + (matchKeywordAt(s, q, "TRANSACTION") ? 11 : 4));
        if (q >= s.size() || s[q] == ';') {
          end = q;
          if (isTrigger || (isFunction && (target == ProcFamily::PostgreSQL || target == ProcFamily::MySQL)))
            ft.add(FidelityLevel::ManualReviewRequired, "transaction", "COMMIT",
                   target == ProcFamily::SQLServer ? "COMMIT TRANSACTION" : "COMMIT",
                   "COMMIT inside a function or trigger is forbidden in target dialect; move transaction control to caller");
          else if (target == ProcFamily::PostgreSQL)
            ft.add(FidelityLevel::Approximate, "transaction", "COMMIT", "COMMIT",
                   "PostgreSQL allows COMMIT only in top-level procedures outside EXCEPTION blocks");
          return target == ProcFamily::SQLServer ? std::string("COMMIT TRANSACTION") : std::string("COMMIT");
        }
      }
      return std::nullopt;
    });
  };
  process(declSection);
  process(bodySection);
}

std::string rewriteLoopExitAndWhile(std::string_view body, ProcFamily target, FidelityTracker &ft) {
  if (isOracleLike(target) || target == ProcFamily::PostgreSQL) return std::string(body);
  bool needMysqlLabel = false;
  std::string out = rewriteOutsideStrings(body, [&](std::string_view s, std::size_t i, std::size_t &end) -> std::optional<std::string> {
    if (matchKeywordAt(s, i, "EXIT")) {
      std::size_t q = skipWsAndComments(s, i + 4);
      if (matchKeywordAt(s, q, "WHEN")) {
        const std::size_t semi = findStatementSemi(s, q + 4);
        const std::string cond = trim(s.substr(q + 4, semi - (q + 4)));
        end = semi;
        if (target == ProcFamily::SQLServer) {
          ft.add(FidelityLevel::SemanticallyEquivalent, "control_flow", "EXIT WHEN", "IF ... BREAK",
                 "Converted EXIT WHEN to SQL Server IF ... BREAK");
          return "IF " + cond + " BREAK";
        }
        needMysqlLabel = true;
        ft.add(FidelityLevel::Approximate, "control_flow", "EXIT WHEN", "IF ... THEN LEAVE q_loop",
               "Converted EXIT WHEN to MySQL labeled LEAVE statement");
        return "IF " + cond + " THEN LEAVE q_loop; END IF";
      }
    }
    return std::nullopt;
  });
  if (target == ProcFamily::SQLServer) {
    return rewriteOutsideStrings(out, [](std::string_view s, std::size_t i, std::size_t &end) -> std::optional<std::string> {
      if (matchKeywordAt(s, i, "END")) {
        std::size_t q = skipWsAndComments(s, i + 3);
        if (matchKeywordAt(s, q, "LOOP")) { end = q + 4; return std::string("END"); }
      }
      if (matchKeywordAt(s, i, "LOOP")) {
        std::size_t back = i;
        while (back > 0 && std::isspace(static_cast<unsigned char>(s[back - 1]))) --back;
        if (!(back >= 3 && matchKeywordAt(s, back - 3, "END"))) { end = i + 4; return std::string("WHILE 1 = 1\n  BEGIN"); }
      }
      return std::nullopt;
    });
  }
  if (target == ProcFamily::MySQL && needMysqlLabel) {
    bool labelled = false;
    return rewriteOutsideStrings(out, [&](std::string_view s, std::size_t i, std::size_t &end) -> std::optional<std::string> {
      if (labelled && matchKeywordAt(s, i, "END")) {
        std::size_t q = skipWsAndComments(s, i + 3);
        std::size_t after = skipWsAndComments(s, q + 4);
        if (matchKeywordAt(s, q, "LOOP") && (after >= s.size() || s[after] == ';')) {
          end = q + 4; labelled = false; return std::string("END LOOP q_loop");
        }
      }
      if (!labelled && matchKeywordAt(s, i, "LOOP")) {
        std::size_t back = i;
        while (back > 0 && std::isspace(static_cast<unsigned char>(s[back - 1]))) --back;
        const bool skip = (back >= 3 && matchKeywordAt(s, back - 3, "END")) ||
                          (back > 0 && (s[back - 1] == ':' || isIdentChar(s[back - 1])));
        if (!skip) { end = i + 4; labelled = true; return std::string("q_loop: LOOP"); }
      }
      return std::nullopt;
    });
  }
  return out;
}

} // namespace quesail::sql::compiler::procedural_portable_detail
