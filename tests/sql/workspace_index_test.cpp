#include "quesail/sql/compiler/workspace_index.hpp"
#include "quesail/sql/compiler/refactoring_migration.hpp"
#include "quesail/sql/compiler/compiler.hpp"
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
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

void testPhase42PersistentWorkspaceStubIndex() {
  namespace fs = std::filesystem;
  const fs::path tempRoot =
      fs::temp_directory_path() / "quesail_phase42_stub_index_test";
  std::error_code ec;
  fs::remove_all(tempRoot, ec);
  fs::create_directories(tempRoot / "ddl", ec);
  fs::create_directories(tempRoot / "queries", ec);
  fs::create_directories(tempRoot / ".git", ec);

  auto writeSql = [](const fs::path &p, const std::string &content) {
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    WS_REQUIRE(static_cast<bool>(out));
    out << content;
  };

  writeSql(tempRoot / "ddl" / "orders.sql",
           "CREATE TABLE orders (id INT PRIMARY KEY, customer_id INT);");
  writeSql(tempRoot / "ddl" / "v_orders.sql",
           "CREATE VIEW v_orders AS SELECT o.id, o.customer_id FROM orders o;");
  writeSql(tempRoot / "queries" / "q1.sql",
           "SELECT o.customer_id FROM orders o WHERE o.id = 1;");
  writeSql(tempRoot / "queries" / "q2.sql",
           "INSERT INTO orders (id, customer_id) VALUES (1, 42);");
  writeSql(tempRoot / "queries" / "q3.sql",
           "UPDATE orders SET customer_id = 99 WHERE id = 1;");
  // Hidden dir must be skipped
  writeSql(tempRoot / ".git" / "ignored.sql", "SELECT customer_id FROM orders;");

  const std::string snapshotPath = (tempRoot / "stub_cache.qstb").string();

  // 1. Cold directory scan
  {
    SqlWorkspaceStubIndex idx;
    const auto st1 = idx.scanDirectory(tempRoot.string(), Dialect::PostgreSQL);
    WS_REQUIRE(st1.scannedFiles == 5);
    WS_REQUIRE(st1.reparsedFiles == 5);
    WS_REQUIRE(st1.cacheHitFiles == 0);
    WS_REQUIRE(st1.removedFiles == 0);
    WS_REQUIRE(idx.documentCount() == 5);

    const auto impact = idx.analyzeImpact("orders", "customer_id");
    WS_REQUIRE(impact.hits.size() >= 3);
    const auto rename = idx.computeWorkspaceRename("orders", "sales_orders");
    WS_REQUIRE(rename.ok && rename.totalReplacements == 5);
    WS_REQUIRE(!rename.hasConflicts());

    // Conflict check: renaming to an already-referenced object (`v_orders`) must flag conflict
    const auto conflictPlan = idx.computeWorkspaceRename("orders", "v_orders");
    WS_REQUIRE(conflictPlan.ok && conflictPlan.hasConflicts());

    WS_REQUIRE(idx.saveToFile(snapshotPath));
  }

  // 2. Cold load from disk -> warm directory scan hits cache on all 5 files
  {
    SqlWorkspaceStubIndex restored;
    WS_REQUIRE(restored.loadFromFile(snapshotPath));
    WS_REQUIRE(restored.documentCount() == 5);

    const auto stWarm = restored.scanDirectory(tempRoot.string(), Dialect::PostgreSQL);
    WS_REQUIRE(stWarm.scannedFiles == 5);
    WS_REQUIRE(stWarm.reparsedFiles == 0);
    WS_REQUIRE(stWarm.cacheHitFiles == 5);
    WS_REQUIRE(stWarm.removedFiles == 0);

    // 3. Modify 1 file and delete 1 file -> incremental scan reparses 1, hits 3, removes 1
    writeSql(tempRoot / "queries" / "q1.sql",
             "SELECT o.id, o.customer_id FROM orders o WHERE o.id > 10 AND o.customer_id > 0;");
    fs::remove(tempRoot / "queries" / "q3.sql", ec);

    const auto stInc = restored.scanDirectory(tempRoot.string(), Dialect::PostgreSQL);
    WS_REQUIRE(stInc.scannedFiles == 4);
    WS_REQUIRE(stInc.reparsedFiles == 1);
    WS_REQUIRE(stInc.cacheHitFiles == 3);
    WS_REQUIRE(stInc.removedFiles == 1);
    WS_REQUIRE(restored.documentCount() == 4);

    // 4. Corrupt 1 byte in snapshot -> loadFromFile rejects cleanly without clearing live state
    {
      std::fstream f(snapshotPath, std::ios::binary | std::ios::in | std::ios::out);
      WS_REQUIRE(static_cast<bool>(f));
      f.seekg(8);
      char b = 0;
      f.get(b);
      f.seekp(8);
      f.put(static_cast<char>(b ^ 0x5A));
    }
    WS_REQUIRE(!restored.loadFromFile(snapshotPath));
    WS_REQUIRE(restored.documentCount() == 4);
  }

  fs::remove_all(tempRoot, ec);
}

void testPhase50SchemaMigrationDdlPlanning() {
  MemoryCatalog catalog;

  TableDefinition users;
  users.schema = "public";
  users.name = "users";
  users.columns = {
      ColumnDefinition{"id", ValueType::Integer},
      ColumnDefinition{"email", ValueType::String},
      ColumnDefinition{"active", ValueType::Integer},
  };
  users.primaryKeyKnown = true;
  users.primaryKey = {"id"};

  TableDefinition orders;
  orders.schema = "public";
  orders.name = "orders";
  orders.columns = {
      ColumnDefinition{"id", ValueType::Integer},
      ColumnDefinition{"user_id", ValueType::Integer},
  };
  ForeignKeyDefinition fk;
  fk.name = "fk_orders_user";
  fk.columns = {"user_id"};
  fk.refSchema = "public";
  fk.refTable = "users";
  fk.refColumns = {"id"};
  orders.foreignKeys.push_back(fk);

  catalog.tables.push_back(users);
  catalog.tables.push_back(orders);

  SqlWorkspaceStubIndex ws;
  WS_REQUIRE(ws.upsertDocument(
      "db://public/v_active_users", WorkspaceDocKind::DatabaseView,
      Dialect::PostgreSQL,
      "CREATE VIEW v_active_users AS SELECT id, email FROM users WHERE active = 1;"));
  WS_REQUIRE(ws.upsertDocument("tab://q1", WorkspaceDocKind::QueryTab,
                               Dialect::PostgreSQL,
                               "SELECT u.email FROM users u;"));

  // 1. Table collision blocked cleanly
  {
    SchemaMigrationRequest req;
    req.dialect = Dialect::PostgreSQL;
    req.kind = SchemaMigrationKind::RenameTable;
    req.schemaName = "public";
    req.tableName = "users";
    req.newName = "orders";
    const auto plan = planSchemaMigration(req, &catalog, &ws);
    WS_REQUIRE(!plan.safeToApply);
    WS_REQUIRE(!plan.blockingErrors.empty());
  }

  // 2. Column collision blocked cleanly
  {
    SchemaMigrationRequest req;
    req.dialect = Dialect::PostgreSQL;
    req.kind = SchemaMigrationKind::RenameColumn;
    req.schemaName = "public";
    req.tableName = "users";
    req.columnName = "email";
    req.newName = "id";
    const auto plan = planSchemaMigration(req, &catalog, &ws);
    WS_REQUIRE(!plan.safeToApply);
    WS_REQUIRE(!plan.blockingErrors.empty());
  }

  // 3. PG RenameTable captures FK, PK/view dependencies & emits transactional DDL
  {
    SchemaMigrationRequest req;
    req.dialect = Dialect::PostgreSQL;
    req.kind = SchemaMigrationKind::RenameTable;
    req.schemaName = "public";
    req.tableName = "users";
    req.newName = "app_users";
    const auto plan = planSchemaMigration(req, &catalog, &ws);
    WS_REQUIRE(plan.safeToApply);
    WS_REQUIRE(plan.dependentForeignKeys.size() == 1);
    WS_REQUIRE(plan.dependentForeignKeys[0] == "orders.fk_orders_user");
    WS_REQUIRE(plan.dependentViews.size() == 1);
    WS_REQUIRE(plan.dependentViews[0] == "db://public/v_active_users");
    WS_REQUIRE(plan.migrationSql.find("BEGIN;") != std::string::npos);
    WS_REQUIRE(plan.migrationSql.find("ALTER TABLE \"public\".\"users\" RENAME TO \"app_users\";") !=
               std::string::npos);
    WS_REQUIRE(plan.migrationSql.find("COMMIT;") != std::string::npos);
    const auto comp = compile(Dialect::PostgreSQL, plan.migrationSql);
    WS_REQUIRE(comp && comp->syntaxValid);
  }

  // 4. MySQL RenameTable, SQLServer sp_rename Column, Oracle RenameColumn + DropColumn
  {
    SchemaMigrationRequest mysqlReq;
    mysqlReq.dialect = Dialect::MySQL;
    mysqlReq.kind = SchemaMigrationKind::RenameTable;
    mysqlReq.tableName = "users";
    mysqlReq.newName = "app_users";
    const auto mysqlPlan = planSchemaMigration(mysqlReq, &catalog, &ws);
    WS_REQUIRE(mysqlPlan.safeToApply);
    WS_REQUIRE(mysqlPlan.migrationSql.find("RENAME TABLE `users` TO `app_users`;") !=
               std::string::npos);

    SchemaMigrationRequest mssqlReq;
    mssqlReq.dialect = Dialect::SQLServer;
    mssqlReq.kind = SchemaMigrationKind::RenameColumn;
    mssqlReq.schemaName = "dbo";
    mssqlReq.tableName = "users";
    mssqlReq.columnName = "id";
    mssqlReq.newName = "user_id";
    const auto mssqlPlan = planSchemaMigration(mssqlReq, &catalog, &ws);
    WS_REQUIRE(mssqlPlan.safeToApply);
    WS_REQUIRE(!mssqlPlan.warnings.empty());
    WS_REQUIRE(mssqlPlan.migrationSql.find("BEGIN TRANSACTION;") != std::string::npos);
    WS_REQUIRE(mssqlPlan.migrationSql.find("EXEC sp_rename N'dbo.users.id', N'user_id', N'COLUMN';") !=
               std::string::npos);

    SchemaMigrationRequest oraReq;
    oraReq.dialect = Dialect::Oracle;
    oraReq.kind = SchemaMigrationKind::DropColumn;
    oraReq.tableName = "users";
    oraReq.columnName = "email";
    const auto oraPlan = planSchemaMigration(oraReq, &catalog, &ws);
    WS_REQUIRE(oraPlan.safeToApply);
    WS_REQUIRE(oraPlan.migrationSql.find("BEGIN;") == std::string::npos);
    WS_REQUIRE(oraPlan.migrationSql.find("ALTER TABLE \"users\" DROP COLUMN \"email\";") !=
               std::string::npos);
  }

  // 5. Phase 53 executable FK cascade DROP/ADD statements for PG and MySQL
  {
    SchemaMigrationRequest pgCascReq;
    pgCascReq.dialect = Dialect::PostgreSQL;
    pgCascReq.kind = SchemaMigrationKind::RenameTable;
    pgCascReq.schemaName = "public";
    pgCascReq.tableName = "users";
    pgCascReq.newName = "app_users";
    pgCascReq.emitExecutableCascadeDdl = true;
    const auto pgPlan = planSchemaMigration(pgCascReq, &catalog, &ws);
    WS_REQUIRE(pgPlan.safeToApply);
    WS_REQUIRE(pgPlan.cascadeDropStatements.size() == 1);
    WS_REQUIRE(pgPlan.cascadeRecreateStatements.size() == 1);
    WS_REQUIRE(pgPlan.cascadeDropStatements[0] ==
               "ALTER TABLE \"public\".\"orders\" DROP CONSTRAINT \"fk_orders_user\";");
    WS_REQUIRE(pgPlan.cascadeRecreateStatements[0] ==
               "ALTER TABLE \"public\".\"orders\" ADD CONSTRAINT \"fk_orders_user\" "
               "FOREIGN KEY (\"user_id\") REFERENCES \"public\".\"app_users\" (\"id\");");
    const std::size_t dropPos = pgPlan.migrationSql.find("DROP CONSTRAINT");
    const std::size_t renamePos = pgPlan.migrationSql.find("RENAME TO \"app_users\"");
    const std::size_t addPos = pgPlan.migrationSql.find("ADD CONSTRAINT \"fk_orders_user\"");
    WS_REQUIRE(dropPos != std::string::npos && renamePos != std::string::npos &&
               addPos != std::string::npos);
    WS_REQUIRE(dropPos < renamePos && renamePos < addPos);
    const auto comp = compile(Dialect::PostgreSQL, pgPlan.migrationSql);
    WS_REQUIRE(comp && comp->syntaxValid);

    SchemaMigrationRequest myCascReq;
    myCascReq.dialect = Dialect::MySQL;
    myCascReq.kind = SchemaMigrationKind::RenameColumn;
    myCascReq.tableName = "users";
    myCascReq.columnName = "id";
    myCascReq.newName = "user_pk";
    myCascReq.emitExecutableCascadeDdl = true;
    const auto myPlan = planSchemaMigration(myCascReq, &catalog, &ws);
    WS_REQUIRE(myPlan.safeToApply);
    WS_REQUIRE(myPlan.cascadeDropStatements.size() == 1);
    WS_REQUIRE(myPlan.cascadeDropStatements[0].find("DROP FOREIGN KEY `fk_orders_user`") !=
               std::string::npos);
    WS_REQUIRE(myPlan.cascadeRecreateStatements.size() == 1);
    WS_REQUIRE(myPlan.cascadeRecreateStatements[0].find(
                   "REFERENCES `public`.`users` (`user_pk`)") != std::string::npos);
  }
}

void testCrossTabDeclarationInvalidation() {
  SqlWorkspaceStubIndex ws;
  ws.upsertDocument("tab://ddl.sql", WorkspaceDocKind::QueryTab, Dialect::PostgreSQL,
                    "CREATE TABLE orders (id INT, total DECIMAL);");
  ws.upsertDocument("tab://consumer.sql", WorkspaceDocKind::QueryTab, Dialect::PostgreSQL,
                    "SELECT o.id FROM orders o;");
  ws.upsertDocument("tab://unrelated.sql", WorkspaceDocKind::QueryTab, Dialect::PostgreSQL,
                    "SELECT u.id FROM users u;");

  const auto prev = ws.declaredObjectNames("tab://ddl.sql");
  WS_REQUIRE(prev.size() == 1 && prev[0] == "orders");
  ws.upsertDocument("tab://ddl.sql", WorkspaceDocKind::QueryTab, Dialect::PostgreSQL,
                    "CREATE TABLE orders_v2 (id INT, total DECIMAL);");
  const auto curr = ws.declaredObjectNames("tab://ddl.sql");
  WS_REQUIRE(curr.size() == 1 && curr[0] == "orders_v2");

  const auto affected =
      ws.affectedDocumentsForDeclarationChange("tab://ddl.sql", prev, curr);
  WS_REQUIRE(affected.size() == 1);
  WS_REQUIRE(affected[0] == "tab://consumer.sql");
}

void testTriggerExportImportAndColumnRename() {
  SqlWorkspaceStubIndex ws;
  WS_REQUIRE(ws.upsertDocument("db://p1/main/public/view/v_orders",
                               WorkspaceDocKind::DatabaseView, Dialect::PostgreSQL,
                               "CREATE VIEW v_orders AS SELECT o.id, o.total_amt FROM orders o;"));
  WS_REQUIRE(ws.upsertDocument("db://p1/main/public/trigger/trg_orders",
                               WorkspaceDocKind::DatabaseTrigger, Dialect::PostgreSQL,
                               "CREATE TRIGGER trg_orders AFTER INSERT ON orders FOR EACH ROW EXECUTE FUNCTION fn_audit();"));
  WS_REQUIRE(ws.upsertDocument("tab://q1",
                               WorkspaceDocKind::QueryTab, Dialect::PostgreSQL,
                               "SELECT o.total_amt FROM orders o WHERE o.total_amt > 10;"));

  const auto exported = ws.exportRecords();
  WS_REQUIRE(exported.size() == 3);
  bool sawTrigger = false;
  for (const auto &r : exported) {
    if (r.docKind == WorkspaceDocKind::DatabaseTrigger) sawTrigger = true;
  }
  WS_REQUIRE(sawTrigger);

  SqlWorkspaceStubIndex restored;
  restored.importRecords(exported);
  WS_REQUIRE(restored.documentCount() == 3);

  const auto colPlan = restored.computeWorkspaceColumnRename("orders", "total_amt", "gross_amt");
  WS_REQUIRE(colPlan.ok);
  WS_REQUIRE(colPlan.totalReplacements >= 2);
  WS_REQUIRE(!colPlan.hasConflicts());

  // Conflict: column `id` already exists on `orders`
  const auto conflict = restored.computeWorkspaceColumnRename("orders", "total_amt", "id");
  WS_REQUIRE(conflict.ok && conflict.hasConflicts());
}

} // namespace

int main() {
  testCrossDocumentFindUsagesAndImpact();
  test100DocWorkspaceIncrementalPerformance();
  testPhase42PersistentWorkspaceStubIndex();
  testPhase50SchemaMigrationDdlPlanning();
  testCrossTabDeclarationInvalidation();
  testTriggerExportImportAndColumnRename();
  std::cout << "quesail-sql-workspace-index-tests (Phases 25-53) passed\n";
  return 0;
}
