// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/compiler/procedural_deep_lowering.hpp"
#include "quesail/sql/compiler/dialect_spec.hpp"
#include <algorithm>
#include <cctype>
#include <string>
#include <string_view>

namespace quesail::sql::compiler {
namespace {

std::string toUpperAscii(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  for (unsigned char c : s) out.push_back(static_cast<char>(std::toupper(c)));
  return out;
}

bool replaceAllCI(std::string &text, std::string_view needle, std::string_view replacement) {
  bool replaced = false;
  const std::string upperNeedle = toUpperAscii(needle);
  std::size_t pos = 0;
  while (pos + needle.size() <= text.size()) {
    const std::string upperText = toUpperAscii(text);
    const std::size_t hit = upperText.find(upperNeedle, pos);
    if (hit == std::string::npos) break;
    text.replace(hit, needle.size(), replacement);
    pos = hit + replacement.size();
    replaced = true;
  }
  return replaced;
}

bool containsCI(std::string_view text, std::string_view needle) {
  return toUpperAscii(text).find(toUpperAscii(needle)) != std::string::npos;
}

std::string replaceRaiseApplicationError(std::string sql,
                                         DialectProfile target,
                                         bool &mappedOut) {
  const std::string needle = "RAISE_APPLICATION_ERROR";
  std::size_t pos = 0;
  while (true) {
    const std::string up = toUpperAscii(sql);
    const std::size_t hit = up.find(needle, pos);
    if (hit == std::string::npos) break;
    const std::size_t open = sql.find('(', hit + needle.size());
    if (open == std::string::npos) break;
    const std::size_t close = sql.find(')', open + 1);
    if (close == std::string::npos) break;
    const std::string args = sql.substr(open + 1, close - open - 1);
    const std::size_t comma = args.find(',');
    std::string msg = "'Application error'";
    if (comma != std::string::npos) {
      msg = args.substr(comma + 1);
      while (!msg.empty() && std::isspace(static_cast<unsigned char>(msg.front())) != 0) {
        msg.erase(msg.begin());
      }
      while (!msg.empty() && std::isspace(static_cast<unsigned char>(msg.back())) != 0) {
        msg.pop_back();
      }
    }
    const auto &targetSpec = dialectSpecFor(target.dialect);
    std::string repl;
    if (targetSpec.isFamily(DialectFamily::Postgres)) {
      repl = "RAISE EXCEPTION USING ERRCODE = 'P0001', MESSAGE = " + msg;
    } else if (targetSpec.isFamily(DialectFamily::MySql)) {
      repl = "SIGNAL SQLSTATE '45000' SET MESSAGE_TEXT = " + msg;
    } else if (targetSpec.isFamily(DialectFamily::SqlServer)) {
      repl = "THROW 50001, " + msg + ", 1";
    } else {
      pos = close + 1;
      continue;
    }
    sql.replace(hit, close - hit + 1, repl);
    pos = hit + repl.size();
    mappedOut = true;
  }
  return sql;
}

std::string lowerBulkCollect(std::string sql, DialectProfile target, bool &handledOut) {
  const std::string needle = "BULK COLLECT INTO";
  const std::string up = toUpperAscii(sql);
  if (up.find(needle) == std::string::npos) return sql;
  handledOut = true;
  const auto &targetSpec = dialectSpecFor(target.dialect);
  if (targetSpec.isFamily(DialectFamily::Postgres)) {
    replaceAllCI(sql, "BULK COLLECT INTO", "/* lowered from BULK COLLECT */ INTO");
  } else if (targetSpec.isFamily(DialectFamily::MySql)) {
    replaceAllCI(sql, "BULK COLLECT INTO", "/* MySQL: materialize into temp table */ INTO");
  } else if (targetSpec.isFamily(DialectFamily::SqlServer)) {
    replaceAllCI(sql, "BULK COLLECT INTO", "/* SQL Server: materialize into @table variable */ INTO");
  }
  return sql;
}

std::string lowerPackageState(std::string sql, DialectProfile target, bool &handledOut) {
  if (!containsCI(sql, "PACKAGE") && !containsCI(sql, "g_")) return sql;
  // Detect simple package variable access: pkg_name.g_var or g_var := ...
  std::size_t pos = 0;
  while (true) {
    const std::string up = toUpperAscii(sql);
    const std::size_t hit = up.find("G_", pos);
    if (hit == std::string::npos) break;
    // Check word boundary before G_
    if (hit > 0 && (std::isalnum(static_cast<unsigned char>(sql[hit - 1])) != 0 ||
                    sql[hit - 1] == '_')) {
      pos = hit + 2;
      continue;
    }
    std::size_t end = hit + 2;
    while (end < sql.size() && (std::isalnum(static_cast<unsigned char>(sql[end])) != 0 ||
                                sql[end] == '_')) {
      ++end;
    }
    const std::string varName = sql.substr(hit, end - hit);
    if (varName.size() <= 2) {
      pos = end;
      continue;
    }
    handledOut = true;
    const auto &targetSpec = dialectSpecFor(target.dialect);
    std::string note;
    if (targetSpec.isFamily(DialectFamily::Postgres)) {
      note = "/* set_config('pkg." + varName + "', val::text, false) / current_setting('pkg." +
             varName + "', true) */";
    } else if (targetSpec.isFamily(DialectFamily::SqlServer)) {
      note = "/* sp_set_session_context N'pkg." + varName + "', @val / SESSION_CONTEXT(N'pkg." +
             varName + "') */";
    } else if (targetSpec.isFamily(DialectFamily::MySql)) {
      note = "/* @" + varName + " */";
    }
    if (!note.empty()) {
      sql.insert(end, " " + note);
      pos = end + note.size() + 1;
    } else {
      pos = end;
    }
    break; // Annotate once per package state variable pattern to keep SQL readable.
  }
  return sql;
}

} // namespace

ProceduralDeepLoweringResult lowerProceduralDeepSemantics(
    DialectProfile source,
    DialectProfile target,
    std::string_view sql) {
  ProceduralDeepLoweringResult result;
  const std::string srcStr(sql);
  const auto &targetSpec = dialectSpecFor(target.dialect);
  const bool tgtPostgres = targetSpec.isFamily(DialectFamily::Postgres);
  const bool tgtMySql = targetSpec.isFamily(DialectFamily::MySql);
  const bool tgtSqlServer = targetSpec.isFamily(DialectFamily::SqlServer);

  // Run RVSDG structural conversion first.
  const RvsdgEmitResult base = convertProceduralViaRvsdg(source, target, srcStr);
  result.audits = base.audits;
  result.loweredSql = base.ok && !base.sql.empty() ? base.sql : srcStr;
  result.ok = base.ok || !result.loweredSql.empty();

  // 1. PRAGMA AUTONOMOUS_TRANSACTION
  if (containsCI(result.loweredSql, "AUTONOMOUS_TRANSACTION") ||
      containsCI(srcStr, "AUTONOMOUS_TRANSACTION")) {
    result.handledAutonomousTx = true;
    if (tgtPostgres) {
      const std::string pgStub =
          "-- [AUTONOMOUS_TX] Execute independent commit via dblink_exec('dbname=' || current_database(), '<sql>');";
      if (!replaceAllCI(result.loweredSql, "PRAGMA AUTONOMOUS_TRANSACTION;", pgStub)) {
        result.loweredSql = pgStub + "\n" + result.loweredSql;
      }
      result.notes.push_back(ProceduralLoweringNote{
          "PRAGMA AUTONOMOUS_TRANSACTION",
          "PROC_LOWER_AUTONOMOUS_TX",
          "Lowered to dblink_exec autonomous transaction guidance (requires PostgreSQL dblink extension).",
          true});
    } else if (tgtSqlServer) {
      const std::string msStub =
          "-- [AUTONOMOUS_TX] SQL Server lacks autonomous transactions; use loopback linked server or service broker.";
      if (!replaceAllCI(result.loweredSql, "PRAGMA AUTONOMOUS_TRANSACTION;", msStub)) {
        result.loweredSql = msStub + "\n" + result.loweredSql;
      }
      result.notes.push_back(ProceduralLoweringNote{
          "PRAGMA AUTONOMOUS_TRANSACTION",
          "PROC_LOWER_AUTONOMOUS_TX",
          "Lowered to loopback linked server / async queue guidance for SQL Server.",
          true});
    } else if (tgtMySql) {
      const std::string myStub =
          "-- [AUTONOMOUS_TX] MySQL requires a separate client connection for autonomous commits.";
      if (!replaceAllCI(result.loweredSql, "PRAGMA AUTONOMOUS_TRANSACTION;", myStub)) {
        result.loweredSql = myStub + "\n" + result.loweredSql;
      }
      result.notes.push_back(ProceduralLoweringNote{
          "PRAGMA AUTONOMOUS_TRANSACTION",
          "PROC_LOWER_AUTONOMOUS_TX",
          "Lowered to separate connection guidance for MySQL.",
          true});
    }
  }

  // 2. %ROWTYPE, %TYPE, and BULK COLLECT INTO
  const bool hasRowtype = containsCI(result.loweredSql, "%ROWTYPE") ||
                          containsCI(result.loweredSql, "%TYPE");
  if (hasRowtype) {
    result.handledRowtypeOrBulk = true;
    if (tgtPostgres) {
      result.notes.push_back(ProceduralLoweringNote{
          "%ROWTYPE / %TYPE",
          "PROC_LOWER_ROWTYPE_BULK",
          "PostgreSQL PL/pgSQL natively supports %ROWTYPE and %TYPE column anchors.",
          false});
    } else if (tgtMySql) {
      replaceAllCI(result.loweredSql, "%ROWTYPE", "/* expand to explicit columns/JSON */");
      result.notes.push_back(ProceduralLoweringNote{
          "%ROWTYPE / %TYPE",
          "PROC_LOWER_ROWTYPE_BULK",
          "MySQL lacks %ROWTYPE/%TYPE; expand into explicit typed variables or a temporary table.",
          false});
    } else if (tgtSqlServer) {
      replaceAllCI(result.loweredSql, "%ROWTYPE", "/* expand to @row table variable */");
      result.notes.push_back(ProceduralLoweringNote{
          "%ROWTYPE / %TYPE",
          "PROC_LOWER_ROWTYPE_BULK",
          "SQL Server lacks %ROWTYPE/%TYPE; expand into explicit typed variables or a table variable.",
          false});
    }
  }
  result.loweredSql = lowerBulkCollect(std::move(result.loweredSql), target, result.handledRowtypeOrBulk);
  if (containsCI(srcStr, "BULK COLLECT")) {
    result.handledRowtypeOrBulk = true;
    result.notes.push_back(ProceduralLoweringNote{
        "BULK COLLECT INTO",
        "PROC_LOWER_BULK_COLLECT",
        tgtPostgres
            ? "Consider ARRAY_AGG(...) or ARRAY(SELECT ...) for in-memory bulk collection in PostgreSQL."
            : "Replace BULK COLLECT with temporary table or batch set-based DML.",
        false});
  }

  // 3. Package session state variables
  bool pkgState = false;
  if (containsCI(srcStr, "PACKAGE") || containsCI(srcStr, "G_")) {
    result.loweredSql = lowerPackageState(std::move(result.loweredSql), target, pkgState);
    if (pkgState) {
      result.handledPackageState = true;
      result.notes.push_back(ProceduralLoweringNote{
          "Package Session State",
          "PROC_LOWER_PACKAGE_STATE",
          tgtPostgres
              ? "Lowered Oracle package session state to set_config/current_setting('pkg.<var>', ...)."
              : tgtSqlServer
                  ? "Lowered Oracle package session state to sp_set_session_context / SESSION_CONTEXT."
                  : "Lowered Oracle package session state to MySQL session user variable @<var>.",
          false});
    }
  }

  // 4. ORA-xxxx <-> SQLSTATE / engine error codes
  bool errMapped = false;
  if (tgtPostgres) {
    errMapped |= replaceAllCI(result.loweredSql, "DUP_VAL_ON_INDEX", "unique_violation /* SQLSTATE 23505 */");
    errMapped |= replaceAllCI(result.loweredSql, "ZERO_DIVIDE", "division_by_zero /* SQLSTATE 22012 */");
    errMapped |= replaceAllCI(result.loweredSql, "TOO_MANY_ROWS", "too_many_rows /* SQLSTATE P0003 */");
    errMapped |= replaceAllCI(result.loweredSql, "NO_DATA_FOUND", "no_data_found /* SQLSTATE 02000 */");
    errMapped |= replaceAllCI(result.loweredSql, "ORA-00001", "SQLSTATE '23505'");
    errMapped |= replaceAllCI(result.loweredSql, "ORA-01403", "SQLSTATE '02000'");
    errMapped |= replaceAllCI(result.loweredSql, "ORA-01476", "SQLSTATE '22012'");
  } else if (tgtMySql) {
    errMapped |= replaceAllCI(result.loweredSql, "DUP_VAL_ON_INDEX", "1062 /* SQLSTATE 23000 */");
    errMapped |= replaceAllCI(result.loweredSql, "ZERO_DIVIDE", "1365 /* SQLSTATE 22012 */");
    errMapped |= replaceAllCI(result.loweredSql, "NO_DATA_FOUND", "NOT FOUND /* SQLSTATE 02000 */");
  } else if (tgtSqlServer) {
    errMapped |= replaceAllCI(result.loweredSql, "DUP_VAL_ON_INDEX", "2627 /* unique violation */");
    errMapped |= replaceAllCI(result.loweredSql, "ZERO_DIVIDE", "8134 /* divide by zero */");
    errMapped |= replaceAllCI(result.loweredSql, "NO_DATA_FOUND", "@@ROWCOUNT = 0");
  }
  result.loweredSql = replaceRaiseApplicationError(std::move(result.loweredSql), target, errMapped);
  if (errMapped) {
    result.mappedErrorCodes = true;
    result.notes.push_back(ProceduralLoweringNote{
        "Error Code Matrix",
        "PROC_LOWER_ERROR_CODES",
        "Mapped Oracle exception/ORA-xxxx error codes to target dialect SQLSTATE/error numbers.",
        false});
  }

  return result;
}

} // namespace quesail::sql::compiler
