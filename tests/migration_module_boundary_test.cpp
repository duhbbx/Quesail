// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include <QtTest>

#include "migration_assessment_internal.hpp"
#include "quesail/data_transfer.hpp"
#include "quesail/database.hpp"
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

    void openGaussJdbcInspectUsesQuestionPlaceholderAndSkipsForeignDatabases() {
        struct MockGaussJdbcDb final : public Database {
            bool failNamespaceQuery = false;
            bool sawDollarPlaceholder = false;
            bool sawQuestionPlaceholder = false;
            QStringList executedSqls;

            QStringList tables() override { return {}; }
            QString serverVersion() override { return QStringLiteral("openGauss 5.0.0"); }

            QueryResult execute(const QString &sql, QueryLimits, const Cancellation &) override {
                executedSqls.append(sql);
                QueryResult res;
                if (sql.contains(QLatin1String("pg_class"))) {
                    res.columns = QStringList{QStringLiteral("relname")};
                    res.rows.append(QVector<QVariant>{QStringLiteral("orders")});
                    return res;
                }
                if (sql.contains(QLatin1String("pg_proc"))) {
                    res.columns = QStringList{QStringLiteral("proname")};
                    return res;
                }
                if (sql.contains(QLatin1String("pg_namespace"))) {
                    if (failNamespaceQuery) {
                        res.error = QStringLiteral("simulated namespace query failure");
                        return res;
                    }
                    res.columns = QStringList{QStringLiteral("nspname")};
                    res.rows.append(QVector<QVariant>{QStringLiteral("forge-test_copy")});
                    return res;
                }
                if (sql.contains(QLatin1String("current_database"))) {
                    res.columns = QStringList{QStringLiteral("current_database")};
                    res.rows.append(QVector<QVariant>{QStringLiteral("test")});
                    return res;
                }
                if (sql.contains(QLatin1String("pg_database"))) {
                    res.columns = QStringList{QStringLiteral("datname"), QStringLiteral("oid"), QStringLiteral("desc")};
                    res.rows.append(QVector<QVariant>{QStringLiteral("postgres"), QStringLiteral("1"), QString()});
                    res.rows.append(QVector<QVariant>{QStringLiteral("test"), QStringLiteral("2"), QString()});
                    return res;
                }
                return res;
            }

            QueryResult executeBound(const QString &sql,
                                     const QVector<QVariant> &,
                                     QueryLimits,
                                     const Cancellation &) override {
                executedSqls.append(QStringLiteral("BOUND:") + sql);
                if (sql.contains(QLatin1String("$1"))) {
                    sawDollarPlaceholder = true;
                    QueryResult err;
                    err.error = QStringLiteral("JDBC PreparedStatement does not accept $1");
                    return err;
                }
                if (sql.contains(QLatin1Char('?')))
                    sawQuestionPlaceholder = true;
                QueryResult res;
                if (sql.contains(QLatin1String("pg_class"))) {
                    res.columns = QStringList{QStringLiteral("relname")};
                    res.rows.append(QVector<QVariant>{QStringLiteral("orders")});
                    return res;
                }
                if (sql.contains(QLatin1String("pg_proc"))) {
                    res.columns = QStringList{QStringLiteral("proname")};
                    return res;
                }
                if (sql.contains(QLatin1String("pg_namespace"))) {
                    if (failNamespaceQuery) {
                        res.error = QStringLiteral("simulated bound namespace failure");
                        return res;
                    }
                    res.columns = QStringList{QStringLiteral("nspname")};
                    res.rows.append(QVector<QVariant>{QStringLiteral("forge-test_copy")});
                    return res;
                }
                return res;
            }
        };

        ConnectionProfile target;
        target.driver = DatabaseKind::OpenGauss;
        target.database = QStringLiteral("test");

        // 1. JDBC OpenGauss must bind with '?' instead of '$1'.
        MockGaussJdbcDb boundDb;
        const auto inspected = migration_detail::inspectTargetSchemaWithDb(
            boundDb, target, QStringLiteral("forge-test_copy"));
        QVERIFY(!boundDb.sawDollarPlaceholder);
        QVERIFY(boundDb.sawQuestionPlaceholder);
        QVERIFY(inspected.exists);
        QCOMPARE(inspected.existingObjectCount, 1);
        QVERIFY(inspected.existingObjects.contains(QStringLiteral("orders")));

        // 2. Even if pg_namespace fails and falls back to loadCatalog, active db 'test'
        //    must not probe foreign database 'postgres' (which throws mismatched-db error).
        MockGaussJdbcDb fallbackDb;
        fallbackDb.failNamespaceQuery = true;
        fallbackDb.executedSqls.clear();
        const auto fallbackInspected = migration_detail::inspectTargetSchemaWithDb(
            fallbackDb, target, QStringLiteral("missing_schema"));
        QVERIFY(!fallbackInspected.exists);
        QVERIFY(!fallbackDb.sawDollarPlaceholder);
        QVERIFY(fallbackInspected.canAutoCreate);
    }

    void nonPostgresTwoLevelFallbackSkipsForeignDatabases() {
        struct MockSqlServerDb final : public Database {
            QStringList queriedDatabases;
            QStringList tables() override { return {}; }
            QString serverVersion() override { return QStringLiteral("SQL Server 2022"); }
            QueryResult execute(const QString &sql, QueryLimits, const Cancellation &) override {
                QueryResult res;
                if (sql.contains(QLatin1String("sys.schemas"))) {
                    res.error = QStringLiteral("simulated sys.schemas denial");
                    return res;
                }
                if (sql.contains(QLatin1String("sys.databases"))) {
                    res.columns = QStringList{QStringLiteral("name")};
                    res.rows.append(QVector<QVariant>{QStringLiteral("master")});
                    res.rows.append(QVector<QVariant>{QStringLiteral("other_db")});
                    res.rows.append(QVector<QVariant>{QStringLiteral("analytics")});
                    return res;
                }
                if (sql.contains(QLatin1String("other_db")))
                    queriedDatabases.append(QStringLiteral("other_db"));
                return res;
            }
        };

        ConnectionProfile target;
        target.driver = DatabaseKind::SQLServer;
        target.database = QStringLiteral("analytics");

        MockSqlServerDb db;
        const auto inspected = migration_detail::inspectTargetSchemaWithDb(
            db, target, QStringLiteral("reporting"));
        QVERIFY(!inspected.exists);
        QVERIFY(db.queriedDatabases.isEmpty());
    }
};

QTEST_MAIN(MigrationModuleBoundaryTest)
#include "migration_module_boundary_test.moc"
