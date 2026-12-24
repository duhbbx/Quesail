// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/ui_theme.hpp"
#include "quesail/zookeeper_commands.hpp"
#include "quesail/zookeeper_dba.hpp"
#include "theme_style.hpp"
#include "zookeeper_tools_dialog.hpp"

#include <QApplication>
#include <QLabel>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QPointer>
#include <QStackedWidget>
#include <QTableWidget>
#include <QtTest/QtTest>
#include <stdexcept>

using namespace quesail;

class ZooKeeperDbaTest final : public QObject {
    Q_OBJECT

private slots:
    void snapshotExportParseAndDiff() {
        ZkSubtreeSnapshot left;
        left.rootPath = QStringLiteral("/app");
        left.exportedAt = QStringLiteral("2026-12-24T00:00:00Z");

        ZkNodeSnapshot rootNode;
        rootNode.path = QStringLiteral("/app");
        rootNode.data = QByteArray("v1");
        rootNode.version = 1;
        rootNode.acl.append(ZkAclEntry{QStringLiteral("world"), QStringLiteral("anyone"), ZkPermAll});

        ZkNodeSnapshot sameNode;
        sameNode.path = QStringLiteral("/app/same");
        sameNode.data = QByteArray("constant");

        ZkNodeSnapshot removedNode;
        removedNode.path = QStringLiteral("/app/removed");
        removedNode.data = QByteArray("gone");

        ZkNodeSnapshot dataModNode;
        dataModNode.path = QStringLiteral("/app/config");
        dataModNode.data = QByteArray("old-cfg");

        ZkNodeSnapshot aclModNode;
        aclModNode.path = QStringLiteral("/app/secret");
        aclModNode.data = QByteArray("payload");
        aclModNode.acl.append(ZkAclEntry{QStringLiteral("world"), QStringLiteral("anyone"), ZkPermRead});

        ZkNodeSnapshot binNode;
        binNode.path = QStringLiteral("/app/bin");
        binNode.data = QByteArray("\x00\x01\xfe\xff", 4);

        ZkNodeSnapshot nullNode;
        nullNode.path = QStringLiteral("/app/empty_null");
        nullNode.isNullData = true;

        left.nodes = QVector<ZkNodeSnapshot>{
            rootNode, sameNode, removedNode, dataModNode, aclModNode, binNode, nullNode
        };

        const QString json = exportZkSubtreeJson(left, true);
        QVERIFY(json.contains(QStringLiteral("data_b64")));
        QVERIFY(json.contains(QStringLiteral("null_data")));

        QString parseErr;
        const ZkSubtreeSnapshot roundTrip = parseZkSubtreeJson(json, &parseErr);
        QVERIFY2(parseErr.isEmpty(), qPrintable(parseErr));
        QCOMPARE(roundTrip.rootPath, QStringLiteral("/app"));
        QCOMPARE(int(roundTrip.nodes.size()), int(left.nodes.size()));

        bool foundBin = false;
        bool foundNull = false;
        for (int i = 0; i < int(roundTrip.nodes.size()); ++i) {
            const auto &n = roundTrip.nodes.at(i);
            if (n.path == QStringLiteral("/app/bin")) {
                foundBin = true;
                QCOMPARE(n.data, QByteArray("\x00\x01\xfe\xff", 4));
            } else if (n.path == QStringLiteral("/app/empty_null")) {
                foundNull = true;
                QVERIFY(n.isNullData);
            }
        }
        QVERIFY(foundBin);
        QVERIFY(foundNull);

        // Build modified snapshot for diff
        ZkSubtreeSnapshot right = roundTrip;
        QVector<ZkNodeSnapshot> nextNodes;
        for (int i = 0; i < int(right.nodes.size()); ++i) {
            auto n = right.nodes.at(i);
            if (n.path == QStringLiteral("/app/removed"))
                continue;
            if (n.path == QStringLiteral("/app/config"))
                n.data = QByteArray("new-cfg");
            if (n.path == QStringLiteral("/app/secret"))
                n.acl = QVector<ZkAclEntry>{
                    ZkAclEntry{QStringLiteral("ip"), QStringLiteral("10.0.0.1"), ZkPermRead}
                };
            if (n.path == QStringLiteral("/app")) {
                n.data = QByteArray("v2");
                n.acl = QVector<ZkAclEntry>{
                    ZkAclEntry{QStringLiteral("auth"), QString{}, ZkPermRead | ZkPermWrite}
                };
            }
            nextNodes.append(n);
        }
        ZkNodeSnapshot addedNode;
        addedNode.path = QStringLiteral("/app/added");
        addedNode.data = QByteArray("hello");
        nextNodes.append(addedNode);
        right.nodes = nextNodes;

        const ZkSubtreeDiffResult diff = diffZkSubtrees(roundTrip, right);
        QCOMPARE(diff.addedCount, 1);
        QCOMPARE(diff.removedCount, 1);
        QCOMPARE(diff.modifiedCount, 3);

        QMap<QString, ZkDiffKind> kinds;
        for (int i = 0; i < int(diff.entries.size()); ++i)
            kinds.insert(diff.entries.at(i).path, diff.entries.at(i).kind);
        QCOMPARE(kinds.value(QStringLiteral("/app/added")), ZkDiffKind::Added);
        QCOMPARE(kinds.value(QStringLiteral("/app/removed")), ZkDiffKind::Removed);
        QCOMPARE(kinds.value(QStringLiteral("/app/config")), ZkDiffKind::ModifiedData);
        QCOMPARE(kinds.value(QStringLiteral("/app/secret")), ZkDiffKind::ModifiedAcl);
        QCOMPARE(kinds.value(QStringLiteral("/app")), ZkDiffKind::ModifiedBoth);
    }

    void ephemeralAndDistributedLockAnalysis() {
        QString prefix;
        qint64 seq = -1;
        QVERIFY(extractZkSequenceSuffix(QStringLiteral("lock-0000000007"), &prefix, &seq));
        QCOMPARE(prefix, QStringLiteral("lock"));
        QCOMPARE(seq, qint64(7));

        QVERIFY(extractZkSequenceSuffix(
            QStringLiteral("_c_550e8400-e29b-41d4-a716-446655440000-lock-0000000002"),
            &prefix, &seq));
        QCOMPARE(prefix, QStringLiteral("lock"));
        QCOMPARE(seq, qint64(2));
        QVERIFY(!extractZkSequenceSuffix(QStringLiteral("persistent_config")));

        ZkNodeSnapshot p;
        p.path = QStringLiteral("/locks/order");
        p.ephemeralOwner = 0;

        ZkNodeSnapshot e1;
        e1.path = QStringLiteral("/locks/order/lock-0000000003");
        e1.ephemeralOwner = 0x10002;
        e1.data = QByteArray("node-b");

        ZkNodeSnapshot e2;
        e2.path = QStringLiteral("/locks/order/lock-0000000001");
        e2.ephemeralOwner = 0x10001;
        e2.data = QByteArray("node-a");

        ZkNodeSnapshot e3;
        e3.path = QStringLiteral("/locks/order/_c_1234abcd-lock-0000000002");
        e3.ephemeralOwner = 0x10001;
        e3.data = QByteArray("node-c");

        ZkNodeSnapshot nonSeq;
        nonSeq.path = QStringLiteral("/services/api/10.0.0.5");
        nonSeq.ephemeralOwner = 0x10003;

        const ZkEphemeralLockReport report =
            analyzeZkEphemeralAndLocks(QVector<ZkNodeSnapshot>{p, e1, e2, e3, nonSeq});
        QCOMPARE(report.totalScanned, 5);
        QCOMPARE(report.ephemeralCount, 4);
        QCOMPARE(report.distinctSessionCount, 3);
        QCOMPARE(report.lockQueueCount, 1);

        const auto &q = report.lockQueues.at(0);
        QCOMPARE(q.parentPath, QStringLiteral("/locks/order"));
        QCOMPARE(q.holderPath, QStringLiteral("/locks/order/lock-0000000001"));
        QCOMPARE(q.totalParticipants, 3);
        QCOMPARE(q.waiterCount, 2);
        QVERIFY(q.participants.at(0).isHolder);
        QVERIFY(!q.participants.at(1).isHolder);
        QCOMPARE(q.participants.at(1).sequenceNumber, qint64(2));
        QCOMPARE(q.participants.at(2).sequenceNumber, qint64(3));
    }

    void aclPermMatrixAndRedactedScripts() {
        const int perms = encodeZkAclPerms(true, false, true, true, false);
        QCOMPARE(perms, ZkPermCreate | ZkPermRead | ZkPermWrite);
        QCOMPARE(formatZkAclPermString(perms), QStringLiteral("crw"));
        QCOMPARE(parseZkAclPermString(QStringLiteral("rwc")), perms);
        QCOMPARE(parseZkAclPermString(QStringLiteral("cdrwa")), ZkPermAll);
        QCOMPARE(formatZkAclPermString(ZkPermAll), QStringLiteral("cdrwa"));
        QCOMPARE(parseZkAclPermString(QStringLiteral("31")), ZkPermAll);

        QString err;
        QVERIFY(validateZkAclEntry(ZkAclEntry{QStringLiteral("world"), QStringLiteral("anyone"), ZkPermRead}, &err));
        QVERIFY(!validateZkAclEntry(ZkAclEntry{QStringLiteral("world"), QStringLiteral("everyone"), ZkPermRead}, &err));
        QVERIFY(validateZkAclEntry(ZkAclEntry{QStringLiteral("auth"), QString{}, ZkPermAll}, &err));
        QVERIFY(!validateZkAclEntry(ZkAclEntry{QStringLiteral("auth"), QStringLiteral("bob"), ZkPermAll}, &err));
        QVERIFY(validateZkAclEntry(ZkAclEntry{QStringLiteral("ip"), QStringLiteral("10.0.0.0/8"), ZkPermRead}, &err));
        QVERIFY(validateZkAclEntry(ZkAclEntry{QStringLiteral("digest"), QStringLiteral("admin:$ZK_DIGEST_CRED"), ZkPermAll}, &err));

        const QVector<ZkAclEntry> entries{
            ZkAclEntry{QStringLiteral("digest"), QStringLiteral("ops:SUPER_SECRET_PASSWORD_123"), ZkPermAll},
            ZkAclEntry{QStringLiteral("ip"), QStringLiteral("10.0.0.0/24"), ZkPermRead}
        };
        const QString script = buildZkSetAclCliScript(
            QStringLiteral("zk.example.local"), 2181, QStringLiteral("/app/cfg"), entries, -1, true);
        QVERIFY(script.contains(QStringLiteral("$ZK_DIGEST_CRED")));
        QVERIFY(script.contains(QStringLiteral("setAcl -R /app/cfg")));
        QVERIFY(!script.contains(QStringLiteral("SUPER_SECRET_PASSWORD_123")));

        const QString jsonCmd = buildZkSetAclCommandJson(
            QStringLiteral("/app/cfg"),
            QVector<ZkAclEntry>{ZkAclEntry{QStringLiteral("world"), QStringLiteral("anyone"), ZkPermRead}},
            3, QStringLiteral("/app/cfg"));
        ConnectionProfile profile;
        profile.readOnly = false;
        const ZooKeeperCommand parsed = parseZooKeeperCommand(profile, jsonCmd);
        QCOMPARE(parsed.operation, QStringLiteral("setAcl"));
        QCOMPARE(parsed.path, QStringLiteral("/app/cfg"));
        QCOMPARE(parsed.version, 3);
        QCOMPARE(int(parsed.acl.size()), 1);
    }

    void mntrAndFourLetterHealthAnalysis() {
        const QString mntr = QStringLiteral(
            "zk_version\t3.9.2-abcdef\n"
            "zk_avg_latency\t28\n"
            "zk_max_latency\t210\n"
            "zk_min_latency\t1\n"
            "zk_packets_received\t12000\n"
            "zk_packets_sent\t12005\n"
            "zk_outstanding_requests\t55\n"
            "zk_server_state\tleader\n"
            "zk_znode_count\t4500\n"
            "zk_watch_count\t25000\n"
            "zk_ephemerals_count\t120\n"
            "zk_approximate_data_size\t4194304\n"
            "zk_open_file_descriptor_count\t920\n"
            "zk_max_file_descriptor_count\t1000\n"
            "zk_num_alive_connections\t88\n"
            "zk_followers\t2\n"
            "zk_synced_followers\t1\n");

        const ZkMntrMetrics metrics = parseZkMntr(mntr);
        QVERIFY(metrics.valid);
        QCOMPARE(metrics.serverState, QStringLiteral("leader"));
        QCOMPARE(metrics.avgLatencyMs, qint64(28));
        QCOMPARE(metrics.outstandingRequests, qint64(55));
        QCOMPARE(metrics.watchCount, qint64(25000));
        QCOMPARE(metrics.approximateDataSizeBytes, qint64(4194304));
        QVERIFY(qAbs(metrics.fdUtilizationPercent - 92.0) < 0.01);

        const ZkClusterHealthReport report = analyzeZkClusterHealth(metrics);
        QCOMPARE(report.overallSeverity, ZkHealthSeverity::Critical);
        QCOMPARE(report.role, QStringLiteral("Leader"));
        QStringList codes;
        for (int i = 0; i < int(report.alerts.size()); ++i)
            codes.append(report.alerts.at(i).code);
        QVERIFY(codes.contains(QStringLiteral("FD_EXHAUSTION")));
        QVERIFY(codes.contains(QStringLiteral("OUTSTANDING_CRITICAL")));
        QVERIFY(codes.contains(QStringLiteral("LATENCY_HIGH")));
        QVERIFY(codes.contains(QStringLiteral("WATCH_HIGH")));
        QVERIFY(codes.contains(QStringLiteral("FOLLOWER_UNSYNCED")));

        const ZkFourLetterSummary ruok = parseZkFourLetterOutput(
            QStringLiteral("ruok"), QStringLiteral("imok\n"));
        QVERIFY(ruok.ok);
        const ZkFourLetterSummary stat = parseZkFourLetterOutput(
            QStringLiteral("stat"),
            QStringLiteral("Zookeeper version: 3.9.2\nMode: follower\nNode count: 120\n"));
        QVERIFY(stat.ok);
        QCOMPARE(stat.entries.value(QStringLiteral("Mode")), QStringLiteral("follower"));
        const ZkFourLetterSummary conf = parseZkFourLetterOutput(
            QStringLiteral("conf"), QStringLiteral("tickTime=2000\nclientPort=2181\n"));
        QVERIFY(conf.ok);
        QCOMPARE(conf.entries.value(QStringLiteral("clientPort")), QStringLiteral("2181"));
        const ZkFourLetterSummary cons = parseZkFourLetterOutput(
            QStringLiteral("cons"), QStringLiteral(" /127.0.0.1:50001[1]\n /127.0.0.1:50002[1]\n"));
        QVERIFY(cons.ok);
        QCOMPARE(cons.entries.value(QStringLiteral("connections")), QStringLiteral("2"));
        const ZkFourLetterSummary wchs = parseZkFourLetterOutput(
            QStringLiteral("wchs"), QStringLiteral("10 connections watching 50 paths\nTotal watches:80\n"));
        QVERIFY(wchs.ok);
        const ZkFourLetterSummary srvr = parseZkFourLetterOutput(
            QStringLiteral("srvr"), QStringLiteral("Mode: standalone\nNode count: 10\n"));
        QVERIFY(srvr.ok);

        const QString probe = buildZkFourLetterProbeScript(QStringLiteral("10.0.0.10"), 2181);
        QVERIFY(probe.contains(QStringLiteral("printf 'mntr\\n' | nc")));
        QVERIFY(probe.contains(QStringLiteral("printf 'ruok\\n' | nc")));
        QVERIFY(probe.contains(QStringLiteral("printf 'wchs\\n' | nc")));
        QVERIFY(probe.contains(QStringLiteral("printf 'srvr\\n' | nc")));

        const QString cli = buildZkCliConnectScript(
            QStringLiteral("10.0.0.10"), 2181, QStringLiteral("/app"), true);
        QVERIFY(cli.contains(QStringLiteral("zkCli.sh -server '10.0.0.10:2181/app'")));
        QVERIFY(cli.contains(QStringLiteral("$ZK_DIGEST_CRED")));

        const QString cleanup = buildZkCleanupScript(
            QStringLiteral("/var/lib/zk/data"), QStringLiteral("/var/lib/zk/logs"), 7);
        QVERIFY(cleanup.contains(QStringLiteral("zkCleanup.sh '/var/lib/zk/logs' '/var/lib/zk/data' -n 7")));

        QVERIFY_EXCEPTION_THROWN(buildZkReadCommandJson(QStringLiteral("delete"), QStringLiteral("/a")),
                                 std::runtime_error);
        const QString readJson = buildZkReadCommandJson(QStringLiteral("stat"), QStringLiteral("/app"));
        ConnectionProfile profile;
        QCOMPARE(parseZooKeeperCommand(profile, readJson).operation, QStringLiteral("stat"));
    }

    void dialogPagesPreviewsAndThemes() {
        ConnectionProfile profile;
        profile.name = QStringLiteral("Test ZK");
        profile.driver = DatabaseKind::ZooKeeper;
        profile.host = QStringLiteral("127.0.0.1");
        profile.port = 2181;
        profile.user = QStringLiteral("zkadmin");
        profile.password = QStringLiteral("never-leak-this-zk-secret");
        profile.database = QStringLiteral("/services");

        QPointer<ui::ZooKeeperToolsDialog> dlg(
            new ui::ZooKeeperToolsDialog(profile, nullptr, 1, QStringLiteral("/locks")));
        QVERIFY(!dlg.isNull());
        QVERIFY(dlg->testAttribute(Qt::WA_DeleteOnClose));

        auto *sidebar = dlg->findChild<QListWidget *>(QStringLiteral("zkToolsSidebar"));
        auto *pages = dlg->findChild<QStackedWidget *>(QStringLiteral("zkToolsPages"));
        auto *console = dlg->findChild<QPlainTextEdit *>(QStringLiteral("zkToolsConsole"));
        auto *diffTable = dlg->findChild<QTableWidget *>(QStringLiteral("zkDiffTable"));
        auto *alertsTable = dlg->findChild<QTableWidget *>(QStringLiteral("zkHealthAlertsTable"));
        QVERIFY(sidebar != nullptr);
        QVERIFY(pages != nullptr);
        QVERIFY(console != nullptr);
        QVERIFY(diffTable != nullptr);
        QVERIFY(alertsTable != nullptr);
        QCOMPARE(pages->count(), 4);
        QCOMPARE(dlg->currentPageIndex(), 1);

        for (int i = 0; i < 4; ++i) {
            dlg->switchToPage(i);
            QCOMPARE(pages->currentIndex(), i);
            QCOMPARE(dlg->currentPageIndex(), i);
        }

        // Snapshot diff hook
        dlg->switchToPage(0);
        ZkSubtreeSnapshot left;
        left.rootPath = QStringLiteral("/app");
        left.nodes.append(ZkNodeSnapshot{QStringLiteral("/app/a"), QByteArray("1")});
        ZkSubtreeSnapshot right;
        right.rootPath = QStringLiteral("/app");
        right.nodes.append(ZkNodeSnapshot{QStringLiteral("/app/a"), QByteArray("2")});
        right.nodes.append(ZkNodeSnapshot{QStringLiteral("/app/b"), QByteArray("3")});
        dlg->setSnapshotInputs(QStringLiteral("/app"),
                               exportZkSubtreeJson(left),
                               exportZkSubtreeJson(right));
        QVERIFY(!dlg->previewSnapshotCommand().isEmpty());
        dlg->previewSnapshotDiff();
        QCOMPARE(diffTable->rowCount(), 2);

        // Lock scan preview
        dlg->switchToPage(1);
        QVERIFY(dlg->previewLockScanCommand().contains(QStringLiteral("children")));

        // ACL matrix redacted script
        dlg->switchToPage(2);
        dlg->setAclInputs(QStringLiteral("/services/cfg"), QStringLiteral("digest"),
                          QStringLiteral("ops:never-leak-this-zk-secret"), ZkPermAll, true);
        const QString aclScript = dlg->previewSetAclScript();
        QVERIFY(aclScript.contains(QStringLiteral("$ZK_DIGEST_CRED")));
        QVERIFY(!aclScript.contains(profile.password));
        QVERIFY(!dlg->consoleText().contains(profile.password));

        // 4LW diagnosis & ops scripts
        dlg->switchToPage(3);
        dlg->setMntrText(QStringLiteral(
            "zk_server_state\tstandalone\n"
            "zk_avg_latency\t3\n"
            "zk_watch_count\t12\n"
            "zk_outstanding_requests\t0\n"
            "zk_open_file_descriptor_count\t80\n"
            "zk_max_file_descriptor_count\t1000\n"));
        dlg->previewMntrDiagnosis();
        QVERIFY(alertsTable->rowCount() >= 1);
        QVERIFY(dlg->previewFourLetterProbeScript().contains(QStringLiteral("mntr")));
        QVERIFY(dlg->previewZkCliScript().contains(QStringLiteral("$ZK_DIGEST_CRED")));
        QVERIFY(!dlg->previewZkCliScript().contains(profile.password));
        QVERIFY(dlg->previewCleanupScript().contains(QStringLiteral("zkCleanup.sh")));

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

QTEST_MAIN(ZooKeeperDbaTest)
#include "zookeeper_dba_test.moc"
