#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/compiler/refactoring_engine.hpp"
#include "quesail/sql/compiler/quick_fix.hpp"
#include <iostream>
#include <stdexcept>

#undef assert
#define assert(cond) do { if (!(cond)) throw std::runtime_error("Assertion failed at line " + std::to_string(__LINE__) + ": " #cond); } while (0)

using namespace quesail::sql::compiler;

namespace {

MemoryCatalog makeRefactorCatalog() {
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

std::string applyEdits(const std::string &src, const RefactoringPlan &plan) {
  assert(!plan.fileEdits.empty());
  return plan.fileEdits.front().previewAfter;
}

void testExtractAndInlineCte() {
  const std::string sql =
      "-- keep header comment\n"
      "SELECT t.customer_id\n"
      "FROM (SELECT customer_id FROM orders WHERE total_amount > 100) t;";
  const std::size_t pos = sql.find("SELECT customer_id FROM");
  RefactoringRequest req;
  req.dialect = Dialect::PostgreSQL;
  req.kind = RefactoringKind::ExtractCte;
  req.source = sql;
  req.selection = {pos, pos};
  req.newName = "high_value_orders";

  const auto plan = planRefactoring(req);
  assert(plan.applicable && plan.safeToApply);
  const std::string after = applyEdits(sql, plan);
  assert(after.find("WITH high_value_orders AS") != std::string::npos);
  assert(after.find("FROM high_value_orders t") != std::string::npos);
  assert(after.find("-- keep header comment") != std::string::npos);

  // Now inline it back
  RefactoringRequest inReq;
  inReq.dialect = Dialect::PostgreSQL;
  inReq.kind = RefactoringKind::InlineCte;
  inReq.source = after;
  const std::size_t defPos = after.find("high_value_orders");
  inReq.selection = {defPos, defPos};
  const auto inPlan = planRefactoring(inReq);
  assert(inPlan.applicable && inPlan.safeToApply);
  const std::string inlined = applyEdits(after, inPlan);
  assert(inlined.find("WITH high_value_orders") == std::string::npos);
  assert(inlined.find("FROM (SELECT customer_id FROM orders WHERE total_amount > 100) t") != std::string::npos);

  // Recursive CTE must produce Blocking conflict
  const std::string recSql =
      "WITH RECURSIVE nums AS (SELECT 1 AS n UNION ALL SELECT n + 1 FROM nums WHERE n < 5) SELECT * FROM nums;";
  RefactoringRequest recReq;
  recReq.dialect = Dialect::PostgreSQL;
  recReq.kind = RefactoringKind::InlineCte;
  recReq.source = recSql;
  const std::size_t rPos = recSql.find("nums AS");
  recReq.selection = {rPos, rPos};
  const auto recPlan = planRefactoring(recReq);
  assert(recPlan.applicable && !recPlan.safeToApply);
  assert(!recPlan.conflicts.empty() && recPlan.conflicts.front().severity == RefactoringConflictSeverity::Blocking);
}

void testQualifyColumnsAndAmbiguityBlock() {
  const auto cat = makeRefactorCatalog();
  NameResolutionContext names{"app", "public", Dialect::PostgreSQL};

  const std::string okSql =
      "SELECT user_name, total_amount FROM users u JOIN orders o ON u.user_id = o.customer_id;";
  RefactoringRequest req;
  req.dialect = Dialect::PostgreSQL;
  req.kind = RefactoringKind::QualifyColumns;
  req.source = okSql;
  req.selection = {8, 8};
  const auto plan = planRefactoring(req, &cat, nullptr, names);
  assert(plan.applicable && plan.safeToApply);
  const std::string after = applyEdits(okSql, plan);
  assert(after.find("u.user_name") != std::string::npos);
  assert(after.find("o.total_amount") != std::string::npos);

  const std::string ambSql =
      "SELECT shared_id FROM users u JOIN orders o ON u.user_id = o.customer_id;";
  RefactoringRequest ambReq = req;
  ambReq.source = ambSql;
  const auto ambPlan = planRefactoring(ambReq, &cat, nullptr, names);
  assert(ambPlan.applicable && !ambPlan.safeToApply);
  bool hasBlocking = false;
  for (const auto &c : ambPlan.conflicts) {
    if (c.severity == RefactoringConflictSeverity::Blocking) hasBlocking = true;
  }
  assert(hasBlocking);
}

void testImplicitJoinToExplicitJoin() {
  const std::string sql =
      "SELECT u.user_name, o.total_amount FROM users u, orders o WHERE u.user_id = o.customer_id AND o.total_amount > 50;";
  RefactoringRequest req;
  req.dialect = Dialect::PostgreSQL;
  req.kind = RefactoringKind::ImplicitJoinToExplicitJoin;
  req.source = sql;
  req.selection = {42, 42};
  const auto plan = planRefactoring(req);
  assert(plan.applicable && plan.safeToApply);
  const std::string after = applyEdits(sql, plan);
  assert(after.find("INNER JOIN orders o ON u.user_id = o.customer_id") != std::string::npos);
  assert(after.find("WHERE o.total_amount > 50") != std::string::npos);

  // Oracle / Dameng (+) outer join
  const std::string dmSql =
      "SELECT u.user_name, o.order_id FROM users u, orders o WHERE u.user_id = o.customer_id(+);";
  RefactoringRequest dmReq;
  dmReq.dialect = Dialect::Oracle;
  dmReq.extension = SqlExtension::Dameng;
  dmReq.kind = RefactoringKind::ImplicitJoinToExplicitJoin;
  dmReq.source = dmSql;
  dmReq.selection = {35, 35};
  const auto dmPlan = planRefactoring(dmReq);
  assert(dmPlan.applicable && dmPlan.safeToApply);
  const std::string dmAfter = applyEdits(dmSql, dmPlan);
  assert(dmAfter.find("LEFT JOIN orders o ON u.user_id = o.customer_id") != std::string::npos);
}

void testInToExistsAndNullWarning() {
  const std::string sql =
      "SELECT u.user_name FROM users u WHERE u.user_id IN (SELECT o.customer_id FROM orders o WHERE o.total_amount > 10);";
  RefactoringRequest req;
  req.dialect = Dialect::PostgreSQL;
  req.kind = RefactoringKind::InToExists;
  req.source = sql;
  req.selection = {sql.find("IN ("), sql.find("IN (")};
  const auto plan = planRefactoring(req);
  assert(plan.applicable && plan.safeToApply);
  const std::string after = applyEdits(sql, plan);
  assert(after.find("EXISTS (SELECT 1 FROM orders o WHERE (o.total_amount > 10) AND o.customer_id = u.user_id)") != std::string::npos);

  const std::string notInSql =
      "SELECT u.user_name FROM users u WHERE u.user_id NOT IN (SELECT o.customer_id FROM orders o);";
  RefactoringRequest notReq = req;
  notReq.source = notInSql;
  notReq.selection = {notInSql.find("IN ("), notInSql.find("IN (")};
  const auto notPlan = planRefactoring(notReq);
  assert(notPlan.applicable && notPlan.safeToApply);
  assert(!notPlan.conflicts.empty() && notPlan.conflicts.front().severity == RefactoringConflictSeverity::Warning);
}

void testSafeRenameSymbolWithConflictsAndMultiFile() {
  const auto cat = makeRefactorCatalog();
  NameResolutionContext names{"app", "public", Dialect::PostgreSQL};

  // Alias collision must block
  const std::string aliasSql = "SELECT u.user_name, o.order_id FROM users u JOIN orders o ON u.user_id = o.customer_id;";
  RefactoringRequest blockReq;
  blockReq.dialect = Dialect::PostgreSQL;
  blockReq.kind = RefactoringKind::SafeRenameSymbol;
  blockReq.renameTarget = RenameTargetKind::Alias;
  blockReq.source = aliasSql;
  const std::size_t uPos = aliasSql.find("u.user_name");
  blockReq.selection = {uPos, uPos};
  blockReq.newName = "o";
  const auto blocked = planRefactoring(blockReq, &cat, nullptr, names);
  assert(blocked.applicable && !blocked.safeToApply);

  // Multi-file table rename + DDL generation + SELECT * warning
  SqlWorkspaceStubIndex wsIndex;
  wsIndex.upsertDocument("file:///other.sql", WorkspaceDocKind::QueryTab, Dialect::PostgreSQL,
                         "SELECT * FROM orders;");
  const std::string curSql = "SELECT o.order_id FROM orders o;";
  RefactoringRequest tblReq;
  tblReq.dialect = Dialect::PostgreSQL;
  tblReq.kind = RefactoringKind::SafeRenameSymbol;
  tblReq.renameTarget = RenameTargetKind::Table;
  tblReq.uri = "file:///current.sql";
  tblReq.source = curSql;
  tblReq.schemaName = "public";
  tblReq.objectName = "orders";
  tblReq.newName = "customer_orders";
  const auto tblPlan = planRefactoring(tblReq, &cat, &wsIndex, names);
  assert(tblPlan.applicable && tblPlan.safeToApply);
  assert(tblPlan.fileEdits.size() == 2);
  assert(!tblPlan.ddlStatements.empty());
  assert(tblPlan.ddlStatements.front().find("RENAME TO") != std::string::npos);

  // QuickFix integration check
  const std::string qfSql = "SELECT u.user_name FROM users u, orders o WHERE u.user_id = o.customer_id;";
  const auto comp = compile(Dialect::PostgreSQL, qfSql);
  const auto fixes = computeSqlQuickFixes(Dialect::PostgreSQL, qfSql, *comp, &cat, names, qfSql.find("users u"));
  bool hasImplicitFix = false;
  for (const auto &f : fixes) {
    if (f.id == "refactor.implicit_join_to_explicit") hasImplicitFix = true;
  }
  assert(hasImplicitFix);
}

} // namespace

int main() {
  testExtractAndInlineCte();
  testQualifyColumnsAndAmbiguityBlock();
  testImplicitJoinToExplicitJoin();
  testInToExistsAndNullWarning();
  testSafeRenameSymbolWithConflictsAndMultiFile();
  std::cout << "PASS refactoring_engine_test\n";
  return 0;
}
