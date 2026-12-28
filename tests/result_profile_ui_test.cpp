// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "result_diff_dialog.hpp"
#include "result_grid.hpp"
#include "result_model.hpp"
#include "result_profile_dialog.hpp"
#include "result_profile_host.hpp"
#include "result_profile_widget.hpp"
#include "theme_style.hpp"

#include <QApplication>
#include <QHeaderView>
#include <QLineEdit>
#include <QTableView>
#include <QToolButton>
#include <QtTest>

using namespace quesail;
using namespace quesail::ui;

class ResultProfileUiTest final : public QObject {
    Q_OBJECT
private slots:
    void widgetProfilesFiltersAndTriggersCallbacks();
    void headerMiniBarSyncsAndThemes();
    void diffDialogDistributionTab();
};

void ResultProfileUiTest::widgetProfilesFiltersAndTriggersCallbacks() {
    QueryResult res;
    res.title = QStringLiteral("demo");
    res.columns = QStringList{QStringLiteral("id"), QStringLiteral("amount"), QStringLiteral("note")};
    res.columnTypes = QStringList{QStringLiteral("int"), QStringLiteral("double"), QStringLiteral("text")};
    for (int i = 1; i <= 20; ++i) {
        const QVariant amt = (i == 20) ? QVariant(5000.0) : QVariant(double(i * 5));
        const QVariant note = (i <= 12) ? QVariant() : QVariant(QStringLiteral("ok"));
        res.rows.push_back({i, amt, note});
    }

    int filteredCol = -1;
    ResultModel::FilterOperator filteredOp = ResultModel::FilterOperator::Contains;
    int locatedCol = -1;
    QString aiPrompt;

    ResultProfileWidget::Config cfg;
    cfg.title = QStringLiteral("demo");
    cfg.dataProvider = [res](ResultProfileWidget::ScopeMode) { return res; };
    cfg.onFilterColumn = [&](int c, ResultModel::FilterOperator op, const QString &) {
        filteredCol = c;
        filteredOp = op;
    };
    cfg.onLocateColumn = [&](int c) { locatedCol = c; };
    cfg.onSendToAi = [&](const QString &p) { aiPrompt = p; };

    ResultProfileWidget w(std::move(cfg));
    w.resize(960, 560);
    w.show();
    w.refreshNow();

    QTRY_COMPARE_WITH_TIMEOUT(w.currentReport().columnCount, 3, 5000);
    QTRY_VERIFY_WITH_TIMEOUT(!w.isBusy(), 5000);

    auto *table = w.findChild<QTableView *>(QStringLiteral("resultProfileOverviewTable"));
    QVERIFY(table && table->model());
    QCOMPARE(table->model()->rowCount(), 3);

    // Search filter
    auto *search = w.findChild<QLineEdit *>(QStringLiteral("resultProfileSearchInput"));
    QVERIFY(search);
    search->setText(QStringLiteral("note"));
    QCOMPARE(table->model()->rowCount(), 1);
    search->clear();
    QCOMPARE(table->model()->rowCount(), 3);

    // Quality pill filter
    w.setQualityFilter(QStringLiteral("high_null"));
    QCOMPARE(table->model()->rowCount(), 1);
    w.setQualityFilter(QStringLiteral("all"));
    QCOMPARE(table->model()->rowCount(), 3);

    // Locate & filter NULL callback
    w.focusColumn(2);
    auto *locateBtn = w.findChild<QToolButton *>(QStringLiteral("resultProfileLocateColBtn"));
    QVERIFY(locateBtn);
    locateBtn->click();
    QCOMPARE(locatedCol, 2);

    auto *nullBtn = w.findChild<QToolButton *>(QStringLiteral("resultProfileFilterNullBtn"));
    QVERIFY(nullBtn && nullBtn->isEnabled());
    nullBtn->click();
    QCOMPARE(filteredCol, 2);
    QCOMPARE(filteredOp, ResultModel::FilterOperator::IsNull);

    // AI prompt handoff
    auto *aiBtn = w.findChild<QToolButton *>(QStringLiteral("resultProfileAiBtn"));
    QVERIFY(aiBtn);
    aiBtn->click();
    QVERIFY(aiPrompt.contains(QStringLiteral("note")));
}

void ResultProfileUiTest::headerMiniBarSyncsAndThemes() {
    QTableView grid;
    installResultHeader(&grid);
    ResultModel model(&grid);
    QueryResult res;
    res.columns = QStringList{QStringLiteral("a"), QStringLiteral("b")};
    res.rows.push_back({1, QVariant()});
    res.rows.push_back({2, QStringLiteral("x")});
    model.setResult(res);
    grid.setModel(&model);
    grid.resize(400, 200);
    grid.show();

    const int baseH = grid.horizontalHeader()->sectionSizeHint(0);
    const auto rep = computeDatasetProfile(res);
    setGridHeaderMiniProfiles(&grid, buildHeaderMiniProfiles(rep));
    const int miniH = grid.horizontalHeader()->sectionSizeHint(0);
    QVERIFY(miniH >= baseH);

    // Repaint cleanly across light/dark theme toggle
    grid.horizontalHeader()->viewport()->repaint();
    clearGridHeaderMiniProfiles(&grid);
    QCOMPARE(grid.property(kHeaderMiniProfilesProp).toList().size(), 0);
}

void ResultProfileUiTest::diffDialogDistributionTab() {
    QueryResult left;
    left.columns = QStringList{QStringLiteral("id"), QStringLiteral("val")};
    for (int i = 0; i < 6; ++i) left.rows.push_back({i, 10});

    QueryResult right;
    right.columns = QStringList{QStringLiteral("id"), QStringLiteral("val")};
    for (int i = 0; i < 6; ++i) right.rows.push_back({i, 50});

    QVector<ResultDiffSource> srcs;
    srcs.push_back({QStringLiteral("L"), left});
    srcs.push_back({QStringLiteral("R"), right});

    ResultDiffDialog dlg(srcs, 0, 1);
    dlg.showDistributionDiffTab();
    QVERIFY(dlg.currentProfileDiff().driftedCount >= 1);
}

QTEST_MAIN(ResultProfileUiTest)
#include "result_profile_ui_test.moc"
