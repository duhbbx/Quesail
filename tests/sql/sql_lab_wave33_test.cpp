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
             const std::string &query, sql::LanguageOptions options = {}) {
  options.extension = ext;
  const auto res = sql::compile(dialect, query, options);
  if (!res->ok()) fail(name, "expected ok:" + formatDiags(res->diagnostics));
}

void checkSyntax(std::string_view name, sql::Dialect dialect, sql::SqlExtension ext,
                 const std::string &query) {
  sql::LanguageOptions options;
  options.extension = ext;
  const auto res = sql::compile(dialect, query, options);
  if (!res->syntaxValid) fail(name, "syntax invalid:" + formatDiags(res->diagnostics));
}

void checkRejected(std::string_view name, sql::Dialect dialect, sql::SqlExtension ext,
                   const std::string &query, sql::LanguageOptions options = {}) {
  options.extension = ext;
  const auto res = sql::compile(dialect, query, options);
  if (res->ok()) fail(name, "expected rejection, but query succeeded");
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
  // 1. MariaDB & universal set-op output completeness + CREATE VIEW IF NOT EXISTS
  checkOk("mariadb set-op unknown table star in cte", sql::Dialect::MariaDB, sql::SqlExtension::None,
          "CREATE VIEW v1 AS WITH t AS ((SELECT * FROM t1 WHERE a < 3) UNION "
          "(SELECT * FROM t1 WHERE a > 3) ORDER BY a DESC LIMIT 3) (SELECT a FROM t)");
  checkOk("mariadb with recursive star seed unknown table", sql::Dialect::MariaDB, sql::SqlExtension::None,
          "WITH RECURSIVE tree_of_a AS (SELECT *, CAST(id AS CHAR(200)) AS path FROM t2 WHERE name='A' "
          "UNION ALL SELECT t2.*, CONCAT(tree_of_a.path, ',', t2.id) FROM t2 "
          "JOIN tree_of_a ON t2.parent = tree_of_a.id) SELECT * FROM tree_of_a");
  checkOk("mariadb create view if not exists", sql::Dialect::MariaDB, sql::SqlExtension::None,
          "CREATE VIEW IF NOT EXISTS v1 AS SELECT * FROM t1 WHERE id > 12");
  checkRejected("mysql create view if not exists stays rejected", sql::Dialect::MySQL, sql::SqlExtension::None,
                "CREATE VIEW IF NOT EXISTS v1 AS SELECT 1");

  // 2. MySQL storage size suffixes, GROUP_REPLICATION, CREATE USER INITIAL AUTHENTICATION / REQUIRE ... AND
  checkRootKind("mysql logfile group size suffixes", sql::Dialect::MySQL, sql::SqlExtension::None,
                "CREATE LOGFILE GROUP lg1 ADD UNDOFILE 'undo.dat' INITIAL_SIZE = 10M "
                "UNDO_BUFFER_SIZE = 10M REDO_BUFFER_SIZE = 10M ENGINE INNODB",
                sql::StatementKind::DialectAdminDdl);
  checkRootKind("mysql start group_replication", sql::Dialect::MySQL, sql::SqlExtension::None,
                "START GROUP_REPLICATION", sql::StatementKind::DialectSession);
  checkRootKind("mysql stop group_replication", sql::Dialect::MySQL, sql::SqlExtension::None,
                "STOP GROUP_REPLICATION", sql::StatementKind::DialectSession);
  checkRootKind("mysql create user initial auth and require", sql::Dialect::MySQL, sql::SqlExtension::None,
                "CREATE USER 'u' IDENTIFIED WITH 'auth_plugin' INITIAL AUTHENTICATION "
                "IDENTIFIED BY 'pwd' REQUIRE SSL AND CIPHER 'ECDHE'",
                sql::StatementKind::DialectAdminDdl);

  // 3. SparkSQL VALUES implicit col1/col2 names & OPTIMIZE
  checkOk("sparksql values col1 struct field", sql::Dialect::SparkSql, sql::SqlExtension::None,
          "SELECT col1.field FROM VALUES(named_struct('field', 1))");
  checkOk("sparksql values col1 col2", sql::Dialect::SparkSql, sql::SqlExtension::None,
          "SELECT col1, col2 FROM VALUES(1, 'a')");
  checkRootKind("sparksql optimize zorder", sql::Dialect::SparkSql, sql::SqlExtension::None,
                "OPTIMIZE students WHERE id = 1 ZORDER BY id, name",
                sql::StatementKind::DialectMaintenance);

  // 4. DuckDB virtual generated columns without STORED (PG 17 guard preserved)
  checkOk("duckdb generated column without stored", sql::Dialect::PostgreSQL, sql::SqlExtension::DuckDb,
          "CREATE TABLE g(a INT, g INT GENERATED ALWAYS AS (a + 1))");
  {
    sql::LanguageOptions pg17;
    pg17.postgresMajor = 17;
    checkRejected("postgres 17 generated column without stored stays rejected",
                  sql::Dialect::PostgreSQL, sql::SqlExtension::None,
                  "CREATE TABLE g(a INT, g INT GENERATED ALWAYS AS (a + 1))", pg17);
  }

  // 5. Snowflake NOT RLIKE / NOT REGEXP
  checkOk("snowflake not rlike", sql::Dialect::Snowflake, sql::SqlExtension::None,
          "SELECT a NOT RLIKE b FROM t");
  checkOk("snowflake not regexp", sql::Dialect::Snowflake, sql::SqlExtension::None,
          "SELECT a NOT REGEXP b FROM t");
  checkRejected("mysql invalid require ssl and x509 stays rejected", sql::Dialect::MySQL, sql::SqlExtension::None,
                "CREATE USER u REQUIRE SSL AND X509;");

  if (gFailures != 0) {
    std::cerr << gFailures << " Wave 33 test(s) FAILED\n";
    return EXIT_FAILURE;
  }
  std::cout << "All Wave 33 tests passed.\n";
  return EXIT_SUCCESS;
}
