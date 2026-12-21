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
  // 1. ClickHouse: POSITION(... AS alias) & INTERVAL plural/alias units
  checkSyntax("clickhouse position as alias", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
              "SELECT position(materialize('abc') AS h, lower('B' AS n)) = positionCaseInsensitive(h, n) FROM system.numbers LIMIT 10");
  checkSyntax("clickhouse interval days expr", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
              "SELECT date_add(today(), interval 7 * 4 days)");
  checkSyntax("clickhouse interval yyyy", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
              "SELECT date_add(toDate('2018-01-01'), INTERVAL 3 YYYY)");

  // 2. DuckDB: INSERT INTO t (VALUES ...), EXPORT_STATE
  checkSyntax("duckdb insert parenthesized values", sql::Dialect::PostgreSQL, sql::SqlExtension::DuckDb,
              "INSERT INTO integers (VALUES (1), (2), (3), (NULL))");
  checkSyntax("duckdb aggregate export_state", sql::Dialect::PostgreSQL, sql::SqlExtension::DuckDb,
              "SELECT finalize(median(x) EXPORT_STATE) FROM z");
  checkRootKind("duckdb set search_path function call", sql::Dialect::PostgreSQL, sql::SqlExtension::DuckDb,
                "SET search_path=current_setting('search_path')",
                sql::StatementKind::DialectSession);

  // 3. SparkSQL: UNKNOWN ON ERROR, variant colon path in LATERAL generator
  checkSyntax("sparksql json_exists unknown on error", sql::Dialect::SparkSql, sql::SqlExtension::None,
              "SELECT json_exists('not json', '$.a' UNKNOWN ON ERROR)");
  checkSyntax("sparksql lateral variant_explode colon path", sql::Dialect::SparkSql, sql::SqlExtension::None,
              "SELECT t.key, u.v FROM variant_explode(parse_json('{}')) AS t, LATERAL variant_explode(t.value:b) AS u");

  // 4. MariaDB: CHARSET utf8 BINARY, column COLLATE binary
  checkSyntax("mariadb cast charset binary", sql::Dialect::MariaDB, sql::SqlExtension::None,
              "SELECT collation(cast('a' AS char(10) charset utf8 binary))");
  checkSyntax("mariadb column collate binary", sql::Dialect::MariaDB, sql::SqlExtension::None,
              "CREATE TABLE t1 (a enum('a') CHARACTER SET binary COLLATE binary DEFAULT NULL)");

  // 5. Snowflake: CREATE SEQUENCE WITH ..., JOIN USING (t1.col)
  checkRootKind("snowflake create sequence with", sql::Dialect::Snowflake, sql::SqlExtension::None,
                "CREATE SEQUENCE seq1 WITH START=1 INCREMENT=1 ORDER",
                sql::StatementKind::DialectAdminDdl);
  checkSyntax("snowflake join using qualified col", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "SELECT * FROM t1 INNER JOIN t2 USING (t1.col)");

  // 6. OpenGauss & Oracle
  checkSyntax("opengauss is of type", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
              "SELECT ARRAY[1,2,3]::int[] IS OF (int[]) AS ok");
  checkSyntax("opengauss create table bounded array", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
              "CREATE TABLE array_test (a int[7])");
  checkSyntax("oracle cast default on conversion error", sql::Dialect::Oracle, sql::SqlExtension::None,
              "SELECT CAST('January 15, 1989' AS DATE DEFAULT NULL ON CONVERSION ERROR, 'Month dd, YYYY') FROM DUAL");

  // Negative guards
  checkRejected("mysql select collate binary still rejected", sql::Dialect::MySQL, sql::SqlExtension::None,
                "SELECT 'a' COLLATE BINARY");
  checkRejected("oracle cast invalid default on conversion", sql::Dialect::Oracle, sql::SqlExtension::None,
                "SELECT CAST('x' AS DATE DEFAULT NULL ON BAD ERROR) FROM DUAL");

  if (gFailures != 0) {
    std::cerr << gFailures << " Wave 30 test(s) FAILED\n";
    return EXIT_FAILURE;
  }
  std::cout << "All Wave 30 tests passed.\n";
  return EXIT_SUCCESS;
}
