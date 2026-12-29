// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/compiler/dialect_spec.hpp"
#include "quesail/sql/optimizer/optimizer.hpp"
#include "quesail/sql/optimizer/rel_egraph.hpp"
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace quesail::sql::optimizer {

/**
 * Tuning parameters for DAG-aware extraction and automatic CTE materialization.
 * Costs use the same relative unit system as RelDialectCostModel.
 */
struct DagExtractionOptions {
  double cteMaterializeOverhead = 4.0;
  double cteScanCost = 2.0;
  double minSubtreeCostForCte = 12.0;
  double minSavingRatio = 0.10;
  std::size_t maxExtractedCtes = 4;
  std::size_t maxLocalSearchRounds = 8;
  std::uint64_t requiredColorMask = 0ULL;
};

/**
 * Metadata and rendered SQL for one extracted shared subplan materialized as a CTE.
 */
struct SharedSubplanCte {
  std::string cteName;
  EClassId eclass = kInvalidEClass;
  std::size_t useCount = 0;
  double singleEvalCost = 0.0;
  double savedCost = 0.0;
  std::string cteSql;
};

/**
 * Result of DAG-aware cost extraction with optional automatic WITH CTE rewriting.
 */
struct DagExtractionResult {
  double treeCost = 0.0;
  double dagCost = 0.0;
  double costSaving = 0.0;
  double savingRatio = 0.0;
  std::vector<SharedSubplanCte> extractedCtes;
  std::string rewrittenWithCteSql;
  LogicalPlan extractedPlan;
  std::size_t uniqueEClassesSelected = 0;
  std::size_t totalNodeReferences = 0;
};

/**
 * Runs a bottom-up tree cost pass, iterative sharing-aware local search, and
 * profitable shared-subplan CTE selection over a populated RelEGraph.
 */
DagExtractionResult extractDagWithCtes(
    const RelEGraph &egraph,
    EClassId root,
    const LogicalPlan &basePlan,
    compiler::DialectProfile target,
    const DagExtractionOptions &options = {},
    const RelDialectCostModel *customCost = nullptr);

/**
 * Compiles SQL safely, runs light RelEGraph equality saturation + DAG extraction,
 * and additionally detects exact duplicate non-trivial SQL subqueries / set-op
 * branches to synthesize a compile-verified WITH cte_N AS (...) rewrite.
 * Never throws; returns an empty result on parse errors or unshared queries.
 */
DagExtractionResult extractDagWithCtesForSql(
    compiler::DialectProfile profile,
    std::string_view sql,
    const compiler::CatalogSnapshot *catalog = nullptr,
    const DagExtractionOptions &options = {});

} // namespace quesail::sql::optimizer
