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
  // 1. ClickHouse: Nothing type, CREATE HYPOTHETICAL PROJECTION, ::Tuple cast, ilike()/like()
  checkSyntax("clickhouse nullable nothing", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
              "SELECT CAST(val AS Nullable(Nothing))");
  checkRootKind("clickhouse create hypothetical projection", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
                "CREATE HYPOTHETICAL PROJECTION IF NOT EXISTS p1 ON example (SELECT region, count(id))",
                sql::StatementKind::DialectAdminDdl);
  checkSyntax("clickhouse tuple cast", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
              "SELECT (1, 'two')::Tuple(id Int64, name String) AS s");
  checkSyntax("clickhouse ilike and like calls", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
              "SELECT ilike(a, b), like(a, b) FROM t");

  // 2. SparkSQL & Hive: CREATE/DROP CATALOG, filter() lambda, .table/.changes members, LEFT SEMI JOIN without ON
  checkRootKind("hive create catalog", sql::Dialect::SparkSql, sql::SqlExtension::Hive,
                "CREATE CATALOG testcat LOCATION '/tmp/testcat' COMMENT 'cat'",
                sql::StatementKind::DialectAdminDdl);
  checkRootKind("hive drop catalog", sql::Dialect::SparkSql, sql::SqlExtension::Hive,
                "DROP CATALOG testcat", sql::StatementKind::DialectAdminDdl);
  checkSyntax("spark filter lambda", sql::Dialect::SparkSql, sql::SqlExtension::None,
              "SELECT filter(arr, x -> x > 2) FROM t");
  checkSyntax("spark member table and changes", sql::Dialect::SparkSql, sql::SqlExtension::None,
              "SELECT * FROM prod.db.table.changes");
  checkSyntax("spark left semi join no on", sql::Dialect::SparkSql, sql::SqlExtension::None,
              "SELECT col1 FROM t1 LEFT SEMI JOIN t2 GROUP BY ALL");

  // 3. OpenGauss: CREATE/DROP ROLE, RLS POLICY, ADD CONSTRAINT ... USING INDEX, column COMMENT
  checkRootKind("opengauss drop role", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
                "DROP ROLE r1", sql::StatementKind::DialectAdminDdl);
  checkRootKind("opengauss create rls policy", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
                "CREATE ROW LEVEL SECURITY POLICY p1 ON t1 AS RESTRICTIVE FOR SELECT TO r1 USING (b >= 20)",
                sql::StatementKind::DialectAdminDdl);
  checkRootKind("opengauss add constraint using index", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
                "ALTER TABLE t1 ADD CONSTRAINT uq1 UNIQUE USING INDEX idx1",
                sql::StatementKind::DialectAdminDdl);
  checkSyntax("opengauss column comment", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
              "CREATE TABLE t1 (id INT COMMENT 'pk', name VARCHAR(20))");

  // 4. Snowflake: DATE_PART('month' FROM ...), AUTOINCREMENT/IDENTITY, TABLE($var)/TABLE(:bind),
  //    RETURNING identifier, SAMPLE ($s) SEED (0), bare INNER JOIN
  checkSyntax("snowflake date_part string unit", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "SELECT DATE_PART('month' FROM CAST('2024-04-08' AS DATE))");
  checkSyntax("snowflake autoincrement column", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "CREATE TABLE t (id INT PRIMARY KEY AUTOINCREMENT)");
  checkSyntax("snowflake table var", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "SELECT * FROM TABLE($MYVAR) WHERE col1 = 10");
  checkSyntax("snowflake table bind", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "SELECT * FROM TABLE(:BINDING)");
  checkSyntax("snowflake returning identifier", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "SELECT returning FROM t");
  checkSyntax("snowflake sample var seed", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "SELECT user_id FROM t SAMPLE BERNOULLI ($s) SEED (0)");
  checkSyntax("snowflake bare inner join", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "SELECT * FROM t1 INNER JOIN t2");

  // 5. MariaDB & MySQL: WEIGHT_STRING(...), comment column identifier
  checkSyntax("mysql weight_string as binary", sql::Dialect::MySQL, sql::SqlExtension::None,
              "SELECT WEIGHT_STRING('ab' AS BINARY(4))");
  checkSyntax("mariadb weight_string level", sql::Dialect::MariaDB, sql::SqlExtension::None,
              "SELECT WEIGHT_STRING(c1 AS CHAR(3) LEVEL 1) FROM t1");
  checkSyntax("mariadb comment column name", sql::Dialect::MariaDB, sql::SqlExtension::None,
              "CREATE TABLE t1 (a VARCHAR(10), comment VARCHAR(128))");

  // 6. SQL Server: DROP INDEX ... WITH (...)
  checkRootKind("sqlserver drop index with", sql::Dialect::SQLServer, sql::SqlExtension::None,
                "DROP INDEX i1 ON t1 WITH (ONLINE = ON, DATA_COMPRESSION = ROW)",
                sql::StatementKind::DialectAdminDdl);

  // 7. DuckDB: DROP PERSISTENT SECRET, DROP TYPE, *COLUMNS(...)
  checkRootKind("duckdb drop persistent secret", sql::Dialect::PostgreSQL, sql::SqlExtension::DuckDb,
                "DROP PERSISTENT SECRET IF EXISTS s1 FROM storage",
                sql::StatementKind::DialectAdminDdl);
  checkRootKind("duckdb drop type", sql::Dialect::PostgreSQL, sql::SqlExtension::DuckDb,
                "DROP TYPE IF EXISTS db1.main.mood", sql::StatementKind::DialectAdminDdl);
  checkSyntax("duckdb star columns", sql::Dialect::PostgreSQL, sql::SqlExtension::DuckDb,
              "SELECT COALESCE(*COLUMNS(['a', 'b'])) FROM t");

  if (gFailures > 0) {
    std::cerr << gFailures << " failure(s)\n";
    return 1;
  }
  std::cout << "sql_lab_wave16_test: all checks passed\n";
  return 0;
}
