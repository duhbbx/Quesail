// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/optimizer/counterexample_generator.hpp"
#include "quesail/sql/optimizer/semantic_query_opt.hpp"
#include "quesail/sql/optimizer/workload_index_advisor.hpp"
#include <iostream>
#include <stdexcept>
#include <string>

#define CHECK(cond)                                                                                \
  do {                                                                                             \
    if (!(cond))                                                                                   \
      throw std::runtime_error("Check failed at line " + std::to_string(__LINE__) + ": " #cond);   \
  } while (0)

using namespace quesail::sql::compiler;
using namespace quesail::sql::optimizer;

namespace {

std::shared_ptr<SqlType> intType(Nullability n) {
  auto st = std::make_shared<SqlType>();
  st->family = TypeFamily::Integer;
  st->nullability = n;
  st->bits = 32;
  return st;
}

std::shared_ptr<SqlType> textType(Nullability n) {
  auto st = std::make_shared<SqlType>();
  st->family = TypeFamily::VarCharacter;
  st->nullability = n;
  return st;
}

MemoryCatalog makeCatalog() {
  MemoryCatalog cat;

  TableDefinition users;
  users.name = "users";
  users.primaryKeyKnown = true;
  users.primaryKey = {"id"};
  users.columns = {
      ColumnDefinition{"id", ValueType::Integer, intType(Nullability::NotNull), true},
      ColumnDefinition{"age", ValueType::Integer, intType(Nullability::Nullable), false},
      ColumnDefinition{"status", ValueType::String, textType(Nullability::Nullable), false},
  };
  cat.tables.push_back(users);

  TableDefinition orders;
  orders.name = "orders";
  orders.primaryKeyKnown = true;
  orders.primaryKey = {"id"};
  orders.columns = {
      ColumnDefinition{"id", ValueType::Integer, intType(Nullability::NotNull), true},
      ColumnDefinition{"user_id", ValueType::Integer, intType(Nullability::NotNull), true},
      ColumnDefinition{"tenant_id", ValueType::Integer, intType(Nullability::NotNull), true},
      ColumnDefinition{"created_at", ValueType::Integer, intType(Nullability::NotNull), true},
      ColumnDefinition{"amount", ValueType::Integer, intType(Nullability::Nullable), false},
  };
  ForeignKeyDefinition fk;
  fk.name = "fk_orders_user";
  fk.columns = {"user_id"};
  fk.refTable = "users";
  fk.refColumns = {"id"};
  orders.foreignKeys.push_back(fk);
  cat.tables.push_back(orders);

  return cat;
}

void testSemanticQueryOpt() {
  const MemoryCatalog cat = makeCatalog();
  const DialectProfile pg{Dialect::PostgreSQL, SqlExtension::None};
  NameResolutionContext ctx;
  ctx.dialect = Dialect::PostgreSQL;

  // 1. FK + NOT NULL redundant INNER JOIN elimination.
  const auto fkRes = runSemanticQueryOptimization(
      pg,
      "SELECT o.id, o.amount FROM orders o INNER JOIN users u ON o.user_id = u.id",
      cat, ctx);
  bool sawFkElim = false;
  for (const auto &t : fkRes.transformations) {
    if (t.kind == SemanticOptRuleKind::RedundantFkJoinEliminated) sawFkElim = true;
  }
  CHECK(sawFkElim);
  CHECK(fkRes.planChanged);
  CHECK(fkRes.optimizedSql.find("users") == std::string::npos);

  // 2. CHECK constraint contradiction pruning.
  SemanticOptConfig chkCfg;
  TableCheckConstraint ageChk;
  ageChk.tableName = "users";
  ageChk.columnName = "age";
  ageChk.minInclusive = 0;
  ageChk.maxInclusive = 150;
  chkCfg.checkConstraints.push_back(ageChk);
  const auto chkRes = runSemanticQueryOptimization(
      pg, "SELECT id FROM users WHERE age < 0", cat, ctx, chkCfg);
  bool sawPrune = false;
  for (const auto &t : chkRes.transformations) {
    if (t.kind == SemanticOptRuleKind::CheckContradictionPruned) sawPrune = true;
  }
  CHECK(sawPrune);
  CHECK(chkRes.planChanged);

  // 3. Unique-key redundant DISTINCT elimination.
  const auto distRes = runSemanticQueryOptimization(
      pg, "SELECT DISTINCT id, age FROM users", cat, ctx);
  bool sawDist = false;
  for (const auto &t : distRes.transformations) {
    if (t.kind == SemanticOptRuleKind::RedundantDistinctEliminated) sawDist = true;
  }
  CHECK(sawDist);

  // 4. Correlated subquery unnest hint.
  const auto unnestRes = runSemanticQueryOptimization(
      pg,
      "SELECT u.id FROM users u WHERE EXISTS (SELECT 1 FROM orders o WHERE o.user_id = u.id)",
      cat, ctx);
  bool sawUnnest = false;
  for (const auto &t : unnestRes.transformations) {
    if (t.kind == SemanticOptRuleKind::CorrelatedSubqueryUnnestable) sawUnnest = true;
  }
  CHECK(sawUnnest);

  std::cout << "[PASS] SemanticQueryOpt: fkElim=1 checkPrune=1 distinctElim=1 unnestHint=1\n";
}

void testCounterexampleGenerator() {
  const MemoryCatalog cat = makeCatalog();
  const DialectProfile pg{Dialect::PostgreSQL, SqlExtension::None};
  NameResolutionContext ctx;
  ctx.dialect = Dialect::PostgreSQL;

  // (a) COUNT(*) vs COUNT(nullable amount) -> counterexample!
  const auto cNull = checkEquivalenceWithCounterexample(
      pg, "SELECT COUNT(*) FROM orders", "SELECT COUNT(amount) FROM orders", cat, ctx);
  CHECK(cNull.verdict.provenNotEquivalent());
  CHECK(cNull.counterexample.found);
  CHECK(cNull.counterexample.lhsOutputRows != cNull.counterexample.rhsOutputRows);

  // (b) COUNT(*) vs COUNT(NOT NULL id) -> proven equivalent!
  const auto cEq = checkEquivalenceWithCounterexample(
      pg, "SELECT COUNT(*) FROM orders", "SELECT COUNT(id) FROM orders", cat, ctx);
  CHECK(cEq.verdict.provenEquivalent());
  CHECK(!cEq.counterexample.found);

  // (c) LEFT JOIN vs INNER JOIN -> counterexample!
  const auto cJoin = checkEquivalenceWithCounterexample(
      pg,
      "SELECT u.id, o.id FROM users u LEFT JOIN orders o ON u.id = o.user_id",
      "SELECT u.id, o.id FROM users u INNER JOIN orders o ON u.id = o.user_id",
      cat, ctx);
  CHECK(cJoin.verdict.provenNotEquivalent());
  CHECK(cJoin.counterexample.found);
  CHECK(cJoin.counterexample.inputTables.size() == 2);

  // (d) LEFT JOIN ON vs WHERE filter -> counterexample!
  const auto cOnWhere = checkEquivalenceWithCounterexample(
      pg,
      "SELECT u.id FROM users u LEFT JOIN orders o ON u.id = o.user_id AND o.amount = 10",
      "SELECT u.id FROM users u LEFT JOIN orders o ON u.id = o.user_id WHERE o.amount = 10",
      cat, ctx);
  CHECK(cOnWhere.verdict.provenNotEquivalent());
  CHECK(cOnWhere.counterexample.found);

  // (e) UNION vs UNION ALL -> counterexample!
  const auto cUnion = checkEquivalenceWithCounterexample(
      pg,
      "SELECT id FROM users UNION SELECT id FROM users",
      "SELECT id FROM users UNION ALL SELECT id FROM users",
      cat, ctx);
  CHECK(cUnion.verdict.provenNotEquivalent());
  CHECK(cUnion.counterexample.found);

  // (f) NOT IN vs NOT EXISTS -> 3VL NULL counterexample!
  const auto cNotIn = checkEquivalenceWithCounterexample(
      pg,
      "SELECT id FROM users WHERE id NOT IN (SELECT amount FROM orders)",
      "SELECT id FROM users u WHERE NOT EXISTS (SELECT 1 FROM orders o WHERE o.amount = u.id)",
      cat, ctx);
  CHECK(cNotIn.verdict.provenNotEquivalent());
  CHECK(cNotIn.counterexample.found);

  std::cout << "[PASS] CounterexampleGenerator: 6/6 equivalence & witness cases verified\n";
}

void testWorkloadIndexAdvisor() {
  const MemoryCatalog cat = makeCatalog();
  const DialectProfile pg{Dialect::PostgreSQL, SqlExtension::None};

  std::vector<WorkloadQuery> workload = {
      {"SELECT id, amount FROM orders WHERE tenant_id = 1", 5.0},
      {"SELECT id, amount FROM orders WHERE tenant_id = 1 AND created_at > 100 ORDER BY created_at", 10.0},
  };

  WorkloadIndexSolverOptions opts;
  opts.existingIndexes = {
      ExistingIndexSpec{"idx_orders_tenant", "orders", {"tenant_id"}, {}},
      ExistingIndexSpec{"idx_orders_tenant_user", "orders", {"tenant_id", "user_id"}, {}},
      ExistingIndexSpec{"idx_orders_pk_dup", "orders", {"id"}, {}},
  };

  const auto plan = solveWorkloadIndexPlan(pg, cat, workload, opts);
  CHECK(plan.totalQueries == 2);
  // Expect idx_orders_tenant (prefix of idx_orders_tenant_user) and idx_orders_pk_dup flagged!
  CHECK(plan.redundantExistingIndexes.size() >= 2);
  std::cout << "[PASS] WorkloadIndexAdvisor: redundantExisting=" << plan.redundantExistingIndexes.size()
            << " consolidated=" << plan.consolidatedRecommendations.size()
            << " netGain=" << plan.netWorkloadGain << "\n";
}

} // namespace

int main() {
  testSemanticQueryOpt();
  testCounterexampleGenerator();
  testWorkloadIndexAdvisor();
  std::cout << "ALL Wave 2B SQO / Counterexample / Workload Index tests passed.\n";
  return 0;
}
