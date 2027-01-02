// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/database.hpp"
#include "quesail/database_storage_usage.hpp"
#include "quesail/local_store.hpp"

#include <QDateTime>
#include <QFile>
#include <QTemporaryDir>
#include <QtTest>

using namespace quesail;

namespace quesail::detail {
void collectOracleFamilyMemory(Database &db,
                               DatabaseKind driver,
                               const Cancellation &cancel,
                               DatabaseStorageSnapshot &snap);
} // namespace quesail::detail

class DatabaseStorageUsageTest final : public QObject {
    Q_OBJECT

private slots:
    void supportsAndFormattingAndPolicyRoundtrip() {
        QVERIFY(supportsDatabaseStorageUsage(DatabaseKind::MySQL));
        QVERIFY(supportsDatabaseStorageUsage(DatabaseKind::PostgreSQL));
        QVERIFY(supportsDatabaseStorageUsage(DatabaseKind::OpenGauss));
        QVERIFY(supportsDatabaseStorageUsage(DatabaseKind::Oracle));
        QVERIFY(supportsDatabaseStorageUsage(DatabaseKind::Dameng));
        QVERIFY(supportsDatabaseStorageUsage(DatabaseKind::SQLServer));
        QVERIFY(supportsDatabaseStorageUsage(DatabaseKind::ClickHouse));
        QVERIFY(supportsDatabaseStorageUsage(DatabaseKind::Redis));
        QVERIFY(supportsDatabaseStorageUsage(DatabaseKind::AliyunTair));
        QVERIFY(supportsDatabaseStorageUsage(DatabaseKind::SQLite));
        QVERIFY(!supportsDatabaseStorageUsage(DatabaseKind::Ssh));

        QCOMPARE(formatUsageBytes(512), QStringLiteral("512 B"));
        QCOMPARE(formatUsageBytes(2048), QStringLiteral("2.0 KB"));
        QCOMPARE(formatUsageBytes(5LL * 1024 * 1024), QStringLiteral("5.0 MB"));
        QCOMPARE(formatUsageBytes(2LL * 1024 * 1024 * 1024), QStringLiteral("2.00 GB"));

        StorageAlertPolicy p;
        p.enabled = true;
        p.autoProbeOnConnect = false;
        p.probeProductionConnections = true;
        p.periodicProbeMinutes = 60;
        p.warnTotalGiB = 50;
        p.criticalTotalGiB = 200;
        p.warnUsagePercent = 75;
        p.criticalUsagePercent = 92;
        p.warnMemoryPercent = 72;
        p.criticalMemoryPercent = 88;
        p.spikeDeltaGiB = 10;
        p.spikeDeltaPercent = 25;
        p.cooldownHours = 12;

        const auto round = storageAlertPolicyFromJson(storageAlertPolicyToJson(p));
        QCOMPARE(round.enabled, p.enabled);
        QCOMPARE(round.autoProbeOnConnect, p.autoProbeOnConnect);
        QCOMPARE(round.probeProductionConnections, p.probeProductionConnections);
        QCOMPARE(round.periodicProbeMinutes, 60);
        QCOMPARE(round.warnTotalGiB, qint64(50));
        QCOMPARE(round.criticalTotalGiB, qint64(200));
        QCOMPARE(round.warnUsagePercent, 75);
        QCOMPARE(round.criticalUsagePercent, 92);
        QCOMPARE(round.warnMemoryPercent, 72);
        QCOMPARE(round.criticalMemoryPercent, 88);
        QCOMPARE(round.spikeDeltaGiB, qint64(10));
        QCOMPARE(round.spikeDeltaPercent, 25);
        QCOMPARE(round.cooldownHours, 12);
    }

    void alertEvaluationAndHistoryCooldown() {
        const qint64 GiB = 1024LL * 1024 * 1024;
        StorageAlertPolicy policy;
        DatabaseStorageSnapshot snap;
        snap.profileId = QStringLiteral("p1");
        snap.profileName = QStringLiteral("prod-mysql");
        snap.capturedAtMs = QDateTime::currentMSecsSinceEpoch();
        snap.totalBytes = 10 * GiB;
        QCOMPARE(evaluateStorageAlert(snap, policy).severity, StorageAlertSeverity::Normal);

        // Total warn & critical
        snap.totalBytes = 120 * GiB;
        QCOMPARE(evaluateStorageAlert(snap, policy).severity, StorageAlertSeverity::Warning);
        snap.totalBytes = 420 * GiB;
        const auto critEval = evaluateStorageAlert(snap, policy);
        QCOMPARE(critEval.severity, StorageAlertSeverity::Critical);
        QVERIFY(!critEval.headline.isEmpty());
        QVERIFY(!critEval.detail.isEmpty());

        // Tablespace usage % trigger
        snap.totalBytes = 20 * GiB;
        snap.maxUsagePercent = 85.0;
        snap.maxUsageLabel = QStringLiteral("USERS");
        QCOMPARE(evaluateStorageAlert(snap, policy).severity, StorageAlertSeverity::Warning);
        snap.maxUsagePercent = 95.0;
        QCOMPARE(evaluateStorageAlert(snap, policy).severity, StorageAlertSeverity::Critical);

        // Memory usage % trigger
        snap.maxUsagePercent = -1.0;
        snap.totalBytes = 10 * GiB;
        snap.memoryLabel = QStringLiteral("InnoDB Buffer Pool");
        snap.memoryUsagePercent = 85.0;
        QCOMPARE(evaluateStorageAlert(snap, policy).severity, StorageAlertSeverity::Warning);
        snap.memoryUsagePercent = 94.0;
        QCOMPARE(evaluateStorageAlert(snap, policy).severity, StorageAlertSeverity::Critical);
        snap.memoryUsagePercent = -1.0;

        // 24h spike trigger
        snap.maxUsagePercent = -1.0;
        snap.totalBytes = 60 * GiB;
        snap.previousCapturedAtMs = snap.capturedAtMs - 12LL * 3600 * 1000;
        snap.deltaBytes = 25 * GiB;
        snap.deltaPercent = 71.4;
        QCOMPARE(evaluateStorageAlert(snap, policy).severity, StorageAlertSeverity::Warning);

        // History persistence & mute cooldown
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString storePath = dir.filePath(QStringLiteral("quesail.sqlite"));
        DatabaseStorageSnapshot s1;
        s1.profileId = QStringLiteral("p1");
        s1.profileName = QStringLiteral("demo");
        s1.capturedAtMs = 1000000;
        s1.totalBytes = 50 * GiB;
        recordStorageUsageSnapshot(storePath, s1);

        DatabaseStorageSnapshot s2 = s1;
        s2.capturedAtMs = 2000000;
        s2.totalBytes = 80 * GiB;
        recordStorageUsageSnapshot(storePath, s2);
        QCOMPARE(s2.deltaBytes, 30 * GiB);
        QVERIFY(s2.deltaPercent > 59.0 && s2.deltaPercent < 61.0);

        const qint64 now = 3000000;
        QVERIFY(!isStorageAlertMuted(storePath, QStringLiteral("p1"), StorageAlertSeverity::Warning, s2.totalBytes, 24, now));
        markStorageAlertNotified(storePath, QStringLiteral("p1"), StorageAlertSeverity::Warning, s2.totalBytes, now);
        QVERIFY(isStorageAlertMuted(storePath, QStringLiteral("p1"), StorageAlertSeverity::Warning, s2.totalBytes, 24, now + 60000));
        // Escalation breaks cooldown
        QVERIFY(!isStorageAlertMuted(storePath, QStringLiteral("p1"), StorageAlertSeverity::Critical, s2.totalBytes, 24, now + 60000));
        // Explicit mute blocks even escalation
        muteStorageAlertForProfile(storePath, QStringLiteral("p1"), now + 3600 * 1000);
        QVERIFY(isStorageAlertMuted(storePath, QStringLiteral("p1"), StorageAlertSeverity::Critical, s2.totalBytes, 24, now + 60000));
    }

    void collectSqliteUsageAndMarkdownReport() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        ConnectionProfile p;
        p.id = QStringLiteral("sqlite-1");
        p.name = QStringLiteral("local-test");
        p.driver = DatabaseKind::SQLite;
        p.database = dir.filePath(QStringLiteral("test.db"));
        {
            QFile seed(p.database);
            QVERIFY(seed.open(QIODevice::WriteOnly));
        }
        auto db = connectDatabase(p);
        QVERIFY(db != nullptr);
        const auto cancel = cancellation();
        db->execute(QStringLiteral("CREATE TABLE big_log (id INTEGER PRIMARY KEY, payload TEXT)"), QueryLimits{}, cancel);
        db->execute(QStringLiteral("INSERT INTO big_log (payload) VALUES (zeroblob(8192))"), QueryLimits{}, cancel);
        db.reset();

        const auto snap = collectDatabaseStorageUsage(p, {}, {}, false, cancel);
        QVERIFY2(snap.error.isEmpty(), qPrintable(snap.error));
        QVERIFY(snap.totalBytes > 0);
        QCOMPARE(int(snap.databases.size()), 1);
        QVERIFY(snap.memoryUsedBytes > 0);
        QVERIFY(!snap.memoryItems.isEmpty());
        const QString md = formatStorageReportMarkdown(snap, evaluateStorageAlert(snap, StorageAlertPolicy{}));
        QVERIFY(md.contains(QStringLiteral("local-test")));
        QVERIFY(md.contains(QStringLiteral("总占用")));
        QVERIFY(md.contains(QStringLiteral("内存占用明细")));
    }

    void latestSnapshotPersistencePreservesTablesAcrossSummaryProbe() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString storePath = dir.filePath(QStringLiteral("store.sqlite"));

        DatabaseStorageSnapshot full;
        full.profileId = QStringLiteral("pg-1");
        full.driver = DatabaseKind::PostgreSQL;
        full.databaseScope = QStringLiteral("app_db");
        full.summaryOnly = false;
        full.totalBytes = 8192;
        full.capturedAtMs = 1700000001000LL;
        StorageUsageItem tbl;
        tbl.kind = StorageBreakdownKind::Table;
        tbl.database = QStringLiteral("app_db");
        tbl.schema = QStringLiteral("public");
        tbl.name = QStringLiteral("orders");
        tbl.totalBytes = 6144;
        tbl.estimatedRows = 250;
        full.tables.append(tbl);
        recordStorageUsageSnapshot(storePath, full);

        // Lightweight summaryOnly probe arrives next without table breakdown.
        DatabaseStorageSnapshot summary;
        summary.profileId = QStringLiteral("pg-1");
        summary.driver = DatabaseKind::PostgreSQL;
        summary.databaseScope = QStringLiteral("app_db");
        summary.summaryOnly = true;
        summary.totalBytes = 9000;
        summary.capturedAtMs = 1700000002000LL;
        recordStorageUsageSnapshot(storePath, summary);

        const auto loaded = loadLatestStorageSnapshots(storePath);
        QCOMPARE(int(loaded.size()), 1);
        QCOMPARE(loaded.at(0).totalBytes, qint64(9000));
        QCOMPARE(int(loaded.at(0).tables.size()), 1);
        QCOMPARE(loaded.at(0).tables.at(0).name, QStringLiteral("orders"));
        QCOMPARE(loaded.at(0).tables.at(0).totalBytes, qint64(6144));
    }

    void oraclePdbMemoryUsesParameterPgaTargetAndSubtractsSgaFree() {
        class MockOracleDb final : public Database {
        public:
            bool multiRowCdb = false;
            QStringList seenQueries;
            QueryResult execute(const QString &sql, QueryLimits, const Cancellation &) override {
                seenQueries.append(sql);
                QueryResult res;
                const qint64 MiB = 1024LL * 1024;
                if (sql.contains(QLatin1String("FROM v$sga"), Qt::CaseInsensitive) &&
                    !sql.contains(QLatin1String("v$sgastat"), Qt::CaseInsensitive)) {
                    res.rows = {
                        {QStringLiteral("Fixed Size"), 5 * MiB},
                        {QStringLiteral("Variable Size"), 608 * MiB},
                        {QStringLiteral("Database Buffers"), 912 * MiB},
                        {QStringLiteral("Redo Buffers"), 4 * MiB},
                    };
                } else if (sql.contains(QLatin1String("FROM v$sgastat"), Qt::CaseInsensitive)) {
                    res.rows = {{181 * MiB}};
                } else if (sql.contains(QLatin1String("FROM v$pgastat"), Qt::CaseInsensitive)) {
                    if (multiRowCdb) {
                        res.rows = {
                            {QStringLiteral("aggregate PGA target parameter"), 512 * MiB},
                            {QStringLiteral("total PGA allocated"), 320 * MiB},
                            {QStringLiteral("aggregate PGA target parameter"), 0},
                            {QStringLiteral("total PGA allocated"), 2 * MiB},
                        };
                    } else {
                        res.rows = {
                            {QStringLiteral("aggregate PGA target parameter"), 0},
                            {QStringLiteral("total PGA allocated"), 18 * MiB},
                        };
                    }
                } else if (sql.contains(QLatin1String("FROM v$parameter"), Qt::CaseInsensitive)) {
                    res.rows = {
                        {QStringLiteral("sga_max_size"), 1536 * MiB},
                        {QStringLiteral("sga_target"), 0},
                        {QStringLiteral("memory_target"), 0},
                        {QStringLiteral("memory_max_target"), 0},
                        {QStringLiteral("pga_aggregate_target"), 512 * MiB},
                        {QStringLiteral("pga_aggregate_limit"), 2048 * MiB},
                    };
                }
                return res;
            }
            QString serverVersion() override { return QStringLiteral("23.26.1.0.0"); }
            QStringList tables() override { return {}; }
        };

        const qint64 MiB = 1024LL * 1024;
        const Cancellation cancel = cancellation();
        StorageAlertPolicy policy;

        // Case 1: Oracle 26ai PDB (v$pgastat reports target=0, real target in v$parameter).
        MockOracleDb pdbDb;
        DatabaseStorageSnapshot pdbSnap;
        pdbSnap.profileId = QStringLiteral("ora-pdb");
        pdbSnap.profileName = QStringLiteral("Oracle Free PDB");
        quesail::detail::collectOracleFamilyMemory(pdbDb, DatabaseKind::Oracle, cancel, pdbSnap);
        QCOMPARE(pdbSnap.memoryLimitBytes, 2048LL * MiB);
        QCOMPARE(pdbSnap.memoryUsedBytes, (1529LL - 181LL + 18LL) * MiB);
        QVERIFY(pdbSnap.memoryUsagePercent > 65.0 && pdbSnap.memoryUsagePercent < 68.0);
        QCOMPARE(evaluateStorageAlert(pdbSnap, policy).severity, StorageAlertSeverity::Normal);

        // Case 2: Oracle CDB multi-row v$pgastat (512 MB followed by 0 must not clobber target to 0).
        MockOracleDb cdbDb;
        cdbDb.multiRowCdb = true;
        DatabaseStorageSnapshot cdbSnap;
        cdbSnap.profileId = QStringLiteral("ora-cdb");
        cdbSnap.profileName = QStringLiteral("Oracle Free CDB");
        quesail::detail::collectOracleFamilyMemory(cdbDb, DatabaseKind::Oracle, cancel, cdbSnap);
        QCOMPARE(cdbSnap.memoryLimitBytes, 2048LL * MiB);
        QCOMPARE(cdbSnap.memoryUsedBytes, (1529LL - 181LL + 320LL) * MiB);
        QVERIFY(cdbSnap.memoryUsagePercent > 80.0 && cdbSnap.memoryUsagePercent < 83.0);

        // Case 3: Verify internal Oracle schemas are excluded from DBA_SEGMENTS ownerFilter.
        QFile usageSrc(QString::fromUtf8(QT_TESTCASE_SOURCEDIR) + QStringLiteral("/src/core/database_storage_usage.cpp"));
        QVERIFY(usageSrc.open(QIODevice::ReadOnly));
        const QString usageText = QString::fromUtf8(usageSrc.readAll());
        QVERIFY(usageText.contains(QStringLiteral("'AUDSYS'")));
        QVERIFY(usageText.contains(QStringLiteral("'VECSYS'")));
    }
};

QTEST_MAIN(DatabaseStorageUsageTest)
#include "database_storage_usage_test.moc"
