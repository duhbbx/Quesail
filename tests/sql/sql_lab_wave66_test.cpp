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

} // namespace

int main() {
  // 1. Snowflake (Wave 66)
  checkSyntax("snowflake declare block", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "DECLARE x DEFAULT 1; BEGIN SELECT x; END");
  checkSyntax("snowflake drop connection", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "DROP CONNECTION c1");
  checkSyntax("snowflake alter mv resume", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "ALTER MATERIALIZED VIEW mv1 RESUME RECLUSTER");
  checkSyntax("snowflake dynamic table downstream quoted", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "CREATE DYNAMIC TABLE dt1 TARGET_LAG='DOWNSTREAM' WAREHOUSE=wh1 AS SELECT 1 AS a");
  checkSyntax("snowflake semantic_view row source", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "SELECT * FROM SEMANTIC_VIEW(foo METRICS a.b DIMENSIONS a.c)");
  checkSyntax("snowflake vector type", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "CREATE TABLE tv1 (v VECTOR(FLOAT, 3))");
  checkSyntax("snowflake typed arrow lambda", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "SELECT REDUCE([1, 2, 3]::ARRAY(INT), 0, (acc int, val) -> acc + val)");

  // 2. BigQuery (Wave 66)
  checkSyntax("bigquery named arg", sql::Dialect::GoogleSql, sql::SqlExtension::BigQuery,
              R"(SELECT ST_GEOGFROMGEOJSON('{"type":"Point","coordinates":[0,0]}', make_valid => true))");
  checkSyntax("bigquery safe_cast", sql::Dialect::GoogleSql, sql::SqlExtension::BigQuery,
              "SELECT SAFE_CAST(1.0 AS INT64)");
  checkSyntax("bigquery div and mod", sql::Dialect::GoogleSql, sql::SqlExtension::BigQuery,
              "SELECT DIV(10, 3), MOD(10, 3), TIME(12, 30, 0)");
  checkSyntax("bigquery bitwise or", sql::Dialect::GoogleSql, sql::SqlExtension::BigQuery,
              "SELECT 0x01 | 0x02 AS bitwise_or");
  checkSyntax("bigquery sysvar", sql::Dialect::GoogleSql, sql::SqlExtension::BigQuery,
              "SET @@query_label = 'text'");
  checkSyntax("bigquery table options", sql::Dialect::GoogleSql, sql::SqlExtension::BigQuery,
              "CREATE OR REPLACE TABLE foo OPTIONS (description = 'd') AS SELECT 1 AS a");
  checkSyntax("bigquery drop materialized view", sql::Dialect::GoogleSql, sql::SqlExtension::BigQuery,
              "DROP MATERIALIZED VIEW IF EXISTS ds.my_mv");
  checkSyntax("bigquery star except replace", sql::Dialect::GoogleSql, sql::SqlExtension::BigQuery,
              "SELECT * EXCEPT (foo) REPLACE (CONCAT(fruit, 'x') AS fruit) FROM t");
  checkSyntax("bigquery last_value ignore nulls", sql::Dialect::GoogleSql, sql::SqlExtension::BigQuery,
              "SELECT LAST_VALUE(a IGNORE NULLS) OVER (ORDER BY b) FROM t");

  // 3. H2 (Wave 66)
  checkSyntax("h2 bare values row source", sql::Dialect::H2, sql::SqlExtension::None,
              "SELECT * FROM VALUES (1, 2) T(A, B)");
  checkSyntax("h2 unique predicate", sql::Dialect::H2, sql::SqlExtension::None,
              "SELECT UNIQUE(SELECT A FROM T) FROM (VALUES 1, 2) V(G)");
  checkSyntax("h2 truncate function", sql::Dialect::H2, sql::SqlExtension::None,
              "SELECT TRUNCATE(1.234, 1)");
  checkSyntax("h2 alter schema if exists", sql::Dialect::H2, sql::SqlExtension::None,
              "ALTER SCHEMA IF EXISTS x RENAME TO z");
  checkSyntax("h2 alter table referential integrity", sql::Dialect::H2, sql::SqlExtension::None,
              "ALTER TABLE a SET REFERENTIAL_INTEGRITY FALSE");
  checkSyntax("h2 insert bare values", sql::Dialect::H2, sql::SqlExtension::None,
              "INSERT INTO test VALUES 1, 2, 3");
  checkSyntax("h2 create force view", sql::Dialect::H2, sql::SqlExtension::None,
              "CREATE FORCE VIEW v1 AS SELECT 1");
  checkSyntax("h2 window ignore nulls", sql::Dialect::H2, sql::SqlExtension::None,
              "SELECT LEAD(v, 1) IGNORE NULLS OVER (ORDER BY id) FROM t");

  // 4. Databricks SQL (Wave 66)
  checkSyntax("databricks variant colon dot", sql::Dialect::SparkSql, sql::SqlExtension::DatabricksSql,
              "SELECT c1:price.foo, c1:price.bar[1] FROM t");
  checkSyntax("databricks interval type cast", sql::Dialect::SparkSql, sql::SqlExtension::DatabricksSql,
              "SELECT CAST('23:00:00' AS INTERVAL HOUR TO MINUTE)");
  checkSyntax("databricks match_recognize", sql::Dialect::SparkSql, sql::SqlExtension::DatabricksSql,
              "SELECT * FROM st MATCH_RECOGNIZE (PARTITION BY sym ORDER BY ts PATTERN (A+) DEFINE A AS ts > 0)");
  checkSyntax("databricks substr from for", sql::Dialect::SparkSql, sql::SqlExtension::DatabricksSql,
              "SELECT SUBSTR('Spark' FROM 5 FOR 1)");
  checkSyntax("databricks create private mv", sql::Dialect::SparkSql, sql::SqlExtension::DatabricksSql,
              "CREATE PRIVATE MATERIALIZED VIEW mv1 AS SELECT 1");
  checkSyntax("databricks view schema binding", sql::Dialect::SparkSql, sql::SqlExtension::DatabricksSql,
              "CREATE VIEW v1 WITH SCHEMA BINDING AS SELECT id FROM t");
  checkSyntax("databricks alter table cluster by none", sql::Dialect::SparkSql, sql::SqlExtension::DatabricksSql,
              "ALTER TABLE t CLUSTER BY NONE");

  // 5. Doris (Wave 66)
  checkSyntax("doris nulls last", sql::Dialect::MySQL, sql::SqlExtension::Doris,
              "SELECT LEAD(1, 1, NULL) OVER (ORDER BY 1 NULLS LAST)");
  checkSyntax("doris external resource", sql::Dialect::MySQL, sql::SqlExtension::Doris,
              R"(CREATE EXTERNAL RESOURCE r1 PROPERTIES ("type" = "spark"))");
  checkSyntax("doris alter system", sql::Dialect::MySQL, sql::SqlExtension::Doris,
              R"(ALTER SYSTEM ADD OBSERVER "127.0.0.1:9010")");
  checkSyntax("doris show storage vaults", sql::Dialect::MySQL, sql::SqlExtension::Doris,
              "SHOW STORAGE VAULTS");
  checkSyntax("doris match predicate", sql::Dialect::MySQL, sql::SqlExtension::Doris,
              "SELECT * FROM t WHERE c MATCH 'hello' USING ANALYZER 'standard'");
  checkSyntax("doris generate_series tvf", sql::Dialect::MySQL, sql::SqlExtension::Doris,
              "SELECT * FROM generate_series(1, 3) AS gs");

  // 6. Trino (Wave 66)
  checkSyntax("trino match_recognize", sql::Dialect::Trino, sql::SqlExtension::None,
              "SELECT * FROM a MATCH_RECOGNIZE (ORDER BY y PATTERN (A+) DEFINE A AS y > 0) m");
  checkSyntax("trino substring from", sql::Dialect::Trino, sql::SqlExtension::None,
              "SELECT SUBSTRING('string' FROM 2)");
  checkSyntax("trino merge", sql::Dialect::Trino, sql::SqlExtension::None,
              "MERGE INTO t USING s ON t.id = s.id WHEN MATCHED THEN DELETE");
  checkSyntax("trino with recursive", sql::Dialect::Trino, sql::SqlExtension::None,
              "WITH RECURSIVE t(n) AS (VALUES (1) UNION ALL SELECT n + 1 FROM t WHERE n < 4) SELECT SUM(n) FROM t");
  checkSyntax("trino aggregate filter", sql::Dialect::Trino, sql::SqlExtension::None,
              "SELECT SUM(x) FILTER (WHERE x > 4) FROM t");
  checkSyntax("trino window ignore nulls", sql::Dialect::Trino, sql::SqlExtension::None,
              "SELECT FIRST_VALUE(id) IGNORE NULLS OVER (ORDER BY ts) FROM t1");

  // 7. Flink (Wave 66)
  checkSyntax("flink match_recognize braces", sql::Dialect::Flink, sql::SqlExtension::None,
              "SELECT * FROM Ticker MATCH_RECOGNIZE (PARTITION BY sym ORDER BY ts PATTERN (A{1,2} | B+) DEFINE A AS TRUE, B AS TRUE)");
  checkSyntax("flink analyze table", sql::Dialect::Flink, sql::SqlExtension::None,
              "ANALYZE TABLE my_table COMPUTE STATISTICS FOR ALL COLUMNS");
  checkSyntax("flink insert on conflict", sql::Dialect::Flink, sql::SqlExtension::None,
              "INSERT INTO target_table VALUES (1, 'a') ON CONFLICT DO NOTHING");
  checkSyntax("flink multiset and json_value", sql::Dialect::Flink, sql::SqlExtension::None,
              R"(SELECT MULTISET[1, 2, 3], JSON_VALUE('{"a": 1}', '$.a' RETURNING INT))");
  checkSyntax("flink array subscript", sql::Dialect::Flink, sql::SqlExtension::None,
              "SELECT ARRAY[1, 2, 3][1] FROM t");

  // 8. StarRocks (Wave 66)
  checkSyntax("starrocks bare generate_series", sql::Dialect::MySQL, sql::SqlExtension::StarRocks,
              "SELECT * FROM t, GENERATE_SERIES(t.s, t.e)");
  checkSyntax("starrocks backup snapshot", sql::Dialect::MySQL, sql::SqlExtension::StarRocks,
              "BACKUP SNAPSHOT db.s1 TO repo1 ON (t1)");
  checkSyntax("starrocks insert overwrite", sql::Dialect::MySQL, sql::SqlExtension::StarRocks,
              "INSERT OVERWRITE t1 SELECT * FROM t2");
  checkSyntax("starrocks drop table force", sql::Dialect::MySQL, sql::SqlExtension::StarRocks,
              "DROP TEMPORARY TABLE my_table FORCE");

  // 9. YugabyteDB (Wave 66)
  checkSyntax("yugabyte json operators", sql::Dialect::PostgreSQL, sql::SqlExtension::YugabyteDb,
              "SELECT doc->>'name', doc->'meta' FROM t");
  checkSyntax("yugabyte insert paren select", sql::Dialect::PostgreSQL, sql::SqlExtension::YugabyteDb,
              "INSERT INTO t (SELECT s, s FROM generate_series(1, 5) s)");
  checkSyntax("yugabyte refresh mv", sql::Dialect::PostgreSQL, sql::SqlExtension::YugabyteDb,
              "REFRESH MATERIALIZED VIEW CONCURRENTLY mv");
  checkSyntax("yugabyte alter index attach partition", sql::Dialect::PostgreSQL, sql::SqlExtension::YugabyteDb,
              "ALTER INDEX p_idx ATTACH PARTITION p1_idx");
  checkSyntax("yugabyte create database locale", sql::Dialect::PostgreSQL, sql::SqlExtension::YugabyteDb,
              "CREATE DATABASE db1 LOCALE 'en_US.UTF-8' TEMPLATE template0");

  // 10. Redshift (Wave 66)
  checkSyntax("redshift alter table properties", sql::Dialect::PostgreSQL, sql::SqlExtension::Redshift,
              "ALTER TABLE t SET TABLE PROPERTIES ('a' = '5')");

  if (gFailures > 0) {
    std::cerr << "Wave 66 test FAILED with " << gFailures << " failure(s).\n";
    return 1;
  }
  std::cout << "Wave 66 test PASSED.\n";
  return 0;
}
