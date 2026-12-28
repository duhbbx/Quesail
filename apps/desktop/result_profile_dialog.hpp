// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "result_profile_widget.hpp"

#include <QModelIndex>
#include <functional>

class QMenu;
class QTableView;
class QWidget;

namespace quesail::ui {

void openResultProfileDialog(QWidget *parent,
                             ResultProfileWidget::Config config,
                             int initialColumn = -1);

void openResultProfileDialogForGrid(
    QTableView *grid,
    int initialColumn = -1,
    std::function<void(int columnIndex, ResultModel::FilterOperator op, const QString &value)> onFilter = {});

void appendResultProfileMenuActions(QMenu &menu,
                                    QTableView *grid,
                                    const QModelIndex &index);

} // namespace quesail::ui
