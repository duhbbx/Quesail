// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "editor.hpp"
#include "editor_smart_indent.hpp"
#include "quesail/database_types.hpp"

#include <QApplication>
#include <QTextCursor>
#include <QtTest/QtTest>

namespace {

void setTextAndCursor(SqlEditor &editor, const QString &textWithPipe) {
    const int pos = textWithPipe.indexOf(QLatin1Char('|'));
    QString text = textWithPipe;
    if (pos >= 0)
        text.remove(pos, 1);
    editor.setPlainText(text);
    QTextCursor tc = editor.textCursor();
    tc.setPosition(pos >= 0 ? pos : text.size());
    editor.setTextCursor(tc);
}

QString textWithCursor(const SqlEditor &editor) {
    QString text = editor.toPlainText();
    text.insert(editor.textCursor().position(), QLatin1Char('|'));
    return text;
}

class EditorSmartIndentTest : public QObject {
    Q_OBJECT

private slots:
    void testPlainIndentInheritanceAndSplitLine() {
        SqlEditor editor;
        editor.applyPreferences(12, 4, false, false, 1);
        setTextAndCursor(editor, QStringLiteral("    col1,|"));
        QTest::keyClick(&editor, Qt::Key_Return);
        QCOMPARE(textWithCursor(editor), QStringLiteral("    col1,\n    |"));

        // Existing split-line behavior: keep spaces after cursor untouched.
        setTextAndCursor(editor, QStringLiteral("SELECT id a| FROM stock"));
        QTest::keyClick(&editor, Qt::Key_Return);
        QCOMPARE(textWithCursor(editor), QStringLiteral("SELECT id a\n| FROM stock"));
    }

    void testStandaloneSqlClausesAndStatementEndSnapBack() {
        SqlEditor editor;
        editor.applyPreferences(12, 4, false, false, 1);
        for (const char *clause : {"SELECT", "WHERE", "GROUP BY", "ORDER BY"}) {
            setTextAndCursor(editor, QString::fromLatin1(clause) + QLatin1Char('|'));
            QTest::keyClick(&editor, Qt::Key_Return);
            QCOMPARE(textWithCursor(editor), QString::fromLatin1(clause) + QStringLiteral("\n    |"));
        }

        // Complete single-line statement stays at col 0.
        setTextAndCursor(editor, QStringLiteral("SELECT id FROM stock|"));
        QTest::keyClick(&editor, Qt::Key_Return);
        QCOMPARE(textWithCursor(editor), QStringLiteral("SELECT id FROM stock\n|"));

        // Top-level multi-line statement ending with ';' snaps back to col 0.
        setTextAndCursor(editor, QStringLiteral("SELECT\n    a\nWHERE\n    a = 1;|"));
        QTest::keyClick(&editor, Qt::Key_Return);
        QCOMPARE(textWithCursor(editor), QStringLiteral("SELECT\n    a\nWHERE\n    a = 1;\n|"));

        // Multi-line statement inside BEGIN snaps back to statement start (4 spaces).
        setTextAndCursor(editor, QStringLiteral("BEGIN\n    SELECT\n        a\n    FROM t;|"));
        QTest::keyClick(&editor, Qt::Key_Return);
        QCOMPARE(textWithCursor(editor), QStringLiteral("BEGIN\n    SELECT\n        a\n    FROM t;\n    |"));
    }

    void testBracketPairExpansionAndJson() {
        SqlEditor editor;
        editor.applyPreferences(12, 4, false, false, 1);
        setTextAndCursor(editor, QStringLiteral("CREATE TABLE t (|)"));
        QTest::keyClick(&editor, Qt::Key_Return);
        QCOMPARE(textWithCursor(editor), QStringLiteral("CREATE TABLE t (\n    |\n)"));

        // Single undo reverts the whole 3-line expansion.
        editor.undo();
        QCOMPARE(editor.toPlainText(), QStringLiteral("CREATE TABLE t ()"));

        // JSON mode expands {|} similarly.
        editor.setDiagnosticContext(quesail::DatabaseKind::MongoDb);
        setTextAndCursor(editor, QStringLiteral("{\"a\": {|}}"));
        QTest::keyClick(&editor, Qt::Key_Return);
        QCOMPARE(textWithCursor(editor), QStringLiteral("{\"a\": {\n    |\n}}"));
    }

    void testProceduralScriptFlowAndOutdent() {
        SqlEditor editor;
        editor.applyPreferences(12, 4, false, false, 1);
        setTextAndCursor(editor, QStringLiteral("BEGIN|"));
        QTest::keyClick(&editor, Qt::Key_Return);
        QCOMPARE(textWithCursor(editor), QStringLiteral("BEGIN\n    |"));

        QTest::keyClicks(&editor, QStringLiteral("IF x > 0 THEN"));
        QTest::keyClick(&editor, Qt::Key_Return);
        QCOMPARE(textWithCursor(editor), QStringLiteral("BEGIN\n    IF x > 0 THEN\n        |"));

        QTest::keyClicks(&editor, QStringLiteral("y := 1;"));
        QTest::keyClick(&editor, Qt::Key_Return);
        QCOMPARE(textWithCursor(editor), QStringLiteral("BEGIN\n    IF x > 0 THEN\n        y := 1;\n        |"));

        // ELSE outdents to match IF (4 spaces) and Enter indents body (8 spaces).
        QTest::keyClicks(&editor, QStringLiteral("ELSE"));
        QTest::keyClick(&editor, Qt::Key_Return);
        QCOMPARE(textWithCursor(editor),
                 QStringLiteral("BEGIN\n    IF x > 0 THEN\n        y := 1;\n    ELSE\n        |"));

        // END + Space outdents to match IF (4 spaces).
        QTest::keyClicks(&editor, QStringLiteral("y := 2;"));
        QTest::keyClick(&editor, Qt::Key_Return);
        QTest::keyClicks(&editor, QStringLiteral("END"));
        QTest::keyClick(&editor, Qt::Key_Space);
        QVERIFY(editor.toPlainText().endsWith(QStringLiteral("\n    END ")));
        QTest::keyClicks(&editor, QStringLiteral("IF;"));
        QTest::keyClick(&editor, Qt::Key_Return);
        QVERIFY(textWithCursor(editor).endsWith(QStringLiteral("\n    END IF;\n    |")));

        // END + ';' outdents to match BEGIN (0 spaces).
        QTest::keyClicks(&editor, QStringLiteral("END"));
        QTest::keyClick(&editor, Qt::Key_Semicolon);
        QCOMPARE(editor.toPlainText(),
                 QStringLiteral("BEGIN\n    IF x > 0 THEN\n        y := 1;\n    ELSE\n        y := 2;\n    END IF;\nEND;"));

        // No double-dedent when already at col 0.
        const auto noOutdent = quesail::ui::computeSmartOutdentTarget(
            QStringLiteral("END"), QStringLiteral(";"), QStringList{QStringLiteral("BEGIN")}, 4, false, false);
        QVERIFY(!noOutdent.has_value());
    }

    void testClosingBracketOutdentAndCommentsStrings() {
        SqlEditor editor;
        editor.applyPreferences(12, 4, false, false, 1);
        setTextAndCursor(editor, QStringLiteral("CREATE TABLE t (\n    id INT,\n    |"));
        QTest::keyClick(&editor, Qt::Key_ParenRight);
        QCOMPARE(editor.toPlainText(), QStringLiteral("CREATE TABLE t (\n    id INT,\n)"));

        // Strings and comments must not trigger false indent increase.
        setTextAndCursor(editor, QStringLiteral("SELECT 'BEGIN'|"));
        QTest::keyClick(&editor, Qt::Key_Return);
        QCOMPARE(textWithCursor(editor), QStringLiteral("SELECT 'BEGIN'\n|"));

        setTextAndCursor(editor, QStringLiteral("    x = 1 -- BEGIN|"));
        QTest::keyClick(&editor, Qt::Key_Return);
        QCOMPARE(textWithCursor(editor), QStringLiteral("    x = 1 -- BEGIN\n    |"));
    }

    void testIndentWidthTwoSpaces() {
        SqlEditor editor;
        editor.applyPreferences(12, 2, false, false, 1);
        setTextAndCursor(editor, QStringLiteral("CREATE TABLE t (|)"));
        QTest::keyClick(&editor, Qt::Key_Return);
        QCOMPARE(textWithCursor(editor), QStringLiteral("CREATE TABLE t (\n  |\n)"));
    }
};

} // namespace

QTEST_MAIN(EditorSmartIndentTest)
#include "editor_smart_indent_test.moc"
