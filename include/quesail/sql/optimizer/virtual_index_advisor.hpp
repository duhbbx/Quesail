// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/optimizer/cost_model.hpp"
#include "quesail/sql/optimizer/optimizer.hpp"
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace quesail::sql::optimizer {

struct WorkloadQuery {
  std::string sql;
  double weight = 1.0;
};

struct VirtualIndexBudget {
  std::size_t maxIndexes = 5;
  std::size_t maxKeyColumns = 4;
  std::size_t maxIncludeColumns = 4;
  std::uint64_t maxStorageBytes = 512ULL * 1024 * 1024;
  double minBenefitRatio = 0.05;
};

struct VirtualIndexCandidate {
  std::string tableName;
  std::vector<std::string> keyColumns;
  std::vector<std::string> includeColumns;
  bool covering = false;
  std::uint64_t estimatedSizeBytes = 0;
  double baselineCost = 0.0;
  double whatIfCost = 0.0;
  double costReduction = 0.0;
  double benefitRatio = 0.0;
  std::vector<std::size_t> benefitedQueryIndices;
  std::string createIndexDdl;
  std::string rationale;
};

struct VirtualIndexAdviceReport {
  double totalBaselineCost = 0.0;
  double totalProjectedCost = 0.0;
  double totalReductionRatio = 0.0;
  std::vector<VirtualIndexCandidate> recommendations;
  std::vector<compiler::Diagnostic> diagnostics;
};

/**
 * Budgeted What-If virtual index advisor reusing DefaultCostModel and catalog
 * metadata. Enumerates equality-first / range-and-sort-second composite keys
 * plus optional INCLUDE covering columns, filters out already-covered PK/index
 * prefixes, and greedily selects the best non-redundant index set.
 */
VirtualIndexAdviceReport recommendVirtualIndexes(
    compiler::DialectProfile profile,
    const compiler::CatalogSnapshot &catalog,
    const std::vector<WorkloadQuery> &workload,
    const VirtualIndexBudget &budget = {},
    const PlannerOptions &plannerOpts = {});

} // namespace quesail::sql::optimizer
