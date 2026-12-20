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
  // 1. MariaDB CONVERT(... USING ...) & MySQL/MariaDB SET NAMES / CHARSET
  expectSyntaxValid("mariadb convert using", sql::Dialect::MariaDB, sql::SqlExtension::None,
                    "SELECT CONVERT(REPLACE(EXPORT_SET('a','a','a','','a'),'00','') USING ujis) AS exp;");
  expectSyntaxValid("mariadb set names collate", sql::Dialect::MariaDB, sql::SqlExtension::None,
                    "SET NAMES ujis COLLATE ujis_japanese_ci;");
  expectSyntaxValid("mysql set names", sql::Dialect::MySQL, sql::SqlExtension::None,
                    "SET NAMES utf8mb4 COLLATE utf8mb4_unicode_520_ci;");
  expectSyntaxValid("mysql set character set", sql::Dialect::MySQL, sql::SqlExtension::None,
                    "SET CHARACTER SET utf8mb4;");

  // 2. ClickHouse ==, parametric aggregate fn(p)(args), POSITION(sub IN str)
  expectSyntaxValid("clickhouse double equals", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
                    "SELECT multiIf(1 == 1, 'ok', 'fail');");
  expectSyntaxValid("clickhouse parametric aggregate", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
                    "SELECT quantilesTiming(0.99)(arrayJoin(range(100)));");
  expectSyntaxValid("clickhouse position in", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
                    "SELECT position('/' IN 'Hello/World');");

  // 3. PostgreSQL & openGauss POSITION, CHAR(n CHAR), DROP TYPE
  expectSyntaxValid("pg position", sql::Dialect::PostgreSQL, sql::SqlExtension::None,
                    "SELECT POSITION('a' IN 'abc');");
  expectSyntaxValid("opengauss char semantics", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
                    "CREATE TABLE og_c (id INT, city CHAR(10 CHAR)) WITH (orientation = column);");
  expectSyntaxValid("opengauss drop type", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
                    "DROP TYPE IF EXISTS t1, t2 RESTRICT;");

  // 4. DuckDB structured types & ORDER BY ALL
  expectSyntaxValid("duckdb structured map type", sql::Dialect::PostgreSQL, sql::SqlExtension::DuckDb,
                    "CREATE TABLE d_m (m MAP(VARCHAR, VARCHAR), r ROW(field INTEGER));");
  expectSyntaxValid("duckdb order by all", sql::Dialect::PostgreSQL, sql::SqlExtension::DuckDb,
                    "SELECT a, b FROM t ORDER BY ALL DESC;");

  // 5. Snowflake SHOW, $1/$2, USE, WAREHOUSE/STAGE/SERVICE DDL
  expectSyntaxValid("snowflake show services", sql::Dialect::Snowflake, sql::SqlExtension::None,
                    "SHOW SERVICES EXCLUDE JOBS IN COMPUTE POOL my_pool;");
  expectSyntaxValid("snowflake positional cols", sql::Dialect::Snowflake, sql::SqlExtension::None,
                    "SELECT $1, $2 FROM (VALUES ('a', 'b'), ('c', 'd')) AS a;");
  expectSyntaxValid("snowflake use warehouse", sql::Dialect::Snowflake, sql::SqlExtension::None,
                    "USE WAREHOUSE compute_wh;");
  expectSyntaxValid("snowflake alter warehouse", sql::Dialect::Snowflake, sql::SqlExtension::None,
                    "ALTER WAREHOUSE IF EXISTS wh2 SET WAREHOUSE_SIZE = MEDIUM;");

  // 6. Hive & SparkSQL SHOW, CREATE EXTERNAL TABLE, table options, named windows
  expectSyntaxValid("hive show compactions", sql::Dialect::SparkSql, sql::SqlExtension::Hive,
                    "SHOW COMPACTIONS db1.tbl0;");
  expectSyntaxValid("hive create external table stored by", sql::Dialect::SparkSql, sql::SqlExtension::Hive,
                    "CREATE EXTERNAL TABLE user_log (user_name STRING) STORED BY ICEBERG;");
  expectSyntaxValid("hive create table comment location", sql::Dialect::SparkSql, sql::SqlExtension::Hive,
                    "CREATE TABLE test_loc (data STRING) COMMENT 'desc' LOCATION '/user/hive/test_loc';");
  expectSyntaxValid("spark named window", sql::Dialect::SparkSql, sql::SqlExtension::None,
                    "SELECT a, rank() OVER w AS rk FROM t WINDOW w AS (PARTITION BY a ORDER BY b);");

  std::cout << "sql_lab_wave2_test: all checks passed\n";
  return 0;
}
