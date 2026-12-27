// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/optimizer/conversion_verifier.hpp"
#include "quesail/sql/optimizer/equivalence_verifier.hpp"
#include "quesail/sql/optimizer/ir_conversion.hpp"
#include "quesail/sql/optimizer/optimizer.hpp"
#include "quesail/sql/optimizer/rel_egraph.hpp"
#include "quesail/sql/optimizer/rex_lowering.hpp"
#include "quesail/sql/optimizer/usemiring_equivalence.hpp"
#include <cassert>
#include <iostream>

using namespace quesail::sql::compiler;
using namespace quesail::sql::optimizer;

static std::shared_ptr<SqlType> int32Type(Nullability n) {
  auto st = std::make_shared<SqlType>();
  st->family = TypeFamily::Integer;
  st->nullability = n;
  st->unsignedInteger = false;
  st->bits = 32;
  return st;
}

static MemoryCatalog makeCatalog() {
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
  ColumnDefinition uA;
  uA.name = "a";
  uA.type = ValueType::Integer;
  uA.nonNullKnown = false;
  uA.sqlType = int32Type(Nullability::Nullable);
  ColumnDefinition uB;
  uB.name = "b";
  uB.type = ValueType::Integer;
  uB.nonNullKnown = false;
  uB.sqlType = int32Type(Nullability::Nullable);
  ColumnDefinition uName;
  uName.name = "name";
  uName.type = ValueType::String;
  uName.nonNullKnown = false;
  auto nameType = std::make_shared<SqlType>();
  nameType->family = TypeFamily::VarCharacter;
  nameType->nullability = Nullability::Nullable;
  uName.sqlType = std::move(nameType);
  users.columns = {uId, uA, uB, uName};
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
  oUserId.nonNullKnown = false;
  oUserId.sqlType = int32Type(Nullability::Nullable);
  ColumnDefinition oAmt;
  oAmt.name = "amt";
  oAmt.type = ValueType::Integer;
  oAmt.nonNullKnown = false;
  oAmt.sqlType = int32Type(Nullability::Nullable);
  orders.columns = {oId, oUserId, oAmt};
  cat.tables.push_back(std::move(orders));

  return cat;
}

static LogicalPlan compilePlan(Dialect dialect,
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

static bool planContainsJoinKind(const LogicalPlan &plan, JoinKind kind) {
  for (std::size_t i = 1; i < plan.nodes.size(); ++i) {
    if (plan.nodes[i].kind == RelKind::Join && plan.nodes[i].join == kind) {
      return true;
    }
  }
  return false;
}

static bool planContainsDistinctAggregate(const LogicalPlan &plan) {
  for (std::size_t i = 1; i < plan.nodes.size(); ++i) {
    if (plan.nodes[i].kind == RelKind::Aggregate && plan.nodes[i].distinct) {
      return true;
    }
  }
  return false;
}

static void testRelEGraphEquivalence(const MemoryCatalog &cat) {
  // 1a. Inner join commutativity
  {
    const auto a = compilePlan(
        Dialect::PostgreSQL,
        "SELECT u.id, o.amt FROM users u INNER JOIN orders o ON u.id = o.user_id",
        cat);
    const auto b = compilePlan(
        Dialect::PostgreSQL,
        "SELECT u.id, o.amt FROM orders o INNER JOIN users u ON o.user_id = u.id",
        cat);
    std::string summary;
    assert(arePlansEquivalentInRelEGraph(a, b, &cat, {}, &summary));
    assert(!summary.empty());
  }

  // 1b. Filter split / merge (single AND vs nested Filter nodes)
  {
    LogicalPlan merged = compilePlan(
        Dialect::PostgreSQL,
        "SELECT id FROM users WHERE a > 1 AND b < 5",
        cat);
    LogicalPlan nested = compilePlan(
        Dialect::PostgreSQL,
        "SELECT id FROM users WHERE b < 5",
        cat);
    // Wrap the inner filter with an outer Filter(a > 1) directly on top of Scan/Filter.
    RelId filterIdx = 0;
    for (std::size_t i = 1; i < nested.nodes.size(); ++i) {
      if (nested.nodes[i].kind == RelKind::Filter) {
        filterIdx = static_cast<RelId>(i);
        break;
      }
    }
    assert(filterIdx != 0);
    RexNode refA;
    refA.kind = RexKind::InputRef;
    refA.inputOrdinal = 1;
    RexNode lit1;
    lit1.kind = RexKind::Int64;
    lit1.intValue = 1;
    RexNode gt;
    gt.kind = RexKind::Binary;
    gt.text = ">";
    gt.args = {nested.rex.intern(refA), nested.rex.intern(lit1)};
    RelNode outerFilter;
    outerFilter.kind = RelKind::Filter;
    outerFilter.inputs = {filterIdx};
    outerFilter.outputs = nested.nodes[filterIdx].outputs;
    outerFilter.rexPredicates = {nested.rex.intern(gt)};
    nested.nodes.push_back(std::move(outerFilter));
    const RelId newFilter = static_cast<RelId>(nested.nodes.size() - 1);
    for (std::size_t i = 1; i < nested.nodes.size(); ++i) {
      if (nested.nodes[i].kind == RelKind::Project && !nested.nodes[i].inputs.empty() &&
          nested.nodes[i].inputs[0] == filterIdx) {
        nested.nodes[i].inputs[0] = newFilter;
      }
    }
    std::string summary;
    assert(arePlansEquivalentInRelEGraph(merged, nested, &cat, {}, &summary));
    assert(!summary.empty());
  }

  // 1c. RIGHT JOIN vs LEFT JOIN normalization
  {
    const auto rj = compilePlan(
        Dialect::PostgreSQL,
        "SELECT u.id, o.amt FROM users u RIGHT JOIN orders o ON u.id = o.user_id",
        cat);
    const auto lj = compilePlan(
        Dialect::PostgreSQL,
        "SELECT u.id, o.amt FROM orders o LEFT JOIN users u ON o.user_id = u.id",
        cat);
    std::string summary;
    assert(arePlansEquivalentInRelEGraph(rj, lj, &cat, {}, &summary));
    assert(!summary.empty());
  }

  // 1d. LEFT JOIN with right-side NULL-rejecting filter strengthens to INNER JOIN
  {
    const auto leftPlan = compilePlan(
        Dialect::PostgreSQL,
        "SELECT u.id, o.amt FROM users u LEFT JOIN orders o ON u.id = o.user_id WHERE o.amt > 10",
        cat);
    const auto innerPlan = compilePlan(
        Dialect::PostgreSQL,
        "SELECT u.id, o.amt FROM users u INNER JOIN orders o ON u.id = o.user_id WHERE o.amt > 10",
        cat);
    std::string summary;
    assert(arePlansEquivalentInRelEGraph(leftPlan, innerPlan, &cat, {}, &summary));
    assert(!summary.empty());
  }

  // 1e. Soundness check: IS NULL anti-join filter MUST NOT strengthen LEFT JOIN to INNER JOIN
  {
    const auto leftIsNull = compilePlan(
        Dialect::PostgreSQL,
        "SELECT u.id, o.amt FROM users u LEFT JOIN orders o ON u.id = o.user_id WHERE o.amt IS NULL",
        cat);
    const auto innerIsNull = compilePlan(
        Dialect::PostgreSQL,
        "SELECT u.id, o.amt FROM users u INNER JOIN orders o ON u.id = o.user_id WHERE o.amt IS NULL",
        cat);
    assert(!arePlansEquivalentInRelEGraph(leftIsNull, innerIsNull, &cat));
  }
}

static void testDialectCostExtractionAndDistinct(const MemoryCatalog &cat) {
  // 2a. High RightJoin cost rewrites RIGHT JOIN -> LEFT JOIN
  {
    const auto rj = compilePlan(
        Dialect::PostgreSQL,
        "SELECT u.id, o.amt FROM users u RIGHT JOIN orders o ON u.id = o.user_id",
        cat);
    assert(planContainsJoinKind(rj, JoinKind::Right));
    RelEGraph eg;
    const EClassId root = eg.addPlan(rj, rj.root, &cat);
    eg.saturate();
    RelDialectCostModel cost = RelDialectCostModel::forDialect({Dialect::SQLite, SqlExtension::None});
    cost.rightJoinCost = 500.0;
    cost.leftJoinCost = 10.0;
    const LogicalPlan extracted =
        eg.extractBestPlan(root, rj, {Dialect::SQLite, SqlExtension::None}, &cost);
    assert(!planContainsJoinKind(extracted, JoinKind::Right));
    assert(planContainsJoinKind(extracted, JoinKind::Left));
  }

  // 2b. Redundant DISTINCT on primary-key projection is eliminated
  {
    const auto pkDistinct = compilePlan(
        Dialect::PostgreSQL,
        "SELECT DISTINCT id, name FROM users",
        cat);
    assert(planContainsDistinctAggregate(pkDistinct));
    RelEGraph eg;
    const EClassId root = eg.addPlan(pkDistinct, pkDistinct.root, &cat);
    assert(eg.classData(root).isDistinct);
    eg.saturate();
    const LogicalPlan extracted =
        eg.extractBestPlan(root, pkDistinct, {Dialect::PostgreSQL, SqlExtension::None});
    assert(!planContainsDistinctAggregate(extracted));
  }

  // 2c. Soundness: DISTINCT on non-unique column MUST NOT be eliminated
  {
    const auto nonKeyDistinct = compilePlan(
        Dialect::PostgreSQL,
        "SELECT DISTINCT name FROM users",
        cat);
    assert(planContainsDistinctAggregate(nonKeyDistinct));
    RelEGraph eg;
    const EClassId root = eg.addPlan(nonKeyDistinct, nonKeyDistinct.root, &cat);
    eg.saturate();
    const LogicalPlan extracted =
        eg.extractBestPlan(root, nonKeyDistinct, {Dialect::PostgreSQL, SqlExtension::None});
    assert(planContainsDistinctAggregate(extracted));
  }
}

static void testUSemiringEquivalence(const MemoryCatalog &cat) {
  // 3a. Alias alpha-renaming + conjunction commutativity
  {
    const auto lhs = compilePlan(
        Dialect::PostgreSQL,
        "SELECT x.id FROM users x WHERE x.a = 1 AND x.b = 2",
        cat);
    const auto rhs = compilePlan(
        Dialect::PostgreSQL,
        "SELECT u.id FROM users u WHERE u.b = 2 AND u.a = 1",
        cat);
    const auto v = verifyUSemiringEquivalence(lhs, rhs, &cat);
    assert(v.provenEquivalent());
    assert(!v.proofSummary.empty());
  }

  // 3b. UNION vs UNION ALL -> ProvenNotEquivalent
  {
    const auto u = compilePlan(
        Dialect::PostgreSQL,
        "SELECT id FROM users UNION SELECT id FROM orders",
        cat);
    const auto ua = compilePlan(
        Dialect::PostgreSQL,
        "SELECT id FROM users UNION ALL SELECT id FROM orders",
        cat);
    const auto v = verifyUSemiringEquivalence(u, ua, &cat);
    assert(v.provenNotEquivalent());
    assert(!v.divergenceReason.empty());
  }

  // 3c. Nullable `WHERE col = col` vs unfiltered -> ProvenNotEquivalent (NULL safety)
  {
    LogicalPlan withSelfEq = compilePlan(Dialect::PostgreSQL, "SELECT id FROM users", cat);
    LogicalPlan unfiltered = compilePlan(Dialect::PostgreSQL, "SELECT id FROM users", cat);
    // Inject Filter(a = a) directly into withSelfEq so we test USemiring's own 3VL check.
    RelId scanId = 0;
    RelId projId = 0;
    for (std::size_t i = 1; i < withSelfEq.nodes.size(); ++i) {
      if (withSelfEq.nodes[i].kind == RelKind::Scan) scanId = static_cast<RelId>(i);
      if (withSelfEq.nodes[i].kind == RelKind::Project) projId = static_cast<RelId>(i);
    }
    assert(scanId != 0 && projId != 0);
    RexNode refA;
    refA.kind = RexKind::InputRef;
    refA.inputOrdinal = 1; // nullable column 'a'
    const RexId refAId = withSelfEq.rex.intern(refA);
    RexNode selfEq;
    selfEq.kind = RexKind::Binary;
    selfEq.text = "=";
    selfEq.args = {refAId, refAId};
    RelNode filterNode;
    filterNode.kind = RelKind::Filter;
    filterNode.inputs = {scanId};
    filterNode.outputs = withSelfEq.nodes[scanId].outputs;
    filterNode.rexPredicates = {withSelfEq.rex.intern(selfEq)};
    withSelfEq.nodes.push_back(std::move(filterNode));
    withSelfEq.nodes[projId].inputs = {static_cast<RelId>(withSelfEq.nodes.size() - 1)};

    const auto v = verifyUSemiringEquivalence(withSelfEq, unfiltered, &cat);
    assert(v.provenNotEquivalent());
    assert(!v.divergenceReason.empty());

    // Conversely, NOT NULL column `id = id` IS provably equivalent to unfiltered.
    RexNode refId;
    refId.kind = RexKind::InputRef;
    refId.inputOrdinal = 0; // non-null PK column 'id'
    const RexId refIdId = withSelfEq.rex.intern(refId);
    RexNode idEq;
    idEq.kind = RexKind::Binary;
    idEq.text = "=";
    idEq.args = {refIdId, refIdId};
    withSelfEq.nodes.back().rexPredicates = {withSelfEq.rex.intern(idEq)};
    const auto vnn = verifyUSemiringEquivalence(withSelfEq, unfiltered, &cat);
    assert(vnn.provenEquivalent());
  }

  // 3d. Output projection arity mismatch -> ProvenNotEquivalent
  {
    const auto a = compilePlan(Dialect::PostgreSQL, "SELECT id FROM users", cat);
    const auto b = compilePlan(Dialect::PostgreSQL, "SELECT id, name FROM users", cat);
    const auto v = verifyUSemiringEquivalence(a, b, &cat);
    assert(v.provenNotEquivalent());
  }
}

static void testVerifierIntegrationAndFallback(const MemoryCatalog &cat) {
  EquivalenceOptions opts;
  opts.names.database = "testdb";
  opts.names.schema = "public";

  // 4a. verifySqlEquivalence hits USemiringAlgebraic
  {
    const auto v = verifySqlEquivalence(
        Dialect::PostgreSQL,
        "SELECT x.id FROM users x WHERE x.a = 1 AND x.b = 2",
        Dialect::PostgreSQL,
        "SELECT u.id FROM users u WHERE u.b = 2 AND u.a = 1",
        &cat, opts);
    assert(v.equivalent());
    assert(v.proofMethod == EquivalenceProofMethod::USemiringAlgebraic);
    assert(!v.proofSummary.empty());
  }

  // 4b. verifySqlEquivalence hits RelEGraphSaturation on outer-join rewrite
  {
    const auto v = verifySqlEquivalence(
        Dialect::PostgreSQL,
        "SELECT u.id, o.amt FROM users u RIGHT JOIN orders o ON u.id = o.user_id",
        Dialect::PostgreSQL,
        "SELECT u.id, o.amt FROM orders o LEFT JOIN users u ON o.user_id = u.id",
        &cat, opts);
    assert(v.equivalent());
    assert(v.proofMethod == EquivalenceProofMethod::RelEGraphSaturation);
    assert(!v.proofSummary.empty());
  }

  // 4c. Complex expression (COALESCE vs CASE) falls back to WitnessDifferential
  {
    const auto v = verifySqlEquivalence(
        Dialect::PostgreSQL,
        "SELECT id, COALESCE(a, 0) FROM users",
        Dialect::PostgreSQL,
        "SELECT id, CASE WHEN a IS NULL THEN 0 ELSE a END FROM users",
        &cat, opts);
    assert(v.equivalent());
    assert(v.proofMethod == EquivalenceProofMethod::WitnessDifferential);
    assert(v.witnessRowCount > 0);
  }

  // 4d. convertAndVerifySql uses algebraic fast path with non-empty proofSummary
  {
    ConversionOptions convOpts;
    convOpts.catalog = &cat;
    convOpts.names = opts.names;
    convOpts.preserveCommentsAndLayout = true;
    const auto res = convertAndVerifySql(
        Dialect::PostgreSQL,
        Dialect::PostgreSQL,
        "SELECT id FROM users WHERE a = 1 AND b = 2",
        convOpts, opts);
    assert(res.conversion.ok());
    assert(res.allVerifiedEquivalent());
    assert(res.statementVerdicts.size() == 1);
    assert(res.statementVerdicts[0].proofMethod == EquivalenceProofMethod::USemiringAlgebraic);
    assert(!res.statementVerdicts[0].proofSummary.empty());
  }

  // 4e. convertQueryViaIr opt-in RelEGraph extraction works cleanly
  {
    IrQueryConversionOptions irOpts;
    irOpts.conversion.catalog = &cat;
    irOpts.conversion.names = opts.names;
    irOpts.enableRelEGraphExtraction = true;
    const auto ir = convertQueryViaIr(
        {Dialect::PostgreSQL, SqlExtension::None},
        {Dialect::SQLite, SqlExtension::None},
        "SELECT u.id, o.amt FROM users u RIGHT JOIN orders o ON u.id = o.user_id",
        irOpts);
    assert(ir.conversion.ok());
    assert(ir.usedIrPipeline);
  }
}

int main() {
  const auto cat = makeCatalog();
  testRelEGraphEquivalence(cat);
  testDialectCostExtractionAndDistinct(cat);
  testUSemiringEquivalence(cat);
  testVerifierIntegrationAndFallback(cat);
  std::cout << "quesail-sql-rel-egraph-tests passed\n";
  return 0;
}
