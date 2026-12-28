// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "editor.hpp"
#include "main_window.hpp"
#include "navigation_pane.hpp"
#include "query_pane.hpp"
#include "sqlite_fixture.hpp"
#include "quesail/catalog.hpp"
#include "quesail/database.hpp"
#include "quesail/local_store.hpp"
#include "quesail/object_management.hpp"
#include "quesail/profile_store.hpp"

#include <QApplication>
#include <QBuffer>
#include <QMenu>
#include <QTabWidget>
#include <QTemporaryDir>
#include <QTimer>
#include <QTreeWidget>
#include <QtTest/QtTest>

using namespace quesail;

namespace {

CatalogNode makeNode(const QString& kind, const QString& db, const QString& schema, const QString& name) {
    CatalogNode n;
    n.kind = kind;
    n.database = db;
    n.schema = schema;
    n.name = name;
    n.object = name;
    return n;
}

QString runBatchSql(const ConnectionProfile& profile, const QVector<CatalogNode>& nodes,
                    ObjectBatchSqlKind kind, qint64 byteLimit = 0) {
    QBuffer buf;
    buf.open(QIODevice::WriteOnly);
    const auto token = cancellation();
    writeCatalogBatchSql(profile, nodes, kind, buf, {token, {}}, byteLimit);
    return QString::fromUtf8(buf.data());
}

QStringList menuTitles(QMenu* menu) {
    QStringList out;
    if (!menu)
        return out;
    for (auto* a : menu->actions()) {
        if (!a->isSeparator() && !a->text().isEmpty())
            out << a->text();
    }
    return out;
}

QString withSqliteFixture(const QString& dir) {
    ConnectionProfile profile;
    profile.id = QStringLiteral("sqlite-batch-fixture");
    profile.name = QStringLiteral("SQLite Batch Fixture");
    profile.driver = DatabaseKind::SQLite;
    profile.database = quesail::test::sqliteFixture(dir);
    ProfileStore(localStorePath(dir)).save({profile});
    return dir;
}

} // namespace

class ObjectBatchSqlTest final : public QObject {
    Q_OBJECT

private slots:
    void capabilityMatrixAndMenuTitles() {
        const QVector<DatabaseKind> truncateSupported{
            DatabaseKind::MySQL,
            DatabaseKind::PostgreSQL,
            DatabaseKind::Oracle,
            DatabaseKind::Dameng,
            DatabaseKind::SQLServer,
            DatabaseKind::Doris,
            DatabaseKind::StarRocks,
            DatabaseKind::ClickHouse,
            DatabaseKind::Db2,
            DatabaseKind::DuckDb,
            DatabaseKind::Snowflake,
            DatabaseKind::BigQuery,
            DatabaseKind::Teradata
        };
        for (int i = 0; i < int(truncateSupported.size()); ++i) {
            const auto k = truncateSupported.at(i);
            QVERIFY2(supportsObjectBatchSql(k, QStringLiteral("table"), ObjectBatchSqlKind::Truncate),
                     qPrintable(databaseKindKey(k)));
            QVERIFY2(supportsObjectBatchSql(k, QStringLiteral("table"), ObjectBatchSqlKind::Drop),
                     qPrintable(databaseKindKey(k)));
            const QString expectedTitle = (k == DatabaseKind::Teradata)
                                              ? QStringLiteral("DELETE ALL")
                                              : QStringLiteral("TRUNCATE");
            QCOMPARE(objectBatchSqlMenuTitle(k, QStringLiteral("table"), ObjectBatchSqlKind::Truncate),
                     expectedTitle);
            QCOMPARE(objectBatchSqlMenuTitle(k, QStringLiteral("table"), ObjectBatchSqlKind::Drop),
                     QStringLiteral("DROP"));
            QVERIFY(!supportsObjectBatchSql(k, QStringLiteral("view"), ObjectBatchSqlKind::Truncate));
            QVERIFY(!supportsObjectBatchSql(k, QStringLiteral("function"), ObjectBatchSqlKind::Truncate));
            QVERIFY(!supportsObjectBatchSql(k, QStringLiteral("procedure"), ObjectBatchSqlKind::Truncate));
            QVERIFY(!supportsObjectBatchSql(k, QStringLiteral("trigger"), ObjectBatchSqlKind::Truncate));
            QVERIFY(!supportsObjectBatchSql(k, QStringLiteral("sequence"), ObjectBatchSqlKind::Truncate));
        }

        const QVector<DatabaseKind> noTruncate{
            DatabaseKind::SQLite,
            DatabaseKind::Firebird,
            DatabaseKind::Trino,
            DatabaseKind::PrestoSql,
            DatabaseKind::Access,
            DatabaseKind::Spanner,
            DatabaseKind::Kylin
        };
        for (int i = 0; i < int(noTruncate.size()); ++i) {
            const auto k = noTruncate.at(i);
            QVERIFY2(!supportsObjectBatchSql(k, QStringLiteral("table"), ObjectBatchSqlKind::Truncate),
                     qPrintable(databaseKindKey(k)));
        }

        QVERIFY(supportsObjectBatchSql(DatabaseKind::SQLite, QStringLiteral("table"), ObjectBatchSqlKind::Drop));
        QVERIFY(supportsObjectBatchSql(DatabaseKind::SQLite, QStringLiteral("view"), ObjectBatchSqlKind::Drop));
        QVERIFY(supportsObjectBatchSql(DatabaseKind::SQLite, QStringLiteral("trigger"), ObjectBatchSqlKind::Drop));
        QVERIFY(supportsObjectBatchSql(DatabaseKind::Firebird, QStringLiteral("table"), ObjectBatchSqlKind::Drop));
        QVERIFY(supportsObjectBatchSql(DatabaseKind::Access, QStringLiteral("table"), ObjectBatchSqlKind::Drop));

        QVERIFY(supportsObjectBatchSql(DatabaseKind::Kylin, QStringLiteral("table"), ObjectBatchSqlKind::Select));
        QVERIFY(!supportsObjectBatchSql(DatabaseKind::Kylin, QStringLiteral("table"), ObjectBatchSqlKind::Drop));
        QVERIFY(!supportsObjectBatchSql(DatabaseKind::Kylin, QStringLiteral("table"), ObjectBatchSqlKind::Truncate));
    }

    void generateBatchTruncateSqlAcrossDialects() {
        auto checkTruncate = [](DatabaseKind kind, const QString& db, const QString& schema,
                                const QString& expectedSubA, const QString& expectedSubB) {
            ConnectionProfile p;
            p.driver = kind;
            p.database = db;
            const auto n1 = makeNode(QStringLiteral("table"), db, schema, QStringLiteral("t_a"));
            const auto n2 = makeNode(QStringLiteral("table"), db, schema, QStringLiteral("t_b"));
            const QString sql = runBatchSql(p, {n1, n2}, ObjectBatchSqlKind::Truncate);
            QVERIFY2(sql.contains(expectedSubA), qPrintable(sql));
            QVERIFY2(sql.contains(expectedSubB), qPrintable(sql));
        };

        checkTruncate(DatabaseKind::MySQL, QStringLiteral("app"), QString{},
                      QStringLiteral("TRUNCATE TABLE `app`.`t_a`;"),
                      QStringLiteral("TRUNCATE TABLE `app`.`t_b`;"));
        checkTruncate(DatabaseKind::PostgreSQL, QStringLiteral("app"), QStringLiteral("public"),
                      QStringLiteral("TRUNCATE TABLE \"public\".\"t_a\";"),
                      QStringLiteral("TRUNCATE TABLE \"public\".\"t_b\";"));
        checkTruncate(DatabaseKind::Db2, QStringLiteral("app"), QStringLiteral("APP"),
                      QStringLiteral("TRUNCATE TABLE \"APP\".\"t_a\" IMMEDIATE;"),
                      QStringLiteral("TRUNCATE TABLE \"APP\".\"t_b\" IMMEDIATE;"));
        checkTruncate(DatabaseKind::Teradata, QStringLiteral("APP"), QStringLiteral("APP"),
                      QStringLiteral("DELETE FROM \"APP\".\"t_a\" ALL;"),
                      QStringLiteral("DELETE FROM \"APP\".\"t_b\" ALL;"));
        checkTruncate(DatabaseKind::SQLServer, QStringLiteral("app"), QStringLiteral("dbo"),
                      QStringLiteral("TRUNCATE TABLE [dbo].[t_a];\nGO"),
                      QStringLiteral("TRUNCATE TABLE [dbo].[t_b];\nGO"));
        checkTruncate(DatabaseKind::Doris, QStringLiteral("app"), QString{},
                      QStringLiteral("TRUNCATE TABLE `app`.`t_a`;"),
                      QStringLiteral("TRUNCATE TABLE `app`.`t_b`;"));
        checkTruncate(DatabaseKind::ClickHouse, QStringLiteral("app"), QString{},
                      QStringLiteral("TRUNCATE TABLE `app`.`t_a`;"),
                      QStringLiteral("TRUNCATE TABLE `app`.`t_b`;"));

        ConnectionProfile sqlite;
        sqlite.driver = DatabaseKind::SQLite;
        sqlite.database = QStringLiteral("/tmp/none.db");
        const auto s1 = makeNode(QStringLiteral("table"), sqlite.database, QStringLiteral("main"), QStringLiteral("t_a"));
        bool rejected = false;
        try {
            (void)runBatchSql(sqlite, {s1}, ObjectBatchSqlKind::Truncate);
        } catch (const std::runtime_error&) {
            rejected = true;
        }
        QVERIFY(rejected);

        ConnectionProfile mysql;
        mysql.driver = DatabaseKind::MySQL;
        mysql.database = QStringLiteral("app");
        const auto m1 = makeNode(QStringLiteral("table"), QStringLiteral("app"), QString{}, QStringLiteral("t_a"));
        bool limitHit = false;
        try {
            (void)runBatchSql(mysql, {m1}, ObjectBatchSqlKind::Truncate, 8);
        } catch (const std::runtime_error&) {
            limitHit = true;
        }
        QVERIFY(limitHit);
    }

    void generateBatchDropSqlAndReadOnlyProfile() {
        QTemporaryDir dir;
        ConnectionProfile profile;
        profile.driver = DatabaseKind::SQLite;
        profile.database = quesail::test::sqliteFixture(dir.path());
        auto db = connectDatabase(profile);
        const auto cancel = cancellation();
        QVERIFY(db->execute(QStringLiteral("CREATE TABLE drop_a(id INTEGER PRIMARY KEY)"), {}, cancel).error.isEmpty());
        QVERIFY(db->execute(QStringLiteral("CREATE TABLE drop_b(id INTEGER PRIMARY KEY)"), {}, cancel).error.isEmpty());
        QVERIFY(db->execute(QStringLiteral("CREATE VIEW drop_v AS SELECT 1 AS x"), {}, cancel).error.isEmpty());
        QVERIFY(db->executeDefinition(QStringLiteral("CREATE TRIGGER drop_tr AFTER INSERT ON drop_a BEGIN SELECT 1; END"), {}, cancel).error.isEmpty());

        profile.readOnly = true;
        const QString tableSql = runBatchSql(profile, {
            makeNode(QStringLiteral("table"), profile.database, QStringLiteral("main"), QStringLiteral("drop_a")),
            makeNode(QStringLiteral("table"), profile.database, QStringLiteral("main"), QStringLiteral("drop_b"))
        }, ObjectBatchSqlKind::Drop);
        QVERIFY2(tableSql.contains(QStringLiteral("DROP TABLE")) && tableSql.contains(QStringLiteral("drop_a")) &&
                     tableSql.contains(QStringLiteral("drop_b")), qPrintable(tableSql));

        const QString viewSql = runBatchSql(profile, {
            makeNode(QStringLiteral("view"), profile.database, QStringLiteral("main"), QStringLiteral("drop_v"))
        }, ObjectBatchSqlKind::Drop);
        QVERIFY2(viewSql.contains(QStringLiteral("DROP VIEW")) && viewSql.contains(QStringLiteral("drop_v")),
                 qPrintable(viewSql));

        const QString triggerSql = runBatchSql(profile, {
            makeNode(QStringLiteral("trigger"), profile.database, QStringLiteral("main"), QStringLiteral("drop_tr"))
        }, ObjectBatchSqlKind::Drop);
        QVERIFY2(triggerSql.contains(QStringLiteral("DROP TRIGGER")) && triggerSql.contains(QStringLiteral("drop_tr")),
                 qPrintable(triggerSql));

        ConnectionProfile mysql;
        mysql.driver = DatabaseKind::MySQL;
        mysql.database = QStringLiteral("app");
        mysql.readOnly = true;
        const QString mysqlDrop = runBatchSql(mysql, {
            makeNode(QStringLiteral("table"), QStringLiteral("app"), QString{}, QStringLiteral("t_1")),
            makeNode(QStringLiteral("table"), QStringLiteral("app"), QString{}, QStringLiteral("t_2"))
        }, ObjectBatchSqlKind::Drop);
        QVERIFY2(mysqlDrop.contains(QStringLiteral("DROP TABLE `app`.`t_1`;")) &&
                     mysqlDrop.contains(QStringLiteral("DROP TABLE `app`.`t_2`;")), qPrintable(mysqlDrop));

        ConnectionProfile mssql;
        mssql.driver = DatabaseKind::SQLServer;
        mssql.database = QStringLiteral("app");
        mssql.readOnly = true;
        const QString mssqlDrop = runBatchSql(mssql, {
            makeNode(QStringLiteral("table"), QStringLiteral("app"), QStringLiteral("dbo"), QStringLiteral("t_1"))
        }, ObjectBatchSqlKind::Drop);
        QVERIFY2(mssqlDrop.contains(QStringLiteral("DROP TABLE [dbo].[t_1];\nGO")), qPrintable(mssqlDrop));
    }

    void desktopSqliteFolderAndMultiSelectBatchMenus() {
        QTemporaryDir dir;
        ConnectionProfile profile;
        profile.driver = DatabaseKind::SQLite;
        profile.database = quesail::test::sqliteFixture(dir.path());
        auto db = connectDatabase(profile);
        const auto cancel = cancellation();
        QVERIFY(db->execute(QStringLiteral("CREATE TABLE menu_a(id INTEGER PRIMARY KEY)"), {}, cancel).error.isEmpty());
        QVERIFY(db->execute(QStringLiteral("CREATE TABLE menu_b(id INTEGER PRIMARY KEY)"), {}, cancel).error.isEmpty());
        QVERIFY(db->execute(QStringLiteral("CREATE VIEW menu_v AS SELECT 1 AS c"), {}, cancel).error.isEmpty());

        MainWindow window(withSqliteFixture(dir.path()));
        window.resize(1100, 800);
        window.show();
        auto* tree = window.findChild<QTreeWidget*>(QStringLiteral("connectionTree"));
        auto* navigation = window.findChild<NavigationPane*>();
        auto* tabs = window.findChild<QTabWidget*>(QStringLiteral("queryTabs"));
        QVERIFY(tree && navigation && tabs);
        auto* connItem = navigation->connectionItem(QStringLiteral("sqlite-batch-fixture"));
        QVERIFY(connItem);
        connItem->setExpanded(true);
        QTRY_COMPARE(connItem->childCount(), 1);
        connItem->child(0)->setExpanded(true);

        const auto findFolder = [&](const QString& kind) {
            return navigation->findCatalogItem(QStringLiteral("sqlite-batch-fixture"),
                                               [&](const CatalogNode& node) { return node.kind == kind; });
        };
        QTRY_VERIFY(findFolder(QStringLiteral("tables")) != nullptr);
        QTRY_VERIFY(findFolder(QStringLiteral("views")) != nullptr);

        QStringList tableGenTitles;
        QStringList tableExpTitles;
        QTimer::singleShot(30, &window, [&] {
            auto* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
            if (!menu)
                return;
            auto* gen = menu->findChild<QMenu*>(QStringLiteral("contextFolderGenerateBatchSql"));
            auto* exp = menu->findChild<QMenu*>(QStringLiteral("contextFolderExportBatchSql"));
            tableGenTitles = menuTitles(gen);
            tableExpTitles = menuTitles(exp);
            if (gen) {
                for (auto* a : gen->actions()) {
                    if (a->text() == QStringLiteral("DROP")) {
                        a->trigger();
                        break;
                    }
                }
            }
            menu->close();
        });
        auto* tablesFolder = findFolder(QStringLiteral("tables"));
        tree->scrollToItem(tablesFolder);
        QMetaObject::invokeMethod(tree, "customContextMenuRequested", Qt::DirectConnection,
                                  Q_ARG(QPoint, tree->visualItemRect(tablesFolder).center()));
        QVERIFY(tableGenTitles.contains(QStringLiteral("DROP")));
        QVERIFY(!tableGenTitles.contains(QStringLiteral("TRUNCATE")));
        QVERIFY(tableExpTitles.contains(QStringLiteral("DROP")));
        QVERIFY(!tableExpTitles.contains(QStringLiteral("TRUNCATE")));
        QTRY_VERIFY(qobject_cast<QueryPane*>(tabs->currentWidget()) &&
                    qobject_cast<QueryPane*>(tabs->currentWidget())->editor->toPlainText().contains(QStringLiteral("DROP TABLE")));

        QStringList viewGenTitles;
        QStringList viewExpTitles;
        QTimer::singleShot(30, &window, [&] {
            auto* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
            if (!menu)
                return;
            viewGenTitles = menuTitles(menu->findChild<QMenu*>(QStringLiteral("contextFolderGenerateBatchSql")));
            viewExpTitles = menuTitles(menu->findChild<QMenu*>(QStringLiteral("contextFolderExportBatchSql")));
            menu->close();
        });
        auto* viewsFolder = findFolder(QStringLiteral("views"));
        tree->scrollToItem(viewsFolder);
        QMetaObject::invokeMethod(tree, "customContextMenuRequested", Qt::DirectConnection,
                                  Q_ARG(QPoint, tree->visualItemRect(viewsFolder).center()));
        QVERIFY(viewGenTitles.contains(QStringLiteral("DROP")));
        QVERIFY(!viewGenTitles.contains(QStringLiteral("TRUNCATE")));
        QVERIFY(viewExpTitles.contains(QStringLiteral("DROP")));
        QVERIFY(!viewExpTitles.contains(QStringLiteral("TRUNCATE")));

        tablesFolder->setExpanded(true);
        QTRY_VERIFY(tablesFolder->childCount() >= 2);
        QTreeWidgetItem* itemA = nullptr;
        QTreeWidgetItem* itemB = nullptr;
        for (int i = 0; i < tablesFolder->childCount(); ++i) {
            auto* child = tablesFolder->child(i);
            const auto node = child->data(0, Qt::UserRole + 2).value<CatalogNode>();
            if (node.name == QStringLiteral("menu_a"))
                itemA = child;
            else if (node.name == QStringLiteral("menu_b"))
                itemB = child;
        }
        QVERIFY(itemA && itemB);
        tree->clearSelection();
        itemA->setSelected(true);
        itemB->setSelected(true);
        tree->setCurrentItem(itemB, 0, QItemSelectionModel::NoUpdate);
        QCOMPARE(tree->selectedItems().size(), 2);

        QStringList multiGenTitles;
        QStringList multiExpTitles;
        QTimer::singleShot(30, &window, [&] {
            auto* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
            if (!menu)
                return;
            multiGenTitles = menuTitles(menu->findChild<QMenu*>(QStringLiteral("contextGenerateBatchSql")));
            multiExpTitles = menuTitles(menu->findChild<QMenu*>(QStringLiteral("contextExportBatchSql")));
            menu->close();
        });
        tree->scrollToItem(itemB);
        QMetaObject::invokeMethod(tree, "customContextMenuRequested", Qt::DirectConnection,
                                  Q_ARG(QPoint, tree->visualItemRect(itemB).center()));
        QVERIFY(multiGenTitles.contains(QStringLiteral("DROP")));
        QVERIFY(!multiGenTitles.contains(QStringLiteral("TRUNCATE")));
        QVERIFY(multiExpTitles.contains(QStringLiteral("DROP")));
        QVERIFY(!multiExpTitles.contains(QStringLiteral("TRUNCATE")));
    }
};

QTEST_MAIN(ObjectBatchSqlTest)
#include "object_batch_sql_test.moc"
