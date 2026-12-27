// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "config_governance_dialogs.hpp"
#include "config_watch_panel.hpp"
#include "kv_browser_pane.hpp"
#include "quesail/config_watch_ops.hpp"
#include "quesail/query_service.hpp"
#include "quesail/ui_theme.hpp"

#include <QCheckBox>
#include <QDoubleSpinBox>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QTableWidget>
#include <QToolButton>
#include <QtTest/QtTest>

using namespace quesail;

class ConfigCenterDeepTest final : public QObject {
    Q_OBJECT

private slots:
    void diffEmptyAndIdentical() {
        QVERIFY(computeConfigLineDiff(QString{}, QString{}).isEmpty());

        const auto eq = computeConfigLineDiff(QStringLiteral("a\nb\nc"), QStringLiteral("a\nb\nc"));
        QCOMPARE(int(eq.size()), 3);
        for (int i = 0; i < int(eq.size()); ++i) {
            QCOMPARE(eq.at(i).kind, ConfigDiffLine::Kind::Equal);
            QCOMPARE(eq.at(i).oldLine, i + 1);
            QCOMPARE(eq.at(i).newLine, i + 1);
        }

        const QString unifiedEq = formatUnifiedConfigDiff(
            QStringLiteral("old"), QStringLiteral("x\ny"),
            QStringLiteral("new"), QStringLiteral("x\ny"));
        QVERIFY(unifiedEq.contains(QStringLiteral("--- old")));
        QVERIFY(unifiedEq.contains(QStringLiteral("+++ new")));
        QVERIFY(!unifiedEq.contains(QStringLiteral("@@")));
    }

    void diffAddRemoveAndMultiHunk() {
        const auto addOnly = computeConfigLineDiff(QString{}, QStringLiteral("line1\nline2"));
        QCOMPARE(int(addOnly.size()), 2);
        QCOMPARE(addOnly.at(0).kind, ConfigDiffLine::Kind::Added);
        QCOMPARE(addOnly.at(1).newLine, 2);

        const auto remOnly = computeConfigLineDiff(QStringLiteral("old1\nold2"), QString{});
        QCOMPARE(int(remOnly.size()), 2);
        QCOMPARE(remOnly.at(0).kind, ConfigDiffLine::Kind::Removed);
        QCOMPARE(remOnly.at(1).oldLine, 2);

        QStringList left;
        QStringList right;
        for (int i = 1; i <= 16; ++i) {
            left << QStringLiteral("line-%1").arg(i);
            if (i == 2)
                right << QStringLiteral("line-2-mod");
            else if (i == 14)
                right << QStringLiteral("line-14-mod");
            else
                right << QStringLiteral("line-%1").arg(i);
        }
        const QString unified = formatUnifiedConfigDiff(
            QStringLiteral("a.yml"), left.join(QLatin1Char('\n')),
            QStringLiteral("b.yml"), right.join(QLatin1Char('\n')), 1);
        QCOMPARE(unified.count(QStringLiteral("@@ ")), 2);
        QVERIFY(unified.contains(QStringLiteral("- line-2")));
        QVERIFY(unified.contains(QStringLiteral("+ line-2-mod")));
        QVERIFY(unified.contains(QStringLiteral("- line-14")));
        QVERIFY(unified.contains(QStringLiteral("+ line-14-mod")));
    }

    void watchEventParsingAndCommands() {
        // etcd v3 base64 watch payload
        const QString etcdJson = QString::fromUtf8(QJsonDocument(QJsonObject{
            {QStringLiteral("events"), QJsonArray{
                QJsonObject{
                    {QStringLiteral("type"), QStringLiteral("PUT")},
                    {QStringLiteral("kv"), QJsonObject{
                        {QStringLiteral("key"), QString::fromLatin1(QByteArray("/app/db").toBase64())},
                        {QStringLiteral("value"), QString::fromLatin1(QByteArray("host=new").toBase64())},
                        {QStringLiteral("mod_revision"), 42},
                    }},
                    {QStringLiteral("prev_kv"), QJsonObject{
                        {QStringLiteral("value"), QString::fromLatin1(QByteArray("host=old").toBase64())},
                    }},
                },
                QJsonObject{
                    {QStringLiteral("type"), QStringLiteral("DELETE")},
                    {QStringLiteral("kv"), QJsonObject{
                        {QStringLiteral("key"), QString::fromLatin1(QByteArray("/app/tmp").toBase64())},
                        {QStringLiteral("mod_revision"), 43},
                    }},
                },
            }}
        }).toJson(QJsonDocument::Compact));
        const auto etcdEvents = parseConfigWatchEvents(DatabaseKind::Etcd, etcdJson);
        QCOMPARE(int(etcdEvents.size()), 2);
        QCOMPARE(etcdEvents.at(0).key, QStringLiteral("/app/db"));
        QCOMPARE(etcdEvents.at(0).eventKind, ConfigWatchEventKind::Put);
        QCOMPARE(etcdEvents.at(0).oldValue, QStringLiteral("host=old"));
        QCOMPARE(etcdEvents.at(0).newValue, QStringLiteral("host=new"));
        QCOMPARE(etcdEvents.at(0).revision, qint64(42));
        QCOMPARE(etcdEvents.at(1).eventKind, ConfigWatchEventKind::Delete);

        // ZooKeeper JSON + plain text
        const auto zkEvents = parseConfigWatchEvents(
            DatabaseKind::ZooKeeper,
            QStringLiteral(R"({"type":"NodeCreated","path":"/svc/a","data":"10.0.0.1","zxid":100})"));
        QCOMPARE(int(zkEvents.size()), 1);
        QCOMPARE(zkEvents.at(0).eventKind, ConfigWatchEventKind::NodeCreated);
        QCOMPARE(zkEvents.at(0).key, QStringLiteral("/svc/a"));
        QCOMPARE(zkEvents.at(0).revision, qint64(100));

        const auto zkText = parseConfigWatchEvents(
            DatabaseKind::ZooKeeper,
            QStringLiteral("NodeDataChanged /svc/b v=2"));
        QCOMPARE(int(zkText.size()), 1);
        QCOMPARE(zkText.at(0).eventKind, ConfigWatchEventKind::NodeDataChanged);

        // Consul health check + KV
        const auto consulHealth = parseConfigWatchEvents(
            DatabaseKind::Consul,
            QStringLiteral(R"([{"ServiceID":"api-1","CheckID":"chk-1","Status":"critical","ModifyIndex":77}])"));
        QCOMPARE(int(consulHealth.size()), 1);
        QCOMPARE(consulHealth.at(0).eventKind, ConfigWatchEventKind::HealthChanged);
        QCOMPARE(consulHealth.at(0).key, QStringLiteral("api-1"));
        QCOMPARE(consulHealth.at(0).revision, qint64(77));

        // Nacos event
        const auto nacosEvents = parseConfigWatchEvents(
            DatabaseKind::Nacos,
            QStringLiteral(R"({"configs":[{"dataId":"app.yaml","group":"PROD","content":"k: v2","prevContent":"k: v1","revision":9}]})"));
        QCOMPARE(int(nacosEvents.size()), 1);
        QCOMPARE(nacosEvents.at(0).key, QStringLiteral("PROD/app.yaml"));
        QCOMPARE(nacosEvents.at(0).oldValue, QStringLiteral("k: v1"));
        QCOMPARE(nacosEvents.at(0).newValue, QStringLiteral("k: v2"));

        // Watch command builder
        const QString etcdWatchCmd = buildConfigWatchCommand(DatabaseKind::Etcd, QStringLiteral("/app/"), 15);
        const auto etcdObj = QJsonDocument::fromJson(etcdWatchCmd.toUtf8()).object();
        QCOMPARE(etcdObj.value(QStringLiteral("operation")).toString(), QStringLiteral("watch"));
        QCOMPARE(etcdObj.value(QStringLiteral("prefix")).toString(), QStringLiteral("/app/"));
        QCOMPARE(etcdObj.value(QStringLiteral("revision")).toString(), QStringLiteral("15"));
    }

    void revisionHistoryAndRollbackBuilders() {
        const QString nacosHist = QStringLiteral(
            R"({"data":{"pageItems":[{"id":"101","srcUser":"alice","lastModifiedTime":"2026-01-01","opType":"U","content":"timeout: 30"}]}})");
        const auto nacosRevs = parseConfigRevisionHistory(DatabaseKind::Nacos, nacosHist);
        QCOMPARE(int(nacosRevs.size()), 1);
        QCOMPARE(nacosRevs.at(0).versionId, QStringLiteral("101"));
        QCOMPARE(nacosRevs.at(0).author, QStringLiteral("alice"));
        QCOMPARE(nacosRevs.at(0).content, QStringLiteral("timeout: 30"));

        const QString nacosRollback = buildRollbackCommand(
            DatabaseKind::Nacos, QStringLiteral("app.yaml"), QStringLiteral("DEFAULT_GROUP"),
            nacosRevs.at(0), QStringLiteral("public"));
        const auto nrObj = QJsonDocument::fromJson(nacosRollback.toUtf8()).object();
        QCOMPARE(nrObj.value(QStringLiteral("operation")).toString(), QStringLiteral("updateConfig"));
        QCOMPARE(nrObj.value(QStringLiteral("historyId")).toString(), QStringLiteral("101"));
        QCOMPARE(nrObj.value(QStringLiteral("namespaceId")).toString(), QStringLiteral("public"));

        const QString apolloHist = QStringLiteral(
            R"({"releases":[{"id":55,"name":"r55","comment":"fix port","dataChangeCreatedBy":"bob","configurations":{"port":"8080"}}]})");
        const auto apolloRevs = parseConfigRevisionHistory(DatabaseKind::Apollo, apolloHist);
        QCOMPARE(int(apolloRevs.size()), 1);
        QCOMPARE(apolloRevs.at(0).versionId, QStringLiteral("55"));
        QVERIFY(apolloRevs.at(0).content.contains(QStringLiteral("8080")));

        const QString apolloRollback = buildRollbackCommand(
            DatabaseKind::Apollo, QStringLiteral("port"), QStringLiteral("application"),
            apolloRevs.at(0), QStringLiteral("my-app"));
        const auto arObj = QJsonDocument::fromJson(apolloRollback.toUtf8()).object();
        QCOMPARE(arObj.value(QStringLiteral("operation")).toString(), QStringLiteral("rollback"));
        QCOMPARE(arObj.value(QStringLiteral("releaseId")).toString(), QStringLiteral("55"));
    }

    void serviceInstanceParsingAndBuilders() {
        const QString nacosJson = QStringLiteral(
            R"({"name":"order-svc","hosts":[{"instanceId":"i1","ip":"10.0.0.1","port":8080,"weight":2.5,"healthy":true,"enabled":true,"ephemeral":true,"metadata":{"env":"prod"}}]})");
        const auto nacosInst = parseServiceInstances(DatabaseKind::Nacos, nacosJson);
        QCOMPARE(int(nacosInst.size()), 1);
        QCOMPARE(nacosInst.at(0).service, QStringLiteral("order-svc"));
        QCOMPARE(nacosInst.at(0).weight, 2.5);
        QCOMPARE(nacosInst.at(0).metadata.value(QStringLiteral("env")), QStringLiteral("prod"));

        auto modified = nacosInst.at(0);
        modified.weight = 0.5;
        modified.enabled = false;
        const QString nacosCmd = buildServiceInstanceUpdateCommand(DatabaseKind::Nacos, modified);
        const auto ncObj = QJsonDocument::fromJson(nacosCmd.toUtf8()).object();
        QCOMPARE(ncObj.value(QStringLiteral("operation")).toString(), QStringLiteral("updateInstance"));
        QCOMPARE(ncObj.value(QStringLiteral("weight")).toDouble(), 0.5);
        QCOMPARE(ncObj.value(QStringLiteral("enabled")).toBool(), false);

        const QString consulJson = QStringLiteral(
            R"([{"Node":{"Address":"10.1.1.1"},"Service":{"ID":"web-1","Service":"web","Address":"10.1.1.2","Port":80,"Weights":{"Passing":3},"Meta":{"zone":"az1"}},"Checks":[{"Status":"passing"}]}])");
        const auto consulInst = parseServiceInstances(DatabaseKind::Consul, consulJson);
        QCOMPARE(int(consulInst.size()), 1);
        QCOMPARE(consulInst.at(0).id, QStringLiteral("web-1"));
        QCOMPARE(consulInst.at(0).host, QStringLiteral("10.1.1.2"));
        QCOMPARE(consulInst.at(0).weight, 3.0);
        QCOMPARE(consulInst.at(0).healthy, true);

        const QString consulCmd = buildServiceInstanceUpdateCommand(DatabaseKind::Consul, consulInst.at(0));
        const auto ccObj = QJsonDocument::fromJson(consulCmd.toUtf8()).object();
        QCOMPARE(ccObj.value(QStringLiteral("operation")).toString(), QStringLiteral("updateServiceInstance"));
        QCOMPARE(ccObj.value(QStringLiteral("id")).toString(), QStringLiteral("web-1"));
    }

    void etcdLeaseAndSnapshotHelpers() {
        const QString json = QStringLiteral(
            R"({"leases":[{"ID":"758786","TTL":45,"grantedTTL":60,"keys":["/lock/a","/lock/b"]}]})");
        const auto leases = parseEtcdLeases(json);
        QCOMPARE(int(leases.size()), 1);
        QCOMPARE(leases.at(0).leaseId, QStringLiteral("758786"));
        QCOMPARE(leases.at(0).ttlSeconds, qint64(45));
        QCOMPARE(leases.at(0).grantedTtlSeconds, qint64(60));
        QCOMPARE(int(leases.at(0).attachedKeys.size()), 2);

        const QString grantCmd = buildEtcdLeaseCommand(QStringLiteral("grant"), {}, 120);
        QCOMPARE(QJsonDocument::fromJson(grantCmd.toUtf8()).object().value(QStringLiteral("operation")).toString(),
                 QStringLiteral("leaseGrant"));
        const QString revokeCmd = buildEtcdLeaseCommand(QStringLiteral("revoke"), QStringLiteral("758786"));
        QCOMPARE(QJsonDocument::fromJson(revokeCmd.toUtf8()).object().value(QStringLiteral("operation")).toString(),
                 QStringLiteral("leaseRevoke"));

        const QString snap = buildEtcdSnapshotCommand(QStringLiteral("/tmp/bak.db"), QStringLiteral("127.0.0.1:2379"));
        QVERIFY(snap.contains(QStringLiteral("etcdctl")));
        QVERIFY(snap.contains(QStringLiteral("--endpoints=127.0.0.1:2379")));
        QVERIFY(snap.contains(QStringLiteral("snapshot save /tmp/bak.db")));
    }

    void zkAclAndMetaHelpers() {
        QCOMPARE(zkPermsToString(kZkPermAll), QStringLiteral("cdrwa"));
        QCOMPARE(zkPermsFromString(QStringLiteral("rw")), kZkPermRead | kZkPermWrite);

        const auto textAcl = parseZkAclText(QStringLiteral("world:anyone:cdrwa\ndigest:admin:ra"));
        QCOMPARE(int(textAcl.size()), 2);
        QCOMPARE(textAcl.at(0).scheme, QStringLiteral("world"));
        QCOMPARE(textAcl.at(0).permString(), QStringLiteral("cdrwa"));
        QCOMPARE(textAcl.at(1).id, QStringLiteral("admin"));
        QCOMPARE(textAcl.at(1).perms, kZkPermRead | kZkPermAdmin);

        const QString metaJson = QStringLiteral(
            R"({"path":"/nodes/001","ephemeralOwner":999,"sequential":true,"version":4,"cversion":1,"aversion":2,"acl":[{"scheme":"world","id":"anyone","perms":"r"}]})");
        const auto meta = parseZkNodeMeta(metaJson);
        QVERIFY(meta.ephemeral);
        QVERIFY(meta.sequential);
        QCOMPARE(meta.version, 4);
        QCOMPARE(meta.aversion, 2);
        QCOMPARE(int(meta.aclList.size()), 1);

        const QString cmd = buildZkSetAclCommand(meta.path, textAcl, meta.aversion);
        const auto obj = QJsonDocument::fromJson(cmd.toUtf8()).object();
        QCOMPARE(obj.value(QStringLiteral("operation")).toString(), QStringLiteral("setAcl"));
        QCOMPARE(obj.value(QStringLiteral("path")).toString(), QStringLiteral("/nodes/001"));
        QCOMPARE(obj.value(QStringLiteral("acl")).toArray().size(), 2);
    }

    void ttlCountdownFormatting() {
        QVERIFY(!formatTtlCountdown(-1).isEmpty());
        QVERIFY(!formatTtlCountdown(0).isEmpty());
        QCOMPARE(formatTtlCountdown(42), QStringLiteral("42s"));
        QCOMPARE(formatTtlCountdown(125), QStringLiteral("2m 5s"));
        QCOMPARE(formatTtlCountdown(7320), QStringLiteral("2h 2m"));
        QCOMPARE(formatTtlCountdown(90000), QStringLiteral("1d 1h"));
    }

    void watchPanelSmokeAndBounds() {
        ConfigWatchPanel panel(DatabaseKind::Etcd);
        int polls = 0;
        panel.setPollCallback([&](const QString &) { ++polls; });
        panel.setWatchPrefix(QStringLiteral("/cfg/"));
        QCOMPARE(panel.watchPrefix(), QStringLiteral("/cfg/"));
        panel.setRunning(true);
        QVERIFY(panel.isRunning());
        QVERIFY(polls >= 1);
        panel.setRunning(false);

        QVector<ConfigWatchEvent> batch;
        for (int i = 0; i < ConfigWatchPanel::kMaxWatchEvents + 25; ++i) {
            ConfigWatchEvent ev;
            ev.timestamp = QStringLiteral("12:00:00");
            ev.key = QStringLiteral("/cfg/k%1").arg(i);
            ev.eventKind = ConfigWatchEventKind::Put;
            ev.oldValue = QStringLiteral("v=%1").arg(i);
            ev.newValue = QStringLiteral("v=%1").arg(i + 1);
            ev.revision = i + 1;
            ev.summary = QStringLiteral("change");
            batch.push_back(ev);
        }
        panel.appendEvents(batch);
        QCOMPARE(panel.eventCount(), ConfigWatchPanel::kMaxWatchEvents);
        panel.selectEventRow(0);
        auto *diffView = panel.findChild<QPlainTextEdit *>(QStringLiteral("watchDiffView"));
        QVERIFY(diffView);
        QVERIFY(diffView->toPlainText().contains(QStringLiteral("+ v=")));

        // Theme refresh safety
        setCurrentThemeId(QStringLiteral("dark"));
        panel.applyTheme();
        setCurrentThemeId(QStringLiteral("light"));
        panel.applyTheme();

        panel.clearEvents();
        QCOMPARE(panel.eventCount(), 0);
    }

    void governanceDialogsSmoke() {
        // 1. ConfigRevisionDiffDialog
        ConfigRevisionDiffDialog revDlg(
            DatabaseKind::Nacos, QStringLiteral("app.yaml"), QStringLiteral("DEFAULT_GROUP"),
            QStringLiteral("port: 8080\ndebug: true"));
        ConfigRevisionEntry r1;
        r1.versionId = QStringLiteral("v1");
        r1.author = QStringLiteral("ops");
        r1.timestamp = QStringLiteral("2026-01-01");
        r1.summary = QStringLiteral("prod");
        r1.content = QStringLiteral("port: 8080\ndebug: false");
        revDlg.setRevisions(QVector<ConfigRevisionEntry>{r1});
        QCOMPARE(revDlg.revisionCount(), 1);
        QVERIFY(revDlg.currentDiffText().contains(QStringLiteral("- debug: true")));
        QVERIFY(revDlg.currentDiffText().contains(QStringLiteral("+ debug: false")));
        revDlg.setReadOnly(true);
        auto *rbBtn = revDlg.findChild<QPushButton *>(QStringLiteral("revisionRollbackBtn"));
        QVERIFY(rbBtn && !rbBtn->isEnabled());
        revDlg.applyTheme();

        // 2. ServiceGovernanceDialog
        ServiceGovernanceDialog svcDlg(DatabaseKind::Nacos, QStringLiteral("DEFAULT_GROUP"));
        ServiceInstanceEntry i1;
        i1.id = QStringLiteral("api-1");
        i1.service = QStringLiteral("api");
        i1.host = QStringLiteral("10.0.0.1");
        i1.port = 8080;
        i1.weight = 1.0;
        i1.healthy = true;
        i1.enabled = true;
        ServiceInstanceEntry i2 = i1;
        i2.id = QStringLiteral("worker-2");
        i2.service = QStringLiteral("worker");
        i2.healthy = false;
        svcDlg.setInstances(QVector<ServiceInstanceEntry>{i1, i2});
        QCOMPARE(svcDlg.visibleRowCount(), 2);
        svcDlg.applyFilter(QStringLiteral("worker"));
        QCOMPARE(svcDlg.visibleRowCount(), 1);
        svcDlg.applyTheme();

        // 3. EtcdLeaseSnapshotDialog
        EtcdLeaseSnapshotDialog leaseDlg(QStringLiteral("127.0.0.1:2379"));
        EtcdLeaseInfo l1;
        l1.leaseId = QStringLiteral("abc123");
        l1.ttlSeconds = 30;
        l1.grantedTtlSeconds = 60;
        l1.attachedKeys = QStringList{QStringLiteral("/k1")};
        leaseDlg.setLeases(QVector<EtcdLeaseInfo>{l1});
        QCOMPARE(leaseDlg.leaseCount(), 1);
        leaseDlg.tickCountdowns();
        auto *table = leaseDlg.findChild<QTableWidget *>(QStringLiteral("etcdLeaseTable"));
        QVERIFY(table && table->item(0, 1)->text() == QStringLiteral("29s"));
        QVERIFY(leaseDlg.snapshotCommandPreview().contains(QStringLiteral("snapshot save")));
        leaseDlg.applyTheme();

        // 4. ZkAclNodeDialog
        ZkAclNodeDialog zkDlg(QStringLiteral("/config/app"));
        ZkNodeMeta meta;
        meta.path = QStringLiteral("/config/app");
        meta.ephemeral = true;
        meta.sequential = false;
        meta.version = 3;
        meta.aversion = 1;
        ConfigZkAclEntry acl;
        acl.scheme = QStringLiteral("world");
        acl.id = QStringLiteral("anyone");
        acl.perms = kZkPermRead | kZkPermWrite;
        meta.aclList.push_back(acl);
        zkDlg.setNodeMeta(meta);
        const auto currentAcls = zkDlg.currentAclEntries();
        QCOMPARE(int(currentAcls.size()), 1);
        QCOMPARE(currentAcls.at(0).permString(), QStringLiteral("rw"));
        QVERIFY(zkDlg.commandPreview().contains(QStringLiteral("\"setAcl\"")));
        zkDlg.applyTheme();
    }

    void kvBrowserPaneGovernanceButtonsWiring() {
        QueryService service;

        ConnectionProfile nacos;
        nacos.id = QStringLiteral("n1");
        nacos.name = QStringLiteral("Nacos");
        nacos.driver = DatabaseKind::Nacos;
        KvBrowserPane nacosPane(nacos, service, [&] { return std::optional<ConnectionProfile>(nacos); }, {}, {});
        QVERIFY(nacosPane.findChild<QToolButton *>(QStringLiteral("kvWatchToggleBtn")) != nullptr);
        QVERIFY(nacosPane.findChild<QToolButton *>(QStringLiteral("kvHistoryBtn")) != nullptr);
        QVERIFY(nacosPane.findChild<QToolButton *>(QStringLiteral("kvServiceGovBtn")) != nullptr);
        QVERIFY(nacosPane.watchPanel() != nullptr);
        nacosPane.toggleWatchPanel();
        QVERIFY(!nacosPane.watchPanel()->isHidden());

        ConnectionProfile etcd;
        etcd.id = QStringLiteral("e1");
        etcd.name = QStringLiteral("Etcd");
        etcd.driver = DatabaseKind::Etcd;
        KvBrowserPane etcdPane(etcd, service, [&] { return std::optional<ConnectionProfile>(etcd); }, {}, {});
        QVERIFY(etcdPane.findChild<QToolButton *>(QStringLiteral("kvEtcdLeaseBtn")) != nullptr);

        ConnectionProfile zk;
        zk.id = QStringLiteral("z1");
        zk.name = QStringLiteral("ZK");
        zk.driver = DatabaseKind::ZooKeeper;
        KvBrowserPane zkPane(zk, service, [&] { return std::optional<ConnectionProfile>(zk); }, {}, {});
        QVERIFY(zkPane.findChild<QToolButton *>(QStringLiteral("kvZkAclBtn")) != nullptr);
    }
};

QTEST_MAIN(ConfigCenterDeepTest)
#include "config_center_deep_test.moc"
