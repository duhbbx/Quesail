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

void checkOk(std::string_view name, sql::Dialect dialect, sql::SqlExtension ext,
             const std::string &query) {
  sql::LanguageOptions options;
  options.extension = ext;
  const auto res = sql::compile(dialect, query, options);
  if (!res->ok()) {
    fail(name, "expected ok:" + formatDiags(res->diagnostics));
  }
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
  // 1. ClickHouse inline aliases, ROW alias, and CREATE TABLE extensions
  checkOk("clickhouse inline alias LIKE", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
          "SELECT '{a}' AS x, x LIKE (x AS pat), materialize(x) LIKE pat");
  checkOk("clickhouse inline alias function args", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
          "SELECT positionUTF8(materialize('a') AS h, lowerUTF8('b' AS n)) = positionCaseInsensitiveUTF8(h, n)");
  checkSyntax("clickhouse row alias", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
              "SELECT ROW_NUMBER() OVER (PARTITION BY col_1) AS row FROM t QUALIFY row = 1");
  checkRootKind("clickhouse create table engine no eq and unparen check", sql::Dialect::MySQL,
                sql::SqlExtension::ClickHouse,
                "CREATE TABLE t (a UInt32, CONSTRAINT c CHECK a < 10) ENGINE MergeTree() ORDER BY a",
                sql::StatementKind::DialectAdminDdl);
  checkRootKind("clickhouse create table empty as select", sql::Dialect::MySQL,
                sql::SqlExtension::ClickHouse,
                "CREATE TABLE t (a String) EMPTY AS SELECT * FROM dummy",
                sql::StatementKind::DialectAdminDdl);
  checkRootKind("clickhouse create table as select comment", sql::Dialect::MySQL,
                sql::SqlExtension::ClickHouse,
                "CREATE TABLE a ENGINE=Memory AS (SELECT 1 AS c) COMMENT 'foo'",
                sql::StatementKind::DialectAdminDdl);
  checkRejected("clickhouse missing column still rejected", sql::Dialect::MySQL,
                sql::SqlExtension::ClickHouse, "SELECT missing_col");

  // 2. MariaDB sibling DEFAULT, WITH RECURSIVE, bare-word SET, SHOW extensions
  checkOk("mariadb default sibling col func", sql::Dialect::MariaDB, sql::SqlExtension::None,
          "CREATE TABLE t1 (a VARCHAR(10), mn VARCHAR(10) DEFAULT LIKE_RANGE_MIN(a,10))");
  checkOk("mariadb default sibling col expr", sql::Dialect::MariaDB, sql::SqlExtension::None,
          "CREATE TABLE t1 (i INT, j INT DEFAULT (i+1))");
  checkRejected("mariadb default missing col still rejected", sql::Dialect::MariaDB,
                sql::SqlExtension::None, "CREATE TABLE t1 (a INT DEFAULT missing_col)");
  checkOk("mariadb set bare charset", sql::Dialect::MariaDB, sql::SqlExtension::None,
          "SET character_set_connection = ujis");
  checkOk("mariadb set bare collation", sql::Dialect::MariaDB, sql::SqlExtension::None,
          "SET @@collation_connection = utf8_unicode_ci");
  checkSyntax("mariadb with recursive star seed", sql::Dialect::MariaDB, sql::SqlExtension::None,
              "WITH RECURSIVE tree_of_a AS (SELECT *, CAST(id AS CHAR(200)) AS path FROM t2 "
              "UNION ALL SELECT t2.*, CONCAT(tree_of_a.path, ',', t2.id) FROM t2 "
              "JOIN tree_of_a ON t2.parent = tree_of_a.id) SELECT * FROM tree_of_a");
  checkRootKind("mariadb show table types", sql::Dialect::MariaDB, sql::SqlExtension::None,
                "SHOW TABLE TYPES", sql::StatementKind::DialectSession);
  checkRootKind("mariadb show create package", sql::Dialect::MariaDB, sql::SqlExtension::None,
                "SHOW CREATE PACKAGE employee_tools", sql::StatementKind::Inspect);
  checkRootKind("mariadb show create package body", sql::Dialect::MariaDB, sql::SqlExtension::None,
                "SHOW CREATE PACKAGE BODY employee_tools", sql::StatementKind::Inspect);
  checkRootKind("mariadb show engine rocksdb status", sql::Dialect::MariaDB, sql::SqlExtension::None,
                "SHOW ENGINE ROCKSDB STATUS", sql::StatementKind::DialectSession);

  // 3. DuckDB multi-dim fixed arrays & $foo named params (preserving $tag$...$tag$)
  checkOk("duckdb multi-dim array cast", sql::Dialect::PostgreSQL, sql::SqlExtension::DuckDb,
          "SELECT ARRAY[[[1]]]::INT[1][1][1]");
  checkOk("duckdb dollar named params", sql::Dialect::PostgreSQL, sql::SqlExtension::DuckDb,
          "SELECT $foo, $bar");
  checkOk("duckdb dollar quoted string preserved", sql::Dialect::PostgreSQL, sql::SqlExtension::DuckDb,
          "SELECT $tag$hello$tag$");

  // 4. SparkSQL GLOBAL TEMPORARY VIEW & nested RENAME COLUMN
  checkSyntax("sparksql create global temporary view", sql::Dialect::SparkSql, sql::SqlExtension::None,
              "CREATE OR REPLACE GLOBAL TEMPORARY VIEW v AS SELECT 1");
  checkSyntax("sparksql create global temporary view if not exists", sql::Dialect::SparkSql, sql::SqlExtension::None,
              "CREATE GLOBAL TEMPORARY VIEW IF NOT EXISTS v AS SELECT 1");
  checkSyntax("sparksql rename nested column", sql::Dialect::SparkSql, sql::SqlExtension::None,
              "ALTER TABLE prod.db.sample RENAME COLUMN location.lat TO latitude");

  // 5. Hive CREATE VIEW PARTITIONED ON
  checkSyntax("hive create view partitioned on", sql::Dialect::SparkSql, sql::SqlExtension::Hive,
              "CREATE VIEW v PARTITIONED ON (ds) AS SELECT key, value, ds FROM t");

  // 6. Oracle parenthesized scalar subquery set-op (hint remains rejected)
  checkOk("oracle paren scalar subquery union", sql::Dialect::Oracle, sql::SqlExtension::None,
          "SELECT ((SELECT 'y' FROM dual) UNION (SELECT 'n' FROM dual)) FROM dual");
  checkRejected("oracle hint stays rejected", sql::Dialect::Oracle, sql::SqlExtension::None,
                "SELECT /*+ INDEX(t) */ 1 FROM t");

  // 7. SQL Server JSON_VALUE string input with RETURNING
  checkOk("sqlserver json_value string returning time", sql::Dialect::SQLServer, sql::SqlExtension::None,
          "SELECT JSON_VALUE('c', '$' RETURNING TIME)");

  if (gFailures != 0) {
    std::cerr << gFailures << " Wave 32 test(s) FAILED\n";
    return EXIT_FAILURE;
  }
  std::cout << "All Wave 32 tests passed.\n";
  return EXIT_SUCCESS;
}
