// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/optimizer/optimizer.hpp"
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace quesail::sql::optimizer {

struct LivePlanNode {
  std::string nodeType;
  std::string relation;
  std::string indexName;
  std::string joinType;
  double estimatedRows = 0.0;
  std::optional<double> actualRows;
  std::optional<double> actualTimeMs;
  std::optional<double> rowsRemovedByFilter;
  std::string filterCondition;
  double totalCost = 0.0;
  bool usesIndex = false;
  bool sequentialScan = false;
  std::vector<LivePlanNode> children;
};

struct LiveExplainPlan {
  compiler::Dialect dialect = compiler::Dialect::PostgreSQL;
  bool parsed = false;
  bool analyzeData = false;
  std::vector<LivePlanNode> roots;
};

enum class PlanDiffKind {
  AccessPathMismatch,
  CardinalityDrift,
  JoinAlgorithmMismatch,
  MissingLiveIndexUsage
};

enum class PlanDiffSeverity { Info, Warning, Critical };

struct PlanComparisonFinding {
  PlanDiffKind kind = PlanDiffKind::CardinalityDrift;
  PlanDiffSeverity severity = PlanDiffSeverity::Info;
  std::string object;
  std::string localDetail;
  std::string liveDetail;
  std::string recommendation;
};

struct PlanComparisonReport {
  bool compatible = true;
  std::vector<PlanComparisonFinding> findings;
  std::string summary;
};

LiveExplainPlan parseLiveExplain(compiler::Dialect dialect, std::string_view explainText);

PlanComparisonReport compareEstimatedAndLivePlan(const PhysicalPlan &localPlan,
                                                 const LiveExplainPlan &livePlan,
                                                 double driftWarningRatio = 5.0);

} // namespace quesail::sql::optimizer
