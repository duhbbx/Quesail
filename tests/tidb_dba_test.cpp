// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/tidb_dba.hpp"
#include "quesail/ui_theme.hpp"
#include "theme_style.hpp"
#include "tidb_tools_dialog.hpp"

#include <QApplication>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QStackedWidget>
#include <QtTest/QtTest>
#include <limits>
#include <stdexcept>

using namespace quesail;

class TidbDbaTest final : public QObject {
    Q_OBJECT

private slots:
    void identifierQuotingAndSqlBuilders() {
        QCOMPARE(quoteTidbIdentifier(QStringLiteral("orders")), QStringLiteral("`orders`"));
        QCOMPARE(quoteTidbIdentifier(QStringLiteral("my`db")), QStringLiteral("`my``db`"));

        const QString clusterSql = buildTidbClusterInfoSql();
        QVERIFY(clusterSql.contains(QStringLiteral("INFORMATION_SCHEMA.CLUSTER_INFO")));
        QVERIFY(clusterSql.contains(QStringLiteral("STATUS_ADDRESS")));
        QVERIFY(clusterSql.contains(QStringLiteral("GIT_HASH")));

        const QString storeSql = buildTidbStoreStatusSql();
        QVERIFY(storeSql.contains(QStringLiteral("INFORMATION_SCHEMA.TIKV_STORE_STATUS")));
        QVERIFY(storeSql.contains(QStringLiteral("LEADER_COUNT")));
        QVERIFY(storeSql.contains(QStringLiteral("REGION_SIZE")));

        const QString regionSql = buildTidbRegionStatusSql(
            QStringLiteral("app'db"), QStringLiteral("ord\\ers"), 999);
        QVERIFY(regionSql.contains(QStringLiteral("INFORMATION_SCHEMA.TIKV_REGION_STATUS")));
        QVERIFY(regionSql.contains(QStringLiteral("DB_NAME = 'app''db'")));
        QVERIFY(regionSql.contains(QStringLiteral("TABLE_NAME = 'ord\\\\ers'")));
        QVERIFY(regionSql.contains(QStringLiteral("LIMIT 500;")));

        const QString hotReadSql = buildTidbHotRegionsSql(QStringLiteral("read"), 0);
        QVERIFY(hotReadSql.contains(QStringLiteral("INFORMATION_SCHEMA.TIDB_HOT_REGIONS")));
        QVERIFY(hotReadSql.contains(QStringLiteral("WHERE TYPE = 'read'")));
        QVERIFY(hotReadSql.contains(QStringLiteral("LIMIT 1;")));

        const QString hotAllSql = buildTidbHotRegionsSql(QStringLiteral("all"), 25);
        QVERIFY(!hotAllSql.contains(QStringLiteral("WHERE TYPE =")));
        QVERIFY(hotAllSql.contains(QStringLiteral("LIMIT 25;")));

        const QString sumSql = buildTidbStatementsSummarySql(
            QStringLiteral("shop"), QStringLiteral("exec_count"), 30);
        QVERIFY(sumSql.contains(QStringLiteral("INFORMATION_SCHEMA.STATEMENTS_SUMMARY")));
        QVERIFY(sumSql.contains(QStringLiteral("AVG_LATENCY / 1000000.0 AS avg_latency_ms")));
        QVERIFY(sumSql.contains(QStringLiteral("MAX_LATENCY / 1000000.0 AS max_latency_ms")));
        QVERIFY(sumSql.contains(QStringLiteral("WHERE SCHEMA_NAME = 'shop'")));
        QVERIFY(sumSql.contains(QStringLiteral("ORDER BY EXEC_COUNT DESC")));
        QVERIFY(sumSql.contains(QStringLiteral("LIMIT 30;")));

        const QString slowSql = buildTidbSlowQuerySql(1.25, 40);
        QVERIFY(slowSql.contains(QStringLiteral("INFORMATION_SCHEMA.SLOW_QUERY")));
        QVERIFY(slowSql.contains(QStringLiteral("WHERE Query_time >= 1.250")));
        QVERIFY(slowSql.contains(QStringLiteral("LIMIT 40;")));

        const QString explainSql = buildTidbExplainAnalyzeSql(
            QStringLiteral("SELECT * FROM orders WHERE note = 'a;b';"));
        QCOMPARE(explainSql,
                 QStringLiteral("EXPLAIN ANALYZE SELECT * FROM orders WHERE note = 'a;b';"));

        const QString tfQuery = buildTidbTiFlashReplicaSql(QStringLiteral("analytics"));
        QVERIFY(tfQuery.contains(QStringLiteral("INFORMATION_SCHEMA.TIFLASH_REPLICA")));
        QVERIFY(tfQuery.contains(QStringLiteral("WHERE TABLE_SCHEMA = 'analytics'")));

        QCOMPARE(buildTidbSetTiFlashReplicaSql(QStringLiteral("app`db"), QStringLiteral("events"), 2),
                 QStringLiteral("ALTER TABLE `app``db`.`events` SET TIFLASH REPLICA 2;"));
        QCOMPARE(buildTidbSetTiFlashReplicaSql(
                     QStringLiteral("app"), QStringLiteral("events"), 3, QStringLiteral("'zone','host'")),
                 QStringLiteral("ALTER TABLE `app`.`events` SET TIFLASH REPLICA 3 LOCATION LABELS '''zone'',''host''';"));
        QCOMPARE(buildTidbSetTiFlashReplicaSql(
                     QStringLiteral("app"), QStringLiteral("events"), 0, QStringLiteral("'zone'")),
                 QStringLiteral("ALTER TABLE `app`.`events` SET TIFLASH REPLICA 0;"));

        QCOMPARE(buildTidbShowDdlJobsSql(500), QStringLiteral("ADMIN SHOW DDL JOBS 200;"));
        QCOMPARE(buildTidbShowDdlJobsSql(0), QStringLiteral("ADMIN SHOW DDL JOBS 1;"));
        QCOMPARE(buildTidbShowDdlJobsSql(15), QStringLiteral("ADMIN SHOW DDL JOBS 15;"));
        QCOMPARE(buildTidbCancelDdlJobSql(9876543210LL),
                 QStringLiteral("ADMIN CANCEL DDL JOBS 9876543210;"));
    }

    void validationRejectsBadInputs() {
        QVERIFY_EXCEPTION_THROWN(quoteTidbIdentifier(QString{}), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(quoteTidbIdentifier(QStringLiteral("   ")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(quoteTidbIdentifier(QStringLiteral("bad\nname")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(quoteTidbIdentifier(QString(129, QLatin1Char('a'))), std::runtime_error);

        QVERIFY_EXCEPTION_THROWN(buildTidbRegionStatusSql(QStringLiteral("db\tbad")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildTidbHotRegionsSql(QStringLiteral("delete")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildTidbSlowQuerySql(-0.5, 10), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildTidbSlowQuerySql(std::numeric_limits<double>::quiet_NaN(), 10), std::runtime_error);

        QVERIFY_EXCEPTION_THROWN(buildTidbExplainAnalyzeSql(QStringLiteral("   ;  ")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildTidbExplainAnalyzeSql(QStringLiteral("SELECT 1; DROP TABLE t")), std::runtime_error);

        QVERIFY_EXCEPTION_THROWN(buildTidbSetTiFlashReplicaSql(QStringLiteral("db"), QStringLiteral("t"), -1), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildTidbSetTiFlashReplicaSql(QStringLiteral("db"), QStringLiteral("t"), 11), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildTidbSetTiFlashReplicaSql(QString{}, QStringLiteral("t"), 1), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildTidbSetTiFlashReplicaSql(QStringLiteral("db"), QString{}, 1), std::runtime_error);

        QVERIFY_EXCEPTION_THROWN(buildTidbCancelDdlJobSql(0), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildTidbCancelDdlJobSql(-42), std::runtime_error);
    }

    void queryResultParsers() {
        // Cluster info
        QueryResult clusterRes;
        clusterRes.columns = QStringList{
            QStringLiteral("TYPE"), QStringLiteral("INSTANCE"), QStringLiteral("STATUS_ADDRESS"),
            QStringLiteral("VERSION"), QStringLiteral("GIT_HASH"), QStringLiteral("START_TIME"),
            QStringLiteral("UPTIME")};
        clusterRes.rows.append(QVector<QVariant>{
            QStringLiteral("tidb"), QStringLiteral("10.0.0.1:4000"), QStringLiteral("10.0.0.1:10080"),
            QStringLiteral("v8.1.0"), QStringLiteral("abcdef12"), QStringLiteral("2026-01-01 00:00:00"),
            QStringLiteral("12h30m")});
        const auto nodes = parseTidbClusterInfo(clusterRes);
        QCOMPARE(int(nodes.size()), 1);
        QCOMPARE(nodes.at(0).type, QStringLiteral("tidb"));
        QCOMPARE(nodes.at(0).instance, QStringLiteral("10.0.0.1:4000"));
        QCOMPARE(nodes.at(0).gitHash, QStringLiteral("abcdef12"));

        // Store status
        QueryResult storeRes;
        storeRes.columns = QStringList{
            QStringLiteral("STORE_ID"), QStringLiteral("ADDRESS"), QStringLiteral("STORE_STATE_NAME"),
            QStringLiteral("CAPACITY"), QStringLiteral("AVAILABLE"), QStringLiteral("LEADER_COUNT"),
            QStringLiteral("LEADER_SIZE"), QStringLiteral("REGION_COUNT"), QStringLiteral("REGION_SIZE"),
            QStringLiteral("LABEL")};
        storeRes.rows.append(QVector<QVariant>{
            qint64(1), QStringLiteral("10.0.0.2:20160"), QStringLiteral("Up"),
            QStringLiteral("500GiB"), QStringLiteral("420GiB"), qint64(120),
            qint64(2048), qint64(360), qint64(6144), QStringLiteral("zone=a")});
        const auto stores = parseTidbStoreStatus(storeRes);
        QCOMPARE(int(stores.size()), 1);
        QCOMPARE(stores.at(0).storeId, qint64(1));
        QCOMPARE(stores.at(0).regionCount, qint64(360));
        QCOMPARE(stores.at(0).label, QStringLiteral("zone=a"));

        // Region status
        QueryResult regRes;
        regRes.columns = QStringList{
            QStringLiteral("REGION_ID"), QStringLiteral("DB_NAME"), QStringLiteral("TABLE_NAME"),
            QStringLiteral("INDEX_NAME"), QStringLiteral("APPROXIMATE_SIZE"), QStringLiteral("APPROXIMATE_KEYS"),
            QStringLiteral("WRITTEN_BYTES"), QStringLiteral("READ_BYTES")};
        regRes.rows.append(QVector<QVariant>{
            qint64(1001), QStringLiteral("shop"), QStringLiteral("orders"), QStringLiteral("idx_user"),
            qint64(96), qint64(500000), qint64(102400), qint64(204800)});
        const auto regions = parseTidbRegionStatus(regRes);
        QCOMPARE(int(regions.size()), 1);
        QCOMPARE(regions.at(0).regionId, qint64(1001));
        QCOMPARE(regions.at(0).readBytes, qint64(204800));

        // Hot regions
        QueryResult hotRes;
        hotRes.columns = QStringList{
            QStringLiteral("TYPE"), QStringLiteral("TABLE_NAME"), QStringLiteral("INDEX_NAME"),
            QStringLiteral("REGION_ID"), QStringLiteral("STORE_ID"), QStringLiteral("IS_LEADER"),
            QStringLiteral("FLOW_BYTES"), QStringLiteral("FLOW_KEYS"), QStringLiteral("HOT_DEGREE")};
        hotRes.rows.append(QVector<QVariant>{
            QStringLiteral("write"), QStringLiteral("orders"), QString{},
            qint64(2002), qint64(4), 1, qint64(8388608), qint64(12000), qint64(9)});
        const auto hot = parseTidbHotRegions(hotRes);
        QCOMPARE(int(hot.size()), 1);
        QVERIFY(hot.at(0).isLeader);
        QCOMPARE(hot.at(0).hotDegree, qint64(9));

        // Statements summary (ns fallback)
        QueryResult sumRes;
        sumRes.columns = QStringList{
            QStringLiteral("DIGEST"), QStringLiteral("DIGEST_TEXT"), QStringLiteral("EXEC_COUNT"),
            QStringLiteral("AVG_LATENCY"), QStringLiteral("MAX_LATENCY"), QStringLiteral("AVG_MEM"),
            QStringLiteral("AVG_COP_TASKS"), QStringLiteral("AVG_TOTAL_KEYS"),
            QStringLiteral("AVG_PROCESSED_KEYS"), QStringLiteral("SCHEMA_NAME")};
        sumRes.rows.append(QVector<QVariant>{
            QStringLiteral("abc123"), QStringLiteral("SELECT * FROM orders WHERE id = ?"),
            qint64(42), qint64(5000000), qint64(25000000), qint64(4096),
            2.5, 100.0, 20.0, QStringLiteral("shop")});
        const auto summaries = parseTidbStatementsSummary(sumRes);
        QCOMPARE(int(summaries.size()), 1);
        QCOMPARE(summaries.at(0).avgLatencyMs, 5.0);
        QCOMPARE(summaries.at(0).maxLatencyMs, 25.0);
        QCOMPARE(summaries.at(0).schemaName, QStringLiteral("shop"));

        // Slow query
        QueryResult slowRes;
        slowRes.columns = QStringList{
            QStringLiteral("Query_time"), QStringLiteral("Process_time"),
            QStringLiteral("Wait_time"), QStringLiteral("Mem_max"), QStringLiteral("Query")};
        slowRes.rows.append(QVector<QVariant>{
            2.345, 1.5, 0.25, qint64(1048576), QStringLiteral("SELECT count(*) FROM orders")});
        const auto slow = parseTidbSlowQuery(slowRes);
        QCOMPARE(int(slow.size()), 1);
        QCOMPARE(slow.at(0).memMax, qint64(1048576));

        // TiFlash replicas
        QueryResult tfRes;
        tfRes.columns = QStringList{
            QStringLiteral("TABLE_SCHEMA"), QStringLiteral("TABLE_NAME"),
            QStringLiteral("REPLICA_COUNT"), QStringLiteral("LOCATION_LABELS"),
            QStringLiteral("AVAILABLE"), QStringLiteral("PROGRESS")};
        tfRes.rows.append(QVector<QVariant>{
            QStringLiteral("shop"), QStringLiteral("orders"), 2,
            QStringLiteral("'zone'"), true, 0.75});
        const auto replicas = parseTidbTiFlashReplicas(tfRes);
        QCOMPARE(int(replicas.size()), 1);
        QVERIFY(replicas.at(0).available);
        QCOMPARE(replicas.at(0).progress, 0.75);

        // DDL jobs
        QueryResult ddlRes;
        ddlRes.columns = QStringList{
            QStringLiteral("JOB_ID"), QStringLiteral("DB_NAME"), QStringLiteral("TABLE_NAME"),
            QStringLiteral("JOB_TYPE"), QStringLiteral("SCHEMA_STATE"), QStringLiteral("SCHEMA_ID"),
            QStringLiteral("TABLE_ID"), QStringLiteral("ROW_COUNT"), QStringLiteral("START_TIME"),
            QStringLiteral("END_TIME"), QStringLiteral("STATE")};
        ddlRes.rows.append(QVector<QVariant>{
            qint64(5000000001LL), QStringLiteral("shop"), QStringLiteral("orders"),
            QStringLiteral("add index"), QStringLiteral("write reorganization"),
            qint64(10), qint64(99), qint64(12345),
            QStringLiteral("2026-01-01 01:00:00"), QString{}, QStringLiteral("running")});
        const auto jobs = parseTidbDdlJobs(ddlRes);
        QCOMPARE(int(jobs.size()), 1);
        QCOMPARE(jobs.at(0).jobId, qint64(5000000001LL));
        QCOMPARE(jobs.at(0).state, QStringLiteral("running"));
    }

    void dialogPagesPreviewsAndThemes() {
        ConnectionProfile profile;
        profile.name = QStringLiteral("Test TiDB");
        profile.driver = DatabaseKind::TiDB;
        profile.host = QStringLiteral("127.0.0.1");
        profile.port = 4000;
        profile.database = QStringLiteral("shop");

        QPointer<ui::TidbToolsDialog> dlg(new ui::TidbToolsDialog(profile));
        QVERIFY(!dlg.isNull());
        QVERIFY(dlg->testAttribute(Qt::WA_DeleteOnClose));

        auto *sidebar = dlg->findChild<QListWidget *>(QStringLiteral("tidbSidebar"));
        auto *pages = dlg->findChild<QStackedWidget *>(QStringLiteral("tidbPages"));
        auto *console = dlg->findChild<QPlainTextEdit *>(QStringLiteral("tidbConsole"));
        QVERIFY(sidebar != nullptr);
        QVERIFY(pages != nullptr);
        QVERIFY(console != nullptr);
        QCOMPARE(pages->count(), 4);

        for (int i = 0; i < 4; ++i) {
            sidebar->setCurrentRow(i);
            QCOMPARE(pages->currentIndex(), i);
            QCOMPARE(dlg->currentPageIndex(), i);
        }

        // TiFlash SQL preview button
        dlg->switchToPage(3);
        dlg->setTiFlashFormValues(QStringLiteral("shop"), QStringLiteral("orders"), 2);
        auto *previewTfBtn = dlg->findChild<QPushButton *>(QStringLiteral("tidbPreviewTiFlashBtn"));
        QVERIFY(previewTfBtn != nullptr);
        previewTfBtn->click();
        QVERIFY(console->toPlainText().contains(
            QStringLiteral("ALTER TABLE `shop`.`orders` SET TIFLASH REPLICA 2;")));

        // Cancel DDL job SQL preview button
        dlg->setCancelDdlJobId(9988776655LL);
        auto *previewCancelBtn = dlg->findChild<QPushButton *>(QStringLiteral("tidbPreviewCancelDdlBtn"));
        QVERIFY(previewCancelBtn != nullptr);
        previewCancelBtn->click();
        QVERIFY(console->toPlainText().contains(
            QStringLiteral("ADMIN CANCEL DDL JOBS 9988776655;")));

        // 4-theme live refresh
        const QString originalTheme = currentThemeId();
        const QStringList themes = QStringList{
            QStringLiteral("light"),
            QStringLiteral("dark"),
            QStringLiteral("light-yellow"),
            QStringLiteral("light-green")
        };
        for (int i = 0; i < int(themes.size()); ++i) {
            setCurrentThemeId(themes.at(i));
            ui::notifyThemeRefreshes();
            dlg->refreshThemeStyles();
            QCoreApplication::processEvents();
        }
        setCurrentThemeId(originalTheme);
        ui::notifyThemeRefreshes();

        dlg->close();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QVERIFY(dlg.isNull());
    }
};

QTEST_MAIN(TidbDbaTest)
#include "tidb_dba_test.moc"
