// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "editor.hpp"
#include "query_messages.hpp"
#include "query_pane.hpp"
#include "quesail/local_database_create.hpp"
#include "quesail/query_service.hpp"
#include "quesail/ui_theme.hpp"
#include "theme_style.hpp"

#include <QApplication>
#include <QListView>
#include <QScopeGuard>
#include <QScrollBar>
#include <QTabBar>
#include <QTabWidget>
#include <QTemporaryDir>
#include <QTest>
#include <QTextBlock>
#include <QToolButton>

using namespace quesail;

namespace {

QueryMessageSource makeFullSource(SqlEditor &editor) {
    QueryMessageSource src;
    src.document = editor.document();
    src.revision = editor.document()->revision();
    src.start = 0;
    src.length = int(editor.toPlainText().size());
    return src;
}

int lineOfCursor(const SqlEditor &editor) {
    return editor.textCursor().blockNumber() + 1;
}

QString buildPaddedScript(QStringList &linesOut) {
    linesOut.clear();
    for (int i = 0; i < 80; ++i)
        linesOut << QStringLiteral("SELECT %1 AS col_%1;").arg(i);
    return linesOut.join(QLatin1Char('\n'));
}

} // namespace

class QueryMessagesTest final : public QObject {
    Q_OBJECT

private slots:
    void earlyStopPartialBatchAttachesLinksWithoutDuplicates() {
        SqlEditor editor;
        editor.resize(760, 220);
        editor.show();

        QStringList lines;
        for (int i = 0; i < 80; ++i) {
            if (i == 29)
                lines << QStringLiteral("-- 表说明注释");
            else
                lines << QStringLiteral("SELECT %1 AS col_%1;").arg(i);
        }
        const QString fullSql = lines.join(QLatin1Char('\n'));
        editor.setPlainText(fullSql);
        editor.moveCursor(QTextCursor::Start);

        QueryMessages messages(editor);
        messages.resize(760, 260);
        messages.show();
        const auto src = makeFullSource(editor);
        messages.beginStatementBatch(src);

        // Simulate 99-statement script stopping at statement #3
        const int pos1 = int(fullSql.indexOf(lines[10]));
        const QString stmt2WithComment = lines[29] + QLatin1Char('\n') + lines[30];
        const int pos2 = int(fullSql.indexOf(stmt2WithComment));
        const int pos3 = int(fullSql.indexOf(lines[45]));
        QVERIFY(pos1 >= 0 && pos2 >= 0 && pos3 >= 0);

        StatementExecutionProgress p1;
        p1.completed = true;
        p1.succeeded = true;
        p1.statementIndex = 1;
        p1.totalStatements = 99;
        p1.elapsedMs = 3;
        p1.rowOrAffectedCount = 1;
        p1.sqlPreview = lines[10];
        messages.recordStatementProgress(p1);

        StatementExecutionProgress p2;
        p2.completed = true;
        p2.succeeded = true;
        p2.statementIndex = 2;
        p2.totalStatements = 99;
        p2.elapsedMs = 4;
        p2.rowOrAffectedCount = 1;
        p2.sqlPreview = stmt2WithComment.simplified();
        messages.recordStatementProgress(p2);

        StatementExecutionProgress p3;
        p3.completed = true;
        p3.succeeded = false;
        p3.statementIndex = 3;
        p3.totalStatements = 99;
        p3.elapsedMs = 5;
        p3.rowOrAffectedCount = 0;
        p3.sqlPreview = lines[45];
        p3.error = QStringLiteral("syntax error near col_45");
        messages.recordStatementProgress(p3);

        QVector<QueryStatementTrace> traces{
            {0, pos1, pos1 + int(lines[10].size()), lines[10]},
            {1, pos2, pos2 + int(stmt2WithComment.size()), stmt2WithComment},
            {2, pos3, pos3 + int(lines[45].size()), lines[45]},
        };
        QueryResult r1; r1.elapsedMs = 3;
        QueryResult r2; r2.elapsedMs = 4;
        QueryResult r3; r3.elapsedMs = 5; r3.error = QStringLiteral("syntax error near col_45");
        messages.attachStatementTraces(traces, src, {r1, r2, r3}, r3, 2);

        QCOMPARE(messages.totalMessageCount(), 3);
        auto *okBtn = messages.findChild<QToolButton *>(QStringLiteral("queryMessagesFilterSuccess"));
        auto *failBtn = messages.findChild<QToolButton *>(QStringLiteral("queryMessagesFilterFailed"));
        QVERIFY(okBtn && failBtn);
        QCOMPARE(okBtn->text(), QStringLiteral("成功 (2)"));
        QCOMPARE(failBtn->text(), QStringLiteral("失败 (1)"));

        const QString plain = messages.toPlainText();
        QVERIFY(plain.contains(QStringLiteral("#1/99")));
        QVERIFY(plain.contains(QStringLiteral("#2/99")));
        QVERIFY(plain.contains(QStringLiteral("#3/99")));
        QVERIFY(!plain.contains(QStringLiteral("#1/3")));
        QVERIFY(plain.contains(QStringLiteral("第 11 行")));
        QVERIFY(plain.contains(QStringLiteral("第 30 行")));
        QVERIFY(plain.contains(QStringLiteral("第 46 行")));

        // Verify comment-leading statement trace keeps actual SQL cleanly separated on lines
        auto *list = messages.findChild<QListView *>(QStringLiteral("queryMessagesList"));
        QVERIFY(list);
        const QString row1Text = list->model()->index(1, 0).data(Qt::DisplayRole).toString();
        QVERIFY(row1Text.contains(QStringLiteral("SELECT 30 AS col_30;")));

        // Click row 0 and row 2 -> editor jumps to the right line near viewport center
        emit list->clicked(list->model()->index(0, 0));
        QApplication::processEvents();
        QCOMPARE(lineOfCursor(editor), 11);

        emit list->clicked(list->model()->index(2, 0));
        QApplication::processEvents();
        QCOMPARE(lineOfCursor(editor), 46);
        const QRect curRect = editor.cursorRect();
        const int vpCenter = editor.viewport()->height() / 2;
        QVERIFY2(qAbs(curRect.center().y() - vpCenter) <= qMax(60, editor.viewport()->height() / 3),
                 qPrintable(QStringLiteral("cursor y=%1 vpCenter=%2").arg(curRect.center().y()).arg(vpCenter)));
    }

    void liveProgressShowsLineNumberAndJumpsBeforeCompletion() {
        SqlEditor editor;
        editor.resize(760, 220);
        editor.show();

        QStringList lines;
        const QString fullSql = buildPaddedScript(lines);
        editor.setPlainText(fullSql);
        editor.moveCursor(QTextCursor::Start);

        QueryMessages messages(editor);
        messages.resize(760, 260);
        messages.show();
        const auto src = makeFullSource(editor);
        messages.beginStatementBatch(src);

        const int pos = int(fullSql.indexOf(lines[39]));
        StatementExecutionProgress p;
        p.completed = true;
        p.succeeded = true;
        p.statementIndex = 1;
        p.totalStatements = 10;
        p.elapsedMs = 2;
        p.rowOrAffectedCount = 1;
        p.sqlPreview = lines[39];
        p.begin = pos;
        p.end = pos + int(lines[39].size());
        messages.recordStatementProgress(p);

        QCOMPARE(messages.totalMessageCount(), 1);
        QVERIFY(messages.toPlainText().contains(QStringLiteral("第 40 行")));

        auto *list = messages.findChild<QListView *>(QStringLiteral("queryMessagesList"));
        QVERIFY(list);
        emit list->clicked(list->model()->index(0, 0));
        QApplication::processEvents();
        QCOMPARE(lineOfCursor(editor), 40);
    }

    void repeatedBatchesDoNotClobberPreviousRun() {
        SqlEditor editor;
        editor.resize(760, 220);
        editor.show();

        QStringList lines;
        const QString fullSql = buildPaddedScript(lines);
        editor.setPlainText(fullSql);

        QueryMessages messages(editor);
        const auto src = makeFullSource(editor);

        // Batch 1: 10-statement script stops after #1
        const int posA = int(fullSql.indexOf(lines[5]));
        messages.beginStatementBatch(src);
        StatementExecutionProgress a1;
        a1.completed = true;
        a1.succeeded = false;
        a1.statementIndex = 1;
        a1.totalStatements = 10;
        a1.elapsedMs = 1;
        a1.sqlPreview = lines[5];
        a1.begin = posA;
        a1.end = posA + int(lines[5].size());
        messages.recordStatementProgress(a1);
        QueryResult ra; ra.error = QStringLiteral("err A");
        messages.attachStatementTraces({{0, posA, posA + int(lines[5].size()), lines[5]}}, src, {ra}, ra, 0);
        messages.appendOutcome(QStringLiteral("summary A"), true, true);

        // Batch 2: 20-statement script stops after #1
        const int posB = int(fullSql.indexOf(lines[50]));
        messages.beginStatementBatch(src);
        StatementExecutionProgress b1;
        b1.completed = true;
        b1.succeeded = true;
        b1.statementIndex = 1;
        b1.totalStatements = 20;
        b1.elapsedMs = 2;
        b1.sqlPreview = lines[50];
        b1.begin = posB;
        b1.end = posB + int(lines[50].size());
        messages.recordStatementProgress(b1);
        QueryResult rb; rb.elapsedMs = 2;
        messages.attachStatementTraces({{0, posB, posB + int(lines[50].size()), lines[50]}}, src, {rb}, rb, -1);

        QCOMPARE(messages.totalMessageCount(), 3); // #1/10, summary A, #1/20
        const QString plain = messages.toPlainText();
        QVERIFY(plain.contains(QStringLiteral("#1/10")));
        QVERIFY(plain.contains(QStringLiteral("第 6 行")));
        QVERIFY(plain.contains(QStringLiteral("#1/20")));
        QVERIFY(plain.contains(QStringLiteral("第 51 行")));

        auto *list = messages.findChild<QListView *>(QStringLiteral("queryMessagesList"));
        QVERIFY(list);
        emit list->clicked(list->model()->index(0, 0));
        QApplication::processEvents();
        QCOMPARE(lineOfCursor(editor), 6);
        emit list->clicked(list->model()->index(2, 0));
        QApplication::processEvents();
        QCOMPARE(lineOfCursor(editor), 51);
    }

    void thrownExceptionFallbackPopulatesFinalError() {
        SqlEditor editor;
        editor.setPlainText(QStringLiteral("SELECT 1;\nSELECT * FROM missing_tbl;"));
        QueryMessages messages(editor);
        const auto src = makeFullSource(editor);
        messages.beginStatementBatch(src);

        StatementExecutionProgress p1;
        p1.completed = true; p1.succeeded = true; p1.statementIndex = 1; p1.totalStatements = 5;
        p1.sqlPreview = QStringLiteral("SELECT 1;");
        messages.recordStatementProgress(p1);

        StatementExecutionProgress p2;
        p2.completed = true; p2.succeeded = false; p2.statementIndex = 2; p2.totalStatements = 5;
        p2.sqlPreview = QStringLiteral("SELECT * FROM missing_tbl;");
        messages.recordStatementProgress(p2);

        const QString full = editor.toPlainText();
        const int p2Start = int(full.indexOf(QStringLiteral("SELECT * FROM missing_tbl;")));
        QueryResult finalRes;
        finalRes.error = QStringLiteral("driver threw fatal error");
        messages.attachStatementTraces(
            {
                {0, 0, 9, QStringLiteral("SELECT 1;")},
                {1, p2Start, int(full.size()), QStringLiteral("SELECT * FROM missing_tbl;")},
            },
            src, {}, finalRes, 1);

        QCOMPARE(messages.totalMessageCount(), 2);
        QVERIFY(messages.toPlainText().contains(QStringLiteral("driver threw fatal error")));
        QVERIFY(messages.toPlainText().contains(QStringLiteral("第 2 行")));
    }

    void realSqliteEarlyStopEmitsOffsetsAndLinks() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString dbPath = dir.filePath(QStringLiteral("test.db"));
        LocalDatabaseCreateOptions createOpts;
        createOpts.driver = DatabaseKind::SQLite;
        createOpts.targetPath = dbPath;
        const auto created = createLocalDatabase(createOpts, cancellation());
        QVERIFY2(created.ok, qPrintable(created.message));

        ConnectionProfile profile;
        profile.id = QStringLiteral("qm-test-sqlite");
        profile.name = QStringLiteral("Test SQLite");
        profile.driver = DatabaseKind::SQLite;
        profile.database = created.normalizedPath;

        const QString script = QStringLiteral(
            "SELECT 1 AS a;\n"
            "\n"
            "SELECT * FROM no_such_table_xyz;\n"
            "SELECT 2 AS b;\n"
            "SELECT 3 AS c;\n");

        SqlEditor editor;
        editor.resize(760, 220);
        editor.show();
        editor.setPlainText(script);
        QueryMessages messages(editor);
        messages.resize(760, 260);
        messages.show();
        const auto src = makeFullSource(editor);
        messages.beginStatementBatch(src);

        QueryService service;
        QVector<StatementExecutionProgress> progressEvents;
        QueryOutcome finalOutcome;
        bool done = false;
        connect(&service, &QueryService::statementProgress, this,
                [&](const StatementExecutionProgress &p) {
                    if (p.completed) {
                        progressEvents.append(p);
                        messages.recordStatementProgress(p);
                    }
                });
        connect(&service, &QueryService::completed, this,
                [&](const QueryOutcome &o) {
                    finalOutcome = o;
                    done = true;
                });

        QueryExecutionOptions opts;
        opts.sessionId = QStringLiteral("qm-session-1");
        opts.autoCommit = true;
        opts.continueOnError = false;
        opts.traceStatements = true;
        QVERIFY(service.run(profile, script, {100, 1024 * 1024, 65536}, opts));
        QTRY_VERIFY_WITH_TIMEOUT(done, 10000);

        QVERIFY2(progressEvents.size() == 2,
                 qPrintable(QStringLiteral("progress=%1 err=%2")
                                .arg(progressEvents.size())
                                .arg(finalOutcome.result.error)));
        QVERIFY(progressEvents[0].end > progressEvents[0].begin);
        QVERIFY(progressEvents[1].end > progressEvents[1].begin);

        messages.attachStatementTraces(finalOutcome.statementTrace, src,
                                       finalOutcome.results, finalOutcome.result,
                                       finalOutcome.failedStatement);
        QCOMPARE(messages.totalMessageCount(), 2);
        const QString plain = messages.toPlainText();
        QVERIFY(plain.contains(QStringLiteral("#1/4")));
        QVERIFY(plain.contains(QStringLiteral("#2/4")));
        QVERIFY(plain.contains(QStringLiteral("第 1 行")));
        QVERIFY(plain.contains(QStringLiteral("第 3 行")));

        auto *list = messages.findChild<QListView *>(QStringLiteral("queryMessagesList"));
        QVERIFY(list);
        emit list->clicked(list->model()->index(1, 0));
        QApplication::processEvents();
        QCOMPARE(lineOfCursor(editor), 3);
    }

    void clickingMessageDoesNotOverflowOrChurnResultTabBar() {
        ConnectionProfile profile;
        profile.id = QStringLiteral("qm-tab-sqlite");
        profile.name = QStringLiteral("Tab SQLite");
        profile.driver = DatabaseKind::SQLite;
        profile.database = QStringLiteral(":memory:");
        QueryPane pane({profile}, WorkspaceTabKind::Query);
        pane.profileId = profile.id;
        pane.database = profile.database;
        pane.updateEditorContext(profile);
        pane.resize(520, 420);
        pane.show();

        // Add enough result tabs so the tab bar is scrollable/narrower than its sizeHint.
        for (int i = 0; i < 12; ++i)
            pane.resultTabs->addTab(new QWidget(pane.resultTabs),
                                    QStringLiteral("查询结果标签 %1").arg(i + 1));
        pane.resultTabs->setCurrentWidget(pane.messages);
        QApplication::processEvents();

        auto *bar = pane.resultTabs->tabBar();
        QVERIFY(bar);
        QVERIFY(bar->usesScrollButtons());

        const QString script = QStringLiteral("SELECT 1 AS a;\nSELECT 2 AS b;\n");
        pane.editor->setPlainText(script);
        pane.messages->beginStatementBatch(makeFullSource(*pane.editor));
        QueryResult ok;
        ok.columns = {QStringLiteral("a")};
        pane.messages->attachStatementTraces(
            {{0, 0, 14, QStringLiteral("SELECT 1 AS a")}}, makeFullSource(*pane.editor), {ok}, ok, -1);

        QVector<bool> visBefore;
        visBefore.reserve(pane.resultTabs->count());
        for (int i = 0; i < pane.resultTabs->count(); ++i)
            visBefore.append(pane.resultTabs->isTabVisible(i));
        const int widthBefore = bar->width();

        auto *list = pane.messages->findChild<QListView *>(QStringLiteral("queryMessagesList"));
        QVERIFY(list && list->model()->rowCount() >= 1);
        emit list->clicked(list->model()->index(0, 0));
        QApplication::processEvents();
        QTest::qWait(50);

        QVERIFY2(bar->width() <= pane.resultTabs->width(),
                 qPrintable(QStringLiteral("bar=%1 tabs=%2").arg(bar->width()).arg(pane.resultTabs->width())));
        QCOMPARE(bar->width(), widthBefore);
        for (int i = 0; i < pane.resultTabs->count(); ++i)
            QCOMPARE(pane.resultTabs->isTabVisible(i), visBefore.at(i));
        QVERIFY(pane.editor->textCursor().hasSelection());
    }

    void queryToolbarRunButtonMatchesContextComboHeight() {
        const QString prevFamily = ui::currentUiFontFamily();
        const int prevSize = ui::currentUiFontSizePx();
        const auto restoreFont = qScopeGuard([prevFamily, prevSize] {
            ui::setActiveUiFont(prevFamily, prevSize);
            ui::applyTheme(nullptr, themeSpecById(QStringLiteral("light")));
        });

        ConnectionProfile profile;
        profile.id = QStringLiteral("qm-height-dm");
        profile.name = QStringLiteral("DM Local");
        profile.driver = DatabaseKind::Dameng;
        profile.database = QStringLiteral("DM_DEMO");

        const ThemeSpec spec = themeSpecById(QStringLiteral("light"));
        const QColor accent(spec.colors.accent);
        for (int fontSize : {13, 16}) {
            ui::setActiveUiFont(prevFamily, fontSize);
            QueryPane pane({profile}, WorkspaceTabKind::Query);
            pane.profileId = profile.id;
            pane.database = profile.database;
            pane.schema = QStringLiteral("DM_DEMO");
            pane.updateEditorContext(profile);
            ui::applyTheme(&pane, spec);
            pane.resize(1100, 500);
            pane.show();
            QApplication::processEvents();
            pane.layout()->activate();
            QApplication::processEvents();

            const int schemaH = pane.schemaContext->height();
            const QString info = QStringLiteral("font=%1px schema=%2 db=%3 conn=%4 limit=%5 run=%6 runStmt=%7 stop=%8")
                                     .arg(fontSize).arg(schemaH).arg(pane.databaseContext->height())
                                     .arg(pane.connection->height()).arg(pane.limit->height())
                                     .arg(pane.run->height()).arg(pane.runStatement->height()).arg(pane.stop->height());
            qInfo("%s", qPrintable(info));
            QVERIFY2(pane.run->height() == schemaH, qPrintable(info));
            QVERIFY2(pane.run->geometry().top() == pane.schemaContext->geometry().top(), qPrintable(info));
            QVERIFY2(pane.run->geometry().bottom() == pane.schemaContext->geometry().bottom(), qPrintable(info));
            QVERIFY2(pane.runStatement->height() == schemaH, qPrintable(info));
            QVERIFY2(pane.stop->height() == schemaH, qPrintable(info));
            QVERIFY2(pane.databaseContext->height() == schemaH, qPrintable(info));
            QVERIFY2(pane.connection->height() == schemaH, qPrintable(info));
            QVERIFY2(pane.limit->height() == schemaH, qPrintable(info));

            // Confirm solid accent border paints edge-to-edge vertically (no transparent inset).
            const QImage img = pane.run->grab().toImage();
            const int x = img.width() / 2;
            const QColor topPx = img.pixelColor(x, 0);
            const QColor bottomPx = img.pixelColor(x, img.height() - 1);
            QVERIFY2(qAbs(topPx.red() - accent.red()) <= 8 && qAbs(topPx.green() - accent.green()) <= 8 &&
                         qAbs(topPx.blue() - accent.blue()) <= 8,
                     qPrintable(QStringLiteral("topPx=%1 accent=%2").arg(topPx.name(), accent.name())));
            QVERIFY2(qAbs(bottomPx.red() - accent.red()) <= 8 && qAbs(bottomPx.green() - accent.green()) <= 8 &&
                         qAbs(bottomPx.blue() - accent.blue()) <= 8,
                     qPrintable(QStringLiteral("bottomPx=%1 accent=%2").arg(bottomPx.name(), accent.name())));
        }
    }

    void queryViewLayoutButtonsAreIconOnlyWithTooltips() {
        ConnectionProfile profile;
        profile.id = QStringLiteral("qm-view-icons");
        profile.name = QStringLiteral("View Icons");
        profile.driver = DatabaseKind::SQLite;
        profile.database = QStringLiteral(":memory:");
        QueryPane pane({profile}, WorkspaceTabKind::Query);
        pane.profileId = profile.id;
        pane.database = profile.database;
        pane.updateEditorContext(profile);
        ui::applyTheme(&pane, themeSpecById(QStringLiteral("light")));
        pane.resize(1200, 500);
        pane.show();
        QApplication::processEvents();

        struct Expected { QToolButton *btn; const char *label; };
        for (const Expected &item : {Expected{pane.resultsBelow, "结果在下方"},
                                     Expected{pane.resultsBeside, "结果在右侧"},
                                     Expected{pane.focusEditor, "专注编辑"}}) {
            QVERIFY(item.btn != nullptr);
            QCOMPARE(item.btn->toolButtonStyle(), Qt::ToolButtonIconOnly);
            QVERIFY(!item.btn->icon().isNull());
            const QString label = QString::fromUtf8(item.label);
            QCOMPARE(item.btn->toolTip(), label);
            QCOMPARE(item.btn->accessibleName(), label);
            QVERIFY2(item.btn->width() < 44,
                     qPrintable(QStringLiteral("%1 width=%2").arg(item.btn->objectName()).arg(item.btn->width())));
        }
    }
};

QTEST_MAIN(QueryMessagesTest)
#include "query_messages_test.moc"
