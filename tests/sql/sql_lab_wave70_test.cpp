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
  // 1. H2 (Wave 70)
  checkSyntax("h2 multi-tuple values row source", sql::Dialect::H2, sql::SqlExtension::None,
              "SELECT ARRAY_AGG(ID) OVER (ORDER BY V NULLS LAST RANGE BETWEEN UNBOUNDED PRECEDING AND 1 PRECEDING) A, ID, V FROM VALUES (1, 1), (2, NULL), (3, 2) T(ID, V)");
  checkSyntax("h2 contextual first/last/sequence", sql::Dialect::H2, sql::SqlExtension::None,
              "SELECT FIRST_VALUE(v) OVER (ORDER BY id) FIRST, LAST_VALUE(v) OVER (ORDER BY id) LAST FROM sequence");
  checkSyntax("h2 extract ns/us/ms", sql::Dialect::H2, sql::SqlExtension::None,
              "SELECT EXTRACT(NS FROM TIMESTAMP '2015-01-01 11:22:33.987654321'), EXTRACT(MS FROM TIME '10:00:00.123')");

  // 2. Snowflake (Wave 70)
  checkSyntax("snowflake string literal collate", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "CREATE TABLE my_table (a TEXT COLLATE 'de_DE')");
  checkSyntax("snowflake row access policy without with", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "CREATE TABLE t (c INT) ROW ACCESS POLICY p ON (c)");
  checkSyntax("snowflake constraint match partial", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "CREATE OR REPLACE TABLE T3 (C3 STRING, CONSTRAINT CNAME FOREIGN KEY(C3) REFERENCES T2(C2) MATCH PARTIAL ON UPDATE SET NULL)");
  checkSyntax("snowflake constraint comment", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "CREATE OR REPLACE TABLE T2 (C2 STRING, CONSTRAINT BNAME PRIMARY KEY(C2) COMMENT 'PK')");
  checkSyntax("snowflake distinct window aggregate", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "SELECT MIN_BY(DISTINCT v, -ts, 2) OVER () FROM (SELECT 'old' AS v, 1 AS ts) AS t");

  // 3. Doris (Wave 70)
  checkSyntax("doris bare varchar column", sql::Dialect::MySQL, sql::SqlExtension::Doris,
              "CREATE TABLE pt (col1 VARCHAR COMMENT 'c')");
  checkSyntax("doris partition by list", sql::Dialect::MySQL, sql::SqlExtension::Doris,
              "CREATE TABLE t9 (c1 INT, c2 DATE NOT NULL) DUPLICATE KEY(c1) PARTITION BY LIST(c2) (PARTITION p1 VALUES IN (('2020-01-01'))) DISTRIBUTED BY RANDOM");
  checkSyntax("doris alter modify column comment", sql::Dialect::MySQL, sql::SqlExtension::Doris,
              "ALTER TABLE t MODIFY COLUMN c COMMENT 'owner''s note'");
  checkSyntax("doris nested struct double angle", sql::Dialect::MySQL, sql::SqlExtension::Doris,
              "CREATE TABLE t (id INT, s STRUCT<a: INT, b: STRUCT<c: STRING>>)");
  checkSyntax("doris nested array and map double angle", sql::Dialect::MySQL, sql::SqlExtension::Doris,
              "CREATE TABLE t (id INT, a ARRAY<ARRAY<INT>>, m MAP<STRING, ARRAY<INT>>)");
  checkSyntax("doris nested struct array triple angle", sql::Dialect::MySQL, sql::SqlExtension::Doris,
              "CREATE TABLE t (id INT, s STRUCT<a: INT, b: STRUCT<c: ARRAY<STRING>>>)");
  checkSyntax("spark nested struct and map double angle", sql::Dialect::SparkSql, sql::SqlExtension::None,
              "CREATE TABLE t (id INT, s STRUCT<a: INT, b: ARRAY<STRING>>, m MAP<STRING, ARRAY<INT>>)");
  checkSyntax("hive nested map array struct triple angle", sql::Dialect::SparkSql, sql::SqlExtension::Hive,
              "CREATE TABLE t (id INT, m MAP<STRING, ARRAY<STRUCT<x: INT>>>)");
  checkSyntax("doris aes_encrypt key modifier", sql::Dialect::MySQL, sql::SqlExtension::Doris,
              "SELECT HEX(AES_ENCRYPT('Doris is Great', KEY my_key))");
  checkSyntax("doris not match_all", sql::Dialect::MySQL, sql::SqlExtension::Doris,
              "SELECT * FROM t WHERE c NOT MATCH_ALL 'word1 word2'");
  checkSyntax("doris match_regexp", sql::Dialect::MySQL, sql::SqlExtension::Doris,
              "SELECT * FROM t WHERE c MATCH_REGEXP ('word1 word2')");

  // 4. Databricks SQL (Wave 70)
  checkSyntax("databricks variant colon bracket", sql::Dialect::SparkSql, sql::SqlExtension::DatabricksSql,
              "SELECT c1:['price'] FROM VALUES ('{\"price\": 5}') AS T(c1)");
  checkSyntax("databricks insert replace using", sql::Dialect::SparkSql, sql::SqlExtension::DatabricksSql,
              "INSERT INTO target REPLACE USING (c1, c2) SELECT c1, c2 FROM source");
  checkSyntax("databricks alter table drop feature", sql::Dialect::SparkSql, sql::SqlExtension::DatabricksSql,
              "ALTER TABLE my_table DROP FEATURE deletionVectors TRUNCATE HISTORY");
  checkSyntax("databricks constraint rely not enforced", sql::Dialect::SparkSql, sql::SqlExtension::DatabricksSql,
              "ALTER TABLE t ADD CONSTRAINT pk2 PRIMARY KEY (id) RELY NOT ENFORCED");
  checkSyntax("databricks derived match_recognize", sql::Dialect::SparkSql, sql::SqlExtension::DatabricksSql,
              "SELECT * FROM (SELECT x, y FROM a WHERE y > 1) AS s MATCH_RECOGNIZE (PARTITION BY x ORDER BY y MEASURES COUNT(*) AS n PATTERN (A+) DEFINE A AS y > 0) m");

  // 5. BigQuery (Wave 70)
  checkSyntax("bigquery gap_fill order by time", sql::Dialect::GoogleSql, sql::SqlExtension::BigQuery,
              "SELECT * FROM GAP_FILL(TABLE device_data, ts_column => 'time', bucket_width => INTERVAL '1' MINUTE) ORDER BY time");
  checkSyntax("bigquery alter view set options", sql::Dialect::GoogleSql, sql::SqlExtension::BigQuery,
              "ALTER VIEW mydataset.myview SET OPTIONS (description='v')");
  checkSyntax("bigquery percentile_cont respect nulls", sql::Dialect::GoogleSql, sql::SqlExtension::BigQuery,
              "SELECT PERCENTILE_CONT(x, 0.5 RESPECT NULLS) OVER () FROM (SELECT 1 AS x)");

  // 6. Flink (Wave 70)
  checkSyntax("flink derived table column aliases", sql::Dialect::Flink, sql::SqlExtension::None,
              "SELECT DISTINCT order_id, price FROM (VALUES (1, 2.0), (2, 3.1)) AS t (order_id, price)");

  // 7. Trino (Wave 70)
  checkSyntax("trino contextual schema", sql::Dialect::Trino, sql::SqlExtension::None,
              "CREATE OR REPLACE MATERIALIZED VIEW catalog.schema.matview COMMENT 'm' WITH (partitioned_by = ARRAY['dateint']) AS SELECT 1");
  checkSyntax("trino show create schema if not exists", sql::Dialect::Trino, sql::SqlExtension::None,
              "SHOW CREATE SCHEMA IF NOT EXISTS traffic");
  checkSyntax("trino tablesample after alias", sql::Dialect::Trino, sql::SqlExtension::None,
              "SELECT o.*, i.* FROM orders o TABLESAMPLE SYSTEM (10) JOIN lineitem i TABLESAMPLE BERNOULLI (40) ON o.orderkey = i.orderkey");

  // 8. Redshift (Wave 70)
  checkSyntax("redshift approximate count distinct", sql::Dialect::PostgreSQL, sql::SqlExtension::Redshift,
              "SELECT APPROXIMATE COUNT(DISTINCT y) FROM t");

  if (gFailures > 0) {
    std::cerr << gFailures << " Wave 70 check(s) failed.\n";
    return 1;
  }
  std::cout << "Wave 70 regression checks passed.\n";
  return 0;
}
