// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "chrome_buttons.hpp"
#include "editor.hpp"
#include "message_dialog.hpp"
#include "query_messages.hpp"
#include "query_pane.hpp"
#include "single_line_status_label.hpp"
#include "task_center.hpp"
#include "task_toast_overlay.hpp"
#include "quesail/background_tasks.hpp"
#include "quesail/local_database_create.hpp"
#include "quesail/query_service.hpp"
#include "quesail/ui_theme.hpp"
#include "theme_style.hpp"

#include <QApplication>
#include <QHBoxLayout>
#include <QLabel>
#include <QListView>
#include <QMainWindow>
#include <QStatusBar>
#include <QScopeGuard>
#include <QScrollArea>
#include <QScrollBar>
#include <QStyleOptionViewItem>
#include <QTabBar>
#include <QTabWidget>
#include <QTemporaryDir>
#include <QTest>
#include <QTextBlock>
#include <QToolButton>
#include <QTreeWidget>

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
        ok.columns = QStringList{QStringLiteral("a")};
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

    void queryToolbarEnvironmentBadgeAppearsLeftOfConnection() {
        ConnectionProfile profile;
        profile.id = QStringLiteral("qm-env-badge-left");
        profile.name = QStringLiteral("Prod MySQL");
        profile.driver = DatabaseKind::MySQL;
        profile.database = QStringLiteral("app_db");
        profile.environment = ConnectionEnvironment::Production;

        QueryPane pane({profile}, WorkspaceTabKind::Query);
        pane.profileId = profile.id;
        pane.database = profile.database;
        pane.updateEditorContext(profile);
        pane.resize(1100, 500);
        pane.show();
        QApplication::processEvents();
        pane.layout()->activate();
        QApplication::processEvents();

        auto *toolbar = pane.findChild<QWidget *>(QStringLiteral("queryToolbar"));
        QVERIFY(toolbar != nullptr);
        auto *tools = qobject_cast<QHBoxLayout *>(toolbar->layout());
        QVERIFY(tools != nullptr);
        auto *badge = pane.findChild<QLabel *>(QStringLiteral("queryEnvironmentBadge"));
        QVERIFY(badge != nullptr);
        QVERIFY(badge->isVisible());

        const int badgeIdx = tools->indexOf(badge);
        const int connIdx = tools->indexOf(pane.connection);
        const int dbIdx = tools->indexOf(pane.databaseContext);
        const int schemaIdx = tools->indexOf(pane.schemaContext);
        QVERIFY(badgeIdx >= 0);
        QVERIFY(badgeIdx < connIdx);
        QVERIFY(connIdx < dbIdx);
        QVERIFY(dbIdx < schemaIdx);
        QVERIFY2(badge->geometry().right() < pane.connection->geometry().left(),
                 qPrintable(QStringLiteral("badge=%1 conn=%2")
                                .arg(badge->geometry().right())
                                .arg(pane.connection->geometry().left())));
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

    void navigationTreeHasCompactArrowIconLabelSpacing() {
        if (!dynamic_cast<ui::ChromeStyle *>(QApplication::style()))
            QApplication::setStyle(new ui::ChromeStyle);
        struct CompactNavDelegate final : ui::EnlargedItemIconDelegate {
            using EnlargedItemIconDelegate::EnlargedItemIconDelegate;
            int targetGap = -1;
            QRect artworkRect(const QRect &decoration) const override { return decoration; }
            int targetIconTextGap() const override { return targetGap; }
        };

        QPixmap pm(16, 16);
        pm.fill(QColor(0, 0, 255));
        const QIcon icon(pm);

        QTreeWidget navTree;
        navTree.setObjectName(QStringLiteral("connectionTree"));
        navTree.setHeaderHidden(true);
        navTree.setIndentation(16);
        auto *navDelegate = new CompactNavDelegate(&navTree);
        navDelegate->targetGap = 6;
        navTree.setItemDelegate(navDelegate);
        auto *navItem = new QTreeWidgetItem(&navTree, {QStringLiteral("IIIIII")});
        navItem->setIcon(0, icon);
        new QTreeWidgetItem(navItem, {QStringLiteral("tables")});
        navTree.resize(300, 200);
        ui::applyTheme(&navTree, themeSpecById(QStringLiteral("light")));
        navTree.show();
        QApplication::processEvents();

        QTreeWidget plainTree;
        plainTree.setHeaderHidden(true);
        plainTree.setItemDelegate(new CompactNavDelegate(&plainTree));
        auto *plainItem = new QTreeWidgetItem(&plainTree, {QStringLiteral("IIIIII")});
        plainItem->setIcon(0, icon);
        plainTree.resize(300, 200);
        ui::applyTheme(&plainTree, themeSpecById(QStringLiteral("light")));
        plainTree.show();
        QApplication::processEvents();

        const int navHMargin = navTree.style()->pixelMetric(QStyle::PM_FocusFrameHMargin, nullptr, &navTree);
        const int plainHMargin = plainTree.style()->pixelMetric(QStyle::PM_FocusFrameHMargin, nullptr, &plainTree);
        QStyleOptionViewItem opt;
        opt.initFrom(&navTree);
        opt.features = QStyleOptionViewItem::HasDecoration | QStyleOptionViewItem::HasDisplay;
        opt.icon = icon;
        opt.decorationSize = QSize(16, 16);
        opt.text = QStringLiteral("IIIIII");
        opt.rect = navTree.visualItemRect(navItem);
        const QRect deco = navTree.style()->subElementRect(QStyle::SE_ItemViewItemDecoration, &opt, &navTree);
        const int arrowToIcon = deco.left() - opt.rect.left();

        const auto measureRenderedGap = [](QTreeWidget &tree, QTreeWidgetItem *item) -> int {
            const QImage img = tree.viewport()->grab().toImage();
            const qreal dpr = img.devicePixelRatio();
            const QRect itemRect = tree.visualItemRect(item);
            const int midY = qBound(0, qRound(itemRect.center().y() * dpr), img.height() - 1);
            const int topY = qBound(0, qRound((itemRect.top() + 2) * dpr), img.height() - 1);
            const int bottomY = qBound(topY, qRound((itemRect.bottom() - 2) * dpr), img.height() - 1);
            const int startX = qMax(0, qRound(itemRect.left() * dpr));
            const int endX = qMin(img.width() - 1, qRound(itemRect.right() * dpr));
            const QColor bg = img.pixelColor(endX, midY);
            int blueRight = -1;
            int textLeft = -1;
            for (int y = topY; y <= bottomY; ++y) {
                for (int x = startX; x <= endX; ++x) {
                    const QColor c = img.pixelColor(x, y);
                    if (c.blue() > 180 && c.red() < 80 && c.green() < 80) {
                        if (x > blueRight)
                            blueRight = x;
                    }
                }
            }
            if (blueRight < 0)
                return -1;
            for (int y = topY; y <= bottomY; ++y) {
                for (int x = blueRight + 1; x <= endX; ++x) {
                    const QColor c = img.pixelColor(x, y);
                    const bool isBlue = (c.blue() > 180 && c.red() < 80 && c.green() < 80);
                    const int contrast = qAbs(c.red() - bg.red()) + qAbs(c.green() - bg.green()) + qAbs(c.blue() - bg.blue());
                    if (!isBlue && contrast > 45) {
                        if (textLeft < 0 || x < textLeft)
                            textLeft = x;
                        break;
                    }
                }
            }
            if (textLeft < 0)
                return -1;
            return qRound((textLeft - blueRight - 1) / dpr);
        };
        const int navRenderedGap = measureRenderedGap(navTree, navItem);
        const int plainRenderedGap = measureRenderedGap(plainTree, plainItem);
        const int navRowHeight = navTree.visualItemRect(navItem).height();
        const int plainRowHeight = plainTree.visualItemRect(plainItem).height();
        qInfo("navHMargin=%d plainHMargin=%d indent=%d arrowToIcon=%d navRenderedGap=%d plainRenderedGap=%d navRowHeight=%d plainRowHeight=%d",
              navHMargin, plainHMargin, navTree.indentation(), arrowToIcon, navRenderedGap, plainRenderedGap, navRowHeight, plainRowHeight);

        QVERIFY2(navHMargin == 0 && navHMargin < plainHMargin,
                 qPrintable(QStringLiteral("nav=%1 plain=%2").arg(navHMargin).arg(plainHMargin)));
        QVERIFY2(arrowToIcon >= 2 && arrowToIcon <= 5, qPrintable(QStringLiteral("arrowToIcon=%1").arg(arrowToIcon)));
        QVERIFY2(navRowHeight >= 21 && navRowHeight <= 24,
                 qPrintable(QStringLiteral("navRowHeight=%1").arg(navRowHeight)));
        QVERIFY2(navRowHeight < plainRowHeight,
                 qPrintable(QStringLiteral("navRowHeight=%1 plainRowHeight=%2").arg(navRowHeight).arg(plainRowHeight)));
        if (plainRenderedGap < 0) {
            QCOMPARE(navDelegate->targetGap, 6);
        } else {
            QVERIFY2(navRenderedGap >= 5 && navRenderedGap <= 7,
                     qPrintable(QStringLiteral("navRenderedGap=%1").arg(navRenderedGap)));
            QVERIFY2(navRenderedGap <= plainRenderedGap,
                     qPrintable(QStringLiteral("nav=%1 plain=%2").arg(navRenderedGap).arg(plainRenderedGap)));
        }
    }

    void objectTreeBranchHitAreaExpandsBeyondNarrowSlot() {
        ui::ObjectTree tree;
        tree.setHeaderHidden(true);
        tree.setIndentation(16);
        tree.setExpandsOnDoubleClick(false);
        auto *root = new QTreeWidgetItem(&tree, {QStringLiteral("Root")});
        auto *child = new QTreeWidgetItem(root, {QStringLiteral("ChildNode")});
        new QTreeWidgetItem(child, {QStringLiteral("Grandchild")});
        auto *checkable = new QTreeWidgetItem(root, {QStringLiteral("CheckableNode")});
        checkable->setFlags(checkable->flags() | Qt::ItemIsUserCheckable);
        checkable->setCheckState(0, Qt::Unchecked);
        new QTreeWidgetItem(checkable, {QStringLiteral("CheckableChild")});
        root->setExpanded(true);
        tree.resize(320, 240);
        tree.show();
        QApplication::processEvents();

        int doubleClickCount = 0;
        QObject::connect(&tree, &QTreeWidget::itemDoubleClicked, &tree,
                         [&](QTreeWidgetItem *, int) { ++doubleClickCount; });

        const QRect childRect = tree.visualItemRect(child);
        QVERIFY(!childRect.isEmpty());
        const int midY = childRect.center().y();
        const int branchLeft = childRect.left() - tree.indentation();
        QVERIFY(branchLeft >= 4);

        // Left slack outside native branch slot toggles expand/collapse.
        QTest::mouseClick(tree.viewport(), Qt::LeftButton, Qt::NoModifier, QPoint(branchLeft - 4, midY));
        QVERIFY(child->isExpanded());
        QTest::mouseClick(tree.viewport(), Qt::LeftButton, Qt::NoModifier, QPoint(branchLeft - 4, midY));
        QVERIFY(!child->isExpanded());

        // Right slack just inside the item rect toggles expand/collapse.
        QTest::mouseClick(tree.viewport(), Qt::LeftButton, Qt::NoModifier, QPoint(childRect.left() + 3, midY));
        QVERIFY(child->isExpanded());
        QTest::mouseClick(tree.viewport(), Qt::LeftButton, Qt::NoModifier, QPoint(childRect.left() + 3, midY));
        QVERIFY(!child->isExpanded());

        // Clicking on the label does NOT toggle expand/collapse.
        QTest::mouseClick(tree.viewport(), Qt::LeftButton, Qt::NoModifier, QPoint(childRect.left() + 40, midY));
        QVERIFY(!child->isExpanded());

        // Double-clicking in the right slack toggles expand without emitting itemDoubleClicked.
        QTest::mouseDClick(tree.viewport(), Qt::LeftButton, Qt::NoModifier, QPoint(childRect.left() + 3, midY));
        QVERIFY(child->isExpanded());
        QCOMPARE(doubleClickCount, 0);

        // Checkable items must NOT hijack right-slack clicks away from the checkbox.
        const QRect checkRect = tree.visualItemRect(checkable);
        QVERIFY(!checkRect.isEmpty());
        const int checkMidY = checkRect.center().y();
        const int checkBranchLeft = checkRect.left() - tree.indentation();
        QTest::mouseClick(tree.viewport(), Qt::LeftButton, Qt::NoModifier, QPoint(checkRect.left() + 3, checkMidY));
        QVERIFY(!checkable->isExpanded());
        QTest::mouseClick(tree.viewport(), Qt::LeftButton, Qt::NoModifier, QPoint(checkBranchLeft - 4, checkMidY));
        QVERIFY(checkable->isExpanded());
    }

    void singleLineStatusLabelAndDefinitionHeaderStayCompactOnMultilineError() {
        const QString dmErr = QStringLiteral(
            "执行失败：第 1 条语句失败：\n"
            "未找到对象或不允许查询系统定义的内部索引\n"
            "-20008: DBMS_METADATA.GET_DDL line 2399");
        const QString flat = ui::flattenSingleLineStatusText(dmErr);
        QVERIFY(!flat.contains(QLatin1Char('\n')));
        QVERIFY(!flat.contains(QStringLiteral("： · ")));
        QVERIFY(flat.contains(QStringLiteral("执行失败：第 1 条语句失败： 未找到对象或不允许查询系统定义的内部索引")));
        QVERIFY(flat.contains(QStringLiteral("-20008: DBMS_METADATA.GET_DDL line 2399")));

        ui::SingleLineStatusLabel label;
        label.resize(260, 24);
        label.setWordWrap(true);
        label.setText(dmErr);
        QVERIFY(!label.hasHeightForWidth());
        QCOMPARE(label.sizeHint().height(), label.minimumSizeHint().height());
        QVERIFY2(label.sizeHint().height() <= 32,
                 qPrintable(QStringLiteral("height=%1").arg(label.sizeHint().height())));

        ConnectionProfile profile;
        profile.id = QStringLiteral("dm8-err-bar");
        profile.name = QStringLiteral("skylerx-dm8");
        profile.driver = DatabaseKind::Dameng;
        profile.database = QStringLiteral("DM_DEMO");
        QueryPane pane({profile}, WorkspaceTabKind::Definition);
        pane.resize(960, 620);
        pane.show();
        QApplication::processEvents();

        auto *header = pane.findChild<QWidget *>(QStringLiteral("resultHeader"));
        QVERIFY(header != nullptr);
        const int baseHeight = header->height();

        QueryOutcome outcome;
        outcome.profileId = profile.id;
        outcome.database = profile.database;
        outcome.result.error = dmErr;
        pane.applyOutcome(outcome, dmErr, &profile);
        QApplication::processEvents();

        QVERIFY2(header->height() <= qMax(baseHeight + 2, 44),
                 qPrintable(QStringLiteral("base=%1 after=%2").arg(baseHeight).arg(header->height())));
        QCOMPARE(pane.summary->property("statusTone").toString(), QStringLiteral("error"));
    }

    void taskToastProgressModesAndStackOrdering() {
        // 1. Determinate (percentOverride & done/total)
        TaskInfo t;
        t.id = QStringLiteral("t-det");
        t.state = TaskState::Running;
        t.progress = {34, 50, TaskUnit::Tables, QStringLiteral("导出 schema_a2")};
        const auto sDet = ui::describeTaskProgress(t, 12500);
        QCOMPARE(sDet.mode, ui::TaskProgressMode::Determinate);
        QCOMPARE(sDet.percent, 68);
        QCOMPARE(sDet.badgeText, QStringLiteral("68%"));
        QVERIFY(sDet.detailText.contains(QStringLiteral("00:12")));

        // 2. Multi-stage (stageCount > 1, total == 0)
        t.progress = {120, 0, TaskUnit::Rows, QStringLiteral("导出数据行"), 2, 4, 0, TaskUnit::Bytes, -1};
        const auto sStage = ui::describeTaskProgress(t, 4000);
        QCOMPARE(sStage.mode, ui::TaskProgressMode::MultiStage);
        QCOMPARE(sStage.percent, 25);
        QCOMPARE(sStage.badgeText, QStringLiteral("2/4"));
        QVERIFY(sStage.detailText.contains(QStringLiteral("步骤 2/4")));

        // 3. Indeterminate counter (done > 0, total == 0)
        t.progress = {500, 0, TaskUnit::Rows, QStringLiteral("写入 CSV"), 0, 0, 2048, TaskUnit::Bytes, -1};
        const auto sCnt = ui::describeTaskProgress(t, 8000);
        QCOMPARE(sCnt.mode, ui::TaskProgressMode::IndeterminateCounter);
        QCOMPARE(sCnt.percent, -1);
        QCOMPARE(sCnt.badgeText, QStringLiteral("00:08"));

        // 4. Indeterminate phase (queued)
        t.state = TaskState::Queued;
        t.progress = {0, 0, TaskUnit::Items, {}};
        const auto sPhase = ui::describeTaskProgress(t, 0);
        QCOMPARE(sPhase.mode, ui::TaskProgressMode::IndeterminatePhase);
        QVERIFY(sPhase.detailText.contains(QStringLiteral("等待同资源任务完成")));

        // Completion popup policy
        TaskInfo okSilent;
        okSilent.state = TaskState::Succeeded;
        okSilent.spec.silentSuccess = true;
        QVERIFY(!ui::shouldPopupTaskCompletionToast(okSilent, false, 100, false));
        QVERIFY(ui::shouldPopupTaskCompletionToast(okSilent, false, 100, true));
        QVERIFY(ui::shouldPopupTaskCompletionToast(okSilent, true, 100, false));
        TaskInfo okNormal;
        okNormal.state = TaskState::Succeeded;
        QVERIFY(!ui::shouldPopupTaskCompletionToast(okNormal, false, 150, false));
        QVERIFY(ui::shouldPopupTaskCompletionToast(okNormal, false, 350, false));
        TaskInfo failed;
        failed.state = TaskState::Failed;
        QVERIFY(ui::shouldPopupTaskCompletionToast(failed, false, 5, false));
        TaskInfo cancelled;
        cancelled.state = TaskState::Cancelled;
        QVERIFY(!ui::shouldPopupTaskCompletionToast(cancelled, false, 1000, false));
        QVERIFY(ui::shouldPopupTaskCompletionToast(cancelled, true, 1000, false));

        // Stack ordering & 3-card cap (newest terminal at bottom -> running -> queued)
        const QDateTime base = QDateTime::currentDateTimeUtc();
        auto mk = [&](const QString& id, TaskState st, int subSec, int finSec = 0) {
            TaskInfo info;
            info.id = id;
            info.state = st;
            info.submittedAt = base.addSecs(subSec);
            if (finSec > 0)
                info.finishedAt = base.addSecs(finSec);
            return info;
        };
        const QVector<TaskInfo> list{
            mk(QStringLiteral("q1"), TaskState::Queued, 1),
            mk(QStringLiteral("r1"), TaskState::Running, 2),
            mk(QStringLiteral("r2"), TaskState::Running, 5),
            mk(QStringLiteral("f1"), TaskState::Failed, 3, 10),
            mk(QStringLiteral("s1"), TaskState::Succeeded, 4, 20),
        };
        const auto slice = ui::sliceToastStack(list, 3);
        // Priority order: s1 (fin 20), f1 (fin 10), r2 (sub 5); top-to-bottom reverses it.
        QCOMPARE(slice.displayedTopToBottom, (QVector<QString>{QStringLiteral("r2"), QStringLiteral("f1"), QStringLiteral("s1")}));
        QCOMPARE(slice.hiddenCount, 2);
        QCOMPARE(slice.hiddenActiveCount, 2);
        QCOMPARE(slice.hiddenFinishedCount, 0);
    }

    void taskToastOverlayLifecycleAutoDismissAndOriginRestore() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString dbPath = backgroundTaskStorePath(dir.path());
        const QString artifactPath = dir.filePath(QStringLiteral("export.csv"));
        {
            QFile f(artifactPath);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write("a,b\n1,2\n");
        }

        // Seed a pre-existing completed task -> must NOT pop up at startup.
        QString oldId;
        {
            BackgroundTasks seed(nullptr, dbPath);
            oldId = seed.trackExternal({QStringLiteral("旧任务"), QStringLiteral("s"), {}, {}});
            TaskResult r;
            r.artifacts = {artifactPath};
            seed.finishExternal(oldId, r);
        }

        QMainWindow win;
        win.resize(1024, 700);
        auto* tabs = new QTabWidget(&win);
        auto* tab0 = new QWidget(tabs);
        auto* tab1 = new QWidget(tabs);
        tabs->addTab(tab0, QStringLiteral("Tab0"));
        tabs->addTab(tab1, QStringLiteral("Tab1"));
        tabs->setCurrentWidget(tab1);
        win.setCentralWidget(tabs);

        BackgroundTasks tasks(&win, dbPath);
        ui::TaskCenter center(tasks, *win.statusBar(), win);
        win.show();
        QApplication::processEvents();

        auto* overlay = center.toastOverlay();
        QVERIFY(overlay != nullptr);
        QVERIFY(overlay->visibleCardIds().isEmpty());

        // Start a tracked task from tab0.
        const auto cancelTok = cancellation();
        const QString runId = tasks.trackExternal({QStringLiteral("导出 CSV"), QStringLiteral("orders"), {}, artifactPath}, cancelTok);
        center.rememberOrigin(runId, tab0, true);
        QVERIFY(overlay->visibleCardIds().isEmpty()); // Still in 250ms grace period.

        overlay->advanceTickForTest(300);
        QApplication::processEvents();
        QCOMPARE(overlay->visibleCardIds(), QStringList{runId});

        // Clicking Details restores tab0 inside QTabWidget.
        QCOMPARE(tabs->currentWidget(), tab1);
        emit overlay->restoreOriginRequested(runId);
        QApplication::processEvents();
        QCOMPARE(tabs->currentWidget(), tab0);

        // Dismiss active card -> hides card, does NOT cancel task.
        overlay->dismissTask(runId);
        QApplication::processEvents();
        QVERIFY(overlay->visibleCardIds().isEmpty());
        QVERIFY(!cancelTok->load());
        QVERIFY(tasks.info(runId)->active());

        // Completing a previously dismissed task with artifact re-pops it!
        TaskResult okRes;
        okRes.artifacts = {artifactPath};
        okRes.detail = QStringLiteral("10 行");
        tasks.finishExternal(runId, okRes);
        QApplication::processEvents();
        QCOMPARE(overlay->visibleCardIds(), QStringList{runId});

        // Succeeded card auto-dismisses after 6 seconds.
        overlay->advanceTickForTest(5000);
        QApplication::processEvents();
        QCOMPARE(overlay->visibleCardIds(), QStringList{runId});
        overlay->advanceTickForTest(1500);
        QApplication::processEvents();
        QVERIFY(overlay->visibleCardIds().isEmpty());

        // Failed task stays persistent until manually closed.
        const QString failId = tasks.trackExternal({QStringLiteral("模式转储"), QStringLiteral("dm"), {}, {}});
        TaskResult failRes;
        failRes.error = QStringLiteral("权限不足");
        tasks.finishExternal(failId, failRes);
        QApplication::processEvents();
        QCOMPARE(overlay->visibleCardIds(), QStringList{failId});
        overlay->advanceTickForTest(15000);
        QApplication::processEvents();
        QCOMPARE(overlay->visibleCardIds(), QStringList{failId});
        overlay->dismissTask(failId);
        QApplication::processEvents();
        QVERIFY(overlay->visibleCardIds().isEmpty());
    }

    void taskCenterRestoresPersistedFinishedAndFailedTasks() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString dbPath = backgroundTaskStorePath(dir.path());
        QString restorableId, plainFailId;
        {
            BackgroundTasks seed(nullptr, dbPath);
            TaskSpec spec1;
            spec1.title = QStringLiteral("转储任务");
            spec1.scope = dir.path();
            spec1.originKind = QStringLiteral("dump_config");
            spec1.originPayloadJson = QStringLiteral("{\"profileId\":\"p1\"}");
            restorableId = seed.trackExternal(spec1);
            TaskResult r1;
            r1.error = QStringLiteral("target failed");
            seed.finishExternal(restorableId, r1);

            TaskSpec spec2;
            spec2.title = QStringLiteral("普通失败任务");
            spec2.scope = QStringLiteral("db");
            plainFailId = seed.trackExternal(spec2);
            TaskResult r2;
            r2.error = QStringLiteral("connection lost");
            seed.finishExternal(plainFailId, r2);
        }

        QMainWindow win;
        win.resize(1024, 700);
        auto* pane = new QWidget(&win);
        win.setCentralWidget(pane);
        BackgroundTasks tasks(&win, dbPath);
        ui::TaskCenter center(tasks, *win.statusBar(), win);
        win.show();
        QApplication::processEvents();

        // Register parameter-based restorer for dump_config
        QString restoredId;
        center.registerOriginRestorer(QStringLiteral("dump_config"), [&](const TaskInfo& info) {
            restoredId = info.id;
            return true;
        });

        // Verify non-dialog workspacePane origin survives full refresh (removeTask)
        const QString liveId = tasks.trackExternal({QStringLiteral("标签任务"), QStringLiteral("s"), {}, {}});
        center.rememberOrigin(liveId, pane, true);
        const QString tempId = tasks.trackExternal({QStringLiteral("临时"), QStringLiteral("s"), {}, {}});
        tasks.finishExternal(tempId, {});
        QVERIFY(tasks.removeTask(tempId)); // triggers refresh({})

        // Select plain failed task -> button enabled as 查看详情 and opens taskFailureDetailDialog
        center.showTask(plainFailId);
        QApplication::processEvents();
        auto* reopenBtn = win.findChild<QPushButton*>(QStringLiteral("restoreTaskWindow"));
        QVERIFY(reopenBtn && reopenBtn->isEnabled());
        QCOMPARE(reopenBtn->text(), QStringLiteral("查看详情"));
        reopenBtn->click();
        QApplication::processEvents();
        auto* detailDlg = win.findChild<QDialog*>(QStringLiteral("taskFailureDetailDialog"));
        QVERIFY(detailDlg && detailDlg->isVisible());
        detailDlg->accept();
        QApplication::processEvents();

        // Select persisted dump_config task -> button enabled as 恢复任务窗口 and calls restorer
        center.showTask(restorableId);
        QApplication::processEvents();
        QVERIFY(reopenBtn->isEnabled());
        QCOMPARE(reopenBtn->text(), QStringLiteral("恢复任务窗口"));
        reopenBtn->click();
        QApplication::processEvents();
        QCOMPARE(restoredId, restorableId);

        // Live workspacePane origin should still report as 恢复任务窗口 after refresh({})
        center.showTask(liveId);
        QApplication::processEvents();
        QVERIFY(reopenBtn->isEnabled());
        QCOMPARE(reopenBtn->text(), QStringLiteral("恢复任务窗口"));

        // Failed task with a live workspacePane origin: clicking toast 查看详情 must open failure detail dialog.
        const QString failWithOriginId = tasks.trackExternal({QStringLiteral("批量生成失败"), QStringLiteral("s"), {}, {}});
        center.rememberOrigin(failWithOriginId, pane, true);
        TaskResult failWithOriginRes;
        failWithOriginRes.error = QStringLiteral("boom");
        tasks.finishExternal(failWithOriginId, failWithOriginRes);
        QApplication::processEvents();
        auto* toastDetailBtn = win.findChild<QPushButton*>(QStringLiteral("taskToastDetailBtn"));
        QVERIFY(toastDetailBtn != nullptr);
        QCOMPARE(toastDetailBtn->text(), QStringLiteral("查看详情"));
        toastDetailBtn->click();
        QApplication::processEvents();
        auto* toastDetailDlg = win.findChild<QDialog*>(QStringLiteral("taskFailureDetailDialog"));
        QVERIFY(toastDetailDlg && toastDetailDlg->isVisible());
        toastDetailDlg->accept();
        QApplication::processEvents();

        // Restoring a task window must not un-maximize an already maximized window.
        win.setWindowState(win.windowState() | Qt::WindowMaximized);
        QApplication::processEvents();
        center.showTask(liveId);
        QApplication::processEvents();
        reopenBtn->click();
        QApplication::processEvents();
        QVERIFY(win.windowState().testFlag(Qt::WindowMaximized));
        tasks.finishExternal(liveId, {});

        // MessageDialog with wide action buttons must size messageScroll to the full dialog width.
        quesail::ui::MessageDialog msgDlg(
            QMessageBox::Warning,
            QStringLiteral("多表数据生成失败"),
            QStringLiteral("ERROR: column \"new_data\" is of type jsonb but expression is of type json\nPL/pgSQL function audit_customers_trigger() line 4 at SQL statement"),
            QMessageBox::Ok, &win);
        msgDlg.addButton(QStringLiteral("查看对象定义：audit_customers_trigger"), QMessageBox::ActionRole);
        msgDlg.addButton(QStringLiteral("打开表设计：customers"), QMessageBox::ActionRole);
        msgDlg.show();
        QApplication::processEvents();
        auto* scroll = msgDlg.findChild<QScrollArea*>(QStringLiteral("messageScroll"));
        QVERIFY(scroll != nullptr);
        QVERIFY2(scroll->width() >= msgDlg.width() - 4,
                 qPrintable(QStringLiteral("scroll=%1 dialog=%2").arg(scroll->width()).arg(msgDlg.width())));
        msgDlg.close();
    }

    void inlineExplainStatementDisplaysInPlanView() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        LocalDatabaseCreateOptions createOpts;
        createOpts.driver = DatabaseKind::SQLite;
        createOpts.targetPath = dir.filePath(QStringLiteral("explain.sqlite"));
        const auto created = createLocalDatabase(createOpts, cancellation());
        QVERIFY2(created.ok, qPrintable(created.message));

        ConnectionProfile profile;
        profile.id = QStringLiteral("sqlite-inline-explain");
        profile.name = QStringLiteral("sqlite-inline-explain");
        profile.driver = DatabaseKind::SQLite;
        profile.database = created.normalizedPath;

        const QString sql = QStringLiteral("EXPLAIN QUERY PLAN SELECT * FROM sqlite_master");
        QueryService service;
        QueryOutcome outcome;
        bool done = false;
        connect(&service, &QueryService::completed, this, [&](const QueryOutcome &o) {
            outcome = o;
            done = true;
        });

        QueryExecutionOptions opts;
        opts.sessionId = QStringLiteral("inline-explain-sess");
        opts.autoCommit = true;
        opts.explain = false; // Normal Run, NOT toolbar Explain!
        QVERIFY(service.run(profile, sql, {100, 1024 * 1024, 65536}, opts));
        QTRY_VERIFY_WITH_TIMEOUT(done, 10000);

        QVERIFY2(outcome.result.error.isEmpty(), qPrintable(outcome.result.error));
        QVERIFY(outcome.explained);
        QVERIFY(outcome.estimatedPlan.complete);
        QVERIFY(!outcome.estimatedPlan.nodes.isEmpty());
        QVERIFY(outcome.estimatedPlan.request.issued && outcome.estimatedPlan.request.received);
        QCOMPARE(outcome.estimatedPlan.request.commands, QStringList{sql});

        QueryPane pane({profile}, WorkspaceTabKind::Query);
        pane.resize(960, 620);
        pane.show();
        pane.applyOutcome(outcome, QStringLiteral("ok"), &profile);
        QApplication::processEvents();

        QVERIFY(pane.planView != nullptr);
        QCOMPARE(pane.resultTabs->currentWidget(), static_cast<QWidget *>(pane.planView));
    }

    void overflowStripDoesNotFlashHiddenButtonsOnQueryActivity() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        ConnectionProfile profile;
        profile.id = QStringLiteral("overflow-sqlite");
        profile.name = QStringLiteral("overflow");
        profile.driver = DatabaseKind::SQLite;
        profile.database = dir.filePath(QStringLiteral("test.db"));

        QueryPane pane({profile}, WorkspaceTabKind::Query);
        pane.profileId = profile.id;
        pane.setConnectionCapabilities(DatabaseKind::SQLite, true);
        pane.resize(520, 420);
        pane.show();
        QApplication::processEvents();
        QTest::qWait(30);

        auto *more = pane.findChild<QToolButton *>(QStringLiteral("queryToolbarMore"));
        QVERIFY(more && !more->isHidden());

        QList<QToolButton *> initiallyHidden;
        for (auto *btn : {pane.explain, pane.outlineToggle_, pane.parseAst, pane.optimize, pane.conversion}) {
            if (btn && btn->isHidden())
                initiallyHidden.append(btn);
        }
        QVERIFY(!initiallyHidden.isEmpty());

        pane.startExecution(false, TransactionAction::None);
        pane.updateWorkspaceActivity({true, false});
        for (auto *btn : initiallyHidden)
            QVERIFY2(btn->isHidden(), qPrintable(btn->objectName() + QStringLiteral(" flashed visible on run start")));

        pane.executing = false;
        pane.updateWorkspaceActivity({false, false});
        for (auto *btn : initiallyHidden)
            QVERIFY2(btn->isHidden(), qPrintable(btn->objectName() + QStringLiteral(" flashed visible on run finish")));
    }

    void fastQueryDelaysSecondaryToolbarDimming() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        ConnectionProfile profile;
        profile.id = QStringLiteral("dim-sqlite");
        profile.name = QStringLiteral("dim");
        profile.driver = DatabaseKind::SQLite;
        profile.database = dir.filePath(QStringLiteral("test.db"));

        QueryPane pane({profile}, WorkspaceTabKind::Query);
        pane.profileId = profile.id;
        pane.setConnectionCapabilities(DatabaseKind::SQLite, true);
        pane.updateWorkspaceActivity({false, false});

        pane.startExecution(false, TransactionAction::None);
        pane.updateWorkspaceActivity({true, false});
        QVERIFY(!pane.run->isEnabled());
        QVERIFY(!pane.runStatement->isEnabled());
        QVERIFY(pane.stop->isEnabled());
        QVERIFY(pane.connection->isEnabled());
        QVERIFY(pane.parseAst->isEnabled());
        QVERIFY(pane.explain->isEnabled());
        QVERIFY(pane.autoCommit->isEnabled());
        QVERIFY(pane.beginTransaction->isEnabled());

        // Fast query finishes before 150 ms: secondary controls never dim.
        pane.executing = false;
        pane.updateWorkspaceActivity({false, false});
        QTest::qWait(200);
        QVERIFY(pane.run->isEnabled());
        QVERIFY(pane.connection->isEnabled());
        QVERIFY(pane.parseAst->isEnabled());
        QVERIFY(pane.explain->isEnabled());
        QVERIFY(pane.autoCommit->isEnabled());
        QVERIFY(pane.beginTransaction->isEnabled());

        // Slow query past 150 ms: secondary controls dim and then restore on finish.
        pane.startExecution(false, TransactionAction::None);
        pane.updateWorkspaceActivity({true, false});
        QTest::qWait(220);
        QVERIFY(!pane.connection->isEnabled());
        QVERIFY(!pane.parseAst->isEnabled());
        QVERIFY(!pane.explain->isEnabled());
        QVERIFY(!pane.autoCommit->isEnabled());
        QVERIFY(!pane.beginTransaction->isEnabled());

        pane.executing = false;
        pane.updateWorkspaceActivity({false, false});
        QVERIFY(pane.connection->isEnabled());
        QVERIFY(pane.parseAst->isEnabled());
        QVERIFY(pane.explain->isEnabled());
        QVERIFY(pane.autoCommit->isEnabled());
        QVERIFY(pane.beginTransaction->isEnabled());
    }

    void serverOutputAttachesByStatementIndexAndRenders() {
        SqlEditor editor;
        editor.setPlainText(QStringLiteral("SELECT 1;\nBEGIN DBMS_OUTPUT.PUT_LINE('[LOG] hi'); END;\n"));
        QueryMessages messages(editor);
        messages.resize(720, 420);
        messages.show();
        QCoreApplication::processEvents();

        QueryMessageSource source;
        source.document = editor.document();
        source.revision = editor.document()->revision();
        source.start = 0;
        source.length = editor.document()->characterCount() - 1;

        QVector<QueryStatementTrace> traces;
        traces.append({0, 0, 9, QStringLiteral("SELECT 1")});
        traces.append({1, 10, 52, QStringLiteral("BEGIN DBMS_OUTPUT.PUT_LINE('[LOG] hi'); END;")});

        QueryResult r0;
        r0.statementIndex = 0;
        r0.columns = QStringList{QStringLiteral("1")};
        r0.rows = {{1}};
        QueryResult r0Extra;
        r0Extra.statementIndex = 0;
        r0Extra.columns = QStringList{QStringLiteral("2")};
        r0Extra.rows = {{2}};
        QueryResult r1;
        r1.statementIndex = 1;
        r1.serverMessages = QStringList{
            QStringLiteral("[LOG] FUN_CALC_WITH_LOG 开始执行，参数 p_a=1, p_b=2"),
            QStringLiteral("[LOG] 计算结果 v_result=3"),
            QStringLiteral("[LOG] FUN_CALC_WITH_LOG 执行结束")
        };
        r1.serverMessagesTruncated = true;

        QVERIFY(messages.attachStatementTraces(traces, source, {r0, r0Extra, r1}, r1, -1));
        QCOMPARE(messages.serverOutputCount(), 3);
        const QString plain = messages.toPlainText();
        QVERIFY(plain.contains(QStringLiteral("计算结果 v_result=3")));
        QVERIFY(plain.contains(QStringLiteral("FUN_CALC_WITH_LOG 执行结束")));

        // Verify progress path also preserves server messages.
        StatementExecutionProgress progress;
        progress.completed = true;
        progress.succeeded = true;
        progress.statementIndex = 3;
        progress.totalStatements = 3;
        progress.sqlPreview = QStringLiteral("CALL demo()");
        progress.serverMessages = QStringList{QStringLiteral("[LOG] progress line")};
        messages.beginStatementBatch(source);
        messages.recordStatementProgress(progress);
        QCOMPARE(messages.serverOutputCount(), 4);
        QVERIFY(messages.toPlainText().contains(QStringLiteral("[LOG] progress line")));

        // Verify delegate height grows for server output and caps >40 lines while preserving full text.
        auto *list = messages.findChild<QListView *>(QStringLiteral("queryMessagesList"));
        QVERIFY(list != nullptr);
        const auto *model = list->model();
        const auto *delegate = list->itemDelegate();
        QStyleOptionViewItem opt;
        opt.rect = QRect(0, 0, 680, 400);
        opt.font = list->font();
        const int hPlain = delegate->sizeHint(opt, model->index(0, 0)).height();
        const int hWithLog = delegate->sizeHint(opt, model->index(1, 0)).height();
        QVERIFY(hWithLog > hPlain);

        QStringList manyLines;
        for (int i = 0; i < 60; ++i)
            manyLines.append(QStringLiteral("[LOG] row %1").arg(i));
        messages.appendOutcome(QStringLiteral("完成"), false, false, manyLines, false);
        QCOMPARE(messages.serverOutputCount(), 64);
        QVERIFY(messages.toPlainText().contains(QStringLiteral("[LOG] row 59")));
        const int hMany = delegate->sizeHint(opt, model->index(model->rowCount() - 1, 0)).height();
        QVERIFY(hMany > hWithLog);
        QVERIFY(hMany < 1600);

        // Verify inline find searches inside serverMessages.
        messages.showFind();
        auto *findBar = messages.findChild<QWidget *>(QStringLiteral("queryMessagesFindBar"));
        QVERIFY(findBar != nullptr);
        auto *findEdit = findBar->findChild<QLineEdit *>();
        QVERIFY(findEdit != nullptr);
        findEdit->setText(QStringLiteral("v_result=3"));
        QCoreApplication::processEvents();
        QVERIFY(messages.findNext(false));
        QCOMPARE(list->currentIndex().row(), 1);
    }
};

QTEST_MAIN(QueryMessagesTest)
#include "query_messages_test.moc"
