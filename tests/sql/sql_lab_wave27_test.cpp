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
  // 1. SparkSQL & DuckDB: [APPROX] NEAREST BY + SparkSQL LEFT JOIN LATERAL + INSERT REPLACE WHERE
  checkSyntax("sparksql approx nearest by similarity", sql::Dialect::SparkSql, sql::SqlExtension::None,
              "SELECT u.user_id, p.product FROM users u JOIN products p APPROX NEAREST 1 BY SIMILARITY -abs(u.score - p.pscore)");
  checkSyntax("sparksql left join lateral no on", sql::Dialect::SparkSql, sql::SqlExtension::None,
              "SELECT * FROM t1 LEFT JOIN LATERAL (SELECT MIN(c2) FROM t2 WHERE c1 = t1.c1 GROUP BY c1)");
  checkSyntax("duckdb nearest by distance", sql::Dialect::PostgreSQL, sql::SqlExtension::DuckDb,
              "SELECT * FROM a JOIN b NEAREST 1 BY DISTANCE ABS(a.id - b.id)");
  checkSyntax("duckdb left join subquery nearest by", sql::Dialect::PostgreSQL, sql::SqlExtension::DuckDb,
              "SELECT * FROM a LEFT JOIN (SELECT * FROM b WHERE id > 0) AS b NEAREST 1 BY DISTANCE ABS(a.id - b.id)");
  checkRootKind("sparksql insert replace where", sql::Dialect::SparkSql, sql::SqlExtension::None,
                "INSERT INTO persons REPLACE WHERE ssn = 123456789 SELECT * FROM persons_new",
                sql::StatementKind::DialectDml);
  checkRootKind("sparksql insert by name replace where", sql::Dialect::SparkSql, sql::SqlExtension::None,
                "INSERT INTO prod.db.persons BY NAME REPLACE WHERE ssn = 123 SELECT * FROM prod.db.new_persons",
                sql::StatementKind::DialectDml);

  // 2. SQL Server: TOP WITH APPROXIMATE & ORDER BY ALL
  checkSyntax("sqlserver top with approximate", sql::Dialect::SQLServer, sql::SqlExtension::None,
              "SELECT TOP(@top) WITH APPROXIMATE * FROM Products ORDER BY Price");
  checkSyntax("sqlserver order by all", sql::Dialect::SQLServer, sql::SqlExtension::None,
              "SELECT c1, c2 FROM t1 ORDER BY ALL");

  // 3. ClickHouse
  checkRootKind("clickhouse insert nested dot cols", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
                "INSERT INTO t (n.a, n.b) VALUES (1, [1, 2])",
                sql::StatementKind::DialectDml);
  checkRootKind("clickhouse alter table materialize column", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
                "ALTER TABLE x MATERIALIZE COLUMN col_name IN PARTITION ID 'p1'",
                sql::StatementKind::DialectAdminDdl);
  checkRootKind("clickhouse create table constraint assume", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
                "CREATE TABLE t (a UInt32, CONSTRAINT c1 ASSUME a > 5) ENGINE=MergeTree ORDER BY a",
                sql::StatementKind::DialectAdminDdl);
  checkRootKind("clickhouse create table constraint check select", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
                "CREATE TABLE t (a UInt32, CONSTRAINT t CHECK (SELECT 1)) ENGINE=MergeTree ORDER BY a",
                sql::StatementKind::DialectAdminDdl);

  // 4. Snowflake scripting BEGIN ... END (preserving BEGIN; / BEGIN TRANSACTION;)
  checkRootKind("snowflake scripting begin end", sql::Dialect::Snowflake, sql::SqlExtension::None,
                "BEGIN SELECT 1; EXCEPTION WHEN OTHER THEN SELECT 2; RAISE EX_1; END",
                sql::StatementKind::RoutineBlock);
  checkRootKind("snowflake begin stays transaction", sql::Dialect::Snowflake, sql::SqlExtension::None,
                "BEGIN;", sql::StatementKind::Transaction);
  checkRootKind("snowflake begin transaction stays transaction", sql::Dialect::Snowflake, sql::SqlExtension::None,
                "BEGIN TRANSACTION;", sql::StatementKind::Transaction);

  // 5. MariaDB & MySQL
  checkSyntax("mariadb comma separated table options", sql::Dialect::MariaDB, sql::SqlExtension::None,
              "CREATE TABLE t1 (a VARCHAR(10)) CHARACTER SET utf8, CHARACTER SET utf8");
  checkSyntax("mysql index named index", sql::Dialect::MySQL, sql::SqlExtension::None,
              "CREATE TABLE foo (bar INT, INDEX index (bar))");
  checkSyntax("mysql index named index using hash", sql::Dialect::MySQL, sql::SqlExtension::None,
              "CREATE TABLE tb (id INT, INDEX index USING HASH (id))");

  // Negative guards
  checkRejected("sqlserver random option hint rejected", sql::Dialect::SQLServer, sql::SqlExtension::None,
                "SELECT 1 OPTION (SOME_RANDOM_HINT)");
  checkRejected("oracle optimizer hint rejected", sql::Dialect::Oracle, sql::SqlExtension::None,
                "SELECT /*+ LEADING(a, b) */ * FROM a JOIN b ON a.id = b.id");
  checkRejected("mysql executable comment rejected", sql::Dialect::MySQL, sql::SqlExtension::None,
                "SELECT 1 /*!80000 + 2 */");

  if (gFailures > 0) {
    std::cerr << gFailures << " failure(s)\n";
    return 1;
  }
  std::cout << "sql_lab_wave27_test: all checks passed\n";
  return 0;
}
