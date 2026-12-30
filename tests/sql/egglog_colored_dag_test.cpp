// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/optimizer/colored_egraph.hpp"
#include "quesail/sql/optimizer/dag_extractor.hpp"
#include "quesail/sql/optimizer/egglog_lattice.hpp"
#include "quesail/sql/optimizer/equivalence_verifier.hpp"
#include "quesail/sql/optimizer/ir_conversion.hpp"
#include "quesail/sql/optimizer/rex_lowering.hpp"
#include "quesail/sql/optimizer/smart_advisor.hpp"
#include <cassert>
#include <chrono>
#include <iostream>
#include <string>
#include <vector>

using namespace quesail::sql::compiler;
using namespace quesail::sql::optimizer;

namespace {

std::shared_ptr<SqlType> int32Type(Nullability n) {
  auto st = std::make_shared<SqlType>();
  st->family = TypeFamily::Integer;
  st->nullability = n;
  st->unsignedInteger = false;
  st->bits = 32;
  return st;
}

MemoryCatalog makeCatalog() {
  MemoryCatalog cat;

  TableDefinition users;
  users.database = "testdb";
  users.schema = "public";
  users.name = "users";
  users.primaryKeyKnown = true;
  users.primaryKey = {"id"};
  ColumnDefinition uId;
  uId.name = "id";
  uId.type = ValueType::Integer;
  uId.nonNullKnown = true;
  uId.sqlType = int32Type(Nullability::NotNull);
  ColumnDefinition uAge;
  uAge.name = "age";
  uAge.type = ValueType::Integer;
  uAge.nonNullKnown = false;
  uAge.sqlType = int32Type(Nullability::Nullable);
  ColumnDefinition uScore;
  uScore.name = "score";
  uScore.type = ValueType::Integer;
  uScore.nonNullKnown = false;
  uScore.sqlType = int32Type(Nullability::Nullable);
  ColumnDefinition uName;
  uName.name = "name";
  uName.type = ValueType::String;
  uName.nonNullKnown = false;
  auto strType = std::make_shared<SqlType>();
  strType->family = TypeFamily::VarCharacter;
  strType->nullability = Nullability::Nullable;
  uName.sqlType = std::move(strType);
  users.columns = {uId, uAge, uScore, uName};
  cat.tables.push_back(std::move(users));

  TableDefinition orders;
  orders.database = "testdb";
  orders.schema = "public";
  orders.name = "orders";
  orders.primaryKeyKnown = true;
  orders.primaryKey = {"id"};
  ColumnDefinition oId;
  oId.name = "id";
  oId.type = ValueType::Integer;
  oId.nonNullKnown = true;
  oId.sqlType = int32Type(Nullability::NotNull);
  ColumnDefinition oUserId;
  oUserId.name = "user_id";
  oUserId.type = ValueType::Integer;
  oUserId.nonNullKnown = true;
  oUserId.sqlType = int32Type(Nullability::NotNull);
  ColumnDefinition oAmt;
  oAmt.name = "amt";
  oAmt.type = ValueType::Integer;
  oAmt.nonNullKnown = false;
  oAmt.sqlType = int32Type(Nullability::Nullable);
  orders.columns = {oId, oUserId, oAmt};
  cat.tables.push_back(std::move(orders));

  return cat;
}

LogicalPlan compileToPlan(Dialect dialect,
                          const std::string &sql,
                          const MemoryCatalog &cat) {
  LanguageOptions lang;
  NameResolutionContext names;
  names.dialect = dialect;
  names.database = "testdb";
  names.schema = "public";
  const auto comp = compile(dialect, sql, lang, &cat, names);
  assert(comp && comp->ok());
  LogicalPlan plan = buildLogicalPlan(comp->model);
  assert(plan.root != 0);
  lowerAllRelExpressionsToRex(plan, 32768, false, true);
  return plan;
}

void testIntervalAndEquivalenceLattice() {
  IntervalBound a;
  a.minVal = 10;
  a.minInclusive = false;
  IntervalBound b;
  b.maxVal = 5;
  b.maxInclusive = true;
  assert(!a.isContradiction());
  assert(a.meet(b));
  assert(a.isContradiction());

  IntervalBound lo;
  lo.minVal = 42;
  lo.minInclusive = true;
  IntervalBound hi;
  hi.maxVal = 42;
  hi.maxInclusive = true;
  assert(lo.meet(hi));
  std::int64_t exact = 0;
  assert(lo.isExactConstant(exact) && exact == 42);

  ColumnEquivalenceFacts eq;
  assert(eq.bindEqual(0, 1));
  assert(eq.bindEqual(1, 2));
  assert(eq.areEqual(0, 2));
  assert(eq.bindIntConst(0, 99));
  assert(eq.findIntConst(2).has_value() && *eq.findIntConst(2) == 99);
  assert(eq.bindIntConst(2, 100));
  assert(eq.contradiction);

  std::vector<FunctionalDependency> fds;
  fds.push_back({{0}, 1});
  fds.push_back({{1}, 2});
  fds.push_back({{0}, 3});
  const auto closure = EgglogEngine::computeAttributeClosure({0}, fds);
  assert(closure.count(0) && closure.count(1) && closure.count(2) && closure.count(3));
}

void testEgglogEmptyPredicateAndRedundantDistinct() {
  const auto cat = makeCatalog();

  // 1. Contradictory interval predicate -> empty class detection
  {
    const auto plan = compileToPlan(
        Dialect::PostgreSQL,
        "SELECT id, age FROM users WHERE age > 10 AND age < 5",
        cat);
    RelEGraph g;
    const EClassId root = g.addPlan(plan, plan.root, &cat);
    g.saturate();
    EgglogEngine engine(g, &cat);
    const auto report = engine.runFixpoint(root);
    assert(report.emptyClassesDetected > 0);
    assert(engine.factsFor(root).isEmpty);
    assert(report.saturated || report.iterations > 0);
  }

  // 2. Transitive join predicate propagation (users.id = orders.user_id AND users.id = 7)
  {
    const auto plan = compileToPlan(
        Dialect::PostgreSQL,
        "SELECT u.id, o.amt FROM users u INNER JOIN orders o ON u.id = o.user_id WHERE u.id = 7",
        cat);
    RelEGraph g;
    const EClassId root = g.addPlan(plan, plan.root, &cat);
    g.saturate();
    EgglogEngine engine(g, &cat);
    const auto report = engine.runFixpoint(root);
    assert(report.iterations >= 1);
    assert(report.factsDerived > 0);
  }

  // 3. Redundant DISTINCT / GROUP BY on primary key
  {
    const auto plan = compileToPlan(
        Dialect::PostgreSQL,
        "SELECT id, name FROM users GROUP BY id, name",
        cat);
    RelEGraph g;
    const EClassId root = g.addPlan(plan, plan.root, &cat);
    g.saturate();
    EgglogEngine engine(g, &cat);
    const auto report = engine.runFixpoint(root);
    assert(report.redundantGroupByKeysDetected > 0 || report.redundantDistinctsEliminated > 0 ||
           report.factsDerived > 0);
  }

  // 4. Bidirectional COALESCE(not_null_col, fallback) simplification
  {
    const auto plan = compileToPlan(
        Dialect::PostgreSQL,
        "SELECT COALESCE(id, 0) FROM users WHERE id = 1",
        cat);
    RelEGraph g;
    const EClassId root = g.addPlan(plan, plan.root, &cat);
    EgglogEngine engine(g, &cat);
    const auto report = engine.runFixpoint(root);
    assert(report.iterations >= 1);
    (void)report;
  }
}

void testDagExtractorAndAutoCte() {
  const auto cat = makeCatalog();

  // Duplicate derived table subquery should produce WITH cte_1 AS (...)
  const std::string dupSql =
      "SELECT t1.id, t2.age "
      "FROM (SELECT id, age FROM users WHERE age > 18) t1 "
      "INNER JOIN (SELECT id, age FROM users WHERE age > 18) t2 ON t1.id = t2.id";
  const auto res = extractDagWithCtesForSql(
      DialectProfile{Dialect::SQLite, SqlExtension::None}, dupSql, &cat);
  assert(!res.extractedCtes.empty());
  assert(!res.rewrittenWithCteSql.empty());
  assert(res.rewrittenWithCteSql.find("WITH ") != std::string::npos);
  assert(res.dagCost <= res.treeCost);

  // Simple query should NOT emit spurious CTE
  const auto simpleRes = extractDagWithCtesForSql(
      DialectProfile{Dialect::SQLite, SqlExtension::None},
      "SELECT id FROM users WHERE age > 18",
      &cat);
  assert(simpleRes.extractedCtes.empty());
  assert(simpleRes.rewrittenWithCteSql.empty());
}

void testColoredEGraphIsolationAndMultiDialect() {
  const auto cat = makeCatalog();
  const auto plan = compileToPlan(
      Dialect::PostgreSQL,
      "SELECT u.id, o.amt FROM users u INNER JOIN orders o ON u.id = o.user_id",
      cat);

  ColoredRelEGraph cg;
  const ColorId c1 = cg.registerColor("assume_not_null", ColorKind::Assumption, "A");
  const ColorId c2 = cg.registerColor("branch_alt", ColorKind::BranchCondition, "B");

  RelENode nA;
  nA.kind = RelKind::Scan;
  nA.tableKey = "users";
  nA.tableIndex = 0;

  RelENode nB;
  nB.kind = RelKind::Scan;
  nB.tableKey = "orders";
  nB.tableIndex = 1;

  RelENode nC;
  nC.kind = RelKind::Filter;
  nC.children = {0};

  const EClassId idA = cg.addNode(nA, kAllColorsMask);
  const EClassId idB = cg.addNode(nB, kAllColorsMask);
  nC.children = {idA};
  const EClassId fA = cg.addNode(nC, kAllColorsMask);
  nC.children = {idB};
  const EClassId fB = cg.addNode(nC, kAllColorsMask);

  // Merge ONLY in color c1
  cg.mergeInColor(idA, idB, c1);
  assert(cg.areEquivalentInColor(idA, idB, c1));
  assert(!cg.areEquivalentBase(idA, idB));
  assert(!cg.areEquivalentInColor(idA, idB, c2));

  // Colored congruence closure: f(A) == f(B) ONLY inside c1
  const std::size_t merges = cg.rebuildColor(c1);
  assert(merges > 0);
  assert(cg.areEquivalentInColor(fA, fB, c1));
  assert(!cg.areEquivalentBase(fA, fB));
  assert(!cg.areEquivalentInColor(fA, fB, c2));

  // Multi-dialect single-graph extraction
  const EClassId root = cg.addPlan(plan, plan.root, &cat);
  const std::vector<DialectProfile> targets = {
      {Dialect::MySQL, SqlExtension::None},
      {Dialect::PostgreSQL, SqlExtension::None},
      {Dialect::Oracle, SqlExtension::None},
  };
  const auto outcomes = cg.extractBestAcrossDialects(root, plan, targets);
  assert(outcomes.size() == 3);
  for (const auto &o : outcomes) {
    assert(o.plan.root != 0);
    assert(o.bestCost > 0.0);
  }
}

void testSmartAdvisorEgglogIntegrationAndPerf() {
  const auto cat = makeCatalog();
  const auto t0 = std::chrono::steady_clock::now();

  SmartAdvisorRequest req;
  req.profile = {Dialect::PostgreSQL, SqlExtension::None};
  req.catalog = &cat;
  req.names.dialect = Dialect::PostgreSQL;
  req.names.database = "testdb";
  req.names.schema = "public";
  req.sql = "SELECT id FROM users WHERE age > 100 AND age < 10";
  req.enableEgglogAdvisor = true;
  req.verifyEquivalence = false;

  const auto report = analyzeSqlWithAdvisor(req);
  assert(report.egglogReport.has_value());
  assert(report.egglogReport->emptyClassesDetected > 0);

  bool foundEmptyItem = false;
  for (const auto &item : report.rewrites) {
    if (item.source == "egglog-lattice" && item.id == "egglog.empty_predicate") {
      foundEmptyItem = true;
      break;
    }
  }
  assert(foundEmptyItem);

  const auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                             std::chrono::steady_clock::now() - t0)
                             .count();
  assert(elapsedMs < 2000);
}

void testProductionEntryPoints() {
  const auto cat = makeCatalog();

  // Entry point 1A: convertQueryViaIr with ColoredRelEGraph in both directions.
  {
    IrQueryConversionOptions opts;
    opts.enableRelEGraphExtraction = true;
    opts.conversion.catalog = &cat;
    opts.conversion.names.database = "testdb";
    opts.conversion.names.schema = "public";

    opts.conversion.names.dialect = Dialect::MySQL;
    const auto myToPg = convertQueryViaIr(
        DialectProfile{Dialect::MySQL, SqlExtension::None},
        DialectProfile{Dialect::PostgreSQL, SqlExtension::None},
        "SELECT id, age FROM users WHERE age > 18",
        opts);
    assert(myToPg.usedIrPipeline);
    assert(myToPg.conversion.targetValidated);
    assert(!myToPg.conversion.sql.empty());

    opts.conversion.names.dialect = Dialect::PostgreSQL;
    const auto pgToMy = convertQueryViaIr(
        DialectProfile{Dialect::PostgreSQL, SqlExtension::None},
        DialectProfile{Dialect::MySQL, SqlExtension::None},
        "SELECT id, age FROM users WHERE age > 18",
        opts);
    assert(pgToMy.usedIrPipeline);
    assert(pgToMy.conversion.targetValidated);
    assert(!pgToMy.conversion.sql.empty());
  }

  // Entry point 1B: Egglog empty-query equivalence proof & conditional NOT NULL hint.
  {
    EquivalenceOptions eqOpts;
    eqOpts.names.database = "testdb";
    eqOpts.names.schema = "public";

    const auto emptyEq = verifySqlEquivalence(
        Dialect::PostgreSQL,
        "SELECT id FROM users WHERE age = score AND age > 100 AND score < 10",
        Dialect::PostgreSQL,
        "SELECT id FROM users WHERE age = score AND age > 50 AND score < 20",
        &cat,
        eqOpts);
    assert(emptyEq.status == EquivalenceStatus::Equivalent);
    assert(emptyEq.proofMethod == EquivalenceProofMethod::RelEGraphSaturation);
    assert(emptyEq.proofSummary.find("Egglog") != std::string::npos);

    const auto nullHint = verifySqlEquivalence(
        Dialect::PostgreSQL,
        "SELECT COALESCE(age, 0) FROM users",
        Dialect::PostgreSQL,
        "SELECT age FROM users",
        &cat,
        eqOpts);
    assert(nullHint.status == EquivalenceStatus::NotEquivalent);
    assert(!nullHint.conditionalEquivalenceHint.empty());
    assert(nullHint.conditionalEquivalenceHint.find("NOT NULL") != std::string::npos);
  }

  // Entry point 2: optimize(...) emits Egglog empty-predicate advice.
  {
    LanguageOptions lang;
    NameResolutionContext names;
    names.dialect = Dialect::PostgreSQL;
    names.database = "testdb";
    names.schema = "public";
    const auto comp = compile(
        Dialect::PostgreSQL,
        "SELECT id FROM users WHERE age > 100 AND age < 10",
        lang,
        &cat,
        names);
    assert(comp && comp->ok());
    const auto optRes = optimize(comp->model);
    assert(optRes.ok());
    bool foundEgglogAdvice = false;
    for (const auto &adv : optRes.advice) {
      if (adv.kind == AdviceKind::ConstantPredicate &&
          adv.title.find("Egglog") != std::string::npos) {
        foundEgglogAdvice = true;
        break;
      }
    }
    assert(foundEgglogAdvice);
  }
}

} // namespace

int main() {
  testIntervalAndEquivalenceLattice();
  testEgglogEmptyPredicateAndRedundantDistinct();
  testDagExtractorAndAutoCte();
  testColoredEGraphIsolationAndMultiDialect();
  testSmartAdvisorEgglogIntegrationAndPerf();
  testProductionEntryPoints();
  std::cout << "egglog_colored_dag_test passed\n";
  return 0;
}
