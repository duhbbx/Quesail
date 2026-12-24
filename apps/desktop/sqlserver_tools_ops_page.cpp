// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "sqlserver_tools_ops_page.hpp"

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

SqlServerOpsPage::SqlServerOpsPage(const ConnectionProfile &profile,
                                   std::function<void(const QString &)> logCallback,
                                   QWidget *parent)
    : QWidget(parent), profile_(profile), logCallback_(std::move(logCallback)) {
    setObjectName(QStringLiteral("sqlServerOpsPage"));
    buildUi();
    bindThemeRefresh(this, [this] { refreshThemeStyles(); });
    refreshThemeStyles();
}

SqlServerOpsPage::~SqlServerOpsPage() {
    if (activeCancel_)
        activeCancel_->store(true);
}

QFrame *SqlServerOpsPage::makeCard(QWidget *parent) {
    auto *card = new QFrame(parent);
    styleCardPanel(card);
    cards_.append(card);
    return card;
}

QTableWidget *SqlServerOpsPage::makeStyledTable(const QStringList &headers,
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

void SqlServerOpsPage::buildUi() {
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

    // Card 1: Agent Jobs
    {
        auto *card = makeCard(container);
        card->setObjectName(QStringLiteral("sqlServerAgentJobsCard"));
        auto *cLayout = new QVBoxLayout(card);
        cLayout->setContentsMargins(16, 16, 16, 16);
        cLayout->setSpacing(12);

        auto *title = new QLabel(trText(QStringLiteral("SQL Server Agent 作业")), card);
        applyRelativeFont(title, 1, true);
        cLayout->addWidget(title);

        auto *form = new QFormLayout();
        form->setHorizontalSpacing(12);
        form->setVerticalSpacing(8);

        jobsLimitSpin_ = new NumberInput(card);
        jobsLimitSpin_->setRange(10, 500);
        jobsLimitSpin_->setValue(200);
        form->addRow(trText(QStringLiteral("返回上限")), jobsLimitSpin_);

        jobNameInput_ = new TextInput(card);
        jobNameInput_->setObjectName(QStringLiteral("sqlServerAgentJobNameInput"));
        jobNameInput_->setPlaceholderText(trText(QStringLiteral("输入或选择 Agent 作业名")));
        form->addRow(trText(QStringLiteral("作业名称")), jobNameInput_);

        jobStepInput_ = new TextInput(card);
        jobStepInput_->setObjectName(QStringLiteral("sqlServerAgentJobStepInput"));
        jobStepInput_->setPlaceholderText(trText(QStringLiteral("可选：起始步骤名")));
        form->addRow(trText(QStringLiteral("步骤名称")), jobStepInput_);
        cLayout->addLayout(form);

        auto *btnRow = new QHBoxLayout();
        btnRow->setSpacing(8);
        jobsLoadBtn_ = new PushButton(trText(QStringLiteral("刷新作业列表")), card);
        jobsLoadBtn_->setObjectName(QStringLiteral("sqlServerLoadJobsBtn"));
        jobsLoadBtn_->setProperty("primary", true);
        connect(jobsLoadBtn_, &PushButton::clicked, this, [this] { onLoadJobs(); });
        btnRow->addWidget(jobsLoadBtn_);

        jobStartPreviewBtn_ = new PushButton(trText(QStringLiteral("预览启动作业")), card);
        jobStartPreviewBtn_->setObjectName(QStringLiteral("sqlServerPreviewStartJobBtn"));
        connect(jobStartPreviewBtn_, &PushButton::clicked, this, [this] { onPreviewStartJob(); });
        btnRow->addWidget(jobStartPreviewBtn_);

        jobStopPreviewBtn_ = new PushButton(trText(QStringLiteral("预览停止作业")), card);
        jobStopPreviewBtn_->setObjectName(QStringLiteral("sqlServerPreviewStopJobBtn"));
        connect(jobStopPreviewBtn_, &PushButton::clicked, this, [this] { onPreviewStopJob(); });
        btnRow->addWidget(jobStopPreviewBtn_);
        btnRow->addStretch(1);
        cLayout->addLayout(btnRow);

        jobsTable_ = makeStyledTable(
            QStringList{trText(QStringLiteral("作业名")), trText(QStringLiteral("启用")),
                        trText(QStringLiteral("分类")), trText(QStringLiteral("最近状态")),
                        trText(QStringLiteral("最近执行时间")), trText(QStringLiteral("耗时 (s)"))},
            QVector<int>{190, 60, 120, 110, 150, 80}, card);
        jobsTable_->setObjectName(QStringLiteral("sqlServerAgentJobsTable"));
        jobsTable_->setMinimumHeight(140);
        connect(jobsTable_, &QTableWidget::itemSelectionChanged, this, [this] {
            const int row = jobsTable_->currentRow();
            if (row >= 0 && row < int(jobs_.size()))
                jobNameInput_->setText(jobs_.at(row).name);
        });
        cLayout->addWidget(jobsTable_);
        layout->addWidget(card);
    }

    // Card 2: Always On AG
    {
        auto *card = makeCard(container);
        card->setObjectName(QStringLiteral("sqlServerAlwaysOnCard"));
        auto *cLayout = new QVBoxLayout(card);
        cLayout->setContentsMargins(16, 16, 16, 16);
        cLayout->setSpacing(12);

        auto *headRow = new QHBoxLayout();
        auto *title = new QLabel(trText(QStringLiteral("Always On 可用性组状态")), card);
        applyRelativeFont(title, 1, true);
        headRow->addWidget(title);
        headRow->addStretch(1);

        agLoadBtn_ = new PushButton(trText(QStringLiteral("刷新可用性组")), card);
        agLoadBtn_->setObjectName(QStringLiteral("sqlServerLoadAgBtn"));
        agLoadBtn_->setProperty("primary", true);
        connect(agLoadBtn_, &PushButton::clicked, this, [this] { onLoadAgStatus(); });
        headRow->addWidget(agLoadBtn_);
        cLayout->addLayout(headRow);

        agTable_ = makeStyledTable(
            QStringList{trText(QStringLiteral("可用性组")), trText(QStringLiteral("副本服务器")),
                        trText(QStringLiteral("角色")), trText(QStringLiteral("运行状态")),
                        trText(QStringLiteral("连接状态")), trText(QStringLiteral("同步健康")),
                        trText(QStringLiteral("最近提交时间"))},
            QVector<int>{130, 140, 90, 90, 95, 110, 145}, card);
        agTable_->setObjectName(QStringLiteral("sqlServerAgTable"));
        agTable_->setMinimumHeight(130);
        cLayout->addWidget(agTable_);
        layout->addWidget(card);
    }

    // Card 3: Live Blocking Chain
    {
        auto *card = makeCard(container);
        card->setObjectName(QStringLiteral("sqlServerBlockingCard"));
        auto *cLayout = new QVBoxLayout(card);
        cLayout->setContentsMargins(16, 16, 16, 16);
        cLayout->setSpacing(12);

        auto *title = new QLabel(trText(QStringLiteral("实时阻塞链与会话终止")), card);
        applyRelativeFont(title, 1, true);
        cLayout->addWidget(title);

        auto *ctrlRow = new QHBoxLayout();
        ctrlRow->setSpacing(8);
        ctrlRow->addWidget(new QLabel(trText(QStringLiteral("返回上限")), card));
        blockingLimitSpin_ = new NumberInput(card);
        blockingLimitSpin_->setRange(10, 500);
        blockingLimitSpin_->setValue(200);
        ctrlRow->addWidget(blockingLimitSpin_);

        ctrlRow->addSpacing(12);
        ctrlRow->addWidget(new QLabel(QStringLiteral("SPID"), card));
        killSpidSpin_ = new NumberInput(card);
        killSpidSpin_->setObjectName(QStringLiteral("sqlServerKillSpidSpin"));
        killSpidSpin_->setRange(1, 32767);
        killSpidSpin_->setValue(51);
        ctrlRow->addWidget(killSpidSpin_);

        blockingLoadBtn_ = new PushButton(trText(QStringLiteral("扫描阻塞链")), card);
        blockingLoadBtn_->setObjectName(QStringLiteral("sqlServerLoadBlockingBtn"));
        blockingLoadBtn_->setProperty("primary", true);
        connect(blockingLoadBtn_, &PushButton::clicked, this, [this] { onLoadBlockingChain(); });
        ctrlRow->addWidget(blockingLoadBtn_);

        killPreviewBtn_ = new PushButton(trText(QStringLiteral("预览 KILL 会话")), card);
        killPreviewBtn_->setObjectName(QStringLiteral("sqlServerPreviewKillBtn"));
        connect(killPreviewBtn_, &PushButton::clicked, this, [this] { onPreviewKillSession(); });
        ctrlRow->addWidget(killPreviewBtn_);
        ctrlRow->addStretch(1);
        cLayout->addLayout(ctrlRow);

        blockingTable_ = makeStyledTable(
            QStringList{QStringLiteral("SPID"), trText(QStringLiteral("阻塞源")),
                        trText(QStringLiteral("等待类型")), trText(QStringLiteral("等待 (ms)")),
                        trText(QStringLiteral("状态")), trText(QStringLiteral("命令")),
                        QStringLiteral("SQL")},
            QVector<int>{65, 75, 130, 85, 85, 90, 220}, card);
        blockingTable_->setObjectName(QStringLiteral("sqlServerBlockingTable"));
        blockingTable_->setMinimumHeight(150);
        connect(blockingTable_, &QTableWidget::itemSelectionChanged, this, [this] {
            const int row = blockingTable_->currentRow();
            if (row >= 0 && row < int(blockingRows_.size()))
                killSpidSpin_->setValue(blockingRows_.at(row).sessionId);
        });
        cLayout->addWidget(blockingTable_);
        layout->addWidget(card);
    }

    layout->addStretch(1);
    scroll->setWidget(container);
    outer->addWidget(scroll);
}

void SqlServerOpsPage::refreshThemeStyles() {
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

void SqlServerOpsPage::cancelActiveTask() {
    if (activeCancel_) {
        activeCancel_->store(true);
        logMessage(trText(QStringLiteral("正在取消 SQL Server 运维任务")));
    }
}

void SqlServerOpsPage::logMessage(const QString &text) {
    if (logCallback_)
        logCallback_(text);
}

void SqlServerOpsPage::setBusy(bool busy) {
    busy_ = busy;
    PushButton *const btns[] = {jobsLoadBtn_, agLoadBtn_, blockingLoadBtn_};
    for (PushButton *btn : btns) {
        if (btn)
            btn->setEnabled(!busy);
    }
}

void SqlServerOpsPage::startWorker(
    const QString &taskLabel,
    std::function<void(const Cancellation &, QPointer<SqlServerOpsPage>)> task) {
    if (busy_) {
        logMessage(trText(QStringLiteral("已有后台任务正在执行，请稍候")));
        return;
    }
    activeCancel_ = cancellation();
    const Cancellation cancel = activeCancel_;
    QPointer<SqlServerOpsPage> self(this);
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

void SqlServerOpsPage::onLoadJobs() {
    const int limit = jobsLimitSpin_->value();
    const ConnectionProfile prof = profile_;
    logMessage(buildSqlServerAgentJobsSql(limit));
    startWorker(trText(QStringLiteral("正在查询 SQL Server Agent 作业")),
                [prof, limit](const Cancellation &cancel, QPointer<SqlServerOpsPage> self) {
                    QString err;
                    const auto rows = fetchSqlServerAgentJobs(prof, limit, cancel, &err);
                    if (self.isNull())
                        return;
                    QMetaObject::invokeMethod(self.data(), [self, rows, err] {
                        if (self.isNull())
                            return;
                        if (!err.isEmpty()) {
                            self->logMessage(trText(QStringLiteral("查询 Agent 作业失败：%1")).arg(err));
                        } else {
                            self->populateJobsTable(rows);
                            self->logMessage(trText(QStringLiteral("已加载 %1 条 Agent 作业")).arg(int(rows.size())));
                        }
                        self->setBusy(false);
                    }, Qt::QueuedConnection);
                });
}

void SqlServerOpsPage::onPreviewStartJob() {
    try {
        const QString sql = buildSqlServerStartAgentJobSql(jobNameInput_->text(), jobStepInput_->text());
        logMessage(trText(QStringLiteral("-- 启动 SQL Server Agent 作业预览\n%1")).arg(sql));
    } catch (const std::exception &e) {
        logMessage(trText(QStringLiteral("参数校验失败：%1")).arg(QString::fromUtf8(e.what())));
    }
}

void SqlServerOpsPage::onPreviewStopJob() {
    try {
        const QString sql = buildSqlServerStopAgentJobSql(jobNameInput_->text());
        logMessage(trText(QStringLiteral("-- 停止 SQL Server Agent 作业预览\n%1")).arg(sql));
    } catch (const std::exception &e) {
        logMessage(trText(QStringLiteral("参数校验失败：%1")).arg(QString::fromUtf8(e.what())));
    }
}

void SqlServerOpsPage::populateJobsTable(const QVector<SqlServerAgentJobEntry> &rows) {
    jobs_ = rows;
    jobsTable_->setRowCount(int(rows.size()));
    for (int i = 0; i < int(rows.size()); ++i) {
        const auto &r = rows.at(i);
        jobsTable_->setItem(i, 0, makeItem(r.name));
        jobsTable_->setItem(i, 1, makeItem(r.enabled ? trText(QStringLiteral("是")) : trText(QStringLiteral("否")), Qt::AlignCenter));
        jobsTable_->setItem(i, 2, makeItem(r.category));
        jobsTable_->setItem(i, 3, makeItem(r.lastRunStatus));
        jobsTable_->setItem(i, 4, makeItem(r.lastRunTime));
        jobsTable_->setItem(i, 5, makeItem(QString::number(r.lastRunDurationSec), Qt::AlignRight | Qt::AlignVCenter));
    }
}

void SqlServerOpsPage::onLoadAgStatus() {
    const ConnectionProfile prof = profile_;
    logMessage(buildSqlServerAlwaysOnAgSql());
    startWorker(trText(QStringLiteral("正在查询 Always On 可用性组状态")),
                [prof](const Cancellation &cancel, QPointer<SqlServerOpsPage> self) {
                    QString err;
                    const auto rows = fetchSqlServerAlwaysOnAg(prof, cancel, &err);
                    if (self.isNull())
                        return;
                    QMetaObject::invokeMethod(self.data(), [self, rows, err] {
                        if (self.isNull())
                            return;
                        if (!err.isEmpty()) {
                            self->logMessage(trText(QStringLiteral("查询 Always On 状态失败：%1")).arg(err));
                        } else {
                            self->populateAgTable(rows);
                            self->logMessage(trText(QStringLiteral("已加载 %1 个可用性组副本")).arg(int(rows.size())));
                        }
                        self->setBusy(false);
                    }, Qt::QueuedConnection);
                });
}

void SqlServerOpsPage::populateAgTable(const QVector<SqlServerAgReplicaStatus> &rows) {
    agReplicas_ = rows;
    agTable_->setRowCount(int(rows.size()));
    for (int i = 0; i < int(rows.size()); ++i) {
        const auto &r = rows.at(i);
        agTable_->setItem(i, 0, makeItem(r.groupName));
        agTable_->setItem(i, 1, makeItem(r.replicaServerName));
        agTable_->setItem(i, 2, makeItem(r.role));
        agTable_->setItem(i, 3, makeItem(r.operationalState));
        agTable_->setItem(i, 4, makeItem(r.connectedState));
        agTable_->setItem(i, 5, makeItem(r.syncHealth));
        agTable_->setItem(i, 6, makeItem(r.lastCommitTime));
    }
}

void SqlServerOpsPage::onLoadBlockingChain() {
    const int limit = blockingLimitSpin_->value();
    const ConnectionProfile prof = profile_;
    logMessage(buildSqlServerBlockingChainSql(limit));
    startWorker(trText(QStringLiteral("正在扫描实时阻塞链")),
                [prof, limit](const Cancellation &cancel, QPointer<SqlServerOpsPage> self) {
                    QString err;
                    const auto rows = fetchSqlServerBlockingChain(prof, limit, cancel, &err);
                    if (self.isNull())
                        return;
                    QMetaObject::invokeMethod(self.data(), [self, rows, err] {
                        if (self.isNull())
                            return;
                        if (!err.isEmpty()) {
                            self->logMessage(trText(QStringLiteral("扫描阻塞链失败：%1")).arg(err));
                        } else {
                            self->populateBlockingTable(rows);
                            self->logMessage(trText(QStringLiteral("已加载 %1 条阻塞会话记录")).arg(int(rows.size())));
                        }
                        self->setBusy(false);
                    }, Qt::QueuedConnection);
                });
}

void SqlServerOpsPage::onPreviewKillSession() {
    try {
        const QString sql = buildSqlServerKillSessionSql(killSpidSpin_->value());
        logMessage(trText(QStringLiteral("-- 终止会话预览（请确认影响范围后再执行）\n%1")).arg(sql));
    } catch (const std::exception &e) {
        logMessage(trText(QStringLiteral("参数校验失败：%1")).arg(QString::fromUtf8(e.what())));
    }
}

void SqlServerOpsPage::populateBlockingTable(const QVector<SqlServerBlockingSessionEntry> &rows) {
    blockingRows_ = rows;
    blockingTable_->setRowCount(int(rows.size()));
    for (int i = 0; i < int(rows.size()); ++i) {
        const auto &r = rows.at(i);
        const QString spidLabel = r.isHeadBlocker
                                      ? trText(QStringLiteral("%1 (源头)")).arg(r.sessionId)
                                      : QString::number(r.sessionId);
        blockingTable_->setItem(i, 0, makeItem(spidLabel, Qt::AlignRight | Qt::AlignVCenter));
        blockingTable_->setItem(i, 1, makeItem(QString::number(r.blockingSessionId), Qt::AlignRight | Qt::AlignVCenter));
        blockingTable_->setItem(i, 2, makeItem(r.waitType));
        blockingTable_->setItem(i, 3, makeItem(QString::number(r.waitTimeMs), Qt::AlignRight | Qt::AlignVCenter));
        blockingTable_->setItem(i, 4, makeItem(r.status));
        blockingTable_->setItem(i, 5, makeItem(r.command));
        blockingTable_->setItem(i, 6, makeItem(r.sqlText));
    }
}

} // namespace quesail::ui
