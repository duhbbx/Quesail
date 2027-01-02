// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "components.hpp"
#include "drag_copy_tables_dialog.hpp"
#include "navigation_table_dnd.hpp"
#include "quesail/catalog.hpp"
#include "quesail/database.hpp"
#include "quesail/table_drag_copy.hpp"

#include <QApplication>
#include <QDir>
#include <QMimeData>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <QtTest>

using namespace quesail;

namespace {

TableDefinition makeTableDef(const QString &name,
                             const QVector<QPair<QString, QString>> &fks = {}) {
    TableDefinition def;
    def.node.kind = QStringLiteral("table");
    def.node.name = name;
    def.node.object = name;
    TableColumn idCol;
    idCol.name = QStringLiteral("id");
    idCol.type = QStringLiteral("INTEGER");
    idCol.primaryKey = 1;
    def.columns.push_back(idCol);
    for (int i = 0; i < int(fks.size()); ++i) {
        TableObject fk;
        fk.kind = TableObjectKind::ForeignKey;
        fk.name = QStringLiteral("fk_%1_%2").arg(name).arg(i + 1);
        fk.columns = QStringList{fks[i].first};
        fk.referenceTable = fks[i].second;
        fk.referenceColumns = QStringList{QStringLiteral("id")};
        def.objects.push_back(fk);
    }
    return def;
}

ConnectionProfile sqliteProfile(const QString &id, const QString &name, const QString &dbPath) {
    ConnectionProfile p;
    p.id = id;
    p.name = name;
    p.driver = DatabaseKind::SQLite;
    p.database = dbPath;
    return p;
}

qint64 queryCount(const ConnectionProfile &p, const QString &table) {
    auto db = connectDatabase(p);
    QueryLimits lim;
    lim.maxRows = 10;
    const auto res = db->execute(QStringLiteral("SELECT COUNT(*) FROM \"%1\"").arg(table), lim, cancellation());
    if (res.rows.isEmpty() || res.rows[0].isEmpty())
        return -1;
    return res.rows[0][0].toLongLong();
}

} // namespace

class TableDragCopyTest final : public QObject {
    Q_OBJECT

private slots:
    void topologicalSortAndMissingParentClosure() {
        QHash<QString, TableDefinition> defs;
        defs.insert(QStringLiteral("order_items"),
                    makeTableDef(QStringLiteral("order_items"), {{QStringLiteral("order_id"), QStringLiteral("orders")}}));
        defs.insert(QStringLiteral("orders"),
                    makeTableDef(QStringLiteral("orders"),
                                 {{QStringLiteral("customer_id"), QStringLiteral("customers")},
                                  {QStringLiteral("promo_id"), QStringLiteral("promotions")}}));
        defs.insert(QStringLiteral("customers"),
                    makeTableDef(QStringLiteral("customers"), {{QStringLiteral("tier_id"), QStringLiteral("tiers")}}));
        defs.insert(QStringLiteral("tiers"), makeTableDef(QStringLiteral("tiers")));
        defs.insert(QStringLiteral("promotions"), makeTableDef(QStringLiteral("promotions")));
        defs.insert(QStringLiteral("categories"),
                    makeTableDef(QStringLiteral("categories"), {{QStringLiteral("parent_id"), QStringLiteral("categories")}}));

        const auto report = analyzeTableCopyDependenciesFromDefinitions(
            defs,
            QStringList{QStringLiteral("order_items"), QStringLiteral("orders"), QStringLiteral("categories")},
            QStringList{QStringLiteral("promotions")},
            false,
            DatabaseKind::MySQL,
            DatabaseKind::MySQL);

        QVERIFY(report.valid);
        QVERIFY(report.sameEngineFamily);
        const int ordersPos = report.topologicalOrder.indexOf(QStringLiteral("orders"));
        const int itemsPos = report.topologicalOrder.indexOf(QStringLiteral("order_items"));
        QVERIFY(ordersPos >= 0 && itemsPos >= 0 && ordersPos < itemsPos);

        // Transitive closure finds customers (depth 1) AND tiers (depth 2), excludes promotions (already in target) & categories (self-ref).
        QStringList missingNames;
        for (const auto &mp : report.missingExternalParents)
            missingNames.push_back(mp.tableName);
        QVERIFY(missingNames.contains(QStringLiteral("customers")));
        QVERIFY(missingNames.contains(QStringLiteral("tiers")));
        QVERIFY(!missingNames.contains(QStringLiteral("promotions")));
        QVERIFY(!missingNames.contains(QStringLiteral("categories")));
        // Topological order of missing parents puts tiers before customers.
        QVERIFY(missingNames.indexOf(QStringLiteral("tiers")) < missingNames.indexOf(QStringLiteral("customers")));

        bool promoExists = false;
        for (const auto &edge : report.foreignKeys) {
            if (edge.parentTable == QLatin1String("promotions"))
                promoExists = edge.parentExistsInTarget;
        }
        QVERIFY(promoExists);
    }

    void circularForeignKeyDetectionAndRenameSuggestion() {
        QHash<QString, TableDefinition> defs;
        defs.insert(QStringLiteral("a"), makeTableDef(QStringLiteral("a"), {{QStringLiteral("b_id"), QStringLiteral("b")}}));
        defs.insert(QStringLiteral("b"), makeTableDef(QStringLiteral("b"), {{QStringLiteral("a_id"), QStringLiteral("a")}}));

        const auto report = analyzeTableCopyDependenciesFromDefinitions(
            defs,
            QStringList{QStringLiteral("a"), QStringLiteral("b")},
            QStringList{},
            false,
            DatabaseKind::PostgreSQL,
            DatabaseKind::PostgreSQL);
        QVERIFY(report.valid);
        QVERIFY(!report.circularForeignKeyCycles.isEmpty());
        QCOMPARE(int(report.topologicalOrder.size()), 2);

        QSet<QString> existing;
        existing.insert(QStringLiteral("orders"));
        existing.insert(QStringLiteral("orders_copy"));
        QCOMPARE(suggestCopiedTableName(QStringLiteral("orders"), existing), QStringLiteral("orders_copy_2"));
    }

    void sqliteEndToEndSchemaAndDataCopyWithFkAndRename() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString srcPath = dir.filePath(QStringLiteral("source.db"));
        const QString dstStripPath = dir.filePath(QStringLiteral("dst_strip.db"));
        const QString dstCascadePath = dir.filePath(QStringLiteral("dst_cascade.db"));

        ConnectionProfile src = sqliteProfile(QStringLiteral("src"), QStringLiteral("Source"), srcPath);
        {
            QFile f(srcPath);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.close();
            auto db = connectDatabase(src);
            QueryLimits lim;
            db->execute(QStringLiteral("PRAGMA foreign_keys = ON"), lim, cancellation());
            db->execute(QStringLiteral("CREATE TABLE customers (id INTEGER PRIMARY KEY, name TEXT NOT NULL)"), lim, cancellation());
            db->execute(QStringLiteral("CREATE TABLE orders (id INTEGER PRIMARY KEY, customer_id INTEGER NOT NULL, amount REAL, FOREIGN KEY (customer_id) REFERENCES customers(id))"), lim, cancellation());
            db->execute(QStringLiteral("INSERT INTO customers (id, name) VALUES (1, 'Alice'), (2, 'Bob')"), lim, cancellation());
            db->execute(QStringLiteral("INSERT INTO orders (id, customer_id, amount) VALUES (10, 1, 99.5), (11, 2, 42.0), (12, 1, 15.0)"), lim, cancellation());
        }

        // Case A: Copy only orders with StripExternalForeignKeys (default).
        ConnectionProfile dstStrip = sqliteProfile(QStringLiteral("dst1"), QStringLiteral("DstStrip"), dstStripPath);
        {
            TableCopyRequest req;
            req.source = src;
            req.target = dstStrip;
            req.sourceDatabase = srcPath;
            req.targetDatabase = dstStripPath;
            req.mode = TableCopyMode::SchemaAndData;
            req.conflictPolicy = TableCopyConflictPolicy::SkipExisting;
            req.externalFkPolicy = TableCopyExternalFkPolicy::StripExternalForeignKeys;
            TableCopyTableEntry e;
            e.sourceTable = QStringLiteral("orders");
            e.targetTable = QStringLiteral("orders");
            req.tables.push_back(e);
            const auto rep = executeTableCopy(req);
            QVERIFY2(rep.succeeded, qPrintable(rep.summary));
            QCOMPARE(rep.tablesCopied, 1);
            QCOMPARE(rep.totalRowsCopied, 3);
            QVERIFY(rep.foreignKeysStripped >= 1);
            QCOMPARE(queryCount(dstStrip, QStringLiteral("orders")), 3);
            // Inserting an orphan row succeeds because external FK was stripped.
            auto db = connectDatabase(dstStrip);
            QueryLimits lim;
            db->execute(QStringLiteral("PRAGMA foreign_keys = ON"), lim, cancellation());
            db->execute(QStringLiteral("INSERT INTO orders (id, customer_id, amount) VALUES (99, 999, 1.0)"), lim, cancellation());
            QCOMPARE(queryCount(dstStrip, QStringLiteral("orders")), 4);
        }

        // Case B: Cascade-include missing parent customers (schema + data).
        ConnectionProfile dstCascade = sqliteProfile(QStringLiteral("dst2"), QStringLiteral("DstCascade"), dstCascadePath);
        {
            TableCopyRequest req;
            req.source = src;
            req.target = dstCascade;
            req.sourceDatabase = srcPath;
            req.targetDatabase = dstCascadePath;
            req.mode = TableCopyMode::SchemaAndData;
            req.conflictPolicy = TableCopyConflictPolicy::SkipExisting;
            req.externalFkPolicy = TableCopyExternalFkPolicy::IncludeMissingParentsSchemaAndData;
            TableCopyTableEntry e1;
            e1.sourceTable = QStringLiteral("customers");
            e1.targetTable = QStringLiteral("customers");
            e1.cascadeParent = true;
            TableCopyTableEntry e2;
            e2.sourceTable = QStringLiteral("orders");
            e2.targetTable = QStringLiteral("orders");
            req.tables.push_back(e1);
            req.tables.push_back(e2);
            const auto rep = executeTableCopy(req);
            QVERIFY2(rep.succeeded, qPrintable(rep.summary));
            QCOMPARE(rep.tablesCopied, 2);
            QCOMPARE(queryCount(dstCascade, QStringLiteral("customers")), 2);
            QCOMPARE(queryCount(dstCascade, QStringLiteral("orders")), 3);
        }

        // Case C: Same-DB copy with AutoRename -> orders_copy.
        {
            TableCopyRequest req;
            req.source = src;
            req.target = src;
            req.sourceDatabase = srcPath;
            req.targetDatabase = srcPath;
            req.mode = TableCopyMode::SchemaAndData;
            req.conflictPolicy = TableCopyConflictPolicy::AutoRename;
            req.externalFkPolicy = TableCopyExternalFkPolicy::KeepExternalForeignKeys;
            TableCopyTableEntry e;
            e.sourceTable = QStringLiteral("orders");
            e.targetTable = QStringLiteral("orders");
            req.tables.push_back(e);
            const auto rep = executeTableCopy(req);
            QVERIFY2(rep.succeeded, qPrintable(rep.summary));
            QCOMPARE(queryCount(src, QStringLiteral("orders")), 3);
            QCOMPARE(queryCount(src, QStringLiteral("orders_copy")), 3);
        }

        // Case D: SkipExisting, TruncateAndOverwrite, and DropAndRecreate.
        {
            auto db = connectDatabase(dstCascade);
            QueryLimits lim;
            db->execute(QStringLiteral("INSERT INTO orders (id, customer_id, amount) VALUES (50, 1, 5.0)"), lim, cancellation());
            QCOMPARE(queryCount(dstCascade, QStringLiteral("orders")), 4);

            TableCopyRequest skipReq;
            skipReq.source = src;
            skipReq.target = dstCascade;
            skipReq.sourceDatabase = srcPath;
            skipReq.targetDatabase = dstCascadePath;
            skipReq.conflictPolicy = TableCopyConflictPolicy::SkipExisting;
            TableCopyTableEntry e;
            e.sourceTable = QStringLiteral("orders");
            e.targetTable = QStringLiteral("orders");
            skipReq.tables.push_back(e);
            const auto skipRep = executeTableCopy(skipReq);
            QVERIFY(skipRep.succeeded);
            QCOMPARE(skipRep.tablesSkipped, 1);
            QCOMPARE(queryCount(dstCascade, QStringLiteral("orders")), 4);

            skipReq.conflictPolicy = TableCopyConflictPolicy::TruncateAndOverwrite;
            const auto truncRep = executeTableCopy(skipReq);
            QVERIFY(truncRep.succeeded);
            QCOMPARE(queryCount(dstCascade, QStringLiteral("orders")), 3);

            skipReq.conflictPolicy = TableCopyConflictPolicy::DropAndRecreate;
            const auto dropRep = executeTableCopy(skipReq);
            QVERIFY(dropRep.succeeded);
            QCOMPARE(queryCount(dstCascade, QStringLiteral("orders")), 3);
        }
    }

    void tableDragPayloadAndTargetValidation() {
        const QByteArray prefix = "test-prefix";
        const QByteArray encoded = quesail::ui::encodeTableDragPayload(
            prefix, QStringLiteral("p1"), QStringLiteral("db1"), QStringLiteral("public"),
            QStringList{QStringLiteral("orders"), QStringLiteral("customers")});
        QVERIFY(!encoded.isEmpty());
        QVERIFY(!encoded.contains("password"));

        quesail::ui::TableClipboardPayload decoded;
        QVERIFY(!quesail::ui::decodeTableDragPayload(encoded, "wrong-prefix", &decoded));
        QVERIFY(quesail::ui::decodeTableDragPayload(encoded, prefix, &decoded));
        QCOMPARE(decoded.profileId, QStringLiteral("p1"));
        QCOMPARE(decoded.tables, (QStringList{QStringLiteral("orders"), QStringLiteral("customers")}));

        // Backward-compatible clipboard MIME reads both single legacy JSON and multi-table array.
        std::unique_ptr<QMimeData> multiMime(quesail::ui::createTableClipboardMimeData(
            QStringLiteral("p1"), QStringLiteral("db1"), QStringLiteral("public"),
            QStringList{QStringLiteral("a"), QStringLiteral("b")}));
        QVERIFY(multiMime != nullptr);
        quesail::ui::TableClipboardPayload clip;
        QVERIFY(quesail::ui::readTableClipboardPayload(multiMime.get(), &clip));
        QCOMPARE(clip.tables, (QStringList{QStringLiteral("a"), QStringLiteral("b")}));

        QMimeData legacyMime;
        legacyMime.setData(QString::fromLatin1(quesail::ui::kTableClipboardMimeType),
                           R"({"profile":"p2","database":"d2","schema":"s2","table":"users"})");
        QVERIFY(quesail::ui::readTableClipboardPayload(&legacyMime, &clip));
        QCOMPARE(clip.profileId, QStringLiteral("p2"));
        QCOMPARE(clip.tables, (QStringList{QStringLiteral("users")}));

        // Target validation accepts writable SQL nodes and rejects read-only / group / non-relational nodes.
        QVector<ConnectionProfile> profiles;
        ConnectionProfile writable;
        writable.id = QStringLiteral("mysql1");
        writable.driver = DatabaseKind::MySQL;
        ConnectionProfile ro = writable;
        ro.id = QStringLiteral("mysql_ro");
        ro.readOnly = true;
        ConnectionProfile redis;
        redis.id = QStringLiteral("redis1");
        redis.driver = DatabaseKind::Redis;
        profiles << writable << ro << redis;

        QTreeWidgetItem okItem;
        okItem.setData(0, Qt::UserRole, QStringLiteral("mysql1"));
        CatalogNode okNode;
        okNode.kind = QStringLiteral("database");
        okNode.database = QStringLiteral("app");
        okItem.setData(0, Qt::UserRole + 2, QVariant::fromValue(okNode));
        QString outId, outDb, outSchema;
        QVERIFY(quesail::ui::resolveTableDropTarget(&okItem, profiles, &outId, &outDb, &outSchema));
        QCOMPARE(outId, QStringLiteral("mysql1"));
        QCOMPARE(outDb, QStringLiteral("app"));

        QTreeWidgetItem roItem;
        roItem.setData(0, Qt::UserRole, QStringLiteral("mysql_ro"));
        roItem.setData(0, Qt::UserRole + 2, QVariant::fromValue(okNode));
        QVERIFY(!quesail::ui::resolveTableDropTarget(&roItem, profiles, &outId, &outDb, &outSchema));

        QTreeWidgetItem redisItem;
        redisItem.setData(0, Qt::UserRole, QStringLiteral("redis1"));
        redisItem.setData(0, Qt::UserRole + 2, QVariant::fromValue(okNode));
        QVERIFY(!quesail::ui::resolveTableDropTarget(&redisItem, profiles, &outId, &outDb, &outSchema));

        QTreeWidgetItem groupItem;
        groupItem.setData(0, Qt::UserRole + 1, QStringLiteral("grp-1"));
        QVERIFY(!quesail::ui::resolveTableDropTarget(&groupItem, profiles, &outId, &outDb, &outSchema));
    }

    void dialogMissingParentInteractionAndConflictUx() {
        ConnectionProfile src;
        src.id = QStringLiteral("src");
        src.name = QStringLiteral("SrcMySQL");
        src.driver = DatabaseKind::MySQL;
        ConnectionProfile dst;
        dst.id = QStringLiteral("dst");
        dst.name = QStringLiteral("DstMySQL");
        dst.driver = DatabaseKind::MySQL;
        dst.environment = ConnectionEnvironment::Production;

        quesail::ui::DragCopyTablesDialog dlg(
            src, QStringLiteral("shop"), QString{}, QStringList{QStringLiteral("orders")},
            dst, QStringLiteral("shop_bak"), QString{});

        TableCopyDependencyReport report;
        report.valid = true;
        report.sameEngineFamily = true;
        report.targetExistingTables = QStringList{QStringLiteral("orders")};
        TableCopyTableEntry entry;
        entry.sourceTable = QStringLiteral("orders");
        entry.targetTable = QStringLiteral("orders");
        entry.targetExists = true;
        entry.missingExternalParents = QStringList{QStringLiteral("customers")};
        report.entries.push_back(entry);
        TableCopyMissingParent mp;
        mp.tableName = QStringLiteral("customers");
        mp.referencedByTables = QStringList{QStringLiteral("orders")};
        mp.depth = 1;
        report.missingExternalParents.push_back(mp);

        dlg.setAnalysisReport(report);
        dlg.show();
        QCoreApplication::processEvents();

        QVERIFY(dlg.missingParentsBannerVisible());
        QCOMPARE(dlg.selectedExternalFkPolicy(), TableCopyExternalFkPolicy::StripExternalForeignKeys);
        QCOMPARE(int(dlg.buildRequest().tables.size()), 1);

        // Checking the missing parent auto-switches to cascade-include and adds it to buildRequest().
        QVERIFY(dlg.missingParentsWidget() != nullptr);
        auto *parentChk = dlg.missingParentsWidget()->item(0, 0);
        QVERIFY(parentChk != nullptr);
        parentChk->setCheckState(Qt::Checked);
        QCOMPARE(dlg.selectedExternalFkPolicy(), TableCopyExternalFkPolicy::IncludeMissingParentsSchemaAndData);
        const auto req = dlg.buildRequest();
        QCOMPARE(int(req.tables.size()), 2);
        QCOMPARE(req.tables[0].sourceTable, QStringLiteral("customers"));
        QVERIFY(req.tables[0].cascadeParent);

        // Switching conflict policy updates buildRequest().conflictPolicy.
        const int renameIdx = dlg.conflictPolicySelect()->findData(int(TableCopyConflictPolicy::AutoRename));
        QVERIFY(renameIdx >= 0);
        dlg.conflictPolicySelect()->setCurrentIndex(renameIdx);
        QCOMPARE(dlg.selectedConflictPolicy(), TableCopyConflictPolicy::AutoRename);
        QCOMPARE(dlg.buildRequest().conflictPolicy, TableCopyConflictPolicy::AutoRename);
    }
};

QTEST_MAIN(TableDragCopyTest)
#include "table_drag_copy_test.moc"
