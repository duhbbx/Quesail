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
  // 1. Snowflake (Wave 63)
  checkSyntax("snowflake generator table function", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "SELECT SEQ8() FROM TABLE(GENERATOR(ROWCOUNT => 5));");
  checkSyntax("snowflake bang method and member", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "SELECT model!PREDICT(1), model!mladmin;");
  checkSyntax("snowflake directed join", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "SELECT * FROM a FULL OUTER DIRECTED JOIN b USING (id); "
              "SELECT * FROM a NATURAL FULL OUTER DIRECTED JOIN b;");
  checkSyntax("snowflake dynamic iceberg table and masking policy view",
              sql::Dialect::Snowflake, sql::SqlExtension::None,
              "CREATE DYNAMIC ICEBERG TABLE dt (id INT) EXTERNAL_VOLUME='v'; "
              "CREATE VIEW v (c WITH MASKING POLICY mp) AS SELECT c FROM t;");

  // 2. H2 (Wave 63)
  checkSyntax("h2 mod function and set default_null_ordering", sql::Dialect::H2, sql::SqlExtension::None,
              "SELECT SUM(MOD(x, 2) = 1) FROM SYSTEM_RANGE(1, 10); SET DEFAULT_NULL_ORDERING LAST;");
  checkSyntax("h2 unnamed create index on", sql::Dialect::H2, sql::SqlExtension::None,
              "CREATE INDEX ON invoice_line(customer_id);");
  checkSyntax("h2 final table delta row source", sql::Dialect::H2, sql::SqlExtension::None,
              "SELECT id FROM FINAL TABLE (INSERT INTO test VALUES (2));");

  // 3. YugabyteDB (Wave 63)
  checkSyntax("yugabyte optimizer hint comment", sql::Dialect::PostgreSQL, sql::SqlExtension::YugabyteDb,
              "/*+ Set(yb_enable_expression_pushdown off) */ SELECT COUNT(*) FROM tab;");
  checkSyntax("yugabyte create role and shell type", sql::Dialect::PostgreSQL, sql::SqlExtension::YugabyteDb,
              "CREATE ROLE user2; CREATE TYPE cstring_type;");
  checkSyntax("yugabyte set default_tablespace", sql::Dialect::PostgreSQL, sql::SqlExtension::YugabyteDb,
              "SET default_tablespace = tsp1;");

  // 4. StarRocks (Wave 63)
  checkSyntax("starrocks window ignore nulls", sql::Dialect::MySQL, sql::SqlExtension::StarRocks,
              "SELECT LEAD(x, 1, 0) IGNORE NULLS OVER (ORDER BY t) FROM tbl;");
  checkSyntax("starrocks analyze table", sql::Dialect::MySQL, sql::SqlExtension::StarRocks,
              "ANALYZE TABLE tbl UPDATE HISTOGRAM ON c1, c2;");

  // 5. BigQuery (Wave 63)
  checkSyntax("bigquery unpivot parenthesized columns", sql::Dialect::GoogleSql, sql::SqlExtension::BigQuery,
              "SELECT * FROM Produce UNPIVOT((a) FOR y IN (b));");
  checkSyntax("bigquery with expression", sql::Dialect::GoogleSql, sql::SqlExtension::BigQuery,
              "SELECT WITH(a AS 1, a + 2);");
  checkSyntax("bigquery interval literal", sql::Dialect::GoogleSql, sql::SqlExtension::BigQuery,
              "SELECT INTERVAL '1' MONTH;");
  checkSyntax("bigquery array_agg order by limit", sql::Dialect::GoogleSql, sql::SqlExtension::BigQuery,
              "SELECT ARRAY_AGG(x ORDER BY x DESC LIMIT 10) FROM t;");

  // 6. Databricks SQL (Wave 63)
  checkSyntax("databricks deep clone and external volume",
              sql::Dialect::SparkSql, sql::SqlExtension::DatabricksSql,
              "CREATE OR REPLACE TABLE t2 DEEP CLONE t1; CREATE EXTERNAL VOLUME v;");
  checkSyntax("databricks stream read_files",
              sql::Dialect::SparkSql, sql::SqlExtension::DatabricksSql,
              "SELECT * FROM STREAM read_files('/path');");

  // 7. Trino (Wave 63)
  checkSyntax("trino json_value defaults", sql::Dialect::Trino, sql::SqlExtension::None,
              "SELECT JSON_VALUE('{\"price\":\"49.95\"}', 'lax $.price' RETURNING DECIMAL(4,2) DEFAULT 1 ON EMPTY ERROR ON ERROR);");
  checkSyntax("trino alter view set authorization and alter table if exists",
              sql::Dialect::Trino, sql::SqlExtension::None,
              "ALTER VIEW people SET AUTHORIZATION ROLE alice; ALTER TABLE IF EXISTS users DROP COLUMN IF EXISTS zip;");

  // 8. Flink SQL (Wave 63)
  checkSyntax("flink plural interval units", sql::Dialect::Flink, sql::SqlExtension::None,
              "SELECT INTERVAL '10' MINUTES, INTERVAL '15' SECONDS;");
  checkSyntax("flink tvf tumble and unnest with ordinality", sql::Dialect::Flink, sql::SqlExtension::None,
              "SELECT * FROM TABLE(TUMBLE(TABLE my_table, DESCRIPTOR(ts), INTERVAL '10' MINUTES)); "
              "SELECT * FROM orders CROSS JOIN UNNEST(product_names) WITH ORDINALITY AS t (product_name, idx);");

  // 9. Doris (Wave 63)
  checkSyntax("doris logfile group, show database, insert overwrite",
              sql::Dialect::MySQL, sql::SqlExtension::Doris,
              "DROP LOGFILE GROUP lg_doris; SHOW DATABASE 10396; INSERT OVERWRITE TABLE t PARTITION(*) VALUES (1);");

  // 10. Redshift (Wave 63)
  checkSyntax("redshift listagg within group and window ignore nulls",
              sql::Dialect::PostgreSQL, sql::SqlExtension::Redshift,
              "SELECT LISTAGG(x, ',') WITHIN GROUP (ORDER BY y) FROM t; "
              "SELECT LAG(x) IGNORE NULLS OVER (ORDER BY y) FROM t;");
  checkSyntax("redshift alter table set location and create table comma like",
              sql::Dialect::PostgreSQL, sql::SqlExtension::Redshift,
              "ALTER TABLE t SET LOCATION 's3://bucket/folder/'; CREATE TABLE t1 (col VARCHAR, LIKE t2);");

  // Negative regressions
  checkRejected("tidb call still rejected", sql::Dialect::TiDB, sql::SqlExtension::None,
                "CALL sp_demo(1);");
  checkRejected("postgres bare rank still rejected", sql::Dialect::PostgreSQL, sql::SqlExtension::None,
                "SELECT RANK() FROM t;");
  checkRejected("sqlite pragma bind param still rejected", sql::Dialect::SQLite, sql::SqlExtension::None,
                "PRAGMA table_info = ?;");

  if (gFailures == 0) {
    std::cout << "ALL WAVE 63 CHECKS PASSED\n";
    return 0;
  }
  return 1;
}
