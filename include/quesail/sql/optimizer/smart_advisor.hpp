// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/compiler/catalog.hpp"
#include "quesail/sql/compiler/language_options.hpp"
#include "quesail/sql/compiler/source.hpp"
#include "quesail/sql/optimizer/dag_extractor.hpp"
#include "quesail/sql/optimizer/egglog_lattice.hpp"
#include "quesail/sql/optimizer/equivalence_verifier.hpp"
#include "quesail/sql/optimizer/explain_feedback.hpp"
#include "quesail/sql/optimizer/optimizer.hpp"
#include "quesail/sql/optimizer/plan_compare.hpp"
#include "quesail/sql/optimizer/rewrite_rule_dsl.hpp"
#include "quesail/sql/optimizer/virtual_index_advisor.hpp"
#include <cstddef>
#include <optional>
#include <string>
#include <vector>

namespace quesail::sql::optimizer {

/**
 * Input configuration for the unified SmartSqlAdvisor pipeline.
 * Unites CST anti-pattern detection, declarative RewriteRulePacks, bounded
 * SQL equivalence verification, EXPLAIN feedback cardinality calibration,
 * and budgeted What-If virtual index recommendation.
 */
struct SmartAdvisorRequest {
  compiler::DialectProfile profile{};
  std::string sql;
  const compiler::CatalogSnapshot *catalog = nullptr;
  compiler::NameResolutionContext names{};
  std::optional<LiveExplainPlan> liveExplain;
  const PhysicalPlan *localPlan = nullptr;
  std::vector<WorkloadQuery> extraWorkload;
  VirtualIndexBudget indexBudget{};
  PlannerOptions plannerOptions{};
  std::size_t deepOffsetThreshold = 1000;
  bool verifyEquivalence = true;
  bool includeCrossDialectPack = false;
  std::optional<compiler::Dialect> targetDialect;
  bool enableEgglogAdvisor = true;
  double misestimateThresholdRatio = 10.0;
};

/**
 * A single rewrite recommendation produced either by CST anti-pattern analysis
 * or by a declarative RewriteRulePack, optionally accompanied by an equivalence
 * verdict against the source query.
 */
struct SmartRewriteItem {
  std::string id;
  std::string title;
  std::string rationale;
  std::string source; // "cst-anti-pattern" | "rewrite-dsl" | "egglog-lattice" | "egglog-cte"
  compiler::SourceRange range{};
  std::string originalSql;
  std::string rewrittenSql;
  std::string fullRewrittenSql;
  FidelityRiskLevel fidelity = FidelityRiskLevel::Exact;
  std::optional<EquivalenceVerdict> equivalence;
  std::string severity; // "info" | "warning" | "error"
};

/**
 * Aggregated output returned by analyzeSqlWithAdvisor().
 */
struct SmartAdvisorReport {
  std::vector<SmartRewriteItem> rewrites;
  VirtualIndexAdviceReport indexAdvice;
  std::vector<CardinalityMisestimate> misestimates;
  bool statsCalibrated = false;
  std::optional<ExplainFeedback> explainFeedback;
  std::optional<EgglogFixpointReport> egglogReport;
  std::optional<DagExtractionResult> dagCteResult;
  std::vector<compiler::Diagnostic> diagnostics;
};

/**
 * Built-in dialect-aware optimization rewrite rule pack (safe normalizations
 * and redundant-syntax simplifications).
 */
RewriteRulePack builtinOptimizationRewritePack(compiler::Dialect dialect);

/**
 * Built-in cross-dialect rewrite rule pack covering MySQL, PostgreSQL,
 * Oracle (including Dameng compatibility), SQL Server, and SQLite.
 */
RewriteRulePack builtinCrossDialectRewritePack(compiler::Dialect source,
                                               compiler::Dialect target);

/**
 * Runs the unified SmartSqlAdvisor analysis pipeline over a single SQL query
 * without connecting to or executing against a live database.
 */
SmartAdvisorReport analyzeSqlWithAdvisor(const SmartAdvisorRequest &request);

} // namespace quesail::sql::optimizer
