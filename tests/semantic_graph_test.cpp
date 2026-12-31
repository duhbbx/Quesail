// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include <QtTest>

#include "quesail/database_storage_usage.hpp"
#include "quesail/metadata_cache.hpp"
#include "quesail/object_dependencies.hpp"
#include "quesail/pii_compliance_scanner.hpp"
#include "quesail/semantic_graph.hpp"
#include "quesail/semantic_graph_queries.hpp"
#include <QJsonArray>

using namespace quesail;

class SemanticGraphTest final : public QObject {
    Q_OBJECT

private:
    static EntityId tableId(const QString &profileId,
                            const QString &db,
                            const QString &schema,
                            const QString &name) {
        EntityId id;
        id.profileId = profileId;
        id.database = db;
        id.schema = schema;
        id.kind = EntityKind::Table;
        id.name = name;
        return id;
    }

    static MetadataSnapshot makeSampleSnapshot(const QString &profileId,
                                               const QString &key,
                                               bool includeOrders) {
        MetadataSnapshot snap;
        snap.key = key;
        snap.profileId = profileId;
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
        uId.comments = QStringLiteral("user id");
        setMetadataColumnNullability(uId, true, true);
        MetadataColumn uEmail;
        uEmail.name = QStringLiteral("email");
        uEmail.type = QStringLiteral("text");
        setMetadataColumnNullability(uEmail, false, true);
        users.columns = QVector<MetadataColumn>{uId, uEmail};
        snap.objects.append(users);

        if (includeOrders) {
            MetadataObject orders;
            orders.kind = QStringLiteral("table");
            orders.name = QStringLiteral("orders");
            orders.primaryKey = QStringList{QStringLiteral("id")};
            MetadataColumn oId;
            oId.name = QStringLiteral("id");
            oId.type = QStringLiteral("bigint");
            MetadataColumn oUserId;
            oUserId.name = QStringLiteral("user_id");
            oUserId.type = QStringLiteral("bigint");
            orders.columns = QVector<MetadataColumn>{oId, oUserId};

            MetadataForeignKey fk;
            fk.name = QStringLiteral("fk_orders_user");
            fk.columns = QStringList{QStringLiteral("user_id")};
            fk.refTable = QStringLiteral("users");
            fk.refColumns = QStringList{QStringLiteral("id")};
            orders.foreignKeys = QVector<MetadataForeignKey>{fk};
            snap.objects.append(orders);
        }

        MetadataObject view;
        view.kind = QStringLiteral("view");
        view.name = QStringLiteral("v_active_orders");
        snap.objects.append(view);
        return snap;
    }

private slots:
    void canonicalKeyNormalizationAndEquality() {
        EntityId upper = tableId(QStringLiteral("ProfA"), QStringLiteral("App_DB"), QStringLiteral("Public"), QStringLiteral("Orders"));
        EntityId lower = tableId(QStringLiteral("ProfA"), QStringLiteral("app_db"), QStringLiteral("public"), QStringLiteral("orders"));
        EntityId otherProf = tableId(QStringLiteral("profa"), QStringLiteral("app_db"), QStringLiteral("public"), QStringLiteral("orders"));

        QVERIFY(upper.isValid());
        QCOMPARE(upper, lower);
        QCOMPARE(upper.canonicalKey(), lower.canonicalKey());
        QVERIFY(upper != otherProf);

        EntityId col = lower;
        col.kind = EntityKind::Column;
        col.column = QStringLiteral("User_ID");
        QVERIFY(col.isValid());
        QVERIFY(col != lower);

        QCOMPARE(entityKindFromMetadataString(QStringLiteral("table")), EntityKind::Table);
        QCOMPARE(entityKindFromMetadataString(QStringLiteral("materializedView")), EntityKind::MaterializedView);
        QCOMPARE(entityKindFromMetadataString(QStringLiteral("procedure")), EntityKind::Routine);
        QCOMPARE(entityKindFromMetadataString(QStringLiteral("function")), EntityKind::Routine);
        QCOMPARE(entityKindFromMetadataString(QStringLiteral("unknown_kind")), EntityKind::Unknown);
    }

    void ingestMetadataSnapshotCreatesNodesColumnsAndForeignKeys() {
        SemanticGraph graph;
        const quint64 rev0 = graph.revision();
        const MetadataSnapshot snap = makeSampleSnapshot(QStringLiteral("p1"), QStringLiteral("scope:p1:public"), true);
        const quint64 rev1 = graph.ingestMetadataSnapshot(snap);
        QVERIFY(rev1 > rev0);

        const EntityId users = tableId(QStringLiteral("p1"), QStringLiteral("app_db"), QStringLiteral("public"), QStringLiteral("users"));
        const EntityId orders = tableId(QStringLiteral("p1"), QStringLiteral("app_db"), QStringLiteral("public"), QStringLiteral("orders"));
        QVERIFY(graph.findNode(users).has_value());
        QVERIFY(graph.findNode(orders).has_value());

        const auto userCols = graph.findColumns(users);
        QCOMPARE(int(userCols.size()), 2);
        QCOMPARE(userCols.at(0).id.column, QStringLiteral("id"));
        QVERIFY(userCols.at(0).isPrimaryKey);
        QVERIFY(!userCols.at(0).nullable);
        QCOMPARE(userCols.at(0).comment, QStringLiteral("user id"));
        QVERIFY(!userCols.at(1).isPrimaryKey);
        QVERIFY(userCols.at(1).nullable);

        const auto outFk = graph.outgoingEdges(orders, SemanticEdgeKind::ForeignKey);
        QCOMPARE(int(outFk.size()), 1);
        QCOMPARE(outFk.at(0).toKey, users.canonicalKey());
        QCOMPARE(outFk.at(0).label, QStringLiteral("fk_orders_user"));

        EntityId ordersUserCol = orders;
        ordersUserCol.kind = EntityKind::Column;
        ordersUserCol.column = QStringLiteral("user_id");
        const auto colFk = graph.outgoingEdges(ordersUserCol, SemanticEdgeKind::ForeignKey);
        QCOMPARE(int(colFk.size()), 1);
        QCOMPARE(colFk.at(0).label, QStringLiteral("fk_orders_user"));
    }

    void refreshScopeReplacesDroppedObjectsAndPreservesStorageAspect() {
        SemanticGraph graph;
        graph.ingestMetadataSnapshot(makeSampleSnapshot(QStringLiteral("p1"), QStringLiteral("scope:p1:public"), true));
        graph.ingestMetadataSnapshot(makeSampleSnapshot(QStringLiteral("p2"), QStringLiteral("scope:p2:public"), true));

        DatabaseStorageSnapshot storage;
        storage.profileId = QStringLiteral("p1");
        storage.databaseScope = QStringLiteral("app_db");
        storage.schemaScope = QStringLiteral("public");
        storage.capturedAtMs = 1700000000000LL;
        StorageUsageItem item;
        item.kind = StorageBreakdownKind::Table;
        item.database = QStringLiteral("app_db");
        item.schema = QStringLiteral("public");
        item.name = QStringLiteral("users");
        item.totalBytes = 4096;
        item.dataBytes = 3072;
        item.indexBytes = 1024;
        item.estimatedRows = 120;
        storage.tables.append(item);
        graph.attachStorageSnapshot(storage);

        const EntityId p1Users = tableId(QStringLiteral("p1"), QStringLiteral("app_db"), QStringLiteral("public"), QStringLiteral("users"));
        const EntityId p1Orders = tableId(QStringLiteral("p1"), QStringLiteral("app_db"), QStringLiteral("public"), QStringLiteral("orders"));
        const EntityId p2Orders = tableId(QStringLiteral("p2"), QStringLiteral("app_db"), QStringLiteral("public"), QStringLiteral("orders"));

        QVERIFY(graph.findNode(p1Users)->storage.present);
        QCOMPARE(graph.findNode(p1Users)->storage.totalBytes, qint64(4096));

        // Re-ingest p1 without orders.
        graph.ingestMetadataSnapshot(makeSampleSnapshot(QStringLiteral("p1"), QStringLiteral("scope:p1:public"), false));
        QVERIFY(!graph.findNode(p1Orders).has_value());
        QVERIFY(graph.outgoingEdges(p1Orders).isEmpty());
        QVERIFY(graph.findNode(p1Users).has_value());
        QVERIFY(graph.findNode(p1Users)->storage.present);
        QCOMPARE(graph.findNode(p1Users)->storage.estimatedRows, qint64(120));
        // p2 untouched.
        QVERIFY(graph.findNode(p2Orders).has_value());
    }

    void impactSubgraphMultiHopAndBounds() {
        SemanticGraph graph;
        const EntityId users = tableId(QStringLiteral("p1"), QStringLiteral("app_db"), QStringLiteral("public"), QStringLiteral("users"));
        const EntityId orders = tableId(QStringLiteral("p1"), QStringLiteral("app_db"), QStringLiteral("public"), QStringLiteral("orders"));

        EntityId view;
        view.profileId = QStringLiteral("p1");
        view.database = QStringLiteral("app_db");
        view.schema = QStringLiteral("public");
        view.kind = EntityKind::View;
        view.name = QStringLiteral("v_order_summary");

        EntityId routine;
        routine.profileId = QStringLiteral("p1");
        routine.database = QStringLiteral("app_db");
        routine.schema = QStringLiteral("public");
        routine.kind = EntityKind::Routine;
        routine.name = QStringLiteral("sp_billing");

        EntityId script;
        script.profileId = QStringLiteral("p1");
        script.database = QStringLiteral("app_db");
        script.kind = EntityKind::Script;
        script.name = QStringLiteral("daily_report.sql");

        graph.addEdge(orders, users, SemanticEdgeKind::ForeignKey, QStringLiteral("fk_orders_user"));
        graph.addEdge(view, orders, SemanticEdgeKind::ViewSource);
        graph.addEdge(routine, view, SemanticEdgeKind::RoutineReference);
        graph.addEdge(script, view, SemanticEdgeKind::ScriptReference);

        const ImpactSubgraph depth1 = graph.collectImpactSubgraph(users, 1, 32);
        QVERIFY(!depth1.truncated);
        QCOMPARE(int(depth1.nodes.size()), 2);

        const ImpactSubgraph depth3 = graph.collectImpactSubgraph(users, 3, 32);
        QVERIFY(!depth3.truncated);
        QCOMPARE(int(depth3.nodes.size()), 5);
        QCOMPARE(int(depth3.edges.size()), 4);

        const ImpactSubgraph bounded = graph.collectImpactSubgraph(users, 5, 2);
        QVERIFY(bounded.truncated);
        QCOMPARE(int(bounded.nodes.size()), 2);
    }

    void evictProfileRemovesOnlyTargetProfile() {
        SemanticGraph graph;
        graph.ingestMetadataSnapshot(makeSampleSnapshot(QStringLiteral("p1"), QStringLiteral("scope:p1:public"), true));
        graph.ingestMetadataSnapshot(makeSampleSnapshot(QStringLiteral("p2"), QStringLiteral("scope:p2:public"), true));
        const int beforeNodes = graph.nodeCount();
        const quint64 revBefore = graph.revision();
        const quint64 revAfter = graph.evictProfile(QStringLiteral("p1"));
        QVERIFY(revAfter > revBefore);
        QCOMPARE(graph.nodeCount(), beforeNodes / 2);
        QVERIFY(graph.searchByName(QStringLiteral("p1"), {}).isEmpty());
        QVERIFY(!graph.searchByName(QStringLiteral("p2"), {}).isEmpty());
    }

    void ingestCatalogDependenciesBuildsMultiKindEdges() {
        SemanticGraph graph;
        CatalogDependencyResult deps;

        CatalogDependencyEdge e1;
        e1.dependent = {QStringLiteral("view"), QStringLiteral("app_db"), QStringLiteral("public"), QStringLiteral("v_orders"), {}, {}};
        e1.referenced = {QStringLiteral("table"), QStringLiteral("app_db"), QStringLiteral("public"), QStringLiteral("orders"), {}, {}};
        deps.edges.append(e1);

        CatalogDependencyEdge e2;
        e2.dependent = {QStringLiteral("function"), QStringLiteral("app_db"), QStringLiteral("public"), QStringLiteral("fn_total"), {}, {}};
        e2.referenced = {QStringLiteral("view"), QStringLiteral("app_db"), QStringLiteral("public"), QStringLiteral("v_orders"), {}, {}};
        deps.edges.append(e2);

        CatalogDependencyEdge e3;
        e3.dependent = {QStringLiteral("table"), QStringLiteral("app_db"), QStringLiteral("public"), QStringLiteral("audit_log"), {}, {}};
        e3.referenced = {QStringLiteral("table"), QStringLiteral("app_db"), QStringLiteral("public"), QStringLiteral("orders"), {}, {}};
        deps.edges.append(e3);

        graph.ingestCatalogDependencies(QStringLiteral("p1"), DatabaseKind::PostgreSQL, deps, QStringLiteral("deps:p1:public"));

        const EntityId orders = tableId(QStringLiteral("p1"), QStringLiteral("app_db"), QStringLiteral("public"), QStringLiteral("orders"));
        EntityId vOrders = orders;
        vOrders.kind = EntityKind::View;
        vOrders.name = QStringLiteral("v_orders");
        EntityId fnTotal = orders;
        fnTotal.kind = EntityKind::Routine;
        fnTotal.name = QStringLiteral("fn_total");

        QCOMPARE(int(graph.outgoingEdges(vOrders, SemanticEdgeKind::ViewSource).size()), 1);
        QCOMPARE(int(graph.outgoingEdges(fnTotal, SemanticEdgeKind::RoutineReference).size()), 1);
        QCOMPARE(int(graph.incomingEdges(orders, SemanticEdgeKind::ObjectReference).size()), 1);

        // Re-ingest same scope with only e1; e2 and e3 edges must disappear.
        CatalogDependencyResult updated;
        updated.edges.append(e1);
        graph.ingestCatalogDependencies(QStringLiteral("p1"), DatabaseKind::PostgreSQL, updated, QStringLiteral("deps:p1:public"));
        QCOMPARE(int(graph.outgoingEdges(vOrders, SemanticEdgeKind::ViewSource).size()), 1);
        QCOMPARE(int(graph.outgoingEdges(fnTotal, SemanticEdgeKind::RoutineReference).size()), 0);
        QCOMPARE(int(graph.incomingEdges(orders, SemanticEdgeKind::ObjectReference).size()), 0);
    }

    void viewLineageTracesMultiHopViewOnViewToBaseColumn() {
        SemanticGraph graph;
        MetadataSnapshot snap = makeSampleSnapshot(QStringLiteral("p1"), QStringLiteral("scope:p1:public"), false);
        MetadataObject v1;
        v1.kind = QStringLiteral("view");
        v1.name = QStringLiteral("v_active_users");
        v1.definition = QStringLiteral("SELECT id AS uid, email FROM users");
        snap.objects.append(v1);

        MetadataObject v2;
        v2.kind = QStringLiteral("view");
        v2.name = QStringLiteral("v_report_users");
        v2.definition = QStringLiteral("SELECT uid AS report_uid, email FROM v_active_users");
        snap.objects.append(v2);

        graph.ingestMetadataSnapshot(snap);
        graph.ingestSnapshotViewLineage(snap);

        EntityId reportUid;
        reportUid.profileId = QStringLiteral("p1");
        reportUid.database = QStringLiteral("app_db");
        reportUid.schema = QStringLiteral("public");
        reportUid.kind = EntityKind::Column;
        reportUid.name = QStringLiteral("v_report_users");
        reportUid.column = QStringLiteral("report_uid");

        const QVector<EntityId> origins = graph.traceViewColumnOrigins(reportUid, 4);
        QCOMPARE(int(origins.size()), 1);
        QCOMPARE(origins.at(0).kind, EntityKind::Column);
        QCOMPARE(origins.at(0).name, QStringLiteral("users"));
        QCOMPARE(origins.at(0).column, QStringLiteral("id"));

        const EntityId users = tableId(QStringLiteral("p1"), QStringLiteral("app_db"), QStringLiteral("public"), QStringLiteral("users"));
        const ImpactSubgraph impact = graph.collectImpactSubgraph(users, 3, 32);
        QSet<QString> names;
        for (int i = 0; i < int(impact.nodes.size()); ++i)
            names.insert(impact.nodes.at(i).id.name);
        QVERIFY(names.contains(QStringLiteral("v_active_users")));
        QVERIFY(names.contains(QStringLiteral("v_report_users")));
    }

    void complianceReportAttachesGovernanceAndSurvivesMetadataRefresh() {
        SemanticGraph graph;
        graph.ingestMetadataSnapshot(makeSampleSnapshot(QStringLiteral("p1"), QStringLiteral("scope:p1:public"), true));

        ComplianceScanReport report;
        report.database = QStringLiteral("app_db");
        report.schema = QStringLiteral("public");
        report.generatedAtIso = QStringLiteral("2026-12-31T00:00:00Z");

        ComplianceFinding phone;
        phone.schema = QStringLiteral("public");
        phone.table = QStringLiteral("users");
        phone.column = QStringLiteral("phone");
        phone.kind = ComplianceFindingKind::ChinaMobilePhone;
        phone.risk = ComplianceRiskLevel::High;
        phone.matchedRows = 12;
        report.findings.append(phone);

        ComplianceFinding email;
        email.schema = QStringLiteral("public");
        email.table = QStringLiteral("users");
        email.column = QStringLiteral("email");
        email.kind = ComplianceFindingKind::Email;
        email.risk = ComplianceRiskLevel::Medium;
        email.matchedRows = 30;
        report.findings.append(email);

        graph.attachComplianceReport(QStringLiteral("p1"), report);

        const EntityId users = tableId(QStringLiteral("p1"), QStringLiteral("app_db"), QStringLiteral("public"), QStringLiteral("users"));
        EntityId emailCol = users;
        emailCol.kind = EntityKind::Column;
        emailCol.column = QStringLiteral("email");

        const auto usersNode = graph.findNode(users);
        QVERIFY(usersNode.has_value());
        QVERIFY(usersNode->governance.present);
        QCOMPARE(usersNode->governance.highestRisk, GovernanceSensitivity::High);
        QCOMPARE(int(usersNode->governance.findingKinds.size()), 2);
        QCOMPARE(usersNode->governance.matchedRows, qint64(42));

        const auto emailNode = graph.findNode(emailCol);
        QVERIFY(emailNode.has_value());
        QCOMPARE(emailNode->governance.highestRisk, GovernanceSensitivity::Medium);

        // Refresh metadata for p1; governance must survive on both table and column.
        graph.ingestMetadataSnapshot(makeSampleSnapshot(QStringLiteral("p1"), QStringLiteral("scope:p1:public"), false));
        const auto refreshedUsers = graph.findNode(users);
        QVERIFY(refreshedUsers.has_value());
        QVERIFY(refreshedUsers->governance.present);
        QCOMPARE(refreshedUsers->governance.highestRisk, GovernanceSensitivity::High);
        const auto refreshedEmail = graph.findNode(emailCol);
        QVERIFY(refreshedEmail.has_value());
        QCOMPARE(refreshedEmail->governance.highestRisk, GovernanceSensitivity::Medium);
    }

    void sqlScriptIndexingReplacesStaleRefsAndFeedsImpact() {
        SemanticGraph graph;
        graph.ingestMetadataSnapshot(makeSampleSnapshot(QStringLiteral("p1"), QStringLiteral("scope:p1:public"), true));

        const EntityId users = tableId(QStringLiteral("p1"), QStringLiteral("app_db"), QStringLiteral("public"), QStringLiteral("users"));
        const EntityId orders = tableId(QStringLiteral("p1"), QStringLiteral("app_db"), QStringLiteral("public"), QStringLiteral("orders"));

        graph.ingestSqlScript(QStringLiteral("p1"), DatabaseKind::PostgreSQL,
                              QStringLiteral("app_db"), QStringLiteral("public"),
                              QStringLiteral("daily_report.sql"),
                              QStringLiteral("SELECT u.id, o.id FROM users u JOIN orders o ON o.user_id = u.id"));

        EntityId scriptId;
        scriptId.profileId = QStringLiteral("p1");
        scriptId.database = QStringLiteral("app_db");
        scriptId.kind = EntityKind::Script;
        scriptId.name = QStringLiteral("daily_report.sql");

        // 2 relation edges (users, orders) + 3 column edges (users.id, orders.id, orders.user_id).
        QCOMPARE(int(graph.outgoingEdges(scriptId, SemanticEdgeKind::ScriptReference).size()), 5);
        const ImpactSubgraph impact = graph.collectImpactSubgraph(users, 2, 32);
        bool sawScript = false;
        for (int i = 0; i < int(impact.nodes.size()); ++i)
            sawScript |= (impact.nodes.at(i).id.kind == EntityKind::Script && impact.nodes.at(i).id.name == QStringLiteral("daily_report.sql"));
        QVERIFY(sawScript);

        // Re-index same script touching only users.
        graph.ingestSqlScript(QStringLiteral("p1"), DatabaseKind::PostgreSQL,
                              QStringLiteral("app_db"), QStringLiteral("public"),
                              QStringLiteral("daily_report.sql"),
                              QStringLiteral("SELECT id FROM users"));
        // 1 relation edge (users) + 1 column edge (users.id).
        QCOMPARE(int(graph.outgoingEdges(scriptId, SemanticEdgeKind::ScriptReference).size()), 2);
        QCOMPARE(int(graph.incomingEdges(orders, SemanticEdgeKind::ScriptReference).size()), 0);

        // Remove script cleanly.
        graph.removeSqlScript(QStringLiteral("p1"), QStringLiteral("daily_report.sql"));
        QVERIFY(!graph.findNode(scriptId).has_value());
        QCOMPARE(int(graph.incomingEdges(users, SemanticEdgeKind::ScriptReference).size()), 0);
    }

    void summarizeEntityAggregatesUpstreamAndDependents() {
        SemanticGraph graph;
        const EntityId users = tableId(QStringLiteral("p1"), QStringLiteral("app_db"), QStringLiteral("public"), QStringLiteral("users"));
        const EntityId orders = tableId(QStringLiteral("p1"), QStringLiteral("app_db"), QStringLiteral("public"), QStringLiteral("orders"));
        EntityId view = users;
        view.kind = EntityKind::View;
        view.name = QStringLiteral("v_orders");

        graph.addEdge(orders, users, SemanticEdgeKind::ForeignKey, QStringLiteral("fk_orders_user"));
        graph.addEdge(view, orders, SemanticEdgeKind::ViewSource);

        const EntitySemanticSummary summary = graph.summarizeEntity(orders);
        QVERIFY(summary.node.has_value());
        QCOMPARE(summary.graphRevision, graph.revision());
        QCOMPARE(int(summary.upstreamSources.size()), 1);
        QCOMPARE(summary.upstreamSources.at(0).toKey, users.canonicalKey());
        QCOMPARE(int(summary.directDependents.size()), 1);
        QCOMPARE(summary.directDependents.at(0).fromKey, view.canonicalKey());
    }

    void semanticDropImpactCountsForeignKeysViewsRoutinesAndScripts() {
        SemanticGraph graph;
        graph.ingestMetadataSnapshot(makeSampleSnapshot(QStringLiteral("p1"), QStringLiteral("scope:p1:public"), true));

        const EntityId users = tableId(QStringLiteral("p1"), QStringLiteral("app_db"), QStringLiteral("public"), QStringLiteral("users"));
        const EntityId orders = tableId(QStringLiteral("p1"), QStringLiteral("app_db"), QStringLiteral("public"), QStringLiteral("orders"));

        EntityId view = users;
        view.kind = EntityKind::View;
        view.name = QStringLiteral("v_order_summary");
        EntityId routine = users;
        routine.kind = EntityKind::Routine;
        routine.name = QStringLiteral("fn_user_metrics");

        graph.addEdge(view, orders, SemanticEdgeKind::ViewSource);
        graph.addEdge(routine, view, SemanticEdgeKind::RoutineReference);
        graph.ingestSqlScript(QStringLiteral("p1"), DatabaseKind::PostgreSQL,
                              QStringLiteral("app_db"), QStringLiteral("public"),
                              QStringLiteral("report.sql"),
                              QStringLiteral("SELECT * FROM v_order_summary"));

        const SemanticImpactReport report = computeSemanticDropImpact(graph, users, 4, 32);
        QVERIFY(!report.truncated);
        QCOMPARE(report.graphRevision, graph.revision());
        QVERIFY(report.foreignKeyCount >= 1);
        QVERIFY(report.viewCount >= 1);
        QVERIFY(report.routineCount >= 1);
        QVERIFY(report.scriptCount >= 1);
        QVERIFY(report.totalAffected() >= 4);
        // Sorted by depth ascending.
        for (int i = 1; i < int(report.affected.size()); ++i)
            QVERIFY(report.affected.at(i - 1).depth <= report.affected.at(i).depth);
    }

    void semanticRagContextBuildsBidirectionalSubgraphJson() {
        SemanticGraph graph;
        graph.ingestMetadataSnapshot(makeSampleSnapshot(QStringLiteral("p1"), QStringLiteral("scope:p1:public"), true));

        DatabaseStorageSnapshot storage;
        storage.profileId = QStringLiteral("p1");
        storage.databaseScope = QStringLiteral("app_db");
        storage.schemaScope = QStringLiteral("public");
        StorageUsageItem st;
        st.database = QStringLiteral("app_db");
        st.schema = QStringLiteral("public");
        st.name = QStringLiteral("users");
        st.totalBytes = 8192;
        st.estimatedRows = 500;
        storage.tables.append(st);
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
        f.matchedRows = 10;
        pii.findings.append(f);
        graph.attachComplianceReport(QStringLiteral("p1"), pii);

        const SemanticRagContext rag = buildSemanticRagContextForSql(
            graph, QStringLiteral("p1"), DatabaseKind::PostgreSQL,
            QStringLiteral("app_db"), QStringLiteral("public"),
            QStringLiteral("SELECT id FROM orders"), 1, 16);
        QVERIFY(!rag.truncated);
        QCOMPARE(int(rag.seedEntities.size()), 1);
        QCOMPARE(rag.seedEntities.at(0).name, QStringLiteral("orders"));
        // 1-hop outgoing FK expands to users.
        QVERIFY(int(rag.contextNodes.size()) >= 2);
        QVERIFY(int(rag.contextEdges.size()) >= 1);

        const QJsonObject json = rag.toJson(graph);
        QCOMPARE(json.value(QStringLiteral("seedCount")).toInt(), 1);
        const QJsonArray nodes = json.value(QStringLiteral("nodes")).toArray();
        bool foundUsersRich = false;
        for (int i = 0; i < int(nodes.size()); ++i) {
            const QJsonObject n = nodes.at(i).toObject();
            if (n.value(QStringLiteral("name")).toString() == QStringLiteral("users")) {
                foundUsersRich = n.contains(QStringLiteral("storage")) &&
                                 n.contains(QStringLiteral("governance")) &&
                                 n.contains(QStringLiteral("columns"));
            }
        }
        QVERIFY(foundUsersRich);

        const SemanticRagContext capped = buildSemanticRagContextForSql(
            graph, QStringLiteral("p1"), DatabaseKind::PostgreSQL,
            QStringLiteral("app_db"), QStringLiteral("public"),
            QStringLiteral("SELECT id FROM orders"), 2, 1);
        QVERIFY(capped.truncated);
        QCOMPARE(int(capped.contextNodes.size()), 1);
    }

    void ingestMetadataSnapshotAutoExtractsViewLineageAndRoutineRefs() {
        SemanticGraph graph;
        MetadataSnapshot snap = makeSampleSnapshot(QStringLiteral("p1"), QStringLiteral("scope:p1:auto"), true);

        MetadataObject v1;
        v1.kind = QStringLiteral("view");
        v1.name = QStringLiteral("v_user_emails");
        v1.definition = QStringLiteral("SELECT id AS uid, email FROM users");
        snap.objects.append(v1);

        MetadataObject fn;
        fn.kind = QStringLiteral("function");
        fn.name = QStringLiteral("fn_audit_users");
        fn.definition = QStringLiteral("BEGIN SELECT uid FROM v_user_emails; END");
        snap.objects.append(fn);

        graph.ingestMetadataSnapshot(snap);

        EntityId vEmail;
        vEmail.profileId = QStringLiteral("p1");
        vEmail.database = QStringLiteral("app_db");
        vEmail.schema = QStringLiteral("public");
        vEmail.kind = EntityKind::Column;
        vEmail.name = QStringLiteral("v_user_emails");
        vEmail.column = QStringLiteral("email");
        const QVector<EntityId> origins = graph.traceViewColumnOrigins(vEmail, 4);
        QCOMPARE(int(origins.size()), 1);
        QCOMPARE(origins.at(0).name, QStringLiteral("users"));
        QCOMPARE(origins.at(0).column, QStringLiteral("email"));

        EntityId fnId;
        fnId.profileId = QStringLiteral("p1");
        fnId.database = QStringLiteral("app_db");
        fnId.schema = QStringLiteral("public");
        fnId.kind = EntityKind::Routine;
        fnId.name = QStringLiteral("fn_audit_users");
        const auto routineRefs = graph.outgoingEdges(fnId, SemanticEdgeKind::RoutineReference);
        QCOMPARE(int(routineRefs.size()), 1);
    }

    void columnDropImpactPropagatesThroughViewsRoutinesAndColumnAwareScripts() {
        SemanticGraph graph;
        MetadataSnapshot snap = makeSampleSnapshot(QStringLiteral("p1"), QStringLiteral("scope:p1:col"), false);
        MetadataObject v1;
        v1.kind = QStringLiteral("view");
        v1.name = QStringLiteral("v_active_users");
        v1.definition = QStringLiteral("SELECT id AS uid, email FROM users");
        snap.objects.append(v1);
        MetadataObject v2;
        v2.kind = QStringLiteral("view");
        v2.name = QStringLiteral("v_report_users");
        v2.definition = QStringLiteral("SELECT uid, email FROM v_active_users");
        snap.objects.append(v2);
        graph.ingestMetadataSnapshot(snap);

        EntityId v2Id;
        v2Id.profileId = QStringLiteral("p1");
        v2Id.database = QStringLiteral("app_db");
        v2Id.schema = QStringLiteral("public");
        v2Id.kind = EntityKind::View;
        v2Id.name = QStringLiteral("v_report_users");
        EntityId fnId = v2Id;
        fnId.kind = EntityKind::Routine;
        fnId.name = QStringLiteral("fn_export_report");
        graph.addEdge(fnId, v2Id, SemanticEdgeKind::RoutineReference);

        DatabaseStorageSnapshot st;
        st.profileId = QStringLiteral("p1");
        st.databaseScope = QStringLiteral("app_db");
        st.schemaScope = QStringLiteral("public");
        StorageUsageItem item;
        item.database = QStringLiteral("app_db");
        item.schema = QStringLiteral("public");
        item.name = QStringLiteral("users");
        item.totalBytes = 16384;
        item.estimatedRows = 250;
        st.tables.append(item);
        graph.attachStorageSnapshot(st);

        ComplianceScanReport pii;
        pii.database = QStringLiteral("app_db");
        pii.schema = QStringLiteral("public");
        ComplianceFinding f;
        f.schema = QStringLiteral("public");
        f.table = QStringLiteral("users");
        f.column = QStringLiteral("email");
        f.kind = ComplianceFindingKind::Email;
        f.risk = ComplianceRiskLevel::High;
        f.matchedRows = 15;
        pii.findings.append(f);
        graph.attachComplianceReport(QStringLiteral("p1"), pii);

        graph.ingestSqlScript(QStringLiteral("p1"), DatabaseKind::PostgreSQL,
                              QStringLiteral("app_db"), QStringLiteral("public"),
                              QStringLiteral("email_blast.sql"),
                              QStringLiteral("SELECT email FROM users WHERE email IS NOT NULL"));
        graph.ingestSqlScript(QStringLiteral("p1"), DatabaseKind::PostgreSQL,
                              QStringLiteral("app_db"), QStringLiteral("public"),
                              QStringLiteral("id_only.sql"),
                              QStringLiteral("SELECT id FROM users"));

        EntityId emailCol = tableId(QStringLiteral("p1"), QStringLiteral("app_db"), QStringLiteral("public"), QStringLiteral("users"));
        emailCol.kind = EntityKind::Column;
        emailCol.column = QStringLiteral("email");

        const SemanticImpactReport report = computeSemanticDropImpact(graph, emailCol, 4, 64);
        QVERIFY(report.targetStorage.present);
        QCOMPARE(report.targetStorage.totalBytes, qint64(16384));
        QVERIFY(report.targetGovernance.present);
        QCOMPARE(report.targetGovernance.highestRisk, GovernanceSensitivity::High);
        QCOMPARE(report.viewCount, 2);
        QCOMPARE(report.routineCount, 1);
        QCOMPARE(report.scriptCount, 1);

        QSet<QString> names;
        for (int i = 0; i < int(report.affected.size()); ++i)
            names.insert(report.affected.at(i).entity.name);
        QVERIFY(names.contains(QStringLiteral("v_active_users")));
        QVERIFY(names.contains(QStringLiteral("v_report_users")));
        QVERIFY(names.contains(QStringLiteral("fn_export_report")));
        QVERIFY(names.contains(QStringLiteral("email_blast.sql")));
        QVERIFY(!names.contains(QStringLiteral("id_only.sql")));

        const QStringList scripts = graph.listScripts(QStringLiteral("p1"));
        QCOMPARE(int(scripts.size()), 2);

        const SemanticGraphStats stStats = graph.stats();
        QVERIFY(stStats.tableCount >= 1);
        QVERIFY(stStats.viewCount >= 2);
        QVERIFY(stStats.scriptCount == 2);
        QVERIFY(stStats.scriptEdgeCount >= 4);
        QVERIFY(stStats.storageCoveredNodes >= 1);
        QVERIFY(stStats.governanceCoveredNodes >= 2);
        QVERIFY(stStats.lookupCount > 0);
        QVERIFY(stStats.lookupHits > 0);
        QVERIFY(stStats.impactQueryCount == 1);

        const quint64 revBeforeEvict = graph.revision();
        QVERIFY(graph.evictScope(QStringLiteral("scope:p1:col")) > revBeforeEvict);
    }

    void databaseStorageNodesAndOnDemandObjectDefinitionIngestion() {
        SemanticGraph graph;
        DatabaseStorageSnapshot snap;
        snap.profileId = QStringLiteral("p1");
        snap.driver = DatabaseKind::PostgreSQL;
        snap.databaseScope = QStringLiteral("analytics_db");
        snap.summaryOnly = true;
        snap.totalBytes = 1024 * 1024;
        snap.dataBytes = 768 * 1024;
        snap.indexBytes = 256 * 1024;
        snap.capturedAtMs = 1700000000000LL;
        graph.attachStorageSnapshot(snap);

        EntityId dbId;
        dbId.profileId = QStringLiteral("p1");
        dbId.database = QStringLiteral("analytics_db");
        dbId.kind = EntityKind::Database;
        dbId.name = QStringLiteral("analytics_db");
        const auto dbNode = graph.findNode(dbId);
        QVERIFY(dbNode.has_value());
        QVERIFY(dbNode->storage.present);
        QCOMPARE(dbNode->storage.totalBytes, qint64(1024 * 1024));

        // On-demand definition ingestion populates both View column lineage and Routine references.
        graph.ingestObjectDefinition(QStringLiteral("p1"), DatabaseKind::PostgreSQL,
                                     QStringLiteral("analytics_db"), QStringLiteral("public"),
                                     EntityKind::View, QStringLiteral("v_metrics"),
                                     QStringLiteral("SELECT id, email FROM users"));
        graph.ingestObjectDefinition(QStringLiteral("p1"), DatabaseKind::PostgreSQL,
                                     QStringLiteral("analytics_db"), QStringLiteral("public"),
                                     EntityKind::Routine, QStringLiteral("fn_refresh_metrics"),
                                     QStringLiteral("BEGIN SELECT email FROM v_metrics; END"));

        EntityId vCol;
        vCol.profileId = QStringLiteral("p1");
        vCol.database = QStringLiteral("analytics_db");
        vCol.schema = QStringLiteral("public");
        vCol.kind = EntityKind::Column;
        vCol.name = QStringLiteral("v_metrics");
        vCol.column = QStringLiteral("email");
        const auto origins = graph.traceViewColumnOrigins(vCol, 4);
        QCOMPARE(int(origins.size()), 1);
        QCOMPARE(origins.at(0).name, QStringLiteral("users"));

        EntityId fnId = vCol;
        fnId.kind = EntityKind::Routine;
        fnId.name = QStringLiteral("fn_refresh_metrics");
        fnId.column.clear();
        QCOMPARE(int(graph.outgoingEdges(fnId, SemanticEdgeKind::RoutineReference).size()), 1);
    }
};

QTEST_MAIN(SemanticGraphTest)
#include "semantic_graph_test.moc"
