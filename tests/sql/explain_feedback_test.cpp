#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/optimizer/cost_model.hpp"
#include "quesail/sql/optimizer/explain_feedback.hpp"
#include "quesail/sql/optimizer/optimizer.hpp"
#include "quesail/sql/optimizer/plan_compare.hpp"
#include "quesail/sql/optimizer/plan_sql.hpp"
#include "quesail/sql/optimizer/rex_ir_helpers.hpp"
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <string>

namespace sc = quesail::sql::compiler;
namespace opt = quesail::sql::optimizer;

namespace {

int failures = 0;

void check(bool cond, const std::string &msg) {
  if (!cond) {
    std::cerr << "FAIL: " << msg << "\n";
    ++failures;
  }
}

class DemoCatalog final : public sc::CatalogSnapshot {
  std::vector<sc::TableDefinition> tables_;
public:
  DemoCatalog() {
    auto makeCol = [](const std::string &colName, sc::ValueType vt, const char *typeText, bool notNull) {
      sc::ColumnDefinition col;
      col.name = colName;
      col.type = vt;
      if (auto parsed = sc::catalogTypeFromText(sc::Dialect::PostgreSQL, typeText)) {
        parsed->nullability = notNull ? sc::Nullability::NotNull : sc::Nullability::Nullable;
        col.sqlType = std::make_shared<sc::SqlType>(std::move(*parsed));
      }
      col.nonNullKnown = true;
      return col;
    };
    sc::TableDefinition orders;
    orders.schema = "public";
    orders.name = "orders";
    orders.kind = sc::ObjectKind::Table;
    orders.complete = true;
    orders.arityKnown = true;
    orders.primaryKeyKnown = true;
    orders.primaryKey = {"id"};
    orders.columns = {
        makeCol("id", sc::ValueType::Integer, "integer", true),
        makeCol("customer_id", sc::ValueType::Integer, "integer", true),
        makeCol("amount", sc::ValueType::Integer, "integer", false),
    };
    sc::TableDefinition customers;
    customers.schema = "public";
    customers.name = "customers";
    customers.kind = sc::ObjectKind::Table;
    customers.complete = true;
    customers.arityKnown = true;
    customers.primaryKeyKnown = true;
    customers.primaryKey = {"id"};
    customers.columns = {
        makeCol("id", sc::ValueType::Integer, "integer", true),
        makeCol("tier", sc::ValueType::String, "text", false),
    };
    tables_ = {orders, customers};
  }
  bool current() const override { return true; }
  std::optional<sc::TableDefinition> findTable(const sc::NameResolutionContext &,
                                               const std::vector<std::string> &name) const override {
    if (name.empty()) return std::nullopt;
    for (const auto &t : tables_) {
      if (t.name == name.back()) return t;
    }
    return std::nullopt;
  }
  bool tableLookupComplete(const sc::NameResolutionContext &,
                           const std::vector<std::string> &) const override {
    return true;
  }
};

void testParseLiveExplainFormats() {
  // 1. PostgreSQL JSON with Actual Rows, Actual Loops, Rows Removed by Filter
  const char *pgJson = R"pg([
    {
      "Plan": {
        "Node Type": "Hash Join",
        "Join Type": "Inner",
        "Plan Rows": 100,
        "Actual Rows": 50000,
        "Actual Loops": 1,
        "Total Cost": 420.5,
        "Plans": [
          {
            "Node Type": "Seq Scan",
            "Relation Name": "orders",
            "Plan Rows": 1000,
            "Actual Rows": 25000,
            "Actual Loops": 2,
            "Rows Removed by Filter": 5000,
            "Filter": "(amount > 10)",
            "Total Cost": 150.0
          },
          {
            "Node Type": "Index Scan",
            "Relation Name": "customers",
            "Index Name": "idx_customers_id",
            "Plan Rows": 50,
            "Actual Rows": 500,
            "Actual Loops": 1,
            "Total Cost": 20.0
          }
        ]
      }
    }
  ])pg";
  const auto pgPlan = opt::parseLiveExplain(sc::Dialect::PostgreSQL, pgJson);
  check(pgPlan.parsed && pgPlan.analyzeData && pgPlan.roots.size() == 1,
        "PG JSON EXPLAIN ANALYZE must parse with analyzeData=true");
  const auto &pgRoot = pgPlan.roots.front();
  check(pgRoot.actualRows && std::abs(*pgRoot.actualRows - 50000.0) < 1e-6,
        "PG JSON Hash Join actualRows mismatch");
  check(pgRoot.children.size() == 2 && pgRoot.children[0].rowsRemovedByFilter &&
            std::abs(*pgRoot.children[0].rowsRemovedByFilter - 10000.0) < 1e-6,
        "PG JSON Rows Removed by Filter * Actual Loops mismatch");
  check(pgRoot.children[0].filterCondition == "(amount > 10)",
        "PG JSON Filter condition mismatch");

  // 2. MySQL 8+ EXPLAIN ANALYZE tree format
  const char *mysqlTree =
      "-> Nested loop inner join  (cost=125.4 rows=200) (actual time=1.2..15.8 rows=8000 loops=1)\n"
      "    -> Table scan on orders  (cost=12.0 rows=100) (actual time=0.1..2.4 rows=5000 loops=1)\n"
      "    -> Index lookup on customers using PRIMARY (id=orders.customer_id)  (cost=0.5 rows=1) (actual time=0.01..0.02 rows=1 loops=5000)\n";
  const auto myPlan = opt::parseLiveExplain(sc::Dialect::MySQL, mysqlTree);
  check(myPlan.parsed && myPlan.analyzeData && myPlan.roots.size() == 1,
        "MySQL 8 EXPLAIN ANALYZE tree must parse");
  check(myPlan.roots[0].children.size() == 2 &&
            myPlan.roots[0].children[0].relation == "orders" &&
            myPlan.roots[0].children[0].actualRows &&
            std::abs(*myPlan.roots[0].children[0].actualRows - 5000.0) < 1e-6,
        "MySQL 8 tree orders scan actualRows mismatch");
  check(myPlan.roots[0].children[1].usesIndex &&
            myPlan.roots[0].children[1].indexName == "PRIMARY" &&
            myPlan.roots[0].children[1].actualRows &&
            std::abs(*myPlan.roots[0].children[1].actualRows - 5000.0) < 1e-6,
        "MySQL 8 tree customers index actualRows*loops mismatch");

  // 3. Oracle / Dameng DBMS_XPLAN table
  const char *xplan =
      "-------------------------------------------------------------------\n"
      "| Id | Operation          | Name      | Starts | E-Rows | A-Rows |\n"
      "-------------------------------------------------------------------\n"
      "|  0 | SELECT STATEMENT   |           |      1 |        |   1200 |\n"
      "|  1 |  HASH JOIN         |           |      1 |     50 |   1200 |\n"
      "|  2 |   TABLE ACCESS FULL| ORDERS    |      1 |    100 |  10000 |\n"
      "|  3 |   TABLE ACCESS FULL| CUSTOMERS |      1 |    10K |    200 |\n"
      "-------------------------------------------------------------------\n";
  const auto oraPlan = opt::parseLiveExplain(sc::Dialect::Oracle, xplan);
  check(oraPlan.parsed && oraPlan.analyzeData && !oraPlan.roots.empty(),
        "DBMS_XPLAN must parse with analyzeData=true");
  const auto oraFb = opt::extractExplainFeedback(oraPlan);
  check(oraFb.hasActualStats && oraFb.tables.size() == 2,
        "DBMS_XPLAN feedback must extract both ORDERS and CUSTOMERS");
}

void testFeedbackLoopCalibratesOptimizer() {
  DemoCatalog catalog;
  sc::NameResolutionContext ctx;
  ctx.dialect = sc::Dialect::PostgreSQL;
  ctx.schema = "public";
  auto compiled = sc::compile(
      sc::Dialect::PostgreSQL,
      "SELECT o.id, c.id AS cid FROM public.orders o INNER JOIN public.customers c ON o.customer_id = c.id WHERE o.amount > 10;",
      {}, &catalog, ctx);
  check(compiled && compiled->ok(), "sample join query must compile");

  opt::MemoryStatistics stale;
  stale.tables.push_back({"", "public", "orders", 50.0, 64.0, opt::StatisticsSource::Manual, false, {}, {}});
  stale.tables.push_back({"", "public", "customers", 50000.0, 64.0, opt::StatisticsSource::Manual, false, {}, {}});

  opt::PlannerOptions optsBase;
  const auto before = opt::optimize(compiled->model, &stale, optsBase);
  check(before.ok(), "baseline optimization must succeed");

  // Live EXPLAIN ANALYZE reveals 1000x drift: orders actually has 50,000 rows, customers only 20!
  const char *liveJson = R"([
    {
      "Plan": {
        "Node Type": "Hash Join",
        "Plan Rows": 50,
        "Actual Rows": 50000,
        "Actual Loops": 1,
        "Plans": [
          {
            "Node Type": "Seq Scan",
            "Relation Name": "orders",
            "Plan Rows": 50,
            "Actual Rows": 50000,
            "Actual Loops": 1,
            "Rows Removed by Filter": 5000
          },
          {
            "Node Type": "Seq Scan",
            "Relation Name": "customers",
            "Plan Rows": 50000,
            "Actual Rows": 20,
            "Actual Loops": 1
          }
        ]
      }
    }
  ])";
  const auto livePlan = opt::parseLiveExplain(sc::Dialect::PostgreSQL, liveJson);
  const auto fb = opt::extractExplainFeedback(livePlan, &before.best);
  check(fb.hasActualStats && fb.tables.size() == 2 && !fb.joins.empty(),
        "extractExplainFeedback must capture tables and join");

  const auto calibratedStats = opt::applyFeedbackToStatistics(stale, fb);
  bool sawFeedbackSource = false;
  for (const auto &t : calibratedStats.tables) {
    if (t.name == "orders") {
      check(t.source == opt::StatisticsSource::ExplainFeedback, "orders source must be ExplainFeedback");
      check(std::abs(t.rows - 55000.0) < 1e-6, "orders rows must include removed filter rows");
      sawFeedbackSource = true;
    }
  }
  check(sawFeedbackSource, "applyFeedbackToStatistics must calibrate orders");

  opt::PlannerOptions optsCalibrated = optsBase;
  optsCalibrated.explainFeedback = fb;
  const auto after = opt::optimize(compiled->model, &stale, optsCalibrated);
  check(after.ok(), "calibrated optimization must succeed");
  check(after.feedbackCalibratedNodes > 0, "feedbackCalibratedNodes must be > 0");
  bool statTableCalibrated = false;
  for (const auto &t : after.statistics) {
    if (t.source == opt::StatisticsSource::ExplainFeedback) statTableCalibrated = true;
  }
  check(statTableCalibrated, "result.statistics must record StatisticsSource::ExplainFeedback");
  const double afterRows = after.best.nodes[after.best.root].rows;
  const double beforeRows = before.best.nodes[before.best.root].rows;
  std::cout << "  [feedback] beforeRows=" << beforeRows << " afterRows=" << afterRows
            << " calibratedNodes=" << after.feedbackCalibratedNodes << "\n";
  check(afterRows > beforeRows * 4.0 && afterRows >= 10000.0,
        "calibrated join root rows must reflect live EXPLAIN ANALYZE magnitude shift");
  check(after.feedbackCalibratedNodes >= 2 && after.feedbackCalibratedNodes <= 5,
        "feedbackCalibratedNodes must count only reachable calibrated nodes in best plan");
}

void testUnifiedPlanSqlModes() {
  DemoCatalog catalog;
  sc::NameResolutionContext ctx;
  ctx.dialect = sc::Dialect::PostgreSQL;
  ctx.schema = "public";
  auto compiled = sc::compile(
      sc::Dialect::PostgreSQL,
      "SELECT o.id, c.tier FROM public.orders o INNER JOIN public.customers c ON o.customer_id = c.id WHERE o.amount > 5;",
      {}, &catalog, ctx);
  check(compiled && compiled->ok(), "unified plan sql query must compile");
  const auto res = opt::optimize(compiled->model, nullptr, {});
  check(res.ok(), "optimize must succeed for unified plan sql test");

  const auto autoSql = opt::generatePlanSql(res, {sc::Dialect::PostgreSQL, sc::SqlExtension::None}, {}, opt::PlanSqlStyle::Auto);
  const auto canonSql = opt::generatePlanSql(res, {sc::Dialect::PostgreSQL, sc::SqlExtension::None}, {}, opt::PlanSqlStyle::CanonicalSubquery);
  check(autoSql.ok() && !autoSql.sql.empty(), "PlanSqlStyle::Auto must emit SQL");
  check(canonSql.ok() && !canonSql.sql.empty(), "PlanSqlStyle::CanonicalSubquery must emit SQL");
  check(autoSql.sql.find("JOIN") != std::string::npos, "PlanSqlStyle::Auto should emit flat JOIN SQL");

  // Budget enforcement check
  sc::GenerationOptions tiny;
  tiny.maxBytes = 8;
  const auto refused = opt::generatePlanSql(res, {sc::Dialect::PostgreSQL, sc::SqlExtension::None}, tiny, opt::PlanSqlStyle::MultiBlockOnly);
  check(!refused.ok() && !refused.diagnostics.empty() &&
            refused.diagnostics.front().code == sc::DiagnosticCode::ResourceLimit,
        "MultiBlockOnly must enforce maxBytes");
}

void testPureRexIrHelpers() {
  opt::RexArena arena;
  opt::RexNode col0;
  col0.kind = opt::RexKind::InputRef;
  col0.inputOrdinal = 0;
  col0.column = opt::ColumnRef{1, 0, "a"};
  const opt::RexId c0 = arena.add(col0);

  opt::RexNode lit10;
  lit10.kind = opt::RexKind::Int64;
  lit10.intValue = 10;
  const opt::RexId l10 = arena.add(lit10);

  opt::RexNode eq;
  eq.kind = opt::RexKind::Binary;
  eq.text = "=";
  eq.args = {c0, l10};
  const opt::RexId eqId = arena.add(eq);

  opt::RexNode isNotNull;
  isNotNull.kind = opt::RexKind::IsNotNull;
  isNotNull.args = {c0};
  const opt::RexId nnId = arena.add(isNotNull);

  opt::RexNode param;
  param.kind = opt::RexKind::Parameter;
  param.text = "$1";
  const opt::RexId pId = arena.add(param);

  const std::vector<opt::ColumnRef> inputs{{1, 0, "a"}};
  check(opt::rexResolveColumn(arena, c0, inputs).has_value(), "rexResolveColumn must resolve InputRef");
  check(opt::rexExactIntegerLiteral(arena, l10) == 10, "rexExactIntegerLiteral must return 10");
  check(opt::rexIsNullRejecting(arena, eqId, 0), "a = 10 must be null-rejecting on input 0");
  check(opt::rexIsNullRejecting(arena, nnId, 0), "a IS NOT NULL must be null-rejecting on input 0");
  check(!opt::rexIsNullRejecting(arena, eqId, 1), "a = 10 must not be null-rejecting on input 1");
  check(opt::rexIsMovable(arena, pId) && !arena.containsModelRef(pId),
        "RexKind::Parameter must be movable and self-contained");
}

void testCardinalityMisestimates() {
  opt::ExplainFeedback fb;
  fb.hasActualStats = true;
  // Exactly 10x: NOT flagged by strict > 10.0 default.
  fb.tables.push_back({"exact10", 1000.0, 1000.0, 100.0, 10.0, true, ""});
  // > 10x underestimate: flagged!
  fb.tables.push_back({"orders", 55000.0, 50000.0, 50.0, 1000.0, true, ""});
  // > 10x overestimate: flagged!
  fb.tables.push_back({"customers", 20.0, 20.0, 50000.0, 0.0004, true, "idx_pk"});
  // Join misestimate: 100 est vs 25000 actual (250x).
  fb.joins.push_back({{"customers", "orders"}, 25000.0, 100.0, 250.0, true, "Hash Join"});

  const auto mis = opt::detectCardinalityMisestimates(fb, 10.0);
  check(mis.size() == 3, "expected exactly 3 misestimates (>10x), got " + std::to_string(mis.size()));
  check(mis[0].ratio >= mis[1].ratio && mis[1].ratio >= mis[2].ratio,
        "misestimates must be sorted descending by ratio");
  bool sawOrdersUnder = false;
  bool sawCustomersOver = false;
  bool sawJoin = false;
  for (const auto &m : mis) {
    if (m.object == "orders" && !m.isJoin && m.underestimated && m.ratio > 999.0) sawOrdersUnder = true;
    if (m.object == "customers" && !m.isJoin && !m.underestimated && m.ratio > 2000.0) sawCustomersOver = true;
    if (m.isJoin && m.underestimated && m.ratio > 200.0) sawJoin = true;
  }
  check(sawOrdersUnder && sawCustomersOver && sawJoin,
        "missing expected table/join misestimate classifications");

  // Lower threshold flags exact10 too.
  const auto mis5 = opt::detectCardinalityMisestimates(fb, 5.0);
  check(mis5.size() == 4, "threshold 5.0 should flag exact10 table");
}

void verifyByteRanges(const std::vector<opt::RewritePatchSuggestion> &patches,
                      std::string_view sql,
                      const std::string &ctx) {
  for (const auto &p : patches) {
    check(p.byteBegin <= p.byteEnd && p.byteEnd <= sql.size(),
          ctx + ": invalid patch byte range for " + p.ruleCode);
    check(p.originalText == sql.substr(p.byteBegin, p.byteEnd - p.byteBegin),
          ctx + ": originalText mismatch for " + p.ruleCode);
  }
}

void testAntiPatternRewritePipeline() {
  DemoCatalog catalog;

  // AP001: Non-sargable predicate (YEAR, DATE, LOWER, COALESCE, CAST)
  {
    const std::string sql = "SELECT id FROM orders WHERE YEAR(created_at) = 2024;";
    const auto p = opt::detectSqlAntiPatterns(sc::Dialect::PostgreSQL, sql, &catalog);
    verifyByteRanges(p, sql, "AP001-YEAR");
    check(p.size() == 1 && p[0].kind == opt::AntiPatternKind::NonSargablePredicate,
          "expected AP001 for YEAR(col) = 2024");
    const std::string rewritten = opt::applyRewritePatches(sql, p);
    check(rewritten.find("created_at >= '2024-01-01' AND created_at < '2025-01-01'") != std::string::npos,
          "expected half-open range rewrite for YEAR()");
  }
  {
    const std::string sql = "SELECT id FROM orders WHERE DATE(created_at) = '2024-02-28';";
    const auto p = opt::detectSqlAntiPatterns(sc::Dialect::PostgreSQL, sql, &catalog);
    verifyByteRanges(p, sql, "AP001-DATE-LEAP");
    check(!p.empty() && p[0].replacementSql.find("'2024-02-29'") != std::string::npos,
          "expected leap-year next-day rewrite for DATE()");
  }
  {
    const std::string sql = "SELECT id FROM orders WHERE COALESCE(amount, 0) = 100;";
    const auto p = opt::detectSqlAntiPatterns(sc::Dialect::PostgreSQL, sql, &catalog);
    verifyByteRanges(p, sql, "AP001-COALESCE");
    check(!p.empty() && p[0].replacementSql.find("IS NULL") != std::string::npos,
          "expected IS NULL branch in COALESCE rewrite");
  }
  {
    const std::string sql = "SELECT id FROM orders WHERE CAST(id AS TEXT) = '42';";
    const auto p = opt::detectSqlAntiPatterns(sc::Dialect::PostgreSQL, sql, &catalog);
    verifyByteRanges(p, sql, "AP001-CAST");
    check(!p.empty() && p[0].kind == opt::AntiPatternKind::NonSargablePredicate,
          "expected AP001 for CAST(col AS TEXT)");
  }

  // AP002: SELECT * and SELECT u.* with catalog expansion
  {
    const std::string sql = "SELECT * FROM orders;";
    const auto p = opt::detectSqlAntiPatterns(sc::Dialect::PostgreSQL, sql, &catalog);
    verifyByteRanges(p, sql, "AP002-star");
    check(p.size() == 1 && p[0].kind == opt::AntiPatternKind::SelectStar && p[0].safeAutoFix,
          "expected safe AP002 with catalog expansion");
    const std::string rewritten = opt::applyRewritePatches(sql, p);
    check(rewritten == "SELECT id, customer_id, amount FROM orders;",
          "unexpected SELECT * expansion: " + rewritten);
  }
  {
    const std::string sql = "SELECT o.* FROM orders o;";
    const auto p = opt::detectSqlAntiPatterns(sc::Dialect::PostgreSQL, sql, &catalog);
    verifyByteRanges(p, sql, "AP002-qstar");
    check(p.size() == 1 && p[0].kind == opt::AntiPatternKind::SelectStar,
          "expected AP002 for o.*");
    const std::string rewritten = opt::applyRewritePatches(sql, p);
    check(rewritten == "SELECT o.id, o.customer_id, o.amount FROM orders o;",
          "unexpected o.* expansion: " + rewritten);
  }
  // COUNT(*) must NOT trigger SELECT *
  {
    const std::string sql = "SELECT COUNT(*) FROM orders;";
    const auto p = opt::detectSqlAntiPatterns(sc::Dialect::PostgreSQL, sql, &catalog);
    check(p.empty(), "COUNT(*) must not trigger AP002");
  }

  // AP003: Nullable NOT IN (SELECT ...)
  {
    const std::string sql = "SELECT id FROM customers WHERE id NOT IN (SELECT customer_id FROM orders WHERE amount > 0);";
    const auto p = opt::detectSqlAntiPatterns(sc::Dialect::PostgreSQL, sql, &catalog);
    verifyByteRanges(p, sql, "AP003");
    check(p.size() == 1 && p[0].kind == opt::AntiPatternKind::NullableNotInSubquery,
          "expected AP003 for NOT IN (SELECT ...)");
    const std::string rewritten = opt::applyRewritePatches(sql, p);
    check(rewritten.find("NOT EXISTS (SELECT 1 FROM orders WHERE (amount > 0) AND orders.customer_id = id)") != std::string::npos,
          "unexpected NOT EXISTS rewrite: " + rewritten);
  }

  // AP004: Leading-wildcard LIKE
  {
    const std::string sql = "SELECT id FROM customers WHERE tier LIKE '%vip%';";
    const auto pg = opt::detectSqlAntiPatterns(sc::Dialect::PostgreSQL, sql, &catalog);
    const auto my = opt::detectSqlAntiPatterns(sc::Dialect::MySQL, sql, &catalog);
    verifyByteRanges(pg, sql, "AP004-pg");
    verifyByteRanges(my, sql, "AP004-my");
    check(pg.size() == 1 && pg[0].replacementSql.find("to_tsvector") != std::string::npos,
          "expected PG FTS suggestion for '%vip%'");
    check(my.size() == 1 && my[0].replacementSql.find("MATCH(tier)") != std::string::npos,
          "expected MySQL MATCH() suggestion for '%vip%'");
  }
  {
    const std::string sql = "SELECT id FROM customers WHERE tier LIKE '%gold';";
    const auto p = opt::detectSqlAntiPatterns(sc::Dialect::PostgreSQL, sql, &catalog);
    verifyByteRanges(p, sql, "AP004-suffix");
    check(p.size() == 1 && p[0].replacementSql.find("REVERSE(tier) LIKE 'dlog%'") != std::string::npos,
          "expected REVERSE() rewrite for suffix LIKE");
  }

  // AP005: Cross-column OR -> UNION (and same-column OR must NOT trigger)
  {
    const std::string sql = "SELECT id FROM orders WHERE customer_id = 1 OR amount = 50;";
    const auto p = opt::detectSqlAntiPatterns(sc::Dialect::PostgreSQL, sql, &catalog);
    verifyByteRanges(p, sql, "AP005");
    check(p.size() == 1 && p[0].kind == opt::AntiPatternKind::CrossColumnOr,
          "expected AP005 for cross-column OR");
    const std::string rewritten = opt::applyRewritePatches(sql, p);
    check(rewritten.find("UNION") != std::string::npos,
          "expected UNION rewrite for cross-column OR: " + rewritten);
  }
  {
    const std::string sql = "SELECT id FROM orders WHERE customer_id = 1 OR customer_id = 2;";
    const auto p = opt::detectSqlAntiPatterns(sc::Dialect::PostgreSQL, sql, &catalog);
    check(p.empty(), "same-column OR must not trigger AP005");
  }

  // AP006: Deep OFFSET
  {
    const std::string sql = "SELECT id FROM orders ORDER BY id LIMIT 20 OFFSET 5000;";
    const auto p = opt::detectSqlAntiPatterns(sc::Dialect::PostgreSQL, sql, &catalog);
    verifyByteRanges(p, sql, "AP006");
    check(p.size() == 1 && p[0].kind == opt::AntiPatternKind::DeepOffset &&
              p[0].replacementSql.find(":last_id") != std::string::npos,
          "expected AP006 keyset suggestion for OFFSET 5000");
  }
  {
    const std::string sql = "SELECT id FROM orders ORDER BY id LIMIT 20 OFFSET 100;";
    const auto p = opt::detectSqlAntiPatterns(sc::Dialect::PostgreSQL, sql, &catalog);
    check(p.empty(), "OFFSET 100 must not trigger default 1000 threshold");
  }

  // AP007: Redundant DISTINCT on PK (and non-unique DISTINCT must NOT trigger)
  {
    const std::string sql = "SELECT DISTINCT id, amount FROM orders;";
    const auto p = opt::detectSqlAntiPatterns(sc::Dialect::PostgreSQL, sql, &catalog);
    verifyByteRanges(p, sql, "AP007");
    check(p.size() == 1 && p[0].kind == opt::AntiPatternKind::RedundantDistinctOnKey &&
              p[0].safeAutoFix,
          "expected safe AP007 for DISTINCT on PK");
    const std::string rewritten = opt::applyRewritePatches(sql, p);
    check(rewritten == "SELECT id, amount FROM orders;",
          "unexpected DISTINCT removal: " + rewritten);
  }
  {
    const std::string sql = "SELECT DISTINCT amount FROM orders;";
    const auto p = opt::detectSqlAntiPatterns(sc::Dialect::PostgreSQL, sql, &catalog);
    check(p.empty(), "DISTINCT on non-unique column must not trigger AP007");
  }
}

void testCostModelStatsAndDpJoinOrder() {
  // 1. TableStats / ColumnStats / EquiHeightBucket selectivity + roundtrip
  opt::TableStats ts;
  ts.name = "orders";
  ts.rows = 100000.0;
  ts.averageRowBytes = 80.0;

  opt::ColumnStats statusCol;
  statusCol.name = "status";
  statusCol.ndv = 5.0;
  statusCol.nullFraction = 0.1;
  statusCol.mcv = {{"paid", 0.6}};
  ts.columns.push_back(statusCol);

  opt::ColumnStats amtCol;
  amtCol.name = "amount";
  amtCol.ndv = 1000.0;
  amtCol.nullFraction = 0.0;
  amtCol.histogram = {
      {0.0, 100.0, 0.25, 100.0},
      {100.0, 200.0, 0.25, 100.0},
      {200.0, 500.0, 0.25, 300.0},
      {500.0, 1000.0, 0.25, 500.0},
  };
  ts.columns.push_back(amtCol);

  opt::IndexStats idx;
  idx.name = "idx_orders_status_amt";
  idx.columns = {"status", "amount"};
  ts.indexes.push_back(idx);

  const double mcvSel = opt::estimateEqualitySelectivity(statusCol, ts.rows, "paid");
  check(std::abs(mcvSel - 0.6) < 1e-6, "MCV hit must return exact frequency");
  const double nonMcvSel = opt::estimateEqualitySelectivity(statusCol, ts.rows, "rare");
  check(nonMcvSel > 0.0 && nonMcvSel < 0.15, "non-MCV selectivity must use remaining mass");

  const double rangeSel = opt::estimateRangeSelectivity(amtCol, 50.0, true, 200.0, true);
  // Half of [0,100] (0.125) + full [100,200] (0.25) = 0.375
  check(std::abs(rangeSel - 0.375) < 1e-6, "equi-height histogram range selectivity mismatch");

  const double idxSel = opt::estimateIndexSelectivity(ts, idx, 1, true, rangeSel);
  check(idxSel > 0.0 && idxSel < rangeSel, "composite index selectivity must combine prefix & range");
  const double idxRows = opt::estimateIndexAccessRows(ts, idx, 1, true, rangeSel);
  check(idxRows >= 1.0 && idxRows < ts.rows * 0.2, "index access rows mismatch");

  const double joinCard = opt::estimateJoinCardinality(100000.0, 1000.0, 1000.0, 1000.0);
  check(std::abs(joinCard - 100000.0) < 1e-6, "NDV join cardinality formula mismatch");

  const auto roundtripped = opt::TableStats::fromTableStatistics(ts.toTableStatistics());
  check(roundtripped.name == "orders" && roundtripped.columns.size() == 2 &&
            roundtripped.columns[1].histogram.size() == 4,
        "TableStats <-> TableStatistics roundtrip failed");

  // 2. DPccp Join Order Solver: 4-table chain avoids Cartesian & picks optimal order
  auto makeRel = [](const std::string &name, double rows, double width,
                    const std::vector<std::pair<std::string, double>> &colNdvs) {
    opt::JoinRelation r;
    r.name = name;
    r.rows = rows;
    r.rowBytes = width;
    r.stats.name = name;
    r.stats.rows = rows;
    r.stats.averageRowBytes = width;
    for (const auto &kv : colNdvs) {
      opt::ColumnStats cs;
      cs.name = kv.first;
      cs.ndv = kv.second;
      r.stats.columns.push_back(cs);
    }
    return r;
  };

  const std::vector<opt::JoinRelation> rels4 = {
      makeRel("big", 1000000.0, 128.0, {{"k1", 1000.0}}),
      makeRel("mid", 10000.0, 64.0, {{"k1", 1000.0}, {"k2", 100.0}}),
      makeRel("tiny", 50.0, 32.0, {{"k2", 50.0}, {"k3", 25.0}}),
      makeRel("small", 200.0, 48.0, {{"k3", 200.0}}),
  };
  const std::vector<opt::JoinEdge> edges4 = {
      {0, 1, "k1", "k1", 0.0},
      {1, 2, "k2", "k2", 0.0},
      {2, 3, "k3", "k3", 0.0},
  };
  const auto plan4Bushy = opt::solveJoinOrderDP(rels4, edges4, {}, false);
  const auto plan4Left = opt::solveJoinOrderDP(rels4, edges4, {}, true);
  check(plan4Bushy.valid() && plan4Bushy.cartesianCount == 0 && plan4Bushy.relationOrder.size() == 4,
        "4-table DP bushy plan must be valid with 0 cartesian products");
  check(plan4Left.valid() && plan4Left.cartesianCount == 0,
        "4-table DP left-deep plan must be valid with 0 cartesian products");
  check(plan4Bushy.totalCost <= plan4Left.totalCost + 1e-6,
        "bushy DP cost must be <= left-deep DP cost");

  // 3. 8-table connected join graph (exercises > maxJoinSearchInputs=6 up to 10!)
  std::vector<opt::JoinRelation> rels8;
  std::vector<opt::JoinEdge> edges8;
  for (std::size_t i = 0; i < 8; ++i) {
    rels8.push_back(makeRel("t" + std::to_string(i),
                            static_cast<double>(100 * (i + 1)),
                            48.0,
                            {{"k", static_cast<double>(50 * (i + 1))}}));
    if (i > 0) edges8.push_back({i - 1, i, "k", "k", 0.0});
  }
  const auto plan8 = opt::solveJoinOrderDP(rels8, edges8, {}, false);
  check(plan8.valid() && plan8.cartesianCount == 0 && plan8.relationOrder.size() == 8,
        "8-table connected DP plan must succeed with 0 cartesian products");

  // 4. Disconnected graph flags cartesianCount > 0; out-of-range sizes return invalid
  const auto cartPlan = opt::solveJoinOrderDP(rels4, {edges4[0]}, {}, false);
  check(cartPlan.valid() && cartPlan.cartesianCount == 2,
        "disconnected 4-table graph with 1 edge must report 2 cartesian joins");
  check(!opt::solveJoinOrderDP({rels4[0]}, {}, {}, false).valid(),
        "single relation must return invalid JoinOrderPlan");
  std::vector<opt::JoinRelation> rels11(11, rels4[2]);
  check(!opt::solveJoinOrderDP(rels11, {}, {}, false).valid(),
        ">10 relations must return invalid JoinOrderPlan");
}

} // namespace

int main() {
  testParseLiveExplainFormats();
  testFeedbackLoopCalibratesOptimizer();
  testUnifiedPlanSqlModes();
  testPureRexIrHelpers();
  testCardinalityMisestimates();
  testAntiPatternRewritePipeline();
  testCostModelStatsAndDpJoinOrder();
  if (failures > 0) {
    std::cerr << failures << " explain feedback test failure(s)\n";
    return EXIT_FAILURE;
  }
  std::cout << "explain_feedback_test: ALL PASSED\n";
  return EXIT_SUCCESS;
}
