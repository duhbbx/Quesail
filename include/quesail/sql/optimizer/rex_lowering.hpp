// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/optimizer/optimizer.hpp"
#include <cstddef>
#include <vector>

namespace quesail::sql::optimizer {

struct RexLoweringSummary {
  std::size_t loweredNodes = 0;
  std::size_t selfContainedExprs = 0;
  std::size_t modelFallbackExprs = 0;
};

// Boundary-only model lookup/lowering helpers (for rex_lowering.cpp,
// ir_model_helpers.cpp, rex_model_bridge.cpp, logical.cpp only).
const compiler::ModelExpression &modelExpression(const LogicalPlan &, ExpressionRef);
std::optional<ColumnRef> resolveModelColumn(const LogicalPlan &, ExpressionRef);

// Lowers a compiler expression against inputOutputs, also supporting Cast,
// output-ordinal column references (Sort/Aggregate), and portable scalar/aggregate Calls.
RexId lowerExpressionExtended(LogicalPlan &plan, ExpressionRef ref,
                                const std::vector<ColumnRef> &inputOutputs,
                                std::size_t depth = 0);

// Populates rexPredicates, rexKeys, and rexGroupingSets across all RelNode operators.
RexLoweringSummary lowerAllRelExpressionsToRex(LogicalPlan &plan,
                                               std::size_t maxNodes = 32768,
                                               bool forceRefresh = false,
                                               bool refreshKeysAndGroups = false);

// Returns true iff ids is non-empty and every entry is free of ModelRef fallbacks.
bool isFullySelfContainedRex(const RexArena &arena, const std::vector<RexId> &ids);

} // namespace quesail::sql::optimizer
