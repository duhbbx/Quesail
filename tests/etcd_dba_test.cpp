// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "etcd_tools_dialog.hpp"
#include "quesail/etcd_commands.hpp"
#include "quesail/etcd_dba.hpp"
#include "quesail/ui_theme.hpp"
#include "theme_style.hpp"

#include <QApplication>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QStackedWidget>
#include <QTableWidget>
#include <QtTest/QtTest>
#include <stdexcept>

using namespace quesail;

namespace {

ConnectionProfile makeV3Profile() {
    ConnectionProfile p;
    p.name = QStringLiteral("Test Etcd v3");
    p.driver = DatabaseKind::Etcd;
    p.host = QStringLiteral("127.0.0.1");
    p.port = 2379;
    p.user = QStringLiteral("root");
    p.password = QStringLiteral("super-secret-etcd-password");
    p.database = QStringLiteral("/app/");
    p.tls = true;
    return p;
}

ConnectionProfile makeV2Profile() {
    ConnectionProfile p = makeV3Profile();
    p.name = QStringLiteral("Test Etcd v2");
    p.driver = DatabaseKind::EtcdV2;
    p.tls = false;
    return p;
}

QJsonObject parseObj(const QString &json) {
    return QJsonDocument::fromJson(json.toUtf8()).object();
}

} // namespace

class EtcdDbaTest final : public QObject {
    Q_OBJECT

private slots:
    void commandBuildersAlignWithEtcdCommands() {
        const ConnectionProfile v3 = makeV3Profile();

        const QJsonObject statusObj = parseObj(etcdDbaBuildStatusCommand());
        QCOMPARE(statusObj.value(QStringLiteral("operation")).toString(), QStringLiteral("status"));

        const QJsonObject memberObj = parseObj(etcdDbaBuildMemberStatusCommand());
        QCOMPARE(memberObj.value(QStringLiteral("operation")).toString(), QStringLiteral("memberStatus"));

        const QJsonObject healthObj = parseObj(etcdDbaBuildHealthCommand());
        QCOMPARE(healthObj.value(QStringLiteral("operation")).toString(), QStringLiteral("health"));

        const QJsonObject rangeObj = parseObj(etcdDbaBuildRangeCommand(QStringLiteral("/app/"), false, 42, QStringLiteral("L2FwcC9h")));
        QCOMPARE(rangeObj.value(QStringLiteral("operation")).toString(), QStringLiteral("prefix"));
        QCOMPARE(rangeObj.value(QStringLiteral("prefix")).toString(), QStringLiteral("/app/"));
        QCOMPARE(rangeObj.value(QStringLiteral("revision")).toString(), QStringLiteral("42"));
        QCOMPARE(rangeObj.value(QStringLiteral("after_b64")).toString(), QStringLiteral("L2FwcC9h"));

        const QJsonObject keysObj = parseObj(etcdDbaBuildRangeCommand(QStringLiteral("/app/"), true, 0));
        QCOMPARE(keysObj.value(QStringLiteral("operation")).toString(), QStringLiteral("keys"));
        QVERIFY(!keysObj.contains(QStringLiteral("revision")));

        const QJsonObject getObj = parseObj(etcdDbaBuildGetCommand(QStringLiteral("/app/cfg"), 15));
        QCOMPARE(getObj.value(QStringLiteral("operation")).toString(), QStringLiteral("get"));
        QCOMPARE(getObj.value(QStringLiteral("key")).toString(), QStringLiteral("/app/cfg"));
        QCOMPARE(getObj.value(QStringLiteral("revision")).toString(), QStringLiteral("15"));

        const QJsonObject watchObj = parseObj(etcdDbaBuildWatchCommand(QStringLiteral("/app/"), true, 100));
        QCOMPARE(watchObj.value(QStringLiteral("operation")).toString(), QStringLiteral("watch"));
        QCOMPARE(watchObj.value(QStringLiteral("prefix")).toString(), QStringLiteral("/app/"));
        QCOMPARE(watchObj.value(QStringLiteral("revision")).toString(), QStringLiteral("100"));

        // Verify mutations pass real etcdV3Mutation validator.
        const QJsonObject createCmd = parseObj(etcdDbaBuildPutCommand(QStringLiteral("/app/a"), QStringLiteral("v1"), 0, 999));
        const EtcdMutation created = etcdV3Mutation(v3, createCmd);
        QCOMPARE(created.change, EtcdChange::Create);
        QCOMPARE(created.key, QByteArray("/app/a"));

        const QJsonObject updateCmd = parseObj(etcdDbaBuildRollbackPutCommand(QStringLiteral("/app/a"), QStringLiteral("old"), 12));
        const EtcdMutation updated = etcdV3Mutation(v3, updateCmd);
        QCOMPARE(updated.change, EtcdChange::Update);

        const QJsonObject deleteCmd = parseObj(etcdDbaBuildDeleteCommand(QStringLiteral("/app/a"), 12));
        const EtcdMutation deleted = etcdV3Mutation(v3, deleteCmd);
        QCOMPARE(deleted.change, EtcdChange::Delete);
    }

    void validationRejectsInvalidInputs() {
        const ConnectionProfile v3 = makeV3Profile();
        QVERIFY_EXCEPTION_THROWN(etcdDbaValidateKey(QString{}), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(etcdDbaValidateKey(QStringLiteral("/bad\nkey")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(etcdDbaValidatePrefix(QStringLiteral("/bad\rprefix")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(etcdDbaValidatePrincipal(QString{}), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(etcdDbaValidateSnapshotPath(QStringLiteral("   ")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(etcdDbaBuildRangeCommand(QStringLiteral("/"), false, -1), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(etcdDbaBuildDeleteCommand(QStringLiteral("/k"), 0), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(etcdDbaBuildHistoryInspectScript(v3, QStringLiteral("/k"), 10, 5), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(etcdDbaBuildLeaseCreateCli(v3, 0), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(etcdDbaBuildLeaseKeepAliveCli(v3, -3), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(etcdDbaBuildCompactCli(v3, 0), std::runtime_error);

        EtcdRbacOptions badPerm;
        badPerm.roleName = QStringLiteral("r");
        badPerm.keyOrPrefix = QStringLiteral("/app/");
        badPerm.permission = QStringLiteral("admin");
        QVERIFY_EXCEPTION_THROWN(etcdDbaBuildRbacRoleScript(v3, badPerm), std::runtime_error);
    }

    void snapshotExportParseAndDiff() {
        QueryResult v3Res;
        v3Res.columns = QStringList{
            QStringLiteral("键"), QStringLiteral("值"),
            QStringLiteral("修改 Revision"), QStringLiteral("创建 Revision"), QStringLiteral("租约")
        };
        v3Res.rows.append(QVector<QVariant>{QStringLiteral("/app/a"), QStringLiteral("line1\nline2"), qint64(10), qint64(1), qint64(0)});
        v3Res.rows.append(QVector<QVariant>{QStringLiteral("/app/b"), QStringLiteral("same"), qint64(5), qint64(2), qint64(77)});
        v3Res.rows.append(QVector<QVariant>{QStringLiteral("/app/c"), QStringLiteral("removed"), qint64(6), qint64(3), qint64(0)});

        const QVector<EtcdKvEntry> base = etcdDbaParseRangeResult(v3Res);
        QCOMPARE(int(base.size()), 3);
        QCOMPARE(base.at(1).leaseId, qint64(77));

        // v2 range result skips directories
        QueryResult v2Res;
        v2Res.columns = QStringList{
            QStringLiteral("键"), QStringLiteral("值"), QStringLiteral("目录"),
            QStringLiteral("修改索引"), QStringLiteral("创建索引")
        };
        v2Res.rows.append(QVector<QVariant>{QStringLiteral("/app"), QString{}, true, qint64(1), qint64(1)});
        v2Res.rows.append(QVector<QVariant>{QStringLiteral("/app/k"), QStringLiteral("v"), false, qint64(9), qint64(4)});
        const QVector<EtcdKvEntry> v2Entries = etcdDbaParseRangeResult(v2Res);
        QCOMPARE(int(v2Entries.size()), 1);
        QCOMPARE(v2Entries.first().modRevision, qint64(9));

        const QString json = exportEtcdSnapshotJson(base, QStringLiteral("/app/"), 12);
        QString parseErr;
        QString outPrefix;
        qint64 outRev = 0;
        const QVector<EtcdKvEntry> parsed = parseEtcdSnapshotJson(json, &parseErr, &outPrefix, &outRev);
        QVERIFY(parseErr.isEmpty());
        QCOMPARE(outPrefix, QStringLiteral("/app/"));
        QCOMPARE(outRev, qint64(12));
        QCOMPARE(int(parsed.size()), 3);

        const QString yaml = exportEtcdSnapshotYaml(base, QStringLiteral("/app/"), 12);
        QVERIFY(yaml.contains(QStringLiteral("format: quesail-etcd-snapshot/v1")));
        QVERIFY(yaml.contains(QStringLiteral("value: |")));
        QVERIFY(yaml.contains(QStringLiteral("line1")));

        QVector<EtcdKvEntry> target;
        EtcdKvEntry mod;
        mod.key = QStringLiteral("/app/a");
        mod.value = QStringLiteral("line1\nline2-changed");
        mod.modRevision = 20;
        target.append(mod);
        EtcdKvEntry same;
        same.key = QStringLiteral("/app/b");
        same.value = QStringLiteral("same");
        same.modRevision = 5;
        target.append(same);
        EtcdKvEntry added;
        added.key = QStringLiteral("/app/d");
        added.value = QStringLiteral("new");
        added.modRevision = 21;
        target.append(added);

        const EtcdSnapshotDiff diff = diffEtcdSnapshots(parsed, target);
        QCOMPARE(diff.addedCount, 1);
        QCOMPARE(diff.removedCount, 1);
        QCOMPARE(diff.modifiedCount, 1);
        QCOMPARE(diff.unchangedCount, 1);
        QVERIFY(diff.unifiedDiff.contains(QStringLiteral("--- a//app/a")));
        QVERIFY(diff.unifiedDiff.contains(QStringLiteral("-line2")));
        QVERIFY(diff.unifiedDiff.contains(QStringLiteral("+line2-changed")));
        QVERIFY(diff.unifiedDiff.contains(QStringLiteral("+++ b//app/d")));
        QVERIFY(diff.unifiedDiff.contains(QStringLiteral("--- a//app/c")));
    }

    void cliScriptsAreRedactedAndHandleV2() {
        const ConnectionProfile v3 = makeV3Profile();
        const ConnectionProfile v2 = makeV2Profile();

        EtcdWatchOptions watchOpts;
        watchOpts.target = QStringLiteral("/app/");
        watchOpts.prefix = true;
        watchOpts.startRevision = 50;
        watchOpts.prevKv = true;

        EtcdLeaseRequest leaseReq;
        leaseReq.leaseId = 0x1234;
        leaseReq.ttlSeconds = 60;
        leaseReq.key = QStringLiteral("/svc/node1");
        leaseReq.value = QStringLiteral("ok");

        EtcdBackupOptions bakOpts;
        bakOpts.snapshotPath = QStringLiteral("./snap.db");
        bakOpts.dataDir = QStringLiteral("/var/lib/etcd-new");
        bakOpts.memberName = QStringLiteral("etcd-1");
        bakOpts.initialCluster = QStringLiteral("etcd-1=http://127.0.0.1:2380");

        EtcdRbacOptions rbacOpts;
        rbacOpts.userName = QStringLiteral("app");
        rbacOpts.roleName = QStringLiteral("app_ro");
        rbacOpts.keyOrPrefix = QStringLiteral("/app/");
        rbacOpts.isPrefix = true;
        rbacOpts.permission = QStringLiteral("read");
        rbacOpts.grant = true;

        const QStringList v3Scripts = QStringList{
            etcdDbaBuildScanCli(v3, QStringLiteral("/app/"), true, 99),
            etcdDbaBuildHistoryInspectScript(v3, QStringLiteral("/app/k"), 10, 12),
            etcdDbaBuildRollbackScript(v3, QStringLiteral("/app/k"), QStringLiteral("old"), 10),
            etcdDbaBuildWatchCli(v3, watchOpts),
            etcdDbaBuildLeaseListCli(v3),
            etcdDbaBuildLeaseCreateCli(v3, 60),
            etcdDbaBuildLeaseKeepAliveCli(v3, 0x1234, true),
            etcdDbaBuildLeaseRevokeCli(v3, 0x1234),
            etcdDbaBuildLeaseTimeToLiveCli(v3, 0x1234, true),
            etcdDbaBuildLeasePutCli(v3, leaseReq),
            etcdDbaBuildMemberListCli(v3),
            etcdDbaBuildEndpointStatusCli(v3, true),
            etcdDbaBuildCompactCli(v3, 500, true),
            etcdDbaBuildDefragCli(v3, true),
            etcdDbaBuildAlarmListCli(v3),
            etcdDbaBuildAlarmDisarmCli(v3),
            etcdDbaBuildSnapshotSaveCli(v3, QStringLiteral("./snap.db")),
            etcdDbaBuildSnapshotStatusCli(QStringLiteral("./snap.db")),
            etcdDbaBuildSnapshotRestoreCli(bakOpts),
            etcdDbaBuildRbacUserScript(v3, rbacOpts),
            etcdDbaBuildRbacRoleScript(v3, rbacOpts),
            etcdDbaBuildMaintenanceRunbook(v3, 500, QStringLiteral("./snap.db"))
        };
        for (int i = 0; i < int(v3Scripts.size()); ++i) {
            QVERIFY2(!v3Scripts.at(i).contains(v3.password), "Password leaked into script");
        }
        QVERIFY(v3Scripts.at(0).contains(QStringLiteral("ETCDCTL_PASSWORD")));
        QVERIFY(v3Scripts.at(0).contains(QStringLiteral("--rev=99")));
        QVERIFY(v3Scripts.at(3).contains(QStringLiteral("--prev-kv")));
        QVERIFY(v3Scripts.at(6).contains(QStringLiteral("lease keep-alive --once 1234")));
        QVERIFY(v3Scripts.at(12).contains(QStringLiteral("compact 500 --physical")));
        QVERIFY(v3Scripts.at(18).contains(QStringLiteral("snapshot restore")));
        QVERIFY(v3Scripts.at(19).contains(QStringLiteral("user grant-role 'app' 'app_ro'")));
        QVERIFY(v3Scripts.at(20).contains(QStringLiteral("role grant-permission 'app_ro' --prefix=true read '/app/'")));

        const QString v2Scan = etcdDbaBuildScanCli(v2, QStringLiteral("/app/"));
        const QString v2Lease = etcdDbaBuildLeaseCreateCli(v2, 30);
        const QString v2Compact = etcdDbaBuildCompactCli(v2, 100);
        QVERIFY(v2Scan.contains(QStringLiteral("ETCDCTL_API=2")));
        QVERIFY(v2Scan.contains(QStringLiteral("v2")));
        QVERIFY(v2Lease.contains(QStringLiteral("v2")));
        QVERIFY(v2Compact.contains(QStringLiteral("v2")));
        QVERIFY(!v2Scan.contains(v2.password));
    }

    void clusterHealthParserAndAdvisor() {
        QueryResult statusRow;
        statusRow.columns = QStringList{QStringLiteral("属性"), QStringLiteral("值")};
        statusRow.rows.append(QVector<QVariant>{QStringLiteral("header"), QStringLiteral("{\"member_id\":\"101\",\"raft_term\":\"7\"}")});
        statusRow.rows.append(QVector<QVariant>{QStringLiteral("version"), QStringLiteral("3.5.12")});
        statusRow.rows.append(QVector<QVariant>{QStringLiteral("dbSize"), qint64(100 * 1024 * 1024)});
        statusRow.rows.append(QVector<QVariant>{QStringLiteral("dbSizeInUse"), qint64(40 * 1024 * 1024)});
        statusRow.rows.append(QVector<QVariant>{QStringLiteral("leader"), QStringLiteral("101")});
        statusRow.rows.append(QVector<QVariant>{QStringLiteral("raftIndex"), qint64(5000)});

        const EtcdMemberHealth parsedRow = etcdDbaParseMemberStatusResult(statusRow, QStringLiteral("https://127.0.0.1:2379"));
        QCOMPARE(parsedRow.memberId, QStringLiteral("101"));
        QCOMPARE(parsedRow.raftTerm, qint64(7));
        QVERIFY(parsedRow.isLeader);

        const QString healthyJson = QStringLiteral(
            "[{\"Endpoint\":\"http://n1:2379\",\"Status\":{\"header\":{\"member_id\":1},\"version\":\"3.5.12\",\"dbSize\":10485760,\"dbSizeInUse\":9437184,\"leader\":1,\"raftTerm\":5,\"raftIndex\":1000,\"raftAppliedIndex\":1000}},"
            "{\"Endpoint\":\"http://n2:2379\",\"Status\":{\"header\":{\"member_id\":2},\"version\":\"3.5.12\",\"dbSize\":10485760,\"dbSizeInUse\":9437184,\"leader\":1,\"raftTerm\":5,\"raftIndex\":998,\"raftAppliedIndex\":998}}]");
        QString err;
        const auto healthyMembers = etcdDbaParseEndpointStatusJson(healthyJson, &err);
        QVERIFY(err.isEmpty());
        QCOMPARE(int(healthyMembers.size()), 2);
        const EtcdClusterHealthReport okReport = analyzeEtcdClusterHealth(healthyMembers);
        QCOMPARE(okReport.severity, EtcdClusterHealthReport::Severity::Ok);
        QVERIFY(okReport.hasLeader);
        QVERIFY(okReport.warnings.isEmpty());

        const QString badJson = QStringLiteral(
            "[{\"Endpoint\":\"http://n1:2379\",\"Status\":{\"header\":{\"member_id\":1},\"version\":\"3.5.12\",\"dbSize\":1950000000,\"dbSizeInUse\":500000000,\"leader\":0,\"raftTerm\":8,\"raftIndex\":50000,\"raftAppliedIndex\":49000}},"
            "{\"Endpoint\":\"http://n2:2379\",\"Status\":{\"header\":{\"member_id\":2},\"version\":\"3.5.12\",\"dbSize\":1600000000,\"dbSizeInUse\":1500000000,\"leader\":0,\"raftTerm\":6,\"raftIndex\":10000,\"raftAppliedIndex\":10000}}]");
        const auto badMembers = etcdDbaParseEndpointStatusJson(badJson, &err);
        const auto alarms = etcdDbaParseAlarmsJson(QStringLiteral("{\"alarms\":[{\"memberID\":1,\"alarm\":\"NOSPACE\"}]}"), &err);
        QCOMPARE(int(alarms.size()), 1);
        const EtcdClusterHealthReport crit = analyzeEtcdClusterHealth(badMembers, alarms, 2LL * 1024 * 1024 * 1024);
        QCOMPARE(crit.severity, EtcdClusterHealthReport::Severity::Critical);
        QVERIFY(!crit.hasLeader);
        QCOMPARE(crit.alarmCount, 1);
        QCOMPARE(crit.maxRaftTermSpread, qint64(2));
        QCOMPARE(crit.maxRaftIndexLag, qint64(40000));
        QVERIFY(crit.maxQuotaUsagePercent >= 90.0);
        QVERIFY(!crit.warnings.isEmpty());
        QVERIFY(!crit.recommendations.isEmpty());
    }

    void dialogPagesPreviewsThemesAndV2Notice() {
        const ConnectionProfile v3 = makeV3Profile();
        QPointer<ui::EtcdToolsDialog> dlg(new ui::EtcdToolsDialog(v3, nullptr, 0, QStringLiteral("/svc/")));
        QVERIFY(!dlg.isNull());
        QVERIFY(dlg->testAttribute(Qt::WA_DeleteOnClose));
        QVERIFY(dlg->findChild<QLabel *>(QStringLiteral("etcdDbaV2Notice")) == nullptr);

        auto *sidebar = dlg->findChild<QListWidget *>(QStringLiteral("etcdDbaSidebar"));
        auto *pages = dlg->findChild<QStackedWidget *>(QStringLiteral("etcdDbaPages"));
        auto *engineBadge = dlg->findChild<QLabel *>(QStringLiteral("etcdDbaEngineBadge"));
        QVERIFY(sidebar != nullptr);
        QVERIFY(pages != nullptr);
        QVERIFY(engineBadge != nullptr);
        QCOMPARE(pages->count(), 4);
        QCOMPARE(engineBadge->text(), QStringLiteral("etcd v3"));

        for (int i = 0; i < 4; ++i) {
            sidebar->setCurrentRow(i);
            QCOMPARE(dlg->currentPageIndex(), i);
        }

        // Page 0: scan + diff
        dlg->switchToPage(0);
        dlg->setSnapshotInputs(QStringLiteral("/svc/"), true, 22);
        dlg->previewScanCommand();
        dlg->previewScanCli();
        dlg->previewHistoryScript();
        dlg->previewRollbackScript();
        dlg->setDiffInputs(QStringLiteral("{\"a\":\"1\",\"b\":\"2\"}"),
                           QStringLiteral("{\"a\":\"1\",\"b\":\"3\",\"c\":\"4\"}"));
        dlg->runSnapshotDiffNow();
        auto *diffTable = dlg->findChild<QTableWidget *>(QStringLiteral("etcdDbaDiffTable"));
        QVERIFY(diffTable != nullptr);
        QCOMPARE(diffTable->rowCount(), 2);

        // Page 1: lease & watch
        dlg->switchToPage(1);
        dlg->setLeaseInputs(256, 120, QStringLiteral("/svc/n1"), QStringLiteral("up"));
        dlg->previewLeaseCreateScript();
        dlg->previewLeaseKeepAliveScript();
        dlg->previewLeaseRevokeScript();
        dlg->previewLeasePutScript();
        dlg->previewWatchCommand();
        dlg->previewWatchScript();

        // Page 2: cluster diagnostics
        dlg->switchToPage(2);
        dlg->setClusterInputs(
            QStringLiteral("[{\"Endpoint\":\"http://127.0.0.1:2379\",\"Status\":{\"header\":{\"member_id\":1},\"version\":\"3.5.12\",\"dbSize\":104857600,\"dbSizeInUse\":50000000,\"leader\":1,\"raftTerm\":3,\"raftIndex\":500}}]"),
            QStringLiteral("{\"alarms\":[{\"memberID\":1,\"alarm\":\"NOSPACE\"}]}"));
        dlg->analyzeClusterHealthNow();
        auto *healthBadge = dlg->findChild<QLabel *>(QStringLiteral("etcdDbaHealthBadge"));
        QVERIFY(healthBadge != nullptr);
        QCOMPARE(healthBadge->text(), trText(QStringLiteral("严重")));

        // Page 3: compact, alarm, backup & RBAC
        dlg->switchToPage(3);
        dlg->previewCompactScript();
        dlg->previewDefragScript();
        dlg->previewAlarmListScript();
        dlg->previewAlarmDisarmScript();
        dlg->previewSnapshotSaveScript();
        dlg->previewSnapshotStatusScript();
        dlg->previewSnapshotRestoreScript();
        dlg->previewRbacUserScript();
        dlg->previewRbacRoleScript();
        dlg->previewMaintenanceRunbook();

        const QString out = dlg->consoleText();
        QVERIFY(out.contains(QStringLiteral("etcdctl")));
        QVERIFY(out.contains(QStringLiteral("snapshot restore")));
        QVERIFY(out.contains(QStringLiteral("NOSPACE")));
        QVERIFY(!out.contains(v3.password));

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

        // v2 notice check
        const ConnectionProfile v2 = makeV2Profile();
        QPointer<ui::EtcdToolsDialog> v2Dlg(new ui::EtcdToolsDialog(v2, nullptr, 1));
        QCOMPARE(v2Dlg->currentPageIndex(), 1);
        QVERIFY(v2Dlg->findChild<QLabel *>(QStringLiteral("etcdDbaV2Notice")) != nullptr);
        QCOMPARE(v2Dlg->findChild<QLabel *>(QStringLiteral("etcdDbaEngineBadge"))->text(), QStringLiteral("etcd v2"));
        v2Dlg->close();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QVERIFY(v2Dlg.isNull());
    }
};

QTEST_MAIN(EtcdDbaTest)
#include "etcd_dba_test.moc"
