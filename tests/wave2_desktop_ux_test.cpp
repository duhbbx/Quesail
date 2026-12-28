// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "editor.hpp"
#include "editor_live_template_session.hpp"
#include "grid_fk_peek.hpp"
#include "local_history_dialog.hpp"
#include "result_pivot_dialog.hpp"
#include "theme_style.hpp"
#include "ui_motion.hpp"
#include "workspace_split_controller.hpp"
#include "workspace_tabs.hpp"
#include "quesail/database.hpp"
#include "quesail/fulltext_data_search.hpp"

#include <QLabel>
#include <QPlainTextEdit>
#include <QSplitter>
#include <QStandardItemModel>
#include <QTableView>
#include <QTemporaryDir>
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
};

QTEST_MAIN(Wave2DesktopUxTest)
#include "wave2_desktop_ux_test.moc"
