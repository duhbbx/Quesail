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

void expectValid(std::string_view name, sql::Dialect dialect, sql::SqlExtension ext, std::string_view text) {
  sql::LanguageOptions opts;
  opts.extension = ext;
  const auto res = sql::compile(dialect, std::string(text), opts);
  if (!res->diagnostics.empty())
    fail(name, "expected valid SQL, got" + formatDiags(res->diagnostics));
}

void expectInvalid(std::string_view name, sql::Dialect dialect, sql::SqlExtension ext, std::string_view text) {
  sql::LanguageOptions opts;
  opts.extension = ext;
  const auto res = sql::compile(dialect, std::string(text), opts);
  if (res->diagnostics.empty())
    fail(name, "expected diagnostic, got valid SQL");
}

void expectNativeSelect(std::string_view name, sql::Dialect dialect, sql::SqlExtension ext, std::string_view text) {
  sql::LanguageOptions opts;
  opts.extension = ext;
  const auto res = sql::compile(dialect, std::string(text), opts);
  if (!res->diagnostics.empty()) {
    fail(name, "expected valid native SELECT, got" + formatDiags(res->diagnostics));
    return;
  }
  if (res->model.roots.empty() ||
      res->model.at(res->model.roots.front() - 1).kind != sql::StatementKind::Select)
    fail(name, "expected StatementKind::Select");
}

} // namespace

int main() {
  using D = sql::Dialect;
  using E = sql::SqlExtension;

  // 1. RisingWave
  expectValid("rw-watermark-int-with-ttl", D::PostgreSQL, E::RisingWave,
              "CREATE TABLE ttl_ev (ts INT, v VARCHAR, WATERMARK FOR ts AS ts - 10 WITH TTL) APPEND ONLY");
  expectInvalid("rw-watermark-int-no-ttl-invalid", D::PostgreSQL, E::RisingWave,
                "CREATE TABLE events (id INT, WATERMARK FOR id AS id)");
  expectNativeSelect("rw-json-arrow-native", D::PostgreSQL, E::RisingWave,
                     "SELECT node->>'streamKind', node->'streamScan'->>'streamScanType' FROM scan_node");
  expectValid("rw-declare-cursor", D::PostgreSQL, E::RisingWave,
              "DECLARE test_cursor CURSOR FOR SELECT * FROM test");
  expectValid("rw-table-map-fn", D::PostgreSQL, E::RisingWave,
              "CREATE TABLE t (map_col MAP(VARCHAR, INT))");
  expectValid("rw-table-trailing-comma", D::PostgreSQL, E::RisingWave,
              "CREATE TABLE t (id INT, val FLOAT,)");
  expectValid("rw-mv-corresponding", D::PostgreSQL, E::RisingWave,
              "CREATE MATERIALIZED VIEW v AS SELECT * FROM t1 UNION ALL CORRESPONDING SELECT * FROM t2");
  expectValid("rw-mv-session-gap", D::PostgreSQL, E::RisingWave,
              "CREATE MATERIALIZED VIEW mv AS SELECT tm, COUNT(*) OVER (PARTITION BY bar ORDER BY tm SESSION WITH GAP '1 month') FROM t EMIT ON WINDOW CLOSE");
  expectValid("rw-select-except", D::PostgreSQL, E::RisingWave,
              "SELECT * EXCEPT (rank) FROM t");

  // 2. Exasol
  expectValid("exa-merge", D::Exasol, E::None,
              "MERGE INTO staff T USING changes U ON T.name = U.name WHEN MATCHED THEN UPDATE SET T.salary = U.salary WHEN NOT MATCHED THEN INSERT VALUES (1, 2)");
  expectValid("exa-insert-values-between", D::Exasol, E::None,
              "INSERT INTO t (i) VALUES BETWEEN 1 AND 100 WITH STEP 4");
  expectValid("exa-update-from-qualified", D::Exasol, E::None,
              "UPDATE staff AS U SET U.salary = V.salary FROM staff AS U, staff_updates AS V WHERE U.name = V.name");
  expectValid("exa-alter-drop-identity", D::Exasol, E::None,
              "ALTER TABLE t ALTER COLUMN id DROP IDENTITY");
  expectValid("exa-create-or-replace-table", D::Exasol, E::None,
              "CREATE OR REPLACE TABLE t8 (id INT)");
  expectValid("exa-hashtype", D::Exasol, E::None,
              "CREATE TABLE t (c1 HASHTYPE(8 BIT))");
  expectValid("exa-interval-col", D::Exasol, E::None,
              "CREATE TABLE t (c1 INTERVAL DAY (2) TO SECOND(1))");
  expectValid("exa-emits", D::Exasol, E::None,
              "SELECT JSON_EXTRACT(s, '$.a') EMITS (a VARCHAR(100)) FROM t");
  expectValid("exa-json-value-on-error", D::Exasol, E::None,
              "SELECT JSON_VALUE('{\"d\":\"a\"}', '$.d' NULL ON ERROR) AS x");
  expectValid("exa-not-regexp-like", D::Exasol, E::None,
              "SELECT 'abc' NOT REGEXP_LIKE '^[0-9]+$' AS ok");

  // 3. SparkSQL & Hive
  expectValid("spark-merge-schema-evolution", D::SparkSql, E::None,
              "MERGE WITH SCHEMA EVOLUTION INTO target AS t USING source AS s ON t.id = s.id WHEN MATCHED THEN UPDATE SET *");
  expectValid("spark-alter-col-type", D::SparkSql, E::None,
              "ALTER TABLE db.example ALTER COLUMN col_a TYPE BIGINT");
  expectValid("spark-alter-drop-col-if-exists", D::SparkSql, E::None,
              "ALTER TABLE t DROP COLUMN IF EXISTS a.b");
  expectValid("spark-transform", D::SparkSql, E::None,
              "SELECT TRANSFORM(name, age) USING 'cat' AS (name_age STRING) FROM t");
  expectValid("spark-from-table", D::SparkSql, E::None,
              "SELECT cola FROM table");
  expectValid("spark-named-arg-kw", D::SparkSql, E::None,
              "SELECT my_fn(first => a, second => b, mode => 'min') FROM t");
  expectValid("spark-multi-unit-interval", D::SparkSql, E::None,
              "SELECT INTERVAL 5 HOURS 30 MINUTES 5 SECONDS");
  expectValid("spark-struct-star", D::SparkSql, E::None,
              "SELECT MAP(*), STRUCT(*) FROM t");
  expectValid("spark-paren-field", D::SparkSql, E::None,
              "SELECT (named_struct('f', 1)).f");
  expectValid("hive-alter-drop-stats", D::SparkSql, E::Hive,
              "ALTER TABLE t1 DROP STATISTICS FOR COLUMNS");
  expectValid("hive-alter-buckets", D::SparkSql, E::Hive,
              "ALTER TABLE t1 INTO 4 BUCKETS");
  expectValid("hive-convert-acid", D::SparkSql, E::Hive,
              "ALTER TABLE t1 CONVERT TO ACID");
  expectValid("hive-order-distribute", D::SparkSql, E::Hive,
              "SELECT col1 FROM t1 ORDER BY col1 DISTRIBUTE BY col1 SORT BY col1");
  expectValid("hive-view-udtf-alias", D::SparkSql, E::Hive,
              "CREATE VIEW v AS SELECT test_explode(array(1, 2)) AS (boom) FROM t1");
  expectValid("hive-table-default-num-suffix", D::SparkSql, E::Hive,
              "CREATE TABLE t1 (t TINYINT DEFAULT 1Y, b BIGINT DEFAULT 1L)");

  // 4. Cloudberry
  expectValid("cb-copy-csv-header", D::PostgreSQL, E::Cloudberry,
              "COPY (SELECT t FROM tbl) TO STDOUT CSV HEADER FORCE QUOTE t");
  expectValid("cb-alter-set-with", D::PostgreSQL, E::Cloudberry,
              "ALTER TABLE tbl SET WITH (reorganize = true)");
  expectValid("cb-create-comma-like", D::PostgreSQL, E::Cloudberry,
              "CREATE TABLE inhg (x TEXT, LIKE inhz INCLUDING INDEXES)");
  expectValid("cb-update-array-field", D::PostgreSQL, E::Cloudberry,
              "UPDATE dcomptable SET f1[1].cf1 = 1");
  expectValid("cb-decode-3arg", D::PostgreSQL, E::Cloudberry,
              "SELECT DECODE(a, 'x', 'y', a) FROM t");
  expectValid("cb-gp-dist-random-twice", D::PostgreSQL, E::Cloudberry,
              "SELECT COUNT(*) FROM gp_dist_random('l') JOIN gp_dist_random('r') ON l.j = r.j");

  // 5. ClickHouse
  expectValid("ch-alter-add-alias", D::MySQL, E::ClickHouse,
              "ALTER TABLE x ADD ALIAS IF NOT EXISTS alias_name FOR col_name");
  expectValid("ch-create-skip-index", D::MySQL, E::ClickHouse,
              "CREATE TABLE t (a UInt32, INDEX idx1 a TYPE bloom_filter(0.001) GRANULARITY 1) ENGINE = MergeTree ORDER BY a");
  expectValid("ch-with-totals-having", D::MySQL, E::ClickHouse,
              "SELECT a, count() FROM t GROUP BY a WITH TOTALS HAVING count() > 1");
  expectValid("ch-with-cube", D::MySQL, E::ClickHouse,
              "SELECT a, count() FROM t GROUP BY a WITH CUBE");
  expectValid("ch-cast-bool", D::MySQL, E::ClickHouse,
              "SELECT match('test', '^[0-9]+$')::bool");
  expectValid("ch-in-select-limit", D::MySQL, E::ClickHouse,
              "SELECT * FROM t WHERE x IN (SELECT x FROM t LIMIT 10)");

  // 6. DuckDB
  expectNativeSelect("duck-starts-with-op", D::PostgreSQL, E::DuckDb,
                     "SELECT first_name FROM customers WHERE first_name ^@ 'Jo'");
  expectValid("duck-merge-returning", D::PostgreSQL, E::DuckDb,
              "MERGE INTO t USING s ON t.id = s.id WHEN MATCHED THEN UPDATE SET v = s.v RETURNING *, merge_action AS action");
  expectValid("duck-create-view-if-not-exists", D::PostgreSQL, E::DuckDb,
              "CREATE VIEW IF NOT EXISTS v1 AS SELECT 84");
  expectValid("duck-create-view-from-unpivot", D::PostgreSQL, E::DuckDb,
              "CREATE VIEW v AS SELECT * FROM (UNPIVOT db1.t ON x INTO NAME n VALUE val)");
  expectValid("duck-create-macro-from", D::PostgreSQL, E::DuckDb,
              "CREATE OR REPLACE MACRO m3(a) AS (FROM m4(42))");
  expectValid("duck-star-ilike", D::PostgreSQL, E::DuckDb,
              "SELECT * ILIKE 'col%' FROM tbl");

  if (gFailures > 0) {
    std::cerr << gFailures << " Wave 80 check(s) failed\n";
    return 1;
  }
  std::cout << "sql_lab_wave80_test: all checks passed\n";
  return 0;
}
