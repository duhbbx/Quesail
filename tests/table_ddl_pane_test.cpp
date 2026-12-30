#include "application_help.hpp"
#include "application_settings.hpp"
#include "chrome_buttons.hpp"
#include "data_pane.hpp"
#include "data_transfer_pane.hpp"
#include "editor.hpp"
#include "editor_diagnostics.hpp"
#include "editor_hover_preview.hpp"
#include "json_code_view.hpp"
#include "main_window.hpp"
#include "mysql_event_dialog.hpp"
#include "object_dialogs.hpp"
#include "olap_table_design_pane.hpp"
#include "query_messages.hpp"
#include "query_pane.hpp"
#include "result_grid.hpp"
#include "result_model.hpp"
#include "search_highlights.hpp"
#include "source_pane.hpp"
#include "sqlite_fixture.hpp"
#include "sql_outline.hpp"
#include "sql_problems_pane.hpp"
#include "structured_code_view.hpp"
#include "table_ddl_pane.hpp"
#include "theme_style.hpp"
#include "quesail/ui_theme.hpp"
#include "quesail/catalog.hpp"
#include "quesail/database.hpp"
#include "quesail/i18n.hpp"
#include "quesail/local_store.hpp"
#include "quesail/metadata_cache.hpp"
#include "quesail/node_actions.hpp"
#include "quesail/profile_store.hpp"
#include "quesail/query_safety.hpp"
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
#include <QListView>
#include <QMenu>
#include <QPushButton>
#include <QScopeGuard>
#include <QScrollBar>
#include <QStandardItemModel>
#include <QStatusBar>
#include <QTabBar>
#include <QTabWidget>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTimer>
#include <QToolButton>
#include <QTreeWidget>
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
    void inlineFindBarMessagesFiltersAndCenteredLocate();
    void mysqlEventEditorLayoutMetadataAndTemplate();
    void universalSearchHighlightsAcrossViewsAndEditors();
    void objectDetailsDialogAutoFitsPropertyColumns();
    void sqlCodeScreenshotIncludesBottomLeftGithubMark();
    void routineCatalogOmitsLocalVariableNoteNode();
    void sourcePaneModifiedLineHighlightsDisabledByDefault();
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
    QVERIFY(!area.breadcrumbsEnabled());
    QVERIFY(!bar->isVisible());
    area.setBreadcrumbsEnabled(true);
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
    auto *taskPane = dynamic_cast<WorkspacePane *>(window.findChild<QWidget *>(QStringLiteral("taskCenter")));
    auto *tabs = window.findChild<QTabWidget *>(QStringLiteral("queryTabs"));
    QVERIFY(taskPane && tabs && tabs->currentWidget() == taskPane && !taskPane->isHidden() && !window.findChild<QDialog *>(QStringLiteral("taskCenter")));
    emit tabs->tabCloseRequested(tabs->indexOf(taskPane));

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
    auto *tabs = window.findChild<QTabWidget *>(QStringLiteral("queryTabs"));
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

void TableDdlPaneTest::inlineFindBarMessagesFiltersAndCenteredLocate() {
    // 1. Preferences no longer expose settingsShowSqlBreadcrumbs.
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        ApplicationSettings settings;
        QVERIFY(!exportSanitizedSettingsBundle(settings).contains("showSqlBreadcrumbs"));
        QWidget host;
        bool sawDialog = false;
        bool hasBreadcrumbsSwitch = true;
        bool hasInlaySwitch = false;
        QTimer::singleShot(30, &host, [&] {
            if (auto *dlg = qobject_cast<QDialog *>(QApplication::activeModalWidget())) {
                sawDialog = true;
                hasBreadcrumbsSwitch = (dlg->findChild<QWidget *>(QStringLiteral("settingsShowSqlBreadcrumbs")) != nullptr);
                hasInlaySwitch = (dlg->findChild<QWidget *>(QStringLiteral("settingsSqlInlayHints")) != nullptr);
                dlg->reject();
            }
        });
        editApplicationSettings(&host, dir.filePath(QStringLiteral("settings.json")),
                                quesail::sql::compiler::Dialect::PostgreSQL, {});
        QVERIFY(sawDialog);
        QVERIFY(!hasBreadcrumbsSwitch);
        QVERIFY(hasInlaySwitch);
    }

    // 2. VS Code-style InlineFindBar in SqlEditor: no dialog popup, regex capture, in-selection, match counts.
    {
        SqlEditor editor;
        editor.resize(760, 320);
        editor.show();
        editor.setPlainText(QStringLiteral("alpha_1 beta_2\nalpha_3 gamma_4\nalpha_5 delta_6\n"));
        editor.moveCursor(QTextCursor::Start);
        editor.showFind(true);
        QVERIFY(!editor.findChild<QDialog *>(QStringLiteral("sqlFindDialog")));
        auto *bar = editor.findChild<QWidget *>(QStringLiteral("sqlFindBar"));
        QVERIFY(bar && bar->isVisible());
        auto *findInput = bar->findChild<QLineEdit *>(QStringLiteral("sqlFindText"));
        auto *replaceInput = bar->findChild<QLineEdit *>(QStringLiteral("sqlReplaceText"));
        auto *regexBtn = bar->findChild<QToolButton *>(QStringLiteral("sqlFindRegex"));
        auto *selBtn = bar->findChild<QToolButton *>(QStringLiteral("sqlFindInSelection"));
        auto *status = bar->findChild<QLabel *>(QStringLiteral("sqlFindStatus"));
        QVERIFY(findInput && replaceInput && regexBtn && selBtn && status);
        for (const QString &name : {
                 QStringLiteral("sqlFindCase"), QStringLiteral("sqlFindWord"),
                 QStringLiteral("sqlFindRegex"), QStringLiteral("sqlFindInSelection"),
                 QStringLiteral("sqlFindToggleReplace"), QStringLiteral("sqlFindPrevious"),
                 QStringLiteral("sqlFindNext"), QStringLiteral("sqlFindClose")}) {
            auto *btn = bar->findChild<QToolButton *>(name);
            QVERIFY2(btn && !btn->icon().isNull(), qPrintable(name));
            QCOMPARE(btn->toolButtonStyle(), Qt::ToolButtonIconOnly);
        }

        findInput->setText(QStringLiteral("alpha_([0-9]+)"));
        regexBtn->setChecked(true);
        QCOMPARE(status->text(), QStringLiteral("1/3"));
        QVERIFY(editor.findNext());
        QCOMPARE(status->text(), QStringLiteral("2/3"));

        // Invalid regex reports error clearly.
        findInput->setText(QStringLiteral("alpha_["));
        QVERIFY(status->text().contains(QStringLiteral("正则")));

        // Regex capture replace in selection only touches selected lines.
        findInput->setText(QStringLiteral("alpha_([0-9]+)"));
        replaceInput->setText(QStringLiteral("row_$1"));
        QTextCursor sel = editor.textCursor();
        sel.setPosition(0);
        sel.setPosition(editor.toPlainText().indexOf(QStringLiteral("\nalpha_5")), QTextCursor::KeepAnchor);
        editor.setTextCursor(sel);
        selBtn->setChecked(true);
        QCOMPARE(status->text(), QStringLiteral("1/2"));
        editor.replaceAll();
        QVERIFY(editor.toPlainText().contains(QStringLiteral("row_1")));
        QVERIFY(editor.toPlainText().contains(QStringLiteral("row_3")));
        QVERIFY(editor.toPlainText().contains(QStringLiteral("alpha_5")));
    }

    // 3. QueryMessages: filter All/Success/Failed, VS Code InlineFindBar search, centered locate, no duplicate progress.
    {
        SqlEditor editor;
        editor.resize(760, 200);
        editor.show();
        QStringList lines;
        for (int i = 0; i < 60; ++i)
            lines << QStringLiteral("SELECT %1 AS col_%1;").arg(i);
        const QString fullSql = lines.join(QLatin1Char('\n'));
        editor.setPlainText(fullSql);
        editor.moveCursor(QTextCursor::Start);

        QueryMessages messages(editor);
        messages.resize(760, 260);
        messages.show();

        quesail::StatementExecutionProgress p1;
        p1.completed = true;
        p1.succeeded = true;
        p1.statementIndex = 1;
        p1.totalStatements = 2;
        p1.elapsedMs = 3;
        p1.rowOrAffectedCount = 1;
        p1.sqlPreview = lines[30];
        messages.recordStatementProgress(p1);

        quesail::StatementExecutionProgress p2;
        p2.completed = true;
        p2.succeeded = false;
        p2.statementIndex = 2;
        p2.totalStatements = 2;
        p2.elapsedMs = 5;
        p2.rowOrAffectedCount = 0;
        p2.sqlPreview = lines[35];
        p2.error = QStringLiteral("syntax error near col_35");
        messages.recordStatementProgress(p2);
        // Re-reporting same statementIndex updates in place (no duplicate row).
        messages.recordStatementProgress(p2);
        QCOMPARE(messages.totalMessageCount(), 2);

        QueryMessageSource src;
        src.document = editor.document();
        src.revision = editor.document()->revision();
        src.length = int(fullSql.size());
        const int targetPos = int(fullSql.indexOf(lines[30]));
        QVector<quesail::QueryStatementTrace> traces{
            {0, targetPos, targetPos + int(lines[30].size()), lines[30]},
            {1, int(fullSql.indexOf(lines[35])), int(fullSql.indexOf(lines[35])) + int(lines[35].size()), lines[35]}
        };
        messages.attachStatementTraces(traces, src, {}, {}, 1);
        QCOMPARE(messages.totalMessageCount(), 2);

        auto *okBtn = messages.findChild<QToolButton *>(QStringLiteral("queryMessagesFilterSuccess"));
        auto *failBtn = messages.findChild<QToolButton *>(QStringLiteral("queryMessagesFilterFailed"));
        auto *allBtn = messages.findChild<QToolButton *>(QStringLiteral("queryMessagesFilterAll"));
        QVERIFY(okBtn && failBtn && allBtn);
        okBtn->click();
        QCOMPARE(messages.visibleMessageCount(), 1);
        failBtn->click();
        QCOMPARE(messages.visibleMessageCount(), 1);
        QVERIFY(messages.toPlainText().contains(QStringLiteral("syntax error")));
        allBtn->click();
        QCOMPARE(messages.visibleMessageCount(), 2);

        messages.showFind();
        auto *msgBar = messages.findChild<QWidget *>(QStringLiteral("queryMessagesFindBar"));
        QVERIFY(msgBar && msgBar->isVisible());
        auto *msgInput = msgBar->findChild<QLineEdit *>(QStringLiteral("sqlFindText"));
        auto *msgStatus = msgBar->findChild<QLabel *>(QStringLiteral("sqlFindStatus"));
        msgInput->setText(QStringLiteral("col_35"));
        QCOMPARE(msgStatus->text(), QStringLiteral("1/2"));
        QVERIFY(messages.findNext());
        QCOMPARE(msgStatus->text(), QStringLiteral("2/2"));

        // Clicking row 0 locates line 30 near the vertical center of editor viewport.
        auto *list = messages.findChild<QListView *>(QStringLiteral("queryMessagesList"));
        QVERIFY(list);
        emit list->clicked(list->model()->index(0, 0));
        QApplication::processEvents();
        const QRect hitRect = editor.cursorRect();
        const int vpCenterY = editor.viewport()->height() / 2;
        QVERIFY2(qAbs(hitRect.center().y() - vpCenterY) <= editor.fontMetrics().lineSpacing() * 2,
                 qPrintable(QStringLiteral("Expected centered cursor near %1, got %2")
                                .arg(vpCenterY).arg(hitRect.center().y())));
    }

    // 4. QueryService emits completion progress exactly once per statement when continueOnError hits an error.
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        quesail::ConnectionProfile sqlite;
        sqlite.id = QStringLiteral("sqlite-progress-once");
        sqlite.name = QStringLiteral("Progress Once");
        sqlite.driver = quesail::DatabaseKind::SQLite;
        sqlite.database = quesail::test::sqliteFixture(dir.path());
        quesail::QueryService service;
        QHash<int, int> completionCounts;
        QObject::connect(&service, &quesail::QueryService::statementProgress, &service,
                         [&completionCounts](const quesail::StatementExecutionProgress &p) {
                             if (p.completed)
                                 completionCounts[p.statementIndex] += 1;
                         });
        quesail::QueryExecutionOptions opts;
        opts.sessionId = QStringLiteral("once-session");
        opts.continueOnError = true;
        std::optional<quesail::QueryOutcome> out;
        QObject::connect(&service, &quesail::QueryService::completed, &service,
                         [&](const quesail::QueryOutcome &o) { out = o; });
        const bool started = service.run(
            sqlite,
            QStringLiteral("CREATE TABLE once_t(id INT); INSERT INTO once_t VALUES (1); SELECT * FROM missing_tbl; INSERT INTO once_t VALUES (2);"),
            {}, opts);
        QVERIFY(started);
        QVERIFY(QTest::qWaitFor([&] { return out.has_value(); }, 10000));
        QCOMPARE(out->failedStatements, 1);
        QCOMPARE(completionCounts.value(1), 1);
        QCOMPARE(completionCounts.value(2), 1);
        QCOMPARE(completionCounts.value(3), 1);
        QCOMPARE(completionCounts.value(4), 1);
    }

    // 5. QueryPane resultSplitter allows VS Code-style full collapse / drag without min-height clamps.
    {
        quesail::ConnectionProfile p;
        p.id = QStringLiteral("sqlite-split-test");
        p.name = QStringLiteral("SQLite Split Test");
        p.driver = quesail::DatabaseKind::SQLite;
        p.database = QStringLiteral(":memory:");
        QueryPane pane({p}, quesail::WorkspaceTabKind::Query);
        pane.resize(960, 720);
        pane.show();
        QApplication::processEvents();

        auto *splitter = pane.findChild<QSplitter *>(QStringLiteral("queryResultSplitter"));
        QVERIFY(splitter);
        QVERIFY(splitter->childrenCollapsible());
        QCOMPARE(pane.editor->minimumHeight(), 0);
        QCOMPARE(pane.resultArea->minimumHeight(), 0);
        const int totalH = splitter->height();
        QVERIFY(totalH >= 200);

        splitter->setSizes({0, totalH});
        QApplication::processEvents();
        QCOMPARE(splitter->sizes().at(0), 0);
        QVERIFY(splitter->sizes().at(1) >= totalH - splitter->handleWidth());

        splitter->setSizes({totalH, 0});
        QApplication::processEvents();
        QVERIFY(splitter->sizes().at(0) >= totalH - splitter->handleWidth());
        QCOMPARE(splitter->sizes().at(1), 0);

        splitter->setSizes({30, totalH - 30});
        QApplication::processEvents();
        QVERIFY2(splitter->sizes().at(0) <= 35, qPrintable(QString::number(splitter->sizes().at(0))));

        splitter->setSizes({totalH - 30, 30});
        QApplication::processEvents();
        QVERIFY2(splitter->sizes().at(1) <= 35, qPrintable(QString::number(splitter->sizes().at(1))));

        // 6. Query tab hides top-toolbar exportCsv; each result page keeps exportResultFooter.
        QVERIFY(pane.exportButton);
        QVERIFY(!pane.exportButton->isVisible());
        QVERIFY(pane.findChild<QToolButton *>(QStringLiteral("exportResultFooter")));
    }

    // 7. Risky SQL (DROP TABLE IF EXISTS) is a Warning (orange), never an Error (red).
    {
        quesail::QuerySafetyPolicy policy;
        policy.enabled = true;
        policy.warnings = true;
        const QString sql = QStringLiteral("DROP TABLE IF EXISTS users;");
        const auto findings = quesail::inspectQuerySafety(quesail::DatabaseKind::MySQL, sql, policy);
        const auto marks = querySafetyMarks(findings, policy);
        QVERIFY(!marks.isEmpty());
        for (const auto &m : marks) {
            QVERIFY(m.safety);
            QVERIFY(!m.error);
            QVERIFY(m.warning);
            QCOMPARE(m.severity, quesail::sql::compiler::DiagnosticSeverity::Warning);
        }
        QTextDocument doc(sql);
        SqlProblemsPane problems;
        problems.setDiagnostics(marks, &doc, false);
        QCOMPARE(problems.errorCount(), 0);
        QCOMPARE(problems.warningCount(), int(marks.size()));
    }

    // 8. Multi-select + Copy shortcut works in both QueryMessages and SqlProblemsPane without stealing focus.
    {
        SqlEditor editor;
        QueryMessages messages(editor);
        messages.resize(700, 260);
        messages.show();
        messages.appendPlainText(QStringLiteral("first msg line"));
        messages.appendPlainText(QStringLiteral("second msg line"));
        messages.appendPlainText(QStringLiteral("third msg line"));
        auto *list = messages.findChild<QListView *>(QStringLiteral("queryMessagesList"));
        QVERIFY(list && list->selectionMode() == QAbstractItemView::ExtendedSelection);
        list->setFocus();
        list->selectionModel()->select(list->model()->index(0, 0), QItemSelectionModel::Select);
        list->selectionModel()->select(list->model()->index(2, 0), QItemSelectionModel::Select);
        QApplication::clipboard()->clear();
        QTest::keyClick(list, Qt::Key_C, Qt::ControlModifier);
        const QString copiedMsgs = QApplication::clipboard()->text();
        QVERIFY(copiedMsgs.contains(QStringLiteral("first msg line")));
        QVERIFY(!copiedMsgs.contains(QStringLiteral("second msg line")));
        QVERIFY(copiedMsgs.contains(QStringLiteral("third msg line")));

        SqlProblemsPane problems;
        problems.resize(700, 240);
        problems.show();
        QTextDocument doc(QStringLiteral("SELECT 1;\nSELECT 2;\nSELECT 3;\n"));
        QVector<SqlEditorDiagnostic> diags;
        for (int i = 0; i < 3; ++i) {
            SqlEditorDiagnostic d;
            d.begin = i * 10;
            d.end = d.begin + 9;
            d.message = QStringLiteral("diag %1").arg(i + 1);
            d.error = false;
            d.warning = true;
            d.severity = quesail::sql::compiler::DiagnosticSeverity::Warning;
            diags.append(d);
        }
        problems.setDiagnostics(diags, &doc, false);
        auto *tree = problems.findChild<QTreeWidget *>(QStringLiteral("problemsTree"));
        QVERIFY(tree);
        tree->setFocus();
        tree->topLevelItem(0)->setSelected(true);
        tree->topLevelItem(2)->setSelected(true);
        QApplication::clipboard()->clear();
        QTest::keyClick(tree, Qt::Key_C, Qt::ControlModifier);
        const QString copiedDiags = QApplication::clipboard()->text();
        QVERIFY(copiedDiags.contains(QStringLiteral("diag 1")));
        QVERIFY(!copiedDiags.contains(QStringLiteral("diag 2")));
        QVERIFY(copiedDiags.contains(QStringLiteral("diag 3")));
    }

    // 9. Stray LeftButton MouseMove and activation-click drag do not create unwanted selection in SqlEditor.
    {
        SqlEditor editor;
        editor.resize(600, 200);
        editor.show();
        editor.activateWindow();
        editor.setPlainText(QStringLiteral("SELECT alpha, beta, gamma FROM users;"));
        editor.moveCursor(QTextCursor::Start);
        QApplication::processEvents();

        auto *vp = editor.viewport();
        const QPoint p1 = editor.cursorRect().center() + QPoint(4, 0);
        const QPoint p2 = p1 + QPoint(140, 0);

        // (a) Stray MouseMove with LeftButton without prior press does not select text.
        QMouseEvent strayMove(QEvent::MouseMove, p2, vp->mapToGlobal(p2),
                              Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(vp, &strayMove);
        QVERIFY(!editor.textCursor().hasSelection());

        // (b) WindowDeactivate -> WindowActivate -> click+drag does not drag-select text.
        QEvent deactivate(QEvent::WindowDeactivate);
        QApplication::sendEvent(&editor, &deactivate);
        QEvent activate(QEvent::WindowActivate);
        QApplication::sendEvent(&editor, &activate);
        QMouseEvent actPress(QEvent::MouseButtonPress, p1, vp->mapToGlobal(p1),
                             Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QMouseEvent actMove(QEvent::MouseMove, p2, vp->mapToGlobal(p2),
                            Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
        QMouseEvent actRelease(QEvent::MouseButtonRelease, p2, vp->mapToGlobal(p2),
                               Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(vp, &actPress);
        QApplication::sendEvent(vp, &actMove);
        QApplication::sendEvent(vp, &actRelease);
        QVERIFY(!editor.textCursor().hasSelection());

        // (c) Normal active drag after activation window elapses selects text as expected.
        QTest::qWait(220);
        QMouseEvent press(QEvent::MouseButtonPress, p1, vp->mapToGlobal(p1),
                          Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QMouseEvent move(QEvent::MouseMove, p2, vp->mapToGlobal(p2),
                         Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
        QMouseEvent release(QEvent::MouseButtonRelease, p2, vp->mapToGlobal(p2),
                            Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(vp, &press);
        QApplication::sendEvent(vp, &move);
        QApplication::sendEvent(vp, &release);
        QVERIFY(editor.textCursor().hasSelection());
    }

    // 10. DatabaseErrorDialog supports clickable jump chips, clickable error header lines, and centered viewport navigation.
    {
        QWidget host;
        host.resize(700, 400);
        SqlEditor editor(&host);
        editor.resize(640, 220);
        QStringList lines;
        lines.reserve(60);
        for (int i = 0; i < 60; ++i)
            lines << QStringLiteral("-- filler line %1").arg(i);
        lines[10] = QStringLiteral("SELECT * FROM missing_error_tbl_one;");
        lines[45] = QStringLiteral("SELECT * FROM missing_error_tbl_two;");
        const QString fullSql = lines.join(QLatin1Char('\n'));
        editor.setPlainText(fullSql);
        editor.moveCursor(QTextCursor::Start);
        host.show();
        QApplication::processEvents();

        auto makeJump = [&editor, &fullSql](const QString &stmtText, int stmtNumber) {
            const int begin = int(fullSql.indexOf(stmtText));
            const int end = begin + int(stmtText.size());
            quesail::ui::DatabaseErrorJumpTarget t;
            t.statementNumber = stmtNumber;
            t.lineNumber = editor.document()->findBlock(begin).blockNumber() + 1;
            t.jump = [&editor, begin, end] {
                editor.centerRangeInViewport(begin, end, true);
                editor.setFocus();
            };
            return t;
        };

        quesail::ui::DatabaseErrorDialog dialog(&host);
        QVector<quesail::ui::DatabaseErrorJumpTarget> targets{
            makeJump(lines[10], 1),
            makeJump(lines[45], 2)
        };
        const QString detail = QStringLiteral("第 1 条语句失败：no such table: missing_error_tbl_one\n\n"
                                              "第 2 条语句失败：no such table: missing_error_tbl_two");
        dialog.setError(QStringLiteral("SQL 执行失败"), detail, targets);
        dialog.show();
        QApplication::processEvents();

        auto *jumpBar = dialog.findChild<QWidget *>(QStringLiteral("databaseErrorJumpBar"));
        auto *locateBtn = dialog.findChild<QPushButton *>(QStringLiteral("locateDatabaseError"));
        auto *chip0 = dialog.findChild<QPushButton *>(QStringLiteral("databaseErrorJumpChip_0"));
        auto *chip1 = dialog.findChild<QPushButton *>(QStringLiteral("databaseErrorJumpChip_1"));
        auto *details = dialog.findChild<QPlainTextEdit *>(QStringLiteral("databaseErrorDetails"));
        QVERIFY(jumpBar && jumpBar->isVisible());
        QVERIFY(locateBtn && locateBtn->isVisible());
        QVERIFY(chip0 && chip1 && details);

        // Multi-target chip click keeps the non-modal dialog open and centers target statement.
        chip1->click();
        QApplication::processEvents();
        QVERIFY(dialog.isVisible());
        QCOMPARE(editor.textCursor().selectedText(), lines[45]);
        {
            const int vpCenterY = editor.viewport()->height() / 2;
            const int curY = editor.cursorRect().center().y();
            QVERIFY2(qAbs(curY - vpCenterY) <= editor.fontMetrics().lineSpacing() * 2,
                     qPrintable(QStringLiteral("Expected centered cursor near %1, got %2").arg(vpCenterY).arg(curY)));
        }

        // Clicking the first error header line inside details jumps to statement 1 and keeps dialog open.
        QTextCursor firstBlock(details->document()->findBlockByNumber(0));
        const QPoint clickPos = details->cursorRect(firstBlock).center();
        QMouseEvent release(QEvent::MouseButtonRelease, clickPos, details->viewport()->mapToGlobal(clickPos),
                            Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(details->viewport(), &release);
        QApplication::processEvents();
        QVERIFY(dialog.isVisible());
        QCOMPARE(editor.textCursor().selectedText(), lines[10]);

        // Footer locate button jumps to target 0 and closes the dialog.
        chip1->click();
        QApplication::processEvents();
        locateBtn->click();
        QApplication::processEvents();
        QVERIFY(!dialog.isVisible());
        QCOMPARE(editor.textCursor().selectedText(), lines[10]);

        // Non-SQL error hides both jump bar and locate button.
        dialog.setError(QStringLiteral("普通错误"), QStringLiteral("无定位"));
        dialog.show();
        QApplication::processEvents();
        QVERIFY(!jumpBar->isVisible());
        QVERIFY(!locateBtn->isVisible());

        // Many targets (>4) switch to single-row combo + prev/next controls without overflowing height.
        QVector<quesail::ui::DatabaseErrorJumpTarget> many;
        for (int i = 0; i < 20; ++i) many.push_back(makeJump(lines[i], i + 1));
        dialog.setError(QStringLiteral("SQL 执行失败"), QStringLiteral("批量失败"), many);
        dialog.show(); QApplication::processEvents();
        auto *combo = dialog.findChild<QComboBox *>(QStringLiteral("databaseErrorJumpCombo"));
        auto *nextBtn = dialog.findChild<QPushButton *>(QStringLiteral("databaseErrorJumpNext"));
        auto *prevBtn = dialog.findChild<QPushButton *>(QStringLiteral("databaseErrorJumpPrev"));
        QVERIFY(combo && combo->count() == 20 && nextBtn && prevBtn && !dialog.findChild<QPushButton *>(QStringLiteral("databaseErrorJumpChip_0")));
        QVERIFY2(jumpBar->height() <= 44, qPrintable(QString::number(jumpBar->height())));
        nextBtn->click(); prevBtn->click(); QCOMPARE(combo->currentIndex(), 0);
        dialog.accept();
    }
}

void TableDdlPaneTest::mysqlEventEditorLayoutMetadataAndTemplate() {
    quesail::ConnectionProfile profile;
    profile.id = QStringLiteral("mysql-event-ui");
    profile.name = QStringLiteral("local-mysql");
    profile.driver = quesail::DatabaseKind::MySQL;
    profile.database = QStringLiteral("test_db");

    quesail::MysqlEventDefinition original;
    original.database = QStringLiteral("test_db");
    original.schema = QStringLiteral("test_db");

    quesail::QueryService service;
    MysqlEventPane pane(profile, original, service);
    pane.resize(960, 640);
    pane.show();
    QApplication::processEvents();

    // Connection name + database displayed in identity bar context pill.
    auto *ctxLabel = pane.findChild<QLabel *>(QStringLiteral("eventDesignContextText"));
    QVERIFY(ctxLabel);
    QVERIFY(ctxLabel->text().contains(QStringLiteral("local-mysql")));
    QVERIFY(ctxLabel->text().contains(QStringLiteral("test_db")));

    // MetadataEditor hook exposes body editor + database + schema.
    const auto metaEditor = pane.metadataEditor();
    QVERIFY(metaEditor.editor);
    QCOMPARE(metaEditor.editor->objectName(), QStringLiteral("mysqlEventBody"));
    QCOMPARE(metaEditor.database, QStringLiteral("test_db"));
    QCOMPARE(metaEditor.schema, QStringLiteral("test_db"));

    // Attaching a MetadataSnapshot provides table/column metadata context to the editor.
    auto snap = std::make_shared<quesail::MetadataSnapshot>();
    snap->database = QStringLiteral("test_db");
    snap->verified = true;
    quesail::MetadataObject tbl;
    tbl.kind = QStringLiteral("table");
    tbl.database = QStringLiteral("test_db");
    tbl.schema = QStringLiteral("test_db");
    tbl.name = QStringLiteral("event_orders");
    tbl.columns = {{QStringLiteral("order_id"), QStringLiteral("BIGINT"), {}, 1, false, false, false},
                   {QStringLiteral("status"), QStringLiteral("VARCHAR(32)"), {}, 0, true, false, false}};
    snap->objects.append(tbl);
    metaEditor.editor->setMetadataSnapshot(snap);
    QVERIFY(metaEditor.editor->compilerMetadataSnapshot());
    QCOMPARE(metaEditor.editor->compilerMetadataSnapshot()->objects.size(), 1);

    // Default timezone fallback text when server timeZone is empty.
    auto *tzLabel = pane.findChild<QLabel *>(QStringLiteral("eventTimeZoneValue"));
    QVERIFY(tzLabel);
    QCOMPARE(tzLabel->text(), quesail::trText(QStringLiteral("使用会话默认时区")));

    // Schedule mode toggles interval vs executeAt rows cleanly.
    auto *tabs = pane.findChild<QTabWidget *>(QStringLiteral("mysqlEventTabs"));
    auto *schedule = pane.findChild<QComboBox *>(QStringLiteral("mysqlEventSchedule"));
    auto *interval = pane.findChild<QLineEdit *>(QStringLiteral("mysqlEventInterval"));
    auto *executeAt = pane.findChild<QLineEdit *>(QStringLiteral("mysqlEventExecuteAt"));
    QVERIFY(tabs && schedule && interval && executeAt);
    tabs->setCurrentIndex(1);
    QApplication::processEvents();
    QVERIFY(interval->isVisible());
    QVERIFY(!executeAt->isVisible());
    schedule->setCurrentIndex(schedule->findData(int(quesail::MysqlEventSchedule::Once)));
    QApplication::processEvents();
    QVERIFY(!interval->isVisible());
    QVERIFY(executeAt->isVisible());
    schedule->setCurrentIndex(schedule->findData(int(quesail::MysqlEventSchedule::Recurring)));
    QApplication::processEvents();
    QVERIFY(interval->isVisible());
    QVERIFY(!executeAt->isVisible());

    // Block template button switches to Definition tab and inserts BEGIN ... END;.
    auto *insertBlock = pane.findChild<QToolButton *>(QStringLiteral("insertMysqlEventBlock"));
    QVERIFY(insertBlock);
    insertBlock->click();
    QApplication::processEvents();
    QCOMPARE(tabs->currentIndex(), 0);
    QCOMPARE(metaEditor.editor->toPlainText(), QStringLiteral("BEGIN\n    \nEND;"));
}

void TableDdlPaneTest::universalSearchHighlightsAcrossViewsAndEditors() {
    using namespace quesail::ui;

    // 1. Range matching helpers (literal, case-insensitive, wildcard, negation, subsequence).
    {
        const auto lit = findSearchHighlightRanges(QStringLiteral("order_id, ORDER_NAME"), QStringLiteral("order"));
        QCOMPARE(lit.size(), 2);
        QCOMPARE(lit[0], qMakePair(0, 5));
        QCOMPARE(lit[1], qMakePair(10, 5));

        const auto wild = findSearchHighlightRanges(QStringLiteral("user_orders_archive"), QStringLiteral("user*arch !tmp"), Qt::CaseInsensitive, true);
        QCOMPARE(wild.size(), 2);
        QCOMPARE(wild[0], qMakePair(0, 4));
        QCOMPARE(wild[1], qMakePair(12, 4));

        const auto sub = findSubsequenceHighlightRanges(QStringLiteral("customer_orders"), QStringLiteral("cmr"));
        QVERIFY(!sub.isEmpty());
        QCOMPARE(sub.first().first, 0);
    }

    // 2. SearchHighlightDelegate + bindViewSearchHighlight on QTableView/ObjectGrid paints without error.
    {
        QWidget host;
        auto *layout = new QVBoxLayout(&host);
        auto *input = new QLineEdit(&host);
        auto *table = new ObjectGrid(&host);
        auto *model = new QStandardItemModel(2, 2, table);
        model->setItem(0, 0, new QStandardItem(QStringLiteral("alpha_orders")));
        model->setItem(0, 1, new QStandardItem(QStringLiteral("beta_users")));
        model->setItem(1, 0, new QStandardItem(QStringLiteral("gamma_items")));
        model->setItem(1, 1, new QStandardItem(QStringLiteral("delta_orders")));
        table->setModel(model);
        layout->addWidget(input);
        layout->addWidget(table);
        bindViewSearchHighlight(table, input);
        host.resize(480, 260);
        host.show();
        QApplication::processEvents();
        const QImage before = table->viewport()->grab().toImage();
        input->setText(QStringLiteral("orders"));
        QApplication::processEvents();
        QCOMPARE(table->property("quesailSearchHighlightQuery").toString(), QStringLiteral("orders"));
        const QImage after = table->viewport()->grab().toImage();
        QVERIFY(before != after);
    }

    // 3. ResultModel and DataGridModel expose searchHighlightQuery/Case/Focused roles.
    {
        quesail::QueryResult res;
        res.columns = {QStringLiteral("name"), QStringLiteral("note")};
        res.rows = {{QStringLiteral("hello_world"), QStringLiteral("other")},
                    {QStringLiteral("foo"), QStringLiteral("hello_again")}};
        ResultModel rmodel;
        rmodel.setResult(res);
        rmodel.setSearchHighlight(QStringLiteral("hello"), false);
        QCOMPARE(rmodel.data(rmodel.index(0, 0), searchHighlightQueryRole).toString(), QStringLiteral("hello"));
        QCOMPARE(rmodel.data(rmodel.index(0, 0), searchHighlightCaseRole).toBool(), false);
        QCOMPARE(rmodel.data(rmodel.index(0, 0), searchHighlightFocusedRole).toBool(), true);
        QCOMPARE(rmodel.data(rmodel.index(1, 1), searchHighlightFocusedRole).toBool(), false);

        quesail::DataPageResult page;
        quesail::TableColumn col;
        col.name = QStringLiteral("name");
        col.type = QStringLiteral("TEXT");
        page.schema.columns = {col};
        page.result.columns = {col.name};
        page.result.rows = {{QStringLiteral("hello_data")}};
        DataGridModel dmodel;
        dmodel.setPage(page);
        dmodel.setSearchHighlight(QStringLiteral("hello"), true);
        QCOMPARE(dmodel.data(dmodel.index(0, 0), searchHighlightQueryRole).toString(), QStringLiteral("hello"));
        QCOMPARE(dmodel.data(dmodel.index(0, 0), searchHighlightCaseRole).toBool(), true);
        QCOMPARE(dmodel.data(dmodel.index(0, 0), searchHighlightFocusedRole).toBool(), true);
    }

    // 4. JsonViewerWidget and StructuredCodeViewerWidget highlight all matches and clear on close.
    {
        JsonViewerWidget jv;
        jv.setPlainText(QStringLiteral("{\"alpha\": 1, \"beta\": \"alpha_val\"}"));
        jv.resize(500, 240);
        jv.show();
        jv.openFindBar();
        auto *jInput = jv.findChild<QLineEdit *>(QStringLiteral("jsonViewerFindInput"));
        auto *jClose = jv.findChild<QToolButton *>(QStringLiteral("jsonViewerFindClose"));
        QVERIFY(jInput && jClose);
        const int jBase = int(jv.editor()->extraSelections().size());
        jInput->setText(QStringLiteral("alpha"));
        QApplication::processEvents();
        QVERIFY(jv.editor()->extraSelections().size() >= jBase + 2);
        jClose->click();
        QApplication::processEvents();
        QCOMPARE(jv.editor()->extraSelections().size(), jBase);

        StructuredCodeViewerWidget sv;
        sv.setFormat(StructuredCodeFormat::Yaml);
        sv.setPlainText(QStringLiteral("name: sample\nchild: sample_two\n"));
        sv.resize(500, 240);
        sv.show();
        sv.openFindBar();
        auto *sInput = sv.findChild<QLineEdit *>(QStringLiteral("structuredViewerFindInput"));
        auto *sClose = sv.findChild<QToolButton *>(QStringLiteral("structuredViewerFindClose"));
        QVERIFY(sInput && sClose);
        sInput->setText(QStringLiteral("sample"));
        QApplication::processEvents();
        QVERIFY(sv.editor()->extraSelections().size() >= 2);
        sClose->click();
        QApplication::processEvents();
        QVERIFY(sv.editor()->extraSelections().isEmpty());
    }

    // 5. Global auto-search highlight binds a standalone search QLineEdit to its sibling QTableView.
    {
        installGlobalSearchHighlight(qApp);
        QWidget box;
        auto *lay = new QVBoxLayout(&box);
        auto *search = new QLineEdit(&box);
        search->setPlaceholderText(QStringLiteral("搜索用户"));
        auto *tv = new QTableView(&box);
        auto *m = new QStandardItemModel(1, 1, tv);
        m->setItem(0, 0, new QStandardItem(QStringLiteral("alice_admin")));
        tv->setModel(m);
        lay->addWidget(search);
        lay->addWidget(tv);
        box.show();
        QApplication::processEvents();
        search->setText(QStringLiteral("alice"));
        QApplication::processEvents();
        QCOMPARE(tv->property("quesailSearchHighlightQuery").toString(), QStringLiteral("alice"));
    }
}

void TableDdlPaneTest::objectDetailsDialogAutoFitsPropertyColumns() {
    quesail::ConnectionProfile profile;
    profile.id = QStringLiteral("mysql-props-autofit");
    profile.name = QStringLiteral("local-mysql");
    profile.driver = quesail::DatabaseKind::MySQL;
    profile.database = QStringLiteral("mysql");

    // 1. Object properties (tabbed view)
    {
        quesail::CatalogNode node;
        node.kind = QStringLiteral("tablespace");
        node.name = node.object = QStringLiteral("mysql");
        auto *dialog = new quesail::ui::ObjectDetailsDialog(profile, node, nullptr);
        dialog->show();
        QApplication::processEvents();

        auto *grid = dialog->findChild<QTableView *>(QStringLiteral("objectPropertiesGrid"));
        QVERIFY(grid);
        QCOMPARE(grid->horizontalHeader()->sectionResizeMode(0), QHeaderView::Interactive);
        QVERIFY(grid->horizontalHeader()->stretchLastSection());
        const int initialWidth = grid->columnWidth(0);

        quesail::CatalogObjectDetails details;
        details.properties = {
            {QStringLiteral("名称"), QStringLiteral("mysql")},
            {QStringLiteral("自动扩展步长与存储引擎参数"), QStringLiteral("服务器默认")},
        };
        dialog->showDetails(details);
        QApplication::processEvents();
        const int fittedWidth = grid->columnWidth(0);
        QVERIFY2(fittedWidth > initialWidth,
                 qPrintable(QStringLiteral("Expected col 0 width to grow from %1, got %2")
                                .arg(initialWidth).arg(fittedWidth)));
        QVERIFY(fittedWidth <= quesail::ui::kDefaultMaxGridColumnWidth);

        details.properties = {
            {QStringLiteral("这是一个超级超级超级超级超级超级超级超级长的属性名称用于验证最大宽度限制").repeated(2), QStringLiteral("v")},
        };
        dialog->showDetails(details);
        QApplication::processEvents();
        QCOMPARE(grid->columnWidth(0), quesail::ui::kDefaultMaxGridColumnWidth);
        dialog->close();
        QApplication::processEvents();
    }

    // 2. Namespace properties (database/schema view)
    {
        quesail::CatalogNode dbNode;
        dbNode.kind = QStringLiteral("database");
        dbNode.name = dbNode.database = QStringLiteral("workbench_dev");
        auto *dialog = new quesail::ui::ObjectDetailsDialog(profile, dbNode, nullptr);
        dialog->show();
        QApplication::processEvents();

        auto *grid = dialog->findChild<QTableView *>(QStringLiteral("objectPropertiesGrid"));
        QVERIFY(grid);
        QCOMPARE(grid->horizontalHeader()->sectionResizeMode(0), QHeaderView::Interactive);
        QVERIFY(grid->horizontalHeader()->stretchLastSection());
        const int initialWidth = grid->columnWidth(0);

        quesail::CatalogObjectDetails details;
        details.properties = {
            {QStringLiteral("DEFAULT_CHARACTER_SET_NAME"), QStringLiteral("utf8mb4")},
            {QStringLiteral("DEFAULT_COLLATION_NAME_WITH_LONG_DESC"), QStringLiteral("utf8mb4_unicode_ci")},
        };
        dialog->showDetails(details);
        QApplication::processEvents();
        QVERIFY(grid->columnWidth(0) > initialWidth);
        QVERIFY(grid->columnWidth(0) <= quesail::ui::kDefaultMaxGridColumnWidth);
        dialog->close();
        QApplication::processEvents();
    }
}

void TableDdlPaneTest::sqlCodeScreenshotIncludesBottomLeftGithubMark() {
    QVERIFY(!QImage(QStringLiteral(":/action-icons/github.png")).isNull());

    constexpr int margin = 18;
    constexpr int padX = 22;
    for (const bool darkTheme : {false, true}) {
        const QImage img = renderSqlCodeScreenshot(
            QStringLiteral("SELECT id, name\nFROM orders;"),
            quesail::DatabaseKind::MySQL, darkTheme);
        QVERIFY(!img.isNull());
        const qreal dpr = img.devicePixelRatio();
        QVERIFY(qFuzzyCompare(dpr, 2.0));

        const int imgW = qRound(img.deviceIndependentSize().width());
        const int imgH = qRound(img.deviceIndependentSize().height());
        const QRgb bg = img.pixel(qRound((imgW - margin - 30) * dpr),
                                  qRound((imgH - margin - 15) * dpr));
        auto countDiffPixels = [&](int x0, int x1, int y0, int y1) {
            int count = 0;
            const int px0 = qMax(0, qRound(x0 * dpr));
            const int px1 = qMin(img.width(), qRound(x1 * dpr));
            const int py0 = qMax(0, qRound(y0 * dpr));
            const int py1 = qMin(img.height(), qRound(y1 * dpr));
            for (int py = py0; py < py1; ++py) {
                for (int px = px0; px < px1; ++px) {
                    if (img.pixel(px, py) != bg)
                        ++count;
                }
            }
            return count;
        };

        const int y0 = imgH - margin - 25;
        const int y1 = imgH - margin - 5;
        const int markPixels = countDiffPixels(margin + padX, margin + padX + 150, y0, y1);
        const int tailPixels = countDiffPixels(margin + padX + 70, margin + padX + 150, y0, y1);
        const int rightPixels = countDiffPixels(imgW - margin - 80, imgW - margin - 24, y0, y1);
        QVERIFY2(markPixels > 80,
                 qPrintable(QStringLiteral("Expected >80 mark pixels (dark=%1), got %2").arg(darkTheme).arg(markPixels)));
        QVERIFY2(tailPixels > 20,
                 qPrintable(QStringLiteral("Expected >20 trailing icon pixels (dark=%1), got %2").arg(darkTheme).arg(tailPixels)));
        QCOMPARE(rightPixels, 0);
    }
}

void TableDdlPaneTest::routineCatalogOmitsLocalVariableNoteNode() {
    QTemporaryDir dir;
    auto token = quesail::cancellation();
    quesail::ConnectionProfile sqliteProfile;
    sqliteProfile.driver = quesail::DatabaseKind::SQLite;
    sqliteProfile.database = quesail::test::sqliteFixture(dir.path());
    auto db = quesail::connectDatabase(sqliteProfile);
    QVERIFY(db);

    quesail::CatalogNode node;
    node.database = QStringLiteral("app");
    node.schema = QStringLiteral("app");
    node.name = node.object = QStringLiteral("sp_demo");

    for (const auto driver : {quesail::DatabaseKind::MySQL,
                              quesail::DatabaseKind::PostgreSQL,
                              quesail::DatabaseKind::Dameng}) {
        quesail::ConnectionProfile profile;
        profile.driver = driver;
        for (const QString kind : {QStringLiteral("procedure"), QStringLiteral("function")}) {
            node.kind = kind;
            const auto res = quesail::loadCatalog(*db, profile, node, token);
            QVERIFY2(res.error.isEmpty(), qPrintable(res.error));
            QCOMPARE(res.nodes.size(), 1);
            QCOMPARE(res.nodes.front().kind, QStringLiteral("parameters"));
            for (const auto &child : res.nodes)
                QVERIFY(child.kind != QLatin1String("note"));
        }
    }
}

void TableDdlPaneTest::sourcePaneModifiedLineHighlightsDisabledByDefault() {
    quesail::ConnectionProfile profile;
    profile.driver = quesail::DatabaseKind::MySQL;
    quesail::CatalogNode node;
    node.kind = QStringLiteral("view");
    node.database = QStringLiteral("app");
    node.name = node.object = QStringLiteral("v_demo");

    SourcePane pane(profile, node, true);
    quesail::SourceDefinition def;
    def.exists = true;
    def.node = node;
    def.sql = QStringLiteral("CREATE VIEW v_demo AS SELECT 1;");
    pane.acceptDefinition(def);
    QVERIFY(!pane.showModifiedLineHighlights());

    auto fullWidthCount = [&pane] {
        int count = 0;
        for (const auto &sel : pane.editor->extraSelections())
            if (sel.format.boolProperty(QTextFormat::FullWidthSelection)) ++count;
        return count;
    };

    pane.editor->setPlainText(QStringLiteral("CREATE VIEW v_demo AS\nSELECT 1\nFROM dual;"));
    QTest::qWait(250);
    QApplication::processEvents();
    QVERIFY(fullWidthCount() <= 1);

    pane.setShowModifiedLineHighlights(true);
    QApplication::processEvents();
    QVERIFY(fullWidthCount() > 1);

    pane.setShowModifiedLineHighlights(false);
    QApplication::processEvents();
    QVERIFY(fullWidthCount() <= 1);
}

QTEST_MAIN(TableDdlPaneTest)
#include "table_ddl_pane_test.moc"
