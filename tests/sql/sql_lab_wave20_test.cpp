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

void checkValid(std::string_view name, sql::Dialect dialect, sql::SqlExtension ext,
                const std::string &query) {
  sql::LanguageOptions options;
  options.extension = ext;
  const auto res = sql::compile(dialect, query, options);
  if (!res->ok()) {
    fail(name, "unexpected diagnostic:" + formatDiags(res->diagnostics));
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
  // 1. MariaDB & MySQL: /*M!...*/, CREATE OR REPLACE SERVER/EVENT, REPAIR/OPTIMIZE/KILL, COMPRESSED, POSITION(... IN ...), XA
  checkSyntax("mariadb executable comment", sql::Dialect::MariaDB, sql::SqlExtension::None,
              "SELECT 1 /*M!!999999 +1 */");
  checkRootKind("mariadb create or replace server", sql::Dialect::MariaDB, sql::SqlExtension::None,
                "CREATE OR REPLACE SERVER s1 FOREIGN DATA WRAPPER mysql OPTIONS (HOST 'localhost')",
                sql::StatementKind::DialectAdminDdl);
  checkRootKind("mariadb create or replace event", sql::Dialect::MariaDB, sql::SqlExtension::None,
                "CREATE OR REPLACE EVENT ev1 ON SCHEDULE EVERY 1 SECOND DO SELECT 1",
                sql::StatementKind::DialectAdminDdl);
  checkRootKind("mariadb repair table", sql::Dialect::MariaDB, sql::SqlExtension::None,
                "REPAIR TABLE t1", sql::StatementKind::DialectMaintenance);
  checkSyntax("mariadb blob compressed", sql::Dialect::MariaDB, sql::SqlExtension::None,
              "CREATE TABLE t1 (b BLOB COMPRESSED)");
  checkSyntax("mariadb position in", sql::Dialect::MariaDB, sql::SqlExtension::None,
              "SELECT POSITION('Y' IN c) FROM t");
  checkRootKind("mysql xa commit", sql::Dialect::MySQL, sql::SqlExtension::None,
                "XA COMMIT 'tx1' ONE PHASE", sql::StatementKind::DialectSession);
  checkRootKind("mariadb xa rollback", sql::Dialect::MariaDB, sql::SqlExtension::None,
                "XA ROLLBACK 'tx1'", sql::StatementKind::DialectSession);

  // 2. SparkSQL & Snowflake: parenthesized join groups before ASOF JOIN / MATCH_CONDITION, JSON_OBJECT/JSON_QUERY
  checkSyntax("sparksql join group asof", sql::Dialect::SparkSql, sql::SqlExtension::None,
              "SELECT d.k, z.k FROM ((using_right r LEFT JOIN using_keys d USING (k)) JOIN using_keys y ON y.k = 1) ASOF JOIN using_left z MATCH_CONDITION (y.k <= z.k) ON y.k = z.k");
  checkSyntax("snowflake asof match_condition", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "SELECT * FROM t ASOF JOIN u MATCH_CONDITION (t.ts <= u.ts) ON t.id = u.id");
  checkSyntax("sparksql json_object value format json", sql::Dialect::SparkSql, sql::SqlExtension::None,
              "SELECT json_object('a' VALUE '{\"b\":1}' FORMAT JSON, 'c': 2)");
  checkSyntax("sparksql json_query on error", sql::Dialect::SparkSql, sql::SqlExtension::None,
              "SELECT json_query('not json', '$.a' EMPTY OBJECT ON ERROR)");

  // 3. DuckDB: DISTINCT ON relaxed order, VALUES row source, EXECUTE, CREATE VIEW WITH (...), USING SAMPLE
  checkValid("duckdb distinct on ordinal", sql::Dialect::PostgreSQL, sql::SqlExtension::DuckDb,
             "SELECT DISTINCT ON (1) i % 2, i FROM integers WHERE i < 3 ORDER BY i");
  checkSyntax("duckdb from values", sql::Dialect::PostgreSQL, sql::SqlExtension::DuckDb,
              "SELECT col FROM VALUES (0), (1), (2) AS tab(col)");
  checkRootKind("duckdb execute", sql::Dialect::PostgreSQL, sql::SqlExtension::DuckDb,
                "EXECUTE v2(1)", sql::StatementKind::DialectSession);
  checkRootKind("duckdb create view with options", sql::Dialect::PostgreSQL, sql::SqlExtension::DuckDb,
                "CREATE VIEW v WITH (\"defer_binding\" = TRUE) AS SELECT * FROM t",
                sql::StatementKind::DialectAdminDdl);
  checkSyntax("duckdb using sample", sql::Dialect::PostgreSQL, sql::SqlExtension::DuckDb,
              "SELECT * FROM tbl USING SAMPLE reservoir(50 ROWS) REPEATABLE (100)");

  // 4. SQL Server: LEDGER / TRANSACTION_ID / PERIOD FOR SYSTEM_TIME, SET NOEXEC/LANGUAGE
  checkSyntax("sqlserver ledger temporal table", sql::Dialect::SQLServer, sql::SqlExtension::None,
              "CREATE TABLE t (COL0 INT PRIMARY KEY, SYS_START DATETIME2(7) GENERATED ALWAYS AS ROW START NOT NULL, "
              "SYS_END DATETIME2(7) GENERATED ALWAYS AS ROW END NOT NULL, "
              "TX_START BIGINT GENERATED ALWAYS AS TRANSACTION_ID START NOT NULL, "
              "TX_END BIGINT GENERATED ALWAYS AS TRANSACTION_ID END, "
              "PERIOD FOR SYSTEM_TIME (SYS_START, SYS_END)) "
              "WITH (SYSTEM_VERSIONING = ON (HISTORY_TABLE = dbo.t_history), LEDGER = ON (APPEND_ONLY = ON))");
  checkRootKind("sqlserver set noexec", sql::Dialect::SQLServer, sql::SqlExtension::None,
                "SET NOEXEC ON", sql::StatementKind::DialectSession);
  checkRootKind("sqlserver set language", sql::Dialect::SQLServer, sql::SqlExtension::None,
                "SET LANGUAGE Italian", sql::StatementKind::DialectSession);

  // 5. ClickHouse: json.a.b[].c, xor(), PROJECTION ... WITH SETTINGS (...)
  checkSyntax("clickhouse empty subscript", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
              "SELECT json.a.b[].c, json.a.b[][]");
  checkSyntax("clickhouse xor call", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
              "SELECT xor(0, 1, 1, 0)");
  checkSyntax("clickhouse projection with settings", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
              "CREATE TABLE example_13 (id UInt64, region String, PROJECTION p1 (SELECT region GROUP BY region) WITH SETTINGS (index_granularity = 64)) ENGINE = MergeTree()");

  // Negative guards: preserve existing strict rejections
  checkRejected("mysql executable comment rejected", sql::Dialect::MySQL, sql::SqlExtension::None,
                "SELECT 1 /*!80000 + 2 */");
  checkRejected("postgres distinct on mismatch rejected", sql::Dialect::PostgreSQL, sql::SqlExtension::None,
                "SELECT DISTINCT ON (dept_id) dept_id, id FROM employees ORDER BY id");
  checkRejected("postgres not operand without parens rejected", sql::Dialect::PostgreSQL, sql::SqlExtension::None,
                "SELECT c = NOT (a <= b) AS result FROM comparisons ORDER BY a, b, c");
  checkRejected("oracle optimizer hint rejected", sql::Dialect::Oracle, sql::SqlExtension::None,
                "SELECT /*+ LEADING(a, b) */ * FROM a JOIN b ON a.id = b.id");

  if (gFailures > 0) {
    std::cerr << gFailures << " failure(s)\n";
    return 1;
  }
  std::cout << "sql_lab_wave20_test: all checks passed\n";
  return 0;
}
