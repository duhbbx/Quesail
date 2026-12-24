// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "fk_inline_preview_popup.hpp"
#include "grid_batch_edit_dialog.hpp"
#include "quesail/grid_batch_edit.hpp"
#include "quesail/ui_theme.hpp"
#include "theme_style.hpp"

#include <QApplication>
#include <QClipboard>
#include <QComboBox>
#include <QDateTime>
#include <QGuiApplication>
#include <QLabel>
#include <QLineEdit>
#include <QPointer>
#include <QPushButton>
#include <QRegularExpression>
#include <QSet>
#include <QStackedWidget>
#include <QTableWidget>
#include <QUuid>
#include <QtTest>

using namespace quesail;
using namespace quesail::ui;

namespace {

QVector<GridBatchCellInput> makeSampleCells() {
    QVector<GridBatchCellInput> cells;
    cells.append(GridBatchCellInput{0, 1, QVariant(QStringLiteral("  Alpha  ")), QStringLiteral("name")});
    cells.append(GridBatchCellInput{1, 1, QVariant(QStringLiteral("beta_123")), QStringLiteral("name")});
    cells.append(GridBatchCellInput{2, 1, QVariant(), QStringLiteral("name")});
    cells.append(GridBatchCellInput{3, 2, QVariant(QStringLiteral("Alpha")), QStringLiteral("status")});
    return cells;
}

} // namespace

class GridBatchEditTest : public QObject {
    Q_OBJECT

private slots:
    void setLiteralMode() {
        const auto cells = makeSampleCells();
        GridBatchEditOptions opts;
        opts.mode = GridBatchEditMode::SetLiteral;
        opts.literalValue = QStringLiteral("Alpha");

        const auto plan = computeGridBatchEditPlan(cells, opts, DatabaseKind::PostgreSQL);
        QVERIFY(plan.error.isEmpty());
        QVERIFY(!plan.truncated);
        QCOMPARE(int(plan.diffs.size()), 4);
        QCOMPARE(plan.skippedCount, 0);
        // Row 3 already equals "Alpha", so 3 cells change.
        QCOMPARE(plan.changedCount, 3);
        QVERIFY(plan.diffs.at(0).changed);
        QVERIFY(plan.diffs.at(1).changed);
        QVERIFY(plan.diffs.at(2).changed);
        QVERIFY(!plan.diffs.at(3).changed);
        QCOMPARE(plan.diffs.at(2).afterValue.toString(), QStringLiteral("Alpha"));
    }

    void setNullMode() {
        const auto cells = makeSampleCells();
        GridBatchEditOptions opts;
        opts.mode = GridBatchEditMode::SetNull;

        const auto plan = computeGridBatchEditPlan(cells, opts, DatabaseKind::MySQL);
        QVERIFY(plan.error.isEmpty());
        QCOMPARE(plan.changedCount, 3);
        QVERIFY(plan.diffs.at(0).afterValue.isNull());
        QVERIFY(plan.diffs.at(1).afterValue.isNull());
        QVERIFY(!plan.diffs.at(2).changed);
        QVERIFY(plan.diffs.at(2).afterValue.isNull());
    }

    void findReplacePlainAndRegex() {
        const auto cells = makeSampleCells();

        // Plain case-insensitive
        GridBatchEditOptions plain;
        plain.mode = GridBatchEditMode::FindReplace;
        plain.findText = QStringLiteral("alpha");
        plain.replaceText = QStringLiteral("OMEGA");
        plain.caseSensitive = false;
        const auto plainPlan = computeGridBatchEditPlan(cells, plain, DatabaseKind::SQLite);
        QVERIFY(plainPlan.error.isEmpty());
        QCOMPARE(plainPlan.skippedCount, 1);
        QCOMPARE(plainPlan.changedCount, 2);
        QCOMPARE(plainPlan.diffs.at(0).afterValue.toString(), QStringLiteral("  OMEGA  "));
        QCOMPARE(plainPlan.diffs.at(3).afterValue.toString(), QStringLiteral("OMEGA"));
        QVERIFY(plainPlan.diffs.at(2).skipped);

        // Regex with capture group
        GridBatchEditOptions rx;
        rx.mode = GridBatchEditMode::FindReplace;
        rx.useRegex = true;
        rx.findText = QStringLiteral("([a-z]+)_(\\d+)");
        rx.replaceText = QStringLiteral("\\2-\\1");
        const auto rxPlan = computeGridBatchEditPlan(cells, rx, DatabaseKind::PostgreSQL);
        QVERIFY(rxPlan.error.isEmpty());
        QCOMPARE(rxPlan.changedCount, 1);
        QCOMPARE(rxPlan.diffs.at(1).afterValue.toString(), QStringLiteral("123-beta"));

        // Invalid regex error
        GridBatchEditOptions badRx;
        badRx.mode = GridBatchEditMode::FindReplace;
        badRx.useRegex = true;
        badRx.findText = QStringLiteral("[unclosed");
        const auto badPlan = computeGridBatchEditPlan(cells, badRx, DatabaseKind::PostgreSQL);
        QVERIFY(!badPlan.error.isEmpty());
        QCOMPARE(int(badPlan.diffs.size()), 0);

        // Empty find error
        GridBatchEditOptions emptyFind;
        emptyFind.mode = GridBatchEditMode::FindReplace;
        const auto emptyPlan = computeGridBatchEditPlan(cells, emptyFind, DatabaseKind::PostgreSQL);
        QVERIFY(!emptyPlan.error.isEmpty());
    }

    void prefixSuffixAndCaseTransformModes() {
        const auto cells = makeSampleCells();

        GridBatchEditOptions ps;
        ps.mode = GridBatchEditMode::PrefixSuffix;
        ps.prefix = QStringLiteral("pre_");
        ps.suffix = QStringLiteral("_suf");
        const auto psPlan = computeGridBatchEditPlan(cells, ps, DatabaseKind::MySQL);
        QVERIFY(psPlan.error.isEmpty());
        QCOMPARE(psPlan.skippedCount, 1);
        QCOMPARE(psPlan.changedCount, 3);
        QCOMPARE(psPlan.diffs.at(1).afterValue.toString(), QStringLiteral("pre_beta_123_suf"));

        GridBatchEditOptions upper;
        upper.mode = GridBatchEditMode::CaseTransform;
        upper.caseTransform = GridCaseTransform::Upper;
        const auto upperPlan = computeGridBatchEditPlan(cells, upper, DatabaseKind::MySQL);
        QCOMPARE(upperPlan.diffs.at(1).afterValue.toString(), QStringLiteral("BETA_123"));

        GridBatchEditOptions lower;
        lower.mode = GridBatchEditMode::CaseTransform;
        lower.caseTransform = GridCaseTransform::Lower;
        const auto lowerPlan = computeGridBatchEditPlan(cells, lower, DatabaseKind::MySQL);
        QCOMPARE(lowerPlan.diffs.at(3).afterValue.toString(), QStringLiteral("alpha"));

        GridBatchEditOptions trim;
        trim.mode = GridBatchEditMode::CaseTransform;
        trim.caseTransform = GridCaseTransform::Trim;
        const auto trimPlan = computeGridBatchEditPlan(cells, trim, DatabaseKind::MySQL);
        QCOMPARE(trimPlan.diffs.at(0).afterValue.toString(), QStringLiteral("Alpha"));
        QVERIFY(!trimPlan.diffs.at(3).changed);
    }

    void fillNumberSequenceMode() {
        const auto cells = makeSampleCells();

        GridBatchEditOptions intOpts;
        intOpts.mode = GridBatchEditMode::FillNumberSequence;
        intOpts.numberStart = 10.0;
        intOpts.numberStep = 5.0;
        intOpts.numberIntegerFormat = true;
        const auto intPlan = computeGridBatchEditPlan(cells, intOpts, DatabaseKind::PostgreSQL);
        QVERIFY(intPlan.error.isEmpty());
        QCOMPARE(intPlan.diffs.at(0).afterValue.toLongLong(), 10LL);
        QCOMPARE(intPlan.diffs.at(1).afterValue.toLongLong(), 15LL);
        QCOMPARE(intPlan.diffs.at(2).afterValue.toLongLong(), 20LL);
        QCOMPARE(intPlan.diffs.at(3).afterValue.toLongLong(), 25LL);

        GridBatchEditOptions fltOpts;
        fltOpts.mode = GridBatchEditMode::FillNumberSequence;
        fltOpts.numberStart = 1.5;
        fltOpts.numberStep = -0.25;
        fltOpts.numberIntegerFormat = false;
        const auto fltPlan = computeGridBatchEditPlan(cells, fltOpts, DatabaseKind::PostgreSQL);
        QVERIFY(fltPlan.error.isEmpty());
        QVERIFY(qAbs(fltPlan.diffs.at(0).afterValue.toDouble() - 1.5) < 1e-9);
        QVERIFY(qAbs(fltPlan.diffs.at(1).afterValue.toDouble() - 1.25) < 1e-9);
        QVERIFY(qAbs(fltPlan.diffs.at(2).afterValue.toDouble() - 1.0) < 1e-9);
    }

    void fillDateSequenceMode() {
        const auto cells = makeSampleCells();

        GridBatchEditOptions dayOpts;
        dayOpts.mode = GridBatchEditMode::FillDateSequence;
        dayOpts.dateStartIso = QStringLiteral("2026-01-10");
        dayOpts.dateStepAmount = 2;
        dayOpts.dateStepHours = false;
        const auto dayPlan = computeGridBatchEditPlan(cells, dayOpts, DatabaseKind::SQLite);
        QVERIFY(dayPlan.error.isEmpty());
        QCOMPARE(dayPlan.diffs.at(0).afterValue.toString(), QStringLiteral("2026-01-10"));
        QCOMPARE(dayPlan.diffs.at(1).afterValue.toString(), QStringLiteral("2026-01-12"));
        QCOMPARE(dayPlan.diffs.at(2).afterValue.toString(), QStringLiteral("2026-01-14"));

        GridBatchEditOptions hourOpts;
        hourOpts.mode = GridBatchEditMode::FillDateSequence;
        hourOpts.dateStartIso = QStringLiteral("2026-01-10T08:00:00");
        hourOpts.dateStepAmount = 3;
        hourOpts.dateStepHours = true;
        const auto hourPlan = computeGridBatchEditPlan(cells, hourOpts, DatabaseKind::SQLite);
        QVERIFY(hourPlan.error.isEmpty());
        QCOMPARE(hourPlan.diffs.at(0).afterValue.toString(), QStringLiteral("2026-01-10 08:00:00"));
        QCOMPARE(hourPlan.diffs.at(1).afterValue.toString(), QStringLiteral("2026-01-10 11:00:00"));

        GridBatchEditOptions badOpts;
        badOpts.mode = GridBatchEditMode::FillDateSequence;
        badOpts.dateStartIso = QStringLiteral("not-a-date");
        const auto badPlan = computeGridBatchEditPlan(cells, badOpts, DatabaseKind::SQLite);
        QVERIFY(!badPlan.error.isEmpty());
    }

    void fillUuidAndTimestampAndTruncation() {
        QVector<GridBatchCellInput> cells;
        for (int i = 0; i < 12; ++i)
            cells.append(GridBatchCellInput{i, 0, QVariant(QStringLiteral("x")), QStringLiteral("id")});

        GridBatchEditOptions uuidOpts;
        uuidOpts.mode = GridBatchEditMode::FillUuid;
        const auto uuidPlan = computeGridBatchEditPlan(cells, uuidOpts, DatabaseKind::PostgreSQL);
        QVERIFY(uuidPlan.error.isEmpty());
        QSet<QString> seen;
        for (const auto &diff : uuidPlan.diffs) {
            const QString s = diff.afterValue.toString();
            QVERIFY(!s.contains(QLatin1Char('{')));
            QVERIFY(!s.contains(QLatin1Char('}')));
            QVERIFY(!QUuid(s).isNull());
            QVERIFY(!seen.contains(s));
            seen.insert(s);
        }

        GridBatchEditOptions tsOpts;
        tsOpts.mode = GridBatchEditMode::FillCurrentTimestamp;
        tsOpts.useUtcTimestamp = true;
        const auto tsPlan = computeGridBatchEditPlan(cells, tsOpts, DatabaseKind::PostgreSQL);
        QVERIFY(tsPlan.error.isEmpty());
        const QString firstTs = tsPlan.diffs.at(0).afterValue.toString();
        QVERIFY(!firstTs.isEmpty());
        QVERIFY(QDateTime::fromString(firstTs, Qt::ISODate).isValid());
        for (const auto &diff : tsPlan.diffs)
            QCOMPARE(diff.afterValue.toString(), firstTs);

        GridBatchEditOptions truncOpts;
        truncOpts.mode = GridBatchEditMode::SetLiteral;
        truncOpts.literalValue = QStringLiteral("y");
        truncOpts.maxCells = 5;
        const auto truncPlan = computeGridBatchEditPlan(cells, truncOpts, DatabaseKind::SQLite);
        QVERIFY(truncPlan.truncated);
        QCOMPARE(int(truncPlan.diffs.size()), 5);
        QCOMPARE(truncPlan.changedCount, 5);
    }

    void buildFkInlinePreviewSqlDialects() {
        FkJumpTarget target;
        target.constraintName = QStringLiteral("fk_orders_user");
        target.sourceTable = QStringLiteral("orders");
        target.sourceColumn = QStringLiteral("user_id");
        target.targetSchema = QStringLiteral("app");
        target.targetTable = QStringLiteral("users");
        target.targetColumn = QStringLiteral("id");
        target.filterSql = QStringLiteral("id = 42");

        const QString mysqlSql = buildFkInlinePreviewSql(target, DatabaseKind::MySQL);
        QCOMPARE(mysqlSql, QStringLiteral("SELECT * FROM `app`.`users` WHERE id = 42 LIMIT 1"));

        const QString pgSql = buildFkInlinePreviewSql(target, DatabaseKind::PostgreSQL);
        QCOMPARE(pgSql, QStringLiteral("SELECT * FROM \"app\".\"users\" WHERE id = 42 LIMIT 1"));

        const QString sqliteSql = buildFkInlinePreviewSql(target, DatabaseKind::SQLite);
        QCOMPARE(sqliteSql, QStringLiteral("SELECT * FROM \"app\".\"users\" WHERE id = 42 LIMIT 1"));

        const QString mssqlSql = buildFkInlinePreviewSql(target, DatabaseKind::SQLServer);
        QCOMPARE(mssqlSql, QStringLiteral("SELECT TOP 1 * FROM [app].[users] WHERE id = 42"));

        const DatabaseKind fetchFirstKinds[] = {
            DatabaseKind::Oracle,
            DatabaseKind::Db2,
            DatabaseKind::Derby,
            DatabaseKind::Firebird,
            DatabaseKind::Dameng,
            DatabaseKind::YashanDb
        };
        for (const auto kind : fetchFirstKinds) {
            const QString sql = buildFkInlinePreviewSql(target, kind);
            QVERIFY2(sql.endsWith(QStringLiteral("FETCH FIRST 1 ROW ONLY")), qPrintable(sql));
            QVERIFY(sql.contains(QStringLiteral("WHERE id = 42")));
        }

        // Strips accidental leading WHERE
        FkJumpTarget withWhere = target;
        withWhere.filterSql = QStringLiteral("WHERE id = 7");
        QCOMPARE(buildFkInlinePreviewSql(withWhere, DatabaseKind::PostgreSQL),
                 QStringLiteral("SELECT * FROM \"app\".\"users\" WHERE id = 7 LIMIT 1"));

        // Empty table returns empty SQL
        FkJumpTarget emptyTable;
        QVERIFY(buildFkInlinePreviewSql(emptyTable, DatabaseKind::SQLite).isEmpty());
    }

    void formatFkPreviewSummaryTests() {
        QueryResult empty;
        QVERIFY(formatFkPreviewSummary(empty).isEmpty());

        QueryResult res;
        res.columns = QStringList{
            QStringLiteral("id"),
            QStringLiteral("name"),
            QStringLiteral("note"),
            QStringLiteral("avatar"),
            QStringLiteral("extra")
        };
        res.rows.append(QVector<QVariant>{
            QVariant(42),
            QVariant(),
            QVariant(QStringLiteral("line1\nline2_abcdefghij")),
            QVariant(QByteArray(16, '\x01')),
            QVariant(QStringLiteral("ignored"))
        });

        const auto fields = formatFkPreviewSummary(res, 4, 10);
        QCOMPARE(int(fields.size()), 4);
        QCOMPARE(fields.at(0).name, QStringLiteral("id"));
        QCOMPARE(fields.at(0).displayValue, QStringLiteral("42"));
        QVERIFY(!fields.at(0).isNull);

        QVERIFY(fields.at(1).isNull);
        QCOMPARE(fields.at(1).displayValue, QStringLiteral("NULL"));

        QVERIFY(!fields.at(2).displayValue.contains(QLatin1Char('\n')));
        QVERIFY(int(fields.at(2).displayValue.size()) <= 10);

        QVERIFY(fields.at(3).displayValue.contains(QStringLiteral("16")));
    }

    void batchEditDialogOffscreenAndThemes() {
        const auto cells = makeSampleCells();
        GridBatchEditDialog dialog(cells, DatabaseKind::PostgreSQL);
        dialog.show();
        QTest::qWait(10);

        auto *modeSelect = dialog.findChild<QComboBox *>(QStringLiteral("batchEditModeSelect"));
        auto *table = dialog.findChild<QTableWidget *>(QStringLiteral("batchEditDiffTable"));
        auto *badge = dialog.findChild<QLabel *>(QStringLiteral("batchEditSummaryBadge"));
        auto *applyBtn = dialog.findChild<QPushButton *>(QStringLiteral("batchEditApplyButton"));
        QVERIFY(modeSelect != nullptr);
        QVERIFY(table != nullptr);
        QVERIFY(badge != nullptr);
        QVERIFY(applyBtn != nullptr);
        QCOMPARE(modeSelect->count(), 9);
        QCOMPARE(table->rowCount(), 4);

        // Switch to SetNull
        modeSelect->setCurrentIndex(static_cast<int>(GridBatchEditMode::SetNull));
        QCOMPARE(dialog.resultPlan().changedCount, 3);
        QVERIFY(applyBtn->isEnabled());

        // Cycle through all 4 built-in themes
        const QStringList themes = QStringList{
            QStringLiteral("light"),
            QStringLiteral("dark"),
            QStringLiteral("light-yellow"),
            QStringLiteral("light-green")
        };
        for (const auto &themeId : themes) {
            quesail::setCurrentThemeId(themeId);
            applyTheme(&dialog);
            notifyThemeRefreshes();
            QTest::qWait(5);
        }
        quesail::setCurrentThemeId(QStringLiteral("light"));
        dialog.close();
    }

    void fkInlinePreviewPopupOffscreenAndThemes() {
        FkJumpTarget target;
        target.constraintName = QStringLiteral("fk_orders_user");
        target.sourceTable = QStringLiteral("orders");
        target.sourceColumn = QStringLiteral("user_id");
        target.targetSchema = QStringLiteral("public");
        target.targetTable = QStringLiteral("users");
        target.targetColumn = QStringLiteral("id");
        target.filterSql = QStringLiteral("\"id\" = 42");

        ConnectionProfile profile;
        profile.driver = DatabaseKind::PostgreSQL;

        bool openedTab = false;
        QPointer<FkInlinePreviewPopup> popup = new FkInlinePreviewPopup(
            target,
            profile,
            {},
            [&openedTab](const FkJumpTarget &jumped) {
                openedTab = (jumped.targetTable == QStringLiteral("users"));
            });
        popup->popupAt(QPoint(100, 100));
        QTest::qWait(10);

        auto *stack = popup->findChild<QStackedWidget *>(QStringLiteral("fkPreviewContentStack"));
        auto *table = popup->findChild<QTableWidget *>(QStringLiteral("fkPreviewFieldsTable"));
        auto *copyBtn = popup->findChild<QPushButton *>(QStringLiteral("fkPreviewCopyKeyButton"));
        auto *openBtn = popup->findChild<QPushButton *>(QStringLiteral("fkPreviewOpenTabButton"));
        QVERIFY(stack != nullptr);
        QVERIFY(table != nullptr);
        QVERIFY(copyBtn != nullptr);
        QVERIFY(openBtn != nullptr);
        QCOMPARE(stack->currentIndex(), 0); // Loading

        // Apply error state
        QueryResult errRes;
        popup->applyResult(errRes, QStringLiteral("permission denied"));
        QCOMPARE(stack->currentIndex(), 3);

        // Apply empty state
        QueryResult emptyRes;
        emptyRes.columns = QStringList{QStringLiteral("id")};
        popup->applyResult(emptyRes);
        QCOMPARE(stack->currentIndex(), 2);

        // Apply data state
        QueryResult dataRes;
        dataRes.columns = QStringList{QStringLiteral("id"), QStringLiteral("email")};
        dataRes.rows.append(QVector<QVariant>{QVariant(42), QVariant(QStringLiteral("a@example.com"))});
        popup->applyResult(dataRes);
        QCOMPARE(stack->currentIndex(), 1);
        QCOMPARE(table->rowCount(), 2);

        // Verify copy key button
        copyBtn->click();
        if (QClipboard *cb = QGuiApplication::clipboard())
            QCOMPARE(cb->text(), QStringLiteral("42"));

        // Cycle 4 built-in themes
        const QStringList themes = QStringList{
            QStringLiteral("light"),
            QStringLiteral("dark"),
            QStringLiteral("light-yellow"),
            QStringLiteral("light-green")
        };
        for (const auto &themeId : themes) {
            quesail::setCurrentThemeId(themeId);
            applyTheme(popup.data());
            notifyThemeRefreshes();
            QTest::qWait(5);
        }
        quesail::setCurrentThemeId(QStringLiteral("light"));

        // Open in new tab callback closes and deletes popup
        openBtn->click();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QVERIFY(openedTab);
        QVERIFY(popup.isNull());
    }
};

QTEST_MAIN(GridBatchEditTest)
#include "grid_batch_edit_test.moc"
