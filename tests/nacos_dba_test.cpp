// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "nacos_tools_dialog.hpp"
#include "quesail/nacos_commands.hpp"
#include "quesail/nacos_dba.hpp"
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

using namespace quesail;

class NacosDbaTest final : public QObject {
    Q_OBJECT

private slots:
    void diffConfigsAndBuildValidNacosCommands() {
        NacosConfigSnapshot devApp;
        devApp.groupName = QStringLiteral("DEFAULT_GROUP");
        devApp.dataId = QStringLiteral("app.yaml");
        devApp.type = QStringLiteral("yaml");
        devApp.content = QStringLiteral("server:\n  port: 8081\nfeature:\n  enabled: true\n");

        NacosConfigSnapshot devNew;
        devNew.groupName = QStringLiteral("DEFAULT_GROUP");
        devNew.dataId = QStringLiteral("new.properties");
        devNew.type = QStringLiteral("properties");
        devNew.content = QStringLiteral("timeout=5000\n");

        NacosConfigSnapshot devSame;
        devSame.groupName = QStringLiteral("PAY");
        devSame.dataId = QStringLiteral("common.json");
        devSame.type = QStringLiteral("json");
        devSame.content = QStringLiteral("{\"ok\":true}");

        NacosConfigSnapshot prodApp = devApp;
        prodApp.content = QStringLiteral("server:\n  port: 8080\n");
        prodApp.md5 = nacosComputeMd5(prodApp.content);
        prodApp.id = QStringLiteral("101");
        prodApp.modifyTime = QStringLiteral("1700000001000");

        NacosConfigSnapshot prodOnly;
        prodOnly.groupName = QStringLiteral("LEGACY");
        prodOnly.dataId = QStringLiteral("old.properties");
        prodOnly.type = QStringLiteral("properties");
        prodOnly.content = QStringLiteral("legacy=1");
        prodOnly.md5 = nacosComputeMd5(prodOnly.content);
        prodOnly.id = QStringLiteral("202");
        prodOnly.modifyTime = QStringLiteral("1700000002000");

        const NacosConfigDiffReport report = diffNacosConfigs(
            QStringLiteral("dev"),
            QVector<NacosConfigSnapshot>{devApp, devNew, devSame},
            QStringLiteral("prod"),
            QVector<NacosConfigSnapshot>{prodApp, devSame, prodOnly});

        QCOMPARE(report.addedCount, 1);
        QCOMPARE(report.modifiedCount, 1);
        QCOMPARE(report.removedCount, 1);
        QCOMPARE(report.unchangedCount, 1);

        const auto cmds = buildNacosSyncCommands(report, false, true);
        QCOMPARE(int(cmds.size()), 3);

        ConnectionProfile profile;
        profile.driver = DatabaseKind::Nacos;
        profile.host = QStringLiteral("nacos.internal");
        profile.port = 8848;
        profile.readOnly = false;
        profile.password = QStringLiteral("super-secret-password");

        bool sawCreate = false;
        bool sawUpdate = false;
        bool sawDelete = false;
        for (int i = 0; i < int(cmds.size()); ++i) {
            const QJsonObject &cmd = cmds.at(i);
            const NacosRequest req = nacosRequest(profile, cmd);
            QVERIFY(req.writes);
            if (req.operation == QLatin1String("createConfig"))
                sawCreate = true;
            else if (req.operation == QLatin1String("updateConfig"))
                sawUpdate = true;
            else if (req.operation == QLatin1String("deleteConfig"))
                sawDelete = true;
        }
        QVERIFY(sawCreate);
        QVERIFY(sawUpdate);
        QVERIFY(sawDelete);

        const QString script = buildNacosSyncCurlScript(profile, report, true);
        QVERIFY(script.contains(QStringLiteral("NACOS_TOKEN")));
        QVERIFY(!script.contains(profile.password));
        QVERIFY(script.contains(QStringLiteral("DELETE")));
    }

    void formatValidationAndConversion() {
        const QString props = QStringLiteral(
            "# comment\n"
            "server.port=8080\n"
            "server.ssl=true\n"
            "app.name=quesail\n");
        const auto vProps = validateNacosConfigContent(props, NacosConfigFormat::Properties);
        QVERIFY(vProps.valid);
        QCOMPARE(vProps.keyCount, 3);

        const auto badProps = validateNacosConfigContent(
            QStringLiteral("a=1\ninvalid line without separator\n"),
            NacosConfigFormat::Properties);
        QVERIFY(!badProps.valid);
        QCOMPARE(badProps.errorLine, 2);

        const auto badJson = validateNacosConfigContent(
            QStringLiteral("{\n  \"port\": 8080,\n  \"broken\": \n}"),
            NacosConfigFormat::Json);
        QVERIFY(!badJson.valid);
        QVERIFY(badJson.errorLine >= 3);

        const auto tabYaml = validateNacosConfigContent(
            QStringLiteral("server:\n\tport: 8080\n"),
            NacosConfigFormat::Yaml);
        QVERIFY(!tabYaml.valid);
        QCOMPARE(tabYaml.errorLine, 2);

        const auto badIndentYaml = validateNacosConfigContent(
            QStringLiteral("server:\n  port: 8080\n    extra: 1\n"),
            NacosConfigFormat::Yaml);
        QVERIFY(!badIndentYaml.valid);
        QCOMPARE(badIndentYaml.errorLine, 3);

        const auto p2j = convertNacosConfigFormat(props, NacosConfigFormat::Properties, NacosConfigFormat::Json);
        QVERIFY(p2j.ok);
        QVERIFY(validateNacosConfigContent(p2j.output, NacosConfigFormat::Json).valid);
        QVERIFY(p2j.output.contains(QStringLiteral("8080")));

        const auto j2y = convertNacosConfigFormat(p2j.output, NacosConfigFormat::Json, NacosConfigFormat::Yaml);
        QVERIFY(j2y.ok);
        QVERIFY(validateNacosConfigContent(j2y.output, NacosConfigFormat::Yaml).valid);
        QVERIFY(j2y.output.contains(QStringLiteral("server:")));

        const auto y2p = convertNacosConfigFormat(j2y.output, NacosConfigFormat::Yaml, NacosConfigFormat::Properties);
        QVERIFY(y2p.ok);
        QVERIFY(y2p.output.contains(QStringLiteral("server.port=8080")));
        QVERIFY(y2p.output.contains(QStringLiteral("server.ssl=true")));
        QVERIFY(y2p.output.contains(QStringLiteral("app.name=quesail")));
    }

    void historyRollbackAndListenerMd5() {
        ConnectionProfile profile;
        profile.driver = DatabaseKind::Nacos;
        profile.host = QStringLiteral("127.0.0.1");
        profile.port = 8848;
        profile.tls = false;
        profile.password = QStringLiteral("do-not-leak-me");

        NacosHistoryQueryOptions opts;
        opts.namespaceId = QStringLiteral("prod");
        opts.groupName = QStringLiteral("DEFAULT_GROUP");
        opts.dataId = QStringLiteral("orders.yaml");
        opts.historyId = QStringLiteral("9988");
        opts.type = QStringLiteral("yaml");
        opts.rollbackContent = QStringLiteral("port: 8080\n");

        const QJsonObject histCmd = buildNacosHistoryCommand(opts);
        const NacosRequest histReq = nacosRequest(profile, histCmd);
        QCOMPARE(histReq.operation, QStringLiteral("history"));

        const QJsonObject verCmd = buildNacosHistoryVersionCommand(opts);
        const NacosRequest verReq = nacosRequest(profile, verCmd);
        QCOMPARE(verReq.operation, QStringLiteral("historyVersion"));

        const QString histScript = buildNacosHistoryCurlScript(profile, opts);
        QVERIFY(histScript.contains(QStringLiteral("/nacos/v1/cs/history")));
        QVERIFY(histScript.contains(QStringLiteral("/nacos/v2/cs/history/list")));
        QVERIFY(histScript.contains(QStringLiteral("NACOS_TOKEN")));
        QVERIFY(!histScript.contains(profile.password));

        const QString rbScript = buildNacosRollbackCurlScript(profile, opts);
        QVERIFY(rbScript.contains(QStringLiteral("nid=9988")));
        QVERIFY(rbScript.contains(QStringLiteral("/nacos/v2/cs/config")));
        QVERIFY(!rbScript.contains(profile.password));

        const QString content = QStringLiteral("db.pool=16\n");
        const QString expectedMd5 = nacosComputeMd5(content);
        const QString listenerJson = QStringLiteral(
            "{\"lisentersGroupkeyStatus\":{\"10.0.0.1\":\"%1\",\"10.0.0.2\":\"deadbeef\"}}")
            .arg(expectedMd5);
        const auto lr = analyzeNacosListenerMd5(content, listenerJson);
        QCOMPARE(lr.totalClients, 2);
        QCOMPARE(lr.consistentClients, 1);
        QCOMPARE(lr.inconsistentClients, 1);
        QCOMPARE(lr.localMd5, expectedMd5);

        const auto lrLines = analyzeNacosListenerMd5(
            content, QStringLiteral("10.0.0.1=%1\n10.0.0.3=%1\n").arg(expectedMd5));
        QCOMPARE(lrLines.totalClients, 2);
        QCOMPARE(lrLines.consistentClients, 2);
        QCOMPARE(lrLines.inconsistentClients, 0);
    }

    void serviceRegistryHealthAndClusterRbacScripts() {
        const QString rawInstances = QStringLiteral(
            "{\"hosts\":["
            "{\"ip\":\"10.0.1.1\",\"port\":8080,\"weight\":1.0,\"healthy\":true,\"enabled\":true,\"ephemeral\":true,\"clusterName\":\"AZ1\"},"
            "{\"ip\":\"10.0.1.2\",\"port\":8080,\"weight\":0.0,\"healthy\":true,\"enabled\":false,\"ephemeral\":true,\"clusterName\":\"AZ1\"},"
            "{\"ip\":\"10.0.1.3\",\"port\":8080,\"weight\":1.0,\"healthy\":false,\"enabled\":true,\"ephemeral\":false,\"clusterName\":\"AZ1\"},"
            "{\"ip\":\"10.0.2.1\",\"port\":8080,\"weight\":1.0,\"healthy\":true,\"enabled\":true,\"ephemeral\":true,\"clusterName\":\"AZ2\"}"
            "]}");
        const auto instances = parseNacosInstances(rawInstances);
        QCOMPARE(int(instances.size()), 4);

        const auto health = analyzeNacosServiceHealth(
            QStringLiteral("order-service"), QStringLiteral("DEFAULT_GROUP"), instances);
        QCOMPARE(health.totalCount, 4);
        QCOMPARE(health.healthyCount, 3);
        QCOMPARE(health.unhealthyCount, 1);
        QCOMPARE(health.enabledCount, 3);
        QCOMPARE(health.disabledCount, 1);
        QCOMPARE(health.zeroWeightCount, 1);
        QCOMPARE(health.ephemeralCount, 3);
        QCOMPARE(health.persistentCount, 1);
        QVERIFY(health.hasClusterSkew);
        QVERIFY(!health.warnings.isEmpty());

        ConnectionProfile profile;
        profile.driver = DatabaseKind::Nacos;
        profile.host = QStringLiteral("nacos.example.com");
        profile.port = 8848;
        profile.tls = true;
        profile.password = QStringLiteral("secret-pass");

        NacosInstanceUpdateOptions upd;
        upd.namespaceId = QStringLiteral("prod");
        upd.groupName = QStringLiteral("DEFAULT_GROUP");
        upd.serviceName = QStringLiteral("order-service");
        upd.clusterName = QStringLiteral("AZ1");
        upd.ip = QStringLiteral("10.0.1.2");
        upd.port = 8080;
        upd.weight = 0.0;
        upd.enabled = false;
        upd.ephemeral = true;
        const QString updScript = buildNacosInstanceUpdateCurlScript(profile, upd);
        QVERIFY(updScript.contains(QStringLiteral("https://nacos.example.com:8848")));
        QVERIFY(updScript.contains(QStringLiteral("enabled=false")));
        QVERIFY(updScript.contains(QStringLiteral("weight=0.00")));
        QVERIFY(updScript.contains(QStringLiteral("NACOS_TOKEN")));
        QVERIFY(!updScript.contains(profile.password));

        const QString nodesJson = QStringLiteral(
            "{\"data\":["
            "{\"address\":\"10.0.0.1:8848\",\"state\":\"UP\",\"extendInfo\":{\"version\":\"2.3.2\",\"raftMetaData\":{\"metaDataMap\":{\"naming_persistent_service\":{\"leader\":\"10.0.0.1:8848\"}}}}},"
            "{\"address\":\"10.0.0.2:8848\",\"state\":\"DOWN\",\"extendInfo\":{\"version\":\"2.3.2\",\"raftMetaData\":{\"metaDataMap\":{\"naming_persistent_service\":{\"leader\":\"10.0.0.1:8848\"}}}}}"
            "]}");
        const auto nodes = parseNacosClusterNodes(nodesJson);
        QCOMPARE(int(nodes.size()), 2);
        QCOMPARE(nodes.at(0).raftRole, QStringLiteral("LEADER"));
        QVERIFY(nodes.at(0).healthy);
        QCOMPARE(nodes.at(1).raftRole, QStringLiteral("FOLLOWER"));
        QVERIFY(!nodes.at(1).healthy);

        const QString clusterScript = buildNacosClusterHealthScript(profile, true);
        QVERIFY(clusterScript.contains(QStringLiteral("/nacos/v1/core/cluster/nodes")));
        QVERIFY(clusterScript.contains(QStringLiteral("/nacos/v2/core/cluster/node/list")));
        QVERIFY(clusterScript.contains(QStringLiteral("NACOS_TOKEN")));

        NacosRbacScriptOptions rbac;
        rbac.namespaceId = QStringLiteral("app-prod");
        rbac.namespaceName = QStringLiteral("App Production");
        rbac.username = QStringLiteral("ops_reader");
        rbac.roleName = QStringLiteral("ROLE_READER");
        rbac.resourcePattern = QStringLiteral("app-prod:*:*");
        rbac.permissionAction = QStringLiteral("r");

        const QString nsScript = buildNacosNamespaceMaintenanceScript(profile, rbac);
        QVERIFY(nsScript.contains(QStringLiteral("customNamespaceId=app-prod")));
        const QString rbacScript = buildNacosRbacMaintenanceScript(profile, rbac);
        QVERIFY(rbacScript.contains(QStringLiteral("NACOS_NEW_USER_PASSWORD")));
        QVERIFY(!rbacScript.contains(profile.password));
    }

    void dialogLifecycleHooksAndThemeRefresh() {
        ConnectionProfile profile;
        profile.driver = DatabaseKind::Nacos;
        profile.name = QStringLiteral("Local Nacos");
        profile.host = QStringLiteral("127.0.0.1");
        profile.port = 8848;
        profile.database = QStringLiteral("dev");
        profile.password = QStringLiteral("super-secret-nacos-pass");

        QPointer<ui::NacosToolsDialog> dlg = new ui::NacosToolsDialog(
            profile, nullptr, 1, QStringLiteral("dev"), QStringLiteral("application.yaml"));
        QVERIFY(dlg->testAttribute(Qt::WA_DeleteOnClose));
        QCOMPARE(dlg->currentPageIndex(), 1);

        auto *sidebar = dlg->findChild<QListWidget *>(QStringLiteral("nacosDbaSidebar"));
        auto *pages = dlg->findChild<QStackedWidget *>(QStringLiteral("nacosDbaPages"));
        auto *console = dlg->findChild<QPlainTextEdit *>(QStringLiteral("nacosDbaConsole"));
        auto *engineBadge = dlg->findChild<QLabel *>(QStringLiteral("nacosDbaEngineBadge"));
        QVERIFY(sidebar != nullptr);
        QVERIFY(pages != nullptr);
        QVERIFY(console != nullptr);
        QVERIFY(engineBadge != nullptr);
        QCOMPARE(pages->count(), 4);
        QCOMPARE(engineBadge->text(), QStringLiteral("Nacos"));

        for (int i = 0; i < 4; ++i) {
            sidebar->setCurrentRow(i);
            QCOMPARE(pages->currentIndex(), i);
            QCOMPARE(dlg->currentPageIndex(), i);
        }

        // Page 0: diff & sync
        dlg->switchToPage(0);
        dlg->setDiffInputs(QStringLiteral("dev"), QStringLiteral("prod"),
                           QStringLiteral("DEFAULT_GROUP"), QStringLiteral("app.yaml"),
                           QStringLiteral("port: 8081\n"), QStringLiteral("port: 8080\n"));
        dlg->previewSyncCommands();
        dlg->previewSyncScript();
        QVERIFY(dlg->consoleText().contains(QStringLiteral("updateConfig")));
        QVERIFY(dlg->consoleText().contains(QStringLiteral("NACOS_TOKEN")));

        // Page 1: format & history & listener
        dlg->switchToPage(1);
        dlg->setFormatInputs(QStringLiteral("dev"), QStringLiteral("DEFAULT_GROUP"),
                             QStringLiteral("app.properties"),
                             QStringLiteral("server.port=8080\n"),
                             QStringLiteral("properties"), QStringLiteral("yaml"),
                             QStringLiteral("777"));
        dlg->previewValidateAndConvert();
        dlg->previewHistoryCommand();
        dlg->previewHistoryScript();
        dlg->previewRollbackScript();
        dlg->previewListenerScript();
        QVERIFY(dlg->consoleText().contains(QStringLiteral("server:")));
        QVERIFY(dlg->consoleText().contains(QStringLiteral("historyVersion")));
        QVERIFY(dlg->consoleText().contains(QStringLiteral("LOCAL_MD5")));

        // Page 2: service health & instance update
        dlg->switchToPage(2);
        dlg->setServiceInputs(QStringLiteral("prod"), QStringLiteral("DEFAULT_GROUP"),
                              QStringLiteral("order-service"),
                              QStringLiteral("{\"hosts\":[{\"ip\":\"10.0.0.1\",\"port\":8080,\"healthy\":true,\"enabled\":true,\"weight\":1.0,\"ephemeral\":true,\"clusterName\":\"DEFAULT\"}]}"));
        dlg->previewInstanceListScript();
        dlg->previewInstanceUpdateScript();
        QVERIFY(dlg->consoleText().contains(QStringLiteral("/nacos/v2/ns/instance/list")));
        QVERIFY(dlg->consoleText().contains(QStringLiteral("PUT")));

        // Page 3: cluster & RBAC
        dlg->switchToPage(3);
        dlg->previewClusterHealthScript();
        dlg->previewNamespaceScript();
        dlg->previewRbacScript();
        QVERIFY(dlg->consoleText().contains(QStringLiteral("/nacos/v2/core/cluster/node/list")));
        QVERIFY(dlg->consoleText().contains(QStringLiteral("NACOS_NEW_USER_PASSWORD")));
        QVERIFY(!dlg->consoleText().contains(profile.password));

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

QTEST_MAIN(NacosDbaTest)
#include "nacos_dba_test.moc"
