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
  // 1. ClickHouse: any() call, TRIM(LEADING|TRAILING|BOTH ... FROM ...)
  checkSyntax("clickhouse any call", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
              "SELECT any(y) FROM t");
  checkSyntax("clickhouse trim leading from", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
              "SELECT TRIM(LEADING '(' FROM '(Hello)')");
  checkSyntax("clickhouse trim trailing from", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
              "SELECT TRIM(TRAILING ')' FROM '(Hello)')");

  // 2. MySQL & MariaDB: MID/SUBSTR(... FROM ... FOR ...), GRANT ON PROCEDURE/FUNCTION, CTAS (SELECT ...)
  checkSyntax("mysql mid from for", sql::Dialect::MySQL, sql::SqlExtension::None,
              "SELECT MID(1 FROM 2 FOR 3), SUBSTR('abcdef' FROM 2 FOR 3)");
  checkRootKind("mysql grant on procedure", sql::Dialect::MySQL, sql::SqlExtension::None,
                "GRANT ALL ON PROCEDURE 'name' TO 'user' WITH GRANT OPTION AS 'user1' WITH ROLE 'developer'",
                sql::StatementKind::DialectGrant);
  checkSyntax("mariadb create table select parens", sql::Dialect::MariaDB, sql::SqlExtension::None,
              "CREATE TABLE t2 (SELECT i AS a, j FROM t1)");

  // 3. Snowflake: X'...' hex literal, comma LATERAL (SELECT ...)
  checkSyntax("snowflake hex literal", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "SELECT BITSHIFTRIGHT(X'002A'::BINARY, 1)");
  checkSyntax("snowflake lateral derived table", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "SELECT * FROM t1, LATERAL (SELECT * FROM t2)");

  // 4. OpenGauss: LOCAL TEMPORARY TABLE, ALTER TABLE CLUSTER ON, NTH_VALUE FROM LAST IGNORE NULLS
  checkSyntax("opengauss local temporary table", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
              "CREATE LOCAL TEMPORARY TABLE tmp_t (f1 INT PRIMARY KEY, f2 TEXT)");
  checkRootKind("opengauss alter table cluster on", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
                "ALTER TABLE t1 CLUSTER ON idx1", sql::StatementKind::DialectAdminDdl);
  checkSyntax("opengauss nth_value from last ignore nulls", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
              "SELECT NTH_VALUE(x, 1) FROM LAST IGNORE NULLS OVER (ORDER BY x) FROM t");

  // 5. DuckDB: TRY_CAST
  checkSyntax("duckdb try_cast", sql::Dialect::PostgreSQL, sql::SqlExtension::DuckDb,
              "SELECT CAST(TRY_CAST(x AS DATE) AS DATE) + INTERVAL 1 DAY FROM t");

  // 6. SparkSQL & Hive: DROP TRIGGER/POOL, UNIONTYPE<...>, Iceberg .partitions VERSION AS OF
  checkRootKind("hive drop pool", sql::Dialect::SparkSql, sql::SqlExtension::Hive,
                "DROP POOL rp.pool0", sql::StatementKind::DialectAdminDdl);
  checkSyntax("hive uniontype", sql::Dialect::SparkSql, sql::SqlExtension::Hive,
              "CREATE TABLE test_uniontype (col UNIONTYPE<INT, STRING>)");
  checkSyntax("spark iceberg version as of", sql::Dialect::SparkSql, sql::SqlExtension::None,
              "SELECT * FROM prod.db.table.partitions VERSION AS OF 10963874102873");

  // 7. SQL Server: graph MATCH(...), table-level HASH PK
  checkSyntax("sqlserver graph match", sql::Dialect::SQLServer, sql::SqlExtension::None,
              "SELECT * FROM n1, e1, n2 WHERE MATCH(n1-(e1)->n2)");
  checkSyntax("sqlserver memory optimized hash pk", sql::Dialect::SQLServer, sql::SqlExtension::None,
              "CREATE TABLE T (i INT NOT NULL PRIMARY KEY NONCLUSTERED HASH WITH (BUCKET_COUNT = 10000)) WITH (MEMORY_OPTIMIZED = ON)");

  if (gFailures > 0) {
    std::cerr << gFailures << " failure(s)\n";
    return 1;
  }
  std::cout << "sql_lab_wave18_test: all checks passed\n";
  return 0;
}
