// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/compiler/dialect_features.hpp"
#include <iostream>
#include <stdexcept>
#include <string>

namespace sql = quesail::sql::compiler;

namespace {

void expectSyntaxValid(const std::string &label, sql::Dialect dialect, sql::SqlExtension ext,
                       const std::string &query) {
  sql::LanguageOptions options;
  options.extension = ext;
  const auto res = sql::compile(dialect, query, options);
  if (!res->syntaxValid) {
    std::string diags;
    for (const auto &d : res->diagnostics) {
      diags += " [" + std::to_string(static_cast<int>(d.code)) + "] " + d.message;
    }
    throw std::runtime_error(label + " syntax invalid:" + diags + "\nSQL: " + query);
  }
}

} // namespace

int main() {
  // 1. Parenthesized comma-join table groups (MySQL + PG), MySQL contextual TIME/MAXVALUE & CURRENT_TIME()
  expectSyntaxValid("mysql paren comma join", sql::Dialect::MySQL, sql::SqlExtension::None,
                    "SELECT * FROM (t1 AS tt1, t2 AS tt2) INNER JOIN t1 ON t1.col1 = tt1.col1;");
  expectSyntaxValid("pg paren comma join", sql::Dialect::PostgreSQL, sql::SqlExtension::None,
                    "SELECT * FROM (t_order o, t_order_item i);");
  expectSyntaxValid("mysql contextual maxvalue", sql::Dialect::MySQL, sql::SqlExtension::None,
                    "SELECT maxvalue.id FROM t maxvalue;");
  expectSyntaxValid("mysql current_time parens", sql::Dialect::MySQL, sql::SqlExtension::None,
                    "SELECT * FROM t_order WHERE time = CURRENT_TIME();");

  // 2. SparkSQL CREATE TEMPORARY VIEW, SET, Hive TABLESAMPLE, DROP INDEX ON, INTO N BUCKETS, chained STORED
  expectSyntaxValid("spark create temporary view", sql::Dialect::SparkSql, sql::SqlExtension::None,
                    "CREATE TEMPORARY VIEW v_data AS SELECT * FROM VALUES (1, 2) AS d(a, b);");
  expectSyntaxValid("spark set option", sql::Dialect::SparkSql, sql::SqlExtension::None,
                    "SET spark.sql.shuffle.partitions = 4;");
  expectSyntaxValid("hive tablesample alias", sql::Dialect::SparkSql, sql::SqlExtension::Hive,
                    "SELECT s.order_id FROM t_order TABLESAMPLE(100M) s;");
  expectSyntaxValid("hive drop index on", sql::Dialect::SparkSql, sql::SqlExtension::Hive,
                    "DROP INDEX IF EXISTS idx_c ON customers;");
  expectSyntaxValid("hive clustered sorted into buckets", sql::Dialect::SparkSql, sql::SqlExtension::Hive,
                    "CREATE TABLE t_b (id INT, score INT) CLUSTERED BY (id) SORTED BY (score DESC) INTO 4 BUCKETS;");
  expectSyntaxValid("hive chained stored by stored as", sql::Dialect::SparkSql, sql::SqlExtension::Hive,
                    "CREATE TABLE user_log (user_name STRING) STORED BY ICEBERG STORED AS ORC;");

  // 3. PostgreSQL JSON_ARRAY & ALTER LARGE OBJECT
  expectSyntaxValid("pg json_array subquery", sql::Dialect::PostgreSQL, sql::SqlExtension::None,
                    "SELECT JSON_ARRAY(SELECT foo_json FROM t_order FORMAT JSON);");
  expectSyntaxValid("pg alter large object", sql::Dialect::PostgreSQL, sql::SqlExtension::None,
                    "ALTER LARGE OBJECT 42 OWNER TO CURRENT_USER;");

  // 4. openGauss DROP USER, REINDEX, MERGE PARTITIONS
  expectSyntaxValid("opengauss drop user", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
                    "DROP USER use_a CASCADE;");
  expectSyntaxValid("opengauss reindex", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
                    "REINDEX INDEX bm25_idx;");
  expectSyntaxValid("opengauss merge partitions", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
                    "ALTER TABLE pt MERGE PARTITIONS p1, p2 INTO PARTITION p12;");

  // 5. DuckDB CHECKPOINT & COPY TO
  expectSyntaxValid("duckdb checkpoint", sql::Dialect::PostgreSQL, sql::SqlExtension::DuckDb,
                    "CHECKPOINT wal_writes;");
  expectSyntaxValid("duckdb copy to csv", sql::Dialect::PostgreSQL, sql::SqlExtension::DuckDb,
                    "COPY (SELECT 42 AS a) TO 'out.csv' (FORMAT CSV, HEADER);");

  // 6. ClickHouse parenthesized inline alias & contextual TIME
  expectSyntaxValid("clickhouse paren inline alias", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
                    "SELECT 1 + (2 AS x) FROM system.one;");
  expectSyntaxValid("clickhouse time alias format xml", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
                    "SELECT 'Hello' AS s, toDateTime('2001-02-03 04:05:06') AS time, (s, time) AS tpl FORMAT XML;");

  // 7. Snowflake GROUP BY ALL, CHANGES AT END, ALTER TABLE ROW ACCESS POLICY
  expectSyntaxValid("snowflake group by all", sql::Dialect::Snowflake, sql::SqlExtension::None,
                    "WITH t AS (SELECT 1 AS c, 2 AS d) SELECT * FROM t GROUP BY ALL;");
  expectSyntaxValid("snowflake changes at end", sql::Dialect::Snowflake, sql::SqlExtension::None,
                    "SELECT c1 FROM t1 CHANGES(INFORMATION => APPEND_ONLY) AT(TIMESTAMP => '2018-07-27'::TIMESTAMP) END(OFFSET => -60);");
  expectSyntaxValid("snowflake alter table row access policy", sql::Dialect::Snowflake, sql::SqlExtension::None,
                    "ALTER TABLE t DROP ROW ACCESS POLICY rls;");

  // 8. Oracle interval qualifier postfix, ROLLBACK SEGMENT, TABLESPACE SET, SET(x)
  expectSyntaxValid("oracle interval qualifier postfix", sql::Dialect::Oracle, sql::SqlExtension::None,
                    "SELECT (systimestamp - order_date) DAY(9) TO SECOND FROM orders WHERE order_id = 1;");
  expectSyntaxValid("oracle create rollback segment", sql::Dialect::Oracle, sql::SqlExtension::None,
                    "CREATE ROLLBACK SEGMENT rbs_one TABLESPACE rbs_ts;");
  expectSyntaxValid("oracle create tablespace set", sql::Dialect::Oracle, sql::SqlExtension::None,
                    "CREATE TABLESPACE SET ts1 IN SHARDSPACE sgr1;");
  expectSyntaxValid("oracle set function", sql::Dialect::Oracle, sql::SqlExtension::None,
                    "SELECT SET(x) FROM dual;");

  std::cout << "sql_lab_wave7_test: all checks passed\n";
  return 0;
}
