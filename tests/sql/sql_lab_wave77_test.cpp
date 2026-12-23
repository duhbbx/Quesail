// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/compiler/compiler.hpp"
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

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

void expectValid(std::string_view name,
                 sql::Dialect dialect,
                 sql::SqlExtension ext,
                 std::string_view text) {
  sql::LanguageOptions opts;
  opts.extension = ext;
  const auto res = sql::compile(dialect, std::string(text), opts);
  if (!res->diagnostics.empty()) {
    fail(name, "expected valid SQL, got" + formatDiags(res->diagnostics));
  }
}

} // namespace

int main() {
  using D = sql::Dialect;
  using E = sql::SqlExtension;

  // 1. Cloudberry & Greenplum
  expectValid("cb-drop-storage-server", D::PostgreSQL, E::Cloudberry,
              "DROP STORAGE SERVER IF EXISTS oss_server9");
  expectValid("cb-drop-storage-user-map", D::PostgreSQL, E::Cloudberry,
              "DROP STORAGE USER MAPPING IF EXISTS FOR test_u STORAGE SERVER oss_server1");
  expectValid("cb-partition-declarative", D::PostgreSQL, E::Cloudberry,
              "CREATE TABLE pt (dist int, ptid int) DISTRIBUTED BY (dist) PARTITION BY RANGE (ptid)");
  expectValid("cb-alter-compression", D::PostgreSQL, E::Cloudberry,
              "ALTER TABLE cmdata2 ALTER COLUMN f1 SET COMPRESSION default");

  // 2. DuckDB
  expectValid("duck-factorial-ne", D::PostgreSQL, E::DuckDb, "SELECT 1 WHERE 5! != 119");
  expectValid("duck-factorial-eq", D::PostgreSQL, E::DuckDb, "SELECT 1 WHERE 5! = 120");
  expectValid("duck-limit-paren-pct", D::PostgreSQL, E::DuckDb,
              "SELECT * FROM addresses LIMIT (25)%");
  expectValid("duck-in-trailing-comma", D::PostgreSQL, E::DuckDb,
              "SELECT 17 IN (x, y, z,) FROM t");
  expectValid("duck-pk-deferred", D::PostgreSQL, E::DuckDb,
              "CREATE TEMPORARY TABLE temp_t (i INTEGER PRIMARY KEY DEFERRED)");
  expectValid("duck-unique-immediate", D::PostgreSQL, E::DuckDb,
              "CREATE TABLE p (a INTEGER PRIMARY KEY, b INTEGER UNIQUE IMMEDIATE)");
  expectValid("duck-temp-macro-returns", D::PostgreSQL, E::DuckDb,
              "CREATE TEMP MACRO gated_temp() RETURNS INTEGER AS 1");

  // 3. TimescaleDB
  expectValid("ts-alter-unlogged", D::PostgreSQL, E::TimescaleDb,
              "ALTER TABLE \"Hypertable_1\" SET UNLOGGED");
  expectValid("ts-alter-inherit", D::PostgreSQL, E::TimescaleDb,
              "ALTER TABLE PUBLIC.\"Inherit_Child\" INHERIT \"Hypertable_1\"");
  expectValid("ts-alter-cluster-off", D::PostgreSQL, E::TimescaleDb,
              "ALTER TABLE cluster_test SET WITHOUT CLUSTER");
  expectValid("ts-alter-validate", D::PostgreSQL, E::TimescaleDb,
              "ALTER TABLE test_validate VALIDATE CONSTRAINT c_not_null");
  expectValid("ts-create-of-type", D::PostgreSQL, E::TimescaleDb,
              "CREATE TABLE typed_ht OF typed_ht_type (time NOT NULL)");

  // 4. RisingWave
  expectValid("rw-show-app", D::PostgreSQL, E::RisingWave, "SHOW application_name");
  expectValid("rw-drop-user", D::PostgreSQL, E::RisingWave, "DROP USER setsuna");
  expectValid("rw-create-fn", D::PostgreSQL, E::RisingWave,
              "CREATE FUNCTION f(x INT) RETURNS INT LANGUAGE SQL AS $1a$SELECT x + 1$1a$");
  expectValid("rw-mv-distinct-on", D::PostgreSQL, E::RisingWave,
              "CREATE MATERIALIZED VIEW mv1 AS SELECT DISTINCT ON (k) k + v AS sum FROM t1 ORDER BY k, v");

  // 5. ClickHouse
  expectValid("ch-optimize", D::MySQL, E::ClickHouse,
              "OPTIMIZE TABLE summing_composite_key PARTITION 200001 FINAL");
  expectValid("ch-desc-table", D::MySQL, E::ClickHouse, "DESC TABLE enums");
  expectValid("ch-replace-temp-table", D::MySQL, E::ClickHouse,
              "REPLACE TEMPORARY TABLE t1 AS SELECT * FROM t1 WHERE n < 12345");
  expectValid("ch-tuple-global-in", D::MySQL, E::ClickHouse,
              "SELECT * FROM t WHERE tuple(a, b) GLOBAL IN (SELECT a, b FROM t2)");

  // 6. Exasol
  expectValid("exa-exec-script", D::Exasol, E::None,
              "EXECUTE SCRIPT script_2 (1, 3, 'ABC') WITH OUTPUT");
  expectValid("exa-alter-schema", D::Exasol, E::None,
              "ALTER SCHEMA s1 CHANGE OWNER \"role1\"");
  expectValid("exa-alter-distribute", D::Exasol, E::None,
              "ALTER TABLE my_table DISTRIBUTE BY shop_id, branch_no");
  expectValid("exa-alter-modify-const", D::Exasol, E::None,
              "ALTER TABLE t2 MODIFY CONSTRAINT my_foreign_key DISABLE");
  expectValid("exa-view-comment", D::Exasol, E::None,
              "CREATE VIEW T AS SELECT * FROM A COMMENT IS 'BLABLA'");
  expectValid("exa-clob-type", D::Exasol, E::None,
              "CREATE TABLE t (c1 CHARACTER LARGE OBJECT(1000))");
  expectValid("exa-long-varchar", D::Exasol, E::None,
              "CREATE TABLE t (c1 LONG VARCHAR)");
  expectValid("exa-invalid-unique", D::Exasol, E::None,
              "SELECT x WITH INVALID UNIQUE(myid) FROM t");

  // 7. Impala
  expectValid("impala-use", D::Impala, E::None, "USE my_db");
  expectValid("impala-alter-serde", D::Impala, E::None,
              "ALTER TABLE my_table SET SERDEPROPERTIES ('field.delim' = '|')");
  expectValid("impala-alter-rename-qual", D::Impala, E::None,
              "ALTER TABLE d2.mobile RENAME TO d3.mobile");
  expectValid("impala-is-true", D::Impala, E::None,
              "SELECT b IS TRUE, b IS FALSE, b IS UNKNOWN FROM boolean_test");
  expectValid("impala-union-values", D::Impala, E::None,
              "SELECT name, age FROM people UNION VALUES ('John', 31)");
  expectValid("impala-tablesample-sys", D::Impala, E::None,
              "SELECT COUNT(*) FROM sample_demo TABLESAMPLE SYSTEM(50)");

  // 8. Hive & SparkSQL
  expectValid("hive-rlike-op", D::SparkSql, E::Hive,
              "SELECT * FROM example WHERE url RLIKE '(/click)'");
  expectValid("hive-regexp-op", D::SparkSql, E::Hive,
              "SELECT * FROM example WHERE url REGEXP '(/click)'");
  expectValid("hive-bit-ops", D::SparkSql, E::Hive,
              "SELECT 'x' || (c & 3), ~order_id FROM ct_v1");
  expectValid("spark-view-as-values", D::SparkSql, E::None,
              "CREATE OR REPLACE TEMPORARY VIEW p3 AS VALUES 1 T(col)");
  expectValid("spark-unpivot-include", D::SparkSql, E::None,
              "SELECT * FROM t UNPIVOT INCLUDE NULLS (v FOR k IN (a, b))");
  expectValid("spark-values-alias", D::SparkSql, E::None,
              "SELECT 1 AS a UNION ALL (VALUES (2), (3) AS v(a) ORDER BY 1 DESC LIMIT 1)");

  // 9. Teradata
  expectValid("td-rename-table", D::Teradata, E::None, "RENAME TABLE emp TO employee");
  expectValid("td-eq-minus", D::Teradata, E::None,
              "SELECT col1 FROM dbc.t1 WHERE col1 EQ 'v1' MINUS SELECT col1 FROM dbc.t2");
  expectValid("td-mod-pow", D::Teradata, E::None, "SELECT 2 ** MOD(8, 5)");
  expectValid("td-compress-col", D::Teradata, E::None,
              "CREATE TABLE db.foo (id INT NOT NULL, m INT COMPRESS (1, 2, 3))");

  if (gFailures > 0) {
    std::cerr << "sql_lab_wave77_test: " << gFailures << " failure(s)\n";
    return 1;
  }
  std::cout << "sql_lab_wave77_test: all checks passed\n";
  return 0;
}
