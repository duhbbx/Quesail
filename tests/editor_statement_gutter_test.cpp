// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "editor.hpp"
#include "metadata_controller.hpp"
#include "query_pane.hpp"
#include "quesail/local_database_create.hpp"
#include "quesail/metadata_cache.hpp"
#include "quesail/query_service.hpp"
#include "quesail/ui_theme.hpp"
#include "theme_style.hpp"

#include <QApplication>
#include <QDateTime>
#include <QMouseEvent>
#include <QSignalSpy>
#include <QTabWidget>
#include <QTemporaryDir>
#include <QTest>
#include <QTextBlock>

using namespace quesail;

namespace {

int gutterLineCenterY(SqlEditor &editor, int line0) {
    const QTextBlock blk = editor.document()->findBlockByNumber(line0);
    if (!blk.isValid())
        return -1;
    const QRect r = editor.cursorRect(QTextCursor(blk));
    return r.top() + editor.fontMetrics().height() / 2;
}

QWidget *findGutter(SqlEditor &editor) {
    return editor.findChild<QWidget *>(QStringLiteral("sqlLineNumbers"));
}

} // namespace

class EditorStatementGutterTest final : public QObject {
    Q_OBJECT

private slots:
    void topLevelStatementAnchorsSkipCommentsAndPackageInnerBlocks() {
        SqlEditor editor;
        editor.resize(760, 400);
        editor.show();
        editor.setStatementGutterEnabled(true);

        // Oracle package spec + package body + standalone SELECT
        editor.setDiagnosticContext(DatabaseKind::Oracle, QStringLiteral("ORCL"), QStringLiteral("APP"));
        const QString oracleScript = QStringLiteral(
            "-- 前置注释\n"
            "/* 块注释\n"
            "   多行 */\n"
            "CREATE OR REPLACE PACKAGE pkg_order_b IS\n"
            "  c_vip CONSTANT NUMBER := 1;\n"
            "  PROCEDURE p_update(\n"
            "    p_order_id NUMBER,\n"
            "    p_status VARCHAR2\n"
            "  );\n"
            "  FUNCTION f_calc(p_id NUMBER) RETURN NUMBER;\n"
            "END pkg_order_b;\n"
            "/\n"
            "CREATE OR REPLACE PACKAGE BODY pkg_order_b IS\n"
            "  FUNCTION f_ok(p_old VARCHAR2, p_new VARCHAR2) RETURN BOOLEAN IS\n"
            "  BEGIN\n"
            "    IF p_old = 'A' THEN\n"
            "      RETURN TRUE;\n"
            "    ELSIF p_old = 'B' THEN\n"
            "      RETURN FALSE;\n"
            "    ELSE\n"
            "      RETURN TRUE;\n"
            "    END IF;\n"
            "  END f_ok;\n"
            "END pkg_order_b;\n"
            "/\n"
            "SELECT 1 FROM dual;\n");
        editor.setPlainText(oracleScript);
        editor.refreshStatementGutterNow();

        const auto oraLines = editor.statementGutterAnchorLines();
        // Lines (0-based): 3 = CREATE OR REPLACE PACKAGE, 12 = CREATE OR REPLACE PACKAGE BODY, 25 = SELECT 1
        QCOMPARE(oraLines, (QVector<int>{3, 12, 25}));

        // PostgreSQL $$ function + standalone SELECT
        editor.setDiagnosticContext(DatabaseKind::PostgreSQL, QStringLiteral("appdb"), QStringLiteral("public"));
        const QString pgScript = QStringLiteral(
            "-- 函数说明\n"
            "CREATE OR REPLACE FUNCTION public.fn_calc(p_id BIGINT)\n"
            "RETURNS NUMERIC\n"
            "LANGUAGE plpgsql\n"
            "AS $$\n"
            "BEGIN\n"
            "  IF p_id > 0 THEN\n"
            "    RETURN 1;\n"
            "  ELSE\n"
            "    RETURN 0;\n"
            "  END IF;\n"
            "END;\n"
            "$$;\n"
            "\n"
            "-- 查询\n"
            "SELECT 1;\n");
        editor.setPlainText(pgScript);
        editor.refreshStatementGutterNow();
        QCOMPARE(editor.statementGutterAnchorLines(), (QVector<int>{1, 15}));
    }

    void clickPlayEmitsStatementOffsetAndRespectsModes() {
        SqlEditor editor;
        editor.resize(760, 320);
        editor.show();
        editor.setStatementGutterEnabled(true);
        editor.setDiagnosticContext(DatabaseKind::SQLite, QStringLiteral("main"), {});
        const QString sql = QStringLiteral("SELECT 1;\n\nSELECT 2;\n");
        editor.setPlainText(sql);
        editor.refreshStatementGutterNow();
        QCOMPARE(editor.statementGutterAnchorLines(), (QVector<int>{0, 2}));

        auto *gutter = findGutter(editor);
        QVERIFY(gutter != nullptr);
        QSignalSpy runSpy(&editor, &SqlEditor::statementRunRequested);

        const int yLine2 = gutterLineCenterY(editor, 2);
        QVERIFY(yLine2 >= 0);
        QTest::mouseClick(gutter, Qt::LeftButton, Qt::NoModifier, QPoint(11, yLine2));
        QCOMPARE(runSpy.size(), 1);
        const int emittedOffset = runSpy.at(0).at(0).toInt();
        const int stmt2Start = int(sql.indexOf(QStringLiteral("SELECT 2;")));
        QCOMPARE(emittedOffset, stmt2Start);

        // Debug gutter disables statement gutter
        editor.setDebugGutterEnabled(true);
        QCOMPARE(editor.statementGutterAnchorCount(), 0);
        runSpy.clear();
        QTest::mouseClick(gutter, Qt::LeftButton, Qt::NoModifier, QPoint(11, yLine2));
        QCOMPARE(runSpy.size(), 0);
        editor.setDebugGutterEnabled(false);
        editor.refreshStatementGutterNow();
        QCOMPARE(editor.statementGutterAnchorCount(), 2);

        // JSON context disables statement gutter
        editor.setDiagnosticContext(DatabaseKind::MongoDb, QStringLiteral("test"), {});
        editor.refreshStatementGutterNow();
        QCOMPARE(editor.statementGutterAnchorCount(), 0);
    }

    void executionErrorIconTracksLineShiftsClearsOnEditAndRealSqliteRun() {
        SqlEditor editor;
        editor.resize(760, 320);
        editor.show();
        editor.setStatementGutterEnabled(true);
        editor.setDiagnosticContext(DatabaseKind::SQLite, QStringLiteral("main"), {});

        const QString script = QStringLiteral(
            "SELECT 1 AS a;\n"
            "-- 失败语句前的注释\n"
            "SELECT * FROM no_such_tbl_gutter;\n"
            "SELECT 2 AS b;\n");
        editor.setPlainText(script);
        editor.refreshStatementGutterNow();
        QCOMPARE(editor.statementGutterAnchorLines(), (QVector<int>{0, 2, 3}));

        // Set error on line 2
        editor.setStatementExecutionError(2, QStringLiteral("no such table: no_such_tbl_gutter"));
        QVERIFY(editor.statementExecutionErrorAtLine(2).contains(QStringLiteral("no_such_tbl_gutter")));

        // Check tooltip on error badge and play icon
        auto *gutter = findGutter(editor);
        QVERIFY(gutter != nullptr);
        QHelpEvent tipErr(QEvent::ToolTip, QPoint(25, gutterLineCenterY(editor, 2)), QPoint(100, 100));
        QApplication::sendEvent(gutter, &tipErr);
        // Also verify via real QueryService run
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        LocalDatabaseCreateOptions createOpts;
        createOpts.driver = DatabaseKind::SQLite;
        createOpts.targetPath = dir.filePath(QStringLiteral("gutter.db"));
        const auto created = createLocalDatabase(createOpts, cancellation());
        QVERIFY2(created.ok, qPrintable(created.message));

        // Insert a blank line at top -> error shifts from line 2 to line 3
        QTextCursor c(editor.document());
        c.setPosition(0);
        c.insertText(QStringLiteral("\n"));
        QVERIFY(editor.statementExecutionErrorAtLine(2).isEmpty());
        QVERIFY(editor.statementExecutionErrorAtLine(3).contains(QStringLiteral("no_such_tbl_gutter")));

        // Edit the failed line -> error clears automatically
        const QTextBlock errBlk = editor.document()->findBlockByNumber(3);
        c.setPosition(errBlk.position());
        c.insertText(QStringLiteral("-- "));
        QVERIFY(editor.statementExecutionErrorAtLine(3).isEmpty());

        // Real SQLite early-stop run maps statement error onto executable SQL line (skipping leading comment)
        editor.setPlainText(script);
        editor.refreshStatementGutterNow();
        ConnectionProfile profile;
        profile.id = QStringLiteral("gutter-test-sqlite");
        profile.name = QStringLiteral("Gutter SQLite");
        profile.driver = DatabaseKind::SQLite;
        profile.database = created.normalizedPath;

        QueryService service;
        QueryOutcome outcome;
        bool done = false;
        connect(&service, &QueryService::completed, this, [&](const QueryOutcome &o) {
            outcome = o;
            done = true;
        });
        QueryExecutionOptions opts;
        opts.sessionId = QStringLiteral("gutter-session-1");
        opts.autoCommit = true;
        opts.continueOnError = false;
        opts.traceStatements = true;
        QVERIFY(service.run(profile, script, {100, 1024 * 1024, 65536}, opts));
        QTRY_VERIFY_WITH_TIMEOUT(done, 10000);
        QVERIFY(outcome.failedStatement == 1 && outcome.statementTrace.size() >= 2);
        const auto &badTrace = outcome.statementTrace.at(1);
        const int anchorLine = editor.resolveStatementAnchorLine(badTrace.begin, badTrace.end);
        QCOMPARE(anchorLine, 2); // Executable SELECT line, NOT the -- comment line 1!
        editor.setStatementExecutionError(anchorLine, outcome.result.error);
        QVERIFY(!editor.statementExecutionErrorAtLine(2).isEmpty());
    }

    void rendersAcrossAllFourThemes() {
        SqlEditor editor;
        editor.resize(760, 260);
        editor.show();
        editor.setStatementGutterEnabled(true);
        editor.setDiagnosticContext(DatabaseKind::PostgreSQL, QStringLiteral("app"), QStringLiteral("public"));
        editor.setPlainText(QStringLiteral("SELECT 1;\nSELECT * FROM bad_tbl;\n"));
        editor.refreshStatementGutterNow();
        editor.setStatementExecutionError(1, QStringLiteral("relation \"bad_tbl\" does not exist"));

        auto *gutter = findGutter(editor);
        QVERIFY(gutter != nullptr);
        for (const QString &themeId : {QStringLiteral("light"), QStringLiteral("dark"),
                                       QStringLiteral("light-yellow"), QStringLiteral("light-green")}) {
            const ThemeSpec spec = themeSpecById(themeId);
            ui::setCurrentThemeId(themeId);
            ui::applyTheme(&editor, spec);
            editor.refreshGutterTheme();
            const QPixmap px = gutter->grab();
            QVERIFY(!px.isNull());
        }
        ui::setCurrentThemeId(QStringLiteral("light"));
        ui::applyTheme(&editor, themeSpecById(QStringLiteral("light")));
    }

    void metadataSyncStateUpdatesStatusWithoutReanalyzing() {
        SqlEditor editor;
        editor.resize(760, 220);
        editor.show();
        editor.setDiagnosticContext(DatabaseKind::PostgreSQL, QStringLiteral("app"), QStringLiteral("public"));
        editor.setPlainText(QStringLiteral("SELECT 1;\n"));
        QSignalSpy spy(&editor, &SqlEditor::diagnosticStatusChanged);
        QTRY_VERIFY_WITH_TIMEOUT(
            spy.count() > 0 && !spy.last().first().toString().contains(QStringLiteral("等待检查")),
            5000);
        const QString baseStatus = spy.last().first().toString();
        spy.clear();

        editor.setMetadataSyncState(QStringLiteral("正在后台校验对象"));
        QCOMPARE(spy.count(), 1);
        const QString syncing = spy.first().first().toString();
        QVERIFY(syncing.contains(baseStatus));
        QVERIFY(syncing.contains(QStringLiteral("正在后台校验对象")));
        QVERIFY(!syncing.contains(QStringLiteral("等待检查")));

        editor.setMetadataSyncState({});
        QCOMPARE(spy.count(), 2);
        QCOMPARE(spy.last().first().toString(), baseStatus);
    }

    void metadataControllerPreservesSnapshotWhileExecuting() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        LocalDatabaseCreateOptions createOpts;
        createOpts.driver = DatabaseKind::SQLite;
        createOpts.targetPath = dir.filePath(QStringLiteral("meta-exec.db"));
        const auto created = createLocalDatabase(createOpts, cancellation());
        QVERIFY2(created.ok, qPrintable(created.message));

        ConnectionProfile profile;
        profile.id = QStringLiteral("meta-exec-sqlite");
        profile.name = QStringLiteral("Meta Exec SQLite");
        profile.driver = DatabaseKind::SQLite;
        profile.database = created.normalizedPath;
        QVector<ConnectionProfile> profiles{profile};

        const QString cachePath = dir.filePath(QStringLiteral("meta-cache.db"));
        {
            MetadataStore store(cachePath);
            MetadataSnapshot snap;
            snap.key = metadataKey(profile, profile.database, {});
            snap.profileId = profile.id;
            snap.identity = metadataIdentity(profile);
            snap.database = profile.database;
            snap.driver = profile.driver;
            snap.verified = true;
            snap.tablesComplete = true;
            snap.columnsComplete = true;
            snap.refreshedMs = QDateTime::currentMSecsSinceEpoch();
            store.replace(snap);
        }

        QueryService service;
        QTabWidget tabs;
        MetadataController controller(service, tabs, profiles, cachePath, false);
        auto *pane = new QueryPane(profiles, WorkspaceTabKind::Query);
        pane->profileId = profile.id;
        pane->database = profile.database;
        tabs.addTab(pane, QStringLiteral("Query"));
        controller.updateContext(*pane);
        QTRY_VERIFY_WITH_TIMEOUT(pane->editor->compilerMetadataSnapshot() != nullptr, 5000);
        const auto originalSnap = pane->editor->compilerMetadataSnapshot();

        // Executing a statement with no open transaction must keep the cached snapshot.
        pane->executing = true;
        pane->transactionState = TransactionState::Idle;
        controller.updateContext(*pane);
        QCOMPARE(pane->editor->compilerMetadataSnapshot(), originalSnap);

        // An actually active transaction must still isolate/clear the snapshot.
        pane->executing = false;
        pane->transactionState = TransactionState::Active;
        controller.updateContext(*pane);
        QVERIFY(!pane->editor->compilerMetadataSnapshot());

        // Returning to idle restores the snapshot.
        pane->transactionState = TransactionState::Idle;
        controller.updateContext(*pane);
        QCOMPARE(pane->editor->compilerMetadataSnapshot(), originalSnap);
    }
};

QTEST_MAIN(EditorStatementGutterTest)
#include "editor_statement_gutter_test.moc"
