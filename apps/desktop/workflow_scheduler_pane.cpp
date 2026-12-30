// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "workflow_scheduler_pane.hpp"

#include "background_job.hpp"
#include "components.hpp"
#include "quesail/i18n.hpp"
#include "theme_style.hpp"

#include <QAbstractItemView>
#include <QColor>
#include <QEvent>
#include <QFontDatabase>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QMessageBox>
#include <QPalette>
#include <QPlainTextEdit>
#include <QPointer>
#include <QSignalBlocker>
#include <QSplitter>
#include <QTabWidget>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QThread>
#include <QVBoxLayout>

namespace quesail::ui {
namespace {

constexpr int kIdRole = Qt::UserRole;
constexpr int kStateRole = Qt::UserRole + 1;

QString engineBadgeText(quesail::DatabaseKind kind) {
    switch (kind) {
    case quesail::DatabaseKind::Airflow:
        return QStringLiteral("Apache Airflow");
    case quesail::DatabaseKind::DolphinScheduler:
        return QStringLiteral("DolphinScheduler");
    case quesail::DatabaseKind::Temporal:
        return QStringLiteral("Temporal");
    case quesail::DatabaseKind::XxlJob:
        return QStringLiteral("XXL-JOB");
    default:
        return quesail::databaseKindName(kind);
    }
}

QFont monospaceLogFont(QWidget *widget) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    QFont mono = QFontDatabase::systemFont(QFontDatabase::FixedFont);
#else
    QFontDatabase fdb;
    QFont mono = fdb.systemFont(QFontDatabase::FixedFont);
#endif
    mono.setStyleHint(QFont::Monospace);
    const qreal baseSize = widget ? qreal(widget->font().pointSizeF()) : qreal(mono.pointSizeF());
    if (baseSize > 0.0) {
        mono.setPointSizeF(baseSize);
    }
    return adjustedFont(mono, 0.0);
}

void configureTable(QTableWidget *table) {
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setSelectionMode(QAbstractItemView::SingleSelection);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->setAlternatingRowColors(true);
    table->verticalHeader()->setVisible(false);
    table->horizontalHeader()->setStretchLastSection(true);
    table->setWordWrap(false);
}

QColor stateForegroundColor(const QString &state, const quesail::ThemeColorTokens &c) {
    const QString upper = state.trimmed().toUpper();
    if (upper.contains(QLatin1String("SUCCESS")) ||
        upper.contains(QLatin1String("COMPLETED")) ||
        upper == QLatin1String("ONLINE") ||
        upper == QLatin1String("ACTIVE")) {
        const QColor col(c.success);
        return col.isValid() ? col : QColor(c.textPrimary);
    }
    if (upper.contains(QLatin1String("FAIL")) ||
        upper.contains(QLatin1String("ERROR")) ||
        upper.contains(QLatin1String("KILL")) ||
        upper.contains(QLatin1String("TERMINAT")) ||
        upper.contains(QLatin1String("TIMED_OUT")) ||
        upper.contains(QLatin1String("TIMEOUT"))) {
        const QColor col(c.danger);
        return col.isValid() ? col : QColor(c.textPrimary);
    }
    if (upper.contains(QLatin1String("RUN")) ||
        upper.contains(QLatin1String("QUEUE")) ||
        upper.contains(QLatin1String("SCHEDULE")) ||
        upper.contains(QLatin1String("START")) ||
        upper.contains(QLatin1String("SUBMIT"))) {
        const QColor col(c.accent);
        return col.isValid() ? col : QColor(c.textPrimary);
    }
    if (upper.contains(QLatin1String("PAUSE")) ||
        upper.contains(QLatin1String("OFFLINE")) ||
        upper.contains(QLatin1String("RETRY")) ||
        upper.contains(QLatin1String("WAIT")) ||
        upper.contains(QLatin1String("CANCEL")) ||
        upper.contains(QLatin1String("SKIP")) ||
        upper.contains(QLatin1String("WARN"))) {
        const QColor col(c.warning);
        return col.isValid() ? col : QColor(c.textPrimary);
    }
    const QColor muted(c.textSecondary);
    return muted.isValid() ? muted : QColor(c.textPrimary);
}

void applyColumnStateTint(QTableWidget *table, int stateColumn, const quesail::ThemeColorTokens &c) {
    if (!table) {
        return;
    }
    const int rows = table->rowCount();
    for (int r = 0; r < rows; ++r) {
        QTableWidgetItem *item = table->item(r, stateColumn);
        if (!item) {
            continue;
        }
        const QString rawState = item->data(kStateRole).toString();
        const QColor fg = stateForegroundColor(rawState.isEmpty() ? item->text() : rawState, c);
        if (fg.isValid()) {
            item->setForeground(fg);
        }
    }
}

template <typename Fn>
void runWorkflowWorker(Fn &&work) {
    auto *thread = QThread::create([work = std::forward<Fn>(work)]() mutable {
        try {
            work();
        } catch (...) {
        }
    });
    QObject::connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->start();
}

} // namespace

WorkflowSchedulerPane::WorkflowSchedulerPane(const quesail::ConnectionProfile &profile,
                                             QWidget *parent)
    : QWidget(parent), profile_(profile) {
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(10, 8, 10, 8);
    root->setSpacing(8);

    auto *topBar = new QHBoxLayout;
    topBar->setSpacing(6);

    engineBadge_ = makeBadgeLabel(engineBadgeText(profile_.driver), QStringLiteral("default"), this);
    engineBadge_->setProperty("i18nSkip", true);
    engineBadge_->setFont(adjustedFont(engineBadge_->font(), -1.0));
    topBar->addWidget(engineBadge_);

    const bool isXxlJob = (profile_.driver == quesail::DatabaseKind::XxlJob);
    auto *scopeLabel = new QLabel(
        isXxlJob ? quesail::trText(QStringLiteral("执行器"))
                 : quesail::trText(QStringLiteral("作用域")),
        this);
    scopeSelect_ = new Select(this);
    scopeSelect_->setMinimumWidth(160);
    if (profile_.driver == quesail::DatabaseKind::Airflow) {
        scopeSelect_->addItem(QStringLiteral("default"), QStringLiteral("default"));
    }
    topBar->addWidget(scopeLabel);
    topBar->addWidget(scopeSelect_);

    searchInput_ = new TextInput(this);
    searchInput_->setClearButtonEnabled(true);
    searchInput_->setPlaceholderText(
        isXxlJob ? quesail::trText(QStringLiteral("搜索任务名称、ID 或负责人"))
                 : quesail::trText(QStringLiteral("搜索工作流名称、ID 或负责人")));
    topBar->addWidget(searchInput_, 1);

    refreshBtn_ = new PushButton(quesail::trText(QStringLiteral("刷新")), this);
    triggerBtn_ = new PushButton(
        isXxlJob ? quesail::trText(QStringLiteral("触发一次"))
                 : quesail::trText(QStringLiteral("触发运行")),
        this);
    pauseBtn_ = new PushButton(
        isXxlJob ? quesail::trText(QStringLiteral("停止/启动"))
                 : quesail::trText(QStringLiteral("暂停/恢复")),
        this);
    topBar->addWidget(refreshBtn_);
    topBar->addWidget(triggerBtn_);
    topBar->addWidget(pauseBtn_);

    statusLabel_ = new SingleLineStatusLabel(quesail::trText(QStringLiteral("就绪")), this);
    statusLabel_->setProperty("i18nSkip", true);
    topBar->addWidget(statusLabel_, 1);

    root->addLayout(topBar);

    auto *mainSplit = new QSplitter(Qt::Horizontal, this);
    mainSplit->setChildrenCollapsible(false);

    workflowsTable_ = new QTableWidget(0, 5, mainSplit);
    workflowsTable_->setHorizontalHeaderLabels(
        isXxlJob ? QStringList{
                       quesail::trText(QStringLiteral("任务")),
                       quesail::trText(QStringLiteral("状态")),
                       quesail::trText(QStringLiteral("调度")),
                       quesail::trText(QStringLiteral("负责人")),
                       quesail::trText(QStringLiteral("处理器"))
                   }
                 : QStringList{
                       quesail::trText(QStringLiteral("名称")),
                       quesail::trText(QStringLiteral("状态")),
                       quesail::trText(QStringLiteral("调度")),
                       quesail::trText(QStringLiteral("负责人")),
                       quesail::trText(QStringLiteral("说明"))
                   });
    configureTable(workflowsTable_);
    mainSplit->addWidget(workflowsTable_);

    auto *rightSplit = new QSplitter(Qt::Vertical, mainSplit);
    rightSplit->setChildrenCollapsible(false);

    runsTable_ = new QTableWidget(0, 5, rightSplit);
    runsTable_->setHorizontalHeaderLabels(
        isXxlJob ? QStringList{
                       quesail::trText(QStringLiteral("调度记录 ID")),
                       quesail::trText(QStringLiteral("状态")),
                       quesail::trText(QStringLiteral("触发时间")),
                       quesail::trText(QStringLiteral("执行时间")),
                       quesail::trText(QStringLiteral("执行器地址"))
                   }
                 : QStringList{
                       quesail::trText(QStringLiteral("运行 ID")),
                       quesail::trText(QStringLiteral("状态")),
                       quesail::trText(QStringLiteral("开始时间")),
                       quesail::trText(QStringLiteral("结束时间")),
                       quesail::trText(QStringLiteral("触发方式"))
                   });
    configureTable(runsTable_);
    rightSplit->addWidget(runsTable_);

    detailTabs_ = new QTabWidget(rightSplit);

    tasksTable_ = new QTableWidget(0, 6, detailTabs_);
    tasksTable_->setHorizontalHeaderLabels(QStringList{
        quesail::trText(QStringLiteral("任务 ID")),
        quesail::trText(QStringLiteral("状态")),
        quesail::trText(QStringLiteral("尝试次数")),
        quesail::trText(QStringLiteral("耗时 (秒)")),
        quesail::trText(QStringLiteral("主机")),
        quesail::trText(QStringLiteral("开始时间"))
    });
    configureTable(tasksTable_);
    detailTabs_->addTab(tasksTable_,
                        isXxlJob ? quesail::trText(QStringLiteral("执行详情"))
                                 : quesail::trText(QStringLiteral("任务实例")));

    logsEdit_ = new QPlainTextEdit(detailTabs_);
    logsEdit_->setReadOnly(true);
    logsEdit_->setProperty("i18nSkip", true);
    detailTabs_->addTab(logsEdit_, quesail::trText(QStringLiteral("执行日志")));

    rightSplit->addWidget(detailTabs_);
    rightSplit->setStretchFactor(0, 1);
    rightSplit->setStretchFactor(1, 1);

    mainSplit->addWidget(rightSplit);
    mainSplit->setStretchFactor(0, 2);
    mainSplit->setStretchFactor(1, 3);

    root->addWidget(mainSplit, 1);

    connect(scopeSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) {
        loadDefinitions();
    });
    connect(searchInput_, &QLineEdit::textChanged, this, [this] { applyWorkflowFilter(); });
    connect(refreshBtn_, &QPushButton::clicked, this, &WorkflowSchedulerPane::refreshAll);
    connect(triggerBtn_, &QPushButton::clicked, this, &WorkflowSchedulerPane::onTriggerClicked);
    connect(pauseBtn_, &QPushButton::clicked, this, &WorkflowSchedulerPane::onTogglePauseClicked);
    connect(workflowsTable_, &QTableWidget::itemSelectionChanged, this, [this] {
        updateActionButtons();
        loadRunsForSelectedWorkflow();
    });
    connect(runsTable_, &QTableWidget::itemSelectionChanged, this, [this] {
        loadTasksForSelectedRun();
    });
    connect(tasksTable_, &QTableWidget::itemSelectionChanged, this, [this] {
        loadLogForSelectedTask();
    });
    connect(tasksTable_, &QTableWidget::cellDoubleClicked, this, [this](int, int) {
        if (detailTabs_ && logsEdit_) {
            detailTabs_->setCurrentWidget(logsEdit_);
        }
        loadLogForSelectedTask();
    });

    bindThemeRefresh(this, [this] { applyThemeVisuals(); });
    applyThemeVisuals();
    updateActionButtons();
}

WorkflowSchedulerPane::~WorkflowSchedulerPane() = default;

void WorkflowSchedulerPane::changeEvent(QEvent *event) {
    QWidget::changeEvent(event);
    if (event && (event->type() == QEvent::PaletteChange || event->type() == QEvent::StyleChange)) {
        applyThemeVisuals();
    }
}

void WorkflowSchedulerPane::applyThemeVisuals() {
    const quesail::ThemeSpec spec = quesail::activeThemeSpec();
    if (logsEdit_) {
        QPalette pal = logsEdit_->palette();
        const QColor bg(spec.editor.background);
        const QColor fg(spec.editor.foreground);
        const QColor selBg(spec.editor.selectionBg);
        const QColor selFg(spec.editor.selectionFg);
        if (bg.isValid()) pal.setColor(QPalette::Base, bg);
        if (fg.isValid()) pal.setColor(QPalette::Text, fg);
        if (selBg.isValid()) pal.setColor(QPalette::Highlight, selBg);
        if (selFg.isValid()) pal.setColor(QPalette::HighlightedText, selFg);
        logsEdit_->setPalette(pal);
        logsEdit_->setFont(monospaceLogFont(logsEdit_));
    }
    if (engineBadge_) {
        engineBadge_->setFont(adjustedFont(font(), -1.0));
    }
    recolorTableStates();
}

void WorkflowSchedulerPane::recolorTableStates() {
    const quesail::ThemeColorTokens c = quesail::activeThemeSpec().colors;
    applyColumnStateTint(workflowsTable_, 1, c);
    applyColumnStateTint(runsTable_, 1, c);
    applyColumnStateTint(tasksTable_, 1, c);
}

void WorkflowSchedulerPane::setStatus(const QString &message, const QString &tone) {
    if (statusLabel_) {
        statusLabel_->setText(message);
        setStatusLabelTone(statusLabel_, tone.isEmpty() ? QStringLiteral("normal") : tone);
    }
}

QString WorkflowSchedulerPane::currentScope() const {
    if (!scopeSelect_ || scopeSelect_->count() == 0) {
        return {};
    }
    const QString data = scopeSelect_->currentData().toString().trimmed();
    return data.isEmpty() ? scopeSelect_->currentText().trimmed() : data;
}

const quesail::WorkflowDefinition *WorkflowSchedulerPane::selectedWorkflowDef() const {
    if (!workflowsTable_) {
        return nullptr;
    }
    const int row = workflowsTable_->currentRow();
    if (row < 0 || row >= int(visibleDefinitions_.size())) {
        return nullptr;
    }
    return &visibleDefinitions_.at(row);
}

QString WorkflowSchedulerPane::selectedWorkflowId() const {
    const auto *def = selectedWorkflowDef();
    return def ? def->id : QString{};
}

QString WorkflowSchedulerPane::selectedRunId() const {
    if (!runsTable_) {
        return {};
    }
    const int row = runsTable_->currentRow();
    if (row < 0) {
        return {};
    }
    const QTableWidgetItem *item = runsTable_->item(row, 0);
    if (!item) {
        return {};
    }
    const QString id = item->data(kIdRole).toString();
    return id.isEmpty() ? item->text() : id;
}

const quesail::WorkflowTaskInstance *WorkflowSchedulerPane::selectedTaskInstance() const {
    if (!tasksTable_) {
        return nullptr;
    }
    const int row = tasksTable_->currentRow();
    if (row < 0 || row >= int(tasks_.size())) {
        return nullptr;
    }
    return &tasks_.at(row);
}

void WorkflowSchedulerPane::updateActionButtons() {
    const bool isTemporal = (profile_.driver == quesail::DatabaseKind::Temporal);
    const bool isXxlJob = (profile_.driver == quesail::DatabaseKind::XxlJob);
    const auto *def = selectedWorkflowDef();
    const bool hasSelection = (def != nullptr);
    const bool canMutate = !isTemporal && !profile_.readOnly && hasSelection;

    if (triggerBtn_) {
        triggerBtn_->setEnabled(canMutate);
        if (isTemporal) {
            triggerBtn_->setToolTip(quesail::trText(QStringLiteral("Temporal HTTP 接口不支持直接触发工作流")));
        } else if (profile_.readOnly) {
            triggerBtn_->setToolTip(isXxlJob
                                        ? quesail::trText(QStringLiteral("只读连接不允许触发任务"))
                                        : quesail::trText(QStringLiteral("只读连接不允许触发运行")));
        } else {
            triggerBtn_->setToolTip(isXxlJob
                                        ? quesail::trText(QStringLiteral("手动触发选中任务一次"))
                                        : quesail::trText(QStringLiteral("手动触发选中工作流运行")));
        }
    }
    if (pauseBtn_) {
        pauseBtn_->setEnabled(canMutate);
        if (def) {
            if (isXxlJob) {
                pauseBtn_->setText(def->paused
                                       ? quesail::trText(QStringLiteral("启动"))
                                       : quesail::trText(QStringLiteral("停止")));
            } else {
                pauseBtn_->setText(def->paused
                                       ? quesail::trText(QStringLiteral("恢复"))
                                       : quesail::trText(QStringLiteral("暂停")));
            }
        } else {
            pauseBtn_->setText(isXxlJob
                                   ? quesail::trText(QStringLiteral("停止/启动"))
                                   : quesail::trText(QStringLiteral("暂停/恢复")));
        }
        if (isTemporal) {
            pauseBtn_->setToolTip(quesail::trText(QStringLiteral("Temporal 不支持暂停或恢复工作流定义")));
        } else if (profile_.readOnly) {
            pauseBtn_->setToolTip(isXxlJob
                                      ? quesail::trText(QStringLiteral("只读连接不允许修改任务状态"))
                                      : quesail::trText(QStringLiteral("只读连接不允许修改工作流状态")));
        } else {
            pauseBtn_->setToolTip(isXxlJob
                                      ? quesail::trText(QStringLiteral("停止或启动选中任务"))
                                      : quesail::trText(QStringLiteral("切换选中工作流的暂停或恢复状态")));
        }
    }
}

void WorkflowSchedulerPane::refreshAll() {
    const quint64 gen = ++scopesGen_;
    const quesail::ConnectionProfile profile = profile_;
    const QString prevScope = currentScope();
    setStatus(profile_.driver == quesail::DatabaseKind::XxlJob
                  ? quesail::trText(QStringLiteral("正在加载执行器和任务"))
                  : quesail::trText(QStringLiteral("正在加载作用域和工作流")),
              QStringLiteral("muted"));

    if (profile.driver == quesail::DatabaseKind::Airflow) {
        if (scopeSelect_) {
            const QSignalBlocker blocker(scopeSelect_);
            scopeSelect_->clear();
            scopeSelect_->addItem(QStringLiteral("default"), QStringLiteral("default"));
        }
        loadDefinitions();
        return;
    }

    QPointer<WorkflowSchedulerPane> self(this);
    runWorkflowWorker([self, profile, gen, prevScope] {
        QString err;
        const QStringList scopes = quesail::listWorkflowScopes(profile, &err);
        postToGui(self, [self, gen, prevScope, scopes, err] {
            if (!self || gen != self->scopesGen_) {
                return;
            }
            if (!err.isEmpty()) {
                self->setStatus(err, QStringLiteral("error"));
                return;
            }
            if (self->scopeSelect_) {
                const QSignalBlocker blocker(self->scopeSelect_);
                self->scopeSelect_->clear();
                for (int i = 0; i < int(scopes.size()); ++i) {
                    self->scopeSelect_->addItem(scopes.at(i), scopes.at(i));
                }
                const int matchIdx = prevScope.isEmpty() ? -1 : self->scopeSelect_->findData(prevScope);
                if (matchIdx >= 0) {
                    self->scopeSelect_->setCurrentIndex(matchIdx);
                } else if (self->scopeSelect_->count() > 0) {
                    self->scopeSelect_->setCurrentIndex(0);
                }
            }
            self->loadDefinitions();
        });
    });
}

void WorkflowSchedulerPane::loadDefinitions() {
    const quint64 gen = ++defsGen_;
    ++runsGen_;
    ++tasksGen_;
    ++logGen_;

    const quesail::ConnectionProfile profile = profile_;
    const QString scope = currentScope();
    runs_.clear();
    tasks_.clear();
    if (runsTable_) runsTable_->setRowCount(0);
    if (tasksTable_) tasksTable_->setRowCount(0);
    if (logsEdit_) logsEdit_->clear();

    const bool isXxlJob = (profile_.driver == quesail::DatabaseKind::XxlJob);
    setStatus(isXxlJob ? quesail::trText(QStringLiteral("正在加载任务"))
                       : quesail::trText(QStringLiteral("正在加载工作流定义")),
              QStringLiteral("muted"));
    QPointer<WorkflowSchedulerPane> self(this);
    runWorkflowWorker([self, profile, scope, gen] {
        QString err;
        const QVector<quesail::WorkflowDefinition> defs =
            quesail::listWorkflowDefinitions(profile, scope, &err);
        postToGui(self, [self, gen, defs, err] {
            if (!self || gen != self->defsGen_) {
                return;
            }
            if (!err.isEmpty()) {
                self->definitions_.clear();
                self->applyWorkflowFilter();
                self->setStatus(err, QStringLiteral("error"));
                return;
            }
            self->definitions_ = defs;
            self->applyWorkflowFilter();
            const bool xxl = (self->profile_.driver == quesail::DatabaseKind::XxlJob);
            self->setStatus(
                xxl ? quesail::trText(QStringLiteral("已加载 %1 个任务")).arg(int(defs.size()))
                    : quesail::trText(QStringLiteral("已加载 %1 个工作流")).arg(int(defs.size())),
                QStringLiteral("success"));
        });
    });
}

void WorkflowSchedulerPane::applyWorkflowFilter() {
    const QString prevId = selectedWorkflowId();
    const QString needle = searchInput_ ? searchInput_->text().trimmed().toLower() : QString{};

    visibleDefinitions_.clear();
    for (int i = 0; i < int(definitions_.size()); ++i) {
        const auto &def = definitions_.at(i);
        if (!needle.isEmpty()) {
            const bool matched = def.name.toLower().contains(needle) ||
                                 def.id.toLower().contains(needle) ||
                                 def.owners.toLower().contains(needle) ||
                                 def.description.toLower().contains(needle);
            if (!matched) {
                continue;
            }
        }
        visibleDefinitions_.append(def);
    }

    if (!workflowsTable_) {
        return;
    }

    const QSignalBlocker blocker(workflowsTable_);
    workflowsTable_->setRowCount(int(visibleDefinitions_.size()));
    const quesail::ThemeColorTokens c = quesail::activeThemeSpec().colors;

    int restoreRow = -1;
    for (int r = 0; r < int(visibleDefinitions_.size()); ++r) {
        const auto &def = visibleDefinitions_.at(r);
        auto *nameItem = new QTableWidgetItem(def.name.isEmpty() ? def.id : def.name);
        nameItem->setData(kIdRole, def.id);
        nameItem->setToolTip(def.id);

        const bool isXxlJob = (profile_.driver == quesail::DatabaseKind::XxlJob);
        const QString stateKey = def.paused ? QStringLiteral("PAUSED") : QStringLiteral("ACTIVE");
        const QString stateLabel = isXxlJob
                                       ? (def.paused ? quesail::trText(QStringLiteral("已停止"))
                                                     : quesail::trText(QStringLiteral("运行中")))
                                       : (def.paused ? quesail::trText(QStringLiteral("已暂停"))
                                                     : quesail::trText(QStringLiteral("活跃")));
        auto *stateItem = new QTableWidgetItem(stateLabel);
        stateItem->setData(kStateRole, stateKey);
        stateItem->setForeground(stateForegroundColor(stateKey, c));

        auto *scheduleItem = new QTableWidgetItem(def.schedule);
        auto *ownersItem = new QTableWidgetItem(def.owners);
        auto *descItem = new QTableWidgetItem(def.description);

        workflowsTable_->setItem(r, 0, nameItem);
        workflowsTable_->setItem(r, 1, stateItem);
        workflowsTable_->setItem(r, 2, scheduleItem);
        workflowsTable_->setItem(r, 3, ownersItem);
        workflowsTable_->setItem(r, 4, descItem);

        if (!prevId.isEmpty() && def.id == prevId) {
            restoreRow = r;
        }
    }

    if (restoreRow >= 0) {
        workflowsTable_->selectRow(restoreRow);
    }
    updateActionButtons();
}

void WorkflowSchedulerPane::loadRunsForSelectedWorkflow() {
    const quint64 gen = ++runsGen_;
    ++tasksGen_;
    ++logGen_;
    tasks_.clear();
    if (tasksTable_) tasksTable_->setRowCount(0);
    if (logsEdit_) logsEdit_->clear();

    const QString wfId = selectedWorkflowId();
    if (wfId.isEmpty()) {
        runs_.clear();
        populateRunsTable();
        return;
    }

    const quesail::ConnectionProfile profile = profile_;
    const QString scope = currentScope();
    setStatus(profile_.driver == quesail::DatabaseKind::XxlJob
                  ? quesail::trText(QStringLiteral("正在加载调度记录"))
                  : quesail::trText(QStringLiteral("正在加载运行记录")),
              QStringLiteral("muted"));

    QPointer<WorkflowSchedulerPane> self(this);
    runWorkflowWorker([self, profile, wfId, scope, gen] {
        QString err;
        const QVector<quesail::WorkflowRun> runs =
            quesail::listWorkflowRuns(profile, wfId, scope, &err);
        postToGui(self, [self, gen, runs, err] {
            if (!self || gen != self->runsGen_) {
                return;
            }
            if (!err.isEmpty()) {
                self->runs_.clear();
                self->populateRunsTable();
                self->setStatus(err, QStringLiteral("error"));
                return;
            }
            self->runs_ = runs;
            self->populateRunsTable();
            const bool xxl = (self->profile_.driver == quesail::DatabaseKind::XxlJob);
            self->setStatus(
                xxl ? quesail::trText(QStringLiteral("已加载 %1 条调度记录")).arg(int(runs.size()))
                    : quesail::trText(QStringLiteral("已加载 %1 条运行记录")).arg(int(runs.size())),
                QStringLiteral("success"));
        });
    });
}

void WorkflowSchedulerPane::populateRunsTable() {
    if (!runsTable_) {
        return;
    }
    const QSignalBlocker blocker(runsTable_);
    runsTable_->setRowCount(int(runs_.size()));
    const quesail::ThemeColorTokens c = quesail::activeThemeSpec().colors;

    for (int r = 0; r < int(runs_.size()); ++r) {
        const auto &run = runs_.at(r);
        auto *idItem = new QTableWidgetItem(run.runId);
        idItem->setData(kIdRole, run.runId);

        auto *stateItem = new QTableWidgetItem(run.state);
        stateItem->setData(kStateRole, run.state);
        stateItem->setForeground(stateForegroundColor(run.state, c));

        auto *startItem = new QTableWidgetItem(run.startTime);
        auto *endItem = new QTableWidgetItem(run.endTime);
        auto *triggerItem = new QTableWidgetItem(run.triggerType);

        runsTable_->setItem(r, 0, idItem);
        runsTable_->setItem(r, 1, stateItem);
        runsTable_->setItem(r, 2, startItem);
        runsTable_->setItem(r, 3, endItem);
        runsTable_->setItem(r, 4, triggerItem);
    }
}

void WorkflowSchedulerPane::loadTasksForSelectedRun() {
    const quint64 gen = ++tasksGen_;
    ++logGen_;
    if (logsEdit_) logsEdit_->clear();

    const QString wfId = selectedWorkflowId();
    const QString runId = selectedRunId();
    if (wfId.isEmpty() || runId.isEmpty()) {
        tasks_.clear();
        populateTasksTable();
        return;
    }

    const quesail::ConnectionProfile profile = profile_;
    const QString scope = currentScope();
    if (profile_.driver == quesail::DatabaseKind::XxlJob) {
        tasks_ = QVector<quesail::WorkflowTaskInstance>{
            quesail::WorkflowTaskInstance{runId, QStringLiteral("LOG"), 1, 0.0, {}, {}}};
        populateTasksTable();
        if (detailTabs_ && logsEdit_) {
            detailTabs_->setCurrentWidget(logsEdit_);
        }
        if (logsEdit_) {
            logsEdit_->setPlainText(quesail::trText(QStringLiteral("正在加载调度日志")));
        }
        const quint64 logGen = ++logGen_;
        QPointer<WorkflowSchedulerPane> self(this);
        runWorkflowWorker([self, profile, wfId, runId, scope, logGen] {
            QString err;
            const QString logText =
                quesail::fetchWorkflowTaskLog(profile, wfId, runId, runId, 1, scope, &err);
            postToGui(self, [self, logGen, logText, err] {
                if (!self || logGen != self->logGen_) {
                    return;
                }
                if (!err.isEmpty()) {
                    if (self->logsEdit_) self->logsEdit_->setPlainText(err);
                    self->setStatus(err, QStringLiteral("error"));
                    return;
                }
                if (self->logsEdit_) self->logsEdit_->setPlainText(logText);
                self->setStatus(quesail::trText(QStringLiteral("日志已加载")), QStringLiteral("success"));
            });
        });
        return;
    }
    setStatus(quesail::trText(QStringLiteral("正在加载任务实例")), QStringLiteral("muted"));

    QPointer<WorkflowSchedulerPane> self(this);
    runWorkflowWorker([self, profile, wfId, runId, scope, gen] {
        QString err;
        const QVector<quesail::WorkflowTaskInstance> tasks =
            quesail::listWorkflowTasks(profile, wfId, runId, scope, &err);
        postToGui(self, [self, gen, tasks, err] {
            if (!self || gen != self->tasksGen_) {
                return;
            }
            if (!err.isEmpty()) {
                self->tasks_.clear();
                self->populateTasksTable();
                self->setStatus(err, QStringLiteral("error"));
                return;
            }
            self->tasks_ = tasks;
            self->populateTasksTable();
            self->setStatus(
                quesail::trText(QStringLiteral("已加载 %1 个任务实例")).arg(int(tasks.size())),
                QStringLiteral("success"));
        });
    });
}

void WorkflowSchedulerPane::populateTasksTable() {
    if (!tasksTable_) {
        return;
    }
    const QSignalBlocker blocker(tasksTable_);
    tasksTable_->setRowCount(int(tasks_.size()));
    const quesail::ThemeColorTokens c = quesail::activeThemeSpec().colors;

    for (int r = 0; r < int(tasks_.size()); ++r) {
        const auto &ti = tasks_.at(r);
        auto *taskItem = new QTableWidgetItem(ti.taskId);
        taskItem->setData(kIdRole, ti.taskId);

        auto *stateItem = new QTableWidgetItem(ti.state);
        stateItem->setData(kStateRole, ti.state);
        stateItem->setForeground(stateForegroundColor(ti.state, c));

        auto *tryItem = new QTableWidgetItem(QString::number(ti.tryNumber));
        auto *durItem = new QTableWidgetItem(QString::number(ti.durationSec, 'f', 2));
        auto *hostItem = new QTableWidgetItem(ti.hostName);
        auto *startItem = new QTableWidgetItem(ti.startTime);

        tasksTable_->setItem(r, 0, taskItem);
        tasksTable_->setItem(r, 1, stateItem);
        tasksTable_->setItem(r, 2, tryItem);
        tasksTable_->setItem(r, 3, durItem);
        tasksTable_->setItem(r, 4, hostItem);
        tasksTable_->setItem(r, 5, startItem);
    }
}

void WorkflowSchedulerPane::loadLogForSelectedTask() {
    const quint64 gen = ++logGen_;
    const auto *ti = selectedTaskInstance();
    const QString wfId = selectedWorkflowId();
    const QString runId = selectedRunId();
    if (!ti || wfId.isEmpty() || runId.isEmpty()) {
        if (logsEdit_) logsEdit_->clear();
        return;
    }

    const quesail::ConnectionProfile profile = profile_;
    const QString scope = currentScope();
    const QString taskId = ti->taskId;
    const int tryNumber = ti->tryNumber;
    if (logsEdit_) {
        logsEdit_->setPlainText(quesail::trText(QStringLiteral("正在加载任务日志")));
    }

    QPointer<WorkflowSchedulerPane> self(this);
    runWorkflowWorker([self, profile, wfId, runId, taskId, tryNumber, scope, gen] {
        QString err;
        const QString logText =
            quesail::fetchWorkflowTaskLog(profile, wfId, runId, taskId, tryNumber, scope, &err);
        postToGui(self, [self, gen, logText, err] {
            if (!self || gen != self->logGen_) {
                return;
            }
            if (!err.isEmpty()) {
                if (self->logsEdit_) self->logsEdit_->setPlainText(err);
                self->setStatus(err, QStringLiteral("error"));
                return;
            }
            if (self->logsEdit_) {
                self->logsEdit_->setPlainText(logText);
            }
            self->setStatus(quesail::trText(QStringLiteral("日志已加载")), QStringLiteral("success"));
        });
    });
}

void WorkflowSchedulerPane::onTriggerClicked() {
    const auto *def = selectedWorkflowDef();
    if (!def) {
        return;
    }
    const bool isXxlJob = (profile_.driver == quesail::DatabaseKind::XxlJob);
    const QString displayName = def->name.isEmpty() ? def->id : def->name;
    const auto reply = QMessageBox::question(
        this,
        isXxlJob ? quesail::trText(QStringLiteral("触发一次"))
                 : quesail::trText(QStringLiteral("触发运行")),
        isXxlJob ? quesail::trText(QStringLiteral("确定手动触发任务 %1 运行一次吗？")).arg(displayName)
                 : quesail::trText(QStringLiteral("确定手动触发工作流 %1 运行吗？")).arg(displayName),
        QMessageBox::Yes | QMessageBox::No,
        QMessageBox::No);
    if (reply != QMessageBox::Yes) {
        return;
    }

    const quesail::ConnectionProfile profile = profile_;
    const QString wfId = def->id;
    const QString scope = currentScope();
    setStatus(isXxlJob ? quesail::trText(QStringLiteral("正在触发任务"))
                       : quesail::trText(QStringLiteral("正在触发工作流运行")),
              QStringLiteral("muted"));

    QPointer<WorkflowSchedulerPane> self(this);
    runWorkflowWorker([self, profile, wfId, scope] {
        const quesail::WorkflowOpResult res = quesail::triggerWorkflowRun(profile, wfId, scope);
        postToGui(self, [self, res] {
            if (!self) {
                return;
            }
            if (!res.ok) {
                self->setStatus(res.error, QStringLiteral("error"));
                return;
            }
            self->setStatus(res.message, QStringLiteral("success"));
            self->loadRunsForSelectedWorkflow();
        });
    });
}

void WorkflowSchedulerPane::onTogglePauseClicked() {
    const auto *def = selectedWorkflowDef();
    if (!def) {
        return;
    }
    const bool targetPaused = !def->paused;
    const quesail::ConnectionProfile profile = profile_;
    const QString wfId = def->id;
    const QString scope = currentScope();
    const bool isXxlJob = (profile_.driver == quesail::DatabaseKind::XxlJob);
    setStatus(isXxlJob ? (targetPaused ? quesail::trText(QStringLiteral("正在停止任务"))
                                       : quesail::trText(QStringLiteral("正在启动任务")))
                       : (targetPaused ? quesail::trText(QStringLiteral("正在暂停工作流"))
                                       : quesail::trText(QStringLiteral("正在恢复工作流"))),
              QStringLiteral("muted"));

    QPointer<WorkflowSchedulerPane> self(this);
    runWorkflowWorker([self, profile, wfId, targetPaused, scope] {
        const quesail::WorkflowOpResult res =
            quesail::setWorkflowPaused(profile, wfId, targetPaused, scope);
        postToGui(self, [self, res, wfId, targetPaused] {
            if (!self) {
                return;
            }
            if (!res.ok) {
                self->setStatus(res.error, QStringLiteral("error"));
                return;
            }
            for (int i = 0; i < int(self->definitions_.size()); ++i) {
                if (self->definitions_[i].id == wfId) {
                    self->definitions_[i].paused = targetPaused;
                    break;
                }
            }
            self->applyWorkflowFilter();
            self->setStatus(res.message, QStringLiteral("success"));
        });
    });
}

} // namespace quesail::ui
