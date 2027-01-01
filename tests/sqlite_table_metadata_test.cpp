// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "../src/core/table_design_internal.hpp"
#include "quesail/catalog.hpp"
#include "quesail/data_generation.hpp"
#include "quesail/datagen_runtime.hpp"
#include "quesail/database.hpp"
#include "quesail/object_dependencies.hpp"
#include "quesail/object_management.hpp"
#include "quesail/table_actions.hpp"
#include "quesail/table_design.hpp"

#include <QFile>
#include <QTemporaryDir>
#include <QtTest>

using namespace quesail;

namespace {

ConnectionProfile makeTempSqlite(QTemporaryDir &dir, const QString &filename = QStringLiteral("test.db")) {
    ConnectionProfile profile;
    profile.driver = DatabaseKind::SQLite;
    profile.name = QStringLiteral("sqlite-meta-test");
    profile.database = dir.filePath(filename);
    QFile file(profile.database);
    if (!file.open(QIODevice::WriteOnly))
        throw std::runtime_error("Cannot create temp SQLite file");
    file.close();
    return profile;
}

void execSql(Database &db, const QString &sql) {
    const auto r = db.execute(sql, {}, cancellation());
    if (!r.error.isEmpty())
        throw std::runtime_error(r.error.toStdString());
}

void execDef(Database &db, const QString &sql) {
    const auto r = db.executeDefinition(sql, {}, cancellation());
    if (!r.error.isEmpty())
        throw std::runtime_error(r.error.toStdString());
}

CatalogNode tableNode(const QString &name, const QString &database = QStringLiteral("main"),
                      const QString &schema = QStringLiteral("main")) {
    CatalogNode node;
    node.kind = QStringLiteral("table");
    node.database = database;
    node.schema = schema;
    node.object = node.name = name;
    return node;
}

CatalogNode childFolder(const CatalogNode &table, const QString &kind) {
    CatalogNode folder = table;
    folder.kind = kind;
    folder.name = kind;
    return folder;
}

bool hasProperty(const CatalogObjectDetails &details, const QString &key, const QString &expected) {
    for (const auto &pair : details.properties) {
        if (pair.first == key && pair.second == expected)
            return true;
    }
    return false;
}

bool hasEdge(const CatalogDependencyResult &result, const QString &from, const QString &to,
             const QString &fromKind = {}, const QString &toKind = {}) {
    for (const auto &edge : result.edges) {
        if (edge.dependent.object == from && edge.referenced.object == to &&
            (fromKind.isEmpty() || edge.dependent.kind == fromKind) &&
            (toKind.isEmpty() || edge.referenced.kind == toKind)) {
            return true;
        }
    }
    return false;
}

} // namespace

class SqliteTableMetadataTest final : public QObject {
    Q_OBJECT

private slots:
    void initTestCase() { quesail::installDatagenRuntimeHooks(); }
    void parsesCommentsQuotingConstraintsAndGeneratedColumns() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto profile = makeTempSqlite(dir);
        auto db = connectDatabase(profile);

        execSql(*db, QStringLiteral(
            "CREATE TABLE parents (\n"
            "  id INTEGER PRIMARY KEY\n"
            ")"));
        execSql(*db, QStringLiteral(
            "CREATE TABLE orders (\n"
            "  -- leading comment with (parens) and, comma\n"
            "  \"id\" INTEGER PRIMARY KEY AUTOINCREMENT, /* inline pk */\n"
            "  `user_name` TEXT COLLATE NOCASE NOT NULL,\n"
            "  [order_code] TEXT CONSTRAINT uq_code UNIQUE,\n"
            "  'status' TEXT CONSTRAINT ck_status CHECK (status IN ('open','closed')),\n"
            "  \"check\" TEXT DEFAULT (CASE WHEN 1=1 THEN 'CHECK' ELSE 'UNIQUE' END),\n"
            "  parent_id INTEGER CONSTRAINT fk_parent REFERENCES parents(id) ON DELETE CASCADE NOT NULL CHECK (parent_id > 0),\n"
            "  other_parent_id INTEGER,\n"
            "  qty INTEGER NOT NULL DEFAULT 1,\n"
            "  price REAL NOT NULL DEFAULT 0.0,\n"
            "  line_total REAL GENERATED ALWAYS AS (qty * price) STORED,\n"
            "  line_label TEXT GENERATED ALWAYS AS ([order_code] || ':' || (qty + 1)) VIRTUAL,\n"
            "  CONSTRAINT fk_multi FOREIGN KEY (/* fk comment */ other_parent_id) REFERENCES parents(/* id comment */ id) ON UPDATE SET NULL\n"
            "  -- trailing comment before close paren\n"
            ")"));
        execSql(*db, QStringLiteral(
            "CREATE TABLE kv_strict (\n"
            "  k TEXT PRIMARY KEY,\n"
            "  v TEXT NOT NULL\n"
            ") STRICT, WITHOUT ROWID"));
        execSql(*db, QStringLiteral(
            "CREATE INDEX idx_orders_user ON orders (user_name)"));
        execDef(*db, QStringLiteral(
            "-- trigger leading comment\n"
            "CREATE TRIGGER trg_orders_ai AFTER INSERT ON orders BEGIN\n"
            "  SELECT 1;\n"
            "END"));

        const auto orders = readTableDefinition(*db, profile, tableNode(QStringLiteral("orders")), cancellation(), true);
        QVERIFY(orders.detailsLoaded);
        QCOMPARE(orders.columns.size(), 11);

        auto findCol = [&](const QString &name) -> const TableColumn * {
            for (const auto &c : orders.columns) {
                if (c.name == name)
                    return &c;
            }
            return nullptr;
        };
        const auto *idCol = findCol(QStringLiteral("id"));
        QVERIFY(idCol != nullptr);
        QVERIFY(idCol->primaryKey > 0);
        QVERIFY(idCol->autoIncrement);

        const auto *userCol = findCol(QStringLiteral("user_name"));
        QVERIFY(userCol != nullptr);
        QCOMPARE(userCol->collation, QStringLiteral("NOCASE"));

        const auto *checkCol = findCol(QStringLiteral("check"));
        QVERIFY(checkCol != nullptr);
        QVERIFY(checkCol->generatedExpression.isEmpty());

        const auto *totalCol = findCol(QStringLiteral("line_total"));
        QVERIFY(totalCol != nullptr);
        QCOMPARE(totalCol->generation, QStringLiteral("STORED"));
        QVERIFY(totalCol->generatedExpression.contains(QStringLiteral("qty * price")));

        const auto *labelCol = findCol(QStringLiteral("line_label"));
        QVERIFY(labelCol != nullptr);
        QCOMPARE(labelCol->generation, QStringLiteral("VIRTUAL"));
        QVERIFY(labelCol->generatedExpression.contains(QStringLiteral("order_code")));

        auto hasObj = [&](TableObjectKind kind, const QString &name) {
            for (const auto &o : orders.objects) {
                if (o.kind == kind && o.name == name)
                    return true;
            }
            return false;
        };
        QVERIFY(hasObj(TableObjectKind::Index, QStringLiteral("uq_code")));
        QVERIFY(hasObj(TableObjectKind::Index, QStringLiteral("idx_orders_user")));
        QVERIFY(hasObj(TableObjectKind::Check, QStringLiteral("ck_status")));
        QVERIFY(hasObj(TableObjectKind::ForeignKey, QStringLiteral("fk_parent")));
        QVERIFY(hasObj(TableObjectKind::ForeignKey, QStringLiteral("fk_multi")));
        QVERIFY(hasObj(TableObjectKind::Trigger, QStringLiteral("trg_orders_ai")));

        // Verify inline FK + trailing CHECK were both parsed
        int checkCount = 0;
        for (const auto &o : orders.objects) {
            if (o.kind == TableObjectKind::Check)
                ++checkCount;
        }
        QCOMPARE(checkCount, 2);

        // Verify STRICT and WITHOUT ROWID table options
        const auto kv = readTableDefinition(*db, profile, tableNode(QStringLiteral("kv_strict")), cancellation(), true);
        QVERIFY(kv.strict);
        QVERIFY(kv.withoutRowid);

        // Verify catalog folders all expand cleanly
        const auto base = tableNode(QStringLiteral("orders"));
        for (const QString &folder : {QStringLiteral("columns"), QStringLiteral("indexes"),
                                      QStringLiteral("foreignKeys"), QStringLiteral("checks"),
                                      QStringLiteral("triggers")}) {
            const auto cat = loadCatalog(*db, profile, childFolder(base, folder), cancellation());
            QVERIFY2(cat.error.isEmpty(), qPrintable(folder + QStringLiteral(": ") + cat.error));
        }
    }

    void virtualTableDoesNotFailMetadataOrCatalogFolders() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto profile = makeTempSqlite(dir);
        auto db = connectDatabase(profile);

        execSql(*db, QStringLiteral(
            "CREATE VIRTUAL TABLE docs USING fts5(title, body, tokenize='unicode61')"));

        const auto docs = readTableDefinition(*db, profile, tableNode(QStringLiteral("docs")), cancellation(), true);
        QVERIFY(docs.detailsLoaded);
        QVERIFY(docs.columns.size() >= 2);
        QVERIFY(!docs.columns.first().protectedReason.isEmpty());

        const auto base = tableNode(QStringLiteral("docs"));
        for (const QString &folder : {QStringLiteral("columns"), QStringLiteral("indexes"),
                                      QStringLiteral("foreignKeys"), QStringLiteral("checks")}) {
            const auto cat = loadCatalog(*db, profile, childFolder(base, folder), cancellation());
            QVERIFY2(cat.error.isEmpty(), qPrintable(folder + QStringLiteral(": ") + cat.error));
        }
    }

    void detailedParseErrorIncludesTableNameTokenAndSnippet() {
        // Case 1: unknown column not in d.columns
        {
            TableDefinition def;
            def.node.object = QStringLiteral("broken_tbl");
            def.rawSql = QStringLiteral("CREATE TABLE broken_tbl (id INTEGER PRIMARY KEY, ghost_col TEXT)");
            TableColumn id;
            id.name = QStringLiteral("id");
            id.type = QStringLiteral("INTEGER");
            def.columns << id;
            bool threw = false;
            try {
                design::parseSqliteTableDdl(def);
            } catch (const std::exception &e) {
                threw = true;
                const QString msg = QString::fromUtf8(e.what());
                QVERIFY2(msg.contains(QStringLiteral("broken_tbl")), qPrintable(msg));
                QVERIFY2(msg.contains(QStringLiteral("ghost_col")), qPrintable(msg));
                QVERIFY2(msg.contains(QStringLiteral("ghost_col TEXT")), qPrintable(msg));
                QVERIFY2(msg != QStringLiteral("无法完整解析 SQLite 字段定义"), qPrintable(msg));
            }
            QVERIFY(threw);
        }
        // Case 2: empty d.columns
        {
            TableDefinition def;
            def.node.object = QStringLiteral("empty_cols_tbl");
            def.rawSql = QStringLiteral("CREATE TABLE empty_cols_tbl (id INTEGER)");
            bool threw = false;
            try {
                design::parseSqliteTableDdl(def);
            } catch (const std::exception &e) {
                threw = true;
                const QString msg = QString::fromUtf8(e.what());
                QVERIFY2(msg.contains(QStringLiteral("empty_cols_tbl")), qPrintable(msg));
                QVERIFY2(msg.contains(QStringLiteral("PRAGMA table_xinfo")), qPrintable(msg));
            }
            QVERIFY(threw);
        }
        // Case 3: unclosed generated expression parenthesis
        {
            TableDefinition def;
            def.node.object = QStringLiteral("gen_tbl");
            def.rawSql = QStringLiteral("CREATE TABLE gen_tbl (a INT, b INT GENERATED ALWAYS AS (a + 1 STORED)");
            TableColumn a;
            a.name = QStringLiteral("a");
            TableColumn b;
            b.name = QStringLiteral("b");
            def.columns << a << b;
            bool threw = false;
            try {
                design::parseSqliteTableDdl(def);
            } catch (const std::exception &e) {
                threw = true;
                const QString msg = QString::fromUtf8(e.what());
                QVERIFY2(msg.contains(QStringLiteral("gen_tbl")), qPrintable(msg));
                QVERIFY2(msg.contains(QStringLiteral("b")), qPrintable(msg));
            }
            QVERIFY(threw);
        }
        // Case 4: CREATE TABLE without (...) block
        {
            TableDefinition def;
            def.node.object = QStringLiteral("no_paren_tbl");
            def.rawSql = QStringLiteral("CREATE TABLE no_paren_tbl AS SELECT 1");
            bool threw = false;
            try {
                design::parseSqliteTableDdl(def);
            } catch (const std::exception &e) {
                threw = true;
                const QString msg = QString::fromUtf8(e.what());
                QVERIFY2(msg.contains(QStringLiteral("no_paren_tbl")), qPrintable(msg));
                QVERIFY2(msg.contains(QStringLiteral("SELECT 1")), qPrintable(msg));
            }
            QVERIFY(threw);
        }
    }

    void catalogColumnsIndexesAndPropertiesShowPrimaryKey() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto profile = makeTempSqlite(dir);
        auto db = connectDatabase(profile);

        execSql(*db, QStringLiteral(
            "CREATE TABLE single_pk ( -- comment\n"
            "  id INTEGER PRIMARY KEY,\n"
            "  title TEXT\n"
            ")"));
        execSql(*db, QStringLiteral(
            "CREATE TABLE untyped_pk (id PRIMARY KEY, val)"));
        execSql(*db, QStringLiteral(
            "CREATE TABLE comp_pk (a INT, b INT, note TEXT, PRIMARY KEY (a, b))"));

        for (const QString &tbl : {QStringLiteral("single_pk"), QStringLiteral("untyped_pk"), QStringLiteral("comp_pk")}) {
            const auto base = tableNode(tbl);
            const auto cols = loadCatalog(*db, profile, childFolder(base, QStringLiteral("columns")), cancellation());
            QVERIFY2(cols.error.isEmpty(), qPrintable(cols.error));
            QVERIFY(!cols.nodes.isEmpty());

            bool sawPk = false;
            bool sawNonPk = false;
            for (const auto &c : cols.nodes) {
                const bool isPkCol = (c.name == QStringLiteral("id") || c.name == QStringLiteral("a") || c.name == QStringLiteral("b"));
                QCOMPARE(c.tableProperties.value(QStringLiteral("primaryKeyColumn")).toBool(), isPkCol);
                if (isPkCol) {
                    sawPk = true;
                    QVERIFY2(c.detail.contains(QStringLiteral("PRIMARY KEY")), qPrintable(c.detail));
                } else {
                    sawNonPk = true;
                    QVERIFY(!c.detail.contains(QStringLiteral("PRIMARY KEY")));
                }
            }
            QVERIFY(sawPk && sawNonPk);

            const auto idxs = loadCatalog(*db, profile, childFolder(base, QStringLiteral("indexes")), cancellation());
            QVERIFY2(idxs.error.isEmpty(), qPrintable(idxs.error));
            bool hasPkNode = false;
            for (const auto &idx : idxs.nodes) {
                if (idx.kind == QStringLiteral("primaryKey"))
                    hasPkNode = true;
            }
            QVERIFY2(hasPkNode, qPrintable(tbl + QStringLiteral(" missing primaryKey node in indexes")));
        }

        const auto tblDetails = readCatalogObjectDetails(*db, profile, tableNode(QStringLiteral("comp_pk")), cancellation());
        QVERIFY2(tblDetails.error.isEmpty(), qPrintable(tblDetails.error));
        QVERIFY(hasProperty(tblDetails, QStringLiteral("主键"), QStringLiteral("a, b")));

        auto pkColNode = tableNode(QStringLiteral("comp_pk"));
        pkColNode.kind = QStringLiteral("column");
        pkColNode.name = QStringLiteral("b");
        const auto pkDetails = readCatalogObjectDetails(*db, profile, pkColNode, cancellation());
        QVERIFY2(pkDetails.error.isEmpty(), qPrintable(pkDetails.error));
        QVERIFY(hasProperty(pkDetails, QStringLiteral("是否主键"), QStringLiteral("是")));
        QVERIFY(hasProperty(pkDetails, QStringLiteral("主键顺序"), QStringLiteral("2")));

        auto nonPkColNode = pkColNode;
        nonPkColNode.name = QStringLiteral("note");
        const auto nonPkDetails = readCatalogObjectDetails(*db, profile, nonPkColNode, cancellation());
        QVERIFY2(nonPkDetails.error.isEmpty(), qPrintable(nonPkDetails.error));
        QVERIFY(hasProperty(nonPkDetails, QStringLiteral("是否主键"), QStringLiteral("否")));
    }

    void dependenciesAndDependentsWorkWithRealCatalogNodes() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto profile = makeTempSqlite(dir);
        auto db = connectDatabase(profile);

        execSql(*db, QStringLiteral("CREATE TABLE customers (id INTEGER PRIMARY KEY)"));
        execSql(*db, QStringLiteral(
            "CREATE TABLE orders (\n"
            "  -- fk comment\n"
            "  id INTEGER PRIMARY KEY,\n"
            "  customer_id INTEGER REFERENCES customers(id)\n"
            ")"));
        execSql(*db, QStringLiteral("CREATE TABLE audit_log (id INTEGER)"));
        execSql(*db, QStringLiteral(
            "CREATE VIEW order_view AS SELECT o.id, c.id AS cid FROM orders o JOIN customers c ON c.id = o.customer_id"));
        execSql(*db, QStringLiteral(
            "CREATE VIEW nested_view AS SELECT * FROM order_view"));
        execDef(*db, QStringLiteral(
            "CREATE TRIGGER trg_orders AFTER UPDATE ON orders BEGIN "
            "INSERT INTO audit_log(id) VALUES (NEW.id); END"));

        // Use real catalog node returned by loadCatalog (database="main", schema="main")
        CatalogNode tablesFolder;
        tablesFolder.kind = QStringLiteral("tables");
        tablesFolder.database = QStringLiteral("main");
        tablesFolder.schema = QStringLiteral("main");
        const auto tables = loadCatalog(*db, profile, tablesFolder, cancellation());
        QVERIFY2(tables.error.isEmpty(), qPrintable(tables.error));
        CatalogNode ordersNode;
        for (const auto &n : tables.nodes) {
            if (n.object == QStringLiteral("orders"))
                ordersNode = n;
        }
        QVERIFY(!ordersNode.object.isEmpty());

        const auto direct = readCatalogDependencies(*db, profile, ordersNode, false, cancellation());
        QVERIFY2(direct.error.isEmpty(), qPrintable(direct.error));
        QVERIFY(hasEdge(direct, QStringLiteral("orders"), QStringLiteral("customers"), QStringLiteral("table"), QStringLiteral("table")));
        QVERIFY(hasEdge(direct, QStringLiteral("order_view"), QStringLiteral("orders"), QStringLiteral("view"), QStringLiteral("table")));
        QVERIFY(hasEdge(direct, QStringLiteral("trg_orders"), QStringLiteral("orders"), QStringLiteral("trigger"), QStringLiteral("table")));

        // Verify legacy caller with empty database/schema still works
        CatalogNode legacyNode;
        legacyNode.kind = QStringLiteral("table");
        legacyNode.object = legacyNode.name = QStringLiteral("orders");
        const auto legacy = readCatalogDependencies(*db, profile, legacyNode, false, cancellation());
        QVERIFY2(legacy.error.isEmpty(), qPrintable(legacy.error));
        QVERIFY(hasEdge(legacy, QStringLiteral("orders"), QStringLiteral("customers")));
        QVERIFY(hasEdge(legacy, QStringLiteral("order_view"), QStringLiteral("orders")));

        // Complete graph resolves nested_view -> order_view with kind == "view"
        const auto complete = readCatalogDependencies(*db, profile, ordersNode, true, cancellation());
        QVERIFY2(complete.error.isEmpty(), qPrintable(complete.error));
        QVERIFY(hasEdge(complete, QStringLiteral("nested_view"), QStringLiteral("order_view"), QStringLiteral("view"), QStringLiteral("view")));
    }

    void dataGenerationWorksOnCommentedSqliteTable() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto profile = makeTempSqlite(dir);
        auto db = connectDatabase(profile);

        execSql(*db, QStringLiteral(
            "CREATE TABLE gen_orders (\n"
            "  -- primary key comment\n"
            "  id INTEGER PRIMARY KEY AUTOINCREMENT,\n"
            "  qty INTEGER NOT NULL DEFAULT 1 CHECK (qty > 0),\n"
            "  price REAL NOT NULL DEFAULT 10.0,\n"
            "  total REAL GENERATED ALWAYS AS (qty * price) STORED\n"
            ")"));

        const auto node = tableNode(QStringLiteral("gen_orders"));
        const auto def = readTableDefinition(*db, profile, node, cancellation(), true);
        QVERIFY(def.detailsLoaded);
        const auto rules = suggestedGenerationRules(def, DatabaseKind::SQLite);
        QVERIFY(!rules.isEmpty());

        TableTask task;
        task.action = TableAction::GenerateData;
        task.node = node;
        task.maxRows = 5;
        task.generation.seed = 42;
        task.generation.preview = false;
        task.generationRules = rules;

        const auto result = runTableTask(profile, task, cancellation());
        QVERIFY2(result.error.isEmpty(), qPrintable(result.error));

        const auto count = db->execute(QStringLiteral("SELECT COUNT(*) FROM gen_orders"), {}, cancellation());
        QVERIFY2(count.error.isEmpty(), qPrintable(count.error));
        QCOMPARE(count.rows.at(0).at(0).toInt(), 5);
    }
};

QTEST_MAIN(SqliteTableMetadataTest)
#include "sqlite_table_metadata_test.moc"
