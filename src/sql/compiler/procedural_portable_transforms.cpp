#include "procedural_portable_converter.hpp"
#include <cstdlib>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace quesail::sql::compiler::procedural_portable_detail {

std::string mapDataTypes(std::string_view text, ProcFamily target) {
  return rewriteOutsideStrings(text, [target](std::string_view s, std::size_t i, std::size_t &end) -> std::optional<std::string> {
    if (matchKeywordAt(s, i, "VARCHAR2") || matchKeywordAt(s, i, "NVARCHAR2")) {
      const bool n = toUpperChar(s[i]) == 'N';
      end = i + (n ? 9 : 8);
      if (target == ProcFamily::Oracle || target == ProcFamily::Dameng) return std::nullopt;
      return n ? std::string("NVARCHAR") : std::string("VARCHAR");
    }
    if (matchKeywordAt(s, i, "NUMBER")) {
      end = i + 6;
      if (target == ProcFamily::Oracle || target == ProcFamily::Dameng) return std::nullopt;
      return target == ProcFamily::PostgreSQL ? std::string("NUMERIC") : std::string("DECIMAL");
    }
    if (matchKeywordAt(s, i, "CLOB")) {
      end = i + 4;
      if (target == ProcFamily::PostgreSQL) return std::string("TEXT");
      if (target == ProcFamily::MySQL) return std::string("LONGTEXT");
      if (target == ProcFamily::SQLServer) return std::string("NVARCHAR(MAX)");
      return std::nullopt;
    }
    if (matchKeywordAt(s, i, "BLOB") || matchKeywordAt(s, i, "BYTEA")) {
      end = i + (matchKeywordAt(s, i, "BLOB") ? 4 : 5);
      if (target == ProcFamily::PostgreSQL) return std::string("BYTEA");
      if (target == ProcFamily::MySQL) return std::string("LONGBLOB");
      if (target == ProcFamily::SQLServer) return std::string("VARBINARY(MAX)");
      if (target == ProcFamily::Oracle || target == ProcFamily::Dameng) return std::string("BLOB");
      return std::nullopt;
    }
    if (matchKeywordAt(s, i, "TEXT") && (target == ProcFamily::Oracle || target == ProcFamily::Dameng)) {
      end = i + 4;
      return std::string("CLOB");
    }
    if (matchKeywordAt(s, i, "SYSDATE")) {
      end = i + 7;
      if (target == ProcFamily::PostgreSQL) return std::string("CURRENT_TIMESTAMP");
      if (target == ProcFamily::MySQL) return std::string("NOW()");
      if (target == ProcFamily::SQLServer) return std::string("GETDATE()");
      return std::nullopt;
    }
    if (matchKeywordAt(s, i, "GETDATE")) {
      std::size_t p = skipWsAndComments(s, i + 7);
      if (p + 1 < s.size() && s[p] == '(' && s[p + 1] == ')') {
        end = p + 2;
        if (target == ProcFamily::PostgreSQL) return std::string("CURRENT_TIMESTAMP");
        if (target == ProcFamily::MySQL) return std::string("NOW()");
        if (isOracleLike(target)) return std::string("SYSDATE");
      }
    }
    if (matchKeywordAt(s, i, "NVL")) {
      std::size_t p = skipWsAndComments(s, i + 3);
      if (p < s.size() && s[p] == '(') {
        end = i + 3;
        if (target == ProcFamily::PostgreSQL) return std::string("COALESCE");
        if (target == ProcFamily::MySQL) return std::string("IFNULL");
        if (target == ProcFamily::SQLServer) return std::string("ISNULL");
      }
    }
    return std::nullopt;
  });
}

// Rewrites trigger row references (:NEW./:OLD. <-> NEW./OLD. <-> INSERTED./DELETED.)
std::string rewriteTriggerRefs(std::string_view text, ProcFamily source, ProcFamily target, FidelityTracker &ft) {
  bool changed = false;
  auto out = rewriteOutsideStrings(text, [&](std::string_view s, std::size_t i, std::size_t &end) -> std::optional<std::string> {
    auto emitRef = [&](bool isNew) -> std::string {
      changed = true;
      if (isOracleLike(target)) return isNew ? ":NEW." : ":OLD.";
      if (target == ProcFamily::SQLServer) return isNew ? "INSERTED." : "DELETED.";
      return isNew ? "NEW." : "OLD.";
    };
    if (s[i] == ':' && i + 1 < s.size()) {
      std::size_t p = i + 1;
      if (matchKeywordAt(s, p, "NEW") || matchKeywordAt(s, p, "OLD")) {
        const bool isNew = toUpperChar(s[p]) == 'N';
        std::size_t dot = skipWsAndComments(s, p + 3);
        if (dot < s.size() && s[dot] == '.') {
          end = dot + 1;
          return emitRef(isNew);
        }
      }
    }
    if (matchKeywordAt(s, i, "INSERTED") || matchKeywordAt(s, i, "DELETED")) {
      const bool isNew = toUpperChar(s[i]) == 'I';
      std::size_t dot = skipWsAndComments(s, i + (isNew ? 8 : 7));
      if (dot < s.size() && s[dot] == '.') {
        end = dot + 1;
        return emitRef(isNew);
      }
    }
    if ((source == ProcFamily::PostgreSQL || source == ProcFamily::MySQL) &&
        (matchKeywordAt(s, i, "NEW") || matchKeywordAt(s, i, "OLD"))) {
      const bool isNew = toUpperChar(s[i]) == 'N';
      std::size_t dot = skipWsAndComments(s, i + 3);
      if (dot < s.size() && s[dot] == '.') {
        end = dot + 1;
        return emitRef(isNew);
      }
    }
    return std::nullopt;
  });
  if (changed) {
    const std::string srcRef = isOracleLike(source) ? ":NEW/:OLD" : (source == ProcFamily::SQLServer ? "INSERTED/DELETED" : "NEW/OLD");
    const std::string dstRef = isOracleLike(target) ? ":NEW/:OLD" : (target == ProcFamily::SQLServer ? "INSERTED/DELETED" : "NEW/OLD");
    if (target == ProcFamily::SQLServer) {
      ft.add(FidelityLevel::ManualReviewRequired, "trigger", srcRef, dstRef,
             "SQL Server triggers are statement-level (multi-row); verify INSERTED/DELETED set-based joins");
    } else if (srcRef != dstRef) {
      ft.add(FidelityLevel::SemanticallyEquivalent, "trigger", srcRef, dstRef,
             "Converted trigger row reference syntax");
    }
  }
  return out;
}

std::string mapExceptionName(std::string_view rawName, ProcFamily target) {
  const std::string trimmed = trim(rawName);
  const std::string u = upperStr(trimmed);
  if (u == "NO_DATA_FOUND" || u == "NOT FOUND" || u == "100") {
    if (target == ProcFamily::PostgreSQL) return "no_data_found";
    if (target == ProcFamily::MySQL) return "NOT FOUND";
    if (isOracleLike(target)) return "NO_DATA_FOUND";
    return "/* NO_DATA_FOUND */ 100";
  }
  if (u == "DUP_VAL_ON_INDEX" || u == "UNIQUE_VIOLATION" ||
      u == "SQLSTATE '23000'" || u == "SQLSTATE'23000'" || u == "2627" || u == "2601") {
    if (target == ProcFamily::PostgreSQL) return "unique_violation";
    if (target == ProcFamily::MySQL) return "SQLSTATE '23000'";
    if (isOracleLike(target)) return "DUP_VAL_ON_INDEX";
    return "2627";
  }
  if (u == "ZERO_DIVIDE" || u == "DIVISION_BY_ZERO" ||
      u == "SQLSTATE '22012'" || u == "SQLSTATE'22012'" || u == "8134") {
    if (target == ProcFamily::PostgreSQL) return "division_by_zero";
    if (target == ProcFamily::MySQL) return "SQLSTATE '22012'";
    if (isOracleLike(target)) return "ZERO_DIVIDE";
    return "8134";
  }
  if (u == "TOO_MANY_ROWS" ||
      u == "SQLSTATE '21000'" || u == "SQLSTATE'21000'" || u == "512") {
    if (target == ProcFamily::PostgreSQL) return "too_many_rows";
    if (target == ProcFamily::MySQL) return "SQLSTATE '21000'";
    if (isOracleLike(target)) return "TOO_MANY_ROWS";
    return "512";
  }
  if (u == "VALUE_ERROR" || u == "INVALID_NUMBER" || u == "INVALID_TEXT_REPRESENTATION" ||
      u == "DATA_EXCEPTION" || u == "SQLSTATE '22000'" || u == "SQLSTATE'22000'" ||
      u == "SQLSTATE '22P02'" || u == "SQLSTATE'22P02'" || u == "245" || u == "8114") {
    if (target == ProcFamily::PostgreSQL) return "invalid_text_representation";
    if (target == ProcFamily::MySQL) return "SQLSTATE '22000'";
    if (isOracleLike(target)) return "VALUE_ERROR";
    return "245";
  }
  if (u == "OTHERS" || u == "SQLEXCEPTION") {
    if (target == ProcFamily::PostgreSQL) return "OTHERS";
    if (target == ProcFamily::MySQL) return "SQLEXCEPTION";
    if (isOracleLike(target)) return "OTHERS";
    return "OTHERS";
  }
  return trimmed;
}

// Reads a statement ending at ';' at top-level parenthesis depth starting at `pos`.
std::size_t findStatementSemi(std::string_view s, std::size_t pos) {
  int depth = 0;
  for (std::size_t i = pos; i < s.size();) {
    const std::size_t next = skipProtectedSpan(s, i, false);
    if (next > i) {
      i = next;
      continue;
    }
    if (s[i] == '(') ++depth;
    else if (s[i] == ')') { if (depth > 0) --depth; }
    else if (s[i] == ';' && depth == 0) return i;
    ++i;
  }
  return s.size();
}

// Converts RAISE_APPLICATION_ERROR / RAISE EXCEPTION / SIGNAL SQLSTATE / THROW
std::string rewriteErrorRaising(std::string_view body, ProcFamily source, ProcFamily target, FidelityTracker &ft) {
  return rewriteOutsideStrings(body, [&](std::string_view s, std::size_t i, std::size_t &end) -> std::optional<std::string> {
    // Oracle / Dameng: RAISE_APPLICATION_ERROR(-20001, 'msg')
    if (matchKeywordAt(s, i, "RAISE_APPLICATION_ERROR")) {
      std::size_t open = skipWsAndComments(s, i + 23);
      if (open < s.size() && s[open] == '(') {
        std::size_t close = findMatchingParen(s, open);
        if (close != std::string_view::npos) {
          const auto args = splitTopLevelArgs(s.substr(open + 1, close - open - 1));
          const std::string codeStr = args.size() >= 1 ? args[0] : "-20001";
          const std::string msgStr = args.size() >= 2 ? args[1] : "'Application error'";
          end = close + 1;
          if (target == ProcFamily::PostgreSQL) {
            ft.add(FidelityLevel::Approximate, "exception", "RAISE_APPLICATION_ERROR", "RAISE EXCEPTION",
                   "Converted Oracle RAISE_APPLICATION_ERROR to PostgreSQL RAISE EXCEPTION with ERRCODE 'P0001'");
            return "RAISE EXCEPTION '%', " + msgStr + " USING ERRCODE = 'P0001'";
          }
          if (target == ProcFamily::MySQL) {
            ft.add(FidelityLevel::Approximate, "exception", "RAISE_APPLICATION_ERROR", "SIGNAL SQLSTATE",
                   "Converted RAISE_APPLICATION_ERROR to MySQL SIGNAL SQLSTATE '45000'");
            return "SIGNAL SQLSTATE '45000' SET MESSAGE_TEXT = " + msgStr;
          }
          if (target == ProcFamily::SQLServer) {
            int codeNum = std::atoi(codeStr.c_str());
            int tsqlCode = (codeNum <= -20000 && codeNum >= -20999) ? (50000 + (-codeNum - 20000)) : 50001;
            ft.add(FidelityLevel::Approximate, "exception", "RAISE_APPLICATION_ERROR", "THROW",
                   "Converted RAISE_APPLICATION_ERROR to SQL Server THROW");
            return "THROW " + std::to_string(tsqlCode) + ", " + msgStr + ", 1";
          }
        }
      }
    }
    // PostgreSQL: RAISE EXCEPTION '%', msg [USING ERRCODE = ...]
    if (source == ProcFamily::PostgreSQL && matchKeywordAt(s, i, "RAISE")) {
      std::size_t q = skipWsAndComments(s, i + 5);
      if (matchKeywordAt(s, q, "EXCEPTION")) {
        const std::size_t semi = findStatementSemi(s, q + 9);
        std::string tail = trim(s.substr(q + 9, semi - (q + 9)));
        // Strip optional USING ...
        std::size_t usingPos = std::string::npos;
        for (std::size_t k = 0; k < tail.size();) {
          const std::size_t nx = skipProtectedSpan(tail, k, false);
          if (nx > k) { k = nx; continue; }
          if (matchKeywordAt(tail, k, "USING")) { usingPos = k; break; }
          ++k;
        }
        std::string msgPart = trim(usingPos == std::string::npos ? tail : tail.substr(0, usingPos));
        const auto args = splitTopLevelArgs(msgPart);
        std::string msg = args.size() >= 2 ? args[1] : (args.empty() ? "'Application error'" : args[0]);
        end = semi;
        if (isOracleLike(target)) {
          ft.add(FidelityLevel::Approximate, "exception", "RAISE EXCEPTION", "RAISE_APPLICATION_ERROR",
                 "Converted PostgreSQL RAISE EXCEPTION to Oracle/Dameng RAISE_APPLICATION_ERROR");
          return "RAISE_APPLICATION_ERROR(-20001, " + msg + ")";
        }
        if (target == ProcFamily::MySQL) {
          ft.add(FidelityLevel::Approximate, "exception", "RAISE EXCEPTION", "SIGNAL SQLSTATE",
                 "Converted PostgreSQL RAISE EXCEPTION to MySQL SIGNAL SQLSTATE '45000'");
          return "SIGNAL SQLSTATE '45000' SET MESSAGE_TEXT = " + msg;
        }
        if (target == ProcFamily::SQLServer) {
          ft.add(FidelityLevel::Approximate, "exception", "RAISE EXCEPTION", "THROW",
                 "Converted PostgreSQL RAISE EXCEPTION to SQL Server THROW");
          return "THROW 50001, " + msg + ", 1";
        }
      }
    }
    // MySQL: SIGNAL SQLSTATE '45000' SET MESSAGE_TEXT = msg
    if (matchKeywordAt(s, i, "SIGNAL")) {
      std::size_t q = skipWsAndComments(s, i + 6);
      if (matchKeywordAt(s, q, "SQLSTATE")) {
        const std::size_t semi = findStatementSemi(s, q + 8);
        const std::string stmt = std::string(s.substr(i, semi - i));
        std::string msg = "'Application error'";
        for (std::size_t k = 0; k < stmt.size();) {
          const std::size_t nx = skipProtectedSpan(stmt, k, false);
          if (nx > k) { k = nx; continue; }
          if (matchKeywordAt(stmt, k, "MESSAGE_TEXT")) {
            std::size_t eq = skipWsAndComments(stmt, k + 12);
            if (eq < stmt.size() && stmt[eq] == '=') {
              msg = trim(stmt.substr(eq + 1));
            }
            break;
          }
          ++k;
        }
        end = semi;
        if (isOracleLike(target)) {
          ft.add(FidelityLevel::Approximate, "exception", "SIGNAL SQLSTATE", "RAISE_APPLICATION_ERROR",
                 "Converted MySQL SIGNAL SQLSTATE to Oracle/Dameng RAISE_APPLICATION_ERROR");
          return "RAISE_APPLICATION_ERROR(-20001, " + msg + ")";
        }
        if (target == ProcFamily::PostgreSQL) {
          ft.add(FidelityLevel::Approximate, "exception", "SIGNAL SQLSTATE", "RAISE EXCEPTION",
                 "Converted MySQL SIGNAL SQLSTATE to PostgreSQL RAISE EXCEPTION");
          return "RAISE EXCEPTION '%', " + msg + " USING ERRCODE = 'P0001'";
        }
        if (target == ProcFamily::SQLServer) {
          ft.add(FidelityLevel::Approximate, "exception", "SIGNAL SQLSTATE", "THROW",
                 "Converted MySQL SIGNAL SQLSTATE to SQL Server THROW");
          return "THROW 50001, " + msg + ", 1";
        }
      }
    }
    // SQL Server: THROW 50001, 'msg', 1
    if (source == ProcFamily::SQLServer && matchKeywordAt(s, i, "THROW")) {
      const std::size_t semi = findStatementSemi(s, i + 5);
      const auto args = splitTopLevelArgs(s.substr(i + 5, semi - (i + 5)));
      if (args.size() >= 2) {
        const std::string msg = args[1];
        end = semi;
        if (isOracleLike(target)) {
          ft.add(FidelityLevel::Approximate, "exception", "THROW", "RAISE_APPLICATION_ERROR",
                 "Converted SQL Server THROW to Oracle/Dameng RAISE_APPLICATION_ERROR");
          return "RAISE_APPLICATION_ERROR(-20001, " + msg + ")";
        }
        if (target == ProcFamily::PostgreSQL) {
          ft.add(FidelityLevel::Approximate, "exception", "THROW", "RAISE EXCEPTION",
                 "Converted SQL Server THROW to PostgreSQL RAISE EXCEPTION");
          return "RAISE EXCEPTION '%', " + msg + " USING ERRCODE = 'P0001'";
        }
        if (target == ProcFamily::MySQL) {
          ft.add(FidelityLevel::Approximate, "exception", "THROW", "SIGNAL SQLSTATE",
                 "Converted SQL Server THROW to MySQL SIGNAL SQLSTATE '45000'");
          return "SIGNAL SQLSTATE '45000' SET MESSAGE_TEXT = " + msg;
        }
      }
    }
    return std::nullopt;
  });
}

// Converts DBMS_OUTPUT.PUT_LINE, RAISE NOTICE, PRINT, and SQL%ROWCOUNT / ROW_COUNT() / @@ROWCOUNT.
std::string rewriteDiagnosticsAndRowcount(std::string_view body, ProcFamily source, ProcFamily target, FidelityTracker &ft) {
  return rewriteOutsideStrings(body, [&](std::string_view s, std::size_t i, std::size_t &end) -> std::optional<std::string> {
    // DBMS_OUTPUT.PUT_LINE(expr)
    if (matchKeywordAt(s, i, "DBMS_OUTPUT")) {
      std::size_t dot = skipWsAndComments(s, i + 11);
      if (dot < s.size() && s[dot] == '.') {
        std::size_t fn = skipWsAndComments(s, dot + 1);
        if (matchKeywordAt(s, fn, "PUT_LINE")) {
          std::size_t open = skipWsAndComments(s, fn + 8);
          if (open < s.size() && s[open] == '(') {
            std::size_t close = findMatchingParen(s, open);
            if (close != std::string_view::npos) {
              const std::string expr = trim(s.substr(open + 1, close - open - 1));
              end = close + 1;
              if (target == ProcFamily::PostgreSQL) {
                ft.add(FidelityLevel::SemanticallyEquivalent, "diagnostics", "DBMS_OUTPUT.PUT_LINE", "RAISE NOTICE",
                       "Converted DBMS_OUTPUT.PUT_LINE to PostgreSQL RAISE NOTICE");
                return "RAISE NOTICE '%', " + expr;
              }
              if (target == ProcFamily::SQLServer) {
                ft.add(FidelityLevel::SemanticallyEquivalent, "diagnostics", "DBMS_OUTPUT.PUT_LINE", "PRINT",
                       "Converted DBMS_OUTPUT.PUT_LINE to SQL Server PRINT");
                return "PRINT " + expr;
              }
              if (target == ProcFamily::MySQL) {
                ft.add(FidelityLevel::Approximate, "diagnostics", "DBMS_OUTPUT.PUT_LINE", "SELECT",
                       "Converted DBMS_OUTPUT.PUT_LINE to MySQL SELECT output statement");
                return "SELECT " + expr;
              }
            }
          }
        }
      }
    }
    // PostgreSQL: RAISE NOTICE '%', expr
    if (source == ProcFamily::PostgreSQL && matchKeywordAt(s, i, "RAISE")) {
      std::size_t q = skipWsAndComments(s, i + 5);
      if (matchKeywordAt(s, q, "NOTICE")) {
        const std::size_t semi = findStatementSemi(s, q + 6);
        const auto args = splitTopLevelArgs(s.substr(q + 6, semi - (q + 6)));
        const std::string expr = args.size() >= 2 ? args[1] : (args.empty() ? "''" : args[0]);
        end = semi;
        if (isOracleLike(target)) {
          ft.add(FidelityLevel::SemanticallyEquivalent, "diagnostics", "RAISE NOTICE", "DBMS_OUTPUT.PUT_LINE",
                 "Converted PostgreSQL RAISE NOTICE to DBMS_OUTPUT.PUT_LINE");
          return "DBMS_OUTPUT.PUT_LINE(" + expr + ")";
        }
        if (target == ProcFamily::SQLServer) {
          ft.add(FidelityLevel::SemanticallyEquivalent, "diagnostics", "RAISE NOTICE", "PRINT",
                 "Converted PostgreSQL RAISE NOTICE to SQL Server PRINT");
          return "PRINT " + expr;
        }
        if (target == ProcFamily::MySQL) {
          ft.add(FidelityLevel::Approximate, "diagnostics", "RAISE NOTICE", "SELECT",
                 "Converted PostgreSQL RAISE NOTICE to MySQL SELECT");
          return "SELECT " + expr;
        }
      }
    }
    // SQL Server: PRINT expr
    if (source == ProcFamily::SQLServer && matchKeywordAt(s, i, "PRINT")) {
      const std::size_t semi = findStatementSemi(s, i + 5);
      const std::string expr = trim(s.substr(i + 5, semi - (i + 5)));
      if (!expr.empty()) {
        end = semi;
        if (isOracleLike(target)) {
          ft.add(FidelityLevel::SemanticallyEquivalent, "diagnostics", "PRINT", "DBMS_OUTPUT.PUT_LINE",
                 "Converted SQL Server PRINT to DBMS_OUTPUT.PUT_LINE");
          return "DBMS_OUTPUT.PUT_LINE(" + expr + ")";
        }
        if (target == ProcFamily::PostgreSQL) {
          ft.add(FidelityLevel::SemanticallyEquivalent, "diagnostics", "PRINT", "RAISE NOTICE",
                 "Converted SQL Server PRINT to PostgreSQL RAISE NOTICE");
          return "RAISE NOTICE '%', " + expr;
        }
        if (target == ProcFamily::MySQL) {
          ft.add(FidelityLevel::Approximate, "diagnostics", "PRINT", "SELECT",
                 "Converted SQL Server PRINT to MySQL SELECT");
          return "SELECT " + expr;
        }
      }
    }
    // Assignment form for PG GET DIAGNOSTICS: v := SQL%ROWCOUNT -> GET DIAGNOSTICS v = ROW_COUNT
    if (target == ProcFamily::PostgreSQL && isIdentChar(s[i])) {
      std::size_t idEnd = i;
      while (idEnd < s.size() && (isIdentChar(s[idEnd]) || s[idEnd] == '@')) ++idEnd;
      std::size_t op = skipWsAndComments(s, idEnd);
      if (op + 1 < s.size() && s[op] == ':' && s[op + 1] == '=') {
        std::size_t rhs = skipWsAndComments(s, op + 2);
        if (matchKeywordAt(s, rhs, "SQL") && rhs + 3 < s.size() && s[rhs + 3] == '%' &&
            startsWithNoCase(s, rhs + 4, "ROWCOUNT")) {
          const std::string lhs = trim(s.substr(i, idEnd - i));
          end = rhs + 12;
          ft.add(FidelityLevel::SemanticallyEquivalent, "rowcount", "SQL%ROWCOUNT", "GET DIAGNOSTICS ... = ROW_COUNT",
                 "Converted SQL%ROWCOUNT assignment to PostgreSQL GET DIAGNOSTICS");
          return "GET DIAGNOSTICS " + lhs + " = ROW_COUNT";
        }
      }
    }
    // PG GET DIAGNOSTICS v = ROW_COUNT -> target rowcount assignment
    if (source == ProcFamily::PostgreSQL && matchKeywordAt(s, i, "GET")) {
      std::size_t q = skipWsAndComments(s, i + 3);
      if (matchKeywordAt(s, q, "DIAGNOSTICS")) {
        const std::size_t semi = findStatementSemi(s, q + 11);
        const std::string rest = trim(s.substr(q + 11, semi - (q + 11)));
        const std::size_t eq = rest.find('=');
        if (eq != std::string::npos && upperStr(trim(rest.substr(eq + 1))) == "ROW_COUNT") {
          const std::string var = trim(rest.substr(0, eq));
          end = semi;
          if (isOracleLike(target)) {
            ft.add(FidelityLevel::SemanticallyEquivalent, "rowcount", "GET DIAGNOSTICS ... = ROW_COUNT", "SQL%ROWCOUNT",
                   "Converted PostgreSQL GET DIAGNOSTICS ROW_COUNT to Oracle/Dameng SQL%ROWCOUNT");
            return var + " := SQL%ROWCOUNT";
          }
          if (target == ProcFamily::MySQL) {
            ft.add(FidelityLevel::SemanticallyEquivalent, "rowcount", "GET DIAGNOSTICS ... = ROW_COUNT", "ROW_COUNT()",
                   "Converted PostgreSQL GET DIAGNOSTICS ROW_COUNT to MySQL ROW_COUNT()");
            return "SET " + var + " = ROW_COUNT()";
          }
          if (target == ProcFamily::SQLServer) {
            ft.add(FidelityLevel::SemanticallyEquivalent, "rowcount", "GET DIAGNOSTICS ... = ROW_COUNT", "@@ROWCOUNT",
                   "Converted PostgreSQL GET DIAGNOSTICS ROW_COUNT to SQL Server @@ROWCOUNT");
            return "SET @" + var + " = @@ROWCOUNT";
          }
        }
      }
    }
    // Standalone SQL%ROWCOUNT
    if (matchKeywordAt(s, i, "SQL") && i + 3 < s.size() && s[i + 3] == '%' &&
        startsWithNoCase(s, i + 4, "ROWCOUNT") && isWordBoundaryAfter(s, i + 12)) {
      end = i + 12;
      if (target == ProcFamily::PostgreSQL) {
        ft.add(FidelityLevel::Approximate, "rowcount", "SQL%ROWCOUNT", "GET DIAGNOSTICS v_rowcount = ROW_COUNT",
               "PostgreSQL requires GET DIAGNOSTICS v_rowcount = ROW_COUNT instead of inline SQL%ROWCOUNT");
        return "v_rowcount /* TODO: GET DIAGNOSTICS v_rowcount = ROW_COUNT */";
      }
      if (target == ProcFamily::MySQL) {
        ft.add(FidelityLevel::SemanticallyEquivalent, "rowcount", "SQL%ROWCOUNT", "ROW_COUNT()",
               "Converted SQL%ROWCOUNT to MySQL ROW_COUNT()");
        return "ROW_COUNT()";
      }
      if (target == ProcFamily::SQLServer) {
        ft.add(FidelityLevel::SemanticallyEquivalent, "rowcount", "SQL%ROWCOUNT", "@@ROWCOUNT",
               "Converted SQL%ROWCOUNT to SQL Server @@ROWCOUNT");
        return "@@ROWCOUNT";
      }
    }
    // MySQL ROW_COUNT()
    if (matchKeywordAt(s, i, "ROW_COUNT")) {
      std::size_t p = skipWsAndComments(s, i + 9);
      if (p + 1 < s.size() && s[p] == '(' && s[p + 1] == ')') {
        end = p + 2;
        if (isOracleLike(target)) {
          ft.add(FidelityLevel::SemanticallyEquivalent, "rowcount", "ROW_COUNT()", "SQL%ROWCOUNT",
                 "Converted MySQL ROW_COUNT() to SQL%ROWCOUNT");
          return "SQL%ROWCOUNT";
        }
        if (target == ProcFamily::SQLServer) {
          ft.add(FidelityLevel::SemanticallyEquivalent, "rowcount", "ROW_COUNT()", "@@ROWCOUNT",
                 "Converted MySQL ROW_COUNT() to SQL Server @@ROWCOUNT");
          return "@@ROWCOUNT";
        }
        if (target == ProcFamily::PostgreSQL) {
          ft.add(FidelityLevel::Approximate, "rowcount", "ROW_COUNT()", "GET DIAGNOSTICS v_rowcount = ROW_COUNT",
                 "Use GET DIAGNOSTICS v_rowcount = ROW_COUNT in PostgreSQL");
          return "v_rowcount /* TODO: GET DIAGNOSTICS v_rowcount = ROW_COUNT */";
        }
      }
    }
    // SQL Server @@ROWCOUNT
    if (startsWithNoCase(s, i, "@@ROWCOUNT") && isWordBoundaryAfter(s, i + 10)) {
      end = i + 10;
      if (isOracleLike(target)) {
        ft.add(FidelityLevel::SemanticallyEquivalent, "rowcount", "@@ROWCOUNT", "SQL%ROWCOUNT",
               "Converted SQL Server @@ROWCOUNT to SQL%ROWCOUNT");
        return "SQL%ROWCOUNT";
      }
      if (target == ProcFamily::MySQL) {
        ft.add(FidelityLevel::SemanticallyEquivalent, "rowcount", "@@ROWCOUNT", "ROW_COUNT()",
               "Converted SQL Server @@ROWCOUNT to MySQL ROW_COUNT()");
        return "ROW_COUNT()";
      }
      if (target == ProcFamily::PostgreSQL) {
        ft.add(FidelityLevel::Approximate, "rowcount", "@@ROWCOUNT", "GET DIAGNOSTICS v_rowcount = ROW_COUNT",
               "Use GET DIAGNOSTICS v_rowcount = ROW_COUNT in PostgreSQL");
        return "v_rowcount /* TODO: GET DIAGNOSTICS v_rowcount = ROW_COUNT */";
      }
    }
    return std::nullopt;
  });
}

// Converts EXECUTE IMMEDIATE / EXECUTE / EXEC sp_executesql dynamic SQL
std::string rewriteDynamicSql(std::string_view body, ProcFamily source, ProcFamily target, FidelityTracker &ft) {
  return rewriteOutsideStrings(body, [&](std::string_view s, std::size_t i, std::size_t &end) -> std::optional<std::string> {
    // Oracle/Dameng: EXECUTE IMMEDIATE <expr>
    if (matchKeywordAt(s, i, "EXECUTE")) {
      std::size_t q = skipWsAndComments(s, i + 7);
      if (matchKeywordAt(s, q, "IMMEDIATE")) {
        const std::size_t semi = findStatementSemi(s, q + 9);
        const std::string expr = trim(s.substr(q + 9, semi - (q + 9)));
        end = semi;
        if (target == ProcFamily::PostgreSQL) {
          ft.add(FidelityLevel::SemanticallyEquivalent, "dynamic_sql", "EXECUTE IMMEDIATE", "EXECUTE",
                 "Converted EXECUTE IMMEDIATE to PostgreSQL EXECUTE");
          return "EXECUTE " + expr;
        }
        if (target == ProcFamily::SQLServer) {
          ft.add(FidelityLevel::Approximate, "dynamic_sql", "EXECUTE IMMEDIATE", "EXEC sp_executesql",
                 "Converted EXECUTE IMMEDIATE to SQL Server EXEC sp_executesql");
          return "EXEC sp_executesql " + expr;
        }
        if (target == ProcFamily::MySQL) {
          ft.add(FidelityLevel::Approximate, "dynamic_sql", "EXECUTE IMMEDIATE", "PREPARE / EXECUTE / DEALLOCATE",
                 "Converted EXECUTE IMMEDIATE to MySQL prepared dynamic SQL");
          return "SET @q_dyn_sql = " + expr +
                 "; PREPARE q_dyn_stmt FROM @q_dyn_sql; EXECUTE q_dyn_stmt; DEALLOCATE PREPARE q_dyn_stmt";
        }
      }
      // PG dynamic EXECUTE <expr> (skip EXECUTE FUNCTION / PROCEDURE / prepared stmt)
      if (source == ProcFamily::PostgreSQL &&
          !matchKeywordAt(s, q, "FUNCTION") && !matchKeywordAt(s, q, "PROCEDURE")) {
        const std::size_t semi = findStatementSemi(s, q);
        const std::string expr = trim(s.substr(q, semi - q));
        end = semi;
        if (isOracleLike(target)) {
          ft.add(FidelityLevel::SemanticallyEquivalent, "dynamic_sql", "EXECUTE", "EXECUTE IMMEDIATE",
                 "Converted PostgreSQL EXECUTE to Oracle/Dameng EXECUTE IMMEDIATE");
          return "EXECUTE IMMEDIATE " + expr;
        }
        if (target == ProcFamily::SQLServer) {
          ft.add(FidelityLevel::Approximate, "dynamic_sql", "EXECUTE", "EXEC sp_executesql",
                 "Converted PostgreSQL EXECUTE to SQL Server EXEC sp_executesql");
          return "EXEC sp_executesql " + expr;
        }
        if (target == ProcFamily::MySQL) {
          ft.add(FidelityLevel::Approximate, "dynamic_sql", "EXECUTE", "PREPARE / EXECUTE / DEALLOCATE",
                 "Converted PostgreSQL EXECUTE to MySQL prepared dynamic SQL");
          return "SET @q_dyn_sql = " + expr +
                 "; PREPARE q_dyn_stmt FROM @q_dyn_sql; EXECUTE q_dyn_stmt; DEALLOCATE PREPARE q_dyn_stmt";
        }
      }
    }
    // SQL Server: EXEC [sp_executesql] <expr>
    if (source == ProcFamily::SQLServer && (matchKeywordAt(s, i, "EXEC") || matchKeywordAt(s, i, "EXECUTE"))) {
      std::size_t q = skipWsAndComments(s, i + (matchKeywordAt(s, i, "EXECUTE") ? 7 : 4));
      if (matchKeywordAt(s, q, "SP_EXECUTESQL")) {
        q = skipWsAndComments(s, q + 13);
        const std::size_t semi = findStatementSemi(s, q);
        const std::string expr = trim(s.substr(q, semi - q));
        end = semi;
        if (isOracleLike(target)) {
          ft.add(FidelityLevel::Approximate, "dynamic_sql", "EXEC sp_executesql", "EXECUTE IMMEDIATE",
                 "Converted SQL Server EXEC sp_executesql to EXECUTE IMMEDIATE");
          return "EXECUTE IMMEDIATE " + expr;
        }
        if (target == ProcFamily::PostgreSQL) {
          ft.add(FidelityLevel::Approximate, "dynamic_sql", "EXEC sp_executesql", "EXECUTE",
                 "Converted SQL Server EXEC sp_executesql to PostgreSQL EXECUTE");
          return "EXECUTE " + expr;
        }
        if (target == ProcFamily::MySQL) {
          ft.add(FidelityLevel::Approximate, "dynamic_sql", "EXEC sp_executesql", "PREPARE / EXECUTE / DEALLOCATE",
                 "Converted SQL Server EXEC sp_executesql to MySQL prepared dynamic SQL");
          return "SET @q_dyn_sql = " + expr +
                 "; PREPARE q_dyn_stmt FROM @q_dyn_sql; EXECUTE q_dyn_stmt; DEALLOCATE PREPARE q_dyn_stmt";
        }
      }
    }
    // MySQL: PREPARE stmt FROM expr; [EXECUTE stmt;] [DEALLOCATE PREPARE stmt;]
    if (source == ProcFamily::MySQL && matchKeywordAt(s, i, "PREPARE")) {
      std::size_t q = skipWsAndComments(s, i + 7);
      const std::string stmtName = readQualifiedIdent(s, q);
      q = skipWsAndComments(s, q);
      if (!stmtName.empty() && matchKeywordAt(s, q, "FROM")) {
        const std::size_t semi = findStatementSemi(s, q + 4);
        const std::string expr = trim(s.substr(q + 4, semi - (q + 4)));
        std::size_t nextPos = semi < s.size() ? skipWsAndComments(s, semi + 1) : semi;
        if (matchKeywordAt(s, nextPos, "EXECUTE")) {
          std::size_t ex = skipWsAndComments(s, nextPos + 7);
          if (upperStr(readQualifiedIdent(s, ex)) == upperStr(stmtName)) {
            const std::size_t exSemi = findStatementSemi(s, ex);
            nextPos = exSemi < s.size() ? skipWsAndComments(s, exSemi + 1) : exSemi;
          }
        }
        if (matchKeywordAt(s, nextPos, "DEALLOCATE")) {
          std::size_t dp = skipWsAndComments(s, nextPos + 10);
          if (matchKeywordAt(s, dp, "PREPARE")) {
            dp = skipWsAndComments(s, dp + 7);
            if (upperStr(readQualifiedIdent(s, dp)) == upperStr(stmtName)) {
              const std::size_t dpSemi = findStatementSemi(s, dp);
              nextPos = dpSemi;
            }
          }
        }
        end = nextPos;
        if (isOracleLike(target)) {
          ft.add(FidelityLevel::Approximate, "dynamic_sql", "PREPARE / EXECUTE / DEALLOCATE", "EXECUTE IMMEDIATE",
                 "Converted MySQL prepared dynamic SQL to Oracle/Dameng EXECUTE IMMEDIATE");
          return "EXECUTE IMMEDIATE " + expr;
        }
        if (target == ProcFamily::PostgreSQL) {
          ft.add(FidelityLevel::Approximate, "dynamic_sql", "PREPARE / EXECUTE / DEALLOCATE", "EXECUTE",
                 "Converted MySQL prepared dynamic SQL to PostgreSQL EXECUTE");
          return "EXECUTE " + expr;
        }
        if (target == ProcFamily::SQLServer) {
          ft.add(FidelityLevel::Approximate, "dynamic_sql", "PREPARE / EXECUTE / DEALLOCATE", "EXEC sp_executesql",
                 "Converted MySQL prepared dynamic SQL to SQL Server EXEC sp_executesql");
          return "EXEC sp_executesql " + expr;
        }
      }
    }
    return std::nullopt;
  });
}

// Converts FOR rec IN [(]SELECT ...[)] LOOP ... END LOOP; across dialects.
std::string rewriteCursorForLoops(std::string_view body, ProcFamily target, std::string &extraDecls, FidelityTracker &ft) {
  std::string out;
  out.reserve(body.size() + 128);
  std::size_t i = 0;
  while (i < body.size()) {
    const std::size_t next = skipProtectedSpan(body, i, false);
    if (next > i) {
      out.append(body.data() + i, next - i);
      i = next;
      continue;
    }
    if (matchKeywordAt(body, i, "FOR")) {
      std::size_t p = skipWsAndComments(body, i + 3);
      std::string recName = readQualifiedIdent(body, p);
      p = skipWsAndComments(body, p);
      if (!recName.empty() && matchKeywordAt(body, p, "IN")) {
        std::size_t q = skipWsAndComments(body, p + 2);
        std::string query;
        bool matched = false;
        if (q < body.size() && body[q] == '(') {
          std::size_t close = findMatchingParen(body, q);
          if (close != std::string_view::npos) {
            std::string inner = trim(body.substr(q + 1, close - q - 1));
            if (matchKeywordAt(inner, 0, "SELECT") || matchKeywordAt(inner, 0, "WITH")) {
              query = std::move(inner);
              q = skipWsAndComments(body, close + 1);
              matched = matchKeywordAt(body, q, "LOOP");
            }
          }
        } else if (matchKeywordAt(body, q, "SELECT") || matchKeywordAt(body, q, "WITH")) {
          std::size_t loopPos = q;
          while (loopPos < body.size()) {
            const std::size_t nx = skipProtectedSpan(body, loopPos, false);
            if (nx > loopPos) { loopPos = nx; continue; }
            if (matchKeywordAt(body, loopPos, "LOOP")) break;
            ++loopPos;
          }
          if (loopPos < body.size()) {
            query = trim(body.substr(q, loopPos - q));
            q = loopPos;
            matched = true;
          }
        }
        if (matched) {
          // Find matching END LOOP
          std::size_t bStart = q + 4;
          int depth = 1;
          std::size_t endLoopStart = body.size();
          std::size_t afterEndLoop = body.size();
          for (std::size_t k = bStart; k < body.size();) {
            const std::size_t nx = skipProtectedSpan(body, k, false);
            if (nx > k) { k = nx; continue; }
            if (matchKeywordAt(body, k, "LOOP")) {
              std::size_t back = k;
              while (back > 0 && std::isspace(static_cast<unsigned char>(body[back - 1]))) --back;
              if (back >= 3 && matchKeywordAt(body, back - 3, "END")) {
                --depth;
                if (depth == 0) {
                  endLoopStart = back - 3;
                  afterEndLoop = skipWsAndComments(body, k + 4);
                  if (afterEndLoop < body.size() && body[afterEndLoop] == ';') ++afterEndLoop;
                  break;
                }
              } else {
                ++depth;
              }
              k += 4;
              continue;
            }
            ++k;
          }
          const std::string loopBody = trim(body.substr(bStart, endLoopStart - bStart));
          if (target == ProcFamily::PostgreSQL) {
            if (extraDecls.find(recName + " RECORD") == std::string::npos) {
              extraDecls += (extraDecls.empty() ? "" : "\n") + std::string("  ") + recName + " RECORD;";
            }
            ft.add(FidelityLevel::SemanticallyEquivalent, "cursor_loop", "FOR rec IN (SELECT ...)", "FOR rec IN SELECT ... LOOP",
                   "Converted cursor FOR loop to PostgreSQL PL/pgSQL FOR RECORD loop");
            out += "FOR " + recName + " IN " + query + " LOOP\n    " + loopBody + "\n  END LOOP;";
          } else if (isOracleLike(target)) {
            ft.add(FidelityLevel::SemanticallyEquivalent, "cursor_loop", "FOR rec IN SELECT ...", "FOR rec IN (SELECT ...) LOOP",
                   "Converted cursor FOR loop to Oracle/Dameng FOR rec IN (SELECT ...) loop");
            out += "FOR " + recName + " IN (" + query + ") LOOP\n    " + loopBody + "\n  END LOOP;";
          } else if (target == ProcFamily::MySQL) {
            ft.add(FidelityLevel::ManualReviewRequired, "cursor_loop", "FOR rec IN (SELECT ...)", "CURSOR / FETCH / LEAVE",
                   "Converted cursor FOR loop to MySQL CURSOR loop; declare target variables for FETCH INTO");
            out += "/* [Quesail Migration: Manual review - declare FETCH INTO variables matching SELECT list] */\n"
                   "  DECLARE q_done_" + recName + " INT DEFAULT 0;\n"
                   "  DECLARE q_cur_" + recName + " CURSOR FOR " + query + ";\n"
                   "  DECLARE CONTINUE HANDLER FOR NOT FOUND SET q_done_" + recName + " = 1;\n"
                   "  OPEN q_cur_" + recName + ";\n"
                   "  q_loop_" + recName + ": LOOP\n"
                   "    FETCH q_cur_" + recName + " INTO /* TODO: target variables */ @q_row_" + recName + ";\n"
                   "    IF q_done_" + recName + " = 1 THEN LEAVE q_loop_" + recName + "; END IF;\n"
                   "    " + loopBody + "\n"
                   "  END LOOP q_loop_" + recName + ";\n"
                   "  CLOSE q_cur_" + recName + ";";
          } else if (target == ProcFamily::SQLServer) {
            ft.add(FidelityLevel::ManualReviewRequired, "cursor_loop", "FOR rec IN (SELECT ...)", "CURSOR / WHILE @@FETCH_STATUS = 0",
                   "Converted cursor FOR loop to SQL Server CURSOR loop; bind @variables matching SELECT list");
            out += "/* [Quesail Migration: Manual review - bind @variables matching SELECT list] */\n"
                   "  DECLARE q_cur_" + recName + " CURSOR LOCAL FAST_FORWARD FOR " + query + ";\n"
                   "  OPEN q_cur_" + recName + ";\n"
                   "  FETCH NEXT FROM q_cur_" + recName + " INTO /* TODO: @variables */ @q_row_" + recName + ";\n"
                   "  WHILE @@FETCH_STATUS = 0\n"
                   "  BEGIN\n"
                   "    " + loopBody + "\n"
                   "    FETCH NEXT FROM q_cur_" + recName + " INTO @q_row_" + recName + ";\n"
                   "  END;\n"
                   "  CLOSE q_cur_" + recName + ";\n"
                   "  DEALLOCATE q_cur_" + recName + ";";
          }
          i = afterEndLoop;
          continue;
        }
      }
    }
    out.push_back(body[i]);
    ++i;
  }
  return out;
}


// Splits body into mainBody and EXCEPTION WHEN handlers (Oracle/Dameng/PG syntax),
// respecting nested BEGIN..END blocks so inner EXCEPTION blocks stay intact.
bool splitExceptionBlock(std::string_view body, std::string &mainOut, std::vector<ExceptionHandlerItem> &handlers) {
  std::size_t excPos = std::string_view::npos;
  int blockDepth = 0;
  for (std::size_t i = 0; i < body.size();) {
    const std::size_t next = skipProtectedSpan(body, i, false);
    if (next > i) { i = next; continue; }
    if (matchKeywordAt(body, i, "BEGIN")) {
      std::size_t after = skipWsAndComments(body, i + 5);
      if (!matchKeywordAt(body, after, "TRY") && !matchKeywordAt(body, after, "CATCH")) ++blockDepth;
      i += 5;
      continue;
    }
    if (matchKeywordAt(body, i, "END")) {
      std::size_t after = skipWsAndComments(body, i + 3);
      if (matchKeywordAt(body, after, "IF") || matchKeywordAt(body, after, "LOOP") ||
          matchKeywordAt(body, after, "CASE") || matchKeywordAt(body, after, "TRY") ||
          matchKeywordAt(body, after, "CATCH")) {
        i = after + 2;
        continue;
      }
      if (blockDepth > 0) --blockDepth;
      i += 3;
      continue;
    }
    if (blockDepth == 0 && matchKeywordAt(body, i, "EXCEPTION")) {
      excPos = i;
      break;
    }
    ++i;
  }
  if (excPos == std::string_view::npos) {
    mainOut = std::string(body);
    return false;
  }
  mainOut = trim(body.substr(0, excPos));
  std::size_t p = skipWsAndComments(body, excPos + 9);
  while (p < body.size()) {
    if (!matchKeywordAt(body, p, "WHEN")) break;
    p = skipWsAndComments(body, p + 4);
    std::size_t thenPos = p;
    while (thenPos < body.size()) {
      const std::size_t nx = skipProtectedSpan(body, thenPos, false);
      if (nx > thenPos) { thenPos = nx; continue; }
      if (matchKeywordAt(body, thenPos, "THEN")) break;
      ++thenPos;
    }
    if (thenPos >= body.size()) break;
    const std::string cond = trim(body.substr(p, thenPos - p));
    std::size_t hStart = skipWsAndComments(body, thenPos + 4);
    std::size_t nextWhen = hStart;
    int hDepth = 0;
    while (nextWhen < body.size()) {
      const std::size_t nx = skipProtectedSpan(body, nextWhen, false);
      if (nx > nextWhen) { nextWhen = nx; continue; }
      if (matchKeywordAt(body, nextWhen, "BEGIN") || matchKeywordAt(body, nextWhen, "CASE")) {
        ++hDepth;
        nextWhen += matchKeywordAt(body, nextWhen, "BEGIN") ? 5 : 4;
        continue;
      }
      if (matchKeywordAt(body, nextWhen, "END")) {
        std::size_t after = skipWsAndComments(body, nextWhen + 3);
        if (matchKeywordAt(body, after, "IF") || matchKeywordAt(body, after, "LOOP")) {
          nextWhen = after + 2;
          continue;
        }
        if (hDepth > 0) --hDepth;
        nextWhen += 3;
        continue;
      }
      if (hDepth == 0 && matchKeywordAt(body, nextWhen, "WHEN")) break;
      ++nextWhen;
    }
    handlers.push_back({cond, trim(body.substr(hStart, nextWhen - hStart))});
    p = nextWhen;
  }
  return !handlers.empty();
}

// Rewrites control-flow keywords (ELSIF, END IF, :=) for MySQL / SQL Server targets.
std::string rewriteControlFlowSyntax(std::string_view body, ProcFamily target) {
  if (isOracleLike(target) || target == ProcFamily::PostgreSQL) {
    return rewriteOutsideStrings(body, [](std::string_view s, std::size_t i, std::size_t &end) -> std::optional<std::string> {
      if (matchKeywordAt(s, i, "ELSEIF")) { end = i + 6; return std::string("ELSIF"); }
      return std::nullopt;
    });
  }
  if (target == ProcFamily::MySQL) {
    return rewriteOutsideStrings(body, [](std::string_view s, std::size_t i, std::size_t &end) -> std::optional<std::string> {
      if (matchKeywordAt(s, i, "ELSIF")) { end = i + 5; return std::string("ELSEIF"); }
      return std::nullopt;
    });
  }
  // SQL Server (preserve THEN inside CASE ... END expressions)
  int caseDepth = 0;
  return rewriteOutsideStrings(body, [&caseDepth](std::string_view s, std::size_t i, std::size_t &end) -> std::optional<std::string> {
    if (matchKeywordAt(s, i, "CASE")) {
      ++caseDepth;
      return std::nullopt;
    }
    if (matchKeywordAt(s, i, "ELSIF") || matchKeywordAt(s, i, "ELSEIF")) {
      end = i + (matchKeywordAt(s, i, "ELSEIF") ? 6 : 5);
      return std::string("ELSE IF");
    }
    if (matchKeywordAt(s, i, "END")) {
      std::size_t q = skipWsAndComments(s, i + 3);
      if (matchKeywordAt(s, q, "IF")) {
        end = q + 2;
        return std::string("END");
      }
      if (caseDepth > 0) --caseDepth;
      return std::nullopt;
    }
    if (caseDepth == 0 && matchKeywordAt(s, i, "THEN")) {
      end = i + 4;
      return std::string("BEGIN");
    }
    return std::nullopt;
  });
}

// Normalizes `v := expr;` to `SET v = expr;` for MySQL / SQL Server.
std::string rewriteAssignments(std::string_view body, ProcFamily target) {
  if (target != ProcFamily::MySQL && target != ProcFamily::SQLServer) return std::string(body);
  return rewriteOutsideStrings(body, [target](std::string_view s, std::size_t i, std::size_t &end) -> std::optional<std::string> {
    if (isIdentChar(s[i])) {
      std::size_t idEnd = i;
      while (idEnd < s.size() && (isIdentChar(s[idEnd]) || s[idEnd] == '.')) ++idEnd;
      std::size_t op = skipWsAndComments(s, idEnd);
      if (op + 1 < s.size() && s[op] == ':' && s[op + 1] == '=') {
        const std::string lhs = trim(s.substr(i, idEnd - i));
        end = op + 2;
        if (target == ProcFamily::SQLServer && lhs[0] != '@') {
          return "SET @" + lhs + " =";
        }
        return "SET " + lhs + " =";
      }
    }
    return std::nullopt;
  });
}

// Converts MySQL DECLARE EXIT/CONTINUE HANDLER statements into extracted exception handlers.
bool extractMySqlHandlers(std::string &declSection, std::string &bodySection, std::vector<ExceptionHandlerItem> &out) {
  auto scan = [&](std::string &text) {
    std::string kept;
    std::size_t i = 0;
    while (i < text.size()) {
      const std::size_t next = skipProtectedSpan(text, i, false);
      if (next > i) { kept.append(text.data() + i, next - i); i = next; continue; }
      if (matchKeywordAt(text, i, "DECLARE")) {
        std::size_t q = skipWsAndComments(text, i + 7);
        if (matchKeywordAt(text, q, "EXIT") || matchKeywordAt(text, q, "CONTINUE")) {
          q = skipWsAndComments(text, q + (matchKeywordAt(text, q, "CONTINUE") ? 8 : 4));
          if (matchKeywordAt(text, q, "HANDLER")) {
            q = skipWsAndComments(text, q + 7);
            if (matchKeywordAt(text, q, "FOR")) {
              const std::size_t semi = findStatementSemi(text, q + 3);
              const std::string rest = trim(text.substr(q + 3, semi - (q + 3)));
              std::string cond = "SQLEXCEPTION";
              std::string hBody = rest;
              if (matchKeywordAt(rest, 0, "NOT")) {
                std::size_t p2 = skipWsAndComments(rest, 3);
                if (matchKeywordAt(rest, p2, "FOUND")) {
                  cond = "NOT FOUND";
                  hBody = trim(rest.substr(p2 + 5));
                }
              } else if (matchKeywordAt(rest, 0, "SQLEXCEPTION")) {
                cond = "SQLEXCEPTION";
                hBody = trim(rest.substr(12));
              } else if (matchKeywordAt(rest, 0, "SQLSTATE")) {
                std::size_t p2 = skipWsAndComments(rest, 8);
                std::size_t sp = skipProtectedSpan(rest, p2, false);
                if (sp > p2) {
                  cond = trim(rest.substr(0, sp));
                  hBody = trim(rest.substr(sp));
                }
              }
              out.push_back({cond, hBody.empty() ? "NULL;" : (hBody.back() == ';' ? hBody : hBody + ";")});
              i = (semi < text.size()) ? semi + 1 : semi;
              continue;
            }
          }
        }
      }
      kept.push_back(text[i]);
      ++i;
    }
    text = trim(kept);
  };
  scan(declSection);
  scan(bodySection);
  return !out.empty();
}

// Converts SQL Server BEGIN TRY ... END TRY BEGIN CATCH ... END CATCH
bool extractTsqlTryCatch(std::string_view body, std::string &tryBodyOut, std::string &catchBodyOut) {
  std::size_t tryPos = std::string_view::npos;
  for (std::size_t i = 0; i < body.size();) {
    const std::size_t nx = skipProtectedSpan(body, i, false);
    if (nx > i) { i = nx; continue; }
    if (matchKeywordAt(body, i, "BEGIN")) {
      std::size_t q = skipWsAndComments(body, i + 5);
      if (matchKeywordAt(body, q, "TRY")) {
        tryPos = skipWsAndComments(body, q + 3);
        break;
      }
    }
    ++i;
  }
  if (tryPos == std::string_view::npos) return false;
  std::size_t endTry = std::string_view::npos;
  for (std::size_t i = tryPos; i < body.size();) {
    const std::size_t nx = skipProtectedSpan(body, i, false);
    if (nx > i) { i = nx; continue; }
    if (matchKeywordAt(body, i, "END")) {
      std::size_t q = skipWsAndComments(body, i + 3);
      if (matchKeywordAt(body, q, "TRY")) { endTry = i; break; }
    }
    ++i;
  }
  if (endTry == std::string_view::npos) return false;
  tryBodyOut = trim(body.substr(tryPos, endTry - tryPos));
  std::size_t catchPos = std::string_view::npos;
  for (std::size_t i = endTry; i < body.size();) {
    const std::size_t nx = skipProtectedSpan(body, i, false);
    if (nx > i) { i = nx; continue; }
    if (matchKeywordAt(body, i, "BEGIN")) {
      std::size_t q = skipWsAndComments(body, i + 5);
      if (matchKeywordAt(body, q, "CATCH")) { catchPos = skipWsAndComments(body, q + 5); break; }
    }
    ++i;
  }
  if (catchPos == std::string_view::npos) return false;
  std::size_t endCatch = body.size();
  for (std::size_t i = catchPos; i < body.size();) {
    const std::size_t nx = skipProtectedSpan(body, i, false);
    if (nx > i) { i = nx; continue; }
    if (matchKeywordAt(body, i, "END")) {
      std::size_t q = skipWsAndComments(body, i + 3);
      if (matchKeywordAt(body, q, "CATCH")) { endCatch = i; break; }
    }
    ++i;
  }
  catchBodyOut = trim(body.substr(catchPos, endCatch - catchPos));
  return true;
}


} // namespace quesail::sql::compiler::procedural_portable_detail
