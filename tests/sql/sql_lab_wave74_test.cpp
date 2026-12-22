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

void expectSyntaxValid(std::string_view name,
                       sql::Dialect dialect,
                       sql::SqlExtension ext,
                       std::string_view text) {
  sql::LanguageOptions opts;
  opts.extension = ext;
  const auto res = sql::compile(dialect, std::string(text), opts);
  if (!res->syntaxValid) {
    fail(name, "expected syntax valid SQL, got" + formatDiags(res->diagnostics));
  }
}

} // namespace

int main() {
  using D = sql::Dialect;
  using E = sql::SqlExtension;

  // 1. Snowflake
  expectValid("sf-using-col", D::Snowflake, E::None, "CREATE TABLE t (using INT)");
  expectValid("sf-using-alias", D::Snowflake, E::None, "SELECT 1 AS using");
  expectValid("sf-using-select", D::Snowflake, E::None, "SELECT using FROM t");
  expectValid("sf-stage-expr", D::Snowflake, E::None, "SELECT BUILD_SCOPED_FILE_URL(@s, 'x')");
  expectValid("sf-dt-swap", D::Snowflake, E::None, "ALTER DYNAMIC TABLE dt1 SWAP WITH dt2");
  expectValid("sf-dt-unset", D::Snowflake, E::None,
              "ALTER DYNAMIC TABLE dt1 UNSET DATA_RETENTION_TIME_IN_DAYS, COMMENT");
  expectValid("sf-ct-post-ine", D::Snowflake, E::None,
              "CREATE TABLE t1 IF NOT EXISTS (v VARCHAR(100))");
  expectValid("sf-deferrable", D::Snowflake, E::None,
              "CREATE OR REPLACE TABLE t1 (c1 STRING UNIQUE INITIALLY IMMEDIATE NOT DEFERRABLE)");
  expectValid("sf-dup-null", D::Snowflake, E::None,
              "CREATE TABLE t2 (c_null INT NULL NOT NULL)");
  expectValid("sf-update-from", D::Snowflake, E::None,
              "UPDATE u FROM (SELECT 1 AS c) b SET x = b.c");
  expectValid("sf-bare-limit", D::Snowflake, E::None, "SELECT * FROM tbl LIMIT");
  expectValid("sf-filter-lambda", D::Snowflake, E::None, "SELECT FILTER([1, 2, 3], x -> x = 1)");
  expectValid("sf-func-subquery", D::Snowflake, E::None, "SELECT func(SELECT 1)");
  expectValid("sf-double-dot", D::Snowflake, E::None, "SELECT * FROM db_name..table_name");
  expectValid("sf-cluster-by", D::Snowflake, E::None, "CREATE TABLE t (a INT) CLUSTER BY (a)");
  expectValid("sf-create-or-alter", D::Snowflake, E::None, "CREATE OR ALTER TABLE t (c1 INT)");
  expectValid("sf-using-alias", D::Snowflake, E::None, "SELECT 1 using");

  // 2. SparkSQL & Hive
  expectValid("spark-try-cast", D::SparkSql, E::None, "SELECT TRY_CAST('a' AS INT)");
  expectValid("spark-ts-ntz", D::SparkSql, E::None,
              "SELECT TIMESTAMP_NTZ '2022-01-01 00:00:00' < TIMESTAMP_LTZ '2022-01-02 00:00:00'");
  expectValid("spark-transform-rowfmt", D::SparkSql, E::None,
              "SELECT TRANSFORM(name, age) ROW FORMAT DELIMITED FIELDS TERMINATED BY ',' "
              "USING 'cat' AS (a STRING, b STRING)");
  expectValid("spark-insert-ident", D::SparkSql, E::None,
              "SELECT 5 AS insert, 6 AS values");
  expectValid("spark-left-right", D::SparkSql, E::None,
              "SELECT LEFT(x, 2), RIGHT(x, 2) FROM t");
  expectValid("hive-stack-alias", D::SparkSql, E::Hive,
              "SELECT stack(2, 'A', 10, 'B', 20) AS (col0, col1)");
  expectValid("hive-like-file", D::SparkSql, E::Hive,
              "CREATE TABLE t LIKE FILE PARQUET '/tmp/data.parquet'");
  expectValid("hive-enforced", D::SparkSql, E::Hive,
              "CREATE TABLE t (a STRING NOT NULL ENFORCED)");

  // 3. Impala
  expectValid("impala-show-funcs", D::Impala, E::None,
              "SHOW FUNCTIONS IN _impala_builtins LIKE '*week*'");
  expectValid("impala-grant", D::Impala, E::None,
              "GRANT SELECT(col1) ON TABLE my_table TO ROLE foo_role");
  expectValid("impala-revoke", D::Impala, E::None,
              "REVOKE ALL ON SERVER FROM ROLE foo_role");
  expectValid("impala-drop-stats", D::Impala, E::None, "DROP STATS item_partitioned");
  expectValid("impala-alter-part", D::Impala, E::None,
              "ALTER TABLE p1 PARTITION (month=2) SET FILEFORMAT PARQUET");
  expectValid("impala-alter-view", D::Impala, E::None,
              "ALTER VIEW v1 SET TBLPROPERTIES ('k' = 'v')");
  expectValid("impala-insert-part", D::Impala, E::None,
              "INSERT INTO TABLE db.foo PARTITION (col1=1) SELECT col3 FROM db.foo2");

  // 4. DuckDB
  expectValid("duck-exclude-trail", D::PostgreSQL, E::DuckDb,
              "SELECT * EXCLUDE (a, b,) FROM tbl");
  expectValid("duck-rename-trail", D::PostgreSQL, E::DuckDb,
              "SELECT * RENAME (a AS apple, b AS berry,) FROM tbl");
  expectSyntaxValid("duck-deep-path", D::PostgreSQL, E::DuckDb,
                    "SELECT memory.s1.s2.tbl.s.a FROM s1.s2.tbl");
  expectValid("duck-show-tables", D::PostgreSQL, E::DuckDb, "SHOW TABLES FROM memory.main");
  expectValid("duck-secure-view", D::PostgreSQL, E::DuckDb,
              "CREATE SECURE VIEW sv AS SELECT 1");
  expectValid("duck-drop-macro", D::PostgreSQL, E::DuckDb, "DROP MACRO u.f(DATE)");
  expectValid("duck-hash-col", D::PostgreSQL, E::DuckDb, "SELECT #1, #3 FROM tbl");
  expectValid("duck-using-key", D::PostgreSQL, E::DuckDb,
              "WITH RECURSIVE tbl(a, b) USING KEY (a) AS (SELECT 1, 2) SELECT * FROM tbl");

  // 5. ClickHouse
  expectValid("ch-map-lit", D::MySQL, E::ClickHouse,
              "INSERT INTO tab VALUES ({'key1': 1, 'key2': 10})");
  expectValid("ch-empty-brace", D::MySQL, E::ClickHouse,
              "SELECT * FROM hits WHERE id = {}");
  expectValid("ch-position-3", D::MySQL, E::ClickHouse,
              "SELECT position('abab', 'b', 2)");
  expectValid("ch-floor-2", D::MySQL, E::ClickHouse, "SELECT floor(123.45, 1)");
  expectValid("ch-array-alias", D::MySQL, E::ClickHouse,
              "SELECT [0, 1, 2, 3 AS x]");
  expectValid("ch-explain-estimate", D::MySQL, E::ClickHouse,
              "EXPLAIN ESTIMATE SELECT count() FROM t");
  expectValid("ch-agg-fn", D::MySQL, E::ClickHouse,
              "CREATE TABLE t (a AggregateFunction(any, String)) ENGINE = MergeTree ORDER BY tuple()");

  // 6. Cloudberry & Greenplum
  expectValid("cb-ext-table", D::PostgreSQL, E::Cloudberry,
              "CREATE EXTERNAL TABLE ext_t (a int, b int) LOCATION ('file:///tmp/t.txt') FORMAT 'text'");
  expectValid("cb-explain-locus", D::PostgreSQL, E::Cloudberry,
              "EXPLAIN (costs off, locus) SELECT * FROM t1");
  expectValid("cb-default-encoding", D::PostgreSQL, E::Cloudberry,
              "CREATE TABLE co (a int, DEFAULT COLUMN ENCODING (compresstype=RLE_TYPE)) DISTRIBUTED BY (a)");
  expectValid("cb-col-compression", D::PostgreSQL, E::Cloudberry,
              "CREATE TABLE cmdata (f1 TEXT COMPRESSION lz4)");
  expectValid("cb-analyze", D::PostgreSQL, E::Cloudberry, "ANALYZE jpat");
  expectValid("gp-drop-ext", D::PostgreSQL, E::Greenplum,
              "DROP EXTERNAL TABLE IF EXISTS ext_expenses RESTRICT");
  expectValid("gp-copy-file", D::PostgreSQL, E::Greenplum,
              "COPY t FROM '/path/to/file.csv' DELIMITER ',' CSV HEADER");
  expectValid("gp-subpart", D::PostgreSQL, E::Greenplum,
              "CREATE TABLE sales (id int, yr int) DISTRIBUTED BY (id) PARTITION BY RANGE (yr) (START (2020) END (2022))");

  // 7. TimescaleDB
  expectValid("ts-create-c-fn", D::PostgreSQL, E::TimescaleDb,
              "CREATE OR REPLACE FUNCTION test.f() RETURNS VOID AS :MODULE_PATHNAME, 'f' LANGUAGE C");
  expectValid("ts-access-method", D::PostgreSQL, E::TimescaleDb,
              "ALTER TABLE test_table SET ACCESS METHOD DEFAULT");
  expectValid("ts-analyze", D::PostgreSQL, E::TimescaleDb, "ANALYZE metrics");

  // 8. RisingWave
  expectValid("rw-set", D::PostgreSQL, E::RisingWave, "SET rw_batch_enable_lookup_join = true");
  expectValid("rw-sink", D::PostgreSQL, E::RisingWave,
              "CREATE SINK my_sink AS SELECT * FROM a WITH (connector='kafka', topic='t')");
  expectValid("rw-match-rec", D::PostgreSQL, E::RisingWave,
              "CREATE MATERIALIZED VIEW mv AS SELECT * FROM t MATCH_RECOGNIZE (ORDER BY ts PATTERN (A) DEFINE A AS true)");
  expectValid("rw-changelog", D::PostgreSQL, E::RisingWave,
              "CREATE MATERIALIZED VIEW mv AS WITH c AS CHANGELOG FROM t SELECT * FROM c");

  // 9. Exasol
  expectValid("exa-drop-script", D::Exasol, E::None, "DROP ADAPTER SCRIPT IF EXISTS s.my_script");
  expectValid("exa-grant", D::Exasol, E::None,
              "GRANT ACCESS ON CONNECTION c1 FOR SCRIPT s1 TO u1");
  expectValid("exa-group-all", D::Exasol, E::None, "SELECT city, COUNT(*) FROM dealer GROUP BY ALL");
  expectValid("exa-values-from", D::Exasol, E::None,
              "SELECT * FROM (VALUES (1, 2), (3, 4)) AS t(c1, c2)");

  // 10. Teradata
  expectValid("td-named-fmt", D::Teradata, E::None,
              "SELECT x (FORMAT '999') (NAMED result) (TITLE 'Heading') AS a FROM t");
  expectValid("td-volatile-bare", D::Teradata, E::None, "CREATE VOLATILE TABLE a");
  expectValid("td-set-query-band", D::Teradata, E::None,
              "SET QUERY_BAND = '' FOR SESSION");
  expectValid("td-exec-macro", D::Teradata, E::None, "EXECUTE example_statement USING value_a");
  expectValid("td-xcv", D::Teradata, E::None, "SELECT '7B31327D'XCV AS s");
  expectValid("td-interval", D::Teradata, E::None, "SELECT INTERVAL '5' DAY");
  expectValid("td-insert-nointo", D::Teradata, E::None, "INSERT db.t (2, NULL, 'null')");

  if (gFailures > 0) {
    std::cerr << "sql_lab_wave74_test: " << gFailures << " failure(s)\n";
    return 1;
  }
  std::cout << "sql_lab_wave74_test: all checks passed\n";
  return 0;
}
