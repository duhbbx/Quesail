// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "apollo_tools_dialog.hpp"
#include "quesail/apollo_commands.hpp"
#include "quesail/apollo_dba.hpp"
#include "quesail/ui_theme.hpp"
#include "theme_style.hpp"

#include <QApplication>
#include <QCoreApplication>
#include <QEvent>
#include <QJsonDocument>
#include <QPointer>
#include <QtTest/QtTest>
#include <stdexcept>

using namespace quesail;

class ApolloDbaTest final : public QObject {
    Q_OBJECT

private slots:
    void openApiRequestBuildersAndPaths() {
        QVERIFY(apolloWriteOperation(QStringLiteral("createItem")));
        QVERIFY(apolloWriteOperation(QStringLiteral("updateItem")));
        QVERIFY(apolloWriteOperation(QStringLiteral("deleteItem")));
        QVERIFY(apolloWriteOperation(QStringLiteral("createNamespace")));
        QVERIFY(apolloWriteOperation(QStringLiteral("publish")));
        QVERIFY(apolloWriteOperation(QStringLiteral("rollback")));
        QVERIFY(!apolloWriteOperation(QStringLiteral("items")));
        QVERIFY(!apolloWriteOperation(QStringLiteral("releases")));
        QVERIFY(!apolloWriteOperation(QStringLiteral("instances")));

        const ApolloRequest apps = apolloCommand(QJsonObject{
            {QStringLiteral("operation"), QStringLiteral("apps")},
            {QStringLiteral("appIds"), QStringLiteral("order-svc,pay-svc")}
        });
        QCOMPARE(apps.method, QByteArray("GET"));
        QVERIFY(apps.path.startsWith("/openapi/v1/apps?appIds="));

        const ApolloRequest ec = apolloCommand(QJsonObject{
            {QStringLiteral("operation"), QStringLiteral("envclusters")},
            {QStringLiteral("appId"), QStringLiteral("order-svc")}
        });
        QCOMPARE(ec.path, QByteArray("/openapi/v1/apps/order-svc/envclusters"));

        const ApolloRequest createNs = apolloCommand(QJsonObject{
            {QStringLiteral("operation"), QStringLiteral("createNamespace")},
            {QStringLiteral("appId"), QStringLiteral("order-svc")},
            {QStringLiteral("name"), QStringLiteral("biz.yml")},
            {QStringLiteral("format"), QStringLiteral("yml")},
            {QStringLiteral("isPublic"), true},
            {QStringLiteral("dataChangeCreatedBy"), QStringLiteral("alice")}
        });
        QCOMPARE(createNs.method, QByteArray("POST"));
        QCOMPARE(createNs.path, QByteArray("/openapi/v1/apps/order-svc/appnamespaces"));
        QVERIFY(createNs.body.contains("\"format\":\"yml\""));

        const ApolloRequest upd = apolloCommand(apolloMutationCommand(
            QStringLiteral("updateItem"),
            QStringLiteral("order-svc"),
            QStringLiteral("PRO"),
            QStringLiteral("default"),
            QStringLiteral("application"),
            QJsonObject{
                {QStringLiteral("key"), QStringLiteral("db.pool.size")},
                {QStringLiteral("value"), QStringLiteral("20")},
                {QStringLiteral("createIfNotExists"), true},
                {QStringLiteral("operator"), QStringLiteral("bob")}
            }));
        QCOMPARE(upd.method, QByteArray("PUT"));
        QCOMPARE(upd.path, QByteArray("/openapi/v1/envs/PRO/apps/order-svc/clusters/default/namespaces/application/items/db.pool.size?createIfNotExists=true"));
        QVERIFY(upd.writes);

        const ApolloRequest del = apolloCommand(apolloMutationCommand(
            QStringLiteral("deleteItem"),
            QStringLiteral("order-svc"),
            QStringLiteral("DEV"),
            QStringLiteral("default"),
            QStringLiteral("application"),
            QJsonObject{
                {QStringLiteral("key"), QStringLiteral("legacy.flag")},
                {QStringLiteral("confirm"), QStringLiteral("legacy.flag")},
                {QStringLiteral("operator"), QStringLiteral("bob")}
            }));
        QCOMPARE(del.method, QByteArray("DELETE"));
        QVERIFY(del.path.contains("/items/legacy.flag?operator=bob"));

        const ApolloRequest pub = apolloCommand(apolloMutationCommand(
            QStringLiteral("publish"),
            QStringLiteral("order-svc"),
            QStringLiteral("PRO"),
            QStringLiteral("default"),
            QStringLiteral("application"),
            QJsonObject{
                {QStringLiteral("releaseTitle"), QStringLiteral("r-1")},
                {QStringLiteral("releasedBy"), QStringLiteral("alice")},
                {QStringLiteral("isEmergencyPublish"), true}
            }));
        QCOMPARE(pub.method, QByteArray("POST"));
        QCOMPARE(pub.path, QByteArray("/openapi/v1/envs/PRO/apps/order-svc/clusters/default/namespaces/application/releases"));

        const ApolloRequest rb = apolloCommand(QJsonObject{
            {QStringLiteral("operation"), QStringLiteral("rollback")},
            {QStringLiteral("appId"), QStringLiteral("order-svc")},
            {QStringLiteral("env"), QStringLiteral("PRO")},
            {QStringLiteral("releaseId"), QStringLiteral("42")},
            {QStringLiteral("operator"), QStringLiteral("alice")}
        });
        QCOMPARE(rb.method, QByteArray("PUT"));
        QCOMPARE(rb.path, QByteArray("/openapi/v1/envs/PRO/releases/42/rollback?operator=alice"));

        const ApolloRequest inst = apolloCommand(apolloMutationCommand(
            QStringLiteral("instances"),
            QStringLiteral("order-svc"),
            QStringLiteral("PRO"),
            QStringLiteral("default"),
            QStringLiteral("application")));
        QCOMPARE(inst.path, QByteArray("/openapi/v1/envs/PRO/apps/order-svc/clusters/default/namespaces/application/instances"));
    }

    void validationAndReadOnlyGuards() {
        ConnectionProfile ro;
        ro.driver = DatabaseKind::Apollo;
        ro.readOnly = true;
        QVERIFY_EXCEPTION_THROWN(apolloCommand(ro, QJsonObject{
            {QStringLiteral("operation"), QStringLiteral("publish")},
            {QStringLiteral("appId"), QStringLiteral("a")},
            {QStringLiteral("env"), QStringLiteral("DEV")},
            {QStringLiteral("cluster"), QStringLiteral("default")},
            {QStringLiteral("namespaceName"), QStringLiteral("application")},
            {QStringLiteral("releaseTitle"), QStringLiteral("t")}
        }), std::runtime_error);

        QVERIFY_EXCEPTION_THROWN(apolloCommand(QJsonObject{
            {QStringLiteral("operation"), QStringLiteral("envclusters")},
            {QStringLiteral("appId"), QStringLiteral("../etc")}
        }), std::runtime_error);

        QVERIFY_EXCEPTION_THROWN(apolloCommand(QJsonObject{
            {QStringLiteral("operation"), QStringLiteral("rollback")},
            {QStringLiteral("appId"), QStringLiteral("svc")},
            {QStringLiteral("env"), QStringLiteral("DEV")},
            {QStringLiteral("releaseId"), QStringLiteral("not-a-number")}
        }), std::runtime_error);
    }

    void readResultDecoders() {
        const ApolloRequest itemsReq = apolloCommand(apolloMutationCommand(
            QStringLiteral("items"), QStringLiteral("svc"), QStringLiteral("DEV"),
            QStringLiteral("default"), QStringLiteral("application")));
        const QByteArray nsPayload = R"({
            "appId": "svc",
            "namespaceName": "application",
            "items": [
                {"key": "a.b", "value": "1", "comment": "c1", "dataChangeLastModifiedBy": "alice", "dataChangeLastModifiedTime": "2026-12-24"}
            ]
        })";
        const QueryResult res = apolloReadResult(itemsReq, nsPayload, 200);
        QVERIFY(res.error.isEmpty());
        QCOMPARE(int(res.rows.size()), 1);
        QCOMPARE(res.rows.at(0).value(0).toString(), QStringLiteral("a.b"));
        QCOMPARE(res.rows.at(0).value(1).toString(), QStringLiteral("1"));

        const ApolloRequest relReq = apolloCommand(apolloMutationCommand(
            QStringLiteral("releases"), QStringLiteral("svc"), QStringLiteral("DEV"),
            QStringLiteral("default"), QStringLiteral("application"),
            QJsonObject{{QStringLiteral("latest"), true}}));
        const QByteArray relPayload = R"({
            "id": 99,
            "name": "rel-99",
            "releaseKey": "rk-99",
            "configurations": {"a.b": "1"},
            "dataChangeCreatedBy": "bob"
        })";
        const QueryResult relRes = apolloReadResult(relReq, relPayload, 200);
        QVERIFY(relRes.error.isEmpty());
        QCOMPARE(int(relRes.rows.size()), 1);
        QCOMPARE(relRes.rows.at(0).value(0).toString(), QStringLiteral("99"));
        QCOMPARE(relRes.rows.at(0).value(2).toString(), QStringLiteral("rk-99"));

        const QueryResult errRes = apolloReadResult(itemsReq, R"({"message":"bad token"})", 401);
        QVERIFY(!errRes.error.isEmpty());

        const ApolloRequest pubReq = apolloCommand(apolloMutationCommand(
            QStringLiteral("publish"), QStringLiteral("svc"), QStringLiteral("DEV"),
            QStringLiteral("default"), QStringLiteral("application"),
            QJsonObject{{QStringLiteral("releaseTitle"), QStringLiteral("r")}}));
        const QueryResult err500 = apolloReadResult(pubReq, R"({"message":"boom"})", 500);
        QVERIFY(err500.executionUnknown);
    }

    void nodeCommandsAndTemplates() {
        CatalogNode nsNode;
        nsNode.kind = QStringLiteral("apolloNamespace");
        nsNode.database = QStringLiteral("pay-svc");
        nsNode.schema = QStringLiteral("UAT");
        nsNode.key = QStringLiteral("default");
        nsNode.object = QStringLiteral("application");
        const QJsonObject nsCmd = apolloNodeCommand(nsNode, false);
        QCOMPARE(nsCmd.value(QStringLiteral("operation")).toString(), QStringLiteral("items"));
        QCOMPARE(nsCmd.value(QStringLiteral("env")).toString(), QStringLiteral("UAT"));
        QCOMPARE(apolloNodeCommand(nsNode, true).value(QStringLiteral("operation")).toString(),
                 QStringLiteral("namespace"));

        const auto templates = apolloTemplates(nsNode);
        QVERIFY(int(templates.size()) >= 4);

        CatalogNode itemNode;
        itemNode.kind = QStringLiteral("apolloItem");
        itemNode.database = QStringLiteral("pay-svc");
        itemNode.schema = QStringLiteral("UAT");
        itemNode.key = QStringLiteral("default") + QChar(0x1f) + QStringLiteral("application");
        itemNode.object = QStringLiteral("timeout.ms");
        const QJsonObject itemCmd = apolloNodeCommand(itemNode);
        QCOMPARE(itemCmd.value(QStringLiteral("operation")).toString(), QStringLiteral("item"));
        QCOMPARE(itemCmd.value(QStringLiteral("namespaceName")).toString(), QStringLiteral("application"));
        QCOMPARE(itemCmd.value(QStringLiteral("key")).toString(), QStringLiteral("timeout.ms"));
    }

    void draftDiffAndCrossEnvSync() {
        const QVector<ApolloConfigItem> draft{
            {QStringLiteral("k.keep"), QStringLiteral("1"), QString{}, QString{}, QString{}},
            {QStringLiteral("k.mod"), QStringLiteral("new"), QStringLiteral("updated"), QString{}, QString{}},
            {QStringLiteral("k.add"), QStringLiteral("hello"), QString{}, QString{}, QString{}}
        };
        const QJsonObject published{
            {QStringLiteral("releaseKey"), QStringLiteral("rk-1")},
            {QStringLiteral("configurations"), QJsonObject{
                {QStringLiteral("k.keep"), QStringLiteral("1")},
                {QStringLiteral("k.mod"), QStringLiteral("old")},
                {QStringLiteral("k.del"), QStringLiteral("gone")}
            }}
        };
        const ApolloDiffSummary diff = diffApolloDraftVsPublished(draft, published);
        QCOMPARE(diff.added, 1);
        QCOMPARE(diff.modified, 1);
        QCOMPARE(diff.deleted, 1);
        QCOMPARE(diff.unchanged, 1);
        QVERIFY(diff.unifiedDiff.contains(QStringLiteral("+ k.add=hello")));
        QVERIFY(diff.unifiedDiff.contains(QStringLiteral("- k.mod=old")));
        QVERIFY(diff.unifiedDiff.contains(QStringLiteral("+ k.mod=new")));
        QVERIFY(diff.unifiedDiff.contains(QStringLiteral("- k.del=gone")));

        ApolloScope target;
        target.appId = QStringLiteral("pay-svc");
        target.env = QStringLiteral("PRO");
        target.cluster = QStringLiteral("default");
        target.namespaceName = QStringLiteral("application");
        target.operatorName = QStringLiteral("ops");
        const QVector<ApolloConfigItem> targetItems{
            {QStringLiteral("k.keep"), QStringLiteral("1"), QString{}, QString{}, QString{}},
            {QStringLiteral("k.mod"), QStringLiteral("old"), QString{}, QString{}, QString{}},
            {QStringLiteral("k.del"), QStringLiteral("gone"), QString{}, QString{}, QString{}}
        };
        const QVector<QJsonObject> cmdsNoDel = buildApolloSyncCommands(target, draft, targetItems, false);
        QCOMPARE(int(cmdsNoDel.size()), 2);
        const QVector<QJsonObject> cmdsWithDel = buildApolloSyncCommands(target, draft, targetItems, true);
        QCOMPARE(int(cmdsWithDel.size()), 3);

        ConnectionProfile prof;
        prof.host = QStringLiteral("apollo.internal");
        prof.port = 8070;
        const QString script = buildApolloSyncCurlScript(prof, target, draft, targetItems, true);
        QVERIFY(script.contains(QStringLiteral("APOLLO_OPENAPI_TOKEN")));
        QVERIFY(script.contains(QStringLiteral("/openapi/v1/envs/PRO/")));
        QVERIFY(script.contains(QStringLiteral("DELETE")));
    }

    void formatValidationAndConversion() {
        const QString props = QStringLiteral("server.port=8080\nspring.app.name=demo\nfeature.enabled=true\n");
        const ApolloFormatResult vProp = validateApolloConfig(props, ApolloConfigFormat::Properties);
        QVERIFY(vProp.ok);
        QCOMPARE(vProp.keyCount, 3);

        const ApolloFormatResult p2j = convertApolloConfig(props, ApolloConfigFormat::Properties, ApolloConfigFormat::Json);
        QVERIFY(p2j.ok);
        const QJsonDocument doc = QJsonDocument::fromJson(p2j.converted.toUtf8());
        QVERIFY(doc.isObject());
        QCOMPARE(doc.object().value(QStringLiteral("server")).toObject().value(QStringLiteral("port")).toInt(), 8080);

        const ApolloFormatResult p2y = convertApolloConfig(props, ApolloConfigFormat::Properties, ApolloConfigFormat::Yaml);
        QVERIFY(p2y.ok);
        QVERIFY(p2y.converted.contains(QStringLiteral("server:")));
        QVERIFY(p2y.converted.contains(QStringLiteral("port: 8080")));

        const ApolloFormatResult y2p = convertApolloConfig(p2y.converted, ApolloConfigFormat::Yaml, ApolloConfigFormat::Properties);
        QVERIFY(y2p.ok);
        QVERIFY(y2p.converted.contains(QStringLiteral("server.port=8080")));

        const ApolloFormatResult badYaml = validateApolloConfig(QStringLiteral("a:\n\tb: 1"), ApolloConfigFormat::Yaml);
        QVERIFY(!badYaml.ok);
        const ApolloFormatResult badJson = validateApolloConfig(QStringLiteral("{bad"), ApolloConfigFormat::Json);
        QVERIFY(!badJson.ok);
        const ApolloFormatResult badProp = validateApolloConfig(QStringLiteral("no_separator_line"), ApolloConfigFormat::Properties);
        QVERIFY(!badProp.ok);
    }

    void grayRulesAndInstanceConsistency() {
        ConnectionProfile prof;
        prof.host = QStringLiteral("apollo.example.com");
        prof.port = 443;
        prof.tls = true;
        ApolloScope scope;
        scope.appId = QStringLiteral("order-svc");
        scope.env = QStringLiteral("PRO");
        scope.cluster = QStringLiteral("default");
        scope.namespaceName = QStringLiteral("application");
        scope.operatorName = QStringLiteral("alice");

        ApolloGrayRule rule;
        rule.clientAppId = QStringLiteral("order-svc");
        rule.clientIpList = QStringList{QStringLiteral("10.0.0.1"), QStringLiteral("10.0.0.2")};
        rule.clientLabelList = QStringList{QStringLiteral("canary")};
        const QString grayScript = buildApolloGrayBranchCurlScript(prof, scope, QVector<ApolloGrayRule>{rule});
        QVERIFY(grayScript.contains(QStringLiteral("https://apollo.example.com:443/openapi/v1/")));
        QVERIFY(grayScript.contains(QStringLiteral("/branches")));
        QVERIFY(grayScript.contains(QStringLiteral("/rules")));
        QVERIFY(grayScript.contains(QStringLiteral("APOLLO_OPENAPI_TOKEN")));

        const QString instJson = QStringLiteral(R"([
            {"ip":"10.0.0.1","clusterName":"default","releaseKey":"rk-2","id":1},
            {"ip":"10.0.0.2","clusterName":"default","releaseKey":"rk-2","id":2},
            {"ip":"10.0.0.3","clusterName":"default","releaseKey":"rk-1","id":3}
        ])");
        const auto instances = parseApolloInstancesJson(instJson);
        QCOMPARE(int(instances.size()), 3);
        const ApolloInstanceAnalysis a = analyzeApolloInstances(instances, QStringLiteral("rk-2"));
        QCOMPARE(a.totalInstances, 3);
        QCOMPARE(a.upToDateCount, 2);
        QCOMPARE(a.outdatedCount, 1);
        QCOMPARE(int(a.outdatedInstances.size()), 1);
        QCOMPARE(a.outdatedInstances.at(0).ip, QStringLiteral("10.0.0.3"));
        QCOMPARE(a.healthTone, QStringLiteral("danger"));
    }

    void dialogSmokeAndThemeRefresh() {
        ConnectionProfile prof;
        prof.driver = DatabaseKind::Apollo;
        prof.name = QStringLiteral("Dev Apollo");
        prof.host = QStringLiteral("127.0.0.1");
        prof.port = 8070;

        QPointer<ui::ApolloToolsDialog> dlg = new ui::ApolloToolsDialog(
            prof, nullptr, 0, QStringLiteral("order-svc"), QStringLiteral("application"));
        QCOMPARE(dlg->currentPageIndex(), 0);

        dlg->setScopeInputs(QStringLiteral("order-svc"), QStringLiteral("UAT"),
                            QStringLiteral("default"), QStringLiteral("application"), QStringLiteral("qa"));
        dlg->setDiffInputs(QStringLiteral(R"([{"key":"k1","value":"v2"}])"),
                           QStringLiteral(R"({"configurations":{"k1":"v1"}})"));
        dlg->previewDraftDiff();
        QVERIFY(dlg->consoleText().contains(QStringLiteral("+ k1=v2")));

        dlg->switchToPage(1);
        QCOMPARE(dlg->currentPageIndex(), 1);
        dlg->setFormatInputs(QStringLiteral("a.b=1"), ApolloConfigFormat::Properties, ApolloConfigFormat::Json);
        dlg->previewFormatConversion();
        QVERIFY(dlg->consoleText().contains(QStringLiteral("\"b\": 1")));

        dlg->switchToPage(2);
        dlg->setReleaseInputs(QStringLiteral("r1"), QStringLiteral("note"), true,
                              QStringLiteral("55"), QStringLiteral("order-svc"),
                              QStringLiteral("10.0.0.9"), QStringLiteral("beta"));
        dlg->previewPublishScript();
        dlg->previewGrayBranchScript();
        dlg->previewRollbackScript();
        QVERIFY(dlg->consoleText().contains(QStringLiteral("APOLLO_OPENAPI_TOKEN")));

        dlg->switchToPage(3);
        dlg->setInstancesJson(QStringLiteral(R"([{"ip":"10.0.0.1","releaseKey":"rk-new"}])"),
                              QStringLiteral("rk-new"));
        dlg->previewInstancesAnalysis();
        QVERIFY(dlg->consoleText().contains(QStringLiteral("100.0%")));

        const QString origTheme = currentThemeId();
        setCurrentThemeId(QStringLiteral("dark"));
        dlg->refreshThemeStyles();
        setCurrentThemeId(origTheme);
        dlg->refreshThemeStyles();

        dlg->close();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QVERIFY(dlg.isNull());
    }
};

QTEST_MAIN(ApolloDbaTest)
#include "apollo_dba_test.moc"
