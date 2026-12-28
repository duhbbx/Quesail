// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "components.hpp"
#include "quesail/result_pivot.hpp"
#include "quesail/types.hpp"

class ChartViewWidget;
class QCheckBox;
class QLabel;
class QStandardItemModel;
class QTableView;

namespace quesail::ui {

class ResultPivotDialog final : public Dialog {
    Q_OBJECT

public:
    explicit ResultPivotDialog(const quesail::QueryResult &source,
                               const QString &title = {},
                               const QString &tableName = {},
                               QWidget *parent = nullptr);

    void applyRecommendedSpec();
    quesail::PivotResult currentPivotResult() const { return lastResult_; }
    QString equivalentSql() const { return lastResult_.equivalentSql; }

private:
    void populateSelectors();
    void recompute();
    void updateTableModel(const quesail::PivotResult &res);
    quesail::PivotSpec currentSpec() const;

    quesail::QueryResult source_;
    QString tableName_;
    quesail::PivotResult lastResult_;

    Select *rowDim1_ = nullptr;
    Select *rowDim2_ = nullptr;
    Select *pivotDim_ = nullptr;
    Select *valueCol_ = nullptr;
    Select *aggSelect_ = nullptr;
    QCheckBox *totalsCheck_ = nullptr;
    QCheckBox *sortDescCheck_ = nullptr;
    PushButton *recommendBtn_ = nullptr;

    QTableView *tableView_ = nullptr;
    QStandardItemModel *tableModel_ = nullptr;
    ChartViewWidget *chartView_ = nullptr;
    QLabel *summaryLabel_ = nullptr;
};

void openResultPivotDialog(QWidget *parent,
                           const quesail::QueryResult &source,
                           const QString &title = {},
                           const QString &tableName = {});

} // namespace quesail::ui
