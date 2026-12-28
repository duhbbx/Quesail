// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "result_pivot_dialog.hpp"
#include "chart_view_widget.hpp"
#include "quesail/i18n.hpp"
#include "theme_style.hpp"

#include <QCheckBox>
#include <QClipboard>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QSignalBlocker>
#include <QSplitter>
#include <QStandardItem>
#include <QStandardItemModel>
#include <QTableView>
#include <QVBoxLayout>
#include <cmath>

namespace quesail::ui {
namespace {

QString formatPivotCell(const QVariant &v) {
    if (!v.isValid() || v.isNull())
        return {};
    if (v.userType() == QMetaType::Double || v.userType() == QMetaType::Float) {
        const double d = v.toDouble();
        if (std::floor(d) == d && std::fabs(d) < 1e15)
            return QString::number(qint64(d));
        return QString::number(d, 'f', 2);
    }
    return v.toString();
}

} // namespace

ResultPivotDialog::ResultPivotDialog(const quesail::QueryResult &source,
                                     const QString &title,
                                     const QString &tableName,
                                     QWidget *parent)
    : Dialog(parent), source_(source), tableName_(tableName) {
    setObjectName(QStringLiteral("resultPivotDialog"));
    const QString winTitle = title.isEmpty()
        ? quesail::trText(QStringLiteral("透视与聚合分析"))
        : quesail::trText(QStringLiteral("透视与聚合 · %1")).arg(title);
    setWindowTitle(winTitle);
    resize(980, 680);

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(14, 12, 14, 12);
    root->setSpacing(10);

    auto *controls = new QHBoxLayout;
    controls->setSpacing(8);

    rowDim1_ = new Select(this);
    rowDim1_->setObjectName(QStringLiteral("pivotRowDim1"));
    rowDim2_ = new Select(this);
    rowDim2_->setObjectName(QStringLiteral("pivotRowDim2"));
    pivotDim_ = new Select(this);
    pivotDim_->setObjectName(QStringLiteral("pivotColumnDim"));
    valueCol_ = new Select(this);
    valueCol_->setObjectName(QStringLiteral("pivotValueCol"));
    aggSelect_ = new Select(this);
    aggSelect_->setObjectName(QStringLiteral("pivotAggSelect"));

    for (auto agg : {quesail::PivotAggregation::Sum,
                     quesail::PivotAggregation::Count,
                     quesail::PivotAggregation::CountDistinct,
                     quesail::PivotAggregation::Avg,
                     quesail::PivotAggregation::Min,
                     quesail::PivotAggregation::Max}) {
        aggSelect_->addItem(quesail::pivotAggregationLabel(agg), int(agg));
    }

    auto addLabeled = [&](const QString &lblText, QWidget *w) {
        auto *lbl = new QLabel(lblText, this);
        lbl->setObjectName(QStringLiteral("muted"));
        controls->addWidget(lbl);
        controls->addWidget(w);
    };
    addLabeled(quesail::trText(QStringLiteral("行维度")), rowDim1_);
    addLabeled(quesail::trText(QStringLiteral("次维度")), rowDim2_);
    addLabeled(quesail::trText(QStringLiteral("列透视")), pivotDim_);
    addLabeled(quesail::trText(QStringLiteral("数值列")), valueCol_);
    addLabeled(quesail::trText(QStringLiteral("聚合")), aggSelect_);
    controls->addStretch(1);
    root->addLayout(controls);

    auto *optsRow = new QHBoxLayout;
    optsRow->setSpacing(12);
    totalsCheck_ = new QCheckBox(quesail::trText(QStringLiteral("显示合计行/列")), this);
    totalsCheck_->setObjectName(QStringLiteral("pivotTotalsCheck"));
    totalsCheck_->setChecked(true);
    sortDescCheck_ = new QCheckBox(quesail::trText(QStringLiteral("按汇总值降序")), this);
    sortDescCheck_->setObjectName(QStringLiteral("pivotSortDescCheck"));
    sortDescCheck_->setChecked(true);
    recommendBtn_ = new PushButton(quesail::trText(QStringLiteral("智能推荐")), this);
    recommendBtn_->setObjectName(QStringLiteral("pivotRecommendBtn"));
    optsRow->addWidget(totalsCheck_);
    optsRow->addWidget(sortDescCheck_);
    optsRow->addStretch(1);
    optsRow->addWidget(recommendBtn_);
    root->addLayout(optsRow);

    auto *splitter = new QSplitter(Qt::Vertical, this);
    splitter->setChildrenCollapsible(false);

    tableView_ = new QTableView(splitter);
    tableView_->setObjectName(QStringLiteral("pivotResultTable"));
    tableView_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    tableView_->setAlternatingRowColors(true);
    tableView_->setSelectionBehavior(QAbstractItemView::SelectItems);
    tableView_->horizontalHeader()->setStretchLastSection(false);
    tableView_->verticalHeader()->setDefaultSectionSize(24);
    tableModel_ = new QStandardItemModel(tableView_);
    tableView_->setModel(tableModel_);
    splitter->addWidget(tableView_);

    chartView_ = new ChartViewWidget(splitter);
    chartView_->setObjectName(QStringLiteral("pivotChartView"));
    chartView_->setMinimumHeight(210);
    splitter->addWidget(chartView_);
    splitter->setSizes(QList<int>{320, 240});
    root->addWidget(splitter, 1);

    auto *footer = new QHBoxLayout;
    footer->setSpacing(8);
    summaryLabel_ = new QLabel(this);
    summaryLabel_->setObjectName(QStringLiteral("muted"));
    footer->addWidget(summaryLabel_, 1);

    auto *copyMdBtn = new PushButton(quesail::trText(QStringLiteral("复制 Markdown")), this);
    copyMdBtn->setObjectName(QStringLiteral("pivotCopyMarkdown"));
    auto *copyCsvBtn = new PushButton(quesail::trText(QStringLiteral("复制 CSV")), this);
    copyCsvBtn->setObjectName(QStringLiteral("pivotCopyCsv"));
    auto *copySqlBtn = new PushButton(quesail::trText(QStringLiteral("复制 GROUP BY SQL")), this);
    copySqlBtn->setObjectName(QStringLiteral("pivotCopySql"));
    auto *closeBtn = new PushButton(quesail::trText(QStringLiteral("关闭")), this);
    closeBtn->setObjectName(QStringLiteral("pivotCloseBtn"));
    footer->addWidget(copyMdBtn);
    footer->addWidget(copyCsvBtn);
    footer->addWidget(copySqlBtn);
    footer->addWidget(closeBtn);
    root->addLayout(footer);

    populateSelectors();
    applyRecommendedSpec();

    auto triggerRecompute = [this] { recompute(); };
    connect(rowDim1_, qOverload<int>(&QComboBox::currentIndexChanged), this, triggerRecompute);
    connect(rowDim2_, qOverload<int>(&QComboBox::currentIndexChanged), this, triggerRecompute);
    connect(pivotDim_, qOverload<int>(&QComboBox::currentIndexChanged), this, triggerRecompute);
    connect(valueCol_, qOverload<int>(&QComboBox::currentIndexChanged), this, triggerRecompute);
    connect(aggSelect_, qOverload<int>(&QComboBox::currentIndexChanged), this, triggerRecompute);
    connect(totalsCheck_, &QCheckBox::toggled, this, triggerRecompute);
    connect(sortDescCheck_, &QCheckBox::toggled, this, triggerRecompute);
    connect(recommendBtn_, &QPushButton::clicked, this, &ResultPivotDialog::applyRecommendedSpec);

    connect(copyMdBtn, &QPushButton::clicked, this, [this] {
        if (auto *cb = QGuiApplication::clipboard())
            cb->setText(quesail::pivotTableToMarkdown(lastResult_.table));
    });
    connect(copyCsvBtn, &QPushButton::clicked, this, [this] {
        if (auto *cb = QGuiApplication::clipboard())
            cb->setText(quesail::pivotTableToCsv(lastResult_.table));
    });
    connect(copySqlBtn, &QPushButton::clicked, this, [this] {
        if (auto *cb = QGuiApplication::clipboard())
            cb->setText(lastResult_.equivalentSql);
    });
    connect(closeBtn, &QPushButton::clicked, this, &QDialog::close);
}

void ResultPivotDialog::populateSelectors() {
    const QSignalBlocker b1(rowDim1_), b2(rowDim2_), b3(pivotDim_), b4(valueCol_);
    rowDim1_->clear();
    rowDim2_->clear();
    pivotDim_->clear();
    valueCol_->clear();

    rowDim2_->addItem(quesail::trText(QStringLiteral("无")), -1);
    pivotDim_->addItem(quesail::trText(QStringLiteral("无")), -1);
    for (int i = 0; i < int(source_.columns.size()); ++i) {
        const QString &name = source_.columns.at(i);
        rowDim1_->addItem(name, i);
        rowDim2_->addItem(name, i);
        pivotDim_->addItem(name, i);
        valueCol_->addItem(name, i);
    }
}

void ResultPivotDialog::applyRecommendedSpec() {
    const quesail::PivotSpec spec = quesail::recommendPivotSpec(source_);
    {
        const QSignalBlocker b1(rowDim1_), b2(rowDim2_), b3(pivotDim_), b4(valueCol_), b5(aggSelect_);
        if (!spec.rowColumns.isEmpty())
            rowDim1_->setCurrentIndex(qMax(0, rowDim1_->findData(spec.rowColumns.first())));
        rowDim2_->setCurrentIndex(spec.rowColumns.size() > 1 ? qMax(0, rowDim2_->findData(spec.rowColumns.at(1))) : 0);
        pivotDim_->setCurrentIndex(spec.pivotColumn >= 0 ? qMax(0, pivotDim_->findData(spec.pivotColumn)) : 0);
        if (spec.valueColumn >= 0)
            valueCol_->setCurrentIndex(qMax(0, valueCol_->findData(spec.valueColumn)));
        aggSelect_->setCurrentIndex(qMax(0, aggSelect_->findData(int(spec.agg))));
    }
    recompute();
}

quesail::PivotSpec ResultPivotDialog::currentSpec() const {
    quesail::PivotSpec spec;
    const int d1 = rowDim1_->currentData().toInt();
    const int d2 = rowDim2_->currentData().toInt();
    if (d1 >= 0)
        spec.rowColumns.append(d1);
    if (d2 >= 0 && d2 != d1)
        spec.rowColumns.append(d2);
    spec.pivotColumn = pivotDim_->currentData().toInt();
    spec.valueColumn = valueCol_->currentData().toInt();
    spec.agg = static_cast<quesail::PivotAggregation>(aggSelect_->currentData().toInt());
    spec.showRowTotals = totalsCheck_->isChecked();
    spec.showColumnTotals = totalsCheck_->isChecked();
    spec.sortByValueDesc = sortDescCheck_->isChecked();
    return spec;
}

void ResultPivotDialog::recompute() {
    lastResult_ = quesail::computeResultPivot(source_, currentSpec(), tableName_);
    updateTableModel(lastResult_);
    summaryLabel_->setText(lastResult_.summary);

    // Strip bottom totals row before feeding chart view so bars aren't dwarfed
    quesail::QueryResult chartRes = lastResult_.table;
    if (totalsCheck_->isChecked() && !chartRes.rows.isEmpty() && lastResult_.groupCount > 0 &&
        int(chartRes.rows.size()) > lastResult_.groupCount) {
        chartRes.rows.removeLast();
    }
    chartView_->setResult(chartRes);
}

void ResultPivotDialog::updateTableModel(const quesail::PivotResult &res) {
    tableModel_->clear();
    tableModel_->setHorizontalHeaderLabels(res.table.columns);

    const bool hasTotalRow = totalsCheck_->isChecked() && int(res.table.rows.size()) > res.groupCount;
    for (int r = 0; r < int(res.table.rows.size()); ++r) {
        const auto &row = res.table.rows.at(r);
        const bool isTotalRow = hasTotalRow && r == int(res.table.rows.size()) - 1;
        QList<QStandardItem *> items;
        items.reserve(res.table.columns.size());
        for (int c = 0; c < int(res.table.columns.size()); ++c) {
            const QVariant v = c < int(row.size()) ? row.at(c) : QVariant();
            auto *item = new QStandardItem(formatPivotCell(v));
            const bool isNumeric = c < int(res.table.columnTypes.size()) &&
                res.table.columnTypes.at(c) == QLatin1String("DOUBLE");
            if (isNumeric)
                item->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
            if (isTotalRow) {
                QFont f = item->font();
                f.setBold(true);
                item->setFont(f);
            }
            items.append(item);
        }
        tableModel_->appendRow(items);
    }
    for (int c = 0; c < int(res.table.columns.size()); ++c) {
        tableView_->resizeColumnToContents(c);
        tableView_->setColumnWidth(c, qBound(84, tableView_->columnWidth(c) + 16, 260));
    }
}

void openResultPivotDialog(QWidget *parent,
                           const quesail::QueryResult &source,
                           const QString &title,
                           const QString &tableName) {
    auto *dlg = new ResultPivotDialog(source, title, tableName, parent);
    dlg->setAttribute(Qt::WA_DeleteOnClose);
    dlg->show();
    dlg->raise();
    dlg->activateWindow();
}

} // namespace quesail::ui
