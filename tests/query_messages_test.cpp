// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "editor.hpp"
#include "query_messages.hpp"
#include "quesail/local_database_create.hpp"
#include "quesail/query_service.hpp"

#include <QApplication>
#include <QListView>
#include <QScrollBar>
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
};

QTEST_MAIN(QueryMessagesTest)
#include "query_messages_test.moc"
