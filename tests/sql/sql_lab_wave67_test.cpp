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
  // 1. Snowflake (Wave 67)
  checkSyntax("snowflake dynamic table require user", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "CREATE DYNAMIC TABLE dt1 TARGET_LAG='DOWNSTREAM' WAREHOUSE=wh1 REFRESH_MODE=AUTO INITIALIZE=ON_SCHEDULE REQUIRE USER AS SELECT 1");
  checkSyntax("snowflake dynamic table masking col", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "CREATE DYNAMIC TABLE dt1 (c1 INT WITH MASKING POLICY mp TAG (T = 'v') COMMENT 'c') TARGET_LAG='1 minute' WAREHOUSE=wh1 AS SELECT 1");
  checkSyntax("snowflake reduce lambda scope", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "SELECT REDUCE([1, 2, 3], 0, (acc, val) -> acc + val)");
  checkSyntax("snowflake drop primary key cascade", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "ALTER TABLE tbl DROP PRIMARY KEY CASCADE");
  checkSyntax("snowflake pivot column aliases", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "SELECT * FROM sales PIVOT(SUM(amount) FOR mon IN ('JAN', 'FEB')) AS p (emp, jan, feb)");

  // 2. H2 (Wave 67)
  checkSyntax("h2 exclude current row", sql::Dialect::H2, sql::SqlExtension::None,
              "SELECT LAST_VALUE(id) OVER (ORDER BY id RANGE BETWEEN UNBOUNDED PRECEDING AND UNBOUNDED FOLLOWING EXCLUDE CURRENT ROW) FROM t");
  checkSyntax("h2 fetch percent rows", sql::Dialect::H2, sql::SqlExtension::None,
              "SELECT * FROM t FETCH FIRST 10 PERCENT ROWS ONLY");
  checkSyntax("h2 jdbc escape", sql::Dialect::H2, sql::SqlExtension::None,
              "SELECT {fn TIMESTAMPADD(SQL_TSI_DAY, 1, {ts '2011-10-20 20:30:40.001'})}");
  checkSyntax("h2 substring from for", sql::Dialect::H2, sql::SqlExtension::None,
              "SELECT SUBSTRING(data FROM 1 FOR 2) FROM t");
  checkSyntax("h2 increment ident", sql::Dialect::H2, sql::SqlExtension::None,
              "SELECT SEQUENCE_NAME, BASE_VALUE, INCREMENT FROM INFORMATION_SCHEMA.SEQUENCES");

  // 3. BigQuery (Wave 67)
  checkSyntax("bigquery left union corresponding", sql::Dialect::GoogleSql, sql::SqlExtension::BigQuery,
              "SELECT 1 AS x LEFT UNION ALL CORRESPONDING SELECT 2 AS x");
  checkSyntax("bigquery full outer union by name", sql::Dialect::GoogleSql, sql::SqlExtension::BigQuery,
              "SELECT 1 AS foo FULL OUTER UNION ALL BY NAME ON (foo) SELECT 3 AS foo");
  checkSyntax("bigquery array_agg distinct ignore nulls", sql::Dialect::GoogleSql, sql::SqlExtension::BigQuery,
              "SELECT ARRAY_AGG(DISTINCT x IGNORE NULLS ORDER BY x LIMIT 10) FROM t");
  checkSyntax("bigquery interval expr", sql::Dialect::GoogleSql, sql::SqlExtension::BigQuery,
              "SELECT DATE_ADD(CURRENT_DATE(), INTERVAL -1+2 DAY)");
  checkSyntax("bigquery for system_time as of", sql::Dialect::GoogleSql, sql::SqlExtension::BigQuery,
              "SELECT user_id FROM t1 AS a FOR SYSTEM_TIME AS OF TIMESTAMP '2020-01-01 00:00:00 UTC'");
  checkSyntax("bigquery table not enforced", sql::Dialect::GoogleSql, sql::SqlExtension::BigQuery,
              "CREATE TABLE t1 (x INT64, PRIMARY KEY (x) NOT ENFORCED, y STRING)");

  // 4. Databricks SQL (Wave 67)
  checkSyntax("databricks struct star", sql::Dialect::SparkSql, sql::SqlExtension::DatabricksSql,
              "SELECT STRUCT(a.*, b.*, 1 AS c) FROM a, b");
  checkSyntax("databricks variant array star", sql::Dialect::SparkSql, sql::SqlExtension::DatabricksSql,
              "SELECT c1:item[*] FROM t");
  checkSyntax("databricks merge schema evolution", sql::Dialect::SparkSql, sql::SqlExtension::DatabricksSql,
              "MERGE WITH SCHEMA EVOLUTION INTO t USING s ON t.k = s.k WHEN MATCHED THEN UPDATE SET *");
  checkSyntax("databricks alter column set mask", sql::Dialect::SparkSql, sql::SqlExtension::DatabricksSql,
              "ALTER TABLE users ALTER COLUMN ssn SET MASK ssn_mask USING COLUMNS (ssn_value)");
  checkSyntax("databricks geometry type", sql::Dialect::SparkSql, sql::SqlExtension::DatabricksSql,
              "CREATE TABLE t (g GEOMETRY(4326), h GEOGRAPHY(ANY))");
  checkSyntax("databricks try_cast variant", sql::Dialect::SparkSql, sql::SqlExtension::DatabricksSql,
              "SELECT TRY_CAST(c1:price AS ARRAY<VARIANT>) FROM t");
  checkSyntax("databricks tvf table subquery", sql::Dialect::SparkSql, sql::SqlExtension::DatabricksSql,
              "SELECT * FROM f(TABLE(SELECT a, b FROM t), 1)");

  // 5. Doris (Wave 67)
  checkSyntax("doris into outfile", sql::Dialect::MySQL, sql::SqlExtension::Doris,
              "SELECT * FROM t_order INTO OUTFILE 'hdfs://p/'");
  checkSyntax("doris create sync", sql::Dialect::MySQL, sql::SqlExtension::Doris,
              "CREATE SYNC db.job1 (FROM m.t1 INTO t1) FROM BINLOG ('type' = 'canal')");
  checkSyntax("doris delete partition", sql::Dialect::MySQL, sql::SqlExtension::Doris,
              "DELETE FROM my_table PARTITION p1 WHERE k1 = 3");
  checkSyntax("doris drop database force", sql::Dialect::MySQL, sql::SqlExtension::Doris,
              "DROP DATABASE IF EXISTS db_test FORCE");
  checkSyntax("doris view column comment", sql::Dialect::MySQL, sql::SqlExtension::Doris,
              "CREATE VIEW v1 (k1 COMMENT 'first') COMMENT 'v' AS SELECT 1 AS k1");
  checkSyntax("doris show global functions", sql::Dialect::MySQL, sql::SqlExtension::Doris,
              "SHOW GLOBAL FULL FUNCTIONS");
  checkSyntax("doris alter table rename index", sql::Dialect::MySQL, sql::SqlExtension::Doris,
              "ALTER TABLE t_order RENAME INDEX idx_old TO idx_new");

  // 6. Trino (Wave 67)
  checkSyntax("trino group by all cube", sql::Dialect::Trino, sql::SqlExtension::None,
              "SELECT a, b, SUM(c) FROM t GROUP BY ALL CUBE (a, b)");
  checkSyntax("trino array_agg order by", sql::Dialect::Trino, sql::SqlExtension::None,
              "SELECT ARRAY_AGG(x ORDER BY t.y) FROM t");
  checkSyntax("trino alter column set data type", sql::Dialect::Trino, sql::SqlExtension::None,
              "ALTER TABLE users ALTER COLUMN id SET DATA TYPE bigint");
  checkSyntax("trino show comment on table", sql::Dialect::Trino, sql::SqlExtension::None,
              "SHOW COMMENT ON TABLE table1");

  // 7. Flink (Wave 67)
  checkSyntax("flink is not distinct from", sql::Dialect::Flink, sql::SqlExtension::None,
              "SELECT id FROM table1 WHERE age IS NOT DISTINCT FROM 12");
  checkSyntax("flink create table with options only", sql::Dialect::Flink, sql::SqlExtension::None,
              "CREATE TABLE my_t WITH ('connector' = 'oracle-x')");
  checkSyntax("flink structured type", sql::Dialect::Flink, sql::SqlExtension::None,
              "CREATE TABLE c (id INT, customer STRUCTURED<'com.example.C', active BOOLEAN>)");
  checkSyntax("flink create table like", sql::Dialect::Flink, sql::SqlExtension::None,
              "CREATE TABLE d LIKE s (INCLUDING ALL)");

  // 8. StarRocks (Wave 67)
  checkSyntax("starrocks multi-agg pivot", sql::Dialect::MySQL, sql::SqlExtension::StarRocks,
              "SELECT * FROM t1 PIVOT (SUM(c1) AS sum_c1, AVG(c2) AS avg_c2 FOR c3 IN (1, 2))");
  checkSyntax("starrocks alter table partition by", sql::Dialect::MySQL, sql::SqlExtension::StarRocks,
              "ALTER TABLE t PARTITION BY DATE_TRUNC('MONTH', dt) DISTRIBUTED BY HASH (a) BUCKETS 4");
  checkSyntax("starrocks regexp and like funcs", sql::Dialect::MySQL, sql::SqlExtension::StarRocks,
              "SELECT REGEXP(abc, '%foo%'), LIKE('xyz', 'x%')");

  // 9. YugabyteDB (Wave 67)
  checkSyntax("yugabyte prepare execute", sql::Dialect::PostgreSQL, sql::SqlExtension::YugabyteDb,
              "EXECUTE dummy_query");
  checkSyntax("yugabyte create index nonconcurrently", sql::Dialect::PostgreSQL, sql::SqlExtension::YugabyteDb,
              "CREATE INDEX NONCONCURRENTLY idx1 ON t (k)");
  checkSyntax("yugabyte create type range", sql::Dialect::PostgreSQL, sql::SqlExtension::YugabyteDb,
              "CREATE TYPE textrange AS RANGE (subtype = text)");
  checkSyntax("yugabyte create table like", sql::Dialect::PostgreSQL, sql::SqlExtension::YugabyteDb,
              "CREATE TABLE t2 (old_col text, LIKE t1, PRIMARY KEY (id))");
  checkSyntax("yugabyte unique using index tablespace", sql::Dialect::PostgreSQL, sql::SqlExtension::YugabyteDb,
              "ALTER TABLE t2 ADD CONSTRAINT t2_a_key UNIQUE (a) USING INDEX TABLESPACE pg_default");

  // 10. Redshift (Wave 67)
  checkSyntax("redshift fetch first", sql::Dialect::PostgreSQL, sql::SqlExtension::Redshift,
              "SELECT * FROM t FETCH FIRST 1 ROWS ONLY");
  checkSyntax("redshift create table encode", sql::Dialect::PostgreSQL, sql::SqlExtension::Redshift,
              "CREATE TABLE soup (s1 VARCHAR(50) NOT NULL ENCODE ZSTD)");

  if (gFailures > 0) {
    std::cerr << "Wave 67 test FAILED with " << gFailures << " failure(s).\n";
    return 1;
  }
  std::cout << "Wave 67 test PASSED.\n";
  return 0;
}
