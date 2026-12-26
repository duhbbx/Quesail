// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/compiler/conversion.hpp"
#include "quesail/sql/cst/parser_events.hpp"
#include "quesail/sql/ir/procedural_ir.hpp"
#include "quesail/sql/optimizer/cost_model.hpp"
#include "quesail/sql/optimizer/compilation_cache.hpp"
#include "quesail/sql/optimizer/optimizer.hpp"
#include "quesail/sql/optimizer/procedural_flow.hpp"
#include "quesail/sql/optimizer/rel_rule.hpp"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace sc = quesail::sql::compiler;
namespace sir = quesail::sql::ir;
namespace opt = quesail::sql::optimizer;

namespace {

void check(bool cond, const std::string &msg) {
  if (!cond) {
    throw std::runtime_error("FAILED: " + msg);
  }
}

bool approxEq(double a, double b, double eps = 1e-6) {
  return std::fabs(a - b) <= eps * std::max(1.0, std::max(std::fabs(a), std::fabs(b)));
}

const sir::ProceduralDataflowFinding *findFinding(
    const sir::ProceduralDataflowReport &report,
    sir::ProceduralDataflowFindingKind kind) {
  for (const auto &f : report.findings) {
    if (f.kind == kind) return &f;
  }
  return nullptr;
}

bool hasFindingForSymbol(const sir::ProceduralDataflowReport &report,
                         const sir::ProceduralCfg &cfg,
                         sir::ProceduralDataflowFindingKind kind,
                         const std::string &symName) {
  for (const auto &f : report.findings) {
    if (f.kind == kind && f.symbolId > 0 && f.symbolId < cfg.symbols.size() &&
        cfg.symbols[f.symbolId].name == symName) {
      return true;
    }
  }
  return false;
}

sc::MemoryCatalog makeTestCatalog() {
  sc::MemoryCatalog cat;
  sc::TableDefinition users{
      "app",
      "public",
      "users",
      {{"id", sc::ValueType::Integer,
        std::make_shared<sc::SqlType>(sc::SqlType{sc::TypeFamily::Integer, sc::Nullability::NotNull}),
        true},
       {"age", sc::ValueType::Integer,
        std::make_shared<sc::SqlType>(sc::SqlType{sc::TypeFamily::Integer, sc::Nullability::Nullable}),
        false}}};
  users.primaryKey = {"id"};
  users.primaryKeyKnown = true;
  users.complete = true;
  users.arityKnown = true;
  cat.tables.push_back(std::move(users));
  return cat;
}

void testProceduralIrFindings() {
  const sc::MemoryCatalog cat = makeTestCatalog();

  // 1. Combined defect routine: unused var, uninit read, branch-init var (must NOT warn),
  //    unreachable statement after RETURN, unclosed cursor.
  const std::string pgDefects =
      "CREATE FUNCTION bad_proc(p_flag INT) RETURNS INT LANGUAGE plpgsql AS $$\n"
      "DECLARE\n"
      "  v_unused INT := 10;\n"
      "  v_uninit INT;\n"
      "  v_both INT;\n"
      "  v_res INT := 0;\n"
      "  c_users CURSOR FOR SELECT id FROM users;\n"
      "BEGIN\n"
      "  OPEN c_users;\n"
      "  IF p_flag > 0 THEN\n"
      "    v_both := 1;\n"
      "  ELSE\n"
      "    v_both := 2;\n"
      "  END IF;\n"
      "  v_res := v_both + v_uninit;\n"
      "  RETURN v_res;\n"
      "  v_res := 99;\n"
      "END;\n"
      "$$;";
  const auto rcDefects = sc::compileRoutine(sc::Dialect::PostgreSQL, pgDefects, {}, &cat);
  check(rcDefects.model.rootBody != 0, "bad_proc AST must parse");
  const sir::ProceduralCfg cfgDefects = sir::buildProceduralCfg(rcDefects, pgDefects);
  check(cfgDefects.valid(), "bad_proc CFG must be valid");
  check(cfgDefects.buildStats.blocksCreated >= 5, "bad_proc CFG must create multiple blocks");
  check(cfgDefects.buildStats.edgesCreated >= 4, "bad_proc CFG must create control edges");

  const sir::ProceduralDataflowReport repDefects = sir::analyzeProceduralCfg(cfgDefects);
  check(repDefects.converged, "bad_proc dataflow must converge");
  check(findFinding(repDefects, sir::ProceduralDataflowFindingKind::UnreachableBlock) != nullptr,
        "must detect UnreachableBlock after RETURN");
  check(hasFindingForSymbol(repDefects, cfgDefects,
                            sir::ProceduralDataflowFindingKind::UnusedVariable, "v_unused"),
        "must detect UnusedVariable v_unused");
  check(hasFindingForSymbol(repDefects, cfgDefects,
                            sir::ProceduralDataflowFindingKind::UninitializedRead, "v_uninit"),
        "must detect UninitializedRead v_uninit");
  check(!hasFindingForSymbol(repDefects, cfgDefects,
                             sir::ProceduralDataflowFindingKind::UninitializedRead, "v_both"),
        "must NOT false-positive UninitializedRead on v_both initialized in both branches");
  check(findFinding(repDefects, sir::ProceduralDataflowFindingKind::UnclosedCursor) != nullptr,
        "must detect UnclosedCursor c_users");

  // 2. Path-sensitive unclosed cursor (closed on main path, leaked on early RETURN).
  const std::string pgEarlyLeak =
      "CREATE FUNCTION leak_proc(p_flag INT) RETURNS INT LANGUAGE plpgsql AS $$\n"
      "DECLARE\n"
      "  v_val INT := 0;\n"
      "  c_u CURSOR FOR SELECT id FROM users;\n"
      "BEGIN\n"
      "  OPEN c_u;\n"
      "  IF p_flag = 0 THEN\n"
      "    RETURN -1;\n"
      "  END IF;\n"
      "  FETCH c_u INTO v_val;\n"
      "  CLOSE c_u;\n"
      "  RETURN v_val;\n"
      "END;\n"
      "$$;";
  const auto rcLeak = sc::compileRoutine(sc::Dialect::PostgreSQL, pgEarlyLeak, {}, &cat);
  const auto cfgLeak = sir::buildProceduralCfg(rcLeak, pgEarlyLeak);
  const auto repLeak = sir::analyzeProceduralCfg(cfgLeak);
  check(findFinding(repLeak, sir::ProceduralDataflowFindingKind::UnclosedCursor) != nullptr,
        "must detect path-sensitive UnclosedCursor when early RETURN skips CLOSE");

  // 3. Implicit COMMIT inside loop.
  const std::string oraCommitLoop =
      "CREATE PROCEDURE commit_loop IS\n"
      "BEGIN\n"
      "  FOR i IN 1..10 LOOP\n"
      "    COMMIT;\n"
      "  END LOOP;\n"
      "END;";
  const auto rcCommit = sc::compileRoutine(sc::Dialect::Oracle, oraCommitLoop, {}, &cat);
  const auto cfgCommit = sir::buildProceduralCfg(rcCommit, oraCommitLoop);
  check(cfgCommit.buildStats.loopsFound >= 1, "commit_loop CFG must record loop");
  const auto repCommit = sir::analyzeProceduralCfg(cfgCommit);
  check(findFinding(repCommit, sir::ProceduralDataflowFindingKind::ImplicitCommitInLoop) != nullptr,
        "must detect ImplicitCommitInLoop");

  // 4. Broad WHEN OTHERS swallow vs proper re-raise.
  const std::string pgSwallow =
      "CREATE FUNCTION swallow_proc() RETURNS INT LANGUAGE plpgsql AS $$\n"
      "BEGIN\n"
      "  RETURN 1;\n"
      "EXCEPTION\n"
      "  WHEN OTHERS THEN\n"
      "    NULL;\n"
      "END;\n"
      "$$;";
  const auto rcSwallow = sc::compileRoutine(sc::Dialect::PostgreSQL, pgSwallow, {}, &cat);
  const auto cfgSwallow = sir::buildProceduralCfg(rcSwallow, pgSwallow);
  check(cfgSwallow.buildStats.exceptionHandlersFound >= 1,
        "swallow_proc CFG must record exception handler");
  const auto repSwallow = sir::analyzeProceduralCfg(cfgSwallow);
  check(findFinding(repSwallow, sir::ProceduralDataflowFindingKind::BroadExceptionSwallow) != nullptr,
        "must detect BroadExceptionSwallow on WHEN OTHERS THEN NULL");

  const std::string pgReraise =
      "CREATE FUNCTION reraise_proc() RETURNS INT LANGUAGE plpgsql AS $$\n"
      "BEGIN\n"
      "  RETURN 1;\n"
      "EXCEPTION\n"
      "  WHEN OTHERS THEN\n"
      "    RAISE;\n"
      "END;\n"
      "$$;";
  const auto rcReraise = sc::compileRoutine(sc::Dialect::PostgreSQL, pgReraise, {}, &cat);
  const auto cfgReraise = sir::buildProceduralCfg(rcReraise, pgReraise);
  const auto repReraise = sir::analyzeProceduralCfg(cfgReraise);
  check(findFinding(repReraise, sir::ProceduralDataflowFindingKind::BroadExceptionSwallow) == nullptr,
        "must NOT flag BroadExceptionSwallow when WHEN OTHERS re-raises");

  // 5. Clean routine yields zero findings.
  const std::string pgClean =
      "CREATE FUNCTION clean_proc(p_in INT) RETURNS INT LANGUAGE plpgsql AS $$\n"
      "DECLARE\n"
      "  v_val INT := 0;\n"
      "  c_u CURSOR FOR SELECT id FROM users;\n"
      "BEGIN\n"
      "  OPEN c_u;\n"
      "  FETCH c_u INTO v_val;\n"
      "  CLOSE c_u;\n"
      "  RETURN COALESCE(v_val, p_in);\n"
      "END;\n"
      "$$;";
  const auto rcClean = sc::compileRoutine(sc::Dialect::PostgreSQL, pgClean, {}, &cat);
  const auto cfgClean = sir::buildProceduralCfg(rcClean, pgClean);
  const auto repClean = sir::analyzeProceduralCfg(cfgClean);
  check(repClean.converged, "clean_proc dataflow must converge");
  check(repClean.findings.empty(), "clean_proc must produce zero ProceduralCfg findings");
  const auto flowClean = opt::analyzeProceduralFlow(rcClean, pgClean);
  check(flowClean.empty(), "clean_proc analyzeProceduralFlow must produce zero diagnostics");

  // 6. analyzeProceduralFlow surfaces path-sensitive unclosed cursor from procedural_ir.
  const auto flowLeak = opt::analyzeProceduralFlow(rcLeak, pgEarlyLeak);
  bool sawUnclosed = false;
  for (const auto &d : flowLeak) {
    if (d.ruleId == "lint.proc_unclosed_cursor") sawUnclosed = true;
  }
  check(sawUnclosed, "analyzeProceduralFlow must surface path-sensitive unclosed cursor");
}

class ScalingCostModel final : public opt::ICostModel {
public:
  explicit ScalingCostModel(double factor) : factor_(factor), base_() {}
  std::string_view name() const override { return "scaling-test"; }
  opt::CostEstimate estimateScan(const opt::CostModelContext &ctx, double r, double b,
                                 double pr) const override {
    auto c = base_.estimateScan(ctx, r, b, pr);
    c.cpu *= factor_;
    c.io *= factor_;
    return c;
  }
  opt::CostEstimate estimateIndexLookup(const opt::CostModelContext &ctx, double t, double a,
                                        std::size_t f, std::size_t res, bool cov) const override {
    auto c = base_.estimateIndexLookup(ctx, t, a, f, res, cov);
    c.cpu *= factor_;
    c.io *= factor_;
    return c;
  }
  opt::CostEstimate estimateFilter(const opt::CostModelContext &ctx, double r,
                                   std::size_t p) const override {
    auto c = base_.estimateFilter(ctx, r, p);
    c.cpu *= factor_;
    return c;
  }
  opt::CostEstimate estimateJoin(const opt::CostModelContext &ctx, opt::PhysicalKind k,
                                 double lr, double lb, double rr, double rb, double out,
                                 std::size_t p, bool bl, double dr) const override {
    auto c = base_.estimateJoin(ctx, k, lr, lb, rr, rb, out, p, bl, dr);
    c.cpu *= factor_;
    c.io *= factor_;
    return c;
  }
  opt::CostEstimate estimateAggregate(const opt::CostModelContext &ctx, opt::PhysicalKind k,
                                      double ir, double orows, double rb, std::size_t kc,
                                      std::size_t gs, bool ord) const override {
    auto c = base_.estimateAggregate(ctx, k, ir, orows, rb, kc, gs, ord);
    c.cpu *= factor_;
    c.io *= factor_;
    return c;
  }
  opt::CostEstimate estimateSort(const opt::CostModelContext &ctx, double ir, double rb,
                                 bool ord, double topN) const override {
    auto c = base_.estimateSort(ctx, ir, rb, ord, topN);
    c.cpu *= factor_;
    c.io *= factor_;
    return c;
  }
  opt::CostEstimate estimateLimit(const opt::CostModelContext &ctx, double orows) const override {
    auto c = base_.estimateLimit(ctx, orows);
    c.cpu *= factor_;
    return c;
  }

private:
  double factor_;
  opt::DefaultCostModel base_;
};

struct RegistryGuard {
  sc::DialectProfile profile;
  explicit RegistryGuard(sc::DialectProfile p) : profile(p) {}
  ~RegistryGuard() { opt::CostModelRegistry::instance().unregisterCostModel(profile); }
};

void testCostModelsAndRegistry() {
  auto &reg = opt::CostModelRegistry::instance();
  const sc::DialectProfile pg{sc::Dialect::PostgreSQL, sc::SqlExtension::None};
  const sc::DialectProfile pgExt{sc::Dialect::PostgreSQL, sc::SqlExtension::TimescaleDb};
  const sc::DialectProfile mysql{sc::Dialect::MySQL, sc::SqlExtension::None};

  // Default resolution.
  const auto defModel = reg.resolveCostModel(pg);
  check(defModel && defModel->name() == "default", "default model must resolve cleanly");

  // CalibratedCostModel multipliers.
  opt::DefaultCostModel base;
  opt::CostModelContext ctx;
  ctx.relationName = "public.orders";
  const auto rawScan = base.estimateScan(ctx, 1000.0, 64.0);
  auto calibrated = std::make_shared<opt::CalibratedCostModel>();
  calibrated->setRelationMultiplier("orders", 3.0);
  calibrated->setOperatorMultiplier(opt::PhysicalKind::TableScan, 2.0);
  const auto scaledScan = calibrated->estimateScan(ctx, 1000.0, 64.0);
  check(approxEq(scaledScan.cpu, rawScan.cpu * 6.0) && approxEq(scaledScan.io, rawScan.io * 6.0),
        "CalibratedCostModel must multiply relation and operator factors");

  // CalibratedCostModel from ExplainFeedback.
  opt::ExplainFeedback fb;
  fb.globalSelectivityCalibration = 2.0;
  opt::TableCardinalityFeedback tfb;
  tfb.tableName = "users";
  tfb.hasActualRows = true;
  tfb.estimatedRows = 100.0;
  tfb.observedOutputRows = 400.0;
  fb.tables.push_back(tfb);
  const auto fbModel = opt::CalibratedCostModel::fromExplainFeedback(fb);
  opt::CostModelContext usersCtx;
  usersCtx.relationName = "users";
  const auto fbRaw = base.estimateScan(usersCtx, 500.0, 64.0);
  const auto fbScaled = fbModel->estimateScan(usersCtx, 500.0, 64.0);
  check(approxEq(fbScaled.cpu, fbRaw.cpu * 8.0),
        "fromExplainFeedback must apply global * observed/estimated scaling");

  // End-to-end memo_cost integration with CostModelRegistry override.
  const auto cat = makeTestCatalog();
  const auto compiled =
      sc::compile(sc::Dialect::PostgreSQL, "SELECT id FROM public.users WHERE age > 20", {}, &cat,
                  sc::NameResolutionContext{"app", {"public"}});
  check(compiled && compiled->ok(), "test query must compile");
  opt::MemoryStatistics stats;
  opt::TableStatistics ts;
  ts.schema = "public";
  ts.name = "users";
  ts.rows = 10000.0;
  ts.averageRowBytes = 64.0;
  stats.tables.push_back(ts);

  const auto baselineOpt = opt::optimize(compiled->model, &stats);
  check(baselineOpt.ok(), "baseline optimize must succeed");
  const double baselineScore = baselineOpt.best.nodes[baselineOpt.best.root].total.score();

  {
    RegistryGuard guard(pg);
    reg.registerCostModel(pg, std::make_shared<ScalingCostModel>(5.0));
    // Extension profile falls back to base dialect override.
    check(reg.resolveCostModel(pgExt)->name() == "scaling-test",
          "extension profile must fall back to base dialect cost model");
    const auto scaledOpt = opt::optimize(compiled->model, &stats);
    check(scaledOpt.ok(), "scaled optimize must succeed");
    const double scaledScore = scaledOpt.best.nodes[scaledOpt.best.root].total.score();
    check(scaledScore > baselineScore * 4.0,
          "memo_cost must honor registered CostModel override");
  }
  check(reg.resolveCostModel(pg)->name() == "default",
        "unregisterCostModel must restore default model");

  // Thread safety check.
  std::atomic<bool> done{false};
  std::vector<std::thread> threads;
  for (int t = 0; t < 4; ++t) {
    threads.emplace_back([&, t]() {
      for (int i = 0; i < 200; ++i) {
        if (t % 2 == 0) {
          reg.registerCostModel(mysql, std::make_shared<ScalingCostModel>(1.0 + (i % 5)));
          (void)reg.resolveCostModel(mysql)->name();
          reg.unregisterCostModel(mysql);
        } else {
          auto m = reg.resolveCostModel(mysql);
          check(m != nullptr, "concurrent resolveCostModel must never return null");
        }
      }
      done.store(true);
    });
  }
  for (auto &th : threads) th.join();
  reg.unregisterCostModel(mysql);
  check(done.load(), "thread safety test completed");
}

opt::RelId addNode(opt::LogicalPlan &plan, opt::RelNode n) {
  plan.nodes.push_back(std::move(n));
  return static_cast<opt::RelId>(plan.nodes.size() - 1);
}

opt::RelNode makeScan(const std::vector<opt::ColumnRef> &cols) {
  opt::RelNode n;
  n.kind = opt::RelKind::Scan;
  n.outputs = cols;
  return n;
}

opt::RelNode makeEmptyVals(const std::vector<opt::ColumnRef> &cols) {
  opt::RelNode n;
  n.kind = opt::RelKind::Values;
  n.valueCount = 0;
  n.outputs = cols;
  return n;
}

void testExtendedDeclarativeRules() {
  const opt::RelRuleRegistry reg = opt::defaultDeclarativeRelRules();
  const std::vector<opt::ColumnRef> colsA{{1, 0, "a"}, {1, 0, "b"}};
  const std::vector<opt::ColumnRef> colsB{{1, 1, "c"}};
  std::vector<opt::ColumnRef> colsAB = colsA;
  colsAB.insert(colsAB.end(), colsB.begin(), colsB.end());

  auto runRule = [&](opt::LogicalPlan &plan, opt::RelId root, const std::string &name) {
    opt::RelRuleContext ctx{plan, {}, 4096};
    return reg.applyNamedRule(ctx, root, name);
  };

  // 1. DeclarativeUnionEmptyElimination
  {
    opt::LogicalPlan plan;
    plan.nodes.emplace_back();
    const auto s1 = addNode(plan, makeScan(colsA));
    const auto e1 = addNode(plan, makeEmptyVals(colsA));
    opt::RelNode u;
    u.kind = opt::RelKind::SetOperation;
    u.setKind = sc::SetKind::Union;
    u.distinct = false;
    u.inputs = {s1, e1};
    u.outputs = colsA;
    const auto uid = addNode(plan, u);
    const auto out = runRule(plan, uid, "DeclarativeUnionEmptyElimination");
    check(out == s1, "UNION ALL with empty branch must collapse to surviving branch");
  }

  // 2. DeclarativeIntersectEmptyElimination
  {
    opt::LogicalPlan plan;
    plan.nodes.emplace_back();
    const auto s1 = addNode(plan, makeScan(colsA));
    const auto e1 = addNode(plan, makeEmptyVals(colsA));
    opt::RelNode inter;
    inter.kind = opt::RelKind::SetOperation;
    inter.setKind = sc::SetKind::Intersect;
    inter.inputs = {s1, e1};
    inter.outputs = colsA;
    const auto iid = addNode(plan, inter);
    const auto out = runRule(plan, iid, "DeclarativeIntersectEmptyElimination");
    check(out != iid && plan.nodes[out].kind == opt::RelKind::Values &&
              plan.nodes[out].valueCount == 0,
          "INTERSECT with empty branch must collapse to empty Values");
  }

  // 3. DeclarativeExceptEmptyElimination
  {
    opt::LogicalPlan plan;
    plan.nodes.emplace_back();
    const auto s1 = addNode(plan, makeScan(colsA));
    const auto e1 = addNode(plan, makeEmptyVals(colsA));
    opt::RelNode ex;
    ex.kind = opt::RelKind::SetOperation;
    ex.setKind = sc::SetKind::Except;
    ex.distinct = false;
    ex.inputs = {s1, e1};
    ex.outputs = colsA;
    const auto eid = addNode(plan, ex);
    const auto out = runRule(plan, eid, "DeclarativeExceptEmptyElimination");
    check(out == s1, "EXCEPT ALL with empty right branch must collapse to left branch");
  }

  // 4. DeclarativeInnerJoinTrueToCross
  {
    opt::LogicalPlan plan;
    plan.nodes.emplace_back();
    opt::RexNode t;
    t.kind = opt::RexKind::Boolean;
    t.boolValue = true;
    const auto trueId = plan.rex.intern(t);
    const auto l = addNode(plan, makeScan(colsA));
    const auto r = addNode(plan, makeScan(colsB));
    opt::RelNode j;
    j.kind = opt::RelKind::Join;
    j.join = sc::JoinKind::Inner;
    j.inputs = {l, r};
    j.outputs = colsAB;
    j.rexPredicates = {trueId};
    const auto jid = addNode(plan, j);
    const auto out = runRule(plan, jid, "DeclarativeInnerJoinTrueToCross");
    check(out != jid && plan.nodes[out].kind == opt::RelKind::Join &&
              plan.nodes[out].join == sc::JoinKind::Cross &&
              plan.nodes[out].rexPredicates.empty(),
          "Inner Join with constant TRUE must convert to Cross Join");
  }

  // 5. DeclarativeJoinFalsePrune
  {
    opt::LogicalPlan plan;
    plan.nodes.emplace_back();
    opt::RexNode f;
    f.kind = opt::RexKind::Boolean;
    f.boolValue = false;
    const auto falseId = plan.rex.intern(f);
    const auto l = addNode(plan, makeScan(colsA));
    const auto r = addNode(plan, makeScan(colsB));
    opt::RelNode j;
    j.kind = opt::RelKind::Join;
    j.join = sc::JoinKind::Inner;
    j.inputs = {l, r};
    j.outputs = colsAB;
    j.rexPredicates = {falseId};
    const auto jid = addNode(plan, j);
    const auto out = runRule(plan, jid, "DeclarativeJoinFalsePrune");
    check(out != jid && plan.nodes[out].kind == opt::RelKind::Values &&
              plan.nodes[out].valueCount == 0,
          "Inner Join with constant FALSE must prune to empty Values");
  }

  // 6. DeclarativeSemiAntiJoinEmptyPrune
  {
    opt::LogicalPlan plan;
    plan.nodes.emplace_back();
    const auto l = addNode(plan, makeScan(colsA));
    const auto er = addNode(plan, makeEmptyVals(colsB));
    opt::RelNode semi;
    semi.kind = opt::RelKind::SemiJoin;
    semi.inputs = {l, er};
    semi.outputs = colsA;
    const auto sid = addNode(plan, semi);
    const auto semiOut = runRule(plan, sid, "DeclarativeSemiAntiJoinEmptyPrune");
    check(semiOut != sid && plan.nodes[semiOut].kind == opt::RelKind::Values &&
              plan.nodes[semiOut].valueCount == 0,
          "SemiJoin with empty right must prune to empty Values");

    opt::RelNode anti;
    anti.kind = opt::RelKind::AntiJoin;
    anti.inputs = {l, er};
    anti.outputs = colsA;
    const auto aid = addNode(plan, anti);
    const auto antiOut = runRule(plan, aid, "DeclarativeSemiAntiJoinEmptyPrune");
    check(antiOut == l, "AntiJoin with empty right must collapse to left input");
  }

  // 7. DeclarativeSortOverLimitZeroElimination
  {
    opt::LogicalPlan plan;
    plan.nodes.emplace_back();
    const auto s = addNode(plan, makeScan(colsA));
    opt::RelNode lim;
    lim.kind = opt::RelKind::Limit;
    lim.inputs = {s};
    lim.outputs = colsA;
    lim.rowLimit = 0.0;
    const auto lid = addNode(plan, lim);
    opt::RelNode srt;
    srt.kind = opt::RelKind::Sort;
    srt.inputs = {lid};
    srt.outputs = colsA;
    const auto srtId = addNode(plan, srt);
    const auto out = runRule(plan, srtId, "DeclarativeSortOverLimitZeroElimination");
    check(out != srtId && plan.nodes[out].kind == opt::RelKind::Values &&
              plan.nodes[out].valueCount == 0,
          "Sort over Limit(0) must prune to empty Values");
  }

  // 8. DeclarativeAggregateGroupedEmptyPrune (grouped pruned, ungrouped preserved)
  {
    opt::LogicalPlan plan;
    plan.nodes.emplace_back();
    opt::RexNode key;
    key.kind = opt::RexKind::InputRef;
    key.inputOrdinal = 0;
    const auto keyId = plan.rex.intern(key);
    const auto ev = addNode(plan, makeEmptyVals(colsA));
    opt::RelNode grouped;
    grouped.kind = opt::RelKind::Aggregate;
    grouped.inputs = {ev};
    grouped.outputs = {colsA[0]};
    grouped.rexKeys = {keyId};
    const auto gid = addNode(plan, grouped);
    const auto gout = runRule(plan, gid, "DeclarativeAggregateGroupedEmptyPrune");
    check(gout != gid && plan.nodes[gout].kind == opt::RelKind::Values &&
              plan.nodes[gout].valueCount == 0,
          "grouped Aggregate over empty Values must prune to empty Values");

    opt::RelNode ungrouped;
    ungrouped.kind = opt::RelKind::Aggregate;
    ungrouped.inputs = {ev};
    ungrouped.outputs = {colsA[0]};
    const auto ugid = addNode(plan, ungrouped);
    const auto ugout = runRule(plan, ugid, "DeclarativeAggregateGroupedEmptyPrune");
    check(ugout == ugid, "ungrouped global Aggregate over empty Values must NOT be pruned");
  }

  // 9. DeclarativeWindowOverEmptyPrune
  {
    opt::LogicalPlan plan;
    plan.nodes.emplace_back();
    const auto ev = addNode(plan, makeEmptyVals(colsA));
    opt::RelNode win;
    win.kind = opt::RelKind::Window;
    win.inputs = {ev};
    win.outputs = colsA;
    const auto wid = addNode(plan, win);
    const auto out = runRule(plan, wid, "DeclarativeWindowOverEmptyPrune");
    check(out != wid && plan.nodes[out].kind == opt::RelKind::Values &&
              plan.nodes[out].valueCount == 0,
          "Window over empty Values must prune to empty Values");
  }

  // 10. DeclarativeUnionAllFlatten
  {
    opt::LogicalPlan plan;
    plan.nodes.emplace_back();
    const auto s1 = addNode(plan, makeScan(colsA));
    const auto s2 = addNode(plan, makeScan(colsA));
    const auto s3 = addNode(plan, makeScan(colsA));
    opt::RelNode innerU;
    innerU.kind = opt::RelKind::SetOperation;
    innerU.setKind = sc::SetKind::Union;
    innerU.distinct = false;
    innerU.inputs = {s1, s2};
    innerU.outputs = colsA;
    const auto iuid = addNode(plan, innerU);
    opt::RelNode outerU = innerU;
    outerU.inputs = {iuid, s3};
    const auto ouid = addNode(plan, outerU);
    const auto out = runRule(plan, ouid, "DeclarativeUnionAllFlatten");
    check(out != ouid && plan.nodes[out].kind == opt::RelKind::SetOperation &&
              plan.nodes[out].inputs.size() == 3,
          "nested UNION ALL must flatten into a 3-way UNION ALL");
  }
}

void testCstDirectProceduralCfg() {
  // 1. PL/pgSQL dollar-quoted procedure covering all 6 finding kinds directly from Green CST.
  const std::string pgProc =
      "CREATE FUNCTION cst_bad(p_flag INT) RETURNS INT LANGUAGE plpgsql AS $$\n"
      "DECLARE\n"
      "  v_unused INT := 10;\n"
      "  v_uninit INT;\n"
      "  v_both INT;\n"
      "  v_res INT := 0;\n"
      "  c_users CURSOR FOR SELECT id FROM users;\n"
      "BEGIN\n"
      "  OPEN c_users;\n"
      "  IF p_flag > 0 THEN\n"
      "    v_both := 1;\n"
      "  ELSE\n"
      "    v_both := 2;\n"
      "  END IF;\n"
      "  WHILE p_flag > 0 LOOP\n"
      "    COMMIT;\n"
      "  END LOOP;\n"
      "  v_res := v_both + v_uninit;\n"
      "  RETURN v_res;\n"
      "  v_res := 99;\n"
      "EXCEPTION WHEN OTHERS THEN\n"
      "  v_res := 0;\n"
      "END;\n"
      "$$;";
  const auto cst = quesail::sql::cst::parseSqlCst(sc::Dialect::PostgreSQL, pgProc, {});
  check(cst.green != nullptr, "cst_bad Green CST must parse");
  const sir::ProceduralCfg cfg = sir::buildProceduralCfgFromCst(*cst.green, pgProc);
  check(cfg.valid(), "cst_bad CFG must be valid");
  check(cfg.buildStats.blocksCreated >= 5, "cst_bad CFG must create >= 5 blocks");
  check(cfg.buildStats.loopsFound >= 1, "cst_bad CFG must record loop");
  check(cfg.buildStats.exceptionHandlersFound >= 1, "cst_bad CFG must record exception handler");

  const sir::ProceduralDataflowReport rep = sir::analyzeProceduralCfg(cfg);
  check(rep.converged, "cst_bad dataflow must converge");
  check(findFinding(rep, sir::ProceduralDataflowFindingKind::UnreachableBlock) != nullptr,
        "CST CFG must detect UnreachableBlock");
  check(hasFindingForSymbol(rep, cfg, sir::ProceduralDataflowFindingKind::UnusedVariable, "v_unused"),
        "CST CFG must detect UnusedVariable v_unused");
  check(hasFindingForSymbol(rep, cfg, sir::ProceduralDataflowFindingKind::UninitializedRead, "v_uninit"),
        "CST CFG must detect UninitializedRead v_uninit");
  check(!hasFindingForSymbol(rep, cfg, sir::ProceduralDataflowFindingKind::UninitializedRead, "v_both"),
        "CST CFG must NOT false-positive UninitializedRead on v_both");
  check(findFinding(rep, sir::ProceduralDataflowFindingKind::ImplicitCommitInLoop) != nullptr,
        "CST CFG must detect ImplicitCommitInLoop");
  check(findFinding(rep, sir::ProceduralDataflowFindingKind::BroadExceptionSwallow) != nullptr,
        "CST CFG must detect BroadExceptionSwallow");
  check(findFinding(rep, sir::ProceduralDataflowFindingKind::UnclosedCursor) != nullptr,
        "CST CFG must detect UnclosedCursor");

  // 2. Clean PL/SQL procedure yields 0 findings.
  const std::string oraClean =
      "CREATE OR REPLACE PROCEDURE cst_clean(p_in INT) IS\n"
      "  v_out INT := 0;\n"
      "BEGIN\n"
      "  v_out := p_in + 1;\n"
      "  RETURN v_out;\n"
      "END cst_clean;";
  const auto oraCst = quesail::sql::cst::parseSqlCst(sc::Dialect::Oracle, oraClean, {});
  check(oraCst.green != nullptr, "cst_clean Green CST must parse");
  const sir::ProceduralCfg cleanCfg = sir::buildProceduralCfgFromCst(*oraCst.green, oraClean);
  check(cleanCfg.valid() && cleanCfg.buildStats.blocksCreated >= 2 && cleanCfg.buildStats.edgesCreated >= 1,
        "cst_clean CFG must be valid with blocks & edges");
  const sir::ProceduralDataflowReport cleanRep = sir::analyzeProceduralCfg(cleanCfg);
  check(cleanRep.converged && cleanRep.findings.empty(),
        "cst_clean must report 0 dataflow findings");
}

void testAnalyzeProceduralCstAndCacheFallback() {
  const std::string pgProc =
      "CREATE FUNCTION cst_lint_bad(p_flag INT) RETURNS INT LANGUAGE plpgsql AS $$\n"
      "DECLARE\n"
      "  -- quesail-disable-next-line QSQL041\n"
      "  v_suppressed INT := 1;\n"
      "  v_unused INT := 10;\n"
      "  v_uninit INT;\n"
      "  v_res INT := 0;\n"
      "  c_users CURSOR FOR SELECT id FROM users;\n"
      "BEGIN\n"
      "  OPEN c_users;\n"
      "  WHILE p_flag > 0 LOOP\n"
      "    COMMIT;\n"
      "  END LOOP;\n"
      "  v_res := v_uninit;\n"
      "  RETURN v_res;\n"
      "  v_res := 99;\n"
      "EXCEPTION WHEN OTHERS THEN\n"
      "  v_res := 0;\n"
      "END;\n"
      "$$;";
  const auto cst = quesail::sql::cst::parseSqlCst(sc::Dialect::PostgreSQL, pgProc, {});
  check(cst.green != nullptr, "cst_lint_bad Green CST must parse");
  const auto diags = opt::analyzeProceduralCst(*cst.green, pgProc);
  auto hasRule = [&](const std::vector<sc::Diagnostic> &ds, std::string_view id) {
    return std::any_of(ds.begin(), ds.end(), [&](const sc::Diagnostic &d) {
      return d.ruleId == id;
    });
  };
  check(hasRule(diags, "lint.proc_unused_variable"), "must report QSQL041");
  check(hasRule(diags, "lint.proc_uninitialized_variable"), "must report QSQL042");
  check(hasRule(diags, "lint.proc_unreachable_code"), "must report QSQL043");
  check(hasRule(diags, "lint.proc_unclosed_cursor"), "must report QSQL044");
  check(hasRule(diags, "lint.proc_commit_in_loop"), "must report QSQL047");
  check(hasRule(diags, "lint.proc_broad_exception"), "must report broad exception");

  // Count QSQL041: v_suppressed must be suppressed by inline directive, leaving only v_unused.
  int unusedCount = 0;
  for (const auto &d : diags) {
    if (d.ruleId == "lint.proc_unused_variable") ++unusedCount;
  }
  check(unusedCount == 1, "inline suppression must hide v_suppressed QSQL041");

  // Verify disabledRules & ruleSeverities apply identically.
  opt::LintOptions mod;
  mod.disabledRules.insert("lint.proc_broad_exception");
  mod.ruleSeverities["QSQL041"] = opt::LintSeverity::Error;
  const auto modDiags = opt::analyzeProceduralCst(*cst.green, pgProc, mod);
  check(!hasRule(modDiags, "lint.proc_broad_exception"), "disabledRules must suppress broad exception");
  for (const auto &d : modDiags) {
    if (d.ruleId == "lint.proc_unused_variable") {
      check(d.severity == sc::DiagnosticSeverity::Error, "QSQL041 severity override must apply");
    }
  }

  // Verify StatementCompilationCache::analyzeProceduralRoutineCached falls back to CST lint
  // on an incomplete/unterminated procedural routine where RoutineCompilation has no body.
  const std::string brokenProc =
      "CREATE FUNCTION broken_cst_proc(p_flag INT) RETURNS INT LANGUAGE plpgsql AS $$\n"
      "DECLARE\n"
      "  v_unused INT := 1;\n"
      "  v_uninit INT;\n"
      "BEGIN\n"
      "  RETURN v_uninit;\n";
  opt::StatementCompilationCache cache;
  const auto cached = cache.analyzeProceduralRoutineCached(
      sc::Dialect::PostgreSQL, brokenProc, {}, nullptr, {}, {});
  check(hasRule(cached.diagnostics, "lint.proc_unused_variable"),
        "cache CST fallback must report QSQL041 on incomplete routine");
  check(hasRule(cached.diagnostics, "lint.proc_uninitialized_variable"),
        "cache CST fallback must report QSQL042 on incomplete routine");
}

} // namespace

int main() {
  try {
    testProceduralIrFindings();
    testCstDirectProceduralCfg();
    testAnalyzeProceduralCstAndCacheFallback();
    testCostModelsAndRegistry();
    testExtendedDeclarativeRules();
    std::cout << "procedural_ir_and_cost_model_test: ALL CHECKS PASSED\n";
    return 0;
  } catch (const std::exception &ex) {
    std::cerr << ex.what() << "\n";
    return 1;
  }
}
