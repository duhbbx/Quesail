// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include <QtTest>

#include "quesail/dba_health_report.hpp"
#include "quesail/dba_live_monitor.hpp"
#include "quesail/gbase_dba.hpp"
#include "quesail/legacy_cn_dba.hpp"
#include "quesail/mysql_dba.hpp"
#include "quesail/postgres_dba.hpp"
#include "quesail/timeseries_dba.hpp"

using namespace quesail;

class DbaModuleBoundaryTest final : public QObject {
    Q_OBJECT

private slots:
    void postgresAndMysqlDbaBuildersWorkViaQuesailDba() {
        const QString pgExplain = buildPostgresExplainSql(QStringLiteral("SELECT 1"), true, true, true, true, false);
        QVERIFY(pgExplain.contains(QStringLiteral("EXPLAIN")));
        QVERIFY(pgExplain.contains(QStringLiteral("ANALYZE")));

        const QString mysqlKill = buildMysqlKillSql(42, true);
        QVERIFY(mysqlKill.contains(QStringLiteral("42")));
        QVERIFY(mysqlKill.contains(QStringLiteral("KILL"), Qt::CaseInsensitive));
    }

    void legacyCnDbaAndTelemetryWorkWithoutDesktopUi() {
        QCOMPARE(legacyCnDbaEngineFamily(DatabaseKind::Oscar), LegacyCnDbaEngineFamily::Oscar);
        QVERIFY(legacyCnDbaEngineLabel(DatabaseKind::Oscar).contains(QStringLiteral("Oscar")));

        DbaTelemetrySample sample;
        sample.activeConnections = 25;
        sample.maxConnections = 100;
        QCOMPARE(sample.connectionUtilizationPct(), 25.0);

        DbaTelemetryCounters counters;
        QCOMPARE(counters.computeQps(100, 1000), 0.0);
        QCOMPARE(counters.computeQps(150, 2000), 50.0);

        QCOMPARE(dbaAlertSeverityKey(DbaAlertSeverity::Critical), QStringLiteral("critical"));

        DbaHealthReport report;
        report.healthScore = 92;
        QCOMPARE(report.healthScore, 92);
    }

    void dataDrivenEngineSpecTablesPreserveAllThreeDbaFamilies() {
        // legacy_cn_dba
        QVERIFY(isLegacyCnDbaKind(DatabaseKind::Oscar));
        QVERIFY(isLegacyCnDbaKind(DatabaseKind::SunDb));
        QVERIFY(isLegacyCnDbaKind(DatabaseKind::XuguDb));
        QVERIFY(isLegacyCnDbaKind(DatabaseKind::Informix));
        QVERIFY(isLegacyCnDbaTranswarp(DatabaseKind::Inceptor));
        QVERIFY(isLegacyCnDbaTranswarp(DatabaseKind::ArgoDb));
        QVERIFY(buildLegacyCnDbaInstanceInfoSql(DatabaseKind::Oscar).contains(QStringLiteral("V$INSTANCE")));
        QVERIFY(buildLegacyCnDbaClusterTopologySql(DatabaseKind::ArgoDb, QStringLiteral("dw"))
                    .contains(QStringLiteral("SHOW TABLES IN `dw`;")));
        QCOMPARE(buildLegacyCnDbaLockWaitsSql(DatabaseKind::XuguDb, 20), QStringLiteral("SELECT * FROM SYS_LOCKS;"));
        QCOMPARE(buildLegacyCnDbaMaintenanceSql(DatabaseKind::XuguDb, QStringLiteral("archive"), {}),
                 QStringLiteral("ARCHIVE LOG;"));

        // gbase_dba
        QCOMPARE(GbaseDbaEngineForKind(DatabaseKind::GBase8a), GbaseDbaEngine::GBase8a);
        QCOMPARE(GbaseDbaDefaultPort(DatabaseKind::GBase8s), 9088);
        QCOMPARE(GbaseDbaDefaultUser(DatabaseKind::GBase8s), QStringLiteral("gbasedbt"));
        QCOMPARE(GbaseDbaBuildClusterNodesSql(DatabaseKind::GBase8a), QStringLiteral("SHOW NODES;"));
        QVERIFY(GbaseDbaBuildSlowSql(DatabaseKind::GBase8s, 25, 10)
                    .contains(QStringLiteral("FIRST 25")));
        QVERIFY(GbaseDbaBuildSlowSql(DatabaseKind::GBase8c, 25, 10)
                    .contains(QStringLiteral("LIMIT 25")));
        QVERIFY(GbaseDbaBuildTerminateSessionSql(DatabaseKind::GBase8c, QStringLiteral("123"), true)
                    .contains(QStringLiteral("pg_cancel_backend(123)")));

        // timeseries_dba
        QVERIFY(TimeSeriesDbaSupportsLiveSql(DatabaseKind::IoTDb));
        QVERIFY(!TimeSeriesDbaSupportsLiveSql(DatabaseKind::InfluxDb));
        QCOMPARE(TimeSeriesDbaDefaultPort(DatabaseKind::QuestDb), 8812);
        QCOMPARE(TimeSeriesDbaBuildMergeSql(DatabaseKind::IoTDb, false), QStringLiteral("MERGE;"));
        QCOMPARE(TimeSeriesDbaBuildMergeSql(DatabaseKind::IoTDb, true), QStringLiteral("FULL MERGE;"));
        QVERIFY(TimeSeriesDbaBuildActiveQueriesSql(DatabaseKind::QuestDb, 50)
                    .contains(QStringLiteral("LIMIT 50")));
        ConnectionProfile vmProfile;
        vmProfile.driver = DatabaseKind::VictoriaMetrics;
        vmProfile.host = QStringLiteral("127.0.0.1");
        vmProfile.port = 8428;
        QVERIFY(TimeSeriesDbaBuildCurlDiagnosticsTemplate(vmProfile, {}, {})
                    .contains(QStringLiteral("/api/v1/status/tsdb")));
    }
};

QTEST_MAIN(DbaModuleBoundaryTest)
#include "dba_module_boundary_test.moc"
