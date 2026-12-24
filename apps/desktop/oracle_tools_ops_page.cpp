// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "oracle_tools_ops_page.hpp"

#include "chrome_buttons.hpp"
#include "quesail/i18n.hpp"
#include "select.hpp"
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

OracleOpsPage::OracleOpsPage(const ConnectionProfile &profile,
                             std::function<void(const QString &)> logCallback,
                             QWidget *parent)
    : QWidget(parent), profile_(profile), logCallback_(std::move(logCallback)) {
    setObjectName(QStringLiteral("oracleOpsPage"));
    buildUi();
    bindThemeRefresh(this, [this] { refreshThemeStyles(); });
    refreshThemeStyles();
}

OracleOpsPage::~OracleOpsPage() {
    if (activeCancel_)
        activeCancel_->store(true);
}

QFrame *OracleOpsPage::makeCard(QWidget *parent) {
    auto *card = new QFrame(parent);
    styleCardPanel(card);
    cards_.append(card);
    return card;
}

QTableWidget *OracleOpsPage::makeStyledTable(const QStringList &headers,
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

void OracleOpsPage::buildUi() {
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

    // Card 1: Tablespaces & Datafiles
    {
        auto *card = makeCard(container);
        card->setObjectName(QStringLiteral("oracleTablespacesCard"));
        auto *cLayout = new QVBoxLayout(card);
        cLayout->setContentsMargins(16, 16, 16, 16);
        cLayout->setSpacing(12);

        auto *title = new QLabel(trText(QStringLiteral("Oracle 表空间与数据文件")), card);
        applyRelativeFont(title, 1, true);
        cLayout->addWidget(title);

        auto *form = new QFormLayout();
        form->setHorizontalSpacing(12);
        form->setVerticalSpacing(8);

        tsNameInput_ = new TextInput(QStringLiteral("USERS"), card);
        tsNameInput_->setObjectName(QStringLiteral("oracleTsNameInput"));
        form->addRow(trText(QStringLiteral("表空间名")), tsNameInput_);

        datafilePathInput_ = new TextInput(QStringLiteral("/u01/app/oracle/oradata/ORCL/users02.dbf"), card);
        datafilePathInput_->setObjectName(QStringLiteral("oracleDatafilePathInput"));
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
        tsLoadBtn_->setObjectName(QStringLiteral("oracleLoadTsBtn"));
        tsLoadBtn_->setProperty("primary", true);
        connect(tsLoadBtn_, &PushButton::clicked, this, [this] { onLoadTablespaces(); });
        btnRow->addWidget(tsLoadBtn_);

        addDatafilePreviewBtn_ = new PushButton(trText(QStringLiteral("预览新增数据文件")), card);
        addDatafilePreviewBtn_->setObjectName(QStringLiteral("oraclePreviewAddDfBtn"));
        connect(addDatafilePreviewBtn_, &PushButton::clicked, this, [this] { onPreviewAddDatafile(); });
        btnRow->addWidget(addDatafilePreviewBtn_);

        resizeDatafilePreviewBtn_ = new PushButton(trText(QStringLiteral("预览 RESIZE")), card);
        resizeDatafilePreviewBtn_->setObjectName(QStringLiteral("oraclePreviewResizeDfBtn"));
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
        tsTable_->setObjectName(QStringLiteral("oracleTsTable"));
        tsTable_->setMinimumHeight(130);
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

    // Card 2: Scheduler Jobs
    {
        auto *card = makeCard(container);
        card->setObjectName(QStringLiteral("oracleSchedulerJobsCard"));
        auto *cLayout = new QVBoxLayout(card);
        cLayout->setContentsMargins(16, 16, 16, 16);
        cLayout->setSpacing(12);

        auto *title = new QLabel(trText(QStringLiteral("Scheduler 调度作业 (DBA_SCHEDULER_JOBS)")), card);
        applyRelativeFont(title, 1, true);
        cLayout->addWidget(title);

        auto *form = new QFormLayout();
        form->setHorizontalSpacing(12);
        form->setVerticalSpacing(8);

        schedOwnerFilterInput_ = new TextInput(card);
        schedOwnerFilterInput_->setPlaceholderText(trText(QStringLiteral("留空查询全部 Owner")));
        form->addRow(trText(QStringLiteral("筛选 Owner")), schedOwnerFilterInput_);

        auto *jobRow = new QHBoxLayout();
        jobRow->setSpacing(8);
        schedOwnerInput_ = new TextInput(QStringLiteral("HR"), card);
        schedOwnerInput_->setObjectName(QStringLiteral("oracleSchedOwnerInput"));
        schedOwnerInput_->setPlaceholderText(QStringLiteral("OWNER"));
        jobRow->addWidget(schedOwnerInput_);

        schedJobNameInput_ = new TextInput(QStringLiteral("NIGHTLY_STATS_JOB"), card);
        schedJobNameInput_->setObjectName(QStringLiteral("oracleSchedJobNameInput"));
        schedJobNameInput_->setPlaceholderText(trText(QStringLiteral("JOB_NAME")));
        jobRow->addWidget(schedJobNameInput_, 1);
        form->addRow(trText(QStringLiteral("目标作业")), jobRow);
        cLayout->addLayout(form);

        auto *btnRow = new QHBoxLayout();
        btnRow->setSpacing(8);
        schedLoadBtn_ = new PushButton(trText(QStringLiteral("刷新调度作业")), card);
        schedLoadBtn_->setObjectName(QStringLiteral("oracleLoadSchedBtn"));
        schedLoadBtn_->setProperty("primary", true);
        connect(schedLoadBtn_, &PushButton::clicked, this, [this] { onLoadSchedulerJobs(); });
        btnRow->addWidget(schedLoadBtn_);

        schedRunPreviewBtn_ = new PushButton(trText(QStringLiteral("预览 RUN_JOB")), card);
        schedRunPreviewBtn_->setObjectName(QStringLiteral("oraclePreviewRunJobBtn"));
        connect(schedRunPreviewBtn_, &PushButton::clicked, this,
                [this] { onPreviewSchedulerAction(OracleSchedulerJobAction::Run); });
        btnRow->addWidget(schedRunPreviewBtn_);

        schedEnablePreviewBtn_ = new PushButton(trText(QStringLiteral("预览 ENABLE")), card);
        schedEnablePreviewBtn_->setObjectName(QStringLiteral("oraclePreviewEnableJobBtn"));
        connect(schedEnablePreviewBtn_, &PushButton::clicked, this,
                [this] { onPreviewSchedulerAction(OracleSchedulerJobAction::Enable); });
        btnRow->addWidget(schedEnablePreviewBtn_);

        schedDisablePreviewBtn_ = new PushButton(trText(QStringLiteral("预览 DISABLE")), card);
        schedDisablePreviewBtn_->setObjectName(QStringLiteral("oraclePreviewDisableJobBtn"));
        connect(schedDisablePreviewBtn_, &PushButton::clicked, this,
                [this] { onPreviewSchedulerAction(OracleSchedulerJobAction::Disable); });
        btnRow->addWidget(schedDisablePreviewBtn_);
        btnRow->addStretch(1);
        cLayout->addLayout(btnRow);

        schedTable_ = makeStyledTable(
            QStringList{QStringLiteral("OWNER"), trText(QStringLiteral("作业名")),
                        trText(QStringLiteral("类型")), trText(QStringLiteral("状态")),
                        trText(QStringLiteral("启用")), trText(QStringLiteral("运行次数")),
                        trText(QStringLiteral("失败次数"))},
            QVector<int>{100, 180, 120, 100, 60, 80, 80}, card);
        schedTable_->setObjectName(QStringLiteral("oracleSchedTable"));
        schedTable_->setMinimumHeight(130);
        connect(schedTable_, &QTableWidget::itemSelectionChanged, this, [this] {
            const int row = schedTable_->currentRow();
            if (row >= 0 && row < int(schedJobs_.size())) {
                schedOwnerInput_->setText(schedJobs_.at(row).owner);
                schedJobNameInput_->setText(schedJobs_.at(row).jobName);
            }
        });
        cLayout->addWidget(schedTable_);
        layout->addWidget(card);
    }

    // Card 3: AWR / ASH Wait Events
    {
        auto *card = makeCard(container);
        card->setObjectName(QStringLiteral("oracleWaitEventsCard"));
        auto *cLayout = new QVBoxLayout(card);
        cLayout->setContentsMargins(16, 16, 16, 16);
        cLayout->setSpacing(12);

        auto *title = new QLabel(trText(QStringLiteral("AWR / ASH 等待事件监控")), card);
        applyRelativeFont(title, 1, true);
        cLayout->addWidget(title);

        auto *ctrlRow = new QHBoxLayout();
        ctrlRow->setSpacing(8);
        ctrlRow->addWidget(new QLabel(trText(QStringLiteral("ASH 回溯")), card));
        ashMinutesSpin_ = new NumberInput(card);
        ashMinutesSpin_->setRange(1, 1440);
        ashMinutesSpin_->setValue(15);
        ashMinutesSpin_->setSuffix(trText(QStringLiteral(" 分钟")));
        ctrlRow->addWidget(ashMinutesSpin_);

        ctrlRow->addSpacing(8);
        ctrlRow->addWidget(new QLabel(trText(QStringLiteral("返回上限")), card));
        waitLimitSpin_ = new NumberInput(card);
        waitLimitSpin_->setRange(10, 200);
        waitLimitSpin_->setValue(50);
        ctrlRow->addWidget(waitLimitSpin_);

        sysWaitLoadBtn_ = new PushButton(trText(QStringLiteral("加载 V$SYSTEM_EVENT")), card);
        sysWaitLoadBtn_->setObjectName(QStringLiteral("oracleLoadSysWaitBtn"));
        sysWaitLoadBtn_->setProperty("primary", true);
        connect(sysWaitLoadBtn_, &PushButton::clicked, this, [this] { onLoadSystemWaits(); });
        ctrlRow->addWidget(sysWaitLoadBtn_);

        ashWaitLoadBtn_ = new PushButton(trText(QStringLiteral("加载 ASH 等待摘要")), card);
        ashWaitLoadBtn_->setObjectName(QStringLiteral("oracleLoadAshWaitBtn"));
        connect(ashWaitLoadBtn_, &PushButton::clicked, this, [this] { onLoadAshWaits(); });
        ctrlRow->addWidget(ashWaitLoadBtn_);
        ctrlRow->addStretch(1);
        cLayout->addLayout(ctrlRow);

        waitTable_ = makeStyledTable(
            QStringList{trText(QStringLiteral("等待事件")), trText(QStringLiteral("等待类别")),
                        trText(QStringLiteral("次数 / 采样")), trText(QStringLiteral("累计等待 (ms)")),
                        trText(QStringLiteral("平均等待 (ms)")), trText(QStringLiteral("来源"))},
            QVector<int>{240, 120, 100, 115, 105, 110}, card);
        waitTable_->setObjectName(QStringLiteral("oracleWaitTable"));
        waitTable_->setMinimumHeight(130);
        cLayout->addWidget(waitTable_);
        layout->addWidget(card);
    }

    // Card 4: RMAN Backup Wizard
    {
        auto *card = makeCard(container);
        card->setObjectName(QStringLiteral("oracleRmanCard"));
        auto *cLayout = new QVBoxLayout(card);
        cLayout->setContentsMargins(16, 16, 16, 16);
        cLayout->setSpacing(12);

        auto *title = new QLabel(trText(QStringLiteral("RMAN 备份脚本向导（无凭据安全模式）")), card);
        applyRelativeFont(title, 1, true);
        cLayout->addWidget(title);

        auto *form = new QFormLayout();
        form->setHorizontalSpacing(12);
        form->setVerticalSpacing(8);

        rmanLevelSelect_ = new Select(card);
        rmanLevelSelect_->setObjectName(QStringLiteral("oracleRmanLevelSelect"));
        rmanLevelSelect_->addItem(trText(QStringLiteral("全量备份 (FULL)")), int(OracleRmanBackupLevel::Full));
        rmanLevelSelect_->addItem(trText(QStringLiteral("增量 0 级 (LEVEL 0)")), int(OracleRmanBackupLevel::IncrementalLevel0));
        rmanLevelSelect_->addItem(trText(QStringLiteral("增量 1 级 (LEVEL 1)")), int(OracleRmanBackupLevel::IncrementalLevel1));
        form->addRow(trText(QStringLiteral("备份级别")), rmanLevelSelect_);

        auto *numRow = new QHBoxLayout();
        numRow->setSpacing(12);
        rmanChannelsSpin_ = new NumberInput(card);
        rmanChannelsSpin_->setRange(1, 16);
        rmanChannelsSpin_->setValue(2);
        rmanChannelsSpin_->setPrefix(trText(QStringLiteral("通道数 ")));
        numRow->addWidget(rmanChannelsSpin_);

        rmanRetentionSpin_ = new NumberInput(card);
        rmanRetentionSpin_->setRange(1, 3650);
        rmanRetentionSpin_->setValue(7);
        rmanRetentionSpin_->setPrefix(trText(QStringLiteral("保留窗口 ")));
        rmanRetentionSpin_->setSuffix(trText(QStringLiteral(" 天")));
        numRow->addWidget(rmanRetentionSpin_);
        numRow->addStretch(1);
        form->addRow(trText(QStringLiteral("策略参数")), numRow);

        rmanFormatInput_ = new TextInput(QStringLiteral("/backup/rman/%d_%T_%U.bkp"), card);
        rmanFormatInput_->setObjectName(QStringLiteral("oracleRmanFormatInput"));
        form->addRow(trText(QStringLiteral("路径模板")), rmanFormatInput_);

        rmanTagInput_ = new TextInput(QStringLiteral("NIGHTLY_BACKUP"), card);
        rmanTagInput_->setObjectName(QStringLiteral("oracleRmanTagInput"));
        form->addRow(trText(QStringLiteral("备份标签")), rmanTagInput_);

        auto *optRow = new QHBoxLayout();
        optRow->setSpacing(12);
        rmanCompressCheck_ = new CheckBox(trText(QStringLiteral("压缩备份集")), card);
        rmanCompressCheck_->setChecked(true);
        optRow->addWidget(rmanCompressCheck_);
        rmanArchiveLogCheck_ = new CheckBox(trText(QStringLiteral("包含归档日志")), card);
        rmanArchiveLogCheck_->setChecked(true);
        optRow->addWidget(rmanArchiveLogCheck_);
        rmanDeleteArchCheck_ = new CheckBox(trText(QStringLiteral("备份后删除归档")), card);
        optRow->addWidget(rmanDeleteArchCheck_);
        rmanControlFileCheck_ = new CheckBox(trText(QStringLiteral("控制文件自动备份")), card);
        rmanControlFileCheck_->setChecked(true);
        optRow->addWidget(rmanControlFileCheck_);
        rmanValidateOnlyCheck_ = new CheckBox(trText(QStringLiteral("仅校验 (VALIDATE)")), card);
        optRow->addWidget(rmanValidateOnlyCheck_);
        optRow->addStretch(1);
        form->addRow(trText(QStringLiteral("选项")), optRow);
        cLayout->addLayout(form);

        auto *btnRow = new QHBoxLayout();
        rmanPreviewBtn_ = new PushButton(trText(QStringLiteral("生成 RMAN 脚本预览")), card);
        rmanPreviewBtn_->setObjectName(QStringLiteral("oraclePreviewRmanBtn"));
        rmanPreviewBtn_->setProperty("primary", true);
        connect(rmanPreviewBtn_, &PushButton::clicked, this, [this] { onPreviewRmanScript(); });
        btnRow->addWidget(rmanPreviewBtn_);
        btnRow->addStretch(1);
        cLayout->addLayout(btnRow);
        layout->addWidget(card);
    }

    layout->addStretch(1);
    scroll->setWidget(container);
    outer->addWidget(scroll);
}

void OracleOpsPage::refreshThemeStyles() {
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

void OracleOpsPage::cancelActiveTask() {
    if (activeCancel_) {
        activeCancel_->store(true);
        logMessage(trText(QStringLiteral("正在取消 Oracle 运维任务")));
    }
}

void OracleOpsPage::logMessage(const QString &text) {
    if (logCallback_)
        logCallback_(text);
}

void OracleOpsPage::setBusy(bool busy) {
    busy_ = busy;
    PushButton *const btns[] = {tsLoadBtn_, schedLoadBtn_, sysWaitLoadBtn_, ashWaitLoadBtn_};
    for (PushButton *btn : btns) {
        if (btn)
            btn->setEnabled(!busy);
    }
}

void OracleOpsPage::startWorker(
    const QString &taskLabel,
    std::function<void(const Cancellation &, QPointer<OracleOpsPage>)> task) {
    if (busy_) {
        logMessage(trText(QStringLiteral("已有后台任务正在执行，请稍候")));
        return;
    }
    activeCancel_ = cancellation();
    const Cancellation cancel = activeCancel_;
    QPointer<OracleOpsPage> self(this);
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

void OracleOpsPage::onLoadTablespaces() {
    const ConnectionProfile prof = profile_;
    logMessage(buildOracleTablespacesSql());
    startWorker(trText(QStringLiteral("正在查询 Oracle 表空间与数据文件")),
                [prof](const Cancellation &cancel, QPointer<OracleOpsPage> self) {
                    QString err;
                    const auto rows = fetchOracleTablespaces(prof, cancel, &err);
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

void OracleOpsPage::onPreviewAddDatafile() {
    try {
        const QString sql = buildOracleAddDatafileSql(
            tsNameInput_->text(),
            datafilePathInput_->text(),
            datafileSizeSpin_->value(),
            datafileAutoExtendCheck_->isChecked(),
            datafileNextSpin_->value(),
            datafileMaxSpin_->value());
        logMessage(trText(QStringLiteral("-- Oracle 新增数据文件预览\n%1")).arg(sql));
    } catch (const std::exception &e) {
        logMessage(trText(QStringLiteral("参数校验失败：%1")).arg(QString::fromUtf8(e.what())));
    }
}

void OracleOpsPage::onPreviewResizeDatafile() {
    try {
        const QString sql = buildOracleResizeDatafileSql(
            datafilePathInput_->text(), resizeSizeSpin_->value());
        logMessage(trText(QStringLiteral("-- Oracle 调整数据文件大小预览\n%1")).arg(sql));
    } catch (const std::exception &e) {
        logMessage(trText(QStringLiteral("参数校验失败：%1")).arg(QString::fromUtf8(e.what())));
    }
}

void OracleOpsPage::populateTablespacesTable(const QVector<OracleTablespaceUsageEntry> &rows) {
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

void OracleOpsPage::onLoadSchedulerJobs() {
    const QString owner = schedOwnerFilterInput_->text().trimmed();
    const ConnectionProfile prof = profile_;
    logMessage(buildOracleSchedulerJobsSql(owner, 200));
    startWorker(trText(QStringLiteral("正在查询 Oracle Scheduler 作业")),
                [prof, owner](const Cancellation &cancel, QPointer<OracleOpsPage> self) {
                    QString err;
                    const auto rows = fetchOracleSchedulerJobs(prof, owner, 200, cancel, &err);
                    if (self.isNull())
                        return;
                    QMetaObject::invokeMethod(self.data(), [self, rows, err] {
                        if (self.isNull())
                            return;
                        if (!err.isEmpty()) {
                            self->logMessage(trText(QStringLiteral("查询调度作业失败：%1")).arg(err));
                        } else {
                            self->populateSchedulerJobsTable(rows);
                            self->logMessage(trText(QStringLiteral("已加载 %1 条调度作业")).arg(int(rows.size())));
                        }
                        self->setBusy(false);
                    }, Qt::QueuedConnection);
                });
}

void OracleOpsPage::onPreviewSchedulerAction(OracleSchedulerJobAction action) {
    try {
        const QString sql = buildOracleSchedulerJobActionSql(
            schedOwnerInput_->text(), schedJobNameInput_->text(), action);
        logMessage(trText(QStringLiteral("-- Oracle Scheduler 操作预览\n%1")).arg(sql));
    } catch (const std::exception &e) {
        logMessage(trText(QStringLiteral("参数校验失败：%1")).arg(QString::fromUtf8(e.what())));
    }
}

void OracleOpsPage::populateSchedulerJobsTable(const QVector<OracleSchedulerJobEntry> &rows) {
    schedJobs_ = rows;
    schedTable_->setRowCount(int(rows.size()));
    for (int i = 0; i < int(rows.size()); ++i) {
        const auto &r = rows.at(i);
        schedTable_->setItem(i, 0, makeItem(r.owner));
        schedTable_->setItem(i, 1, makeItem(r.jobName));
        schedTable_->setItem(i, 2, makeItem(r.jobType));
        schedTable_->setItem(i, 3, makeItem(r.state));
        schedTable_->setItem(i, 4, makeItem(r.enabled ? trText(QStringLiteral("是")) : trText(QStringLiteral("否")), Qt::AlignCenter));
        schedTable_->setItem(i, 5, makeItem(QString::number(r.runCount), Qt::AlignRight | Qt::AlignVCenter));
        schedTable_->setItem(i, 6, makeItem(QString::number(r.failureCount), Qt::AlignRight | Qt::AlignVCenter));
    }
}

void OracleOpsPage::onLoadSystemWaits() {
    const int limit = waitLimitSpin_->value();
    const ConnectionProfile prof = profile_;
    logMessage(buildOracleSystemWaitEventsSql(limit));
    startWorker(trText(QStringLiteral("正在查询 V$SYSTEM_EVENT 等待事件")),
                [prof, limit](const Cancellation &cancel, QPointer<OracleOpsPage> self) {
                    QString err;
                    const auto rows = fetchOracleSystemWaitEvents(prof, limit, cancel, &err);
                    if (self.isNull())
                        return;
                    QMetaObject::invokeMethod(self.data(), [self, rows, err] {
                        if (self.isNull())
                            return;
                        if (!err.isEmpty()) {
                            self->logMessage(trText(QStringLiteral("查询系统等待事件失败：%1")).arg(err));
                        } else {
                            self->populateWaitEventsTable(rows);
                            self->logMessage(trText(QStringLiteral("已加载 %1 条系统等待事件")).arg(int(rows.size())));
                        }
                        self->setBusy(false);
                    }, Qt::QueuedConnection);
                });
}

void OracleOpsPage::onLoadAshWaits() {
    const int minutes = ashMinutesSpin_->value();
    const int limit = waitLimitSpin_->value();
    const ConnectionProfile prof = profile_;
    logMessage(buildOracleAshWaitSummarySql(minutes, limit));
    startWorker(trText(QStringLiteral("正在查询 ASH 最近等待摘要")),
                [prof, minutes, limit](const Cancellation &cancel, QPointer<OracleOpsPage> self) {
                    QString err;
                    const auto rows = fetchOracleAshWaitSummary(prof, minutes, limit, cancel, &err);
                    if (self.isNull())
                        return;
                    QMetaObject::invokeMethod(self.data(), [self, rows, err] {
                        if (self.isNull())
                            return;
                        if (!err.isEmpty()) {
                            self->logMessage(trText(QStringLiteral("查询 ASH 摘要失败：%1")).arg(err));
                        } else {
                            self->populateWaitEventsTable(rows);
                            self->logMessage(trText(QStringLiteral("已加载 %1 条 ASH 等待摘要")).arg(int(rows.size())));
                        }
                        self->setBusy(false);
                    }, Qt::QueuedConnection);
                });
}

void OracleOpsPage::populateWaitEventsTable(const QVector<OracleWaitEventEntry> &rows) {
    waitEvents_ = rows;
    waitTable_->setRowCount(int(rows.size()));
    for (int i = 0; i < int(rows.size()); ++i) {
        const auto &r = rows.at(i);
        waitTable_->setItem(i, 0, makeItem(r.eventName));
        waitTable_->setItem(i, 1, makeItem(r.waitClass));
        waitTable_->setItem(i, 2, makeItem(QString::number(r.totalWaits), Qt::AlignRight | Qt::AlignVCenter));
        waitTable_->setItem(i, 3, makeItem(QString::number(r.timeWaitedMs, 'f', 2), Qt::AlignRight | Qt::AlignVCenter));
        waitTable_->setItem(i, 4, makeItem(QString::number(r.avgWaitMs, 'f', 2), Qt::AlignRight | Qt::AlignVCenter));
        waitTable_->setItem(i, 5, makeItem(r.source));
    }
}

void OracleOpsPage::onPreviewRmanScript() {
    try {
        OracleRmanBackupOptions opt;
        opt.level = static_cast<OracleRmanBackupLevel>(rmanLevelSelect_->currentData().toInt());
        opt.compressedBackupset = rmanCompressCheck_->isChecked();
        opt.includeArchiveLog = rmanArchiveLogCheck_->isChecked();
        opt.deleteInputArchiveLog = rmanDeleteArchCheck_->isChecked();
        opt.includeControlFile = rmanControlFileCheck_->isChecked();
        opt.validateOnly = rmanValidateOnlyCheck_->isChecked();
        opt.channels = rmanChannelsSpin_->value();
        opt.retentionRecoveryWindowDays = rmanRetentionSpin_->value();
        opt.formatPattern = rmanFormatInput_->text().trimmed();
        opt.tag = rmanTagInput_->text().trimmed();
        logMessage(buildOracleRmanBackupScript(opt));
    } catch (const std::exception &e) {
        logMessage(trText(QStringLiteral("参数校验失败：%1")).arg(QString::fromUtf8(e.what())));
    }
}

} // namespace quesail::ui
