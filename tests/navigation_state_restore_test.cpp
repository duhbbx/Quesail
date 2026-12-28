// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "application_settings.hpp"
#include "navigation_pane.hpp"
#include "navigation_pane_roles.hpp"
#include "quesail/local_store.hpp"
#include "quesail/profile_store.hpp"
#include "quesail/query_service.hpp"
#include "select.hpp"
#include "workspace_session_store.hpp"

#include <QApplication>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QJsonArray>
#include <QMainWindow>
#include <QPushButton>
#include <QTabWidget>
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
};

QTEST_MAIN(NavigationStateRestoreTest)
#include "navigation_state_restore_test.moc"
