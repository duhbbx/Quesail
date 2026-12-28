// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "editor_live_template_session.hpp"
#include "local_history_dialog.hpp"
#include "workspace_split_controller.hpp"
#include "workspace_tabs.hpp"
#include "quesail/database.hpp"
#include "quesail/fulltext_data_search.hpp"

#include <QLabel>
#include <QPlainTextEdit>
#include <QTemporaryDir>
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
};

QTEST_MAIN(Wave2DesktopUxTest)
#include "wave2_desktop_ux_test.moc"
