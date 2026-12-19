#include "quesail/sql/compiler/refactoring_engine.hpp"
#include "quesail/sql/compiler/refactoring_migration.hpp"
#include "quesail/sql/compiler/workspace_index.hpp"
#include "quesail/sql/lsp/server.hpp"
#include <cstdio>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>

#undef assert
#define assert(cond)                                                               \
  do {                                                                             \
    if (!(cond))                                                                   \
      throw std::runtime_error("Assertion failed at line " +                       \
                               std::to_string(__LINE__) + ": " #cond);             \
  } while (0)

using namespace quesail::sql::compiler;
using namespace quesail::sql::lsp;

namespace {

MemoryCatalog makeTestCatalog() {
  MemoryCatalog cat;

  TableDefinition users;
  users.database = "app";
  users.schema = "public";
  users.name = "users";
  users.primaryKeyKnown = true;
  users.primaryKey = {"user_id"};
  users.columns = {
      {"user_id", ValueType::Integer, std::make_shared<SqlType>(SqlType{TypeFamily::Integer})},
      {"user_name", ValueType::String, std::make_shared<SqlType>(SqlType{TypeFamily::String})},
      {"shared_id", ValueType::Integer, std::make_shared<SqlType>(SqlType{TypeFamily::Integer})},
  };
  cat.tables.push_back(users);

  TableDefinition orders;
  orders.database = "app";
  orders.schema = "public";
  orders.name = "orders";
  orders.primaryKeyKnown = true;
  orders.primaryKey = {"order_id"};
  orders.columns = {
      {"order_id", ValueType::Integer, std::make_shared<SqlType>(SqlType{TypeFamily::Integer})},
      {"customer_id", ValueType::Integer, std::make_shared<SqlType>(SqlType{TypeFamily::Integer})},
      {"total_amount", ValueType::Decimal, std::make_shared<SqlType>(SqlType{TypeFamily::Decimal})},
      {"shared_id", ValueType::Integer, std::make_shared<SqlType>(SqlType{TypeFamily::Integer})},
  };
  cat.tables.push_back(orders);

  return cat;
}

std::string previewAfter(const RefactoringPlan &plan) {
  assert(!plan.fileEdits.empty());
  return plan.fileEdits.front().previewAfter;
}

bool hasConflictCode(const RefactoringPlan &plan,
                     const std::string &code,
                     RefactoringConflictSeverity sev) {
  for (const auto &c : plan.conflicts) {
    if (c.code == code && c.severity == sev) return true;
  }
  return false;
}

void testSubqueryToCte() {
  // 1. Derived table subquery with preserved comment and auto cte_1 name
  {
    const std::string sql =
        "-- keep top comment\n"
        "SELECT t.customer_id\n"
        "FROM (SELECT customer_id FROM orders WHERE total_amount > 50) t;";
    const std::size_t pos = sql.find("SELECT customer_id FROM");
    RefactoringRequest req;
    req.dialect = Dialect::PostgreSQL;
    req.kind = RefactoringKind::SubqueryToCte;
    req.source = sql;
    req.selection = {pos, pos};
    const auto plan = planRefactoring(req);
    assert(plan.applicable && plan.safeToApply);
    assert(plan.kind == RefactoringKind::SubqueryToCte);
    const std::string after = previewAfter(plan);
    assert(after.find("WITH cte_1 AS") != std::string::npos);
    assert(after.find("FROM cte_1 t") != std::string::npos);
    assert(after.find("-- keep top comment") != std::string::npos);
  }

  // 2. IN (SELECT ...) subquery hoisted to CTE
  {
    const std::string sql =
        "SELECT u.user_name FROM users u WHERE u.user_id IN "
        "(SELECT o.customer_id FROM orders o WHERE o.total_amount > 100);";
    const std::size_t pos = sql.find("SELECT o.customer_id");
    RefactoringRequest req;
    req.dialect = Dialect::PostgreSQL;
    req.kind = RefactoringKind::SubqueryToCte;
    req.source = sql;
    req.selection = {pos, pos};
    const auto plan = planRefactoring(req);
    assert(plan.applicable && plan.safeToApply);
    const std::string after = previewAfter(plan);
    assert(after.find("WITH cte_1 AS") != std::string::npos);
    assert(after.find("IN (SELECT * FROM cte_1)") != std::string::npos);
  }

  // 3. Existing WITH cte_1 -> auto picks cte_2
  {
    const std::string sql =
        "WITH cte_1 AS (SELECT user_id FROM users)\n"
        "SELECT t.customer_id FROM (SELECT customer_id FROM orders) t;";
    const std::size_t pos = sql.find("SELECT customer_id FROM");
    RefactoringRequest req;
    req.dialect = Dialect::PostgreSQL;
    req.kind = RefactoringKind::SubqueryToCte;
    req.source = sql;
    req.selection = {pos, pos};
    const auto plan = planRefactoring(req);
    assert(plan.applicable && plan.safeToApply);
    const std::string after = previewAfter(plan);
    assert(after.find("cte_2 AS") != std::string::npos);
    assert(after.find("FROM cte_2 t") != std::string::npos);
  }

  // 4. Correlated subquery must block hoisting
  {
    const std::string sql =
        "SELECT u.user_name FROM users u WHERE EXISTS "
        "(SELECT 1 FROM orders o WHERE o.customer_id = u.user_id);";
    const std::size_t pos = sql.find("SELECT 1 FROM orders");
    RefactoringRequest req;
    req.dialect = Dialect::PostgreSQL;
    req.kind = RefactoringKind::SubqueryToCte;
    req.source = sql;
    req.selection = {pos, pos};
    const auto plan = planRefactoring(req);
    assert(plan.applicable && !plan.safeToApply);
    assert(hasConflictCode(plan, "refactor.correlated_subquery",
                           RefactoringConflictSeverity::Blocking));
  }
}

void testCteToSubquery() {
  // 1. Single-use non-recursive CTE without explicit alias
  {
    const std::string sql =
        "WITH big_orders AS (SELECT customer_id, total_amount FROM orders WHERE total_amount > 100)\n"
        "SELECT big_orders.customer_id FROM big_orders;";
    const std::size_t pos = sql.find("big_orders AS");
    RefactoringRequest req;
    req.dialect = Dialect::PostgreSQL;
    req.kind = RefactoringKind::CteToSubquery;
    req.source = sql;
    req.selection = {pos, pos};
    const auto plan = planRefactoring(req);
    assert(plan.applicable && plan.safeToApply);
    const std::string after = previewAfter(plan);
    assert(after.find("WITH big_orders") == std::string::npos);
    assert(after.find("FROM (SELECT customer_id, total_amount FROM orders WHERE total_amount > 100) AS big_orders") !=
           std::string::npos);
  }

  // 2. Multi-CTE: remove only the targeted single-use CTE
  {
    const std::string sql =
        "WITH a AS (SELECT user_id FROM users),\n"
        "     b AS (SELECT customer_id FROM orders)\n"
        "SELECT a.user_id, b.customer_id FROM a JOIN b ON a.user_id = b.customer_id;";
    const std::size_t pos = sql.find("b AS");
    RefactoringRequest req;
    req.dialect = Dialect::PostgreSQL;
    req.kind = RefactoringKind::CteToSubquery;
    req.source = sql;
    req.selection = {pos, pos};
    const auto plan = planRefactoring(req);
    assert(plan.applicable && plan.safeToApply);
    const std::string after = previewAfter(plan);
    assert(after.find("a AS (SELECT user_id FROM users)") != std::string::npos);
    assert(after.find("b AS (SELECT customer_id FROM orders)") == std::string::npos);
    assert(after.find("(SELECT customer_id FROM orders) AS b") != std::string::npos);
  }

  // 3. Multi-use CTE must block CteToSubquery
  {
    const std::string sql =
        "WITH dup AS (SELECT user_id FROM users)\n"
        "SELECT d1.user_id FROM dup d1 JOIN dup d2 ON d1.user_id = d2.user_id;";
    const std::size_t pos = sql.find("dup AS");
    RefactoringRequest req;
    req.dialect = Dialect::PostgreSQL;
    req.kind = RefactoringKind::CteToSubquery;
    req.source = sql;
    req.selection = {pos, pos};
    const auto plan = planRefactoring(req);
    assert(plan.applicable && !plan.safeToApply);
    assert(hasConflictCode(plan, "refactor.cte_multiple_uses",
                           RefactoringConflictSeverity::Blocking));
  }

  // 4. Recursive CTE must block
  {
    const std::string sql =
        "WITH RECURSIVE r AS (SELECT 1 AS n UNION ALL SELECT n + 1 FROM r WHERE n < 3)\n"
        "SELECT n FROM r;";
    const std::size_t pos = sql.find("r AS");
    RefactoringRequest req;
    req.dialect = Dialect::PostgreSQL;
    req.kind = RefactoringKind::CteToSubquery;
    req.source = sql;
    req.selection = {pos, pos};
    const auto plan = planRefactoring(req);
    assert(plan.applicable && !plan.safeToApply);
    assert(hasConflictCode(plan, "refactor.recursive_cte",
                           RefactoringConflictSeverity::Blocking));
  }

  // 5. Unused CTE produces Warning and removes definition
  {
    const std::string sql =
        "WITH unused_cte AS (SELECT 1 AS x)\n"
        "SELECT user_id FROM users;";
    const std::size_t pos = sql.find("unused_cte");
    RefactoringRequest req;
    req.dialect = Dialect::PostgreSQL;
    req.kind = RefactoringKind::CteToSubquery;
    req.source = sql;
    req.selection = {pos, pos};
    const auto plan = planRefactoring(req);
    assert(plan.applicable && plan.safeToApply);
    assert(hasConflictCode(plan, "refactor.cte_unused",
                           RefactoringConflictSeverity::Warning));
  }
}

void testExpandSelectStar() {
  const auto cat = makeTestCatalog();
  NameResolutionContext names{"app", "public", Dialect::PostgreSQL};

  // 1. Single-table SELECT *
  {
    const std::string sql = "SELECT * FROM users u;";
    RefactoringRequest req;
    req.dialect = Dialect::PostgreSQL;
    req.kind = RefactoringKind::ExpandSelectStar;
    req.source = sql;
    req.selection = {sql.find('*'), sql.find('*') + 1};
    const auto plan = planRefactoring(req, &cat, nullptr, names);
    assert(plan.applicable && plan.safeToApply);
    const std::string after = previewAfter(plan);
    assert(after.find("u.user_id, u.user_name, u.shared_id") != std::string::npos);
  }

  // 2. Multi-table SELECT * warns on duplicate shared_id
  {
    const std::string sql =
        "SELECT * FROM users u JOIN orders o ON u.user_id = o.customer_id;";
    RefactoringRequest req;
    req.dialect = Dialect::PostgreSQL;
    req.kind = RefactoringKind::ExpandSelectStar;
    req.source = sql;
    req.selection = {sql.find('*'), sql.find('*') + 1};
    const auto plan = planRefactoring(req, &cat, nullptr, names);
    assert(plan.applicable && plan.safeToApply);
    assert(hasConflictCode(plan, "refactor.duplicate_expanded_column",
                           RefactoringConflictSeverity::Warning));
    const std::string after = previewAfter(plan);
    assert(after.find("u.user_id") != std::string::npos);
    assert(after.find("o.order_id") != std::string::npos);
  }

  // 3. Qualified SELECT o.*
  {
    const std::string sql =
        "SELECT u.user_name, o.* FROM users u JOIN orders o ON u.user_id = o.customer_id;";
    const std::size_t starPos = sql.find("o.*");
    RefactoringRequest req;
    req.dialect = Dialect::PostgreSQL;
    req.kind = RefactoringKind::ExpandSelectStar;
    req.source = sql;
    req.selection = {starPos, starPos + 3};
    const auto plan = planRefactoring(req, &cat, nullptr, names);
    assert(plan.applicable && plan.safeToApply);
    const std::string after = previewAfter(plan);
    assert(after.find("o.order_id, o.customer_id, o.total_amount, o.shared_id") != std::string::npos);
    assert(after.find("u.user_name") != std::string::npos);
  }

  // 4. Unknown table blocks expansion
  {
    const std::string sql = "SELECT * FROM unknown_tbl;";
    RefactoringRequest req;
    req.dialect = Dialect::PostgreSQL;
    req.kind = RefactoringKind::ExpandSelectStar;
    req.source = sql;
    req.selection = {sql.find('*'), sql.find('*') + 1};
    const auto plan = planRefactoring(req, &cat, nullptr, names);
    assert(plan.applicable && !plan.safeToApply);
    assert(hasConflictCode(plan, "refactor.unknown_table_columns",
                           RefactoringConflictSeverity::Blocking));
  }

  // 5. Unknown qualifier blocks expansion
  {
    const std::string sql = "SELECT ghost.* FROM users u;";
    const std::size_t pos = sql.find("ghost.*");
    RefactoringRequest req;
    req.dialect = Dialect::PostgreSQL;
    req.kind = RefactoringKind::ExpandSelectStar;
    req.source = sql;
    req.selection = {pos, pos + 7};
    const auto plan = planRefactoring(req, &cat, nullptr, names);
    assert(plan.applicable && !plan.safeToApply);
    assert(hasConflictCode(plan, "refactor.unknown_qualifier",
                           RefactoringConflictSeverity::Blocking));
  }
}

void testExtractCommonPredicate() {
  // 1. Classic (a AND b) OR (a AND c) -> a AND (b OR c)
  {
    const std::string sql =
        "-- keep predicate comment\n"
        "SELECT order_id FROM orders WHERE (customer_id = 1 AND total_amount > 10) OR (customer_id = 1 AND total_amount < 0);";
    const std::size_t pos = sql.find("customer_id = 1");
    RefactoringRequest req;
    req.dialect = Dialect::PostgreSQL;
    req.kind = RefactoringKind::ExtractCommonPredicate;
    req.source = sql;
    req.selection = {pos, pos};
    const auto plan = planRefactoring(req);
    assert(plan.applicable && plan.safeToApply);
    const std::string after = previewAfter(plan);
    assert(after.find("-- keep predicate comment") != std::string::npos);
    assert(after.find("customer_id = 1 AND (total_amount > 10 OR total_amount < 0)") !=
           std::string::npos);
  }

  // 2. Three branches with multiple common conjuncts
  {
    const std::string sql =
        "SELECT order_id FROM orders WHERE (a = 1 AND b = 2 AND x = 1) OR (a = 1 AND b = 2 AND x = 2) OR (a = 1 AND b = 2 AND x = 3);";
    const std::size_t pos = sql.find("a = 1");
    RefactoringRequest req;
    req.dialect = Dialect::PostgreSQL;
    req.kind = RefactoringKind::ExtractCommonPredicate;
    req.source = sql;
    req.selection = {pos, pos};
    const auto plan = planRefactoring(req);
    assert(plan.applicable && plan.safeToApply);
    const std::string after = previewAfter(plan);
    assert(after.find("a = 1 AND b = 2 AND (x = 1 OR x = 2 OR x = 3)") != std::string::npos);
  }

  // 3. Redundant branch warns and simplifies
  {
    const std::string sql =
        "SELECT order_id FROM orders WHERE (customer_id = 1 AND total_amount > 50) OR (customer_id = 1);";
    const std::size_t pos = sql.find("customer_id = 1");
    RefactoringRequest req;
    req.dialect = Dialect::PostgreSQL;
    req.kind = RefactoringKind::ExtractCommonPredicate;
    req.source = sql;
    req.selection = {pos, pos};
    const auto plan = planRefactoring(req);
    assert(plan.applicable && plan.safeToApply);
    assert(hasConflictCode(plan, "refactor.predicate_redundant_branch",
                           RefactoringConflictSeverity::Warning));
  }

  // 4. Volatile function emits warning
  {
    const std::string sql =
        "SELECT order_id FROM orders WHERE (RANDOM() > 0.5 AND total_amount > 10) OR (RANDOM() > 0.5 AND total_amount < 0);";
    const std::size_t pos = sql.find("RANDOM()");
    RefactoringRequest req;
    req.dialect = Dialect::PostgreSQL;
    req.kind = RefactoringKind::ExtractCommonPredicate;
    req.source = sql;
    req.selection = {pos, pos};
    const auto plan = planRefactoring(req);
    assert(plan.applicable && plan.safeToApply);
    assert(hasConflictCode(plan, "refactor.nondeterministic_predicate",
                           RefactoringConflictSeverity::Warning));
  }
}

void testUnifiedCrossObjectRenameAndTopologicalOrder() {
  const auto cat = makeTestCatalog();
  NameResolutionContext names{"app", "public", Dialect::PostgreSQL};

  SqlWorkspaceStubIndex idx;
  // Local .sql script
  idx.upsertDocument("file:///scripts/report.sql", WorkspaceDocKind::ScriptFile,
                     Dialect::PostgreSQL, "SELECT o.order_id FROM orders o;");
  // Open query tab
  idx.upsertDocument("tab://scratch-1", WorkspaceDocKind::QueryTab,
                     Dialect::PostgreSQL, "SELECT order_id FROM orders;");

  // Live DB View (base) depending on orders
  const std::string vBaseDdl =
      "CREATE VIEW public.v_orders_base AS SELECT order_id, customer_id FROM orders;";
  idx.upsertDatabaseObject("db://prod/app/public/view/v_orders_base",
                           WorkspaceDocKind::DatabaseView, Dialect::PostgreSQL, vBaseDdl,
                           {"public", "v_orders_base", "view", "", vBaseDdl});

  // Live DB View (top) depending transitively on v_orders_base
  const std::string vTopDdl =
      "CREATE VIEW public.v_orders_top AS SELECT order_id FROM v_orders_base;";
  idx.upsertDatabaseObject("db://prod/app/public/view/v_orders_top",
                           WorkspaceDocKind::DatabaseView, Dialect::PostgreSQL, vTopDdl,
                           {"public", "v_orders_top", "view", "", vTopDdl});

  // Live DB Routine referencing orders
  const std::string procDdl =
      "CREATE PROCEDURE public.sp_count_orders() LANGUAGE plpgsql AS $$ BEGIN PERFORM * FROM orders; END; $$;";
  idx.upsertDatabaseObject("db://prod/app/public/procedure/sp_count_orders",
                           WorkspaceDocKind::DatabaseRoutine, Dialect::PostgreSQL, procDdl,
                           {"public", "sp_count_orders", "procedure", "sp_count_orders()", procDdl});

  // Live DB Trigger referencing orders
  const std::string trgDdl =
      "CREATE TRIGGER trg_orders_audit AFTER INSERT ON orders FOR EACH ROW EXECUTE FUNCTION audit_fn();";
  idx.upsertDatabaseObject("db://prod/app/public/trigger/trg_orders_audit",
                           WorkspaceDocKind::DatabaseTrigger, Dialect::PostgreSQL, trgDdl,
                           {"public", "trg_orders_audit", "trigger", "", trgDdl});

  // Verify split impact counts on raw index
  const auto impact = idx.analyzeImpact("orders");
  assert(impact.scriptFileCount == 1);
  assert(impact.queryTabCount == 1);
  assert(impact.viewCount == 1);
  assert(impact.routineCount == 1);
  assert(impact.triggerCount == 1);

  // Verify persistence round-trip preserves WorkspaceObjectMetadata
  const auto tmpPath =
      std::filesystem::temp_directory_path() / "quesail_ws_meta_roundtrip.qstb";
  assert(idx.saveToFile(tmpPath.string()));
  SqlWorkspaceStubIndex loaded;
  assert(loaded.loadFromFile(tmpPath.string()));
  std::error_code ec;
  std::filesystem::remove(tmpPath, ec);

  WorkspaceStubRecord rec;
  assert(loaded.getRecord("db://prod/app/public/procedure/sp_count_orders", rec));
  assert(rec.metadata.schemaName == "public");
  assert(rec.metadata.objectName == "sp_count_orders");
  assert(rec.metadata.signature == "sp_count_orders()");
  assert(rec.metadata.definition.find("PERFORM * FROM orders") != std::string::npos);

  // Plan schema migration & verify topological ordering
  SchemaMigrationRequest migReq;
  migReq.dialect = Dialect::PostgreSQL;
  migReq.kind = SchemaMigrationKind::RenameTable;
  migReq.schemaName = "public";
  migReq.tableName = "orders";
  migReq.newName = "customer_orders";
  const auto migPlan = planSchemaMigration(migReq, &cat, &loaded, names);
  assert(migPlan.safeToApply);
  assert(migPlan.impactSummary.scriptFileCount == 1);
  assert(migPlan.impactSummary.queryTabCount == 1);
  assert(migPlan.impactSummary.viewCount == 2); // v_orders_base + transitive v_orders_top
  assert(migPlan.impactSummary.routineCount == 1);
  assert(migPlan.impactSummary.triggerCount == 1);

  // Check step order: table -> v_orders_base -> v_orders_top -> sp_count_orders -> trg_orders_audit
  auto posOfStep = [&](const std::string &objName) -> std::size_t {
    for (std::size_t i = 0; i < migPlan.orderedSteps.size(); ++i) {
      if (migPlan.orderedSteps[i].objectName == objName) return i;
    }
    throw std::runtime_error("Missing migration step for " + objName);
  };
  const std::size_t pTable = posOfStep("orders");
  const std::size_t pVBase = posOfStep("v_orders_base");
  const std::size_t pVTop = posOfStep("v_orders_top");
  const std::size_t pProc = posOfStep("sp_count_orders");
  const std::size_t pTrg = posOfStep("trg_orders_audit");
  assert(pTable < pVBase);
  assert(pVBase < pVTop);
  assert(pTable < pProc);
  assert(pTable < pTrg);
  assert(migPlan.orderedSteps[pVBase].statement.find("CREATE OR REPLACE VIEW") != std::string::npos);
  assert(migPlan.orderedSteps[pVBase].statement.find("customer_orders") != std::string::npos);
  assert(migPlan.orderedSteps[pProc].statement.find("CREATE OR REPLACE PROCEDURE") != std::string::npos);
  assert(migPlan.orderedSteps[pTrg].statement.find("CREATE OR REPLACE TRIGGER") != std::string::npos);

  // SafeRenameSymbol propagates impactSummary, affectedTargets, orderedMigrationSteps
  RefactoringRequest renameReq;
  renameReq.dialect = Dialect::PostgreSQL;
  renameReq.kind = RefactoringKind::SafeRenameSymbol;
  renameReq.renameTarget = RenameTargetKind::Table;
  renameReq.uri = "tab://scratch-1";
  renameReq.source = "SELECT order_id FROM orders;";
  renameReq.schemaName = "public";
  renameReq.objectName = "orders";
  renameReq.newName = "customer_orders";
  const auto renamePlan = planRefactoring(renameReq, &cat, &loaded, names);
  assert(renamePlan.applicable && renamePlan.safeToApply);
  assert(renamePlan.impactSummary.viewCount == 2);
  assert(renamePlan.impactSummary.routineCount == 1);
  assert(renamePlan.impactSummary.triggerCount == 1);
  assert(!renamePlan.orderedMigrationSteps.empty());
  assert(!renamePlan.affectedTargets.empty());
  assert(renamePlan.ddlStatements.front().find("RENAME TO") != std::string::npos);

  // Blocking conflict classification when renaming table to existing table name 'users'
  renameReq.newName = "users";
  const auto blocked = planRefactoring(renameReq, &cat, &loaded, names);
  assert(blocked.applicable && !blocked.safeToApply);
  assert(!blocked.orderedMigrationSteps.empty());
  assert(blocked.orderedMigrationSteps.front().severity == MigrationConflictSeverity::Blocking);

  // Verify column rename only hits target table's column
  SqlWorkspaceStubIndex colIdx;
  colIdx.upsertDocument("file:///u.sql", WorkspaceDocKind::ScriptFile,
                        Dialect::PostgreSQL, "SELECT u.shared_id FROM users u;");
  colIdx.upsertDocument("file:///o.sql", WorkspaceDocKind::ScriptFile,
                        Dialect::PostgreSQL, "SELECT o.shared_id FROM orders o;");
  RefactoringRequest colReq;
  colReq.dialect = Dialect::PostgreSQL;
  colReq.kind = RefactoringKind::SafeRenameSymbol;
  colReq.renameTarget = RenameTargetKind::Column;
  colReq.uri = "file:///o.sql";
  colReq.source = "SELECT o.shared_id FROM orders o;";
  colReq.schemaName = "public";
  colReq.objectName = "orders";
  colReq.columnName = "shared_id";
  colReq.newName = "order_shared_id";
  const auto colPlan = planRefactoring(colReq, &cat, &colIdx, names);
  assert(colPlan.applicable && colPlan.safeToApply);
  for (const auto &fe : colPlan.fileEdits) {
    assert(fe.uri != "file:///u.sql");
  }
}

void testLspRefactoringCommands() {
  LspServerOptions opts;
  opts.defaultDialect = Dialect::PostgreSQL;
  opts.names = {"app", "public", Dialect::PostgreSQL};
  opts.catalog = makeTestCatalog();
  SqlLspServer server(std::move(opts));

  server.workspaceIndex().upsertDatabaseObject(
      "db://prod/app/public/view/v_orders", WorkspaceDocKind::DatabaseView,
      Dialect::PostgreSQL,
      "CREATE VIEW v_orders AS SELECT order_id FROM orders;",
      {"public", "v_orders", "view", "",
       "CREATE VIEW v_orders AS SELECT order_id FROM orders;"});

  const auto initResp = server.handleMessage(
      R"({"jsonrpc":"2.0","id":1,"method":"initialize","params":{}})");
  assert(!initResp.outgoingJsonMessages.empty());
  const std::string &initJson = initResp.outgoingJsonMessages.front();
  assert(initJson.find("quesail.refactor.subqueryToCte") != std::string::npos);
  assert(initJson.find("quesail.refactor.expandSelectStar") != std::string::npos);
  assert(initJson.find("quesail.refactor.safeRenamePreview") != std::string::npos);

  const std::string docText = "SELECT * FROM orders o;";
  server.handleMessage(
      R"({"jsonrpc":"2.0","method":"textDocument/didOpen","params":{"textDocument":{"uri":"file:///q.sql","languageId":"sql","version":1,"text":"SELECT * FROM orders o;"}}})");

  const auto caResp = server.handleMessage(
      R"({"jsonrpc":"2.0","id":2,"method":"textDocument/codeAction","params":{"textDocument":{"uri":"file:///q.sql"},"range":{"start":{"line":0,"character":7},"end":{"line":0,"character":8}}}})");
  assert(!caResp.outgoingJsonMessages.empty());
  assert(caResp.outgoingJsonMessages.front().find("Expand SELECT *") != std::string::npos);

  const auto execExpand = server.handleMessage(
      R"({"jsonrpc":"2.0","id":3,"method":"workspace/executeCommand","params":{"command":"quesail.refactor.expandSelectStar","arguments":[{"uri":"file:///q.sql","startOffset":7,"endOffset":8}]}})");
  assert(!execExpand.outgoingJsonMessages.empty());
  const std::string &expJson = execExpand.outgoingJsonMessages.front();
  assert(expJson.find("\"safeToApply\":true") != std::string::npos);
  assert(expJson.find("o.order_id, o.customer_id, o.total_amount, o.shared_id") != std::string::npos);

  const auto execRename = server.handleMessage(
      R"({"jsonrpc":"2.0","id":4,"method":"workspace/executeCommand","params":{"command":"quesail.refactor.safeRenamePreview","arguments":[{"uri":"file:///q.sql","schemaName":"public","objectName":"orders","newName":"customer_orders","renameTarget":"table"}]}})");
  assert(!execRename.outgoingJsonMessages.empty());
  const std::string &renJson = execRename.outgoingJsonMessages.front();
  assert(renJson.find("\"viewCount\":1") != std::string::npos);
  assert(renJson.find("CREATE OR REPLACE VIEW") != std::string::npos);
  assert(renJson.find("orderedSteps") != std::string::npos);

  (void)docText;
}

} // namespace

int main() {
  testSubqueryToCte();
  testCteToSubquery();
  testExpandSelectStar();
  testExtractCommonPredicate();
  testUnifiedCrossObjectRenameAndTopologicalOrder();
  testLspRefactoringCommands();
  std::cout << "PASS refactoring_query_and_rename_test\n";
  return 0;
}
