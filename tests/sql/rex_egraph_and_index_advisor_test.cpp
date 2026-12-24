// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/optimizer/rex_algebra.hpp"
#include "quesail/sql/optimizer/rex_egraph.hpp"
#include "quesail/sql/optimizer/virtual_index_advisor.hpp"
#include <cassert>
#include <iostream>

using namespace quesail::sql::compiler;
using namespace quesail::sql::optimizer;

static RexId makeInt(RexArena &a, std::int64_t v) {
  RexNode n;
  n.kind = RexKind::Int64;
  n.intValue = v;
  return a.intern(std::move(n));
}
static RexId makeRef(RexArena &a, std::size_t ord) {
  RexNode n;
  n.kind = RexKind::InputRef;
  n.inputOrdinal = ord;
  return a.intern(std::move(n));
}
static RexId makeBin(RexArena &a, std::string op, RexId l, RexId r) {
  RexNode n;
  n.kind = RexKind::Binary;
  n.text = std::move(op);
  n.args = {l, r};
  return a.intern(std::move(n));
}
static RexId makeAnd(RexArena &a, RexId l, RexId r) {
  RexNode n;
  n.kind = RexKind::And;
  n.args = {l, r};
  return a.intern(std::move(n));
}
static RexId makeOr(RexArena &a, RexId l, RexId r) {
  RexNode n;
  n.kind = RexKind::Or;
  n.args = {l, r};
  return a.intern(std::move(n));
}
static RexId makeNot(RexArena &a, RexId x) {
  RexNode n;
  n.kind = RexKind::Not;
  n.args = {x};
  return a.intern(std::move(n));
}

static void testRexEGraph() {
  RexArena arena;
  const RexId x = makeRef(arena, 0);
  const RexId y = makeRef(arena, 1);
  const RexId zero = makeInt(arena, 0);
  const RexId one = makeInt(arena, 1);

  // (x + 0) * 1 == x
  const RexId arith = makeBin(arena, "*", makeBin(arena, "+", x, zero), one);
  EGraphStats st;
  const RexId simplified = simplifyRexWithEGraph(arena, arith, {}, &st);
  assert(arena.get(simplified).kind == RexKind::InputRef);
  assert(arena.get(simplified).inputOrdinal == 0);
  assert(st.unionsApplied > 0);

  // a AND (a OR b) == a
  RexEGraph g;
  const RexId p = makeBin(arena, "=", x, makeInt(arena, 1));
  const RexId q = makeBin(arena, "<", y, makeInt(arena, 10));
  const EClassId ecP = g.addRex(arena, p);
  const EClassId ecAbs = g.addRex(arena, makeAnd(arena, p, makeOr(arena, p, q)));
  g.saturate();
  assert(g.areEquivalent(ecP, ecAbs));

  // De Morgan + comparison negation: NOT (x = 1 AND y < 10) == (x <> 1) OR (y >= 10)
  const RexId lhs = makeNot(arena, makeAnd(arena, p, q));
  const RexId rhs = makeOr(arena, makeBin(arena, "<>", x, makeInt(arena, 1)),
                           makeBin(arena, ">=", y, makeInt(arena, 10)));
  RexEGraph g2;
  const EClassId ecL = g2.addRex(arena, lhs);
  const EClassId ecR = g2.addRex(arena, rhs);
  g2.saturate();
  assert(g2.areEquivalent(ecL, ecR));
}

static ColumnDefinition makeCol(std::string name, ValueType type) {
  ColumnDefinition col;
  col.name = std::move(name);
  col.type = type;
  return col;
}

static void testVirtualIndexAdvisor() {
  MemoryCatalog cat;
  TableDefinition orders;
  orders.name = "orders";
  orders.primaryKey = {"id"};
  orders.primaryKeyKnown = true;
  orders.columns = {
      makeCol("id", ValueType::Integer),
      makeCol("tenant_id", ValueType::Integer),
      makeCol("created_at", ValueType::String),
      makeCol("total", ValueType::Decimal),
      makeCol("status", ValueType::String),
  };
  cat.tables.push_back(orders);

  const std::vector<WorkloadQuery> workload = {
      {"SELECT total, status FROM orders WHERE tenant_id = 42 AND created_at > '2026-01-01' ORDER BY created_at", 5.0},
      {"SELECT total FROM orders WHERE tenant_id = 99", 3.0},
      // Covered by PK — must not recommend redundant index on (id)
      {"SELECT status FROM orders WHERE id = 7", 10.0},
  };

  VirtualIndexBudget budget;
  budget.maxIndexes = 3;
  const auto report = recommendVirtualIndexes(
      DialectProfile{Dialect::PostgreSQL, SqlExtension::None},
      cat, workload, budget);

  assert(!report.recommendations.empty());
  assert(report.recommendations.size() <= budget.maxIndexes);
  assert(report.totalProjectedCost < report.totalBaselineCost);
  bool foundTenant = false;
  bool foundPkDup = false;
  for (const auto &rec : report.recommendations) {
    if (!rec.keyColumns.empty() && rec.keyColumns[0] == "tenant_id") {
      foundTenant = true;
      assert(rec.createIndexDdl.find("CREATE INDEX") == 0);
      assert(rec.createIndexDdl.find("INCLUDE") != std::string::npos);
    }
    if (rec.keyColumns.size() == 1 && rec.keyColumns[0] == "id") {
      foundPkDup = true;
    }
  }
  assert(foundTenant);
  assert(!foundPkDup);
}

static void testEGraphIntegratedInConjunctAlgebra() {
  RexArena arena;
  RexSimplifyContext ctx;
  ctx.dialect = DialectProfile{Dialect::PostgreSQL, SqlExtension::None};
  const RexId a = makeRef(arena, 0);
  const RexId b = makeRef(arena, 1);
  // (a + 0) * 1 = b  -->  a = b
  const RexId eq = makeBin(arena, "=", makeBin(arena, "*", makeBin(arena, "+", a, makeInt(arena, 0)), makeInt(arena, 1)), b);
  const auto res1 = simplifyConjunctsAlgebra(arena, {eq}, ctx, true);
  assert(!res1.conjuncts.empty());
  assert(arena.get(res1.conjuncts[0]).kind == RexKind::Binary);
  assert(arena.get(res1.conjuncts[0]).text == "=");
  assert(arena.get(arena.get(res1.conjuncts[0]).args[0]).kind == RexKind::InputRef);
  assert(arena.get(arena.get(res1.conjuncts[0]).args[1]).kind == RexKind::InputRef);

  // NOT (NOT (x > 10))  -->  x > 10
  const RexId nn = makeNot(arena, makeNot(arena, makeBin(arena, ">", a, makeInt(arena, 10))));
  const auto res2 = simplifyConjunctsAlgebra(arena, {nn}, ctx, true);
  assert(!res2.conjuncts.empty());
  assert(arena.get(res2.conjuncts[0]).kind == RexKind::Binary);
  assert(arena.get(res2.conjuncts[0]).text == ">");
}

int main() {
  testRexEGraph();
  testEGraphIntegratedInConjunctAlgebra();
  testVirtualIndexAdvisor();
  std::cout << "quesail-sql-rex-egraph-advisor passed\n";
  return 0;
}
