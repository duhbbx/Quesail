// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/compiler/conversion.hpp"
#include "quesail/sql/compiler/formatter.hpp"
#include "quesail/sql/compiler/symbol_info.hpp"

#include <algorithm>
#include <iostream>
#include <stdexcept>
#include <string>

using namespace quesail::sql::compiler;

namespace {

void check(bool cond, const std::string &msg) {
  if (!cond) throw std::runtime_error(msg);
}

void checkCompile(const char *label, Dialect d, const std::string &sql,
                  const LanguageOptions &opts, const CatalogSnapshot *cat,
                  const NameResolutionContext &ctx) {
  const auto c = compile(d, sql, opts, cat, ctx);
  check(c && c->ok(), std::string(label) + " failed: " +
                          (c && !c->diagnostics.empty() ? c->diagnostics.front().message : "null"));
}

void checkRoutine(const char *label, Dialect d, const std::string &sql,
                  const LanguageOptions &opts, const CatalogSnapshot *cat,
                  const NameResolutionContext &ctx) {
  const auto rc = compileRoutine(d, sql, opts, cat, ctx);
  check(rc.ok(), std::string(label) + " routine failed: " +
                     (rc.diagnostics.empty() ? "unknown" : rc.diagnostics.front().message));
}

void checkFormatRoundTrip(const char *label, Dialect d, const std::string &sql,
                          const LanguageOptions &opts) {
  FormatOptions fmtOpts;
  fmtOpts.language = opts;
  const auto formatted = formatSql(d, sql, FormatStyle{}, fmtOpts);
  check(formatted.ok() && !formatted.sql.empty(),
        std::string(label) + " format failed: " +
            (formatted.diagnostics.empty() ? "empty" : formatted.diagnostics.front().message));
  const auto recompiled = compile(d, formatted.sql, opts);
  check(recompiled && recompiled->syntaxValid,
        std::string(label) + " formatted SQL syntax invalid: " + formatted.sql);
}

} // namespace

int main() {
  try {
    // 1. MySQL: DELIMITER $$ procedure with temp table + CTE + view + Go-to-Definition/Hover
    {
      MemoryCatalog cat;
      cat.tables.push_back({"app", "app", "orders",
                            {{"user_id", ValueType::Integer},
                             {"total_price", ValueType::Decimal}},
                            true, true});
      const NameResolutionContext ctx{"app", "app", Dialect::MySQL};
      const std::string script =
          "DELIMITER $$\n"
          "CREATE PROCEDURE sp_e2e_mysql()\n"
          "BEGIN\n"
          "    DROP TEMPORARY TABLE IF EXISTS tmp_e2e;\n"
          "    CREATE TEMPORARY TABLE tmp_e2e (\n"
          "        user_id INT NOT NULL,\n"
          "        amt DECIMAL(12,2) NOT NULL DEFAULT 0.00\n"
          "    );\n"
          "    INSERT INTO tmp_e2e (user_id, amt)\n"
          "    SELECT user_id, SUM(total_price) FROM orders GROUP BY user_id;\n"
          "    SELECT * FROM tmp_e2e;\n"
          "    DROP TEMPORARY TABLE IF EXISTS tmp_e2e;\n"
          "END$$\n"
          "DELIMITER ;\n";
      const auto procBegin = script.find("CREATE PROCEDURE");
      const auto procEnd = script.find("END$$") + 3;
      checkRoutine("mysql temp proc", Dialect::MySQL, script.substr(procBegin, procEnd - procBegin), {}, &cat, ctx);
      const auto defPos = script.find("tmp_e2e", script.find("CREATE TEMPORARY TABLE"));
      const auto usePos = script.find("tmp_e2e", script.find("SELECT * FROM"));
      const auto info = inspectSqlSymbolInScript(Dialect::MySQL, script, {}, &cat, ctx, usePos);
      check(info.kind == SqlSymbolKind::Table && info.temporary && info.canJumpToDefinition &&
                info.definitionRange.begin == defPos && info.columns.size() == 2,
            "mysql e2e symbol jump/hover failed");
      const std::string cteSql = "WITH totals AS (SELECT user_id, SUM(total_price) AS s FROM orders GROUP BY user_id) SELECT * FROM totals;";
      checkCompile("mysql cte", Dialect::MySQL, cteSql, {}, &cat, ctx);
      checkFormatRoundTrip("mysql cte", Dialect::MySQL, cteSql, {});
      checkCompile("mysql view", Dialect::MySQL, "CREATE OR REPLACE VIEW v_orders AS SELECT user_id FROM orders;", {}, &cat, ctx);
      // Unquoted Offset identifier regression (MySQL & MariaDB)
      const std::string offsetScript =
          "CREATE TABLE MyTable (Id binary(16) NOT NULL, Offset int(11) DEFAULT NULL);\n"
          "SELECT Id, Offset from MyTable;";
      checkCompile("mysql offset identifier", Dialect::MySQL, offsetScript, {}, nullptr, ctx);
      checkFormatRoundTrip("mysql offset identifier", Dialect::MySQL, offsetScript, {});
      checkCompile("mysql offset identifier + pagination", Dialect::MySQL,
                   "CREATE TABLE MyTable (Id binary(16) NOT NULL, Offset int(11) DEFAULT NULL);\n"
                   "SELECT Id, Offset FROM MyTable WHERE Offset > 0 ORDER BY Offset LIMIT 10 OFFSET 5;",
                   {}, nullptr, ctx);
      LanguageOptions mariaOpts;
      mariaOpts.mariaDbVersion = std::pair{11, 4};
      checkCompile("mariadb offset identifier", Dialect::MariaDB, offsetScript, mariaOpts, nullptr,
                   {"app", "app", Dialect::MariaDB});
    }

    // 2. MariaDB: temporal query + sequence + procedure with temp table
    {
      MemoryCatalog cat;
      cat.tables.push_back({"app", "app", "ledger",
                            {{"id", ValueType::Integer}, {"bal", ValueType::Decimal}},
                            true, true});
      const NameResolutionContext ctx{"app", "app", Dialect::MariaDB};
      LanguageOptions opts;
      opts.mariaDbVersion = std::pair{11, 4};
      const std::string seqSql = "CREATE SEQUENCE seq_e2e START WITH 1 INCREMENT BY 1;";
      checkCompile("mariadb sequence", Dialect::MariaDB, seqSql, opts, &cat, ctx);
      checkFormatRoundTrip("mariadb sequence", Dialect::MariaDB, seqSql, opts);
      const std::string temporalSql = "SELECT id, bal FROM ledger FOR SYSTEM_TIME ALL;";
      checkCompile("mariadb temporal", Dialect::MariaDB, temporalSql, opts, &cat, ctx);
      const std::string script =
          "CREATE PROCEDURE sp_e2e_maria()\n"
          "BEGIN\n"
          "    CREATE TEMPORARY TABLE tmp_m (id INT NOT NULL, bal DECIMAL(10,2));\n"
          "    SELECT * FROM tmp_m;\n"
          "END;";
      checkRoutine("mariadb temp proc", Dialect::MariaDB, script, opts, &cat, ctx);
      const auto defPos = script.find("tmp_m", script.find("CREATE TEMPORARY TABLE"));
      const auto usePos = script.find("tmp_m", script.find("SELECT * FROM"));
      const auto info = inspectSqlSymbolInScript(Dialect::MariaDB, script, opts, &cat, ctx, usePos);
      check(info.temporary && info.canJumpToDefinition && info.definitionRange.begin == defPos && info.columns.size() == 2,
            "mariadb e2e symbol jump/hover failed");
    }

    // 3. PostgreSQL: CREATE TEMP TABLE + CTE + PL/pgSQL function
    {
      MemoryCatalog cat;
      cat.tables.push_back({"app", "public", "items",
                            {{"id", ValueType::Integer}, {"price", ValueType::Decimal}},
                            true, true});
      const NameResolutionContext ctx{"app", "public", Dialect::PostgreSQL};
      const std::string script =
          "CREATE TEMP TABLE tmp_pg (id INT NOT NULL, price NUMERIC(10,2));\n"
          "WITH hi AS (SELECT id, price FROM tmp_pg WHERE price > 10)\n"
          "SELECT id FROM hi;\n";
      checkCompile("postgres temp+cte", Dialect::PostgreSQL, script, {}, &cat, ctx);
      checkFormatRoundTrip("postgres cte", Dialect::PostgreSQL,
                           "WITH hi AS (SELECT id, price FROM items WHERE price > 10) SELECT id FROM hi;", {});
      const auto defPos = script.find("tmp_pg");
      const auto usePos = script.rfind("tmp_pg");
      const auto info = inspectSqlSymbolInScript(Dialect::PostgreSQL, script, {}, &cat, ctx, usePos);
      check(info.kind == SqlSymbolKind::Table && info.temporary && info.canJumpToDefinition &&
                info.definitionRange.begin == defPos && info.columns.size() == 2,
            "postgres e2e temp table symbol jump/hover failed");
      const std::string fnSql =
          "CREATE FUNCTION fn_e2e_pg(p_id INT) RETURNS INT AS $$\n"
          "BEGIN\n"
          "    RETURN p_id + 1;\n"
          "END;\n"
          "$$ LANGUAGE plpgsql;";
      checkRoutine("postgres plpgsql fn", Dialect::PostgreSQL, fnSql, {}, &cat, ctx);
    }

    // 4. SQL Server: procedure with TRY/CATCH + CTE query
    {
      MemoryCatalog cat;
      cat.tables.push_back({"app", "dbo", "orders",
                            {{"id", ValueType::Integer}, {"amount", ValueType::Decimal}},
                            true, true});
      const NameResolutionContext ctx{"app", "dbo", Dialect::SQLServer};
      const std::string procSql =
          "CREATE PROCEDURE dbo.sp_e2e_tsql\n"
          "AS\n"
          "BEGIN\n"
          "    BEGIN TRY\n"
          "        SELECT id, amount FROM orders;\n"
          "    END TRY\n"
          "    BEGIN CATCH\n"
          "        SELECT 0 AS id;\n"
          "    END CATCH\n"
          "END;";
      checkRoutine("sqlserver try/catch proc", Dialect::SQLServer, procSql, {}, &cat, ctx);
      const std::string cteSql = "WITH o AS (SELECT id, amount FROM orders) SELECT id FROM o;";
      checkCompile("sqlserver cte", Dialect::SQLServer, cteSql, {}, &cat, ctx);
      checkFormatRoundTrip("sqlserver cte", Dialect::SQLServer, cteSql, {});
      const auto cteDef = cteSql.find("o AS");
      const auto cteUse = cteSql.rfind("o;");
      const auto info = inspectSqlSymbolInScript(Dialect::SQLServer, cteSql, {}, &cat, ctx, cteUse);
      check(info.kind == SqlSymbolKind::Cte && info.canJumpToDefinition && info.definitionRange.begin == cteDef,
            "sqlserver e2e CTE jump failed");
    }

    // 5. Dameng (Oracle extension): GLOBAL TEMPORARY TABLE + CTE + procedure
    {
      MemoryCatalog cat;
      cat.tables.push_back({"APP", "APP", "T_ORDER",
                            {{"ID", ValueType::Integer}, {"AMT", ValueType::Decimal}},
                            true, true});
      const NameResolutionContext ctx{"APP", "APP", Dialect::Oracle};
      LanguageOptions opts;
      opts.extension = SqlExtension::Dameng;
      const std::string script =
          "CREATE GLOBAL TEMPORARY TABLE tmp_dm (id INT NOT NULL, amt DECIMAL(12,2));\n"
          "WITH x AS (SELECT id, amt FROM tmp_dm) SELECT id FROM x;\n";
      checkCompile("dameng gtt+cte", Dialect::Oracle, script, opts, &cat, ctx);
      checkFormatRoundTrip("dameng cte", Dialect::Oracle,
                           "WITH x AS (SELECT id, amt FROM t_order) SELECT id FROM x;", opts);
      const auto defPos = script.find("tmp_dm");
      const auto usePos = script.rfind("tmp_dm");
      const auto info = inspectSqlSymbolInScript(Dialect::Oracle, script, opts, &cat, ctx, usePos);
      check(info.kind == SqlSymbolKind::Table && info.temporary && info.canJumpToDefinition &&
                info.definitionRange.begin == defPos && info.columns.size() == 2,
            "dameng e2e temp table symbol jump/hover failed");
      const std::string procSql =
          "CREATE OR REPLACE PROCEDURE sp_e2e_dm(p_id IN INT) IS\n"
          "BEGIN\n"
          "    NULL;\n"
          "END;";
      checkRoutine("dameng procedure", Dialect::Oracle, procSql, opts, &cat, ctx);
    }

    std::cout << "PASS 5-dialect E2E closure (MySQL, MariaDB, PostgreSQL, SQL Server, Dameng)\n";
    return 0;
  } catch (const std::exception &e) {
    std::cerr << "FAIL dialect_e2e_closure: " << e.what() << '\n';
    return 1;
  }
}
