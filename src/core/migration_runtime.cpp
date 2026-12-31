// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/migration_runtime.hpp"

#include "migration_dialect_caps.hpp"
#include "quesail/data_transfer.hpp"
#include "quesail/i18n.hpp"
#include "quesail/migration_ir.hpp"
#include "quesail/worker_migration_hooks.hpp"
#include "worker_migration_rpc.hpp"

namespace quesail {
namespace {

void reconcileColumnHook(TableColumn &col,
                         DatabaseKind sourceKind,
                         DatabaseKind targetKind,
                         const QString &columnLabel,
                         QStringList &warnings) {
    migration_caps::reconcileColumnTypeAndDefaultForTarget(
        col, sourceKind, targetKind, columnLabel, warnings);
}

void evaluateAndRewriteIndexHook(TableObject &obj,
                                 DatabaseKind sourceKind,
                                 DatabaseKind targetKind,
                                 const QVector<TableColumn> &targetColumns,
                                 const QString &tableName,
                                 QStringList &warnings) {
    const auto decision = evaluateIndexMigration(obj, sourceKind, targetKind, targetColumns);
    obj.migrationIssue = decision.reason;
    if (decision.disposition == ConversionDisposition::Equivalent) {
        obj.expression = renderIndexKeysFromIr(decision.ir.keyColumns, targetKind);
        obj.columns.clear();
        for (const auto &key : decision.ir.keyColumns)
            obj.columns.append(key.column);
        if (decision.ir.storageKind == IndexStorageType::BTree && !decision.ir.clustered)
            obj.method.clear();
    } else {
        warnings << quesail::trText(QStringLiteral("表 %1 的索引 %2（%3）：%4"))
                        .arg(tableName, obj.name,
                             conversionDispositionLabel(decision.disposition), decision.reason);
    }
}

bool rewriteRenamedIndexKeysHook(TableObject &tobj,
                                 DatabaseKind targetKind,
                                 const QHash<QString, QString> &renamedIndexColumns) {
    if (renamedIndexColumns.isEmpty())
        return false;
    auto keys = parseIndexKeysToIr(tobj, targetKind);
    if (!keys)
        return false;
    tobj.columns.clear();
    for (auto &key : *keys) {
        key.column = renamedIndexColumns.value(key.column.toCaseFolded(), key.column);
        tobj.columns.append(key.column);
    }
    tobj.expression = renderIndexKeysFromIr(*keys, targetKind);
    return true;
}

} // namespace

void installMigrationRuntimeHooks() {
    WorkerMigrationRpcHook rpcHook;
    rpcHook.isFastLane = &isMigrationFastLaneMethod;
    rpcHook.isQueryLane = &isMigrationQueryLaneMethod;
    rpcHook.dispatch = &dispatchMigrationWorkerRpc;
    registerWorkerMigrationRpcHook(rpcHook);

    DataTransferMigrationHooks transferHooks;
    transferHooks.reconcileColumnTypeAndDefault = &reconcileColumnHook;
    transferHooks.evaluateAndRewriteIndex = &evaluateAndRewriteIndexHook;
    transferHooks.rewriteRenamedIndexKeys = &rewriteRenamedIndexKeysHook;
    registerDataTransferMigrationHooks(transferHooks);
}

} // namespace quesail
