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
  // 1. Flink SQL
  checkValid("flink-is-json-variants", sc::Dialect::Flink, sc::SqlExtension::None,
             "SELECT doc IS JSON AS a, doc IS JSON OBJECT AS b, doc IS NOT JSON ARRAY AS c, "
             "doc IS JSON SCALAR AS d, doc IS JSON VALUE AS e FROM docs");
  checkValid("flink-similar-to", sc::Dialect::Flink, sc::SqlExtension::None,
             "SELECT status_code FROM server_logs WHERE status_code SIMILAR TO '4[0-9][0-9]' ESCAPE '!'");
  checkValid("flink-not-similar-to", sc::Dialect::Flink, sc::SqlExtension::None,
             "SELECT addr FROM table1 WHERE addr NOT SIMILAR TO '%(123|yz)%'");
  checkValid("flink-between-symmetric", sc::Dialect::Flink, sc::SqlExtension::None,
             "SELECT id, age FROM table1 WHERE age BETWEEN SYMMETRIC 25 AND 18");
  checkValid("flink-for-system-time-expr", sc::Dialect::Flink, sc::SqlExtension::None,
             "SELECT o.order_id, c.country FROM Orders o "
             "LEFT JOIN currency_rates FOR SYSTEM_TIME AS OF o.order_time + INTERVAL '1' HOUR AS c "
             "ON o.currency = c.currency");
  checkValid("flink-ceiling-to-day", sc::Dialect::Flink, sc::SqlExtension::None,
             "SELECT CEILING(event_time TO DAY), INTERVAL '1 02:03:04.123' DAY(2) TO SECOND(3), "
             "EXTRACT(MILLISECOND FROM event_time) FROM t");
  checkValid("flink-modulo-percent", sc::Dialect::Flink, sc::SqlExtension::None,
             "SELECT a % b FROM t");
  checkValid("flink-row-parens-and-comments", sc::Dialect::Flink, sc::SqlExtension::None,
             "CREATE TABLE retail_order (message ROW<after ROW(id VARCHAR, amount INT)>, "
             "details ROW<a INT 'field a', b STRING COMMENT 'field b'>) WITH ('connector' = 'kafka')");
  checkValid("flink-nested-watermark-and-partition-transform", sc::Dialect::Flink, sc::SqlExtension::None,
             "CREATE TABLE tbl1 (f1 ROW<q1 BIGINT, q2 ROW<t1 TIMESTAMP(3), t2 VARCHAR>>, "
             "WATERMARK FOR f1.q2.t1 AS NOW()) PARTITIONED BY ((`year`, f1)) WITH ('connector' = 'kafka')");
  checkInvalid("flink-watermark-unknown-col-rejected", sc::Dialect::Flink, sc::SqlExtension::None,
               "CREATE TABLE t (ts TIMESTAMP(3), WATERMARK FOR other AS ts) WITH ('connector' = 'datagen')");

  // 2. Databricks SQL
  checkValid("dbx-star-replace", sc::Dialect::SparkSql, sc::SqlExtension::DatabricksSql,
             "SELECT * REPLACE (upper(name) AS name) FROM source");
  checkValid("dbx-merge-star-except", sc::Dialect::SparkSql, sc::SqlExtension::DatabricksSql,
             "MERGE INTO t USING u ON (t.key = u.key) "
             "WHEN MATCHED THEN UPDATE SET * EXCEPT (last_updated) "
             "WHEN NOT MATCHED THEN INSERT * EXCEPT (last_updated)");
  checkValid("dbx-cte-pipe-syntax", sc::Dialect::SparkSql, sc::SqlExtension::DatabricksSql,
             "WITH recent AS (FROM events |> WHERE event_date >= '2026-01-01') "
             "SELECT * FROM (FROM recent |> SELECT user_id)");
  checkValid("dbx-qualified-order-table", sc::Dialect::SparkSql, sc::SqlExtension::DatabricksSql,
             "SELECT * FROM shopify_cz.order");

  // 3. SparkSQL
  checkValid("spark-posexplode-named-v4", sc::Dialect::SparkSql, sc::SqlExtension::None,
             "SELECT * FROM posexplode(collection => array(1, 2))", "4.0.0");
  checkValid("spark-posexplode-outer-named-default", sc::Dialect::SparkSql, sc::SqlExtension::None,
             "SELECT * FROM posexplode_outer(collection => map('a', 1, 'b', 2))");
  checkInvalid("spark-posexplode-named-v355-rejected", sc::Dialect::SparkSql, sc::SqlExtension::None,
               "SELECT * FROM posexplode(collection => array(1, 2))", "3.5.5");
  checkValid("spark-bare-values-scalars", sc::Dialect::SparkSql, sc::SqlExtension::None,
             "SELECT COUNT(1 + NULL) FROM VALUES 1, 2, 3");
  checkValid("spark-mod-call", sc::Dialect::SparkSql, sc::SqlExtension::None,
             "SELECT mod(7, 2), mod(7, NULL)");
  checkValid("spark-replace-2arg", sc::Dialect::SparkSql, sc::SqlExtension::None,
             "SELECT replace('HEX0', '0')");
  checkValid("spark-null-colon-subscript", sc::Dialect::SparkSql, sc::SqlExtension::None,
             "SELECT NULL:a AS b");
  checkValid("spark-ilike-infix", sc::Dialect::SparkSql, sc::SqlExtension::None,
             "SELECT 1 = 2 ILIKE 'FALSE'");
  checkValid("spark-alter-drop-columns", sc::Dialect::SparkSql, sc::SqlExtension::None,
             "ALTER TABLE t DROP COLUMNS (from)");
  checkValid("spark-variant-dot-model", sc::Dialect::SparkSql, sc::SqlExtension::None,
             "SELECT array_value_variant:item[0].model FROM variant_test_data");

  // 4. ClickHouse
  checkValid("ch-alter-modify-column-array-default", sc::Dialect::MySQL, sc::SqlExtension::ClickHouse,
             "ALTER TABLE aliases_test MODIFY COLUMN array DEFAULT [0, 1, 2]");
  checkValid("ch-alter-modify-column-array-alias", sc::Dialect::MySQL, sc::SqlExtension::ClickHouse,
             "ALTER TABLE aliases_test MODIFY COLUMN array ALIAS [0, 1, 2]");
  checkValid("ch-merge-current-database", sc::Dialect::MySQL, sc::SqlExtension::ClickHouse,
             "SELECT count() FROM merge(currentDatabase(), '^sample_00314_\\\\d$') SAMPLE 100000");
  checkInvalid("ch-merge-numeric-pattern-rejected", sc::Dialect::MySQL, sc::SqlExtension::ClickHouse,
               "SELECT * FROM merge('db', 123)");

  // 5. Doris
  checkValid("doris-char-varying", sc::Dialect::MySQL, sc::SqlExtension::Doris,
             "CREATE TABLE t_varying (c1 CHAR VARYING(10), c2 CHARACTER VARYING(20))");
  checkValid("doris-delete-using-join", sc::Dialect::MySQL, sc::SqlExtension::Doris,
             "DELETE FROM t1 USING t2 INNER JOIN t3 ON t2.id = t3.id WHERE t1.id = t2.id");
  checkValid("doris-tablet-tablesample", sc::Dialect::MySQL, sc::SqlExtension::Doris,
             "SELECT * FROM t1 TABLET(10001) TABLESAMPLE(1000 ROWS) REPEATABLE 2 LIMIT 1000");
  checkValid("doris-match-any-as-alias", sc::Dialect::MySQL, sc::SqlExtension::Doris,
             "SELECT c match_any FROM t");

  // 6. DuckDB
  checkValid("duckdb-virtual-generated-col", sc::Dialect::PostgreSQL, sc::SqlExtension::DuckDb,
             "CREATE TABLE test (a INT NOT NULL, b INT GENERATED ALWAYS AS (a) VIRTUAL)");
  checkValid("duckdb-alter-partitioned-sorted", sc::Dialect::PostgreSQL, sc::SqlExtension::DuckDb,
             "ALTER TABLE IF EXISTS nope SET SORTED BY (a)");
  checkValid("duckdb-alter-reset-partitioned", sc::Dialect::PostgreSQL, sc::SqlExtension::DuckDb,
             "ALTER TABLE IF EXISTS nope RESET PARTITIONED BY");
  checkValid("duckdb-alter-add-using-compression", sc::Dialect::PostgreSQL, sc::SqlExtension::DuckDb,
             "ALTER TABLE compression_test ADD COLUMN added INTEGER USING COMPRESSION UNCOMPRESSED DEFAULT 42");
  checkValid("duckdb-alter-drop-dotted", sc::Dialect::PostgreSQL, sc::SqlExtension::DuckDb,
             "ALTER TABLE test DROP s.s2.v1");
  checkValid("duckdb-describe-all-tables", sc::Dialect::PostgreSQL, sc::SqlExtension::DuckDb,
             "DESCRIBE ALL TABLES");
  checkValid("duckdb-describe-all", sc::Dialect::PostgreSQL, sc::SqlExtension::DuckDb,
             "DESCRIBE ALL");
  checkValid("duckdb-call-dot-field", sc::Dialect::PostgreSQL, sc::SqlExtension::DuckDb,
             "SELECT count(*), first(d), first(s).k FROM selected_values WHERE v = 2");

  if (gFailures > 0) {
    std::cerr << gFailures << " Wave 88 check(s) failed\n";
    return 1;
  }
  std::cout << "sql_lab_wave88_test: all checks passed\n";
  return 0;
}
