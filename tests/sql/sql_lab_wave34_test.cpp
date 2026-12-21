// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/compiler/ast_dialect_statements.hpp"
#include "quesail/sql/compiler/compiler.hpp"
#include <algorithm>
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
  if (!res->ok()) fail(name, "expected ok:" + formatDiags(res->diagnostics));
}

void checkSyntax(std::string_view name, sql::Dialect dialect, sql::SqlExtension ext,
                 const std::string &query) {
  sql::LanguageOptions options;
  options.extension = ext;
  const auto res = sql::compile(dialect, query, options);
  if (!res->syntaxValid) fail(name, "syntax invalid:" + formatDiags(res->diagnostics));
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
  // 1. Oracle general MATCH_RECOGNIZE
  checkOk("oracle join match_recognize", sql::Dialect::Oracle, sql::SqlExtension::None,
          "SELECT * FROM a JOIN b MATCH_RECOGNIZE (PARTITION BY x ORDER BY y "
          "PATTERN (A+) DEFINE A AS y > 0) m ON a.x = m.x");
  checkOk("oracle general measures match_recognize", sql::Dialect::Oracle, sql::SqlExtension::None,
          "SELECT * FROM sales_history MATCH_RECOGNIZE (PARTITION BY product ORDER BY tstamp "
          "MEASURES STRT.tstamp AS start_tstamp, LAST(UP.tstamp) AS end_tstamp "
          "PATTERN (STRT UP+) DEFINE UP AS UP.price > PREV(UP.price))");

  // 2. MySQL RENAME [TO|AS], CONVERT TO CHARSET, DROP [UNDO] TABLESPACE ... ENGINE
  checkOk("mysql alter rename bare", sql::Dialect::MySQL, sql::SqlExtension::None,
          "ALTER TABLE t1 RENAME t2");
  checkOk("mysql alter rename as", sql::Dialect::MySQL, sql::SqlExtension::None,
          "ALTER TABLE t1 RENAME AS t2");
  checkOk("mysql alter convert to charset", sql::Dialect::MySQL, sql::SqlExtension::None,
          "ALTER TABLE tbl_name CONVERT TO CHARSET utf8mb4");
  checkRootKind("mysql drop tablespace engine eq", sql::Dialect::MySQL, sql::SqlExtension::None,
                "DROP TABLESPACE ts1 ENGINE = InnoDB", sql::StatementKind::DialectAdminDdl);
  checkRootKind("mysql drop undo tablespace engine", sql::Dialect::MySQL, sql::SqlExtension::None,
                "DROP UNDO TABLESPACE ts2 ENGINE InnoDB", sql::StatementKind::DialectAdminDdl);

  // 3. MariaDB RENAME bare, SET SESSION TRANSACTION, UNIQUE INDEX VISIBLE
  checkOk("mariadb alter rename bare", sql::Dialect::MariaDB, sql::SqlExtension::None,
          "ALTER TABLE t1 RENAME `t-1`");
  checkRootKind("mariadb set session transaction", sql::Dialect::MariaDB, sql::SqlExtension::None,
                "SET SESSION TRANSACTION ISOLATION LEVEL SERIALIZABLE",
                sql::StatementKind::DialectSession);
  checkOk("mariadb unique index visible", sql::Dialect::MariaDB, sql::SqlExtension::None,
          "CREATE TABLE t1 (id1 INT, id2 INT, PRIMARY KEY (id1), UNIQUE INDEX (id2) VISIBLE)");

  // 4. SparkSQL :: cast after optional ? postfix
  checkSyntax("sparksql optional postfix cast", sql::Dialect::SparkSql, sql::SqlExtension::None,
              "SELECT name?::STRING, (name?)::STRING FROM people");

  // 5. DuckDB MERGE ... USING (cols) / THEN UPDATE and list comprehension
  checkRootKind("duckdb merge using cols update", sql::Dialect::PostgreSQL, sql::SqlExtension::DuckDb,
                "MERGE INTO people USING (SELECT 1 AS id, 98000.0 AS salary) AS s "
                "USING (id) WHEN MATCHED THEN UPDATE",
                sql::StatementKind::DialectDml);
  checkSyntax("duckdb list comprehension", sql::Dialect::PostgreSQL, sql::SqlExtension::DuckDb,
              "SELECT [4, 5, 6] AS l, [x FOR x, i IN l IF i = 2] AS filtered");

  // 6. SQL Server money literals (and $PARTITION symbol preserved)
  checkOk("sqlserver money literals", sql::Dialect::SQLServer, sql::SqlExtension::None,
          "SELECT -$10, $12.34, $.50");
  {
    const auto res = sql::compile(sql::Dialect::SQLServer, "SELECT $PARTITION.pf_day(1)");
    if (!res->ok()) {
      fail("sqlserver partition symbol preserved", "expected ok:" + formatDiags(res->diagnostics));
    } else if (res->model.queries.empty() ||
               std::none_of(res->model.queries.front().expressions.begin(),
                            res->model.queries.front().expressions.end(),
                            [](const auto &e) { return e.kind == sql::ExprKind::SqlServerPartitionValue; })) {
      fail("sqlserver partition symbol preserved", "expected SqlServerPartitionValue expression");
    }
  }

  if (gFailures != 0) {
    std::cerr << gFailures << " Wave 34 test(s) FAILED\n";
    return EXIT_FAILURE;
  }
  std::cout << "All Wave 34 tests passed.\n";
  return EXIT_SUCCESS;
}
