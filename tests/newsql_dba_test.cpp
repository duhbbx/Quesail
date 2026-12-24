// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "newsql_tools_dialog.hpp"
#include "quesail/newsql_dba.hpp"
#include "quesail/ui_theme.hpp"
#include "theme_style.hpp"

#include <QApplication>
#include <QLabel>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QStackedWidget>
#include <QtTest/QtTest>
#include <stdexcept>

using namespace quesail;

class NewSqlDbaTest final : public QObject {
    Q_OBJECT

private slots:
    void engineResolutionAndQuoting() {
        QCOMPARE(resolveNewSqlEngine(DatabaseKind::CockroachDb), NewSqlEngine::CockroachDb);
        QCOMPARE(resolveNewSqlEngine(DatabaseKind::YugabyteDb), NewSqlEngine::YugabyteDb);
        QVERIFY(!isYugabyteEngine(DatabaseKind::CockroachDb));
        QVERIFY(isYugabyteEngine(DatabaseKind::YugabyteDb));
        QCOMPARE(newSqlEngineLabel(NewSqlEngine::CockroachDb), QStringLiteral("CockroachDB"));
        QCOMPARE(newSqlEngineLabel(NewSqlEngine::YugabyteDb), QStringLiteral("YugabyteDB"));

        QCOMPARE(quoteNewSqlIdentifier(QStringLiteral("orders")), QStringLiteral("\"orders\""));
        QCOMPARE(quoteNewSqlIdentifier(QStringLiteral("my\"tbl")), QStringLiteral("\"my\"\"tbl\""));
        QCOMPARE(quoteNewSqlQualifiedTable(QStringLiteral("public"), QStringLiteral("events")),
                 QStringLiteral("\"public\".\"events\""));
        QCOMPARE(quoteNewSqlQualifiedTable(QString{}, QStringLiteral("events")),
                 QStringLiteral("\"events\""));
    }

    void cockroachSqlBuildersAndRedaction() {
        const QString nodeSql = buildCrdbNodeStatusSql(999);
        QVERIFY(nodeSql.contains(QStringLiteral("crdb_internal.kv_node_status")));
        QVERIFY(nodeSql.contains(QStringLiteral("crdb_internal.gossip_nodes")));
        QVERIFY(nodeSql.contains(QStringLiteral("LIMIT 500;")));

        QCOMPARE(buildCrdbShowRangesSql(QStringLiteral("public"), QStringLiteral("orders")),
                 QStringLiteral("SHOW RANGES FROM TABLE \"public\".\"orders\";"));

        const QString noLeasesSql = buildCrdbRangesNoLeasesSql(
            QStringLiteral("app'db"), QStringLiteral("orders"), 0);
        QVERIFY(noLeasesSql.contains(QStringLiteral("crdb_internal.ranges_no_leases")));
        QVERIFY(noLeasesSql.contains(QStringLiteral("database_name = 'app''db'")));
        QVERIFY(noLeasesSql.contains(QStringLiteral("table_name = 'orders'")));
        QVERIFY(noLeasesSql.contains(QStringLiteral("LIMIT 1;")));

        const QString hotSql = buildCrdbHotRangesSql(25);
        QVERIFY(hotSql.contains(QStringLiteral("crdb_internal.hot_ranges")));
        QVERIFY(hotSql.contains(QStringLiteral("ORDER BY qps DESC")));
        QVERIFY(hotSql.contains(QStringLiteral("LIMIT 25;")));

        const QString statSql = buildCrdbNodeStatementStatsSql(QStringLiteral("checkout"), 40);
        QVERIFY(statSql.contains(QStringLiteral("crdb_internal.node_statement_statistics")));
        QVERIFY(statSql.contains(QStringLiteral("WHERE app_name = 'checkout'")));
        QVERIFY(statSql.contains(QStringLiteral("LIMIT 40;")));

        QCOMPARE(buildCrdbShowClusterQueriesSql(), QStringLiteral("SHOW CLUSTER QUERIES;"));
        QCOMPARE(buildCrdbCancelQuerySql(QStringLiteral("17a2b3c4-d5e6_01")),
                 QStringLiteral("CANCEL QUERY '17a2b3c4-d5e6_01';"));

        QCOMPARE(buildCrdbClusterSettingsSql(), QStringLiteral("SHOW CLUSTER SETTINGS;"));
        const QString filteredSettings = buildCrdbClusterSettingsSql(QStringLiteral("kv.range"));
        QVERIFY(filteredSettings.contains(QStringLiteral("SHOW ALL CLUSTER SETTINGS")));
        QVERIFY(filteredSettings.contains(QStringLiteral("ILIKE '%kv.range%'")));

        const QString backupSql = buildCrdbBackupSql(
            QStringLiteral("shop"),
            QStringLiteral("s3://my-bucket/bkp?AWS_ACCESS_KEY_ID=AKIA123&AWS_SECRET_ACCESS_KEY=SuperSecret!"),
            true);
        QVERIFY(backupSql.startsWith(QStringLiteral("BACKUP DATABASE \"shop\" INTO 's3://my-bucket/bkp?")));
        QVERIFY(backupSql.contains(QStringLiteral("WITH revision_history;")));
        QVERIFY(!backupSql.contains(QStringLiteral("AKIA123")));
        QVERIFY(!backupSql.contains(QStringLiteral("SuperSecret!")));
        QVERIFY(backupSql.contains(QStringLiteral("AWS_SECRET_ACCESS_KEY=<PASSWORD>")));

        const QString restoreSql = buildCrdbRestoreSql(
            QStringLiteral("shop"),
            QStringLiteral("azure://container/path?AZURE_ACCOUNT_KEY=RawKey999"));
        QVERIFY(restoreSql.contains(QStringLiteral("RESTORE DATABASE \"shop\" FROM LATEST IN")));
        QVERIFY(!restoreSql.contains(QStringLiteral("RawKey999")));
        QVERIFY(restoreSql.contains(QStringLiteral("AZURE_ACCOUNT_KEY=<PASSWORD>")));
    }

    void yugabyteSqlBuildersAndRedactedCli() {
        const QString serversSql = buildYbServersSql(300);
        QVERIFY(serversSql.contains(QStringLiteral("yb_servers()")));
        QVERIFY(serversSql.contains(QStringLiteral("LIMIT 300;")));

        const QString connsSql = buildYbActiveNodeConnectionsSql(50);
        QVERIFY(connsSql.contains(QStringLiteral("pg_stat_activity")));
        QVERIFY(connsSql.contains(QStringLiteral("LIMIT 50;")));

        const QString tblSql = buildYbTableStatsAndPropertiesSql(QStringLiteral("public"), 80);
        QVERIFY(tblSql.contains(QStringLiteral("pg_stat_user_tables")));
        QVERIFY(tblSql.contains(QStringLiteral("yb_table_properties")));
        QVERIFY(tblSql.contains(QStringLiteral("WHERE st.schemaname = 'public'")));
        QVERIFY(tblSql.contains(QStringLiteral("LIMIT 80;")));

        const QString splitSql = buildYbSplitTabletsSql(
            QStringLiteral("public"), QStringLiteral("orders"), 16, QStringLiteral("id BIGINT PRIMARY KEY"));
        QVERIFY(splitSql.contains(QStringLiteral("CREATE TABLE \"public\".\"orders\"")));
        QVERIFY(splitSql.contains(QStringLiteral("SPLIT INTO 16 TABLETS;")));

        const QString statSql = buildYbStatStatementsSql(30);
        QVERIFY(statSql.contains(QStringLiteral("pg_stat_statements")));
        QVERIFY(statSql.contains(QStringLiteral("ORDER BY mean_exec_time DESC")));
        QVERIFY(statSql.contains(QStringLiteral("LIMIT 30;")));

        const QString lockSql = buildYbLockWaitChainSql(75);
        QVERIFY(lockSql.contains(QStringLiteral("pg_catalog.pg_locks")));
        QVERIFY(lockSql.contains(QStringLiteral("LIMIT 75;")));

        QCOMPARE(buildYbTerminateBackendSql(12345),
                 QStringLiteral("SELECT pg_terminate_backend(12345);"));

        const QString settingsSql = buildYbKeySettingsSql();
        QVERIFY(settingsSql.contains(QStringLiteral("FROM pg_settings")));
        QVERIFY(settingsSql.contains(QStringLiteral("yb_%")));

        ConnectionProfile ybProfile;
        ybProfile.driver = DatabaseKind::YugabyteDb;
        ybProfile.host = QStringLiteral("10.1.2.3");
        ybProfile.port = 5433;
        ybProfile.user = QStringLiteral("yugabyte");
        ybProfile.password = QStringLiteral("TopSecretPlainPassword!");

        const QString dumpCmd = buildYbDumpCommand(
            ybProfile, QStringLiteral("appdb"), QStringLiteral("/backups/appdb.sql"));
        QVERIFY(dumpCmd.contains(QStringLiteral("PGPASSWORD='<PASSWORD>' ysql_dump")));
        QVERIFY(dumpCmd.contains(QStringLiteral("-h '10.1.2.3' -p 5433 -U 'yugabyte' -d 'appdb'")));
        QVERIFY(!dumpCmd.contains(QStringLiteral("TopSecretPlainPassword!")));

        const QString adminCmd = buildYbAdminBackupCommand(
            QStringLiteral("10.1.2.1:7100,10.1.2.2:7100"),
            QStringLiteral("appdb"),
            QStringLiteral("/backups/snap"));
        QVERIFY(adminCmd.contains(QStringLiteral("yb-admin --master_addresses")));
        QVERIFY(adminCmd.contains(QStringLiteral("create_snapshot 'ysql.appdb'")));
        QVERIFY(adminCmd.contains(QStringLiteral("export_snapshot '<SNAPSHOT_ID>' '/backups/snap'")));
    }

    void validationRejectsInvalidInputs() {
        QVERIFY_EXCEPTION_THROWN(quoteNewSqlIdentifier(QString{}), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(quoteNewSqlIdentifier(QStringLiteral("bad\nname")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(quoteNewSqlIdentifier(QString(129, QLatin1Char('a'))), std::runtime_error);

        QVERIFY_EXCEPTION_THROWN(buildCrdbCancelQuerySql(QString{}), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildCrdbCancelQuerySql(QStringLiteral("abc'; DROP TABLE x;--")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildCrdbCancelQuerySql(QStringLiteral("has space")), std::runtime_error);

        QVERIFY_EXCEPTION_THROWN(buildYbTerminateBackendSql(0), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildYbTerminateBackendSql(-7), std::runtime_error);

        QVERIFY_EXCEPTION_THROWN(
            buildYbSplitTabletsSql(QStringLiteral("public"), QStringLiteral("t"), 0), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(
            buildYbSplitTabletsSql(QStringLiteral("public"), QStringLiteral("t"), 2000), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(
            buildYbSplitTabletsSql(QStringLiteral("public"), QStringLiteral("t"), 4, QStringLiteral("id INT; DROP TABLE t")),
            std::runtime_error);

        QVERIFY_EXCEPTION_THROWN(
            buildCrdbBackupSql(QStringLiteral("db"), QStringLiteral("file:///tmp/bad")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(
            buildCrdbRestoreSql(QStringLiteral("db"), QStringLiteral("ftp://host/bkp")), std::runtime_error);

        ConnectionProfile badProfile;
        badProfile.host = QStringLiteral("127.0.0.1;whoami");
        badProfile.user = QStringLiteral("yugabyte");
        QVERIFY_EXCEPTION_THROWN(
            buildYbDumpCommand(badProfile, QStringLiteral("db"), QStringLiteral("/tmp/a.sql")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(
            buildYbAdminBackupCommand(QStringLiteral("127.0.0.1:7100"), QStringLiteral("db"), QStringLiteral("/tmp/a | rm")),
            std::runtime_error);

        QCOMPARE(redactNewSqlSecrets(QStringLiteral("postgres://admin:S3cr3t@db.local:26257/defaultdb")),
                 QStringLiteral("postgres://admin:<PASSWORD>@db.local:26257/defaultdb"));
    }

    void queryResultParsers() {
        // CockroachDB node status
        QueryResult crdbNodesRes;
        crdbNodesRes.columns = QStringList{
            QStringLiteral("node_id"), QStringLiteral("address"), QStringLiteral("locality"),
            QStringLiteral("build_tag"), QStringLiteral("is_live"), QStringLiteral("ranges"),
            QStringLiteral("leases"), QStringLiteral("capacity_bytes"), QStringLiteral("used_bytes"),
            QStringLiteral("available_bytes"), QStringLiteral("started_at")};
        crdbNodesRes.rows.append(QVector<QVariant>{
            1, QStringLiteral("10.0.0.1:26257"), QStringLiteral("region=us-east"),
            QStringLiteral("v24.3.0"), true, 128, 42,
            qint64(107374182400LL), qint64(21474836480LL), qint64(85899345920LL),
            QStringLiteral("2026-01-01 00:00:00")});
        const auto crdbNodes = parseCrdbNodeStatus(crdbNodesRes);
        QCOMPARE(int(crdbNodes.size()), 1);
        QCOMPARE(crdbNodes.at(0).nodeId, qint64(1));
        QVERIFY(crdbNodes.at(0).isLive);
        QCOMPARE(crdbNodes.at(0).leases, qint64(42));

        // YugabyteDB servers & connections
        QueryResult ybSrvRes;
        ybSrvRes.columns = QStringList{
            QStringLiteral("host"), QStringLiteral("port"), QStringLiteral("num_connections"),
            QStringLiteral("node_type"), QStringLiteral("cloud"), QStringLiteral("region"),
            QStringLiteral("zone"), QStringLiteral("public_ip"), QStringLiteral("uuid")};
        ybSrvRes.rows.append(QVector<QVariant>{
            QStringLiteral("10.1.0.1"), 5433, 18, QStringLiteral("primary"),
            QStringLiteral("aws"), QStringLiteral("us-west-2"), QStringLiteral("us-west-2a"),
            QStringLiteral("54.1.2.3"), QStringLiteral("uuid-1")});
        const auto ybServers = parseYbServers(ybSrvRes);
        QCOMPARE(int(ybServers.size()), 1);
        QCOMPARE(ybServers.at(0).numConnections, qint64(18));
        QCOMPARE(ybServers.at(0).zone, QStringLiteral("us-west-2a"));

        QueryResult ybConnRes;
        ybConnRes.columns = QStringList{
            QStringLiteral("application_name"), QStringLiteral("database_name"),
            QStringLiteral("user_name"), QStringLiteral("state"), QStringLiteral("connection_count")};
        ybConnRes.rows.append(QVector<QVariant>{
            QStringLiteral("api"), QStringLiteral("yugabyte"), QStringLiteral("yugabyte"),
            QStringLiteral("active"), 12});
        const auto ybConns = parseYbActiveNodeConnections(ybConnRes);
        QCOMPARE(int(ybConns.size()), 1);
        QCOMPARE(ybConns.at(0).connectionCount, qint64(12));

        // CockroachDB ranges (with MB conversion) & hot ranges
        QueryResult rangeRes;
        rangeRes.columns = QStringList{
            QStringLiteral("range_id"), QStringLiteral("database_name"), QStringLiteral("schema_name"),
            QStringLiteral("table_name"), QStringLiteral("start_pretty"), QStringLiteral("end_pretty"),
            QStringLiteral("lease_holder"), QStringLiteral("replicas"), QStringLiteral("range_size_mb")};
        rangeRes.rows.append(QVector<QVariant>{
            77, QStringLiteral("shop"), QStringLiteral("public"), QStringLiteral("orders"),
            QStringLiteral("/Table/100/1"), QStringLiteral("/Table/100/2"), 2,
            QStringLiteral("{1,2,3}"), 64});
        const auto ranges = parseCrdbRanges(rangeRes);
        QCOMPARE(int(ranges.size()), 1);
        QCOMPARE(ranges.at(0).rangeSizeBytes, qint64(64) * 1024 * 1024);

        QueryResult hotRes;
        hotRes.columns = QStringList{
            QStringLiteral("node_id"), QStringLiteral("store_id"), QStringLiteral("range_id"),
            QStringLiteral("database_name"), QStringLiteral("table_name"), QStringLiteral("index_name"),
            QStringLiteral("qps"), QStringLiteral("written_bytes_per_sec"), QStringLiteral("read_bytes_per_sec")};
        hotRes.rows.append(QVector<QVariant>{
            1, 1, 77, QStringLiteral("shop"), QStringLiteral("orders"), QStringLiteral("orders_pkey"),
            1523.5, 4096.0, 8192.0});
        const auto hot = parseCrdbHotRanges(hotRes);
        QCOMPARE(int(hot.size()), 1);
        QCOMPARE(hot.at(0).qps, 1523.5);

        // YugabyteDB table stats
        QueryResult ybTblRes;
        ybTblRes.columns = QStringList{
            QStringLiteral("schema_name"), QStringLiteral("table_name"),
            QStringLiteral("seq_scan"), QStringLiteral("idx_scan"),
            QStringLiteral("n_tup_ins"), QStringLiteral("n_tup_upd"), QStringLiteral("n_tup_del"),
            QStringLiteral("n_live_tup"), QStringLiteral("num_tablets"), QStringLiteral("colocation_info")};
        ybTblRes.rows.append(QVector<QVariant>{
            QStringLiteral("public"), QStringLiteral("orders"), 4, 2500, 100, 50, 2, 10000, 8,
            QStringLiteral("sharded")});
        const auto ybTbls = parseYbTableTabletStats(ybTblRes);
        QCOMPARE(int(ybTbls.size()), 1);
        QCOMPARE(ybTbls.at(0).numTablets, qint64(8));

        // CRDB stats & cluster queries
        QueryResult crdbStatRes;
        crdbStatRes.columns = QStringList{
            QStringLiteral("key"), QStringLiteral("query"), QStringLiteral("app_name"),
            QStringLiteral("exec_count"), QStringLiteral("avg_latency_ms"), QStringLiteral("max_latency_ms"),
            QStringLiteral("rows_count"), QStringLiteral("contention_ms"), QStringLiteral("max_mem_bytes")};
        crdbStatRes.rows.append(QVector<QVariant>{
            QStringLiteral("fp-1"), QStringLiteral("SELECT 1"), QStringLiteral("api"),
            100, 4.5, 12.0, 100, 0.8, 65536});
        const auto crdbStats = parseCrdbStatementStats(crdbStatRes);
        QCOMPARE(int(crdbStats.size()), 1);
        QCOMPARE(crdbStats.at(0).contentionMs, 0.8);

        QueryResult crdbQRes;
        crdbQRes.columns = QStringList{
            QStringLiteral("query_id"), QStringLiteral("node_id"), QStringLiteral("user_name"),
            QStringLiteral("application_name"), QStringLiteral("start"), QStringLiteral("query"),
            QStringLiteral("phase")};
        crdbQRes.rows.append(QVector<QVariant>{
            QStringLiteral("q-99"), 1, QStringLiteral("root"), QStringLiteral("svc"),
            QStringLiteral("2026-01-01 00:00:01"), QStringLiteral("SELECT * FROM orders"),
            QStringLiteral("executing")});
        const auto crdbQs = parseCrdbClusterQueries(crdbQRes);
        QCOMPARE(int(crdbQs.size()), 1);
        QCOMPARE(crdbQs.at(0).queryId, QStringLiteral("q-99"));

        // YB statements & locks
        QueryResult ybStatRes;
        ybStatRes.columns = QStringList{
            QStringLiteral("query_id"), QStringLiteral("query"), QStringLiteral("calls"),
            QStringLiteral("total_exec_time_ms"), QStringLiteral("mean_exec_time_ms"),
            QStringLiteral("max_exec_time_ms"), QStringLiteral("rows")};
        ybStatRes.rows.append(QVector<QVariant>{
            QStringLiteral("42"), QStringLiteral("SELECT 1"), 50, 250.0, 5.0, 15.0, 50});
        const auto ybStats = parseYbStatStatements(ybStatRes);
        QCOMPARE(int(ybStats.size()), 1);
        QCOMPARE(ybStats.at(0).meanExecTimeMs, 5.0);

        QueryResult ybLockRes;
        ybLockRes.columns = QStringList{
            QStringLiteral("blocked_pid"), QStringLiteral("blocked_user"), QStringLiteral("blocked_query"),
            QStringLiteral("blocking_pid"), QStringLiteral("blocking_user"), QStringLiteral("blocking_query"),
            QStringLiteral("lock_type"), QStringLiteral("mode")};
        ybLockRes.rows.append(QVector<QVariant>{
            200, QStringLiteral("app"), QStringLiteral("UPDATE t SET x=1"),
            101, QStringLiteral("app"), QStringLiteral("BEGIN; UPDATE t SET x=2"),
            QStringLiteral("transactionid"), QStringLiteral("ShareLock")});
        const auto ybLocks = parseYbLockWaitChain(ybLockRes);
        QCOMPARE(int(ybLocks.size()), 1);
        QCOMPARE(ybLocks.at(0).blockingPid, qint64(101));

        // Settings
        QueryResult setRes;
        setRes.columns = QStringList{
            QStringLiteral("name"), QStringLiteral("setting"),
            QStringLiteral("vartype"), QStringLiteral("short_desc")};
        setRes.rows.append(QVector<QVariant>{
            QStringLiteral("yb_enable_optimizer_statistics"), QStringLiteral("on"),
            QStringLiteral("bool"), QStringLiteral("Enable optimizer stats")});
        const auto settings = parseNewSqlSettings(setRes);
        QCOMPARE(int(settings.size()), 1);
        QCOMPARE(settings.at(0).variable, QStringLiteral("yb_enable_optimizer_statistics"));
    }

    void dialogPagesPreviewsAndThemesDualEngine() {
        const QString originalTheme = currentThemeId();
        const QStringList themes = QStringList{
            QStringLiteral("light"),
            QStringLiteral("dark"),
            QStringLiteral("light-yellow"),
            QStringLiteral("light-green")
        };

        // CockroachDB dialog
        {
            ConnectionProfile profile;
            profile.name = QStringLiteral("Test CRDB");
            profile.driver = DatabaseKind::CockroachDb;
            profile.host = QStringLiteral("127.0.0.1");
            profile.port = 26257;
            profile.database = QStringLiteral("shop");
            profile.user = QStringLiteral("root");

            QPointer<ui::NewSqlToolsDialog> dlg(new ui::NewSqlToolsDialog(profile));
            QVERIFY(!dlg.isNull());
            QVERIFY(dlg->testAttribute(Qt::WA_DeleteOnClose));
            QCOMPARE(dlg->engine(), NewSqlEngine::CockroachDb);

            auto *badge = dlg->findChild<QLabel *>(QStringLiteral("newSqlEngineBadge"));
            auto *sidebar = dlg->findChild<QListWidget *>(QStringLiteral("newSqlSidebar"));
            auto *pages = dlg->findChild<QStackedWidget *>(QStringLiteral("newSqlPages"));
            auto *console = dlg->findChild<QPlainTextEdit *>(QStringLiteral("newSqlConsole"));
            QVERIFY(badge && sidebar && pages && console);
            QCOMPARE(badge->text(), QStringLiteral("CockroachDB"));
            QCOMPARE(pages->count(), 4);

            for (int i = 0; i < 4; ++i) {
                sidebar->setCurrentRow(i);
                QCOMPARE(pages->currentIndex(), i);
                QCOMPARE(dlg->currentPageIndex(), i);
            }

            dlg->switchToPage(0);
            dlg->findChild<QPushButton *>(QStringLiteral("newSqlPreviewNodesBtn"))->click();
            QVERIFY(console->toPlainText().contains(QStringLiteral("crdb_internal.kv_node_status")));

            dlg->switchToPage(2);
            dlg->setCancelTarget(QStringLiteral("query-abc-123"));
            dlg->findChild<QPushButton *>(QStringLiteral("newSqlPreviewCancelBtn"))->click();
            QVERIFY(console->toPlainText().contains(QStringLiteral("CANCEL QUERY 'query-abc-123';")));

            dlg->switchToPage(3);
            dlg->setBackupFormValues(
                QStringLiteral("shop"),
                QStringLiteral("s3://bkt/p?AWS_SECRET_ACCESS_KEY=LeakedSecret"),
                true);
            dlg->findChild<QPushButton *>(QStringLiteral("newSqlPreviewBackupBtn"))->click();
            QVERIFY(console->toPlainText().contains(QStringLiteral("BACKUP DATABASE \"shop\" INTO")));
            QVERIFY(!console->toPlainText().contains(QStringLiteral("LeakedSecret")));

            for (int i = 0; i < int(themes.size()); ++i) {
                setCurrentThemeId(themes.at(i));
                ui::notifyThemeRefreshes();
                dlg->refreshThemeStyles();
                QCoreApplication::processEvents();
            }

            dlg->close();
            QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
            QVERIFY(dlg.isNull());
        }

        // YugabyteDB dialog
        {
            ConnectionProfile profile;
            profile.name = QStringLiteral("Test YB");
            profile.driver = DatabaseKind::YugabyteDb;
            profile.host = QStringLiteral("127.0.0.1");
            profile.port = 5433;
            profile.database = QStringLiteral("appdb");
            profile.user = QStringLiteral("yugabyte");
            profile.password = QStringLiteral("ShouldNeverAppear!");

            QPointer<ui::NewSqlToolsDialog> dlg(new ui::NewSqlToolsDialog(profile));
            QVERIFY(!dlg.isNull());
            QCOMPARE(dlg->engine(), NewSqlEngine::YugabyteDb);

            auto *badge = dlg->findChild<QLabel *>(QStringLiteral("newSqlEngineBadge"));
            auto *sidebar = dlg->findChild<QListWidget *>(QStringLiteral("newSqlSidebar"));
            auto *pages = dlg->findChild<QStackedWidget *>(QStringLiteral("newSqlPages"));
            auto *console = dlg->findChild<QPlainTextEdit *>(QStringLiteral("newSqlConsole"));
            QVERIFY(badge && sidebar && pages && console);
            QCOMPARE(badge->text(), QStringLiteral("YugabyteDB"));
            QCOMPARE(pages->count(), 4);

            for (int i = 0; i < 4; ++i) {
                sidebar->setCurrentRow(i);
                QCOMPARE(pages->currentIndex(), i);
            }

            dlg->switchToPage(0);
            dlg->findChild<QPushButton *>(QStringLiteral("newSqlPreviewNodesBtn"))->click();
            QVERIFY(console->toPlainText().contains(QStringLiteral("yb_servers()")));

            dlg->switchToPage(1);
            dlg->setSplitTabletFormValues(QStringLiteral("public"), QStringLiteral("orders"), 8);
            dlg->findChild<QPushButton *>(QStringLiteral("newSqlPreviewHotOrSplitBtn"))->click();
            QVERIFY(console->toPlainText().contains(QStringLiteral("SPLIT INTO 8 TABLETS;")));

            dlg->switchToPage(2);
            dlg->setCancelTarget(QStringLiteral("4321"));
            dlg->findChild<QPushButton *>(QStringLiteral("newSqlPreviewCancelBtn"))->click();
            QVERIFY(console->toPlainText().contains(QStringLiteral("SELECT pg_terminate_backend(4321);")));

            dlg->switchToPage(3);
            dlg->setBackupFormValues(QStringLiteral("appdb"), QStringLiteral("/backups/appdb.sql"));
            dlg->findChild<QPushButton *>(QStringLiteral("newSqlPreviewBackupBtn"))->click();
            QVERIFY(console->toPlainText().contains(QStringLiteral("PGPASSWORD='<PASSWORD>' ysql_dump")));
            QVERIFY(!console->toPlainText().contains(QStringLiteral("ShouldNeverAppear!")));

            for (int i = 0; i < int(themes.size()); ++i) {
                setCurrentThemeId(themes.at(i));
                ui::notifyThemeRefreshes();
                dlg->refreshThemeStyles();
                QCoreApplication::processEvents();
            }

            dlg->close();
            QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
            QVERIFY(dlg.isNull());
        }

        setCurrentThemeId(originalTheme);
        ui::notifyThemeRefreshes();
    }
};

QTEST_MAIN(NewSqlDbaTest)
#include "newsql_dba_test.moc"
