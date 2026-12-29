// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/optimizer/smart_advisor.hpp"
#include <cassert>
#include <iostream>
#include <memory>
#include <string>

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

std::shared_ptr<SqlType> varcharType(Nullability n) {
  auto st = std::make_shared<SqlType>();
  st->family = TypeFamily::VarCharacter;
  st->nullability = n;
  return st;
}

ColumnDefinition makeCol(std::string name, ValueType type, std::shared_ptr<SqlType> sqlType) {
  ColumnDefinition col;
  col.name = std::move(name);
  col.type = type;
  col.nonNullKnown = sqlType && sqlType->nullability == Nullability::NotNull;
  col.sqlType = std::move(sqlType);
  return col;
}

MemoryCatalog makeTestCatalog() {
  MemoryCatalog cat;
  TableDefinition orders;
  orders.database = "testdb";
  orders.schema = "public";
  orders.name = "orders";
  orders.primaryKey = {"id"};
  orders.primaryKeyKnown = true;
  orders.columns = {
      makeCol("id", ValueType::Integer, int32Type(Nullability::NotNull)),
      makeCol("tenant_id", ValueType::Integer, int32Type(Nullability::NotNull)),
      makeCol("amt", ValueType::Integer, int32Type(Nullability::Nullable)),
      makeCol("created_at", ValueType::String, varcharType(Nullability::Nullable)),
      makeCol("status", ValueType::String, varcharType(Nullability::Nullable)),
  };
  cat.tables.push_back(std::move(orders));
  return cat;
}

const SmartRewriteItem *findById(const SmartAdvisorReport &report, const std::string &id) {
  for (const auto &item : report.rewrites) {
    if (item.id == id) return &item;
  }
  return nullptr;
}

void testEmptySqlAndPacks() {
  SmartAdvisorRequest emptyReq;
  emptyReq.profile = DialectProfile{Dialect::PostgreSQL, SqlExtension::None};
  const auto emptyReport = analyzeSqlWithAdvisor(emptyReq);
  assert(emptyReport.rewrites.empty());
  assert(!emptyReport.statsCalibrated);
  assert(emptyReport.misestimates.empty());

  const auto mysqlOpt = builtinOptimizationRewritePack(Dialect::MySQL);
  assert(!mysqlOpt.rules.empty());
  const auto pgOpt = builtinOptimizationRewritePack(Dialect::PostgreSQL);
  assert(!pgOpt.rules.empty());
  const auto oracleOpt = builtinOptimizationRewritePack(Dialect::Oracle);
  assert(!oracleOpt.rules.empty());

  const auto xlatMysqlPg = builtinCrossDialectRewritePack(Dialect::MySQL, Dialect::PostgreSQL);
  assert(!xlatMysqlPg.rules.empty());
  const auto xlatOraclePg = builtinCrossDialectRewritePack(Dialect::Oracle, Dialect::PostgreSQL);
  assert(!xlatOraclePg.rules.empty());
  const auto xlatMssqlPg = builtinCrossDialectRewritePack(Dialect::SQLServer, Dialect::PostgreSQL);
  assert(!xlatMssqlPg.rules.empty());
}

void testAntiPatternAndOptimizationPack() {
  const auto cat = makeTestCatalog();
  SmartAdvisorRequest req;
  req.profile = DialectProfile{Dialect::PostgreSQL, SqlExtension::None};
  req.catalog = &cat;
  req.names.database = "testdb";
  req.names.schema = "public";
  req.deepOffsetThreshold = 500;
  req.sql = "SELECT * FROM orders WHERE 1 = 1 AND status = 'COUNT(1)' LIMIT 20 OFFSET 2000";

  const auto report = analyzeSqlWithAdvisor(req);
  assert(!report.rewrites.empty());

  bool sawAntiPattern = false;
  for (const auto &item : report.rewrites) {
    if (item.source == "cst-anti-pattern") sawAntiPattern = true;
    // Must not rewrite COUNT(1) inside string literal.
    assert(item.id != "opt-count-one-to-star");
  }
  assert(sawAntiPattern);
  assert(findById(report, "opt-where-one-eq-one-and") != nullptr);
}

void testCrossDialectRewrites() {
  // MySQL -> PostgreSQL
  {
    const auto pack = builtinCrossDialectRewritePack(Dialect::MySQL, Dialect::PostgreSQL);
    const auto res = applyRewriteRulePack(
        Dialect::MySQL, Dialect::PostgreSQL,
        "SELECT IFNULL(amt, 0), INSTR(status, 'ok') FROM orders", pack);
    assert(res.ok);
    assert(res.rewrittenSql.find("COALESCE(amt, 0)") != std::string::npos);
    assert(res.rewrittenSql.find("STRPOS(status, 'ok')") != std::string::npos);
  }
  // Oracle -> PostgreSQL
  {
    const auto pack = builtinCrossDialectRewritePack(Dialect::Oracle, Dialect::PostgreSQL);
    const auto res = applyRewriteRulePack(
        Dialect::Oracle, Dialect::PostgreSQL,
        "SELECT NVL(amt, 0), SYSDATE FROM orders", pack);
    assert(res.ok);
    assert(res.rewrittenSql.find("COALESCE(amt, 0)") != std::string::npos);
    assert(res.rewrittenSql.find("CURRENT_TIMESTAMP") != std::string::npos);
  }
  // SQL Server -> PostgreSQL (including TOP advisory)
  {
    SmartAdvisorRequest req;
    req.profile = DialectProfile{Dialect::SQLServer, SqlExtension::None};
    req.targetDialect = Dialect::PostgreSQL;
    req.includeCrossDialectPack = true;
    req.verifyEquivalence = false;
    req.sql = "SELECT TOP 10 ISNULL(amt, 0), LEN(status) FROM orders";
    const auto report = analyzeSqlWithAdvisor(req);
    assert(findById(report, "xlat-isnull-to-coalesce") != nullptr);
    assert(findById(report, "xlat-len-to-length") != nullptr);
    const auto *topRule = findById(report, "xlat-tsql-top-advisory");
    assert(topRule != nullptr);
    assert(topRule->fidelity == FidelityRiskLevel::ManualReview);
    assert(topRule->severity == "warning");
  }
  // PostgreSQL -> Oracle LIMIT -> FETCH FIRST
  {
    const auto pack = builtinCrossDialectRewritePack(Dialect::PostgreSQL, Dialect::Oracle);
    const auto res = applyRewriteRulePack(
        Dialect::PostgreSQL, Dialect::Oracle,
        "SELECT id FROM orders LIMIT 10", pack);
    assert(res.ok);
    assert(res.rewrittenSql.find("FETCH FIRST 10 ROWS ONLY") != std::string::npos);
  }
}

void testEquivalenceVerification() {
  const auto cat = makeTestCatalog();

  // COUNT(1) -> COUNT(*)
  {
    SmartAdvisorRequest req;
    req.profile = DialectProfile{Dialect::PostgreSQL, SqlExtension::None};
    req.catalog = &cat;
    req.names.database = "testdb";
    req.names.schema = "public";
    req.verifyEquivalence = true;
    req.sql = "SELECT COUNT(1) FROM orders";
    const auto report = analyzeSqlWithAdvisor(req);
    const auto *cnt = findById(report, "opt-count-one-to-star");
    assert(cnt != nullptr);
    assert(cnt->fullRewrittenSql.find("COUNT(*)") != std::string::npos);
    assert(cnt->equivalence.has_value());
    assert(cnt->equivalence->status == EquivalenceStatus::Equivalent);
  }

  // SQLite IFNULL(amt, 0) -> COALESCE(amt, 0)
  {
    MemoryCatalog sqliteCat;
    TableDefinition t;
    t.database = "main";
    t.name = "orders";
    t.columns = {
        makeCol("id", ValueType::Integer, int32Type(Nullability::NotNull)),
        makeCol("amt", ValueType::Integer, int32Type(Nullability::Nullable)),
    };
    sqliteCat.tables.push_back(std::move(t));

    SmartAdvisorRequest req;
    req.profile = DialectProfile{Dialect::SQLite, SqlExtension::None};
    req.catalog = &sqliteCat;
    req.names.database = "main";
    req.verifyEquivalence = true;
    req.sql = "SELECT id, IFNULL(amt, 0) FROM orders";
    const auto report = analyzeSqlWithAdvisor(req);
    const auto *item = findById(report, "opt-ifnull-to-coalesce");
    assert(item != nullptr);
    assert(item->fullRewrittenSql.find("COALESCE(amt, 0)") != std::string::npos);
    assert(item->equivalence.has_value());
    if (item->equivalence->status != EquivalenceStatus::Equivalent) {
      std::cerr << "ifnull verdict=" << equivalenceStatusName(item->equivalence->status)
                << " summary=" << item->equivalence->proofSummary << "\n";
      for (const auto &d : item->equivalence->diagnostics) {
        std::cerr << "  diag: " << d.message << "\n";
      }
    }
    assert(item->equivalence->status == EquivalenceStatus::Equivalent);
  }
}

void testVirtualIndexAndExplainFeedback() {
  // recommendVirtualIndexes resolves unqualified table names against catalog entries
  // without schema/database qualifiers (matches rex_egraph_and_index_advisor_test.cpp).
  MemoryCatalog cat;
  TableDefinition orders;
  orders.name = "orders";
  orders.primaryKey = {"id"};
  orders.primaryKeyKnown = true;
  orders.columns = {
      makeCol("id", ValueType::Integer, int32Type(Nullability::NotNull)),
      makeCol("tenant_id", ValueType::Integer, int32Type(Nullability::NotNull)),
      makeCol("amt", ValueType::Integer, int32Type(Nullability::Nullable)),
      makeCol("created_at", ValueType::String, varcharType(Nullability::Nullable)),
      makeCol("status", ValueType::String, varcharType(Nullability::Nullable)),
  };
  cat.tables.push_back(std::move(orders));

  LiveExplainPlan live;
  live.dialect = Dialect::PostgreSQL;
  live.parsed = true;
  live.analyzeData = true;
  LivePlanNode scan;
  scan.nodeType = "Seq Scan";
  scan.relation = "orders";
  scan.estimatedRows = 10.0;
  scan.actualRows = 5000.0;
  scan.sequentialScan = true;
  live.roots.push_back(std::move(scan));

  SmartAdvisorRequest req;
  req.profile = DialectProfile{Dialect::PostgreSQL, SqlExtension::None};
  req.catalog = &cat;
  req.liveExplain = live;
  req.verifyEquivalence = false;
  req.sql = "SELECT status, amt FROM orders WHERE tenant_id = 7 AND created_at > '2026-01-01' ORDER BY created_at";
  req.extraWorkload = {
      {"SELECT status FROM orders WHERE tenant_id = 42", 4.0},
  };
  req.indexBudget.maxIndexes = 3;

  const auto report = analyzeSqlWithAdvisor(req);
  assert(report.statsCalibrated);
  assert(report.explainFeedback.has_value());
  assert(!report.misestimates.empty());
  assert(report.misestimates[0].object == "orders");
  assert(report.misestimates[0].underestimated);
  assert(report.misestimates[0].ratio >= 100.0);

  assert(!report.indexAdvice.recommendations.empty());
  assert(report.indexAdvice.totalProjectedCost < report.indexAdvice.totalBaselineCost);
  bool foundTenantIdx = false;
  for (const auto &rec : report.indexAdvice.recommendations) {
    if (!rec.keyColumns.empty() && rec.keyColumns[0] == "tenant_id") {
      foundTenantIdx = true;
      assert(rec.createIndexDdl.find("CREATE INDEX") == 0);
    }
  }
  assert(foundTenantIdx);
}

} // namespace

int main() {
  testEmptySqlAndPacks();
  testAntiPatternAndOptimizationPack();
  testCrossDialectRewrites();
  testEquivalenceVerification();
  testVirtualIndexAndExplainFeedback();
  std::cout << "quesail-sql-smart-advisor passed\n";
  return 0;
}
