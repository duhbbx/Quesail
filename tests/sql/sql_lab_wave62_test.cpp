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

void checkRejected(std::string_view name, sql::Dialect dialect, sql::SqlExtension ext,
                   const std::string &query) {
  sql::LanguageOptions options;
  options.extension = ext;
  const auto res = sql::compile(dialect, query, options);
  if (res->ok()) fail(name, "expected rejection, but query succeeded");
}

} // namespace

int main() {
  // 1. Amazon Redshift (Wave 62)
  checkSyntax("redshift show view", sql::Dialect::PostgreSQL, sql::SqlExtension::Redshift,
              "SHOW VIEW etl.stg_orders_vw;");
  checkSyntax("redshift use and grant", sql::Dialect::PostgreSQL, sql::SqlExtension::Redshift,
              "USE inventory_management; GRANT SELECT ON dw.mv_events_daily TO GROUP analysts;");
  checkSyntax("redshift create external schema and table", sql::Dialect::PostgreSQL, sql::SqlExtension::Redshift,
              "CREATE EXTERNAL SCHEMA IF NOT EXISTS spectrum FROM DATA CATALOG DATABASE 'lake' IAM_ROLE 'arn:aws:iam::123456789012:role/etl'; "
              "CREATE EXTERNAL TABLE spectrum.orders (order_id INT) STORED AS PARQUET LOCATION 's3://bucket/orders/';");
  checkSyntax("redshift view with no schema binding", sql::Dialect::PostgreSQL, sql::SqlExtension::Redshift,
              "CREATE OR REPLACE VIEW v1 AS SELECT cola FROM t1 WITH NO SCHEMA BINDING;");
  checkSyntax("redshift create temp table like and alter distkey", sql::Dialect::PostgreSQL, sql::SqlExtension::Redshift,
              "CREATE TEMP TABLE orders_load (LIKE stg.orders); "
              "ALTER TABLE t ALTER DISTSTYLE KEY DISTKEY c;");
  checkSyntax("redshift unload", sql::Dialect::PostgreSQL, sql::SqlExtension::Redshift,
              "UNLOAD ('SELECT * FROM t') TO 's3://bucket/out/' IAM_ROLE 'arn:aws:iam::123456789012:role/etl' PARQUET;");

  // 2. YugabyteDB (Wave 62)
  checkSyntax("yugabyte tablespace ddl", sql::Dialect::PostgreSQL, sql::SqlExtension::YugabyteDb,
              "DROP TABLESPACE tsp3; ALTER TABLE ALL IN TABLESPACE tsp1 SET TABLESPACE tsp3 CASCADE;");
  checkSyntax("yugabyte analyze and set session role", sql::Dialect::PostgreSQL, sql::SqlExtension::YugabyteDb,
              "ANALYZE analyze_table, analyze_table2; SET SESSION ROLE user2;");
  checkSyntax("yugabyte create table partition of", sql::Dialect::PostgreSQL, sql::SqlExtension::YugabyteDb,
              "CREATE TABLE p1 PARTITION OF parent_tbl FOR VALUES IN ('region1') TABLESPACE tsp1;");

  // 3. Apache Doris (Wave 62)
  checkSyntax("doris external table like", sql::Dialect::MySQL, sql::SqlExtension::Doris,
              "CREATE TEMPORARY EXTERNAL TABLE t_new LIKE t_old;");
  checkSyntax("doris show load and grant storage vault", sql::Dialect::MySQL, sql::SqlExtension::Doris,
              "SHOW LOAD WARNINGS FROM demo WHERE LABEL = 'load_1'; "
              "GRANT USAGE_PRIV ON STORAGE VAULT 'v1' TO ROLE 'r1';");
  checkSyntax("doris truncate partition and alter modify comment", sql::Dialect::MySQL, sql::SqlExtension::Doris,
              "TRUNCATE TABLE tbl PARTITION(p1, p2); "
              "ALTER TABLE db.t MODIFY COMMENT 'table desc';");

  // 4. StarRocks (Wave 62)
  checkSyntax("starrocks expression partition by", sql::Dialect::MySQL, sql::SqlExtension::StarRocks,
              "CREATE TABLE t (dt DATETIME) PARTITION BY TIME_SLICE(dt, INTERVAL 7 DAY) DISTRIBUTED BY HASH (dt);");
  checkSyntax("starrocks rollup and hll_union", sql::Dialect::MySQL, sql::SqlExtension::StarRocks,
              "CREATE TABLE foo (k1 BIGINT, v1 HLL HLL_UNION) AGGREGATE KEY (k1) DISTRIBUTED BY HASH (k1) ROLLUP (r1(k1));");
  checkSyntax("starrocks show catalogs and submit task", sql::Dialect::MySQL, sql::SqlExtension::StarRocks,
              "SHOW CATALOGS; SUBMIT TASK t1 AS SELECT 1;");

  // 5. BigQuery (Wave 62)
  checkSyntax("bigquery procedure and vector index", sql::Dialect::GoogleSql, sql::SqlExtension::BigQuery,
              "CREATE OR REPLACE PROCEDURE dw.load_daily(d DATE) BEGIN SELECT d; END; "
              "DROP VECTOR INDEX idx ON ds.tbl;");
  checkSyntax("bigquery declare, set, export data", sql::Dialect::GoogleSql, sql::SqlExtension::BigQuery,
              "DECLARE v STRING; SET v = 'hi'; EXPORT DATA OPTIONS(uri='gs://b/*.csv') AS SELECT 1;");

  // 6. Databricks SQL (Wave 62)
  checkSyntax("databricks group and copy into", sql::Dialect::SparkSql, sql::SqlExtension::DatabricksSql,
              "CREATE GROUP g WITH USER `u`; "
              "COPY INTO t FROM 's3://bucket/p' FILEFORMAT = CSV VALIDATE;");
  checkSyntax("databricks create or refresh materialized view and flow", sql::Dialect::SparkSql, sql::SqlExtension::DatabricksSql,
              "CREATE OR REFRESH MATERIALIZED VIEW mv AS SELECT 1; "
              "CREATE TABLE t FLOW INSERT ONCE BY NAME SELECT 1;");

  // 7. Apache Flink SQL (Wave 62)
  checkSyntax("flink catalog, model, materialized table", sql::Dialect::Flink, sql::SqlExtension::None,
              "CREATE CATALOG IF NOT EXISTS `my-cat` WITH ('type' = 'generic_in_memory'); "
              "DROP TEMPORARY MODEL IF EXISTS db.m; "
              "ALTER MATERIALIZED TABLE mt DROP (extra);");
  checkSyntax("flink show connections and set", sql::Dialect::Flink, sql::SqlExtension::None,
              "SHOW CONNECTIONS FROM db1 LIKE '%http%'; SET 'execution.runtime-mode' = 'streaming';");

  // 8. Trino (Wave 62)
  checkSyntax("trino with function", sql::Dialect::Trino, sql::SqlExtension::None,
              "WITH FUNCTION f(n BIGINT) RETURNS BIGINT BEGIN RETURN n + 1; END SELECT f(1);");
  checkSyntax("trino catalog, comment on, grant role", sql::Dialect::Trino, sql::SqlExtension::None,
              "DROP CATALOG example; COMMENT ON COLUMN users.name IS 'full name'; GRANT role1 TO user1;");
  checkSyntax("trino alter table set properties", sql::Dialect::Trino, sql::SqlExtension::None,
              "ALTER TABLE people SET PROPERTIES foo = 123, 'foo bar' = 456;");

  // 9. Snowflake (Wave 62)
  checkSyntax("snowflake secure view and volatile file format", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "CREATE SECURE VIEW v1 AS SELECT a FROM t1; "
              "CREATE VOLATILE FILE FORMAT my_fmt TYPE = JSON STRIP_OUTER_ARRAY = true;");
  checkSyntax("snowflake comment if exists on table", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "COMMENT IF EXISTS ON TABLE foo IS 'bar';");
  checkSyntax("snowflake create table rely constraint", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "CREATE TABLE t (id INT, PRIMARY KEY (id) RELY);");

  // 10. H2 (Wave 62)
  checkSyntax("h2 cached temp table not persistent", sql::Dialect::H2, sql::SqlExtension::None,
              "CREATE CACHED TEMP TABLE test(id IDENTITY) NOT PERSISTENT;");
  checkSyntax("h2 set password and alter table check without parens", sql::Dialect::H2, sql::SqlExtension::None,
              "SET PASSWORD '123'; ALTER TABLE b_test ADD CHECK LENGTH(b_varchar) > 1;");
  checkSyntax("h2 drop user and alter drop foreign key", sql::Dialect::H2, sql::SqlExtension::None,
              "DROP USER secure; ALTER TABLE IF EXISTS z DROP FOREIGN KEY z_fk;");

  // Negative regressions
  checkRejected("tidb call still rejected", sql::Dialect::TiDB, sql::SqlExtension::None,
                "CALL sp_demo(1);");
  checkRejected("postgres bare rank still rejected", sql::Dialect::PostgreSQL, sql::SqlExtension::None,
                "SELECT RANK() FROM t;");
  checkRejected("sqlite pragma bind param still rejected", sql::Dialect::SQLite, sql::SqlExtension::None,
                "PRAGMA table_info = ?;");

  if (gFailures == 0) {
    std::cout << "ALL WAVE 62 CHECKS PASSED\n";
    return 0;
  }
  return 1;
}
