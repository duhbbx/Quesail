// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include <QtTest>

#include "quesail/cn_pg_ext_dba.hpp"
#include "quesail/db_monitor.hpp"
#include "quesail/dba_health_report.hpp"
#include "quesail/dba_live_monitor.hpp"
#include "quesail/gbase_dba.hpp"
#include "quesail/lakehouse_dba.hpp"
#include "quesail/legacy_cn_dba.hpp"
#include "quesail/mysql_dba.hpp"
#include "quesail/olap_ts_workbench.hpp"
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

    void dataDrivenM45aDbaAndMonitorSpecTablesWork() {
        // cn_pg_ext_dba
        QVERIFY(isCnPgExtDbaEngine(DatabaseKind::HighGo));
        QVERIFY(isCnPgExtDbaEngine(DatabaseKind::Vastbase));
        QVERIFY(isCnPgExtDbaEngine(DatabaseKind::Doltgres));
        QVERIFY(!isCnPgExtDbaEngine(DatabaseKind::Unknown));
        QCOMPARE(CnPgExtDbaEngineDisplayName(DatabaseKind::IvorySql), QStringLiteral("IvorySQL"));
        QCOMPARE(CnPgExtDbaEngineFamily(DatabaseKind::Cloudberry), QStringLiteral("mpp-distributed"));
        QVERIFY(CnPgExtDbaCapabilities(DatabaseKind::Vastbase).isOpenGaussBased);
        QVERIFY(CnPgExtDbaCapabilities(DatabaseKind::Doltgres).hasDoltVersionControl);
        QVERIFY(!CnPgExtDbaCompatFallbackNote(DatabaseKind::HighGo).isEmpty());
        QVERIFY(CnPgExtDbaBuildOverviewSql(DatabaseKind::IvorySql).contains(QStringLiteral("ivorysql.compatible_mode")));
        QCOMPARE(CnPgExtDbaBuildCompatModeSql(DatabaseKind::Vastbase), QStringLiteral("SHOW sql_compatibility;"));
        QVERIFY(CnPgExtDbaBuildClusterNodesSql(DatabaseKind::Cloudberry, 20).contains(QStringLiteral("gp_segment_configuration")));
        QVERIFY(CnPgExtDbaBuildClusterNodesSql(DatabaseKind::OpenTenBase, 20).contains(QStringLiteral("pgxc_node")));
        QVERIFY(CnPgExtDbaBuildClusterNodesSql(DatabaseKind::Unknown, 10).contains(QStringLiteral("pg_stat_replication")));

        // dba_live_monitor
        QVERIFY(supportsDbaTelemetry(DatabaseKind::PostgreSQL));
        QVERIFY(supportsDbaTelemetry(DatabaseKind::CockroachDb));
        QVERIFY(supportsDbaTelemetry(DatabaseKind::Doris));
        QVERIFY(supportsDbaTelemetry(DatabaseKind::OceanBaseOracle));
        QVERIFY(supportsDbaTelemetry(DatabaseKind::SapHana));
        QVERIFY(!supportsDbaTelemetry(DatabaseKind::Unknown));
        QCOMPARE(dbaTelemetryFamilyKey(DatabaseKind::CockroachDb), QStringLiteral("postgresql"));
        QCOMPARE(dbaTelemetryFamilyLabel(DatabaseKind::Doris), QStringLiteral("OLAP MySQL"));
        QCOMPARE(dbaTelemetryFamilyKey(DatabaseKind::Unknown), QStringLiteral("generic"));
        QVERIFY(buildDbaTelemetryProbes(DatabaseKind::Oracle).isValid());
        QVERIFY(buildDbaTelemetryProbes(DatabaseKind::ClickHouse).isValid());
        QVERIFY(buildDbaTelemetryProbes(DatabaseKind::CockroachDb).connectionsSql.contains(QStringLiteral("SHOW CLUSTER SESSIONS")));
        QVERIFY(!buildDbaTelemetryProbes(DatabaseKind::Unknown).isValid());

        // lakehouse_dba
        QCOMPARE(lakehouseDbaEngineFamily(DatabaseKind::DatabricksSql), LakehouseDbaEngineFamily::Databricks);
        QCOMPARE(lakehouseDbaEngineFamily(DatabaseKind::Unknown), LakehouseDbaEngineFamily::Unknown);
        QVERIFY(isLakehouseDbaKind(DatabaseKind::Hive));
        QVERIFY(!isLakehouseDbaKind(DatabaseKind::Unknown));
        QCOMPARE(lakehouseDbaEngineLabel(DatabaseKind::Kyuubi), QStringLiteral("Kyuubi"));
        QVERIFY(buildLakehouseDbaCancelQueryPreview(DatabaseKind::Hive, QStringLiteral("q_123")).contains(QStringLiteral("KILL QUERY")));
        QVERIFY(buildLakehouseDbaCancelQueryPreview(DatabaseKind::Impala, QStringLiteral("q_123")).contains(QStringLiteral("cancel_query")));

        // olap_ts_workbench
        QVERIFY(supportsOlapTsWorkbench(DatabaseKind::ClickHouse));
        QVERIFY(supportsOlapTsWorkbench(DatabaseKind::Tdengine));
        QVERIFY(!supportsOlapTsWorkbench(DatabaseKind::Unknown));
        QCOMPARE(olapTsWorkbenchMode(DatabaseKind::QuestDb), OlapTsWorkbenchMode::TimeSeries);
        QCOMPARE(olapTsWorkbenchMode(DatabaseKind::Doris), OlapTsWorkbenchMode::OlapAnalytics);
        QVERIFY(buildTimeSeriesDatabasesSql(DatabaseKind::QuestDb, false).contains(QStringLiteral("tables()")));
        QVERIFY(buildTimeSeriesCatalogSql(DatabaseKind::Tdengine, QStringLiteral("db1"), true, false).contains(QStringLiteral("ins_stables")));
        QVERIFY(buildTimeSeriesDescribeSql(DatabaseKind::KwDb, QStringLiteral("d"), QStringLiteral("t"), false).contains(QStringLiteral("SHOW COLUMNS")));
        QVERIFY(buildTimeSeriesStorageSql(DatabaseKind::IoTDb, {}, false).contains(QStringLiteral("SHOW DATABASES DETAILS")));
        QVERIFY(buildTimeSeriesCatalogSql(DatabaseKind::Unknown, {}, false, false).isEmpty());

        // db_monitor
        QVERIFY(supportsSessionTermination(DatabaseKind::PostgreSQL));
        QVERIFY(supportsSessionTermination(DatabaseKind::MySQL));
        QVERIFY(!supportsSessionTermination(DatabaseKind::SQLite));
        QVERIFY(!supportsSessionTermination(DatabaseKind::Unknown));
        QVERIFY(sessionsQuerySql(DatabaseKind::OpenGauss).contains(QStringLiteral("pg_stat_activity")));
        QVERIFY(locksQuerySql(DatabaseKind::MySQL).contains(QStringLiteral("data_lock_waits")));
        QVERIFY(metricsQuerySql(DatabaseKind::Oracle).contains(QStringLiteral("v$session")));
        QVERIFY(slowQueriesSql(DatabaseKind::OpenGauss).contains(QStringLiteral("dbe_perf.statement")));
        QVERIFY(slowQueriesSql(DatabaseKind::SQLite).isEmpty());
        QVERIFY(sessionsQuerySql(DatabaseKind::Unknown).isEmpty());
    }
};

QTEST_MAIN(DbaModuleBoundaryTest)
#include "dba_module_boundary_test.moc"
