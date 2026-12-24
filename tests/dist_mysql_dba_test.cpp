// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "dist_mysql_tools_dialog.hpp"
#include "quesail/dist_mysql_dba.hpp"
#include "quesail/ui_theme.hpp"
#include "theme_style.hpp"

#include <QApplication>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QStackedWidget>
#include <QtTest/QtTest>
#include <stdexcept>

using namespace quesail;

class DistMysqlDbaTest final : public QObject {
    Q_OBJECT

private slots:
    void engineSelectionAndQuoting() {
        QVERIFY(DistMysqlDbaIsSupported(DatabaseKind::PolarDbX));
        QVERIFY(DistMysqlDbaIsSupported(DatabaseKind::PolarDbXStandard));
        QVERIFY(DistMysqlDbaIsSupported(DatabaseKind::GoldenDb));
        QVERIFY(DistMysqlDbaIsSupported(DatabaseKind::TdSql));
        QVERIFY(!DistMysqlDbaIsSupported(DatabaseKind::SQLite));

        QCOMPARE(DistMysqlDbaEngineFor(DatabaseKind::PolarDbX), DistMysqlDbaEngine::PolarDbX);
        QCOMPARE(DistMysqlDbaEngineFor(DatabaseKind::PolarDbXStandard), DistMysqlDbaEngine::PolarDbXStandard);
        QCOMPARE(DistMysqlDbaEngineFor(DatabaseKind::GoldenDb), DistMysqlDbaEngine::GoldenDb);
        QCOMPARE(DistMysqlDbaEngineFor(DatabaseKind::TdSql), DistMysqlDbaEngine::TdSql);

        QCOMPARE(DistMysqlDbaEngineKey(DistMysqlDbaEngine::PolarDbX), QStringLiteral("polardbx"));
        QCOMPARE(DistMysqlDbaEngineKey(DistMysqlDbaEngine::PolarDbXStandard), QStringLiteral("polardbx_standard"));
        QCOMPARE(DistMysqlDbaEngineKey(DistMysqlDbaEngine::GoldenDb), QStringLiteral("goldendb"));
        QCOMPARE(DistMysqlDbaEngineKey(DistMysqlDbaEngine::TdSql), QStringLiteral("tdsql"));

        QCOMPARE(DistMysqlDbaQuoteIdentifier(QStringLiteral("orders")), QStringLiteral("`orders`"));
        QCOMPARE(DistMysqlDbaQuoteIdentifier(QStringLiteral("a`b")), QStringLiteral("`a``b`"));
        QCOMPARE(DistMysqlDbaQuoteLiteral(QStringLiteral("it's\\ok")), QStringLiteral("'it''s\\\\ok'"));
    }

    void dialectSqlBuilders() {
        // PolarDB-X
        QCOMPARE(DistMysqlDbaBuildClusterNodesSql(DistMysqlDbaEngine::PolarDbX), QStringLiteral("SHOW STORAGE;"));
        QCOMPARE(DistMysqlDbaBuildTopologySql(DistMysqlDbaEngine::PolarDbX), QStringLiteral("SHOW NODE;"));
        QCOMPARE(DistMysqlDbaBuildTopologySql(DistMysqlDbaEngine::PolarDbX, QStringLiteral("orders")),
                 QStringLiteral("SHOW TOPOLOGY FROM `orders`;"));
        QCOMPARE(DistMysqlDbaBuildPolarDbXMppSql(), QStringLiteral("SHOW MPP;"));
        QCOMPARE(DistMysqlDbaBuildTableRulesSql(DistMysqlDbaEngine::PolarDbX), QStringLiteral("SHOW RULE;"));
        QCOMPARE(DistMysqlDbaBuildTableRulesSql(DistMysqlDbaEngine::PolarDbX, QStringLiteral("t`1")),
                 QStringLiteral("SHOW RULE FROM `t``1`;"));
        QCOMPARE(DistMysqlDbaBuildTableGroupSql(DistMysqlDbaEngine::PolarDbX), QStringLiteral("SHOW TABLEGROUP;"));
        QCOMPARE(DistMysqlDbaBuildPartitionsSql(DistMysqlDbaEngine::PolarDbX, QStringLiteral("orders")),
                 QStringLiteral("SHOW PARTITIONS FROM `orders`;"));
        QCOMPARE(DistMysqlDbaBuildGlobalIndexSql(QStringLiteral("orders")),
                 QStringLiteral("SHOW GLOBAL INDEX FROM `orders`;"));
        QCOMPARE(DistMysqlDbaBuildTransactionsSql(DistMysqlDbaEngine::PolarDbX), QStringLiteral("SHOW TRANS;"));
        QCOMPARE(DistMysqlDbaBuildSlowSqlSql(DistMysqlDbaEngine::PolarDbX, false), QStringLiteral("SHOW SLOW;"));
        QCOMPARE(DistMysqlDbaBuildSlowSqlSql(DistMysqlDbaEngine::PolarDbX, true), QStringLiteral("SHOW PHYSICAL_SLOW;"));
        QCOMPARE(DistMysqlDbaBuildDdlJobsSql(DistMysqlDbaEngine::PolarDbX), QStringLiteral("SHOW DDL;"));
        QCOMPARE(DistMysqlDbaBuildCancelDdlSql(DistMysqlDbaEngine::PolarDbX, 42), QStringLiteral("CANCEL DDL 42;"));
        QCOMPARE(DistMysqlDbaBuildRebalanceSql(DistMysqlDbaEngine::PolarDbX, QStringLiteral("orders"), true),
                 QStringLiteral("REBALANCE TABLE `orders`;"));
        QCOMPARE(DistMysqlDbaBuildRebalanceSql(DistMysqlDbaEngine::PolarDbX, QStringLiteral("shop"), false),
                 QStringLiteral("REBALANCE DATABASE `shop`;"));
        QCOMPARE(DistMysqlDbaBuildMoveDatabaseSql(QStringLiteral("shop"), QStringLiteral("dn-1")),
                 QStringLiteral("MOVE DATABASE `shop` TO 'dn-1';"));
        QCOMPARE(DistMysqlDbaBuildSplitPartitionSql(
                     QStringLiteral("orders"), QStringLiteral("p1"),
                     QStringLiteral("PARTITION p1a VALUES LESS THAN (100)")),
                 QStringLiteral("ALTER TABLE `orders` SPLIT PARTITION `p1` INTO (PARTITION p1a VALUES LESS THAN (100));"));

        // PolarDB-X Standard
        QVERIFY(DistMysqlDbaBuildClusterNodesSql(DistMysqlDbaEngine::PolarDbXStandard)
                    .contains(QStringLiteral("ALISQL_CLUSTER_LOCAL")));
        QVERIFY(DistMysqlDbaBuildTopologySql(DistMysqlDbaEngine::PolarDbXStandard)
                    .contains(QStringLiteral("ALISQL_CLUSTER_GLOBAL")));

        // GoldenDB & TDSQL
        QCOMPARE(DistMysqlDbaBuildClusterNodesSql(DistMysqlDbaEngine::GoldenDb), QStringLiteral("SHOW DATASOURCE;"));
        QCOMPARE(DistMysqlDbaBuildClusterNodesSql(DistMysqlDbaEngine::TdSql), QStringLiteral("SHOW PROCESSLIST;"));
        QCOMPARE(DistMysqlDbaBuildReplicationStatusSql(DistMysqlDbaEngine::GoldenDb), QStringLiteral("SHOW SLAVE STATUS;"));
        QCOMPARE(DistMysqlDbaBuildReplicationStatusSql(DistMysqlDbaEngine::TdSql), QStringLiteral("SHOW SLAVE STATUS;"));
        QVERIFY(DistMysqlDbaBuildTdSqlStrongSyncSql().contains(QStringLiteral("Rpl_semi_sync%")));
        QVERIFY(DistMysqlDbaBuildTransactionsSql(DistMysqlDbaEngine::TdSql, 999)
                    .contains(QStringLiteral("INNODB_TRX")));
        QVERIFY(DistMysqlDbaBuildTransactionsSql(DistMysqlDbaEngine::TdSql, 999)
                    .contains(QStringLiteral("LIMIT 500;")));
        QVERIFY(DistMysqlDbaBuildLockWaitsSql(DistMysqlDbaEngine::GoldenDb, 20)
                    .contains(QStringLiteral("LOCK WAIT")));
        QCOMPARE(DistMysqlDbaBuildKillSessionSql(123, true), QStringLiteral("KILL QUERY 123;"));
        QCOMPARE(DistMysqlDbaBuildKillSessionSql(123, false), QStringLiteral("KILL 123;"));
        QCOMPARE(DistMysqlDbaBuildCancelDdlSql(DistMysqlDbaEngine::GoldenDb, 77), QStringLiteral("KILL QUERY 77;"));
        QCOMPARE(DistMysqlDbaBuildCheckTableSql(QStringLiteral("orders")), QStringLiteral("CHECK TABLE `orders`;"));
        QCOMPARE(DistMysqlDbaBuildSetParameterSql(QStringLiteral("long_query_time"), QStringLiteral("1.5"), true),
                 QStringLiteral("SET GLOBAL long_query_time = 1.5;"));
        QCOMPARE(DistMysqlDbaBuildSetParameterSql(QStringLiteral("sql_mode"), QStringLiteral("STRICT_TRANS_TABLES"), false),
                 QStringLiteral("SET SESSION sql_mode = 'STRICT_TRANS_TABLES';"));
    }

    void validationRejectsUnsafeInputs() {
        QVERIFY_EXCEPTION_THROWN(DistMysqlDbaQuoteIdentifier(QString{}), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(DistMysqlDbaQuoteIdentifier(QString(129, QLatin1Char('x'))), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(DistMysqlDbaQuoteIdentifier(QStringLiteral("bad\nname")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(DistMysqlDbaBuildKillSessionSql(0, true), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(DistMysqlDbaBuildKillSessionSql(-5, false), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(DistMysqlDbaBuildCancelDdlSql(DistMysqlDbaEngine::PolarDbX, 0), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(DistMysqlDbaBuildRebalanceSql(DistMysqlDbaEngine::GoldenDb, QStringLiteral("t")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(DistMysqlDbaBuildMoveDatabaseSql(QStringLiteral("db"), QString{}), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(DistMysqlDbaBuildSplitPartitionSql(
                                     QStringLiteral("t"), QStringLiteral("p1"), QStringLiteral("p1a; DROP TABLE t")),
                                 std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(DistMysqlDbaBuildSetParameterSql(QStringLiteral("1bad"), QStringLiteral("1")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(DistMysqlDbaBuildSetParameterSql(QStringLiteral("ok_var"), QStringLiteral("1; DROP")), std::runtime_error);

        DistMysqlDbaBackupOptions badOpts;
        badOpts.host = QStringLiteral("127.0.0.1;whoami");
        QVERIFY_EXCEPTION_THROWN(DistMysqlDbaBuildBackupCommand(badOpts), std::runtime_error);
    }

    void cliRedactionAndBackupWizard() {
        // Ensure lowercase -p is redacted while uppercase -P port is preserved.
        const QString raw1 = QStringLiteral("mysqldump -h 10.0.0.5 -P 3306 -u root -psample_tok app");
        const QString red1 = DistMysqlDbaRedactCli(raw1);
        QVERIFY(red1.contains(QStringLiteral("-P 3306")));
        QVERIFY(!red1.contains(QStringLiteral("sample_tok")));
        QVERIFY(red1.contains(QStringLiteral("-p<PASSWORD>")));

        const QString raw2 = QStringLiteral("mydumper --password=sample_tok -h db -u ops -P 3307");
        const QString red2 = DistMysqlDbaRedactCli(raw2);
        QVERIFY(!red2.contains(QStringLiteral("sample_tok")));
        QVERIFY(red2.contains(QStringLiteral("--password=<PASSWORD>")));
        QVERIFY(red2.contains(QStringLiteral("-P 3307")));

        const QString raw3 = QStringLiteral("xtrabackup --backup --xtrabackup-password sample_tok --target-dir=/bk");
        const QString red3 = DistMysqlDbaRedactCli(raw3);
        QVERIFY(!red3.contains(QStringLiteral("sample_tok")));
        QVERIFY(red3.contains(QStringLiteral("--xtrabackup-password <PASSWORD>")));

        const QString raw4 = QStringLiteral("MYSQL_PWD=sample_tok mysqldump -u ops");
        const QString red4 = DistMysqlDbaRedactCli(raw4);
        QVERIFY(!red4.contains(QStringLiteral("sample_tok")));
        QVERIFY(red4.contains(QStringLiteral("MYSQL_PWD=<PASSWORD>")));

        // Placeholders remain untouched
        const QString ph = QStringLiteral("mysqldump -u ops --password=<REDACTED> -p<TOKEN> --secret=<API_KEY>");
        QCOMPARE(DistMysqlDbaRedactCli(ph), ph);

        // Backup wizard never emits raw values
        DistMysqlDbaBackupOptions dumpOpts;
        dumpOpts.tool = DistMysqlDbaBackupTool::Mysqldump;
        dumpOpts.host = QStringLiteral("10.0.0.9");
        dumpOpts.port = 8527;
        dumpOpts.user = QStringLiteral("dba");
        dumpOpts.database = QStringLiteral("shop");
        dumpOpts.outputPath = QStringLiteral("/tmp/shop dump.sql");
        dumpOpts.singleTransaction = true;
        dumpOpts.gtidPurgedOff = true;
        dumpOpts.compress = true;
        const QString dumpCmd = DistMysqlDbaBuildBackupCommand(dumpOpts);
        QVERIFY(dumpCmd.contains(QStringLiteral("mysqldump")));
        QVERIFY(dumpCmd.contains(QStringLiteral("-P 8527")));
        QVERIFY(dumpCmd.contains(QStringLiteral("--password=<PASSWORD>")));
        QVERIFY(dumpCmd.contains(QStringLiteral("--set-gtid-purged=OFF")));
        QVERIFY(dumpCmd.contains(QStringLiteral("'/tmp/shop dump.sql'")));

        DistMysqlDbaBackupOptions mdOpts = dumpOpts;
        mdOpts.tool = DistMysqlDbaBackupTool::Mydumper;
        mdOpts.passwordless = true;
        mdOpts.threads = 8;
        const QString mdCmd = DistMysqlDbaBuildBackupCommand(mdOpts);
        QVERIFY(mdCmd.contains(QStringLiteral("mydumper")));
        QVERIFY(!mdCmd.contains(QStringLiteral("--password")));
        QVERIFY(mdCmd.contains(QStringLiteral("-t 8")));

        DistMysqlDbaBackupOptions xbOpts = dumpOpts;
        xbOpts.tool = DistMysqlDbaBackupTool::Xtrabackup;
        xbOpts.outputPath = QStringLiteral("/data/xb");
        const QString xbCmd = DistMysqlDbaBuildBackupCommand(xbOpts);
        QVERIFY(xbCmd.contains(QStringLiteral("xtrabackup --backup")));
        QVERIFY(xbCmd.contains(QStringLiteral("--target-dir=/data/xb")));
        QVERIFY(xbCmd.contains(QStringLiteral("--password=<PASSWORD>")));
    }

    void parsersAndSkewAnalysis() {
        QueryResult storageRes;
        storageRes.columns = QStringList{
            QStringLiteral("STORAGE_INST_ID"), QStringLiteral("LEADER_NODE"),
            QStringLiteral("IS_HEALTHY"), QStringLiteral("INST_KIND"),
            QStringLiteral("DB_COUNT"), QStringLiteral("STATUS")};
        storageRes.rows.append(QVector<QVariant>{
            QStringLiteral("dn-0"), QStringLiteral("10.0.0.1:3306"),
            QStringLiteral("true"), QStringLiteral("MASTER"), 4, QStringLiteral("READY")});
        const auto nodes = DistMysqlDbaParseClusterNodes(storageRes, DistMysqlDbaEngine::PolarDbX);
        QCOMPARE(int(nodes.size()), 1);
        QCOMPARE(nodes.at(0).id, QStringLiteral("dn-0"));
        QCOMPARE(nodes.at(0).host, QStringLiteral("10.0.0.1"));
        QCOMPARE(nodes.at(0).port, 3306);
        QCOMPARE(nodes.at(0).health, QStringLiteral("true"));

        QueryResult topoRes;
        topoRes.columns = QStringList{
            QStringLiteral("GROUP_NAME"), QStringLiteral("TABLE_NAME"),
            QStringLiteral("PARTITION_NAME"), QStringLiteral("MASTER_HOST"),
            QStringLiteral("MASTER_PORT"), QStringLiteral("ROLE")};
        topoRes.rows.append(QVector<QVariant>{
            QStringLiteral("G_000"), QStringLiteral("orders"),
            QStringLiteral("p0"), QStringLiteral("10.0.0.2"), 3307, QStringLiteral("LEADER")});
        const auto topos = DistMysqlDbaParseTopology(topoRes);
        QCOMPARE(int(topos.size()), 1);
        QCOMPARE(topos.at(0).endpoint, QStringLiteral("10.0.0.2:3307"));

        QueryResult replRes;
        replRes.columns = QStringList{
            QStringLiteral("Source_Host"), QStringLiteral("Source_Port"),
            QStringLiteral("Replica_IO_Running"), QStringLiteral("Replica_SQL_Running"),
            QStringLiteral("Seconds_Behind_Source"), QStringLiteral("Executed_Gtid_Set")};
        replRes.rows.append(QVector<QVariant>{
            QStringLiteral("10.0.0.3"), 3306, QStringLiteral("Yes"),
            QStringLiteral("Yes"), 2, QStringLiteral("uuid:1-10")});
        const auto repls = DistMysqlDbaParseReplicationStatus(replRes);
        QCOMPARE(int(repls.size()), 1);
        QCOMPARE(repls.at(0).secondsBehind, qint64(2));

        // Skew analysis
        QVector<DistMysqlDbaShardEntry> balanced;
        balanced.append(DistMysqlDbaShardEntry{QStringLiteral("t"), QStringLiteral("p0"), {}, {}, 100, 1024, {}});
        balanced.append(DistMysqlDbaShardEntry{QStringLiteral("t"), QStringLiteral("p1"), {}, {}, 110, 1024, {}});
        QCOMPARE(DistMysqlDbaAnalyzeSkew(balanced).severity, QStringLiteral("ok"));

        QVector<DistMysqlDbaShardEntry> skewed;
        skewed.append(DistMysqlDbaShardEntry{QStringLiteral("t"), QStringLiteral("p0"), {}, {}, 10, 100, {}});
        skewed.append(DistMysqlDbaShardEntry{QStringLiteral("t"), QStringLiteral("p1"), {}, {}, 10, 100, {}});
        skewed.append(DistMysqlDbaShardEntry{QStringLiteral("t"), QStringLiteral("p2"), {}, {}, 10, 100, {}});
        skewed.append(DistMysqlDbaShardEntry{QStringLiteral("t"), QStringLiteral("p3"), {}, {}, 500, 5000, {}});
        const auto report = DistMysqlDbaAnalyzeSkew(skewed);
        QCOMPARE(report.severity, QStringLiteral("critical"));
        QCOMPARE(report.hottestShard, QStringLiteral("p3"));
        QVERIFY(report.skewRatio > 3.0);

        // Parameter pivot from single-row GTID SELECT
        QueryResult gtidRes;
        gtidRes.columns = QStringList{QStringLiteral("gtid_mode"), QStringLiteral("read_only")};
        gtidRes.rows.append(QVector<QVariant>{QStringLiteral("ON"), QStringLiteral("OFF")});
        const auto params = DistMysqlDbaParseParameters(gtidRes);
        QCOMPARE(int(params.size()), 2);
        QCOMPARE(params.at(0).name, QStringLiteral("gtid_mode"));
        QCOMPARE(params.at(0).value, QStringLiteral("ON"));
    }

    void dialogUiAndFourThemes() {
        ConnectionProfile profile;
        profile.name = QStringLiteral("px-test");
        profile.host = QStringLiteral("127.0.0.1");
        profile.port = 8527;
        profile.user = QStringLiteral("px_admin");
        profile.database = QStringLiteral("shop");
        profile.driver = DatabaseKind::PolarDbX;

        QPointer<ui::DistMysqlToolsDialog> dlg(new ui::DistMysqlToolsDialog(profile));
        QVERIFY(dlg->testAttribute(Qt::WA_DeleteOnClose));
        QCOMPARE(dlg->engine(), DistMysqlDbaEngine::PolarDbX);

        auto *sidebar = dlg->findChild<QListWidget *>(QStringLiteral("distMysqlSidebar"));
        auto *pages = dlg->findChild<QStackedWidget *>(QStringLiteral("distMysqlPages"));
        auto *console = dlg->findChild<QPlainTextEdit *>(QStringLiteral("distMysqlConsole"));
        QVERIFY(sidebar != nullptr);
        QVERIFY(pages != nullptr);
        QVERIFY(console != nullptr);
        QCOMPARE(pages->count(), 4);
        QVERIFY(sidebar->width() >= 212);

        dlg->switchToPage(0);
        dlg->previewClusterSql();
        QVERIFY(console->toPlainText().contains(QStringLiteral("SHOW STORAGE;")));

        dlg->switchToPage(2);
        dlg->setSessionActionId(8899);
        dlg->previewKillSessionSql();
        QVERIFY(console->toPlainText().contains(QStringLiteral("KILL QUERY 8899;")));

        dlg->switchToPage(3);
        dlg->setBackupFormValues(DistMysqlDbaBackupTool::Mysqldump,
                                 QStringLiteral("shop"),
                                 QStringLiteral("/tmp/shop.sql"),
                                 4,
                                 false);
        auto *bkBtn = dlg->findChild<QPushButton *>(QStringLiteral("distMysqlPreviewBackupBtn"));
        QVERIFY(bkBtn != nullptr);
        bkBtn->click();
        QVERIFY(console->toPlainText().contains(QStringLiteral("--password=<PASSWORD>")));
        QVERIFY(console->toPlainText().contains(QStringLiteral("-u px_admin")));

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

QTEST_MAIN(DistMysqlDbaTest)
#include "dist_mysql_dba_test.moc"
