// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "dameng_tools_ops_page.hpp"

#include "chrome_buttons.hpp"
#include "quesail/i18n.hpp"
#include "theme_style.hpp"

#include <QAbstractItemView>
#include <QFormLayout>
#include <QFrame>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QMetaObject>
#include <QScrollArea>
#include <QStyle>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QThread>
#include <QVBoxLayout>

#include <stdexcept>

namespace quesail::ui {
namespace {

QTableWidgetItem *makeItem(const QString &text, Qt::Alignment align = Qt::AlignLeft | Qt::AlignVCenter) {
    auto *item = new QTableWidgetItem(text);
    item->setTextAlignment(align);
    return item;
}

} // namespace

DamengOpsPage::DamengOpsPage(const ConnectionProfile &profile,
                             std::function<void(const QString &)> logCallback,
                             QWidget *parent)
    : QWidget(parent), profile_(profile), logCallback_(std::move(logCallback)) {
    setObjectName(QStringLiteral("damengOpsPage"));
    buildUi();
    bindThemeRefresh(this, [this] { refreshThemeStyles(); });
    refreshThemeStyles();
}

DamengOpsPage::~DamengOpsPage() {
    if (activeCancel_)
        activeCancel_->store(true);
}

QFrame *DamengOpsPage::makeCard(QWidget *parent) {
    auto *card = new QFrame(parent);
    styleCardPanel(card);
    cards_.append(card);
    return card;
}

QTableWidget *DamengOpsPage::makeStyledTable(const QStringList &headers,
                                             const QVector<int> &widths,
                                             QWidget *parent) {
    auto *table = new QTableWidget(0, int(headers.size()), parent);
    table->setHorizontalHeaderLabels(headers);
    table->setAlternatingRowColors(true);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setSelectionMode(QAbstractItemView::SingleSelection);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->setShowGrid(false);
    table->verticalHeader()->setVisible(false);
    table->verticalHeader()->setDefaultSectionSize(30);
    table->horizontalHeader()->setStretchLastSection(true);
    for (int i = 0; i < int(widths.size()) && i < int(headers.size()); ++i) {
        if (widths.at(i) > 0)
            table->setColumnWidth(i, widths.at(i));
    }
    return table;
}

void DamengOpsPage::buildUi() {
    auto *outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);
    outer->setSpacing(0);

    auto *scroll = new QScrollArea(this);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);

    auto *container = new QWidget(scroll);
    auto *layout = new QVBoxLayout(container);
    layout->setContentsMargins(0, 0, 4, 0);
    layout->setSpacing(12);

    // Card 1: SYSJOB Jobs
    {
        auto *card = makeCard(container);
        card->setObjectName(QStringLiteral("damengJobsCard"));
        auto *cLayout = new QVBoxLayout(card);
        cLayout->setContentsMargins(16, 16, 16, 16);
        cLayout->setSpacing(12);

        auto *title = new QLabel(trText(QStringLiteral("DM8 SYSJOB 定时作业")), card);
        applyRelativeFont(title, 1, true);
        cLayout->addWidget(title);

        auto *form = new QFormLayout();
        form->setHorizontalSpacing(12);
        form->setVerticalSpacing(8);

        jobIdSpin_ = new NumberInput(card);
        jobIdSpin_->setObjectName(QStringLiteral("damengJobIdSpin"));
        jobIdSpin_->setRange(1, 2000000000);
        jobIdSpin_->setValue(1);
        form->addRow(trText(QStringLiteral("作业 ID")), jobIdSpin_);

        jobNameInput_ = new TextInput(card);
        jobNameInput_->setObjectName(QStringLiteral("damengJobNameInput"));
        jobNameInput_->setPlaceholderText(trText(QStringLiteral("输入或选择 SYSJOB 作业名")));
        form->addRow(trText(QStringLiteral("作业名称")), jobNameInput_);
        cLayout->addLayout(form);

        auto *btnRow = new QHBoxLayout();
        btnRow->setSpacing(8);
        jobsLoadBtn_ = new PushButton(trText(QStringLiteral("刷新作业列表")), card);
        jobsLoadBtn_->setObjectName(QStringLiteral("damengLoadJobsBtn"));
        jobsLoadBtn_->setProperty("primary", true);
        connect(jobsLoadBtn_, &PushButton::clicked, this, [this] { onLoadJobs(); });
        btnRow->addWidget(jobsLoadBtn_);

        jobRunPreviewBtn_ = new PushButton(trText(QStringLiteral("预览 DBMS_JOB.RUN")), card);
        jobRunPreviewBtn_->setObjectName(QStringLiteral("damengPreviewRunJobBtn"));
        connect(jobRunPreviewBtn_, &PushButton::clicked, this, [this] { onPreviewRunJob(); });
        btnRow->addWidget(jobRunPreviewBtn_);

        jobStartPreviewBtn_ = new PushButton(trText(QStringLiteral("预览 SP_START_JOB")), card);
        jobStartPreviewBtn_->setObjectName(QStringLiteral("damengPreviewStartJobBtn"));
        connect(jobStartPreviewBtn_, &PushButton::clicked, this, [this] { onPreviewStartJob(); });
        btnRow->addWidget(jobStartPreviewBtn_);
        btnRow->addStretch(1);
        cLayout->addLayout(btnRow);

        jobsTable_ = makeStyledTable(
            QStringList{QStringLiteral("ID"), trText(QStringLiteral("作业名")),
                        trText(QStringLiteral("启用")), trText(QStringLiteral("创建者")),
                        trText(QStringLiteral("最近状态")), trText(QStringLiteral("最近执行时间")),
                        trText(QStringLiteral("错误信息"))},
            QVector<int>{60, 140, 55, 100, 110, 150, 180}, card);
        jobsTable_->setObjectName(QStringLiteral("damengJobsTable"));
        jobsTable_->setMinimumHeight(130);
        connect(jobsTable_, &QTableWidget::itemSelectionChanged, this, [this] {
            const int row = jobsTable_->currentRow();
            if (row >= 0 && row < int(jobs_.size())) {
                if (jobs_.at(row).jobId > 0)
                    jobIdSpin_->setValue(int(jobs_.at(row).jobId));
                jobNameInput_->setText(jobs_.at(row).name);
            }
        });
        cLayout->addWidget(jobsTable_);
        layout->addWidget(card);
    }

    // Card 2: Tablespaces & Datafiles
    {
        auto *card = makeCard(container);
        card->setObjectName(QStringLiteral("damengTablespacesCard"));
        auto *cLayout = new QVBoxLayout(card);
        cLayout->setContentsMargins(16, 16, 16, 16);
        cLayout->setSpacing(12);

        auto *title = new QLabel(trText(QStringLiteral("表空间与数据文件管理")), card);
        applyRelativeFont(title, 1, true);
        cLayout->addWidget(title);

        auto *form = new QFormLayout();
        form->setHorizontalSpacing(12);
        form->setVerticalSpacing(8);

        tsNameInput_ = new TextInput(QStringLiteral("MAIN"), card);
        tsNameInput_->setObjectName(QStringLiteral("damengTsNameInput"));
        form->addRow(trText(QStringLiteral("表空间名")), tsNameInput_);

        datafilePathInput_ = new TextInput(QStringLiteral("/dmdata/DAMENG/MAIN02.DBF"), card);
        datafilePathInput_->setObjectName(QStringLiteral("damengDatafilePathInput"));
        form->addRow(trText(QStringLiteral("数据文件路径")), datafilePathInput_);

        auto *sizeRow = new QHBoxLayout();
        sizeRow->setSpacing(8);
        datafileSizeSpin_ = new NumberInput(card);
        datafileSizeSpin_->setRange(1, 1048576);
        datafileSizeSpin_->setValue(1024);
        datafileSizeSpin_->setSuffix(QStringLiteral(" MB"));
        sizeRow->addWidget(datafileSizeSpin_);

        datafileAutoExtendCheck_ = new CheckBox(trText(QStringLiteral("自动扩展")), card);
        datafileAutoExtendCheck_->setChecked(true);
        sizeRow->addWidget(datafileAutoExtendCheck_);

        datafileNextSpin_ = new NumberInput(card);
        datafileNextSpin_->setRange(1, 65536);
        datafileNextSpin_->setValue(128);
        datafileNextSpin_->setPrefix(QStringLiteral("NEXT "));
        datafileNextSpin_->setSuffix(QStringLiteral(" MB"));
        sizeRow->addWidget(datafileNextSpin_);

        datafileMaxSpin_ = new NumberInput(card);
        datafileMaxSpin_->setRange(0, 1048576);
        datafileMaxSpin_->setValue(0);
        datafileMaxSpin_->setPrefix(QStringLiteral("MAX "));
        datafileMaxSpin_->setSuffix(QStringLiteral(" MB"));
        sizeRow->addWidget(datafileMaxSpin_);
        sizeRow->addStretch(1);
        form->addRow(trText(QStringLiteral("扩容参数")), sizeRow);

        resizeSizeSpin_ = new NumberInput(card);
        resizeSizeSpin_->setRange(1, 1048576);
        resizeSizeSpin_->setValue(2048);
        resizeSizeSpin_->setSuffix(QStringLiteral(" MB"));
        form->addRow(trText(QStringLiteral("RESIZE 目标")), resizeSizeSpin_);
        cLayout->addLayout(form);

        auto *btnRow = new QHBoxLayout();
        btnRow->setSpacing(8);
        tsLoadBtn_ = new PushButton(trText(QStringLiteral("刷新表空间")), card);
        tsLoadBtn_->setObjectName(QStringLiteral("damengLoadTsBtn"));
        tsLoadBtn_->setProperty("primary", true);
        connect(tsLoadBtn_, &PushButton::clicked, this, [this] { onLoadTablespaces(); });
        btnRow->addWidget(tsLoadBtn_);

        addDatafilePreviewBtn_ = new PushButton(trText(QStringLiteral("预览新增数据文件")), card);
        addDatafilePreviewBtn_->setObjectName(QStringLiteral("damengPreviewAddDfBtn"));
        connect(addDatafilePreviewBtn_, &PushButton::clicked, this, [this] { onPreviewAddDatafile(); });
        btnRow->addWidget(addDatafilePreviewBtn_);

        resizeDatafilePreviewBtn_ = new PushButton(trText(QStringLiteral("预览 RESIZE")), card);
        resizeDatafilePreviewBtn_->setObjectName(QStringLiteral("damengPreviewResizeDfBtn"));
        connect(resizeDatafilePreviewBtn_, &PushButton::clicked, this, [this] { onPreviewResizeDatafile(); });
        btnRow->addWidget(resizeDatafilePreviewBtn_);
        btnRow->addStretch(1);
        cLayout->addLayout(btnRow);

        tsTable_ = makeStyledTable(
            QStringList{trText(QStringLiteral("表空间")), trText(QStringLiteral("数据文件")),
                        trText(QStringLiteral("总容量 (MB)")), trText(QStringLiteral("已用 (MB)")),
                        trText(QStringLiteral("空闲 (MB)")), trText(QStringLiteral("使用率 (%)")),
                        trText(QStringLiteral("自动扩展"))},
            QVector<int>{120, 220, 95, 90, 90, 85, 75}, card);
        tsTable_->setObjectName(QStringLiteral("damengTsTable"));
        tsTable_->setMinimumHeight(140);
        connect(tsTable_, &QTableWidget::itemSelectionChanged, this, [this] {
            const int row = tsTable_->currentRow();
            if (row >= 0 && row < int(tablespaces_.size())) {
                tsNameInput_->setText(tablespaces_.at(row).tablespaceName);
                if (!tablespaces_.at(row).fileName.isEmpty())
                    datafilePathInput_->setText(tablespaces_.at(row).fileName);
            }
        });
        cLayout->addWidget(tsTable_);
        layout->addWidget(card);
    }

    // Card 3: Archive Log
    {
        auto *card = makeCard(container);
        card->setObjectName(QStringLiteral("damengArchiveCard"));
        auto *cLayout = new QVBoxLayout(card);
        cLayout->setContentsMargins(16, 16, 16, 16);
        cLayout->setSpacing(12);

        auto *title = new QLabel(trText(QStringLiteral("归档日志管理")), card);
        applyRelativeFont(title, 1, true);
        cLayout->addWidget(title);

        auto *form = new QFormLayout();
        form->setHorizontalSpacing(12);
        form->setVerticalSpacing(8);

        archLimitSpin_ = new NumberInput(card);
        archLimitSpin_->setRange(10, 500);
        archLimitSpin_->setValue(100);
        form->addRow(trText(QStringLiteral("返回上限")), archLimitSpin_);

        archBeforeTimeInput_ = new TextInput(QStringLiteral("2026-01-01 00:00:00"), card);
        archBeforeTimeInput_->setObjectName(QStringLiteral("damengArchBeforeTimeInput"));
        form->addRow(trText(QStringLiteral("清理截止时间")), archBeforeTimeInput_);
        cLayout->addLayout(form);

        auto *btnRow = new QHBoxLayout();
        btnRow->setSpacing(8);
        archLoadBtn_ = new PushButton(trText(QStringLiteral("刷新归档日志")), card);
        archLoadBtn_->setObjectName(QStringLiteral("damengLoadArchBtn"));
        archLoadBtn_->setProperty("primary", true);
        connect(archLoadBtn_, &PushButton::clicked, this, [this] { onLoadArchiveLogs(); });
        btnRow->addWidget(archLoadBtn_);

        archSwitchPreviewBtn_ = new PushButton(trText(QStringLiteral("预览切换日志")), card);
        archSwitchPreviewBtn_->setObjectName(QStringLiteral("damengPreviewSwitchLogBtn"));
        connect(archSwitchPreviewBtn_, &PushButton::clicked, this, [this] { onPreviewSwitchLogfile(); });
        btnRow->addWidget(archSwitchPreviewBtn_);

        archDeletePreviewBtn_ = new PushButton(trText(QStringLiteral("预览清理归档")), card);
        archDeletePreviewBtn_->setObjectName(QStringLiteral("damengPreviewDeleteArchBtn"));
        connect(archDeletePreviewBtn_, &PushButton::clicked, this, [this] { onPreviewDeleteArchive(); });
        btnRow->addWidget(archDeletePreviewBtn_);
        btnRow->addStretch(1);
        cLayout->addLayout(btnRow);

        archTable_ = makeStyledTable(
            QStringList{trText(QStringLiteral("序列号")), trText(QStringLiteral("归档文件")),
                        trText(QStringLiteral("目标")), trText(QStringLiteral("开始时间")),
                        trText(QStringLiteral("结束时间")), trText(QStringLiteral("大小 (MB)")),
                        trText(QStringLiteral("状态"))},
            QVector<int>{75, 220, 60, 145, 145, 85, 65}, card);
        archTable_->setObjectName(QStringLiteral("damengArchTable"));
        archTable_->setMinimumHeight(130);
        cLayout->addWidget(archTable_);
        layout->addWidget(card);
    }

    layout->addStretch(1);
    scroll->setWidget(container);
    outer->addWidget(scroll);
}

void DamengOpsPage::refreshThemeStyles() {
    if (!parentWidget())
        applyTheme(this);
    for (int i = 0; i < int(cards_.size()); ++i) {
        QFrame *card = cards_.at(i);
        if (!card)
            continue;
        styleCardPanel(card);
        if (auto *st = card->style()) {
            st->unpolish(card);
            st->polish(card);
        }
        card->update();
    }
}

void DamengOpsPage::cancelActiveTask() {
    if (activeCancel_) {
        activeCancel_->store(true);
        logMessage(trText(QStringLiteral("正在取消达梦运维任务")));
    }
}

void DamengOpsPage::logMessage(const QString &text) {
    if (logCallback_)
        logCallback_(text);
}

void DamengOpsPage::setBusy(bool busy) {
    busy_ = busy;
    PushButton *const btns[] = {jobsLoadBtn_, tsLoadBtn_, archLoadBtn_};
    for (PushButton *btn : btns) {
        if (btn)
            btn->setEnabled(!busy);
    }
}

void DamengOpsPage::startWorker(
    const QString &taskLabel,
    std::function<void(const Cancellation &, QPointer<DamengOpsPage>)> task) {
    if (busy_) {
        logMessage(trText(QStringLiteral("已有后台任务正在执行，请稍候")));
        return;
    }
    activeCancel_ = cancellation();
    const Cancellation cancel = activeCancel_;
    QPointer<DamengOpsPage> self(this);
    setBusy(true);
    logMessage(taskLabel);

    QThread *thread = QThread::create([cancel, self, task = std::move(task)] {
        try {
            task(cancel, self);
        } catch (const std::exception &e) {
            const QString err = QString::fromUtf8(e.what());
            if (!self.isNull()) {
                QMetaObject::invokeMethod(self.data(), [self, err] {
                    if (self.isNull())
                        return;
                    self->logMessage(trText(QStringLiteral("任务异常：%1")).arg(err));
                    self->setBusy(false);
                }, Qt::QueuedConnection);
            }
        } catch (...) {
            if (!self.isNull()) {
                QMetaObject::invokeMethod(self.data(), [self] {
                    if (self.isNull())
                        return;
                    self->logMessage(trText(QStringLiteral("任务执行发生未知异常")));
                    self->setBusy(false);
                }, Qt::QueuedConnection);
            }
        }
    });
    activeThread_ = thread;
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->start();
}

void DamengOpsPage::onLoadJobs() {
    const ConnectionProfile prof = profile_;
    logMessage(buildDamengJobsSql(200));
    startWorker(trText(QStringLiteral("正在查询 DM8 SYSJOB 作业")),
                [prof](const Cancellation &cancel, QPointer<DamengOpsPage> self) {
                    QString err;
                    const auto rows = fetchDamengJobs(prof, 200, cancel, &err);
                    if (self.isNull())
                        return;
                    QMetaObject::invokeMethod(self.data(), [self, rows, err] {
                        if (self.isNull())
                            return;
                        if (!err.isEmpty()) {
                            self->logMessage(trText(QStringLiteral("查询 SYSJOB 作业失败：%1")).arg(err));
                        } else {
                            self->populateJobsTable(rows);
                            self->logMessage(trText(QStringLiteral("已加载 %1 条 SYSJOB 作业")).arg(int(rows.size())));
                        }
                        self->setBusy(false);
                    }, Qt::QueuedConnection);
                });
}

void DamengOpsPage::onPreviewRunJob() {
    try {
        const QString sql = buildDamengRunJobSql(jobIdSpin_->value());
        logMessage(trText(QStringLiteral("-- 执行 DM8 作业预览\n%1")).arg(sql));
    } catch (const std::exception &e) {
        logMessage(trText(QStringLiteral("参数校验失败：%1")).arg(QString::fromUtf8(e.what())));
    }
}

void DamengOpsPage::onPreviewStartJob() {
    try {
        const QString sql = buildDamengStartJobSql(jobNameInput_->text());
        logMessage(trText(QStringLiteral("-- 启动 DM8 SYSJOB 作业预览\n%1")).arg(sql));
    } catch (const std::exception &e) {
        logMessage(trText(QStringLiteral("参数校验失败：%1")).arg(QString::fromUtf8(e.what())));
    }
}

void DamengOpsPage::populateJobsTable(const QVector<DamengJobEntry> &rows) {
    jobs_ = rows;
    jobsTable_->setRowCount(int(rows.size()));
    for (int i = 0; i < int(rows.size()); ++i) {
        const auto &r = rows.at(i);
        jobsTable_->setItem(i, 0, makeItem(QString::number(r.jobId), Qt::AlignRight | Qt::AlignVCenter));
        jobsTable_->setItem(i, 1, makeItem(r.name));
        jobsTable_->setItem(i, 2, makeItem(r.enabled ? trText(QStringLiteral("是")) : trText(QStringLiteral("否")), Qt::AlignCenter));
        jobsTable_->setItem(i, 3, makeItem(r.creator));
        jobsTable_->setItem(i, 4, makeItem(r.lastRunStatus));
        jobsTable_->setItem(i, 5, makeItem(r.lastRunTime));
        jobsTable_->setItem(i, 6, makeItem(r.lastErrorMessage));
    }
}

void DamengOpsPage::onLoadTablespaces() {
    const ConnectionProfile prof = profile_;
    logMessage(buildDamengTablespacesSql());
    startWorker(trText(QStringLiteral("正在查询 DM8 表空间与数据文件")),
                [prof](const Cancellation &cancel, QPointer<DamengOpsPage> self) {
                    QString err;
                    const auto rows = fetchDamengTablespaces(prof, cancel, &err);
                    if (self.isNull())
                        return;
                    QMetaObject::invokeMethod(self.data(), [self, rows, err] {
                        if (self.isNull())
                            return;
                        if (!err.isEmpty()) {
                            self->logMessage(trText(QStringLiteral("查询表空间失败：%1")).arg(err));
                        } else {
                            self->populateTablespacesTable(rows);
                            self->logMessage(trText(QStringLiteral("已加载 %1 条数据文件记录")).arg(int(rows.size())));
                        }
                        self->setBusy(false);
                    }, Qt::QueuedConnection);
                });
}

void DamengOpsPage::onPreviewAddDatafile() {
    try {
        const QString sql = buildDamengAddDatafileSql(
            tsNameInput_->text(),
            datafilePathInput_->text(),
            datafileSizeSpin_->value(),
            datafileAutoExtendCheck_->isChecked(),
            datafileNextSpin_->value(),
            datafileMaxSpin_->value());
        logMessage(trText(QStringLiteral("-- DM8 新增数据文件预览\n%1")).arg(sql));
    } catch (const std::exception &e) {
        logMessage(trText(QStringLiteral("参数校验失败：%1")).arg(QString::fromUtf8(e.what())));
    }
}

void DamengOpsPage::onPreviewResizeDatafile() {
    try {
        const QString sql = buildDamengResizeDatafileSql(
            datafilePathInput_->text(), resizeSizeSpin_->value());
        logMessage(trText(QStringLiteral("-- DM8 调整数据文件大小预览\n%1")).arg(sql));
    } catch (const std::exception &e) {
        logMessage(trText(QStringLiteral("参数校验失败：%1")).arg(QString::fromUtf8(e.what())));
    }
}

void DamengOpsPage::populateTablespacesTable(const QVector<DamengTablespaceUsageEntry> &rows) {
    tablespaces_ = rows;
    tsTable_->setRowCount(int(rows.size()));
    for (int i = 0; i < int(rows.size()); ++i) {
        const auto &r = rows.at(i);
        tsTable_->setItem(i, 0, makeItem(r.tablespaceName));
        tsTable_->setItem(i, 1, makeItem(r.fileName));
        tsTable_->setItem(i, 2, makeItem(QString::number(r.totalMb, 'f', 2), Qt::AlignRight | Qt::AlignVCenter));
        tsTable_->setItem(i, 3, makeItem(QString::number(r.usedMb, 'f', 2), Qt::AlignRight | Qt::AlignVCenter));
        tsTable_->setItem(i, 4, makeItem(QString::number(r.freeMb, 'f', 2), Qt::AlignRight | Qt::AlignVCenter));
        tsTable_->setItem(i, 5, makeItem(QString::number(r.usedPercent, 'f', 2), Qt::AlignRight | Qt::AlignVCenter));
        tsTable_->setItem(i, 6, makeItem(r.autoExtensible ? trText(QStringLiteral("是")) : trText(QStringLiteral("否")), Qt::AlignCenter));
    }
}

void DamengOpsPage::onLoadArchiveLogs() {
    const int limit = archLimitSpin_->value();
    const ConnectionProfile prof = profile_;
    logMessage(buildDamengArchivedLogsSql(limit));
    startWorker(trText(QStringLiteral("正在查询 DM8 归档日志")),
                [prof, limit](const Cancellation &cancel, QPointer<DamengOpsPage> self) {
                    QString err;
                    const auto rows = fetchDamengArchivedLogs(prof, limit, cancel, &err);
                    if (self.isNull())
                        return;
                    QMetaObject::invokeMethod(self.data(), [self, rows, err] {
                        if (self.isNull())
                            return;
                        if (!err.isEmpty()) {
                            self->logMessage(trText(QStringLiteral("查询归档日志失败：%1")).arg(err));
                        } else {
                            self->populateArchiveLogsTable(rows);
                            self->logMessage(trText(QStringLiteral("已加载 %1 条归档日志")).arg(int(rows.size())));
                        }
                        self->setBusy(false);
                    }, Qt::QueuedConnection);
                });
}

void DamengOpsPage::onPreviewSwitchLogfile() {
    const QString sql = buildDamengSwitchLogfileSql();
    logMessage(trText(QStringLiteral("-- DM8 切换日志文件预览\n%1")).arg(sql));
}

void DamengOpsPage::onPreviewDeleteArchive() {
    try {
        const QString sql = buildDamengDeleteArchiveBeforeSql(archBeforeTimeInput_->text());
        logMessage(trText(QStringLiteral("-- DM8 清理归档日志预览（请确认备份已完整）\n%1")).arg(sql));
    } catch (const std::exception &e) {
        logMessage(trText(QStringLiteral("参数校验失败：%1")).arg(QString::fromUtf8(e.what())));
    }
}

void DamengOpsPage::populateArchiveLogsTable(const QVector<DamengArchiveLogEntry> &rows) {
    archiveLogs_ = rows;
    archTable_->setRowCount(int(rows.size()));
    for (int i = 0; i < int(rows.size()); ++i) {
        const auto &r = rows.at(i);
        archTable_->setItem(i, 0, makeItem(QString::number(r.sequence), Qt::AlignRight | Qt::AlignVCenter));
        archTable_->setItem(i, 1, makeItem(r.archFile));
        archTable_->setItem(i, 2, makeItem(r.archDir));
        archTable_->setItem(i, 3, makeItem(r.firstTime));
        archTable_->setItem(i, 4, makeItem(r.nextTime));
        archTable_->setItem(i, 5, makeItem(QString::number(r.sizeMb, 'f', 2), Qt::AlignRight | Qt::AlignVCenter));
        archTable_->setItem(i, 6, makeItem(r.status, Qt::AlignCenter));
    }
}

} // namespace quesail::ui
