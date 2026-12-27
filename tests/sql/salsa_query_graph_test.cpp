// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/compiler/catalog.hpp"
#include "quesail/sql/optimizer/query_graph.hpp"
#include "quesail/sql/optimizer/query_graph_catalog.hpp"
#include <cstdlib>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

namespace sc = quesail::sql::compiler;
namespace opt = quesail::sql::optimizer;

void check(bool cond, const std::string &msg) {
  if (!cond) {
    std::cerr << "FAIL: " << msg << "\n";
    throw std::runtime_error(msg);
  }
}

sc::TableDefinition makeTable(const std::string &schema,
                              const std::string &name,
                              std::vector<sc::ColumnDefinition> cols) {
  sc::TableDefinition t;
  t.schema = schema;
  t.name = name;
  t.columns = std::move(cols);
  t.complete = true;
  return t;
}

sc::ColumnDefinition makeCol(const std::string &name,
                             sc::ValueType vt,
                             bool nonNull = false) {
  sc::ColumnDefinition c;
  c.name = name;
  c.type = vt;
  c.nonNullKnown = nonNull;
  return c;
}

sc::NameResolutionContext pgContext(const std::string &schema = "public") {
  sc::NameResolutionContext ctx;
  ctx.dialect = sc::Dialect::PostgreSQL;
  ctx.schema = schema;
  return ctx;
}

sc::MemoryCatalog buildBaseCatalog() {
  sc::MemoryCatalog cat;
  cat.tables.push_back(makeTable("public", "users", {
      makeCol("id", sc::ValueType::Integer, true),
      makeCol("name", sc::ValueType::String, false),
  }));
  cat.tables.push_back(makeTable("public", "orders", {
      makeCol("id", sc::ValueType::Integer, true),
      makeCol("amount", sc::ValueType::Decimal, false),
  }));
  return cat;
}

void test1CatalogEarlyCutoffSameContent() {
  sc::MemoryCatalog cat1 = buildBaseCatalog();
  sc::MemoryCatalog cat2 = buildBaseCatalog();
  const auto names = pgContext();

  opt::SqlQueryGraph graph;
  graph.setCatalogSnapshot(1, &cat1, names);
  const std::string uri = "file:///t1_users.sql";
  graph.setDocumentDialect(uri, sc::Dialect::PostgreSQL);
  graph.setDocumentText(uri, "SELECT id, name FROM users;");
  (void)graph.diagnostics(uri);

  const auto st1 = graph.stats();
  const auto medRev1 = graph.durabilityRevision(sc::InputDurability::Medium);
  check(st1.compileRecomputes == 1, "Test 1: expected 1 initial compileRecompute");
  check(st1.catalogTrackedTables == 2, "Test 1: expected 2 tracked tables");

  // New catalogVersion with identical schema contents -> catalog early cutoff!
  graph.setCatalogSnapshot(2, &cat2, names);
  (void)graph.diagnostics(uri);

  const auto st2 = graph.stats();
  const auto medRev2 = graph.durabilityRevision(sc::InputDurability::Medium);
  check(st2.catalogEarlyCutoffs >= 1, "Test 1: expected catalogEarlyCutoffs >= 1");
  check(st2.compileRecomputes == st1.compileRecomputes,
        "Test 1: expected 0 extra compileRecomputes for identical catalog content");
  check(medRev2 == medRev1,
        "Test 1: identical catalog content must not bump Medium durability");
}

void test2TableGranularInvalidation() {
  sc::MemoryCatalog cat = buildBaseCatalog();
  const auto names = pgContext();

  opt::SqlQueryGraph graph;
  graph.setCatalogSnapshot(1, &cat, names);

  const std::string uriA = "file:///t2_users.sql";
  const std::string uriB = "file:///t2_orders.sql";
  graph.setDocumentDialect(uriA, sc::Dialect::PostgreSQL);
  graph.setDocumentText(uriA, "SELECT id FROM users;");
  graph.setDocumentDialect(uriB, sc::Dialect::PostgreSQL);
  graph.setDocumentText(uriB, "SELECT id FROM orders;");

  (void)graph.diagnostics(uriA);
  (void)graph.diagnostics(uriB);
  const auto stBefore = graph.stats();
  check(stBefore.compileRecomputes == 2, "Test 2: expected 2 initial compileRecomputes");

  // Mutate orders (add column status); users is untouched.
  cat.tables[1].columns.push_back(makeCol("status", sc::ValueType::String, false));
  graph.setCatalogSnapshot(2, &cat, names);

  // Doc A queries only users -> MUST skip!
  (void)graph.diagnostics(uriA);
  const auto stAfterA = graph.stats();
  check(stAfterA.compileRecomputes == stBefore.compileRecomputes,
        "Test 2: Doc A (users) must NOT recompute when only orders changed");
  check(stAfterA.tableGranularCatalogSkips >= 1,
        "Test 2: expected tableGranularCatalogSkips >= 1");
  check(stAfterA.durabilityFastSkips >= 1,
        "Test 2: expected durabilityFastSkips >= 1");

  // Doc B queries orders -> MUST recompute!
  (void)graph.diagnostics(uriB);
  const auto stAfterB = graph.stats();
  check(stAfterB.compileRecomputes == stBefore.compileRecomputes + 1,
        "Test 2: Doc B (orders) MUST recompute when orders changed");

  // Schema-qualified sibling queries behave identically.
  const std::string uriQUsers = "file:///t2_pub_users.sql";
  graph.setDocumentDialect(uriQUsers, sc::Dialect::PostgreSQL);
  graph.setDocumentText(uriQUsers, "SELECT id FROM public.users;");
  (void)graph.diagnostics(uriQUsers);
  const auto compBeforeQ = graph.stats().compileRecomputes;
  cat.tables[1].columns.push_back(makeCol("note", sc::ValueType::String, false));
  graph.setCatalogSnapshot(3, &cat, names);
  (void)graph.diagnostics(uriQUsers);
  check(graph.stats().compileRecomputes == compBeforeQ,
        "Test 2: qualified public.users must NOT recompute when public.orders changed");
}

void test3NewTableInvalidatesUnresolvedDocOnly() {
  sc::MemoryCatalog cat = buildBaseCatalog();
  const auto names = pgContext();

  opt::SqlQueryGraph graph;
  graph.setCatalogSnapshot(1, &cat, names);

  const std::string uriUsers = "file:///t3_users.sql";
  const std::string uriInvoices = "file:///t3_invoices.sql";
  graph.setDocumentDialect(uriUsers, sc::Dialect::PostgreSQL);
  graph.setDocumentText(uriUsers, "SELECT id FROM users;");
  graph.setDocumentDialect(uriInvoices, sc::Dialect::PostgreSQL);
  graph.setDocumentText(uriInvoices, "SELECT id FROM invoices;");

  (void)graph.diagnostics(uriUsers);
  (void)graph.diagnostics(uriInvoices);
  const auto stBefore = graph.stats();

  // Add brand-new table invoices.
  cat.tables.push_back(makeTable("public", "invoices", {
      makeCol("id", sc::ValueType::Integer, true),
      makeCol("total", sc::ValueType::Decimal, true),
  }));
  graph.setCatalogSnapshot(2, &cat, names);

  (void)graph.diagnostics(uriUsers);
  const auto stAfterUsers = graph.stats();
  check(stAfterUsers.compileRecomputes == stBefore.compileRecomputes,
        "Test 3: users doc must still skip when invoices is added");
  check(stAfterUsers.tableGranularCatalogSkips >= 1,
        "Test 3: expected tableGranularCatalogSkips >= 1");

  (void)graph.diagnostics(uriInvoices);
  const auto stAfterInvoices = graph.stats();
  check(stAfterInvoices.compileRecomputes == stBefore.compileRecomputes + 1,
        "Test 3: previously unresolved invoices doc MUST recompute when invoices is added");
}

void test4CommentAndWhitespaceEarlyCutoff() {
  sc::MemoryCatalog cat = buildBaseCatalog();
  const auto names = pgContext();

  opt::SqlQueryGraph graph;
  graph.setCatalogSnapshot(1, &cat, names);

  const std::string uri = "file:///t4_ws.sql";
  const std::string sql = "SELECT id, name FROM users WHERE id > 1;";
  graph.setDocumentDialect(uri, sc::Dialect::PostgreSQL);
  graph.setDocumentText(uri, sql);
  (void)graph.diagnostics(uri);

  const auto st0 = graph.stats();
  graph.applyIncrementalEdit(uri, 0, 0, "-- leading comment\n   ");
  (void)graph.diagnostics(uri);
  const auto st1 = graph.stats();
  check(st1.cstEarlyCutoffs >= st0.cstEarlyCutoffs + 1,
        "Test 4: comment/whitespace edit must increment cstEarlyCutoffs");
  check(st1.compileRecomputes == st0.compileRecomputes,
        "Test 4: comment/whitespace edit must keep compileRecomputes unchanged");

  graph.setDocumentText(uri, "-- another note\n\n  " + sql + "  ");
  (void)graph.diagnostics(uri);
  const auto st2 = graph.stats();
  check(st2.cstEarlyCutoffs >= st1.cstEarlyCutoffs + 1,
        "Test 4: setDocumentText comment/whitespace edit must increment cstEarlyCutoffs");
  check(st2.compileRecomputes == st0.compileRecomputes,
        "Test 4: setDocumentText comment/whitespace edit must keep compileRecomputes unchanged");
}

void test5CrossDocumentProducerConsumerEarlyCutoff() {
  sc::MemoryCatalog cat = buildBaseCatalog();
  const auto names = pgContext();

  opt::SqlQueryGraph graph;
  graph.setCatalogSnapshot(1, &cat, names);

  const std::string uriP = "file:///t5_producer.sql";
  const std::string uriC = "file:///t5_consumer.sql";
  const std::string uriUnrelated = "file:///t5_unrelated.sql";
  const std::string fnV1 =
      "CREATE FUNCTION calc(a INT) RETURNS INT AS $$ BEGIN RETURN a + 1; END; $$;";

  graph.setDocumentDialect(uriP, sc::Dialect::PostgreSQL);
  graph.setDocumentText(uriP, fnV1);
  graph.registerDocumentProducers(uriP, {"calc"});

  graph.setDocumentDialect(uriC, sc::Dialect::PostgreSQL);
  graph.setDocumentText(uriC, "SELECT calc(id) FROM users;");
  graph.setDocumentDialect(uriUnrelated, sc::Dialect::PostgreSQL);
  graph.setDocumentText(uriUnrelated, "SELECT id FROM users;");

  (void)graph.diagnostics(uriP);
  (void)graph.diagnostics(uriC);
  (void)graph.diagnostics(uriUnrelated);
  const auto st0 = graph.stats();

  // Body-only edit inside calc: signature unchanged -> crossDocEarlyCutoffs >= 1, Doc C skips!
  const std::size_t onePos = fnV1.find("1;");
  check(onePos != std::string::npos, "Test 5: body literal not found");
  graph.applyIncrementalEdit(uriP, onePos, onePos + 1, "2");
  (void)graph.diagnostics(uriC);
  const auto st1 = graph.stats();
  check(st1.crossDocEarlyCutoffs >= st0.crossDocEarlyCutoffs + 1,
        "Test 5: body-only producer edit must increment crossDocEarlyCutoffs");
  check(st1.compileRecomputes == st0.compileRecomputes,
        "Test 5: Doc C must NOT recompute on body-only producer edit");

  // Signature edit in calc parameter list -> Doc C MUST recompute, unrelated doc MUST skip!
  const std::string fnV3 =
      "CREATE FUNCTION calc(a INT, b INT) RETURNS INT AS $$ BEGIN RETURN a + b; END; $$;";
  graph.setDocumentText(uriP, fnV3);
  (void)graph.diagnostics(uriC);
  const auto st2 = graph.stats();
  check(st2.compileRecomputes == st0.compileRecomputes + 1,
        "Test 5: Doc C MUST recompute when producer parameter list changes");

  (void)graph.diagnostics(uriUnrelated);
  check(graph.stats().compileRecomputes == st2.compileRecomputes,
        "Test 5: unrelated users doc must NOT recompute when calc signature changes");

  // Removing producer document cleans up cleanly.
  graph.removeDocument(uriP);
}

void test6SelectStarInvalidation() {
  sc::MemoryCatalog cat = buildBaseCatalog();
  const auto names = pgContext();

  opt::SqlQueryGraph graph;
  graph.setCatalogSnapshot(1, &cat, names);

  const std::string uriStar = "file:///t6_star.sql";
  graph.setDocumentDialect(uriStar, sc::Dialect::PostgreSQL);
  graph.setDocumentText(uriStar, "SELECT * FROM users;");
  (void)graph.diagnostics(uriStar);
  const auto st0 = graph.stats();

  // Mutating orders does not affect SELECT * FROM users.
  cat.tables[1].columns.push_back(makeCol("currency", sc::ValueType::String, false));
  graph.setCatalogSnapshot(2, &cat, names);
  (void)graph.diagnostics(uriStar);
  check(graph.stats().compileRecomputes == st0.compileRecomputes,
        "Test 6: SELECT * FROM users should skip when only orders changes");

  // Mutating users MUST invalidate SELECT * FROM users.
  cat.tables[0].columns.push_back(makeCol("email", sc::ValueType::String, false));
  graph.setCatalogSnapshot(3, &cat, names);
  (void)graph.diagnostics(uriStar);
  check(graph.stats().compileRecomputes == st0.compileRecomputes + 1,
        "Test 6: SELECT * FROM users MUST invalidate and recompute when users changes");
}

void testCatalogHasherAndManualInvalidation() {
  sc::TableDefinition t1 = makeTable("public", "users", {makeCol("id", sc::ValueType::Integer, true)});
  sc::TableDefinition t2 = t1;
  check(opt::CatalogTableTracker::hashTableSchema(t1) ==
            opt::CatalogTableTracker::hashTableSchema(t2),
        "hashTableSchema must be deterministic");
  t2.columns[0].sqlType = std::make_shared<sc::SqlType>();
  auto st = *t2.columns[0].sqlType;
  st.family = sc::TypeFamily::Integer;
  st.precision = 32;
  t2.columns[0].sqlType = std::make_shared<sc::SqlType>(st);
  check(opt::CatalogTableTracker::hashTableSchema(t1) !=
            opt::CatalogTableTracker::hashTableSchema(t2),
        "hashTableSchema must reflect SqlType changes");

  sc::RoutineDefinition r1;
  r1.schema = "public";
  r1.name = "fn";
  r1.resultType = sc::ValueType::Integer;
  sc::RoutineDefinition r2 = r1;
  check(opt::CatalogTableTracker::hashRoutineSchema(r1) ==
            opt::CatalogTableTracker::hashRoutineSchema(r2),
        "hashRoutineSchema must be deterministic");
  r2.resultType = sc::ValueType::String;
  check(opt::CatalogTableTracker::hashRoutineSchema(r1) !=
            opt::CatalogTableTracker::hashRoutineSchema(r2),
        "hashRoutineSchema must reflect return type changes");

  sc::MemoryCatalog cat = buildBaseCatalog();
  const auto names = pgContext();
  opt::SqlQueryGraph graph;
  graph.setCatalogSnapshot(1, &cat, names);
  graph.setDocumentDialect("file:///inv_u.sql", sc::Dialect::PostgreSQL);
  graph.setDocumentText("file:///inv_u.sql", "SELECT id FROM users;");
  graph.setDocumentDialect("file:///inv_o.sql", sc::Dialect::PostgreSQL);
  graph.setDocumentText("file:///inv_o.sql", "SELECT id FROM orders;");
  (void)graph.diagnostics("file:///inv_u.sql");
  (void)graph.diagnostics("file:///inv_o.sql");
  const auto before = graph.stats().compileRecomputes;
  graph.invalidateCatalogObjects({"public.orders"});
  (void)graph.diagnostics("file:///inv_u.sql");
  check(graph.stats().compileRecomputes == before,
        "invalidateCatalogObjects(public.orders) must leave users cached");
  (void)graph.diagnostics("file:///inv_o.sql");
  check(graph.stats().compileRecomputes == before + 1,
        "invalidateCatalogObjects(public.orders) must invalidate orders");

  // Schema-only dependency set falls back to schemaChangedAt_.
  opt::CatalogTableTracker tracker;
  tracker.sync(1, &cat, names);
  cat.tables[1].columns.push_back(makeCol("extra", sc::ValueType::String, false));
  tracker.sync(2, &cat, names);
  sc::StatementDependencySet schemaOnly;
  schemaOnly.schemas.insert("public");
  check(tracker.effectiveCatalogChangeRev(schemaOnly) == 2,
        "Schema-only deps must observe schemaChangedAt_");
}

} // namespace

int main() {
  try {
    test1CatalogEarlyCutoffSameContent();
    test2TableGranularInvalidation();
    test3NewTableInvalidatesUnresolvedDocOnly();
    test4CommentAndWhitespaceEarlyCutoff();
    test5CrossDocumentProducerConsumerEarlyCutoff();
    test6SelectStarInvalidation();
    testCatalogHasherAndManualInvalidation();
    std::cout << "PASS salsa-query-graph\n";
    return 0;
  } catch (const std::exception &ex) {
    std::cerr << "FAIL salsa-query-graph: " << ex.what() << "\n";
    return 1;
  }
}
