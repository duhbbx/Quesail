// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/compiler/compiler.hpp"
#include <iostream>
#include <string>
#include <string_view>

namespace {
namespace sc = quesail::sql::compiler;

int gFailures = 0;

void checkValid(std::string_view name, sc::Dialect d, sc::SqlExtension ext, const std::string &sql,
                const char *version = nullptr) {
  sc::LanguageOptions opts;
  opts.extension = ext;
  if (version) opts.nativeProductVersion = sc::parseEngineVersion(version);
  const auto c = sc::compile(d, sql, opts);
  if (!c || !c->ok()) {
    std::cerr << "FAIL [" << name << "]: "
              << (c && !c->diagnostics.empty() ? c->diagnostics.front().message : "not ok")
              << "\n  SQL: " << sql << '\n';
    ++gFailures;
  }
}

void checkInvalid(std::string_view name, sc::Dialect d, sc::SqlExtension ext, const std::string &sql,
                  const char *version = nullptr) {
  sc::LanguageOptions opts;
  opts.extension = ext;
  if (version) opts.nativeProductVersion = sc::parseEngineVersion(version);
  const auto c = sc::compile(d, sql, opts);
  if (c && c->ok()) {
    std::cerr << "FAIL [" << name << "]: expected error but compiled ok\n  SQL: " << sql << '\n';
    ++gFailures;
  }
}

} // namespace

int main() {
  // 1. ClickHouse views, ALTER ADD COLUMN IF NOT EXISTS, UPDATE ON CLUSTER
  checkValid("ch-create-view-if-not-exists", sc::Dialect::MySQL, sc::SqlExtension::ClickHouse,
             "CREATE VIEW IF NOT EXISTS db.v AS SELECT 1 AS a");
  checkValid("ch-create-or-replace-view-on-cluster", sc::Dialect::MySQL, sc::SqlExtension::ClickHouse,
             "CREATE OR REPLACE VIEW db.v ON CLUSTER c1 AS SELECT 1 AS a");
  checkValid("ch-alter-add-column-if-not-exists", sc::Dialect::MySQL, sc::SqlExtension::ClickHouse,
             "ALTER TABLE x ADD COLUMN IF NOT EXISTS y Int32 DEFAULT 1");
  checkValid("ch-update-on-cluster", sc::Dialect::MySQL, sc::SqlExtension::ClickHouse,
             "UPDATE db.t ON CLUSTER c1 SET a = a + 1 WHERE id = 1");

  // 2. CockroachDB
  checkValid("crdb-comment-on-constraint", sc::Dialect::PostgreSQL, sc::SqlExtension::CockroachDb,
             "COMMENT ON CONSTRAINT ck ON kv IS 'check comment'");
  checkValid("crdb-with-show-tables", sc::Dialect::PostgreSQL, sc::SqlExtension::CockroachDb,
             "WITH tables AS (SHOW TABLES FROM crdb_internal) SELECT table_name FROM tables");
  checkValid("crdb-inline-index-partition-by-list", sc::Dialect::PostgreSQL, sc::SqlExtension::CockroachDb,
             "CREATE TABLE t1 (a INT, b INT, PRIMARY KEY (a), "
             "INDEX (a, b) PARTITION BY LIST (a, b) (PARTITION p1 VALUES IN ((1, 2)))) "
             "PARTITION BY LIST (a) (PARTITION p0 VALUES IN (1))");
  checkValid("crdb-table-alias-column-list", sc::Dialect::PostgreSQL, sc::SqlExtension::CockroachDb,
             "WITH v(x) AS (VALUES (1), (2)) SELECT x1::decimal FROM v AS v1(x1)");

  // 3. BigQuery
  checkValid("bq-from-pipe-subquery", sc::Dialect::GoogleSql, sc::SqlExtension::BigQuery,
             "SELECT t.item FROM (FROM foo |> WHERE sales >= 3) AS t");
  checkValid("bq-alias-at", sc::Dialect::GoogleSql, sc::SqlExtension::BigQuery,
             "SELECT 1 AS at");
  checkValid("bq-struct-values-field", sc::Dialect::GoogleSql, sc::SqlExtension::BigQuery,
             "CREATE TABLE x (a STRUCT<values ARRAY<INT64>>)");
  checkValid("bq-dotted-keyword-current", sc::Dialect::GoogleSql, sc::SqlExtension::BigQuery,
             "SELECT table1.current.column FROM table1");
  checkValid("bq-dotted-keyword-current-5part", sc::Dialect::GoogleSql, sc::SqlExtension::BigQuery,
             "SELECT table1.current.column, table1.object.current.column, table1.object.nested.current.column, FROM table1");
  checkValid("bq-window-bare-alias-and-framed-over", sc::Dialect::GoogleSql, sc::SqlExtension::BigQuery,
             "SELECT SUM(a) OVER (c) FROM t "
             "WINDOW a AS (PARTITION BY p), b AS (a ORDER BY a ROWS BETWEEN UNBOUNDED PRECEDING AND CURRENT ROW), c AS b");
  checkInvalid("pg-framed-window-copy-still-rejected", sc::Dialect::PostgreSQL, sc::SqlExtension::None,
               "SELECT SUM(a) OVER (w) FROM t "
               "WINDOW w AS (ORDER BY a ROWS BETWEEN UNBOUNDED PRECEDING AND CURRENT ROW)");

  // 4. H2
  checkValid("h2-create-unique-index-include", sc::Dialect::H2, sc::SqlExtension::None,
             "CREATE UNIQUE INDEX TEST_IDX_A_B ON TEST(A) INCLUDE (B, C)");
  checkValid("h2-cross-schema-same-table-comma", sc::Dialect::H2, sc::SqlExtension::None,
             "SELECT COUNT(*) FROM S1.T, S2.T");
  checkValid("h2-explain-cross-schema-same-table-join", sc::Dialect::H2, sc::SqlExtension::None,
             "EXPLAIN SELECT * FROM S1.T RIGHT JOIN S2.T USING(A)");
  checkValid("h2-in-parenthesized-subquery-list", sc::Dialect::H2, sc::SqlExtension::None,
             "SELECT * FROM SYSTEM_RANGE(1, 10) WHERE X IN ((SELECT 1), (SELECT 2))");

  // 5. TiDB
  checkValid("tidb-trim-trailing", sc::Dialect::TiDB, sc::SqlExtension::None,
             "SELECT TRIM(TRAILING 'xyz' FROM 'barxxyz')");
  checkValid("tidb-trim-both", sc::Dialect::TiDB, sc::SqlExtension::None,
             "SELECT TRIM(BOTH 'x' FROM 'xxxbarxxx')");
  checkValid("tidb-trim-leading", sc::Dialect::TiDB, sc::SqlExtension::None,
             "SELECT TRIM(LEADING 'x' FROM 'xxxbarxxx')");
  checkValid("tidb-fk-match-simple", sc::Dialect::TiDB, sc::SqlExtension::None,
             "CREATE TABLE a (id INT REFERENCES a (id) MATCH SIMPLE ON UPDATE NO ACTION)");
  checkValid("tidb-fk-match-partial", sc::Dialect::TiDB, sc::SqlExtension::None,
             "CREATE TABLE a (id INT REFERENCES a (id) MATCH PARTIAL ON UPDATE NO ACTION)");
  checkValid("tidb-fk-match-full", sc::Dialect::TiDB, sc::SqlExtension::None,
             "CREATE TABLE a (id INT REFERENCES a (id) MATCH FULL ON DELETE NO ACTION)");
  checkValid("tidb-check-not-enforced", sc::Dialect::TiDB, sc::SqlExtension::None,
             "CREATE TABLE t (c1 BOOL, c2 BOOL, CHECK (c1 IN (0, 1)) NOT ENFORCED, CHECK (c2 IN (0, 1)))");
  checkValid("tidb-partition-placement-policy", sc::Dialect::TiDB, sc::SqlExtension::None,
             "CREATE TABLE m (c INT) PARTITION BY RANGE (c) "
             "(PARTITION p1 VALUES LESS THAN (200) PLACEMENT POLICY=\"ww\")");
  checkValid("tidb-json-sum-crc32-double-array", sc::Dialect::TiDB, sc::SqlExtension::None,
             "SELECT *, JSON_SUM_CRC32(data AS DOUBLE ARRAY) FROM t");
  checkValid("tidb-json-sum-crc32-unsigned-array", sc::Dialect::TiDB, sc::SqlExtension::None,
             "SELECT *, JSON_SUM_CRC32(data AS UNSIGNED ARRAY) FROM t");
  checkValid("tidb-cast-character-set", sc::Dialect::TiDB, sc::SqlExtension::None,
             "SELECT CAST(data AS CHARACTER(10) CHARACTER SET utf8)");
  checkInvalid("tidb-cast-point-array-still-rejected", sc::Dialect::TiDB, sc::SqlExtension::None,
               "SELECT CAST(g AS POINT ARRAY) FROM t");

  if (gFailures > 0) {
    std::cerr << gFailures << " Wave 91 check(s) failed\n";
    return 1;
  }
  std::cout << "sql_lab_wave91_test: all checks passed\n";
  return 0;
}
