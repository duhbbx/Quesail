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
  // 1. DuckDB: struct column field access, distinct 3-part catalogs, GROUP BY NULL, STRING_AGG 1-arg, ALTER RENAME TO db.t2
  checkOk("duckdb struct column field access", sql::Dialect::PostgreSQL, sql::SqlExtension::DuckDb,
          "SELECT a.x FROM (SELECT {'x': 1, 'y': 2, 'z': 3} AS a)");
  checkSyntax("duckdb distinct 3-part catalog tables", sql::Dialect::PostgreSQL, sql::SqlExtension::DuckDb,
              "SELECT db1.s1.t.c FROM db1.s1.t, db2.s1.t");
  checkOk("duckdb group by null", sql::Dialect::PostgreSQL, sql::SqlExtension::DuckDb,
          "SELECT 1 GROUP BY NULL");
  checkOk("duckdb string_agg 1-arg", sql::Dialect::PostgreSQL, sql::SqlExtension::DuckDb,
          "SELECT STRING_AGG(x) FROM (SELECT 'a' AS x) t");
  checkRootKind("duckdb alter rename qualified", sql::Dialect::PostgreSQL, sql::SqlExtension::DuckDb,
                "ALTER TABLE \"db\".\"t1\" RENAME TO \"db\".\"t2\"",
                sql::StatementKind::DialectAdminDdl);

  // 2. ClickHouse: out-of-range GROUP BY position, DateTime('Asia/Shanghai'), MODIFY SQL SECURITY
  checkOk("clickhouse group by out of range position", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
          "SELECT 11 AS z FROM (SELECT 2 UNION ALL SELECT 3) GROUP BY 42, 43, 44 WITH TOTALS");
  checkOk("clickhouse datetime string timezone", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
          "CREATE TABLE foo_protocol (value DateTime('Asia/Shanghai')) ENGINE = Memory");
  checkRootKind("clickhouse alter modify sql security", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
                "ALTER TABLE v MODIFY SQL SECURITY DEFINER DEFINER=CURRENT_USER",
                sql::StatementKind::DialectAdminDdl);

  // 3. Built-in arities & SparkSQL inline(input => ...) & Snowflake COPY GRANTS/TAGS
  checkOk("snowflake round 3-arg rounding mode", sql::Dialect::Snowflake, sql::SqlExtension::None,
          "SELECT ROUND(123.456, 2, 'HALF_AWAY_FROM_ZERO')");
  checkRootKind("snowflake create table copy grants copy tags", sql::Dialect::Snowflake, sql::SqlExtension::None,
                "CREATE OR REPLACE TABLE foo (a INT) COPY GRANTS COPY TAGS",
                sql::StatementKind::DialectAdminDdl);
  checkOk("mariadb date_format 3-arg locale", sql::Dialect::MariaDB, sql::SqlExtension::None,
          "SELECT DATE_FORMAT('2024-01-02', '%W', 'en_US')");
  checkOk("sparksql inline_outer input named arg", sql::Dialect::SparkSql, sql::SqlExtension::None,
          "SELECT * FROM inline_outer(input => array(struct(1, 'a'), struct(2, 'b')))");

  // Negative guards
  checkRejected("duckdb unknown table qualifier still rejected", sql::Dialect::PostgreSQL, sql::SqlExtension::DuckDb,
                "SELECT no_such_tbl.x FROM (SELECT 1 AS a) t");
  checkRejected("postgres group by null still rejected", sql::Dialect::PostgreSQL, sql::SqlExtension::None,
                "SELECT 1 GROUP BY NULL");
  checkRejected("mysql date_format 3-arg still rejected", sql::Dialect::MySQL, sql::SqlExtension::None,
                "SELECT DATE_FORMAT('2024-01-02', '%W', 'en_US')");

  if (gFailures != 0) {
    std::cerr << gFailures << " Wave 31 test(s) FAILED\n";
    return EXIT_FAILURE;
  }
  std::cout << "All Wave 31 tests passed.\n";
  return EXIT_SUCCESS;
}
