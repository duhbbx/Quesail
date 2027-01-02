// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "command_registry.hpp"
#include "editor.hpp"
#include "editor_hover_preview.hpp"
#include "editor_live_template_session.hpp"
#include "fulltext_data_search_pane.hpp"
#include "grid_fk_peek.hpp"
#include "local_history_dialog.hpp"
#include "main_window.hpp"
#include "message_dialog.hpp"
#include "navigation_pane.hpp"
#include "quick_entry_bar.hpp"
#include "result_pivot_dialog.hpp"
#include "git_workspace_controller.hpp"
#include "script_repo_dock.hpp"
#include "script_repo_query_tree.hpp"
#include "script_repo_sidebar.hpp"
#include "source_pane.hpp"
#include "table_auto_fit.hpp"
#include "theme_style.hpp"
#include "top_utility_toolbar.hpp"
#include "ui_i18n_filter.hpp"
#include "ui_motion.hpp"
#include "workspace_split_controller.hpp"
#include "workspace_tabs.hpp"
#include "quesail/database.hpp"
#include "quesail/database_storage_usage.hpp"
#include "quesail/fulltext_data_search.hpp"
#include "quesail/local_store.hpp"
#include "quesail/pii_compliance_scanner.hpp"
#include "quesail/profile_store.hpp"
#include "quesail/query_library_index.hpp"
#include "quesail/query_snippets.hpp"
#include "quesail/semantic_graph.hpp"

#include <QCryptographicHash>
#include <QDir>
#include <QFocusEvent>
#include <QInputMethodEvent>
#include <QJsonArray>
#include <QJsonDocument>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSettings>
#include <QSplitter>
#include <QStandardItemModel>
#include <QTableWidget>
#include <cmath>
#include <QTabBar>
#include <QTableView>
#include <QTemporaryDir>
#include <QTextEdit>
#include <QTimer>
#include <QToolButton>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <QtTest>

class Wave2DesktopUxTest final : public QObject {
    Q_OBJECT

private slots:
    void splitAndDetachWorkspaceRoundTrip() {
        QWidget host;
        host.resize(900, 600);
        auto *lay = new QVBoxLayout(&host);
        auto *tabs = new quesail::ui::WorkspaceTabs(&host);
        lay->addWidget(tabs);
        auto *ctrl = quesail::ui::WorkspaceSplitController::attach(&host, tabs);
        QVERIFY(ctrl != nullptr);

        auto *p1 = new QLabel(QStringLiteral("Tab1"));
        auto *p2 = new QLabel(QStringLiteral("Tab2"));
        tabs->insertWorkspace(p1, QIcon(), QStringLiteral("Query 1"));
        tabs->insertWorkspace(p2, QIcon(), QStringLiteral("Query 2"));
        host.show();

        ctrl->splitToSecondary(p2, Qt::Horizontal);
        QCOMPARE(tabs->count(), 1);
        QCOMPARE(ctrl->secondaryTabCount(), 1);
        QVERIFY(ctrl->isSplitVisible());

        QWidget *detached = ctrl->detachToWindow(p2);
        QVERIFY(detached != nullptr);
        QCOMPARE(ctrl->secondaryTabCount(), 0);
        QCOMPARE(ctrl->detachedWindowCount(), 1);

        ctrl->redockWindow(detached);
        QCOMPARE(ctrl->detachedWindowCount(), 0);
        QCOMPARE(tabs->count(), 2);
    }

    void liveTemplateControllerNavigatesAndMirrors() {
        QPlainTextEdit editor;
        auto *ctrl = quesail::ui::SqlLiveTemplateController::install(
            &editor, [] { return quesail::DatabaseKind::PostgreSQL; });
        editor.setPlainText(QStringLiteral("selg"));
        QTextCursor tc = editor.textCursor();
        tc.movePosition(QTextCursor::End);
        editor.setTextCursor(tc);

        QVERIFY(ctrl->tryExpandAtCursor());
        QVERIFY(ctrl->isSessionActive());
        QCOMPARE(ctrl->activeGroupIndex(), 0);

        // Edit active group ($1: col) -> should mirror to GROUP BY col
        QTextCursor editTc = editor.textCursor();
        editTc.insertText(QStringLiteral("status"));
        QVERIFY(editor.toPlainText().contains(QStringLiteral("GROUP BY status")));

        QVERIFY(ctrl->advanceTabStop(true));
        QCOMPARE(ctrl->activeGroupIndex(), 1);
        ctrl->endSession(true);
        QVERIFY(!ctrl->isSessionActive());
    }

    void fullTextDataSearchFindsMatchesInSqlite() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        quesail::ConnectionProfile profile;
        profile.id = QStringLiteral("sqlite-ftds");
        profile.driver = quesail::DatabaseKind::SQLite;
        profile.database = tmp.filePath(QStringLiteral("demo.db"));
        { QFile seed(profile.database); QVERIFY(seed.open(QIODevice::WriteOnly)); }

        auto db = quesail::connectDatabase(profile);
        QVERIFY(db != nullptr);
        quesail::Cancellation cancel = quesail::cancellation();
        quesail::QueryLimits limits;
        db->execute(QStringLiteral("CREATE TABLE orders (id INTEGER PRIMARY KEY, code TEXT, note TEXT, raw BLOB)"), limits, cancel);
        db->execute(QStringLiteral("INSERT INTO orders VALUES (1, 'ORD-9988', 'VIP customer', X'0102')"), limits, cancel);
        db->execute(QStringLiteral("CREATE TABLE tickets (id INTEGER PRIMARY KEY, title TEXT)"), limits, cancel);
        db->execute(QStringLiteral("INSERT INTO tickets VALUES (10, 'Refund ORD-9988 asap')"), limits, cancel);
        db.reset();

        quesail::FullTextDataSearchOptions opts;
        opts.query = QStringLiteral("ORD-9988");
        opts.columnScope = quesail::FullTextColumnScope::TextAndNumeric;
        const auto res = quesail::runFullTextDataSearch(profile, opts, cancel);
        QCOMPARE(res.tablesScanned, 2);
        QCOMPARE(res.tablesMatched, 2);
        QCOMPARE(res.matches.size(), 2);
        QVERIFY(res.matches.at(0).previewSql.contains(QStringLiteral("ORD-9988")));

        // Scoped search via targetNodes scans only selected tables.
        quesail::FullTextDataSearchOptions nodeOpts;
        nodeOpts.query = QStringLiteral("ORD-9988");
        quesail::CatalogNode onlyOrders;
        onlyOrders.kind = QStringLiteral("table");
        onlyOrders.database = profile.database;
        onlyOrders.object = QStringLiteral("orders");
        onlyOrders.name = QStringLiteral("orders");
        nodeOpts.targetNodes.append(onlyOrders);
        const auto nodeRes = quesail::runFullTextDataSearch(profile, nodeOpts, cancel);
        QCOMPARE(nodeRes.tablesScanned, 1);
        QCOMPARE(nodeRes.tablesMatched, 1);
        QCOMPARE(nodeRes.matches.size(), 1);
        QCOMPARE(nodeRes.matches.at(0).table.object, QStringLiteral("orders"));

        // FullTextDataSearchPane is a WorkspacePane that auto-loads tables on open.
        quesail::ConnectionProfile ogProfile;
        ogProfile.id = QStringLiteral("og-1");
        ogProfile.name = QStringLiteral("openGauss Cluster");
        ogProfile.driver = quesail::DatabaseKind::OpenGauss;
        ogProfile.database = QStringLiteral("opengauss");
        QVector<quesail::CatalogNode> cachedNs;
        quesail::CatalogNode dbNode;
        dbNode.kind = QStringLiteral("database");
        dbNode.database = QStringLiteral("opengauss");
        dbNode.name = QStringLiteral("opengauss");
        cachedNs.append(dbNode);
        quesail::CatalogNode dbNode2;
        dbNode2.kind = QStringLiteral("database");
        dbNode2.database = QStringLiteral("analytics");
        dbNode2.name = QStringLiteral("analytics");
        cachedNs.append(dbNode2);
        quesail::CatalogNode schNode;
        schNode.kind = QStringLiteral("schema");
        schNode.database = QStringLiteral("opengauss");
        schNode.schema = QStringLiteral("app");
        schNode.name = QStringLiteral("app");
        cachedNs.append(schNode);

        quesail::ui::FullTextDataSearchPane pane(
            QVector<quesail::ConnectionProfile>{profile, ogProfile},
            {},
            [cachedNs](const QString &id) {
                return id == QLatin1String("og-1") ? cachedNs : QVector<quesail::CatalogNode>{};
            },
            profile.id);
        QVERIFY(dynamic_cast<WorkspacePane *>(&pane) != nullptr);
        QVERIFY(qobject_cast<QDialog *>(&pane) == nullptr);
        QCOMPARE(pane.currentProfileId(), profile.id);
        QTRY_COMPARE_WITH_TIMEOUT(pane.loadedTableCount(), 2, 5000);
        const QStringList loadedNames = pane.loadedTableNames();
        QVERIFY(loadedNames.contains(QStringLiteral("orders")));
        QVERIFY(loadedNames.contains(QStringLiteral("tickets")));

        // Switching/initializing to openGauss populates database & schema dropdowns from cache.
        pane.setInitialScope(QStringLiteral("og-1"), QStringLiteral("opengauss"), QStringLiteral("app"));
        QCOMPARE(pane.currentProfileId(), QStringLiteral("og-1"));
        QCOMPARE(pane.currentDatabase(), QStringLiteral("opengauss"));
        QCOMPARE(pane.currentSchema(), QStringLiteral("app"));
        QVERIFY(pane.databaseOptions().contains(QStringLiteral("analytics")));
        QVERIFY(pane.schemaOptions().contains(QStringLiteral("app")));
    }

    void localHistoryDialogLoadsSnapshots() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        quesail::LocalHistoryStore store(tmp.path());
        store.recordSnapshot(QStringLiteral("doc1"), QStringLiteral("SELECT 1;"),
                             quesail::LocalHistoryTrigger::NamedCheckpoint, QStringLiteral("v1"));
        quesail::ui::LocalHistoryDialog dlg(
            QStringLiteral("doc1"), QStringLiteral("demo.sql"), QStringLiteral("SELECT 2;"), &store);
        QCOMPARE(dlg.snapshotCount(), 1);
    }

    void testCollapsibleAndSplitterMotion() {
        QWidget host;
        host.resize(640, 360);
        auto *layout = new QVBoxLayout(&host);
        auto *bar = new QWidget(&host);
        bar->setMinimumHeight(28);
        layout->addWidget(bar);
        auto *splitter = new QSplitter(Qt::Horizontal, &host);
        auto *left = new QWidget(splitter);
        auto *right = new QWidget(splitter);
        splitter->addWidget(left);
        splitter->addWidget(right);
        splitter->setSizes(QList<int>{200, 440});
        layout->addWidget(splitter, 1);
        host.show();
        QTest::qWait(20);

        // Synchronous path (reduced motion / offscreen)
        quesail::ui::animateCollapsibleWidget(bar, false);
        QVERIFY(!bar->isVisible());
        QCOMPARE(bar->maximumHeight(), QWIDGETSIZE_MAX);
        quesail::ui::animateCollapsibleWidget(bar, true);
        QVERIFY(bar->isVisible());
        QCOMPARE(bar->maximumHeight(), QWIDGETSIZE_MAX);

        // Animated rapid-toggle path (must settle cleanly with no height lock)
        quesail::ui::animateCollapsibleWidget(bar, false, 60, {}, true);
        quesail::ui::animateCollapsibleWidget(bar, true, 60, {}, true);
        QTest::qWait(180);
        QVERIFY(bar->isVisible());
        QCOMPARE(bar->maximumHeight(), QWIDGETSIZE_MAX);

        quesail::ui::animateCollapsibleWidget(bar, false, 60, {}, true);
        QTest::qWait(180);
        QVERIFY(!bar->isVisible());
        QCOMPARE(bar->maximumHeight(), QWIDGETSIZE_MAX);

        quesail::ui::animateSplitterPane(splitter, 0, false, 200, {}, true);
        quesail::ui::animateSplitterPane(splitter, 0, true, 220, {}, true);
        QTest::qWait(200);
        QVERIFY(left->isVisible());
        QVERIFY(left->width() >= 180);
    }

    void multiCursorSelectAllVerticalAndWrap() {
        SqlEditor editor;
        editor.setPlainText(QStringLiteral("SELECT id, name\nFROM users\nWHERE id = 1\nORDER BY id;"));
        QTextCursor tc = editor.textCursor();
        tc.setPosition(7);
        tc.setPosition(9, QTextCursor::KeepAnchor); // "id"
        editor.setTextCursor(tc);

        QVERIFY(editor.selectAllOccurrences());
        QCOMPARE(editor.multiCursorCount(), 3);
        QVERIFY(editor.wrapMultiCursorSelections(QLatin1Char('"'), QLatin1Char('"')));
        QCOMPARE(editor.toPlainText().count(QStringLiteral("\"id\"")), 3);

        editor.clearMultiCursors();
        QCOMPARE(editor.multiCursorCount(), 1);
        QVERIFY(editor.addCursorBelow());
        QCOMPARE(editor.multiCursorCount(), 2);
        editor.clearMultiCursors();
    }

    void resultPivotDialogRendersAndExports() {
        quesail::QueryResult qr;
        qr.columns = QStringList{QStringLiteral("dept"), QStringLiteral("salary")};
        qr.columnTypes = QStringList{QStringLiteral("TEXT"), QStringLiteral("DOUBLE")};
        qr.rows = {
            {QStringLiteral("eng"), 100.0},
            {QStringLiteral("eng"), 150.0},
            {QStringLiteral("sales"), 80.0},
        };
        quesail::ui::ResultPivotDialog dlg(qr, QStringLiteral("emp"), QStringLiteral("employees"));
        const auto res = dlg.currentPivotResult();
        QCOMPARE(res.groupCount, 2);
        QVERIFY(res.equivalentSql.contains(QStringLiteral("GROUP BY dept")));
    }

    void gridFkPeekControllerResolvesAndCaches() {
        auto meta = std::make_shared<quesail::MetadataSnapshot>();
        meta->driver = quesail::DatabaseKind::SQLite;
        quesail::MetadataObject obj;
        obj.kind = QStringLiteral("table");
        obj.name = QStringLiteral("orders");
        quesail::MetadataForeignKey fk;
        fk.name = QStringLiteral("fk_orders_customer");
        fk.columns = QStringList{QStringLiteral("customer_id")};
        fk.refTable = QStringLiteral("customers");
        fk.refColumns = QStringList{QStringLiteral("id")};
        obj.foreignKeys.append(fk);
        meta->objects.append(obj);

        const auto target = quesail::ui::resolveQueryResultForeignKey(
            meta, QString(), QString(), QString(),
            QStringLiteral("SELECT id, customer_id FROM orders"),
            QStringLiteral("customer_id"), 42, quesail::DatabaseKind::SQLite);
        QVERIFY(target.has_value());
        QCOMPARE(target->targetTable, QStringLiteral("customers"));
        QCOMPARE(target->targetColumn, QStringLiteral("id"));
    }

    void treeBranchChevronRemainsVisibleWhenSelected() {
        QApplication::setStyle(new quesail::ui::ChromeStyle);
        QTreeWidget tree;
        tree.setObjectName(QStringLiteral("connectionTree"));
        tree.setHeaderHidden(true);
        tree.setIndentation(16);
        tree.resize(260, 120);

        auto *group = new QTreeWidgetItem(&tree, QStringList{QStringLiteral("OrbStack")});
        new QTreeWidgetItem(group, QStringList{QStringLiteral("child")});
        group->setSelected(true);
        tree.setCurrentItem(group);
        tree.show();

        const auto countDistinctBranchPixels = [&]() -> int {
            tree.repaint();
            QTest::qWait(30);
            const QRect itemRect = tree.visualItemRect(group);
            const QRect branchRect(qMax(0, itemRect.left() - tree.indentation()), itemRect.top(),
                                   qMax(1, tree.indentation()), itemRect.height());
            const QImage img = tree.viewport()->grab().toImage();
            const QRgb bg = img.pixel(qBound(0, branchRect.left(), img.width() - 1),
                                      qBound(0, branchRect.top(), img.height() - 1));
            int distinctPixels = 0;
            for (int y = branchRect.top(); y <= branchRect.bottom() && y < img.height(); ++y) {
                for (int x = branchRect.left(); x <= branchRect.right() && x < img.width(); ++x) {
                    if (img.pixel(x, y) != bg)
                        ++distinctPixels;
                }
            }
            return distinctPixels;
        };

        const quesail::ui::ThemeMode modes[] = {
            quesail::ui::ThemeMode::Light,
            quesail::ui::ThemeMode::Dark,
        };
        for (const auto mode : modes) {
            quesail::ui::applyTheme(&tree, mode);
            const QString css = qApp->styleSheet();
            QVERIFY(!css.contains(QStringLiteral("QTreeView::branch:")));
            QVERIFY(!css.contains(QStringLiteral("QTreeWidget::branch:")));
            QVERIFY(!css.contains(QStringLiteral("QScrollBar:vertical { width:8px; background:transparent;")));
            QVERIFY(css.contains(QStringLiteral("QWidget#globalToolbar QToolButton[categorySelected=\"true\"]:hover")));

            group->setExpanded(false);
            const int collapsedPixels = countDistinctBranchPixels();
            QVERIFY2(collapsedPixels > 4,
                     qPrintable(QStringLiteral("Expected visible collapsed chevron pixels (mode=%1), got %2")
                                    .arg(static_cast<int>(mode))
                                    .arg(collapsedPixels)));

            group->setExpanded(true);
            const int expandedPixels = countDistinctBranchPixels();
            QVERIFY2(expandedPixels > 4,
                     qPrintable(QStringLiteral("Expected visible expanded chevron pixels (mode=%1), got %2")
                                    .arg(static_cast<int>(mode))
                                    .arg(expandedPixels)));
        }
    }

    void rightScriptRepoDockAndTopUtilityToolbar() {
        QSettings settings;
        const bool hadExpandedKey = settings.contains(QStringLiteral("ui/topUtilityToolbarExpanded"));
        const QVariant prevExpanded = settings.value(QStringLiteral("ui/topUtilityToolbarExpanded"));
        settings.remove(QStringLiteral("ui/topUtilityToolbarExpanded"));
        const auto restoreSettings = qScopeGuard([&] {
            if (hadExpandedKey)
                settings.setValue(QStringLiteral("ui/topUtilityToolbarExpanded"), prevExpanded);
            else
                settings.remove(QStringLiteral("ui/topUtilityToolbarExpanded"));
        });

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        {
            quesail::ConnectionProfile p1;
            p1.id = QStringLiteral("ux-sqlite");
            p1.name = QStringLiteral("UX SQLite");
            p1.driver = quesail::DatabaseKind::SQLite;
            p1.database = dir.filePath(QStringLiteral("ux.db"));
            quesail::ConnectionProfile p2;
            p2.id = QStringLiteral("ux-sqlite-2");
            p2.name = QStringLiteral("UX SQLite 2");
            p2.driver = quesail::DatabaseKind::SQLite;
            p2.database = dir.filePath(QStringLiteral("ux2.db"));
            quesail::ProfileStore(quesail::localStorePath(dir.path())).save({p1, p2});

            const QDir qd1(quesail::queryLibraryDirectory(dir.path(), p1.id, {}, {}));
            QVERIFY(qd1.mkpath(QStringLiteral(".")));
            QFile f1(qd1.filePath(QStringLiteral("q1.sql")));
            QVERIFY(f1.open(QIODevice::WriteOnly));
            f1.write("SELECT 1;");
            f1.close();
            const QDir qd2(quesail::queryLibraryDirectory(dir.path(), p2.id, {}, {}));
            QVERIFY(qd2.mkpath(QStringLiteral(".")));
            QFile f2(qd2.filePath(QStringLiteral("q2.sql")));
            QVERIFY(f2.open(QIODevice::WriteOnly));
            f2.write("SELECT 2;");
            f2.close();
        }
        MainWindow window(dir.path(), nullptr, nullptr, false, false);
        window.resize(1380, 860);
        quesail::ui::setCurrentThemeId(QStringLiteral("light"));
        quesail::ui::applyTheme(&window, quesail::activeThemeSpec());
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        QCoreApplication::processEvents();

        // Left sidebar must contain NavigationPane directly with no ScriptRepo tab switcher.
        auto *wsSplit = window.findChild<QSplitter *>(QStringLiteral("workspaceSplitter"));
        QVERIFY(wsSplit);
        // Right ScriptRepoDock is lazy-created on first open.
        QCOMPARE(wsSplit->count(), 2);
        QVERIFY(qobject_cast<NavigationPane *>(wsSplit->widget(0)) != nullptr);
        QCOMPARE(window.findChild<QToolButton *>(QStringLiteral("sidebarTabConnections")), nullptr);
        QCOMPARE(window.findChild<QToolButton *>(QStringLiteral("sidebarTabScriptRepos")), nullptr);

        // Top-right utility toolbar is present inside globalToolbar and starts compact.
        auto *globalBar = window.findChild<quesail::ui::QuickEntryBar *>(QStringLiteral("globalToolbar"));
        auto *utilityBar = window.findChild<quesail::ui::TopUtilityToolbar *>(QStringLiteral("topUtilityToolbar"));
        QVERIFY(globalBar && utilityBar);
        QVERIFY(globalBar->isAncestorOf(utilityBar));
        QVERIFY(window.findChild<QWidget *>(QStringLiteral("globalToolbarDivider")) == nullptr);
        QVERIFY(!utilityBar->isExpanded());
        auto *updateBtn = utilityBar->findChild<QToolButton *>(QStringLiteral("utilityUpdateButton"));
        auto *repoBtn = utilityBar->findChild<QToolButton *>(QStringLiteral("utilityScriptRepoButton"));
        auto *aiBtn = utilityBar->findChild<QToolButton *>(QStringLiteral("openAiAssistant"));
        auto *expandBtn = utilityBar->findChild<QToolButton *>(QStringLiteral("utilityExpandToggle"));
        QVERIFY(updateBtn && repoBtn && aiBtn && expandBtn);
        QCOMPARE(repoBtn->property("utilityActive").toBool(), false);
        QCOMPARE(repoBtn->toolButtonStyle(), Qt::ToolButtonIconOnly);
        QCOMPARE(updateBtn->toolButtonStyle(), Qt::ToolButtonTextBesideIcon);

        const QString captureDir = qEnvironmentVariable("QUESAIL_UTILITY_BAR_CAPTURE");
        if (!captureDir.isEmpty()) {
            QDir().mkpath(captureDir);
            QTest::qWait(80);
            window.grab().save(QDir(captureDir).filePath(QStringLiteral("light_compact.png")));
        }

        // Toggle expand -> icon+text mode with compact button spacing.
        expandBtn->click();
        QTRY_VERIFY(utilityBar->isExpanded());
        QCOMPARE(repoBtn->toolButtonStyle(), Qt::ToolButtonTextBesideIcon);
        QTest::qWait(80);
        const QFontMetrics aiFm(aiBtn->font());
        const QFontMetrics repoFm(repoBtn->font());
        QVERIFY(aiBtn->sizeHint().width() >= aiFm.horizontalAdvance(aiBtn->text()) + aiBtn->iconSize().width());
        QVERIFY(repoBtn->sizeHint().width() >= repoFm.horizontalAdvance(repoBtn->text()) + repoBtn->iconSize().width());
        QVERIFY2(aiBtn->sizeHint().width() <= 54, qPrintable(QStringLiteral("AI btn too wide: %1").arg(aiBtn->sizeHint().width())));
        QVERIFY2(repoBtn->sizeHint().width() <= 96, qPrintable(QStringLiteral("Repo btn too wide: %1").arg(repoBtn->sizeHint().width())));

        // Open right ScriptRepoDock via top-right utility toolbar button.
        const int navWidthInitial = wsSplit->widget(0)->width();
        QVERIFY2(navWidthInitial >= 200 && navWidthInitial <= 360,
                 qPrintable(QStringLiteral("Unexpected initial nav width: %1").arg(navWidthInitial)));
        repoBtn->click();
        QCOMPARE(wsSplit->count(), 3);
        auto *dock = qobject_cast<ScriptRepoDock *>(wsSplit->widget(2));
        QVERIFY(dock != nullptr);
        auto *closeDockBtn = dock->findChild<QToolButton *>(QStringLiteral("scriptRepoDockClose"));
        QVERIFY(closeDockBtn);
        QTRY_VERIFY(!dock->isHidden());
        QTRY_COMPARE(repoBtn->property("utilityActive").toBool(), true);
        QTest::qWait(320);
        QVERIFY2(qAbs(wsSplit->widget(0)->width() - navWidthInitial) <= 4,
                 qPrintable(QStringLiteral("Nav width shifted on dock open: %1 -> %2")
                                .arg(navWidthInitial)
                                .arg(wsSplit->widget(0)->width())));
        if (!captureDir.isEmpty()) {
            window.grab().save(QDir(captureDir).filePath(QStringLiteral("light_expanded_dock.png")));
            quesail::ui::setCurrentThemeId(QStringLiteral("dark"));
            quesail::ui::applyTheme(&window, quesail::activeThemeSpec());
            QTest::qWait(120);
            window.grab().save(QDir(captureDir).filePath(QStringLiteral("dark_expanded_dock.png")));
            utilityBar->setExpanded(false, false);
            QTest::qWait(120);
            window.grab().save(QDir(captureDir).filePath(QStringLiteral("dark_compact_dock.png")));
            quesail::ui::setCurrentThemeId(QStringLiteral("light-green"));
            quesail::ui::applyTheme(&window, quesail::activeThemeSpec());
            QTest::qWait(120);
            window.grab().save(QDir(captureDir).filePath(QStringLiteral("light_green_compact.png")));
            quesail::ui::setCurrentThemeId(QStringLiteral("light-yellow"));
            quesail::ui::applyTheme(&window, quesail::activeThemeSpec());
            QTest::qWait(120);
            window.grab().save(QDir(captureDir).filePath(QStringLiteral("light_yellow_compact.png")));
            quesail::ui::setCurrentThemeId(QStringLiteral("light"));
            quesail::ui::applyTheme(&window, quesail::activeThemeSpec());
        }

        // Close right dock via its header close button.
        closeDockBtn->click();
        QTRY_VERIFY(dock->isHidden());
        QTRY_COMPARE(repoBtn->property("utilityActive").toBool(), false);
        QTest::qWait(240);
        QVERIFY2(qAbs(wsSplit->widget(0)->width() - navWidthInitial) <= 4,
                 qPrintable(QStringLiteral("Nav width shifted on dock close: %1 -> %2")
                                .arg(navWidthInitial)
                                .arg(wsSplit->widget(0)->width())));

        // Reopen dock and trigger Query Library utility button; left navigation width must remain stable.
        repoBtn->click();
        QTRY_VERIFY(!dock->isHidden());
        QTest::qWait(240);
        QVERIFY2(qAbs(wsSplit->widget(0)->width() - navWidthInitial) <= 4,
                 qPrintable(QStringLiteral("Nav width shifted on dock reopen: %1 -> %2")
                                .arg(navWidthInitial)
                                .arg(wsSplit->widget(0)->width())));
        if (auto *queryLibBtn = utilityBar->findChild<QToolButton *>(QStringLiteral("utilityQueryLibraryButton"))) {
            queryLibBtn->click();
            QTest::qWait(160);
            auto *lib = window.findChild<QWidget *>(QStringLiteral("queryLibrary"));
            QVERIFY(lib != nullptr);
            // Compact edge-to-edge margins on the Query Library pane.
            QCOMPARE(lib->layout()->contentsMargins(), QMargins(0, 0, 0, 0));
            auto *connCombo = lib->findChild<QComboBox *>(QStringLiteral("queryLibraryConnection"));
            auto *grid = lib->findChild<QTableView *>(QStringLiteral("savedQueriesGrid"));
            auto *tree = lib->findChild<QTreeView *>(QStringLiteral("savedQueriesTree"));
            auto *listBtn = lib->findChild<QToolButton *>(QStringLiteral("queryLibraryListView"));
            auto *treeBtn = lib->findChild<QToolButton *>(QStringLiteral("queryLibraryTreeView"));
            auto *openBtn = lib->findChild<QToolButton *>(QStringLiteral("openSavedQuery"));
            QVERIFY(connCombo && grid && grid->model() && tree && tree->model() && listBtn && treeBtn && openBtn);
            // No tree connection selected -> opens in All Connections mode showing queries from both profiles.
            QCOMPARE(connCombo->currentData().toString(), QString());
            QCOMPARE(grid->model()->rowCount(), 2);
            // Connection filter "全部连接" and grid connection column (col 4) both show icons.
            QVERIFY(!connCombo->itemIcon(0).isNull());
            QVERIFY(!grid->model()->index(0, 4).data(Qt::DecorationRole).value<QIcon>().isNull());
            QVERIFY(!grid->model()->index(1, 4).data(Qt::DecorationRole).value<QIcon>().isNull());
            // Adaptive column widths fit within the viewport so rightmost SQL column stays visible.
            int totalGridWidth = 0;
            for (int c = 0; c < grid->model()->columnCount(); ++c)
                totalGridWidth += grid->columnWidth(c);
            QVERIFY2(totalGridWidth <= grid->viewport()->width() + 2,
                     qPrintable(QStringLiteral("Grid columns %1 exceed viewport %2")
                                    .arg(totalGridWidth)
                                    .arg(grid->viewport()->width())));
            const QString screenshotDir = qEnvironmentVariable("QUESAIL_QUERY_LIB_SCREENSHOT_DIR");
            if (!screenshotDir.isEmpty()) {
                QDir().mkpath(screenshotDir);
                QCoreApplication::processEvents();
                lib->grab().save(QDir(screenshotDir).filePath(QStringLiteral("query_library_list.png")));
            }
            // Switch to Tree View: root nodes are connections with database icons, leaves are queries.
            treeBtn->click();
            QTest::qWait(80);
            QVERIFY(tree->isVisible());
            QCOMPARE(tree->model()->rowCount(), 2);
            const QModelIndex root0 = tree->model()->index(0, 0);
            QVERIFY(!root0.data(Qt::DecorationRole).value<QIcon>().isNull());
            QVERIFY(tree->model()->rowCount(root0) >= 1);
            tree->setCurrentIndex(tree->model()->index(0, 0, root0));
            QVERIFY(openBtn->isEnabled());
            if (!screenshotDir.isEmpty()) {
                QCoreApplication::processEvents();
                lib->grab().save(QDir(screenshotDir).filePath(QStringLiteral("query_library_tree.png")));
            }
            // Switching back to Table View and filter down to a single connection.
            listBtn->click();
            QTest::qWait(60);
            QVERIFY(grid->isVisible());
            auto *rebindBtn = lib->findChild<QToolButton *>(QStringLiteral("rebindSavedQuery"));
            QVERIFY(rebindBtn != nullptr && rebindBtn->isEnabled());
            const int idx1 = connCombo->findData(QStringLiteral("ux-sqlite"));
            QVERIFY(idx1 > 0);
            connCombo->setCurrentIndex(idx1);
            QTest::qWait(60);
            QCOMPARE(grid->model()->rowCount(), 1);
            QCOMPARE(grid->model()->index(0, 0).data().toString(), QStringLiteral("q1"));
            QVERIFY2(qAbs(wsSplit->widget(0)->width() - navWidthInitial) <= 4,
                     qPrintable(QStringLiteral("Nav width shifted on query library click: %1 -> %2")
                                    .arg(navWidthInitial)
                                    .arg(wsSplit->widget(0)->width())));

            // Clicking top-right SQL library icon while on Query Library hides (switches away),
            // and clicking again returns to the exact same pane without resetting filters or view mode.
            auto *searchInput = lib->findChild<QLineEdit *>(QStringLiteral("queryLibrarySearch"));
            auto *tabWidget = window.findChild<QTabWidget *>(QStringLiteral("queryTabs"));
            QVERIFY(searchInput && tabWidget);
            searchInput->setText(QStringLiteral("q1"));
            treeBtn->click();
            QTest::qWait(60);
            QVERIFY(tree->isVisible());

            queryLibBtn->click();
            QTest::qWait(60);
            QVERIFY(tabWidget->currentWidget() != lib);
            QCOMPARE(queryLibBtn->property("utilityActive").toBool(), false);

            queryLibBtn->click();
            QTest::qWait(60);
            QCOMPARE(tabWidget->currentWidget(), lib);
            QCOMPARE(queryLibBtn->property("utilityActive").toBool(), true);
            QCOMPARE(connCombo->currentData().toString(), QStringLiteral("ux-sqlite"));
            QCOMPARE(searchInput->text(), QStringLiteral("q1"));
            QVERIFY(tree->isVisible());
        }
        closeDockBtn->click();
        QTRY_VERIFY(dock->isHidden());
        QTest::qWait(240);
        QVERIFY2(qAbs(wsSplit->widget(0)->width() - navWidthInitial) <= 4,
                 qPrintable(QStringLiteral("Nav width shifted after final dock close: %1 -> %2")
                                .arg(navWidthInitial)
                                .arg(wsSplit->widget(0)->width())));

        // AI sidebar top aligns flush with workspace tabs, and top-right utility bar never shifts.
        auto *tabs = window.findChild<QTabWidget *>(QStringLiteral("queryTabs"));
        QVERIFY(tabs != nullptr);
        QTest::qWait(80);
        const QPoint utilityPosBeforeAi = utilityBar->mapTo(&window, QPoint());
        const int utilityWidthBeforeAi = utilityBar->width();
        const QPoint aiBtnPosBeforeAi = aiBtn->mapTo(&window, QPoint());
        aiBtn->click();
        auto *assistant = window.findChild<QWidget *>(QStringLiteral("aiAssistant"));
        QTRY_VERIFY(assistant != nullptr && assistant->isVisible());
        QTest::qWait(460);
        QCOMPARE(assistant->mapTo(&window, QPoint()).y(), tabs->mapTo(&window, QPoint()).y());
        QCOMPARE(utilityBar->mapTo(&window, QPoint()), utilityPosBeforeAi);
        QCOMPARE(utilityBar->width(), utilityWidthBeforeAi);
        QCOMPARE(aiBtn->mapTo(&window, QPoint()), aiBtnPosBeforeAi);
        if (auto *expandAiBtn = assistant->findChild<QPushButton *>(QStringLiteral("aiExpandConversation"))) {
            expandAiBtn->click();
            QTest::qWait(80);
            QCOMPARE(utilityBar->mapTo(&window, QPoint()), utilityPosBeforeAi);
            QCOMPARE(utilityBar->width(), utilityWidthBeforeAi);
            expandAiBtn->click();
            QTest::qWait(80);
            QCOMPARE(utilityBar->mapTo(&window, QPoint()), utilityPosBeforeAi);
            QCOMPARE(utilityBar->width(), utilityWidthBeforeAi);
        }
        if (!captureDir.isEmpty()) {
            window.grab().save(QDir(captureDir).filePath(QStringLiteral("light_ai_aligned.png")));
        }
        const QString tabPickerShot = qEnvironmentVariable("QUESAIL_TAB_PICKER_SCREENSHOT");
        if (!tabPickerShot.isEmpty()) {
            auto *wsTabs = static_cast<quesail::ui::WorkspaceTabs *>(tabs);
            wsTabs->showTabPicker(true);
            QTest::qWait(80);
            if (auto *popup = wsTabs->findChild<QWidget *>(QStringLiteral("workspaceTabsPopup"))) {
                QCoreApplication::processEvents();
                popup->grab().save(tabPickerShot);
                popup->close();
            }
        }
        aiBtn->click();
        QTest::qWait(460);
        QCOMPARE(utilityBar->mapTo(&window, QPoint()), utilityPosBeforeAi);
        QCOMPARE(utilityBar->width(), utilityWidthBeforeAi);
        QCOMPARE(aiBtn->mapTo(&window, QPoint()), aiBtnPosBeforeAi);

        // Ensure all 4 built-in themes apply cleanly.
        for (const auto &themeId : QStringList{QStringLiteral("light"), QStringLiteral("dark"),
                                               QStringLiteral("light-yellow"), QStringLiteral("light-green")}) {
            quesail::ui::setCurrentThemeId(themeId);
            quesail::ui::applyTheme(&window, quesail::activeThemeSpec());
            QCoreApplication::processEvents();
            QVERIFY(!utilityBar->grab().isNull());
        }
    }

    void sourcePaneCloseUsesUnifiedThreeButtonDialog() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        quesail::ConnectionProfile profile;
        profile.id = QStringLiteral("source-close-sqlite");
        profile.name = QStringLiteral("Source Close SQLite");
        profile.driver = quesail::DatabaseKind::SQLite;
        profile.database = dir.filePath(QStringLiteral("source_close.db"));
        {
            QFile seed(profile.database);
            QVERIFY(seed.open(QIODevice::WriteOnly));
        }
        {
            auto db = quesail::connectDatabase(profile);
            db->execute(QStringLiteral("CREATE TABLE seed_items (id INTEGER PRIMARY KEY);"), quesail::QueryLimits{}, quesail::cancellation());
        }
        quesail::ProfileStore(quesail::localStorePath(dir.path())).save({profile});

        MainWindow window(dir.path());
        window.resize(1100, 760);
        window.show();

        auto *tree = window.findChild<QTreeWidget *>(QStringLiteral("connectionTree"));
        auto *tabs = window.findChild<QTabWidget *>(QStringLiteral("queryTabs"));
        QVERIFY(tree && tabs);
        QTRY_VERIFY(tree->topLevelItemCount() >= 1);
        auto *root = tree->topLevelItem(0);
        root->setExpanded(true);
        QTRY_COMPARE_WITH_TIMEOUT(root->childCount(), 1, 5000);
        auto *database = root->child(0);
        database->setExpanded(true);
        QTRY_COMPARE_WITH_TIMEOUT(database->childCount(), 5, 5000);

        auto openNewViewPane = [&](const QString &viewName) -> SourcePane * {
            QTreeWidgetItem *views = nullptr;
            for (int i = 0; i < database->childCount(); ++i) {
                if (database->child(i)->data(0, Qt::UserRole + 2).value<quesail::CatalogNode>().kind == QLatin1String("views"))
                    views = database->child(i);
            }
            if (!views)
                return nullptr;
            tree->setCurrentItem(views);
            bool invoked = false;
            QElapsedTimer menuTimer;
            menuTimer.start();
            QPointer<QTimer> popupTimer = new QTimer(&window);
            popupTimer->setInterval(10);
            connect(popupTimer, &QTimer::timeout, &window, [popupTimer, &invoked, &menuTimer] {
                if (auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget())) {
                    for (auto *action : menu->actions()) {
                        if (action->text() == quesail::trText(QStringLiteral("新建视图"))) {
                            action->trigger();
                            invoked = true;
                            break;
                        }
                    }
                    menu->close();
                    if (popupTimer) { popupTimer->stop(); popupTimer->deleteLater(); }
                } else if (menuTimer.elapsed() > 3000) {
                    if (popupTimer) { popupTimer->stop(); popupTimer->deleteLater(); }
                }
            });
            popupTimer->start();
            QMetaObject::invokeMethod(tree, "customContextMenuRequested", Qt::DirectConnection,
                                      Q_ARG(QPoint, tree->visualItemRect(views).center()));
            if (popupTimer) { popupTimer->stop(); popupTimer->deleteLater(); }
            if (!invoked)
                return nullptr;
            auto *pane = qobject_cast<SourcePane *>(tabs->currentWidget());
            if (!pane)
                return nullptr;
            QElapsedTimer waitLoaded;
            waitLoaded.start();
            while (!pane->loaded && waitLoaded.elapsed() < 5000)
                QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
            if (!pane->loaded)
                return nullptr;
            pane->name->setText(viewName);
            pane->editor->setPlainText(QStringLiteral("CREATE VIEW %1 AS SELECT id FROM seed_items;").arg(viewName));
            return pane;
        };

        auto triggerTabClose = [&](QWidget *pane) {
            const int idx = tabs->indexOf(pane);
            QVERIFY(idx >= 0);
            auto *closeBtn = qobject_cast<QAbstractButton *>(tabs->tabBar()->tabButton(idx, QTabBar::RightSide));
            QVERIFY(closeBtn != nullptr);
            closeBtn->click();
        };

        auto handleNextModal = [&](std::function<void(quesail::ui::MessageDialog *)> fn) {
            auto *timer = new QTimer(&window);
            timer->setInterval(10);
            connect(timer, &QTimer::timeout, &window, [timer, fn = std::move(fn)] {
                if (auto *box = qobject_cast<quesail::ui::MessageDialog *>(QApplication::activeModalWidget())) {
                    timer->stop();
                    timer->deleteLater();
                    fn(box);
                }
            });
            timer->start();
            return timer;
        };

        // 1. Verify 3-button layout and Cancel keeps the dirty tab open.
        auto *savePane = openNewViewPane(QStringLiteral("v_save_close"));
        QVERIFY(savePane != nullptr && savePane->dirty());
        QTRY_VERIFY_WITH_TIMEOUT(savePane->loaded, 5000);
        bool verifiedCancel = false;
        QString saveText, discardText, cancelText;
        handleNextModal([&](quesail::ui::MessageDialog *box) {
            QCOMPARE(box->objectName(), QStringLiteral("workspaceDiscardChanges"));
            auto *saveBtn = box->button(QMessageBox::Save);
            auto *discardBtn = box->button(QMessageBox::Discard);
            auto *cancelBtn = box->button(QMessageBox::Cancel);
            QVERIFY(saveBtn && discardBtn && cancelBtn && saveBtn->isEnabled());
            saveText = saveBtn->text();
            discardText = discardBtn->text();
            cancelText = cancelBtn->text();
            verifiedCancel = true;
            cancelBtn->click();
        });
        triggerTabClose(savePane);
        QTRY_VERIFY_WITH_TIMEOUT(verifiedCancel, 3000);
        QCOMPARE(saveText, quesail::trText(QStringLiteral("保存")));
        QCOMPARE(discardText, quesail::trText(QStringLiteral("不保存并关闭")));
        QCOMPARE(cancelText, quesail::trText(QStringLiteral("取消")));
        QVERIFY(tabs->indexOf(savePane) >= 0);

        // 2. Clicking Save saves the view definition to SQLite and auto-closes the tab.
        QPointer<SourcePane> saveGuard(savePane);
        bool clickedSave = false;
        handleNextModal([&](quesail::ui::MessageDialog *box) {
            clickedSave = true;
            box->button(QMessageBox::Save)->click();
        });
        triggerTabClose(savePane);
        QTRY_VERIFY_WITH_TIMEOUT(clickedSave, 3000);
        QTRY_VERIFY_WITH_TIMEOUT(saveGuard.isNull(), 5000);

        // 3. Clicking Discard closes without saving.
        auto *discardPane = openNewViewPane(QStringLiteral("v_discard_close"));
        QVERIFY(discardPane != nullptr && discardPane->dirty());
        QTRY_VERIFY_WITH_TIMEOUT(discardPane->loaded, 5000);
        QPointer<SourcePane> discardGuard(discardPane);
        bool clickedDiscard = false;
        handleNextModal([&](quesail::ui::MessageDialog *box) {
            clickedDiscard = true;
            box->button(QMessageBox::Discard)->click();
        });
        triggerTabClose(discardPane);
        QTRY_VERIFY_WITH_TIMEOUT(clickedDiscard, 3000);
        QTRY_VERIFY_WITH_TIMEOUT(discardGuard.isNull(), 5000);

        auto db = quesail::connectDatabase(profile);
        const auto checkViews = db->execute(
            QStringLiteral("SELECT name FROM sqlite_master WHERE type='view' ORDER BY name;"),
            quesail::QueryLimits{}, quesail::cancellation());
        QCOMPARE(checkViews.rows.size(), 1);
        QCOMPARE(checkViews.rows.at(0).at(0).toString(), QStringLiteral("v_save_close"));
    }

    void primaryAndDestructiveButtonsInvertIconsAutomatically() {
        const QImage coloredRun = quesail::ui::quickActionIcon(quesail::ui::QuickActionIcon::Run, false)
                                      .pixmap(15, 15).toImage();
        const QImage whiteRun = quesail::ui::quickActionIcon(quesail::ui::QuickActionIcon::Run, false, Qt::white)
                                    .pixmap(15, 15).toImage();
        QVERIFY(!coloredRun.isNull() && !whiteRun.isNull() && coloredRun != whiteRun);

        quesail::ui::Button btn(QStringLiteral("执行"), QStringLiteral("multiQueryRun"),
                                quesail::ui::QuickActionIcon::Run);
        QCOMPARE(btn.icon().pixmap(15, 15).toImage(), coloredRun);

        btn.setProperty("primary", true);
        QCOMPARE(btn.icon().pixmap(15, 15).toImage(), whiteRun);

        btn.setProperty("primary", false);
        QCOMPARE(btn.icon().pixmap(15, 15).toImage(), coloredRun);

        btn.setProperty("destructive", true);
        QCOMPARE(btn.icon().pixmap(15, 15).toImage(), whiteRun);

        quesail::ui::Button runQueryBtn(QStringLiteral("运行"), QStringLiteral("runQuery"),
                                        quesail::ui::QuickActionIcon::Run);
        QCOMPARE(runQueryBtn.icon().pixmap(15, 15).toImage(), whiteRun);
    }

    void languageAutonymsStayUntranslated() {
        const auto restore = qScopeGuard([] { quesail::setCurrentUiLanguage(quesail::UiLanguage::ZhCn); });
        quesail::setCurrentUiLanguage(quesail::UiLanguage::EnUs);

        QMenu menu;
        auto *zhCn = menu.addAction(quesail::uiLanguageLabel(quesail::UiLanguage::ZhCn));
        zhCn->setProperty("i18nSkip", true);
        auto *zhTw = menu.addAction(quesail::uiLanguageLabel(quesail::UiLanguage::ZhTw));
        zhTw->setProperty("i18nSkip", true);
        auto *jaJp = menu.addAction(quesail::uiLanguageLabel(quesail::UiLanguage::JaJp));
        jaJp->setProperty("i18nSkip", true);
        auto *koKr = menu.addAction(quesail::uiLanguageLabel(quesail::UiLanguage::KoKr));
        koKr->setProperty("i18nSkip", true);

        quesail::ui::Select combo;
        combo.setProperty("i18nSkip", true);
        combo.addItem(quesail::uiLanguageLabel(quesail::UiLanguage::ZhCn));
        combo.addItem(quesail::uiLanguageLabel(quesail::UiLanguage::ZhTw));

        quesail::ui::retranslateWidgetTree(&menu);
        quesail::ui::retranslateWidgetTree(&combo);

        QCOMPARE(zhCn->text(), QStringLiteral("简体中文"));
        QCOMPARE(zhTw->text(), QStringLiteral("繁體中文"));
        QCOMPARE(jaJp->text(), QStringLiteral("日本語"));
        QCOMPARE(koKr->text(), QStringLiteral("한국어"));
        QCOMPARE(combo.itemText(0), QStringLiteral("简体中文"));
        QCOMPARE(combo.itemText(1), QStringLiteral("繁體中文"));
    }

    void scriptRepoQueryLibraryShowsLogicalTree() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString dataDir = dir.path();
        const QString queriesRoot = QDir(dataDir).filePath(QStringLiteral("queries"));
        const QString storePath = quesail::localStorePath(dataDir);

        quesail::ConnectionProfile prof;
        prof.id = QStringLiteral("prof-orders");
        prof.name = QStringLiteral("订单库");
        prof.driver = quesail::DatabaseKind::PostgreSQL;
        prof.database = QStringLiteral("shop");
        const QVector<quesail::ConnectionProfile> profiles{prof};

        // 1. Legacy hashed directory containing legacy_report.sql
        const QByteArray scopeJson =
            QJsonDocument(QJsonArray{prof.id, QStringLiteral("shop"), QStringLiteral("public")})
                .toJson(QJsonDocument::Compact);
        const QString hashDir =
            QString::fromLatin1(QCryptographicHash::hash(scopeJson, QCryptographicHash::Sha256).toHex());
        QVERIFY(QDir().mkpath(queriesRoot + QLatin1Char('/') + hashDir));
        {
            QFile f(queriesRoot + QLatin1Char('/') + hashDir + QStringLiteral("/legacy_report.sql"));
            QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
            f.write("SELECT 1;\n");
        }

        // 2. Readable files/ directory with one bound grouped file and one unbound orphan file
        QVERIFY(QDir().mkpath(queriesRoot + QStringLiteral("/files")));
        const QString dailyRel = QStringLiteral("files/daily.sql");
        const QString dailyAbs = queriesRoot + QLatin1Char('/') + dailyRel;
        {
            QFile f(dailyAbs);
            QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
            f.write("SELECT 2;\n");
        }
        {
            QFile f(queriesRoot + QStringLiteral("/files/orphan.sql"));
            QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
            f.write("SELECT 3;\n");
        }

        quesail::QuerySnippetLibrary snippetLib;
        snippetLib.groups.push_back(
            quesail::QuerySnippetGroup{QStringLiteral("grp-fin"), prof.id, QStringLiteral("shop"),
                                       QString(), QStringLiteral("财务")});
        quesail::registerQueryLibraryFile(
            dataDir, storePath, QStringLiteral("daily"), dailyRel,
            quesail::QueryLibraryScope{prof.id, QStringLiteral("shop"), QStringLiteral("public")},
            QStringLiteral("grp-fin"));

        // Ensure legacy scope is synced so hashDir resolves -> prof/shop/public
        quesail::updateQuerySnippets(storePath, [&](quesail::QuerySnippetLibrary &lib) {
            lib.groups = snippetLib.groups;
        });
        snippetLib = quesail::loadQuerySnippets(storePath);
        quesail::syncQueryLibraryIndex(
            dataDir, storePath,
            {quesail::QueryLibraryScope{prof.id, QStringLiteral("shop"), QStringLiteral("public")}},
            snippetLib.files);

        ScriptRepoSidebar sidebar(dataDir);
        sidebar.setQueryLibraryInputProvider([&] {
            return quesail::desktop::captureQueryLibraryMetadataInput(profiles, snippetLib, nullptr);
        });
        sidebar.mountAndActivateRepo(queriesRoot, QStringLiteral("查询库"));
        sidebar.show();

        auto *tree = sidebar.findChild<QTreeWidget *>();
        QVERIFY(tree != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(tree->topLevelItemCount() >= 2, 5000);

        QStringList topLabels;
        for (int i = 0; i < tree->topLevelItemCount(); ++i)
            topLabels.append(tree->topLevelItem(i)->text(0));
        QVERIFY2(topLabels.contains(QStringLiteral("订单库")), qPrintable(topLabels.join(QStringLiteral(", "))));
        QVERIFY2(topLabels.contains(QStringLiteral("未绑定")), qPrintable(topLabels.join(QStringLiteral(", "))));
        QVERIFY(!topLabels.contains(hashDir));
        QVERIFY(!topLabels.contains(QStringLiteral("files")));

        // Locate daily.sql and legacy_report.sql inside logical hierarchy
        QTreeWidgetItem *connItem = nullptr;
        for (int i = 0; i < tree->topLevelItemCount(); ++i) {
            if (tree->topLevelItem(i)->text(0) == QStringLiteral("订单库"))
                connItem = tree->topLevelItem(i);
        }
        QVERIFY(connItem != nullptr);
        QCOMPARE(connItem->childCount(), 1);
        QTreeWidgetItem *dbItem = connItem->child(0);
        QCOMPARE(dbItem->text(0), QStringLiteral("shop / public"));

        QString foundDailyAbs, foundDailyRel, foundLegacyRel;
        std::function<void(QTreeWidgetItem *)> walk = [&](QTreeWidgetItem *p) {
            for (int i = 0; i < p->childCount(); ++i) {
                QTreeWidgetItem *ch = p->child(i);
                const QString rel = ch->data(0, quesail::desktop::script_repo_roles::kRoleRelPath).toString();
                if (ch->text(0) == QStringLiteral("daily.sql")) {
                    foundDailyAbs = ch->data(0, quesail::desktop::script_repo_roles::kRoleAbsPath).toString();
                    foundDailyRel = rel;
                    QCOMPARE(p->text(0), QStringLiteral("财务"));
                } else if (ch->text(0) == QStringLiteral("legacy_report.sql")) {
                    foundLegacyRel = rel;
                }
                walk(ch);
            }
        };
        walk(dbItem);
        QCOMPARE(QFileInfo(foundDailyAbs).canonicalFilePath(), QFileInfo(dailyAbs).canonicalFilePath());
        QCOMPARE(foundDailyRel, dailyRel);
        QCOMPARE(foundLegacyRel, hashDir + QStringLiteral("/legacy_report.sql"));

        // Search by connection name filters to bound items only
        auto *search = sidebar.findChild<QLineEdit *>();
        QVERIFY(search != nullptr);
        search->setText(QStringLiteral("订单库"));
        QTRY_VERIFY_WITH_TIMEOUT(tree->topLevelItemCount() == 1, 2000);
        QCOMPARE(tree->topLevelItem(0)->text(0), QStringLiteral("订单库"));

        // resolveRepoScriptTarget honors query library index binding
        const auto resolved = resolveRepoScriptTarget(
            dataDir, queriesRoot, dailyAbs, dailyRel, profiles, QString(), QString(), QString());
        QCOMPARE(resolved.profileId, prof.id);
        QCOMPARE(resolved.database, QStringLiteral("shop"));
        QCOMPARE(resolved.schema, QStringLiteral("public"));
    }

    void imePreeditHidesMultiLinePlaceholderAndRestoresOnFinish() {
        quesail::ui::installUiAutoTranslator(qApp);

        {
            QPlainTextEdit edit;
            const QString expected = QStringLiteral("记录用途、环境或维护人。请勿填写密码。");
            edit.setPlaceholderText(expected);

            QInputMethodEvent preedit(QStringLiteral("f's'd'f"), {});
            QCoreApplication::sendEvent(&edit, &preedit);
            QVERIFY(edit.placeholderText().isEmpty());

            QInputMethodEvent commit;
            QCoreApplication::sendEvent(&edit, &commit);
            QCOMPARE(edit.placeholderText(), expected);

            QInputMethodEvent preeditAgain(QStringLiteral("nihao"), {});
            QCoreApplication::sendEvent(&edit, &preeditAgain);
            QVERIFY(edit.placeholderText().isEmpty());

            QFocusEvent focusOut(QEvent::FocusOut);
            QCoreApplication::sendEvent(&edit, &focusOut);
            QCOMPARE(edit.placeholderText(), expected);
        }

        {
            QTextEdit edit;
            const QString expected = QStringLiteral("输入备注");
            edit.setPlaceholderText(expected);

            QInputMethodEvent preedit(QStringLiteral("f's'd'f"), {});
            QCoreApplication::sendEvent(&edit, &preedit);
            QVERIFY(edit.placeholderText().isEmpty());

            QInputMethodEvent commit;
            QCoreApplication::sendEvent(&edit, &commit);
            QCOMPARE(edit.placeholderText(), expected);

            QInputMethodEvent preeditAgain(QStringLiteral("nihao"), {});
            QCoreApplication::sendEvent(&edit, &preeditAgain);
            QVERIFY(edit.placeholderText().isEmpty());

            QFocusEvent focusOut(QEvent::FocusOut);
            QCoreApplication::sendEvent(&edit, &focusOut);
            QCOMPARE(edit.placeholderText(), expected);
        }
    }

    void hoverPreviewEnrichesFromSemanticGraph() {
        quesail::SemanticGraph graph;
        quesail::MetadataSnapshot snap;
        snap.key = QStringLiteral("hover:p1");
        snap.profileId = QStringLiteral("p1");
        snap.database = QStringLiteral("app_db");
        snap.schema = QStringLiteral("public");
        snap.driver = quesail::DatabaseKind::PostgreSQL;

        quesail::MetadataObject users;
        users.kind = QStringLiteral("table");
        users.name = QStringLiteral("users");
        quesail::MetadataColumn uId;
        uId.name = QStringLiteral("id");
        uId.type = QStringLiteral("bigint");
        users.columns.append(uId);
        snap.objects.append(users);

        quesail::MetadataObject view;
        view.kind = QStringLiteral("view");
        view.name = QStringLiteral("v_users");
        view.definition = QStringLiteral("SELECT id AS uid FROM users");
        snap.objects.append(view);

        graph.ingestMetadataSnapshot(snap);
        graph.ingestSnapshotViewLineage(snap);

        quesail::DatabaseStorageSnapshot storage;
        storage.profileId = QStringLiteral("p1");
        storage.databaseScope = QStringLiteral("app_db");
        storage.schemaScope = QStringLiteral("public");
        quesail::StorageUsageItem st;
        st.database = QStringLiteral("app_db");
        st.schema = QStringLiteral("public");
        st.name = QStringLiteral("users");
        st.totalBytes = 1024 * 1024;
        st.estimatedRows = 256;
        storage.tables.append(st);
        graph.attachStorageSnapshot(storage);

        quesail::ComplianceScanReport pii;
        pii.database = QStringLiteral("app_db");
        pii.schema = QStringLiteral("public");
        quesail::ComplianceFinding f;
        f.schema = QStringLiteral("public");
        f.table = QStringLiteral("users");
        f.column = QStringLiteral("id");
        f.kind = quesail::ComplianceFindingKind::ChinaIdCard;
        f.risk = quesail::ComplianceRiskLevel::Critical;
        f.matchedRows = 5;
        pii.findings.append(f);
        graph.attachComplianceReport(QStringLiteral("p1"), pii);

        auto pv = quesail::ui::buildMetadataObjectHoverPreview(users);
        auto primary = std::make_shared<quesail::MetadataSnapshot>(snap);
        quesail::ui::enrichMetadataObjectHoverFromSemanticGraph(pv, &graph, users, primary);
        QVERIFY(pv.body.contains(QStringLiteral("1.0 MB")));
        QVERIFY(pv.body.contains(QStringLiteral("256")));
        QVERIFY(pv.body.contains(QStringLiteral("china_id_card")));

        quesail::EntityId viewCol;
        viewCol.profileId = QStringLiteral("p1");
        viewCol.database = QStringLiteral("app_db");
        viewCol.schema = QStringLiteral("public");
        viewCol.kind = quesail::EntityKind::Column;
        viewCol.name = QStringLiteral("v_users");
        viewCol.column = QStringLiteral("uid");
        quesail::ui::DiagnosticCard::ObjectPreview colPv;
        quesail::ui::enrichHoverPreviewFromSemanticGraph(colPv, &graph, viewCol);
        QVERIFY(colPv.body.contains(QStringLiteral("public.users.id")));
    }

    void leftNavigationSidebarCollapseAndExpand() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        {
            MainWindow window(dir.path(), nullptr, nullptr, false, true);
            window.resize(1280, 820);
            window.show();
            QVERIFY(QTest::qWaitForWindowExposed(&window));
            QCoreApplication::processEvents();

            auto *wsSplit = window.findChild<QSplitter *>(QStringLiteral("workspaceSplitter"));
            QVERIFY(wsSplit != nullptr);
            auto *nav = qobject_cast<NavigationPane *>(wsSplit->widget(0));
            QVERIFY(nav != nullptr);
            auto *sidebarAct = window.findChild<QAction *>(QStringLiteral("menuConnectionResources"));
            auto *utilityNavBtn = window.findChild<QToolButton *>(QStringLiteral("utilityNavSidebarButton"));
            auto *collapseBtn = nav->findChild<QToolButton *>(QStringLiteral("collapseNavigationPanel"));
            auto *expandBtn = window.findChild<QToolButton *>(QStringLiteral("expandNavigationPanel"));
            QVERIFY(sidebarAct && utilityNavBtn && collapseBtn && expandBtn);

            // Initial state: expanded and synchronized across all entry points.
            QVERIFY(!nav->isHidden());
            QVERIFY(sidebarAct->isChecked());
            QCOMPARE(sidebarAct->shortcut(), QKeySequence(QStringLiteral("Ctrl+B")));
            QCOMPARE(utilityNavBtn->property("utilityActive").toBool(), true);
            QVERIFY(expandBtn->isHidden());

            // Resize navigation panel to a custom width, then collapse via NavigationPane button.
            const int totalW = wsSplit->width();
            wsSplit->setSizes({340, qMax(200, totalW - 340)});
            QCoreApplication::processEvents();
            QVERIFY2(qAbs(nav->width() - 340) <= 6,
                     qPrintable(QStringLiteral("Expected nav width ~340, got %1").arg(nav->width())));

            collapseBtn->click();
            QTRY_VERIFY(nav->isHidden());
            QVERIFY(!sidebarAct->isChecked());
            QCOMPARE(utilityNavBtn->property("utilityActive").toBool(), false);
            QVERIFY(!expandBtn->isHidden());

            // Expand via WorkspaceTabs corner button and verify custom width is restored.
            expandBtn->click();
            QTRY_VERIFY(!nav->isHidden());
            QVERIFY(sidebarAct->isChecked());
            QCOMPARE(utilityNavBtn->property("utilityActive").toBool(), true);
            QVERIFY(expandBtn->isHidden());
            QTRY_VERIFY2(qAbs(nav->width() - 340) <= 6,
                         qPrintable(QStringLiteral("Expected restored nav width ~340, got %1").arg(nav->width())));

            // Toggle via TopUtilityToolbar button.
            utilityNavBtn->click();
            QTRY_VERIFY(nav->isHidden());
            QVERIFY(!sidebarAct->isChecked());
            QCOMPARE(utilityNavBtn->property("utilityActive").toBool(), false);
            QVERIFY(!expandBtn->isHidden());

            utilityNavBtn->click();
            QTRY_VERIFY(!nav->isHidden());
            QVERIFY(sidebarAct->isChecked());
            QCOMPARE(utilityNavBtn->property("utilityActive").toBool(), true);
            QVERIFY(expandBtn->isHidden());

            // Toggle via CommandRegistry.
            auto *registry = window.commandRegistry();
            QVERIFY(registry && registry->contains(QStringLiteral("view.toggleNavigationSidebar")));
            QVERIFY(registry->execute(QStringLiteral("view.toggleNavigationSidebar")));
            QTRY_VERIFY(nav->isHidden());
            QVERIFY(!sidebarAct->isChecked());
            QVERIFY(!expandBtn->isHidden());

            QVERIFY(registry->execute(QStringLiteral("view.toggleNavigationSidebar")));
            QTRY_VERIFY(!nav->isHidden());
            QVERIFY(sidebarAct->isChecked());
            QVERIFY(expandBtn->isHidden());

            // Collapse before closing so session restore is verified.
            collapseBtn->click();
            QTRY_VERIFY(nav->isHidden());
            window.close();
            QCoreApplication::processEvents();
        }

        // Recreate MainWindow on the same data directory and verify collapsed state persists.
        {
            MainWindow restored(dir.path(), nullptr, nullptr, false, true);
            restored.resize(1280, 820);
            restored.show();
            QVERIFY(QTest::qWaitForWindowExposed(&restored));
            QCoreApplication::processEvents();

            auto *wsSplit = restored.findChild<QSplitter *>(QStringLiteral("workspaceSplitter"));
            QVERIFY(wsSplit != nullptr);
            auto *nav = qobject_cast<NavigationPane *>(wsSplit->widget(0));
            auto *sidebarAct = restored.findChild<QAction *>(QStringLiteral("menuConnectionResources"));
            auto *utilityNavBtn = restored.findChild<QToolButton *>(QStringLiteral("utilityNavSidebarButton"));
            auto *expandBtn = restored.findChild<QToolButton *>(QStringLiteral("expandNavigationPanel"));
            QVERIFY(nav && sidebarAct && utilityNavBtn && expandBtn);
            QTRY_VERIFY(nav->isHidden());
            QVERIFY(!sidebarAct->isChecked());
            QCOMPARE(utilityNavBtn->property("utilityActive").toBool(), false);
            QVERIFY(!expandBtn->isHidden());
        }
    }

    void globalTableAutoFitAdaptsHeaderAndContentWidths() {
        quesail::ui::installGlobalTableAutoFit(qApp);
        quesail::ui::installGlobalTableAutoFit(qApp); // idempotent

        // 1. Plain QTableWidget with zero explicit auto-fit calls adapts to headers + cell content.
        QTableWidget table(2, 3);
        const QString longHeader = QStringLiteral("超长自定义数据库表结构字段列头名称");
        const QString wideCell = QStringLiteral("https://db.internal.example.com/v1/clusters/prod-east-01/nodes/primary");
        table.setHorizontalHeaderLabels(QStringList{longHeader, QStringLiteral("ID"), QStringLiteral("内容")});
        table.setItem(0, 0, new QTableWidgetItem(QStringLiteral("a")));
        table.setItem(0, 1, new QTableWidgetItem(QStringLiteral("1")));
        table.setItem(0, 2, new QTableWidgetItem(QStringLiteral("ok")));
        table.setItem(1, 0, new QTableWidgetItem(QStringLiteral("b")));
        table.setItem(1, 1, new QTableWidgetItem(QStringLiteral("2")));
        table.setItem(1, 2, new QTableWidgetItem(wideCell));
        table.resize(900, 320);
        table.show();
        QVERIFY(QTest::qWaitForWindowExposed(&table));
        QCoreApplication::processEvents();
        QCoreApplication::processEvents();

        const QFontMetricsF headerFm(table.horizontalHeader()->font(), table.horizontalHeader());
        const int expectedCol0Min = int(std::ceil(headerFm.horizontalAdvance(longHeader))) + 20;
        QTRY_VERIFY2(table.columnWidth(0) >= expectedCol0Min,
                     qPrintable(QStringLiteral("Col 0 did not expand for long header: %1 < %2")
                                    .arg(table.columnWidth(0))
                                    .arg(expectedCol0Min)));
        QVERIFY2(table.columnWidth(1) <= 100,
                 qPrintable(QStringLiteral("Col 1 should stay compact, got %1").arg(table.columnWidth(1))));
        QVERIFY2(table.columnWidth(2) >= 200 && table.columnWidth(2) <= 380,
                 qPrintable(QStringLiteral("Col 2 out of expected bounded range: %1").arg(table.columnWidth(2))));

        // 2. Dynamically inserting a wider value expands column 1.
        const int col1Before = table.columnWidth(1);
        table.insertRow(2);
        table.setItem(2, 1, new QTableWidgetItem(QStringLiteral("ORDER-20270102-99887766")));
        QCoreApplication::processEvents();
        QTRY_VERIFY2(table.columnWidth(1) > col1Before + 20,
                     qPrintable(QStringLiteral("Col 1 did not expand after insert: %1 -> %2")
                                    .arg(col1Before)
                                    .arg(table.columnWidth(1))));

        // 3. Manual user resize is preserved across subsequent row insertions.
        table.horizontalHeader()->resizeSection(1, 145);
        QCoreApplication::processEvents();
        table.insertRow(3);
        table.setItem(3, 1, new QTableWidgetItem(QStringLiteral("MUCH-LONGER-VALUE-THAT-SHOULD-NOT-OVERRIDE-USER-WIDTH")));
        QCoreApplication::processEvents();
        QTest::qWait(20);
        QCOMPARE(table.columnWidth(1), 145);

        // 4. QTableView model replacement rebinds and auto-fits new model columns.
        QTableView view;
        QStandardItemModel modelA(1, 2);
        modelA.setHorizontalHeaderLabels(QStringList{QStringLiteral("K"), QStringLiteral("V")});
        modelA.setItem(0, 0, new QStandardItem(QStringLiteral("x")));
        modelA.setItem(0, 1, new QStandardItem(QStringLiteral("y")));
        view.setModel(&modelA);
        view.resize(700, 240);
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));
        QCoreApplication::processEvents();
        const int vCol0Before = view.columnWidth(0);

        QStandardItemModel modelB(1, 2);
        modelB.setHorizontalHeaderLabels(QStringList{QStringLiteral("非常长的替代模型列标题名称"), QStringLiteral("值")});
        modelB.setItem(0, 0, new QStandardItem(QStringLiteral("1")));
        modelB.setItem(0, 1, new QStandardItem(QStringLiteral("2")));
        view.setModel(&modelB);
        QCoreApplication::processEvents();
        QTRY_VERIFY2(view.columnWidth(0) > vCol0Before + 40,
                     qPrintable(QStringLiteral("QTableView col 0 did not auto-fit after setModel: %1 -> %2")
                                    .arg(vCol0Before)
                                    .arg(view.columnWidth(0))));

        // 5. Explicit quesailDisableAutoFit opt-out prevents modification.
        QTableWidget optedOut(1, 2);
        optedOut.setProperty("quesailDisableAutoFit", true); // autofit-allow: verify opt-out property
        optedOut.setHorizontalHeaderLabels(QStringList{longHeader, QStringLiteral("值")});
        optedOut.setItem(0, 0, new QTableWidgetItem(wideCell));
        optedOut.setColumnWidth(0, 91);
        optedOut.show();
        QVERIFY(QTest::qWaitForWindowExposed(&optedOut));
        QCoreApplication::processEvents();
        QTest::qWait(20);
        QCOMPARE(optedOut.columnWidth(0), 91);
    }

    void connectionContextMenuTogglesStartupAutoConnect() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        quesail::ConnectionProfile p;
        p.id = QStringLiteral("toggle-autoconnect-sqlite");
        p.name = QStringLiteral("Toggle AutoConnect SQLite");
        p.driver = quesail::DatabaseKind::SQLite;
        p.database = dir.filePath(QStringLiteral("toggle.db"));
        p.advanced.autoConnect = true;
        quesail::ProfileStore store(quesail::localStorePath(dir.path()));
        store.save({p});

        MainWindow window(dir.path(), nullptr, nullptr, false, false);
        auto *nav = window.findChild<NavigationPane *>();
        QVERIFY(nav != nullptr);
        auto *item = nav->connectionItem(p.id);
        QVERIFY(item != nullptr);

        QMenu menu;
        emit nav->populateContextMenu(&menu, item);
        auto *toggleAct = menu.findChild<QAction *>(QStringLiteral("contextToggleAutoConnect"));
        QVERIFY(toggleAct != nullptr);
        QCOMPARE(toggleAct->text(), QStringLiteral("取消启动时自动连接"));
        toggleAct->trigger();
        QCoreApplication::processEvents();
        QTRY_VERIFY_WITH_TIMEOUT([&] {
            const auto loaded = store.load();
            return loaded.size() == 1 && !loaded.first().advanced.autoConnect;
        }(), 3000);

        QMenu menu2;
        emit nav->populateContextMenu(&menu2, item);
        auto *toggleAct2 = menu2.findChild<QAction *>(QStringLiteral("contextToggleAutoConnect"));
        QVERIFY(toggleAct2 != nullptr);
        QCOMPARE(toggleAct2->text(), QStringLiteral("启用启动时自动连接"));
        toggleAct2->trigger();
        QCoreApplication::processEvents();
        QTRY_VERIFY_WITH_TIMEOUT([&] {
            const auto loaded = store.load();
            return loaded.size() == 1 && loaded.first().advanced.autoConnect;
        }(), 3000);
    }
};

QTEST_MAIN(Wave2DesktopUxTest)
#include "wave2_desktop_ux_test.moc"
