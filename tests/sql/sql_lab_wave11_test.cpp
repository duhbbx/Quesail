// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/compiler/conversion.hpp"
#include "quesail/sql/compiler/dialect_features.hpp"
#include <cstdlib>
#include <iostream>
#include <string>
#include <string_view>

namespace sql = quesail::sql::compiler;

namespace {

int failures = 0;

void fail(std::string_view name, std::string_view detail) {
  ++failures;
  std::cerr << "FAIL: " << name << " — " << detail << "\n";
}

std::string formatDiagnostics(const std::vector<sql::Diagnostic> &diags) {
  std::string out;
  for (const auto &d : diags) {
    out += " [" + std::to_string(static_cast<int>(d.code)) + "] " + d.message;
  }
  return out;
}

void checkSyntax(std::string_view name, sql::Dialect dialect, sql::SqlExtension ext,
                 const std::string &query, sql::LanguageOptions options = {}) {
  options.extension = ext;
  const auto res = sql::compile(dialect, query, options);
  if (!res->syntaxValid) {
    fail(name, "syntax invalid:" + formatDiagnostics(res->diagnostics));
  }
}

void checkRootKind(std::string_view name, sql::Dialect dialect, sql::SqlExtension ext,
                   const std::string &query, sql::StatementKind expected,
                   sql::LanguageOptions options = {}) {
  options.extension = ext;
  const auto res = sql::compile(dialect, query, options);
  if (!res->syntaxValid) {
    fail(name, "syntax invalid:" + formatDiagnostics(res->diagnostics));
    return;
  }
  if (res->model.roots.size() != 1) {
    fail(name, "expected 1 root statement, got " + std::to_string(res->model.roots.size()));
    return;
  }
  const auto &root = res->model.at(res->model.roots.front() - 1);
  if (root.kind != expected) {
    fail(name, "unexpected StatementKind");
  }
}

} // namespace

int main() {
  // 1. Dameng: MV REFRESH, script-embedded PL/SQL units, slash terminator
  checkSyntax("dameng mv refresh complete on demand", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
              "CREATE MATERIALIZED VIEW mv_demo REFRESH COMPLETE ON DEMAND AS SELECT 1 AS c FROM dual;");
  checkRootKind("dameng refresh mv", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
                "REFRESH MATERIALIZED VIEW mv_demo;", sql::StatementKind::RefreshMaterializedView);
  checkRootKind("dameng create function script", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
                "CREATE OR REPLACE FUNCTION f_dm(p INT) RETURN INT AS BEGIN RETURN p; END;\n/",
                sql::StatementKind::RoutineBlock);
  checkRootKind("dameng create package spec", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
                "CREATE OR REPLACE PACKAGE pkg_dm AS PROCEDURE p1; END pkg_dm;\n/",
                sql::StatementKind::RoutineBlock);
  checkRootKind("dameng create package body", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
                "CREATE OR REPLACE PACKAGE BODY pkg_dm AS PROCEDURE p1 AS BEGIN NULL; END; END pkg_dm;\n/",
                sql::StatementKind::RoutineBlock);
  checkRootKind("dameng anonymous declare block", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
                "DECLARE v INT := 1; BEGIN NULL; END;\n/",
                sql::StatementKind::RoutineBlock);

  // 2. OpenGauss: ||?|| concat param, MINUS, LIMIT offset, count, CMK/CEK privileges
  checkRootKind("opengauss concat placeholder", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
                "SELECT ST_GeographyFromText('SRID=4326;POINT('||?||' '||?||')')",
                sql::StatementKind::Select);
  checkRootKind("opengauss minus set op", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
                "SELECT 1 AS id MINUS SELECT 2 AS id ORDER BY id",
                sql::StatementKind::Select);
  checkRootKind("opengauss limit offset comma", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
                "SELECT 1 LIMIT 6, 2",
                sql::StatementKind::Select);
  checkRootKind("opengauss revoke client_master_key", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
                "REVOKE USAGE ON CLIENT_MASTER_KEY my_cmk FROM user1;",
                sql::StatementKind::DialectGrant);

  // 3. SQL Server: db..t + ON fg, GROUP BY ALL c1, c2, IS DISTINCT FROM SOME, PREDICT
  checkSyntax("sqlserver select into db..t on fg", sql::Dialect::SQLServer, sql::SqlExtension::None,
              "SELECT ALL c1 INTO myDb..t2 ON fg FROM t1;");
  checkRootKind("sqlserver group by all cols", sql::Dialect::SQLServer, sql::SqlExtension::None,
                "SELECT c1 FROM t1 GROUP BY ALL c1, c2;",
                sql::StatementKind::Select);
  {
    sql::LanguageOptions ss2022;
    ss2022.sqlServerMajor = 16;
    ss2022.sqlServerCompatibilityLevel = 160;
    checkRootKind("sqlserver is distinct from some subquery", sql::Dialect::SQLServer,
                  sql::SqlExtension::None,
                  "SELECT t1.name FROM t1 WHERE t1.name IS DISTINCT FROM SOME (SELECT t2.name FROM t2);",
                  sql::StatementKind::Select, ss2022);
  }
  checkRootKind("sqlserver predict row source", sql::Dialect::SQLServer, sql::SqlExtension::None,
                "SELECT d.*, p.Score FROM PREDICT(MODEL = @m, DATA = t AS d, RUNTIME = ONNX) WITH (Score float) AS p;",
                sql::StatementKind::Select);

  // 4. Oracle: CHR(... USING NCHAR_CS), XMLTABLE, multi-agg tuple PIVOT, REVOKE ON PROCEDURE
  checkRootKind("oracle chr using nchar_cs", sql::Dialect::Oracle, sql::SqlExtension::None,
                "SELECT CHR(187 USING NCHAR_CS) FROM dual;",
                sql::StatementKind::Select);
  checkRootKind("oracle xmltable row source", sql::Dialect::Oracle, sql::SqlExtension::None,
                "SELECT w.id, x.val FROM warehouses w, XMLTABLE('/w' PASSING w.spec COLUMNS val VARCHAR2(10) PATH 'v') x;",
                sql::StatementKind::Select);
  checkRootKind("oracle pivot multi agg tuple", sql::Dialect::Oracle, sql::SqlExtension::None,
                "SELECT * FROM s PIVOT (MAX(c1) AS mc1, COUNT(1) cnt FOR (i, p) IN ((1, 1) AS one_one, (1, 2) AS one_two));",
                sql::StatementKind::Select);
  checkRootKind("oracle revoke execute on procedure", sql::Dialect::Oracle, sql::SqlExtension::None,
                "REVOKE EXECUTE ON PROCEDURE p FROM george;",
                sql::StatementKind::Revoke);

  // 5. MySQL: /*+ optimizer hint */ (Oracle/PG still rejected!)
  checkRootKind("mysql optimizer hint", sql::Dialect::MySQL, sql::SqlExtension::None,
                "SELECT /*+ MAX_EXECUTION_TIME(1000) */ 1;",
                sql::StatementKind::Select);
  {
    const auto oraHint = sql::compile(sql::Dialect::Oracle, "SELECT /*+ INDEX(t) */ 1 FROM t");
    if (oraHint->ok()) {
      fail("oracle optimizer hint must stay rejected", "expected Oracle /*+ hint rejection");
    }
  }

  // 6. Dameng: RANGE partition with VALUES EQU OR LESS THAN, INTERVAL, and unquoted `time` column
  {
    sql::LanguageOptions dmOpts;
    dmOpts.extension = sql::SqlExtension::Dameng;
    const std::string callinfoSql =
        "CREATE TABLE callinfo (\n"
        "    caller   CHAR(15),\n"
        "    callee   CHAR(15),\n"
        "    time     DATETIME,\n"
        "    duration INT\n"
        ")\n"
        "PARTITION BY RANGE(time) (\n"
        "    PARTITION p1 VALUES LESS THAN ('2023-04-01'),\n"
        "    PARTITION p2 VALUES LESS THAN ('2023-07-01'),\n"
        "    PARTITION p3 VALUES LESS THAN ('2023-10-01'),\n"
        "    PARTITION p4 VALUES EQU OR LESS THAN ('2023-12-31')\n"
        ");";
    const auto callinfo = sql::compile(sql::Dialect::Oracle, callinfoSql, dmOpts);
    if (!callinfo->ok()) {
      fail("dameng callinfo range partition", "compile failed:" + formatDiagnostics(callinfo->diagnostics));
    } else if (callinfo->model.roots.size() != 1) {
      fail("dameng callinfo range partition", "expected 1 root statement");
    } else {
      const auto &stmt = callinfo->model.at(callinfo->model.roots.front() - 1);
      const auto &part = stmt.ddl->oraclePartition;
      if (!part || part->partitions.size() != 4 ||
          part->partitions[0].rangeUpperInclusive ||
          part->partitions[1].rangeUpperInclusive ||
          part->partitions[2].rangeUpperInclusive ||
          !part->partitions[3].rangeUpperInclusive) {
        fail("dameng callinfo rangeUpperInclusive flags", "unexpected inclusive flags on p1..p4");
      }
    }

    const std::string agesSql =
        "CREATE TABLE ages (\n"
        "    name VARCHAR(20),\n"
        "    age  INT\n"
        ")\n"
        "PARTITION BY RANGE(age) INTERVAL(10) (\n"
        "    PARTITION p1 VALUES EQU OR LESS THAN (18),\n"
        "    PARTITION p2 VALUES EQU OR LESS THAN (35),\n"
        "    PARTITION p3 VALUES EQU OR LESS THAN (60),\n"
        "    PARTITION p4 VALUES EQU OR LESS THAN (100)\n"
        ");";
    const auto ages = sql::compile(sql::Dialect::Oracle, agesSql, dmOpts);
    if (!ages->ok()) {
      fail("dameng ages interval partition", "compile failed:" + formatDiagnostics(ages->diagnostics));
    } else if (ages->model.roots.size() != 1) {
      fail("dameng ages interval partition", "expected 1 root statement");
    } else {
      const auto &stmt = ages->model.at(ages->model.roots.front() - 1);
      const auto &part = stmt.ddl->oraclePartition;
      if (!part || !part->interval || part->partitions.size() != 4 ||
          !part->partitions[0].rangeUpperInclusive ||
          !part->partitions[1].rangeUpperInclusive ||
          !part->partitions[2].rangeUpperInclusive ||
          !part->partitions[3].rangeUpperInclusive) {
        fail("dameng ages interval/inclusive flags", "expected interval and inclusive bounds on p1..p4");
      }
    }

    const auto oraReject = sql::compile(
        sql::Dialect::Oracle,
        "CREATE TABLE t_ora (id INT) PARTITION BY RANGE(id) (PARTITION p1 VALUES EQU OR LESS THAN (10));");
    if (oraReject->ok()) {
      fail("oracle must reject VALUES EQU OR LESS THAN", "expected plain Oracle to reject DM8 syntax");
    }

    const auto dmTimeLit = sql::compile(
        sql::Dialect::Oracle, "SELECT TIME '12:00:00' FROM dual;", dmOpts);
    if (!dmTimeLit->ok()) {
      fail("dameng TIME literal", "compile failed:" + formatDiagnostics(dmTimeLit->diagnostics));
    }

    // 7. Dameng: LIST partition VALUES DEFAULT (unparenthesized & parenthesized) + partition STORAGE(...)
    const auto checkDmOk = [&](const char *label, const std::string &sqlText) {
      auto res = sql::compile(sql::Dialect::Oracle, sqlText, dmOpts);
      if (!res->ok()) {
        fail(label, "compile failed:" + formatDiagnostics(res->diagnostics));
      }
      return res;
    };
    const auto checkOraReject = [&](const char *label, const std::string &sqlText,
                                    int oraMajor = 19) {
      sql::LanguageOptions oraOpts;
      oraOpts.oracleMajor = oraMajor;
      const auto res = sql::compile(sql::Dialect::Oracle, sqlText, oraOpts);
      if (res->ok()) {
        fail(label, "expected plain Oracle to reject DM8 syntax");
      }
    };

    const auto listDef = checkDmOk(
        "dameng list partition VALUES DEFAULT",
        "CREATE TABLE t_list (id INT, region VARCHAR(20)) "
        "PARTITION BY LIST(region) ("
        "  PARTITION p_east VALUES ('BJ', 'SH'), "
        "  PARTITION p_def VALUES DEFAULT"
        ");");
    if (listDef->ok() && listDef->model.roots.size() == 1) {
      const auto &part = listDef->model.at(listDef->model.roots.front() - 1).ddl->oraclePartition;
      if (!part || part->partitions.size() != 2 || !part->partitions[1].defaultPartition) {
        fail("dameng list partition default flag", "expected p_def.defaultPartition");
      }
    }
    checkDmOk(
        "dameng list partition VALUES (DEFAULT)",
        "CREATE TABLE t_list2 (id INT, region VARCHAR(20)) "
        "PARTITION BY LIST(region) (PARTITION p_def VALUES (DEFAULT));");
    checkDmOk(
        "dameng hash partitions with STORAGE",
        "CREATE TABLE t_hash (id INT, name VARCHAR(20)) "
        "PARTITION BY HASH(id) PARTITIONS 4 STORAGE(ON ts1);");
    checkDmOk(
        "dameng range interval with STORAGE",
        "CREATE TABLE t_int_st (id INT, age INT) "
        "PARTITION BY RANGE(age) INTERVAL(10) STORAGE(ON ts1) ("
        "  PARTITION p1 VALUES EQU OR LESS THAN (18) STORAGE(ON ts1) TABLESPACE ts2"
        ");");
    checkDmOk(
        "dameng alter table add list default partition",
        "ALTER TABLE t_list ADD PARTITION p_other VALUES DEFAULT;");

    // 8. Dameng: UPDATE ... SET ... FROM ... WHERE ...
    checkDmOk(
        "dameng update from",
        "UPDATE t1 SET t1.v = t2.v FROM t2 WHERE t1.id = t2.id;");
    checkOraReject(
        "oracle 19c rejects update from",
        "UPDATE t1 SET t1.v = t2.v FROM t2 WHERE t1.id = t2.id;", 19);

    // 9. Dameng: CREATE TABLE ... LIKE ...
    checkDmOk("dameng create table like", "CREATE TABLE t2 LIKE t1;");
    checkDmOk("dameng create table like with storage", "CREATE TABLE t2 LIKE t1 STORAGE(ON ts1);");
    checkOraReject("oracle rejects create table like", "CREATE TABLE t2 LIKE t1;");

    // 10. Dameng: Oracle-style (+) outer join
    checkDmOk(
        "dameng (+) outer join",
        "SELECT a.id, b.name FROM t1 a, t2 b WHERE a.id = b.id(+);");

    // 11. Dameng: unquoted common non-reserved keywords & alias boundaries
    checkDmOk(
        "dameng unquoted non-reserved columns",
        "CREATE TABLE demo_kw ("
        "  comment VARCHAR(200) COMMENT 'remark', "
        "  offset INT, start DATETIME, cache INT, percent INT, "
        "  row INT, rows INT, skip INT, option VARCHAR(32), "
        "  output VARCHAR(32), first INT, filter INT, nulls INT, over INT"
        ");");
    checkDmOk(
        "dameng query non-reserved cols with offset limit nulls",
        "SELECT comment, offset, start, over FROM demo_kw ORDER BY offset NULLS FIRST OFFSET 5 LIMIT 10;");
    checkDmOk(
        "dameng query offset fetch",
        "SELECT a FROM demo_kw OFFSET 5 ROWS FETCH NEXT 10 ROWS ONLY;");
    checkDmOk(
        "dameng query top percent with ties",
        "SELECT TOP 10 PERCENT WITH TIES a FROM demo_kw;");
    checkDmOk(
        "dameng window over after bare alias",
        "SELECT ROW_NUMBER() OVER (ORDER BY start) FROM demo_kw;");
    checkDmOk(
        "dameng start with connect by after bare alias",
        "SELECT * FROM demo_kw START WITH id = 1 CONNECT BY PRIOR id = parent_id;");
    checkDmOk(
        "dameng for update skip locked",
        "SELECT * FROM demo_kw FOR UPDATE SKIP LOCKED;");

    // 12. Dameng: INSERT DEFAULT VALUES, REPLACE INTO, ON DUPLICATE KEY UPDATE
    checkDmOk("dameng insert default values", "INSERT INTO t DEFAULT VALUES;");
    checkDmOk("dameng replace into", "REPLACE INTO t(id, name) VALUES (1, 'a');");
    checkDmOk(
        "dameng insert on duplicate key update",
        "INSERT INTO t(id, name) VALUES (1, 'a') ON DUPLICATE KEY UPDATE name = VALUES(name);");
    checkOraReject("oracle rejects replace into", "REPLACE INTO t(id, name) VALUES (1, 'a');");
    checkOraReject(
        "oracle rejects on duplicate key update",
        "INSERT INTO t(id, name) VALUES (1, 'a') ON DUPLICATE KEY UPDATE name = VALUES(name);");

    // 13. Dameng: column-level & table-level ENCRYPT
    checkDmOk(
        "dameng column and table encrypt",
        "CREATE TABLE sec_t ("
        "  id INT, "
        "  phone VARCHAR(50) ENCRYPT WITH AES128_CBC BY 'k1' MANUAL HASH SALT, "
        "  note VARCHAR(50) ENCRYPT WITH SM4_CBC"
        ") ENCRYPT WITH AES128_CBC;");

    // 14. Dameng: CREATE TABLE ... PARTITION BY ... AS SELECT ...
    checkDmOk(
        "dameng ctas with partition by",
        "CREATE TABLE t_part PARTITION BY RANGE(id) (PARTITION p1 VALUES LESS THAN (100)) AS SELECT 1 AS id FROM dual;");

    // 15. Dameng: CREATE TEMPORARY / LOCAL TEMPORARY TABLE
    checkDmOk("dameng create temporary table", "CREATE TEMPORARY TABLE tmp_a (id INT);");
    checkDmOk(
        "dameng create local temporary table",
        "CREATE LOCAL TEMPORARY TABLE tmp_b (id INT) ON COMMIT PRESERVE ROWS;");
    checkOraReject("oracle rejects bare temporary table", "CREATE TEMPORARY TABLE tmp_a (id INT);");
  }

  // 16. Cross-dialect relational partitioning wave
  {
    const auto checkOk = [&](const char *label, sql::Dialect dialect, const std::string &sqlText,
                             sql::LanguageOptions opts = {}) {
      auto res = sql::compile(dialect, sqlText, opts);
      if (!res->ok()) fail(label, "compile failed:" + formatDiagnostics(res->diagnostics));
      return res;
    };
    const auto checkFail = [&](const char *label, sql::Dialect dialect, const std::string &sqlText,
                               sql::LanguageOptions opts = {}) {
      auto res = sql::compile(dialect, sqlText, opts);
      if (res->ok()) fail(label, "expected failure but succeeded");
    };

    // 16a. OceanBase (MySQL mode) full MySQL-compatible partitioning
    checkOk("oceanbase mysql range partition", sql::Dialect::OceanBase,
            "CREATE TABLE ob_r (id INT, dt INT) PARTITION BY RANGE(dt) ("
            "  PARTITION p0 VALUES LESS THAN (2024), "
            "  PARTITION p1 VALUES LESS THAN (MAXVALUE));");
    checkOk("oceanbase mysql range columns + subpartition", sql::Dialect::OceanBase,
            "CREATE TABLE ob_rc (id INT, dt DATE) "
            "PARTITION BY RANGE COLUMNS(dt) SUBPARTITION BY HASH(id) SUBPARTITIONS 4 ("
            "  PARTITION p0 VALUES LESS THAN ('2024-01-01'), "
            "  PARTITION p1 VALUES LESS THAN (MAXVALUE));");
    checkOk("oceanbase mysql list columns", sql::Dialect::OceanBase,
            "CREATE TABLE ob_lc (id INT, region VARCHAR(16)) "
            "PARTITION BY LIST COLUMNS(region) ("
            "  PARTITION p_a VALUES IN ('BJ', 'SH'), "
            "  PARTITION p_b VALUES IN ('GZ'));");
    checkOk("oceanbase mysql select partition", sql::Dialect::OceanBase,
            "SELECT * FROM ob_r PARTITION (p1);");
    checkOk("oceanbase mysql alter add partition", sql::Dialect::OceanBase,
            "ALTER TABLE ob_r ADD PARTITION (PARTITION p2 VALUES LESS THAN (2026));");
    checkOk("oceanbase mysql alter drop partition", sql::Dialect::OceanBase,
            "ALTER TABLE ob_r DROP PARTITION p0;");
    checkOk("oceanbase mysql alter truncate partition", sql::Dialect::OceanBase,
            "ALTER TABLE ob_r TRUNCATE PARTITION p1;");
    checkOk("oceanbase mysql alter reorganize partition", sql::Dialect::OceanBase,
            "ALTER TABLE ob_r REORGANIZE PARTITION p1 INTO ("
            "  PARTITION p1a VALUES LESS THAN (2025), "
            "  PARTITION p1b VALUES LESS THAN (MAXVALUE));");
    checkOk("oceanbase mysql alter coalesce partition", sql::Dialect::OceanBase,
            "ALTER TABLE ob_r COALESCE PARTITION 2;");
    checkOk("oceanbase mysql alter remove partitioning", sql::Dialect::OceanBase,
            "ALTER TABLE ob_r REMOVE PARTITIONING;");

    // 16b. PostgreSQL 17+ SPLIT PARTITION & MERGE PARTITIONS
    sql::LanguageOptions pg17, pg16;
    pg17.postgresMajor = 17;
    pg16.postgresMajor = 16;
    const std::string pgSplit =
        "ALTER TABLE orders SPLIT PARTITION p_2024 INTO ("
        "  PARTITION p_2024_h1 FOR VALUES FROM ('2024-01-01') TO ('2024-07-01'), "
        "  PARTITION p_2024_h2 FOR VALUES FROM ('2024-07-01') TO ('2025-01-01'));";
    const std::string pgMerge =
        "ALTER TABLE orders MERGE PARTITIONS (p_2024_h1, p_2024_h2) INTO p_2024;";
    checkOk("pg17 split partition", sql::Dialect::PostgreSQL, pgSplit, pg17);
    checkOk("pg17 merge partitions", sql::Dialect::PostgreSQL, pgMerge, pg17);
    checkFail("pg16 rejects split partition", sql::Dialect::PostgreSQL, pgSplit, pg16);
    checkFail("pg16 rejects merge partitions", sql::Dialect::PostgreSQL, pgMerge, pg16);
    checkFail("pg17 rejects single-target split", sql::Dialect::PostgreSQL,
              "ALTER TABLE orders SPLIT PARTITION p_2024 INTO ("
              "  PARTITION p_only FOR VALUES FROM ('2024-01-01') TO ('2025-01-01'));", pg17);
    checkFail("pg17 rejects single-source merge", sql::Dialect::PostgreSQL,
              "ALTER TABLE orders MERGE PARTITIONS (p_only) INTO p_2024;", pg17);

    // 16c. PG-family domestic DBs: Oracle-style inline partition definitions & partition selection
    const std::string pgInlineRange =
        "CREATE TABLE t_pg_dom (id INT, dt DATE) "
        "PARTITION BY RANGE(dt) ("
        "  PARTITION p1 VALUES LESS THAN ('2024-01-01'), "
        "  PARTITION p_max VALUES LESS THAN (MAXVALUE));";
    const std::string pgInlineInterval =
        "CREATE TABLE t_pg_dom_iv (id INT, dt DATE) "
        "PARTITION BY RANGE(dt) INTERVAL('1 month') ("
        "  PARTITION p1 VALUES LESS THAN ('2024-01-01'));";
    for (const auto ext : {sql::SqlExtension::OpenGauss, sql::SqlExtension::Vastbase,
                           sql::SqlExtension::HighGo, sql::SqlExtension::IvorySql}) {
      sql::LanguageOptions domOpts;
      domOpts.extension = ext;
      checkOk("pg domestic inline range", sql::Dialect::PostgreSQL, pgInlineRange, domOpts);
      checkOk("pg domestic inline interval", sql::Dialect::PostgreSQL, pgInlineInterval, domOpts);
      checkOk("pg domestic select partition", sql::Dialect::PostgreSQL,
              "SELECT * FROM t_pg_dom PARTITION (p1);", domOpts);
      checkOk("pg domestic select partition for", sql::Dialect::PostgreSQL,
              "SELECT * FROM t_pg_dom PARTITION FOR ('2024-02-01');", domOpts);
    }
    checkFail("plain pg rejects oracle-style inline VALUES LESS THAN",
              sql::Dialect::PostgreSQL, pgInlineRange, pg17);

    // 16d. Oracle family: PARTITION BY REFERENCE, ENABLE/DISABLE ROW MOVEMENT, SET INTERVAL/STORE IN, PARTITION selection
    sql::LanguageOptions ora10, ora19;
    ora10.oracleMajor = 10;
    ora19.oracleMajor = 19;
    const std::string refSql =
        "CREATE TABLE child_t (id INT, parent_id INT NOT NULL, "
        "CONSTRAINT fk_p FOREIGN KEY (parent_id) REFERENCES parent_t(id)) "
        "PARTITION BY REFERENCE (fk_p);";
    checkOk("oracle 19c partition by reference", sql::Dialect::Oracle, refSql, ora19);
    checkOk("oracle 19c partition by reference explicit", sql::Dialect::Oracle,
            "CREATE TABLE child_t2 (id INT, parent_id INT NOT NULL, "
            "CONSTRAINT fk_p FOREIGN KEY (parent_id) REFERENCES parent_t(id)) "
            "PARTITION BY REFERENCE (fk_p) (PARTITION p1 TABLESPACE ts1, PARTITION p2 TABLESPACE ts2);", ora19);
    checkFail("oracle 10g rejects partition by reference", sql::Dialect::Oracle, refSql, ora10);
    for (const auto ext : {sql::SqlExtension::None, sql::SqlExtension::Dameng,
                           sql::SqlExtension::OceanBaseOracle}) {
      sql::LanguageOptions oOpts;
      oOpts.extension = ext;
      if (ext == sql::SqlExtension::None) oOpts.oracleMajor = 19;
      checkOk("oracle family enable row movement", sql::Dialect::Oracle,
              "ALTER TABLE t ENABLE ROW MOVEMENT;", oOpts);
      checkOk("oracle family disable row movement", sql::Dialect::Oracle,
              "ALTER TABLE t DISABLE ROW MOVEMENT;", oOpts);
      checkOk("oracle family set interval expr", sql::Dialect::Oracle,
              "ALTER TABLE t SET INTERVAL (NUMTOYMINTERVAL(1, 'MONTH'));", oOpts);
      checkOk("oracle family set interval off", sql::Dialect::Oracle,
              "ALTER TABLE t SET INTERVAL ();", oOpts);
      checkOk("oracle family set store in", sql::Dialect::Oracle,
              "ALTER TABLE t SET STORE IN (ts1, ts2);", oOpts);
    }
    for (const auto ext : {sql::SqlExtension::Dameng, sql::SqlExtension::OceanBaseOracle,
                           sql::SqlExtension::YashanDb, sql::SqlExtension::Oscar}) {
      sql::LanguageOptions oOpts;
      oOpts.extension = ext;
      checkOk("oracle family select partition", sql::Dialect::Oracle,
              "SELECT * FROM t PARTITION (p1);", oOpts);
      checkOk("oracle family select subpartition", sql::Dialect::Oracle,
              "SELECT * FROM t SUBPARTITION (sp1);", oOpts);
    }

    // 16e. SQL Server: CREATE INDEX ... ON partition_scheme(col) & TEXTIMAGE_ON
    checkOk("sqlserver create clustered index on scheme", sql::Dialect::SQLServer,
            "CREATE CLUSTERED INDEX CIX_Orders ON dbo.Orders (OrderID) ON PS_OrderID (OrderID);");
    checkOk("sqlserver create filtered index on scheme", sql::Dialect::SQLServer,
            "CREATE NONCLUSTERED INDEX IX_Orders ON dbo.Orders (OrderID) WHERE Amount > 0 ON PS_OrderID (OrderID);");
    checkOk("sqlserver create table with textimage_on", sql::Dialect::SQLServer,
            "CREATE TABLE dbo.Docs (id INT, body NVARCHAR(MAX)) ON PS_OrderID (id) TEXTIMAGE_ON [PRIMARY];");

    // 16f. MariaDB: LIST DEFAULT & SYSTEM_TIME partitions
    const std::string mariaListDef =
        "CREATE TABLE t_m_list (id INT, region VARCHAR(16)) "
        "PARTITION BY LIST COLUMNS(region) ("
        "  PARTITION p_a VALUES IN ('a'), "
        "  PARTITION p_def DEFAULT);";
    const std::string mariaListValDef =
        "CREATE TABLE t_m_list2 (id INT, region VARCHAR(16)) "
        "PARTITION BY LIST COLUMNS(region) ("
        "  PARTITION p_a VALUES IN ('a'), "
        "  PARTITION p_def VALUES IN (DEFAULT));";
    checkOk("mariadb list partition default", sql::Dialect::MariaDB, mariaListDef);
    checkOk("mariadb list partition values in default", sql::Dialect::MariaDB, mariaListValDef);
    checkOk("mariadb system_time partition", sql::Dialect::MariaDB,
            "CREATE TABLE t_ver (id INT) WITH SYSTEM VERSIONING "
            "PARTITION BY SYSTEM_TIME INTERVAL 1 MONTH ("
            "  PARTITION p0 HISTORY, PARTITION p_cur CURRENT);");
    checkFail("mysql rejects values in default", sql::Dialect::MySQL, mariaListValDef);
  }

  if (failures > 0) {
    std::cerr << failures << " check(s) failed\n";
    return EXIT_FAILURE;
  }
  std::cout << "sql_lab_wave11_test: all checks passed\n";
  return EXIT_SUCCESS;
}
