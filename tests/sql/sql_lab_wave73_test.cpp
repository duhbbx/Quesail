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

void checkSyntax(std::string_view name, sql::Dialect dialect, sql::SqlExtension ext,
                 const std::string &query) {
  sql::LanguageOptions options;
  options.extension = ext;
  const auto res = sql::compile(dialect, query, options);
  if (!res->syntaxValid) fail(name, "expected syntaxValid:" + formatDiags(res->diagnostics));
}

} // namespace

int main() {
  // 1. Snowflake (Wave 73)
  checkSyntax("snowflake cross directed join using", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "SELECT * FROM a CROSS DIRECTED JOIN b USING (id)");
  checkSyntax("snowflake timestamp with local time zone", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "SELECT a::TIMESTAMP WITH LOCAL TIME ZONE FROM t");
  checkSyntax("snowflake variant subscript cast", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "SELECT ARRAY_CONSTRUCT('foo')::VARIANT[0]");
  checkSyntax("snowflake union by name", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "SELECT * FROM t1 UNION ALL BY NAME SELECT * FROM t2");
  checkSyntax("snowflake cte without as", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "WITH t (SELECT 1 AS c) SELECT c FROM t");
  checkSyntax("snowflake set variable", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "SET $wh_name = 'test'");
  checkSyntax("snowflake scoped temporary view", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "CREATE OR REPLACE SCOPED TEMPORARY VIEW v AS SELECT 1 AS c");
  checkSyntax("snowflake create table comment", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "CREATE TABLE my_table (a INT) COMMENT = 'some comment'");
  checkSyntax("snowflake alter column set not null", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "ALTER TABLE a ALTER COLUMN my_column SET NOT NULL");
  checkSyntax("snowflake drop constraint cascade", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "ALTER TABLE tbl DROP CONSTRAINT c1 CASCADE");
  checkSyntax("snowflake table alias before", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "SELECT * FROM foo BEFORE(col)");
  checkSyntax("snowflake mod function", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "SELECT MOD(x, y) FROM t");
  checkSyntax("snowflake contextual rename replace", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "SELECT rename, replace FROM t");
  checkSyntax("snowflake split_to_table", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "SELECT value FROM TABLE(SPLIT_TO_TABLE('a.b.c', '.'))");
  checkSyntax("snowflake flatten positional", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "SELECT * FROM tj, TABLE(FLATTEN(j)) b");
  checkSyntax("snowflake table literal tablesample", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "SELECT * FROM TABLE('t1') TABLESAMPLE BERNOULLI (20.3)");

  // 2. BigQuery (Wave 73)
  checkSyntax("bigquery with recursive", sql::Dialect::GoogleSql, sql::SqlExtension::BigQuery,
              "CREATE TEMP TABLE org_tree AS WITH RECURSIVE tree AS (SELECT 1 AS id UNION ALL SELECT id + 1 FROM tree WHERE id < 3) SELECT * FROM tree");
  checkSyntax("bigquery numeric dotted table part", sql::Dialect::GoogleSql, sql::SqlExtension::BigQuery,
              "SELECT * FROM foo.bar.25ab c");
  checkSyntax("bigquery struct colon", sql::Dialect::GoogleSql, sql::SqlExtension::BigQuery,
              "CREATE TABLE db.example_table (col_a struct<struct_col_a:int, struct_col_b:string>)");
  checkSyntax("bigquery tablesample reservoir", sql::Dialect::GoogleSql, sql::SqlExtension::BigQuery,
              "SELECT * FROM t TABLESAMPLE RESERVOIR (100 ROWS) REPEATABLE (10)");
  checkSyntax("bigquery insert without into", sql::Dialect::GoogleSql, sql::SqlExtension::BigQuery,
              "INSERT books (title, author) VALUES ('The Great Gatsby', 'F. Scott Fitzgerald')");
  checkSyntax("bigquery merge insert row", sql::Dialect::GoogleSql, sql::SqlExtension::BigQuery,
              "MERGE dataset.inventory t USING dataset.newarrivals s ON t.product = s.product WHEN NOT MATCHED THEN INSERT ROW");
  checkSyntax("bigquery create table trailing comma", sql::Dialect::GoogleSql, sql::SqlExtension::BigQuery,
              "CREATE TABLE t_table (col1 STRING,)");
  checkSyntax("bigquery create table like", sql::Dialect::GoogleSql, sql::SqlExtension::BigQuery,
              "CREATE TABLE mydataset.newtable LIKE mydataset.sourcetable");
  checkSyntax("bigquery create mv partition cluster", sql::Dialect::GoogleSql, sql::SqlExtension::BigQuery,
              "CREATE MATERIALIZED VIEW mydataset.my_mv PARTITION BY DATE(x) CLUSTER BY y AS SELECT x, y FROM t");
  checkSyntax("bigquery drop all row policies", sql::Dialect::GoogleSql, sql::SqlExtension::BigQuery,
              "DROP ALL ROW POLICIES ON t1");
  checkSyntax("bigquery drop connection if exists", sql::Dialect::GoogleSql, sql::SqlExtension::BigQuery,
              "DROP CONNECTION IF EXISTS foo");

  // 3. H2 (Wave 73)
  checkSyntax("h2 replace 2 args", sql::Dialect::H2, sql::SqlExtension::None,
              "SELECT REPLACE('that is tom', 'i')");
  checkSyntax("h2 extract iso_year and mcs", sql::Dialect::H2, sql::SqlExtension::None,
              "SELECT EXTRACT(ISO_YEAR FROM DATE '2017-01-01'), EXTRACT(MCS FROM TIMESTAMP '2015-01-01 11:22:33.987654321')");
  checkSyntax("h2 least greatest ignore nulls", sql::Dialect::H2, sql::SqlExtension::None,
              "SELECT LEAST(1, NULL, 2) IGNORE NULLS, GREATEST(1, NULL, 2) RESPECT NULLS");
  checkSyntax("h2 listagg within group", sql::Dialect::H2, sql::SqlExtension::None,
              "SELECT LISTAGG(name, ', ') WITHIN GROUP (ORDER BY name) FROM t");
  checkSyntax("h2 cache type next current cols", sql::Dialect::H2, sql::SqlExtension::None,
              "SELECT CACHE, TYPE, NEXT, CURRENT FROM t");
  checkSyntax("h2 comment on table", sql::Dialect::H2, sql::SqlExtension::None,
              "COMMENT ON TABLE mv IS 'comment'");
  checkSyntax("h2 prepare commit", sql::Dialect::H2, sql::SqlExtension::None,
              "PREPARE COMMIT tx1");
  checkSyntax("h2 create spatial index", sql::Dialect::H2, sql::SqlExtension::None,
              "CREATE SPATIAL INDEX p_g_index ON p(g)");
  checkSyntax("h2 create sequence start without with", sql::Dialect::H2, sql::SqlExtension::None,
              "CREATE SEQUENCE seq START 1");
  checkSyntax("h2 alter column set invisible", sql::Dialect::H2, sql::SqlExtension::None,
              "ALTER TABLE test ALTER COLUMN modify_date SET INVISIBLE");
  checkSyntax("h2 declare global temporary table", sql::Dialect::H2, sql::SqlExtension::None,
              "DECLARE GLOBAL TEMPORARY TABLE test(id INT PRIMARY KEY)");

  // 4. Databricks SQL (Wave 73)
  checkSyntax("databricks cte without as", sql::Dialect::SparkSql, sql::SqlExtension::DatabricksSql,
              "WITH x (SELECT 1) SELECT * FROM x");
  checkSyntax("databricks replace table clone", sql::Dialect::SparkSql, sql::SqlExtension::DatabricksSql,
              "REPLACE TABLE target_table SHALLOW CLONE source_table");
  checkSyntax("databricks alter credential", sql::Dialect::SparkSql, sql::SqlExtension::DatabricksSql,
              "ALTER CREDENTIAL c RENAME TO c2");
  checkSyntax("databricks view language yaml", sql::Dialect::SparkSql, sql::SqlExtension::DatabricksSql,
              "CREATE VIEW yaml_metric_view LANGUAGE YAML AS $$metrics: []$$");
  checkSyntax("databricks alter drop row filter", sql::Dialect::SparkSql, sql::SqlExtension::DatabricksSql,
              "ALTER TABLE sales DROP ROW FILTER");
  checkSyntax("databricks any aggregate", sql::Dialect::SparkSql, sql::SqlExtension::DatabricksSql,
              "SELECT ANY(col) FROM VALUES (TRUE), (FALSE) AS tab(col)");
  checkSyntax("databricks nested struct keyword field", sql::Dialect::SparkSql, sql::SqlExtension::DatabricksSql,
              "CREATE TABLE t (col1 STRUCT<outer: STRUCT<inner: STRING>>)");

  // 5. Doris (Wave 73)
  checkSyntax("doris show functions", sql::Dialect::MySQL, sql::SqlExtension::Doris,
              "SHOW FUNCTIONS");
  checkSyntax("doris set character set", sql::Dialect::MySQL, sql::SqlExtension::Doris,
              "SET CHARACTER SET utf8mb4");
  checkSyntax("doris set global transaction", sql::Dialect::MySQL, sql::SqlExtension::Doris,
              "SET GLOBAL TRANSACTION READ ONLY");
  checkSyntax("doris rename user", sql::Dialect::MySQL, sql::SqlExtension::Doris,
              "RENAME USER user_old TO user_new");
  checkSyntax("doris lock tables", sql::Dialect::MySQL, sql::SqlExtension::Doris,
              "LOCK TABLES t1 READ, t1 AS a READ");
  checkSyntax("doris create function begin end", sql::Dialect::MySQL, sql::SqlExtension::Doris,
              "CREATE FUNCTION udf_body(x INT) RETURNS INT BEGIN RETURN x + 1; END");
  checkSyntax("doris alter rename column without to", sql::Dialect::MySQL, sql::SqlExtension::Doris,
              "ALTER TABLE example_table RENAME COLUMN c1 c2");

  // 6. Flink (Wave 73)
  checkSyntax("flink match_recognize optional quantifier", sql::Dialect::Flink, sql::SqlExtension::None,
              "SELECT * FROM Ticker MATCH_RECOGNIZE (PARTITION BY symbol ORDER BY rowtime MEASURES A.price AS price ONE ROW PER MATCH PATTERN (A{1,2} B* C? D+) DEFINE A AS TRUE, B AS TRUE, C AS TRUE, D AS TRUE)");
  checkSyntax("flink alter drop if exists partition", sql::Dialect::Flink, sql::SqlExtension::None,
              "ALTER TABLE my_table DROP IF EXISTS PARTITION (`id` = 1)");
  checkSyntax("flink alter drop primary key", sql::Dialect::Flink, sql::SqlExtension::None,
              "ALTER TABLE my_table DROP PRIMARY KEY");
  checkSyntax("flink type column name", sql::Dialect::Flink, sql::SqlExtension::None,
              "CREATE TABLE complex_table (id INT, type STRING, category STRING) WITH ('connector' = 'datagen')");

  // 7. Trino (Wave 73)
  checkSyntax("trino show create view as select", sql::Dialect::Trino, sql::SqlExtension::None,
              "SHOW CREATE VIEW test AS SELECT orderkey FROM orders");

  // 8. Redshift (Wave 73)
  checkSyntax("redshift temp table hash", sql::Dialect::PostgreSQL, sql::SqlExtension::Redshift,
              "SELECT * FROM #temp_table");
  checkSyntax("redshift create table distkey position", sql::Dialect::PostgreSQL, sql::SqlExtension::Redshift,
              "CREATE TABLE t1 DISTKEY(1) SORTKEY(1, 3) AS SELECT 1 AS a, 2 AS b, 3 AS c");

  if (gFailures > 0) {
    std::cerr << gFailures << " Wave 73 check(s) failed.\n";
    return 1;
  }
  std::cout << "Wave 73 regression checks passed.\n";
  return 0;
}
