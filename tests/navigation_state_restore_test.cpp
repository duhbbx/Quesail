// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "application_settings.hpp"
#include "metadata_controller.hpp"
#include "navigation_catalog_cache.hpp"
#include "navigation_inline_actions.hpp"
#include "navigation_pane.hpp"
#include "navigation_pane_roles.hpp"
#include "quesail/catalog_tree_cache.hpp"
#include "quesail/connection_options.hpp"
#include "quesail/database.hpp"
#include "quesail/local_store.hpp"
#include "quesail/node_actions.hpp"
#include "quesail/profile_store.hpp"
#include "quesail/query_service.hpp"
#include "select.hpp"
#include "toolbar_menu.hpp"
#include "workspace_session_store.hpp"

#include <QApplication>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QJsonArray>
#include <QMainWindow>
#include <QMenu>
#include <QPushButton>
#include <QSignalSpy>
#include <QTabWidget>
#include <QToolButton>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <QUuid>
#include <sqlite3.h>

using namespace quesail;

namespace {
bool createTempSqliteDb(const QString &path) {
    sqlite3 *db = nullptr;
    if (sqlite3_open(path.toUtf8().constData(), &db) != SQLITE_OK) {
        if (db) sqlite3_close(db);
        return false;
    }
    const char *sql = "CREATE TABLE orders (id INTEGER PRIMARY KEY, note TEXT);"
                      "INSERT INTO orders (note) VALUES ('sample');";
    char *err = nullptr;
    const int rc = sqlite3_exec(db, sql, nullptr, nullptr, &err);
    if (err) sqlite3_free(err);
    sqlite3_close(db);
    return rc == SQLITE_OK;
}

QTreeWidgetItem *findGroupItemById(QTreeWidget *tree, const QString &groupId) {
    for (int i = 0; i < tree->topLevelItemCount(); ++i) {
        auto *item = tree->topLevelItem(i);
        if (item && item->data(0, Qt::UserRole + 5).toString() == groupId)
            return item;
    }
    return nullptr;
}

QTreeWidgetItem *findChildByKind(QTreeWidgetItem *parent, const QString &kind) {
    if (!parent) return nullptr;
    for (int i = 0; i < parent->childCount(); ++i) {
        auto *child = parent->child(i);
        const auto data = child->data(0, Qt::UserRole + 2);
        if (data.isValid() && data.value<CatalogNode>().kind == kind)
            return child;
    }
    return nullptr;
}

QTreeWidgetItem *findDbChild(QTreeWidgetItem *connItem, const QString &dbName) {
    if (!connItem) return nullptr;
    for (int i = 0; i < connItem->childCount(); ++i) {
        auto *child = connItem->child(i);
        const auto data = child->data(0, Qt::UserRole + 2);
        if (!data.isValid()) continue;
        const auto node = data.value<CatalogNode>();
        if (node.kind == QLatin1String("database") && (dbName.isEmpty() || node.database == dbName))
            return child;
    }
    return nullptr;
}
} // namespace

class NavigationStateRestoreTest final : public QObject {
    Q_OBJECT

private slots:
    void settingsPersistenceAndUi() {
        QCOMPARE(ApplicationSettings{}.restoreNavigationState, QStringLiteral("groups"));
        QCOMPARE(normalizeRestoreNavigationState(QStringLiteral("off")), QStringLiteral("off"));
        QCOMPARE(normalizeRestoreNavigationState(QStringLiteral(" GROUPS ")), QStringLiteral("groups"));
        QCOMPARE(normalizeRestoreNavigationState(QStringLiteral("Full")), QStringLiteral("full"));
        QCOMPARE(normalizeRestoreNavigationState(QStringLiteral("invalid")), QStringLiteral("groups"));

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString storePath = localStorePath(dir.path());

        for (const QString &mode : {QStringLiteral("off"), QStringLiteral("groups"), QStringLiteral("full")}) {
            ApplicationSettings s;
            s.restoreNavigationState = mode;
            saveApplicationSettings(storePath, s);
            const ApplicationSettings loaded = loadApplicationSettings(storePath);
            QCOMPARE(loaded.restoreNavigationState, mode);

            const QByteArray bundle = exportSanitizedSettingsBundle(s);
            ApplicationSettings imported;
            QString err;
            QVERIFY2(importSanitizedSettingsBundle(bundle, imported, &err), qPrintable(err));
            QCOMPARE(imported.restoreNavigationState, mode);
        }

        // Verify Preferences UI combo box load, change, and commit.
        ApplicationSettings initial;
        initial.restoreNavigationState = QStringLiteral("groups");
        saveApplicationSettings(storePath, initial);

        QWidget host;
        bool sawCombo = false;
        QString initialValue;
        QTimer::singleShot(0, &host, [&] {
            auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            if (!dialog) return;
            auto *combo = dialog->findChild<QComboBox *>(QStringLiteral("settingsRestoreNavigationState"));
            if (!combo) {
                dialog->reject();
                return;
            }
            sawCombo = true;
            initialValue = combo->currentData().toString();
            const int fullIdx = combo->findData(QStringLiteral("full"));
            if (fullIdx >= 0) combo->setCurrentIndex(fullIdx);
            if (auto *box = dialog->findChild<QDialogButtonBox *>())
                box->button(QDialogButtonBox::Save)->click();
        });

        QVERIFY(editApplicationSettings(&host, storePath, sql::compiler::Dialect::SQLite, QStringLiteral("SELECT 1;")));
        QVERIFY(sawCombo);
        QCOMPARE(initialValue, QStringLiteral("groups"));
        QCOMPARE(loadApplicationSettings(storePath).restoreNavigationState, QStringLiteral("full"));
    }

    void workspaceSessionRoundtrip() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());

        QMainWindow window;
        QTabWidget tabs(&window);
        window.setCentralWidget(&tabs);

        QJsonObject navState{
            {QStringLiteral("version"), 1},
            {QStringLiteral("groups"), QJsonObject{{QStringLiteral("g1"), true}, {QStringLiteral("g2"), false}}},
            {QStringLiteral("expanded"), QJsonArray{QJsonObject{{QStringLiteral("profileId"), QStringLiteral("p1")},
                                                                {QStringLiteral("steps"), QJsonArray{}}}}},
            {QStringLiteral("scrollY"), 42}
        };

        WorkspaceSessionStore store(dir.path());
        store.save(window, tabs, true, true, navState);

        const auto loaded = store.load();
        QVERIFY(loaded.has_value());
        QCOMPARE(loaded->navigationState, navState);
    }

    void restoreModesAndSilentReconnect() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString sqliteFile = dir.filePath(QStringLiteral("sample.sqlite"));
        QVERIFY(createTempSqliteDb(sqliteFile));

        const QString storePath = localStorePath(dir.path());
        ProfileStore profileStore(storePath);

        ConnectionGroup gExpanded;
        gExpanded.id = QStringLiteral("g-open");
        gExpanded.name = QStringLiteral("Open Group");
        ConnectionGroup gCollapsed;
        gCollapsed.id = QStringLiteral("g-closed");
        gCollapsed.name = QStringLiteral("Closed Group");

        ConnectionProfile sqliteOk;
        sqliteOk.id = QStringLiteral("p-sqlite-ok");
        sqliteOk.name = QStringLiteral("Sample SQLite");
        sqliteOk.driver = DatabaseKind::SQLite;
        sqliteOk.database = sqliteFile;
        sqliteOk.groupId = gExpanded.id;

        ConnectionProfile pgPrompt;
        pgPrompt.id = QStringLiteral("p-pg-prompt");
        pgPrompt.name = QStringLiteral("Prompt PG");
        pgPrompt.driver = DatabaseKind::PostgreSQL;
        pgPrompt.host = QStringLiteral("127.0.0.1");
        pgPrompt.port = 5432;
        pgPrompt.user = QStringLiteral("tester");
        pgPrompt.credentialSource = CredentialSource::Prompt;
        pgPrompt.groupId = gExpanded.id;

        ConnectionProfile sqliteBroken;
        sqliteBroken.id = QStringLiteral("p-sqlite-broken");
        sqliteBroken.name = QStringLiteral("Broken SQLite");
        sqliteBroken.driver = DatabaseKind::SQLite;
        sqliteBroken.database = dir.path(); // Directory path fails SQLite open cleanly.
        sqliteBroken.groupId = gExpanded.id;

        // First pane: expand SQLite -> database -> tables, collapse group 2, capture state.
        QJsonObject captured;
        {
            QueryService service;
            service.setMetadataCachePath(storePath);
            QVector<ConnectionProfile> profiles{sqliteOk, pgPrompt, sqliteBroken};
            QJsonObject tableSettings;
            NavigationPane nav(
                service, profiles, profileStore, storePath, tableSettings,
                [](const QJsonObject &) { return true; },
                [](ConnectionProfile &) { return true; });
            nav.setConnectionGroups({gExpanded, gCollapsed});
            nav.rebuild();

            auto *tree = nav.findChild<QTreeWidget *>();
            QVERIFY(tree != nullptr);
            auto *g2 = findGroupItemById(tree, gCollapsed.id);
            QVERIFY(g2 != nullptr);
            g2->setExpanded(false);

            auto *connItem = nav.connectionItem(sqliteOk.id);
            QVERIFY(connItem != nullptr);
            connItem->setExpanded(true);
            QTRY_VERIFY_WITH_TIMEOUT(findDbChild(connItem, QStringLiteral("main")) != nullptr, 5000);

            auto *dbItem = findDbChild(connItem, QStringLiteral("main"));
            QVERIFY(dbItem != nullptr);
            dbItem->setExpanded(true);
            QTRY_VERIFY_WITH_TIMEOUT(findChildByKind(dbItem, QStringLiteral("tables")) != nullptr, 5000);

            auto *tablesItem = findChildByKind(dbItem, QStringLiteral("tables"));
            QVERIFY(tablesItem != nullptr);
            tablesItem->setExpanded(true);
            QTRY_VERIFY_WITH_TIMEOUT(tablesItem->childCount() > 0, 5000);

            captured = nav.captureNavigationState();
            QCOMPARE(captured.value(QStringLiteral("groups")).toObject().value(gExpanded.id).toBool(false), true);
            QCOMPARE(captured.value(QStringLiteral("groups")).toObject().value(gCollapsed.id).toBool(true), false);

            const QJsonArray expanded = captured.value(QStringLiteral("expanded")).toArray();
            QCOMPARE(expanded.size(), 1);
            const QJsonObject only = expanded.at(0).toObject();
            QCOMPARE(only.value(QStringLiteral("profileId")).toString(), sqliteOk.id);
            QVERIFY(only.value(QStringLiteral("steps")).toArray().size() >= 2);
        }

        // Mode "off": group 2 stays default expanded, SQLite stays collapsed.
        {
            QueryService service;
            service.setMetadataCachePath(storePath);
            QVector<ConnectionProfile> profiles{sqliteOk, pgPrompt, sqliteBroken};
            QJsonObject tableSettings;
            int promptCalls = 0;
            NavigationPane nav(
                service, profiles, profileStore, storePath, tableSettings,
                [](const QJsonObject &) { return true; },
                [&](ConnectionProfile &) { ++promptCalls; return false; });
            nav.setConnectionGroups({gExpanded, gCollapsed});
            nav.rebuild();
            nav.restoreNavigationState(captured, QStringLiteral("off"));

            auto *tree = nav.findChild<QTreeWidget *>();
            QVERIFY(findGroupItemById(tree, gCollapsed.id)->isExpanded());
            QVERIFY(!nav.connectionItem(sqliteOk.id)->isExpanded());
            QCOMPARE(promptCalls, 0);
        }

        // Mode "groups": group 2 collapses, zero connections opened.
        {
            QueryService service;
            service.setMetadataCachePath(storePath);
            QVector<ConnectionProfile> profiles{sqliteOk, pgPrompt, sqliteBroken};
            QJsonObject tableSettings;
            int silentCalls = 0;
            NavigationPane nav(
                service, profiles, profileStore, storePath, tableSettings,
                [](const QJsonObject &) { return true; },
                [](ConnectionProfile &) { return false; });
            nav.setSilentCredentialLoader([&](ConnectionProfile &) { ++silentCalls; return false; });
            nav.setConnectionGroups({gExpanded, gCollapsed});
            nav.rebuild();
            nav.restoreNavigationState(captured, QStringLiteral("groups"));

            auto *tree = nav.findChild<QTreeWidget *>();
            QVERIFY(findGroupItemById(tree, gExpanded.id)->isExpanded());
            QVERIFY(!findGroupItemById(tree, gCollapsed.id)->isExpanded());
            QVERIFY(!nav.connectionItem(sqliteOk.id)->isExpanded());
            QCOMPARE(silentCalls, 0);
        }

        // Mode "full": group 2 collapses, SQLite auto-reconnects to tables, Prompt PG skipped, broken SQLite silent.
        {
            QJsonObject fullState = captured;
            QJsonArray expanded = fullState.value(QStringLiteral("expanded")).toArray();
            expanded.append(QJsonObject{
                {QStringLiteral("profileId"), pgPrompt.id},
                {QStringLiteral("steps"), QJsonArray{}}
            });
            expanded.append(QJsonObject{
                {QStringLiteral("profileId"), sqliteBroken.id},
                {QStringLiteral("steps"), QJsonArray{}}
            });
            fullState.insert(QStringLiteral("expanded"), expanded);

            QueryService service;
            service.setMetadataCachePath(storePath);
            QVector<ConnectionProfile> profiles{sqliteOk, pgPrompt, sqliteBroken};
            QJsonObject tableSettings;
            int interactivePrompts = 0;
            int errorSignals = 0;
            NavigationPane nav(
                service, profiles, profileStore, storePath, tableSettings,
                [](const QJsonObject &) { return true; },
                [&](ConnectionProfile &) { ++interactivePrompts; return false; });
            nav.setSilentCredentialLoader([](ConnectionProfile &p) {
                return p.driver == DatabaseKind::SQLite;
            });
            connect(&nav, &NavigationPane::errorOccurred, this, [&](const QString &, const QString &) {
                ++errorSignals;
            });
            nav.setConnectionGroups({gExpanded, gCollapsed});
            nav.rebuild();
            nav.restoreNavigationState(fullState, QStringLiteral("full"));

            QTRY_VERIFY_WITH_TIMEOUT(!nav.navigationRestoreActive(), 10000);

            auto *tree = nav.findChild<QTreeWidget *>();
            QVERIFY(findGroupItemById(tree, gExpanded.id)->isExpanded());
            QVERIFY(!findGroupItemById(tree, gCollapsed.id)->isExpanded());

            auto *okConn = nav.connectionItem(sqliteOk.id);
            QVERIFY(okConn->isExpanded());
            auto *dbItem = findDbChild(okConn, QStringLiteral("main"));
            QVERIFY(dbItem && dbItem->isExpanded());
            auto *tablesItem = findChildByKind(dbItem, QStringLiteral("tables"));
            QVERIFY(tablesItem && tablesItem->isExpanded());
            QVERIFY(tablesItem->childCount() > 0);

            QVERIFY(!nav.connectionItem(pgPrompt.id)->isExpanded());
            QVERIFY(!nav.connectionItem(sqliteBroken.id)->isExpanded());
            QCOMPARE(interactivePrompts, 0);
            QCOMPARE(errorSignals, 0);
        }
    }

    void reconcileInsertsNewSchemasAndViewsInCanonicalOrder() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString storePath = localStorePath(dir.path());
        ProfileStore profileStore(storePath);

        // Test A: Database node keeps new schemas inside the schema section in canonical order.
        {
            const QString backingDb = dir.filePath(QStringLiteral("pg_order_backing.sqlite"));
            QVERIFY(createTempSqliteDb(backingDb));

            ConnectionProfile pg;
            pg.id = QStringLiteral("p-pg-order");
            pg.name = QStringLiteral("PG Order");
            pg.driver = DatabaseKind::SQLite;
            pg.database = backingDb;

            QueryService service;
            service.setMetadataCachePath(storePath);
            QVector<ConnectionProfile> profiles{pg};
            QJsonObject tableSettings;
            NavigationPane nav(
                service, profiles, profileStore, storePath, tableSettings,
                [](const QJsonObject &) { return true; },
                [](ConnectionProfile &) { return true; });
            nav.rebuild();

            auto *connItem = nav.connectionItem(pg.id);
            QVERIFY(connItem != nullptr);
            auto makeNode = [](const QString &kind, const QString &name, const QString &db, const QString &schema, bool exp) {
                CatalogNode n;
                n.kind = kind;
                n.name = name;
                n.database = db;
                n.schema = schema;
                n.object = (kind == QLatin1String("schema") || kind == QLatin1String("database")) ? name : QString{};
                n.expandable = exp;
                return n;
            };
            auto submitCatalog = [&](QTreeWidgetItem *item, const QVector<CatalogNode> &nodes) {
                const QString req = item->data(0, Qt::UserRole + 4).toString();
                nav.expandCatalog(item, true);
                QVERIFY(service.catalogBusy());
                CatalogResult result;
                result.nodes = nodes;
                emit service.catalogCompleted(req, result);
                QTRY_VERIFY_WITH_TIMEOUT(!service.catalogBusy(), 5000);
            };

            submitCatalog(connItem, {makeNode(QStringLiteral("database"), QStringLiteral("template1"), QStringLiteral("template1"), {}, true)});

            auto *dbItem = findDbChild(connItem, QStringLiteral("template1"));
            QVERIFY(dbItem != nullptr);

            submitCatalog(dbItem, {
                makeNode(QStringLiteral("schema"), QStringLiteral("information_schema"), QStringLiteral("template1"), QStringLiteral("information_schema"), true),
                makeNode(QStringLiteral("schema"), QStringLiteral("pg_catalog"), QStringLiteral("template1"), QStringLiteral("pg_catalog"), true),
                makeNode(QStringLiteral("schema"), QStringLiteral("pg_toast"), QStringLiteral("template1"), QStringLiteral("pg_toast"), true),
                makeNode(QStringLiteral("schema"), QStringLiteral("public"), QStringLiteral("template1"), QStringLiteral("public"), true),
                makeNode(QStringLiteral("extensions"), QStringLiteral("扩展"), QStringLiteral("template1"), {}, true),
                makeNode(QStringLiteral("publications"), QStringLiteral("发布"), QStringLiteral("template1"), {}, true),
                makeNode(QStringLiteral("subscriptions"), QStringLiteral("订阅"), QStringLiteral("template1"), {}, true),
                makeNode(QStringLiteral("eventTriggers"), QStringLiteral("事件触发器"), QStringLiteral("template1"), {}, true),
            });

            QTreeWidgetItem *publicItem = nullptr;
            for (int i = 0; i < dbItem->childCount(); ++i) {
                auto *c = dbItem->child(i);
                if (c->text(0) == QLatin1String("public")) {
                    publicItem = c;
                    break;
                }
            }
            QVERIFY(publicItem != nullptr);
            {
                const QSignalBlocker block(nav.findChild<QTreeWidget *>());
                publicItem->setExpanded(true);
            }

            submitCatalog(dbItem, {
                makeNode(QStringLiteral("schema"), QStringLiteral("aaa"), QStringLiteral("template1"), QStringLiteral("aaa"), true),
                makeNode(QStringLiteral("schema"), QStringLiteral("information_schema"), QStringLiteral("template1"), QStringLiteral("information_schema"), true),
                makeNode(QStringLiteral("schema"), QStringLiteral("pg_catalog"), QStringLiteral("template1"), QStringLiteral("pg_catalog"), true),
                makeNode(QStringLiteral("schema"), QStringLiteral("pg_toast"), QStringLiteral("template1"), QStringLiteral("pg_toast"), true),
                makeNode(QStringLiteral("schema"), QStringLiteral("public"), QStringLiteral("template1"), QStringLiteral("public"), true),
                makeNode(QStringLiteral("schema"), QStringLiteral("test"), QStringLiteral("template1"), QStringLiteral("test"), true),
                makeNode(QStringLiteral("extensions"), QStringLiteral("扩展"), QStringLiteral("template1"), {}, true),
                makeNode(QStringLiteral("publications"), QStringLiteral("发布"), QStringLiteral("template1"), {}, true),
                makeNode(QStringLiteral("subscriptions"), QStringLiteral("订阅"), QStringLiteral("template1"), {}, true),
                makeNode(QStringLiteral("eventTriggers"), QStringLiteral("事件触发器"), QStringLiteral("template1"), {}, true),
            });

            QStringList actual;
            for (int i = 0; i < dbItem->childCount(); ++i) {
                const auto node = dbItem->child(i)->data(0, Qt::UserRole + 2).value<CatalogNode>();
                actual.append(node.kind == QLatin1String("schema") ? node.name : node.kind);
            }
            const QStringList expected{
                QStringLiteral("aaa"),
                QStringLiteral("information_schema"),
                QStringLiteral("pg_catalog"),
                QStringLiteral("pg_toast"),
                QStringLiteral("public"),
                QStringLiteral("test"),
                QStringLiteral("extensions"),
                QStringLiteral("publications"),
                QStringLiteral("subscriptions"),
                QStringLiteral("eventTriggers"),
                QStringLiteral("queryLibrary"),
            };
            QCOMPARE(actual, expected);
            QVERIFY(publicItem->isExpanded());
        }

        // Test B: Real temp SQLite DB keeps newly created views sorted alphabetically on refresh.
        {
            const QString sqliteFile = dir.filePath(QStringLiteral("views_order.sqlite"));
            QVERIFY(createTempSqliteDb(sqliteFile));
            auto execSql = [&](const char *sql) {
                sqlite3 *db = nullptr;
                if (sqlite3_open(sqliteFile.toUtf8().constData(), &db) != SQLITE_OK) return false;
                char *err = nullptr;
                const int rc = sqlite3_exec(db, sql, nullptr, nullptr, &err);
                if (err) sqlite3_free(err);
                sqlite3_close(db);
                return rc == SQLITE_OK;
            };
            QVERIFY(execSql("CREATE VIEW m_view AS SELECT 1 AS x;"));

            ConnectionProfile sqlite;
            sqlite.id = QStringLiteral("p-sqlite-views");
            sqlite.name = QStringLiteral("SQLite Views");
            sqlite.driver = DatabaseKind::SQLite;
            sqlite.database = sqliteFile;

            QueryService service;
            service.setMetadataCachePath(storePath);
            QVector<ConnectionProfile> profiles{sqlite};
            QJsonObject tableSettings;
            NavigationPane nav(
                service, profiles, profileStore, storePath, tableSettings,
                [](const QJsonObject &) { return true; },
                [](ConnectionProfile &) { return true; });
            nav.rebuild();

            auto *connItem = nav.connectionItem(sqlite.id);
            QVERIFY(connItem != nullptr);
            connItem->setExpanded(true);
            QTRY_VERIFY_WITH_TIMEOUT(findDbChild(connItem, QStringLiteral("main")) != nullptr, 5000);
            auto *dbItem = findDbChild(connItem, QStringLiteral("main"));
            dbItem->setExpanded(true);
            QTRY_VERIFY_WITH_TIMEOUT(findChildByKind(dbItem, QStringLiteral("views")) != nullptr, 5000);
            auto *viewsItem = findChildByKind(dbItem, QStringLiteral("views"));
            viewsItem->setExpanded(true);
            QTRY_VERIFY_WITH_TIMEOUT(viewsItem->childCount() == 1, 5000);
            QCOMPARE(viewsItem->child(0)->text(0), QStringLiteral("m_view"));

            QVERIFY(execSql("CREATE VIEW a_view AS SELECT 2 AS x; CREATE VIEW z_view AS SELECT 3 AS x;"));
            nav.queueRefresh(sqlite.id);
            QTRY_VERIFY_WITH_TIMEOUT(viewsItem->childCount() == 3, 5000);

            QStringList actualViews;
            for (int i = 0; i < viewsItem->childCount(); ++i)
                actualViews.append(viewsItem->child(i)->text(0));
            QCOMPARE(actualViews, (QStringList{QStringLiteral("a_view"), QStringLiteral("m_view"), QStringLiteral("z_view")}));
        }
    }

    void invalidateTableClearsPartitionCacheAndRespectsSiblingTables() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString storePath = localStorePath(dir.path());
        ProfileStore profileStore(storePath);

        ConnectionProfile pg;
        pg.id = QStringLiteral("p-pg-part");
        pg.name = QStringLiteral("PG Part");
        pg.driver = DatabaseKind::PostgreSQL;
        pg.database = QStringLiteral("shop");

        QueryService service;
        service.setMetadataCachePath(storePath);
        QVector<ConnectionProfile> profiles{pg};
        QJsonObject tableSettings;
        NavigationPane nav(
            service, profiles, profileStore, storePath, tableSettings,
            [](const QJsonObject &) { return true; },
            [](ConnectionProfile &) { return true; });
        nav.rebuild();

        auto *tree = nav.findChild<QTreeWidget *>();
        QVERIFY(tree != nullptr);
        auto makeItem = [&](QTreeWidgetItem *parent, const QString &kind, const QString &name,
                            const QString &tableObj, bool expandable, const QString &count) {
            auto *it = parent ? new QTreeWidgetItem(parent, {name}) : new QTreeWidgetItem(tree, {name});
            CatalogNode node;
            node.kind = kind;
            node.name = name;
            node.database = QStringLiteral("shop");
            node.schema = QStringLiteral("public");
            node.object = tableObj;
            node.expandable = expandable;
            it->setData(0, ProfileRole, pg.id);
            it->setData(0, CatalogRole, QVariant::fromValue(node));
            it->setData(0, LoadedRole, true);
            if (!count.isEmpty())
                it->setData(0, PrefetchedCountRole, count);
            it->setData(0, RequestRole, QUuid::createUuid().toString());
            return it;
        };

        auto *tables = makeItem(nullptr, QStringLiteral("tables"), QStringLiteral("表"), {}, true, QStringLiteral("2"));
        auto *orders = makeItem(tables, QStringLiteral("table"), QStringLiteral("orders"), QStringLiteral("orders"), true, {});
        auto *ordersParts = makeItem(orders, QStringLiteral("partitions"), QStringLiteral("分区"), QStringLiteral("orders"), true, QStringLiteral("2"));
        auto *ordersP1 = makeItem(ordersParts, QStringLiteral("partition"), QStringLiteral("p1"), QStringLiteral("orders"), true, {});
        auto *ordersSub = makeItem(ordersP1, QStringLiteral("subpartitions"), QStringLiteral("子分区"), QStringLiteral("orders"), true, QStringLiteral("1"));
        auto *users = makeItem(tables, QStringLiteral("table"), QStringLiteral("users"), QStringLiteral("users"), true, {});
        auto *usersParts = makeItem(users, QStringLiteral("partitions"), QStringLiteral("分区"), QStringLiteral("users"), true, QStringLiteral("4"));
        ordersParts->setExpanded(true);
        orders->setExpanded(true);
        tables->setExpanded(true);

        const auto ordersNode = orders->data(0, CatalogRole).value<CatalogNode>();
        nav.invalidateTable(pg.id, ordersNode, true);

        QCOMPARE(tables->data(0, LoadedRole).toBool(), false);
        QVERIFY(tables->data(0, PrefetchedCountRole).isNull());
        QCOMPARE(orders->data(0, LoadedRole).toBool(), false);
        QCOMPARE(ordersParts->data(0, LoadedRole).toBool(), false);
        QVERIFY(ordersParts->data(0, PrefetchedCountRole).isNull());
        QCOMPARE(ordersP1->data(0, LoadedRole).toBool(), false);
        QCOMPARE(ordersSub->data(0, LoadedRole).toBool(), false);
        QVERIFY(ordersSub->data(0, PrefetchedCountRole).isNull());

        QCOMPARE(users->data(0, LoadedRole).toBool(), true);
        QCOMPARE(usersParts->data(0, LoadedRole).toBool(), true);
        QCOMPARE(usersParts->data(0, PrefetchedCountRole).toString(), QStringLiteral("4"));

        // Verify table-scoped refreshFolder targets orders/partitions without clearing users/partitions.
        nav.refreshFolder(pg.id, ordersNode, QStringLiteral("partitions"), true);
        QCOMPARE(usersParts->data(0, LoadedRole).toBool(), true);
        QCOMPARE(usersParts->data(0, PrefetchedCountRole).toString(), QStringLiteral("4"));
    }

    void columnTypeAndNullabilityUseMutedAnnotationRole() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString sqliteFile = dir.filePath(QStringLiteral("cols.sqlite"));
        sqlite3 *db = nullptr;
        QCOMPARE(sqlite3_open(sqliteFile.toUtf8().constData(), &db), SQLITE_OK);
        char *err = nullptr;
        const int rc = sqlite3_exec(db, "CREATE TABLE items (id INTEGER PRIMARY KEY, title TEXT NOT NULL);", nullptr, nullptr, &err);
        if (err) sqlite3_free(err);
        sqlite3_close(db);
        QCOMPARE(rc, SQLITE_OK);

        const QString storePath = localStorePath(dir.path());
        ProfileStore profileStore(storePath);
        ConnectionProfile sqlite;
        sqlite.id = QStringLiteral("p-sqlite-cols");
        sqlite.name = QStringLiteral("SQLite Cols");
        sqlite.driver = DatabaseKind::SQLite;
        sqlite.database = sqliteFile;

        QueryService service;
        service.setMetadataCachePath(storePath);
        QVector<ConnectionProfile> profiles{sqlite};
        QJsonObject tableSettings;
        NavigationPane nav(
            service, profiles, profileStore, storePath, tableSettings,
            [](const QJsonObject &) { return true; },
            [](ConnectionProfile &) { return true; });
        nav.rebuild();

        auto *connItem = nav.connectionItem(sqlite.id);
        QVERIFY(connItem != nullptr);
        connItem->setExpanded(true);
        QTRY_VERIFY_WITH_TIMEOUT(findDbChild(connItem, QStringLiteral("main")) != nullptr, 5000);
        auto *dbItem = findDbChild(connItem, QStringLiteral("main"));
        dbItem->setExpanded(true);
        QTRY_VERIFY_WITH_TIMEOUT(findChildByKind(dbItem, QStringLiteral("tables")) != nullptr, 5000);
        auto *tablesItem = findChildByKind(dbItem, QStringLiteral("tables"));
        tablesItem->setExpanded(true);
        QTRY_VERIFY_WITH_TIMEOUT(tablesItem->childCount() == 1, 5000);
        auto *tableItem = tablesItem->child(0);
        tableItem->setExpanded(true);
        QTRY_VERIFY_WITH_TIMEOUT(findChildByKind(tableItem, QStringLiteral("columns")) != nullptr, 5000);
        auto *columnsItem = findChildByKind(tableItem, QStringLiteral("columns"));
        columnsItem->setExpanded(true);
        QTRY_VERIFY_WITH_TIMEOUT(columnsItem->childCount() == 2, 5000);

        QTreeWidgetItem *idItem = nullptr;
        QTreeWidgetItem *titleItem = nullptr;
        for (int i = 0; i < columnsItem->childCount(); ++i) {
            auto *child = columnsItem->child(i);
            const auto name = child->data(0, CatalogRole).value<CatalogNode>().name;
            if (name == QStringLiteral("id")) idItem = child;
            if (name == QStringLiteral("title")) titleItem = child;
        }
        QVERIFY(idItem != nullptr);
        QVERIFY(titleItem != nullptr);
        QCOMPARE(idItem->text(0), QStringLiteral("id"));
        QCOMPARE(titleItem->text(0), QStringLiteral("title"));
        const QString idAnnotation = idItem->data(0, NavigationCommentRole).toString();
        QVERIFY2(idAnnotation.contains(QStringLiteral("INTEGER")) && idAnnotation.contains(QStringLiteral("PRIMARY KEY")),
                 qPrintable(idAnnotation));
        const QString titleAnnotation = titleItem->data(0, NavigationCommentRole).toString();
        QCOMPARE(titleAnnotation, QStringLiteral("TEXT"));
        QCOMPARE(titleItem->data(0, Qt::AccessibleDescriptionRole).toString(), QStringLiteral("TEXT"));
        QVERIFY(idItem->data(0, Qt::AccessibleDescriptionRole).toString().contains(QStringLiteral("PRIMARY KEY")));
    }

    void groupConnectionCountBadgeAndRefresh() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QueryService service;
        QVector<ConnectionProfile> profiles;
        const auto addProf = [&](const QString &id, const QString &name, const QString &groupId) {
            ConnectionProfile p;
            p.id = id;
            p.name = name;
            p.groupId = groupId;
            p.driver = DatabaseKind::Ssh;
            p.host = QStringLiteral("127.0.0.1");
            profiles.push_back(p);
        };
        addProf(QStringLiteral("p1"), QStringLiteral("Prod A"), QStringLiteral("g-prod"));
        addProf(QStringLiteral("p2"), QStringLiteral("Prod B"), QStringLiteral("g-prod"));
        addProf(QStringLiteral("p3"), QStringLiteral("Prod C"), QStringLiteral("g-prod"));
        addProf(QStringLiteral("d1"), QStringLiteral("Dev A"), QStringLiteral("g-dev"));
        addProf(QStringLiteral("d2"), QStringLiteral("Dev B"), QStringLiteral("g-dev"));
        addProf(QStringLiteral("u1"), QStringLiteral("Solo"), QString{});

        ProfileStore store(dir.filePath(QStringLiteral("profiles.json")));
        QJsonObject tableSettings;
        NavigationPane pane(service, profiles, store, dir.filePath(QStringLiteral("meta.db")),
                            tableSettings, [](const QJsonObject &) { return true; },
                            [](ConnectionProfile &) { return false; });
        pane.setConnectionGroups({
            {QStringLiteral("g-prod"), QStringLiteral("Prod")},
            {QStringLiteral("g-dev"), QStringLiteral("Dev")},
        });
        pane.rebuild();

        auto *tree = pane.findChild<QTreeWidget *>(QStringLiteral("connectionTree"));
        QVERIFY(tree != nullptr);
        QVERIFY(pane.findChild<QToolButton *>(QStringLiteral("closeAllConnectionsButton")) == nullptr);
        auto *prodItem = tree->topLevelItem(0);
        auto *devItem = tree->topLevelItem(1);
        QVERIFY(prodItem != nullptr && devItem != nullptr);

        QCOMPARE(prodItem->data(0, NavigationCountRole).toString(), QStringLiteral("(0/3)"));
        QCOMPARE(prodItem->data(0, GroupOpenCountRole).toInt(), 0);
        QCOMPARE(devItem->data(0, NavigationCountRole).toString(), QStringLiteral("(0/2)"));

        // Group badge must stay visible even when showCounts is turned off.
        ObjectNavigationSettings navSettings;
        navSettings.showCounts = false;
        pane.setObjectNavigationSettings(navSettings);
        QCOMPARE(prodItem->data(0, NavigationCountRole).toString(), QStringLiteral("(0/3)"));

        pane.setSshConnected(QStringLiteral("p1"), true);
        pane.refreshConnectionStates({});
        QCOMPARE(prodItem->data(0, NavigationCountRole).toString(), QStringLiteral("(1/3)"));
        QCOMPARE(prodItem->data(0, GroupOpenCountRole).toInt(), 1);
        QVERIFY(prodItem->toolTip(0).contains(QStringLiteral("1")));
        QVERIFY(prodItem->toolTip(0).contains(QStringLiteral("Prod A")));
        QCOMPARE(pane.openConnectionIdsInGroup(QStringLiteral("g-prod")), QStringList{QStringLiteral("p1")});
        QCOMPARE(pane.openConnectionIds(), QStringList{QStringLiteral("p1")});

        pane.setSshConnected(QStringLiteral("p2"), true);
        pane.refreshConnectionStates({});
        QCOMPARE(prodItem->data(0, NavigationCountRole).toString(), QStringLiteral("(2/3)"));
        QCOMPARE(prodItem->data(0, GroupOpenCountRole).toInt(), 2);

        pane.setSshConnected(QStringLiteral("p1"), false);
        pane.refreshConnectionStates({});
        QCOMPARE(prodItem->data(0, NavigationCountRole).toString(), QStringLiteral("(1/3)"));
    }

    void inlineHoverCloseButtonAndContextMenuActions() {
        // 1. Node action definitions
        QVERIFY(nodeActions(QStringLiteral("group")).contains(NodeAction::DisconnectGroup));
        QVERIFY(nodeActions(QStringLiteral("root")).contains(NodeAction::DisconnectAll));

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QueryService service;
        QVector<ConnectionProfile> profiles;
        ConnectionProfile p1;
        p1.id = QStringLiteral("ssh-1");
        p1.name = QStringLiteral("Bastion");
        p1.groupId = QStringLiteral("g1");
        p1.driver = DatabaseKind::Ssh;
        p1.host = QStringLiteral("127.0.0.1");
        profiles.push_back(p1);

        ProfileStore store(dir.filePath(QStringLiteral("profiles.json")));
        QJsonObject tableSettings;
        NavigationPane pane(service, profiles, store, dir.filePath(QStringLiteral("meta.db")),
                            tableSettings, [](const QJsonObject &) { return true; },
                            [](ConnectionProfile &) { return false; });
        pane.setConnectionGroups({{QStringLiteral("g1"), QStringLiteral("Ops")}});
        pane.rebuild();
        pane.resize(320, 260);
        pane.show();
        QTest::qWait(20);

        auto *tree = pane.findChild<QTreeWidget *>(QStringLiteral("connectionTree"));
        QVERIFY(tree != nullptr);
        QVERIFY(pane.findChild<QToolButton *>(QStringLiteral("closeAllConnectionsButton")) == nullptr);
        auto *groupItem = tree->topLevelItem(0);
        auto *connItem = groupItem->child(0);
        QVERIFY(groupItem != nullptr && connItem != nullptr);

        // Closed state: context menu actions disabled.
        {
            QMenu menu;
            pane.appendGroupAction(menu, NodeAction::DisconnectGroup, groupItem);
            pane.appendGroupAction(menu, NodeAction::DisconnectAll, nullptr);
            auto *grpAct = menu.findChild<QAction *>(QStringLiteral("contextCloseGroupConnections"));
            auto *allAct = menu.findChild<QAction *>(QStringLiteral("contextCloseAllConnections"));
            QVERIFY(grpAct != nullptr && !grpAct->isEnabled());
            QVERIFY(allAct != nullptr && !allAct->isEnabled());
        }

        // Open connection: context menu actions enabled and emit expected signals.
        pane.setSshConnected(QStringLiteral("ssh-1"), true);
        pane.refreshConnectionStates({});
        QTest::qWait(20);
        QSignalSpy closeGrpSpy(&pane, &NavigationPane::closeGroupConnectionsRequested);
        QSignalSpy closeAllSpy(&pane, &NavigationPane::closeAllConnectionsRequested);
        {
            QMenu menu;
            pane.appendGroupAction(menu, NodeAction::DisconnectGroup, groupItem);
            pane.appendGroupAction(menu, NodeAction::DisconnectAll, nullptr);
            auto *grpAct = menu.findChild<QAction *>(QStringLiteral("contextCloseGroupConnections"));
            auto *allAct = menu.findChild<QAction *>(QStringLiteral("contextCloseAllConnections"));
            QVERIFY(grpAct != nullptr && grpAct->isEnabled());
            QVERIFY(allAct != nullptr && allAct->isEnabled());
            grpAct->trigger();
            allAct->trigger();
        }
        QCOMPARE(closeGrpSpy.count(), 1);
        QCOMPARE(closeGrpSpy.at(0).at(0).toString(), QStringLiteral("g1"));
        QCOMPARE(closeAllSpy.count(), 1);
        QVERIFY(groupItem->isExpanded());
    }

    void compactNavQuickButtonsAndPersistentSearchOptionsMenu() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QueryService service;
        QVector<ConnectionProfile> profiles;
        ProfileStore store(dir.filePath(QStringLiteral("profiles.json")));
        QJsonObject tableSettings;
        NavigationPane pane(service, profiles, store, dir.filePath(QStringLiteral("meta.db")),
                            tableSettings, [](const QJsonObject &) { return true; },
                            [](ConnectionProfile &) { return false; });
        pane.resize(320, 420);
        pane.show();
        QTest::qWait(20);

        QVERIFY(pane.findChild<QToolButton *>(QStringLiteral("closeAllConnectionsButton")) == nullptr);
        auto *collapseBtn = pane.findChild<QToolButton *>(QStringLiteral("collapseNavigation"));
        auto *optionsBtn = pane.findChild<QToolButton *>(QStringLiteral("navSearchOptions"));
        auto *optMenu = optionsBtn ? static_cast<ui::ToolbarMenu *>(optionsBtn->findChild<QMenu *>(QStringLiteral("navSearchOptionsMenu"))) : nullptr;
        QVERIFY(collapseBtn && optionsBtn && optMenu);

        // Collapse button is icon-only with hover tooltip.
        QVERIFY(collapseBtn->text().isEmpty());
        QCOMPARE(collapseBtn->toolButtonStyle(), Qt::ToolButtonIconOnly);
        QVERIFY(!collapseBtn->toolTip().isEmpty());

        // Search options menu stays open across multiple selections and clears.
        QVERIFY(optMenu->stayOpenOnTrigger());
        optMenu->togglePopup();
        QTRY_VERIFY(optMenu->isVisible());

        auto clickAction = [&](const char *objectName) -> QAction * {
            auto *act = optMenu->findChild<QAction *>(QLatin1String(objectName));
            if (!act) return nullptr;
            const QRect rect = optMenu->actionGeometry(act);
            if (!rect.isValid()) return nullptr;
            QTest::mouseClick(optMenu, Qt::LeftButton, Qt::NoModifier, rect.center());
            QCoreApplication::processEvents();
            return act;
        };

        auto *actExact = clickAction("navSearchModeExact");
        QVERIFY(actExact && actExact->isChecked());
        QVERIFY(optMenu->isVisible());

        auto *actCase = clickAction("navSearchCaseSensitive");
        QVERIFY(actCase && actCase->isChecked());
        QVERIFY(optMenu->isVisible());

        auto *actTable = clickAction("navSearchTypeTable");
        QVERIFY(actTable && actTable->isChecked());
        QVERIFY(optMenu->isVisible());

        QVERIFY(clickAction("navSearchClearOptions") != nullptr);
        QVERIFY(!actExact->isChecked() && !actCase->isChecked() && !actTable->isChecked());
        QVERIFY(optMenu->isVisible());

        // Toggle closes when already open.
        optMenu->togglePopup();
        QTRY_VERIFY(!optMenu->isVisible());

        // Reopen and close via Escape.
        optMenu->togglePopup();
        QTRY_VERIFY(optMenu->isVisible());
        QTest::keyClick(optMenu, Qt::Key_Escape);
        QTRY_VERIFY(!optMenu->isVisible());
    }

    void perConnectionIdleTimeoutOverrideAndDisable() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString dbPath = dir.filePath(QStringLiteral("per_conn_idle.db"));
        quesail::ConnectionProfile a;
        a.id = QStringLiteral("idle-disable-sqlite");
        a.name = QStringLiteral("Idle Disabled");
        a.driver = quesail::DatabaseKind::SQLite;
        a.database = dbPath;
        a.advanced.idleSessionTimeoutMinutes = 0;

        // Roundtrip JSON serialization preserves -1, 0, and custom minutes.
        for (int v : {-1, 0, 5}) {
            quesail::ConnectionProfile copy = a;
            copy.advanced.idleSessionTimeoutMinutes = v;
            quesail::ConnectionProfile decoded;
            decoded.driver = quesail::DatabaseKind::SQLite;
            quesail::readConnectionOptions(decoded, quesail::connectionOptionsJson(copy));
            QCOMPARE(decoded.advanced.idleSessionTimeoutMinutes, v);
        }

        {
            QFile initFile(dbPath);
            QVERIFY(initFile.open(QIODevice::WriteOnly));
            initFile.close();
            auto db = quesail::connectDatabase(a);
            const auto created = db->execute(
                QStringLiteral("CREATE VIEW v_keep AS SELECT 1 AS id;"),
                {}, std::make_shared<std::atomic_bool>(false));
            QVERIFY2(created.error.isEmpty(), qPrintable(created.error));
        }

        quesail::CatalogNode node;
        node.kind = QStringLiteral("view"); node.database = dbPath; node.name = node.object = QStringLiteral("v_keep");
        quesail::QueryService service;
        service.setIdleSessionTimeoutMinutes(15);
        bool done = false;
        QObject::connect(&service, &quesail::QueryService::sourceDesignCompleted,
                         [&](const QString &id, const quesail::SourceDesignResult &) {
                             if (id == QLatin1String("keep-open")) done = true;
                         });
        QVERIFY(service.sourceDefinition(a, node, QStringLiteral("keep-open")));
        QTRY_VERIFY_WITH_TIMEOUT(done, 5000);
        QVERIFY(service.isConnected(a.id));

        // Automatic reap (override == -1) respects per-connection 0 (disabled).
        service.reapIdleSessions(-1);
        QTest::qWait(150);
        QVERIFY(service.isConnected(a.id));

        // Explicit 0ms override reaps immediately.
        service.reapIdleSessions(0);
        QTRY_VERIFY_WITH_TIMEOUT(!service.isConnected(a.id), 5000);
    }

    void explicitMetadataSyncCallbackReportsCompletion() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString dbPath = dir.filePath(QStringLiteral("explicit_sync.db"));
        const QString cachePath = dir.filePath(QStringLiteral("explicit_sync_cache.sqlite"));
        quesail::ConnectionProfile p;
        p.id = QStringLiteral("explicit-sync-sqlite");
        p.name = QStringLiteral("Explicit Sync");
        p.driver = quesail::DatabaseKind::SQLite;
        p.database = dbPath;
        {
            QFile initFile(dbPath);
            QVERIFY(initFile.open(QIODevice::WriteOnly));
            initFile.close();
            auto db = quesail::connectDatabase(p);
            const auto created = db->execute(
                QStringLiteral("CREATE TABLE orders(id INTEGER PRIMARY KEY);"),
                {}, std::make_shared<std::atomic_bool>(false));
            QVERIFY2(created.error.isEmpty(), qPrintable(created.error));
        }
        QVector<quesail::ConnectionProfile> profiles{p};
        quesail::QueryService service;
        QTabWidget tabs;
        MetadataController controller(service, tabs, profiles, cachePath, true);
        bool called = false, gotOk = false;
        int gotCount = 0;
        controller.setExplicitSyncCallback([&](const QString &, bool ok, int count, const QString &) {
            called = true; gotOk = ok; gotCount = count;
        });
        QVERIFY(controller.forceRefreshScope(p.id, dbPath, {}));
        QTRY_VERIFY_WITH_TIMEOUT(called, 5000);
        QVERIFY(gotOk);
        QVERIFY(gotCount >= 1);
    }

    void dataReadClearsManuallyDisconnectedState() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString dbPath = dir.filePath(QStringLiteral("data_wake.db"));
        const QString cachePath = dir.filePath(QStringLiteral("data_wake_cache.sqlite"));
        quesail::ConnectionProfile p;
        p.id = QStringLiteral("data-wake-sqlite");
        p.name = QStringLiteral("Data Wake");
        p.driver = quesail::DatabaseKind::SQLite;
        p.database = dbPath;
        {
            QFile initFile(dbPath);
            QVERIFY(initFile.open(QIODevice::WriteOnly));
            initFile.close();
            auto db = quesail::connectDatabase(p);
            const auto created = db->execute(
                QStringLiteral("CREATE TABLE items(id INTEGER PRIMARY KEY);"),
                {}, std::make_shared<std::atomic_bool>(false));
            QVERIFY2(created.error.isEmpty(), qPrintable(created.error));
        }
        QVector<quesail::ConnectionProfile> profiles{p};
        quesail::QueryService service;
        QTabWidget tabs;
        MetadataController controller(service, tabs, profiles, cachePath, true);
        controller.markManuallyDisconnected(p.id);
        QVERIFY(controller.isManuallyDisconnected(p.id));

        quesail::CatalogNode tbl;
        tbl.kind = QStringLiteral("table"); tbl.database = dbPath; tbl.name = tbl.object = QStringLiteral("items");
        bool done = false;
        QObject::connect(&service, &quesail::QueryService::tableDesignCompleted,
                         [&](const QString &id, const quesail::TableDesignResult &) {
                             if (id == QLatin1String("wake-tbl")) done = true;
                         });
        QVERIFY(service.tableDefinition(p, tbl, QStringLiteral("wake-tbl")));
        QTRY_VERIFY_WITH_TIMEOUT(done, 5000);
        QVERIFY(!controller.isManuallyDisconnected(p.id));
    }

    void navigationThreeStateVisualAndReExpandWakesDisconnected() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        quesail::ConnectionProfile p;
        p.id = QStringLiteral("three-state-sqlite");
        p.name = QStringLiteral("Three State");
        p.driver = quesail::DatabaseKind::SQLite;
        p.database = dir.filePath(QStringLiteral("three_state.db"));
        QVector<quesail::ConnectionProfile> profiles{p};
        quesail::ProfileStore store(dir.filePath(QStringLiteral("profiles.sqlite")));
        store.save(profiles);
        quesail::QueryService service;
        QJsonObject tableSettings;
        NavigationPane pane(service, profiles, store, dir.filePath(QStringLiteral("meta.sqlite")),
                            tableSettings, [](const QJsonObject &) { return true; },
                            [](quesail::ConnectionProfile &) { return false; });
        bool manuallyDisc = false;
        pane.setManuallyDisconnectedChecker([&](const QString &id) { return id == p.id && manuallyDisc; });
        pane.rebuild();
        auto *item = pane.connectionItem(p.id);
        QVERIFY(item != nullptr);

        // Standby: full-color icon (not muted) + tooltip mentions standby.
        pane.refreshConnectionStates({});
        QCOMPARE(item->data(0, MutedIconRole).toBool(), false);
        QVERIFY(item->toolTip(0).contains(QStringLiteral("待机")));

        // Manually disconnected: dimmed icon + tooltip mentions disconnected.
        manuallyDisc = true;
        pane.refreshConnectionStates({});
        QCOMPARE(item->data(0, MutedIconRole).toBool(), true);
        QVERIFY(item->toolTip(0).contains(QStringLiteral("已断开")));

        // Expanding a cached connection still emits connectionExpanded.
        item->setData(0, LoadedRole, true);
        QSignalSpy expandedSpy(&pane, &NavigationPane::connectionExpanded);
        pane.requestLoad(item);
        QCOMPARE(expandedSpy.count(), 1);
        QCOMPARE(expandedSpy.first().first().toString(), p.id);
    }

    void startupAutoConnectFailsSilentlyWithAggregatedSummary() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());

        quesail::ConnectionProfile p1;
        p1.id = QStringLiteral("auto-pg-nocred");
        p1.name = QStringLiteral("Auto PG Offline");
        p1.driver = quesail::DatabaseKind::PostgreSQL;
        p1.host = QStringLiteral("127.0.0.1");
        p1.port = 1;
        p1.savePassword = false;
        p1.advanced.autoConnect = true;

        quesail::ConnectionProfile p2;
        p2.id = QStringLiteral("auto-sqlite-bad");
        p2.name = QStringLiteral("Auto SQLite BadPath");
        p2.driver = quesail::DatabaseKind::SQLite;
        p2.database = dir.filePath(QStringLiteral("no_such_dir_xyz/missing.db"));
        p2.advanced.autoConnect = true;

        QVector<quesail::ConnectionProfile> profiles{p1, p2};
        quesail::ProfileStore store(dir.filePath(QStringLiteral("profiles.sqlite")));
        store.save(profiles);
        quesail::QueryService service;
        QJsonObject tableSettings;
        NavigationPane pane(service, profiles, store, dir.filePath(QStringLiteral("meta.sqlite")),
                            tableSettings, [](const QJsonObject &) { return true; },
                            [](quesail::ConnectionProfile &) { return false; });
        pane.setSilentCredentialLoader([](quesail::ConnectionProfile &) { return true; });
        pane.rebuild();

        QSignalSpy errorSpy(&pane, &NavigationPane::errorOccurred);
        QSignalSpy driverSpy(&pane, &NavigationPane::missingDriverDetected);
        QSignalSpy statusSpy(&pane, &NavigationPane::statusChanged);

        // Single failure emits named non-blocking status message and collapses silently.
        pane.startStartupAutoConnect(QStringList{p1.id});
        QTRY_VERIFY_WITH_TIMEOUT(!pane.startupAutoConnectActive(), 5000);
        QCOMPARE(errorSpy.count(), 0);
        QCOMPARE(driverSpy.count(), 0);
        QCOMPARE(pane.startupAutoConnectFailureCount(), 1);
        auto *item1 = pane.connectionItem(p1.id);
        QVERIFY(item1 != nullptr);
        QVERIFY(!item1->isExpanded());
        QCOMPARE(item1->childCount(), 0);
        QVERIFY(item1->toolTip(0).contains(QStringLiteral("上次启动自动连接失败")));
        QVERIFY(!statusSpy.isEmpty());
        QVERIFY(statusSpy.last().first().toString().contains(p1.name));

        // Multiple failures (credential skip + async catalog failure) aggregate count in status bar with zero modals.
        statusSpy.clear();
        pane.startStartupAutoConnect(QStringList{p1.id, p2.id});
        QTRY_VERIFY_WITH_TIMEOUT(!pane.startupAutoConnectActive(), 10000);
        QCOMPARE(errorSpy.count(), 0);
        QCOMPARE(driverSpy.count(), 0);
        QCOMPARE(pane.startupAutoConnectFailureCount(), 2);
        auto *item2 = pane.connectionItem(p2.id);
        QVERIFY(item2 != nullptr);
        QVERIFY(!item1->isExpanded());
        QVERIFY(!item2->isExpanded());
        QCOMPARE(item2->childCount(), 0);
        QVERIFY(item2->toolTip(0).contains(QStringLiteral("上次启动自动连接失败")));
        QVERIFY(!statusSpy.isEmpty());
        QVERIFY(statusSpy.last().first().toString().contains(QStringLiteral("2")));
    }

    void adaptiveCatalogCacheSwrPreemptionAndChunkedLoad() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString metaPath = dir.filePath(QStringLiteral("meta.sqlite"));

        quesail::ConnectionProfile p;
        p.id = QStringLiteral("large-db-prof");
        p.name = QStringLiteral("Large PG");
        p.driver = quesail::DatabaseKind::PostgreSQL;
        p.advanced.catalogLoadMode = quesail::CatalogLoadMode::Large;
        QVector<quesail::ConnectionProfile> profiles{p};
        quesail::ProfileStore store(dir.filePath(QStringLiteral("profiles.sqlite")));
        store.save(profiles);

        quesail::CatalogNode viewsFolder;
        viewsFolder.kind = QStringLiteral("views");
        viewsFolder.database = QStringLiteral("app");
        viewsFolder.schema = QStringLiteral("public");
        viewsFolder.name = QStringLiteral("视图");
        viewsFolder.expandable = true;

        // Seed 1,200 cached view nodes with truncation + nextCursor.
        quesail::CachedCatalogFolder cached;
        cached.truncated = true;
        cached.nextCursor = QStringLiteral("v_1199");
        cached.elapsedMs = 4200;
        cached.updatedMs = QDateTime::currentMSecsSinceEpoch();
        for (int i = 0; i < 1200; ++i) {
            quesail::CatalogNode v;
            v.kind = QStringLiteral("view");
            v.database = QStringLiteral("app");
            v.schema = QStringLiteral("public");
            v.name = QStringLiteral("v_%1").arg(i, 4, 10, QLatin1Char('0'));
            v.object = v.name;
            v.expandable = true;
            cached.nodes.append(v);
        }
        quesail::CatalogTreeCache cache(metaPath);
        QVERIFY(cache.saveFolder(p.id, quesail::catalogTreeScopeKey(viewsFolder), cached));

        quesail::QueryService service;
        QJsonObject tableSettings;
        NavigationPane pane(service, profiles, store, metaPath,
                            tableSettings, [](const QJsonObject &) { return true; },
                            [](quesail::ConnectionProfile &) { return false; });
        pane.rebuild();
        auto *connItem = pane.connectionItem(p.id);
        QVERIFY(connItem != nullptr);

        // Attach cached folder node and serve via Large DB mode (no server hit required).
        auto *folderItem = new QTreeWidgetItem(connItem);
        folderItem->setData(0, ProfileRole, p.id);
        folderItem->setData(0, CatalogRole, QVariant::fromValue(viewsFolder));
        folderItem->setData(0, LoadedRole, false);

        QSignalSpy statusSpy(&pane, &NavigationPane::statusChanged);
        bool shouldRevalidate = true;
        QVERIFY(NavigationCatalogCacheAccess::tryServeCachedCatalogFolder(pane, folderItem, &shouldRevalidate));
        QCOMPARE(shouldRevalidate, false);
        QVERIFY(folderItem->data(0, LoadedRole).toBool());
        QVERIFY(!statusSpy.isEmpty());
        QVERIFY(statusSpy.last().first().toString().contains(QStringLiteral("1200")));

        // Verify chunked insertion finishes all 1,200 views + 1 trailing loadMore node.
        QTRY_COMPARE_WITH_TIMEOUT(folderItem->childCount(), 1201, 5000);
        const auto lastNode = folderItem->child(1200)->data(0, CatalogRole).value<quesail::CatalogNode>();
        QCOMPARE(lastNode.kind, QStringLiteral("loadMore"));
        QCOMPARE(lastNode.key, QStringLiteral("v_1199"));

        // Verify prefetchCounts is automatically disabled for Large tier.
        QCOMPARE(NavigationCatalogCacheAccess::prefetchCountsAllowedForItem(pane, folderItem), false);
        // Verify explicit Standard mode keeps prefetchCounts enabled.
        profiles[0].advanced.catalogLoadMode = quesail::CatalogLoadMode::Standard;
        QCOMPARE(NavigationCatalogCacheAccess::prefetchCountsAllowedForItem(pane, folderItem), true);

        // Verify degraded badge annotation + context menu actions appear only when degraded.
        profiles[0].advanced.catalogLoadMode = quesail::CatalogLoadMode::Auto;
        QString stdComment;
        NavigationCatalogCacheAccess::applyDegradedFolderAnnotation(pane, folderItem, stdComment);
        QVERIFY(stdComment.isEmpty());
        {
            QMenu stdMenu;
            NavigationCatalogCacheAccess::appendNavigationCatalogCacheMenu(pane, stdMenu, folderItem);
            QVERIFY(stdMenu.findChild<QAction *>(QStringLiteral("contextCatalogRefreshStandard")) == nullptr);
        }

        profiles[0].advanced.catalogLoadMode = quesail::CatalogLoadMode::Large;
        QString largeComment;
        NavigationCatalogCacheAccess::applyDegradedFolderAnnotation(pane, folderItem, largeComment);
        QVERIFY(!largeComment.isEmpty());
        {
            QMenu largeMenu;
            NavigationCatalogCacheAccess::appendNavigationCatalogCacheMenu(pane, largeMenu, folderItem);
            QVERIFY(largeMenu.findChild<QAction *>(QStringLiteral("contextCatalogRefreshStandard")) != nullptr);
            QVERIFY(largeMenu.findChild<QAction *>(QStringLiteral("contextCatalogClearCacheResetTier")) != nullptr);
        }

        // Verify SWR incremental diff preserves an already-expanded child item without collapsing it.
        profiles[0].advanced.catalogLoadMode = quesail::CatalogLoadMode::Standard;
        quesail::CatalogNode tblFolder;
        tblFolder.kind = QStringLiteral("tables");
        tblFolder.database = QStringLiteral("app");
        tblFolder.schema = QStringLiteral("public");
        tblFolder.name = QStringLiteral("表");
        tblFolder.expandable = true;
        auto *tblFolderItem = new QTreeWidgetItem(connItem);
        tblFolderItem->setData(0, ProfileRole, p.id);
        tblFolderItem->setData(0, CatalogRole, QVariant::fromValue(tblFolder));
        quesail::CatalogNode t1;
        t1.kind = QStringLiteral("table");
        t1.database = QStringLiteral("app");
        t1.schema = QStringLiteral("public");
        t1.name = QStringLiteral("orders");
        t1.object = QStringLiteral("orders");
        t1.expandable = true;
        quesail::CachedCatalogFolder tblCache;
        tblCache.nodes.append(t1);
        tblCache.updatedMs = QDateTime::currentMSecsSinceEpoch();
        QVERIFY(cache.saveFolder(p.id, quesail::catalogTreeScopeKey(tblFolder), tblCache));

        bool swrRevalidate = false;
        QVERIFY(NavigationCatalogCacheAccess::tryServeCachedCatalogFolder(pane, tblFolderItem, &swrRevalidate));
        QCOMPARE(swrRevalidate, true);
        QCOMPARE(tblFolderItem->childCount(), 1);
        QTreeWidgetItem *ordersItem = tblFolderItem->child(0);
        ordersItem->setExpanded(true);
        auto *colsChild = new QTreeWidgetItem(ordersItem, {QStringLiteral("列")});

        quesail::CatalogResult liveSame;
        liveSame.nodes.append(t1);
        liveSame.elapsedMs = 40;
        NavigationCatalogCacheAccess::applyCatalogFolderNodes(pane, tblFolderItem, tblFolder, liveSame);
        QCOMPARE(tblFolderItem->child(0), ordersItem);
        QVERIFY(ordersItem->isExpanded());
        QCOMPARE(ordersItem->childCount(), 1);
        QCOMPARE(ordersItem->child(0), colsChild);

        // Verify server prefix search button visibility & activation inserts an unloaded table.
        profiles[0].advanced.catalogLoadMode = quesail::CatalogLoadMode::Large;
        auto *tree = pane.findChild<QTreeWidget *>(QStringLiteral("connectionTree"));
        QVERIFY(tree != nullptr);
        tree->setCurrentItem(tblFolderItem);
        NavigationCatalogCacheAccess::updateServerPrefixSearchBar(pane, QStringLiteral("inv_"), 0);
        auto *prefixBtn = pane.findChild<QToolButton *>(QStringLiteral("navServerPrefixSearchBtn"));
        QVERIFY(prefixBtn != nullptr);
        QVERIFY(!prefixBtn->isHidden());

        auto *cachedTree = pane.findChild<QTreeWidget *>(QStringLiteral("cachedNavigationResults"));
        QVERIFY(cachedTree != nullptr);
        quesail::CatalogNode remoteTbl = t1;
        remoteTbl.name = QStringLiteral("inv_2027");
        remoteTbl.object = QStringLiteral("inv_2027");
        auto *branch = new QTreeWidgetItem(cachedTree->invisibleRootItem(), {p.name});
        auto *leaf = new QTreeWidgetItem(branch, {remoteTbl.name});
        leaf->setData(0, ProfileRole, p.id);
        leaf->setData(0, CatalogRole, QVariant::fromValue(remoteTbl));
        leaf->setData(0, ServerSearchResultRole, true);
        QVERIFY(NavigationCatalogCacheAccess::activateServerPrefixSearchItem(pane, leaf));
        bool foundInserted = false;
        for (int i = 0; i < tblFolderItem->childCount(); ++i) {
            if (tblFolderItem->child(i)->data(0, CatalogRole).value<quesail::CatalogNode>().name ==
                QStringLiteral("inv_2027")) {
                foundInserted = true;
                break;
            }
        }
        QVERIFY(foundInserted);
        NavigationCatalogCacheAccess::flushCacheForTest(pane);
    }
};

QTEST_MAIN(NavigationStateRestoreTest)
#include "navigation_state_restore_test.moc"
