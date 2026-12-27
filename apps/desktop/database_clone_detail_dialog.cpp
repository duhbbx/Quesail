// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "database_clone_detail_dialog.hpp"

#include "message_dialog.hpp"
#include "quesail/i18n.hpp"

#include <QEvent>
#include <QFileDialog>
#include <QFrame>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QProgressBar>
#include <QSaveFile>
#include <QTableWidget>
#include <QVBoxLayout>

namespace quesail::ui {

DatabaseCloneDetailDialog::DatabaseCloneDetailDialog(const DatabaseCloneTaskSnapshot &snapshot,
                                                     const QString &taskId,
                                                     BackgroundTasks *tasks,
                                                     QWidget *parent)
    : QDialog(parent),
      snapshot_(snapshot),
      taskId_(taskId),
      tasks_(tasks) {
    setObjectName(QStringLiteral("databaseCloneDetailDialog"));
    setWindowTitle(snapshot_.isSchemaScope ? trText("Schema 拷贝详情") : trText("数据库拷贝详情"));
    resize(760, 520);

    if (snapshot_.hasReport) {
        report_ = snapshot_.report;
        hasReport_ = true;
    }

    buildUi();
    applyThemeColors();
    bindThemeRefresh(this, [this] { applyThemeColors(); });

    if (tasks_ && !taskId_.isEmpty()) {
        connect(tasks_, &BackgroundTasks::changed, this, [this](const QString &id) {
            if (id == taskId_)
                refreshFromTask();
        });
        connect(tasks_, &BackgroundTasks::finished, this, [this](const QString &id, const TaskResult &result) {
            if (id != taskId_)
                return;
            if (result.payload.canConvert<DatabaseCloneReport>()) {
                setReport(result.payload.value<DatabaseCloneReport>());
            }
            if (!result.failedSqlExport.isEmpty() && report_.failedSqlExport.isEmpty()) {
                report_.failedSqlExport = result.failedSqlExport;
            }
            refreshFromTask();
        });
        refreshFromTask();
    } else {
        updateSummaryLabels();
        populateTable();
    }
}

void DatabaseCloneDetailDialog::setLocateTargetHandler(
    std::function<void(const QString &, const QString &, const QString &, bool)> fn) {
    locateTargetHandler_ = std::move(fn);
    if (locateButton_)
        locateButton_->setEnabled(bool(locateTargetHandler_));
}

void DatabaseCloneDetailDialog::setRetryFailedHandler(
    std::function<void(const DatabaseCloneTaskSnapshot &, const QStringList &)> fn) {
    retryFailedHandler_ = std::move(fn);
    if (retryButton_)
        retryButton_->setEnabled(bool(retryFailedHandler_) && !failedObjectKeys().isEmpty());
}

void DatabaseCloneDetailDialog::buildUi() {
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(16, 16, 16, 16);
    root->setSpacing(12);

    headerCard_ = new QFrame(this);
    auto *hLayout = new QVBoxLayout(headerCard_);
    hLayout->setContentsMargins(14, 12, 14, 12);
    hLayout->setSpacing(6);

    auto *topRow = new QHBoxLayout;
    const QString srcName = snapshot_.sourceProfileName.isEmpty() ? snapshot_.sourceProfileId : snapshot_.sourceProfileName;
    const QString dstName = snapshot_.targetProfileName.isEmpty() ? snapshot_.targetProfileId : snapshot_.targetProfileName;
    const QString srcScope = snapshot_.isSchemaScope ? snapshot_.sourceSchema : snapshot_.sourceDatabase;
    const QString dstScope = snapshot_.isSchemaScope ? snapshot_.targetSchema : snapshot_.targetDatabase;
    routeLabel_ = new QLabel(QStringLiteral("%1 · %2  →  %3 · %4").arg(srcName, srcScope, dstName, dstScope), headerCard_);
    routeLabel_->setProperty("i18nSkip", true);
    applyRelativeFont(routeLabel_, 1, true);
    strategyBadge_ = makeBadgeLabel(
        snapshot_.strategyLabel.isEmpty()
            ? databaseCloneStrategyLabel(report_.strategyUsed)
            : snapshot_.strategyLabel,
        QStringLiteral("info"), headerCard_);
    topRow->addWidget(routeLabel_, 1);
    topRow->addWidget(strategyBadge_);
    hLayout->addLayout(topRow);

    summaryLabel_ = new QLabel(headerCard_);
    summaryLabel_->setWordWrap(true);
    countsLabel_ = new QLabel(headerCard_);
    hLayout->addWidget(summaryLabel_);
    hLayout->addWidget(countsLabel_);
    root->addWidget(headerCard_);

    // Live progress card (shown while task is active)
    progressCard_ = new QFrame(this);
    auto *pLayout = new QVBoxLayout(progressCard_);
    pLayout->setContentsMargins(14, 10, 14, 10);
    pLayout->setSpacing(6);
    auto *pTop = new QHBoxLayout;
    phaseLabel_ = new QLabel(trText("等待开始"), progressCard_);
    cancelTaskButton_ = new Button(trText("取消任务"), QString{}, progressCard_);
    connect(cancelTaskButton_, &QAbstractButton::clicked, this, [this] {
        if (tasks_ && !taskId_.isEmpty())
            tasks_->cancel(taskId_);
    });
    pTop->addWidget(phaseLabel_, 1);
    pTop->addWidget(cancelTaskButton_);
    progressBar_ = new QProgressBar(progressCard_);
    progressBar_->setRange(0, 100);
    progressBar_->setValue(0);
    rateLabel_ = new QLabel(progressCard_);
    pLayout->addLayout(pTop);
    pLayout->addWidget(progressBar_);
    pLayout->addWidget(rateLabel_);
    root->addWidget(progressCard_);
    progressCard_->hide();

    // Filter toolbar
    auto *filterRow = new QHBoxLayout;
    auto *filterTitle = new QLabel(trText("执行明细"), this);
    applyRelativeFont(filterTitle, 0, true);
    filterSelect_ = new Select(this);
    filterSelect_->addItem(trText("全部对象"), 0);
    filterSelect_->addItem(trText("仅失败"), 1);
    filterSelect_->addItem(trText("仅警告"), 2);
    connect(filterSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int idx) {
        filterMode_ = filterSelect_->itemData(idx).toInt();
        populateTable();
    });
    filterRow->addWidget(filterTitle);
    filterRow->addStretch();
    filterRow->addWidget(filterSelect_);
    root->addLayout(filterRow);

    itemsTable_ = new QTableWidget(this);
    itemsTable_->setColumnCount(6);
    itemsTable_->setHorizontalHeaderLabels(QStringList{
        trText("类型"), trText("对象名称"), trText("状态"),
        trText("行数"), trText("耗时"), trText("说明")
    });
    itemsTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    itemsTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    itemsTable_->verticalHeader()->hide();
    itemsTable_->horizontalHeader()->setStretchLastSection(true);
    itemsTable_->setColumnWidth(0, 96);
    itemsTable_->setColumnWidth(1, 180);
    itemsTable_->setColumnWidth(2, 72);
    itemsTable_->setColumnWidth(3, 86);
    itemsTable_->setColumnWidth(4, 72);
    root->addWidget(itemsTable_, 1);

    // Footer buttons
    auto *footer = new QHBoxLayout;
    locateButton_ = new Button(trText("定位到目标库"), QString{}, this);
    locateButton_->setEnabled(false);
    connect(locateButton_, &QAbstractButton::clicked, this, [this] {
        if (locateTargetHandler_) {
            locateTargetHandler_(snapshot_.targetProfileId,
                                 snapshot_.targetDatabase,
                                 snapshot_.targetSchema,
                                 snapshot_.isSchemaScope);
        }
    });
    exportSqlButton_ = new Button(trText("导出失败 SQL"), QString{}, this);
    exportSqlButton_->setEnabled(false);
    connect(exportSqlButton_, &QAbstractButton::clicked, this, &DatabaseCloneDetailDialog::exportFailedSql);
    retryButton_ = new Button(trText("仅重试失败对象"), QString{}, this);
    retryButton_->setEnabled(false);
    connect(retryButton_, &QAbstractButton::clicked, this, &DatabaseCloneDetailDialog::triggerRetryFailed);
    closeButton_ = new Button(trText("关闭"), QString{}, this);
    connect(closeButton_, &QAbstractButton::clicked, this, &QDialog::close);

    footer->addWidget(locateButton_);
    footer->addWidget(exportSqlButton_);
    footer->addWidget(retryButton_);
    footer->addStretch();
    footer->addWidget(closeButton_);
    root->addLayout(footer);
}

void DatabaseCloneDetailDialog::applyThemeColors() {
    const auto spec = quesail::activeThemeSpec();
    styleCardPanel(headerCard_, currentThemeMode());
    styleCardPanel(progressCard_, currentThemeMode());
    if (countsLabel_) {
        QPalette pal = countsLabel_->palette();
        pal.setColor(QPalette::WindowText, QColor(spec.colors.textSecondary));
        countsLabel_->setPalette(pal);
    }
    if (rateLabel_) {
        QPalette pal = rateLabel_->palette();
        pal.setColor(QPalette::WindowText, QColor(spec.colors.textMuted));
        rateLabel_->setPalette(pal);
    }
    populateTable();
}

void DatabaseCloneDetailDialog::setReport(const DatabaseCloneReport &report) {
    report_ = report;
    hasReport_ = true;
    updateSummaryLabels();
    populateTable();
}

void DatabaseCloneDetailDialog::refreshFromTask() {
    if (!tasks_ || taskId_.isEmpty())
        return;
    const auto *info = tasks_->info(taskId_);
    if (!info) {
        progressCard_->hide();
        updateSummaryLabels();
        populateTable();
        return;
    }

    const bool active = info->active();
    progressCard_->setVisible(active);
    if (active) {
        const auto &tp = info->progress;
        QString stageText = tp.phase.isEmpty() ? trText("正在执行拷贝") : tp.phase;
        if (tp.stageCount > 1 && tp.stageIndex > 0) {
            stageText = trText("阶段 %1/%2 · %3").arg(tp.stageIndex).arg(tp.stageCount).arg(stageText);
        }
        phaseLabel_->setText(stageText);
        const int pct = tp.percentOverride >= 0
            ? tp.percentOverride
            : (tp.total > 0 ? int((tp.done * 100) / tp.total) : 0);
        progressBar_->setValue(qBound(0, pct, 100));
        if (tp.secondaryDone > 0) {
            rateLabel_->setText(trText("已处理 %1 行").arg(tp.secondaryDone));
        } else if (tp.total > 0) {
            rateLabel_->setText(QStringLiteral("%1 / %2").arg(tp.done).arg(tp.total));
        } else {
            rateLabel_->clear();
        }
        cancelTaskButton_->setEnabled(info->state != TaskState::Cancelling);
    }

    if (!info->detail.isEmpty() && !hasReport_) {
        summaryLabel_->setText(info->detail);
    }
    updateSummaryLabels();
    populateTable();
}

void DatabaseCloneDetailDialog::updateSummaryLabels() {
    if (!hasReport_) {
        if (summaryLabel_->text().isEmpty())
            summaryLabel_->setText(trText("任务尚未生成汇总报告。"));
        countsLabel_->clear();
        exportSqlButton_->setEnabled(false);
        retryButton_->setEnabled(false);
        return;
    }
    if (strategyBadge_) {
        strategyBadge_->setText(databaseCloneStrategyLabel(report_.strategyUsed));
    }
    summaryLabel_->setText(report_.summary);
    countsLabel_->setText(
        trText("成功 %1  ·  跳过 %2  ·  警告 %3  ·  失败 %4  ·  共 %5 行  ·  耗时 %6")
            .arg(report_.objectsSucceeded)
            .arg(report_.objectsSkipped)
            .arg(report_.objectsWarned)
            .arg(report_.objectsFailed)
            .arg(report_.totalRowsCopied)
            .arg(formatElapsedDuration(report_.totalElapsedMs)));
    exportSqlButton_->setEnabled(!report_.failedSqlExport.trimmed().isEmpty());
    retryButton_->setEnabled(bool(retryFailedHandler_) && !failedObjectKeys().isEmpty());
}

void DatabaseCloneDetailDialog::populateTable() {
    if (!itemsTable_)
        return;
    const auto spec = quesail::activeThemeSpec();
    itemsTable_->setRowCount(0);
    if (!hasReport_)
        return;

    int row = 0;
    for (const auto &it : report_.items) {
        if (filterMode_ == 1 && it.status != DatabaseCloneItemStatus::Failed)
            continue;
        if (filterMode_ == 2 && it.status != DatabaseCloneItemStatus::Warning)
            continue;
        itemsTable_->insertRow(row);
        itemsTable_->setItem(row, 0, new QTableWidgetItem(databaseCloneObjectKindLabel(it.kind)));
        auto *nameItem = new QTableWidgetItem(it.name);
        nameItem->setData(Qt::UserRole, it.objectKey());
        itemsTable_->setItem(row, 1, nameItem);
        auto *statusItem = new QTableWidgetItem(databaseCloneItemStatusLabel(it.status));
        QColor fg(spec.colors.textPrimary);
        if (it.status == DatabaseCloneItemStatus::Succeeded)
            fg = QColor(spec.colors.success);
        else if (it.status == DatabaseCloneItemStatus::Warning)
            fg = QColor(spec.colors.warning);
        else if (it.status == DatabaseCloneItemStatus::Failed)
            fg = QColor(spec.colors.danger);
        else
            fg = QColor(spec.colors.textMuted);
        statusItem->setForeground(fg);
        itemsTable_->setItem(row, 2, statusItem);
        itemsTable_->setItem(row, 3, new QTableWidgetItem(it.rowsCopied > 0 ? QString::number(it.rowsCopied) : QStringLiteral("-")));
        itemsTable_->setItem(row, 4, new QTableWidgetItem(it.elapsedMs > 0 ? formatElapsedDuration(it.elapsedMs) : QStringLiteral("-")));
        itemsTable_->setItem(row, 5, new QTableWidgetItem(it.message));
        ++row;
    }
}

QStringList DatabaseCloneDetailDialog::failedObjectKeys() const {
    QStringList keys;
    for (const auto &it : report_.items) {
        if (it.status == DatabaseCloneItemStatus::Failed ||
            it.status == DatabaseCloneItemStatus::Warning) {
            keys.push_back(it.objectKey());
        }
    }
    return keys;
}

void DatabaseCloneDetailDialog::exportFailedSql() {
    if (report_.failedSqlExport.trimmed().isEmpty())
        return;
    const QString path = QFileDialog::getSaveFileName(
        this, trText("导出失败 SQL"),
        QStringLiteral("%1_clone_failed.sql").arg(snapshot_.targetDatabase.isEmpty() ? snapshot_.targetSchema : snapshot_.targetDatabase),
        trText("SQL 文件 (*.sql);;所有文件 (*)"));
    if (path.isEmpty())
        return;
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        MessageDialog::warning(this, trText("导出失败"), file.errorString());
        return;
    }
    file.write(report_.failedSqlExport.toUtf8());
    if (!file.commit()) {
        MessageDialog::warning(this, trText("导出失败"), file.errorString());
    }
}

void DatabaseCloneDetailDialog::triggerRetryFailed() {
    const QStringList keys = failedObjectKeys();
    if (!retryFailedHandler_ || keys.isEmpty())
        return;
    retryFailedHandler_(snapshot_, keys);
    close();
}

void DatabaseCloneDetailDialog::changeEvent(QEvent *event) {
    QDialog::changeEvent(event);
    if (event && event->type() == QEvent::PaletteChange)
        applyThemeColors();
}

} // namespace quesail::ui
