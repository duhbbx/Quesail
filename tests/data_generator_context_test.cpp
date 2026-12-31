// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "catalog_node_context.hpp"
#include "data_generator_multi_table.hpp"

#include <QComboBox>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <QtTest/QtTest>

using namespace quesail;
using namespace quesail::ui;

class DataGeneratorContextTest final : public QObject {
    Q_OBJECT

private slots:
    void testPopulateScopeSelectWithFallback() {
        QComboBox combo;
        CatalogNode dbOg; dbOg.kind = QStringLiteral("database"); dbOg.database = QStringLiteral("opengauss"); dbOg.name = QStringLiteral("opengauss");
        CatalogNode dbPg; dbPg.kind = QStringLiteral("database"); dbPg.database = QStringLiteral("postgres"); dbPg.name = QStringLiteral("postgres");
        CatalogNode dbTest; dbTest.kind = QStringLiteral("database"); dbTest.database = QStringLiteral("test"); dbTest.name = QStringLiteral("test");

        populateScopeSelectWithFallback(&combo, {dbOg, dbPg, dbTest}, QStringLiteral("test"), false,
                                        [](const CatalogNode &n) { return n.database; });
        QCOMPARE(combo.currentText(), QStringLiteral("test"));
        QCOMPARE(combo.currentData().value<CatalogNode>().database, QStringLiteral("test"));

        // Case-insensitive match
        populateScopeSelectWithFallback(&combo, {dbOg, dbPg, dbTest}, QStringLiteral("TEST"), false,
                                        [](const CatalogNode &n) { return n.database; });
        QCOMPARE(combo.currentText(), QStringLiteral("test"));

        // Missing desiredScope must insert fallback entry rather than silently falling back to index 0 (opengauss)
        populateScopeSelectWithFallback(&combo, {dbOg, dbPg}, QStringLiteral("test"), false,
                                        [](const CatalogNode &n) { return n.database; });
        QCOMPARE(combo.count(), 3);
        QCOMPARE(combo.currentText(), QStringLiteral("test"));
        QCOMPARE(combo.currentData().value<CatalogNode>().database, QStringLiteral("test"));
        QCOMPARE(combo.currentData().value<CatalogNode>().kind, QStringLiteral("database"));
    }

    void testPopulateSchemaSelectWithFallback() {
        QComboBox combo;
        CatalogNode dbNode;
        dbNode.kind = QStringLiteral("database");
        dbNode.database = QStringLiteral("test");
        dbNode.name = QStringLiteral("test");

        CatalogNode schOther;
        schOther.kind = QStringLiteral("schema");
        schOther.name = QStringLiteral("analytics"); // schema intentionally empty to test name fallback

        CatalogNode schPub;
        schPub.kind = QStringLiteral("schema");
        schPub.name = QStringLiteral("public"); // schema intentionally empty

        populateSchemaSelectWithFallback(&combo, {schOther, schPub}, dbNode, QStringLiteral("public"));
        QCOMPARE(combo.currentText(), QStringLiteral("public"));
        const auto chosen = combo.currentData().value<CatalogNode>();
        QCOMPARE(chosen.database, QStringLiteral("test"));
        QCOMPARE(chosen.schema, QStringLiteral("public"));

        // Missing desiredSchema must insert fallback entry instead of reverting to "All Schemas" (index 0)
        populateSchemaSelectWithFallback(&combo, {schOther}, dbNode, QStringLiteral("public"));
        QVERIFY(combo.currentIndex() > 0);
        QCOMPARE(combo.currentText(), QStringLiteral("public"));
        const auto fallback = combo.currentData().value<CatalogNode>();
        QCOMPARE(fallback.database, QStringLiteral("test"));
        QCOMPARE(fallback.schema, QStringLiteral("public"));
    }

    void testResolveNavigationGeneratorContext() {
        ConnectionProfile p;
        p.id = QStringLiteral("og-1");
        p.name = QStringLiteral("openGauss 5.0");
        p.driver = DatabaseKind::OpenGauss;
        const QVector<ConnectionProfile> profiles = {p};

        QTreeWidget tree;
        auto *connItem = new QTreeWidgetItem(&tree);
        connItem->setData(0, Qt::UserRole, p.id);
        CatalogNode connNode; connNode.kind = QStringLiteral("connection"); connNode.name = p.name;
        connItem->setData(0, Qt::UserRole + 2, QVariant::fromValue(connNode));

        auto *dbItem = new QTreeWidgetItem(connItem);
        CatalogNode dbNode; dbNode.kind = QStringLiteral("database"); dbNode.name = QStringLiteral("test"); // database field empty
        dbItem->setData(0, Qt::UserRole + 2, QVariant::fromValue(dbNode));

        auto *schItem = new QTreeWidgetItem(dbItem);
        CatalogNode schNode; schNode.kind = QStringLiteral("schema"); schNode.name = QStringLiteral("public"); // schema field empty
        schItem->setData(0, Qt::UserRole + 2, QVariant::fromValue(schNode));

        auto *tblItem = new QTreeWidgetItem(schItem);
        CatalogNode tblNode; tblNode.kind = QStringLiteral("table"); tblNode.name = QStringLiteral("orders");
        tblItem->setData(0, Qt::UserRole + 2, QVariant::fromValue(tblNode));

        const auto ctx = resolveNavigationGeneratorContext(tblItem, profiles);
        QCOMPARE(ctx.profileId, p.id);
        QCOMPARE(ctx.node.kind, QStringLiteral("table"));
        QCOMPARE(ctx.node.database, QStringLiteral("test"));
        QCOMPARE(ctx.node.schema, QStringLiteral("public"));
        QCOMPARE(ctx.node.object, QStringLiteral("orders"));
    }

    void testGeneratorScopeMatchesActiveNode() {
        CatalogNode active;
        active.kind = QStringLiteral("table");
        active.database = QStringLiteral("test");
        active.schema = QStringLiteral("public");
        active.object = QStringLiteral("orders");

        CatalogNode dbTest; dbTest.kind = QStringLiteral("database"); dbTest.database = QStringLiteral("test");
        CatalogNode dbOther; dbOther.kind = QStringLiteral("database"); dbOther.database = QStringLiteral("opengauss");
        CatalogNode schPub; schPub.kind = QStringLiteral("schema"); schPub.schema = QStringLiteral("public");
        CatalogNode schOther; schOther.kind = QStringLiteral("schema"); schOther.schema = QStringLiteral("sales");

        QVERIFY(generatorScopeMatchesActiveNode(active, dbTest, schPub, true, false));
        QVERIFY(generatorScopeMatchesActiveNode(active, dbTest, CatalogNode{}, true, false));
        QVERIFY(!generatorScopeMatchesActiveNode(active, dbOther, schPub, true, false));
        QVERIFY(!generatorScopeMatchesActiveNode(active, dbTest, schOther, true, false));

        // Schema-only engines (Oracle/Dameng)
        CatalogNode activeOra;
        activeOra.kind = QStringLiteral("table");
        activeOra.schema = QStringLiteral("SYSDBA");
        activeOra.object = QStringLiteral("ORDERS");
        CatalogNode scopeOra; scopeOra.kind = QStringLiteral("schema"); scopeOra.schema = QStringLiteral("SYSDBA");
        CatalogNode scopeOraOther; scopeOraOther.kind = QStringLiteral("schema"); scopeOraOther.schema = QStringLiteral("TEST");
        QVERIFY(generatorScopeMatchesActiveNode(activeOra, scopeOra, CatalogNode{}, false, true));
        QVERIFY(!generatorScopeMatchesActiveNode(activeOra, scopeOraOther, CatalogNode{}, false, true));
    }

    void testResolveCatalogNodeFromTreeItem() {
        QTreeWidget tree;
        auto *connItem = new QTreeWidgetItem(&tree);
        connItem->setData(0, Qt::UserRole, QStringLiteral("og-1"));
        CatalogNode connNode; connNode.kind = QStringLiteral("connection"); connNode.name = QStringLiteral("openGauss 5.0");
        connItem->setData(0, Qt::UserRole + 2, QVariant::fromValue(connNode));

        auto *dbItem = new QTreeWidgetItem(connItem);
        CatalogNode dbNode; dbNode.kind = QStringLiteral("database"); dbNode.name = QStringLiteral("test");
        dbItem->setData(0, Qt::UserRole + 2, QVariant::fromValue(dbNode));

        auto *schItem = new QTreeWidgetItem(dbItem);
        CatalogNode schNode; schNode.kind = QStringLiteral("schema"); schNode.name = QStringLiteral("public");
        schItem->setData(0, Qt::UserRole + 2, QVariant::fromValue(schNode));

        auto *folderItem = new QTreeWidgetItem(schItem);
        CatalogNode folderNode; folderNode.kind = QStringLiteral("tables"); folderNode.name = QStringLiteral("表");
        folderItem->setData(0, Qt::UserRole + 2, QVariant::fromValue(folderNode));

        auto *tblItem = new QTreeWidgetItem(folderItem);
        CatalogNode tblNode; tblNode.kind = QStringLiteral("table"); tblNode.name = QStringLiteral("orders");
        tblItem->setData(0, Qt::UserRole + 2, QVariant::fromValue(tblNode));

        QCOMPARE(resolveProfileIdFromTreeItem(tblItem), QStringLiteral("og-1"));
        const auto resolvedTbl = resolveCatalogNodeFromTreeItem(tblItem);
        QCOMPARE(resolvedTbl.kind, QStringLiteral("table"));
        QCOMPARE(resolvedTbl.database, QStringLiteral("test"));
        QCOMPARE(resolvedTbl.schema, QStringLiteral("public"));
        QCOMPARE(resolvedTbl.object, QStringLiteral("orders"));

        const auto resolvedFolder = resolveCatalogNodeFromTreeItem(folderItem);
        QCOMPARE(resolvedFolder.kind, QStringLiteral("tables"));
        QCOMPARE(resolvedFolder.database, QStringLiteral("test"));
        QCOMPARE(resolvedFolder.schema, QStringLiteral("public"));
        QVERIFY(resolvedFolder.object.isEmpty());
    }

    void testPickPreferredDatabaseNode() {
        CatalogNode dbOg; dbOg.kind = QStringLiteral("database"); dbOg.name = QStringLiteral("opengauss");
        CatalogNode dbPg; dbPg.kind = QStringLiteral("database"); dbPg.name = QStringLiteral("postgres");
        CatalogNode dbTest; dbTest.kind = QStringLiteral("database"); dbTest.name = QStringLiteral("test");

        const QVector<CatalogNode> dbs = {dbOg, dbPg, dbTest};
        QCOMPARE(pickPreferredDatabaseNode(dbs, QStringLiteral("test"), DatabaseKind::OpenGauss).name, QStringLiteral("test"));
        QCOMPARE(pickPreferredDatabaseNode(dbs, QStringLiteral("TEST"), DatabaseKind::OpenGauss).name, QStringLiteral("test"));
        QCOMPARE(pickPreferredDatabaseNode(dbs, QString(), DatabaseKind::OpenGauss).name, QStringLiteral("opengauss"));
    }

    void testSelectOrInsertFallbackTextAndComboLookup() {
        QComboBox combo;
        combo.addItem(QStringLiteral("全部数据库"), QString{});
        combo.addItem(QStringLiteral("opengauss"), QStringLiteral("opengauss"));
        combo.addItem(QStringLiteral("postgres"), QStringLiteral("postgres"));

        QCOMPARE(findComboDataCaseInsensitive(&combo, QStringLiteral("OPENGAUSS")), 1);
        QCOMPARE(findComboDataCaseInsensitive(&combo, QStringLiteral("test")), -1);

        QComboBox schCombo;
        schCombo.addItem(QStringLiteral("analytics"));
        schCombo.addItem(QStringLiteral("public"));
        selectOrInsertFallbackText(&schCombo, QStringLiteral("PUBLIC"));
        QCOMPARE(schCombo.currentText(), QStringLiteral("public"));
        QCOMPARE(schCombo.count(), 2);

        selectOrInsertFallbackText(&schCombo, QStringLiteral("custom_sch"));
        QCOMPARE(schCombo.currentText(), QStringLiteral("custom_sch"));
        QCOMPARE(schCombo.count(), 3);
    }

    void testInheritCatalogScopeFromParent() {
        QTreeWidget tree;
        auto *connItem = new QTreeWidgetItem(&tree);
        CatalogNode conn; conn.kind = QStringLiteral("connection"); conn.name = QStringLiteral("og"); conn.database = QStringLiteral("opengauss");
        connItem->setData(0, Qt::UserRole + 2, QVariant::fromValue(conn));

        auto *dbItem = new QTreeWidgetItem(connItem);
        CatalogNode db; db.kind = QStringLiteral("database"); db.name = QStringLiteral("test");
        dbItem->setData(0, Qt::UserRole + 2, QVariant::fromValue(db));

        auto *schItem = new QTreeWidgetItem(dbItem);
        CatalogNode sch; sch.kind = QStringLiteral("schema"); sch.name = QStringLiteral("public");
        schItem->setData(0, Qt::UserRole + 2, QVariant::fromValue(sch));

        // Connection node itself must never inherit parent fields
        const auto untouchedConn = inheritCatalogScopeFromParent(conn, dbItem);
        QCOMPARE(untouchedConn.kind, QStringLiteral("connection"));
        QCOMPARE(untouchedConn.database, QStringLiteral("opengauss"));

        // Leaf node with missing database/schema/object inherits from ancestors without overwriting existing non-empty fields
        CatalogNode leaf;
        leaf.kind = QStringLiteral("table");
        leaf.name = QStringLiteral("orders");
        const auto norm = inheritCatalogScopeFromParent(leaf, schItem);
        QCOMPARE(norm.database, QStringLiteral("test"));
        QCOMPARE(norm.schema, QStringLiteral("public"));
        QCOMPARE(norm.object, QStringLiteral("orders"));

        CatalogNode explicitLeaf = leaf;
        explicitLeaf.database = QStringLiteral("custom_db");
        explicitLeaf.schema = QStringLiteral("custom_sch");
        const auto kept = inheritCatalogScopeFromParent(explicitLeaf, schItem);
        QCOMPARE(kept.database, QStringLiteral("custom_db"));
        QCOMPARE(kept.schema, QStringLiteral("custom_sch"));
    }

    void testScopeNamespaceSpecSingleSourceOfTruth() {
        // Two-level (Database + Schema) engines
        for (DatabaseKind k : {DatabaseKind::PostgreSQL, DatabaseKind::OpenGauss, DatabaseKind::Kingbase,
                               DatabaseKind::SQLServer, DatabaseKind::Snowflake, DatabaseKind::Trino,
                               DatabaseKind::DatabricksSql, DatabaseKind::Redshift, DatabaseKind::Vertica,
                               DatabaseKind::Hologres, DatabaseKind::Synapse, DatabaseKind::FabricWarehouse,
                               DatabaseKind::Netezza}) {
            QVERIFY2(driverHasDatabaseAndSchema(k), qPrintable(QStringLiteral("expected two-level for kind=%1").arg(int(k))));
            QVERIFY2(!driverIsSchemaOnlyScope(k), qPrintable(QStringLiteral("expected not schema-only for kind=%1").arg(int(k))));
        }
        // Schema-only engines
        for (DatabaseKind k : {DatabaseKind::Oracle, DatabaseKind::Dameng, DatabaseKind::YashanDb,
                               DatabaseKind::SunDb, DatabaseKind::Oscar, DatabaseKind::SapHana,
                               DatabaseKind::BigQuery, DatabaseKind::DuckDb}) {
            QVERIFY2(driverIsSchemaOnlyScope(k), qPrintable(QStringLiteral("expected schema-only for kind=%1").arg(int(k))));
            QVERIFY2(!driverHasDatabaseAndSchema(k), qPrintable(QStringLiteral("expected not two-level for kind=%1").arg(int(k))));
        }
        // Database-only engines
        for (DatabaseKind k : {DatabaseKind::MySQL, DatabaseKind::TiDB, DatabaseKind::ClickHouse, DatabaseKind::Doris}) {
            QVERIFY2(!driverHasDatabaseAndSchema(k), qPrintable(QStringLiteral("expected db-only for kind=%1").arg(int(k))));
            QVERIFY2(!driverIsSchemaOnlyScope(k), qPrintable(QStringLiteral("expected db-only for kind=%1").arg(int(k))));
        }
        // Single-file SQLite
        QVERIFY(!driverHasDatabaseAndSchema(DatabaseKind::SQLite));
        QVERIFY(!driverIsSchemaOnlyScope(DatabaseKind::SQLite));
    }
};

QTEST_MAIN(DataGeneratorContextTest)
#include "data_generator_context_test.moc"
