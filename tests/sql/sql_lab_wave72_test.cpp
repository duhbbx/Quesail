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

void checkOk(std::string_view name, sql::Dialect dialect, sql::SqlExtension ext,
             const std::string &query) {
  sql::LanguageOptions options;
  options.extension = ext;
  const auto res = sql::compile(dialect, query, options);
  if (!res->ok()) fail(name, "expected ok:" + formatDiags(res->diagnostics));
}

} // namespace

int main() {
  // 1. Snowflake (Wave 72)
  checkSyntax("snowflake rlike and insert funcs", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "SELECT RLIKE(a, b, 'i'), INSERT(a, 0, 0, 'b') FROM t");
  checkSyntax("snowflake concat and modulo", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "SELECT 1 || 2, 10 % 3");
  checkSyntax("snowflake connect_by_root", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "SELECT CONNECT_BY_ROOT name AS root_name FROM t");
  checkSyntax("snowflake nth_value from last", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "SELECT NTH_VALUE(x, 2) FROM LAST IGNORE NULLS OVER (ORDER BY id) FROM t");
  checkSyntax("snowflake natural directed join using", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "SELECT * FROM a NATURAL LEFT OUTER DIRECTED JOIN b USING (id)");
  checkSyntax("snowflake percentile_cont over", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "SELECT PERCENTILE_CONT(0.5) WITHIN GROUP (ORDER BY x) OVER () FROM t");
  checkSyntax("snowflake drop foreign key restrict", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "ALTER TABLE tbl DROP FOREIGN KEY k1 RESTRICT");
  checkSyntax("snowflake truncate if exists", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "TRUNCATE TABLE IF EXISTS my_table");
  checkSyntax("snowflake create table ignore grants", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "CREATE OR REPLACE TABLE t (a INT) IGNORE GRANTS AS SELECT 1 AS a");
  checkSyntax("snowflake contextual include exclude nulls", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "SELECT 0 AS include, 0 AS exclude, 0 AS nulls");

  // 2. BigQuery (Wave 72)
  checkSyntax("bigquery round 3 args", sql::Dialect::GoogleSql, sql::SqlExtension::BigQuery,
              "SELECT ROUND(NUMERIC '2.25', 1, 'ROUND_HALF_EVEN') AS value");
  checkSyntax("bigquery select distinct as struct", sql::Dialect::GoogleSql, sql::SqlExtension::BigQuery,
              "SELECT DISTINCT AS STRUCT n AS a, 2 AS b FROM UNNEST([1, 1]) AS n");
  checkSyntax("bigquery hyphenated table path", sql::Dialect::GoogleSql, sql::SqlExtension::BigQuery,
              "SELECT * FROM project-a.dataset-b.table-c JOIN a-1a.b.c USING (id)");
  checkSyntax("bigquery unpivot numeric labels", sql::Dialect::GoogleSql, sql::SqlExtension::BigQuery,
              "SELECT * FROM Produce UNPIVOT(sales FOR quarter IN (Q1 AS 1, Q2 AS 2))");
  checkSyntax("bigquery inner union", sql::Dialect::GoogleSql, sql::SqlExtension::BigQuery,
              "SELECT 1 AS foo INNER UNION ALL SELECT 3 AS foo");
  checkSyntax("bigquery extract at time zone", sql::Dialect::GoogleSql, sql::SqlExtension::BigQuery,
              "SELECT EXTRACT(HOUR FROM CURRENT_TIMESTAMP() AT TIME ZONE 'UTC')");
  checkSyntax("bigquery create or replace view options", sql::Dialect::GoogleSql, sql::SqlExtension::BigQuery,
              "CREATE OR REPLACE VIEW foo (x OPTIONS (description = 'x')) OPTIONS (description = 'v') AS (SELECT x FROM bar)");
  checkSyntax("bigquery alter table drop pk if exists", sql::Dialect::GoogleSql, sql::SqlExtension::BigQuery,
              "ALTER TABLE example_dataset.example_table DROP PRIMARY KEY IF EXISTS");
  checkSyntax("bigquery alter table set options", sql::Dialect::GoogleSql, sql::SqlExtension::BigQuery,
              "ALTER TABLE mydataset.mytable SET OPTIONS (expiration_timestamp = NULL)");
  checkSyntax("bigquery truncate where", sql::Dialect::GoogleSql, sql::SqlExtension::BigQuery,
              "TRUNCATE TABLE foo WHERE bar > 3");

  // 3. H2 (Wave 72)
  checkSyntax("h2 nth_value from last", sql::Dialect::H2, sql::SqlExtension::None,
              "SELECT NTH_VALUE(V, 2) FROM LAST OVER (ORDER BY ID) FROM TEST");
  checkSyntax("h2 extended simple case is", sql::Dialect::H2, sql::SqlExtension::None,
              "SELECT CASE S WHEN IS NULL THEN 1 WHEN LIKE '%b' THEN 2 WHEN IN ('x', 'f') THEN 3 ELSE 4 END FROM T");
  checkSyntax("h2 escape string", sql::Dialect::H2, sql::SqlExtension::None,
              "SELECT E'test\\\\test'");
  checkSyntax("h2 long and size literal suffixes", sql::Dialect::H2, sql::SqlExtension::None,
              "SELECT 1000L / 10");
  checkSyntax("h2 delete limit", sql::Dialect::H2, sql::SqlExtension::None,
              "DELETE FROM test LIMIT 1");
  checkSyntax("h2 regex operators", sql::Dialect::H2, sql::SqlExtension::None,
              "SELECT 'Hello' ~ 'He.*', 'Hello' ~* 'he.*', 'Hello' !~* 'Ho.*'");
  checkSyntax("h2 empty row is null", sql::Dialect::H2, sql::SqlExtension::None,
              "SELECT () IS NULL, NOT () IS NOT NULL");
  checkSyntax("h2 unique nulls all distinct", sql::Dialect::H2, sql::SqlExtension::None,
              "SELECT UNIQUE NULLS ALL DISTINCT (SELECT A, B FROM TEST)");
  checkSyntax("h2 scalar from values", sql::Dialect::H2, sql::SqlExtension::None,
              "EXPLAIN SELECT * FROM VALUES 1, 2");
  checkSyntax("h2 derived table column aliases", sql::Dialect::H2, sql::SqlExtension::None,
              "SELECT * FROM TEST AS T(A, B)");
  checkSyntax("h2 execute immediate", sql::Dialect::H2, sql::SqlExtension::None,
              "EXECUTE IMMEDIATE 'SELECT 1'");
  checkSyntax("h2 alter view recompile", sql::Dialect::H2, sql::SqlExtension::None,
              "ALTER VIEW IF EXISTS v RECOMPILE");
  checkSyntax("h2 drop index trailing if exists", sql::Dialect::H2, sql::SqlExtension::None,
              "DROP INDEX idx_a IF EXISTS");
  checkSyntax("h2 parenthesized table subquery", sql::Dialect::H2, sql::SqlExtension::None,
              "SELECT (TABLE TEST FETCH FIRST ROW ONLY) \"ROW\"");

  // 4. Databricks SQL (Wave 72)
  checkSyntax("databricks pipeline dollar brace param", sql::Dialect::SparkSql, sql::SqlExtension::DatabricksSql,
              "SELECT * FROM ${source_catalog}.silver.payments WHERE customer_id = :customer_id");
  checkSyntax("databricks dollar quoted python udf", sql::Dialect::SparkSql, sql::SqlExtension::DatabricksSql,
              "CREATE FUNCTION add_one(x INT) RETURNS INT LANGUAGE PYTHON AS $$def add_one(x): return x+1$$");
  checkSyntax("databricks pipe operator", sql::Dialect::SparkSql, sql::SqlExtension::DatabricksSql,
              "SELECT k, yr, v FROM sales |> TABLESAMPLE (10 PERCENT)");
  checkSyntax("databricks refresh mv async", sql::Dialect::SparkSql, sql::SqlExtension::DatabricksSql,
              "REFRESH MATERIALIZED VIEW v ASYNC");
  checkSyntax("databricks restore without table keyword", sql::Dialect::SparkSql, sql::SqlExtension::DatabricksSql,
              "RESTORE employee TO VERSION AS OF 1");
  checkSyntax("databricks drop column if exists", sql::Dialect::SparkSql, sql::SqlExtension::DatabricksSql,
              "ALTER TABLE rocks DROP COLUMN IF EXISTS rock, loc");
  checkSyntax("databricks left right column names", sql::Dialect::SparkSql, sql::SqlExtension::DatabricksSql,
              "SELECT left, right FROM my_table");
  checkSyntax("databricks backtick parameter", sql::Dialect::SparkSql, sql::SqlExtension::DatabricksSql,
              "SELECT :`my param` FROM t");

  // 5. Doris (Wave 72)
  checkOk("doris size literal suffixes", sql::Dialect::MySQL, sql::SqlExtension::Doris,
          "ALTER DATABASE example_db SET DATA QUOTA 1GB");
  checkSyntax("doris full outer join", sql::Dialect::MySQL, sql::SqlExtension::Doris,
              "SELECT * FROM a FULL OUTER JOIN b ON a.id = b.id");
  checkSyntax("doris qualify clause", sql::Dialect::MySQL, sql::SqlExtension::Doris,
              "SELECT a FROM t QUALIFY ROW_NUMBER() OVER (ORDER BY a) = 1");
  checkSyntax("doris distinct window aggregate", sql::Dialect::MySQL, sql::SqlExtension::Doris,
              "SELECT COUNT(DISTINCT order_id) OVER (PARTITION BY user_id) FROM t_order");
  checkSyntax("doris desc function", sql::Dialect::MySQL, sql::SqlExtension::Doris,
              "DESC FUNCTION my_db.my_func()");
  checkSyntax("doris backup global snapshot", sql::Dialect::MySQL, sql::SqlExtension::Doris,
              "BACKUP GLOBAL SNAPSHOT s1 TO example_repo");
  checkSyntax("doris alter colocate group", sql::Dialect::MySQL, sql::SqlExtension::Doris,
              "ALTER COLOCATE GROUP example_db.bar SET (\"replication_num\"=\"1\")");
  checkSyntax("doris type column identifier", sql::Dialect::MySQL, sql::SqlExtension::Doris,
              "SELECT type, AVG(price) FROM tb_book GROUP BY type");
  checkSyntax("doris update from", sql::Dialect::MySQL, sql::SqlExtension::Doris,
              "UPDATE t1 SET t1.c1 = t2.c1 FROM t2 WHERE t1.id = t2.id");
  checkSyntax("doris explain table", sql::Dialect::MySQL, sql::SqlExtension::Doris,
              "EXPLAIN t_order");

  // 6. Flink (Wave 72)
  checkSyntax("flink timestamp with local time zone", sql::Dialect::Flink, sql::SqlExtension::None,
              "CREATE TABLE t (ts TIMESTAMP(3) WITH LOCAL TIME ZONE, ntz TIMESTAMP(3) WITHOUT TIME ZONE) WITH ('connector' = 'datagen')");
  checkSyntax("flink insert overwrite without into", sql::Dialect::Flink, sql::SqlExtension::None,
              "INSERT OVERWRITE country_page_view SELECT user_id, cnt FROM page_view_source");
  checkSyntax("flink replace table", sql::Dialect::Flink, sql::SqlExtension::None,
              "REPLACE TABLE my_rtas_table (extra_desc STRING) WITH ('connector' = 'kafka') AS SELECT id FROM src");
  checkSyntax("flink create or alter materialized table", sql::Dialect::Flink, sql::SqlExtension::None,
              "CREATE OR ALTER MATERIALIZED TABLE mt (id BIGINT) WITH ('connector' = 'kafka') AS SELECT id FROM src");
  checkSyntax("flink row constructor", sql::Dialect::Flink, sql::SqlExtension::None,
              "INSERT INTO hbase_table SELECT st.id, ROW(id, name, age) AS baseInfo FROM sourceTable st");
  checkSyntax("flink ctas with without columns", sql::Dialect::Flink, sql::SqlExtension::None,
              "CREATE TABLE my_ctas_table WITH ('connector' = 'kafka') AS SELECT id FROM source_table");

  // 7. Trino (Wave 72)
  checkSyntax("trino without time zone", sql::Dialect::Trino, sql::SqlExtension::None,
              "SELECT CAST(DATE '2024-01-30' AS TIMESTAMP(6) WITHOUT TIME ZONE)");
  checkSyntax("trino at time zone interval", sql::Dialect::Trino, sql::SqlExtension::None,
              "SELECT ts AT TIME ZONE INTERVAL '8:00' HOUR TO MINUTE FROM t1");
  checkSyntax("trino comment column name", sql::Dialect::Trino, sql::SqlExtension::None,
              "INSERT INTO nation (nationkey, name, regionkey, comment) VALUES (26, 'POLAND', 3, 'no comment')");
  checkSyntax("trino alter table drop not null", sql::Dialect::Trino, sql::SqlExtension::None,
              "ALTER TABLE users ALTER COLUMN id DROP NOT NULL");
  checkSyntax("trino alter table add column if not exists", sql::Dialect::Trino, sql::SqlExtension::None,
              "ALTER TABLE IF EXISTS users ADD COLUMN IF NOT EXISTS zip varchar");

  // 8. Redshift (Wave 72)
  checkSyntax("redshift regex operator", sql::Dialect::PostgreSQL, sql::SqlExtension::Redshift,
              "SELECT name FROM customers WHERE name ~ '^[A-Za-z]'");
  checkSyntax("redshift create table identity", sql::Dialect::PostgreSQL, sql::SqlExtension::Redshift,
              "CREATE TABLE t (c BIGINT IDENTITY(0, 1))");
  checkSyntax("redshift create table diststyle auto", sql::Dialect::PostgreSQL, sql::SqlExtension::Redshift,
              "CREATE TABLE sales (salesid INTEGER NOT NULL) DISTKEY(listid) DISTSTYLE AUTO");

  if (gFailures > 0) {
    std::cerr << gFailures << " Wave 72 check(s) failed.\n";
    return 1;
  }
  std::cout << "Wave 72 regression checks passed.\n";
  return 0;
}
