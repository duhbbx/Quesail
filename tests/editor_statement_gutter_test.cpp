// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "application_settings.hpp"
#include "editor.hpp"
#include "editor_indent_guides.hpp"
#include "editor_internal.hpp"
#include "editor_statement_gutter.hpp"
#include "metadata_controller.hpp"
#include "query_pane.hpp"
#include "quesail/local_database_create.hpp"
#include "quesail/metadata_cache.hpp"
#include "quesail/query_service.hpp"
#include "quesail/ui_theme.hpp"
#include "theme_style.hpp"

#include <QApplication>
#include <QCheckBox>
#include <QDateTime>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFontMetricsF>
#include <QMouseEvent>
#include <QPainter>
#include <QPushButton>
#include <QSignalSpy>
#include <QTabWidget>
#include <QTemporaryDir>
#include <QTest>
#include <QTextBlock>
#include <QTextLayout>
#include <QTimer>
#include <cmath>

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

    void indentGuidesComputeStopsAndActiveScope() {
        QTextDocument doc;
        doc.setPlainText(QStringLiteral(
            "SELECT *\n"
            "    FROM (\n"
            "        SELECT a\n"
            "\n"
            "        FROM t\n"
            "    ) sub\n"));

        QVERIFY(computeLineIndentGuideStops(&doc, 0, 4).isEmpty());
        QCOMPARE(computeLineIndentGuideStops(&doc, 1, 4), (QVector<int>{0}));
        QCOMPARE(computeLineIndentGuideStops(&doc, 2, 4), (QVector<int>{0, 4}));
        QCOMPARE(computeLineIndentGuideStops(&doc, 3, 4), (QVector<int>{0, 4}));
        QCOMPARE(computeLineIndentGuideStops(&doc, 4, 4), (QVector<int>{0, 4}));
        QCOMPARE(computeLineIndentGuideStops(&doc, 5, 4), (QVector<int>{0}));

        // Inside inner block (lines 2, 3 blank, 4) -> active guide at col 4 spanning blocks 2..4.
        const ActiveIndentGuideRange inner{4, 2, 4};
        QCOMPARE(computeActiveIndentGuideRange(&doc, 2, 4), inner);
        QCOMPARE(computeActiveIndentGuideRange(&doc, 3, 4), inner);
        QCOMPARE(computeActiveIndentGuideRange(&doc, 4, 4), inner);

        // Header line 0 opens outer block -> active guide at col 0 spanning blocks 1..5.
        const ActiveIndentGuideRange outer{0, 1, 5};
        QCOMPARE(computeActiveIndentGuideRange(&doc, 0, 4), outer);
        QCOMPARE(computeActiveIndentGuideRange(&doc, 5, 4), outer);

        // VS Code 2-space indent geometry + tab equivalence.
        QTextDocument doc2;
        doc2.setPlainText(QStringLiteral(
            "ExprId\n"
            "  for\n"
            "    if\n"
            "      throw\n"
            "\t\t\tret\n"));
        QCOMPARE(computeLineIndentGuideStops(&doc2, 1, 2), (QVector<int>{0}));
        QCOMPARE(computeLineIndentGuideStops(&doc2, 2, 2), (QVector<int>{0, 2}));
        QCOMPARE(computeLineIndentGuideStops(&doc2, 3, 2), (QVector<int>{0, 2, 4}));
        QCOMPARE(computeLineIndentGuideStops(&doc2, 4, 2), (QVector<int>{0, 2, 4}));
        QCOMPARE(computeActiveIndentGuideRange(&doc2, 3, 2), (ActiveIndentGuideRange{4, 3, 4}));
    }

    void indentGuidesRenderAndToggleAcrossThemes() {
        auto colorDist = [](const QColor &a, const QColor &b) {
            return std::abs(a.red() - b.red()) + std::abs(a.green() - b.green()) +
                   std::abs(a.blue() - b.blue());
        };
        auto maxColContrast = [&](const QImage &img, qreal logicalX, qreal logicalY, const QColor &bg) {
            const qreal dpr = img.devicePixelRatio();
            const int py = qBound(0, int(std::floor(logicalY * dpr)), img.height() - 1);
            const int pxCenter = int(std::floor(logicalX * dpr));
            int best = 0;
            for (int dx = -1; dx <= 1; ++dx) {
                const int px = qBound(0, pxCenter + dx, img.width() - 1);
                best = qMax(best, colorDist(img.pixelColor(px, py), bg));
            }
            return best;
        };

        const QString prevTheme = ui::currentThemeId();
        SqlEditor editor;
        editor.resize(420, 260);
        editor.show();
        editor.setDiagnosticContext(DatabaseKind::PostgreSQL, QStringLiteral("app"), QStringLiteral("public"));
        editor.setPlainText(QStringLiteral(
            "SELECT *\n"
            "    FROM (\n"
            "        SELECT a\n"
            "\n"
            "        FROM t\n"
            "    ) sub;\n"));
        ApplicationSettings settings;
        settings.editorIndentWidth = 4;
        settings.showIndentGuides = true;
        settings.showBracketPairGuides = false;
        settings.highlightCurrentStatement = false;
        editor.applyPreferences(settings);
        QVERIFY(editor.indentGuidesEnabled());

        const qreal spaceWidth = QFontMetricsF(editor.font()).horizontalAdvance(QLatin1Char(' '));
        for (const QString &themeId : {QStringLiteral("light"), QStringLiteral("dark")}) {
            const ThemeSpec spec = themeSpecById(themeId);
            ui::setCurrentThemeId(themeId);
            ui::applyTheme(&editor, spec);
            editor.refreshGutterTheme();
            const QColor bg(spec.editor.background);

            // Caret on inner line 2 -> col 4 is active, col 0 is inactive. Sample on line 4 (no current-line bg).
            const QTextBlock innerBlk = editor.document()->findBlockByNumber(2);
            const QTextBlock sampleBlk = editor.document()->findBlockByNumber(4);
            QTextCursor c = editor.textCursor();
            c.setPosition(innerBlk.position());
            editor.setTextCursor(c);
            editor.setIndentGuidesEnabled(true);
            QApplication::processEvents();
            const QRect lineRect = editor.cursorRect(QTextCursor(sampleBlk));
            const qreal originX = lineRect.left();
            const qreal sampleY = lineRect.top() + lineRect.height() / 2.0;
            const qreal x0 = originX;
            const qreal x4 = originX + 4.0 * spaceWidth;

            const QImage imgInner = editor.viewport()->grab().toImage();
            const int innerCol0 = maxColContrast(imgInner, x0, sampleY, bg);
            const int innerCol4 = maxColContrast(imgInner, x4, sampleY, bg);
            QVERIFY2(innerCol0 > 0, qPrintable(QStringLiteral("%1: col 0 guide missing").arg(themeId)));
            QVERIFY2(innerCol4 > innerCol0,
                     qPrintable(QStringLiteral("%1: expected inner col4(%2) > col0(%3)")
                                    .arg(themeId).arg(innerCol4).arg(innerCol0)));

            // Move caret to outer header line 0 -> active guide shifts to col 0.
            c.setPosition(0);
            editor.setTextCursor(c);
            QApplication::processEvents();
            const QImage imgOuter = editor.viewport()->grab().toImage();
            const int outerCol0 = maxColContrast(imgOuter, x0, sampleY, bg);
            const int outerCol4 = maxColContrast(imgOuter, x4, sampleY, bg);
            QVERIFY2(outerCol0 > outerCol4,
                     qPrintable(QStringLiteral("%1: expected outer col0(%2) > col4(%3)")
                                    .arg(themeId).arg(outerCol0).arg(outerCol4)));

            // Disable indent guides -> both guide columns disappear.
            editor.setIndentGuidesEnabled(false);
            QApplication::processEvents();
            const QImage imgOff = editor.viewport()->grab().toImage();
            QCOMPARE(maxColContrast(imgOff, x0, sampleY, bg), 0);
            QCOMPARE(maxColContrast(imgOff, x4, sampleY, bg), 0);
        }

        ui::setCurrentThemeId(prevTheme);
        ui::applyTheme(&editor, themeSpecById(prevTheme));
    }

    void indentGuidesPreferenceDefaultAndToggle() {
        const ApplicationSettings defaults;
        QVERIFY(defaults.showIndentGuides);

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString dbPath = dir.filePath(QStringLiteral("prefs-indent.db"));
        saveApplicationSettings(dbPath, defaults);
        QVERIFY(loadApplicationSettings(dbPath).showIndentGuides);

        ApplicationSettings off = defaults;
        off.showIndentGuides = false;
        saveApplicationSettings(dbPath, off);
        QVERIFY(!loadApplicationSettings(dbPath).showIndentGuides);

        SqlEditor editor;
        editor.applyPreferences(off);
        QVERIFY(!editor.indentGuidesEnabled());
        editor.applyPreferences(defaults);
        QVERIFY(editor.indentGuidesEnabled());

        saveApplicationSettings(dbPath, defaults);
        bool foundCheckbox = false;
        bool wasChecked = false;
        QTimer::singleShot(0, [&] {
            auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            if (!dialog)
                return;
            if (auto *chk = dialog->findChild<QCheckBox *>(QStringLiteral("settingsEditorIndentGuides"))) {
                foundCheckbox = true;
                wasChecked = chk->isChecked();
                chk->setChecked(false);
            }
            if (auto *box = dialog->findChild<QDialogButtonBox *>())
                box->button(QDialogButtonBox::Save)->click();
        });
        QVERIFY(editApplicationSettings(nullptr, dbPath, sql::compiler::Dialect::PostgreSQL,
                                        QStringLiteral("SELECT 1;"), 1));
        QVERIFY(foundCheckbox);
        QVERIFY(wasChecked);
        QVERIFY(!loadApplicationSettings(dbPath).showIndentGuides);
    }

    void multiLineDiagnosticClampsVisualRangeAndAlignsGutterDotsRight() {
        QTextDocument doc;
        const QString query = QStringLiteral(
            "SELECT\n"
            "    \"id\",\n"
            "    \"created_at\",\n"
            "    \"email\",\n"
            "    \"name\"\n"
            "FROM \"quesail_demo\".\"users\";");
        doc.setPlainText(query);

        // Single-line span is preserved verbatim.
        const auto single = diagnosticVisualRange(&doc, 0, 6);
        QCOMPARE(single.first, 0);
        QCOMPARE(single.second, 6);

        // Multi-line span clamps to first non-whitespace line ("SELECT").
        const auto clamped = diagnosticVisualRange(&doc, 0, int(query.size()));
        QCOMPARE(clamped.first, 0);
        QCOMPARE(clamped.second, 6);
        QCOMPARE(query.mid(clamped.first, clamped.second - clamped.first), QStringLiteral("SELECT"));

        // Leading blank lines and indentation are skipped.
        QTextDocument padded;
        padded.setPlainText(QStringLiteral("\n  \n  SELECT\n    a\nFROM t;"));
        const auto paddedVis = diagnosticVisualRange(&padded, 0, padded.characterCount() - 1);
        const QString paddedText = padded.toPlainText();
        QCOMPARE(paddedText.mid(paddedVis.first, paddedVis.second - paddedVis.first),
                 QStringLiteral("SELECT"));

        // Verify ExtraSelection background highlight stays on the anchor line.
        SqlEditor editor;
        editor.resize(760, 320);
        editor.show();
        editor.setStatementGutterEnabled(true);
        editor.setDiagnosticContext(DatabaseKind::PostgreSQL, QStringLiteral("app"), QStringLiteral("public"));
        editor.setPlainText(query);
        editor.refreshStatementGutterNow();

        const SqlEditorDiagnostic multiDiag{
            0, int(query.size()), QStringLiteral("multi-line warning"),
            false, false, true, false, sql::compiler::DiagnosticSeverity::Warning
        };
        // Trigger paint path via direct ExtraSelection check and deterministic gutter paint.
        EditorStatementGutter gutterPainter(editor);
        gutterPainter.setEnabled(true);
        gutterPainter.refreshNow();
        const ThemeSpec spec = themeSpecById(QStringLiteral("light"));
        ui::setCurrentThemeId(QStringLiteral("light"));
        const QColor bg(spec.editor.gutterBg);
        const QColor warnColor(spec.editor.gutterWarningMarker);
        const int rowH = qMax(20, editor.fontMetrics().height());

        QImage img(40, rowH, QImage::Format_ARGB32_Premultiplied);
        img.fill(bg);
        {
            QPainter p(&img);
            // Line 1 (no play anchor): diagnostic dot must still be in the right column (x = 25).
            gutterPainter.paint(p, editor.document()->findBlockByNumber(1), 0, false, true, false, false, false);
        }
        const int cy = editor.fontMetrics().height() / 2;
        const auto dist = [](const QColor &a, const QColor &b) {
            return std::abs(a.red() - b.red()) + std::abs(a.green() - b.green()) + std::abs(a.blue() - b.blue());
        };
        int rightColContrast = 0;
        for (int y = qMax(0, cy - 3); y <= qMin(img.height() - 1, cy + 3); ++y) {
            for (int x = 22; x <= 28; ++x)
                rightColContrast = qMax(rightColContrast, dist(img.pixelColor(x, y), bg));
        }
        int leftColContrast = 0;
        for (int y = qMax(0, cy - 3); y <= qMin(img.height() - 1, cy + 3); ++y) {
            for (int x = 8; x <= 14; ++x)
                leftColContrast = qMax(leftColContrast, dist(img.pixelColor(x, y), bg));
        }
        QVERIFY2(rightColContrast >= dist(warnColor, bg) / 2,
                 "Diagnostic dot on non-anchor line must be drawn in the right column");
        QCOMPARE(leftColContrast, 0);

        // Verify ExtraSelection clamping on a multi-line diagnostic in SqlEditor.
        QCOMPARE(multiDiag.begin, 0);
        const auto selVis = diagnosticVisualRange(editor.document(), multiDiag.begin, multiDiag.end);
        QCOMPARE(editor.document()->findBlock(selVis.first).blockNumber(), 0);
        QCOMPARE(editor.document()->findBlock(selVis.second - 1).blockNumber(), 0);
    }

    void classifyEditorMetadataSnapshotMatrix() {
        auto makeSnapshot = [](const QString &database, const QString &schema,
                               bool caseSensitive = true, const QString &objectSchema = QString()) {
            MetadataSnapshot snap;
            snap.database = database;
            snap.schema = schema;
            snap.caseSensitive = caseSensitive;
            if (!objectSchema.isEmpty()) {
                MetadataObject table;
                table.kind = QStringLiteral("table");
                table.name = QStringLiteral("orders");
                table.schema = objectSchema;
                snap.objects.append(table);
            }
            return snap;
        };

        // 1. Uninitialized context (empty database & schema) -> Exact.
        QCOMPARE(classifyEditorMetadataSnapshot(
                     makeSnapshot(QStringLiteral("app"), QStringLiteral("public")),
                     DatabaseKind::PostgreSQL, QString(), QString()),
                 EditorSnapshotMatch::Exact);

        // 2. Non-schema engines (MySQL/MariaDB/SQLite): empty snapshot.schema with schema == database -> Exact.
        for (const auto kind : {DatabaseKind::MySQL, DatabaseKind::MariaDB, DatabaseKind::SQLite}) {
            QCOMPARE(classifyEditorMetadataSnapshot(
                         makeSnapshot(QStringLiteral("app"), QString()),
                         kind, QStringLiteral("app"), QStringLiteral("app")),
                     EditorSnapshotMatch::Exact);
        }

        // 3. Schema-aware engines (PostgreSQL/Oracle/Dameng).
        for (const auto kind : {DatabaseKind::PostgreSQL, DatabaseKind::Oracle, DatabaseKind::Dameng}) {
            // Exact database + schema.
            QCOMPARE(classifyEditorMetadataSnapshot(
                         makeSnapshot(QStringLiteral("app"), QStringLiteral("public")),
                         kind, QStringLiteral("app"), QStringLiteral("public")),
                     EditorSnapshotMatch::Exact);
            // Same database, empty snapshot.schema covering requested schema.
            QCOMPARE(classifyEditorMetadataSnapshot(
                         makeSnapshot(QStringLiteral("app"), QString(), true, QStringLiteral("public")),
                         kind, QStringLiteral("app"), QStringLiteral("public")),
                     EditorSnapshotMatch::CompletionOnlyFallback);
            // Same database, different schema -> Reject.
            QCOMPARE(classifyEditorMetadataSnapshot(
                         makeSnapshot(QStringLiteral("app"), QStringLiteral("public")),
                         kind, QStringLiteral("app"), QStringLiteral("analytics")),
                     EditorSnapshotMatch::Reject);
            // Case-insensitive database match -> CompletionOnlyFallback.
            QCOMPARE(classifyEditorMetadataSnapshot(
                         makeSnapshot(QStringLiteral("APP"), QStringLiteral("public"), false),
                         kind, QStringLiteral("app"), QStringLiteral("public")),
                     EditorSnapshotMatch::CompletionOnlyFallback);
        }

        // 4. Different database -> Reject.
        QCOMPARE(classifyEditorMetadataSnapshot(
                     makeSnapshot(QStringLiteral("other_db"), QStringLiteral("public")),
                     DatabaseKind::PostgreSQL, QStringLiteral("app"), QStringLiteral("public")),
                 EditorSnapshotMatch::Reject);
    }
};

QTEST_MAIN(EditorStatementGutterTest)
#include "editor_statement_gutter_test.moc"
