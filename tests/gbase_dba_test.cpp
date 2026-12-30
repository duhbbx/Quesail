// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "gbase_tools_dialog.hpp"
#include "quesail/gbase_dba.hpp"
#include "quesail/ui_theme.hpp"
#include "theme_style.hpp"

#include <QApplication>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QPointer>
#include <QStackedWidget>
#include <QtTest/QtTest>
#include <stdexcept>

using namespace quesail;

class GbaseDbaTest final : public QObject {
    Q_OBJECT

private slots:
    void engineMetadataAndDefaults() {
        QVERIFY(GbaseDbaIsSupportedKind(DatabaseKind::GBase8a));
        QVERIFY(GbaseDbaIsSupportedKind(DatabaseKind::GBase8s));
        QVERIFY(GbaseDbaIsSupportedKind(DatabaseKind::GBase8c));
        QVERIFY(!GbaseDbaIsSupportedKind(DatabaseKind::MySQL));

        QCOMPARE(GbaseDbaEngineForKind(DatabaseKind::GBase8a), GbaseDbaEngine::GBase8a);
        QCOMPARE(GbaseDbaEngineForKind(DatabaseKind::GBase8s), GbaseDbaEngine::GBase8s);
        QCOMPARE(GbaseDbaEngineForKind(DatabaseKind::GBase8c), GbaseDbaEngine::GBase8c);
        QCOMPARE(GbaseDbaEngineForKind(DatabaseKind::PostgreSQL), GbaseDbaEngine::Unknown);

        QCOMPARE(GbaseDbaDefaultPort(DatabaseKind::GBase8a), 5258);
        QCOMPARE(GbaseDbaDefaultPort(DatabaseKind::GBase8s), 9088);
        QCOMPARE(GbaseDbaDefaultPort(DatabaseKind::GBase8c), 5432);

        QCOMPARE(GbaseDbaDefaultUser(DatabaseKind::GBase8a), QStringLiteral("gbase"));
        QCOMPARE(GbaseDbaDefaultUser(DatabaseKind::GBase8s), QStringLiteral("gbasedbt"));
        QCOMPARE(GbaseDbaDefaultUser(DatabaseKind::GBase8c), QStringLiteral("gbase"));

        QCOMPARE(GbaseDbaEngineDisplayName(DatabaseKind::GBase8a), QStringLiteral("GBase 8a"));
        QCOMPARE(GbaseDbaEngineDisplayName(DatabaseKind::GBase8s), QStringLiteral("GBase 8s"));
        QCOMPARE(GbaseDbaEngineDisplayName(DatabaseKind::GBase8c), QStringLiteral("GBase 8c"));
    }

    void quotingAndValidation() {
        QCOMPARE(GbaseDbaQuoteIdentifier(QStringLiteral("sales"), DatabaseKind::GBase8a),
                 QStringLiteral("`sales`"));
        QCOMPARE(GbaseDbaQuoteIdentifier(QStringLiteral("a`b"), DatabaseKind::GBase8a),
                 QStringLiteral("`a``b`"));
        QCOMPARE(GbaseDbaQuoteIdentifier(QStringLiteral("sales"), DatabaseKind::GBase8s),
                 QStringLiteral("\"sales\""));
        QCOMPARE(GbaseDbaQuoteIdentifier(QStringLiteral("a\"b"), DatabaseKind::GBase8c),
                 QStringLiteral("\"a\"\"b\""));

        QCOMPARE(GbaseDbaQuoteQualifiedTable(QStringLiteral("dw"), QStringLiteral("orders"), DatabaseKind::GBase8a),
                 QStringLiteral("`dw`.`orders`"));
        QCOMPARE(GbaseDbaQuoteQualifiedTable(QStringLiteral("public"), QStringLiteral("orders"), DatabaseKind::GBase8c),
                 QStringLiteral("\"public\".\"orders\""));

        QVERIFY_EXCEPTION_THROWN(
            GbaseDbaQuoteIdentifier(QStringLiteral("bad;drop"), DatabaseKind::GBase8a),
            std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(
            GbaseDbaValidateSingleLine(QStringLiteral("a\nb"), QStringLiteral("test")),
            std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(GbaseDbaValidatePort(0), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(GbaseDbaValidatePort(70000), std::runtime_error);
        QCOMPARE(GbaseDbaValidatePort(5258), 5258);

        QCOMPARE(GbaseDbaValidateSessionId(QStringLiteral("42")), QStringLiteral("42"));
        QVERIFY_EXCEPTION_THROWN(GbaseDbaValidateSessionId(QStringLiteral("0")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(GbaseDbaValidateSessionId(QStringLiteral("42; DROP TABLE x")), std::runtime_error);
    }

    void clusterAndStorageSqlBuilders() {
        QCOMPARE(GbaseDbaBuildClusterNodesSql(DatabaseKind::GBase8a), QStringLiteral("SHOW NODES;"));
        QCOMPARE(GbaseDbaBuildClusterStatusSql(DatabaseKind::GBase8a), QStringLiteral("SHOW CLUSTER STATUS;"));
        QVERIFY(GbaseDbaBuildClusterTopologySql(DatabaseKind::GBase8a).contains(QStringLiteral("CLUSTER_TABLES")));

        QVERIFY(GbaseDbaBuildClusterNodesSql(DatabaseKind::GBase8s).contains(QStringLiteral("sysmaster:syschunks")));
        QVERIFY(GbaseDbaBuildClusterStatusSql(DatabaseKind::GBase8s).contains(QStringLiteral("sysmaster:syschecks")));
        QVERIFY(GbaseDbaBuildClusterStatusSql(DatabaseKind::GBase8s).contains(QStringLiteral("onstat -")));

        QVERIFY(GbaseDbaBuildClusterNodesSql(DatabaseKind::GBase8c).contains(QStringLiteral("pgxc_node")));
        QVERIFY(GbaseDbaBuildClusterStatusSql(DatabaseKind::GBase8c).contains(QStringLiteral("pg_stat_replication")));

        QVERIFY(GbaseDbaBuildStorageSql(DatabaseKind::GBase8s).contains(QStringLiteral("sysmaster:sysdbspaces")));
        QVERIFY(GbaseDbaBuildStorageSql(DatabaseKind::GBase8c).contains(QStringLiteral("pg_tablespace")));
        QVERIFY(GbaseDbaBuildSkewCheckSql(DatabaseKind::GBase8c, QStringLiteral("public"), QStringLiteral("orders"))
                    .contains(QStringLiteral("pgxc_get_table_skewness")));
        QVERIFY(GbaseDbaBuildSkewCheckSql(DatabaseKind::GBase8a, QStringLiteral("dw"), QStringLiteral("fact"))
                    .contains(QStringLiteral("DISTRIBUTE_COLUMN")));

        ConnectionProfile p8s;
        p8s.driver = DatabaseKind::GBase8s;
        p8s.host = QStringLiteral("10.0.0.5");
        const QString onspaces = GbaseDbaBuildOnspacesPreview(
            p8s, QStringLiteral("datadbs1"), QStringLiteral("/chunks/d1"), 1024, 0);
        QVERIFY(onspaces.contains(QStringLiteral("onspaces -c -d datadbs1")));
        QVERIFY(onspaces.contains(QStringLiteral("onspaces -a datadbs1")));
    }

    void sessionLockSlowAndMaintenanceSql() {
        QCOMPARE(GbaseDbaBuildSessionsSql(DatabaseKind::GBase8a), QStringLiteral("SHOW FULL PROCESSLIST;"));
        QVERIFY(GbaseDbaBuildSessionsSql(DatabaseKind::GBase8s).contains(QStringLiteral("sysmaster:syssessions")));
        const QString g8cSess = GbaseDbaBuildSessionsSql(DatabaseKind::GBase8c);
        QVERIFY(g8cSess.contains(QStringLiteral("pg_stat_activity")));
        QVERIFY(g8cSess.contains(QStringLiteral("CASE WHEN waiting THEN 'Lock' ELSE '' END AS wait_event_type")));
        QVERIFY(!g8cSess.contains(QStringLiteral("wait_event_type, wait_event")));

        QVERIFY(GbaseDbaBuildLockWaitsSql(DatabaseKind::GBase8s).contains(QStringLiteral("sysmaster:syslocks")));
        const QString g8cLocks = GbaseDbaBuildLockWaitsSql(DatabaseKind::GBase8c);
        QVERIFY(g8cLocks.contains(QStringLiteral("pg_locks")));
        QVERIFY(g8cLocks.contains(QStringLiteral("CASE WHEN ba.waiting THEN 'Lock'")));
        QVERIFY(!g8cLocks.contains(QStringLiteral("ba.wait_event")));

        QCOMPARE(GbaseDbaBuildTerminateSessionSql(DatabaseKind::GBase8a, QStringLiteral("123"), true),
                 QStringLiteral("KILL QUERY 123;"));
        QCOMPARE(GbaseDbaBuildTerminateSessionSql(DatabaseKind::GBase8a, QStringLiteral("123"), false),
                 QStringLiteral("KILL 123;"));
        QVERIFY(GbaseDbaBuildTerminateSessionSql(DatabaseKind::GBase8s, QStringLiteral("88"))
                    .contains(QStringLiteral("onmode -z 88")));
        QCOMPARE(GbaseDbaBuildTerminateSessionSql(DatabaseKind::GBase8c, QStringLiteral("9001"), true),
                 QStringLiteral("SELECT pg_cancel_backend(9001);"));
        QCOMPARE(GbaseDbaBuildTerminateSessionSql(DatabaseKind::GBase8c, QStringLiteral("9001"), false),
                 QStringLiteral("SELECT pg_terminate_backend(9001);"));

        QCOMPARE(GbaseDbaBuildMaintenanceSql(DatabaseKind::GBase8a, QStringLiteral("dw"), QStringLiteral("t1"), QStringLiteral("optimize")),
                 QStringLiteral("OPTIMIZE TABLE `dw`.`t1`;"));
        QVERIFY(GbaseDbaBuildMaintenanceSql(DatabaseKind::GBase8s, QString(), QString(), QStringLiteral("checkpoint"))
                    .contains(QStringLiteral("onmode -c")));
        QCOMPARE(GbaseDbaBuildMaintenanceSql(DatabaseKind::GBase8c, QStringLiteral("public"), QStringLiteral("t1"), QStringLiteral("vacuum_analyze")),
                 QStringLiteral("VACUUM ANALYZE \"public\".\"t1\";"));
    }

    void backupCommandsAndSecretRedaction() {
        const QString raw = QStringLiteral(
            "gccli -h 10.0.0.2 -P 5258 -u gbase -p SuperSecret123 "
            "--password=AnotherSecret PGPASSWORD=PgSec postgres://u:UriSec@host/db");
        const QString redacted = GbaseDbaRedactSecrets(raw);
        QVERIFY(!redacted.contains(QStringLiteral("SuperSecret123")));
        QVERIFY(!redacted.contains(QStringLiteral("AnotherSecret")));
        QVERIFY(!redacted.contains(QStringLiteral("PgSec")));
        QVERIFY(!redacted.contains(QStringLiteral("UriSec")));
        QVERIFY(redacted.contains(QStringLiteral("-P 5258")));
        QVERIFY(redacted.contains(QStringLiteral("<PASSWORD>")));

        // Placeholders remain untouched
        const QString ph = QStringLiteral("gccli -h 127.0.0.1 -P 5258 -u gbase -p <PASSWORD>");
        QCOMPARE(GbaseDbaRedactSecrets(ph), ph);

        GbaseDbaBackupOptions opt8a;
        opt8a.kind = DatabaseKind::GBase8a;
        opt8a.host = QStringLiteral("10.0.0.1");
        opt8a.database = QStringLiteral("dw");
        opt8a.tool = QStringLiteral("gcrcman");
        opt8a.outputPath = QStringLiteral("/bak/dw");
        const QString cmd8a = GbaseDbaBuildBackupCommand(opt8a);
        QVERIFY(cmd8a.contains(QStringLiteral("gcrcman")));
        QVERIFY(cmd8a.contains(QStringLiteral("<PASSWORD>")));

        GbaseDbaBackupOptions opt8s;
        opt8s.kind = DatabaseKind::GBase8s;
        opt8s.tool = QStringLiteral("ontape");
        opt8s.level = 1;
        opt8s.outputPath = QStringLiteral("/bak/8s.bak");
        const QString cmd8s = GbaseDbaBuildBackupCommand(opt8s);
        QVERIFY(cmd8s.contains(QStringLiteral("ontape -s -L 1")));

        GbaseDbaBackupOptions opt8sBar = opt8s;
        opt8sBar.tool = QStringLiteral("onbar");
        opt8sBar.level = 0;
        QVERIFY(GbaseDbaBuildBackupCommand(opt8sBar).contains(QStringLiteral("onbar -b -L 0")));

        GbaseDbaBackupOptions opt8c;
        opt8c.kind = DatabaseKind::GBase8c;
        opt8c.tool = QStringLiteral("gs_dump");
        opt8c.database = QStringLiteral("app");
        opt8c.schema = QStringLiteral("public");
        opt8c.outputPath = QStringLiteral("/bak/app.dump");
        const QString cmd8c = GbaseDbaBuildBackupCommand(opt8c);
        QVERIFY(cmd8c.contains(QStringLiteral("gs_dump")));
        QVERIFY(cmd8c.contains(QStringLiteral("-W")));
        QVERIFY(cmd8c.contains(QStringLiteral("-n public")));

        opt8c.tool = QStringLiteral("gs_basebackup");
        QVERIFY(GbaseDbaBuildBackupCommand(opt8c).contains(QStringLiteral("gs_basebackup")));
    }

    void parsersHandleAllVariants() {
        QueryResult r8a;
        r8a.columns = QStringList{QStringLiteral("node_id"), QStringLiteral("node_name"),
                                  QStringLiteral("node_type"), QStringLiteral("status"),
                                  QStringLiteral("ip"), QStringLiteral("port")};
        r8a.rows.append(QVector<QVariant>{1, QStringLiteral("gnode1"), QStringLiteral("DATA"),
                                          QStringLiteral("ONLINE"), QStringLiteral("10.0.0.10"), 5050});
        const auto nodes8a = GbaseDbaParseClusterNodes(DatabaseKind::GBase8a, r8a);
        QCOMPARE(int(nodes8a.size()), 1);
        QCOMPARE(nodes8a.at(0).nodeName, QStringLiteral("gnode1"));
        QCOMPARE(nodes8a.at(0).status, QStringLiteral("ONLINE"));

        QueryResult r8s;
        r8s.columns = QStringList{QStringLiteral("chknum"), QStringLiteral("dbsnum"),
                                  QStringLiteral("fname"), QStringLiteral("pagesize"),
                                  QStringLiteral("chksize"), QStringLiteral("nfree"),
                                  QStringLiteral("is_offline"), QStringLiteral("is_recovering")};
        r8s.rows.append(QVector<QVariant>{1, 1, QStringLiteral("/dbs/rootdbs"), 2048, 10000, 4000, 0, 0});
        const auto nodes8s = GbaseDbaParseClusterNodes(DatabaseKind::GBase8s, r8s);
        QCOMPARE(int(nodes8s.size()), 1);
        QCOMPARE(nodes8s.at(0).status, QStringLiteral("ONLINE"));

        QueryResult r8c;
        r8c.columns = QStringList{QStringLiteral("node_name"), QStringLiteral("node_type"),
                                  QStringLiteral("node_host"), QStringLiteral("node_port"),
                                  QStringLiteral("node_is_primary")};
        r8c.rows.append(QVector<QVariant>{QStringLiteral("dn1"), QStringLiteral("D"),
                                          QStringLiteral("10.0.0.21"), 5432, true});
        const auto nodes8c = GbaseDbaParseClusterNodes(DatabaseKind::GBase8c, r8c);
        QCOMPARE(int(nodes8c.size()), 1);
        QCOMPARE(nodes8c.at(0).nodeName, QStringLiteral("dn1"));
        QCOMPARE(nodes8c.at(0).status, QStringLiteral("PRIMARY"));

        QueryResult locks8c;
        locks8c.columns = QStringList{QStringLiteral("blocked_pid"), QStringLiteral("blocked_user"),
                                      QStringLiteral("blocked_query"), QStringLiteral("blocking_pid"),
                                      QStringLiteral("blocking_user"), QStringLiteral("blocking_query"),
                                      QStringLiteral("lock_object"), QStringLiteral("lock_mode"),
                                      QStringLiteral("wait_event")};
        locks8c.rows.append(QVector<QVariant>{101, QStringLiteral("u1"), QStringLiteral("UPDATE t"),
                                              102, QStringLiteral("u2"), QStringLiteral("LOCK t"),
                                              QStringLiteral("relation"), QStringLiteral("RowExclusiveLock"),
                                              QStringLiteral("Lock")});
        const auto parsedLocks = GbaseDbaParseLockWaits(DatabaseKind::GBase8c, locks8c);
        QCOMPARE(int(parsedLocks.size()), 1);
        QCOMPARE(parsedLocks.at(0).blockedId, QStringLiteral("101"));
        QCOMPARE(parsedLocks.at(0).blockingId, QStringLiteral("102"));
    }

    void dialogSmokeAndFourThemes() {
        const QVector<DatabaseKind> kinds{
            DatabaseKind::GBase8a, DatabaseKind::GBase8s, DatabaseKind::GBase8c};
        const QStringList themes{
            QStringLiteral("light"), QStringLiteral("dark"),
            QStringLiteral("light-yellow"), QStringLiteral("light-green")};

        for (int k = 0; k < int(kinds.size()); ++k) {
            ConnectionProfile profile;
            profile.name = QStringLiteral("Test GBase");
            profile.driver = kinds.at(k);
            profile.host = QStringLiteral("127.0.0.1");
            profile.user = GbaseDbaDefaultUser(kinds.at(k));
            profile.database = QStringLiteral("testdb");

            QPointer<ui::GbaseToolsDialog> dlg = new ui::GbaseToolsDialog(profile);
            QVERIFY(dlg);
            QVERIFY(dlg->testAttribute(Qt::WA_DeleteOnClose));

            auto *sidebar = dlg->findChild<QListWidget *>(QStringLiteral("gbaseSidebar"));
            auto *pages = dlg->findChild<QStackedWidget *>(QStringLiteral("gbasePages"));
            auto *console = dlg->findChild<QPlainTextEdit *>(QStringLiteral("gbaseConsoleOutput"));
            QVERIFY(sidebar != nullptr);
            QVERIFY(pages != nullptr);
            QVERIFY(console != nullptr);
            QVERIFY(sidebar->width() >= 212);
            QCOMPARE(pages->count(), kinds.at(k) == DatabaseKind::GBase8c ? 6 : 4);

            for (int p = 0; p < 4; ++p) {
                dlg->switchToPage(p);
                QCOMPARE(dlg->currentPageIndex(), p);
            }

            dlg->previewClusterNodesSql();
            dlg->previewClusterCli();
            dlg->previewStorageSql();
            dlg->setSkewFormValues(QStringLiteral("public"), QStringLiteral("orders"));
            dlg->previewSkewSql();
            dlg->setOnspacesFormValues(QStringLiteral("datadbs1"), QStringLiteral("/tmp/chk1"), 512);
            dlg->previewOnspacesCli();
            dlg->previewSessionsSql();
            dlg->previewLockWaitsSql();
            dlg->previewSlowSql();
            dlg->setTerminateSessionId(QStringLiteral("77"));
            dlg->previewTerminateSessionSql(false);
            dlg->setMaintenanceFormValues(QStringLiteral("public"), QStringLiteral("orders"));
            dlg->previewMaintenanceSql(QStringLiteral("optimize"));
            dlg->setBackupFormValues(QStringLiteral("/tmp/bak"), QStringLiteral("testdb"));
            dlg->previewBackupCommand();

            QVERIFY(!dlg->consoleText().isEmpty());

            for (int t = 0; t < int(themes.size()); ++t) {
                setCurrentThemeId(themes.at(t));
                dlg->refreshThemeStyles();
            }

            dlg->close();
            QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
            QCoreApplication::processEvents();
            QVERIFY(dlg.isNull());
        }
        setCurrentThemeId(QStringLiteral("light"));
    }
};

QTEST_MAIN(GbaseDbaTest)
#include "gbase_dba_test.moc"
