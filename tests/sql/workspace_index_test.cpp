#include "quesail/sql/compiler/workspace_index.hpp"
#include "quesail/sql/compiler/compiler.hpp"
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>

#define WS_REQUIRE(cond)                                                                       \
  do {                                                                                         \
    if (!(cond)) {                                                                             \
      std::cerr << "WS_REQUIRE failed at " << __FILE__ << ":" << __LINE__ << ": " << #cond     \
                << "\n";                                                                       \
      std::exit(1);                                                                            \
    }                                                                                          \
  } while (0)

namespace {

using namespace quesail::sql::compiler;

std::string applyEditsDesc(std::string sql, std::vector<TextEdit> edits) {
  std::sort(edits.begin(), edits.end(), [](const TextEdit &a, const TextEdit &b) {
    if (a.range.begin != b.range.begin) return a.range.begin > b.range.begin;
    return a.range.end > b.range.end;
  });
  for (const auto &e : edits) {
    sql.replace(e.range.begin, e.range.end - e.range.begin, e.replacement);
  }
  return sql;
}

void testCrossDocumentFindUsagesAndImpact() {
  SqlWorkspaceStubIndex index;
  const std::string tab1Sql =
      "SELECT u.id, u.email FROM users u WHERE u.active = 1;";
  const std::string file1Sql =
      "INSERT INTO users (id, email) VALUES (1, 'a@b.c');\n"
      "WITH users AS (SELECT 1 AS id) SELECT id FROM users;\n";
  const std::string viewSql =
      "CREATE VIEW v_active_users AS SELECT id, email FROM users WHERE active = 1;";
  const std::string ddlSql =
      "CREATE TABLE users (id INT PRIMARY KEY, email VARCHAR(120), active INT);";

  WS_REQUIRE(index.upsertDocument("tab://query-1", WorkspaceDocKind::QueryTab,
                                  Dialect::PostgreSQL, tab1Sql));
  // Repeat unchanged upsert must be skipped via content hash.
  WS_REQUIRE(!index.upsertDocument("tab://query-1", WorkspaceDocKind::QueryTab,
                                   Dialect::PostgreSQL, tab1Sql));
  WS_REQUIRE(index.upsertDocument("file://seed_users.sql", WorkspaceDocKind::ScriptFile,
                                  Dialect::PostgreSQL, file1Sql));
  WS_REQUIRE(index.upsertDocument("db://public/v_active_users", WorkspaceDocKind::DatabaseView,
                                  Dialect::PostgreSQL, viewSql));
  WS_REQUIRE(index.upsertDocument("file://ddl/users.sql", WorkspaceDocKind::ScriptFile,
                                  Dialect::PostgreSQL, ddlSql));

  // Table-level Find Usages must ignore the shadowing CTE `WITH users AS (...)` in file1Sql.
  const auto usages = index.findUsages("users");
  WS_REQUIRE(usages.size() == 4);

  const auto impact = index.analyzeImpact("users");
  WS_REQUIRE(impact.readCount == 1);
  WS_REQUIRE(impact.writeCount == 1);
  WS_REQUIRE(impact.ddlCount == 1);
  WS_REQUIRE(impact.viewDependencyCount == 1);
  WS_REQUIRE(impact.affectedUris.size() == 4);

  // Column-level Find Usages for `users.email` across query tab, insert, and view.
  const auto emailImpact = index.analyzeImpact("users", "email");
  WS_REQUIRE(emailImpact.hits.size() >= 3);
  WS_REQUIRE(emailImpact.writeCount >= 1);
  WS_REQUIRE(emailImpact.viewDependencyCount >= 1);

  // Workspace Rename across all 4 documents + valid compilation after edits.
  const auto renamePlan = index.computeWorkspaceRename("users", "app_users");
  WS_REQUIRE(renamePlan.ok);
  WS_REQUIRE(renamePlan.totalReplacements == 4);
  WS_REQUIRE(renamePlan.fileEdits.size() == 4);

  auto findDocText = [&](const std::string &uri) -> std::string {
    if (uri == "tab://query-1") return tab1Sql;
    if (uri == "file://seed_users.sql") return file1Sql;
    if (uri == "db://public/v_active_users") return viewSql;
    return ddlSql;
  };
  for (const auto &fe : renamePlan.fileEdits) {
    const std::string rewritten = applyEditsDesc(findDocText(fe.uri), fe.edits);
    WS_REQUIRE(rewritten.find("app_users") != std::string::npos);
    if (fe.uri == "file://seed_users.sql") {
      // Shadowing CTE must remain `users`.
      WS_REQUIRE(rewritten.find("WITH users AS") != std::string::npos);
    }
    const auto comp = compile(fe.dialect, rewritten);
    WS_REQUIRE(comp && comp->syntaxValid);
  }
}

void test100DocWorkspaceIncrementalPerformance() {
  SqlWorkspaceStubIndex index(256);
  for (int i = 0; i < 100; ++i) {
    const std::string sql =
        "SELECT id, amount FROM orders_" + std::to_string(i % 10) +
        " WHERE id > " + std::to_string(i) + ";";
    WS_REQUIRE(index.upsertDocument("file://queries/q_" + std::to_string(i) + ".sql",
                                    WorkspaceDocKind::ScriptFile, Dialect::PostgreSQL, sql));
  }
  WS_REQUIRE(index.documentCount() == 100);

  const std::string updated = "SELECT id, amount FROM orders_3 WHERE id > 999;";
  const auto t0 = std::chrono::steady_clock::now();
  WS_REQUIRE(index.upsertDocument("file://queries/q_33.sql",
                                  WorkspaceDocKind::ScriptFile, Dialect::PostgreSQL, updated));
  const auto t1 = std::chrono::steady_clock::now();
  const double ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
  WS_REQUIRE(ms < 50.0);

  const auto hits = index.findUsages("orders_3");
  WS_REQUIRE(hits.size() == 10);

  index.removeDocument("file://queries/q_33.sql");
  WS_REQUIRE(index.documentCount() == 99);
  std::cout << "100-doc workspace incremental upsert latency=" << ms << " ms\n";
}

} // namespace

int main() {
  testCrossDocumentFindUsagesAndImpact();
  test100DocWorkspaceIncrementalPerformance();
  std::cout << "quesail-sql-workspace-index-tests passed\n";
  return 0;
}
