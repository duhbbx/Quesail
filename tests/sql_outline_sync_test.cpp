// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "editor.hpp"
#include "sql_outline.hpp"

#include <QApplication>
#include <QPlainTextEdit>
#include <QTextBlock>
#include <QTest>
#include <QToolButton>
#include <QTreeWidget>
#include <QTreeWidgetItemIterator>

using namespace quesail;

namespace {
QTreeWidgetItem *findItemContaining(QTreeWidget *tree, const QString &needle) {
    for (QTreeWidgetItemIterator it(tree); *it; ++it) {
        if ((*it)->text(0).contains(needle, Qt::CaseInsensitive))
            return *it;
    }
    return nullptr;
}

QString buildSampleScript() {
    QString sql;
    for (int i = 1; i <= 10; ++i)
        sql += QStringLiteral("SELECT %1 AS pre_col_%1;\n").arg(i);
    sql += QStringLiteral(
        "\n"
        "-- 12. procedure\n"
        "CREATE OR REPLACE PROCEDURE demo.sp_create_order(\n"
        "    p_user_id    BIGINT,\n"
        "    p_product_id INT,\n"
        "    p_quantity   INT,\n"
        "    OUT p_order_id BIGINT\n"
        ")\n"
        "LANGUAGE plpgsql\n"
        "AS $$\n"
        "DECLARE\n"
        "    v_price NUMERIC(10,2);\n"
        "BEGIN\n"
        "    SELECT price INTO v_price FROM demo.products WHERE id = p_product_id;\n"
        "    IF v_price IS NULL THEN\n"
        "        RAISE EXCEPTION 'missing: %', p_product_id;\n"
        "    END IF;\n"
        "    INSERT INTO demo.orders (user_id, status, total)\n"
        "    VALUES (p_user_id, 'pending', v_price * p_quantity)\n"
        "    RETURNING id INTO p_order_id;\n"
        "END;\n"
        "$$;\n"
        "\n\n");
    for (int i = 1; i <= 15; ++i)
        sql += QStringLiteral("SELECT %1 AS post_col_%1;\n").arg(i);
    return sql;
}
} // namespace

class SqlOutlineSyncTest final : public QObject {
    Q_OBJECT

private slots:
    void clickingOutlineNodeCentersWholeStatementInViewport() {
        auto *editor = new SqlEditor;
        auto *toggle = new QToolButton;
        SqlEditorArea area(editor, toggle, true);
        toggle->setParent(&area);
        editor->setMinimumHeight(560);
        area.resize(960, 700);
        area.show();
        QTest::qWait(20);

        auto *tree = area.findChild<QTreeWidget *>(QStringLiteral("sqlOutlineTree"));
        QVERIFY(tree != nullptr);

        editor->setDiagnosticContext(DatabaseKind::PostgreSQL);
        const QString sql = buildSampleScript();
        editor->setPlainText(sql);
        QTRY_VERIFY_WITH_TIMEOUT(tree->isEnabled() && tree->topLevelItemCount() > 10, 6000);
        QApplication::processEvents();

        auto *procItem = findItemContaining(tree, QStringLiteral("CREATE PROCEDURE"));
        QVERIFY2(procItem != nullptr, "Expected CREATE PROCEDURE outline node");

        const int begin = procItem->data(0, Qt::UserRole).toInt();
        const int end = procItem->data(0, Qt::UserRole + 1).toInt();
        QVERIFY(end > begin);

        tree->setCurrentItem(procItem);
        emit tree->itemClicked(procItem, 0);
        QApplication::processEvents();

        const QTextCursor tc = editor->textCursor();
        QCOMPARE(tc.selectionStart(), begin);
        QCOMPARE(tc.selectionEnd(), end);

        const QRect vp = editor->viewport()->rect();
        QTextCursor startCursor(editor->document());
        startCursor.setPosition(begin);
        QTextCursor endCursor(editor->document());
        endCursor.setPosition(qMax(begin, end - 1));
        const QRect startRect = editor->cursorRect(startCursor);
        const QRect endRect = editor->cursorRect(endCursor);
        QVERIFY2(startRect.top() >= vp.top() - 2, qPrintable(QStringLiteral("startRect.top=%1").arg(startRect.top())));
        QVERIFY2(endRect.bottom() <= vp.bottom() + 2, qPrintable(QStringLiteral("endRect.bottom=%1 vp.bottom=%2").arg(endRect.bottom()).arg(vp.bottom())));
        QCOMPARE(tree->currentItem(), procItem);
    }

    void movingEditorCursorSyncsOutlineSelection() {
        auto *editor = new SqlEditor;
        auto *toggle = new QToolButton;
        SqlEditorArea area(editor, toggle, true);
        toggle->setParent(&area);
        editor->setMinimumHeight(560);
        area.resize(960, 700);
        area.show();
        QTest::qWait(20);

        auto *tree = area.findChild<QTreeWidget *>(QStringLiteral("sqlOutlineTree"));
        QVERIFY(tree != nullptr);

        editor->setDiagnosticContext(DatabaseKind::PostgreSQL);
        const QString sql = buildSampleScript();
        editor->setPlainText(sql);
        QTRY_VERIFY_WITH_TIMEOUT(tree->isEnabled() && tree->topLevelItemCount() > 10, 6000);
        tree->collapseAll();
        QApplication::processEvents();

        // 1. Move cursor into a child INSERT INTO inside the procedure -> expands parent and selects child!
        const int insertPos = sql.indexOf(QStringLiteral("INSERT INTO demo.orders"));
        QVERIFY(insertPos >= 0);
        {
            QTextCursor tc(editor->document());
            tc.setPosition(insertPos + 5);
            editor->setTextCursor(tc);
        }
        QTRY_VERIFY_WITH_TIMEOUT(
            tree->currentItem() && tree->currentItem()->text(0).contains(QStringLiteral("INSERT INTO"), Qt::CaseInsensitive),
            3000);
        if (auto *p = tree->currentItem()->parent())
            QVERIFY(p->isExpanded());

        // 2. Move cursor to a top-level SELECT statement -> selects that SELECT node.
        const int postPos = sql.indexOf(QStringLiteral("SELECT 5 AS post_col_5"));
        QVERIFY(postPos >= 0);
        {
            QTextCursor tc(editor->document());
            tc.setPosition(postPos + 3);
            editor->setTextCursor(tc);
        }
        QTRY_VERIFY_WITH_TIMEOUT(
            tree->currentItem() &&
                tree->currentItem()->text(0).contains(QStringLiteral("SELECT"), Qt::CaseInsensitive) &&
                tree->currentItem()->data(0, Qt::UserRole).toInt() <= postPos + 3 &&
                postPos + 3 <= tree->currentItem()->data(0, Qt::UserRole + 1).toInt(),
            3000);

        // 3. Programmatically select whole procedure range (like clicking a Result tab) -> selects procedure node!
        auto *procItem = findItemContaining(tree, QStringLiteral("CREATE PROCEDURE"));
        QVERIFY(procItem != nullptr);
        const int procBegin = procItem->data(0, Qt::UserRole).toInt();
        const int procEnd = procItem->data(0, Qt::UserRole + 1).toInt();
        editor->centerRangeInViewport(procBegin, procEnd, false);
        QTRY_COMPARE_WITH_TIMEOUT(tree->currentItem(), procItem, 3000);

        // 4. Move cursor into blank lines outside any statement -> clears selection cleanly.
        const int blankPos = sql.indexOf(QStringLiteral("\n\nSELECT 1 AS post_col_1"));
        QVERIFY(blankPos >= 0);
        {
            QTextCursor tc(editor->document());
            tc.setPosition(blankPos + 1);
            editor->setTextCursor(tc);
        }
        QTRY_VERIFY_WITH_TIMEOUT(tree->currentItem() == nullptr, 3000);
    }
};

QTEST_MAIN(SqlOutlineSyncTest)
#include "sql_outline_sync_test.moc"
