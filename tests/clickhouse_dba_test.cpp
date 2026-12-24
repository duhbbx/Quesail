// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "clickhouse_tools_dialog.hpp"
#include "quesail/clickhouse_dba.hpp"
#include "quesail/ui_theme.hpp"
#include "theme_style.hpp"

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

class ClickHouseDbaTest final : public QObject {
    Q_OBJECT

private slots:
    void identifierQuotingAndSqlBuilders() {
        QCOMPARE(quoteClickHouseIdentifier(QStringLiteral("events")), QStringLiteral("`events`"));
        QCOMPARE(quoteClickHouseIdentifier(QStringLiteral("my`db")), QStringLiteral("`my``db`"));
        QCOMPARE(quoteClickHouseLiteral(QStringLiteral("a'b\\c")), QStringLiteral("'a''b\\\\c'"));

        const QString partsSql = buildClickHousePartsSummarySql(
            QStringLiteral("app'db"), QStringLiteral("ev\\ents"), 999);
        QVERIFY(partsSql.contains(QStringLiteral("FROM system.parts WHERE active = 1")));
        QVERIFY(partsSql.contains(QStringLiteral("database = 'app''db'")));
        QVERIFY(partsSql.contains(QStringLiteral("table = 'ev\\\\ents'")));
        QVERIFY(partsSql.contains(QStringLiteral("compression_ratio")));
        QVERIFY(partsSql.contains(QStringLiteral("LIMIT 500;")));

        QCOMPARE(buildClickHouseOptimizePartitionSql(
                     QStringLiteral("analytics"), QStringLiteral("events"),
                     QStringLiteral("202601"), true),
                 QStringLiteral("OPTIMIZE TABLE `analytics`.`events` PARTITION ID '202601' FINAL;"));
        QCOMPARE(buildClickHouseOptimizePartitionSql(
                     QStringLiteral("analytics"), QStringLiteral("events"),
                     QString{}, false),
                 QStringLiteral("OPTIMIZE TABLE `analytics`.`events`;"));
        QCOMPARE(buildClickHouseDetachPartitionSql(
                     QStringLiteral("analytics"), QStringLiteral("events"),
                     QStringLiteral("202601")),
                 QStringLiteral("ALTER TABLE `analytics`.`events` DETACH PARTITION ID '202601';"));
        QCOMPARE(buildClickHouseAttachPartitionSql(
                     QStringLiteral("analytics"), QStringLiteral("events"),
                     QStringLiteral("202601")),
                 QStringLiteral("ALTER TABLE `analytics`.`events` ATTACH PARTITION ID '202601';"));
        QCOMPARE(buildClickHouseDropPartitionSql(
                     QStringLiteral("analytics"), QStringLiteral("events"),
                     QStringLiteral("202601")),
                 QStringLiteral("ALTER TABLE `analytics`.`events` DROP PARTITION ID '202601';"));

        const QString mergesSql = buildClickHouseMergesSql(QStringLiteral("analytics"), 0);
        QVERIFY(mergesSql.contains(QStringLiteral("FROM system.merges WHERE database = 'analytics'")));
        QVERIFY(mergesSql.contains(QStringLiteral("LIMIT 1;")));

        const QString mutSql = buildClickHouseMutationsSql(QStringLiteral("analytics"), true, 25);
        QVERIFY(mutSql.contains(QStringLiteral("FROM system.mutations")));
        QVERIFY(mutSql.contains(QStringLiteral("database = 'analytics'")));
        QVERIFY(mutSql.contains(QStringLiteral("is_done = 0")));
        QVERIFY(mutSql.contains(QStringLiteral("LIMIT 25;")));

        QCOMPARE(buildClickHouseKillMutationSql(
                     QStringLiteral("analytics"), QStringLiteral("events"),
                     QStringLiteral("mutation_42.txt")),
                 QStringLiteral("KILL MUTATION WHERE database = 'analytics' AND table = 'events' AND mutation_id = 'mutation_42.txt';"));

        const QString repSql = buildClickHouseDbaReplicasSql(QStringLiteral("analytics"), 50);
        QVERIFY(repSql.contains(QStringLiteral("FROM system.replicas WHERE database = 'analytics'")));
        QVERIFY(repSql.contains(QStringLiteral("active_replicas, total_replicas")));

        const QString rqSql = buildClickHouseReplicationQueueSql(
            QStringLiteral("analytics"), QStringLiteral("events"), 40);
        QVERIFY(rqSql.contains(QStringLiteral("FROM system.replication_queue")));
        QVERIFY(rqSql.contains(QStringLiteral("table = 'events'")));

        const QString cluSql = buildClickHouseClustersSql(QStringLiteral("default"), 100);
        QVERIFY(cluSql.contains(QStringLiteral("FROM system.clusters WHERE cluster = 'default'")));

        const QString diskSql = buildClickHouseDisksSql(500);
        QVERIFY(diskSql.contains(QStringLiteral("FROM system.disks")));
        QVERIFY(diskSql.contains(QStringLiteral("LIMIT 200;")));

        const QString qlMemSql = buildClickHouseQueryLogSql(QStringLiteral("memory"), 250.0, 30);
        QVERIFY(qlMemSql.contains(QStringLiteral("FROM system.query_log")));
        QVERIFY(qlMemSql.contains(QStringLiteral("query_duration_ms >= 250")));
        QVERIFY(qlMemSql.contains(QStringLiteral("ORDER BY memory_usage DESC")));
        QVERIFY(qlMemSql.contains(QStringLiteral("LIMIT 30;")));

        const QString qlBytesSql = buildClickHouseQueryLogSql(QStringLiteral("read_bytes"), 0.0, 10);
        QVERIFY(qlBytesSql.contains(QStringLiteral("ORDER BY read_bytes DESC")));

        const QString procSql = buildClickHouseProcessesSql(20);
        QVERIFY(procSql.contains(QStringLiteral("FROM system.processes")));
        QVERIFY(procSql.contains(QStringLiteral("LIMIT 20;")));

        QCOMPARE(buildClickHouseDbaKillQuerySql(QStringLiteral("q-123"), false),
                 QStringLiteral("KILL QUERY WHERE query_id = 'q-123';"));
        QCOMPARE(buildClickHouseDbaKillQuerySql(QStringLiteral("q-123"), true),
                 QStringLiteral("KILL QUERY WHERE query_id = 'q-123' SYNC;"));
    }

    void validationRejectsBadInputs() {
        QVERIFY_EXCEPTION_THROWN(quoteClickHouseIdentifier(QString{}), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(quoteClickHouseIdentifier(QStringLiteral("   ")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(quoteClickHouseIdentifier(QStringLiteral("bad\nname")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(quoteClickHouseIdentifier(QStringLiteral("t;DROP TABLE x")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(quoteClickHouseIdentifier(QStringLiteral("t--comment")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(quoteClickHouseIdentifier(QString(257, QLatin1Char('a'))), std::runtime_error);

        QVERIFY_EXCEPTION_THROWN(quoteClickHousePartitionId(QString{}), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(quoteClickHousePartitionId(QStringLiteral("202601;DROP")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(quoteClickHousePartitionId(QStringLiteral("2026/*bad*/")), std::runtime_error);

        QVERIFY_EXCEPTION_THROWN(buildClickHouseDetachPartitionSql(
            QStringLiteral("db"), QStringLiteral("tbl"), QString{}), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildClickHouseAttachPartitionSql(
            QStringLiteral("db"), QStringLiteral("tbl"), QStringLiteral("p\t1")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildClickHouseDropPartitionSql(
            QStringLiteral("db"), QString{}, QStringLiteral("202601")), std::runtime_error);

        QVERIFY_EXCEPTION_THROWN(buildClickHouseKillMutationSql(
            QStringLiteral("db"), QStringLiteral("tbl"), QString{}), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildClickHouseKillMutationSql(
            QStringLiteral("db;x"), QStringLiteral("tbl"), QStringLiteral("m1")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildClickHouseKillMutationSql(
            QStringLiteral("db"), QStringLiteral("tbl"), QStringLiteral("m1;DROP")), std::runtime_error);

        QVERIFY_EXCEPTION_THROWN(buildClickHousePartsSummarySql(QStringLiteral("db\nbad")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildClickHouseMergesSql(QStringLiteral("db\rbad")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildClickHouseClustersSql(QStringLiteral("c\t1")), std::runtime_error);

        QVERIFY_EXCEPTION_THROWN(buildClickHouseQueryLogSql(QStringLiteral("evil"), 0.0, 10), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildClickHouseQueryLogSql(QStringLiteral("duration"), -1.0, 10), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildClickHouseQueryLogSql(QStringLiteral("duration"),
            std::numeric_limits<double>::quiet_NaN(), 10), std::runtime_error);

        QVERIFY_EXCEPTION_THROWN(buildClickHouseDbaKillQuerySql(QString{}), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildClickHouseDbaKillQuerySql(QStringLiteral("q1;DROP")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildClickHouseDbaKillQuerySql(QStringLiteral("q1--x")), std::runtime_error);
    }

    void queryResultParsers() {
        // Parts summary (with ratio fallback)
        QueryResult partsRes;
        partsRes.columns = QStringList{
            QStringLiteral("database"), QStringLiteral("table"), QStringLiteral("partition"),
            QStringLiteral("parts"), QStringLiteral("rows"), QStringLiteral("bytes_on_disk"),
            QStringLiteral("uncompressed_bytes"), QStringLiteral("min_time"), QStringLiteral("max_time")};
        partsRes.rows.append(QVector<QVariant>{
            QStringLiteral("analytics"), QStringLiteral("events"), QStringLiteral("202601"),
            qint64(12), qint64(500000), qint64(1000000), qint64(4500000),
            QStringLiteral("2026-01-01 00:00:00"), QStringLiteral("2026-01-31 23:59:59")});
        const auto parts = parseClickHousePartsSummary(partsRes);
        QCOMPARE(int(parts.size()), 1);
        QCOMPARE(parts.at(0).parts, qint64(12));
        QCOMPARE(parts.at(0).compressionRatio, 4.5);

        // Merges
        QueryResult mergeRes;
        mergeRes.columns = QStringList{
            QStringLiteral("database"), QStringLiteral("table"), QStringLiteral("result_part_name"),
            QStringLiteral("elapsed"), QStringLiteral("progress"), QStringLiteral("num_parts"),
            QStringLiteral("rows_read"), QStringLiteral("rows_written"),
            QStringLiteral("bytes_read_uncompressed"), QStringLiteral("memory_usage"),
            QStringLiteral("is_mutation")};
        mergeRes.rows.append(QVector<QVariant>{
            QStringLiteral("analytics"), QStringLiteral("events"), QStringLiteral("202601_1_10_2"),
            3.25, 0.5, qint64(10), qint64(100000), qint64(50000),
            qint64(8388608), qint64(16777216), 1});
        const auto merges = parseClickHouseDbaMerges(mergeRes);
        QCOMPARE(int(merges.size()), 1);
        QVERIFY(merges.at(0).isMutation);
        QCOMPARE(merges.at(0).progress, 0.5);

        // Mutations
        QueryResult mutRes;
        mutRes.columns = QStringList{
            QStringLiteral("database"), QStringLiteral("table"), QStringLiteral("mutation_id"),
            QStringLiteral("command"), QStringLiteral("create_time"), QStringLiteral("parts_to_do"),
            QStringLiteral("is_done"), QStringLiteral("latest_failed_part"),
            QStringLiteral("latest_fail_time"), QStringLiteral("latest_fail_reason")};
        mutRes.rows.append(QVector<QVariant>{
            QStringLiteral("analytics"), QStringLiteral("events"), QStringLiteral("mutation_7.txt"),
            QStringLiteral("DELETE WHERE user_id = 1"), QStringLiteral("2026-01-10 08:00:00"),
            qint64(3), 0, QStringLiteral("202601_1_1_0"),
            QStringLiteral("2026-01-10 08:05:00"), QStringLiteral("Code: 241 Memory limit")});
        const auto muts = parseClickHouseDbaMutations(mutRes);
        QCOMPARE(int(muts.size()), 1);
        QVERIFY(!muts.at(0).isDone);
        QCOMPARE(muts.at(0).partsToDo, qint64(3));
        QCOMPARE(muts.at(0).latestFailReason, QStringLiteral("Code: 241 Memory limit"));

        // Replicas
        QueryResult repRes;
        repRes.columns = QStringList{
            QStringLiteral("database"), QStringLiteral("table"), QStringLiteral("engine"),
            QStringLiteral("is_leader"), QStringLiteral("is_readonly"), QStringLiteral("is_session_expired"),
            QStringLiteral("queue_size"), QStringLiteral("absolute_delay"),
            QStringLiteral("active_replicas"), QStringLiteral("total_replicas"),
            QStringLiteral("log_pointer"), QStringLiteral("total_parts")};
        repRes.rows.append(QVector<QVariant>{
            QStringLiteral("analytics"), QStringLiteral("events"), QStringLiteral("ReplicatedMergeTree"),
            1, 0, 0, qint64(5), qint64(12), qint64(2), qint64(2), qint64(99), qint64(150)});
        const auto reps = parseClickHouseDbaReplicas(repRes);
        QCOMPARE(int(reps.size()), 1);
        QVERIFY(reps.at(0).isLeader);
        QVERIFY(!reps.at(0).isReadonly);
        QCOMPARE(reps.at(0).activeReplicas, qint64(2));

        // Replication queue
        QueryResult rqRes;
        rqRes.columns = QStringList{
            QStringLiteral("database"), QStringLiteral("table"), QStringLiteral("replica_name"),
            QStringLiteral("position"), QStringLiteral("node_name"), QStringLiteral("type"),
            QStringLiteral("new_part_name"), QStringLiteral("num_tries"),
            QStringLiteral("exception"), QStringLiteral("last_postpone_reason")};
        rqRes.rows.append(QVector<QVariant>{
            QStringLiteral("analytics"), QStringLiteral("events"), QStringLiteral("r1"),
            qint64(10), QStringLiteral("queue-0001"), QStringLiteral("GET_PART"),
            QStringLiteral("202601_2_2_0"), qint64(4), QStringLiteral("timeout"), QStringLiteral("retry")});
        const auto rq = parseClickHouseReplicationQueue(rqRes);
        QCOMPARE(int(rq.size()), 1);
        QCOMPARE(rq.at(0).numTries, qint64(4));

        // Clusters
        QueryResult cluRes;
        cluRes.columns = QStringList{
            QStringLiteral("cluster"), QStringLiteral("shard_num"), QStringLiteral("replica_num"),
            QStringLiteral("host_name"), QStringLiteral("host_address"), QStringLiteral("port"),
            QStringLiteral("is_local"), QStringLiteral("errors_count")};
        cluRes.rows.append(QVector<QVariant>{
            QStringLiteral("prod_cluster"), 1, 2, QStringLiteral("ch-02"),
            QStringLiteral("10.0.0.12"), 9000, 1, qint64(0)});
        const auto clusters = parseClickHouseClusters(cluRes);
        QCOMPARE(int(clusters.size()), 1);
        QCOMPARE(clusters.at(0).shardNum, 1);
        QVERIFY(clusters.at(0).isLocal);

        // Disks
        QueryResult diskRes;
        diskRes.columns = QStringList{
            QStringLiteral("name"), QStringLiteral("path"), QStringLiteral("free_space"),
            QStringLiteral("total_space"), QStringLiteral("unreserved_space"),
            QStringLiteral("type"), QStringLiteral("is_read_only")};
        diskRes.rows.append(QVector<QVariant>{
            QStringLiteral("default"), QStringLiteral("/var/lib/clickhouse/"),
            qint64(500000000000LL), qint64(1000000000000LL), qint64(490000000000LL),
            QStringLiteral("local"), 0});
        const auto disks = parseClickHouseDisks(diskRes);
        QCOMPARE(int(disks.size()), 1);
        QCOMPARE(disks.at(0).type, QStringLiteral("local"));
        QVERIFY(!disks.at(0).isReadOnly);

        // Query log
        QueryResult qlRes;
        qlRes.columns = QStringList{
            QStringLiteral("query_start_time"), QStringLiteral("query_id"), QStringLiteral("user"),
            QStringLiteral("query_duration_ms"), QStringLiteral("read_rows"),
            QStringLiteral("read_bytes"), QStringLiteral("result_rows"),
            QStringLiteral("memory_usage"), QStringLiteral("type"), QStringLiteral("query")};
        qlRes.rows.append(QVector<QVariant>{
            QStringLiteral("2026-01-10 10:00:00"), QStringLiteral("qid-1"), QStringLiteral("analyst"),
            qint64(1450), qint64(2000000), qint64(67108864), qint64(100),
            qint64(33554432), QStringLiteral("QueryFinish"), QStringLiteral("SELECT count() FROM events")});
        const auto ql = parseClickHouseQueryLog(qlRes);
        QCOMPARE(int(ql.size()), 1);
        QCOMPARE(ql.at(0).queryDurationMs, qint64(1450));

        // Processes
        QueryResult procRes;
        procRes.columns = QStringList{
            QStringLiteral("query_id"), QStringLiteral("user"), QStringLiteral("address"),
            QStringLiteral("elapsed"), QStringLiteral("read_rows"), QStringLiteral("read_bytes"),
            QStringLiteral("memory_usage"), QStringLiteral("peak_memory_usage"),
            QStringLiteral("is_cancelled"), QStringLiteral("query")};
        procRes.rows.append(QVector<QVariant>{
            QStringLiteral("proc-99"), QStringLiteral("default"), QStringLiteral("127.0.0.1"),
            12.345, qint64(50000), qint64(4194304), qint64(8388608), qint64(16777216),
            0, QStringLiteral("SELECT sleep(30)")});
        const auto procs = parseClickHouseProcesses(procRes);
        QCOMPARE(int(procs.size()), 1);
        QCOMPARE(procs.at(0).queryId, QStringLiteral("proc-99"));
        QCOMPARE(procs.at(0).elapsed, 12.345);
    }

    void dialogPagesPreviewsAndThemes() {
        ConnectionProfile profile;
        profile.name = QStringLiteral("Test ClickHouse");
        profile.driver = DatabaseKind::ClickHouse;
        profile.host = QStringLiteral("127.0.0.1");
        profile.port = 8123;
        profile.user = QStringLiteral("default");
        profile.database = QStringLiteral("analytics");

        QPointer<ui::ClickHouseToolsDialog> dlg(new ui::ClickHouseToolsDialog(profile));
        QVERIFY(!dlg.isNull());
        QVERIFY(dlg->testAttribute(Qt::WA_DeleteOnClose));

        auto *sidebar = dlg->findChild<QListWidget *>(QStringLiteral("clickHouseSidebar"));
        auto *pages = dlg->findChild<QStackedWidget *>(QStringLiteral("clickHousePages"));
        auto *console = dlg->findChild<QPlainTextEdit *>(QStringLiteral("clickHouseConsole"));
        QVERIFY(sidebar != nullptr);
        QVERIFY(pages != nullptr);
        QVERIFY(console != nullptr);
        QCOMPARE(pages->count(), 4);

        for (int i = 0; i < 4; ++i) {
            sidebar->setCurrentRow(i);
            QCOMPARE(pages->currentIndex(), i);
            QCOMPARE(dlg->currentPageIndex(), i);
        }

        // Page 0: parts + optimize / detach / attach / drop previews
        dlg->switchToPage(0);
        dlg->setPartitionFormValues(QStringLiteral("analytics"), QStringLiteral("events"),
                                    QStringLiteral("202601"), true);
        auto *prevParts = dlg->findChild<QPushButton *>(QStringLiteral("clickHousePreviewPartsBtn"));
        auto *prevOpt = dlg->findChild<QPushButton *>(QStringLiteral("clickHousePreviewOptimizeBtn"));
        auto *prevDet = dlg->findChild<QPushButton *>(QStringLiteral("clickHousePreviewDetachBtn"));
        auto *prevAtt = dlg->findChild<QPushButton *>(QStringLiteral("clickHousePreviewAttachBtn"));
        auto *prevDrop = dlg->findChild<QPushButton *>(QStringLiteral("clickHousePreviewDropBtn"));
        QVERIFY(prevParts && prevOpt && prevDet && prevAtt && prevDrop);
        prevParts->click();
        prevOpt->click();
        prevDet->click();
        prevAtt->click();
        prevDrop->click();
        QVERIFY(console->toPlainText().contains(QStringLiteral("FROM system.parts")));
        QVERIFY(console->toPlainText().contains(QStringLiteral("OPTIMIZE TABLE `analytics`.`events` PARTITION ID '202601' FINAL;")));
        QVERIFY(console->toPlainText().contains(QStringLiteral("DETACH PARTITION ID '202601';")));
        QVERIFY(console->toPlainText().contains(QStringLiteral("ATTACH PARTITION ID '202601';")));
        QVERIFY(console->toPlainText().contains(QStringLiteral("DROP PARTITION ID '202601';")));

        // Page 1: KILL MUTATION preview
        dlg->switchToPage(1);
        dlg->setKillMutationFormValues(QStringLiteral("analytics"), QStringLiteral("events"),
                                       QStringLiteral("mutation_99.txt"));
        auto *prevKillMut = dlg->findChild<QPushButton *>(QStringLiteral("clickHousePreviewKillMutationBtn"));
        QVERIFY(prevKillMut != nullptr);
        prevKillMut->click();
        QVERIFY(console->toPlainText().contains(
            QStringLiteral("KILL MUTATION WHERE database = 'analytics' AND table = 'events' AND mutation_id = 'mutation_99.txt';")));

        // Page 2: replicas preview
        dlg->switchToPage(2);
        auto *prevRep = dlg->findChild<QPushButton *>(QStringLiteral("clickHousePreviewReplicasBtn"));
        QVERIFY(prevRep != nullptr);
        prevRep->click();
        QVERIFY(console->toPlainText().contains(QStringLiteral("FROM system.replicas")));

        // Page 3: query_log + KILL QUERY preview
        dlg->switchToPage(3);
        auto *prevQl = dlg->findChild<QPushButton *>(QStringLiteral("clickHousePreviewQueryLogBtn"));
        auto *prevKillQ = dlg->findChild<QPushButton *>(QStringLiteral("clickHousePreviewKillQueryBtn"));
        QVERIFY(prevQl && prevKillQ);
        prevQl->click();
        dlg->setKillQueryFormValues(QStringLiteral("q-abc-123"), true);
        prevKillQ->click();
        QVERIFY(console->toPlainText().contains(QStringLiteral("FROM system.query_log")));
        QVERIFY(console->toPlainText().contains(QStringLiteral("KILL QUERY WHERE query_id = 'q-abc-123' SYNC;")));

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

QTEST_MAIN(ClickHouseDbaTest)
#include "clickhouse_dba_test.moc"
