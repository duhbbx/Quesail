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

void checkRootCount(std::string_view name, sql::Dialect dialect, sql::SqlExtension ext,
                    const std::string &query, std::size_t expected) {
  sql::LanguageOptions options;
  options.extension = ext;
  const auto res = sql::compile(dialect, query, options);
  if (!res->syntaxValid) {
    fail(name, "syntax invalid:" + formatDiags(res->diagnostics));
    return;
  }
  if (res->model.roots.size() != expected) {
    fail(name, "expected " + std::to_string(expected) + " roots, got " +
                   std::to_string(res->model.roots.size()));
  }
}

} // namespace

int main() {
  // 1. SQL Server: GO batch separators & CREATE DATABASE WITH
  checkRootCount("sqlserver multi-batch go", sql::Dialect::SQLServer, sql::SqlExtension::None,
                 "CREATE TABLE #recent (id INT)\nGO\nINSERT INTO #recent VALUES (1)\nGO\nSELECT * FROM #recent", 3);
  checkRootCount("sqlserver select go not alias", sql::Dialect::SQLServer, sql::SqlExtension::None,
                 "SELECT 1\nGO\nSELECT 2", 2);
  checkRootKind("sqlserver create database with ledger", sql::Dialect::SQLServer, sql::SqlExtension::None,
                "CREATE DATABASE db WITH CATALOG_COLLATION = SQL_Latin1_General_CP1_CI_AS, LEDGER = OFF",
                sql::StatementKind::DialectAdminDdl);

  // 2. DuckDB & SparkSQL: PIVOT / UNPIVOT
  checkSyntax("duckdb pivot enum", sql::Dialect::PostgreSQL, sql::SqlExtension::DuckDb,
              "SELECT * FROM t PIVOT(SUM(y) FOR foo IN y_enum)");
  checkSyntax("duckdb pivot quarter aliases", sql::Dialect::PostgreSQL, sql::SqlExtension::DuckDb,
              "SELECT * FROM produce PIVOT(SUM(sales) FOR quarter IN ('Q1' AS q1, 'Q2' AS q2))");
  checkSyntax("sparksql pivot", sql::Dialect::SparkSql, sql::SqlExtension::None,
              "SELECT * FROM person PIVOT (SUM(age) AS a FOR name IN ('John', 'Mike'))");

  // 3. Snowflake
  checkRootKind("snowflake temp file format", sql::Dialect::Snowflake, sql::SqlExtension::None,
                "CREATE TEMPORARY FILE FORMAT ff1 TYPE=PARQUET COMPRESSION=auto",
                sql::StatementKind::DialectAdminDdl);
  checkRootKind("snowflake temp stage", sql::Dialect::Snowflake, sql::SqlExtension::None,
                "CREATE TEMPORARY STAGE stage1 FILE_FORMAT=(TYPE=PARQUET)",
                sql::StatementKind::DialectAdminDdl);
  checkRootKind("snowflake view copy grants", sql::Dialect::Snowflake, sql::SqlExtension::None,
                "CREATE OR REPLACE VIEW foo (uid) COPY GRANTS AS (SELECT 1)",
                sql::StatementKind::DialectAdminDdl);
  checkRootKind("snowflake dynamic table trailing cols", sql::Dialect::Snowflake, sql::SqlExtension::None,
                "CREATE DYNAMIC TABLE dt TARGET_LAG='1 minute' WAREHOUSE=my_wh (id) AS SELECT 1",
                sql::StatementKind::Create);
  checkRootKind("snowflake alter table add if not exists", sql::Dialect::Snowflake, sql::SqlExtension::None,
                "ALTER TABLE foo ADD col1 INT, IF NOT EXISTS col2 INT",
                sql::StatementKind::DialectAdminDdl);
  checkRootKind("snowflake alter table add tagged cols", sql::Dialect::Snowflake, sql::SqlExtension::None,
                "ALTER TABLE foo ADD col1 VARCHAR NOT NULL TAG (key1='v1'), col2 VARCHAR NOT NULL TAG (key2='v2')",
                sql::StatementKind::DialectAdminDdl);
  checkSyntax("snowflake bare left outer join", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "SELECT * FROM t1 LEFT OUTER JOIN t2");

  // 4. ClickHouse
  checkRootKind("clickhouse create user", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
                "CREATE USER yet_another_user", sql::StatementKind::DialectAdminDdl);
  checkSyntax("clickhouse global left any join bare", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
              "SELECT * FROM foo GLOBAL LEFT ANY JOIN bla");
  checkSyntax("clickhouse parameterized view", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
              "SELECT event_id FROM \"analytics\".\"sum\"(final = 1)");

  // 5. MySQL
  checkRootKind("mysql alter table add col engine", sql::Dialect::MySQL, sql::SqlExtension::None,
                "ALTER TABLE t ADD COLUMN x INT, ENGINE=InnoDB ROW_FORMAT=DYNAMIC",
                sql::StatementKind::DialectAdminDdl);
  checkRootKind("mysql alter table add col lock engine", sql::Dialect::MySQL, sql::SqlExtension::None,
                "ALTER TABLE t ADD COLUMN x INT, LOCK=NONE, ENGINE=InnoDB ROW_FORMAT=DYNAMIC",
                sql::StatementKind::DialectAdminDdl);

  // Negative guards
  checkRejected("mysql alter add col optimize partition rejected", sql::Dialect::MySQL, sql::SqlExtension::None,
                "ALTER TABLE sales ADD COLUMN note INT, OPTIMIZE PARTITION ALL");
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
  std::cout << "sql_lab_wave26_test: all checks passed\n";
  return 0;
}
