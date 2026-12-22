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
  // 1. Snowflake (Wave 64)
  checkSyntax("snowflake semantic view", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "CREATE SEMANTIC VIEW sv TABLES (d AS s.t PRIMARY KEY (id));");
  checkSyntax("snowflake numeric bind params", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "SELECT :1 + :2;");
  checkSyntax("snowflake identity start increment", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "CREATE TABLE x (y NUMBER IDENTITY START 0 INCREMENT 1);");
  checkSyntax("snowflake table model bang method", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "SELECT * FROM TABLE(m!DETECT_ANOMALIES(INPUT_DATA => TABLE(v), TIMESTAMP_COLNAME => 'date'));");

  // 2. H2 (Wave 64)
  checkSyntax("h2 top count star", sql::Dialect::H2, sql::SqlExtension::None,
              "SELECT TOP 2 * FROM test ORDER BY id DESC;");
  checkSyntax("h2 create table unparenthesized check", sql::Dialect::H2, sql::SqlExtension::None,
              "CREATE TABLE test(id INT UNIQUE, name VARCHAR CHECK LENGTH(name) > 3);");
  checkSyntax("h2 is of type predicate", sql::Dialect::H2, sql::SqlExtension::None,
              "SELECT a IS NOT OF(INT), b IS OF(BIGINT) FROM test;");
  checkSyntax("h2 some and every aggregates", sql::Dialect::H2, sql::SqlExtension::None,
              "SELECT SOME(y > 10), EVERY(y > 10) FROM t;");

  // 3. YugabyteDB (Wave 64)
  checkSyntax("yugabyte grant and alter index all in tablespace",
              sql::Dialect::PostgreSQL, sql::SqlExtension::YugabyteDb,
              "GRANT CREATE ON TABLESPACE tsp2 TO user2; "
              "ALTER INDEX ALL IN TABLESPACE tsp2 SET TABLESPACE tsp1 CASCADE;");
  checkSyntax("yugabyte create profile and alter table set tablespace",
              sql::Dialect::PostgreSQL, sql::SqlExtension::YugabyteDb,
              "CREATE PROFILE p LIMIT FAILED_LOGIN_ATTEMPTS 2; "
              "ALTER TABLE t1 SET TABLESPACE tsp2;");

  // 4. Doris (Wave 64)
  checkSyntax("doris event ddl and show relaylog",
              sql::Dialect::MySQL, sql::SqlExtension::Doris,
              "DROP EVENT ev_doris; SHOW RELAYLOG EVENTS; SHOW QUERY STATS FROM t;");
  checkSyntax("doris alter database set properties",
              sql::Dialect::MySQL, sql::SqlExtension::Doris,
              "ALTER DATABASE example_db SET PROPERTIES('storage_vault_name' = 'v1');");

  // 5. StarRocks (Wave 64)
  checkSyntax("starrocks map brace literal",
              sql::Dialect::MySQL, sql::SqlExtension::StarRocks,
              "SELECT MAP{'a': 10};");
  checkSyntax("starrocks table unnest and generate_series",
              sql::Dialect::MySQL, sql::SqlExtension::StarRocks,
              "SELECT x FROM TABLE(GENERATE_SERIES(0, 10)) AS t(x);");
  checkSyntax("starrocks unpivot and lead ignore nulls",
              sql::Dialect::MySQL, sql::SqlExtension::StarRocks,
              "SELECT * FROM t1 UNPIVOT(c FOR k IN (c1, c2)); "
              "SELECT LEAD(x IGNORE NULLS, 1, 0) OVER (ORDER BY t) FROM tbl;");

  // 6. BigQuery (Wave 64)
  checkSyntax("bigquery group by all",
              sql::Dialect::GoogleSql, sql::SqlExtension::BigQuery,
              "SELECT foo, COUNT(*) FROM bar GROUP BY ALL;");
  checkSyntax("bigquery array_agg ignore nulls order by",
              sql::Dialect::GoogleSql, sql::SqlExtension::BigQuery,
              "SELECT ARRAY_AGG(x IGNORE NULLS ORDER BY x ASC) FROM t;");
  checkSyntax("bigquery cast format parens",
              sql::Dialect::GoogleSql, sql::SqlExtension::BigQuery,
              "SELECT CAST(d AS TIMESTAMP FORMAT ('YYYY-MM-DD HH24:MI:SS'));");
  checkSyntax("bigquery ml weights row source",
              sql::Dialect::GoogleSql, sql::SqlExtension::BigQuery,
              "SELECT * FROM ML.WEIGHTS(MODEL `p.d.m`) ORDER BY 2, 1;");

  // 7. Databricks SQL (Wave 64)
  checkSyntax("databricks as window alias",
              sql::Dialect::SparkSql, sql::SqlExtension::DatabricksSql,
              "SELECT a AS window FROM t AS window;");
  checkSyntax("databricks declare and temporary streaming live view",
              sql::Dialect::SparkSql, sql::SqlExtension::DatabricksSql,
              "DECLARE v DEFAULT 5; "
              "CREATE TEMPORARY STREAMING LIVE VIEW v1 AS SELECT a FROM STREAM(live.t1);");

  // 8. Trino (Wave 64)
  checkSyntax("trino trim leading from",
              sql::Dialect::Trino, sql::SqlExtension::None,
              "SELECT TRIM(LEADING FROM ' abcd');");
  checkSyntax("trino table sequence and alter view rename",
              sql::Dialect::Trino, sql::SqlExtension::None,
              "SELECT * FROM TABLE(SEQUENCE(start => 1, stop => 3)); "
              "ALTER VIEW people RENAME TO users;");

  // 9. Flink SQL (Wave 64)
  checkSyntax("flink distributed by and ctas untyped columns",
              sql::Dialect::Flink, sql::SqlExtension::None,
              "CREATE TABLE orders_nb (order_id INT) DISTRIBUTED BY HASH(order_id); "
              "CREATE TABLE ct (a, b) WITH ('connector' = 'kafka') AS SELECT 1, 2;");
  checkSyntax("flink to_changelog tvf",
              sql::Dialect::Flink, sql::SqlExtension::None,
              "SELECT * FROM TO_CHANGELOG(input => TABLE dynamic_orders);");

  // 10. Redshift (Wave 64)
  checkSyntax("redshift lag ignore nulls inside parens",
              sql::Dialect::PostgreSQL, sql::SqlExtension::Redshift,
              "SELECT LAG(x IGNORE NULLS) OVER (PARTITION BY y ORDER BY z) FROM t;");

  // Negative regressions
  checkRejected("tidb call still rejected", sql::Dialect::TiDB, sql::SqlExtension::None,
                "CALL sp_demo(1);");
  checkRejected("postgres bare rank still rejected", sql::Dialect::PostgreSQL, sql::SqlExtension::None,
                "SELECT RANK() FROM t;");
  checkRejected("sqlite pragma bind param still rejected", sql::Dialect::SQLite, sql::SqlExtension::None,
                "PRAGMA table_info = ?;");

  if (gFailures == 0) {
    std::cout << "ALL WAVE 64 CHECKS PASSED\n";
    return 0;
  }
  return 1;
}
