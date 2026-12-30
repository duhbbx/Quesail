// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/optimizer/virtual_index_advisor.hpp"
#include <cstddef>
#include <string>
#include <vector>

namespace quesail::sql::optimizer {

struct ExistingIndexSpec {
  std::string indexName;
  std::string tableName;
  std::vector<std::string> keyColumns;
  std::vector<std::string> includeColumns;
};

struct WorkloadIndexSolverOptions {
  VirtualIndexBudget budget;
  std::vector<ExistingIndexSpec> existingIndexes;
  double writeAmplificationWeight = 0.15;
  double writeQueryFraction = 0.10;
  bool mergePrefixRedundantCandidates = true;
};

struct RedundantIndexFinding {
  std::string indexName;
  std::string tableName;
  std::string coveredByIndex;
  std::string reason;
};

struct ConsolidatedIndexPlan {
  VirtualIndexAdviceReport baseReport;
  std::vector<VirtualIndexCandidate> consolidatedRecommendations;
  std::vector<RedundantIndexFinding> redundantExistingIndexes;
  double netWorkloadGain = 0.0;
  double estimatedWritePenalty = 0.0;
  std::size_t queriesImproved = 0;
  std::size_t totalQueries = 0;
};

/**
 * Multi-SQL workload joint index solver layered on recommendVirtualIndexes.
 * Detects redundant existing indexes (exact duplicates, strict prefixes, PK
 * mirrors), consolidates prefix-overlapping candidate indexes with unioned
 * INCLUDE columns, and prunes marginal indexes under a write-amplification model.
 */
ConsolidatedIndexPlan solveWorkloadIndexPlan(
    compiler::DialectProfile profile,
    const compiler::CatalogSnapshot &catalog,
    const std::vector<WorkloadQuery> &workload,
    const WorkloadIndexSolverOptions &options = {},
    const PlannerOptions &plannerOpts = {});

} // namespace quesail::sql::optimizer
