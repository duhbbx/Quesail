// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "doris_tools_dialog.hpp"
#include "quesail/doris_dba.hpp"
#include "quesail/ui_theme.hpp"
#include "theme_style.hpp"

#include <QApplication>
#include <QFrame>
#include <QLabel>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QStackedWidget>
#include <QtTest/QtTest>
#include <stdexcept>

using namespace quesail;

class DorisDbaTest final : public QObject {
    Q_OBJECT

private slots:
    void engineHelpersAndSqlBuilders() {
        QVERIFY(!isStarRocksDatabase(DatabaseKind::Doris));
        QVERIFY(!isStarRocksDatabase(DatabaseKind::SelectDb));
        QVERIFY(isStarRocksDatabase(DatabaseKind::StarRocks));
        QCOMPARE(dorisEngineDisplayName(DatabaseKind::Doris), QStringLiteral("Doris"));
        QCOMPARE(dorisEngineDisplayName(DatabaseKind::StarRocks), QStringLiteral("StarRocks"));
        QCOMPARE(dorisEngineDisplayName(DatabaseKind::SelectDb), QStringLiteral("SelectDB"));

        QCOMPARE(quoteDorisIdentifier(QStringLiteral("events")), QStringLiteral("`events`"));
        QCOMPARE(quoteDorisIdentifier(QStringLiteral("my`db")), QStringLiteral("`my``db`"));
        QCOMPARE(formatDorisQualifiedName(QStringLiteral("ods"), QStringLiteral("orders")),
                 QStringLiteral("`ods`.`orders`"));
        QCOMPARE(formatDorisQualifiedName(QString{}, QStringLiteral("orders")),
                 QStringLiteral("`orders`"));

        // Page 0: Cluster nodes
        QCOMPARE(buildDorisShowFrontendsSql(), QStringLiteral("SHOW FRONTENDS;"));
        QCOMPARE(buildDorisDbaShowBackendsSql(), QStringLiteral("SHOW BACKENDS;"));
        QCOMPARE(buildDorisShowComputeNodesSql(), QStringLiteral("SHOW COMPUTE NODES;"));
        QCOMPARE(buildDorisShowBrokerSql(), QStringLiteral("SHOW BROKER;"));

        // Page 1: Load & Routine Load
        const QString loadSql = buildDorisShowLoadSql(
            QStringLiteral("ods"), QStringLiteral("loading"), QStringLiteral("job'1"), 999);
        QVERIFY(loadSql.contains(QStringLiteral("SHOW LOAD FROM `ods`")));
        QVERIFY(loadSql.contains(QStringLiteral("STATE = 'LOADING'")));
        QVERIFY(loadSql.contains(QStringLiteral("LABEL LIKE '%job''1%'")));
        QVERIFY(loadSql.contains(QStringLiteral("LIMIT 500;")));

        QCOMPARE(buildDorisCancelLoadSql(QStringLiteral("ods"), QStringLiteral("lbl_01")),
                 QStringLiteral("CANCEL LOAD FROM `ods` WHERE LABEL = 'lbl_01';"));
        QCOMPARE(buildDorisCancelLoadSql(QString{}, QStringLiteral("lbl_02")),
                 QStringLiteral("CANCEL LOAD WHERE LABEL = 'lbl_02';"));

        QCOMPARE(buildDorisShowRoutineLoadSql(QStringLiteral("ods"), QString{}, true),
                 QStringLiteral("SHOW ALL ROUTINE LOAD FROM `ods`;"));
        QCOMPARE(buildDorisShowRoutineLoadSql(QStringLiteral("ods"), QStringLiteral("rl_orders"), false),
                 QStringLiteral("SHOW ROUTINE LOAD FOR `ods`.`rl_orders`;"));
        QCOMPARE(buildDorisPauseRoutineLoadSql(QStringLiteral("ods"), QStringLiteral("rl_orders")),
                 QStringLiteral("PAUSE ROUTINE LOAD FOR `ods`.`rl_orders`;"));
        QCOMPARE(buildDorisResumeRoutineLoadSql(QStringLiteral("ods"), QStringLiteral("rl_orders")),
                 QStringLiteral("RESUME ROUTINE LOAD FOR `ods`.`rl_orders`;"));
        QCOMPARE(buildDorisStopRoutineLoadSql(QStringLiteral("ods"), QStringLiteral("rl_orders")),
                 QStringLiteral("STOP ROUTINE LOAD FOR `ods`.`rl_orders`;"));
        QCOMPARE(buildDorisRoutineLoadActionSql(
                     DorisRoutineLoadAction::Pause, QStringLiteral("db1"), QStringLiteral("j1")),
                 QStringLiteral("PAUSE ROUTINE LOAD FOR `db1`.`j1`;"));

        // Page 2: Replicas & Data
        QCOMPARE(buildDorisShowReplicaStatusSql(
                     QStringLiteral("ods"), QStringLiteral("orders"), QStringLiteral("p202601"), true),
                 QStringLiteral("ADMIN SHOW REPLICA STATUS FROM `ods`.`orders` PARTITION (`p202601`) WHERE STATUS != 'OK';"));
        QCOMPARE(buildDorisShowDataSql(QStringLiteral("ods"), QStringLiteral("orders")),
                 QStringLiteral("SHOW DATA FROM `ods`.`orders`;"));
        QCOMPARE(buildDorisShowDataSql(QStringLiteral("ods"), QString{}),
                 QStringLiteral("SHOW DATA FROM `ods`;"));
        QCOMPARE(buildDorisShowDataSql(QString{}, QString{}),
                 QStringLiteral("SHOW DATA;"));
        QCOMPARE(buildDorisAdminRepairTableSql(
                     QStringLiteral("ods"), QStringLiteral("orders"),
                     QStringList{QStringLiteral("p1"), QStringLiteral("p2")}),
                 QStringLiteral("ADMIN REPAIR TABLE `ods`.`orders` PARTITION (`p1`, `p2`);"));
        QCOMPARE(buildDorisAdminSetReplicaStatusSql(10001, 20002, QStringLiteral("BAD")),
                 QStringLiteral("ADMIN SET REPLICA STATUS PROPERTIES(\"tablet_id\" = \"10001\", \"backend_id\" = \"20002\", \"status\" = \"bad\");"));

        // Page 3: Compactions, Tablets, Processlist, Kill, Resource Groups
        QCOMPARE(buildDorisCompactionsProcSql(), QStringLiteral("SHOW PROC '/compactions';"));
        QCOMPARE(buildDorisShowTabletsSql(QStringLiteral("ods"), QStringLiteral("orders"), 0),
                 QStringLiteral("SHOW TABLETS FROM `ods`.`orders` LIMIT 1;"));
        QCOMPARE(buildDorisShowTabletsSql(QStringLiteral("ods"), QStringLiteral("orders"), 999),
                 QStringLiteral("SHOW TABLETS FROM `ods`.`orders` LIMIT 500;"));
        QCOMPARE(buildDorisShowProcesslistSql(), QStringLiteral("SHOW FULL PROCESSLIST;"));
        QCOMPARE(buildDorisKillSql(12345, false), QStringLiteral("KILL 12345;"));
        QCOMPARE(buildDorisKillSql(12345, true), QStringLiteral("KILL QUERY 12345;"));
        QCOMPARE(buildDorisShowResourceGroupsSql(false), QStringLiteral("SHOW RESOURCE GROUPS;"));
        QCOMPARE(buildDorisShowResourceGroupsSql(true), QStringLiteral("SHOW RESOURCE GROUPS ALL;"));
    }

    void validationRejectsInvalidInputs() {
        QVERIFY_EXCEPTION_THROWN(quoteDorisIdentifier(QString{}), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(quoteDorisIdentifier(QStringLiteral("   ")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(quoteDorisIdentifier(QStringLiteral("bad\nname")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(quoteDorisIdentifier(QString(129, QLatin1Char('a'))), std::runtime_error);

        QVERIFY_EXCEPTION_THROWN(
            buildDorisShowLoadSql(QStringLiteral("db"), QStringLiteral("UNKNOWN"), QString{}, 10),
            std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildDorisCancelLoadSql(QStringLiteral("db"), QString{}), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildDorisPauseRoutineLoadSql(QStringLiteral("db"), QString{}), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(
            buildDorisShowReplicaStatusSql(QStringLiteral("db"), QString{}, QString{}, true),
            std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(
            buildDorisAdminRepairTableSql(QStringLiteral("db"), QString{}),
            std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(
            buildDorisAdminSetReplicaStatusSql(0, 1, QStringLiteral("bad")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(
            buildDorisAdminSetReplicaStatusSql(1, -5, QStringLiteral("ok")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(
            buildDorisAdminSetReplicaStatusSql(1, 2, QStringLiteral("corrupt")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildDorisKillSql(0, false), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildDorisKillSql(-9, true), std::runtime_error);
    }

    void queryResultParsers() {
        // Frontends
        QueryResult feRes;
        feRes.columns = QStringList{
            QStringLiteral("Name"), QStringLiteral("Host"), QStringLiteral("EditLogPort"),
            QStringLiteral("HttpPort"), QStringLiteral("QueryPort"), QStringLiteral("RpcPort"),
            QStringLiteral("Role"), QStringLiteral("IsMaster"), QStringLiteral("Alive"),
            QStringLiteral("Version"), QStringLiteral("LastHeartbeat"), QStringLiteral("ErrMsg")};
        feRes.rows.append(QVector<QVariant>{
            QStringLiteral("fe_1"), QStringLiteral("10.0.0.1"), 9010, 8030, 9030, 9020,
            QStringLiteral("LEADER"), QStringLiteral("true"), true, QStringLiteral("doris-2.1.5"),
            QStringLiteral("2026-01-01 10:00:00"), QString{}});
        const auto fes = parseDorisFrontends(feRes);
        QCOMPARE(int(fes.size()), 1);
        QCOMPARE(fes.at(0).host, QStringLiteral("10.0.0.1"));
        QVERIFY(fes.at(0).isMaster);
        QVERIFY(fes.at(0).alive);

        // Backends (percent string parsing)
        QueryResult beRes;
        beRes.columns = QStringList{
            QStringLiteral("BackendId"), QStringLiteral("IP"), QStringLiteral("Alive"),
            QStringLiteral("SystemDecommissioned"), QStringLiteral("TabletNum"),
            QStringLiteral("DataUsedCapacity"), QStringLiteral("AvailCapacity"),
            QStringLiteral("TotalCapacity"), QStringLiteral("UsedPct"),
            QStringLiteral("MaxDiskUsedPct"), QStringLiteral("Tag"), QStringLiteral("Version")};
        beRes.rows.append(QVector<QVariant>{
            qint64(10001), QStringLiteral("10.0.0.2"), QStringLiteral("true"),
            QStringLiteral("false"), qint64(1234), QStringLiteral("120 GB"),
            QStringLiteral("880 GB"), QStringLiteral("1 TB"), QStringLiteral("12.34 %"),
            QStringLiteral("25.5 %"), QStringLiteral("{\"location\":\"default\"}"),
            QStringLiteral("doris-2.1.5")});
        const auto bes = parseDorisDbaBackends(beRes);
        QCOMPARE(int(bes.size()), 1);
        QCOMPARE(bes.at(0).backendId, qint64(10001));
        QCOMPARE(bes.at(0).host, QStringLiteral("10.0.0.2"));
        QCOMPARE(bes.at(0).usedPct, 12.34);
        QCOMPARE(bes.at(0).maxDiskUsedPct, 25.5);

        // Compute Nodes
        QueryResult cnRes;
        cnRes.columns = QStringList{
            QStringLiteral("ComputeNodeId"), QStringLiteral("Host"), QStringLiteral("Alive"),
            QStringLiteral("BePort"), QStringLiteral("HttpPort"), QStringLiteral("Version")};
        cnRes.rows.append(QVector<QVariant>{
            qint64(20001), QStringLiteral("10.0.0.3"), true, 9060, 8040, QStringLiteral("3.3.0")});
        const auto cns = parseDorisComputeNodes(cnRes);
        QCOMPARE(int(cns.size()), 1);
        QCOMPARE(cns.at(0).computeNodeId, qint64(20001));
        QVERIFY(cns.at(0).alive);

        // Brokers
        QueryResult brRes;
        brRes.columns = QStringList{
            QStringLiteral("Name"), QStringLiteral("IP"), QStringLiteral("Port"),
            QStringLiteral("Alive"), QStringLiteral("LastHeartbeat")};
        brRes.rows.append(QVector<QVariant>{
            QStringLiteral("broker_1"), QStringLiteral("10.0.0.4"), 8000,
            QStringLiteral("true"), QStringLiteral("2026-01-01 10:00:00")});
        const auto brs = parseDorisBrokers(brRes);
        QCOMPARE(int(brs.size()), 1);
        QCOMPARE(brs.at(0).port, 8000);

        // Load jobs
        QueryResult loadRes;
        loadRes.columns = QStringList{
            QStringLiteral("JobId"), QStringLiteral("Label"), QStringLiteral("State"),
            QStringLiteral("Progress"), QStringLiteral("Type"), QStringLiteral("CreateTime")};
        loadRes.rows.append(QVector<QVariant>{
            QStringLiteral("101"), QStringLiteral("load_2026"), QStringLiteral("LOADING"),
            QStringLiteral("50%"), QStringLiteral("BROKER"), QStringLiteral("2026-01-01 10:00:00")});
        const auto loads = parseDorisLoadJobs(loadRes);
        QCOMPARE(int(loads.size()), 1);
        QCOMPARE(loads.at(0).label, QStringLiteral("load_2026"));

        // Routine load
        QueryResult rlRes;
        rlRes.columns = QStringList{
            QStringLiteral("Id"), QStringLiteral("Name"), QStringLiteral("DbName"),
            QStringLiteral("TableName"), QStringLiteral("State"),
            QStringLiteral("DataSourceType"), QStringLiteral("CurrentTaskNum")};
        rlRes.rows.append(QVector<QVariant>{
            QStringLiteral("202"), QStringLiteral("rl_events"), QStringLiteral("ods"),
            QStringLiteral("events"), QStringLiteral("RUNNING"), QStringLiteral("KAFKA"), 4});
        const auto rls = parseDorisRoutineLoads(rlRes);
        QCOMPARE(int(rls.size()), 1);
        QCOMPARE(rls.at(0).currentTaskNum, 4);

        // Replica status
        QueryResult repRes;
        repRes.columns = QStringList{
            QStringLiteral("TabletId"), QStringLiteral("ReplicaId"), QStringLiteral("BackendId"),
            QStringLiteral("Version"), QStringLiteral("LastFailedVersion"),
            QStringLiteral("VersionCount"), QStringLiteral("LocalDataSize"),
            QStringLiteral("RowCount"), QStringLiteral("State"),
            QStringLiteral("IsBad"), QStringLiteral("Status")};
        repRes.rows.append(QVector<QVariant>{
            qint64(30001), qint64(30002), qint64(10001), qint64(12), qint64(11),
            qint64(5), qint64(4096), qint64(100), QStringLiteral("NORMAL"),
            QStringLiteral("true"), QStringLiteral("BAD")});
        const auto reps = parseDorisReplicaStatus(repRes);
        QCOMPARE(int(reps.size()), 1);
        QVERIFY(reps.at(0).isBad);
        QCOMPARE(reps.at(0).status, QStringLiteral("BAD"));

        // Data sizes
        QueryResult dataRes;
        dataRes.columns = QStringList{
            QStringLiteral("TableName"), QStringLiteral("IndexName"),
            QStringLiteral("Size"), QStringLiteral("ReplicaCount"),
            QStringLiteral("RemoteSize"), QStringLiteral("RowCount")};
        dataRes.rows.append(QVector<QVariant>{
            QStringLiteral("orders"), QStringLiteral("orders"),
            QStringLiteral("12.4 GB"), QStringLiteral("3"), QStringLiteral("0 B"), qint64(98765)});
        const auto datas = parseDorisDataSizes(dataRes);
        QCOMPARE(int(datas.size()), 1);
        QCOMPARE(datas.at(0).rowCount, qint64(98765));

        // Compactions & Tablets
        QueryResult compRes;
        compRes.columns = QStringList{
            QStringLiteral("TabletId"), QStringLiteral("BackendId"), QStringLiteral("VersionCount"),
            QStringLiteral("DataSize"), QStringLiteral("RowCount"),
            QStringLiteral("State"), QStringLiteral("CompactionStatus")};
        compRes.rows.append(QVector<QVariant>{
            qint64(40001), qint64(10001), qint64(88), QStringLiteral("100 MB"),
            qint64(50000), QStringLiteral("NORMAL"), QStringLiteral("http://be/compaction")});
        const auto comps = parseDorisCompactions(compRes);
        QCOMPARE(int(comps.size()), 1);
        QCOMPARE(comps.at(0).versionCount, qint64(88));

        // Processlist
        QueryResult procRes;
        procRes.columns = QStringList{
            QStringLiteral("Id"), QStringLiteral("User"), QStringLiteral("Host"),
            QStringLiteral("Db"), QStringLiteral("Command"), QStringLiteral("Time"),
            QStringLiteral("State"), QStringLiteral("Info"), QStringLiteral("IsPending")};
        procRes.rows.append(QVector<QVariant>{
            qint64(777), QStringLiteral("analyst"), QStringLiteral("10.0.0.9:51234"),
            QStringLiteral("ods"), QStringLiteral("Query"), qint64(45),
            QStringLiteral("RUNNING"), QStringLiteral("SELECT count(*) FROM orders"), false});
        const auto procs = parseDorisProcesslist(procRes);
        QCOMPARE(int(procs.size()), 1);
        QCOMPARE(procs.at(0).id, qint64(777));
        QCOMPARE(procs.at(0).timeSec, qint64(45));

        // Resource groups
        QueryResult rgRes;
        rgRes.columns = QStringList{
            QStringLiteral("name"), QStringLiteral("id"), QStringLiteral("cpu_core_limit"),
            QStringLiteral("mem_limit"), QStringLiteral("concurrency_limit"),
            QStringLiteral("classifiers")};
        rgRes.rows.append(QVector<QVariant>{
            QStringLiteral("rg_bi"), QStringLiteral("10"), QStringLiteral("8"),
            QStringLiteral("40%"), QStringLiteral("20"), QStringLiteral("user=bi")});
        const auto rgs = parseDorisResourceGroups(rgRes);
        QCOMPARE(int(rgs.size()), 1);
        QCOMPARE(rgs.at(0).name, QStringLiteral("rg_bi"));
        QCOMPARE(rgs.at(0).memLimit, QStringLiteral("40%"));
    }

    void dialogPagesPreviewsAndThemesForDorisAndStarRocks() {
        // Test Doris profile
        ConnectionProfile dorisProfile;
        dorisProfile.name = QStringLiteral("Test Doris");
        dorisProfile.driver = DatabaseKind::Doris;
        dorisProfile.host = QStringLiteral("127.0.0.1");
        dorisProfile.port = 9030;
        dorisProfile.user = QStringLiteral("admin");
        dorisProfile.database = QStringLiteral("ods");

        QPointer<ui::DorisToolsDialog> dorisDlg(new ui::DorisToolsDialog(dorisProfile));
        QVERIFY(!dorisDlg.isNull());
        QVERIFY(dorisDlg->testAttribute(Qt::WA_DeleteOnClose));
        QVERIFY(!dorisDlg->isStarRocksMode());
        QCOMPARE(dorisDlg->engineBadgeText(), QStringLiteral("Doris"));

        auto *sidebar = dorisDlg->findChild<QListWidget *>(QStringLiteral("dorisSidebar"));
        auto *pages = dorisDlg->findChild<QStackedWidget *>(QStringLiteral("dorisPages"));
        auto *console = dorisDlg->findChild<QPlainTextEdit *>(QStringLiteral("dorisConsole"));
        auto *computeCard = dorisDlg->findChild<QFrame *>(QStringLiteral("dorisComputeCard"));
        QVERIFY(sidebar != nullptr);
        QVERIFY(pages != nullptr);
        QVERIFY(console != nullptr);
        QVERIFY(computeCard != nullptr);
        QVERIFY(computeCard->isHidden());
        QCOMPARE(pages->count(), 11);

        for (int i = 0; i < 11; ++i) {
            sidebar->setCurrentRow(i);
            QCOMPARE(pages->currentIndex(), i);
            QCOMPARE(dorisDlg->currentPageIndex(), i);
        }

        // Preview buttons across pages
        dorisDlg->switchToPage(1);
        dorisDlg->setLoadCancelValues(QStringLiteral("ods"), QStringLiteral("load_01"));
        auto *cancelLoadPreview = dorisDlg->findChild<QPushButton *>(QStringLiteral("dorisPreviewCancelLoadBtn"));
        QVERIFY(cancelLoadPreview != nullptr);
        cancelLoadPreview->click();
        QVERIFY(console->toPlainText().contains(
            QStringLiteral("CANCEL LOAD FROM `ods` WHERE LABEL = 'load_01';")));

        dorisDlg->setRoutineLoadFormValues(QStringLiteral("ods"), QStringLiteral("rl_01"));
        auto *pauseRlPreview = dorisDlg->findChild<QPushButton *>(QStringLiteral("dorisPreviewPauseRlBtn"));
        QVERIFY(pauseRlPreview != nullptr);
        pauseRlPreview->click();
        QVERIFY(console->toPlainText().contains(
            QStringLiteral("PAUSE ROUTINE LOAD FOR `ods`.`rl_01`;")));

        dorisDlg->switchToPage(2);
        dorisDlg->setReplicaRepairFormValues(QStringLiteral("ods"), QStringLiteral("orders"), QStringLiteral("p1, p2"));
        auto *repairPreview = dorisDlg->findChild<QPushButton *>(QStringLiteral("dorisPreviewRepairBtn"));
        QVERIFY(repairPreview != nullptr);
        repairPreview->click();
        QVERIFY(console->toPlainText().contains(
            QStringLiteral("ADMIN REPAIR TABLE `ods`.`orders` PARTITION (`p1`, `p2`);")));

        dorisDlg->setReplicaStatusFormValues(123, 456, QStringLiteral("ok"));
        auto *setRepPreview = dorisDlg->findChild<QPushButton *>(QStringLiteral("dorisPreviewSetReplicaBtn"));
        QVERIFY(setRepPreview != nullptr);
        setRepPreview->click();
        QVERIFY(console->toPlainText().contains(
            QStringLiteral("ADMIN SET REPLICA STATUS PROPERTIES(\"tablet_id\" = \"123\", \"backend_id\" = \"456\", \"status\" = \"ok\");")));

        dorisDlg->switchToPage(3);
        dorisDlg->setKillConnectionId(888, true);
        auto *killPreview = dorisDlg->findChild<QPushButton *>(QStringLiteral("dorisPreviewKillBtn"));
        QVERIFY(killPreview != nullptr);
        killPreview->click();
        QVERIFY(console->toPlainText().contains(QStringLiteral("KILL QUERY 888;")));

        // 4-theme refresh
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
            dorisDlg->refreshThemeStyles();
            QCoreApplication::processEvents();
        }
        setCurrentThemeId(originalTheme);
        ui::notifyThemeRefreshes();

        dorisDlg->close();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QVERIFY(dorisDlg.isNull());

        // Test StarRocks profile
        ConnectionProfile srProfile = dorisProfile;
        srProfile.name = QStringLiteral("Test StarRocks");
        srProfile.driver = DatabaseKind::StarRocks;
        QPointer<ui::DorisToolsDialog> srDlg(new ui::DorisToolsDialog(srProfile));
        QVERIFY(srDlg->isStarRocksMode());
        QCOMPARE(srDlg->engineBadgeText(), QStringLiteral("StarRocks"));
        auto *srComputeCard = srDlg->findChild<QFrame *>(QStringLiteral("dorisComputeCard"));
        QVERIFY(srComputeCard != nullptr);
        QVERIFY(!srComputeCard->isHidden());
        srDlg->close();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QVERIFY(srDlg.isNull());

        // Test SelectDB profile
        ConnectionProfile sdbProfile = dorisProfile;
        sdbProfile.driver = DatabaseKind::SelectDb;
        QPointer<ui::DorisToolsDialog> sdbDlg(new ui::DorisToolsDialog(sdbProfile));
        QVERIFY(!sdbDlg->isStarRocksMode());
        QCOMPARE(sdbDlg->engineBadgeText(), QStringLiteral("SelectDB"));
        sdbDlg->close();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QVERIFY(sdbDlg.isNull());
    }
};

QTEST_MAIN(DorisDbaTest)
#include "doris_dba_test.moc"
