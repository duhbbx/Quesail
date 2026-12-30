// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "doris_mv_page.hpp"

#include "chrome_buttons.hpp"
#include "components.hpp"
#include "quesail/i18n.hpp"
#include "select.hpp"

#include <QComboBox>
#include <QFormLayout>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QTableWidget>
#include <QVBoxLayout>

#include <stdexcept>
#include <utility>

namespace quesail::ui {
namespace {

constexpr Qt::Alignment kAlignL = Qt::AlignLeft | Qt::AlignVCenter;
constexpr Qt::Alignment kAlignR = Qt::AlignRight | Qt::AlignVCenter;
constexpr Qt::Alignment kAlignC = Qt::AlignCenter;

QString boolText(bool value) {
    return value ? trText(QStringLiteral("是")) : trText(QStringLiteral("否"));
}

} // namespace

DorisMvPage::DorisMvPage(DorisPageHost host, QWidget *parent)
    : QWidget(parent),
      host_(std::move(host)) {
    setObjectName(QStringLiteral("dorisMvPage"));

    auto *outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);
    outer->setSpacing(0);

    auto *scroll = new QScrollArea(this);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);

    auto *content = new QWidget(scroll);
    auto *root = new QVBoxLayout(content);
    root->setContentsMargins(2, 2, 2, 2);
    root->setSpacing(12);

    root->addWidget(buildInventoryCard(content));
    root->addWidget(buildTasksCard(content));
    root->addWidget(buildCreateWizardCard(content));
    root->addStretch(1);

    scroll->setWidget(content);
    outer->addWidget(scroll);

    syncScheduleControls();
    updateActionStates();
}

QFrame *DorisMvPage::buildInventoryCard(QWidget *parent) {
    QFrame *card = dorisUi::makeCard(parent, cards_);
    QVBoxLayout *layout = dorisUi::makeCardLayout(card);
    layout->addWidget(dorisUi::makeSectionTitle(trText(QStringLiteral("异步物化视图清单（mv_infos）")), card));

    auto *filterRow = new QHBoxLayout;
    filterRow->setContentsMargins(0, 0, 0, 0);
    filterRow->setSpacing(8);
    filterRow->addWidget(new QLabel(trText(QStringLiteral("数据库")), card));
    invDbInput_ = new TextInput(card);
    invDbInput_->setObjectName(QStringLiteral("dorisMvDbInput"));
    invDbInput_->setPlaceholderText(trText(QStringLiteral("留空则执行 SHOW MATERIALIZED VIEWS")));
    invDbInput_->setText(host_.profile.database);
    filterRow->addWidget(invDbInput_, 1);

    refreshListBtn_ = new PushButton(trText(QStringLiteral("刷新清单")), card);
    refreshListBtn_->setObjectName(QStringLiteral("dorisMvRefreshListBtn"));
    refreshListBtn_->setIcon(quickActionIcon(QuickActionIcon::Refresh, false));
    filterRow->addWidget(refreshListBtn_);
    layout->addLayout(filterRow);
    actionButtons_.append(refreshListBtn_);

    const QStringList headers{
        trText(QStringLiteral("名称")),
        trText(QStringLiteral("作业名")),
        trText(QStringLiteral("状态")),
        trText(QStringLiteral("刷新状态")),
        trText(QStringLiteral("基表同步")),
        trText(QStringLiteral("最近刷新时间")),
        trText(QStringLiteral("错误信息")),
        trText(QStringLiteral("定义 SQL"))};
    const QVector<int> widths{150, 150, 90, 90, 76, 150, 180, 220};
    mvTable_ = dorisUi::makeReadOnlyTable(headers, widths, QStringLiteral("dorisMvTable"), card);
    mvTable_->setMinimumHeight(180);
    layout->addWidget(mvTable_);

    auto *targetRow = new QHBoxLayout;
    targetRow->setContentsMargins(0, 0, 0, 0);
    targetRow->setSpacing(8);
    targetRow->addWidget(new QLabel(trText(QStringLiteral("目标库")), card));
    targetDbInput_ = new TextInput(card);
    targetDbInput_->setObjectName(QStringLiteral("dorisMvTargetDbInput"));
    targetDbInput_->setText(host_.profile.database);
    targetRow->addWidget(targetDbInput_);

    targetRow->addWidget(new QLabel(trText(QStringLiteral("目标物化视图")), card));
    targetNameInput_ = new TextInput(card);
    targetNameInput_->setObjectName(QStringLiteral("dorisMvTargetNameInput"));
    targetNameInput_->setPlaceholderText(trText(QStringLiteral("点击表格行或手动输入名称")));
    targetRow->addWidget(targetNameInput_, 1);
    layout->addLayout(targetRow);

    auto *btnRow = new QHBoxLayout;
    btnRow->setContentsMargins(0, 0, 0, 0);
    btnRow->setSpacing(8);
    refreshAutoBtn_ = new PushButton(trText(QStringLiteral("增量刷新")), card);
    refreshAutoBtn_->setObjectName(QStringLiteral("dorisMvRefreshAutoBtn"));
    refreshCompleteBtn_ = new PushButton(trText(QStringLiteral("全量刷新")), card);
    refreshCompleteBtn_->setObjectName(QStringLiteral("dorisMvRefreshCompleteBtn"));
    pauseBtn_ = new PushButton(trText(QStringLiteral("暂停作业")), card);
    pauseBtn_->setObjectName(QStringLiteral("dorisMvPauseBtn"));
    resumeBtn_ = new PushButton(trText(QStringLiteral("恢复作业")), card);
    resumeBtn_->setObjectName(QStringLiteral("dorisMvResumeBtn"));
    dropBtn_ = new PushButton(trText(QStringLiteral("删除视图")), card);
    dropBtn_->setObjectName(QStringLiteral("dorisMvDropBtn"));
    previewBtn_ = new PushButton(trText(QStringLiteral("预览 SQL")), card);
    previewBtn_->setObjectName(QStringLiteral("dorisMvPreviewBtn"));
    btnRow->addWidget(refreshAutoBtn_);
    btnRow->addWidget(refreshCompleteBtn_);
    btnRow->addWidget(pauseBtn_);
    btnRow->addWidget(resumeBtn_);
    btnRow->addWidget(dropBtn_);
    btnRow->addStretch(1);
    btnRow->addWidget(previewBtn_);
    layout->addLayout(btnRow);

    actionButtons_.append(refreshAutoBtn_);
    actionButtons_.append(refreshCompleteBtn_);
    actionButtons_.append(pauseBtn_);
    actionButtons_.append(resumeBtn_);
    actionButtons_.append(dropBtn_);
    actionButtons_.append(previewBtn_);

    connect(refreshListBtn_, &QPushButton::clicked, this, [this] { refreshAsyncMvs(); });
    connect(refreshAutoBtn_, &QPushButton::clicked, this, [this] { runRefreshMv(false); });
    connect(refreshCompleteBtn_, &QPushButton::clicked, this, [this] { runRefreshMv(true); });
    connect(pauseBtn_, &QPushButton::clicked, this, [this] { runPauseMv(); });
    connect(resumeBtn_, &QPushButton::clicked, this, [this] { runResumeMv(); });
    connect(dropBtn_, &QPushButton::clicked, this, [this] { runDropMv(); });
    connect(previewBtn_, &QPushButton::clicked, this, [this] { previewTargetMvSql(); });
    connect(mvTable_, &QTableWidget::cellClicked, this, [this](int row, int) {
        if (row < 0 || row >= int(mvRows_.size()))
            return;
        const DorisAsyncMvInfo &info = mvRows_.at(row);
        const QString db = invDbInput_->text().trimmed();
        setMvTarget(db.isEmpty() ? targetDbInput_->text().trimmed() : db, info.name);
        if (!info.jobName.trimmed().isEmpty())
            taskJobInput_->setText(info.jobName.trimmed());
        else if (!info.name.trimmed().isEmpty())
            taskJobInput_->setText(info.name.trimmed());
    });

    return card;
}

QFrame *DorisMvPage::buildTasksCard(QWidget *parent) {
    QFrame *card = dorisUi::makeCard(parent, cards_);
    QVBoxLayout *layout = dorisUi::makeCardLayout(card);
    layout->addWidget(dorisUi::makeSectionTitle(trText(QStringLiteral("物化视图任务历史（tasks）")), card));

    auto *filterRow = new QHBoxLayout;
    filterRow->setContentsMargins(0, 0, 0, 0);
    filterRow->setSpacing(8);
    filterRow->addWidget(new QLabel(trText(QStringLiteral("作业过滤")), card));
    taskJobInput_ = new TextInput(card);
    taskJobInput_->setObjectName(QStringLiteral("dorisMvTaskJobInput"));
    taskJobInput_->setPlaceholderText(trText(QStringLiteral("可选，按 JobName 精确过滤")));
    filterRow->addWidget(taskJobInput_, 1);

    filterRow->addWidget(new QLabel(trText(QStringLiteral("条数上限")), card));
    taskLimitSpin_ = new NumberInput(card);
    taskLimitSpin_->setObjectName(QStringLiteral("dorisMvTaskLimitSpin"));
    taskLimitSpin_->setRange(1, 500);
    taskLimitSpin_->setValue(100);
    filterRow->addWidget(taskLimitSpin_);

    refreshTasksBtn_ = new PushButton(trText(QStringLiteral("刷新任务")), card);
    refreshTasksBtn_->setObjectName(QStringLiteral("dorisMvTaskRefreshBtn"));
    refreshTasksBtn_->setIcon(quickActionIcon(QuickActionIcon::Refresh, false));
    filterRow->addWidget(refreshTasksBtn_);
    layout->addLayout(filterRow);
    actionButtons_.append(refreshTasksBtn_);

    const QStringList headers{
        trText(QStringLiteral("任务 ID")),
        trText(QStringLiteral("作业名")),
        trText(QStringLiteral("状态")),
        trText(QStringLiteral("进度")),
        trText(QStringLiteral("创建时间")),
        trText(QStringLiteral("开始时间")),
        trText(QStringLiteral("结束时间")),
        trText(QStringLiteral("耗时(ms)")),
        trText(QStringLiteral("刷新分区")),
        trText(QStringLiteral("错误信息"))};
    const QVector<int> widths{110, 140, 90, 76, 145, 145, 145, 86, 140, 180};
    taskTable_ = dorisUi::makeReadOnlyTable(headers, widths, QStringLiteral("dorisMvTaskTable"), card);
    taskTable_->setMinimumHeight(170);
    layout->addWidget(taskTable_);

    auto *cancelRow = new QHBoxLayout;
    cancelRow->setContentsMargins(0, 0, 0, 0);
    cancelRow->setSpacing(8);
    cancelRow->addWidget(new QLabel(trText(QStringLiteral("任务 ID / 名称")), card));
    cancelTaskInput_ = new TextInput(card);
    cancelTaskInput_->setObjectName(QStringLiteral("dorisMvCancelTaskInput"));
    cancelTaskInput_->setPlaceholderText(trText(QStringLiteral("留空则取消目标物化视图当前任务")));
    cancelRow->addWidget(cancelTaskInput_, 1);

    cancelTaskBtn_ = new PushButton(trText(QStringLiteral("取消任务")), card);
    cancelTaskBtn_->setObjectName(QStringLiteral("dorisMvCancelTaskBtn"));
    cancelTaskBtn_->setIcon(quickActionIcon(QuickActionIcon::Stop, false));
    cancelRow->addWidget(cancelTaskBtn_);
    layout->addLayout(cancelRow);
    actionButtons_.append(cancelTaskBtn_);

    connect(refreshTasksBtn_, &QPushButton::clicked, this, [this] { refreshMvTasks(); });
    connect(cancelTaskBtn_, &QPushButton::clicked, this, [this] { runCancelMvTask(); });
    connect(taskTable_, &QTableWidget::cellClicked, this, [this](int row, int) {
        if (row < 0 || row >= int(taskRows_.size()))
            return;
        const DorisMvTaskInfo &task = taskRows_.at(row);
        if (!task.taskId.trimmed().isEmpty())
            cancelTaskInput_->setText(task.taskId.trimmed());
        if (!task.jobName.trimmed().isEmpty())
            taskJobInput_->setText(task.jobName.trimmed());
    });

    return card;
}

QFrame *DorisMvPage::buildCreateWizardCard(QWidget *parent) {
    QFrame *card = dorisUi::makeCard(parent, cards_);
    QVBoxLayout *layout = dorisUi::makeCardLayout(card);
    layout->addWidget(dorisUi::makeSectionTitle(trText(QStringLiteral("创建异步物化视图向导")), card));

    auto *form = new QFormLayout;
    form->setLabelAlignment(kAlignL);
    form->setHorizontalSpacing(12);
    form->setVerticalSpacing(8);

    createDbInput_ = new TextInput(card);
    createDbInput_->setObjectName(QStringLiteral("dorisMvCreateDbInput"));
    createDbInput_->setText(host_.profile.database);
    form->addRow(trText(QStringLiteral("目标数据库")), createDbInput_);

    createNameInput_ = new TextInput(card);
    createNameInput_->setObjectName(QStringLiteral("dorisMvCreateNameInput"));
    createNameInput_->setPlaceholderText(trText(QStringLiteral("例如 mv_daily_orders")));
    form->addRow(trText(QStringLiteral("物化视图名称")), createNameInput_);

    buildModeSelect_ = new Select(card);
    buildModeSelect_->setObjectName(QStringLiteral("dorisMvBuildModeSelect"));
    buildModeSelect_->addItem(QStringLiteral("IMMEDIATE"), QStringLiteral("IMMEDIATE"));
    buildModeSelect_->addItem(QStringLiteral("DEFERRED"), QStringLiteral("DEFERRED"));
    form->addRow(trText(QStringLiteral("构建模式")), buildModeSelect_);

    refreshMethodSelect_ = new Select(card);
    refreshMethodSelect_->setObjectName(QStringLiteral("dorisMvRefreshMethodSelect"));
    refreshMethodSelect_->addItem(QStringLiteral("AUTO"), QStringLiteral("AUTO"));
    refreshMethodSelect_->addItem(QStringLiteral("COMPLETE"), QStringLiteral("COMPLETE"));
    form->addRow(trText(QStringLiteral("刷新方式")), refreshMethodSelect_);

    auto *triggerRow = new QHBoxLayout;
    triggerRow->setContentsMargins(0, 0, 0, 0);
    triggerRow->setSpacing(8);
    refreshTriggerSelect_ = new Select(card);
    refreshTriggerSelect_->setObjectName(QStringLiteral("dorisMvRefreshTriggerSelect"));
    refreshTriggerSelect_->addItem(QStringLiteral("ON MANUAL"), QStringLiteral("ON MANUAL"));
    refreshTriggerSelect_->addItem(QStringLiteral("ON COMMIT"), QStringLiteral("ON COMMIT"));
    refreshTriggerSelect_->addItem(QStringLiteral("ON SCHEDULE"), QStringLiteral("ON SCHEDULE"));

    scheduleIntervalSpin_ = new NumberInput(card);
    scheduleIntervalSpin_->setObjectName(QStringLiteral("dorisMvScheduleIntervalSpin"));
    scheduleIntervalSpin_->setRange(1, 10000);
    scheduleIntervalSpin_->setValue(1);

    scheduleUnitSelect_ = new Select(card);
    scheduleUnitSelect_->setObjectName(QStringLiteral("dorisMvScheduleUnitSelect"));
    scheduleUnitSelect_->addItem(QStringLiteral("MINUTE"), QStringLiteral("MINUTE"));
    scheduleUnitSelect_->addItem(QStringLiteral("HOUR"), QStringLiteral("HOUR"));
    scheduleUnitSelect_->addItem(QStringLiteral("DAY"), QStringLiteral("DAY"));
    scheduleUnitSelect_->setCurrentIndex(1);

    triggerRow->addWidget(refreshTriggerSelect_);
    triggerRow->addWidget(new QLabel(trText(QStringLiteral("间隔")), card));
    triggerRow->addWidget(scheduleIntervalSpin_);
    triggerRow->addWidget(scheduleUnitSelect_);
    triggerRow->addStretch(1);
    form->addRow(trText(QStringLiteral("刷新触发")), triggerRow);

    partitionByInput_ = new TextInput(card);
    partitionByInput_->setObjectName(QStringLiteral("dorisMvPartitionByInput"));
    partitionByInput_->setPlaceholderText(trText(QStringLiteral("可选，例如 date_trunc(`dt`, 'day')")));
    form->addRow(trText(QStringLiteral("分区表达式")), partitionByInput_);

    distributedByInput_ = new TextInput(card);
    distributedByInput_->setObjectName(QStringLiteral("dorisMvDistributedByInput"));
    distributedByInput_->setPlaceholderText(trText(QStringLiteral("可选，列名或 RANDOM，留空默认 RANDOM")));
    form->addRow(trText(QStringLiteral("分桶键")), distributedByInput_);

    auto *storageRow = new QHBoxLayout;
    storageRow->setContentsMargins(0, 0, 0, 0);
    storageRow->setSpacing(10);
    bucketsSpin_ = new NumberInput(card);
    bucketsSpin_->setObjectName(QStringLiteral("dorisMvBucketsSpin"));
    bucketsSpin_->setRange(1, 1024);
    bucketsSpin_->setValue(8);
    replicationSpin_ = new NumberInput(card);
    replicationSpin_->setObjectName(QStringLiteral("dorisMvReplicationSpin"));
    replicationSpin_->setRange(1, 32);
    replicationSpin_->setValue(1);
    storageRow->addWidget(new QLabel(trText(QStringLiteral("分桶数")), card));
    storageRow->addWidget(bucketsSpin_);
    storageRow->addWidget(new QLabel(trText(QStringLiteral("副本数")), card));
    storageRow->addWidget(replicationSpin_);
    storageRow->addStretch(1);
    form->addRow(trText(QStringLiteral("存储参数")), storageRow);

    commentInput_ = new TextInput(card);
    commentInput_->setObjectName(QStringLiteral("dorisMvCommentInput"));
    commentInput_->setPlaceholderText(trText(QStringLiteral("可选备注")));
    form->addRow(trText(QStringLiteral("备注")), commentInput_);

    querySqlInput_ = new MultiLineInput(card);
    querySqlInput_->setObjectName(QStringLiteral("dorisMvQuerySqlInput"));
    querySqlInput_->setMinimumHeight(110);
    querySqlInput_->setPlaceholderText(trText(QStringLiteral("输入定义异步物化视图的 SELECT 查询语句")));
    form->addRow(trText(QStringLiteral("查询 SQL")), querySqlInput_);

    layout->addLayout(form);

    auto *btnRow = new QHBoxLayout;
    btnRow->setContentsMargins(0, 0, 0, 0);
    btnRow->setSpacing(8);
    btnRow->addStretch(1);
    previewDdlBtn_ = new PushButton(trText(QStringLiteral("预览 DDL")), card);
    previewDdlBtn_->setObjectName(QStringLiteral("dorisMvPreviewDdlBtn"));
    previewDdlBtn_->setIcon(quickActionIcon(QuickActionIcon::Copy, false));
    executeCreateBtn_ = new PushButton(trText(QStringLiteral("执行创建")), card);
    executeCreateBtn_->setObjectName(QStringLiteral("dorisMvExecuteCreateBtn"));
    executeCreateBtn_->setProperty("primary", true);
    executeCreateBtn_->setIcon(quickActionIcon(QuickActionIcon::Run, false, Qt::white));
    btnRow->addWidget(previewDdlBtn_);
    btnRow->addWidget(executeCreateBtn_);
    layout->addLayout(btnRow);

    actionButtons_.append(previewDdlBtn_);
    actionButtons_.append(executeCreateBtn_);

    connect(refreshTriggerSelect_, qOverload<int>(&QComboBox::currentIndexChanged), this,
            [this] { syncScheduleControls(); });
    connect(previewDdlBtn_, &QPushButton::clicked, this, [this] { previewCreateMvSql(); });
    connect(executeCreateBtn_, &QPushButton::clicked, this, [this] { runCreateMv(); });

    return card;
}

DorisAsyncMvCreateSpec DorisMvPage::buildCreateSpec() const {
    DorisAsyncMvCreateSpec spec;
    spec.dbName = createDbInput_->text().trimmed();
    spec.mvName = createNameInput_->text().trimmed();
    spec.buildMode = buildModeSelect_->currentData().toString();
    spec.refreshMethod = refreshMethodSelect_->currentData().toString();
    spec.refreshTrigger = refreshTriggerSelect_->currentData().toString();
    spec.scheduleIntervalValue = scheduleIntervalSpin_->value();
    spec.scheduleIntervalUnit = scheduleUnitSelect_->currentData().toString();
    spec.partitionBy = partitionByInput_->text().trimmed();
    spec.distributedBy = distributedByInput_->text().trimmed();
    spec.buckets = bucketsSpin_->value();
    spec.replicationNum = replicationSpin_->value();
    spec.comment = commentInput_->text().trimmed();
    spec.querySql = querySqlInput_->toPlainText();
    return spec;
}

void DorisMvPage::setBusy(bool busy) {
    busy_ = busy;
    updateActionStates();
}

void DorisMvPage::refreshThemeStyles() {
    dorisUi::refreshCardsTheme(cards_);
}

void DorisMvPage::setMvTarget(const QString &dbName, const QString &mvName) {
    targetDbInput_->setText(dbName.trimmed());
    targetNameInput_->setText(mvName.trimmed());
}

void DorisMvPage::previewCreateMvSql() {
    try {
        const QString sql = buildDorisCreateAsyncMvSql(buildCreateSpec());
        if (host_.previewSql) {
            host_.previewSql(trText(QStringLiteral("-- 创建异步物化视图 DDL")),
                             sql,
                             trText(QStringLiteral("已生成创建异步物化视图 DDL 预览")));
        }
    } catch (const std::exception &ex) {
        reportError(QString::fromUtf8(ex.what()));
    }
}

void DorisMvPage::previewRefreshMvSql(bool complete) {
    try {
        const QString sql = buildDorisRefreshMvSql(
            targetDbInput_->text().trimmed(), targetNameInput_->text().trimmed(), complete);
        if (host_.previewSql) {
            host_.previewSql(
                complete ? trText(QStringLiteral("-- 全量刷新异步物化视图"))
                         : trText(QStringLiteral("-- 增量刷新异步物化视图")),
                sql,
                trText(QStringLiteral("已生成刷新异步物化视图 SQL 预览")));
        }
    } catch (const std::exception &ex) {
        reportError(QString::fromUtf8(ex.what()));
    }
}

void DorisMvPage::refreshAsyncMvs() {
    try {
        const QString sql = buildDorisShowAsyncMvsSql(invDbInput_->text().trimmed());
        if (!host_.runFetchSql) {
            if (host_.previewSql) {
                host_.previewSql(trText(QStringLiteral("-- 查询异步物化视图清单")),
                                 sql,
                                 trText(QStringLiteral("已生成清单查询 SQL")));
            }
            return;
        }
        host_.runFetchSql(
            trText(QStringLiteral("刷新物化视图清单")),
            trText(QStringLiteral("-- 查询异步物化视图清单")),
            sql,
            200,
            [this](const QueryResult &result) {
                mvRows_ = parseDorisAsyncMvs(result);
                mvTable_->setRowCount(int(mvRows_.size()));
                for (int r = 0; r < int(mvRows_.size()); ++r) {
                    const DorisAsyncMvInfo &info = mvRows_.at(r);
                    dorisUi::setTableRow(
                        mvTable_,
                        r,
                        QStringList{info.name,
                                    info.jobName,
                                    info.state,
                                    info.refreshState,
                                    boolText(info.syncWithBaseTables),
                                    info.lastRefreshTime,
                                    info.errorMsg,
                                    info.querySql},
                        QVector<Qt::Alignment>{kAlignL, kAlignL, kAlignC, kAlignC, kAlignC, kAlignL, kAlignL, kAlignL});
                }
                if (host_.setStatus) {
                    host_.setStatus(
                        trText(QStringLiteral("已加载 %1 个异步物化视图")).arg(int(mvRows_.size())),
                        QStringLiteral("ok"));
                }
            });
    } catch (const std::exception &ex) {
        reportError(QString::fromUtf8(ex.what()));
    }
}

void DorisMvPage::refreshMvTasks() {
    try {
        const QString sql = buildDorisShowMvTasksSql(
            taskJobInput_->text().trimmed(), taskLimitSpin_->value());
        if (!host_.runFetchSql) {
            if (host_.previewSql) {
                host_.previewSql(trText(QStringLiteral("-- 查询物化视图任务历史")),
                                 sql,
                                 trText(QStringLiteral("已生成任务查询 SQL")));
            }
            return;
        }
        host_.runFetchSql(
            trText(QStringLiteral("刷新物化视图任务")),
            trText(QStringLiteral("-- 查询物化视图任务历史")),
            sql,
            taskLimitSpin_->value(),
            [this](const QueryResult &result) {
                taskRows_ = parseDorisMvTasks(result);
                taskTable_->setRowCount(int(taskRows_.size()));
                for (int r = 0; r < int(taskRows_.size()); ++r) {
                    const DorisMvTaskInfo &task = taskRows_.at(r);
                    dorisUi::setTableRow(
                        taskTable_,
                        r,
                        QStringList{task.taskId,
                                    task.jobName,
                                    task.status,
                                    task.progress,
                                    task.createTime,
                                    task.startTime,
                                    task.finishTime,
                                    QString::number(task.durationMs),
                                    task.refreshedPartitions,
                                    task.errorMsg},
                        QVector<Qt::Alignment>{kAlignL, kAlignL, kAlignC, kAlignC, kAlignL, kAlignL, kAlignL, kAlignR, kAlignL, kAlignL});
                }
                if (host_.setStatus) {
                    host_.setStatus(
                        trText(QStringLiteral("已加载 %1 条物化视图任务记录")).arg(int(taskRows_.size())),
                        QStringLiteral("ok"));
                }
            });
    } catch (const std::exception &ex) {
        reportError(QString::fromUtf8(ex.what()));
    }
}

void DorisMvPage::runRefreshMv(bool complete) {
    try {
        const QString sql = buildDorisRefreshMvSql(
            targetDbInput_->text().trimmed(), targetNameInput_->text().trimmed(), complete);
        if (host_.runSqlAction) {
            host_.runSqlAction(
                complete ? trText(QStringLiteral("全量刷新物化视图"))
                         : trText(QStringLiteral("增量刷新物化视图")),
                sql,
                trText(QStringLiteral("已提交刷新")));
        } else if (host_.previewSql) {
            host_.previewSql(trText(QStringLiteral("-- 刷新异步物化视图")), sql,
                             trText(QStringLiteral("已生成刷新 SQL")));
        }
    } catch (const std::exception &ex) {
        reportError(QString::fromUtf8(ex.what()));
    }
}

void DorisMvPage::runPauseMv() {
    try {
        const QString sql = buildDorisPauseMvSql(
            targetDbInput_->text().trimmed(), targetNameInput_->text().trimmed());
        if (host_.runSqlAction) {
            host_.runSqlAction(trText(QStringLiteral("暂停物化视图作业")), sql,
                               trText(QStringLiteral("已暂停")));
        } else if (host_.previewSql) {
            host_.previewSql(trText(QStringLiteral("-- 暂停异步物化视图作业")), sql,
                             trText(QStringLiteral("已生成暂停 SQL")));
        }
    } catch (const std::exception &ex) {
        reportError(QString::fromUtf8(ex.what()));
    }
}

void DorisMvPage::runResumeMv() {
    try {
        const QString sql = buildDorisResumeMvSql(
            targetDbInput_->text().trimmed(), targetNameInput_->text().trimmed());
        if (host_.runSqlAction) {
            host_.runSqlAction(trText(QStringLiteral("恢复物化视图作业")), sql,
                               trText(QStringLiteral("已恢复")));
        } else if (host_.previewSql) {
            host_.previewSql(trText(QStringLiteral("-- 恢复异步物化视图作业")), sql,
                             trText(QStringLiteral("已生成恢复 SQL")));
        }
    } catch (const std::exception &ex) {
        reportError(QString::fromUtf8(ex.what()));
    }
}

void DorisMvPage::runDropMv() {
    try {
        const QString sql = buildDorisDropAsyncMvSql(
            targetDbInput_->text().trimmed(), targetNameInput_->text().trimmed(), true);
        if (host_.runSqlAction) {
            host_.runSqlAction(trText(QStringLiteral("删除异步物化视图")), sql,
                               trText(QStringLiteral("已删除")));
        } else if (host_.previewSql) {
            host_.previewSql(trText(QStringLiteral("-- 删除异步物化视图")), sql,
                             trText(QStringLiteral("已生成删除 SQL")));
        }
    } catch (const std::exception &ex) {
        reportError(QString::fromUtf8(ex.what()));
    }
}

void DorisMvPage::runCancelMvTask() {
    try {
        const QString sql = buildDorisCancelMvTaskSql(
            targetDbInput_->text().trimmed(),
            targetNameInput_->text().trimmed(),
            cancelTaskInput_->text().trimmed());
        if (host_.runSqlAction) {
            host_.runSqlAction(trText(QStringLiteral("取消物化视图任务")), sql,
                               trText(QStringLiteral("已取消")));
        } else if (host_.previewSql) {
            host_.previewSql(trText(QStringLiteral("-- 取消物化视图任务")), sql,
                             trText(QStringLiteral("已生成取消任务 SQL")));
        }
    } catch (const std::exception &ex) {
        reportError(QString::fromUtf8(ex.what()));
    }
}

void DorisMvPage::runCreateMv() {
    try {
        const QString sql = buildDorisCreateAsyncMvSql(buildCreateSpec());
        if (host_.runSqlAction) {
            host_.runSqlAction(trText(QStringLiteral("创建异步物化视图")), sql,
                               trText(QStringLiteral("已创建")));
        } else if (host_.previewSql) {
            host_.previewSql(trText(QStringLiteral("-- 创建异步物化视图 DDL")), sql,
                             trText(QStringLiteral("已生成创建 SQL")));
        }
    } catch (const std::exception &ex) {
        reportError(QString::fromUtf8(ex.what()));
    }
}

void DorisMvPage::previewTargetMvSql() {
    try {
        const QString db = targetDbInput_->text().trimmed();
        const QString name = targetNameInput_->text().trimmed();
        QStringList stmts;
        stmts.append(buildDorisRefreshMvSql(db, name, false));
        stmts.append(buildDorisRefreshMvSql(db, name, true));
        stmts.append(buildDorisPauseMvSql(db, name));
        stmts.append(buildDorisResumeMvSql(db, name));
        stmts.append(buildDorisDropAsyncMvSql(db, name, true));
        if (host_.previewSql) {
            host_.previewSql(trText(QStringLiteral("-- 异步物化视图常用操作 SQL")),
                             stmts.join(QLatin1Char('\n')),
                             trText(QStringLiteral("已生成物化视图操作 SQL 预览")));
        }
    } catch (const std::exception &ex) {
        reportError(QString::fromUtf8(ex.what()));
    }
}

void DorisMvPage::syncScheduleControls() {
    const bool scheduled = refreshTriggerSelect_->currentData().toString() == QLatin1String("ON SCHEDULE");
    scheduleIntervalSpin_->setEnabled(!busy_ && scheduled);
    scheduleUnitSelect_->setEnabled(!busy_ && scheduled);
}

void DorisMvPage::updateActionStates() {
    for (int i = 0; i < int(actionButtons_.size()); ++i) {
        if (actionButtons_.at(i))
            actionButtons_.at(i)->setEnabled(!busy_);
    }
    syncScheduleControls();
}

void DorisMvPage::reportError(const QString &message) {
    if (host_.setStatus)
        host_.setStatus(message, QStringLiteral("error"));
    if (host_.appendConsole)
        host_.appendConsole(message);
}

} // namespace quesail::ui
