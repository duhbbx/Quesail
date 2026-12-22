// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/compiler/formatter.hpp"
#include <iostream>
#include <string>
#include <string_view>

namespace {

namespace sql = quesail::sql::compiler;

int gFailures = 0;

void fail(std::string_view name, std::string_view reason) {
  std::cerr << "FAIL [" << name << "]: " << reason << '\n';
  ++gFailures;
}

std::string formatDiags(const std::vector<sql::Diagnostic> &diags) {
  std::string out;
  for (const auto &d : diags) out += " | " + d.message;
  return out;
}

void checkSyntax(std::string_view name, sql::Dialect dialect, sql::SqlExtension ext,
                 const std::string &query) {
  sql::LanguageOptions options;
  options.extension = ext;
  const auto res = sql::compile(dialect, query, options);
  if (!res->syntaxValid) fail(name, "expected syntaxValid:" + formatDiags(res->diagnostics));
}

void checkRejected(std::string_view name, sql::Dialect dialect, sql::SqlExtension ext,
                   const std::string &query) {
  sql::LanguageOptions options;
  options.extension = ext;
  const auto res = sql::compile(dialect, query, options);
  if (res->ok()) fail(name, "expected rejection, but query succeeded");
}

} // namespace

int main() {
  // 1. TiDB (Wave 57)
  checkSyntax("tidb explain format plan_tree", sql::Dialect::TiDB, sql::SqlExtension::None,
              "EXPLAIN FORMAT = 'plan_tree' SELECT 1;");
  checkSyntax("tidb explain analyze true_card_cost", sql::Dialect::TiDB, sql::SqlExtension::None,
              "EXPLAIN ANALYZE FORMAT = 'true_card_cost' SELECT 1;");
  checkSyntax("tidb table query intersect", sql::Dialect::TiDB, sql::SqlExtension::None,
              "TABLE t1 INTERSECT SELECT c2 FROM t2;");
  checkSyntax("tidb load stats and load data", sql::Dialect::TiDB, sql::SqlExtension::None,
              "LOAD STATS '/tmp/stats.json'; LOAD DATA INFILE '/tmp/t.csv' INTO TABLE t WITH threads=10;");
  checkSyntax("tidb grant revoke", sql::Dialect::TiDB, sql::SqlExtension::None,
              "GRANT BINLOG MONITOR ON *.* TO 'u1'@'localhost'; REVOKE CREATE MASKING POLICY ON *.* FROM 'u1'@'%';");
  checkSyntax("tidb flush stats_delta", sql::Dialect::TiDB, sql::SqlExtension::None,
              "FLUSH STATS_DELTA db1.t1, db2.* CLUSTER;");
  checkSyntax("tidb admin cleanup table lock", sql::Dialect::TiDB, sql::SqlExtension::None,
              "ADMIN CLEANUP TABLE LOCK t1, t2;");
  checkSyntax("tidb admin show ddl still works", sql::Dialect::TiDB, sql::SqlExtension::None,
              "ADMIN SHOW DDL;");
  checkSyntax("tidb create alter user and masking policy", sql::Dialect::TiDB, sql::SqlExtension::None,
              "CREATE USER u1 ATTRIBUTE '{}'; ALTER USER u1 COMMENT 'ok'; CREATE MASKING POLICY p ON t(c);");
  checkSyntax("tidb alter database charset", sql::Dialect::TiDB, sql::SqlExtension::None,
              "ALTER DATABASE t DEFAULT CHARSET = 'utf8mb4' COLLATE = 'utf8mb4_bin';");
  checkSyntax("tidb alter table extra actions", sql::Dialect::TiDB, sql::SqlExtension::None,
              "ALTER TABLE t ORDER BY a; ALTER TABLE t CONVERT TO CHARACTER SET utf8mb4; "
              "ALTER TABLE t READ ONLY; ALTER TABLE t REMOVE PARTITIONING; "
              "ALTER TABLE t DISCARD TABLESPACE; ALTER TABLE t STATS_OPTIONS=DEFAULT;");
  checkSyntax("tidb show masking policies and builtins", sql::Dialect::TiDB, sql::SqlExtension::None,
              "SHOW MASKING POLICIES FOR t; SHOW BUILTINS;");
  checkRejected("tidb point column stays rejected", sql::Dialect::TiDB, sql::SqlExtension::None,
                "CREATE TABLE geometry_test (p POINT);");
  checkRejected("tidb fulltext index stays rejected", sql::Dialect::TiDB, sql::SqlExtension::None,
                "ALTER TABLE articles ADD FULLTEXT KEY i(body);");
  checkRejected("tidb explain format vars stays rejected", sql::Dialect::TiDB, sql::SqlExtension::None,
                "EXPLAIN FORMAT = 'vars' SELECT 1;");

  // 2. openGauss (Wave 57)
  checkSyntax("opengauss cast default on conversion error", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
              "SELECT CAST('1' AS NUMERIC DEFAULT '123' ON CONVERSION ERROR, '9999');");
  checkSyntax("opengauss cast format arg", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
              "SELECT CAST('1999-January-01' AS DATE, 'YYYY-Month-DD');");
  checkSyntax("opengauss listagg within group", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
              "SELECT b, LISTAGG(a, ',') WITHIN GROUP (ORDER BY b DESC) FROM t GROUP BY 1;");
  checkSyntax("opengauss cume_dist within group multi", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
              "SELECT CUME_DIST(15500, .05) WITHIN GROUP (ORDER BY salary ASC NULLS LAST, commission_pct) FROM employees;");
  checkSyntax("opengauss composite field access", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
              "SELECT a[5].f1, (d).a FROM t;");
  checkSyntax("opengauss table partition selection", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
              "SELECT * FROM t_part PARTITION(p1_1) ORDER BY 1;");
  checkSyntax("opengauss columnar compression and charset", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
              "CREATE TABLE cmpr (id INT AUTO_INCREMENT PRIMARY KEY, a VARCHAR(20) PREFIX, "
              "b INT DELTA, c NUMERIC(20) DICTIONARY, d VARCHAR(32) CHARACTER SET gbk COLLATE gbk_bin);");
  checkSyntax("opengauss alter table grouped add and nocompress", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
              "ALTER TABLE t SET NOCOMPRESS; ALTER TABLE t ADD (IF NOT EXISTS a INT, b TEXT); "
              "ALTER TABLE t ADD COLUMN x INT FIRST; ALTER TABLE t ADD UNIQUE USING BTREE (f1 DESC);");
  checkSyntax("opengauss like symbol operators", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
              "SELECT * FROM t WHERE city ~~ 'a%' OR city !~~ 'b%';");

  // 3. CockroachDB (Wave 57)
  checkSyntax("cockroach create statistics and alter default privileges", sql::Dialect::PostgreSQL, sql::SqlExtension::CockroachDb,
              "CREATE STATISTICS s FROM t; ALTER DEFAULT PRIVILEGES FOR ROLE r REVOKE USAGE ON SEQUENCES FROM public;");
  checkSyntax("cockroach declare cursor and use and analyze", sql::Dialect::PostgreSQL, sql::SqlExtension::CockroachDb,
              "DECLARE foo CURSOR WITH HOLD FOR SELECT 1; USE mydb; ANALYZE t;");
  checkSyntax("cockroach alter database/table/type/schema", sql::Dialect::PostgreSQL, sql::SqlExtension::CockroachDb,
              "CREATE DATABASE IF NOT EXISTS db1 WITH OWNER root; ALTER DATABASE db1 RENAME TO db2; "
              "ALTER TABLE t SET SCHEMA s2; ALTER TABLE t ENABLE ROW LEVEL SECURITY; "
              "ALTER TABLE t OWNER TO root; ALTER TYPE e DROP VALUE 'old'; CREATE SCHEMA AUTHORIZATION u;");
  checkSyntax("cockroach bracket dml row source", sql::Dialect::PostgreSQL, sql::SqlExtension::CockroachDb,
              "SELECT count(*) FROM [DELETE FROM unindexed LIMIT 5 RETURNING v];");
  checkSyntax("cockroach similar to escape", sql::Dialect::PostgreSQL, sql::SqlExtension::CockroachDb,
              "SELECT 'a' SIMILAR TO 'a%' ESCAPE '\\\\';");

  // 4. SQLite (Wave 57)
  checkSyntax("sqlite check on conflict", sql::Dialect::SQLite, sql::SqlExtension::None,
              "CREATE TABLE t (a, b, PRIMARY KEY (a) ON CONFLICT REPLACE, "
              "CONSTRAINT u UNIQUE (b) ON CONFLICT IGNORE, CHECK (a > b) ON CONFLICT FAIL);");
  checkSyntax("sqlite view and offset contextual identifiers", sql::Dialect::SQLite, sql::SqlExtension::None,
              "SELECT 1 IN view, 1 IN offset FROM t;");

  // 5. MySQL CREATE EVENT formatting (user-reported layout)
  {
    const std::string eventSql =
        "CREATE DEFINER = `root`@`%` EVENT `ev_cleanup_salary_history` "
        "ON SCHEDULE EVERY 1 DAY STARTS '2026-12-21 08:56:00' "
        "ON COMPLETION NOT PRESERVE ENABLE DO "
        "DELETE FROM salary_history WHERE effective_date < DATE_SUB(CURDATE(), INTERVAL 2 YEAR)";
    const auto formatted = sql::formatSql(sql::Dialect::MySQL, eventSql);
    if (!formatted.ok()) fail("mysql event format ok", formatDiags(formatted.diagnostics));
    if (formatted.sql.find("`root`@`%`") == std::string::npos)
      fail("mysql event format keeps definer intact", formatted.sql);
    if (formatted.sql.find("\n  ON SCHEDULE") == std::string::npos &&
        formatted.sql.find("\n    ON SCHEDULE") == std::string::npos)
      fail("mysql event format breaks ON SCHEDULE", formatted.sql);
    if (formatted.sql.find("\n  ON COMPLETION") == std::string::npos &&
        formatted.sql.find("\n    ON COMPLETION") == std::string::npos)
      fail("mysql event format breaks ON COMPLETION", formatted.sql);
    if (formatted.sql.find("\n  ENABLE\nDO\nDELETE") == std::string::npos &&
        formatted.sql.find("\n    ENABLE\nDO\nDELETE") == std::string::npos)
      fail("mysql event format breaks ENABLE / DO / body", formatted.sql);
    const auto oneLine = sql::formatSql(sql::Dialect::MySQL, eventSql, sql::formatPreset("OneLine"));
    if (oneLine.sql.find('\n') != std::string::npos)
      fail("mysql event format OneLine stays single line", oneLine.sql);
    const auto pgEvtTrigger = sql::formatSql(
        sql::Dialect::PostgreSQL,
        "CREATE EVENT TRIGGER evt_ddl ON ddl_command_end EXECUTE FUNCTION event_ddl();");
    if (!pgEvtTrigger.ok()) fail("pg event trigger format ok", formatDiags(pgEvtTrigger.diagnostics));
    if (pgEvtTrigger.sql.find("\n  ON ddl_command_end") != std::string::npos)
      fail("pg event trigger unaffected by MySQL EVENT rules", pgEvtTrigger.sql);
  }

  // 6. Dameng hierarchy diagnostic wording (never says Oracle)
  {
    sql::LanguageOptions dm;
    dm.extension = sql::SqlExtension::Dameng;
    const auto res = sql::compile(
        sql::Dialect::Oracle,
        "SELECT EMP_ID, CONNECT_BY_ISLEAF FROM DM_TEST2.T_EMP "
        "START WITH EMP_ID = 100 CONNECT BY PRIOR EMP_ID = MANAGER_ID WHERE CONNECT_BY_ISLEAF = 0;",
        dm);
    const auto msgs = formatDiags(res->diagnostics);
    if (res->ok()) fail("dameng where after connect by rejected", "unexpectedly succeeded");
    if (msgs.find("Dameng WHERE must precede START WITH and CONNECT BY") == std::string::npos)
      fail("dameng where after connect by names Dameng", msgs);
    if (msgs.find("Oracle") != std::string::npos)
      fail("dameng where after connect by avoids Oracle", msgs);
  }

  // 7. Dameng built-in data dictionary & dynamic performance views
  {
    struct CompleteEmptyCatalog final : sql::CatalogSnapshot {
      std::optional<sql::TableDefinition> findTable(const sql::NameResolutionContext &,
                                                    const std::vector<std::string> &) const override {
        return {};
      }
      bool tableLookupComplete(const sql::NameResolutionContext &,
                               const std::vector<std::string> &) const override {
        return true;
      }
    } emptyCatalog;
    sql::LanguageOptions dm;
    dm.extension = sql::SqlExtension::Dameng;
    const std::string views[] = {
        "DBA_SYS_PRIVS", "DBA_ROLE_PRIVS", "USER_SYS_PRIVS",
        "USER_OBJECTS", "USER_TAB_COLUMNS", "USER_CONSTRAINTS",
        "V$SESSIONS", "V$SQL_HISTORY", "V$SYSTEM_LARGE_MEM_SQLS",
        "V$SYSTEM_EVENT", "V$SYSSTAT", "V$MEM_POOL"};
    for (const auto &view : views) {
      const auto res = sql::compile(sql::Dialect::Oracle,
                                    "SELECT * FROM " + view + ";", dm, &emptyCatalog);
      for (const auto &d : res->diagnostics) {
        if (d.code == sql::DiagnosticCode::UnknownTable || d.code == sql::DiagnosticCode::UnknownColumn)
          fail("dameng builtin view " + view, d.message);
      }
    }
    const auto missing = sql::compile(sql::Dialect::Oracle,
                                      "SELECT * FROM T_NONEXISTENT_TABLE;", dm, &emptyCatalog);
    bool sawUnknownTable = false;
    for (const auto &d : missing->diagnostics)
      if (d.code == sql::DiagnosticCode::UnknownTable) sawUnknownTable = true;
    if (!sawUnknownTable)
      fail("dameng nonexistent table still reports UnknownTable", formatDiags(missing->diagnostics));
    const auto badDual = sql::compile(sql::Dialect::Oracle,
                                      "SELECT ledger_id FROM DUAL;", dm, &emptyCatalog);
    bool sawUnknownColumn = false;
    for (const auto &d : badDual->diagnostics)
      if (d.code == sql::DiagnosticCode::UnknownColumn) sawUnknownColumn = true;
    if (!sawUnknownColumn)
      fail("dameng dual unknown column still reports UnknownColumn", formatDiags(badDual->diagnostics));
  }

  if (gFailures == 0) {
    std::cout << "All Wave 57 SQL Lab grammar checks passed!\n";
    return 0;
  }
  std::cerr << gFailures << " Wave 57 check(s) failed.\n";
  return 1;
}
