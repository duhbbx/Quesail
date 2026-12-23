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

  // 1. Cloudberry & Greenplum
  expectValid("gp-copy-program", D::PostgreSQL, E::Greenplum,
              "COPY table_name FROM PROGRAM 'cat /path/to/file.csv' DELIMITER ',' CSV HEADER");
  expectValid("cb-directory-table", D::PostgreSQL, E::Cloudberry,
              "CREATE DIRECTORY TABLE dir_table6 TABLESPACE pg_default");
  expectValid("cb-create-fn", D::PostgreSQL, E::Cloudberry,
              "CREATE OR REPLACE FUNCTION visible_to_segments(tbl oid) RETURNS SETOF boolean LANGUAGE plpgsql AS $$ BEGIN RETURN; END; $$");
  expectValid("cb-table-like", D::PostgreSQL, E::Cloudberry,
              "CREATE TEMPORARY TABLE t_comments_b (LIKE t_comments_a INCLUDING COMMENTS)");
  expectValid("cb-table-inherits", D::PostgreSQL, E::Cloudberry,
              "CREATE TABLE test_inherits4 (b text) INHERITS (dir_table1, dir_table2)");
  expectValid("cb-table-partition-only", D::PostgreSQL, E::Cloudberry,
              "CREATE TABLE pat (a int, b date) PARTITION BY RANGE (b) (START ('2010-01-01') END ('2010-01-05') EVERY (1))");
  expectValid("cb-case-when-is", D::PostgreSQL, E::Cloudberry,
              "SELECT CASE t.field1 WHEN IS NOT DISTINCT FROM ''::text THEN 'Undefined' ELSE t.field1 END FROM t");
  expectValid("cb-geom-ops", D::PostgreSQL, E::Cloudberry,
              "SELECT * FROM point_tblv WHERE f1 <@ '(-10,-10),(10,10)'::box ORDER BY f1 <-> '0,1'");

  // 2. DuckDB
  expectValid("duck-desc-string", D::PostgreSQL, E::DuckDb, "DESCRIBE TABLE 'data.csv'");
  expectValid("duck-temp-view", D::PostgreSQL, E::DuckDb, "CREATE TEMPORARY VIEW v1 AS SELECT 42");
  expectValid("duck-alter-type-using", D::PostgreSQL, E::DuckDb,
              "ALTER TABLE t ALTER z TYPE INT USING x.y");
  expectValid("duck-alter-deferred", D::PostgreSQL, E::DuckDb,
              "ALTER TABLE q ADD UNIQUE(j) DEFERRED");
  expectValid("duck-from-summarize", D::PostgreSQL, E::DuckDb,
              "SELECT column_name FROM (SUMMARIZE SELECT * FROM tbl) AS s");
  expectValid("duck-in-map-lit", D::PostgreSQL, E::DuckDb,
              "SELECT 'key1' IN MAP {'key1': 50, 'key2': 75}");
  expectValid("duck-limit-pct", D::PostgreSQL, E::DuckDb,
              "SELECT * FROM addresses LIMIT 2 * 5%");
  expectValid("duck-using-key-agg", D::PostgreSQL, E::DuckDb,
              "WITH RECURSIVE tbl(a, b) USING KEY (a, max(b)) AS (SELECT 1, 5) SELECT * FROM tbl");

  // 3. TimescaleDB
  expectValid("ts-copy-delimiter", D::PostgreSQL, E::TimescaleDb,
              "COPY copy_test FROM STDIN DELIMITER ','");
  expectValid("ts-alter-owner", D::PostgreSQL, E::TimescaleDb,
              "ALTER TABLE source OWNER TO priv_user");
  expectValid("ts-alter-compression", D::PostgreSQL, E::TimescaleDb,
              "ALTER TABLE conditions ALTER COLUMN location SET COMPRESSION default");
  expectValid("ts-create-collation", D::PostgreSQL, E::TimescaleDb,
              "CREATE COLLATION nocase (provider = icu, locale = 'und-u-ks-level2', deterministic = false)");
  expectValid("ts-create-inherits", D::PostgreSQL, E::TimescaleDb,
              "CREATE TABLE approx_count_c (id4 int) INHERITS (approx_count_b)");

  // 4. RisingWave
  expectValid("rw-create-struct", D::PostgreSQL, E::RisingWave,
              "CREATE TABLE t (id int primary key, s struct<v variant>)");
  expectValid("rw-alter-mv", D::PostgreSQL, E::RisingWave,
              "ALTER MATERIALIZED VIEW joined SET PARALLELISM = 2");
  expectValid("rw-asof-join", D::PostgreSQL, E::RisingWave,
              "SELECT t1.v1 FROM t1 ASOF LEFT JOIN t2 ON t1.v1 = t2.v1 AND t1.v2 > t2.v2");

  // 5. ClickHouse
  expectValid("ch-ignore-alias", D::MySQL, E::ClickHouse,
              "SELECT ignore(rand() AS k) FROM numbers_10k_log GROUP BY k LIMIT 1");
  expectValid("ch-inf-literal", D::MySQL, E::ClickHouse, "SELECT log1p(-1) = -inf");
  expectValid("ch-insert-table-name", D::MySQL, E::ClickHouse, "DROP TABLE insert");
  expectValid("ch-set-table-name", D::MySQL, E::ClickHouse, "DROP TABLE set");
  expectValid("ch-alter-dotted-col", D::MySQL, E::ClickHouse,
              "ALTER TABLE aliases_test MODIFY COLUMN struct.value ALIAS array");

  // 6. Impala
  expectValid("impala-load-data", D::Impala, E::None,
              "LOAD DATA INPATH '/tmp/data' OVERWRITE INTO TABLE my_table PARTITION (country = 'USA')");
  expectValid("impala-insert-overwrite", D::Impala, E::None,
              "INSERT OVERWRITE TABLE db.foo SELECT col1, col2 FROM db.foo2");
  expectValid("impala-delete-alias", D::Impala, E::None,
              "DELETE t2 FROM t1 JOIN t2 ON t1.x = t2.x");
  expectSyntaxValid("impala-update-from", D::Impala, E::None,
                    "UPDATE t1 SET c3 = upper(c3) FROM kudu_table t1 JOIN non_kudu_table t2 ON t1.id = t2.id");
  expectValid("impala-create-schema-comment", D::Impala, E::None,
              "CREATE SCHEMA IF NOT EXISTS my_schema COMMENT 'my first schema' LOCATION '/path'");
  expectValid("impala-create-view-comment", D::Impala, E::None,
              "CREATE VIEW v7 (c1 COMMENT 'c1', c2) COMMENT 'v7' AS SELECT c1, c2 FROM t1");
  expectValid("impala-alter-recover", D::Impala, E::None,
              "ALTER TABLE t1 RECOVER PARTITIONS");
  expectValid("impala-alter-uncached", D::Impala, E::None,
              "ALTER TABLE my_table SET UNCACHED");
  expectValid("impala-alter-add-columns", D::Impala, E::None,
              "ALTER TABLE t1 ADD COLUMNS (a STRING NOT NULL DEFAULT '')");

  // 7. SparkSQL & Hive
  expectValid("spark-values-unparen", D::SparkSql, E::None,
              "WITH a AS (VALUES ARRAY(1)) SELECT * FROM a");
  expectValid("spark-minus", D::SparkSql, E::None,
              "SELECT * FROM db.table1 MINUS SELECT * FROM db.table2");
  expectValid("spark-like-fn", D::SparkSql, E::None,
              "SELECT LIKE('1', '1') = TRUE");
  expectValid("spark-outer-alias", D::SparkSql, E::None,
              "SELECT 3 AS outer");
  expectValid("spark-transform-dual-rowfmt", D::SparkSql, E::None,
              "SELECT TRANSFORM(name, age) ROW FORMAT DELIMITED FIELDS TERMINATED BY ',' USING 'cat' AS (a STRING) ROW FORMAT DELIMITED FIELDS TERMINATED BY ','");
  expectValid("spark-view-schema-comp", D::SparkSql, E::None,
              "CREATE VIEW emp_v WITH SCHEMA COMPENSATION AS SELECT * FROM emp");
  expectValid("hive-default-db", D::SparkSql, E::Hive,
              "SELECT key FROM default.`src` ORDER BY key LIMIT 1");
  expectValid("hive-cast-row-type", D::SparkSql, E::Hive,
              "SELECT CAST(ROW(col1, col2) AS ROW(a BIGINT, b DECIMAL(23, 2))) FROM sch.tbl");
  expectValid("hive-array-bracket", D::SparkSql, E::Hive,
              "SELECT ARRAY['a', 'b', 'c'] AS arr FROM sch.tbl");
  expectValid("hive-tz-modifier", D::SparkSql, E::Hive,
              "CREATE TABLE t_tz (tz TIMESTAMP WITH LOCAL TIME ZONE)");

  // 8. Exasol
  expectValid("exa-kill-stmt", D::Exasol, E::None,
              "KILL STATEMENT 1234 IN SESSION 7792436882684342285 WITH MESSAGE 'not allowed'");
  expectValid("exa-alter-system", D::Exasol, E::None,
              "ALTER SYSTEM SET USER_TEMP_DB_RAM_LIMIT = '50G'");
  expectValid("exa-create-fn", D::Exasol, E::None,
              "CREATE OR REPLACE FUNCTION pct(a DECIMAL, b DECIMAL) RETURN VARCHAR(10) AS res DECIMAL; END");
  expectValid("exa-col-utf8", D::Exasol, E::None,
              "CREATE TABLE t (c1 VARCHAR(2000 CHAR) UTF8)");
  expectValid("exa-invalid-fk", D::Exasol, E::None,
              "SELECT * WITH INVALID FOREIGN KEY (first_name, name) FROM T1 REFERENCING T2");
  expectValid("exa-values-unparen", D::Exasol, E::None,
              "SELECT * FROM (VALUES 1, 2, 3) AS xs(n1)");

  // 9. Teradata
  expectValid("td-qual-title", D::Teradata, E::None,
              "SELECT t.x (TITLE '') AS result FROM t");
  expectValid("td-concat-format", D::Teradata, E::None,
              "SELECT ('a' || 'b') (FORMAT '...')");
  expectValid("td-xc-cast", D::Teradata, E::None,
              "SELECT ('41'XC)::VARCHAR(10)");
  expectValid("td-volatile-set", D::Teradata, E::None,
              "CREATE VOLATILE SET TABLE example1 AS (SELECT col1 FROM table1) WITH DATA PRIMARY INDEX (col1) ON COMMIT PRESERVE ROWS");
  expectValid("td-update-from", D::Teradata, E::None,
              "UPDATE d FROM dw.dim_customer d, vt_latest v SET name = v.name WHERE d.customer_id = v.customer_id");
  expectValid("td-view-locking", D::Teradata, E::None,
              "CREATE VIEW view_b AS LOCKING ROW FOR ACCESS SELECT COL1 FROM table_b");
  expectValid("td-view-with-recursive", D::Teradata, E::None,
              "CREATE VIEW dw.reports_v AS WITH RECURSIVE reports (id) AS (SELECT id FROM t) SELECT id FROM reports");
  expectValid("td-partition-simple", D::Teradata, E::None,
              "CREATE TABLE x (y INT) PARTITION BY y INDEX (y)");

  if (gFailures > 0) {
    std::cerr << "sql_lab_wave76_test: " << gFailures << " failure(s)\n";
    return 1;
  }
  std::cout << "sql_lab_wave76_test: all checks passed\n";
  return 0;
}
