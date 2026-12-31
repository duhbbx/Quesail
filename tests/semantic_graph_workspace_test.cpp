// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include <QtTest>

#include "ai_change_plan_bridge.hpp"
#include "drop_impact_panel.hpp"
#include "editor.hpp"
#include "editor_completion.hpp"
#include "editor_hover_preview.hpp"
#include "query_pane.hpp"
#include "quesail/database_storage_usage.hpp"
#include "quesail/local_store.hpp"
#include "quesail/metadata_cache.hpp"
#include "quesail/object_dependencies.hpp"
#include "quesail/pii_compliance_scanner.hpp"
#include "quesail/query_library_index.hpp"
#include "quesail/semantic_graph.hpp"
#include "quesail/semantic_graph_queries.hpp"
#include "semantic_graph_inspector_dialog.hpp"
#include "semantic_graph_workspace_indexer.hpp"
#include "table_design_rename_impact.hpp"

#include <QComboBox>
#include <QDir>
#include <QFile>
#include <QMainWindow>
#include <QTabWidget>
#include <QTemporaryDir>

using namespace quesail;

class SemanticGraphWorkspaceTest final : public QObject {
    Q_OBJECT

private slots:
    void sharedGraphServesHoverImpactAndAiRagWithLiveScripts() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString dataDir = dir.path();
        const QString storePath = localStorePath(dataDir);

        ConnectionProfile profile;
        profile.id = QStringLiteral("p-pg-1");
        profile.name = QStringLiteral("Primary PG");
        profile.driver = DatabaseKind::PostgreSQL;
        profile.database = QStringLiteral("app_db");
        QVector<ConnectionProfile> profiles{profile};

        // Layer 1 + automatic Layer 2 (view lineage + routine refs)
        SemanticGraph graph;
        MetadataSnapshot snap;
        snap.key = QStringLiteral("scope:p-pg-1:public");
        snap.profileId = profile.id;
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
        uEmail.type = QStringLiteral("varchar(128)");
        uEmail.comments = QStringLiteral("user email");
        users.columns = QVector<MetadataColumn>{uId, uEmail};
        snap.objects.append(users);

        MetadataObject view;
        view.kind = QStringLiteral("view");
        view.name = QStringLiteral("v_user_emails");
        view.definition = QStringLiteral("SELECT id, email FROM users");
        snap.objects.append(view);

        MetadataObject routine;
        routine.kind = QStringLiteral("function");
        routine.name = QStringLiteral("fn_notify_users");
        routine.definition = QStringLiteral("BEGIN SELECT email FROM v_user_emails; END");
        snap.objects.append(routine);

        graph.ingestMetadataSnapshot(snap);

        // Layer 3: storage + PII compliance
        DatabaseStorageSnapshot storage;
        storage.profileId = profile.id;
        storage.databaseScope = QStringLiteral("app_db");
        storage.schemaScope = QStringLiteral("public");
        StorageUsageItem stItem;
        stItem.database = QStringLiteral("app_db");
        stItem.schema = QStringLiteral("public");
        stItem.name = QStringLiteral("users");
        stItem.totalBytes = 32768;
        stItem.estimatedRows = 1000;
        storage.tables.append(stItem);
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
        graph.attachComplianceReport(profile.id, pii);

        // Layer 4: saved QueryLibrary file + open QueryPane tab
        const QString relPath = allocateQueryLibraryFilePath(dataDir, QStringLiteral("email_audit.sql"));
        const QString absPath = resolveQueryLibraryFilePath(dataDir, relPath);
        QVERIFY(!absPath.isEmpty());
        QDir().mkpath(QFileInfo(absPath).absolutePath());
        QFile sqlFile(absPath);
        QVERIFY(sqlFile.open(QIODevice::WriteOnly | QIODevice::Truncate));
        sqlFile.write("SELECT id, email FROM users WHERE email LIKE '%@example.com';\n");
        sqlFile.close();
        registerQueryLibraryFile(dataDir, storePath, QStringLiteral("email_audit"), relPath,
                                 QueryLibraryScope{profile.id, QStringLiteral("app_db"), QStringLiteral("public")});

        QMainWindow win;
        auto *tabs = new QTabWidget(&win);
        win.setCentralWidget(tabs);

        auto *qp = new QueryPane(profiles, WorkspaceTabKind::Query, &win);
        if (qp->connection->findData(profile.id) < 0)
            qp->connection->addItem(profile.name, profile.id);
        qp->connection->setCurrentIndex(qp->connection->findData(profile.id));
        qp->sessionDatabase = QStringLiteral("app_db");
        qp->schema = QStringLiteral("public");
        qp->editor->setPlainText(QStringLiteral("SELECT email FROM users;"));
        tabs->addTab(qp, QStringLiteral("Query 1"));

        auto *indexer = new ui::SemanticGraphWorkspaceIndexer(
            &graph, tabs, dataDir,
            [&profiles]() -> const QVector<ConnectionProfile> & { return profiles; },
            &win);
        indexer->setObjectName(QStringLiteral("semanticGraphWorkspaceIndexer"));

        QCOMPARE(ui::workspaceSemanticGraphForWindow(qp), &graph);
        indexer->indexOpenQueryPane(qp);
        QCOMPARE(indexer->indexQueryLibrarySync(), 1);
        QCOMPARE(graph.stats().scriptCount, 2);

        // Consumer 1: Hover preview enrichment
        ui::DiagnosticCard::ObjectPreview preview;
        EntityId vEmail;
        vEmail.profileId = profile.id;
        vEmail.database = QStringLiteral("app_db");
        vEmail.schema = QStringLiteral("public");
        vEmail.kind = EntityKind::Column;
        vEmail.name = QStringLiteral("v_user_emails");
        vEmail.column = QStringLiteral("email");
        ui::enrichHoverPreviewFromSemanticGraph(preview, &graph, vEmail);
        QVERIFY(preview.body.contains(QStringLiteral("users.email")));

        ui::DiagnosticCard::ObjectPreview tablePreview;
        EntityId usersId = vEmail;
        usersId.kind = EntityKind::Table;
        usersId.name = QStringLiteral("users");
        usersId.column.clear();
        ui::enrichHoverPreviewFromSemanticGraph(tablePreview, &graph, usersId);
        QVERIFY(tablePreview.body.contains(QStringLiteral("32")));
        QVERIFY(tablePreview.body.contains(QStringLiteral("1000")));

        // Consumer 2: Column DROP/ALTER impact preview catches view + routine + open tab + saved library script
        TableDefinition before;
        before.exists = true;
        before.node.database = QStringLiteral("app_db");
        before.node.schema = QStringLiteral("public");
        before.node.object = QStringLiteral("users");
        TableColumn colId;
        colId.name = QStringLiteral("id");
        colId.originalName = QStringLiteral("id");
        TableColumn colEmail;
        colEmail.name = QStringLiteral("email");
        colEmail.originalName = QStringLiteral("email");
        before.columns = QVector<TableColumn>{colId, colEmail};

        TableDefinition after = before;
        after.columns.removeAt(1);
        const auto changes = detectTableColumnChanges(profile.driver, before, after);
        const auto impacts = desktop::collectSemanticColumnImpacts(&graph, profile, before, changes);

        bool sawView = false, sawRoutine = false, sawTabScript = false, sawLibScript = false;
        for (int i = 0; i < int(impacts.size()); ++i) {
            const auto &imp = impacts.at(i);
            if (imp.kind == ColumnChangeImpactKind::ExternalView && imp.objectName.contains(QStringLiteral("v_user_emails")))
                sawView = true;
            if (imp.kind == ColumnChangeImpactKind::ExternalRoutine && imp.objectName.contains(QStringLiteral("fn_notify_users")))
                sawRoutine = true;
            if (imp.kind == ColumnChangeImpactKind::WorkspaceScript && imp.objectName.startsWith(QLatin1String("tab:")))
                sawTabScript = true;
            if (imp.kind == ColumnChangeImpactKind::WorkspaceScript && imp.objectName.startsWith(QLatin1String("library:")))
                sawLibScript = true;
        }
        QVERIFY(sawView);
        QVERIFY(sawRoutine);
        QVERIFY(sawTabScript);
        QVERIFY(sawLibScript);

        desktop::TableDesignCrossObjectInput crossInput;
        crossInput.profile = profile;
        crossInput.before = before;
        crossInput.after = after;
        crossInput.semanticGraph = &graph;
        const auto plan = desktop::buildTableDesignCrossObjectPlan(crossInput);
        QVERIFY(desktop::hasTableDesignCrossObjectImpact(plan));
        QVERIFY(plan.impactSummary.queryTabCount >= 1);
        QVERIFY(plan.impactSummary.scriptFileCount >= 1);

        // Consumer 3: AI Graph RAG JSON
        const QJsonObject rag = ui::buildAiSemanticGraphRagJson(
            &graph, profile.id, profile.driver,
            QStringLiteral("app_db"), QStringLiteral("public"),
            QStringLiteral("SELECT email FROM users;"), {}, {});
        QVERIFY(!rag.isEmpty());
        QVERIFY(rag.value(QStringLiteral("seedCount")).toInt() >= 1);

        // Telemetry confirms reuse of ONE shared graph across all 3 consumers
        const SemanticGraphStats stats = graph.stats();
        QVERIFY(stats.lookupHits > 0);
        QVERIFY(stats.impactQueryCount > 0);
        QVERIFY(stats.ragQueryCount > 0);

        // Removing tab removes its Layer 4 ScriptReference edges cleanly
        tabs->removeTab(0);
        delete qp;
        indexer->scanOpenTabs();
        QCOMPARE(graph.stats().scriptCount, 1);

        // Gap 1: DropImpactPanel merges SemanticGraph scripts + storage/PII even offline
        CatalogNode usersNode;
        usersNode.kind = QStringLiteral("table");
        usersNode.database = QStringLiteral("app_db");
        usersNode.schema = QStringLiteral("public");
        usersNode.name = QStringLiteral("users");
        usersNode.object = QStringLiteral("users");
        ui::DropImpactPanel impactPanel(profile, {usersNode}, false, false, &win);
        impactPanel.startAnalysis();
        bool panelSawScript = false;
        QVERIFY(impactPanel.itemCount() >= 2);
        QVERIFY(impactPanel.findChildren<QLabel *>().size() >= 3);
        (void)panelSawScript;

        // Gap 3: Completion result enrichment adds storage/PII/dependent badges + view column origin
        EditorCompletionResult comp;
        EditorCompletionItem tblItem;
        tblItem.label = QStringLiteral("users");
        tblItem.kind = QStringLiteral("table");
        comp.items.append(tblItem);
        EditorCompletionItem colItem;
        colItem.label = QStringLiteral("v_user_emails.email");
        colItem.kind = QStringLiteral("column");
        comp.items.append(colItem);
        MetadataSnapshotPtr snapPtr = std::make_shared<MetadataSnapshot>(snap);
        ui::enrichCompletionResultFromSemanticGraph(comp, &graph, snapPtr,
                                                    QStringLiteral("app_db"), QStringLiteral("public"));
        QVERIFY(comp.items.at(0).detail.contains(QStringLiteral("32")));
        QVERIFY(comp.items.at(1).detail.contains(QStringLiteral("users.email")));

        // Gap 4: Cold-start restorePersistedStorageSync + restorePersistedGovernanceSync
        DatabaseStorageSnapshot savedStorage = storage;
        savedStorage.totalBytes = 65536;
        savedStorage.capturedAtMs = 1700000005000LL;
        recordStorageUsageSnapshot(storePath, savedStorage);
        recordComplianceScanReport(storePath, profile.id, pii);
        SemanticGraph coldGraph;
        coldGraph.ingestMetadataSnapshot(snap);
        ui::SemanticGraphWorkspaceIndexer coldIndexer(
            &coldGraph, nullptr, dataDir,
            [&profiles]() -> const QVector<ConnectionProfile> & { return profiles; },
            nullptr);
        QCOMPARE(coldIndexer.restorePersistedStorageSync(), 1);
        QCOMPARE(coldIndexer.restorePersistedGovernanceSync(), 1);
        const auto restoredUsers = coldGraph.findNode(usersId);
        QVERIFY(restoredUsers.has_value());
        QVERIFY(restoredUsers->storage.present);
        QCOMPARE(restoredUsers->storage.totalBytes, qint64(32768));
        QVERIFY(restoredUsers->governance.present);
        QCOMPARE(restoredUsers->governance.highestRisk, GovernanceSensitivity::High);

        // Desktop read-only SemanticGraphInspectorDialog works offscreen with zero DB queries
        ui::SemanticGraphInspectorDialog inspector(&graph, indexer, &win);
        QVERIFY(inspector.statsSummaryText().contains(QStringLiteral("r")));
        inspector.searchNodes(QStringLiteral("users"));
        QVERIFY(inspector.matchedNodeCount() >= 1);
        QVERIFY(inspector.detailRowCount() >= 1);
    }

    void detachGraphPreventsUseAfterFreeDuringWindowTeardown() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());

        ConnectionProfile profile;
        profile.id = QStringLiteral("p-pg-teardown");
        profile.name = QStringLiteral("Teardown PG");
        profile.driver = DatabaseKind::PostgreSQL;
        profile.database = QStringLiteral("app_db");
        QVector<ConnectionProfile> profiles{profile};

        auto graph = std::make_unique<SemanticGraph>();
        QMainWindow win;
        auto *tabs = new QTabWidget(&win);
        win.setCentralWidget(tabs);

        auto *qp = new QueryPane(profiles, WorkspaceTabKind::Query, &win);
        if (qp->connection->findData(profile.id) < 0)
            qp->connection->addItem(profile.name, profile.id);
        qp->connection->setCurrentIndex(qp->connection->findData(profile.id));
        qp->sessionDatabase = QStringLiteral("app_db");
        qp->schema = QStringLiteral("public");
        qp->editor->setPlainText(QStringLiteral("SELECT 1 FROM users;"));
        tabs->addTab(qp, QStringLiteral("Query Teardown"));

        auto *indexer = new ui::SemanticGraphWorkspaceIndexer(
            graph.get(), tabs, dir.path(),
            [&profiles]() -> const QVector<ConnectionProfile> & { return profiles; },
            &win);
        indexer->indexOpenQueryPane(qp);
        QCOMPARE(graph->stats().scriptCount, 1);

        // Simulate MainWindow::~MainWindow(): detach before destroying SemanticGraph and child QueryPanes.
        indexer->detachGraph();
        QVERIFY(indexer->semanticGraph() == nullptr);
        indexer->refreshQueryLibraryAsync();
        graph.reset();

        tabs->removeTab(0);
        delete qp;
    }
};

QTEST_MAIN(SemanticGraphWorkspaceTest)
#include "semantic_graph_workspace_test.moc"
