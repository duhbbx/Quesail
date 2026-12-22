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

void checkOk(std::string_view name, sql::Dialect dialect, sql::SqlExtension ext,
             const std::string &query) {
  sql::LanguageOptions options;
  options.extension = ext;
  const auto res = sql::compile(dialect, query, options);
  if (!res->ok()) fail(name, "expected ok:" + formatDiags(res->diagnostics));
}

} // namespace

int main() {
  // 1. BigQuery (Wave 68)
  checkSyntax("bigquery any_value having min/max", sql::Dialect::GoogleSql, sql::SqlExtension::BigQuery,
              "SELECT ANY_VALUE(foo HAVING MIN bar), ANY_VALUE(foo HAVING MAX bar) FROM t");
  checkSyntax("bigquery json literal and int64 cast", sql::Dialect::GoogleSql, sql::SqlExtension::BigQuery,
              "SELECT INT64(JSON_QUERY(JSON '{\"key\": 2000}', '$.key'))");
  checkSyntax("bigquery ai generate_bool model", sql::Dialect::GoogleSql, sql::SqlExtension::BigQuery,
              "SELECT AI.GENERATE_BOOL(MODEL `mydataset.gemini_model`, 'Is sky blue?')");
  checkSyntax("bigquery unnest anti join", sql::Dialect::GoogleSql, sql::SqlExtension::BigQuery,
              "SELECT * FROM t1, UNNEST([1, 2]) AS hit WITH OFFSET ANTI JOIN foo");
  checkSyntax("bigquery full outer union by name", sql::Dialect::GoogleSql, sql::SqlExtension::BigQuery,
              "SELECT 1 AS foo FULL OUTER UNION ALL BY NAME ON (foo, bar) SELECT 3 AS foo, 4 AS bar");
  checkSyntax("bigquery delete without from", sql::Dialect::GoogleSql, sql::SqlExtension::BigQuery,
              "DELETE dataset.Inventory WHERE quantity = 0");

  // 2. H2 (Wave 68)
  checkSyntax("h2 in list with subquery", sql::Dialect::H2, sql::SqlExtension::None,
              "SELECT * FROM test t1 WHERE id IN (1, SELECT MAX(id) FROM test t2 WHERE t1.id = t2.id)");
  checkSyntax("h2 empty select list fetch first", sql::Dialect::H2, sql::SqlExtension::None,
              "SELECT FETCH FIRST 0 ROWS ONLY");
  checkSyntax("h2 empty select list offset", sql::Dialect::H2, sql::SqlExtension::None,
              "SELECT OFFSET 0 ROWS");
  checkSyntax("h2 character large object", sql::Dialect::H2, sql::SqlExtension::None,
              "CREATE TABLE TEST(ID BIGINT, DATA CHARACTER LARGE OBJECT)");
  checkSyntax("h2 cast format expr", sql::Dialect::H2, sql::SqlExtension::None,
              "SELECT CAST(D AS VARCHAR FORMAT F) FROM (VALUES (DATE '1990-05-18', 'YYYY-MM-DD')) T(D, F)");
  checkSyntax("h2 invisible column", sql::Dialect::H2, sql::SqlExtension::None,
              "CREATE TABLE TEST(A INT, B INT INVISIBLE, C INT)");
  checkSyntax("h2 create schema authorization", sql::Dialect::H2, sql::SqlExtension::None,
              "CREATE SCHEMA TEST_SCHEMA AUTHORIZATION SA");
  checkSyntax("h2 join without on", sql::Dialect::H2, sql::SqlExtension::None,
              "SELECT COUNT(*) FROM (SELECT b.x FROM a LEFT JOIN b)");

  // 3. Snowflake (Wave 68)
  checkSyntax("snowflake ilike any escape", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "SELECT 'he%lo' ILIKE ANY ('he#%lo', 'hello') ESCAPE '#'");
  checkSyntax("snowflake chained pivot unpivot", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "SELECT * FROM t PIVOT(SUM(v) FOR c IN ('a' AS a)) UNPIVOT(x FOR y IN (a))");
  checkSyntax("snowflake unpivot include nulls no alias", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "SELECT * FROM monthly_sales UNPIVOT INCLUDE NULLS (sales FOR month IN (jan, feb)) ORDER BY empid");
  checkSyntax("snowflake dynamic table clone", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "CREATE DYNAMIC TABLE my_cloned CLONE my_dt AT(TIMESTAMP => TO_TIMESTAMP_TZ('2020-01-01'))");
  checkSyntax("snowflake dynamic table cluster by before lag", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "CREATE DYNAMIC TABLE dt (d DATE, id INT) CLUSTER BY (d, id) TARGET_LAG='20 minutes' WAREHOUSE=wh AS SELECT d, id FROM src");
  checkSyntax("snowflake storage lifecycle policy", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "CREATE TABLE IF NOT EXISTS my_table (a NUMBER(38, 0)) WITH STORAGE LIFECYCLE POLICY dba.global.pol ON (a)");
  checkSyntax("snowflake virtual column as expr", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "CREATE TABLE T (C1 INT, C2 INT, C3 INT AS hash(C1, C2))");

  // 4. Doris (Wave 68)
  checkSyntax("doris recover table", sql::Dialect::MySQL, sql::SqlExtension::Doris,
              "RECOVER TABLE example_db.example_tbl 12346");
  checkSyntax("doris kill query", sql::Dialect::MySQL, sql::SqlExtension::Doris,
              "KILL QUERY 16");
  checkSyntax("doris insert partition with label", sql::Dialect::MySQL, sql::SqlExtension::Doris,
              "INSERT INTO test PARTITION(p1, p2) WITH LABEL label1 (c1, c2) SELECT id, name FROM test2");
  checkSyntax("doris auto partition by expr", sql::Dialect::MySQL, sql::SqlExtension::Doris,
              "CREATE TABLE test_table (c1 INT, c2 DATE) PARTITION BY (DATE_TRUNC(c2, 'MONTH'))");
  checkSyntax("doris read only repository", sql::Dialect::MySQL, sql::SqlExtension::Doris,
              "CREATE READ ONLY REPOSITORY backup_repo WITH HDFS ON LOCATION 'hdfs://host/b' PROPERTIES('a'='b')");
  checkSyntax("doris rename partition", sql::Dialect::MySQL, sql::SqlExtension::Doris,
              "ALTER TABLE example_table RENAME PARTITION p1 p2");
  checkSyntax("doris frontends tvf", sql::Dialect::MySQL, sql::SqlExtension::Doris,
              "SELECT * FROM FRONTENDS()");

  // 5. StarRocks (Wave 68)
  checkSyntax("starrocks join broadcast hint", sql::Dialect::MySQL, sql::SqlExtension::StarRocks,
              "SELECT k1 FROM t1 JOIN [BROADCAST] t2 ON t1.k1 = t2.k2 GROUP BY t2.k2");
  checkSyntax("starrocks pk table sum default", sql::Dialect::MySQL, sql::SqlExtension::StarRocks,
              "CREATE TABLE test_tbl1 (id INT NOT NULL, v2 SMALLINT SUM DEFAULT '10') PRIMARY KEY (id)");

  // 6. Databricks SQL (Wave 68)
  checkSyntax("databricks lateral view outer explode array", sql::Dialect::SparkSql, sql::SqlExtension::DatabricksSql,
              "SELECT id FROM person LATERAL VIEW OUTER EXPLODE(ARRAY()) c_age");
  checkSyntax("databricks unpivot include nulls", sql::Dialect::SparkSql, sql::SqlExtension::DatabricksSql,
              "SELECT * FROM sales UNPIVOT INCLUDE NULLS (sales FOR quarter IN (q1 AS `Jan-Mar`))");
  checkSyntax("databricks alter column comment", sql::Dialect::SparkSql, sql::SqlExtension::DatabricksSql,
              "ALTER TABLE StudentInfo ALTER COLUMN name COMMENT 'new comment'");
  checkSyntax("databricks with insert replace where", sql::Dialect::SparkSql, sql::SqlExtension::DatabricksSql,
              "WITH s AS (SELECT * FROM src) INSERT INTO t REPLACE WHERE a = 1 SELECT * FROM s");
  checkSyntax("databricks with merge schema evolution", sql::Dialect::SparkSql, sql::SqlExtension::DatabricksSql,
              "WITH src AS (SELECT k, v FROM s) MERGE WITH SCHEMA EVOLUTION INTO t USING src ON t.k = src.k WHEN MATCHED THEN UPDATE SET *");
  checkOk("databricks variant subscript dot", sql::Dialect::SparkSql, sql::SqlExtension::DatabricksSql,
          "SELECT c1:item[*].price FROM VALUES ('{\"item\":[{\"price\":6.12}]}') AS T(c1)");

  // 7. Trino (Wave 68)
  checkSyntax("trino with function repeat", sql::Dialect::Trino, sql::SqlExtension::None,
              "WITH FUNCTION test_repeat(a BIGINT) RETURNS BIGINT BEGIN REPEAT SET a = a + 1; UNTIL a >= 10 END REPEAT; RETURN a; END SELECT TEST_REPEAT(5)");
  checkSyntax("trino values match_recognize", sql::Dialect::Trino, sql::SqlExtension::None,
              "SELECT * FROM (VALUES (1, 1), (1, 2)) AS v(x, y) MATCH_RECOGNIZE (PARTITION BY x ORDER BY y PATTERN (A+) DEFINE A AS y > 0) m");
  checkSyntax("trino join group match_recognize", sql::Dialect::Trino, sql::SqlExtension::None,
              "SELECT * FROM (a CROSS JOIN c) MATCH_RECOGNIZE (PARTITION BY x ORDER BY y PATTERN (A+) DEFINE A AS y > 0) m");

  // 8. Flink (Wave 68)
  checkSyntax("flink named window", sql::Dialect::Flink, sql::SqlExtension::None,
              "SELECT order_id, SUM(amount) OVER w FROM Orders WINDOW w AS (PARTITION BY product ORDER BY order_time)");

  // 9. YugabyteDB (Wave 68)
  checkSyntax("yugabytedb create temp view", sql::Dialect::PostgreSQL, sql::SqlExtension::YugabyteDb,
              "CREATE TEMP VIEW v AS SELECT 1");
  checkSyntax("yugabytedb overriding system value", sql::Dialect::PostgreSQL, sql::SqlExtension::YugabyteDb,
              "INSERT INTO test_identity OVERRIDING SYSTEM VALUE VALUES (4, 4)");

  // 10. Redshift (Wave 68)
  checkSyntax("redshift varchar max", sql::Dialect::PostgreSQL, sql::SqlExtension::Redshift,
              "CREATE TABLE \"TEST\" (\"cola\" VARCHAR(MAX))");
  checkSyntax("redshift derived pivot", sql::Dialect::PostgreSQL, sql::SqlExtension::Redshift,
              "SELECT * FROM (SELECT 1 AS x UNION ALL SELECT 2) AS t PIVOT(SUM(x) FOR x IN (1))");

  if (gFailures > 0) {
    std::cerr << gFailures << " Wave 68 check(s) failed.\n";
    return 1;
  }
  std::cout << "Wave 68 regression checks passed.\n";
  return 0;
}
