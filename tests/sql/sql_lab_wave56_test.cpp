// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/compiler/compiler.hpp"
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
  // 1. TiDB native syntax (Wave 56)
  checkSyntax("tidb optimizer hint", sql::Dialect::TiDB, sql::SqlExtension::None,
              "WITH cte AS (SELECT * FROM t) SELECT /*+ MAX_EXECUTION_TIME(1000) */ * FROM cte;");
  checkSyntax("tidb analyze incremental table", sql::Dialect::TiDB, sql::SqlExtension::None,
              "ANALYZE INCREMENTAL TABLE t INDEX idx;");
  checkSyntax("tidb explain analyze format json sqldigest", sql::Dialect::TiDB, sql::SqlExtension::None,
              "EXPLAIN ANALYZE FORMAT = 'json' 'sqldigest';");
  checkSyntax("tidb explain analyze sqldigest", sql::Dialect::TiDB, sql::SqlExtension::None,
              "EXPLAIN ANALYZE 'sqldigest';");
  checkSyntax("tidb alter table truncate partition", sql::Dialect::TiDB, sql::SqlExtension::None,
              "ALTER TABLE t1 TRUNCATE PARTITION p0, p1;");
  checkSyntax("tidb create table split primary key", sql::Dialect::TiDB, sql::SqlExtension::None,
              "CREATE TABLE t (id BIGINT PRIMARY KEY, user_id BIGINT, INDEX idx_user_id (user_id)) "
              "SPLIT PRIMARY KEY BETWEEN (0) AND (1000000) REGIONS 4 "
              "SPLIT INDEX idx_user_id BETWEEN (1000) AND (100000) REGIONS 3;");
  checkSyntax("tidb create table partition range interval", sql::Dialect::TiDB, sql::SqlExtension::None,
              "CREATE TABLE t (c1 INT, c2 DATE) PARTITION BY RANGE (c2) INTERVAL (1 MONTH);");
  checkSyntax("tidb create table partition default", sql::Dialect::TiDB, sql::SqlExtension::None,
              "CREATE TABLE t1 (a INT) PARTITION BY LIST (a) (PARTITION x DEFAULT);");
  checkSyntax("tidb create set drop role", sql::Dialect::TiDB, sql::SqlExtension::None,
              "CREATE ROLE r1; SET ROLE r1; DROP ROLE r1;");
  checkSyntax("tidb compat table options", sql::Dialect::TiDB, sql::SqlExtension::None,
              "CREATE TABLE t (id INT PRIMARY KEY) SEQUENCE=1 IETF_QUOTES=YES TRANSACTIONAL=0 "
              "PAGE_COMPRESSION_LEVEL=1 PAGE_COMPRESSED=1 PAGE_CHECKSUM=1;");
  checkSyntax("tidb select into outfile", sql::Dialect::TiDB, sql::SqlExtension::None,
              "SELECT * FROM demo TABLESAMPLE BERNOULLI(50) ORDER BY a, b INTO OUTFILE '/tmp/sample.csv';");
  checkSyntax("tidb start transaction causal consistency", sql::Dialect::TiDB, sql::SqlExtension::None,
              "START TRANSACTION WITH CAUSAL CONSISTENCY ONLY;");
  checkSyntax("tidb tablesample repeatable", sql::Dialect::TiDB, sql::SqlExtension::None,
              "SELECT * FROM tbl TABLESAMPLE (50) REPEATABLE (123456789);");
  checkRejected("oracle optimizer hint stays rejected", sql::Dialect::Oracle, sql::SqlExtension::None,
                "SELECT /*+ INDEX(t) */ 1 FROM t;");
  checkRejected("tidb explain format invalid stays rejected", sql::Dialect::TiDB, sql::SqlExtension::None,
                "EXPLAIN FORMAT = 'vars' SELECT 1;");

  // 2. SQLite native syntax (Wave 56)
  checkSyntax("sqlite generated column shorthand", sql::Dialect::SQLite, sql::SqlExtension::None,
              "CREATE TABLE t (a INTEGER, b AS (a * 2) STORED NOT NULL);");
  checkSyntax("sqlite generated column virtual shorthand", sql::Dialect::SQLite, sql::SqlExtension::None,
              "CREATE TABLE t (a INTEGER, b INTEGER AS (a * 2));");
  checkSyntax("sqlite group_concat order by", sql::Dialect::SQLite, sql::SqlExtension::None,
              "SELECT GROUP_CONCAT(x, ',' ORDER BY y DESC NULLS LAST) FROM t;");
  checkSyntax("sqlite alter table rename without column keyword", sql::Dialect::SQLite, sql::SqlExtension::None,
              "ALTER TABLE t RENAME a TO b;");
  checkSyntax("sqlite bitwise shift and mask", sql::Dialect::SQLite, sql::SqlExtension::None,
              "SELECT (a << 2) | (b >> 1), a & 255 FROM t;");
  checkSyntax("sqlite match and not glob/match", sql::Dialect::SQLite, sql::SqlExtension::None,
              "SELECT rowid FROM t1 WHERE t1 MATCH 'lorem' AND a NOT GLOB 'x*' AND b NOT MATCH 'y';");
  checkRejected("sqlite pragma parameter rejected", sql::Dialect::SQLite, sql::SqlExtension::None,
                "PRAGMA table_info = ?;");
  checkSyntax("sqlite share contextual identifier", sql::Dialect::SQLite, sql::SqlExtension::None,
              "SELECT MAX(share), MIN(share) FROM performance;");

  // 3. openGauss native syntax (Wave 56)
  checkSyntax("opengauss qualified update assignment", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
              "UPDATE t UP SET UP.a = UP.a * 10 FROM s WHERE s.a = UP.a;");
  checkSyntax("opengauss integer with precision", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
              "CREATE TABLE t (c_integer_p INTEGER(5, 3) DEFAULT 2.22);");
  checkSyntax("opengauss partial cluster key", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
              "CREATE TABLE ctltcol (id1 INTEGER, id2 INTEGER, PARTIAL CLUSTER KEY (id1, id2)) "
              "WITH (orientation = column);");
  checkSyntax("opengauss geometric operators", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
              "SELECT * FROM circle_tbl WHERE f1 && circle(point(1, -2), 1) OR home_base @ '(1,1),(2,2)'::box;");
  checkSyntax("opengauss alter schema rename", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
              "ALTER SCHEMA testschema RENAME TO testtable_bak;");
  checkSyntax("opengauss create schema authorization", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
              "CREATE SCHEMA IF NOT EXISTS test_mul_schema AUTHORIZATION test_mul_role;");
  checkSyntax("opengauss create or replace temp view", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
              "CREATE OR REPLACE TEMP VIEW v_tmp AS SELECT * FROM t;");
  checkSyntax("opengauss distinct on", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
              "UPDATE t1 SET d = d * 10 WHERE a IN (SELECT DISTINCT ON (b) b FROM t2);");

  // 4. CockroachDB native syntax (Wave 56)
  checkSyntax("cockroach qualified whole-row wildcard arg", sql::Dialect::PostgreSQL, sql::SqlExtension::CockroachDb,
              "SELECT ST_AsMVT(mvt_test.*, 'test_layer', 2048) IS NOT NULL FROM mvt_test;");
  checkSyntax("cockroach with export into row source", sql::Dialect::PostgreSQL, sql::SqlExtension::CockroachDb,
              "WITH cte AS (EXPORT INTO PARQUET 'nodelocal://1/export1/' FROM SELECT * FROM t) "
              "SELECT filename FROM cte;");
  checkSyntax("cockroach with export into named columns", sql::Dialect::PostgreSQL, sql::SqlExtension::CockroachDb,
              "WITH cte(filename, rows, bytes) AS (EXPORT INTO CSV 'nodelocal://1/export1/' FROM SELECT * FROM t) "
              "INSERT INTO records (format, filename, rows, bytes) SELECT 'CSV', * FROM cte;");
  checkSyntax("cockroach create table with schema_locked", sql::Dialect::PostgreSQL, sql::SqlExtension::CockroachDb,
              "CREATE TABLE bf (a INT) WITH (schema_locked = false);");
  checkSyntax("cockroach create table like including all", sql::Dialect::PostgreSQL, sql::SqlExtension::CockroachDb,
              "CREATE TABLE copy_all (LIKE src INCLUDING ALL);");
  checkSyntax("cockroach unique expression index", sql::Dialect::PostgreSQL, sql::SqlExtension::CockroachDb,
              "CREATE TABLE err (a INT, UNIQUE ((a + 10)));");
  checkSyntax("cockroach alter table add constraint unique expression", sql::Dialect::PostgreSQL, sql::SqlExtension::CockroachDb,
              "ALTER TABLE t ADD CONSTRAINT err UNIQUE ((a + 10));");
  checkSyntax("cockroach floor division", sql::Dialect::PostgreSQL, sql::SqlExtension::CockroachDb,
              "SELECT ((col2::FLOAT8 // 1.0::FLOAT8)::FLOAT8) FROM t;");
  checkSyntax("cockroach inner lookup join", sql::Dialect::PostgreSQL, sql::SqlExtension::CockroachDb,
              "SELECT xyz.z FROM y INNER LOOKUP JOIN xyz ON y.y = xyz.y;");
  checkRejected("bare wildcard multi-arg stays rejected", sql::Dialect::PostgreSQL, sql::SqlExtension::CockroachDb,
                "SELECT f(*, 1) FROM t;");

  // 5. IBM Db2 native syntax (Wave 56)
  checkSyntax("db2 identity comma separated", sql::Dialect::Db2, sql::SqlExtension::None,
              "CREATE TABLE act_evt_log (log_nr_ BIGINT NOT NULL GENERATED ALWAYS AS IDENTITY "
              "(START WITH 1, INCREMENT BY 1), type_ VARCHAR(64));");
  checkSyntax("db2 alter table drop constraints", sql::Dialect::Db2, sql::SqlExtension::None,
              "ALTER TABLE t DROP CHECK ck; ALTER TABLE t DROP UNIQUE uq; "
              "ALTER TABLE t DROP FOREIGN KEY fk; ALTER TABLE t DROP MATERIALIZED QUERY; "
              "ALTER TABLE t DROP SECURITY POLICY; ALTER TABLE t DROP PERIOD BUSINESS_TIME;");
  checkSyntax("db2 alter table add clauses and pctfree", sql::Dialect::Db2, sql::SqlExtension::None,
              "ALTER TABLE t ADD RESTRICT ON DROP; ALTER TABLE t ADD DISTRIBUTE BY HASH (a); "
              "ALTER TABLE t ADD SECURITY POLICY p; ALTER TABLE t ADD VERSIONING USE HISTORY TABLE t_hist; "
              "ALTER TABLE t PCTFREE 10;");
  checkSyntax("db2 alter table chained add column", sql::Dialect::Db2, sql::SqlExtension::None,
              "ALTER TABLE t ADD COLUMN c INT ADD COLUMN d INT;");
  checkSyntax("db2 create index extend and specification", sql::Dialect::Db2, sql::SqlExtension::None,
              "CREATE INDEX spatial_idx ON customer (location) EXTEND USING (grid_extension (x'0001')); "
              "CREATE UNIQUE INDEX job_by_dept ON employee (workdept, job) SPECIFICATION ONLY;");

  if (gFailures == 0) {
    std::cout << "All Wave 56 SQL Lab grammar checks passed!\n";
    return 0;
  }
  std::cerr << gFailures << " Wave 56 check(s) failed.\n";
  return 1;
}
