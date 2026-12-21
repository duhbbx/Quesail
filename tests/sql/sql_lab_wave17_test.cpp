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
  // 1. ClickHouse
  checkSyntax("clickhouse global right semi outer join", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
              "SELECT * FROM t1 GLOBAL RIGHT SEMI OUTER JOIN t2 USING (id)");
  checkSyntax("clickhouse right anti outer join", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
              "SELECT * FROM t1 RIGHT ANTI OUTER JOIN t2 USING (id)");
  checkRootKind("clickhouse alter table delete where", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
                "ALTER TABLE logs DELETE WHERE ts < '2024-01-01' SETTINGS mutations_sync = 2",
                sql::StatementKind::DialectAdminDdl);
  checkRootKind("clickhouse insert into function", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
                "INSERT INTO FUNCTION s3('a', 'b') SELECT 1",
                sql::StatementKind::DialectDml);
  checkRootKind("clickhouse drop settings profile", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
                "DROP SETTINGS PROFILE IF EXISTS p1",
                sql::StatementKind::DialectAdminDdl);
  checkRootKind("clickhouse typed view", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
                "CREATE VIEW v1 (c1 String NOT NULL) AS SELECT c1 FROM t1",
                sql::StatementKind::DialectAdminDdl);
  checkSyntax("clickhouse columns apply", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
              "SELECT COLUMNS('[jk]') APPLY(toString) APPLY(length) FROM t");
  checkSyntax("clickhouse inline projection", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
              "CREATE TABLE t (a String, c UInt64, PROJECTION p1 (SELECT a, sum(c) GROUP BY a)) ENGINE = MergeTree ORDER BY a");

  // 2. MySQL
  checkSyntax("mysql char using charset", sql::Dialect::MySQL, sql::SqlExtension::None,
              "SELECT CHAR(65 USING utf8mb4)");
  checkRootKind("mysql load index into cache", sql::Dialect::MySQL, sql::SqlExtension::None,
                "LOAD INDEX INTO CACHE pt PARTITION (p1, p2)",
                sql::StatementKind::DialectMaintenance);
  checkRootKind("mysql alter table storage disk", sql::Dialect::MySQL, sql::SqlExtension::None,
                "ALTER TABLE t1 STORAGE DISK",
                sql::StatementKind::DialectAdminDdl);
  checkRootKind("mysql alter table auto_increment", sql::Dialect::MySQL, sql::SqlExtension::None,
                "ALTER TABLE t1 AUTO_INCREMENT = 13",
                sql::StatementKind::DialectAdminDdl);
  checkSyntax("mysql primary key named index", sql::Dialect::MySQL, sql::SqlExtension::None,
              "CREATE TABLE t (id INT, PRIMARY KEY pk_name (id))");
  checkSyntax("mysql partition data directory", sql::Dialect::MySQL, sql::SqlExtension::None,
              "CREATE TABLE th (id INT, y INT) PARTITION BY LIST(y) (PARTITION p1 VALUES IN (1, 2) DATA DIRECTORY = '/var/data' MAX_ROWS = 100)");

  // 3. Oracle
  checkSyntax("oracle select unique", sql::Dialect::Oracle, sql::SqlExtension::None,
              "SELECT UNIQUE col1, col2 FROM t");
  checkSyntax("oracle sample block seed", sql::Dialect::Oracle, sql::SqlExtension::None,
              "SELECT COUNT(*) FROM orders SAMPLE BLOCK (10) SEED (1)");
  checkSyntax("oracle json_objectagg", sql::Dialect::Oracle, sql::SqlExtension::None,
              "SELECT JSON_OBJECTAGG(KEY k VALUE v) FROM t");
  checkSyntax("oracle json_arrayagg", sql::Dialect::Oracle, sql::SqlExtension::None,
              "SELECT JSON_ARRAYAGG(v ORDER BY k) FROM t");
  checkRootKind("oracle create trigger", sql::Dialect::Oracle, sql::SqlExtension::None,
                "CREATE OR REPLACE TRIGGER trg_a AFTER INSERT ON t FOR EACH ROW BEGIN NULL; END;",
                sql::StatementKind::RoutineBlock);

  // 4. SQL Server
  checkRootKind("sqlserver create index with", sql::Dialect::SQLServer, sql::SqlExtension::None,
                "CREATE INDEX ind1 ON db.t1(c1) WITH (ONLINE = ON, OPTIMIZE_FOR_SEQUENTIAL_KEY = OFF)",
                sql::StatementKind::DialectAdminDdl);
  checkSyntax("sqlserver udt static member", sql::Dialect::SQLServer, sql::SqlExtension::None,
              "SELECT dbo.my_type::Prop, t::f(1, DEFAULT) FROM tbl");
  checkSyntax("sqlserver temporal generated column", sql::Dialect::SQLServer, sql::SqlExtension::None,
              "CREATE TABLE t (id INT, s DATETIME2(7) GENERATED ALWAYS AS ROW START HIDDEN NOT NULL, e DATETIME2(7) GENERATED ALWAYS AS ROW END HIDDEN NOT NULL)");
  checkSyntax("sqlserver table with memory_optimized", sql::Dialect::SQLServer, sql::SqlExtension::None,
              "CREATE TABLE t (id INT NOT NULL) WITH (MEMORY_OPTIMIZED = ON)");

  if (gFailures > 0) {
    std::cerr << gFailures << " failure(s)\n";
    return 1;
  }
  std::cout << "sql_lab_wave17_test: all checks passed\n";
  return 0;
}
