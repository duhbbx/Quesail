// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "dba_live_monitor_dialog.hpp"
#include "dba_live_monitor_pane.hpp"
#include "quesail/dba_live_monitor.hpp"
#include "quesail/ui_theme.hpp"
#include "theme_style.hpp"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QPixmap>
#include <QPushButton>
#include <QTableWidget>
#include <QtTest>

using namespace quesail;

class DbaLiveMonitorTest final : public QObject {
    Q_OBJECT

private slots:
    void supportedEnginesAndProbes() {
        const QVector<DatabaseKind> supported = {
            DatabaseKind::PostgreSQL,
            DatabaseKind::CustomPostgres,
            DatabaseKind::TimescaleDb,
            DatabaseKind::PolarDbPostgres,
            DatabaseKind::Kingbase,
            DatabaseKind::OpenGauss,
            DatabaseKind::GaussDb,
            DatabaseKind::MogDb,
            DatabaseKind::CockroachDb,
            DatabaseKind::YugabyteDb,
            DatabaseKind::MySQL,
            DatabaseKind::CustomMySql,
            DatabaseKind::MariaDB,
            DatabaseKind::TiDB,
            DatabaseKind::OceanBase,
            DatabaseKind::OceanBaseOracle,
            DatabaseKind::PolarDbMySql,
            DatabaseKind::GreatSql,
            DatabaseKind::GoldenDb,
            DatabaseKind::TdSql,
            DatabaseKind::Doris,
            DatabaseKind::StarRocks,
            DatabaseKind::SelectDb,
            DatabaseKind::SQLServer,
            DatabaseKind::Oracle,
            DatabaseKind::Dameng,
            DatabaseKind::ClickHouse,
            DatabaseKind::Db2,
            DatabaseKind::SapHana
        };

        for (int i = 0; i < int(supported.size()); ++i) {
            const DatabaseKind kind = supported[i];
            QVERIFY2(supportsDbaTelemetry(kind),
                     qPrintable(QStringLiteral("Expected telemetry support for %1").arg(databaseKindName(kind))));
            const DbaTelemetryProbeSql probe = buildDbaTelemetryProbes(kind);
            QVERIFY2(probe.isValid(),
                     qPrintable(QStringLiteral("Expected valid probe SQL for %1").arg(databaseKindName(kind))));
            QVERIFY(!probe.lockWaitsSql.trimmed().isEmpty());
            QVERIFY(!probe.cacheHitSql.trimmed().isEmpty());
            QVERIFY(!probe.replicationLagSql.trimmed().isEmpty());
            QVERIFY(!dbaTelemetryFamilyKey(kind).isEmpty());
            QVERIFY(!dbaTelemetryFamilyLabel(kind).isEmpty());
        }

        QVERIFY(!supportsDbaTelemetry(DatabaseKind::Redis));
        QVERIFY(!supportsDbaTelemetry(DatabaseKind::SQLite));
        QVERIFY(!buildDbaTelemetryProbes(DatabaseKind::Redis).isValid());
    }

    void parserAndQpsCounterBehavior() {
        QueryResult connRes;
        connRes.columns = QStringList{QStringLiteral("active_connections"), QStringLiteral("max_connections")};
        connRes.rows.append(QVector<QVariant>{42, 200});
        qint64 active = 0;
        qint64 maxConn = 0;
        QVERIFY(parseDbaTelemetryConnections(connRes, active, maxConn));
        QCOMPARE(active, qint64(42));
        QCOMPARE(maxConn, qint64(200));

        // SHOW GLOBAL STATUS style fallback
        QueryResult kvConn;
        kvConn.columns = QStringList{QStringLiteral("Variable_name"), QStringLiteral("Value")};
        kvConn.rows.append(QVector<QVariant>{QStringLiteral("Threads_connected"), QStringLiteral("18")});
        kvConn.rows.append(QVector<QVariant>{QStringLiteral("Max_used_connections"), QStringLiteral("90")});
        QVERIFY(parseDbaTelemetryConnections(kvConn, active, maxConn));
        QCOMPARE(active, qint64(18));
        QCOMPARE(maxConn, qint64(90));

        QueryResult qRes;
        qRes.columns = QStringList{QStringLiteral("query_count")};
        qRes.rows.append(QVector<QVariant>{QStringLiteral("15000")});
        qint64 qCount = 0;
        QVERIFY(parseDbaTelemetryQueryCount(qRes, qCount));
        QCOMPARE(qCount, qint64(15000));

        QueryResult lockRes;
        lockRes.columns = QStringList{QStringLiteral("lock_waits")};
        lockRes.rows.append(QVector<QVariant>{7});
        qint64 waits = 0;
        QVERIFY(parseDbaTelemetryLockWaits(lockRes, waits));
        QCOMPARE(waits, qint64(7));

        QueryResult cacheRes;
        cacheRes.columns = QStringList{QStringLiteral("cache_hit_pct")};
        cacheRes.rows.append(QVector<QVariant>{99.45});
        double hit = 0.0;
        QVERIFY(parseDbaTelemetryCacheHit(cacheRes, hit));
        QVERIFY(qAbs(hit - 99.45) < 0.001);

        // MySQL 8.4 SHOW GLOBAL STATUS two-column fallback
        QueryResult mysqlStatusCache;
        mysqlStatusCache.columns = QStringList{QStringLiteral("Variable_name"), QStringLiteral("Value")};
        mysqlStatusCache.rows.append(QVector<QVariant>{QStringLiteral("Innodb_buffer_pool_read_requests"), QStringLiteral("990")});
        mysqlStatusCache.rows.append(QVector<QVariant>{QStringLiteral("Innodb_buffer_pool_reads"), QStringLiteral("10")});
        double mysqlHit = 0.0;
        QVERIFY(parseDbaTelemetryCacheHit(mysqlStatusCache, mysqlHit));
        QVERIFY(qAbs(mysqlHit - 99.0) < 0.001);

        QueryResult lagRes;
        lagRes.columns = QStringList{QStringLiteral("replication_lag_sec")};
        lagRes.rows.append(QVector<QVariant>{3.2});
        double lag = 0.0;
        QVERIFY(parseDbaTelemetryReplicationLag(lagRes, lag));
        QVERIFY(qAbs(lag - 3.2) < 0.001);

        // Error result must fail cleanly.
        QueryResult errRes;
        errRes.error = QStringLiteral("permission denied");
        QVERIFY(!parseDbaTelemetryConnections(errRes, active, maxConn));
        QVERIFY(!parseDbaTelemetryQueryCount(errRes, qCount));

        // QPS delta calculation + counter reset safety.
        DbaTelemetryCounters counters;
        QCOMPARE(counters.computeQps(1000, 10000), 0.0);
        QVERIFY(qAbs(counters.computeQps(2500, 15000) - 300.0) < 0.001);
        QCOMPARE(counters.computeQps(100, 20000), 0.0); // Reset
        QCOMPARE(counters.computeQps(500, 20000), 0.0); // Non-advancing timestamp
        QVERIFY(qAbs(counters.computeQps(900, 22000) - 200.0) < 0.001);
    }

    void alertEvaluationTransitions() {
        const DbaAlertThresholds thresholds;

        DbaTelemetrySample okSample;
        okSample.timestampMs = 1700000000000LL;
        okSample.activeConnections = 40;
        okSample.maxConnections = 200;
        okSample.lockWaits = 0;
        okSample.cacheHitRatioPct = 99.2;
        okSample.replicationLagSec = 0.3;
        const QVector<DbaAlertEvent> okEvents = evaluateDbaAlerts(okSample, thresholds);
        QVERIFY(okEvents.isEmpty());
        QCOMPARE(highestDbaAlertSeverity(okEvents), DbaAlertSeverity::Ok);

        DbaTelemetrySample warnSample;
        warnSample.timestampMs = 1700000005000LL;
        warnSample.activeConnections = 150; // 75%
        warnSample.maxConnections = 200;
        warnSample.lockWaits = 4;
        warnSample.cacheHitRatioPct = 92.0;
        warnSample.replicationLagSec = 8.0;
        const QVector<DbaAlertEvent> warnEvents = evaluateDbaAlerts(warnSample, thresholds);
        QCOMPARE(int(warnEvents.size()), 4);
        QCOMPARE(highestDbaAlertSeverity(warnEvents), DbaAlertSeverity::Warn);
        for (int i = 0; i < int(warnEvents.size()); ++i)
            QCOMPARE(warnEvents[i].severity, DbaAlertSeverity::Warn);

        DbaTelemetrySample critSample;
        critSample.timestampMs = 1700000010000LL;
        critSample.activeConnections = 190; // 95%
        critSample.maxConnections = 200;
        critSample.lockWaits = 14;
        critSample.cacheHitRatioPct = 80.5;
        critSample.replicationLagSec = 42.0;
        const QVector<DbaAlertEvent> critEvents = evaluateDbaAlerts(critSample, thresholds);
        QCOMPARE(int(critEvents.size()), 4);
        QCOMPARE(highestDbaAlertSeverity(critEvents), DbaAlertSeverity::Critical);
        for (int i = 0; i < int(critEvents.size()); ++i)
            QCOMPARE(critEvents[i].severity, DbaAlertSeverity::Critical);
    }

    void demoGeneratorAndExports() {
        QVector<DbaTelemetrySample> samples;
        int totalWarn = 0;
        int totalCrit = 0;
        for (int tick = 0; tick < 24; ++tick) {
            const DbaTelemetrySample s1 = buildDemoDbaTelemetrySample(DatabaseKind::PostgreSQL, tick, 1700000000000LL + tick * 5000);
            const DbaTelemetrySample s2 = buildDemoDbaTelemetrySample(DatabaseKind::PostgreSQL, tick, 1700000000000LL + tick * 5000);
            QCOMPARE(s1.activeConnections, s2.activeConnections);
            QCOMPARE(s1.lockWaits, s2.lockWaits);
            QCOMPARE(s1.qps, s2.qps);
            samples.append(s1);

            const QVector<DbaAlertEvent> evs = evaluateDbaAlerts(s1);
            for (int j = 0; j < int(evs.size()); ++j) {
                if (evs[j].severity == DbaAlertSeverity::Warn)
                    ++totalWarn;
                else if (evs[j].severity == DbaAlertSeverity::Critical)
                    ++totalCrit;
            }
        }
        QVERIFY(totalWarn > 0);
        QVERIFY(totalCrit > 0);

        // Verify CSV escaping and schema.
        samples[0].note = QStringLiteral("spike, \"high\" load");
        const QString csv = exportDbaTelemetryCsv(samples);
        QVERIFY(csv.startsWith(QStringLiteral("timestamp_ms,timestamp_iso,")));
        QVERIFY(csv.contains(QStringLiteral("\"spike, \"\"high\"\" load\"")));
        QVERIFY(!csv.contains(QStringLiteral("password"), Qt::CaseInsensitive));

        // Verify JSON structure.
        const QString json = exportDbaTelemetryJson(samples);
        QJsonParseError err;
        const QJsonDocument doc = QJsonDocument::fromJson(json.toUtf8(), &err);
        QCOMPARE(err.error, QJsonParseError::NoError);
        QVERIFY(doc.isObject());
        const QJsonObject root = doc.object();
        QCOMPARE(root.value(QStringLiteral("sampleCount")).toInt(), 24);
        const QJsonArray arr = root.value(QStringLiteral("samples")).toArray();
        QCOMPARE(int(arr.size()), 24);
        QVERIFY(!json.contains(QStringLiteral("password"), Qt::CaseInsensitive));
    }

    void dialogDemoAlertsAndFourThemes() {
        ConnectionProfile profile;
        profile.name = QStringLiteral("prod-pg-monitor");
        profile.driver = DatabaseKind::PostgreSQL;
        profile.host = QStringLiteral("db.internal");
        profile.port = 5432;
        profile.database = QStringLiteral("appdb");
        profile.user = QStringLiteral("monitor_ro");
        profile.password = QStringLiteral("NEVER_LEAK_ME_123");

        auto *dialog = new ui::DbaLiveMonitorDialog(profile);
        QVERIFY(dialog->testAttribute(Qt::WA_DeleteOnClose));
        QCOMPARE(dialog->objectName(), QStringLiteral("dbaMonitorDialog"));
        QVERIFY(dialog->findChild<QPushButton *>(QStringLiteral("dbaMonitorDemoBtn")) != nullptr);
        QVERIFY(dialog->findChild<QLabel *>(QStringLiteral("dbaMonitorStatusBadge")) != nullptr);
        auto *alertTable = dialog->findChild<QTableWidget *>(QStringLiteral("dbaMonitorAlertTable"));
        QVERIFY(alertTable != nullptr);

        dialog->injectDemoSamples(24);
        QCOMPARE(dialog->sampleCount(), 24);
        QVERIFY(dialog->alertCount() > 0);
        QCOMPARE(alertTable->rowCount(), dialog->alertCount());
        QVERIFY(alertTable->rowCount() <= 100);

        // Verify credential never leaks into visible labels or table items.
        const QList<QLabel *> labels = dialog->findChildren<QLabel *>();
        for (int i = 0; i < int(labels.size()); ++i)
            QVERIFY(!labels[i]->text().contains(QStringLiteral("NEVER_LEAK_ME_123")));

        // Verify bounded ring buffer cap (120 samples, 100 alerts).
        dialog->injectDemoSamples(120);
        QCOMPARE(dialog->sampleCount(), 120);
        QVERIFY(dialog->alertCount() <= 100);
        QCOMPARE(alertTable->rowCount(), dialog->alertCount());

        // Verify all 4 built-in themes refresh cleanly.
        const QString savedTheme = currentThemeId();
        const QStringList themes = QStringList{
            QStringLiteral("light"),
            QStringLiteral("dark"),
            QStringLiteral("light-yellow"),
            QStringLiteral("light-green")
        };
        dialog->show();
        for (int i = 0; i < int(themes.size()); ++i) {
            setCurrentThemeId(themes[i]);
            ui::applyTheme(dialog);
            ui::notifyThemeRefreshes();
            dialog->refreshThemeStyles();
            const QPixmap snap = dialog->grab();
            QVERIFY(!snap.isNull());
            QVERIFY(snap.width() > 0 && snap.height() > 0);
        }
        setCurrentThemeId(savedTheme);

        dialog->close();
        QCoreApplication::processEvents();
    }

    void embeddedPaneLifecycleAndHidesCloseButton() {
        ConnectionProfile profile;
        profile.id = QStringLiteral("pg-live-monitor-1");
        profile.name = QStringLiteral("prod-pg-monitor");
        profile.driver = DatabaseKind::PostgreSQL;
        profile.host = QStringLiteral("db.internal");
        profile.port = 5432;
        profile.database = QStringLiteral("appdb");
        profile.user = QStringLiteral("monitor_ro");

        ui::DbaLiveMonitorPane pane(profile, true);
        QCOMPARE(pane.kind, WorkspaceTabKind::Definition);
        QCOMPARE(pane.connectionKey(), QStringLiteral("pg-live-monitor-1"));
        const QJsonObject state = pane.sessionState();
        QCOMPARE(state.value(QStringLiteral("tool")).toString(), QStringLiteral("dbaLiveMonitor"));
        QCOMPARE(state.value(QStringLiteral("profileId")).toString(), QStringLiteral("pg-live-monitor-1"));
        QCOMPARE(state.value(QStringLiteral("database")).toString(), QStringLiteral("appdb"));

        pane.injectDemoSamples(24);
        QCOMPARE(pane.sampleCount(), 24);
        QVERIFY(pane.alertCount() > 0);
        QVERIFY(pane.findChild<QPushButton *>(QStringLiteral("dbaMonitorCloseBtn")) == nullptr);
    }
};

QTEST_MAIN(DbaLiveMonitorTest)
#include "dba_live_monitor_test.moc"
