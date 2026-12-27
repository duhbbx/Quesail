// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/optimizer/explain_feedback_types.hpp"
#include "quesail/sql/optimizer/plan_compare.hpp"
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace quesail::sql::cst {
struct GreenNode;
}

namespace quesail::sql::compiler {
class CatalogSnapshot;
}

namespace quesail::sql::optimizer {

ExplainFeedback extractExplainFeedback(
    const LiveExplainPlan &livePlan,
    const PhysicalPlan *localPlan = nullptr);

std::vector<CardinalityMisestimate> detectCardinalityMisestimates(
    const ExplainFeedback &feedback,
    double thresholdRatio = 10.0);

MemoryStatistics applyFeedbackToStatistics(
    const MemoryStatistics &base,
    const ExplainFeedback &feedback);

// Detect SQL anti-patterns directly on SQL/CST and emit rewrite patches with
// exact CST byte ranges and concrete replacement SQL snippets.
std::vector<RewritePatchSuggestion> detectSqlAntiPatterns(
    compiler::Dialect dialect,
    std::string_view sql,
    const compiler::CatalogSnapshot *catalog = nullptr,
    std::size_t deepOffsetThreshold = 1000);

std::vector<RewritePatchSuggestion> detectSqlAntiPatterns(
    const cst::GreenNode &root,
    std::string_view sql,
    compiler::Dialect dialect,
    const compiler::CatalogSnapshot *catalog = nullptr,
    std::size_t deepOffsetThreshold = 1000);

// Apply non-overlapping rewrite patches (reverse byte-offset order) to source SQL.
std::string applyRewritePatches(
    std::string_view sql,
    const std::vector<RewritePatchSuggestion> &patches);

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
