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
  // 1. MySQL & MariaDB bitwise operators, unary ~, & MariaDB EXPLAIN
  expectSyntaxValid("mysql bitwise or", sql::Dialect::MySQL, sql::SqlExtension::None,
                    "SELECT MAKE_SET(1 | 4, 'a', 'b', 'c');");
  expectSyntaxValid("mysql bitwise shifts and unary tilde", sql::Dialect::MySQL, sql::SqlExtension::None,
                    "SELECT (1 << 3) & (16 >> 1) ^ ~0;");
  expectSyntaxValid("mariadb explain select", sql::Dialect::MariaDB, sql::SqlExtension::None,
                    "EXPLAIN SELECT * FROM t1 WHERE a = 1;");

  // 2. SparkSQL ALTER TABLE ADD COLUMNS, TRUNCATE PARTITION, BEGIN ... END
  expectSyntaxValid("spark alter table add columns", sql::Dialect::SparkSql, sql::SqlExtension::None,
                    "ALTER TABLE evolving ADD COLUMNS (deleted_at STRING);");
  expectSyntaxValid("hive truncate partition", sql::Dialect::SparkSql, sql::SqlExtension::Hive,
                    "TRUNCATE TABLE test_tb.test_table PARTITION (dt='2025-01-01');");
  expectSyntaxValid("spark begin end block", sql::Dialect::SparkSql, sql::SqlExtension::None,
                    "BEGIN DECLARE y INT DEFAULT 1; END;");

  // 3. PostgreSQL JSON_OBJECT, JSON_TABLE PLAN, ALTER DEFAULT PRIVILEGES
  expectSyntaxValid("pg json_object", sql::Dialect::PostgreSQL, sql::SqlExtension::None,
                    "SELECT JSON_OBJECT('{foo, bar}'), JSON_OBJECT(RETURNING jsonb);");
  expectSyntaxValid("pg json_table plan", sql::Dialect::PostgreSQL, sql::SqlExtension::None,
                    "SELECT * FROM JSON_TABLE('{}', '$' AS root COLUMNS (NESTED '$.a[*]' AS child COLUMNS (a int)) PLAN (root OUTER child) EMPTY ON ERROR) jt;");
  expectSyntaxValid("pg alter default privileges", sql::Dialect::PostgreSQL, sql::SqlExtension::None,
                    "ALTER DEFAULT PRIVILEGES IN SCHEMA s1 GRANT USAGE ON TYPES TO PUBLIC;");

  // 4. openGauss DROP EVENT, SET ROLE PASSWORD, << / >>, PARTITION BY RANGE
  expectSyntaxValid("opengauss drop event", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
                    "DROP EVENT IF EXISTS test_event;");
  expectSyntaxValid("opengauss set role password", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
                    "SET ROLE use_a PASSWORD 'sample_pass';");
  expectSyntaxValid("opengauss shift operator", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
                    "SELECT 1 << 2, 8 >> 1;");
  expectSyntaxValid("opengauss partition by range", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
                    "CREATE TABLE pt (id int, k int) PARTITION BY RANGE (k) (PARTITION p1 VALUES LESS THAN (10));");

  // 5. DuckDB CREATE OR REPLACE TABLE, untyped generated col, RENAME s.a TO c
  expectSyntaxValid("duckdb create or replace table", sql::Dialect::PostgreSQL, sql::SqlExtension::DuckDb,
                    "CREATE OR REPLACE TABLE t1 (a INT);");
  expectSyntaxValid("duckdb untyped generated col", sql::Dialect::PostgreSQL, sql::SqlExtension::DuckDb,
                    "CREATE TABLE t (i INT, j AS (2), k INT);");
  expectSyntaxValid("duckdb rename dotted column", sql::Dialect::PostgreSQL, sql::SqlExtension::DuckDb,
                    "ALTER TABLE test_tbl RENAME s.a TO c;");

  // 6. ClickHouse table functions & ternary ?:
  expectSyntaxValid("clickhouse remote table function", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
                    "SELECT * FROM remote('127.0.0.1', system.one) LIMIT 5;");
  expectSyntaxValid("clickhouse ternary", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
                    "SELECT 1 = 1 ? 'yes' : 'no';");

  // 7. Hive StandardTrim & DROP TABLE PURGE
  expectSyntaxValid("hive trim trailing from", sql::Dialect::SparkSql, sql::SqlExtension::Hive,
                    "SELECT TRIM(TRAILING 'y' FROM 'yyy');");
  expectSyntaxValid("hive drop table purge", sql::Dialect::SparkSql, sql::SqlExtension::Hive,
                    "DROP TABLE IF EXISTS test_db.t_log PURGE;");

  // 8. Oracle KEEP DENSE_RANK & BLOCKCHAIN TABLE, Snowflake contextual id & COPY INTO @stage/, MSSQL GENERATED
  expectSyntaxValid("oracle keep dense_rank", sql::Dialect::Oracle, sql::SqlExtension::None,
                    "SELECT MIN(price) KEEP (DENSE_RANK FIRST ORDER BY product_id) OVER (PARTITION BY category_id) FROM t_product;");
  expectSyntaxValid("oracle blockchain table", sql::Dialect::Oracle, sql::SqlExtension::None,
                    "CREATE BLOCKCHAIN TABLE bc_tbl (a NUMBER) HASHING USING \"SHA2_512\" VERSION \"v1\";");
  expectSyntaxValid("snowflake contextual ids", sql::Dialect::Snowflake, sql::SqlExtension::None,
                    "SELECT EXPR, SCALE, ROUNDING_MODE, SEQUENCE FROM t;");
  expectSyntaxValid("snowflake copy into stage", sql::Dialect::Snowflake, sql::SqlExtension::None,
                    "COPY INTO @stage/ FROM t;");
  expectSyntaxValid("sqlserver alter column generated", sql::Dialect::SQLServer, sql::SqlExtension::None,
                    "ALTER TABLE t1 ALTER COLUMN c1 nvarchar(128) GENERATED ALWAYS AS SUSER_SNAME() START;");

  std::cout << "sql_lab_wave5_test: all checks passed\n";
  return 0;
}
