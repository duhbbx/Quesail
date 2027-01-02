// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/compare_runtime.hpp"
#include "quesail/database.hpp"
#include "quesail/database_storage_usage.hpp"
#include "quesail/datagen_runtime.hpp"
#include "quesail/migration_assessment.hpp"
#include "quesail/migration_engine.hpp"
#include "quesail/migration_rollback.hpp"
#include "quesail/migration_runtime.hpp"

#include <QScopeGuard>
#include <QTest>
#include <QUuid>
#include <optional>
#include <stdexcept>

using namespace quesail;

namespace {

QString uniqueTag() {
    return QUuid::createUuid().toString(QUuid::Id128).left(8).toLower();
}

QueryLimits liveLimits() {
    QueryLimits lim;
    lim.maxRows = 200;
    lim.maxBytes = 4 * 1024 * 1024;
    lim.maxCellBytes = 65536;
    return lim;
}

std::optional<ConnectionProfile> loadEnvProfile(const char *prefix,
                                                DatabaseKind kind,
                                                const QString &defaultUser,
                                                const QString &defaultDb) {
    bool ok = false;
    const QByteArray portVar = QByteArray(prefix) + "_PORT";
    const int port = qEnvironmentVariableIntValue(portVar.constData(), &ok);
    if (!ok || port <= 0)
        return std::nullopt;
    ConnectionProfile p;
    p.id = QStringLiteral("live-sx-%1").arg(QString::fromLatin1(prefix).toLower());
    p.name = QStringLiteral("Live Storage/XMig %1").arg(databaseKindKey(kind));
    p.driver = kind;
    p.host = qEnvironmentVariable((QByteArray(prefix) + "_HOST").constData(), QStringLiteral("127.0.0.1"));
    p.port = port;
    p.user = qEnvironmentVariable((QByteArray(prefix) + "_USER").constData(), defaultUser);
    p.password = qEnvironmentVariable((QByteArray(prefix) + "_PASSWORD").constData());
    p.database = qEnvironmentVariable((QByteArray(prefix) + "_DB").constData(), defaultDb);
    p.jdbcDriverJar = qEnvironmentVariable((QByteArray(prefix) + "_JAR").constData());
    p.tls = qEnvironmentVariableIntValue((QByteArray(prefix) + "_TLS").constData()) == 1;
    p.credentialSource = p.password.isEmpty() ? CredentialSource::Passwordless : CredentialSource::Prompt;
    p.secretsLoaded = true;
    p.advanced.connectTimeout = 12;
    p.advanced.readTimeout = 30;
    p.advanced.writeTimeout = 30;
    return p;
}

void execBestEffort(Database &db, const QString &sql, const Cancellation &cancel) {
    try {
        (void)db.execute(sql, liveLimits(), cancel);
    } catch (const std::exception &) {
    }
}

void execMustSucceed(Database &db, const QString &sql, const Cancellation &cancel, const QString &label = {}) {
    const auto res = db.execute(sql, liveLimits(), cancel);
    if (!res.error.isEmpty()) {
        const QString msg = QStringLiteral("%1 failed: %2 | SQL: %3")
                                .arg(label.isEmpty() ? QStringLiteral("SQL") : label, res.error, sql);
        throw std::runtime_error(msg.toStdString());
    }
}

bool selectFails(Database &db, const QString &sql, const Cancellation &cancel) {
    try {
        const auto res = db.execute(sql, liveLimits(), cancel);
        return !res.error.isEmpty();
    } catch (const std::exception &) {
        return true;
    }
}

void runGoOClosedLoop(const ConnectionProfile &oracleSrc,
                      const ConnectionProfile &target,
                      const QString &srcTable,
                      const QString &targetSchema,
                      const QString &sampleUtf8Title,
                      bool dropTargetSchemaCascade,
                      const QString &targetDropPrefix) {
    const Cancellation cancel = cancellation();
    auto srcDb = connectDatabase(oracleSrc);
    auto dstDb = connectDatabase(target);
    QVERIFY2(srcDb && srcDb->healthy(), "Oracle source connect unhealthy");
    QVERIFY2(dstDb && dstDb->healthy(), "Target connect unhealthy");

    const QString srcSchema = oracleSrc.user.trimmed().toUpper();
    const QString qSrcTbl = QStringLiteral("\"%1\".\"%2\"").arg(srcSchema, srcTable);
    const QString qDstTbl = QStringLiteral("%1\"%2\"").arg(targetDropPrefix, srcTable);

    const auto cleanup = qScopeGuard([&] {
        execBestEffort(*srcDb, QStringLiteral("DROP TABLE %1 PURGE").arg(qSrcTbl), cancel);
        if (dropTargetSchemaCascade) {
            execBestEffort(*dstDb, QStringLiteral("DROP SCHEMA IF EXISTS \"%1\" CASCADE").arg(targetSchema), cancel);
        } else {
            execBestEffort(*dstDb, QStringLiteral("DROP TABLE IF EXISTS %1").arg(qDstTbl), cancel);
            execBestEffort(*dstDb, QStringLiteral("DROP SCHEMA \"%1\" CASCADE").arg(targetSchema), cancel);
        }
    });

    execMustSucceed(*srcDb,
                    QStringLiteral("CREATE TABLE %1 (ID NUMBER PRIMARY KEY, TITLE VARCHAR2(64) NOT NULL, AMOUNT NUMBER(12,2))")
                        .arg(qSrcTbl),
                    cancel, QStringLiteral("CREATE Oracle source"));
    execMustSucceed(*srcDb,
                    QStringLiteral("INSERT INTO %1 (ID, TITLE, AMOUNT) VALUES (1, '%2', 12.50)")
                        .arg(qSrcTbl, sampleUtf8Title),
                    cancel, QStringLiteral("INSERT row 1"));
    execMustSucceed(*srcDb,
                    QStringLiteral("INSERT INTO %1 (ID, TITLE, AMOUNT) VALUES (2, 'alpha', 25.00)").arg(qSrcTbl),
                    cancel, QStringLiteral("INSERT row 2"));
    execMustSucceed(*srcDb,
                    QStringLiteral("INSERT INTO %1 (ID, TITLE, AMOUNT) VALUES (3, 'beta', 99.75)").arg(qSrcTbl),
                    cancel, QStringLiteral("INSERT row 3"));
    execMustSucceed(*srcDb, QStringLiteral("COMMIT"), cancel, QStringLiteral("COMMIT"));

    // 1. Source/Target portrait & PreCheck (0 Blockers)
    const auto srcPortrait = collectSourcePortrait(oracleSrc, QStringList{srcSchema}, target.driver, cancel);
    QVERIFY2(srcPortrait.objectCounts.value(MigrationObjectKind::Table) > 0, "Oracle source portrait missing tables");
    const auto dstPortrait = collectTargetPortrait(target, targetSchema, &srcPortrait, 1.3, cancel);
    Q_UNUSED(dstPortrait);
    const auto checks = runMigrationPreChecks(oracleSrc, QStringList{srcSchema},
                                              target, targetSchema, &srcPortrait, true, cancel);
    for (int i = 0; i < int(checks.size()); ++i) {
        QVERIFY2(checks.at(i).severity != PreCheckSeverity::Blocker,
                 qPrintable(QStringLiteral("PreCheck blocker [%1]: %2").arg(checks.at(i).title, checks.at(i).summary)));
    }

    // 2. Plan & filter strictly to the single isolated table
    auto plan = planMigrationTask(oracleSrc, QStringList{srcSchema},
                                  target, targetSchema,
                                  ObjectSelectionMode::AllLive,
                                  ObjectConflictPolicy::Overwrite,
                                  DataConflictPolicy::TruncateAndInsert,
                                  cancel);
    int selectedCount = 0;
    QString targetTableName = srcTable;
    for (int i = 0; i < int(plan.objects.size()); ++i) {
        auto &obj = plan.objects[i];
        const bool match = (obj.kind == MigrationObjectKind::Table &&
                            obj.name.compare(srcTable, Qt::CaseInsensitive) == 0);
        obj.selected = match;
        obj.migrateData = match;
        if (match) {
            ++selectedCount;
            if (!obj.targetName.trimmed().isEmpty())
                targetTableName = obj.targetName.trimmed();
        }
    }
    QCOMPARE(selectedCount, 1);

    // 3. Migrate
    MigrationExecutionOptions opts;
    opts.batchSize = 100;
    opts.workerThreads = 1;
    opts.autoCreateTargetSchema = true;
    opts.continueOnError = false;
    const auto report = runMigrationTask(oracleSrc, target, plan, opts, nullptr, cancel);
    QVERIFY2(!report.cancelled, "Migration unexpectedly cancelled");
    QString firstErr = report.errors.isEmpty() ? QString{} : report.errors.first().rawMessage;
    int failedCount = 0;
    for (int i = 0; i < int(report.objects.size()); ++i) {
        if (report.objects.at(i).status == QStringLiteral("failed")) {
            ++failedCount;
            if (firstErr.isEmpty())
                firstErr = report.objects.at(i).errorSummary;
        }
    }
    QVERIFY2(failedCount == 0, qPrintable(QStringLiteral("Migration failed (%1): %2").arg(failedCount).arg(firstErr)));
    QVERIFY2(report.totalMigratedRows >= 3,
             qPrintable(QStringLiteral("Expected >=3 migrated rows, got %1").arg(report.totalMigratedRows)));

    // 4. Post-migration verification
    const auto verify = runPostMigrationVerification(oracleSrc, target, plan, 10, cancel);
    bool verifiedTargetRows = false;
    for (int i = 0; i < int(verify.rowCounts.size()); ++i) {
        const auto &rc = verify.rowCounts.at(i);
        if (rc.tableName.compare(targetTableName, Qt::CaseInsensitive) == 0 && rc.targetRows == 3) {
            verifiedTargetRows = true;
            break;
        }
    }
    QVERIFY2(verifiedTargetRows, qPrintable(QStringLiteral("Expected verified targetRows == 3 for %1").arg(targetTableName)));

    // 5. One-click rollback
    auto rbPlan = buildMigrationRollbackPlan(target, plan, report);
    QVERIFY2(!rbPlan.items.isEmpty(), "Expected non-empty rollback plan");
    const auto rbReport = executeMigrationRollback(target, rbPlan, cancel);
    QVERIFY2(rbReport.succeeded, qPrintable(rbReport.summary));
    const QString verifyDroppedSql = QStringLiteral("SELECT COUNT(*) FROM \"%1\".\"%2\"")
                                         .arg(targetSchema, targetTableName);
    QVERIFY2(selectFails(*dstDb, verifyDroppedSql, cancel),
             qPrintable(QStringLiteral("Migrated table still readable after rollback: %1").arg(verifyDroppedSql)));
}

} // namespace

class LiveStorageXmigTest final : public QObject {
    Q_OBJECT

private slots:
    void initTestCase() {
        installMigrationRuntimeHooks();
        installCompareRuntimeHooks();
        installDatagenRuntimeHooks();
    }

    void contractStorageAndRollbackAvailable() {
        QVERIFY(supportsDatabaseStorageUsage(DatabaseKind::Oracle));
        QVERIFY(supportsDatabaseStorageUsage(DatabaseKind::OpenGauss));
        QVERIFY(supportsDatabaseStorageUsage(DatabaseKind::Dameng));
        QVERIFY(supportsDatabaseStorageUsage(DatabaseKind::MySQL));
        QVERIFY(supportsDatabaseStorageUsage(DatabaseKind::PostgreSQL));
        QVERIFY(supportsDatabaseStorageUsage(DatabaseKind::SQLServer));
    }

    void storage01Oracle() {
        const auto pOpt = loadEnvProfile("QUESAIL_LIVE_ORACLE", DatabaseKind::Oracle,
                                         QStringLiteral("quesail"), QStringLiteral("FREEPDB1"));
        if (!pOpt.has_value())
            QSKIP("QUESAIL_LIVE_ORACLE_PORT not set");
        const auto snap = collectDatabaseStorageUsage(*pOpt, {}, {}, false, cancellation());
        QVERIFY2(snap.error.isEmpty(), qPrintable(snap.error));
        QVERIFY2(snap.memoryUsedBytes > 0, "Expected Oracle memoryUsedBytes > 0");
        QVERIFY2(snap.memoryLimitBytes > snap.memoryUsedBytes,
                 qPrintable(QStringLiteral("Expected Oracle limit (%1) > used (%2)")
                                .arg(snap.memoryLimitBytes).arg(snap.memoryUsedBytes)));
        QVERIFY2(snap.memoryUsagePercent > 0.0 && snap.memoryUsagePercent < 90.0,
                 qPrintable(QStringLiteral("Unexpected Oracle memoryUsagePercent=%1").arg(snap.memoryUsagePercent)));
        const auto eval = evaluateStorageAlert(snap, StorageAlertPolicy{});
        QVERIFY2(eval.severity != StorageAlertSeverity::Critical,
                 qPrintable(eval.headline + QStringLiteral(" — ") + eval.detail));
        for (int i = 0; i < int(snap.tables.size()); ++i) {
            const QString owner = snap.tables.at(i).schema.toUpper();
            QVERIFY2(owner != QLatin1String("AUDSYS") && owner != QLatin1String("VECSYS"),
                     qPrintable(QStringLiteral("Internal Oracle schema leaked into top tables: %1.%2")
                                    .arg(owner, snap.tables.at(i).name)));
        }
    }

    void storage02OpenGauss() {
        const auto pOpt = loadEnvProfile("QUESAIL_LIVE_OPENGAUSS", DatabaseKind::OpenGauss,
                                         QStringLiteral("gaussdb"), QStringLiteral("postgres"));
        if (!pOpt.has_value())
            QSKIP("QUESAIL_LIVE_OPENGAUSS_PORT not set");
        const auto snap = collectDatabaseStorageUsage(*pOpt, {}, {}, false, cancellation());
        QVERIFY2(snap.error.isEmpty(), qPrintable(snap.error));
        QVERIFY2(snap.totalBytes > 0, "Expected openGauss totalBytes > 0");
        QVERIFY2(!snap.databases.isEmpty(), "Expected openGauss databases breakdown non-empty");
        const auto eval = evaluateStorageAlert(snap, StorageAlertPolicy{});
        QVERIFY2(eval.severity != StorageAlertSeverity::Critical,
                 qPrintable(eval.headline + QStringLiteral(" — ") + eval.detail));
    }

    void storage03Dameng() {
        const auto pOpt = loadEnvProfile("QUESAIL_LIVE_DAMENG", DatabaseKind::Dameng,
                                         QStringLiteral("SYSDBA"), QString{});
        if (!pOpt.has_value())
            QSKIP("QUESAIL_LIVE_DAMENG_PORT not set");
        const auto snap = collectDatabaseStorageUsage(*pOpt, {}, {}, false, cancellation());
        QVERIFY2(snap.error.isEmpty(), qPrintable(snap.error));
        QVERIFY2(snap.totalBytes > 0, "Expected Dameng totalBytes > 0");
        QVERIFY2(snap.memoryLimitBytes > 0, "Expected Dameng memoryLimitBytes > 0");
        QVERIFY2(snap.memoryUsagePercent < 95.0,
                 qPrintable(QStringLiteral("Unexpected Dameng memoryUsagePercent=%1").arg(snap.memoryUsagePercent)));
        const auto eval = evaluateStorageAlert(snap, StorageAlertPolicy{});
        QVERIFY2(eval.severity != StorageAlertSeverity::Critical,
                 qPrintable(eval.headline + QStringLiteral(" — ") + eval.detail));
    }

    void storage04CoreEngines() {
        int checked = 0;
        const struct {
            const char *prefix;
            DatabaseKind kind;
            const char *user;
            const char *db;
        } kCores[] = {
            {"QUESAIL_LIVE_MYSQL", DatabaseKind::MySQL, "root", "mysql"},
            {"QUESAIL_LIVE_PG", DatabaseKind::PostgreSQL, "postgres", "postgres"},
            {"QUESAIL_LIVE_SQLSERVER", DatabaseKind::SQLServer, "sa", "master"},
        };
        for (int i = 0; i < 3; ++i) {
            const auto pOpt = loadEnvProfile(kCores[i].prefix, kCores[i].kind,
                                             QString::fromLatin1(kCores[i].user),
                                             QString::fromLatin1(kCores[i].db));
            if (!pOpt.has_value())
                continue;
            ++checked;
            const auto snap = collectDatabaseStorageUsage(*pOpt, {}, {}, false, cancellation());
            QVERIFY2(snap.error.isEmpty(), qPrintable(QStringLiteral("%1: %2").arg(databaseKindKey(kCores[i].kind), snap.error)));
            QVERIFY2(snap.totalBytes >= 0, "Expected non-negative totalBytes");
            const auto eval = evaluateStorageAlert(snap, StorageAlertPolicy{});
            QVERIFY2(eval.severity != StorageAlertSeverity::Critical,
                     qPrintable(eval.headline + QStringLiteral(" — ") + eval.detail));
        }
        if (checked == 0)
            QSKIP("No MySQL/PG/SQLServer live ports set");
    }

    void xmig01OracleToOpenGauss() {
        const auto oraOpt = loadEnvProfile("QUESAIL_LIVE_ORACLE", DatabaseKind::Oracle,
                                           QStringLiteral("quesail"), QStringLiteral("FREEPDB1"));
        const auto ogOpt = loadEnvProfile("QUESAIL_LIVE_OPENGAUSS", DatabaseKind::OpenGauss,
                                          QStringLiteral("gaussdb"), QStringLiteral("postgres"));
        if (!oraOpt.has_value() || !ogOpt.has_value())
            QSKIP("QUESAIL_LIVE_ORACLE_PORT or QUESAIL_LIVE_OPENGAUSS_PORT not set");
        const QString tag = uniqueTag();
        const QString srcTable = QStringLiteral("Q_XMIG_OG_") + tag.toUpper();
        const QString dstSchema = QStringLiteral("q_xmig_og_") + tag;
        try {
            runGoOClosedLoop(*oraOpt, *ogOpt, srcTable, dstSchema,
                            QStringLiteral("去O迁移测试"), true,
                            QStringLiteral("\"%1\".").arg(dstSchema));
        } catch (const std::exception &ex) {
            QFAIL(ex.what());
        }
    }

    void xmig02OracleToDameng() {
        const auto oraOpt = loadEnvProfile("QUESAIL_LIVE_ORACLE", DatabaseKind::Oracle,
                                           QStringLiteral("quesail"), QStringLiteral("FREEPDB1"));
        const auto dmOpt = loadEnvProfile("QUESAIL_LIVE_DAMENG", DatabaseKind::Dameng,
                                          QStringLiteral("SYSDBA"), QString{});
        if (!oraOpt.has_value() || !dmOpt.has_value())
            QSKIP("QUESAIL_LIVE_ORACLE_PORT or QUESAIL_LIVE_DAMENG_PORT not set");
        const QString tag = uniqueTag().toUpper();
        const QString srcTable = QStringLiteral("Q_XMIG_DM_") + tag;
        const QString dstSchema = QStringLiteral("Q_XMIG_DM_") + tag;
        try {
            runGoOClosedLoop(*oraOpt, *dmOpt, srcTable, dstSchema,
                            QStringLiteral("达梦迁移测试"), false,
                            QStringLiteral("\"%1\".").arg(dstSchema));
        } catch (const std::exception &ex) {
            QFAIL(ex.what());
        }
    }
};

QTEST_GUILESS_MAIN(LiveStorageXmigTest)
#include "live_storage_xmig_test.moc"
