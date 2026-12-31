// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include <QtTest>

#include "quesail/database_storage_usage.hpp"
#include "quesail/metadata_cache.hpp"
#include "quesail/object_dependencies.hpp"
#include "quesail/pii_compliance_scanner.hpp"
#include "quesail/quesail_engine.hpp"
#include "quesail/rpc_contracts_generated.hpp"

#include <QCoreApplication>
#include <QDir>
#include <QJsonArray>
#include <QTemporaryDir>

#include <atomic>
#include <thread>

using namespace quesail;

class QuesailEngineTest final : public QObject {
    Q_OBJECT

private:
    static void populateSampleEngine(QuesailEngine &engine) {
        MetadataSnapshot snap;
        snap.key = QStringLiteral("eng:p1");
        snap.profileId = QStringLiteral("p1");
        snap.database = QStringLiteral("app_db");
        snap.schema = QStringLiteral("public");
        snap.driver = DatabaseKind::PostgreSQL;

        MetadataObject users;
        users.kind = QStringLiteral("table");
        users.name = QStringLiteral("users");
        users.primaryKey = QStringList{QStringLiteral("id")};
        MetadataColumn uId;
        uId.name = QStringLiteral("id");
        uId.type = QStringLiteral("bigint");
        MetadataColumn uEmail;
        uEmail.name = QStringLiteral("email");
        uEmail.type = QStringLiteral("text");
        users.columns = QVector<MetadataColumn>{uId, uEmail};
        snap.objects.append(users);

        MetadataObject orders;
        orders.kind = QStringLiteral("table");
        orders.name = QStringLiteral("orders");
        MetadataColumn oId;
        oId.name = QStringLiteral("id");
        oId.type = QStringLiteral("bigint");
        MetadataColumn oUid;
        oUid.name = QStringLiteral("user_id");
        oUid.type = QStringLiteral("bigint");
        orders.columns = QVector<MetadataColumn>{oId, oUid};
        MetadataForeignKey fk;
        fk.name = QStringLiteral("fk_orders_user");
        fk.columns = QStringList{QStringLiteral("user_id")};
        fk.refTable = QStringLiteral("users");
        fk.refColumns = QStringList{QStringLiteral("id")};
        orders.foreignKeys.append(fk);
        snap.objects.append(orders);

        MetadataObject view;
        view.kind = QStringLiteral("view");
        view.name = QStringLiteral("v_users");
        view.definition = QStringLiteral("SELECT id, email FROM users");
        snap.objects.append(view);

        engine.ingestMetadataSnapshot(snap, true);

        DatabaseStorageSnapshot storage;
        storage.profileId = QStringLiteral("p1");
        storage.databaseScope = QStringLiteral("app_db");
        storage.schemaScope = QStringLiteral("public");
        StorageUsageItem item;
        item.database = QStringLiteral("app_db");
        item.schema = QStringLiteral("public");
        item.name = QStringLiteral("users");
        item.totalBytes = 2LL * 1024 * 1024 * 1024;
        item.estimatedRows = 2500000;
        storage.tables.append(item);
        engine.attachStorageSnapshot(storage);

        ComplianceScanReport pii;
        pii.database = QStringLiteral("app_db");
        pii.schema = QStringLiteral("public");
        ComplianceFinding f;
        f.schema = QStringLiteral("public");
        f.table = QStringLiteral("users");
        f.column = QStringLiteral("email");
        f.kind = ComplianceFindingKind::Email;
        f.risk = ComplianceRiskLevel::High;
        f.matchedRows = 42;
        pii.findings.append(f);
        engine.attachComplianceReport(QStringLiteral("p1"), pii);
    }

private slots:
    void inProcessFacadeAndEventBus() {
        QuesailEngine engine;
        QCOMPARE(engine.deploymentMode(), EngineDeploymentMode::InProcess);
        QVERIFY(engine.capabilityCatalog().count() > 0);
        QVERIFY(engine.engineRegistry().count() > 0);

        QVector<EngineEventKind> observed;
        const quint64 subId = engine.subscribeEvents([&observed](const EngineEvent &ev) {
            observed.append(ev.kind);
        });
        QVERIFY(subId > 0);

        populateSampleEngine(engine);

        QCOMPARE(int(observed.size()), 3);
        QCOMPARE(observed.at(0), EngineEventKind::MetadataIngested);
        QCOMPARE(observed.at(1), EngineEventKind::StorageSnapshotAttached);
        QCOMPARE(observed.at(2), EngineEventKind::ComplianceReportAttached);

        // Auto-injects internal SemanticGraph when request.semanticGraph == nullptr.
        ChangePlanRequest req;
        req.profileId = QStringLiteral("p1");
        req.driver = DatabaseKind::PostgreSQL;
        req.database = QStringLiteral("app_db");
        req.schema = QStringLiteral("public");
        req.sql = QStringLiteral("DROP TABLE users;");
        req.permission = AgentPermission::FullAccess;
        req.requireWriteConfirmation = false;

        const ChangePlan plan = engine.verifyChangePlan(req);
        QCOMPARE(plan.verdict, ChangePlanVerdict::NeedsApproval);
        QVERIFY(plan.touchesSensitiveData);
        QVERIFY(plan.largeTableLockRisk);
        QVERIFY(plan.impact.totalAffected() >= 2);
        QCOMPARE(int(observed.size()), 4);
        QCOMPARE(observed.at(3), EngineEventKind::ChangePlanVerified);

        const auto recent = engine.recentEvents(10);
        QCOMPARE(int(recent.size()), 4);
        QVERIFY(recent.at(0).sequence < recent.at(3).sequence);

        engine.unsubscribeEvents(subId);
        engine.publishEvent(EngineEventKind::CapabilityCatalogUpdated, {}, QStringLiteral("updated"));
        QCOMPARE(int(observed.size()), 4);
    }

    void customRpcHandlerExtension() {
        QuesailEngine engine;
        engine.registerRpcHandler(
            QString::fromLatin1(rpc::kMethodDatabaseStorageSnapshot),
            [](const QJsonObject &params, QString *, int *) {
                return QJsonObject{
                    {QStringLiteral("profileId"), params.value(QStringLiteral("profileId")).toString()},
                    {QStringLiteral("totalBytes"), 4096},
                };
            });

        const QJsonObject resp = engine.dispatchJsonRpc(QJsonObject{
            {QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
            {QStringLiteral("id"), 7},
            {QStringLiteral("method"), QString::fromLatin1(rpc::kMethodDatabaseStorageSnapshot)},
            {QStringLiteral("params"), QJsonObject{{QStringLiteral("profileId"), QStringLiteral("p1")}}},
        });
        QCOMPARE(resp.value(QStringLiteral("result")).toObject().value(QStringLiteral("totalBytes")).toInt(), 4096);

        QVERIFY(engine.unregisterRpcHandler(QString::fromLatin1(rpc::kMethodDatabaseStorageSnapshot)));
        const QJsonObject missingResp = engine.dispatchJsonRpc(QJsonObject{
            {QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
            {QStringLiteral("id"), 8},
            {QStringLiteral("method"), QString::fromLatin1(rpc::kMethodDatabaseStorageSnapshot)},
        });
        QCOMPARE(missingResp.value(QStringLiteral("error")).toObject().value(QStringLiteral("code")).toInt(), -32601);
    }

    void inProcessAndDaemonJsonRpcParity() {
        QuesailEngine engine;
        populateSampleEngine(engine);

        QTemporaryDir sockDir(QStringLiteral("/tmp/qe-XXXXXX"));
        QVERIFY(sockDir.isValid());
        const QString sockPath = sockDir.filePath(QStringLiteral("engine.sock"));

        QString startErr;
        QVERIFY2(engine.startDaemon(sockPath, &startErr), qPrintable(startErr));
        QVERIFY(engine.isDaemonRunning());
        QCOMPARE(engine.deploymentMode(), EngineDeploymentMode::Daemon);
        QCOMPARE(engine.daemonSocketPath(), sockPath);

        struct RpcCase {
            QString method;
            QJsonObject params;
        };
        const QVector<RpcCase> cases{
            {QStringLiteral("engine.health"), {}},
            {QStringLiteral("engine.capabilities"), {}},
            {QStringLiteral("engine.engines"), QJsonObject{{QStringLiteral("family"), QStringLiteral("postgres")}}},
            {QStringLiteral("engine.impact"),
             QJsonObject{
                 {QStringLiteral("profileId"), QStringLiteral("p1")},
                 {QStringLiteral("database"), QStringLiteral("app_db")},
                 {QStringLiteral("schema"), QStringLiteral("public")},
                 {QStringLiteral("kind"), QStringLiteral("table")},
                 {QStringLiteral("name"), QStringLiteral("users")},
             }},
            {QStringLiteral("engine.rag_context"),
             QJsonObject{
                 {QStringLiteral("profileId"), QStringLiteral("p1")},
                 {QStringLiteral("driver"), QStringLiteral("postgresql")},
                 {QStringLiteral("database"), QStringLiteral("app_db")},
                 {QStringLiteral("schema"), QStringLiteral("public")},
                 {QStringLiteral("sql"), QStringLiteral("SELECT id, email FROM users")},
             }},
            {QString::fromLatin1(rpc::kMethodColumnLineage),
             QJsonObject{
                 {QStringLiteral("driver"), QStringLiteral("postgresql")},
                 {QStringLiteral("sql"), QStringLiteral("SELECT u.id AS user_id, u.email FROM users u")},
             }},
            {QString::fromLatin1(rpc::kMethodVerifyChangePlan),
             QJsonObject{
                 {QStringLiteral("profileId"), QStringLiteral("p1")},
                 {QStringLiteral("driver"), QStringLiteral("postgresql")},
                 {QStringLiteral("database"), QStringLiteral("app_db")},
                 {QStringLiteral("schema"), QStringLiteral("public")},
                 {QStringLiteral("sql"), QStringLiteral("DROP TABLE users;")},
                 {QStringLiteral("permission"), QStringLiteral("full_access")},
                 {QStringLiteral("requireWriteConfirmation"), false},
             }},
        };

        QVector<QJsonObject> inProcessResults;
        for (int i = 0; i < int(cases.size()); ++i) {
            const auto &c = cases.at(i);
            const QJsonObject r = engine.dispatchJsonRpc(QJsonObject{
                {QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
                {QStringLiteral("id"), 1},
                {QStringLiteral("method"), c.method},
                {QStringLiteral("params"), c.params},
            });
            QVERIFY2(r.contains(QStringLiteral("result")), qPrintable(c.method));
            inProcessResults.append(r.value(QStringLiteral("result")).toObject());
        }

        // Snapshot event count before daemon calls (verify_change_plan appends 1 event).
        QVector<std::optional<QJsonObject>> daemonResponses;
        QVector<QString> daemonErrors;
        daemonResponses.resize(int(cases.size()));
        daemonErrors.resize(int(cases.size()));

        std::atomic<bool> done{false};
        std::thread clientThread([&]() {
            for (int i = 0; i < int(cases.size()); ++i) {
                QString err;
                daemonResponses[i] =
                    QuesailEngine::callDaemonJsonRpc(sockPath, cases.at(i).method, cases.at(i).params, 3000, &err);
                daemonErrors[i] = err;
            }
            done.store(true);
        });

        while (!done.load()) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        }
        clientThread.join();

        for (int i = 0; i < int(cases.size()); ++i) {
            QVERIFY2(daemonResponses.at(i).has_value(),
                     qPrintable(cases.at(i).method + QStringLiteral(": ") + daemonErrors.at(i)));
            const QJsonObject dResult = daemonResponses.at(i)->value(QStringLiteral("result")).toObject();
            const QJsonObject &iResult = inProcessResults.at(i);
            if (cases.at(i).method == QLatin1String("engine.health")) {
                QCOMPARE(dResult.value(QStringLiteral("version")), iResult.value(QStringLiteral("version")));
                QCOMPARE(dResult.value(QStringLiteral("graphNodes")), iResult.value(QStringLiteral("graphNodes")));
                QCOMPARE(dResult.value(QStringLiteral("graphEdges")), iResult.value(QStringLiteral("graphEdges")));
                QCOMPARE(dResult.value(QStringLiteral("capabilityCount")),
                         iResult.value(QStringLiteral("capabilityCount")));
                QCOMPARE(dResult.value(QStringLiteral("daemonRunning")).toBool(), true);
            } else {
                QCOMPARE(dResult, iResult);
            }
        }

        engine.stopDaemon();
        QVERIFY(!engine.isDaemonRunning());
        QCOMPARE(engine.deploymentMode(), EngineDeploymentMode::InProcess);
        const auto tail = engine.recentEvents(1);
        QCOMPARE(int(tail.size()), 1);
        QCOMPARE(tail.at(0).kind, EngineEventKind::DaemonStopped);
    }

    void graphStatsSummarizeAndScriptRpcsWorkEndToEnd() {
        QuesailEngine engine;
        populateSampleEngine(engine);
        CatalogDependencyResult deps;
        CatalogDependencyEdge edge;
        edge.dependent = {QStringLiteral("view"), QStringLiteral("app_db"), QStringLiteral("public"), QStringLiteral("v_users"), {}, {}};
        edge.referenced = {QStringLiteral("table"), QStringLiteral("app_db"), QStringLiteral("public"), QStringLiteral("users"), {}, {}};
        deps.edges.append(edge);
        engine.ingestCatalogDependencies(QStringLiteral("p1"), DatabaseKind::PostgreSQL, deps);

        const QJsonObject ingestResp = engine.dispatchJsonRpc(QJsonObject{
            {QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
            {QStringLiteral("id"), 1},
            {QStringLiteral("method"), QStringLiteral("engine.ingest_script")},
            {QStringLiteral("params"), QJsonObject{
                {QStringLiteral("profileId"), QStringLiteral("p1")},
                {QStringLiteral("driver"), QStringLiteral("postgresql")},
                {QStringLiteral("database"), QStringLiteral("app_db")},
                {QStringLiteral("schema"), QStringLiteral("public")},
                {QStringLiteral("scriptId"), QStringLiteral("tab:s1")},
                {QStringLiteral("sql"), QStringLiteral("SELECT id FROM users")},
            }},
        });
        QVERIFY(ingestResp.value(QStringLiteral("result")).toObject().value(QStringLiteral("ok")).toBool());

        const QJsonObject statsResp = engine.dispatchJsonRpc(QJsonObject{
            {QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
            {QStringLiteral("id"), 2},
            {QStringLiteral("method"), QStringLiteral("engine.graph_stats")},
        });
        const QJsonObject statsObj = statsResp.value(QStringLiteral("result")).toObject();
        QCOMPARE(statsObj.value(QStringLiteral("scriptCount")).toInt(), 1);
        QVERIFY(statsObj.value(QStringLiteral("viewSourceEdgeCount")).toInt() >= 1);

        const QJsonObject sumResp = engine.dispatchJsonRpc(QJsonObject{
            {QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
            {QStringLiteral("id"), 3},
            {QStringLiteral("method"), QStringLiteral("engine.summarize_entity")},
            {QStringLiteral("params"), QJsonObject{
                {QStringLiteral("profileId"), QStringLiteral("p1")},
                {QStringLiteral("database"), QStringLiteral("app_db")},
                {QStringLiteral("schema"), QStringLiteral("public")},
                {QStringLiteral("kind"), QStringLiteral("table")},
                {QStringLiteral("name"), QStringLiteral("users")},
            }},
        });
        const QJsonObject sumObj = sumResp.value(QStringLiteral("result")).toObject();
        QVERIFY(sumObj.value(QStringLiteral("found")).toBool());
        QVERIFY(sumObj.value(QStringLiteral("directDependents")).toArray().size() >= 2);

        const QJsonObject rmResp = engine.dispatchJsonRpc(QJsonObject{
            {QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
            {QStringLiteral("id"), 4},
            {QStringLiteral("method"), QStringLiteral("engine.remove_script")},
            {QStringLiteral("params"), QJsonObject{
                {QStringLiteral("profileId"), QStringLiteral("p1")},
                {QStringLiteral("scriptId"), QStringLiteral("tab:s1")},
            }},
        });
        QVERIFY(rmResp.value(QStringLiteral("result")).toObject().value(QStringLiteral("ok")).toBool());
        QCOMPARE(engine.graphStats().scriptCount, 0);
    }
};

QTEST_MAIN(QuesailEngineTest)
#include "quesail_engine_test.moc"
