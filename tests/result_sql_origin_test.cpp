// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "editor.hpp"
#include "query_pane.hpp"
#include "quesail/sql_editor_helpers.hpp"
#include "theme_style.hpp"

#include <QAbstractButton>
#include <QApplication>
#include <QClipboard>
#include <QGuiApplication>
#include <QTabWidget>
#include <QTest>
#include <QTextCursor>
#include <QToolButton>

namespace {

quesail::QueryStatementTrace makeTrace(const QString &fullSql, const QString &stmt, int index) {
    const int begin = int(fullSql.indexOf(stmt));
    return quesail::QueryStatementTrace{index, begin, begin + int(stmt.size()), stmt};
}

} // namespace

class ResultSqlOriginTest final : public QObject {
    Q_OBJECT

private slots:
    void sanitizesDecorativeCommentTitles() {
        QCOMPARE(quesail::extractLeadingSqlCommentTitle(
                     QStringLiteral("-- ---------- 1. OVERLAPS：时间区间重叠判断 ----------\nSELECT 1")),
                 QStringLiteral("1. OVERLAPS：时间区间重叠判断"));
        QCOMPARE(quesail::extractLeadingSqlCommentTitle(
                     QStringLiteral("-- ---------- 20. 对象查看验证 ----------\nSELECT 1")),
                 QStringLiteral("20. 对象查看验证"));
        QCOMPARE(quesail::extractLeadingSqlCommentTitle(
                     QStringLiteral("-- ===== 订单汇总 =====\nSELECT 1")),
                 QStringLiteral("订单汇总"));
        QCOMPARE(quesail::extractLeadingSqlCommentTitle(
                     QStringLiteral("/*  sdfaf  */\nSELECT 1")),
                 QStringLiteral("sdfaf"));
        QCOMPARE(quesail::extractLeadingSqlCommentTitle(
                     QStringLiteral("/*\n * *** 今日营收 ***\n * 备注\n */\nSELECT 1")),
                 QStringLiteral("今日营收"));
        QCOMPARE(quesail::extractLeadingSqlCommentTitle(
                     QStringLiteral("-- --- 仅装饰线 ---\n-- ========\nSELECT 1")),
                 QStringLiteral("仅装饰线"));
        QVERIFY(quesail::extractLeadingSqlCommentTitle(
                    QStringLiteral("-- ========\n-- --------\nSELECT 1")).isEmpty());
        QCOMPARE(quesail::extractLeadingSqlCommentTitle(
                     QStringLiteral("-- C++ 接口统计\nSELECT 1")),
                 QStringLiteral("C++ 接口统计"));
        QCOMPARE(quesail::extractLeadingSqlCommentTitle(
                     QStringLiteral("-- 工单头表\nSELECT * FROM wo")),
                 QStringLiteral("工单头表"));
        QCOMPARE(quesail::extractLeadingSqlCommentTitle(
                     QStringLiteral("#测试\nSELECT 1;")),
                 QStringLiteral("测试"));
        QCOMPARE(quesail::extractLeadingSqlCommentTitle(
                     QStringLiteral("-- ========\n/* 今日订单 */\nSELECT 1")),
                 QStringLiteral("今日订单"));
        QVERIFY(quesail::extractLeadingSqlCommentTitle(QStringLiteral("SELECT 1")).isEmpty());
    }

    void originBarDrawerCopyLocateFallbackAndPin() {
        QWidget host;
        host.resize(1100, 760);
        quesail::ui::applyTheme(&host);
        auto *lay = new QVBoxLayout(&host);
        lay->setContentsMargins(0, 0, 0, 0);
        QueryPane pane({}, quesail::WorkspaceTabKind::Query);
        lay->addWidget(&pane);
        host.show();
        QApplication::processEvents();

        QStringList lines;
        for (int i = 0; i < 65; ++i)
            lines << QStringLiteral("-- filler %1").arg(i + 1);
        const QString sel1 = QStringLiteral("SELECT id, name\nFROM demo_orders\nWHERE status = 'paid';");
        const QString sel2 = QStringLiteral("/*  summary query  */\nSELECT COUNT(*) AS cnt\nFROM demo_orders;");
        lines[12] = QStringLiteral("-- ---------- 1. OVERLAPS：时间区间重叠判断 ----------\n") + sel1;
        lines[45] = sel2;
        const QString fullSql = lines.join(QLatin1Char('\n'));
        pane.editor->setPlainText(fullSql);
        pane.editor->moveCursor(QTextCursor::Start);

        const QString stmt1Full = QStringLiteral("-- ---------- 1. OVERLAPS：时间区间重叠判断 ----------\n") + sel1;
        quesail::QueryOutcome outcome;
        outcome.statementTrace = {
            makeTrace(fullSql, stmt1Full, 0),
            makeTrace(fullSql, sel2, 1),
        };
        quesail::QueryResult r1;
        r1.statementIndex = 0;
        r1.title = quesail::extractLeadingSqlCommentTitle(stmt1Full);
        r1.columns = {QStringLiteral("id"), QStringLiteral("name")};
        r1.rows = {{1, QStringLiteral("alpha")}};
        quesail::QueryResult r2;
        r2.statementIndex = 1;
        r2.title = quesail::extractLeadingSqlCommentTitle(sel2);
        r2.columns = {QStringLiteral("cnt")};
        r2.rows = {{42}};
        outcome.results = {r1, r2};
        outcome.result = r2;
        outcome.executedStatements = 2;

        QueryMessageSource src{pane.editor->document(), pane.editor->document()->revision(), 0, int(fullSql.size())};
        pane.applyOutcome(outcome, QStringLiteral("ok"), nullptr, src);
        QApplication::processEvents();

        // Tab titles are sanitized and tooltips show line + SQL preview.
        QCOMPARE(pane.resultTabs->tabText(0), QStringLiteral("1. OVERLAPS：时间区间重叠判断"));
        QCOMPARE(pane.resultTabs->tabText(1), QStringLiteral("summary query"));
        QVERIFY(pane.resultTabs->tabToolTip(0).contains(QStringLiteral("13")));
        QVERIFY(pane.resultTabs->tabToolTip(0).contains(QStringLiteral("demo_orders")));
        QVERIFY(pane.resultTabs->tabToolTip(1).contains(QStringLiteral("COUNT(*)")));

        auto *primaryPage = qobject_cast<QueryResultPage *>(pane.resultTabs->widget(0));
        QVERIFY(primaryPage && primaryPage->sqlOriginBar);
        QVERIFY(primaryPage->sqlOriginBar->isVisible());
        auto *linePill = primaryPage->sqlOriginBar->findChild<QToolButton *>(QStringLiteral("resultSqlLinePill"));
        auto *inspectBtn = primaryPage->sqlOriginBar->findChild<QToolButton *>(QStringLiteral("resultInspectSqlBtn"));
        auto *copyBtn = primaryPage->sqlOriginBar->findChild<QToolButton *>(QStringLiteral("resultCopySqlBtn"));
        auto *locateBtn = primaryPage->sqlOriginBar->findChild<QToolButton *>(QStringLiteral("resultLocateSqlBtn"));
        auto *drawerView = primaryPage->sqlOriginDrawer->findChild<SqlReadOnlyView *>(QStringLiteral("resultOriginSqlView"));
        QVERIFY(linePill && inspectBtn && copyBtn && locateBtn && drawerView);
        QVERIFY(linePill->text().contains(QStringLiteral("13")));

        // Toggle inline SQL drawer.
        QVERIFY(!primaryPage->sqlOriginDrawer->isVisible());
        inspectBtn->click();
        QApplication::processEvents();
        QVERIFY(primaryPage->sqlOriginDrawer->isVisible());
        QVERIFY(drawerView->sourceSql().contains(QStringLiteral("WHERE status = 'paid'")));
        inspectBtn->click();
        QApplication::processEvents();
        QVERIFY(!primaryPage->sqlOriginDrawer->isVisible());

        // Copy SQL button copies full executed statement.
        copyBtn->click();
        QCOMPARE(QGuiApplication::clipboard()->text(), stmt1Full);

        // Switching to secondary tab materializes its origin bar.
        pane.resultTabs->setCurrentIndex(1);
        QApplication::processEvents();
        auto *secondaryPage = qobject_cast<QueryResultPage *>(pane.resultTabs->widget(1));
        QVERIFY(secondaryPage && secondaryPage->initialized && secondaryPage->sqlOriginBar);
        QVERIFY(secondaryPage->sqlOriginBar->isVisible());

        // Explicit locate un-maximizes maximized result panel and selects SQL.
        pane.setResultPanelMaximized(true);
        QApplication::processEvents();
        QVERIFY(pane.resultPanelMaximized);
        auto *secLocateBtn = secondaryPage->sqlOriginBar->findChild<QToolButton *>(QStringLiteral("resultLocateSqlBtn"));
        QVERIFY(secLocateBtn);
        secLocateBtn->click();
        QApplication::processEvents();
        QVERIFY(!pane.resultPanelMaximized);
        QVERIFY(pane.editor->textCursor().selectedText().contains(QStringLiteral("COUNT(*)")));

        // Pinning preserves statement snapshot and origin bar.
        auto *pinBtn = secondaryPage->pinBtn;
        QVERIFY(pinBtn);
        pinBtn->click();
        QApplication::processEvents();
        auto *pinnedPage = qobject_cast<QueryResultPage *>(pane.resultTabs->currentWidget());
        QVERIFY(pinnedPage && pinnedPage->isPinned && pinnedPage->sqlOriginBar);
        QVERIFY(pinnedPage->sqlOriginBar->isVisible());
        QVERIFY(pinnedPage->statementSql.contains(QStringLiteral("COUNT(*)")));

        // Editing editor (revision change) still locates via text-search fallback.
        pane.editor->moveCursor(QTextCursor::Start);
        pane.editor->textCursor().insertText(QStringLiteral("\n\n\n\n\n"));
        pane.resultTabs->setCurrentIndex(0);
        QApplication::processEvents();
        locateBtn->click();
        QApplication::processEvents();
        QVERIFY(pane.editor->textCursor().selectedText().contains(QStringLiteral("WHERE status = 'paid'")));

        // Deleting statement from editor causes explicit locate to auto-expand the SQL snapshot drawer.
        pane.editor->setPlainText(QStringLiteral("SELECT 999;"));
        QApplication::processEvents();
        locateBtn->click();
        QApplication::processEvents();
        QVERIFY(primaryPage->sqlOriginDrawer->isVisible());
        QVERIFY(inspectBtn->isChecked());
    }
};

QTEST_MAIN(ResultSqlOriginTest)
#include "result_sql_origin_test.moc"
