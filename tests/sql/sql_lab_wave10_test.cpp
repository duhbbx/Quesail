// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/compiler/conversion.hpp"
#include "quesail/sql/compiler/dialect_features.hpp"
#include <cstdlib>
#include <iostream>
#include <string>
#include <string_view>

namespace sql = quesail::sql::compiler;

namespace {

int failures = 0;

void fail(std::string_view name, std::string_view detail) {
  ++failures;
  std::cerr << "FAIL: " << name << " — " << detail << "\n";
}

std::string formatDiagnostics(const std::vector<sql::Diagnostic> &diags) {
  std::string out;
  for (const auto &d : diags) {
    out += " [" + std::to_string(static_cast<int>(d.code)) + "] " + d.message;
  }
  return out;
}

void checkDialectStmt(std::string_view name, sql::Dialect dialect, sql::SqlExtension ext,
                      const std::string &query, sql::StatementKind expectedKind) {
  sql::LanguageOptions options;
  options.extension = ext;
  const auto res = sql::compile(dialect, query, options);
  if (!res->syntaxValid) {
    fail(name, "syntax invalid:" + formatDiagnostics(res->diagnostics));
    return;
  }
  if (res->model.roots.size() != 1) {
    fail(name, "expected 1 root statement, got " + std::to_string(res->model.roots.size()));
    return;
  }
  const auto &root = res->model.at(res->model.roots.front() - 1);
  if (root.kind != expectedKind) {
    fail(name, "unexpected StatementKind");
    return;
  }
  if (root.inspection.has_value()) {
    fail(name, "dialect statement must not masquerade as StatementKind::Inspect");
    return;
  }
  const auto target = dialect == sql::Dialect::PostgreSQL
      ? sql::Dialect::MySQL
      : sql::Dialect::PostgreSQL;
  sql::ConversionOptions convOpts;
  convOpts.language.extension = ext;
  const auto conv = sql::convertSql(dialect, target, query, convOpts);
  if (conv.ok() || conv.diagnostics.empty()) {
    fail(name, "dialect-specific statement conversion must be explicitly rejected");
  }
}

void checkSelect(std::string_view name, sql::Dialect dialect, sql::SqlExtension ext,
                 const std::string &query) {
  sql::LanguageOptions options;
  options.extension = ext;
  const auto res = sql::compile(dialect, query, options);
  if (!res->syntaxValid) {
    fail(name, "syntax invalid:" + formatDiagnostics(res->diagnostics));
    return;
  }
  if (res->model.roots.size() != 1) {
    fail(name, "expected 1 root statement, got " + std::to_string(res->model.roots.size()));
    return;
  }
  if (res->model.at(res->model.roots.front() - 1).kind != sql::StatementKind::Select) {
    fail(name, "DQL/expression must parse as StatementKind::Select, never opaque/inspect");
  }
}

} // namespace

int main() {
  // 1. Dedicated typed AST contract & explicit conversion rejection
  checkDialectStmt("clickhouse truncate on cluster", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
                   "TRUNCATE TABLE t ON CLUSTER c1", sql::StatementKind::DialectMaintenance);
  checkDialectStmt("hive create role", sql::Dialect::SparkSql, sql::SqlExtension::Hive,
                   "CREATE ROLE analyst_role", sql::StatementKind::DialectAdminDdl);
  checkDialectStmt("mysql flush", sql::Dialect::MySQL, sql::SqlExtension::None,
                   "FLUSH TABLES", sql::StatementKind::DialectMaintenance);
  checkDialectStmt("mariadb analyze", sql::Dialect::MariaDB, sql::SqlExtension::None,
                   "ANALYZE TABLE t", sql::StatementKind::DialectMaintenance);
  checkDialectStmt("oracle flashback table", sql::Dialect::Oracle, sql::SqlExtension::None,
                   "FLASHBACK TABLE t TO BEFORE DROP", sql::StatementKind::DialectMaintenance);
  checkDialectStmt("opengauss create procedure", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
                   "CREATE OR REPLACE PROCEDURE p1() AS BEGIN NULL; END;", sql::StatementKind::RoutineBlock);
  checkDialectStmt("sqlserver alter database", sql::Dialect::SQLServer, sql::SqlExtension::None,
                   "ALTER DATABASE db1 SET RECOVERY SIMPLE", sql::StatementKind::DialectAdminDdl);
  checkDialectStmt("duckdb attach", sql::Dialect::PostgreSQL, sql::SqlExtension::DuckDb,
                   "ATTACH 'test.db' AS db1", sql::StatementKind::DialectSession);
  checkDialectStmt("snowflake create warehouse", sql::Dialect::Snowflake, sql::SqlExtension::None,
                   "CREATE WAREHOUSE wh1 WITH WAREHOUSE_SIZE = 'SMALL'", sql::StatementKind::DialectAdminDdl);

  // 2. Wave 10 pure-AST DQL / Expression checks (zero consumeRest)
  checkSelect("duckdb json ->> operator", sql::Dialect::PostgreSQL, sql::SqlExtension::DuckDb,
              "SELECT a ->> '$.name' FROM t");
  checkSelect("duckdb json ->> concat path", sql::Dialect::PostgreSQL, sql::SqlExtension::DuckDb,
              "SELECT a ->> ('$.' || f) FROM t");
  checkSelect("duckdb positional join", sql::Dialect::PostgreSQL, sql::SqlExtension::DuckDb,
              "SELECT df1.*, df2.* FROM df1 POSITIONAL JOIN df2");

  checkSelect("snowflake qualified positional $1", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "SELECT t.$1, t.$2 FROM t");
  checkSelect("snowflake positional variant path", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "SELECT t.$17:a[0].b[0].c FROM t");
  checkSelect("snowflake positional simple path", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "SELECT t.$23:a.b FROM t");

  checkSelect("clickhouse group_concat distinct second call", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
              "SELECT GROUP_CONCAT(', ')(DISTINCT part_name) FROM t");

  checkSelect("sparksql comma lateral subquery", sql::Dialect::SparkSql, sql::SqlExtension::None,
              "SELECT a, b FROM t1, LATERAL (SELECT c1 + c2 AS a), LATERAL (SELECT a * 2 AS b)");
  checkSelect("sparksql like any", sql::Dialect::SparkSql, sql::SqlExtension::None,
              "SELECT * FROM person WHERE name LIKE ANY ('%an%', '%bn%')");
  checkSelect("sparksql like some", sql::Dialect::SparkSql, sql::SqlExtension::None,
              "SELECT * FROM person WHERE name LIKE SOME ('%an%', '%bn%')");
  checkSelect("sparksql like all", sql::Dialect::SparkSql, sql::SqlExtension::None,
              "SELECT * FROM person WHERE name LIKE ALL ('%an%', '%bn%')");
  checkSelect("sparksql not like any", sql::Dialect::SparkSql, sql::SqlExtension::None,
              "SELECT * FROM person WHERE name NOT LIKE ANY ('%an%', '%bn%')");
  checkSelect("sparksql not like all", sql::Dialect::SparkSql, sql::SqlExtension::None,
              "SELECT * FROM person WHERE name NOT LIKE ALL ('%an%', '%bn%')");
  checkSelect("sparksql not like some", sql::Dialect::SparkSql, sql::SqlExtension::None,
              "SELECT * FROM person WHERE name NOT LIKE SOME ('%an%', '%bn%')");

  checkSelect("hive group_concat order by", sql::Dialect::SparkSql, sql::SqlExtension::Hive,
              "SELECT GROUP_CONCAT(status ORDER BY status) FROM t_order");
  checkSelect("hive over distribute by sort by", sql::Dialect::SparkSql, sql::SqlExtension::Hive,
              "SELECT p_mfgr, SUM(p_retailprice) OVER (DISTRIBUTE BY p_mfgr SORT BY p_size) FROM part");
  checkSelect("hive over cluster by", sql::Dialect::SparkSql, sql::SqlExtension::Hive,
              "SELECT x, SUM(y) OVER (CLUSTER BY x) FROM t");

  if (failures > 0) {
    std::cerr << failures << " check(s) failed\n";
    return EXIT_FAILURE;
  }
  std::cout << "sql_lab_wave10_test: all checks passed\n";
  return EXIT_SUCCESS;
}
