#include "application_help.hpp"
#include "application_settings.hpp"
#include "chrome_buttons.hpp"
#include "data_transfer_pane.hpp"
#include "editor.hpp"
#include "editor_hover_preview.hpp"
#include "main_window.hpp"
#include "olap_table_design_pane.hpp"
#include "query_pane.hpp"
#include "sqlite_fixture.hpp"
#include "sql_outline.hpp"
#include "table_ddl_pane.hpp"
#include "theme_style.hpp"
#include "quesail/ui_theme.hpp"
#include "quesail/database.hpp"
#include "quesail/i18n.hpp"
#include "quesail/local_store.hpp"
#include "quesail/metadata_cache.hpp"
#include "quesail/node_actions.hpp"
#include "quesail/profile_store.hpp"
#include "quesail/query_service.hpp"
#include "quesail/sql/compiler/outline.hpp"
#include "quesail/table_copy_diagnostics.hpp"

#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QDialog>
#include <QFrame>
#include <QGridLayout>
#include <QHelpEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QPushButton>
#include <QScopeGuard>
#include <QStatusBar>
#include <QTabBar>
#include <QTabWidget>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTimer>
#include <QToolButton>
#include <QTreeWidget>
#include <QTreeWidgetItemIterator>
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
    void cstBreadcrumbThemeAndHoverHighlight();
    void editorObjectHoverCardShowsCommentPrimaryKeyAndColumnTable();
    void metadataCollectCapturesPrimaryKeysForSqliteAndDameng();
    void outlineExcerptPreservesUtf8With0xA0Bytes();
    void sqlOutlineExpandAndCollapseAllButtons();
    void olapTableDesignPaneIsPerEngineTabEnteredFromNavigation();
    void migrationStepperUsesReadableThemeStyles();
    void releaseCheckerHandlesDevAndPrereleaseCurrentVersions();
    void statusBarAndToolsBackgroundTasksEntryAreVisibleAndThemed();
    void queryContinueOnErrorPreferencePerPaneAndExecution();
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
    dm.columns[0].protectedReason = QStringLiteral("已有标识或生成字段请通过 SQL 编辑");
    QVERIFY(quesail::explainCatalogTableCopyBlockers(quesail::DatabaseKind::Dameng, dm).isEmpty());
    QVERIFY(quesail::formatCatalogTableCopyBlockerError(quesail::DatabaseKind::Dameng, dm).isEmpty());

    quesail::TableDefinition dmCopy;
    dmCopy.node.database = QStringLiteral("testaaa");
    dmCopy.node.schema = QStringLiteral("testaaa");
    dmCopy.node.object = QStringLiteral("CUSTOMERS_copy");
    dmCopy.rawSql = QStringLiteral(
        "CREATE TABLE \"testaaa\".\"CUSTOMERS\"(\n"
        "    \"CUSTOMER_ID\" INT IDENTITY(1, 1) NOT NULL,\n"
        "    \"FULL_NAME\" VARCHAR(100) NOT NULL,\n"
        "    CONSTRAINT \"PK_CUSTOMERS\" NOT CLUSTER PRIMARY KEY (\"CUSTOMER_ID\")\n"
        ") STORAGE (ON \"MAIN\", CLUSTERBTR);");
    quesail::TableColumn custId;
    custId.name = QStringLiteral("CUSTOMER_ID");
    custId.type = QStringLiteral("INT");
    custId.nullable = false;
    custId.autoIncrement = true;
    custId.primaryKey = 1;
    custId.protectedReason = QStringLiteral("已有标识或生成字段请通过 SQL 编辑");
    dmCopy.columns.push_back(custId);
    quesail::prepareDamengCopyDefinition(dmCopy);
    QCOMPARE(dmCopy.columns[0].attributes, QStringLiteral("IDENTITY(1, 1)"));
    quesail::ConnectionProfile dmProfile;
    dmProfile.driver = quesail::DatabaseKind::Dameng;
    QVERIFY(quesail::createTableSql(dmProfile, dmCopy).contains(QStringLiteral("IDENTITY(1, 1)")));
    QCOMPARE(quesail::extractDamengIdentityClause(
                 QStringLiteral("CREATE TABLE \"t\"(\"id\" BIGINT IDENTITY(100, -5) NOT NULL);"),
                 QStringLiteral("id")),
             QStringLiteral("IDENTITY(100, -5)"));

    quesail::TableDefinition dmBlocked = clean;
    dmBlocked.columns[0].generation = QStringLiteral("GENERATED");
    dmBlocked.columns[0].protectedReason = QStringLiteral("已有标识或生成字段请通过 SQL 编辑");
    quesail::TableColumn extra;
    extra.name = QStringLiteral("EXTRA");
    extra.protectedReason = QStringLiteral("虚拟列表达式");
    dmBlocked.columns.push_back(extra);
    dmBlocked.node.tableProperties.insert(QStringLiteral("partitionedTable"), true);
    quesail::TableObject trg;
    trg.kind = quesail::TableObjectKind::Trigger;
    trg.name = QStringLiteral("TRG_CUSTOMERS");
    dmBlocked.objects.push_back(trg);
    const QString dmErr = quesail::formatCatalogTableCopyBlockerError(quesail::DatabaseKind::Dameng, dmBlocked);
    QVERIFY(dmErr.contains(QStringLiteral("ID")));
    QVERIFY(dmErr.contains(QStringLiteral("EXTRA")));
    QVERIFY(dmErr.contains(QStringLiteral("虚拟列表达式")));
    QVERIFY(dmErr.contains(QStringLiteral("分区表")));
    QVERIFY(dmErr.contains(QStringLiteral("TRG_CUSTOMERS")));

    quesail::TableDefinition db2Id = clean;
    db2Id.columns[0].autoIncrement = true;
    const QString db2IdErr = quesail::formatCatalogTableCopyBlockerError(quesail::DatabaseKind::Db2, db2Id, true);
    QVERIFY(db2IdErr.contains(QStringLiteral("IDENTITY")));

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

void TableDdlPaneTest::cstBreadcrumbThemeAndHoverHighlight() {
    const QString prevTheme = quesail::currentThemeId();
    const auto restoreTheme = qScopeGuard([prevTheme] { quesail::setCurrentThemeId(prevTheme); });

    auto *editor = new SqlEditor;
    auto *outlineToggle = new QToolButton;
    SqlEditorArea area(editor, outlineToggle, false);
    outlineToggle->setParent(&area);
    editor->setPlainText(QStringLiteral("SELECT a, b FROM users WHERE id = 1;"));
    QTextCursor tc = editor->textCursor();
    tc.setPosition(7);
    editor->setTextCursor(tc);

    auto *bar = area.findChild<QWidget *>(QStringLiteral("sqlBreadcrumbsBar"));
    QVERIFY(bar);
    for (const QString &themeId : {QStringLiteral("light"), QStringLiteral("dark"),
                                   QStringLiteral("light-yellow"), QStringLiteral("light-green")}) {
        quesail::setCurrentThemeId(themeId);
        const auto spec = quesail::activeThemeSpec();
        QVERIFY(QColor(spec.colors.bgSubtle) != QColor(spec.editor.background));
        const QColor hoverBg = SqlEditor::hoverHighlightColor();
        QVERIFY(hoverBg.isValid());
        QVERIFY(hoverBg != QColor(spec.editor.selectionBg));
        area.refreshBreadcrumbsNow();
        QCOMPARE(bar->palette().color(QPalette::Window), QColor(spec.colors.bgSubtle));
    }

    quesail::setCurrentThemeId(QStringLiteral("light"));
    area.refreshBreadcrumbsNow();
    const auto buttons = bar->findChildren<QToolButton *>();
    QVERIFY(!buttons.isEmpty());
    QToolButton *btn = buttons.last();
    const int expectedBegin = btn->property("crumbBegin").toInt();
    const int expectedEnd = btn->property("crumbEnd").toInt();
    QVERIFY(expectedEnd > expectedBegin);

    QEvent enterEv(QEvent::Enter);
    QApplication::sendEvent(btn, &enterEv);
    QCOMPARE(editor->hoverHighlightRange(), qMakePair(expectedBegin, expectedEnd));
    const QColor expectedHover = SqlEditor::hoverHighlightColor();
    const QColor selectionColor(quesail::activeThemeSpec().editor.selectionBg);
    bool foundHoverSelection = false;
    for (const auto &sel : editor->extraSelections()) {
        if (sel.cursor.selectionStart() == expectedBegin &&
            sel.cursor.selectionEnd() == expectedEnd &&
            sel.format.background().color() == expectedHover &&
            sel.format.background().color() != selectionColor) {
            foundHoverSelection = true;
            break;
        }
    }
    QVERIFY(foundHoverSelection);

    QEvent leaveEv(QEvent::Leave);
    QApplication::sendEvent(btn, &leaveEv);
    QCOMPARE(editor->hoverHighlightRange(), qMakePair(-1, -1));

    QApplication::sendEvent(btn, &enterEv);
    QCOMPARE(editor->hoverHighlightRange(), qMakePair(expectedBegin, expectedEnd));
    btn->click();
    QCOMPARE(editor->hoverHighlightRange(), qMakePair(-1, -1));
    QCOMPARE(editor->textCursor().selectionStart(), expectedBegin);
    QCOMPARE(editor->textCursor().selectionEnd(), expectedEnd);
}

void TableDdlPaneTest::editorObjectHoverCardShowsCommentPrimaryKeyAndColumnTable() {
    const QString prevTheme = quesail::currentThemeId();
    const auto restoreTheme = qScopeGuard([prevTheme] { quesail::setCurrentThemeId(prevTheme); });

    quesail::MetadataObject table;
    table.kind = QStringLiteral("table");
    table.schema = QStringLiteral("testaaa");
    table.name = QStringLiteral("CUSTOMERS");
    table.comments = QStringLiteral("客户主数据表");
    table.primaryKey = QStringList{QStringLiteral("CUSTOMER_ID")};
    for (int i = 0; i < 14; ++i) {
        quesail::MetadataColumn col;
        col.ordinal = i + 1;
        if (i == 0) {
            col.name = QStringLiteral("CUSTOMER_ID");
            col.type = QStringLiteral("INT");
            col.comments = QStringLiteral("客户主键");
        } else if (i == 1) {
            col.name = QStringLiteral("FULL_NAME");
            col.type = QStringLiteral("VARCHAR(100)");
            col.comments = QStringLiteral("客户姓名");
        } else if (i == 2) {
            col.name = QStringLiteral("REMARK");
            col.type = QStringLiteral("TEXT");
            col.comments = QString();
        } else {
            col.name = QStringLiteral("COL_%1").arg(i);
            col.type = QStringLiteral("VARCHAR(32)");
            col.comments = QStringLiteral("字段说明 %1").arg(i);
        }
        table.columns.push_back(col);
    }

    const auto tblPreview = quesail::ui::buildMetadataObjectHoverPreview(table);
    QVERIFY(tblPreview.title.contains(QStringLiteral("testaaa.CUSTOMERS")));
    QCOMPARE(tblPreview.comment, QStringLiteral("客户主数据表"));
    QCOMPARE(tblPreview.primaryKey, QStringList{QStringLiteral("CUSTOMER_ID")});
    QCOMPARE(tblPreview.columns.size(), 12);
    QVERIFY(tblPreview.columns[0].primaryKey);
    QCOMPARE(tblPreview.columns[0].comment, QStringLiteral("客户主键"));
    QVERIFY(!tblPreview.columns[1].primaryKey);
    QVERIFY(tblPreview.columns[2].comment.isEmpty());
    QCOMPARE(tblPreview.body, quesail::trText(QString("… 另有 %1 个字段")).arg(2));

    quesail::MetadataObject view;
    view.kind = QStringLiteral("view");
    view.schema = QStringLiteral("testaaa");
    view.name = QStringLiteral("V_ACTIVE_CUSTOMERS");
    view.comments = QStringLiteral("活跃客户视图");
    view.definition = QStringLiteral("SELECT * FROM CUSTOMERS WHERE ACTIVE = 1");
    const auto viewPreview = quesail::ui::buildMetadataObjectHoverPreview(view);
    QCOMPARE(viewPreview.comment, QStringLiteral("活跃客户视图"));
    QVERIFY(viewPreview.primaryKey.isEmpty());
    QVERIFY(viewPreview.columns.isEmpty());
    QVERIFY(viewPreview.body.contains(QStringLiteral("SELECT * FROM CUSTOMERS")));

    auto snapshot = std::make_shared<quesail::MetadataSnapshot>();
    snapshot->driver = quesail::DatabaseKind::Dameng;
    snapshot->schema = QStringLiteral("testaaa");
    snapshot->searchPath = QStringList{QStringLiteral("testaaa")};
    snapshot->caseSensitive = false;
    snapshot->verified = true;
    snapshot->tablesComplete = true;
    snapshot->columnsComplete = true;
    snapshot->commentsRead = true;
    snapshot->commentsComplete = true;
    snapshot->refreshedMs = QDateTime::currentMSecsSinceEpoch();
    snapshot->objects.push_back(table);
    snapshot->objects.push_back(view);

    SqlEditor editor;
    editor.resize(780, 460);
    editor.setDiagnosticContext(quesail::DatabaseKind::Dameng, {}, QStringLiteral("testaaa"));
    editor.setMetadataSnapshot(snapshot);
    editor.setPlainText(QStringLiteral("SELECT * FROM CUSTOMERS"));
    editor.show();

    QTextCursor tc = editor.textCursor();
    tc.setPosition(editor.toPlainText().indexOf(QStringLiteral("CUSTOMERS")) + 2);
    const QRect rect = editor.cursorRect(tc);
    QHelpEvent help(QEvent::ToolTip, rect.center(), editor.viewport()->mapToGlobal(rect.center()));
    QApplication::sendEvent(editor.viewport(), &help);

    auto *cardFrame = editor.findChild<QFrame *>(QStringLiteral("sqlDiagnosticCard"));
    auto *card = static_cast<quesail::ui::DiagnosticCard *>(cardFrame);
    QVERIFY(card && card->isVisible());
    auto *title = card->findChild<QLabel *>(QStringLiteral("diagnosticCardTitle"));
    auto *subtitle = card->findChild<QLabel *>(QStringLiteral("diagnosticCardSubtitle"));
    auto *meta = card->findChild<QLabel *>(QStringLiteral("diagnosticCardMeta"));
    auto *tableFrame = card->findChild<QFrame *>(QStringLiteral("diagnosticCardTable"));
    QVERIFY(title && subtitle && meta && tableFrame);
    QVERIFY(title->text().contains(QStringLiteral("CUSTOMERS")));
    QVERIFY(!subtitle->isHidden());
    QCOMPARE(subtitle->text(), QStringLiteral("客户主数据表"));
    QVERIFY(subtitle->geometry().top() > title->geometry().bottom());
    QVERIFY(!meta->isHidden());
    QVERIFY(meta->text().contains(quesail::trText(QStringLiteral("主键"))));
    QVERIFY(meta->text().contains(QStringLiteral("CUSTOMER_ID")));
    QVERIFY(!tableFrame->isHidden());

    auto *grid = qobject_cast<QGridLayout *>(tableFrame->layout());
    QVERIFY(grid);
    QCOMPARE(grid->rowCount(), 13);
    QCOMPARE(grid->columnCount(), 3);
    auto *h0 = qobject_cast<QLabel *>(grid->itemAtPosition(0, 0)->widget());
    auto *h1 = qobject_cast<QLabel *>(grid->itemAtPosition(0, 1)->widget());
    auto *h2 = qobject_cast<QLabel *>(grid->itemAtPosition(0, 2)->widget());
    QVERIFY(h0 && h1 && h2);
    QCOMPARE(h0->text(), quesail::trText(QStringLiteral("字段名")));
    QCOMPARE(h1->text(), quesail::trText(QStringLiteral("类型")));
    QCOMPARE(h2->text(), quesail::trText(QStringLiteral("注释")));

    QWidget *pkCell = grid->itemAtPosition(1, 0)->widget();
    QVERIFY(pkCell);
    bool foundPkBadge = false;
    for (auto *lbl : pkCell->findChildren<QLabel *>()) {
        if (lbl->text() == QStringLiteral("PK"))
            foundPkBadge = true;
    }
    QVERIFY(foundPkBadge);

    auto cellTextLeft = [grid](int row, int col) -> int {
        QWidget *w = grid->itemAtPosition(row, col)->widget();
        if (!w)
            return -1;
        if (auto *lbl = qobject_cast<QLabel *>(w)) {
            if (lbl->indent() != 0 || lbl->margin() != 0)
                return -2;
            return lbl->geometry().left() + lbl->contentsRect().left();
        }
        auto *nameLbl = w->findChild<QLabel *>();
        if (!nameLbl || nameLbl->indent() != 0 || nameLbl->margin() != 0)
            return -3;
        return w->geometry().left() + nameLbl->geometry().left() + nameLbl->contentsRect().left();
    };
    const int lastRow = grid->rowCount() - 1;
    for (int col = 0; col < 3; ++col) {
        const int hdrLeft = cellTextLeft(0, col);
        QVERIFY2(hdrLeft >= 0, qPrintable(QString("col %1 header invalid offset %2").arg(col).arg(hdrLeft)));
        QCOMPARE(cellTextLeft(1, col), hdrLeft);
        QCOMPARE(cellTextLeft(2, col), hdrLeft);
        QCOMPARE(cellTextLeft(lastRow, col), hdrLeft);
    }

    auto *copy = card->findChild<QPushButton *>(QStringLiteral("copySqlDiagnostic"));
    QVERIFY(copy);
    copy->click();
    const QString copied = QApplication::clipboard()->text();
    QVERIFY(copied.contains(QStringLiteral("客户主数据表")));
    QVERIFY(copied.contains(QStringLiteral("CUSTOMER_ID [PK]")));
    QVERIFY(copied.contains(QStringLiteral("客户主键")));

    for (const QString &themeId : {QStringLiteral("light"), QStringLiteral("dark"),
                                   QStringLiteral("light-yellow"), QStringLiteral("light-green")}) {
        quesail::setCurrentThemeId(themeId);
        card->applyCardTheme();
        const auto c = quesail::activeThemeSpec().colors;
        QVERIFY(card->styleSheet().contains(c.bgSubtle));
        QVERIFY(card->styleSheet().contains(c.borderSubtle));
        QVERIFY(card->styleSheet().contains(c.accent));
    }

    card->present(QStringLiteral("SQL 语法与语义错误"), QStringLiteral("缺少表达式"),
                  QStringLiteral("第 1 行 · 第 1 列"), true,
                  QRect(editor.viewport()->mapToGlobal(rect.topLeft()), rect.size()));
    QVERIFY(subtitle->isHidden());
    QVERIFY(meta->isHidden());
    QVERIFY(tableFrame->isHidden());
    auto *body = card->findChild<QLabel *>(QStringLiteral("diagnosticCardBody"));
    QVERIFY(body && body->textFormat() == Qt::PlainText);
    QVERIFY(card->width() <= 440);
}

void TableDdlPaneTest::metadataCollectCapturesPrimaryKeysForSqliteAndDameng() {
    QTemporaryDir dir;
    auto token = quesail::cancellation();
    quesail::ConnectionProfile sqliteProfile;
    sqliteProfile.id = QStringLiteral("sqlite-pk-test");
    sqliteProfile.driver = quesail::DatabaseKind::SQLite;
    sqliteProfile.database = quesail::test::sqliteFixture(dir.path());
    auto db = quesail::connectDatabase(sqliteProfile);
    QVERIFY(db->execute(QStringLiteral("CREATE TABLE single_pk (id INTEGER PRIMARY KEY, note TEXT)"), {}, token).error.isEmpty());
    QVERIFY(db->execute(QStringLiteral("CREATE TABLE comp_pk (a INT, b INT, val TEXT, PRIMARY KEY (b, a))"), {}, token).error.isEmpty());

    struct CountingDb final : quesail::Database {
        quesail::Database &delegate;
        int count = 0;
        explicit CountingDb(quesail::Database &d) : delegate(d) {}
        quesail::QueryResult execute(const QString &sql, quesail::QueryLimits limits, const quesail::Cancellation &cancel) override {
            ++count;
            return delegate.execute(sql, limits, cancel);
        }
        QStringList tables() override { return delegate.tables(); }
        QString serverVersion() override { return delegate.serverVersion(); }
    } counter(*db);

    const auto sqliteSnap = quesail::collectMetadata(counter, sqliteProfile, {}, token);
    QVERIFY(sqliteSnap.tablesComplete && sqliteSnap.columnsComplete);
    QCOMPARE(counter.count, 6);
    auto findObj = [](const quesail::MetadataSnapshot &snap, const QString &name) -> const quesail::MetadataObject * {
        for (const auto &obj : snap.objects) {
            if (obj.kind == QLatin1String("table") && obj.name == name)
                return &obj;
        }
        return nullptr;
    };
    const auto *single = findObj(sqliteSnap, QStringLiteral("single_pk"));
    const auto *comp = findObj(sqliteSnap, QStringLiteral("comp_pk"));
    QVERIFY(single && comp);
    QCOMPARE(single->primaryKey, QStringList{QStringLiteral("id")});
    QCOMPARE(comp->primaryKey, (QStringList{QStringLiteral("b"), QStringLiteral("a")}));

    struct MockDamengDb final : quesail::Database {
        quesail::QueryResult execute(const QString &sql, quesail::QueryLimits, const quesail::Cancellation &) override {
            quesail::QueryResult r;
            if (sql.contains(QStringLiteral("SYS_CONTEXT"))) {
                r.rows = {{QStringLiteral("TESTAAA")}};
            } else if (sql.contains(QStringLiteral("all_tab_comments"))) {
                r.rows = {{QStringLiteral("TESTAAA"), QStringLiteral("CUSTOMERS"), QStringLiteral("table"),
                           QStringLiteral("CUSTOMERS"), QStringLiteral("客户表")}};
            } else if (sql.contains(QStringLiteral("all_col_comments"))) {
                r.rows = {
                    {QStringLiteral("TESTAAA"), QStringLiteral("CUSTOMERS"), 1, QStringLiteral("TENANT_ID"),
                     QStringLiteral("INT"), 0, 0, QStringLiteral("租户ID")},
                    {QStringLiteral("TESTAAA"), QStringLiteral("CUSTOMERS"), 2, QStringLiteral("CUSTOMER_ID"),
                     QStringLiteral("INT"), 0, 0, QStringLiteral("客户ID")},
                    {QStringLiteral("TESTAAA"), QStringLiteral("CUSTOMERS"), 3, QStringLiteral("FULL_NAME"),
                     QStringLiteral("VARCHAR"), 0, 0, QStringLiteral("姓名")},
                };
            } else if (sql.contains(QStringLiteral("constraint_type='P'"))) {
                r.rows = {
                    {QStringLiteral("TESTAAA"), QStringLiteral("CUSTOMERS"), QStringLiteral("CUSTOMER_ID")},
                    {QStringLiteral("TESTAAA"), QStringLiteral("CUSTOMERS"), QStringLiteral("TENANT_ID")},
                };
            }
            return r;
        }
        QStringList tables() override { return {}; }
        QString serverVersion() override { return QStringLiteral("DM Database Server V8"); }
    } dmDb;

    quesail::ConnectionProfile dmProfile;
    dmProfile.id = QStringLiteral("dm-pk-test");
    dmProfile.driver = quesail::DatabaseKind::Dameng;
    dmProfile.database = QStringLiteral("DM");
    const auto dmSnap = quesail::collectMetadata(dmDb, dmProfile, QStringLiteral("TESTAAA"), token);
    const auto *dmTable = findObj(dmSnap, QStringLiteral("CUSTOMERS"));
    QVERIFY(dmTable);
    QCOMPARE(dmTable->comments, QStringLiteral("客户表"));
    QCOMPARE(dmTable->columns.size(), 3);
    QCOMPARE(dmTable->columns[0].comments, QStringLiteral("租户ID"));
    QCOMPARE(dmTable->columns[1].comments, QStringLiteral("客户ID"));
    QCOMPARE(dmTable->primaryKey, (QStringList{QStringLiteral("CUSTOMER_ID"), QStringLiteral("TENANT_ID")}));

    quesail::MetadataStore store(dir.filePath(QStringLiteral("meta-cache.sqlite")));
    store.replace(dmSnap);
    const auto loaded = store.load(dmSnap.key);
    QVERIFY(loaded);
    const auto *loadedTable = findObj(*loaded, QStringLiteral("CUSTOMERS"));
    QVERIFY(loadedTable);
    QCOMPARE(loadedTable->comments, QStringLiteral("客户表"));
    QCOMPARE(loadedTable->primaryKey, (QStringList{QStringLiteral("CUSTOMER_ID"), QStringLiteral("TENANT_ID")}));
}

void TableDdlPaneTest::outlineExcerptPreservesUtf8With0xA0Bytes() {
    // On macOS, Qt sets LC_CTYPE to UTF-8 where std::isspace(0xA0) returns true.
    // Characters like '无' (E6 97 A0), '删' (E5 88 A0), and '张' (E5 BC A0) end in 0xA0.
    const std::string sql =
        "INVALID_STMT /* 17. 存储过程体无换行 删除 张三 */;\n"
        "BEGIN\n"
        "    SELECT /* 存储过程体无换行 删除 张三 */ 1 FROM dual;\n"
        "END;\n";
    for (const auto ext : {quesail::sql::compiler::SqlExtension::None,
                           quesail::sql::compiler::SqlExtension::Dameng}) {
        quesail::sql::compiler::LanguageOptions options;
        options.extension = ext;
        const auto outline = quesail::sql::compiler::outlineSql(
            quesail::sql::compiler::Dialect::Oracle, sql, options);
        QVERIFY(!outline.roots.empty());
        QStringList allLabels;
        std::function<void(const quesail::sql::compiler::SqlOutlineNode &)> visit =
            [&](const quesail::sql::compiler::SqlOutlineNode &node) {
                const QString label = QString::fromStdString(node.label);
                allLabels << label;
                QVERIFY2(!label.contains(QChar(0xFFFD)),
                         qPrintable(QStringLiteral("Garbled UTF-8 in outline label: %1").arg(label)));
                for (const auto &child : node.children)
                    visit(child);
            };
        for (const auto &root : outline.roots)
            visit(root);
        const bool found = std::any_of(allLabels.cbegin(), allLabels.cend(), [](const QString &l) {
            return l.contains(QStringLiteral("存储过程体无换行 删除 张三"));
        });
        QVERIFY2(found, qPrintable(QStringLiteral("Missing expected excerpt in: %1").arg(allLabels.join(QStringLiteral(" | ")))));
    }
}

void TableDdlPaneTest::sqlOutlineExpandAndCollapseAllButtons() {
    auto *editor = new SqlEditor;
    auto *outlineToggle = new QToolButton;
    SqlEditorArea area(editor, outlineToggle, true);
    outlineToggle->setParent(&area);
    area.resize(900, 420);
    area.show();

    auto *outline = area.findChild<QWidget *>(QStringLiteral("sqlOutline"));
    auto *tree = area.findChild<QTreeWidget *>(QStringLiteral("sqlOutlineTree"));
    auto *expandBtn = area.findChild<QToolButton *>(QStringLiteral("sqlOutlineExpandAll"));
    auto *collapseBtn = area.findChild<QToolButton *>(QStringLiteral("sqlOutlineCollapseAll"));
    QVERIFY(outline && tree && expandBtn && collapseBtn);
    QCOMPARE(expandBtn->parentWidget(), outline);
    QCOMPARE(collapseBtn->parentWidget(), outline);
    QVERIFY(!expandBtn->icon().isNull());
    QVERIFY(!collapseBtn->icon().isNull());
    QCOMPARE(expandBtn->toolButtonStyle(), Qt::ToolButtonIconOnly);
    QCOMPARE(collapseBtn->toolButtonStyle(), Qt::ToolButtonIconOnly);
    QVERIFY(!expandBtn->isEnabled());
    QVERIFY(!collapseBtn->isEnabled());

    editor->setDiagnosticContext(quesail::DatabaseKind::Dameng);
    editor->setPlainText(QStringLiteral(
        "CREATE OR REPLACE PROCEDURE p_demo AS\n"
        "BEGIN\n"
        "  IF 1 = 1 THEN\n"
        "    SELECT 1 FROM dual;\n"
        "  END IF;\n"
        "END;\n"));
    QTRY_VERIFY_WITH_TIMEOUT(tree->isEnabled() && tree->topLevelItemCount() > 0, 5000);
    QVERIFY(expandBtn->isEnabled());
    QVERIFY(collapseBtn->isEnabled());

    collapseBtn->click();
    int expandableCount = 0;
    for (QTreeWidgetItemIterator it(tree); *it; ++it) {
        if ((*it)->childCount() > 0) {
            ++expandableCount;
            QVERIFY(!(*it)->isExpanded());
        }
    }
    QVERIFY(expandableCount > 0);

    expandBtn->click();
    for (QTreeWidgetItemIterator it(tree); *it; ++it) {
        if ((*it)->childCount() > 0)
            QVERIFY((*it)->isExpanded());
    }
}

void TableDdlPaneTest::olapTableDesignPaneIsPerEngineTabEnteredFromNavigation() {
    using K = quesail::DatabaseKind;
    using A = quesail::NodeAction;
    for (const K kind : {K::ClickHouse, K::Doris, K::SelectDb, K::StarRocks}) {
        QVERIFY(quesail::hasOlapNativeTableDesigner(kind));
        QVERIFY(quesail::baseNodeActions(QStringLiteral("database"), true, kind).contains(A::NewTable));
        QVERIFY(quesail::baseNodeActions(QStringLiteral("tables"), true, kind).contains(A::NewTable));
    }

    auto makePane = [](K kind, const QString &dbName) {
        quesail::ConnectionProfile p;
        p.id = QStringLiteral("olap-%1").arg(static_cast<int>(kind));
        p.name = QStringLiteral("OLAP Test");
        p.driver = kind;
        p.database = dbName;
        quesail::CatalogNode node;
        node.kind = QStringLiteral("tables");
        node.database = dbName;
        return std::make_unique<OlapTableDesignPane>(p, node);
    };

    auto ch = makePane(K::ClickHouse, QStringLiteral("analytics"));
    QVERIFY(!qobject_cast<QDialog *>(ch.get()));
    QCOMPARE(ch->kind, quesail::WorkspaceTabKind::CreateTable);
    QVERIFY(!ch->findChild<QTabBar *>(QStringLiteral("olapDialectTabs")));
    QVERIFY(ch->findChild<QComboBox *>(QStringLiteral("olapChEngineSelect")));
    QVERIFY(!ch->findChild<QComboBox *>(QStringLiteral("olapDorisModelSelect")));
    auto *chDb = ch->findChild<QLineEdit *>(QStringLiteral("olapDatabaseEdit"));
    auto *chName = ch->findChild<QLineEdit *>(QStringLiteral("olapTableNameEdit"));
    auto *chExec = ch->findChild<QToolButton *>(QStringLiteral("olapExecuteButton"));
    auto *chOpen = ch->findChild<QToolButton *>(QStringLiteral("olapOpenInQueryButton"));
    auto *chCopy = ch->findChild<QToolButton *>(QStringLiteral("olapCopySqlButton"));
    QVERIFY(chDb && chName && chExec && chOpen && chCopy);
    QCOMPARE(chDb->text(), QStringLiteral("analytics"));
    QVERIFY(!chExec->isEnabled());
    chName->setText(QStringLiteral("events"));
    QVERIFY(chExec->isEnabled() && chOpen->isEnabled() && chCopy->isEnabled());
    QVERIFY(ch->generatedSql().contains(QStringLiteral("ENGINE = MergeTree")));

    for (const K kind : {K::Doris, K::SelectDb}) {
        auto pane = makePane(kind, QStringLiteral("ods"));
        QVERIFY(!pane->findChild<QTabBar *>(QStringLiteral("olapDialectTabs")));
        QVERIFY(!pane->findChild<QComboBox *>(QStringLiteral("olapChEngineSelect")));
        auto *model = pane->findChild<QComboBox *>(QStringLiteral("olapDorisModelSelect"));
        QVERIFY(model);
        QCOMPARE(model->count(), 3);
        pane->findChild<QLineEdit *>(QStringLiteral("olapTableNameEdit"))->setText(QStringLiteral("orders"));
        QVERIFY(pane->generatedSql().contains(QStringLiteral("DUPLICATE KEY")));
    }

    auto sr = makePane(K::StarRocks, QStringLiteral("dw"));
    QVERIFY(!sr->findChild<QTabBar *>(QStringLiteral("olapDialectTabs")));
    QVERIFY(!sr->findChild<QComboBox *>(QStringLiteral("olapChEngineSelect")));
    auto *srModel = sr->findChild<QComboBox *>(QStringLiteral("olapDorisModelSelect"));
    QVERIFY(srModel);
    QCOMPARE(srModel->count(), 4);
    srModel->setCurrentIndex(3);
    sr->findChild<QLineEdit *>(QStringLiteral("olapTableNameEdit"))->setText(QStringLiteral("users"));
    QVERIFY(sr->generatedSql().contains(QStringLiteral("PRIMARY KEY")));

    QTemporaryDir dir;
    MainWindow window(withSqliteFixture(dir.path()));
    QVERIFY(!window.findChild<QAction *>(QStringLiteral("menuOlapDesigner")));
}

void TableDdlPaneTest::migrationStepperUsesReadableThemeStyles() {
    QTemporaryDir dir;
    DataTransferPane pane(nullptr, nullptr, dir.path());
    for (int i = 0; i < 5; ++i) {
        auto *btn = pane.findChild<QToolButton *>(QStringLiteral("transferStep%1").arg(i));
        QVERIFY(btn);
        QVERIFY(btn->styleSheet().isEmpty());
    }

    const quesail::ThemeSpec original = quesail::activeThemeSpec();
    const auto restore = qScopeGuard([&] { quesail::ui::applyTheme(&pane, original); });

    for (const QString &themeId : {QStringLiteral("light"), QStringLiteral("dark"),
                                   QStringLiteral("light-yellow"), QStringLiteral("light-green")}) {
        QVERIFY(quesail::hasTheme(themeId));
        const quesail::ThemeSpec spec = quesail::themeSpecById(themeId);
        quesail::ui::applyTheme(&pane, spec);
        const QString qss = qApp->styleSheet();
        const QString checkedRule = QStringLiteral(
            "QFrame#transferStepperCard QToolButton:checked { background:%1; border-color:%1; color:white; font-weight:600; }")
                                        .arg(spec.colors.accent);
        QVERIFY2(qss.contains(checkedRule), qPrintable(themeId));
        QVERIFY(!qss.contains(QStringLiteral(
            "QFrame#transferStepperCard QToolButton:checked { background:%1; color:%2;")
                                  .arg(spec.colors.accent, spec.colors.accentText)));
    }
}

void TableDdlPaneTest::releaseCheckerHandlesDevAndPrereleaseCurrentVersions() {
    QTcpServer server;
    QVERIFY(server.listen(QHostAddress::LocalHost));
    QByteArray location;
    connect(&server, &QTcpServer::newConnection, &server, [&] {
        auto *socket = server.nextPendingConnection();
        auto buffer = std::make_shared<QByteArray>();
        connect(socket, &QTcpSocket::readyRead, socket, [&, socket, buffer] {
            *buffer += socket->readAll();
            if (!buffer->contains("\r\n\r\n"))
                return;
            socket->write("HTTP/1.1 302 Found\r\nLocation: " + location +
                          "\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
            socket->disconnectFromHost();
        });
    });

    const QUrl endpoint(QStringLiteral("http://127.0.0.1:%1/releases/latest").arg(server.serverPort()));
    auto checkCase = [&](const QString &current, const QByteArray &tagUrl) {
        location = tagUrl;
        ReleaseChecker checker(current, endpoint, {}, ReleaseChecker::Source::PublicPage);
        std::optional<ReleaseCheckResult> result;
        connect(&checker, &ReleaseChecker::finished, this,
                [&](const ReleaseCheckResult &value) { result = value; });
        checker.check();
        QTest::qWait(0);
        const bool ok = QTest::qWaitFor([&] { return result.has_value(); }, 5000);
        Q_ASSERT(ok);
        return *result;
    };

    {
        const auto res = checkCase(QStringLiteral("0.63.0-dev"),
                                   "https://github.com/duhbbx/Quesail/releases/tag/v0.62.0");
        QVERIFY2(res.error.isEmpty(), qPrintable(res.error));
        QCOMPARE(res.latestVersion, QStringLiteral("0.62.0"));
        QVERIFY(res.releasePage.isEmpty());
    }
    {
        const QByteArray url = "https://github.com/duhbbx/Quesail/releases/tag/v0.63.0";
        const auto res = checkCase(QStringLiteral("0.63.0-dev"), url);
        QVERIFY2(res.error.isEmpty(), qPrintable(res.error));
        QCOMPARE(res.latestVersion, QStringLiteral("0.63.0"));
        QCOMPARE(res.releasePage, QUrl(QString::fromLatin1(url)));
    }
    {
        const QByteArray url = "https://github.com/duhbbx/Quesail/releases/tag/v0.63.0";
        const auto res = checkCase(QStringLiteral("0.63.0-beta.1"), url);
        QVERIFY2(res.error.isEmpty(), qPrintable(res.error));
        QCOMPARE(res.latestVersion, QStringLiteral("0.63.0"));
        QCOMPARE(res.releasePage, QUrl(QString::fromLatin1(url)));
    }
    {
        const auto res = checkCase(QStringLiteral("0.63.0-dev"),
                                   "https://github.com/duhbbx/Quesail/releases/tag/v0.63.0-beta.2");
        QVERIFY(!res.error.isEmpty());
        QVERIFY(res.releasePage.isEmpty());
    }
}

void TableDdlPaneTest::statusBarAndToolsBackgroundTasksEntryAreVisibleAndThemed() {
    QTemporaryDir dir;
    MainWindow window(withSqliteFixture(dir.path()));
    QVERIFY(window.statusBar());
    QVERIFY(!window.statusBar()->isHidden());

    auto *menuTasks = window.findChild<QAction *>(QStringLiteral("menuBackgroundTasks"));
    QVERIFY(menuTasks != nullptr);
    auto *taskBtn = window.findChild<QPushButton *>(QStringLiteral("taskCenterButton"));
    QVERIFY(taskBtn != nullptr);

    menuTasks->trigger();
    QApplication::processEvents();
    auto *taskDialog = window.findChild<QDialog *>(QStringLiteral("taskCenter"));
    QVERIFY(taskDialog != nullptr);
    QVERIFY(taskDialog->isVisible());
    taskDialog->close();

    const quesail::ThemeSpec original = quesail::activeThemeSpec();
    const auto restore = qScopeGuard([&] { quesail::ui::applyTheme(&window, original); });
    for (const QString &themeId : {QStringLiteral("light"), QStringLiteral("dark"),
                                   QStringLiteral("light-yellow"), QStringLiteral("light-green")}) {
        const quesail::ThemeSpec spec = quesail::themeSpecById(themeId);
        quesail::ui::applyTheme(&window, spec);
        const QString qss = qApp->styleSheet();
        const QString barRule = QStringLiteral(
            "QStatusBar { background:%1; border-top:1px solid %2; color:%3;")
                                    .arg(spec.colors.bgPanelHeader, spec.colors.borderSubtle,
                                         spec.colors.textSecondary);
        const QString activeBtnRule = QStringLiteral(
            "QStatusBar QPushButton#taskCenterButton[tasksActive=\"true\"] { background:%1; border-color:%2; color:%3;")
                                          .arg(spec.colors.accentSoft, spec.colors.accentBorder,
                                               spec.colors.accentText);
        QVERIFY2(qss.contains(barRule), qPrintable(themeId));
        QVERIFY2(qss.contains(activeBtnRule), qPrintable(themeId));
    }
}

void TableDdlPaneTest::queryContinueOnErrorPreferencePerPaneAndExecution() {
    // 1. Default preference is false (stop on error) and JSON export/import round-trips.
    ApplicationSettings defaults;
    QVERIFY(!defaults.queryContinueOnError);
    defaults.queryContinueOnError = true;
    const QByteArray json = exportSanitizedSettingsBundle(defaults);
    QVERIFY(!json.isEmpty());
    ApplicationSettings imported;
    QVERIFY(!imported.queryContinueOnError);
    QString err;
    QVERIFY2(importSanitizedSettingsBundle(json, imported, &err), qPrintable(err));
    QVERIFY(imported.queryContinueOnError);

    // 2. QueryService honors continueOnError=false (default), continueOnError=true, and atomicScript.
    QTemporaryDir dir;
    quesail::ConnectionProfile profile;
    profile.id = QStringLiteral("sqlite-ce-test");
    profile.name = QStringLiteral("SQLite CE Test");
    profile.driver = quesail::DatabaseKind::SQLite;
    profile.database = quesail::test::sqliteFixture(dir.path());

    auto runScript = [&](const QString &sql, bool continueOnErr, bool atomic) {
        quesail::QueryService service;
        std::optional<quesail::QueryOutcome> out;
        connect(&service, &quesail::QueryService::completed, this,
                [&](const quesail::QueryOutcome &value) { out = value; });
        quesail::QueryExecutionOptions opts;
        opts.sessionId = QStringLiteral("ce-%1-%2").arg(continueOnErr).arg(atomic);
        opts.autoCommit = true;
        opts.continueOnError = continueOnErr;
        opts.atomicScript = atomic;
        const bool started = service.run(profile, sql, {}, opts);
        Q_ASSERT(started);
        const bool ok = QTest::qWaitFor([&] { return out.has_value(); }, 10000);
        Q_ASSERT(ok);
        return *out;
    };

    {
        const QString sql = QStringLiteral(
            "CREATE TABLE ce_stop(id INT);"
            "INSERT INTO ce_stop VALUES (1);"
            "SELECT * FROM no_such_tbl;"
            "INSERT INTO ce_stop VALUES (2);"
            "SELECT id FROM ce_stop ORDER BY id;");
        const auto out = runScript(sql, false, false);
        QCOMPARE(out.attemptedStatements, 3);
        QCOMPARE(out.executedStatements, 2);
        QCOMPARE(out.failedStatement, 2);
        QVERIFY(!out.result.error.isEmpty());
        const auto check = runScript(QStringLiteral("SELECT id FROM ce_stop ORDER BY id;"), false, false);
        QCOMPARE(check.result.rows.size(), 1);
    }
    {
        const QString sql = QStringLiteral(
            "CREATE TABLE ce_cont(id INT);"
            "INSERT INTO ce_cont VALUES (1);"
            "SELECT * FROM no_such_tbl;"
            "INSERT INTO ce_cont VALUES (2);"
            "SELECT id FROM ce_cont ORDER BY id;");
        const auto out = runScript(sql, true, false);
        QCOMPARE(out.executedStatements, 5);
        QCOMPARE(out.failedStatements, 1);
        QCOMPARE(out.failedStatement, 2);
        QVERIFY2(out.result.error.contains(QStringLiteral("第 3 条语句失败")), qPrintable(out.result.error));
        QVERIFY(!out.result.error.contains(QStringLiteral("第 3 条语句失败：\n第 3 条语句失败")));
        QVERIFY(out.results.size() >= 5);
        QCOMPARE(out.results.last().rows.size(), 2);
        QCOMPARE(out.results.last().rows[0][0].toInt(), 1);
        QCOMPARE(out.results.last().rows[1][0].toInt(), 2);
    }
    {
        const QString sql = QStringLiteral(
            "CREATE TABLE ce_atomic(id INT);"
            "INSERT INTO ce_atomic VALUES (1);"
            "SELECT * FROM no_such_tbl;"
            "INSERT INTO ce_atomic VALUES (2);");
        const auto out = runScript(sql, true, true);
        QCOMPARE(out.attemptedStatements, 3);
        QCOMPARE(out.executedStatements, 2);
        QVERIFY(out.scriptRolledBack);
    }

    // 3. Per-pane QueryPane toggle defaults false and stays independent per tab.
    QTemporaryDir winDir;
    MainWindow window(withSqliteFixture(winDir.path()));
    auto *tabs = window.findChild<QTabWidget *>();
    QVERIFY(tabs);
    auto *newQueryAct = window.findChild<QAction *>(QStringLiteral("menuNewQuery"));
    QVERIFY(newQueryAct);
    newQueryAct->trigger();
    QApplication::processEvents();
    auto *pane1 = qobject_cast<QueryPane *>(tabs->currentWidget());
    QVERIFY(pane1);
    auto *cb1 = pane1->findChild<QCheckBox *>(QStringLiteral("queryContinueOnError"));
    QVERIFY(cb1);
    QVERIFY(!cb1->isChecked());
    QVERIFY(!pane1->continueOnErrorEnabled());

    newQueryAct->trigger();
    QApplication::processEvents();
    auto *pane2 = qobject_cast<QueryPane *>(tabs->currentWidget());
    QVERIFY(pane2 && pane2 != pane1);
    auto *cb2 = pane2->findChild<QCheckBox *>(QStringLiteral("queryContinueOnError"));
    QVERIFY(cb2);
    cb2->setChecked(true);
    QVERIFY(pane2->continueOnErrorEnabled());
    QVERIFY(pane2->sessionState().value(QStringLiteral("continueOnError")).toBool());
    QVERIFY(!pane1->continueOnErrorEnabled());
    QVERIFY(!pane1->sessionState().value(QStringLiteral("continueOnError")).toBool());
}

QTEST_MAIN(TableDdlPaneTest)
#include "table_ddl_pane_test.moc"
