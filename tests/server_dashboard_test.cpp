// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/cancellation.hpp"
#include "quesail/node_actions.hpp"
#include "quesail/server_dashboard.hpp"
#include "sqlite_fixture.hpp"

#include <QTemporaryDir>
#include <QTest>

using namespace quesail;

class ServerDashboardTest final : public QObject {
    Q_OBJECT

private slots:
    void supportsRelationalKindsAndExcludesNonRelational() {
        for (const auto kind : {
                 DatabaseKind::MySQL, DatabaseKind::MariaDB, DatabaseKind::TiDB,
                 DatabaseKind::OceanBase, DatabaseKind::PolarDbMySql, DatabaseKind::GreatSql,
                 DatabaseKind::PostgreSQL, DatabaseKind::Kingbase, DatabaseKind::OpenGauss,
                 DatabaseKind::Oracle, DatabaseKind::Dameng, DatabaseKind::OceanBaseOracle,
                 DatabaseKind::SQLServer, DatabaseKind::SQLite, DatabaseKind::DuckDb,
                 DatabaseKind::ClickHouse, DatabaseKind::Doris, DatabaseKind::StarRocks,
                 DatabaseKind::Db2, DatabaseKind::Firebird, DatabaseKind::H2,
                 DatabaseKind::CustomJdbc}) {
            QVERIFY2(supportsServerDashboard(kind), qPrintable(databaseKindKey(kind)));
            QVERIFY2(nodeActions(QStringLiteral("connection"), true, kind).contains(NodeAction::ServerDashboard),
                     qPrintable(databaseKindKey(kind)));
        }
        for (const auto kind : {
                 DatabaseKind::Unknown, DatabaseKind::Redis, DatabaseKind::MongoDb,
                 DatabaseKind::Kafka, DatabaseKind::Neo4j, DatabaseKind::Elasticsearch,
                 DatabaseKind::Ssh, DatabaseKind::Kubernetes, DatabaseKind::AliyunOss}) {
            QVERIFY2(!supportsServerDashboard(kind), qPrintable(databaseKindKey(kind)));
            QVERIFY2(!nodeActions(QStringLiteral("connection"), true, kind).contains(NodeAction::ServerDashboard),
                     qPrintable(databaseKindKey(kind)));
        }
    }

    void mysqlSnapshotComputesDeltasAndFormatsUptimeAndHitRatio() {
        QHash<QString, QString> sys = {{QStringLiteral("max_connections"), QStringLiteral("151")}};
        QHash<QString, QString> s1 = {
            {QStringLiteral("Questions"), QStringLiteral("1000")},
            {QStringLiteral("Connections"), QStringLiteral("50")},
            {QStringLiteral("Threads_connected"), QStringLiteral("9")},
            {QStringLiteral("Threads_running"), QStringLiteral("2")},
            {QStringLiteral("Bytes_received"), QStringLiteral("1000")},
            {QStringLiteral("Bytes_sent"), QStringLiteral("2000")},
            {QStringLiteral("Slow_queries"), QStringLiteral("0")},
            {QStringLiteral("Uptime"), QStringLiteral("846720")}, // 9d 19h 12m
            {QStringLiteral("Innodb_buffer_pool_reads"), QStringLiteral("2")},
            {QStringLiteral("Innodb_buffer_pool_read_requests"), QStringLiteral("10000")},
            {QStringLiteral("Com_select"), QStringLiteral("200")},
            {QStringLiteral("Com_insert"), QStringLiteral("50")},
            {QStringLiteral("Com_update"), QStringLiteral("20")},
            {QStringLiteral("Com_delete"), QStringLiteral("5")},
        };
        const auto first = buildMySqlDashboardSnapshot(s1, sys, {}, 10000, QStringLiteral("8.4.11"));
        QCOMPARE(first.kpiCards.size(), 8);
        QCOMPARE(first.charts.size(), 4);
        QCOMPARE(first.kpiCards[1].value, QStringLiteral("9 / 151"));
        QCOMPARE(first.kpiCards[2].value, QStringLiteral("2"));
        QCOMPARE(first.kpiCards[6].value, QStringLiteral("9d 19h 12m"));
        QCOMPARE(first.kpiCards[7].value, QStringLiteral("99.98%"));

        // 5 seconds later
        QHash<QString, QString> s2 = s1;
        s2[QStringLiteral("Questions")] = QStringLiteral("1015");     // 3.0 qps
        s2[QStringLiteral("Connections")] = QStringLiteral("54");     // 0.8 cps
        s2[QStringLiteral("Bytes_received")] = QStringLiteral("1500");// 100 B/s
        s2[QStringLiteral("Bytes_sent")] = QStringLiteral("18384");   // 3.2 KB/s
        s2[QStringLiteral("Com_select")] = QStringLiteral("210");     // 2.0/s
        const auto second = buildMySqlDashboardSnapshot(s2, sys, first.nextCounters, 15000, QStringLiteral("8.4.11"));
        QCOMPARE(second.kpiCards[0].value, QStringLiteral("3"));
        QCOMPARE(second.charts[0].series[0].value, 3.0);
        QCOMPARE(second.charts[1].series[0].value, 0.8);
        QCOMPARE(second.charts[2].series[0].value, 100.0);
        QCOMPARE(second.charts[3].series[0].value, 2.0);
        QVERIFY(second.statusVariables.size() >= 10);
    }

    void postgresOracleSqlServerAndClickHouseBuildersHandleCounterResets() {
        ServerDashboardCounters prev;
        prev.capturedAtUtcMs = 10000;
        prev.values = {{QStringLiteral("xact"), 500.0}, {QStringLiteral("exec"), 500.0},
                       {QStringLiteral("batches"), 500.0}, {QStringLiteral("queries"), 500.0}};

        const auto pg = buildPostgresDashboardSnapshot(
            {{QStringLiteral("total_connections"), 12}, {QStringLiteral("active_sessions"), 3},
             {QStringLiteral("xact_commit"), 100}, {QStringLiteral("blks_hit"), 990}, {QStringLiteral("blks_read"), 10},
             {QStringLiteral("uptime_sec"), 3600}},
            {{QStringLiteral("max_connections"), QStringLiteral("100")}},
            prev, 15000, QStringLiteral("17.0"));
        QCOMPARE(pg.kpiCards.size(), 8);
        QCOMPARE(pg.charts.size(), 4);
        QCOMPARE(pg.kpiCards[1].value, QStringLiteral("12 / 100"));
        QCOMPARE(pg.charts[0].series[0].value, 0.0); // Non-negative on reset

        for (const auto kind : {DatabaseKind::OpenGauss, DatabaseKind::GaussDb,
                                DatabaseKind::MogDb, DatabaseKind::Vastbase,
                                DatabaseKind::GBase8c}) {
            const QString sql = buildPostgresDashboardActivitySql(kind);
            QVERIFY2(sql.contains(QStringLiteral("WHEN waiting THEN")), qPrintable(databaseKindKey(kind)));
            QVERIFY2(!sql.contains(QStringLiteral("wait_event_type")), qPrintable(databaseKindKey(kind)));
        }
        for (const auto kind : {DatabaseKind::PostgreSQL, DatabaseKind::Kingbase}) {
            const QString sql = buildPostgresDashboardActivitySql(kind);
            QVERIFY2(sql.contains(QStringLiteral("wait_event_type = 'Lock'")), qPrintable(databaseKindKey(kind)));
        }

        const auto ora = buildOracleDashboardSnapshot(
            {{QStringLiteral("execute_count"), 600}, {QStringLiteral("total_sessions"), 20},
             {QStringLiteral("active_sessions"), 4}, {QStringLiteral("logical_reads"), 1000},
             {QStringLiteral("physical_reads"), 50}, {QStringLiteral("uptime_sec"), 7200}},
            {{QStringLiteral("sessions"), QStringLiteral("300")}},
            prev, 15000, QStringLiteral("19c"));
        QCOMPARE(ora.kpiCards.size(), 8);
        QCOMPARE(ora.charts.size(), 4);
        QCOMPARE(ora.charts[0].series[0].value, 20.0);
        QCOMPARE(ora.kpiCards[1].value, QStringLiteral("20 / 300"));

        // Dameng 8 MAX_SESSIONS fallback
        const auto dm = buildOracleDashboardSnapshot(
            {{QStringLiteral("execute_count"), 550}, {QStringLiteral("total_sessions"), 8},
             {QStringLiteral("active_sessions"), 2}, {QStringLiteral("logical_reads"), 500},
             {QStringLiteral("physical_reads"), 5}, {QStringLiteral("uptime_sec"), 3600}},
            {{QStringLiteral("MAX_SESSIONS"), QStringLiteral("1500")}},
            prev, 15000, QStringLiteral("DM8"));
        QCOMPARE(dm.kpiCards[1].value, QStringLiteral("8 / 1500"));
        QCOMPARE(dm.kpiCards[7].value, QStringLiteral("99.00%"));

        const auto mssql = buildSqlServerDashboardSnapshot(
            {{QStringLiteral("batch_requests"), 550}, {QStringLiteral("user_connections"), 18},
             {QStringLiteral("active_requests"), 2}, {QStringLiteral("buffer_hit_ratio"), 98.5},
             {QStringLiteral("uptime_sec"), 86400}},
            {}, prev, 15000, QStringLiteral("2022"));
        QCOMPARE(mssql.kpiCards.size(), 8);
        QCOMPARE(mssql.charts.size(), 4);
        QCOMPARE(mssql.charts[0].series[0].value, 10.0);

        // SQL Server low-privilege basic_mode (@@ server statistical functions)
        const auto mssqlBasic1 = buildSqlServerDashboardSnapshot(
            {{QStringLiteral("basic_mode"), 1.0},
             {QStringLiteral("total_connections"), 100.0},
             {QStringLiteral("pack_received"), 2000.0},
             {QStringLiteral("pack_sent"), 1500.0},
             {QStringLiteral("total_read"), 800.0},
             {QStringLiteral("total_write"), 400.0},
             {QStringLiteral("total_errors"), 3.0},
             {QStringLiteral("uptime_sec"), 7200.0}},
            {}, {}, 10000, QStringLiteral("16.0.4150"), 12.5);
        QCOMPARE(mssqlBasic1.kpiCards.size(), 8);
        QCOMPARE(mssqlBasic1.charts.size(), 4);
        QCOMPARE(mssqlBasic1.kpiCards[5].value, QStringLiteral("3"));
        const auto mssqlBasic2 = buildSqlServerDashboardSnapshot(
            {{QStringLiteral("basic_mode"), 1.0},
             {QStringLiteral("total_connections"), 115.0},
             {QStringLiteral("pack_received"), 2050.0},
             {QStringLiteral("pack_sent"), 1525.0},
             {QStringLiteral("total_read"), 820.0},
             {QStringLiteral("total_write"), 410.0},
             {QStringLiteral("total_errors"), 3.0},
             {QStringLiteral("uptime_sec"), 7205.0}},
            {}, mssqlBasic1.nextCounters, 15000, QStringLiteral("16.0.4150"), 8.0);
        QCOMPARE(mssqlBasic2.charts[0].series[0].value, 10.0); // recv/sec
        QCOMPARE(mssqlBasic2.charts[0].series[1].value, 5.0);  // sent/sec
        QCOMPARE(mssqlBasic2.charts[1].series[0].value, 4.0);  // read/sec
        QCOMPARE(mssqlBasic2.charts[1].series[1].value, 2.0);  // write/sec
        QCOMPARE(mssqlBasic2.charts[2].series[0].value, 3.0);  // conn/sec

        const auto ch = buildClickHouseDashboardSnapshot(
            {{QStringLiteral("ev_Query"), 525}, {QStringLiteral("m_Query"), 1},
             {QStringLiteral("m_TCPConnection"), 5}, {QStringLiteral("m_MemoryTracking"), 1048576},
             {QStringLiteral("uptime_sec"), 1200}},
            {}, prev, 15000, QStringLiteral("25.1"));
        QCOMPARE(ch.kpiCards.size(), 8);
        QCOMPARE(ch.charts.size(), 4);
        QCOMPARE(ch.charts[0].series[0].value, 5.0);
    }

    void collectsLiveSqliteFixtureDashboard() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        ConnectionProfile profile;
        profile.id = QStringLiteral("sqlite-dash");
        profile.driver = DatabaseKind::SQLite;
        profile.database = quesail::test::sqliteFixture(dir.path());

        const auto snap = collectServerDashboardSnapshot(profile, {}, cancellation());
        QVERIFY2(snap.error.isEmpty(), qPrintable(snap.error));
        QCOMPARE(snap.kpiCards.size(), 8);
        QCOMPARE(snap.charts.size(), 2);
        QVERIFY(!snap.statusVariables.isEmpty());
        QVERIFY(snap.probeLatencyMs >= 0.0);
    }
};

QTEST_MAIN(ServerDashboardTest)
#include "server_dashboard_test.moc"
