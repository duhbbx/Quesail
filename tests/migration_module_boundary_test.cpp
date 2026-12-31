// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include <QtTest>

#include "quesail/data_transfer.hpp"
#include "quesail/migration_assessment.hpp"
#include "quesail/migration_runtime.hpp"
#include "quesail/worker_migration_hooks.hpp"

using namespace quesail;

class MigrationModuleBoundaryTest final : public QObject {
    Q_OBJECT

private slots:
    void hooksStartUnsetAndActivateAfterInstall() {
        // Reset first to confirm core defaults are cleanly empty/safe.
        registerWorkerMigrationRpcHook({});
        registerDataTransferMigrationHooks({});
        QVERIFY(!workerMigrationRpcHook().isFastLane);
        QVERIFY(!workerMigrationRpcHook().isQueryLane);
        QVERIFY(!workerMigrationRpcHook().dispatch);
        QVERIFY(!dataTransferMigrationHooks().reconcileColumnTypeAndDefault);
        QVERIFY(!dataTransferMigrationHooks().evaluateAndRewriteIndex);

        installMigrationRuntimeHooks();
        const auto rpc = workerMigrationRpcHook();
        QVERIFY(rpc.isFastLane != nullptr);
        QVERIFY(rpc.isQueryLane != nullptr);
        QVERIFY(rpc.dispatch != nullptr);
        QVERIFY(rpc.isFastLane(QStringLiteral("worker.migration_assess")) ||
                rpc.isQueryLane(QStringLiteral("worker.migration_assess")));

        const auto transfer = dataTransferMigrationHooks();
        QVERIFY(transfer.reconcileColumnTypeAndDefault != nullptr);
        QVERIFY(transfer.evaluateAndRewriteIndex != nullptr);
        QVERIFY(transfer.rewriteRenamedIndexKeys != nullptr);

        // Verify reconcileColumnTypeAndDefault hook runs safely across dialects
        TableColumn col;
        col.name = QStringLiteral("created_at");
        col.type = QStringLiteral("TIMESTAMP");
        col.defaultExpression = QStringLiteral("CURRENT_TIMESTAMP");
        QStringList warnings;
        transfer.reconcileColumnTypeAndDefault(col,
                                               DatabaseKind::MySQL,
                                               DatabaseKind::PostgreSQL,
                                               QStringLiteral("events.created_at"),
                                               warnings);
        QVERIFY(!col.type.isEmpty());

        // Verify evaluateAndRewriteIndex hook produces index migration metadata
        TableObject idx;
        idx.kind = TableObjectKind::Index;
        idx.name = QStringLiteral("idx_events_created");
        idx.columns = QStringList{QStringLiteral("created_at")};
        QVector<TableColumn> targetCols;
        targetCols.append(col);
        QStringList idxWarnings;
        transfer.evaluateAndRewriteIndex(idx,
                                         DatabaseKind::MySQL,
                                         DatabaseKind::PostgreSQL,
                                         targetCols,
                                         QStringLiteral("events"),
                                         idxWarnings);
        QVERIFY(!idx.expression.isEmpty() || !idx.migrationIssue.isEmpty());
    }

    void migrationAssessmentWorksDirectlyFromTarget() {
        QCOMPARE(migrationObjectKindKey(MigrationObjectKind::Table), QStringLiteral("table"));
        QCOMPARE(migrationObjectKindKey(MigrationObjectKind::View), QStringLiteral("view"));
        QCOMPARE(migrationObjectKindKey(MigrationObjectKind::Index), QStringLiteral("index"));
    }
};

QTEST_MAIN(MigrationModuleBoundaryTest)
#include "migration_module_boundary_test.moc"
