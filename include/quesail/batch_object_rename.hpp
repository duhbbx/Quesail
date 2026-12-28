// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "background_tasks.hpp"
#include "cancellation.hpp"
#include "catalog.hpp"
#include "database.hpp"
#include "database_types.hpp"

#include <QPair>
#include <QString>
#include <QStringList>
#include <QVector>

namespace quesail {

enum class BatchRenameRowStatus {
    Unchanged,
    Ready,
    Reordered,
    CycleTempHop,
    AtomicSwap,
    Conflict,
    Invalid
};

struct BatchRenameRowPlan {
    int index = 0;
    QString oldName;
    QString newName;
    BatchRenameRowStatus status = BatchRenameRowStatus::Unchanged;
    QString message;
    QString tempName;
};

struct BatchRenameStep {
    CatalogNode fromNode;
    QString fromName;
    QString toName;
    QString sql;
    bool isTempHop = false;
    bool isAtomicMysqlTableSwap = false;
    QVector<QPair<QString, QString>> atomicPairs;
};

struct BatchRenamePlan {
    QVector<BatchRenameRowPlan> rows;
    QVector<BatchRenameStep> steps;
    QString previewSql;
    QStringList warnings;
    QStringList errors;
    bool hasChanges = false;
    bool hasBlockingErrors = false;
    bool hasChainReordering = false;
    bool hasCycles = false;
    bool usesAtomicMysqlSwap = false;
    bool usesRebuildSimulation = false;
};

struct BatchRenameResult {
    int succeeded = 0;
    int failed = 0;
    bool cancelled = false;
    bool rolledBack = false;
    QString error;
    QStringList danglingTempNotices;
    QVector<QPair<CatalogNode, QString>> appliedRenames;
};

QString catalogNodeRenameDisplayName(const CatalogNode &node);
QString normalizeRenameKey(DatabaseKind driver, const QString &name);
bool supportsObjectBatchRename(DatabaseKind driver, const CatalogNode &node);
bool supportsTableDesignRename(DatabaseKind driver, const CatalogNode &node);
QString tableDesignRenameSql(const ConnectionProfile &profile,
                             const CatalogNode &beforeNode,
                             const QString &newTableName);
void verifyTableDesignRenameTargetAvailable(Database &db,
                                            const ConnectionProfile &profile,
                                            const CatalogNode &beforeNode,
                                            const CatalogNode &afterNode,
                                            const Cancellation &cancel);

BatchRenamePlan planBatchObjectRename(const ConnectionProfile &profile,
                                      const QVector<CatalogNode> &nodes,
                                      const QStringList &targetNames,
                                      const QStringList &existingSiblingNames = {});

BatchRenameResult executeBatchObjectRename(Database &db,
                                           const ConnectionProfile &profile,
                                           const BatchRenamePlan &plan,
                                           const Cancellation &cancel = cancellation(),
                                           const TaskProgressCallback &progress = {});

BatchRenameResult executeBatchObjectRename(const ConnectionProfile &profile,
                                           const BatchRenamePlan &plan,
                                           const Cancellation &cancel,
                                           const TaskProgressCallback &progress = {});

} // namespace quesail
