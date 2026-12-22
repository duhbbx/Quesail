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
  // 1. Snowflake (Wave 65)
  checkSyntax("snowflake drop replication group", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "DROP REPLICATION GROUP rg1");
  checkSyntax("snowflake view change tracking", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "CREATE VIEW v (c) CHANGE_TRACKING=TRUE AS SELECT 1 AS c");
  checkSyntax("snowflake table on commit", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "CREATE TEMPORARY TABLE dst ON COMMIT PRESERVE ROWS CLONE src");
  checkSyntax("snowflake alter table swap with", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "ALTER TABLE a SWAP WITH b");
  checkSyntax("snowflake alter table cluster by", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "ALTER TABLE t CLUSTER BY (c1, c2)");
  checkSyntax("snowflake alter dynamic table policy", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "ALTER DYNAMIC TABLE dt1 ADD ROW ACCESS POLICY p1 ON (c1)");
  checkSyntax("snowflake merge update all by name", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "MERGE INTO t USING s ON t.id = s.id WHEN MATCHED THEN UPDATE ALL BY NAME WHEN NOT MATCHED THEN INSERT ALL BY NAME");
  checkSyntax("snowflake parenthesized join alias", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "SELECT * FROM (a b) c");

  // 2. H2 (Wave 65)
  checkSyntax("h2 unparenthesized values", sql::Dialect::H2, sql::SqlExtension::None,
              "SELECT C1 FROM (VALUES 1, 2, 3) T ORDER BY 1");
  checkSyntax("h2 star except qualified", sql::Dialect::H2, sql::SqlExtension::None,
              "SELECT * EXCEPT (T1.A, T2.D) FROM TEST1 T1, TEST2 T2");
  checkSyntax("h2 between symmetric", sql::Dialect::H2, sql::SqlExtension::None,
              "SELECT 2 BETWEEN SYMMETRIC 3 AND 1 FROM TEST");
  checkSyntax("h2 json literal field", sql::Dialect::H2, sql::SqlExtension::None,
              R"(SELECT JSON '{"a": 4}'."a")");
  checkSyntax("h2 group_concat", sql::Dialect::H2, sql::SqlExtension::None,
              "SELECT GROUP_CONCAT(ID ORDER BY ID) FROM TEST");
  checkSyntax("h2 explain plan for", sql::Dialect::H2, sql::SqlExtension::None,
              "EXPLAIN PLAN FOR SELECT 1");
  checkSyntax("h2 call next value for", sql::Dialect::H2, sql::SqlExtension::None,
              "CALL NEXT VALUE FOR SEQ1");
  checkSyntax("h2 joined group alias", sql::Dialect::H2, sql::SqlExtension::None,
              "SELECT X.* FROM (A LEFT OUTER JOIN B ON B.ID = A.ID) X");

  // 3. BigQuery (Wave 65)
  checkSyntax("bigquery is distinct from", sql::Dialect::GoogleSql, sql::SqlExtension::BigQuery,
              "SELECT 1 IS DISTINCT FROM NULL");
  checkSyntax("bigquery create or replace table", sql::Dialect::GoogleSql, sql::SqlExtension::BigQuery,
              "CREATE OR REPLACE TABLE dw.daily_sales AS SELECT 1 AS a");
  checkSyntax("bigquery merge by source", sql::Dialect::GoogleSql, sql::SqlExtension::BigQuery,
              "MERGE t USING s ON t.id = s.id WHEN NOT MATCHED BY SOURCE THEN DELETE");
  checkSyntax("bigquery extract week weekday", sql::Dialect::GoogleSql, sql::SqlExtension::BigQuery,
              "SELECT EXTRACT(WEEK(THURSDAY) FROM d) FROM t");
  checkSyntax("bigquery extract isoweek", sql::Dialect::GoogleSql, sql::SqlExtension::BigQuery,
              "SELECT EXTRACT(ISOWEEK FROM DATE '2017-01-01')");
  checkSyntax("bigquery string_agg limit", sql::Dialect::GoogleSql, sql::SqlExtension::BigQuery,
              R"(SELECT STRING_AGG(x, ', ' LIMIT 5) FROM t)");
  checkSyntax("bigquery cast format at time zone", sql::Dialect::GoogleSql, sql::SqlExtension::BigQuery,
              "SELECT CAST(ts AS STRING FORMAT ('YYYY-MM-DD') AT TIME ZONE 'UTC') FROM t");
  checkSyntax("bigquery postfix subscript and field", sql::Dialect::GoogleSql, sql::SqlExtension::BigQuery,
              "SELECT fn(a).b, arr[0].c FROM t");
  checkSyntax("bigquery begin script", sql::Dialect::GoogleSql, sql::SqlExtension::BigQuery,
              "BEGIN DECLARE y INT64; SET y = 1; SELECT y; END");
  checkSyntax("bigquery tvf named args", sql::Dialect::GoogleSql, sql::SqlExtension::BigQuery,
              "SELECT * FROM mydataset.mytvf(input_table => TABLE mydataset.mytable)");

  // 4. StarRocks (Wave 65)
  checkSyntax("starrocks map subscript", sql::Dialect::MySQL, sql::SqlExtension::StarRocks,
              "SELECT MAP{'a': 1, 'b': 2}['a'] AS x");
  checkSyntax("starrocks bare unnest", sql::Dialect::MySQL, sql::SqlExtension::StarRocks,
              "SELECT id, t.col FROM tbl, UNNEST(scores) AS t(col)");
  checkSyntax("starrocks lateral unnest", sql::Dialect::MySQL, sql::SqlExtension::StarRocks,
              "SELECT id, t.col FROM tbl CROSS JOIN LATERAL UNNEST(scores) AS t(col)");
  checkSyntax("starrocks left semi join", sql::Dialect::MySQL, sql::SqlExtension::StarRocks,
              "SELECT t1.id FROM t1 LEFT SEMI JOIN t2 ON t1.id = t2.id");
  checkSyntax("starrocks delete sqlblacklist", sql::Dialect::MySQL, sql::SqlExtension::StarRocks,
              "DELETE SQLBLACKLIST 3, 4");
  checkSyntax("starrocks refresh dictionary", sql::Dialect::MySQL, sql::SqlExtension::StarRocks,
              "REFRESH DICTIONARY dict_obj");
  checkSyntax("starrocks mv refresh deferred", sql::Dialect::MySQL, sql::SqlExtension::StarRocks,
              "CREATE MATERIALIZED VIEW mv REFRESH DEFERRED AS SELECT 1");
  checkSyntax("starrocks view security none", sql::Dialect::MySQL, sql::SqlExtension::StarRocks,
              "CREATE VIEW foo (c1) SECURITY NONE AS SELECT bar_col1 FROM bar");
  checkSyntax("starrocks partition range start end", sql::Dialect::MySQL, sql::SqlExtension::StarRocks,
              "CREATE TABLE t (col1 DATE) PARTITION BY RANGE (col1) (START ('2024-01-01') END ('2024-02-01') EVERY (INTERVAL 1 DAY))");

  // 5. Databricks SQL (Wave 65)
  checkSyntax("databricks comment on volume", sql::Dialect::SparkSql, sql::SqlExtension::DatabricksSql,
              "COMMENT ON VOLUME my_volume IS 'Huge volume'");
  checkSyntax("databricks overlay", sql::Dialect::SparkSql, sql::SqlExtension::DatabricksSql,
              "SELECT OVERLAY('Spark SQL' PLACING 'CORE' FROM 7)");
  checkSyntax("databricks struct collate comment", sql::Dialect::SparkSql, sql::SqlExtension::DatabricksSql,
              "CREATE TABLE t (s STRUCT<a: STRING NOT NULL COLLATE UTF8_LCASE COMMENT 'c'>)");
  checkSyntax("databricks star except", sql::Dialect::SparkSql, sql::SqlExtension::DatabricksSql,
              "SELECT * EXCEPT (pos) FROM t");
  checkSyntax("databricks insert replace on", sql::Dialect::SparkSql, sql::SqlExtension::DatabricksSql,
              "INSERT INTO t REPLACE ON t.x = s.x (SELECT * FROM s)");
  checkSyntax("databricks view with metrics", sql::Dialect::SparkSql, sql::SqlExtension::DatabricksSql,
              "CREATE VIEW metrics_view WITH METRICS AS SELECT date FROM events");
  checkSyntax("databricks create procedure", sql::Dialect::SparkSql, sql::SqlExtension::DatabricksSql,
              "CREATE PROCEDURE greeting(IN mode STRING) LANGUAGE SQL AS BEGIN SELECT 1; END");

  // 6. Trino (Wave 65)
  checkSyntax("trino listagg on overflow", sql::Dialect::Trino, sql::SqlExtension::None,
              "SELECT LISTAGG(col, '; ' ON OVERFLOW TRUNCATE '...' WITHOUT COUNT) WITHIN GROUP (ORDER BY col ASC) FROM tbl");
  checkSyntax("trino listagg distinct within group", sql::Dialect::Trino, sql::SqlExtension::None,
              "SELECT LISTAGG(DISTINCT col, ',') WITHIN GROUP (ORDER BY col ASC) FROM tbl");
  checkSyntax("trino arrow lambda", sql::Dialect::Trino, sql::SqlExtension::None,
              "SELECT ARRAY_FIRST(ARRAY['a', 'b'], x -> x = 'b') FROM tbl");
  checkSyntax("trino alter table set authorization", sql::Dialect::Trino, sql::SqlExtension::None,
              "ALTER TABLE people SET AUTHORIZATION ROLE PUBLIC");
  checkSyntax("trino fetch with ties no order", sql::Dialect::Trino, sql::SqlExtension::None,
              "SELECT * FROM table1 FETCH FIRST 2 ROWS WITH TIES");
  checkSyntax("trino set session authorization", sql::Dialect::Trino, sql::SqlExtension::None,
              "SET SESSION AUTHORIZATION 'John'");
  checkSyntax("trino at time zone", sql::Dialect::Trino, sql::SqlExtension::None,
              "SELECT ts AT TIME ZONE 'America/New_York' FROM t1");
  checkSyntax("trino rename column if exists", sql::Dialect::Trino, sql::SqlExtension::None,
              "ALTER TABLE foo.t RENAME COLUMN IF EXISTS a TO b");
  checkSyntax("trino analyze", sql::Dialect::Trino, sql::SqlExtension::None,
              "ANALYZE foo");

  // 7. Doris (Wave 65)
  checkSyntax("doris drop tablespace", sql::Dialect::MySQL, sql::SqlExtension::Doris,
              "DROP TABLESPACE ts1");
  checkSyntax("doris analyze table", sql::Dialect::MySQL, sql::SqlExtension::Doris,
              "ANALYZE TABLE tbl(c1, c2)");
  checkSyntax("doris refresh mv partition", sql::Dialect::MySQL, sql::SqlExtension::Doris,
              "REFRESH MATERIALIZED VIEW db.mv PARTITION (p1, p2)");
  checkSyntax("doris show analyze", sql::Dialect::MySQL, sql::SqlExtension::Doris,
              "SHOW ANALYZE test1");
  checkSyntax("doris array lambda", sql::Dialect::MySQL, sql::SqlExtension::Doris,
              "SELECT ARRAY_SUM(x -> x * x, ARRAY(2, 3))");
  checkSyntax("doris group_concat distinct order", sql::Dialect::MySQL, sql::SqlExtension::Doris,
              "SELECT GROUP_CONCAT(DISTINCT x, '|' ORDER BY x DESC) FROM t");
  checkSyntax("doris create database properties", sql::Dialect::MySQL, sql::SqlExtension::Doris,
              "CREATE DATABASE IF NOT EXISTS db_test PROPERTIES ('storage_vault_name' = 'v1')");

  // 8. Flink (Wave 65)
  checkSyntax("flink array and map brackets", sql::Dialect::Flink, sql::SqlExtension::None,
              "SELECT ARRAY['shirt', 'pants'], MAP['a', 1, 'b', 2]");
  checkSyntax("flink floor to unit", sql::Dialect::Flink, sql::SqlExtension::None,
              "SELECT FLOOR(event_time TO SECOND) FROM t");
  checkSyntax("flink temporal join", sql::Dialect::Flink, sql::SqlExtension::None,
              "SELECT o.id FROM orders AS o JOIN products FOR SYSTEM_TIME AS OF o.proc_time AS p ON o.pid = p.id");
  checkSyntax("flink execute insert partition", sql::Dialect::Flink, sql::SqlExtension::None,
              "EXECUTE INSERT INTO cpv PARTITION (country = 'China') SELECT user_id FROM src");
  checkSyntax("flink alter table set", sql::Dialect::Flink, sql::SqlExtension::None,
              "ALTER TABLE t1 SET ('key1' = 'value1')");
  checkSyntax("flink alter table drop parens", sql::Dialect::Flink, sql::SqlExtension::None,
              "ALTER TABLE my_table DROP (col1, col2)");
  checkSyntax("flink alter table rename no column", sql::Dialect::Flink, sql::SqlExtension::None,
              "ALTER TABLE my_table RENAME a.x TO a.y");
  checkSyntax("flink alter view", sql::Dialect::Flink, sql::SqlExtension::None,
              "ALTER VIEW my_view RENAME TO new_view");

  // 9. YugabyteDB (Wave 65)
  checkSyntax("yugabyte alter column set statistics", sql::Dialect::PostgreSQL, sql::SqlExtension::YugabyteDb,
              "ALTER TABLE r ALTER COLUMN e SET STATISTICS 10000");
  checkSyntax("yugabyte attach partition", sql::Dialect::PostgreSQL, sql::SqlExtension::YugabyteDb,
              "ALTER TABLE p ATTACH PARTITION p2 FOR VALUES FROM (51) TO (1000)");
  checkSyntax("yugabyte alter schema owner", sql::Dialect::PostgreSQL, sql::SqlExtension::YugabyteDb,
              "ALTER SCHEMA s2 OWNER TO user2");
  checkSyntax("yugabyte create table colocation", sql::Dialect::PostgreSQL, sql::SqlExtension::YugabyteDb,
              "CREATE TABLE t1 (a INT PRIMARY KEY) WITH (COLOCATION = false)");
  checkSyntax("yugabyte create table partition by list", sql::Dialect::PostgreSQL, sql::SqlExtension::YugabyteDb,
              "CREATE TABLE boolpart (a bool) PARTITION BY LIST (a)");
  checkSyntax("yugabyte alter column type collate", sql::Dialect::PostgreSQL, sql::SqlExtension::YugabyteDb,
              "ALTER TABLE tab1 ALTER COLUMN id SET DATA TYPE varchar(5) COLLATE \"en-US-x-icu\"");
  checkSyntax("yugabyte drop database with force", sql::Dialect::PostgreSQL, sql::SqlExtension::YugabyteDb,
              "DROP DATABASE IF EXISTS db1 WITH (FORCE)");
  checkSyntax("yugabyte create mv tablespace", sql::Dialect::PostgreSQL, sql::SqlExtension::YugabyteDb,
              "CREATE MATERIALIZED VIEW m TABLESPACE tsp2 AS SELECT * FROM t1");

  // 10. Redshift (Wave 65)
  checkSyntax("redshift refresh mv", sql::Dialect::PostgreSQL, sql::SqlExtension::Redshift,
              "REFRESH MATERIALIZED VIEW dw.mv_events_daily");
  checkSyntax("redshift create mv auto refresh", sql::Dialect::PostgreSQL, sql::SqlExtension::Redshift,
              "CREATE MATERIALIZED VIEW orders AUTO REFRESH YES AS SELECT 1");
  checkSyntax("redshift star exclude", sql::Dialect::PostgreSQL, sql::SqlExtension::Redshift,
              "SELECT *, 4 AS col4 EXCLUDE (col2, col3) FROM (SELECT 1 AS col1, 2 AS col2, 3 AS col3)");
  checkSyntax("redshift at time zone", sql::Dialect::PostgreSQL, sql::SqlExtension::Redshift,
              "SELECT event_ts AT TIME ZONE 'UTC' FROM raw.events");

  if (gFailures > 0) {
    std::cerr << "Wave 65 test FAILED with " << gFailures << " failure(s).\n";
    return 1;
  }
  std::cout << "Wave 65 test PASSED.\n";
  return 0;
}
