// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/table_design.hpp"
#include <QPair>
#include <QString>
#include <QVector>

namespace quesail {

enum class ColumnChangeImpactKind {
    Index,
    ForeignKey,
    Check,
    Trigger,
    GeneratedColumn,
    ExternalForeignKey,
    ExternalView,
    ColumnRenamePlan,
    PartitionKey,
    ExternalRoutine,
    WorkspaceScript
};

enum class ColumnChangeImpactAction {
    AutoUpdateColumn,
    AutoUpdateExpression,
    AutoDropObject,
    ManualReviewRequired
};

struct ColumnChangeImpact {
    ColumnChangeImpactKind kind = ColumnChangeImpactKind::Index;
    ColumnChangeImpactAction action = ColumnChangeImpactAction::AutoUpdateColumn;
    QString objectName;
    QString ownerSchema;
    QString ownerTable;
    QString oldColumn;
    QString newColumn;
    QString summary;
    QString beforeSnippet;
    QString afterSnippet;
    bool isDrop = false;
};

struct TableColumnImpactReport {
    QVector<ColumnChangeImpact> impacts;

    bool isEmpty() const { return impacts.isEmpty(); }
    bool hasAutoSyncItems() const {
        for (const auto &item : impacts) {
            if (item.action != ColumnChangeImpactAction::ManualReviewRequired) return true;
        }
        return false;
    }
    bool hasDestructiveChanges() const {
        for (const auto &item : impacts) {
            if (item.action == ColumnChangeImpactAction::AutoDropObject) return true;
        }
        return false;
    }
    bool hasManualReviewItems() const {
        for (const auto &item : impacts) {
            if (item.action == ColumnChangeImpactAction::ManualReviewRequired) return true;
        }
        return false;
    }
};

struct ColumnChangeSpec {
    QString oldName;
    QString newName; // empty when dropped
    bool dropped = false;
};

QVector<ColumnChangeSpec> detectTableColumnChanges(DatabaseKind kind,
                                                   const TableDefinition &before,
                                                   const TableDefinition &after);

TableColumnImpactReport analyzeTableColumnChangeImpacts(DatabaseKind kind,
                                                        const TableDefinition &before,
                                                        const TableDefinition &after);

TableDefinition applyTableColumnImpactSync(DatabaseKind kind,
                                           const TableDefinition &before,
                                           const TableDefinition &after,
                                           bool dropInvalidObjects = true,
                                           bool updateTriggers = true);

QVector<ColumnChangeImpact> queryExternalColumnDependents(
    Database &db,
    const ConnectionProfile &profile,
    const CatalogNode &tableNode,
    const QVector<QPair<QString, QString>> &changedColumns,
    const Cancellation &cancel);

} // namespace quesail
