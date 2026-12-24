// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "mysql_tools_dialog.hpp"
#include "quesail/mysql_dba.hpp"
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

class MysqlDbaTest final : public QObject {
    Q_OBJECT

private slots:
    void identifierQuotingAndSqlBuilders() {
        QCOMPARE(quoteMysqlIdentifier(QStringLiteral("orders")), QStringLiteral("`orders`"));
        QCOMPARE(quoteMysqlIdentifier(QStringLiteral("my`tbl")), QStringLiteral("`my``tbl`"));
        QCOMPARE(quoteMysqlQualifiedTable(QStringLiteral("app_db"), QStringLiteral("orders")),
                 QStringLiteral("`app_db`.`orders`"));

        const QString dSql = buildMysqlTopDigestsSql(QStringLiteral("app_db"), 999, QStringLiteral("rows_examined"));
        QVERIFY(dSql.contains(QStringLiteral("performance_schema.events_statements_summary_by_digest")));
        QVERIFY(dSql.contains(QStringLiteral("WHERE SCHEMA_NAME = 'app_db'")));
        QVERIFY(dSql.contains(QStringLiteral("ORDER BY SUM_ROWS_EXAMINED DESC")));
        QVERIFY(dSql.contains(QStringLiteral("LIMIT 500;")));

        const QString dNoIdx = buildMysqlTopDigestsSql(QString{}, 0, QStringLiteral("no_index"));
        QVERIFY(!dNoIdx.contains(QStringLiteral("WHERE SCHEMA_NAME")));
        QVERIFY(dNoIdx.contains(QStringLiteral("SUM_NO_INDEX_USED DESC")));
        QVERIFY(dNoIdx.contains(QStringLiteral("LIMIT 1;")));

        QCOMPARE(buildMysqlProcesslistSql(), QStringLiteral("SHOW FULL PROCESSLIST;"));
        QCOMPARE(buildMysqlKillSql(42, true), QStringLiteral("KILL QUERY 42;"));
        QCOMPARE(buildMysqlKillSql(42, false), QStringLiteral("KILL 42;"));

        const QString lockSql = buildMysqlLockWaitsSql();
        QVERIFY(lockSql.contains(QStringLiteral("performance_schema.data_lock_waits")));
        QVERIFY(lockSql.contains(QStringLiteral("performance_schema.data_locks")));
        QVERIFY(lockSql.contains(QStringLiteral("performance_schema.threads")));

        QCOMPARE(buildMysqlInnoDbStatusSql(), QStringLiteral("SHOW ENGINE INNODB STATUS;"));

        QCOMPARE(buildMysqlReplicaStatusSql(true), QStringLiteral("SHOW REPLICA STATUS;"));
        QCOMPARE(buildMysqlReplicaStatusSql(false), QStringLiteral("SHOW SLAVE STATUS;"));
        QCOMPARE(buildMysqlReplicaStatusSql(true, QStringLiteral("ch_main")),
                 QStringLiteral("SHOW REPLICA STATUS FOR CHANNEL 'ch_main';"));

        QVERIFY(buildMysqlGroupMembersSql().contains(QStringLiteral("replication_group_members")));
        QCOMPARE(buildMysqlWsrepStatusSql(), QStringLiteral("SHOW GLOBAL STATUS LIKE 'wsrep_%';"));
        QCOMPARE(buildMysqlBinaryLogsSql(), QStringLiteral("SHOW BINARY LOGS;"));
        QVERIFY(buildMysqlGtidStatusSql(false).contains(QStringLiteral("@@gtid_mode")));
        QVERIFY(buildMysqlGtidStatusSql(true).contains(QStringLiteral("@@gtid_current_pos")));

        const QString fragSql = buildMysqlTableFragSql(QStringLiteral("app_db"), 15.5, 2097152, 80);
        QVERIFY(fragSql.contains(QStringLiteral("information_schema.TABLES")));
        QVERIFY(fragSql.contains(QStringLiteral("TABLE_SCHEMA = 'app_db'")));
        QVERIFY(fragSql.contains(QStringLiteral("DATA_FREE >= 2097152")));
        QVERIFY(fragSql.contains(QStringLiteral("15.50")));
        QVERIFY(fragSql.contains(QStringLiteral("LIMIT 80;")));

        QCOMPARE(buildMysqlOptimizeTableSql(QStringLiteral("app_db"), QStringLiteral("orders")),
                 QStringLiteral("OPTIMIZE TABLE `app_db`.`orders`;"));
        QCOMPARE(buildMysqlAnalyzeTableSql(QStringLiteral("app_db"), QStringLiteral("orders")),
                 QStringLiteral("ANALYZE TABLE `app_db`.`orders`;"));
    }

    void validationRejectionsThrow() {
        QVERIFY_EXCEPTION_THROWN(quoteMysqlIdentifier(QString{}), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(quoteMysqlIdentifier(QStringLiteral("bad;tbl")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(quoteMysqlIdentifier(QStringLiteral("a--b")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(quoteMysqlIdentifier(QStringLiteral("a/*b")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(quoteMysqlIdentifier(QStringLiteral("a\nb")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(quoteMysqlIdentifier(QString(65, QLatin1Char('x'))), std::runtime_error);

        QVERIFY_EXCEPTION_THROWN(buildMysqlKillSql(0, true), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildMysqlKillSql(-7, false), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildMysqlReplicaStatusSql(true, QStringLiteral("bad;ch")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildMysqlTableFragSql(QString{}, -1.0, 0, 10), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildMysqlTableFragSql(QString{}, 101.0, 0, 10), std::runtime_error);

        MysqlBackupCliOptions badCli;
        badCli.outputPath = QString{};
        QVERIFY_EXCEPTION_THROWN(buildMysqlBackupCliCommand(badCli), std::runtime_error);

        badCli.outputPath = QStringLiteral("/tmp/out.sql");
        badCli.port = 70000;
        QVERIFY_EXCEPTION_THROWN(buildMysqlBackupCliCommand(badCli), std::runtime_error);

        badCli.port = 3306;
        badCli.setGtidPurged = QStringLiteral("INVALID");
        QVERIFY_EXCEPTION_THROWN(buildMysqlBackupCliCommand(badCli), std::runtime_error);

        badCli.setGtidPurged = QStringLiteral("OFF");
        badCli.user = QStringLiteral("root --password=secret");
        QVERIFY_EXCEPTION_THROWN(buildMysqlBackupCliCommand(badCli), std::runtime_error);
    }

    void queryResultParsers() {
        QueryResult digRes;
        digRes.columns = QStringList{
            QStringLiteral("SCHEMA_NAME"), QStringLiteral("DIGEST_TEXT"),
            QStringLiteral("COUNT_STAR"), QStringLiteral("avg_timer_wait_ms"),
            QStringLiteral("max_timer_wait_ms"), QStringLiteral("SUM_ROWS_EXAMINED"),
            QStringLiteral("SUM_ROWS_SENT"), QStringLiteral("SUM_NO_INDEX_USED")
        };
        digRes.rows.append(QVector<QVariant>{
            QStringLiteral("shop"), QStringLiteral("SELECT * FROM orders WHERE user_id = ?"),
            qint64(120), 42.75, 198.2, qint64(50000), qint64(120), qint64(3)
        });
        const auto digests = parseMysqlTopDigests(digRes);
        QCOMPARE(int(digests.size()), 1);
        QCOMPARE(digests.at(0).schemaName, QStringLiteral("shop"));
        QCOMPARE(digests.at(0).countStar, qint64(120));
        QCOMPARE(digests.at(0).sumNoIndexUsed, qint64(3));

        QueryResult procRes;
        procRes.columns = QStringList{
            QStringLiteral("Id"), QStringLiteral("User"), QStringLiteral("Host"),
            QStringLiteral("db"), QStringLiteral("Command"), QStringLiteral("Time"),
            QStringLiteral("State"), QStringLiteral("Info")
        };
        procRes.rows.append(QVector<QVariant>{
            qint64(88), QStringLiteral("app"), QStringLiteral("10.0.0.5:51234"),
            QStringLiteral("shop"), QStringLiteral("Query"), qint64(15),
            QStringLiteral("Sending data"), QStringLiteral("SELECT COUNT(*) FROM orders")
        });
        const auto procs = parseMysqlProcesslist(procRes);
        QCOMPARE(int(procs.size()), 1);
        QCOMPARE(procs.at(0).id, qint64(88));
        QCOMPARE(procs.at(0).timeSec, qint64(15));

        QueryResult lwRes;
        lwRes.columns = QStringList{
            QStringLiteral("waiting_trx_id"), QStringLiteral("waiting_thread_id"),
            QStringLiteral("waiting_query"), QStringLiteral("blocking_trx_id"),
            QStringLiteral("blocking_thread_id"), QStringLiteral("blocking_query"),
            QStringLiteral("object_schema"), QStringLiteral("object_name"),
            QStringLiteral("lock_type"), QStringLiteral("lock_mode"),
            QStringLiteral("wait_seconds")
        };
        lwRes.rows.append(QVector<QVariant>{
            QStringLiteral("9001"), QStringLiteral("12"), QStringLiteral("UPDATE orders SET s=1"),
            QStringLiteral("9000"), QStringLiteral("11"), QStringLiteral("UPDATE orders SET s=2"),
            QStringLiteral("shop"), QStringLiteral("orders"),
            QStringLiteral("RECORD"), QStringLiteral("X"), 9.5
        });
        const auto waits = parseMysqlLockWaits(lwRes);
        QCOMPARE(int(waits.size()), 1);
        QCOMPARE(waits.at(0).objectName, QStringLiteral("orders"));
        QCOMPARE(waits.at(0).waitSeconds, 9.5);

        QueryResult repRes;
        repRes.columns = QStringList{
            QStringLiteral("Channel_Name"), QStringLiteral("Replica_IO_Running"),
            QStringLiteral("Replica_SQL_Running"), QStringLiteral("Source_Host"),
            QStringLiteral("Source_Log_File"), QStringLiteral("Read_Source_Log_Pos"),
            QStringLiteral("Seconds_Behind_Source"), QStringLiteral("Last_Error")
        };
        repRes.rows.append(QVector<QVariant>{
            QStringLiteral("main"), QStringLiteral("Yes"), QStringLiteral("Yes"),
            QStringLiteral("db-primary"), QStringLiteral("mysql-bin.000123"),
            QStringLiteral("45678"), qint64(0), QString{}
        });
        const auto reps = parseMysqlReplicaStatus(repRes);
        QCOMPARE(int(reps.size()), 1);
        QCOMPARE(reps.at(0).ioRunning, QStringLiteral("Yes"));
        QCOMPARE(reps.at(0).secondsBehind, qint64(0));

        QueryResult gtidRes;
        gtidRes.columns = QStringList{QStringLiteral("gtid_mode"), QStringLiteral("gtid_executed")};
        gtidRes.rows.append(QVector<QVariant>{QStringLiteral("ON"), QStringLiteral("uuid:1-100")});
        const auto gtid = parseMysqlGtidStatus(gtidRes, false);
        QCOMPARE(gtid.gtidMode, QStringLiteral("ON"));
        QCOMPARE(gtid.gtidExecuted, QStringLiteral("uuid:1-100"));

        QueryResult mariaGtidRes;
        mariaGtidRes.columns = QStringList{QStringLiteral("gtid_current_pos"), QStringLiteral("gtid_executed")};
        mariaGtidRes.rows.append(QVector<QVariant>{QStringLiteral("0-1-50"), QStringLiteral("0-1-50")});
        const auto mGtid = parseMysqlGtidStatus(mariaGtidRes, true);
        QCOMPARE(mGtid.gtidCurrentPos, QStringLiteral("0-1-50"));

        QueryResult mgrRes;
        mgrRes.columns = QStringList{
            QStringLiteral("CHANNEL_NAME"), QStringLiteral("MEMBER_ID"),
            QStringLiteral("MEMBER_HOST"), QStringLiteral("MEMBER_PORT"),
            QStringLiteral("MEMBER_STATE"), QStringLiteral("MEMBER_ROLE"),
            QStringLiteral("MEMBER_VERSION")
        };
        mgrRes.rows.append(QVector<QVariant>{
            QStringLiteral("group_replication_applier"), QStringLiteral("m-1"),
            QStringLiteral("10.0.0.1"), 3306, QStringLiteral("ONLINE"),
            QStringLiteral("PRIMARY"), QStringLiteral("8.0.36")
        });
        const auto mgr = parseMysqlGroupMembers(mgrRes);
        QCOMPARE(int(mgr.size()), 1);
        QCOMPARE(mgr.at(0).memberRole, QStringLiteral("PRIMARY"));

        QueryResult wsRes;
        wsRes.columns = QStringList{QStringLiteral("Variable_name"), QStringLiteral("Value")};
        wsRes.rows.append(QVector<QVariant>{QStringLiteral("wsrep_cluster_size"), QStringLiteral("3")});
        const auto ws = parseMysqlWsrepStatus(wsRes);
        QCOMPARE(int(ws.size()), 1);
        QCOMPARE(ws.at(0).value, QStringLiteral("3"));

        QueryResult binRes;
        binRes.columns = QStringList{QStringLiteral("Log_name"), QStringLiteral("File_size"), QStringLiteral("Encrypted")};
        binRes.rows.append(QVector<QVariant>{QStringLiteral("mysql-bin.000010"), qint64(104857600), QStringLiteral("No")});
        const auto bins = parseMysqlBinaryLogs(binRes);
        QCOMPARE(int(bins.size()), 1);
        QCOMPARE(bins.at(0).fileSize, qint64(104857600));

        QueryResult fragRes;
        fragRes.columns = QStringList{
            QStringLiteral("TABLE_SCHEMA"), QStringLiteral("TABLE_NAME"),
            QStringLiteral("ENGINE"), QStringLiteral("TABLE_ROWS"),
            QStringLiteral("DATA_LENGTH"), QStringLiteral("INDEX_LENGTH"),
            QStringLiteral("DATA_FREE"), QStringLiteral("frag_pct")
        };
        fragRes.rows.append(QVector<QVariant>{
            QStringLiteral("shop"), QStringLiteral("audit_log"), QStringLiteral("InnoDB"),
            qint64(500000), qint64(60000000), qint64(10000000), qint64(30000000), 30.0
        });
        const auto frags = parseMysqlTableFrag(fragRes);
        QCOMPARE(int(frags.size()), 1);
        QCOMPARE(frags.at(0).fragPercent, 30.0);
    }

    void innoDbStatusParsing() {
        const QString sample = QStringLiteral(
            "=====================================\n"
            "2026-12-24 10:15:30 INNODB MONITOR OUTPUT\n"
            "=====================================\n"
            "------------\n"
            "TRANSACTIONS\n"
            "------------\n"
            "History list length 42\n"
            "---TRANSACTION 1001, not started\n"
            "---TRANSACTION 1002, ACTIVE 5 sec\n"
            "---TRANSACTION 1003, ACTIVE 12 sec\n"
            "------------------------\n"
            "LATEST DETECTED DEADLOCK\n"
            "------------------------\n"
            "*** (1) TRANSACTION:\n"
            "UPDATE shop.orders SET state='PAID' WHERE id=1;\n"
            "*** WE ROLL BACK TRANSACTION (1)\n"
            "----------------------\n"
            "BUFFER POOL AND MEMORY\n"
            "----------------------\n"
            "Buffer pool size   65536\n"
            "Free buffers       4096\n"
            "Buffer pool hit rate 987 / 1000, young-making rate 1 / 1000\n"
            "END OF INNODB MONITOR OUTPUT\n");

        const auto summary = parseInnoDbStatus(sample);
        QVERIFY2(summary.valid, qPrintable(summary.error));
        QCOMPARE(summary.bufferPoolTotalPages, qint64(65536));
        QCOMPARE(summary.bufferPoolFreePages, qint64(4096));
        QVERIFY(qAbs(summary.bufferPoolHitRatePct - 98.7) < 0.01);
        QCOMPARE(summary.historyListLength, qint64(42));
        QCOMPARE(summary.totalTransactionCount, 3);
        QCOMPARE(summary.activeTransactionCount, 2);
        QVERIFY(summary.deadlockSnippet.contains(QStringLiteral("UPDATE shop.orders")));
        QVERIFY(summary.deadlockSnippet.contains(QStringLiteral("WE ROLL BACK TRANSACTION (1)")));

        QVERIFY(!parseInnoDbStatus(QStringLiteral("   ")).valid);
        QVERIFY(!parseInnoDbStatus(QStringLiteral("random unrelated text")).valid);
    }

    void redactedBackupCliBuilders() {
        MysqlBackupCliOptions opt;
        opt.useMydumper = false;
        opt.host = QStringLiteral("db.internal");
        opt.port = 3307;
        opt.user = QStringLiteral("backup_ro");
        opt.database = QStringLiteral("shop");
        opt.tables = QStringList{QStringLiteral("orders"), QStringLiteral("items")};
        opt.outputPath = QStringLiteral("/backups/shop.sql");
        opt.singleTransaction = true;
        opt.routines = true;
        opt.triggers = true;
        opt.events = true;
        opt.setGtidPurged = QStringLiteral("OFF");
        opt.compress = true;

        const QString dumpCmd = buildMysqlBackupCliCommand(opt);
        QVERIFY(dumpCmd.contains(QStringLiteral("mysqldump")));
        QVERIFY(dumpCmd.contains(QStringLiteral("-p'<PASSWORD>'")));
        QVERIFY(dumpCmd.contains(QStringLiteral("--single-transaction")));
        QVERIFY(dumpCmd.contains(QStringLiteral("--routines")));
        QVERIFY(dumpCmd.contains(QStringLiteral("--triggers")));
        QVERIFY(dumpCmd.contains(QStringLiteral("--events")));
        QVERIFY(dumpCmd.contains(QStringLiteral("--set-gtid-purged=OFF")));
        QVERIFY(dumpCmd.contains(QStringLiteral("--compress")));
        QVERIFY(dumpCmd.contains(QStringLiteral("shop orders items")));

        opt.useMydumper = true;
        opt.threads = 8;
        opt.useDefaultsExtraFile = true;
        opt.defaultsExtraFilePath = QStringLiteral("/etc/my_backup.cnf");
        const QString mydCmd = buildMysqlBackupCliCommand(opt);
        QVERIFY(mydCmd.contains(QStringLiteral("mydumper")));
        QVERIFY(mydCmd.contains(QStringLiteral("--defaults-extra-file=/etc/my_backup.cnf")));
        QVERIFY(!mydCmd.contains(QStringLiteral("<PASSWORD>")));
        QVERIFY(mydCmd.contains(QStringLiteral("-t 8")));
        QVERIFY(mydCmd.contains(QStringLiteral("-B shop")));
        QVERIFY(mydCmd.contains(QStringLiteral("-T 'shop.orders,shop.items'")));
        QVERIFY(mydCmd.contains(QStringLiteral("-o /backups/shop.sql")));
    }

    void dialogPagesSampleCliAndThemes() {
        ConnectionProfile profile;
        profile.name = QStringLiteral("Test MySQL");
        profile.driver = DatabaseKind::MySQL;
        profile.host = QStringLiteral("127.0.0.1");
        profile.port = 3306;
        profile.user = QStringLiteral("dba");
        profile.database = QStringLiteral("app_db");

        QPointer<ui::MysqlToolsDialog> dlg(new ui::MysqlToolsDialog(profile));
        QVERIFY(!dlg.isNull());
        QVERIFY(dlg->testAttribute(Qt::WA_DeleteOnClose));

        auto *sidebar = dlg->findChild<QListWidget *>(QStringLiteral("mysqlSidebar"));
        auto *pages = dlg->findChild<QStackedWidget *>(QStringLiteral("mysqlPages"));
        auto *console = dlg->findChild<QPlainTextEdit *>(QStringLiteral("mysqlConsole"));
        QVERIFY(sidebar != nullptr);
        QVERIFY(pages != nullptr);
        QVERIFY(console != nullptr);
        QCOMPARE(sidebar->count(), 4);
        QCOMPARE(pages->count(), 4);

        for (int i = 0; i < 4; ++i) {
            dlg->switchToPage(i);
            QCOMPARE(dlg->currentPageIndex(), i);
            QCOMPARE(pages->currentIndex(), i);
        }

        dlg->switchToPage(1);
        auto *sampleBtn = dlg->findChild<QPushButton *>(QStringLiteral("mysqlInnoDbSampleBtn"));
        QVERIFY(sampleBtn != nullptr);
        sampleBtn->click();
        QVERIFY(dlg->innoDbHitRateText().contains(QStringLiteral("99.80%")));
        QVERIFY(dlg->innoDbDeadlockText().contains(QStringLiteral("WE ROLL BACK TRANSACTION")));

        dlg->switchToPage(3);
        auto *previewBtn = dlg->findChild<QPushButton *>(QStringLiteral("mysqlCliPreviewBtn"));
        QVERIFY(previewBtn != nullptr);
        previewBtn->click();
        QVERIFY(console->toPlainText().contains(QStringLiteral("mysqldump")));
        QVERIFY(console->toPlainText().contains(QStringLiteral("-p'<PASSWORD>'")));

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

QTEST_MAIN(MysqlDbaTest)
#include "mysql_dba_test.moc"
