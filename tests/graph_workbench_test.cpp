#include "graph_workbench_pane.hpp"
#include "components.hpp"
#include "editor.hpp"
#include "quesail/graph_workbench.hpp"
#include "quesail/query_service.hpp"
#include "quesail/ui_theme.hpp"

#include <QApplication>
#include <QClipboard>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMouseEvent>
#include <QPainter>
#include <QSignalSpy>
#include <QTabWidget>
#include <QTableWidget>
#include <QTest>
#include <QToolButton>
#include <QWheelEvent>
#include <QXmlStreamReader>
#include <cmath>

namespace {

quesail::ConnectionProfile makeNeo4jProfile() {
    quesail::ConnectionProfile p;
    p.id = QStringLiteral("neo4j-test-1");
    p.name = QStringLiteral("Local Neo4j");
    p.driver = quesail::DatabaseKind::Neo4j;
    p.host = QStringLiteral("127.0.0.1");
    p.port = 7687;
    p.database = QStringLiteral("neo4j");
    return p;
}

quesail::ConnectionProfile makeNebulaProfile() {
    quesail::ConnectionProfile p;
    p.id = QStringLiteral("nebula-test-1");
    p.name = QStringLiteral("Local NebulaGraph");
    p.driver = quesail::DatabaseKind::NebulaGraph;
    p.host = QStringLiteral("127.0.0.1");
    p.port = 9669;
    p.database = QStringLiteral("basketballplayer");
    return p;
}

QString jsonStr(const QJsonObject &obj) {
    return QString::fromUtf8(QJsonDocument(obj).toJson(QJsonDocument::Compact));
}

quesail::QueryResult makeSampleNeo4jResult() {
    quesail::QueryResult res;
    res.columns = {QStringLiteral("n"), QStringLiteral("r"), QStringLiteral("m")};
    res.columnTypes = {QStringLiteral("NODE"), QStringLiteral("RELATIONSHIP"), QStringLiteral("NODE")};

    const QJsonObject alice{
        {"kind", "node"},
        {"id", "4:db:1"},
        {"labels", QJsonArray{"Person"}},
        {"properties", QJsonObject{{"name", "Alice"}, {"role", "Engineer"}}}
    };
    const QJsonObject bob{
        {"kind", "node"},
        {"id", "4:db:2"},
        {"labels", QJsonArray{"Person"}},
        {"properties", QJsonObject{{"name", "Bob"}, {"age", 31}}}
    };
    const QJsonObject acme{
        {"kind", "node"},
        {"id", "4:db:3"},
        {"labels", QJsonArray{"Company"}},
        {"properties", QJsonObject{{"title", "Acme Corp"}}}
    };
    const QJsonObject knows{
        {"kind", "relationship"},
        {"id", "5:db:10"},
        {"source", "4:db:1"},
        {"target", "4:db:2"},
        {"type", "KNOWS"},
        {"properties", QJsonObject{{"since", 2021}}}
    };
    const QJsonObject worksAt{
        {"kind", "relationship"},
        {"id", "5:db:11"},
        {"source", "4:db:2"},
        {"target", "4:db:3"},
        {"type", "WORKS_AT"},
        {"properties", QJsonObject{{"role", "Staff"}}}
    };
    const QJsonObject pathObj{
        {"kind", "path"},
        {"nodes", QJsonArray{alice, bob, acme}},
        {"relationships", QJsonArray{knows, worksAt}}
    };

    res.rows.append({jsonStr(alice), jsonStr(knows), jsonStr(bob)});
    // Duplicate edge & new path to test deduplication
    res.rows.append({jsonStr(bob), jsonStr(worksAt), jsonStr(acme)});
    res.rows.append({jsonStr(pathObj), QVariant(), QVariant()});
    res.elapsedMs = 12;
    return res;
}

} // namespace

class GraphWorkbenchTest final : public QObject {
    Q_OBJECT

private slots:
    void initTestCase() {
        qApp->setStyle(new quesail::ui::ChromeStyle);
    }

    void testSupportsGraphWorkbench() {
        QVERIFY(quesail::supportsGraphWorkbench(quesail::DatabaseKind::Neo4j));
        QVERIFY(quesail::supportsGraphWorkbench(quesail::DatabaseKind::NebulaGraph));
        QVERIFY(!quesail::supportsGraphWorkbench(quesail::DatabaseKind::SQLite));
        QVERIFY(!quesail::supportsGraphWorkbench(quesail::DatabaseKind::PostgreSQL));
        QVERIFY(!quesail::supportsGraphWorkbench(quesail::DatabaseKind::MongoDb));
        QVERIFY(!quesail::supportsGraphWorkbench(quesail::DatabaseKind::Elasticsearch));
    }

    void testNeo4jExtractionAndDeduplication() {
        const auto res = makeSampleNeo4jResult();
        const auto doc = quesail::extractGraphFromQueryResult(res, quesail::DatabaseKind::Neo4j);

        QCOMPARE(doc.nodes.size(), 3);
        QCOMPARE(doc.edges.size(), 2);
        QVERIFY(!doc.truncated);
        QCOMPARE(doc.availableLabels, (QStringList{QStringLiteral("Company"), QStringLiteral("Person")}));
        QCOMPARE(doc.availableEdgeTypes, (QStringList{QStringLiteral("KNOWS"), QStringLiteral("WORKS_AT")}));

        const int aliceIdx = doc.findNodeIndex(QStringLiteral("4:db:1"));
        const int bobIdx = doc.findNodeIndex(QStringLiteral("4:db:2"));
        const int acmeIdx = doc.findNodeIndex(QStringLiteral("4:db:3"));
        QVERIFY(aliceIdx >= 0 && bobIdx >= 0 && acmeIdx >= 0);

        QCOMPARE(doc.nodes[aliceIdx].caption, QStringLiteral("Alice"));
        QCOMPARE(doc.nodes[bobIdx].caption, QStringLiteral("Bob"));
        QCOMPARE(doc.nodes[acmeIdx].caption, QStringLiteral("Acme Corp"));
        QCOMPARE(doc.nodes[bobIdx].degree, 2);
        QCOMPARE(doc.nodes[aliceIdx].degree, 1);
    }

    void testNebulaExtractionNestedTagsAndPath() {
        quesail::QueryResult res;
        res.columns = {QStringLiteral("v"), QStringLiteral("e"), QStringLiteral("dst")};
        res.columnTypes = {QStringLiteral("NODE"), QStringLiteral("RELATIONSHIP"), QStringLiteral("NODE")};

        const QJsonObject player{
            {"kind", "node"},
            {"id", "player100"},
            {"labels", QJsonArray{"player"}},
            {"properties", QJsonObject{
                {"player", QJsonObject{{"name", "Tim Duncan"}, {"age", "42"}}}
            }}
        };
        const QJsonObject team{
            {"kind", "node"},
            {"id", "team204"},
            {"labels", QJsonArray{"team"}},
            {"properties", QJsonObject{
                {"team", QJsonObject{{"name", "Spurs"}}}
            }}
        };
        const QJsonObject edge{
            {"kind", "relationship"},
            {"id", "[\"player100\",\"serve\",\"0\",\"team204\"]"},
            {"source", "player100"},
            {"target", "team204"},
            {"type", "serve"},
            {"properties", QJsonObject{{"start_year", "1997"}, {"end_year", "2016"}}}
        };
        // Put edge first to verify stub-node merging when vertex follows.
        res.rows.append({jsonStr(edge), jsonStr(player), jsonStr(team)});

        const auto doc = quesail::extractGraphFromQueryResult(res, quesail::DatabaseKind::NebulaGraph);
        QCOMPARE(doc.nodes.size(), 2);
        QCOMPARE(doc.edges.size(), 1);

        const int pIdx = doc.findNodeIndex(QStringLiteral("player100"));
        QVERIFY(pIdx >= 0);
        QCOMPARE(doc.nodes[pIdx].caption, QStringLiteral("Tim Duncan"));
        QCOMPARE(doc.nodes[pIdx].labels, QStringList{QStringLiteral("player")});
        QCOMPARE(doc.nodes[pIdx].properties.value(QStringLiteral("player.name")).toString(),
                 QStringLiteral("Tim Duncan"));
        QCOMPARE(doc.nodes[pIdx].properties.value(QStringLiteral("player.age")).toString(),
                 QStringLiteral("42"));
    }

    void testBoundedNodeAndEdgeLimits() {
        quesail::QueryResult res;
        res.columns = {QStringLiteral("n")};
        for (int i = 0; i < 530; ++i) {
            const QJsonObject node{
                {"kind", "node"},
                {"id", QStringLiteral("n%1").arg(i)},
                {"labels", QJsonArray{"Item"}},
                {"properties", QJsonObject{{"name", QStringLiteral("Node %1").arg(i)}}}
            };
            res.rows.append({jsonStr(node)});
        }
        // Add 1600 edges among first 100 nodes
        for (int i = 0; i < 1600; ++i) {
            const QString src = QStringLiteral("n%1").arg(i % 100);
            const QString dst = QStringLiteral("n%1").arg((i * 7 + 1) % 100);
            const QJsonObject edge{
                {"kind", "relationship"},
                {"id", QStringLiteral("e%1").arg(i)},
                {"source", src},
                {"target", dst},
                {"type", "LINK"},
                {"properties", QJsonObject{}}
            };
            res.rows.append({jsonStr(edge)});
        }

        const auto doc = quesail::extractGraphFromQueryResult(res, quesail::DatabaseKind::Neo4j);
        QCOMPARE(doc.nodes.size(), quesail::kMaxGraphNodes);
        QCOMPARE(doc.edges.size(), quesail::kMaxGraphEdges);
        QVERIFY(doc.truncated);
    }

    void testDeterministicLayoutsAndFiniteCoordinates() {
        auto doc1 = quesail::extractGraphFromQueryResult(makeSampleNeo4jResult(), quesail::DatabaseKind::Neo4j);
        // Add a cycle edge to verify hierarchical layout handles cycles cleanly
        doc1.edges.append({QStringLiteral("5:db:cycle"), QStringLiteral("4:db:3"), QStringLiteral("4:db:1"),
                           QStringLiteral("OWNS"), QStringLiteral("OWNS"), {}});

        for (const auto mode : {quesail::GraphLayoutMode::ForceDirected,
                                quesail::GraphLayoutMode::Circular,
                                quesail::GraphLayoutMode::Hierarchical}) {
            auto a = doc1;
            auto b = doc1;
            quesail::computeGraphLayout(a, mode);
            quesail::computeGraphLayout(b, mode);
            QCOMPARE(a.nodes.size(), b.nodes.size());
            double maxDist = 0.0;
            for (int i = 0; i < a.nodes.size(); ++i) {
                QVERIFY(std::isfinite(a.nodes[i].x));
                QVERIFY(std::isfinite(a.nodes[i].y));
                QCOMPARE(a.nodes[i].x, b.nodes[i].x);
                QCOMPARE(a.nodes[i].y, b.nodes[i].y);
                maxDist = std::max(maxDist, std::hypot(a.nodes[i].x, a.nodes[i].y));
            }
            QVERIFY(maxDist > 10.0);
        }
    }

    void testQueryTemplatesAndBuilders() {
        const auto neoTemplates = quesail::graphQueryTemplates(quesail::DatabaseKind::Neo4j);
        QCOMPARE(neoTemplates.size(), 4);
        const auto nebulaTemplates = quesail::graphQueryTemplates(quesail::DatabaseKind::NebulaGraph);
        QCOMPARE(nebulaTemplates.size(), 4);

        const QString cypherExpand = quesail::buildExpandNeighborsQuery(
            quesail::DatabaseKind::Neo4j, QStringLiteral("4:abc'123:1"), {QStringLiteral("Person")}, 50);
        QVERIFY(cypherExpand.contains(QStringLiteral("elementId(n) = '4:abc\\'123:1'")));
        QVERIFY(cypherExpand.contains(QStringLiteral("RETURN n, r, m LIMIT 50")));

        const QString ngqlExpandStr = quesail::buildExpandNeighborsQuery(
            quesail::DatabaseKind::NebulaGraph, QStringLiteral("player100"), {}, 50);
        QVERIFY(ngqlExpandStr.contains(QStringLiteral("GO 1 STEPS FROM \"player100\"")));
        QVERIFY(ngqlExpandStr.contains(QStringLiteral("LIMIT 50")));

        const QString ngqlExpandInt = quesail::buildExpandNeighborsQuery(
            quesail::DatabaseKind::NebulaGraph, QStringLiteral("101"), {}, 25);
        QVERIFY(ngqlExpandInt.contains(QStringLiteral("GO 1 STEPS FROM 101")));
        QVERIFY(ngqlExpandInt.contains(QStringLiteral("LIMIT 25")));

        const QString cypherPath = quesail::buildShortestPathQuery(
            quesail::DatabaseKind::Neo4j, QStringLiteral("a"), QStringLiteral("b"), 4);
        QVERIFY(cypherPath.contains(QStringLiteral("shortestPath")));

        const QString ngqlPath = quesail::buildShortestPathQuery(
            quesail::DatabaseKind::NebulaGraph, QStringLiteral("player100"), QStringLiteral("player101"), 4);
        QVERIFY(ngqlPath.contains(QStringLiteral("FIND SHORTEST PATH FROM \"player100\" TO \"player101\"")));

        const QString formatted = quesail::formatGraphQuery(
            quesail::DatabaseKind::Neo4j,
            QStringLiteral("match (n:Person) where n.name = 'where match' return n limit 10"));
        QVERIFY(formatted.contains(QStringLiteral("'where match'")));
        QVERIFY(formatted.contains(QStringLiteral("\nWHERE ")));
        QVERIFY(formatted.contains(QStringLiteral("\nRETURN ")));
    }

    void testMergeGraphDocuments() {
        auto base = quesail::extractGraphFromQueryResult(makeSampleNeo4jResult(), quesail::DatabaseKind::Neo4j);
        quesail::QueryResult extraRes;
        extraRes.columns = {QStringLiteral("n"), QStringLiteral("r"), QStringLiteral("m")};
        const QJsonObject bob{
            {"kind", "node"}, {"id", "4:db:2"}, {"labels", QJsonArray{"Person"}},
            {"properties", QJsonObject{{"name", "Bob"}, {"city", "Shanghai"}}}
        };
        const QJsonObject carol{
            {"kind", "node"}, {"id", "4:db:4"}, {"labels", QJsonArray{"Person"}},
            {"properties", QJsonObject{{"name", "Carol"}}}
        };
        const QJsonObject rel{
            {"kind", "relationship"}, {"id", "5:db:12"},
            {"source", "4:db:2"}, {"target", "4:db:4"}, {"type", "MENTORS"}, {"properties", QJsonObject{}}
        };
        extraRes.rows.append({jsonStr(bob), jsonStr(rel), jsonStr(carol)});
        const auto add = quesail::extractGraphFromQueryResult(extraRes, quesail::DatabaseKind::Neo4j);

        quesail::mergeGraphDocuments(base, add);
        QCOMPARE(base.nodes.size(), 4);
        QCOMPARE(base.edges.size(), 3);
        const int bobIdx = base.findNodeIndex(QStringLiteral("4:db:2"));
        QCOMPARE(base.nodes[bobIdx].properties.value(QStringLiteral("city")).toString(),
                 QStringLiteral("Shanghai"));
    }

    void testGraphCanvasInteractionsAndThemeRendering() {
        quesail::QueryService service;
        const auto profile = makeNeo4jProfile();
        QString draftedSql;
        GraphWorkbenchPane pane(
            profile,
            service,
            [profile]() -> std::optional<quesail::ConnectionProfile> { return profile; },
            [&draftedSql](const QString &sql) { draftedSql = sql; });

        pane.resize(1100, 740);
        pane.show();
        QVERIFY(QTest::qWaitForWindowExposed(&pane));

        pane.applyQueryResult(makeSampleNeo4jResult());
        QCOMPARE(pane.graphDocument().nodes.size(), 3);
        QCOMPARE(pane.graphDocument().edges.size(), 2);

        auto *canvas = pane.canvas();
        QVERIFY(canvas != nullptr);

        // Render across built-in themes
        for (const QString &themeId : quesail::builtinThemeIds()) {
            quesail::setCurrentThemeId(themeId);
            const QImage img = canvas->renderPng(QSize(640, 420));
            QVERIFY(!img.isNull());
            QCOMPARE(img.size(), QSize(640, 420));
            const QColor bg(quesail::activeThemeSpec().colors.bgCanvas);
            bool foundDifferentPixel = false;
            for (int y = 0; y < img.height() && !foundDifferentPixel; y += 8) {
                for (int x = 0; x < img.width(); x += 8) {
                    if (img.pixelColor(x, y) != bg) {
                        foundDifferentPixel = true;
                        break;
                    }
                }
            }
            QVERIFY(foundDifferentPixel);
        }
        quesail::setCurrentThemeId(QStringLiteral("light"));

        // Zoom & Pan
        const double initialScale = canvas->zoomScale();
        canvas->zoomIn();
        QVERIFY(canvas->zoomScale() > initialScale);
        canvas->zoomOut();
        canvas->fitToView();

        // Click selection + Inspector update
        const auto &alice = pane.graphDocument().nodes.at(pane.graphDocument().findNodeIndex(QStringLiteral("4:db:1")));
        const QPointF aliceScreen = canvas->worldToScreen(QPointF(alice.x, alice.y));
        QTest::mouseClick(canvas, Qt::LeftButton, Qt::NoModifier, aliceScreen.toPoint());
        QCOMPARE(canvas->selectedNodeId(), QStringLiteral("4:db:1"));
        QVERIFY(pane.inspectorTable()->rowCount() >= 3);

        // Double-click emits nodeExpandRequested
        QSignalSpy expandSpy(canvas, &GraphCanvasWidget::nodeExpandRequested);
        QTest::mouseDClick(canvas, Qt::LeftButton, Qt::NoModifier, aliceScreen.toPoint());
        QCOMPARE(expandSpy.count(), 1);
        QCOMPARE(expandSpy.at(0).at(0).toString(), QStringLiteral("4:db:1"));

        // Layout switching
        auto *layoutSelect = pane.findChild<quesail::ui::Select *>(QStringLiteral("graphLayoutSelect"));
        QVERIFY(layoutSelect != nullptr);
        layoutSelect->setCurrentIndex(1); // Circular
        QCOMPARE(canvas->layoutMode(), quesail::GraphLayoutMode::Circular);
        layoutSelect->setCurrentIndex(2); // Hierarchical
        QCOMPARE(canvas->layoutMode(), quesail::GraphLayoutMode::Hierarchical);
        layoutSelect->setCurrentIndex(0); // ForceDirected
        QCOMPARE(canvas->layoutMode(), quesail::GraphLayoutMode::ForceDirected);

        // Label filter pills
        const auto pills = pane.findChildren<quesail::ui::Button *>(QStringLiteral("graphLabelFilterPill"));
        QCOMPARE(pills.size(), 2); // Company, Person
        pills.first()->click();
        QVERIFY(!canvas->hiddenLabels().isEmpty());
        pills.first()->click();
        QVERIFY(canvas->hiddenLabels().isEmpty());

        // SVG export validation
        const QByteArray svgBytes = canvas->exportSvgBytes();
        QVERIFY(svgBytes.contains("<svg"));
        QVERIFY(svgBytes.contains("Alice"));
        QVERIFY(svgBytes.contains("KNOWS"));
        QXmlStreamReader xml(svgBytes);
        while (!xml.atEnd())
            xml.readNext();
        QVERIFY2(!xml.hasError(), qPrintable(xml.errorString()));

        // Table & JSON views populated
        QCOMPARE(pane.resultTable()->rowCount(), 3);
        QCOMPARE(pane.resultTable()->columnCount(), 3);
        QVERIFY(pane.jsonViewEditor()->toPlainText().contains(QStringLiteral("Alice")));

        // Open in Query Tab callback
        auto *openDraftBtn = pane.findChild<quesail::ui::Button *>(QStringLiteral("graphOpenQueryTabBtn"));
        QVERIFY(openDraftBtn != nullptr);
        openDraftBtn->click();
        QVERIFY(!draftedSql.isEmpty());

        // Session state round-trip
        pane.resultTabs()->setCurrentIndex(1);
        pane.setInitialQuery(QStringLiteral("MATCH (x) RETURN x LIMIT 5"), QStringLiteral("neo4j"), false);
        const QJsonObject saved = pane.sessionState();
        QCOMPARE(saved.value(QStringLiteral("kind")).toString(), QStringLiteral("graphWorkbench"));
        QCOMPARE(saved.value(QStringLiteral("resultView")).toInt(), 1);

        GraphWorkbenchPane restored(
            profile,
            service,
            [profile]() -> std::optional<quesail::ConnectionProfile> { return profile; },
            {});
        restored.restoreView(saved);
        QCOMPARE(restored.resultTabs()->currentIndex(), 1);
        QCOMPARE(restored.queryEditor()->toPlainText(), QStringLiteral("MATCH (x) RETURN x LIMIT 5"));

        pane.disconnect();
        restored.disconnect();
    }

    void testNebulaPaneEdgeSelectionAndNodeDrag() {
        quesail::QueryService service;
        const auto profile = makeNebulaProfile();
        GraphWorkbenchPane pane(
            profile,
            service,
            [profile]() -> std::optional<quesail::ConnectionProfile> { return profile; },
            {});
        pane.resize(1000, 700);
        pane.show();
        QVERIFY(QTest::qWaitForWindowExposed(&pane));

        pane.applyQueryResult(makeSampleNeo4jResult());
        auto *canvas = pane.canvas();
        QVERIFY(canvas != nullptr);

        // Select edge programmatically and verify inspector updates
        canvas->selectEdge(QStringLiteral("5:db:10"));
        QCOMPARE(canvas->selectedEdgeId(), QStringLiteral("5:db:10"));
        QVERIFY(pane.inspectorTable()->rowCount() >= 4);

        // Copy ID & Copy JSON buttons
        auto *copyIdBtn = pane.findChild<quesail::ui::Button *>(QStringLiteral("graphCopyIdBtn"));
        QVERIFY(copyIdBtn != nullptr && copyIdBtn->isEnabled());
        copyIdBtn->click();
        QCOMPARE(QApplication::clipboard()->text(), QStringLiteral("5:db:10"));

        auto *copyJsonBtn = pane.findChild<quesail::ui::Button *>(QStringLiteral("graphCopyJsonBtn"));
        QVERIFY(copyJsonBtn != nullptr && copyJsonBtn->isEnabled());
        copyJsonBtn->click();
        QVERIFY(QApplication::clipboard()->text().contains(QStringLiteral("KNOWS")));

        // Drag a node and verify its coordinates update
        const int aliceIdx = pane.graphDocument().findNodeIndex(QStringLiteral("4:db:1"));
        QVERIFY(aliceIdx >= 0);
        const auto &alice = canvas->document().nodes.at(aliceIdx);
        const QPoint startPt = canvas->worldToScreen(QPointF(alice.x, alice.y)).toPoint();
        const double oldX = alice.x;
        const double oldY = alice.y;
        QTest::mousePress(canvas, Qt::LeftButton, Qt::NoModifier, startPt);
        QTest::mouseMove(canvas, startPt + QPoint(40, 25));
        QTest::mouseRelease(canvas, Qt::LeftButton, Qt::NoModifier, startPt + QPoint(40, 25));
        QVERIFY(std::hypot(canvas->document().nodes.at(aliceIdx).x - oldX,
                           canvas->document().nodes.at(aliceIdx).y - oldY) > 5.0);

        // Format button works cleanly
        pane.setInitialQuery(QStringLiteral("match (v:player) where v.player.age > 30 return v limit 10"));
        pane.formatQuery();
        QVERIFY(pane.queryEditor()->toPlainText().contains(QStringLiteral("\nWHERE ")));

        pane.disconnect();
    }
};

QTEST_MAIN(GraphWorkbenchTest)
#include "graph_workbench_test.moc"
