// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "data_staging_drawer.hpp"
#include "components.hpp"
#include "editor.hpp"
#include "theme_style.hpp"
#include "quesail/i18n.hpp"

#include <QCheckBox>
#include <QClipboard>
#include <QEvent>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QSignalBlocker>
#include <QSplitter>
#include <QTabWidget>
#include <QTreeWidget>
#include <QVBoxLayout>

namespace quesail::ui {
namespace {

constexpr int kPreviewIndexRole = Qt::UserRole;
constexpr int kModelRowRole = Qt::UserRole + 1;

QString stateBadgeText(quesail::DataRowState state) {
    switch (state) {
    case quesail::DataRowState::Inserted:
        return quesail::trText(QStringLiteral("新增"));
    case quesail::DataRowState::Modified:
        return quesail::trText(QStringLiteral("修改"));
    case quesail::DataRowState::Deleted:
        return quesail::trText(QStringLiteral("删除"));
    case quesail::DataRowState::Clean:
        break;
    }
    return {};
}

} // namespace

DataStagingDrawer::DataStagingDrawer(QWidget *parent) : QWidget(parent) {
    setObjectName(QStringLiteral("dataStagingDrawer"));
    setMinimumHeight(180);

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);

    auto *header = new QWidget(this);
    header->setObjectName(QStringLiteral("dataStagingHeader"));
    auto *headerLayout = new QHBoxLayout(header);
    headerLayout->setContentsMargins(10, 5, 10, 5);
    headerLayout->setSpacing(8);

    auto *title = new QLabel(quesail::trText(QStringLiteral("变更 SQL 审核")), header);
    title->setObjectName(QStringLiteral("sectionTitle"));
    headerLayout->addWidget(title);

    insertedBadge_ = new QLabel(header);
    insertedBadge_->setObjectName(QStringLiteral("dataStagingInsertedBadge"));
    updatedBadge_ = new QLabel(header);
    updatedBadge_->setObjectName(QStringLiteral("dataStagingUpdatedBadge"));
    deletedBadge_ = new QLabel(header);
    deletedBadge_->setObjectName(QStringLiteral("dataStagingDeletedBadge"));
    truncatedLabel_ = new QLabel(header);
    truncatedLabel_->setObjectName(QStringLiteral("muted"));
    truncatedLabel_->hide();

    headerLayout->addWidget(insertedBadge_);
    headerLayout->addWidget(updatedBadge_);
    headerLayout->addWidget(deletedBadge_);
    headerLayout->addWidget(truncatedLabel_);
    headerLayout->addStretch(1);

    selectAllCheck_ = new QCheckBox(quesail::trText(QStringLiteral("全选")), header);
    selectAllCheck_->setObjectName(QStringLiteral("dataStagingSelectAll"));
    selectAllCheck_->setChecked(true);
    headerLayout->addWidget(selectAllCheck_);

    copySqlBtn_ = new Button(quesail::trText(QStringLiteral("复制 SQL")),
                             QStringLiteral("dataStagingCopySql"), QuickActionIcon::Copy);
    discardBtn_ = new Button(quesail::trText(QStringLiteral("丢弃选中")),
                             QStringLiteral("dataStagingDiscardSelected"), QuickActionIcon::Undo);
    commitBtn_ = new PushButton(quesail::trText(QStringLiteral("提交选中")), header);
    commitBtn_->setObjectName(QStringLiteral("dataStagingCommitSelected"));
    commitBtn_->setProperty("primary", true);
    closeBtn_ = new Button(quesail::trText(QStringLiteral("收起")),
                           QStringLiteral("dataStagingClose"), QuickActionIcon::Close);
    headerLayout->addWidget(copySqlBtn_);
    headerLayout->addWidget(discardBtn_);
    headerLayout->addWidget(commitBtn_);
    headerLayout->addWidget(closeBtn_);
    root->addWidget(header);

    splitter_ = new QSplitter(Qt::Horizontal, this);
    splitter_->setObjectName(QStringLiteral("dataStagingSplitter"));
    splitter_->setChildrenCollapsible(false);
    splitter_->setHandleWidth(1);

    rowList_ = new QTreeWidget(splitter_);
    rowList_->setObjectName(QStringLiteral("dataStagingRowList"));
    rowList_->setRootIsDecorated(false);
    rowList_->setAlternatingRowColors(true);
    rowList_->setUniformRowHeights(true);
    rowList_->setHeaderLabels(QStringList{
        quesail::trText(QStringLiteral("类型")),
        quesail::trText(QStringLiteral("标识 / 行号"))
    });
    rowList_->header()->setStretchLastSection(true);
    rowList_->header()->resizeSection(0, 74);
    splitter_->addWidget(rowList_);

    detailTabs_ = new QTabWidget(splitter_);
    detailTabs_->setObjectName(QStringLiteral("dataStagingDetailTabs"));

    sqlView_ = new SqlReadOnlyView(detailTabs_);
    sqlView_->setObjectName(QStringLiteral("dataStagingSqlView"));
    detailTabs_->addTab(sqlView_, quesail::trText(QStringLiteral("待执行 SQL")));

    diffTree_ = new QTreeWidget(detailTabs_);
    diffTree_->setObjectName(QStringLiteral("dataStagingDiffTree"));
    diffTree_->setRootIsDecorated(false);
    diffTree_->setAlternatingRowColors(true);
    diffTree_->setHeaderLabels(QStringList{
        quesail::trText(QStringLiteral("字段")),
        quesail::trText(QStringLiteral("原值")),
        quesail::trText(QStringLiteral("新值"))
    });
    diffTree_->header()->setStretchLastSection(true);
    diffTree_->header()->resizeSection(0, 140);
    diffTree_->header()->resizeSection(1, 200);
    detailTabs_->addTab(diffTree_, quesail::trText(QStringLiteral("字段差异")));

    splitter_->addWidget(detailTabs_);
    splitter_->setStretchFactor(0, 2);
    splitter_->setStretchFactor(1, 5);
    root->addWidget(splitter_, 1);

    connect(selectAllCheck_, &QCheckBox::toggled, this, [this](bool checked) {
        if (updatingChecks_)
            return;
        updatingChecks_ = true;
        for (int i = 0; i < rowList_->topLevelItemCount(); ++i) {
            if (auto *item = rowList_->topLevelItem(i))
                item->setCheckState(0, checked ? Qt::Checked : Qt::Unchecked);
        }
        updatingChecks_ = false;
        rebuildSelectedSql();
        updateActionStates();
    });

    connect(rowList_, &QTreeWidget::itemChanged, this, [this](QTreeWidgetItem *, int) {
        if (updatingChecks_)
            return;
        updateSelectAllCheckState();
        rebuildSelectedSql();
        updateActionStates();
    });

    connect(rowList_, &QTreeWidget::currentItemChanged, this, [this](QTreeWidgetItem *current, QTreeWidgetItem *) {
        updateFieldDiffForCurrentRow();
        if (current)
            emit rowFocusRequested(current->data(0, kModelRowRole).toInt());
    });

    connect(copySqlBtn_, &QToolButton::clicked, this, [this] {
        if (!selectedCombinedSql_.isEmpty()) {
            if (auto *cb = QGuiApplication::clipboard())
                cb->setText(selectedCombinedSql_);
        }
    });
    connect(discardBtn_, &QToolButton::clicked, this, [this] {
        const QSet<int> rows = selectedModelRows();
        if (!rows.isEmpty())
            emit discardSelectedRequested(rows);
    });
    connect(commitBtn_, &QPushButton::clicked, this, [this] {
        const QSet<int> rows = selectedModelRows();
        if (!rows.isEmpty())
            emit commitSelectedRequested(rows);
    });
    connect(closeBtn_, &QToolButton::clicked, this, &DataStagingDrawer::closeRequested);

    bindThemeRefresh(this, [this] { applyThemeStyles(); });
    applyThemeStyles();
    updateActionStates();
}

void DataStagingDrawer::changeEvent(QEvent *event) {
    QWidget::changeEvent(event);
    if (event->type() == QEvent::StyleChange ||
        event->type() == QEvent::PaletteChange ||
        event->type() == QEvent::ApplicationPaletteChange) {
        applyThemeStyles();
    }
}

void DataStagingDrawer::applyThemeStyles() {
    const auto &c = quesail::activeThemeSpec().colors;
    insertedBadge_->setStyleSheet(
        QStringLiteral("QLabel { background:%1; color:%2; border-radius:2px; padding:1px 7px; font-size:11px; font-weight:600; }")
            .arg(c.badgeDevBg, c.badgeDevFg));
    updatedBadge_->setStyleSheet(
        QStringLiteral("QLabel { background:%1; color:%2; border-radius:2px; padding:1px 7px; font-size:11px; font-weight:600; }")
            .arg(c.badgeStagingBg, c.badgeStagingFg));
    deletedBadge_->setStyleSheet(
        QStringLiteral("QLabel { background:%1; color:%2; border-radius:2px; padding:1px 7px; font-size:11px; font-weight:600; }")
            .arg(c.badgeProdBg, c.badgeProdFg));
    if (sqlView_)
        sqlView_->refreshTheme();
}

void DataStagingDrawer::updatePreview(quesail::DatabaseKind dialect,
                                      const quesail::TableDefinition &schema,
                                      const QVector<quesail::DataRowChange> &rows) {
    const QSet<int> previouslyUnchecked = [&] {
        QSet<int> unchecked;
        for (int i = 0; i < rowList_->topLevelItemCount(); ++i) {
            auto *item = rowList_->topLevelItem(i);
            if (item && item->checkState(0) == Qt::Unchecked)
                unchecked.insert(item->data(0, kModelRowRole).toInt());
        }
        return unchecked;
    }();

    preview_ = quesail::buildStagedChangesPreview(dialect, schema, rows);

    insertedBadge_->setText(quesail::trText(QStringLiteral("+%1 新增")).arg(preview_.insertedCount));
    updatedBadge_->setText(quesail::trText(QStringLiteral("~%1 修改")).arg(preview_.updatedCount));
    deletedBadge_->setText(quesail::trText(QStringLiteral("-%1 删除")).arg(preview_.deletedCount));
    insertedBadge_->setVisible(preview_.insertedCount > 0);
    updatedBadge_->setVisible(preview_.updatedCount > 0);
    deletedBadge_->setVisible(preview_.deletedCount > 0);

    if (preview_.truncated) {
        truncatedLabel_->setText(quesail::trText(QStringLiteral("预览已截断")));
        truncatedLabel_->show();
    } else {
        truncatedLabel_->hide();
    }

    const auto &c = quesail::activeThemeSpec().colors;
    updatingChecks_ = true;
    rowList_->clear();
    for (int i = 0; i < preview_.items.size(); ++i) {
        const auto &itemData = preview_.items.at(i);
        auto *item = new QTreeWidgetItem(rowList_);
        item->setData(0, kPreviewIndexRole, i);
        item->setData(0, kModelRowRole, itemData.modelRow);
        item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
        item->setCheckState(0, previouslyUnchecked.contains(itemData.modelRow) ? Qt::Unchecked : Qt::Checked);
        item->setText(0, stateBadgeText(itemData.state));
        item->setText(1, itemData.keySummary);
        item->setData(1, Qt::ToolTipRole, itemData.sql);

        QColor fg(c.textPrimary);
        if (itemData.state == quesail::DataRowState::Inserted)
            fg = QColor(c.success);
        else if (itemData.state == quesail::DataRowState::Modified)
            fg = QColor(c.warning);
        else if (itemData.state == quesail::DataRowState::Deleted)
            fg = QColor(c.danger);
        item->setForeground(0, fg);
    }
    updatingChecks_ = false;

    if (rowList_->topLevelItemCount() > 0)
        rowList_->setCurrentItem(rowList_->topLevelItem(0));
    updateSelectAllCheckState();
    rebuildSelectedSql();
    updateFieldDiffForCurrentRow();
    updateActionStates();
}

void DataStagingDrawer::setReadOnly(bool readOnly) {
    readOnly_ = readOnly;
    updateActionStates();
}

QSet<int> DataStagingDrawer::selectedModelRows() const {
    QSet<int> out;
    for (int i = 0; i < rowList_->topLevelItemCount(); ++i) {
        auto *item = rowList_->topLevelItem(i);
        if (item && item->checkState(0) == Qt::Checked)
            out.insert(item->data(0, kModelRowRole).toInt());
    }
    return out;
}

void DataStagingDrawer::updateSelectAllCheckState() {
    if (!selectAllCheck_)
        return;
    const int total = rowList_->topLevelItemCount();
    int checked = 0;
    for (int i = 0; i < total; ++i) {
        if (rowList_->topLevelItem(i)->checkState(0) == Qt::Checked)
            ++checked;
    }
    QSignalBlocker blocker(selectAllCheck_);
    selectAllCheck_->setEnabled(total > 0);
    selectAllCheck_->setChecked(total > 0 && checked == total);
}

void DataStagingDrawer::rebuildSelectedSql() {
    QStringList stmts;
    for (int i = 0; i < rowList_->topLevelItemCount(); ++i) {
        auto *item = rowList_->topLevelItem(i);
        if (!item || item->checkState(0) != Qt::Checked)
            continue;
        const int idx = item->data(0, kPreviewIndexRole).toInt();
        if (idx >= 0 && idx < preview_.items.size())
            stmts.append(preview_.items.at(idx).sql);
    }
    selectedCombinedSql_ = stmts.join(QLatin1Char('\n'));
    if (sqlView_) {
        sqlView_->setSourceSql(selectedCombinedSql_.isEmpty()
            ? quesail::trText(QStringLiteral("-- 请勾选要提交或复制的变更行"))
            : selectedCombinedSql_);
    }
}

void DataStagingDrawer::updateFieldDiffForCurrentRow() {
    diffTree_->clear();
    auto *current = rowList_->currentItem();
    if (!current)
        return;
    const int idx = current->data(0, kPreviewIndexRole).toInt();
    if (idx < 0 || idx >= preview_.items.size())
        return;
    const auto &diffs = preview_.items.at(idx).fieldDiffs;
    const auto &c = quesail::activeThemeSpec().colors;
    for (int i = 0; i < diffs.size(); ++i) {
        auto *row = new QTreeWidgetItem(diffTree_);
        row->setText(0, diffs.at(i).columnName);
        row->setText(1, diffs.at(i).oldValueText);
        row->setText(2, diffs.at(i).newValueText);
        row->setForeground(2, QColor(c.accentText));
    }
}

void DataStagingDrawer::updateActionStates() {
    const int checkedCount = selectedModelRows().size();
    copySqlBtn_->setEnabled(!selectedCombinedSql_.isEmpty());
    discardBtn_->setEnabled(checkedCount > 0 && !readOnly_);
    commitBtn_->setEnabled(checkedCount > 0 && !readOnly_);
    commitBtn_->setText(checkedCount > 0
        ? quesail::trText(QStringLiteral("提交选中 (%1)")).arg(checkedCount)
        : quesail::trText(QStringLiteral("提交选中")));
}

} // namespace quesail::ui
