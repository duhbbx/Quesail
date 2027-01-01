// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include <QtTest>

#include "quesail/rpc_contract_adapters.hpp"
#include "quesail/rpc_contracts_generated.hpp"

#include <QJsonDocument>

using namespace quesail;
using namespace quesail::rpc;

class RpcContractsTest final : public QObject {
    Q_OBJECT

private slots:
    void methodCatalogAndLanes() {
        const auto methods = allGeneratedRpcMethods();
        QCOMPARE(int(methods.size()), 23);

        QVERIFY(isGeneratedFastLaneMethod(QString::fromLatin1(kMethodVerifyChangePlan)));
        QVERIFY(isGeneratedFastLaneMethod(QString::fromLatin1(kMethodRollbackPlanContract)));
        QVERIFY(isGeneratedFastLaneMethod(QString::fromLatin1(kMethodPolicyCheckContract)));
        QVERIFY(isGeneratedFastLaneMethod(QString::fromLatin1(kMethodGraphStats)));
        QVERIFY(isGeneratedFastLaneMethod(QString::fromLatin1(kMethodSemanticImpact)));
        QVERIFY(isGeneratedFastLaneMethod(QString::fromLatin1(kMethodSummarizeEntity)));
        QVERIFY(isGeneratedFastLaneMethod(QString::fromLatin1(kMethodFormatSqlContract)));
        QVERIFY(isGeneratedFastLaneMethod(QString::fromLatin1(kMethodDiagnoseSqlContract)));
        QVERIFY(isGeneratedFastLaneMethod(QString::fromLatin1(kMethodCompleteSqlContract)));
        QVERIFY(isGeneratedFastLaneMethod(QString::fromLatin1(kMethodSymbolInfoContract)));
        QVERIFY(isGeneratedFastLaneMethod(QString::fromLatin1(kMethodOptimizeSqlContract)));
        QVERIFY(isGeneratedFastLaneMethod(QString::fromLatin1(kMethodConvertSqlContract)));
        QVERIFY(isGeneratedFastLaneMethod(QString::fromLatin1(kMethodColumnLineage)));
        QVERIFY(!isGeneratedFastLaneMethod(QString::fromLatin1(kMethodDatabaseStorageSnapshot)));

        QVERIFY(isGeneratedQueryLaneMethod(QString::fromLatin1(kMethodDatabaseStorageSnapshot)));
        QVERIFY(isGeneratedQueryLaneMethod(QString::fromLatin1(kMethodWorkerListDatabasesContract)));
        QVERIFY(isGeneratedQueryLaneMethod(QString::fromLatin1(kMethodWorkerExplainQueryContract)));
        QVERIFY(isGeneratedFastLaneMethod(QString::fromLatin1(kMethodWorkerListSchemasContract)));
        QVERIFY(isGeneratedFastLaneMethod(QString::fromLatin1(kMethodWorkerListTablesContract)));
        QVERIFY(isGeneratedFastLaneMethod(QString::fromLatin1(kMethodWorkerTableColumnsContract)));
        QVERIFY(findGeneratedRpcMethod(QString::fromLatin1(kMethodWorkerListTablesContract)) != nullptr);
        QVERIFY(findGeneratedRpcMethod(QStringLiteral("worker.unknown")) == nullptr);
        QVERIFY(!isGeneratedQueryLaneMethod(QString::fromLatin1(kMethodVerifyChangePlan)));
        QVERIFY(!isGeneratedQueryLaneMethod(QString::fromLatin1(kMethodRollbackPlanContract)));
        QVERIFY(!isGeneratedQueryLaneMethod(QString::fromLatin1(kMethodPolicyCheckContract)));

        QVERIFY(!isGeneratedFastLaneMethod(QStringLiteral("worker.unknown")));
        QVERIFY(!isGeneratedQueryLaneMethod(QStringLiteral("worker.unknown")));
    }

    void storageSnapshotDtoRoundTrip() {
        DatabaseStorageSnapshot snap;
        snap.profileId = QStringLiteral("p-pg-01");
        snap.profileName = QStringLiteral("Analytics PG");
        snap.driver = DatabaseKind::PostgreSQL;
        snap.databaseScope = QStringLiteral("analytics");
        snap.schemaScope = QStringLiteral("public");
        snap.summaryOnly = false;
        snap.capturedAtMs = 1767146400000LL;
        snap.totalBytes = 1073741824LL;
        snap.dataBytes = 805306368LL;
        snap.indexBytes = 268435456LL;
        snap.freeBytes = 4096LL;
        snap.logBytes = 65536LL;
        snap.maxLimitBytes = 10737418240LL;
        snap.maxUsagePercent = 10.0;
        snap.maxUsageLabel = QStringLiteral("tablespace");
        snap.memoryUsedBytes = 536870912LL;
        snap.memoryLimitBytes = 4294967296LL;
        snap.memoryUsagePercent = 12.5;
        snap.memoryLabel = QStringLiteral("shared_buffers");
        snap.previousCapturedAtMs = 1767142800000LL;
        snap.deltaBytes = 1048576LL;
        snap.deltaPercent = 0.1;
        snap.warnings = QStringList{QStringLiteral("stats approximate")};
        snap.partial = true;

        StorageUsageItem table;
        table.kind = StorageBreakdownKind::Table;
        table.database = QStringLiteral("analytics");
        table.schema = QStringLiteral("public");
        table.name = QStringLiteral("events");
        table.dataBytes = 805306368LL;
        table.indexBytes = 268435456LL;
        table.totalBytes = 1073741824LL;
        table.estimatedRows = 1200000LL;
        table.usagePercent = 100.0;
        table.detail = QStringLiteral("heap");
        snap.tables.append(table);

        StorageUsageItem mem;
        mem.kind = StorageBreakdownKind::Memory;
        mem.name = QStringLiteral("shared_buffers");
        mem.totalBytes = 536870912LL;
        mem.limitBytes = 4294967296LL;
        mem.usagePercent = 12.5;
        snap.memoryItems.append(mem);

        const DatabaseStorageSnapshotResponse dto = toRpcDto(snap);
        const QByteArray wire = QJsonDocument(dto.toJson()).toJson(QJsonDocument::Compact);
        const QJsonObject decodedObj = QJsonDocument::fromJson(wire).object();
        const DatabaseStorageSnapshotResponse decodedDto = DatabaseStorageSnapshotResponse::fromJson(decodedObj);
        const DatabaseStorageSnapshot roundTripped = fromRpcDto(decodedDto);

        QCOMPARE(roundTripped.profileId, snap.profileId);
        QCOMPARE(roundTripped.profileName, snap.profileName);
        QCOMPARE(roundTripped.driver, snap.driver);
        QCOMPARE(roundTripped.databaseScope, snap.databaseScope);
        QCOMPARE(roundTripped.schemaScope, snap.schemaScope);
        QCOMPARE(roundTripped.capturedAtMs, snap.capturedAtMs);
        QCOMPARE(roundTripped.totalBytes, snap.totalBytes);
        QCOMPARE(roundTripped.dataBytes, snap.dataBytes);
        QCOMPARE(roundTripped.indexBytes, snap.indexBytes);
        QCOMPARE(roundTripped.memoryUsedBytes, snap.memoryUsedBytes);
        QCOMPARE(roundTripped.memoryLimitBytes, snap.memoryLimitBytes);
        QCOMPARE(roundTripped.memoryUsagePercent, snap.memoryUsagePercent);
        QCOMPARE(roundTripped.warnings, snap.warnings);
        QCOMPARE(roundTripped.partial, true);
        QCOMPARE(int(roundTripped.tables.size()), 1);
        QCOMPARE(roundTripped.tables.at(0).kind, StorageBreakdownKind::Table);
        QCOMPARE(roundTripped.tables.at(0).name, QStringLiteral("events"));
        QCOMPARE(roundTripped.tables.at(0).estimatedRows, 1200000LL);
        QCOMPARE(int(roundTripped.memoryItems.size()), 1);
        QCOMPARE(roundTripped.memoryItems.at(0).kind, StorageBreakdownKind::Memory);
        QCOMPARE(roundTripped.memoryItems.at(0).name, QStringLiteral("shared_buffers"));
    }

    void changePlanRpcDispatchAndRoundTrip() {
        // 1. ReadOnly valid SELECT -> ready
        VerifyChangePlanRequest selectReq;
        selectReq.profileId = QStringLiteral("p1");
        selectReq.driver = QStringLiteral("postgresql");
        selectReq.database = QStringLiteral("app_db");
        selectReq.schema = QStringLiteral("public");
        selectReq.sql = QStringLiteral("SELECT 1;");
        selectReq.permission = QStringLiteral("read_only");

        const QJsonObject selectJson = dispatchVerifyChangePlanJsonRpc(selectReq.toJson());
        const VerifyChangePlanResponse selectResp = VerifyChangePlanResponse::fromJson(selectJson);
        QCOMPARE(selectResp.verdict, QStringLiteral("ready"));
        QVERIFY(selectResp.compilerPassed);
        QVERIFY(selectResp.policyAllowed);
        QCOMPARE(selectResp.errorCount, 0);

        // 2. ReadOnly DELETE -> blocked by policy
        VerifyChangePlanRequest deleteReq = selectReq;
        deleteReq.sql = QStringLiteral("DELETE FROM users WHERE id = 1;");
        const VerifyChangePlanResponse deleteResp =
            VerifyChangePlanResponse::fromJson(dispatchVerifyChangePlanJsonRpc(deleteReq.toJson()));
        QCOMPARE(deleteResp.verdict, QStringLiteral("blocked"));
        QVERIFY(!deleteResp.policyAllowed);
        QVERIFY(deleteResp.errorCount >= 1);

        // 3. Syntax error -> blocked by compiler
        VerifyChangePlanRequest badSqlReq = selectReq;
        badSqlReq.permission = QStringLiteral("full_access");
        badSqlReq.sql = QStringLiteral("SELECT FROM WHERE;");
        const VerifyChangePlanResponse badSqlResp =
            VerifyChangePlanResponse::fromJson(dispatchVerifyChangePlanJsonRpc(badSqlReq.toJson()));
        QCOMPARE(badSqlResp.verdict, QStringLiteral("blocked"));
        QVERIFY(!badSqlResp.compilerPassed);

        // 4. Reversible CREATE TABLE -> needs_approval + rollback SQL round-trip
        VerifyChangePlanRequest createReq = selectReq;
        createReq.permission = QStringLiteral("full_access");
        createReq.requireWriteConfirmation = false;
        createReq.sql = QStringLiteral("CREATE TABLE audit_events (id INT);");
        const QJsonObject createWire = dispatchVerifyChangePlanJsonRpc(createReq.toJson());
        const VerifyChangePlanResponse createResp = VerifyChangePlanResponse::fromJson(createWire);
        QCOMPARE(createResp.verdict, QStringLiteral("needs_approval"));
        QVERIFY(createResp.compilerPassed);
        QVERIFY(createResp.policyAllowed);
        QVERIFY(createResp.rollbackReversible);
        QVERIFY(createResp.rollbackSql.contains(QStringLiteral("DROP TABLE IF EXISTS audit_events"),
                                                Qt::CaseInsensitive));
    }

    void sqlSafetyRpcDispatchAndRoundTrip() {
        RollbackPlanRequest rbReq;
        rbReq.driver = QStringLiteral("postgresql");
        rbReq.schema = QStringLiteral("public");
        rbReq.sql = QStringLiteral("DELETE FROM orders WHERE id = 42;");

        QString err;
        const QJsonObject rbJson = dispatchRollbackPlanJsonRpc(rbReq.toJson(), nullptr, &err);
        QVERIFY(err.isEmpty());
        const RollbackPlanResponse rbResp = RollbackPlanResponse::fromJson(rbJson);
        QVERIFY(rbResp.supported);
        QVERIFY(rbResp.targetTable.contains(QStringLiteral("orders"), Qt::CaseInsensitive));

        // Invalid driver returns error
        RollbackPlanRequest badRb = rbReq;
        badRb.driver = QStringLiteral("unknown_driver_xyz");
        err.clear();
        dispatchRollbackPlanJsonRpc(badRb.toJson(), nullptr, &err);
        QVERIFY(!err.isEmpty());

        // Policy check
        PolicyCheckRequest polReq;
        polReq.driver = QStringLiteral("postgresql");
        polReq.environment = QStringLiteral("production");
        polReq.sql = QStringLiteral("DROP TABLE orders;");
        err.clear();
        const QJsonObject polJson = dispatchPolicyCheckJsonRpc(polReq.toJson(), nullptr, &err);
        QVERIFY(err.isEmpty());
        const PolicyCheckResponse polResp = PolicyCheckResponse::fromJson(polJson);
        QVERIFY(!polResp.allowed);
        QVERIFY(!polResp.violations.isEmpty());
    }

    void queryCatalogDtoRoundTrip() {
        WorkerCatalogTableEntry entry;
        entry.name = QStringLiteral("orders");
        entry.kind = QStringLiteral("table");
        entry.comment = QStringLiteral("customer orders");
        entry.estimatedRows = 42000LL;

        WorkerListTablesResponse tablesResp;
        tablesResp.tables.append(entry);
        tablesResp.truncated = false;

        const QByteArray wire = QJsonDocument(tablesResp.toJson()).toJson(QJsonDocument::Compact);
        const WorkerListTablesResponse decoded =
            WorkerListTablesResponse::fromJson(QJsonDocument::fromJson(wire).object());
        QCOMPARE(int(decoded.tables.size()), 1);
        QCOMPARE(decoded.tables.at(0).name, QStringLiteral("orders"));
        QCOMPARE(decoded.tables.at(0).kind, QStringLiteral("table"));
        QCOMPARE(decoded.tables.at(0).estimatedRows, 42000LL);
        QCOMPARE(decoded.truncated, false);

        WorkerExplainQueryRequest expReq;
        expReq.driver = QStringLiteral("postgresql");
        expReq.sql = QStringLiteral("SELECT * FROM orders WHERE id = 1;");
        expReq.analyze = false;
        const WorkerExplainQueryRequest decodedExp =
            WorkerExplainQueryRequest::fromJson(expReq.toJson());
        QCOMPARE(decodedExp.driver, QStringLiteral("postgresql"));
        QCOMPARE(decodedExp.sql, expReq.sql);
        QCOMPARE(decodedExp.analyze, false);
    }
};

QTEST_MAIN(RpcContractsTest)
#include "rpc_contracts_test.moc"
