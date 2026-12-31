// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include <QtTest>

#include "quesail/ai_agent.hpp"
#include "quesail/change_plan.hpp"
#include "quesail/database_storage_usage.hpp"
#include "quesail/metadata_cache.hpp"
#include "quesail/pii_compliance_scanner.hpp"

using namespace quesail;

class ChangePlanPipelineTest final : public QObject {
    Q_OBJECT

private:
    static void populateSampleGraph(SemanticGraph &graph) {
        MetadataSnapshot snap;
        snap.key = QStringLiteral("cp:p1");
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

        graph.ingestMetadataSnapshot(snap);
        graph.ingestSnapshotViewLineage(snap);
        graph.ingestSqlScript(QStringLiteral("p1"), DatabaseKind::PostgreSQL,
                              QStringLiteral("app_db"), QStringLiteral("public"),
                              QStringLiteral("report.sql"),
                              QStringLiteral("SELECT id FROM users"));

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
        graph.attachStorageSnapshot(storage);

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
        graph.attachComplianceReport(QStringLiteral("p1"), pii);
    }

private slots:
    void readOnlyValidSqlIsReadyWithoutRepair() {
        ChangePlanRequest req;
        req.profileId = QStringLiteral("p1");
        req.driver = DatabaseKind::PostgreSQL;
        req.database = QStringLiteral("app_db");
        req.schema = QStringLiteral("public");
        req.sql = QStringLiteral("SELECT id, email FROM users WHERE id = 1");
        req.permission = AgentPermission::ReadOnly;

        const ChangePlanRepairResult res = verifyAndRepairChangePlan(req, {}, 2);
        QCOMPARE(res.repairAttempts, 0);
        QVERIFY(!res.repaired);
        QVERIFY(res.finalPlan.compilerPassed);
        QVERIFY(res.finalPlan.semanticPassed);
        QVERIFY(res.finalPlan.policyAllowed);
        QCOMPARE(res.finalPlan.riskTier, CapabilityRiskTier::ReadOnly);
        QCOMPARE(res.finalPlan.verdict, ChangePlanVerdict::Ready);
        QVERIFY(res.finalPlan.rollbackReversible);
    }

    void syntaxErrorTriggersSelfCorrectionLoopAndSucceeds() {
        ChangePlanRequest req;
        req.profileId = QStringLiteral("p1");
        req.driver = DatabaseKind::PostgreSQL;
        req.database = QStringLiteral("app_db");
        req.schema = QStringLiteral("public");
        req.sql = QStringLiteral("SELEC id FROM users");
        req.permission = AgentPermission::ReadOnly;

        const ChangePlanRepairResult res = verifyAndRepairChangePlan(
            req,
            [](const ChangePlan &failed, int attempt) -> std::optional<QString> {
                if (attempt == 1 && !failed.compilerPassed)
                    return QStringLiteral("SELECT id FROM users");
                return std::nullopt;
            },
            2);

        QCOMPARE(res.repairAttempts, 1);
        QVERIFY(res.repaired);
        QCOMPARE(int(res.history.size()), 2);
        QVERIFY(!res.history.at(0).compilerPassed);
        QVERIFY(res.finalPlan.compilerPassed);
        QCOMPARE(res.finalPlan.verdict, ChangePlanVerdict::Ready);
    }

    void missingEntityInSemanticGraphTriggersRepairAndPolicyStillEnforced() {
        SemanticGraph graph;
        populateSampleGraph(graph);
        ChangePlanRequest req;
        req.profileId = QStringLiteral("p1");
        req.driver = DatabaseKind::PostgreSQL;
        req.database = QStringLiteral("app_db");
        req.schema = QStringLiteral("public");
        req.sql = QStringLiteral("DELETE FROM nonexistent_tbl WHERE id = 1");
        req.permission = AgentPermission::DataWrite;
        req.isProduction = true;
        req.requireWriteConfirmation = false;
        req.semanticGraph = &graph;
        req.verifyObjectsExistInGraph = true;

        const ChangePlanRepairResult res = verifyAndRepairChangePlan(
            req,
            [](const ChangePlan &failed, int attempt) -> std::optional<QString> {
                if (attempt == 1 && !failed.semanticPassed)
                    return QStringLiteral("DELETE FROM users WHERE id = 1");
                return std::nullopt;
            },
            2);

        QCOMPARE(res.repairAttempts, 1);
        QVERIFY(res.repaired);
        QVERIFY(res.finalPlan.semanticPassed);
        // Policy/approval on production must never be bypassed by repair loop.
        QVERIFY(res.finalPlan.policyAllowed);
        QVERIFY(res.finalPlan.requiresApproval);
        QCOMPARE(res.finalPlan.verdict, ChangePlanVerdict::NeedsApproval);
    }

    void dropTableCapturesImpactPiiLargeTableLockAndIrreversibleRollback() {
        SemanticGraph graph;
        populateSampleGraph(graph);
        ChangePlanRequest req;
        req.profileId = QStringLiteral("p1");
        req.driver = DatabaseKind::PostgreSQL;
        req.database = QStringLiteral("app_db");
        req.schema = QStringLiteral("public");
        req.sql = QStringLiteral("DROP TABLE users");
        req.permission = AgentPermission::DataWrite;
        req.semanticGraph = &graph;
        req.verifyObjectsExistInGraph = true;

        const ChangePlan blocked = verifyChangePlan(req);
        QCOMPARE(blocked.riskTier, CapabilityRiskTier::Destructive);
        QVERIFY(blocked.touchesSensitiveData);
        QCOMPARE(blocked.highestPiiRisk, GovernanceSensitivity::High);
        QVERIFY(blocked.largeTableLockRisk);
        QVERIFY(!blocked.rollbackReversible);
        QVERIFY(blocked.impact.totalAffected() >= 3);
        QVERIFY(!blocked.policyAllowed);
        QCOMPARE(blocked.verdict, ChangePlanVerdict::Blocked);

        req.permission = AgentPermission::FullAccess;
        const ChangePlan full = verifyChangePlan(req);
        QVERIFY(full.policyAllowed);
        QVERIFY(full.requiresApproval);
        QCOMPARE(full.verdict, ChangePlanVerdict::NeedsApproval);

        const QJsonObject json = full.toJson();
        QCOMPARE(json.value(QStringLiteral("verdict")).toString(), QStringLiteral("needs_approval"));
        QVERIFY(json.value(QStringLiteral("impact")).toObject().value(QStringLiteral("totalAffected")).toInt() >= 3);
        QVERIFY(json.value(QStringLiteral("safety")).toObject().value(QStringLiteral("touchesSensitiveData")).toBool());
        QVERIFY(!json.value(QStringLiteral("rollback")).toObject().value(QStringLiteral("reversible")).toBool());
    }

    void createTableAndAlterAddColumnGenerateDeterministicRollbackSql() {
        ChangePlanRequest createReq;
        createReq.driver = DatabaseKind::PostgreSQL;
        createReq.sql = QStringLiteral("CREATE TABLE audit_events (id INT)");
        createReq.permission = AgentPermission::FullAccess;
        const ChangePlan createPlan = verifyChangePlan(createReq);
        QVERIFY(createPlan.rollbackReversible);
        QVERIFY(createPlan.rollbackSql.contains(QStringLiteral("DROP TABLE IF EXISTS audit_events;")));

        ChangePlanRequest alterReq;
        alterReq.driver = DatabaseKind::PostgreSQL;
        alterReq.sql = QStringLiteral("ALTER TABLE users ADD COLUMN nickname TEXT");
        alterReq.permission = AgentPermission::FullAccess;
        const ChangePlan alterPlan = verifyChangePlan(alterReq);
        QVERIFY(alterPlan.rollbackReversible);
        QVERIFY(alterPlan.rollbackSql.contains(QStringLiteral("ALTER TABLE users DROP COLUMN nickname;")));
    }

    void aiAgentChangePlanToolVerifiesSafetyImpactAndRollback() {
        SemanticGraph graph;
        populateSampleGraph(graph);

        AgentScope scope;
        scope.connection = QStringLiteral("p1");
        scope.database = QStringLiteral("app_db");
        scope.schema = QStringLiteral("public");

        ConnectionProfile runtime;
        runtime.id = QStringLiteral("p1");
        runtime.driver = DatabaseKind::PostgreSQL;

        // Empty SQL rejected
        const auto bad = runAgentChangePlanTool(scope, QJsonObject{{QStringLiteral("sql"), QStringLiteral("   ")}},
                                                &runtime, &graph, false);
        QVERIFY(!bad);
        QCOMPARE(bad.code, QStringLiteral("INVALID_ARGUMENTS"));

        // Destructive DDL surfaces impact, PII, large-table lock, and rollback status
        const auto drop = runAgentChangePlanTool(scope,
                                                 QJsonObject{{QStringLiteral("sql"), QStringLiteral("DROP TABLE users")}},
                                                 &runtime, &graph, false);
        QVERIFY(drop);
        QCOMPARE(drop.data.value(QStringLiteral("verdict")).toString(), QStringLiteral("needs_approval"));
        QVERIFY(drop.data.value(QStringLiteral("safety")).toObject().value(QStringLiteral("touchesSensitiveData")).toBool());
        QVERIFY(drop.data.value(QStringLiteral("safety")).toObject().value(QStringLiteral("largeTableLockRisk")).toBool());
        QVERIFY(drop.data.value(QStringLiteral("impact")).toObject().value(QStringLiteral("totalAffected")).toInt() >= 3);

        // Production destructive DDL requires explicit approval (never silently Ready)
        const auto prodDrop = runAgentChangePlanTool(scope,
                                                     QJsonObject{{QStringLiteral("sql"), QStringLiteral("DROP TABLE users")}},
                                                     &runtime, &graph, true);
        QVERIFY(prodDrop);
        QVERIFY(prodDrop.data.value(QStringLiteral("verdict")).toString() != QStringLiteral("ready"));

        // Syntax error blocked
        const auto syntaxErr = runAgentChangePlanTool(scope,
                                                      QJsonObject{{QStringLiteral("sql"), QStringLiteral("SELECT FROM WHERE;")}},
                                                      &runtime, &graph, false);
        QVERIFY(syntaxErr);
        QCOMPARE(syntaxErr.data.value(QStringLiteral("verdict")).toString(), QStringLiteral("blocked"));
        QVERIFY(!syntaxErr.data.value(QStringLiteral("compilerPassed")).toBool());

        // Safe SELECT ready
        const auto safe = runAgentChangePlanTool(scope,
                                                 QJsonObject{{QStringLiteral("sql"), QStringLiteral("SELECT 1;")}},
                                                 &runtime, &graph, false);
        QVERIFY(safe);
        QCOMPARE(safe.data.value(QStringLiteral("verdict")).toString(), QStringLiteral("ready"));
    }

    void preflightAgentSqlExecutionBlocksSyntaxAndMissingGraphTable() {
        SemanticGraph graph;
        populateSampleGraph(graph);

        AgentScope scope;
        scope.connection = QStringLiteral("p1");
        scope.database = QStringLiteral("app_db");
        scope.schema = QStringLiteral("public");
        ConnectionProfile runtime;
        runtime.id = QStringLiteral("p1");
        runtime.driver = DatabaseKind::PostgreSQL;

        // Syntax error rejected before DB dispatch
        const auto syntaxReject = preflightAgentSqlExecution(
            scope, QStringLiteral("SELECT FROM WHERE;"), &runtime, &graph, false);
        QVERIFY(syntaxReject.has_value());
        QCOMPARE(syntaxReject->code, QStringLiteral("SQL_PREFLIGHT_REJECTED"));
        QVERIFY(!syntaxReject->message.isEmpty());

        // Missing entity in SemanticGraph rejected before DB dispatch
        const auto missingReject = preflightAgentSqlExecution(
            scope, QStringLiteral("SELECT id FROM no_such_table;"), &runtime, &graph, false);
        QVERIFY(missingReject.has_value());
        QCOMPARE(missingReject->code, QStringLiteral("SQL_PREFLIGHT_REJECTED"));

        // Valid query referencing existing table passes through
        const auto ok = preflightAgentSqlExecution(
            scope, QStringLiteral("SELECT id FROM users;"), &runtime, &graph, false);
        QVERIFY(!ok.has_value());
    }
};

QTEST_MAIN(ChangePlanPipelineTest)
#include "change_plan_pipeline_test.moc"
