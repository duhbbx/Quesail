// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/database_types.hpp"
#include "quesail/estimated_plan.hpp"
#include <QByteArray>
#include <QString>
#include <QStringList>
#include <QVector>
#include <optional>

namespace quesail {

/// Classification of a node in a column-level data lineage graph.
enum class LineageNodeKind { SourceTable, Cte, Subquery, Output, TargetTable, Unknown };

/// A single column or unknown-expression node in a column lineage graph.
struct ColumnLineageNode {
    QString id;
    LineageNodeKind kind = LineageNodeKind::SourceTable;
    QString tableOrScope;
    QString columnName;
    int layer = 0;
};

/// A directed data-flow edge between two column lineage nodes.
struct ColumnLineageEdge {
    QString fromNodeId;
    QString toNodeId;
    QString transform; // e.g. "direct", "alias", "SUM(...)", "expression"
};

/// Complete column-level lineage graph extracted from a SQL statement or script.
struct ColumnLineageGraph {
    QVector<ColumnLineageNode> nodes;
    QVector<ColumnLineageEdge> edges;
    QStringList warnings;
};

/// Comparison classification for an aligned explain-plan operator node.
enum class PlanDiffStatus { Unchanged, Improved, Regressed, Added, Removed };

/// Per-node diff entry produced by comparing two estimated execution plans.
struct PlanNodeDiff {
    int index = 0;
    int depth = 0;
    PlanDiffStatus status = PlanDiffStatus::Unchanged;
    QString operation;
    QString objectName;
    std::optional<double> beforeCost, afterCost;
    std::optional<double> beforeRows, afterRows;
    std::optional<double> costDeltaPct;
    QString detail;
};

/// Aggregate diff summary across two estimated execution plans.
struct PlanDiffResult {
    QVector<PlanNodeDiff> diffs;
    std::optional<double> beforeTotalCost, afterTotalCost;
    int improvedCount = 0, regressedCount = 0, addedCount = 0, removedCount = 0;
    QString summary;
};

/// Analyze column-level data lineage from SQL using the compiler IR with a lexical fallback.
ColumnLineageGraph analyzeColumnLineage(const QString &sql,
                                        DatabaseKind dialect = DatabaseKind::PostgreSQL);

/// Parse an estimated execution plan from Quesail exported JSON or native PostgreSQL/MySQL JSON.
EstimatedPlan parseEstimatedPlanJson(const QByteArray &json);

/// Compare two estimated execution plans and classify node-level cost/row changes.
PlanDiffResult compareEstimatedPlans(const EstimatedPlan &before, const EstimatedPlan &after);

} // namespace quesail
