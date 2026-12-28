// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/schema_data_compare.hpp"
#include "quesail/database.hpp"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QtTest>
#include <stdexcept>

using namespace quesail;

namespace {

ConnectionProfile sqliteProfile(const QString &path) {
    QFile f(path);
    if (!f.exists()) {
        if (!f.open(QIODevice::WriteOnly))
            throw std::runtime_error(f.errorString().toStdString());
        f.close();
    }
    ConnectionProfile profile;
    profile.driver = DatabaseKind::SQLite;
    profile.database = path;
    profile.name = QFileInfo(path).baseName();
    return profile;
}

CatalogNode sqliteScopeNode() {
    CatalogNode node;
    node.kind = QStringLiteral("schema");
    node.schema = QStringLiteral("main");
    node.name = QStringLiteral("main");
    return node;
}

CatalogNode tableNode(const QString &name, const QString &schema = QStringLiteral("main")) {
    CatalogNode node;
    node.kind = QStringLiteral("table");
    node.schema = schema;
    node.name = name;
    node.object = name;
    return node;
}

void execSql(Database &db, const QString &sql) {
    const auto res = db.execute(sql, {}, cancellation());
    if (!res.error.isEmpty())
        throw std::runtime_error((res.error + QLatin1Char('\n') + sql).toStdString());
}

} // namespace

class SchemaDataCompareTest final : public QObject {
    Q_OBJECT

private slots:
    void tablePairingMappingsAndWildcards() {
        const QVector<CatalogNode> src{
            tableNode(QStringLiteral("Users")),
            tableNode(QStringLiteral("orders")),
            tableNode(QStringLiteral("legacy_src")),
            tableNode(QStringLiteral("audit_2025")),
            tableNode(QStringLiteral("tmp_cache")),
        };
        const QVector<CatalogNode> dst{
            tableNode(QStringLiteral("users")),
            tableNode(QStringLiteral("ORDERS")),
            tableNode(QStringLiteral("new_dst")),
            tableNode(QStringLiteral("only_dst")),
            tableNode(QStringLiteral("tmp_cache")),
        };

        SchemaDataCompareOptions opts;
        opts.caseInsensitiveTableNames = true;
        opts.tableMappings.append(qMakePair(QStringLiteral("legacy_src"), QStringLiteral("new_dst")));
        opts.excludedTables = QStringList{QStringLiteral("tmp_*")};

        const auto pairs = pairSchemaTables(src, dst, opts);
        QCOMPARE(pairs.size(), 5);

        auto findPair = [&](const QString &srcName, const QString &dstName) -> bool {
            for (const auto &p : pairs) {
                if (p.sourceTable.object == srcName && p.targetTable.object == dstName)
                    return true;
            }
            return false;
        };
        QVERIFY(findPair(QStringLiteral("Users"), QStringLiteral("users")));
        QVERIFY(findPair(QStringLiteral("orders"), QStringLiteral("ORDERS")));
        QVERIFY(findPair(QStringLiteral("legacy_src"), QStringLiteral("new_dst")));
        QVERIFY(findPair(QStringLiteral("audit_2025"), QString{}));
        QVERIFY(findPair(QString{}, QStringLiteral("only_dst")));

        // Include filter
        opts.includedTables = QStringList{QStringLiteral("user*"), QStringLiteral("orders")};
        const auto filtered = pairSchemaTables(src, dst, opts);
        QCOMPARE(filtered.size(), 2);
    }

    void foreignKeyTopologicalOrderingAndCycleDetection() {
        QHash<QString, QStringList> fkMap;
        fkMap.insert(QStringLiteral("main.items"), QStringList{QStringLiteral("orders")});
        fkMap.insert(QStringLiteral("main.orders"), QStringList{QStringLiteral("users")});
        fkMap.insert(QStringLiteral("main.users"), QStringList{});

        QStringList cycles;
        const QStringList order = orderTablesByForeignKeys(
            QStringList{QStringLiteral("main.items"), QStringLiteral("main.orders"), QStringLiteral("main.users")},
            fkMap, &cycles);
        QVERIFY(cycles.isEmpty());
        QCOMPARE(order, (QStringList{QStringLiteral("main.users"), QStringLiteral("main.orders"), QStringLiteral("main.items")}));

        // Cycle A <-> B plus independent C
        QHash<QString, QStringList> cyclic;
        cyclic.insert(QStringLiteral("a"), QStringList{QStringLiteral("b")});
        cyclic.insert(QStringLiteral("b"), QStringList{QStringLiteral("a")});
        cyclic.insert(QStringLiteral("c"), QStringList{});
        const QStringList cyclicOrder = orderTablesByForeignKeys(
            QStringList{QStringLiteral("a"), QStringLiteral("b"), QStringLiteral("c")},
            cyclic, &cycles);
        QCOMPARE(cyclicOrder.size(), 3);
        QCOMPARE(cyclicOrder.first(), QStringLiteral("c"));
        QCOMPARE(cycles, (QStringList{QStringLiteral("a"), QStringLiteral("b")}));
    }

    void endToEndWholeSchemaCompareSyncAndRollbackWithForeignKeys() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto src = sqliteProfile(QDir(dir.path()).filePath(QStringLiteral("schema_src.db")));
        const auto dst = sqliteProfile(QDir(dir.path()).filePath(QStringLiteral("schema_dst.db")));
        const auto scope = sqliteScopeNode();

        auto createCommonSchema = [](Database &db) {
            execSql(db, QStringLiteral("PRAGMA foreign_keys = ON"));
            execSql(db, QStringLiteral("CREATE TABLE users (id INTEGER PRIMARY KEY, name TEXT NOT NULL)"));
            execSql(db, QStringLiteral(
                "CREATE TABLE orders (id INTEGER PRIMARY KEY, user_id INTEGER NOT NULL, total REAL, "
                "FOREIGN KEY (user_id) REFERENCES users(id))"));
            execSql(db, QStringLiteral(
                "CREATE TABLE order_items (id INTEGER PRIMARY KEY, order_id INTEGER NOT NULL, sku TEXT, "
                "FOREIGN KEY (order_id) REFERENCES orders(id))"));
            execSql(db, QStringLiteral("CREATE TABLE settings (k TEXT PRIMARY KEY, v TEXT)"));
            execSql(db, QStringLiteral("CREATE TABLE logs_no_pk (msg TEXT)"));
        };

        {
            auto db = connectDatabase(src);
            createCommonSchema(*db);
            execSql(*db, QStringLiteral("CREATE TABLE src_only_tbl (id INTEGER PRIMARY KEY)"));
            execSql(*db, QStringLiteral("INSERT INTO users VALUES (1, 'Alice'), (2, 'Bob')"));
            execSql(*db, QStringLiteral("INSERT INTO orders VALUES (10, 1, 100.0), (20, 2, 250.5)"));
            execSql(*db, QStringLiteral("INSERT INTO order_items VALUES (100, 10, 'SKU-A'), (200, 20, 'SKU-B')"));
            execSql(*db, QStringLiteral("INSERT INTO settings VALUES ('theme', 'light')"));
            execSql(*db, QStringLiteral("INSERT INTO logs_no_pk VALUES ('s1')"));
        }
        {
            auto db = connectDatabase(dst);
            createCommonSchema(*db);
            execSql(*db, QStringLiteral("CREATE TABLE dst_only_tbl (id INTEGER PRIMARY KEY)"));
            execSql(*db, QStringLiteral("INSERT INTO users VALUES (1, 'Alice-Old'), (3, 'Charlie')"));
            execSql(*db, QStringLiteral("INSERT INTO orders VALUES (10, 1, 90.0), (30, 3, 55.0)"));
            execSql(*db, QStringLiteral("INSERT INTO order_items VALUES (100, 10, 'SKU-A'), (300, 30, 'SKU-C')"));
            execSql(*db, QStringLiteral("INSERT INTO settings VALUES ('theme', 'light')"));
            execSql(*db, QStringLiteral("INSERT INTO logs_no_pk VALUES ('d1')"));
        }

        int progressCalls = 0;
        const SchemaDataCompareResult initial = compareSchemaData(
            src, scope, dst, scope, {},
            [&](const SchemaDataCompareProgress &) { ++progressCalls; },
            cancellation());
        QVERIFY(!initial.cancelled);
        QVERIFY(!initial.truncated);
        QVERIFY(progressCalls > 0);
        QCOMPARE(initial.tables.size(), 7);
        QCOMPARE(initial.identicalTables, 1); // settings
        QCOMPARE(initial.differentTables, 3); // users, orders, order_items
        QCOMPARE(initial.onlyInSourceTables, 1); // src_only_tbl
        QCOMPARE(initial.onlyInTargetTables, 1); // dst_only_tbl
        QCOMPARE(initial.skippedTables, 1); // logs_no_pk
        QCOMPARE(initial.errorTables, 0);

        auto statusOf = [&](const QString &name) -> SchemaDataTableStatus {
            for (const auto &t : initial.tables) {
                if (t.tableName == name)
                    return t.status;
            }
            return SchemaDataTableStatus::Error;
        };
        QCOMPARE(statusOf(QStringLiteral("settings")), SchemaDataTableStatus::Identical);
        QCOMPARE(statusOf(QStringLiteral("logs_no_pk")), SchemaDataTableStatus::NoPrimaryKey);
        QCOMPARE(statusOf(QStringLiteral("src_only_tbl")), SchemaDataTableStatus::OnlyInSource);
        QCOMPARE(statusOf(QStringLiteral("dst_only_tbl")), SchemaDataTableStatus::OnlyInTarget);

        // Select all diff tables
        QVector<SchemaDataSyncSelection> selections;
        for (int i = 0; i < int(initial.tables.size()); ++i) {
            if (initial.tables.at(i).status == SchemaDataTableStatus::Different)
                selections.append(SchemaDataSyncSelection{i, {}});
        }
        const SchemaDataSyncBundle bundle = generateSchemaDataSyncBundle(dst, initial, selections);
        QCOMPARE(bundle.syncedTableCount, 3);
        QCOMPARE(bundle.tableOrder, (QStringList{QStringLiteral("main.users"), QStringLiteral("main.orders"), QStringLiteral("main.order_items")}));
        QCOMPARE(bundle.insertCount, 3);
        QCOMPARE(bundle.updateCount, 2);
        QCOMPARE(bundle.deleteCount, 3);
        QVERIFY(bundle.rollbackScript.contains(QStringLiteral("users")));

        // Execute forward sync with FK enforcement ON
        ConnectionProfile dstFk = dst;
        dstFk.sqlite.foreignKeys = true;
        const auto applyRes = applyDataSyncSql(dstFk, bundle.forwardStatements, 20);
        QVERIFY2(applyRes.error.isEmpty(), qPrintable(applyRes.error));
        QCOMPARE(applyRes.appliedStatements, 8);

        // Verify all 3 tables are now identical
        const SchemaDataCompareResult afterSync = compareSchemaData(src, scope, dst, scope);
        QCOMPARE(afterSync.differentTables, 0);
        QCOMPARE(afterSync.identicalTables, 4);

        // Rollback with FK enforcement ON and confirm diffs return
        const auto rollbackRes = applyDataSyncSql(dstFk, bundle.rollbackStatements, 20);
        QVERIFY2(rollbackRes.error.isEmpty(), qPrintable(rollbackRes.error));
        const SchemaDataCompareResult afterRollback = compareSchemaData(src, scope, dst, scope);
        QCOMPARE(afterRollback.differentTables, 3);
        QCOMPARE(afterRollback.totalOnlyInSourceRows, initial.totalOnlyInSourceRows);
        QCOMPARE(afterRollback.totalOnlyInTargetRows, initial.totalOnlyInTargetRows);
        QCOMPARE(afterRollback.totalDifferentRows, initial.totalDifferentRows);

        const QString report = formatSchemaDataCompareReportMarkdown(initial, QStringLiteral("src"), QStringLiteral("dst"), &bundle);
        QVERIFY(report.contains(QStringLiteral("users")));
        QVERIFY(report.contains(QStringLiteral("main.users -> main.orders -> main.order_items")));
    }

    void globalDiffBudgetStopsFurtherTablesAndSupportsCancel() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto src = sqliteProfile(QDir(dir.path()).filePath(QStringLiteral("b_src.db")));
        const auto dst = sqliteProfile(QDir(dir.path()).filePath(QStringLiteral("b_dst.db")));
        const auto scope = sqliteScopeNode();

        {
            auto db = connectDatabase(src);
            execSql(*db, QStringLiteral("CREATE TABLE a (id INTEGER PRIMARY KEY, v TEXT)"));
            execSql(*db, QStringLiteral("CREATE TABLE b (id INTEGER PRIMARY KEY, v TEXT)"));
            execSql(*db, QStringLiteral("INSERT INTO a VALUES (1,'x'),(2,'y'),(3,'z')"));
            execSql(*db, QStringLiteral("INSERT INTO b VALUES (1,'p'),(2,'q')"));
        }
        {
            auto db = connectDatabase(dst);
            execSql(*db, QStringLiteral("CREATE TABLE a (id INTEGER PRIMARY KEY, v TEXT)"));
            execSql(*db, QStringLiteral("CREATE TABLE b (id INTEGER PRIMARY KEY, v TEXT)"));
        }

        SchemaDataCompareOptions opts;
        opts.maxTotalDiffRows = 2; // Exceeded after table 'a' (3 diff rows)
        const auto budgetRes = compareSchemaData(src, scope, dst, scope, opts);
        QVERIFY(budgetRes.budgetExceeded);
        QVERIFY(budgetRes.truncated);
        QCOMPARE(budgetRes.skippedTables, 1);

        auto preCancel = cancellation();
        preCancel->store(true);
        const auto cancelRes = compareSchemaData(src, scope, dst, scope, {}, {}, preCancel);
        QVERIFY(cancelRes.cancelled);
    }
};

QTEST_MAIN(SchemaDataCompareTest)
#include "schema_data_compare_test.moc"
