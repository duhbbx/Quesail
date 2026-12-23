// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/compiler/compiler.hpp"
#include <iostream>
#include <string>
#include <string_view>

namespace {
namespace sc = quesail::sql::compiler;

int gFailures = 0;

void checkValid(std::string_view name, sc::Dialect d, sc::SqlExtension ext, const std::string &sql) {
  sc::LanguageOptions opts;
  opts.extension = ext;
  const auto c = sc::compile(d, sql, opts);
  if (!c || !c->ok()) {
    std::cerr << "FAIL [" << name << "]: "
              << (c && !c->diagnostics.empty() ? c->diagnostics.front().message : "not ok")
              << "\n  SQL: " << sql << '\n';
    ++gFailures;
  }
}

void checkInvalid(std::string_view name, sc::Dialect d, sc::SqlExtension ext, const std::string &sql) {
  sc::LanguageOptions opts;
  opts.extension = ext;
  const auto c = sc::compile(d, sql, opts);
  if (c && c->ok()) {
    std::cerr << "FAIL [" << name << "]: expected error but compiled ok\n  SQL: " << sql << '\n';
    ++gFailures;
  }
}

} // namespace

int main() {
  // 1. RisingWave: APPEND ONLY integer watermark, MV WITH (...), MAP<K,V> cast
  checkValid("rw-append-only-int-watermark", sc::Dialect::PostgreSQL, sc::SqlExtension::RisingWave,
             "CREATE TABLE t2 (ts INT, x INT, WATERMARK FOR ts AS ts - 5) APPEND ONLY");
  checkValid("rw-append-only-smallint-watermark", sc::Dialect::PostgreSQL, sc::SqlExtension::RisingWave,
             "CREATE TABLE t (id INT, ts SMALLINT, v INT, WATERMARK FOR ts AS ts) APPEND ONLY");
  checkInvalid("rw-plain-int-watermark-rejected", sc::Dialect::PostgreSQL, sc::SqlExtension::RisingWave,
               "CREATE TABLE events (id INTEGER, WATERMARK FOR id AS id)");
  checkValid("rw-mv-with-refresh-option", sc::Dialect::PostgreSQL, sc::SqlExtension::RisingWave,
             "CREATE MATERIALIZED VIEW mv_batch WITH (refresh.interval.sec = 5) AS SELECT * FROM mv_up");
  checkValid("rw-map-angle-cast", sc::Dialect::PostgreSQL, sc::SqlExtension::RisingWave,
             "SELECT NULL::MAP<VARCHAR, INT> AS map_column");

  // 2. ClickHouse: FULL ANY / ANY FULL / GLOBAL FULL ANY JOIN, SETTINGS ... FORMAT, reserved table names
  checkValid("ch-global-full-any-join", sc::Dialect::MySQL, sc::SqlExtension::ClickHouse,
             "SELECT * FROM foo1 GLOBAL FULL ANY JOIN foo2 ON foo1.id = foo2.id");
  checkValid("ch-any-full-join-using", sc::Dialect::MySQL, sc::SqlExtension::ClickHouse,
             "SELECT k1 FROM t1 ANY FULL JOIN t2 USING (k1)");
  checkValid("ch-settings-format", sc::Dialect::MySQL, sc::SqlExtension::ClickHouse,
             "SELECT * FROM x LIMIT 10 SETTINGS max_results = 100 FORMAT PrettyCompact");
  checkValid("ch-join-limit-table", sc::Dialect::MySQL, sc::SqlExtension::ClickHouse,
             "SELECT * FROM t JOIN limit ON true");
  checkValid("ch-from-on-table", sc::Dialect::MySQL, sc::SqlExtension::ClickHouse,
             "SELECT * FROM ON");

  // 3. DuckDB: 4-part macro name, STRUCT macro param, 4+-part column chain, partial CREATE VIEW alias list
  checkValid("duckdb-4part-macro", sc::Dialect::PostgreSQL, sc::SqlExtension::DuckDb,
             "CREATE MACRO db.p.s.tf() AS TABLE SELECT 7 AS z");
  checkValid("duckdb-macro-struct-param", sc::Dialect::PostgreSQL, sc::SqlExtension::DuckDb,
             "CREATE MACRO nested_m(p STRUCT(k VARCHAR('nocase'))) AS p.k");
  checkValid("duckdb-5part-select-chain", sc::Dialect::PostgreSQL, sc::SqlExtension::DuckDb,
             "SELECT memory.s1.s2.tbl.s.a FROM s1.s2.tbl");
  checkValid("duckdb-partial-view-columns", sc::Dialect::PostgreSQL, sc::SqlExtension::DuckDb,
             "CREATE VIEW my_schema.X (a) AS SELECT 'x' AS x, 'y' AS y");

  // 4. Exasol: parenthesized PARTITION BY list, HASHTYPE/LONG VARCHAR/REGEXP_LIKE/GROUP_CONCAT OVER/INTERVAL
  checkValid("exasol-preferring-paren-partition", sc::Dialect::Exasol, sc::SqlExtension::None,
             "UPDATE order_pos SET stocks = stocks * 10 PREFERRING HIGH (order_date) PARTITION BY (shop_id, order_id)");
  checkValid("exasol-hashtype-cast", sc::Dialect::Exasol, sc::SqlExtension::None,
             "SELECT CAST(NULL AS HASHTYPE(128 BIT)) AS h");
  checkValid("exasol-long-varchar-cast", sc::Dialect::Exasol, sc::SqlExtension::None,
             "SELECT CAST(202305 AS LONG VARCHAR) AS cal");
  checkValid("exasol-regexp-like-infix", sc::Dialect::Exasol, sc::SqlExtension::None,
             "SELECT 'abc' REGEXP_LIKE 'a.*' AS ok");
  checkValid("exasol-group-concat-over", sc::Dialect::Exasol, sc::SqlExtension::None,
             "SELECT GROUP_CONCAT(id ORDER BY hire_date SEPARATOR ',') OVER (PARTITION BY dept) FROM emp");
  checkValid("exasol-interval-literal", sc::Dialect::Exasol, sc::SqlExtension::None,
             "SELECT INTERVAL '5' MONTH AS m");

  // 5. Impala: bracket shuffle hints, ALTER TABLE REPLACE COLUMNS, UPDATE ... FROM, UNION VALUES
  checkValid("impala-insert-noshuffle", sc::Dialect::Impala, sc::SqlExtension::None,
             "INSERT OVERWRITE TABLE db.foo [NOSHUFFLE] SELECT col1, col2 FROM db.foo2");
  checkValid("impala-insert-shuffle", sc::Dialect::Impala, sc::SqlExtension::None,
             "INSERT INTO TABLE db.foo [SHUFFLE] SELECT col1, col2 FROM db.foo2");
  checkValid("impala-alter-replace-columns", sc::Dialect::Impala, sc::SqlExtension::None,
             "ALTER TABLE my_table REPLACE COLUMNS (email STRING COMMENT 'Updated')");
  checkValid("impala-update-from", sc::Dialect::Impala, sc::SqlExtension::None,
             "UPDATE t1 SET c3 = upper(c3) FROM kudu_table t1 JOIN non_kudu_table t2 ON t1.id = t2.id");
  checkValid("impala-union-values", sc::Dialect::Impala, sc::SqlExtension::None,
             "SELECT name, age FROM people UNION VALUES (DEFAULT, 31)");

  // 6. Hive: ABORT TRANSACTIONS, IREGEXP, OVER(DISTRIBUTE BY/SORT BY), FROM subquery, CONSTRAINT+PARTITIONED BY, AS filter
  checkValid("hive-abort-transactions", sc::Dialect::SparkSql, sc::SqlExtension::Hive,
             "ABORT TRANSACTIONS 1 2 3");
  checkValid("hive-iregexp", sc::Dialect::SparkSql, sc::SqlExtension::Hive,
             "SELECT url IREGEXP '(/click)' FROM example");
  checkValid("hive-over-distribute-sort", sc::Dialect::SparkSql, sc::SqlExtension::Hive,
             "SELECT rank() OVER (DISTRIBUTE BY p_mfgr SORT BY p_name) AS r FROM abc");
  checkValid("hive-from-subquery", sc::Dialect::SparkSql, sc::SqlExtension::Hive,
             "SELECT * FROM (FROM src SELECT src.key WHERE src.key < 100) q");
  checkValid("hive-constraint-disable-partitioned", sc::Dialect::SparkSql, sc::SqlExtension::Hive,
             "CREATE TABLE t21 (a STRING, CONSTRAINT uk21 UNIQUE (a, b) DISABLE) PARTITIONED BY (b STRING)");
  checkValid("hive-alias-filter", sc::Dialect::SparkSql, sc::SqlExtension::Hive,
             "SELECT f1, 0 AS filter FROM t1");

  if (gFailures > 0) {
    std::cerr << gFailures << " Wave 81 check(s) failed\n";
    return 1;
  }
  std::cout << "sql_lab_wave81_test: all checks passed\n";
  return 0;
}
