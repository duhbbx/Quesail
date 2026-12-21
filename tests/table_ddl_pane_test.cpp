#include "editor.hpp"
#include "main_window.hpp"
#include "query_pane.hpp"
#include "sqlite_fixture.hpp"
#include "table_ddl_pane.hpp"
#include "quesail/database.hpp"
#include "quesail/i18n.hpp"
#include "quesail/local_store.hpp"
#include "quesail/profile_store.hpp"
#include "quesail/table_copy_diagnostics.hpp"

#include <QApplication>
#include <QFrame>
#include <QHelpEvent>
#include <QLabel>
#include <QMenu>
#include <QTabBar>
#include <QTabWidget>
#include <QTemporaryDir>
#include <QTimer>
#include <QToolButton>
#include <QTreeWidget>
#include <QtTest>

namespace {

QString withSqliteFixture(const QString &dir) {
    quesail::ConnectionProfile profile;
    profile.id = QStringLiteral("sqlite-ddl-fixture");
    profile.name = QStringLiteral("SQLite DDL Fixture");
    profile.driver = quesail::DatabaseKind::SQLite;
    profile.database = quesail::test::sqliteFixture(dir);
    quesail::ProfileStore(quesail::localStorePath(dir)).save({profile});
    return dir;
}

} // namespace

class TableDdlPaneTest final : public QObject {
    Q_OBJECT
private slots:
    void nativeAndSynthesizedDdlStates();
    void errorAndCancelledStates();
    void mainWindowOpensAndDeduplicatesTableDdl();
    void workspaceTabHoverShowsDatabaseIconOnConnectionRow();
    void catalogTableCopyDiagnosticsReportsSpecificReasons();
};

void TableDdlPaneTest::nativeAndSynthesizedDdlStates() {
    quesail::ConnectionProfile sqlite;
    sqlite.id = QStringLiteral("sqlite-1");
    sqlite.name = QStringLiteral("SQLite Test");
    sqlite.driver = quesail::DatabaseKind::SQLite;
    quesail::CatalogNode node;
    node.kind = QStringLiteral("table");
    node.database = QStringLiteral("main");
    node.schema = QStringLiteral("main");
    node.name = node.object = QStringLiteral("orders");

    TableDdlPane pane(sqlite, node);
    QCOMPARE(pane.kind, quesail::WorkspaceTabKind::Definition);
    QCOMPARE(pane.profileId, sqlite.id);
    auto *view = pane.findChild<SqlReadOnlyView *>(QStringLiteral("returnedDefinitionSql"));
    auto *notice = pane.findChild<QLabel *>(QStringLiteral("tableDdlNotice"));
    auto *openInQuery = pane.findChild<QToolButton *>(QStringLiteral("openTableDdlInQuery"));
    QVERIFY(view && notice && openInQuery);
    QVERIFY(view->isReadOnly());
    QVERIFY(!openInQuery->isEnabled());
    QVERIFY(notice->textInteractionFlags().testFlag(Qt::TextSelectableByMouse));

    const QString raw = QStringLiteral("CREATE TABLE orders (id INTEGER PRIMARY KEY, total REAL);");
    quesail::CatalogObjectDetails nativeDetails;
    nativeDetails.sql = raw;
    pane.applyDetails(nativeDetails);
    QCOMPARE(view->sourceSql(), raw);
    QVERIFY(!view->toPlainText().isEmpty());
    QVERIFY(openInQuery->isEnabled());
    QVERIFY(notice->isHidden());

    const auto state = pane.sessionState();
    QCOMPARE(state.value(QStringLiteral("kind")).toString(), QStringLiteral("tableDdl"));
    QCOMPARE(state.value(QStringLiteral("profileId")).toString(), sqlite.id);
    QCOMPARE(state.value(QStringLiteral("object")).toString(), QStringLiteral("orders"));

    quesail::ConnectionProfile pg;
    pg.id = QStringLiteral("pg-1");
    pg.name = QStringLiteral("PG Test");
    pg.driver = quesail::DatabaseKind::PostgreSQL;
    node.database = QStringLiteral("app");
    node.schema = QStringLiteral("public");
    TableDdlPane pgPane(pg, node);
    auto *pgNotice = pgPane.findChild<QLabel *>(QStringLiteral("tableDdlNotice"));
    auto *pgView = pgPane.findChild<SqlReadOnlyView *>(QStringLiteral("returnedDefinitionSql"));
    auto *pgOpen = pgPane.findChild<QToolButton *>(QStringLiteral("openTableDdlInQuery"));
    QVERIFY(pgNotice && pgView && pgOpen);
    quesail::CatalogObjectDetails synth;
    synth.sql = QStringLiteral("CREATE TABLE public.orders (id integer PRIMARY KEY);");
    synth.properties.push_back({QStringLiteral("SQL 来源"), QStringLiteral("根据目录中的表结构生成")});
    pgPane.applyDetails(synth);
    QVERIFY(pgView->isReadOnly());
    QCOMPARE(pgView->sourceSql(), synth.sql);
    QVERIFY(pgOpen->isEnabled());
    QVERIFY(!pgNotice->isHidden());
    QCOMPARE(pgNotice->text(), quesail::trText(QStringLiteral("根据目录中的表结构生成")));
    QVERIFY(pgNotice->textInteractionFlags().testFlag(Qt::TextSelectableByMouse));
}

void TableDdlPaneTest::errorAndCancelledStates() {
    quesail::ConnectionProfile profile;
    profile.id = QStringLiteral("dm-1");
    profile.name = QStringLiteral("DM Test");
    profile.driver = quesail::DatabaseKind::Dameng;
    quesail::CatalogNode node;
    node.kind = QStringLiteral("table");
    node.database = QStringLiteral("DM");
    node.schema = QStringLiteral("SYSDBA");
    node.name = node.object = QStringLiteral("users");

    TableDdlPane pane(profile, node);
    auto *notice = pane.findChild<QLabel *>(QStringLiteral("tableDdlNotice"));
    auto *openInQuery = pane.findChild<QToolButton *>(QStringLiteral("openTableDdlInQuery"));
    QVERIFY(notice && openInQuery);

    quesail::CatalogObjectDetails err;
    err.error = QStringLiteral("Permission denied");
    pane.applyDetails(err);
    QVERIFY(!notice->isHidden());
    QCOMPARE(notice->text(), QStringLiteral("Permission denied"));
    QVERIFY(!openInQuery->isEnabled());

    quesail::CatalogObjectDetails cancelled;
    cancelled.cancelled = true;
    pane.applyDetails(cancelled);
    QVERIFY(!notice->isHidden());
    QCOMPARE(notice->text(), quesail::trText(QStringLiteral("读取已取消")));
    QVERIFY(!openInQuery->isEnabled());
}

void TableDdlPaneTest::mainWindowOpensAndDeduplicatesTableDdl() {
    QTemporaryDir dir;
    auto token = quesail::cancellation();
    quesail::ConnectionProfile dbProfile;
    dbProfile.database = quesail::test::sqliteFixture(dir.path());
    auto db = quesail::connectDatabase(dbProfile);
    QVERIFY(db->execute(QStringLiteral("CREATE TABLE ddl_demo (id INTEGER PRIMARY KEY, name TEXT)"), {}, token).error.isEmpty());

    MainWindow window(withSqliteFixture(dir.path()));
    window.show();
    auto *tree = window.findChild<QTreeWidget *>(QStringLiteral("connectionTree"));
    auto *tabs = window.findChild<QTabWidget *>(QStringLiteral("queryTabs"));
    QVERIFY(tree && tabs);
    auto *connItem = tree->topLevelItem(0);
    QVERIFY(connItem);
    connItem->setExpanded(true);

    QTreeWidgetItem *tableItem = nullptr;
    QTRY_VERIFY_WITH_TIMEOUT(([&] {
        for (int i = 0; i < connItem->childCount(); ++i) {
            auto *child = connItem->child(i);
            const auto node = child->data(0, Qt::UserRole + 2).value<quesail::CatalogNode>();
            if (node.kind == QStringLiteral("tables")) {
                child->setExpanded(true);
                for (int j = 0; j < child->childCount(); ++j) {
                    auto *tbl = child->child(j);
                    const auto tn = tbl->data(0, Qt::UserRole + 2).value<quesail::CatalogNode>();
                    if (tn.kind == QStringLiteral("table") && tn.object == QStringLiteral("ddl_demo")) {
                        tableItem = tbl;
                        return true;
                    }
                }
            }
            if (node.kind == QStringLiteral("database") || node.kind == QStringLiteral("schema")) {
                child->setExpanded(true);
                for (int j = 0; j < child->childCount(); ++j) {
                    auto *folder = child->child(j);
                    const auto fn = folder->data(0, Qt::UserRole + 2).value<quesail::CatalogNode>();
                    if (fn.kind == QStringLiteral("tables")) {
                        folder->setExpanded(true);
                        for (int k = 0; k < folder->childCount(); ++k) {
                            auto *tbl = folder->child(k);
                            const auto tn = tbl->data(0, Qt::UserRole + 2).value<quesail::CatalogNode>();
                            if (tn.kind == QStringLiteral("table") && tn.object == QStringLiteral("ddl_demo")) {
                                tableItem = tbl;
                                return true;
                            }
                        }
                    }
                }
            }
        }
        return false;
    }()), 8000);
    QVERIFY(tableItem);

    const auto invokeViewDdl = [&]() {
        tree->setCurrentItem(tableItem);
        bool invoked = false;
        QTimer::singleShot(30, &window, [&] {
            auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
            if (!menu)
                return;
            for (auto *action : menu->actions()) {
                if (action->text() == quesail::trText(QStringLiteral("查看定义 / 结构")) && action->isEnabled()) {
                    invoked = true;
                    action->trigger();
                    break;
                }
            }
            menu->close();
        });
        tree->scrollToItem(tableItem);
        QMetaObject::invokeMethod(tree, "customContextMenuRequested", Qt::DirectConnection,
                                  Q_ARG(QPoint, tree->visualItemRect(tableItem).center()));
        return invoked;
    };

    QVERIFY(invokeViewDdl());
    auto *ddlPane = qobject_cast<TableDdlPane *>(tabs->currentWidget());
    QVERIFY(ddlPane);
    auto *source = ddlPane->findChild<SqlReadOnlyView *>(QStringLiteral("returnedDefinitionSql"));
    QVERIFY(source && source->isReadOnly());
    QTRY_VERIFY_WITH_TIMEOUT(source->sourceSql().contains(QStringLiteral("CREATE TABLE ddl_demo")), 8000);

    const int beforeCount = tabs->count();
    QVERIFY(invokeViewDdl());
    QCOMPARE(tabs->count(), beforeCount);
    QCOMPARE(tabs->currentWidget(), ddlPane);

    auto *openInQuery = ddlPane->findChild<QToolButton *>(QStringLiteral("openTableDdlInQuery"));
    QVERIFY(openInQuery && openInQuery->isEnabled());
    openInQuery->click();
    auto *queryPane = qobject_cast<QueryPane *>(tabs->currentWidget());
    QVERIFY(queryPane && queryPane->kind == quesail::WorkspaceTabKind::Query);
    QVERIFY(!queryPane->editor->isReadOnly());
    QVERIFY(queryPane->editor->toPlainText().contains(QStringLiteral("CREATE TABLE ddl_demo")));
}

void TableDdlPaneTest::workspaceTabHoverShowsDatabaseIconOnConnectionRow() {
    QTemporaryDir dir;
    MainWindow window(withSqliteFixture(dir.path()));
    window.show();
    auto *tabs = window.findChild<QTabWidget *>(QStringLiteral("queryTabs"));
    QVERIFY(tabs && tabs->count() > 0);
    auto *tabBar = tabs->tabBar();
    QVERIFY(tabBar);
    const QPoint localPos = tabBar->tabRect(0).center();
    QHelpEvent help(QEvent::ToolTip, localPos, tabBar->mapToGlobal(localPos));
    QApplication::sendEvent(tabBar, &help);

    auto *card = tabBar->findChild<QFrame *>(QStringLiteral("hoverDetailsCard"));
    QVERIFY(card && card->isVisible());
    auto *rowIcon = card->findChild<QLabel *>(QStringLiteral("hoverDetailsRowIcon"));
    QVERIFY(rowIcon);
    QVERIFY(!rowIcon->pixmap().isNull());
    bool foundConnectionName = false;
    for (auto *label : card->findChildren<QLabel *>()) {
        if (label->text().contains(QStringLiteral("SQLite DDL Fixture")) ||
            label->accessibleDescription().contains(QStringLiteral("SQLite DDL Fixture"))) {
            foundConnectionName = true;
            break;
        }
    }
    QVERIFY(foundConnectionName);
}

void TableDdlPaneTest::catalogTableCopyDiagnosticsReportsSpecificReasons() {
    quesail::TableDefinition clean;
    quesail::TableColumn idCol;
    idCol.name = QStringLiteral("ID");
    clean.columns.push_back(idCol);
    QVERIFY(quesail::explainCatalogTableCopyBlockers(quesail::DatabaseKind::Dameng, clean).isEmpty());
    QVERIFY(quesail::formatCatalogTableCopyBlockerError(quesail::DatabaseKind::Dameng, clean).isEmpty());

    quesail::TableDefinition dm = clean;
    dm.columns[0].autoIncrement = true;
    quesail::TableColumn extra;
    extra.name = QStringLiteral("EXTRA");
    extra.protectedReason = QStringLiteral("虚拟列表达式");
    dm.columns.push_back(extra);
    dm.node.tableProperties.insert(QStringLiteral("partitionedTable"), true);
    quesail::TableObject trg;
    trg.kind = quesail::TableObjectKind::Trigger;
    trg.name = QStringLiteral("TRG_CUSTOMERS");
    dm.objects.push_back(trg);
    const QString dmErr = quesail::formatCatalogTableCopyBlockerError(quesail::DatabaseKind::Dameng, dm);
    QVERIFY(dmErr.contains(QStringLiteral("ID")));
    QVERIFY(dmErr.contains(QStringLiteral("IDENTITY")));
    QVERIFY(dmErr.contains(QStringLiteral("EXTRA")));
    QVERIFY(dmErr.contains(QStringLiteral("虚拟列表达式")));
    QVERIFY(dmErr.contains(QStringLiteral("分区表")));
    QVERIFY(dmErr.contains(QStringLiteral("TRG_CUSTOMERS")));

    quesail::TableDefinition yashan = clean;
    yashan.engine = QStringLiteral("TAC");
    const QString yashanErr = quesail::formatCatalogTableCopyBlockerError(quesail::DatabaseKind::YashanDb, yashan);
    QVERIFY(yashanErr.contains(QStringLiteral("TAC")));

    quesail::TableDefinition db2 = clean;
    db2.node.tableProperties.insert(QStringLiteral("db2SpecialTable"), true);
    const QString db2Err = quesail::formatCatalogTableCopyBlockerError(quesail::DatabaseKind::Db2, db2, true);
    QVERIFY(db2Err.contains(QStringLiteral("Db2")));
    QVERIFY(db2Err.contains(QStringLiteral("转储")));

    quesail::TableDefinition many;
    for (int i = 0; i < 15; ++i) {
        quesail::TableColumn col;
        col.name = QStringLiteral("C%1").arg(i);
        col.protectedReason = QStringLiteral("unsupported");
        many.columns.push_back(col);
    }
    const QString manyErr = quesail::formatCatalogTableCopyBlockerError(quesail::DatabaseKind::Dameng, many);
    QVERIFY(manyErr.contains(QStringLiteral("其余 3 项未展开")));
}

QTEST_MAIN(TableDdlPaneTest)
#include "table_ddl_pane_test.moc"
