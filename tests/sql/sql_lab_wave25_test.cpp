// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/compiler/ast_dialect_statements.hpp"
#include "quesail/sql/compiler/compiler.hpp"
#include <cstdlib>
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
  if (!res->syntaxValid) {
    fail(name, "syntax invalid:" + formatDiags(res->diagnostics));
  }
}

void checkRejected(std::string_view name, sql::Dialect dialect, sql::SqlExtension ext,
                   const std::string &query) {
  sql::LanguageOptions options;
  options.extension = ext;
  const auto res = sql::compile(dialect, query, options);
  if (res->ok()) {
    fail(name, "expected rejection, but query succeeded");
  }
}

void checkRootKind(std::string_view name, sql::Dialect dialect, sql::SqlExtension ext,
                   const std::string &query, sql::StatementKind expected) {
  sql::LanguageOptions options;
  options.extension = ext;
  const auto res = sql::compile(dialect, query, options);
  if (!res->syntaxValid) {
    fail(name, "syntax invalid:" + formatDiags(res->diagnostics));
    return;
  }
  if (res->model.roots.size() != 1) {
    fail(name, "expected 1 root, got " + std::to_string(res->model.roots.size()));
    return;
  }
  const auto &root = res->model.at(res->model.roots.front() - 1);
  if (root.kind != expected) {
    fail(name, "expected " + std::string(sql::statementKindName(expected)) +
                   ", got " + std::string(sql::statementKindName(root.kind)));
  }
}

} // namespace

int main() {
  // 1. MySQL & MariaDB
  checkSyntax("mysql key_block_size storage option", sql::Dialect::MySQL, sql::SqlExtension::None,
              "CREATE TABLE t4 (c1 INT PRIMARY KEY) ENGINE=InnoDB ROW_FORMAT=COMPRESSED KEY_BLOCK_SIZE=8");
  checkSyntax("mariadb show fields where type eq", sql::Dialect::MariaDB, sql::SqlExtension::None,
              "SHOW FIELDS FROM employees WHERE Type = 'int(10)'");
  checkSyntax("mariadb show fields where type like", sql::Dialect::MariaDB, sql::SqlExtension::None,
              "SHOW FIELDS FROM employees WHERE Type LIKE 'Varchar%'");

  // 2. ClickHouse
  checkSyntax("clickhouse create database double-quoted comment", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
              "CREATE DATABASE db_name COMMENT \"DoubleQuoted three words\"");
  checkSyntax("clickhouse generate_series table function alias cols", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
              "SELECT generate_series FROM generate_series(0, 10) AS g(x)");
  checkSyntax("clickhouse cte values without row", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
              "WITH t(a, b) AS (VALUES (1, 'x'), (2, 'y')) SELECT * FROM t");
  checkSyntax("clickhouse from values without row", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
              "SELECT * FROM (VALUES (1, 'x'), (2, 'y')) AS _values");

  // 3. Snowflake
  checkSyntax("snowflake trailing comma select list", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "SELECT a, b, FROM c");
  checkSyntax("snowflake structured types", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "CREATE TABLE t (a ARRAY(INT), b ARRAY(ARRAY(INT)), c OBJECT(x INT), d MAP(VARCHAR, INT))");
  checkSyntax("snowflake cast object type", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "SELECT CAST(OBJECT_CONSTRUCT('a', 1) AS OBJECT(a CHAR NOT NULL))");
  checkRootKind("snowflake alter table set comment", sql::Dialect::Snowflake, sql::SqlExtension::None,
                "ALTER TABLE foo SET COMMENT = 'bar'", sql::StatementKind::DialectAdminDdl);
  checkRootKind("snowflake alter table drop multiple columns", sql::Dialect::Snowflake, sql::SqlExtension::None,
                "ALTER TABLE foo DROP COLUMN col1, col2", sql::StatementKind::DialectAdminDdl);
  checkSyntax("snowflake limit empty string", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "SELECT * FROM tbl LIMIT ''");

  // 4. SQL Server
  checkSyntax("sqlserver extended option hints", sql::Dialect::SQLServer, sql::SqlExtension::None,
              "SELECT * FROM t1 OPTION (PARAMETERIZATION SIMPLE, RECOMPILE, USE PLAN N'zzz', MAXRECURSION 10)");
  checkSyntax("sqlserver option label", sql::Dialect::SQLServer, sql::SqlExtension::None,
              "SELECT * FROM t1 OPTION (LABEL = 'TabelT1')");
  checkSyntax("sqlserver option expand views robust plan", sql::Dialect::SQLServer, sql::SqlExtension::None,
              "SELECT * FROM t1 OPTION (EXPAND VIEWS, ROBUST PLAN, NO_PERFORMANCE_SPOOL, MAX_GRANT_PERCENT = 25)");

  // 5. SparkSQL & Hive
  checkRootKind("sparksql create table as values", sql::Dialect::SparkSql, sql::SqlExtension::None,
                "CREATE TABLE t AS VALUES (CAST(1 AS DOUBLE), CAST(5 AS DOUBLE)), (CAST(2 AS DOUBLE), CAST(6 AS DOUBLE))",
                sql::StatementKind::DialectAdminDdl);
  checkSyntax("hive uniontype structured type", sql::Dialect::SparkSql, sql::SqlExtension::Hive,
              "CREATE TABLE test_uniontype (col UNIONTYPE<INT, STRING>)");

  // Negative guards
  checkRejected("sqlserver random option hint rejected", sql::Dialect::SQLServer, sql::SqlExtension::None,
                "SELECT 1 OPTION (SOME_RANDOM_HINT)");
  checkRejected("postgres trailing comma rejected", sql::Dialect::PostgreSQL, sql::SqlExtension::None,
                "SELECT a, FROM t");
  checkRejected("oracle optimizer hint rejected", sql::Dialect::Oracle, sql::SqlExtension::None,
                "SELECT /*+ LEADING(a, b) */ * FROM a JOIN b ON a.id = b.id");
  checkRejected("mysql executable comment rejected", sql::Dialect::MySQL, sql::SqlExtension::None,
                "SELECT 1 /*!80000 + 2 */");

  if (gFailures > 0) {
    std::cerr << gFailures << " failure(s)\n";
    return 1;
  }
  std::cout << "sql_lab_wave25_test: all checks passed\n";
  return 0;
}
