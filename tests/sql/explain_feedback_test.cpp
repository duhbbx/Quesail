#include "quesail/sql/compiler/compiler.hpp"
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

} // namespace

int main() {
  testParseLiveExplainFormats();
  testFeedbackLoopCalibratesOptimizer();
  testUnifiedPlanSqlModes();
  testPureRexIrHelpers();
  if (failures > 0) {
    std::cerr << failures << " explain feedback test failure(s)\n";
    return EXIT_FAILURE;
  }
  std::cout << "explain_feedback_test: ALL PASSED\n";
  return EXIT_SUCCESS;
}
