// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/optimizer/explain_feedback_types.hpp"
#include "quesail/sql/optimizer/plan_compare.hpp"
#include <optional>
#include <string_view>
#include <vector>

namespace quesail::sql::optimizer {

ExplainFeedback extractExplainFeedback(
    const LiveExplainPlan &livePlan,
    const PhysicalPlan *localPlan = nullptr);

MemoryStatistics applyFeedbackToStatistics(
    const MemoryStatistics &base,
    const ExplainFeedback &feedback);

// Internal planner calibration helpers (kept out-of-line so memo.cpp stays lean).
bool calibrateTableStatsFromFeedback(
    const ExplainFeedback &feedback,
    TableStatistics &stats);

std::optional<double> matchFilterFeedbackRows(
    const ExplainFeedback &feedback,
    std::string_view tableName,
    double inputRows);

std::optional<double> matchJoinFeedbackRows(
    const ExplainFeedback &feedback,
    const std::vector<std::string> &tableNames);

std::size_t markCalibratedPlanNodes(
    const ExplainFeedback &feedback,
    const LogicalPlan &logical,
    PhysicalPlan &best);

} // namespace quesail::sql::optimizer
