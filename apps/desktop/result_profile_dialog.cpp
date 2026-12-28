// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "result_profile_dialog.hpp"

#include "components.hpp"
#include "result_model.hpp"
#include "result_profile_host.hpp"
#include "quesail/i18n.hpp"

#include <QMenu>
#include <QPointer>
#include <QTableView>
#include <QVBoxLayout>

namespace quesail::ui {

void openResultProfileDialog(QWidget *parent,
                             ResultProfileWidget::Config config,
                             int initialColumn) {
    auto *dlg = new Dialog(parent);
    dlg->setAttribute(Qt::WA_DeleteOnClose, true);
    dlg->setObjectName(QStringLiteral("resultProfileDialog"));
    const QString title = config.title.isEmpty()
        ? quesail::trText(QStringLiteral("数据剖析"))
        : quesail::trText(QStringLiteral("数据剖析 - %1")).arg(config.title);
    dlg->setWindowTitle(title);
    dlg->resize(1020, 620);

    auto *layout = new QVBoxLayout(dlg);
    layout->setContentsMargins(6, 6, 6, 6);
    config.showCloseButton = true;
    auto *widget = new ResultProfileWidget(std::move(config), dlg);
    QObject::connect(widget, &ResultProfileWidget::closeRequested, dlg, &QDialog::close);
    layout->addWidget(widget, 1);

    if (initialColumn >= 0)
        widget->focusColumn(initialColumn);
    widget->refreshNow();
    dlg->show();
}

void openResultProfileDialogForGrid(
    QTableView *grid,
    int initialColumn,
    std::function<void(int columnIndex, ResultModel::FilterOperator op, const QString &value)> onFilter) {
    if (!grid || !grid->model())
        return;
    const QPointer<QTableView> g(grid);
    ResultProfileWidget::Config cfg;
    cfg.dataProvider = [g](ResultProfileWidget::ScopeMode scope) {
        if (!g || !g->model())
            return quesail::QueryResult{};
        if (auto *rm = dynamic_cast<ResultModel *>(g->model())) {
            return scope == ResultProfileWidget::ScopeMode::FullCache
                ? rm->result()
                : rm->displayedResult();
        }
        return extractBoundedQueryResultFromModel(g->model(), 100000);
    };
    cfg.supportsFullCacheScope = (dynamic_cast<ResultModel *>(grid->model()) != nullptr);
    if (onFilter) {
        cfg.onFilterColumn = std::move(onFilter);
    } else if (auto *rm = dynamic_cast<ResultModel *>(grid->model())) {
        const QPointer<ResultModel> rmPtr(rm);
        cfg.onFilterColumn = [rmPtr](int col, ResultModel::FilterOperator op, const QString &val) {
            if (rmPtr)
                rmPtr->setFilter(ResultModel::Filter{col, op, val});
        };
    }
    cfg.onLocateColumn = [g](int col) {
        if (!g || !g->model() || col < 0 || col >= g->model()->columnCount())
            return;
        const QModelIndex idx = g->model()->index(qMax(0, g->currentIndex().row()), col);
        if (idx.isValid()) {
            g->setCurrentIndex(idx);
            g->scrollTo(idx, QAbstractItemView::PositionAtCenter);
        }
    };
    cfg.onReportReady = [g](const quesail::DatasetProfileReport &rep) {
        if (g)
            setGridHeaderMiniProfiles(g, buildHeaderMiniProfiles(rep));
    };
    openResultProfileDialog(grid, std::move(cfg), initialColumn);
}

void appendResultProfileMenuActions(QMenu &menu,
                                    QTableView *grid,
                                    const QModelIndex &index) {
    if (!grid || !grid->model() || grid->model()->columnCount() <= 0)
        return;
    const int col = index.isValid() ? index.column() : -1;
    if (col >= 0) {
        auto *curAct = addIconAction(menu, QuickActionIcon::Dashboard,
                                     quesail::trText(QStringLiteral("剖析当前列")),
                                     grid, [grid, col] {
                                         openResultProfileDialogForGrid(grid, col);
                                     });
        curAct->setObjectName(QStringLiteral("gridProfileCurrentColumn"));
    }
    auto *allAct = addIconAction(menu, QuickActionIcon::Dashboard,
                                 quesail::trText(QStringLiteral("数据剖析（全部字段）")),
                                 grid, [grid] {
                                     openResultProfileDialogForGrid(grid, -1);
                                 });
    allAct->setObjectName(QStringLiteral("gridProfileAllColumns"));
}

} // namespace quesail::ui
