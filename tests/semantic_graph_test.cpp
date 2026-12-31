// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include <QtTest>

#include "quesail/database_storage_usage.hpp"
#include "quesail/metadata_cache.hpp"
#include "quesail/semantic_graph.hpp"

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
};

QTEST_MAIN(SemanticGraphTest)
#include "semantic_graph_test.moc"
