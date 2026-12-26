// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/optimizer/cst_to_rel.hpp"
#include "quesail/sql/optimizer/dialect_policy.hpp"
#include "quesail/sql/optimizer/optimizer.hpp"
#include <cassert>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

namespace sc = quesail::sql::compiler;
namespace opt = quesail::sql::optimizer;

namespace {

void check(bool cond, const std::string &msg) {
  if (!cond) {
    std::cerr << "FAIL: " << msg << "\n";
    std::exit(1);
  }
}

sc::MemoryCatalog makeCatalog() {
  auto intTy = std::make_shared<sc::SqlType>();
  intTy->family = sc::TypeFamily::Integer;
  intTy->bits = 32;
  auto strTy = std::make_shared<sc::SqlType>();
  strTy->family = sc::TypeFamily::VarCharacter;

  sc::TableDefinition users;
  users.name = "users";
  users.columns = {
      {"id", sc::ValueType::Integer, intTy, true, false},
      {"name", sc::ValueType::String, strTy, false, false},
      {"age", sc::ValueType::Integer, intTy, false, false},
  };

  sc::TableDefinition orders;
  orders.name = "orders";
  orders.columns = {
      {"id", sc::ValueType::Integer, intTy, true, false},
      {"user_id", sc::ValueType::Integer, intTy, false, false},
      {"amount", sc::ValueType::Integer, intTy, false, false},
  };

  sc::TableDefinition payments;
  payments.name = "payments";
  payments.columns = {
      {"id", sc::ValueType::Integer, intTy, true, false},
      {"order_id", sc::ValueType::Integer, intTy, false, false},
      {"status", sc::ValueType::String, strTy, false, false},
  };

  sc::MemoryCatalog cat;
  cat.tables = {users, orders, payments};
  return cat;
}

std::vector<opt::RelKind> spineKinds(const opt::LogicalPlan &plan) {
  std::vector<opt::RelKind> kinds;
  opt::RelId cur = plan.root;
  while (cur != 0 && cur < plan.nodes.size()) {
    const auto &node = plan.nodes[cur];
    kinds.push_back(node.kind);
    if (node.inputs.empty()) break;
    cur = node.inputs.front();
  }
  return kinds;
}

void testSingleTablePipelineAndSimplify() {
  const auto cat = makeCatalog();
  const std::string sql =
      "SELECT u.id, u.name AS user_name FROM users u "
      "WHERE u.age >= 18 AND 1 = 1 ORDER BY u.id DESC LIMIT 20 OFFSET 5;";

  auto res = opt::lowerCstToRel(sc::Dialect::PostgreSQL, sql, &cat);
  check(res.loweredFromCst, "expected loweredFromCst=true");
  check(res.scanTables.size() == 1 && res.scanTables[0] == "users", "expected scan table users");

  const auto kinds = spineKinds(res.plan);
  const std::vector<opt::RelKind> expected = {
      opt::RelKind::Limit,
      opt::RelKind::Sort,
      opt::RelKind::Project,
      opt::RelKind::Filter,
      opt::RelKind::Scan,
  };
  check(kinds == expected, "unexpected single-table DAG spine");

  // Verify zero ModelRef fallback anywhere in RexArena.
  for (std::size_t i = 1; i < res.plan.rex.nodes.size(); ++i) {
    check(res.plan.rex.nodes[i].kind != opt::RexKind::ModelRef, "unexpected ModelRef in CST RexArena");
  }

  const auto &limitNode = res.plan.nodes[res.plan.root];
  check(limitNode.rowLimit.has_value() && *limitNode.rowLimit == 20.0, "expected LIMIT 20");
  check(limitNode.rowOffset.has_value() && *limitNode.rowOffset == 5.0, "expected OFFSET 5");

  const auto &sortNode = res.plan.nodes[limitNode.inputs[0]];
  check(sortNode.descending.size() == 1 && sortNode.descending[0] == true, "expected DESC sort");

  const auto &projNode = res.plan.nodes[sortNode.inputs[0]];
  check(projNode.outputs.size() == 2 && projNode.outputs[1].name == "user_name",
        "expected aliased projection user_name");

  const auto &filterNode = res.plan.nodes[projNode.inputs[0]];
  check(filterNode.rexPredicates.size() == 2, "expected 2 WHERE conjuncts");

  // Check RexArena::simplify folds `1 = 1` to Boolean(true).
  const opt::RexId simplified = res.plan.rex.simplify(filterNode.rexPredicates[1]);
  const auto &sn = res.plan.rex.get(simplified);
  check(sn.kind == opt::RexKind::Boolean && sn.boolValue == true, "expected 1=1 to fold to TRUE");

  // Check RexArena::renderSql works cleanly on lowered RexId.
  const auto policy = opt::optimizerDialectPolicy({sc::Dialect::PostgreSQL, sc::SqlExtension::None});
  const std::string rendered = res.plan.rex.renderSql(
      filterNode.rexPredicates[0], policy,
      [&](std::size_t ord) {
        return ord < filterNode.outputs.size() ? filterNode.outputs[ord].name : "col";
      },
      [](opt::ExpressionRef) { return std::string("?"); });
  check(!rendered.empty(), "expected non-empty rendered predicate SQL");
}

void testJoinsGroupByAndHaving() {
  const auto cat = makeCatalog();
  const std::string sql =
      "SELECT u.id, COUNT(*) AS cnt FROM users u "
      "INNER JOIN orders o ON u.id = o.user_id "
      "LEFT JOIN payments p ON o.id = p.order_id "
      "GROUP BY u.id HAVING COUNT(*) > 2;";

  auto res = opt::lowerCstToRel(sc::Dialect::PostgreSQL, sql, &cat);
  check(res.loweredFromCst, "expected join query loweredFromCst=true");
  check(res.scanTables.size() == 3, "expected 3 scanned tables");

  bool sawInner = false;
  bool sawLeft = false;
  bool sawAgg = false;
  bool sawHaving = false;
  for (std::size_t i = 1; i < res.plan.nodes.size(); ++i) {
    const auto &n = res.plan.nodes[i];
    if (n.kind == opt::RelKind::Join) {
      if (n.join == sc::JoinKind::Inner) {
        sawInner = true;
        check(!n.rexPredicates.empty(), "expected INNER JOIN ON predicate");
      } else if (n.join == sc::JoinKind::Left) {
        sawLeft = true;
        check(!n.rexPredicates.empty(), "expected LEFT JOIN ON predicate");
      }
    } else if (n.kind == opt::RelKind::Aggregate) {
      sawAgg = true;
      check(n.rexKeys.size() == 1, "expected 1 GROUP BY key");
    } else if (n.kind == opt::RelKind::Filter) {
      sawHaving = true;
    }
  }
  check(sawInner && sawLeft && sawAgg && sawHaving, "missing expected join/agg/having nodes");
}

void testDistinctInIsNotNullBetween() {
  const std::string sql =
      "SELECT DISTINCT a FROM items "
      "WHERE a IN (1, 2, 3) AND b IS NOT NULL AND c BETWEEN 10 AND 20;";

  const auto res = opt::lowerCstToRel(sc::Dialect::PostgreSQL, sql);
  check(res.loweredFromCst, "expected distinct query loweredFromCst=true");

  bool sawDistinctAgg = false;
  bool sawIn = false;
  bool sawIsNotNull = false;
  bool sawGe = false;
  bool sawLe = false;
  for (std::size_t i = 1; i < res.plan.nodes.size(); ++i) {
    if (res.plan.nodes[i].kind == opt::RelKind::Aggregate && res.plan.nodes[i].distinct) {
      sawDistinctAgg = true;
    }
  }
  for (std::size_t i = 1; i < res.plan.rex.nodes.size(); ++i) {
    const auto &r = res.plan.rex.nodes[i];
    if (r.kind == opt::RexKind::InList) sawIn = true;
    if (r.kind == opt::RexKind::IsNotNull) sawIsNotNull = true;
    if (r.kind == opt::RexKind::Binary && r.text == ">=") sawGe = true;
    if (r.kind == opt::RexKind::Binary && r.text == "<=") sawLe = true;
  }
  check(sawDistinctAgg, "expected DISTINCT Aggregate");
  check(sawIn, "expected RexKind::InList");
  check(sawIsNotNull, "expected RexKind::IsNotNull");
  check(sawGe && sawLe, "expected BETWEEN lowered to >= and <=");
}

void testParityWithLegacyBuilder() {
  const auto cat = makeCatalog();
  const std::string sql =
      "SELECT id, name FROM users WHERE age > 21 ORDER BY id LIMIT 10;";

  const auto cstRes = opt::lowerCstToRel(sc::Dialect::PostgreSQL, sql, &cat);
  const auto comp = sc::compile(sc::Dialect::PostgreSQL, sql, {}, &cat);
  check(comp && comp->syntaxValid && comp->model.roots.size() == 1, "legacy compile failed");
  const auto legacyPlan = opt::buildLogicalPlan(comp->model);

  check(spineKinds(cstRes.plan) == spineKinds(legacyPlan),
        "CST-lowered logical spine should match legacy buildLogicalPlan spine");
}

void testResilientMalformedSql() {
  const std::string sql = "SELECT a, FROM users WHERE id = 1;";
  const auto res = opt::lowerCstToRel(sc::Dialect::PostgreSQL, sql);
  check(res.loweredFromCst, "expected partial lowering of malformed SQL");
  check(res.scanTables.size() == 1 && res.scanTables[0] == "users",
        "expected scan table users in malformed SQL");
  bool sawFilter = false;
  for (std::size_t i = 1; i < res.plan.nodes.size(); ++i) {
    if (res.plan.nodes[i].kind == opt::RelKind::Filter) sawFilter = true;
  }
  check(sawFilter, "expected Filter preserved in malformed SQL");
}

void testCaseCastWindowAndAdvancedRel() {
  const auto cat = makeCatalog();
  // CASE (searched & simple), CAST / ::, and window OVER(...)
  {
    const std::string sql =
        "SELECT id, "
        "CASE WHEN age >= 18 THEN 'adult' ELSE 'minor' END AS tier, "
        "CASE age WHEN 20 THEN 'twenty' ELSE 'other' END AS exact_age, "
        "CAST(age AS VARCHAR(10)) AS age_txt, "
        "age::TEXT AS age_pg, "
        "ROW_NUMBER() OVER (PARTITION BY age ORDER BY id DESC) AS rn "
        "FROM users;";
    const auto res = opt::lowerCstToRel(sc::Dialect::PostgreSQL, sql, &cat);
    check(res.loweredFromCst, "expected window/case/cast query loweredFromCst=true");
    int caseCount = 0;
    int castCount = 0;
    bool sawWindowRel = false;
    bool sawWindowRex = false;
    for (std::size_t i = 1; i < res.plan.rex.nodes.size(); ++i) {
      const auto &r = res.plan.rex.nodes[i];
      check(r.kind != opt::RexKind::ModelRef, "no ModelRef expected in CASE/CAST/OVER");
      if (r.kind == opt::RexKind::Case) ++caseCount;
      if (r.kind == opt::RexKind::Cast) ++castCount;
      if (r.isWindowCall) sawWindowRex = true;
    }
    for (std::size_t i = 1; i < res.plan.nodes.size(); ++i) {
      if (res.plan.nodes[i].kind == opt::RelKind::Window) {
        sawWindowRel = true;
        check(!res.plan.nodes[i].windowGroups.empty() &&
                  res.plan.nodes[i].windowGroups.front().ordered,
              "expected ordered WindowGroup");
      }
    }
    check(caseCount >= 2, "expected 2 RexKind::Case nodes");
    check(castCount >= 2, "expected 2 RexKind::Cast nodes");
    check(sawWindowRel && sawWindowRex, "expected RelKind::Window and isWindowCall Rex");
  }

  // WITH CTE + derived table subquery
  {
    const std::string sql =
        "WITH active_users AS (SELECT id, name FROM users WHERE age >= 18) "
        "SELECT a.id, sub.amount FROM active_users a "
        "INNER JOIN (SELECT user_id, amount FROM orders WHERE amount > 100) sub "
        "ON a.id = sub.user_id;";
    const auto res = opt::lowerCstToRel(sc::Dialect::PostgreSQL, sql, &cat);
    check(res.loweredFromCst, "expected CTE+subquery loweredFromCst=true");
    int subqueryCount = 0;
    for (std::size_t i = 1; i < res.plan.nodes.size(); ++i) {
      if (res.plan.nodes[i].kind == opt::RelKind::Subquery) ++subqueryCount;
    }
    check(subqueryCount >= 2, "expected Subquery nodes for CTE and derived table");
    for (std::size_t i = 1; i < res.plan.rex.nodes.size(); ++i) {
      check(res.plan.rex.nodes[i].kind != opt::RexKind::ModelRef, "no ModelRef expected in CTE/subquery");
    }
  }

  // Set operations: UNION ALL / INTERSECT / EXCEPT
  {
    const std::string sql =
        "SELECT id FROM users "
        "UNION ALL SELECT user_id FROM orders "
        "EXCEPT SELECT order_id FROM payments "
        "ORDER BY id LIMIT 5;";
    const auto res = opt::lowerCstToRel(sc::Dialect::PostgreSQL, sql, &cat);
    check(res.loweredFromCst, "expected set-op query loweredFromCst=true");
    bool sawUnionAll = false;
    bool sawExcept = false;
    for (std::size_t i = 1; i < res.plan.nodes.size(); ++i) {
      const auto &n = res.plan.nodes[i];
      if (n.kind == opt::RelKind::SetOperation) {
        if (n.setKind == sc::SetKind::Union && !n.distinct) sawUnionAll = true;
        if (n.setKind == sc::SetKind::Except && n.distinct) sawExcept = true;
      }
    }
    check(sawUnionAll && sawExcept, "expected UNION ALL and EXCEPT SetOperation nodes");
    check(res.plan.nodes[res.plan.root].kind == opt::RelKind::Limit,
          "expected LIMIT wrapping set operation");
  }
}

} // namespace

// Defined in ir_header_isolation_check.cpp (compile-time isolation proof).
bool verifyIrHeadersExcludeLegacyAst();

int main() {
  check(verifyIrHeadersExcludeLegacyAst(), "IR header isolation runtime check failed");
  testSingleTablePipelineAndSimplify();
  testJoinsGroupByAndHaving();
  testDistinctInIsNotNullBetween();
  testParityWithLegacyBuilder();
  testResilientMalformedSql();
  testCaseCastWindowAndAdvancedRel();
  std::cout << "quesail-sql-cst-to-rel: all tests passed\n";
  return 0;
}
