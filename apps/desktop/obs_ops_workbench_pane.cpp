// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "obs_ops_workbench_pane.hpp"

#include "background_job.hpp"
#include "chrome_buttons.hpp"
#include "components.hpp"
#include "quesail/i18n.hpp"
#include "select.hpp"
#include "theme_style.hpp"

#include <QAbstractItemView>
#include <QDialogButtonBox>
#include <QEvent>
#include <QFileDialog>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QMessageBox>
#include <QPalette>
#include <QPlainTextEdit>
#include <QPointer>
#include <QSaveFile>
#include <QSplitter>
#include <QTabWidget>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QThread>
#include <QVBoxLayout>

namespace quesail::ui {
namespace {

constexpr int kRoleRawJson = Qt::UserRole + 1;
constexpr int kRoleId = Qt::UserRole + 2;
constexpr int kRoleOrg = Qt::UserRole + 3;
constexpr int kRoleType = Qt::UserRole + 4;
constexpr int kRoleTitle = Qt::UserRole + 5;

QFont makeMonospaceFont(const QFont &base) {
    QFont mono = adjustedFont(base, 0.0, 10.0);
    mono.setStyleHint(QFont::Monospace);
    mono.setFixedPitch(true);
    return mono;
}

QTableWidget *createReadOnlyTable(const QString &objectName,
                                  const QStringList &headers,
                                  const QVector<int> &fitCols,
                                  QWidget *parent) {
    auto *table = new QTableWidget(0, int(headers.size()), parent);
    table->setObjectName(objectName);
    table->setProperty("i18nSkip", true);
    table->setHorizontalHeaderLabels(headers);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setSelectionMode(QAbstractItemView::SingleSelection);
    table->setAlternatingRowColors(true);
    table->verticalHeader()->setVisible(false);
    table->horizontalHeader()->setDefaultAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    for (int i = 0; i < int(fitCols.size()); ++i)
        table->horizontalHeader()->setSectionResizeMode(fitCols.at(i), QHeaderView::ResizeToContents);
    table->horizontalHeader()->setStretchLastSection(true);
    return table;
}

template <typename Fn>
void rebuildTable(QTableWidget *table, Fn &&fn) {
    if (!table)
        return;
    const bool prev = table->blockSignals(true);
    table->setUpdatesEnabled(false);
    table->setRowCount(0);
    fn(table);
    table->setUpdatesEnabled(true);
    table->blockSignals(prev);
}

QTableWidgetItem *addTextCell(QTableWidget *t, int row, int col, const QString &text, bool right = false) {
    auto *item = new QTableWidgetItem(text);
    if (right)
        item->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
    t->setItem(row, col, item);
    return item;
}

template <typename Fn>
void startObsWorker(Fn &&work) {
    QThread *worker = createGuardedThread("obs-ops", std::forward<Fn>(work));
    QObject::connect(worker, &QThread::finished, worker, &QObject::deleteLater);
    worker->start();
}

bool containsNeedle(const QString &needle, const QStringList &fields) {
    if (needle.isEmpty())
        return true;
    for (int i = 0; i < int(fields.size()); ++i) {
        if (fields.at(i).contains(needle, Qt::CaseInsensitive))
            return true;
    }
    return false;
}

QVector<quesail::AlertmanagerSilenceMatcher> parseMatchersText(const QString &raw) {
    QVector<quesail::AlertmanagerSilenceMatcher> out;
    const QStringList lines = raw.split(QLatin1Char('\n'));
    for (int i = 0; i < int(lines.size()); ++i) {
        const QString line = lines.at(i).trimmed();
        if (line.isEmpty())
            continue;
        quesail::AlertmanagerSilenceMatcher m;
        int opPos = line.indexOf(QStringLiteral("=~"));
        if (opPos > 0) {
            m.name = line.left(opPos).trimmed(); m.value = line.mid(opPos + 2).trimmed();
            m.isRegex = true; m.isEqual = true;
        } else if ((opPos = line.indexOf(QStringLiteral("!~"))) > 0) {
            m.name = line.left(opPos).trimmed(); m.value = line.mid(opPos + 2).trimmed();
            m.isRegex = true; m.isEqual = false;
        } else if ((opPos = line.indexOf(QStringLiteral("!="))) > 0) {
            m.name = line.left(opPos).trimmed(); m.value = line.mid(opPos + 2).trimmed();
            m.isRegex = false; m.isEqual = false;
        } else if ((opPos = line.indexOf(QLatin1Char('='))) > 0) {
            m.name = line.left(opPos).trimmed(); m.value = line.mid(opPos + 1).trimmed();
            m.isRegex = false; m.isEqual = true;
        }
        if (!m.name.isEmpty())
            out.append(m);
    }
    return out;
}

QString rowDataId(QTableWidget *table) {
    if (!table || table->currentRow() < 0)
        return {};
    auto *item = table->item(table->currentRow(), 0);
    return item ? item->data(kRoleId).toString() : QString();
}

} // namespace

ObsOpsWorkbenchPane::ObsOpsWorkbenchPane(const quesail::ConnectionProfile &profile, QWidget *parent)
    : QWidget(parent), profile_(profile) {
    setupUi();
    applyThemeStyles();
    bindThemeRefresh(this, [this]() { applyThemeStyles(); });
}

ObsOpsWorkbenchPane::~ObsOpsWorkbenchPane() = default;

QString ObsOpsWorkbenchPane::engineDisplayName() const {
    static constexpr struct { quesail::DatabaseKind driver; const char *name; } kNames[] = {
        {quesail::DatabaseKind::Alertmanager, "Alertmanager"},
        {quesail::DatabaseKind::Grafana, "Grafana"},
        {quesail::DatabaseKind::Sentry, "Sentry"},
        {quesail::DatabaseKind::Pyroscope, "Pyroscope"},
    };
    for (const auto &entry : kNames) {
        if (entry.driver == profile_.driver)
            return QString::fromLatin1(entry.name);
    }
    return quesail::databaseKindName(profile_.driver);
}

void ObsOpsWorkbenchPane::changeEvent(QEvent *event) {
    QWidget::changeEvent(event);
    if (event->type() == QEvent::PaletteChange || event->type() == QEvent::StyleChange)
        applyThemeStyles();
}

void ObsOpsWorkbenchPane::setupUi() {
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(10, 8, 10, 8);
    root->setSpacing(8);

    auto *topBar = new QHBoxLayout();
    topBar->setSpacing(8);

    engineBadge_ = new QLabel(engineDisplayName(), this);
    engineBadge_->setProperty("i18nSkip", true);
    engineBadge_->setFont(adjustedFont(font(), -0.5, 9.5));
    engineBadge_->setContentsMargins(8, 3, 8, 3);
    engineBadge_->setAutoFillBackground(true);
    topBar->addWidget(engineBadge_);

    const QString endpoint = quesail::buildObsOpsBaseUrl(profile_);
    endpointLabel_ = new QLabel(endpoint.isEmpty() ? QStringLiteral("-") : endpoint, this);
    endpointLabel_->setProperty("i18nSkip", true);
    endpointLabel_->setFont(adjustedFont(font(), -0.5, 9.5));
    endpointLabel_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    endpointLabel_->setMaximumWidth(280);
    topBar->addWidget(endpointLabel_);

    refreshBtn_ = new Button(quesail::trText(QStringLiteral("刷新")), QStringLiteral("obsRefreshBtn"), QuickActionIcon::Refresh, this);
    topBar->addWidget(refreshBtn_);

    if (profile_.driver == quesail::DatabaseKind::Alertmanager) {
        createSilenceBtn_ = new Button(quesail::trText(QStringLiteral("创建静默")), QStringLiteral("obsCreateSilenceBtn"), QuickActionIcon::Add, this);
        expireSilenceBtn_ = new Button(quesail::trText(QStringLiteral("解除静默")), QStringLiteral("obsExpireSilenceBtn"), QuickActionIcon::Remove, this);
        expireSilenceBtn_->setEnabled(false);
        topBar->addWidget(createSilenceBtn_);
        topBar->addWidget(expireSilenceBtn_);
    } else if (profile_.driver == quesail::DatabaseKind::Grafana) {
        exportJsonBtn_ = new Button(quesail::trText(QStringLiteral("导出 JSON")), QStringLiteral("obsExportJsonBtn"), QuickActionIcon::Export, this);
        exportJsonBtn_->setEnabled(false);
        topBar->addWidget(exportJsonBtn_);
    } else if (profile_.driver == quesail::DatabaseKind::Sentry) {
        resolveIssueBtn_ = new Button(quesail::trText(QStringLiteral("标记已解决")), QStringLiteral("obsResolveIssueBtn"), QuickActionIcon::Check, this);
        ignoreIssueBtn_ = new Button(quesail::trText(QStringLiteral("忽略")), QStringLiteral("obsIgnoreIssueBtn"), QuickActionIcon::Disable, this);
        reopenIssueBtn_ = new Button(quesail::trText(QStringLiteral("重新打开")), QStringLiteral("obsReopenIssueBtn"), QuickActionIcon::Undo, this);
        resolveIssueBtn_->setEnabled(false);
        ignoreIssueBtn_->setEnabled(false);
        reopenIssueBtn_->setEnabled(false);
        topBar->addWidget(resolveIssueBtn_);
        topBar->addWidget(ignoreIssueBtn_);
        topBar->addWidget(reopenIssueBtn_);
    } else if (profile_.driver == quesail::DatabaseKind::Pyroscope) {
        pyroRangeSelect_ = new Select(this);
        pyroRangeSelect_->setObjectName(QStringLiteral("obsPyroRangeSelect"));
        pyroRangeSelect_->addItem(quesail::trText(QStringLiteral("近 15 分钟")), QStringLiteral("now-15m"));
        pyroRangeSelect_->addItem(quesail::trText(QStringLiteral("近 1 小时")), QStringLiteral("now-1h"));
        pyroRangeSelect_->addItem(quesail::trText(QStringLiteral("近 6 小时")), QStringLiteral("now-6h"));
        pyroRangeSelect_->addItem(quesail::trText(QStringLiteral("近 24 小时")), QStringLiteral("now-24h"));
        pyroRangeSelect_->addItem(quesail::trText(QStringLiteral("近 7 天")), QStringLiteral("now-7d"));
        pyroRangeSelect_->setCurrentIndex(1);
        topBar->addWidget(pyroRangeSelect_);
    }

    statusLabel_ = new SingleLineStatusLabel(this);
    statusLabel_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    topBar->addWidget(statusLabel_, 1);
    root->addLayout(topBar);

    filterInput_ = new TextInput(this);
    filterInput_->setObjectName(QStringLiteral("obsFilterInput"));
    filterInput_->setClearButtonEnabled(true);
    if (profile_.driver == quesail::DatabaseKind::Alertmanager)
        filterInput_->setPlaceholderText(quesail::trText(QStringLiteral("筛选告警名称、级别、摘要或静默规则")));
    else if (profile_.driver == quesail::DatabaseKind::Grafana)
        filterInput_->setPlaceholderText(quesail::trText(QStringLiteral("筛选仪表盘、目录、数据源或告警规则")));
    else if (profile_.driver == quesail::DatabaseKind::Sentry)
        filterInput_->setPlaceholderText(quesail::trText(QStringLiteral("筛选项目、Issue 标题或事件内容")));
    else
        filterInput_->setPlaceholderText(quesail::trText(QStringLiteral("筛选应用名称或函数名")));
    root->addWidget(filterInput_);

    verticalSplitter_ = new QSplitter(Qt::Vertical, this);
    verticalSplitter_->setChildrenCollapsible(false);

    auto *bodyContainer = new QWidget(verticalSplitter_);
    auto *bodyLayout = new QVBoxLayout(bodyContainer);
    bodyLayout->setContentsMargins(0, 0, 0, 0);
    bodyLayout->setSpacing(0);

    static constexpr struct {
        quesail::DatabaseKind driver;
        void (ObsOpsWorkbenchPane::*setup)(QWidget *);
    } kSetupTable[] = {
        {quesail::DatabaseKind::Grafana, &ObsOpsWorkbenchPane::setupGrafanaViews},
        {quesail::DatabaseKind::Sentry, &ObsOpsWorkbenchPane::setupSentryViews},
        {quesail::DatabaseKind::Pyroscope, &ObsOpsWorkbenchPane::setupPyroscopeViews},
        {quesail::DatabaseKind::Alertmanager, &ObsOpsWorkbenchPane::setupAlertmanagerViews},
    };
    void (ObsOpsWorkbenchPane::*setupFn)(QWidget *) = &ObsOpsWorkbenchPane::setupAlertmanagerViews;
    for (const auto &entry : kSetupTable) {
        if (entry.driver == profile_.driver) {
            setupFn = entry.setup;
            break;
        }
    }
    (this->*setupFn)(bodyContainer);
    verticalSplitter_->addWidget(bodyContainer);

    detailEdit_ = new QPlainTextEdit(verticalSplitter_);
    detailEdit_->setObjectName(QStringLiteral("obsDetailEdit"));
    detailEdit_->setProperty("i18nSkip", true);
    detailEdit_->setReadOnly(true);
    detailEdit_->setFont(makeMonospaceFont(font()));
    detailEdit_->setPlaceholderText(quesail::trText(QStringLiteral("选中记录查看 JSON 详情")));
    verticalSplitter_->addWidget(detailEdit_);

    verticalSplitter_->setStretchFactor(0, 3);
    verticalSplitter_->setStretchFactor(1, 1);
    verticalSplitter_->setSizes(QList<int>{440, 160});
    root->addWidget(verticalSplitter_, 1);

    connect(refreshBtn_, &QToolButton::clicked, this, [this]() { refreshAll(); });
    connect(filterInput_, &QLineEdit::textChanged, this, [this]() { applyFilter(); });
    if (createSilenceBtn_) connect(createSilenceBtn_, &QToolButton::clicked, this, [this]() { openCreateSilenceDialog(); });
    if (expireSilenceBtn_) connect(expireSilenceBtn_, &QToolButton::clicked, this, [this]() { expireSelectedSilence(); });
    if (exportJsonBtn_) connect(exportJsonBtn_, &QToolButton::clicked, this, [this]() { exportGrafanaDashboardJson(); });
    if (resolveIssueBtn_) connect(resolveIssueBtn_, &QToolButton::clicked, this, [this]() { updateSelectedSentryIssueStatus(QStringLiteral("resolved")); });
    if (ignoreIssueBtn_) connect(ignoreIssueBtn_, &QToolButton::clicked, this, [this]() { updateSelectedSentryIssueStatus(QStringLiteral("ignored")); });
    if (reopenIssueBtn_) connect(reopenIssueBtn_, &QToolButton::clicked, this, [this]() { updateSelectedSentryIssueStatus(QStringLiteral("unresolved")); });
    if (pyroRangeSelect_) {
        connect(pyroRangeSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this]() {
            if (!activePyroscopeApp_.isEmpty())
                loadPyroscopeRenderForSelectedApp();
        });
    }
}

void ObsOpsWorkbenchPane::setupAlertmanagerViews(QWidget *container) {
    mainTabs_ = new QTabWidget(container);
    primaryTable_ = createReadOnlyTable(QStringLiteral("obsPrimaryTable"),
        QStringList{quesail::trText(QStringLiteral("告警名称")), quesail::trText(QStringLiteral("级别")),
                    quesail::trText(QStringLiteral("状态")), quesail::trText(QStringLiteral("实例")),
                    quesail::trText(QStringLiteral("开始时间")), quesail::trText(QStringLiteral("摘要"))},
        QVector<int>{0, 1, 2}, mainTabs_);
    secondaryTable_ = createReadOnlyTable(QStringLiteral("obsSecondaryTable"),
        QStringList{quesail::trText(QStringLiteral("ID")), quesail::trText(QStringLiteral("状态")),
                    quesail::trText(QStringLiteral("匹配条件")), quesail::trText(QStringLiteral("创建者")),
                    quesail::trText(QStringLiteral("结束时间")), quesail::trText(QStringLiteral("备注"))},
        QVector<int>{1, 3}, mainTabs_);
    mainTabs_->addTab(primaryTable_, quesail::trText(QStringLiteral("实时告警")));
    mainTabs_->addTab(secondaryTable_, quesail::trText(QStringLiteral("静默规则")));
    container->layout()->addWidget(mainTabs_);

    connect(primaryTable_, &QTableWidget::itemSelectionChanged, this, [this]() { showAlertmanagerDetail(); });
    connect(secondaryTable_, &QTableWidget::itemSelectionChanged, this, [this]() { showAlertmanagerDetail(); updateActionStates(); });
    connect(mainTabs_, &QTabWidget::currentChanged, this, [this]() { showAlertmanagerDetail(); updateActionStates(); });
}

void ObsOpsWorkbenchPane::setupGrafanaViews(QWidget *container) {
    mainTabs_ = new QTabWidget(container);
    primaryTable_ = createReadOnlyTable(QStringLiteral("obsPrimaryTable"),
        QStringList{quesail::trText(QStringLiteral("标题")), quesail::trText(QStringLiteral("类型")),
                    quesail::trText(QStringLiteral("所属目录")), quesail::trText(QStringLiteral("UID")),
                    quesail::trText(QStringLiteral("标签"))},
        QVector<int>{1, 3}, mainTabs_);
    secondaryTable_ = createReadOnlyTable(QStringLiteral("obsSecondaryTable"),
        QStringList{quesail::trText(QStringLiteral("名称")), quesail::trText(QStringLiteral("类型")),
                    quesail::trText(QStringLiteral("默认")), quesail::trText(QStringLiteral("访问模式")),
                    quesail::trText(QStringLiteral("地址"))},
        QVector<int>{1, 2, 3}, mainTabs_);
    tertiaryTable_ = createReadOnlyTable(QStringLiteral("obsTertiaryTable"),
        QStringList{quesail::trText(QStringLiteral("规则名称")), quesail::trText(QStringLiteral("规则组")),
                    quesail::trText(QStringLiteral("条件")), quesail::trText(QStringLiteral("持续时间")),
                    quesail::trText(QStringLiteral("无数据状态")), quesail::trText(QStringLiteral("UID"))},
        QVector<int>{2, 3}, mainTabs_);
    mainTabs_->addTab(primaryTable_, quesail::trText(QStringLiteral("仪表盘与目录")));
    mainTabs_->addTab(secondaryTable_, quesail::trText(QStringLiteral("数据源")));
    mainTabs_->addTab(tertiaryTable_, quesail::trText(QStringLiteral("告警规则")));
    container->layout()->addWidget(mainTabs_);

    connect(primaryTable_, &QTableWidget::itemSelectionChanged, this, [this]() { showGrafanaDetail(); loadSelectedGrafanaDashboard(); });
    connect(secondaryTable_, &QTableWidget::itemSelectionChanged, this, [this]() { showGrafanaDetail(); });
    connect(tertiaryTable_, &QTableWidget::itemSelectionChanged, this, [this]() { showGrafanaDetail(); });
    connect(mainTabs_, &QTabWidget::currentChanged, this, [this]() { showGrafanaDetail(); updateActionStates(); });
}

void ObsOpsWorkbenchPane::setupSentryViews(QWidget *container) {
    mainTabs_ = new QTabWidget(container);
    auto *split = new QSplitter(Qt::Horizontal, mainTabs_);
    split->setChildrenCollapsible(false);
    primaryTable_ = createReadOnlyTable(QStringLiteral("obsPrimaryTable"),
        QStringList{quesail::trText(QStringLiteral("项目")), quesail::trText(QStringLiteral("组织")),
                    quesail::trText(QStringLiteral("平台"))},
        QVector<int>{1}, split);
    secondaryTable_ = createReadOnlyTable(QStringLiteral("obsSecondaryTable"),
        QStringList{quesail::trText(QStringLiteral("编号")), quesail::trText(QStringLiteral("级别")),
                    quesail::trText(QStringLiteral("状态")), quesail::trText(QStringLiteral("次数")),
                    quesail::trText(QStringLiteral("用户")), quesail::trText(QStringLiteral("标题"))},
        QVector<int>{0, 1, 2, 3, 4}, split);
    split->addWidget(primaryTable_);
    split->addWidget(secondaryTable_);
    split->setStretchFactor(0, 1);
    split->setStretchFactor(1, 2);
    split->setSizes(QList<int>{280, 680});
    mainTabs_->addTab(split, quesail::trText(QStringLiteral("项目与 Issue")));

    tertiaryTable_ = createReadOnlyTable(QStringLiteral("obsTertiaryTable"),
        QStringList{quesail::trText(QStringLiteral("事件 ID")), quesail::trText(QStringLiteral("环境")),
                    quesail::trText(QStringLiteral("时间")), quesail::trText(QStringLiteral("标题")),
                    quesail::trText(QStringLiteral("消息"))},
        QVector<int>{0, 1}, mainTabs_);
    mainTabs_->addTab(tertiaryTable_, quesail::trText(QStringLiteral("事件")));
    container->layout()->addWidget(mainTabs_);

    connect(primaryTable_, &QTableWidget::itemSelectionChanged, this, [this]() { showSentryDetail(); loadSentryIssuesForSelectedProject(); });
    connect(secondaryTable_, &QTableWidget::itemSelectionChanged, this, [this]() { showSentryDetail(); updateActionStates(); loadSentryEventsForSelectedIssue(); });
    connect(tertiaryTable_, &QTableWidget::itemSelectionChanged, this, [this]() { showSentryDetail(); });
    connect(mainTabs_, &QTabWidget::currentChanged, this, [this]() { showSentryDetail(); updateActionStates(); });
}

void ObsOpsWorkbenchPane::setupPyroscopeViews(QWidget *container) {
    mainTabs_ = new QTabWidget(container);
    auto *split = new QSplitter(Qt::Horizontal, mainTabs_);
    split->setChildrenCollapsible(false);
    primaryTable_ = createReadOnlyTable(QStringLiteral("obsPrimaryTable"),
        QStringList{quesail::trText(QStringLiteral("应用名称")), quesail::trText(QStringLiteral("采样器")),
                    quesail::trText(QStringLiteral("单位"))},
        QVector<int>{1}, split);
    secondaryTable_ = createReadOnlyTable(QStringLiteral("obsSecondaryTable"),
        QStringList{quesail::trText(QStringLiteral("函数名")), quesail::trText(QStringLiteral("Self 采样")),
                    quesail::trText(QStringLiteral("Total 采样")), quesail::trText(QStringLiteral("Self 占比")),
                    quesail::trText(QStringLiteral("Total 占比"))},
        QVector<int>{1, 2, 3, 4}, split);
    secondaryTable_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    secondaryTable_->horizontalHeader()->setStretchLastSection(false);
    split->addWidget(primaryTable_);
    split->addWidget(secondaryTable_);
    split->setStretchFactor(0, 1);
    split->setStretchFactor(1, 2);
    split->setSizes(QList<int>{280, 680});
    mainTabs_->addTab(split, quesail::trText(QStringLiteral("应用与 Top 函数")));
    container->layout()->addWidget(mainTabs_);

    connect(primaryTable_, &QTableWidget::itemSelectionChanged, this, [this]() { showPyroscopeDetail(); loadPyroscopeRenderForSelectedApp(); });
    connect(secondaryTable_, &QTableWidget::itemSelectionChanged, this, [this]() { showPyroscopeDetail(); });
}

void ObsOpsWorkbenchPane::applyThemeStyles() {
    const auto spec = quesail::activeThemeSpec();
    const auto &c = spec.colors;
    const auto &ed = spec.editor;
    if (engineBadge_) {
        QPalette pal = engineBadge_->palette();
        pal.setColor(QPalette::Window, QColor(c.accentSoft));
        pal.setColor(QPalette::WindowText, QColor(c.accent));
        engineBadge_->setPalette(pal);
    }
    if (endpointLabel_) {
        QPalette pal = endpointLabel_->palette();
        pal.setColor(QPalette::WindowText, QColor(c.textSecondary));
        endpointLabel_->setPalette(pal);
    }
    if (detailEdit_) {
        QPalette pal = detailEdit_->palette();
        pal.setColor(QPalette::Base, QColor(ed.background));
        pal.setColor(QPalette::Text, QColor(ed.foreground));
        detailEdit_->setPalette(pal);
    }
}

void ObsOpsWorkbenchPane::setStatus(const QString &text, const QString &tone) {
    if (!statusLabel_)
        return;
    statusLabel_->setText(text);
    setStatusLabelTone(statusLabel_, tone);
}

QString ObsOpsWorkbenchPane::filterText() const {
    return filterInput_ ? filterInput_->text().trimmed() : QString();
}

void ObsOpsWorkbenchPane::updateActionStates() {
    if (refreshBtn_) refreshBtn_->setEnabled(!loading_);
    if (createSilenceBtn_) createSilenceBtn_->setEnabled(!loading_ && !subLoading_);
    if (expireSilenceBtn_) expireSilenceBtn_->setEnabled(!loading_ && !subLoading_ && !rowDataId(secondaryTable_).isEmpty());
    if (exportJsonBtn_) exportJsonBtn_->setEnabled(!activeGrafanaDashboardJson_.isEmpty());
    if (resolveIssueBtn_ || ignoreIssueBtn_ || reopenIssueBtn_) {
        const bool enabled = !loading_ && !subLoading_ && !rowDataId(secondaryTable_).isEmpty();
        if (resolveIssueBtn_) resolveIssueBtn_->setEnabled(enabled);
        if (ignoreIssueBtn_) ignoreIssueBtn_->setEnabled(enabled);
        if (reopenIssueBtn_) reopenIssueBtn_->setEnabled(enabled);
    }
}

void ObsOpsWorkbenchPane::refreshAll() {
    static constexpr struct {
        quesail::DatabaseKind driver;
        void (ObsOpsWorkbenchPane::*refresh)();
    } kRefreshTable[] = {
        {quesail::DatabaseKind::Alertmanager, &ObsOpsWorkbenchPane::refreshAlertmanager},
        {quesail::DatabaseKind::Grafana, &ObsOpsWorkbenchPane::refreshGrafana},
        {quesail::DatabaseKind::Sentry, &ObsOpsWorkbenchPane::refreshSentryProjects},
        {quesail::DatabaseKind::Pyroscope, &ObsOpsWorkbenchPane::refreshPyroscopeApps},
    };
    for (const auto &entry : kRefreshTable) {
        if (entry.driver == profile_.driver) {
            (this->*entry.refresh)();
            return;
        }
    }
}

void ObsOpsWorkbenchPane::applyFilter() {
    static constexpr struct {
        quesail::DatabaseKind driver;
        void (*apply)(ObsOpsWorkbenchPane *);
    } kFilterTable[] = {
        {quesail::DatabaseKind::Alertmanager, [](ObsOpsWorkbenchPane *p) { p->populateAlertmanagerTables(); }},
        {quesail::DatabaseKind::Grafana, [](ObsOpsWorkbenchPane *p) { p->populateGrafanaTables(); }},
        {quesail::DatabaseKind::Sentry, [](ObsOpsWorkbenchPane *p) {
             p->populateSentryProjectsTable();
             p->populateSentryIssuesTable();
             p->populateSentryEventsTable();
         }},
        {quesail::DatabaseKind::Pyroscope, [](ObsOpsWorkbenchPane *p) {
             p->populatePyroscopeAppsTable();
             p->populatePyroscopeTopFunctionsTable();
         }},
    };
    for (const auto &entry : kFilterTable) {
        if (entry.driver == profile_.driver) {
            entry.apply(this);
            return;
        }
    }
}

QString ObsOpsWorkbenchPane::selectedItemRawJson(QTableWidget *table) const {
    if (!table || table->currentRow() < 0)
        return {};
    auto *item = table->item(table->currentRow(), 0);
    return item ? item->data(kRoleRawJson).toString() : QString();
}

void ObsOpsWorkbenchPane::refreshAlertmanager() {
    if (loading_) return;
    loading_ = true;
    const quint64 gen = ++requestGen_;
    updateActionStates();
    setStatus(quesail::trText(QStringLiteral("正在加载告警与静默规则")), QStringLiteral("muted"));
    const quesail::ConnectionProfile profileCopy = profile_;
    QPointer<ObsOpsWorkbenchPane> self(this);
    startObsWorker([self, profileCopy, gen]() {
        QString alertErr, silenceErr;
        const auto alerts = quesail::fetchAlertmanagerAlerts(profileCopy, &alertErr);
        const auto silences = quesail::fetchAlertmanagerSilences(profileCopy, &silenceErr);
        postToGui(self, [self, alerts, silences, alertErr, silenceErr, gen]() {
            if (!self || gen != self->requestGen_) return;
            self->loading_ = false;
            if (!alertErr.isEmpty() && !silenceErr.isEmpty()) {
                self->setStatus(quesail::trText(QStringLiteral("加载失败：%1")).arg(alertErr), QStringLiteral("error"));
                self->updateActionStates();
                return;
            }
            self->amAlerts_ = alerts;
            self->amSilences_ = silences;
            self->populateAlertmanagerTables();
            self->setStatus(quesail::trText(QStringLiteral("已加载 %1 条告警，%2 条静默"))
                                .arg(int(alerts.size())).arg(int(silences.size())),
                            (!alertErr.isEmpty() || !silenceErr.isEmpty()) ? QStringLiteral("warning") : QStringLiteral("success"));
            self->updateActionStates();
        });
    });
}

void ObsOpsWorkbenchPane::populateAlertmanagerTables() {
    const QString needle = filterText();
    rebuildTable(primaryTable_, [&](QTableWidget *t) {
        int row = 0;
        for (int i = 0; i < int(amAlerts_.size()); ++i) {
            const auto &a = amAlerts_.at(i);
            if (!containsNeedle(needle, QStringList{a.alertName, a.severity, a.state, a.instance, a.summary})) continue;
            t->insertRow(row);
            addTextCell(t, row, 0, a.alertName)->setData(kRoleRawJson, a.rawJson);
            addTextCell(t, row, 1, a.severity);
            addTextCell(t, row, 2, a.state);
            addTextCell(t, row, 3, a.instance);
            addTextCell(t, row, 4, a.startsAt);
            addTextCell(t, row, 5, a.summary);
            ++row;
        }
    });
    rebuildTable(secondaryTable_, [&](QTableWidget *t) {
        int row = 0;
        for (int i = 0; i < int(amSilences_.size()); ++i) {
            const auto &s = amSilences_.at(i);
            if (!containsNeedle(needle, QStringList{s.id, s.state, s.matchersSummary, s.createdBy, s.comment})) continue;
            t->insertRow(row);
            auto *idItem = addTextCell(t, row, 0, s.id);
            idItem->setData(kRoleRawJson, s.rawJson);
            idItem->setData(kRoleId, s.id);
            addTextCell(t, row, 1, s.state);
            addTextCell(t, row, 2, s.matchersSummary);
            addTextCell(t, row, 3, s.createdBy);
            addTextCell(t, row, 4, s.endsAt);
            addTextCell(t, row, 5, s.comment);
            ++row;
        }
    });
}

void ObsOpsWorkbenchPane::showAlertmanagerDetail() {
    if (!detailEdit_ || !mainTabs_) return;
    detailEdit_->setPlainText(mainTabs_->currentIndex() == 1
                                  ? selectedItemRawJson(secondaryTable_)
                                  : selectedItemRawJson(primaryTable_));
}

void ObsOpsWorkbenchPane::openCreateSilenceDialog() {
    if (profile_.driver != quesail::DatabaseKind::Alertmanager) return;
    Dialog dlg(this);
    dlg.setWindowTitle(quesail::trText(QStringLiteral("创建静默规则")));
    auto *lay = new QVBoxLayout(&dlg);
    auto *form = new QFormLayout();

    auto *matchersEdit = new MultiLineInput(&dlg);
    matchersEdit->setPlaceholderText(QStringLiteral("alertname=HighCPU\nseverity=warning"));
    matchersEdit->setMaximumHeight(96);
    if (primaryTable_ && primaryTable_->currentRow() >= 0) {
        if (auto *item = primaryTable_->item(primaryTable_->currentRow(), 0); item && !item->text().isEmpty())
            matchersEdit->setPlainText(QStringLiteral("alertname=") + item->text());
    }
    form->addRow(quesail::trText(QStringLiteral("匹配条件（每行 name=value）")), matchersEdit);

    auto *durationSpin = new NumberInput(&dlg);
    durationSpin->setRange(1, 43200);
    durationSpin->setValue(60);
    durationSpin->setSuffix(quesail::trText(QStringLiteral(" 分钟")));
    form->addRow(quesail::trText(QStringLiteral("持续时间")), durationSpin);

    auto *creatorEdit = new TextInput(&dlg);
    creatorEdit->setText(profile_.user.isEmpty() ? QStringLiteral("quesail") : profile_.user);
    form->addRow(quesail::trText(QStringLiteral("创建者")), creatorEdit);

    auto *commentEdit = new TextInput(&dlg);
    commentEdit->setPlaceholderText(quesail::trText(QStringLiteral("变更维护窗口或处理说明")));
    form->addRow(quesail::trText(QStringLiteral("备注")), commentEdit);

    lay->addLayout(form);
    auto *buttons = new FormButtons(&dlg);
    lay->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    if (dlg.exec() != QDialog::Accepted) return;

    const auto matchers = parseMatchersText(matchersEdit->toPlainText());
    if (matchers.isEmpty()) {
        setStatus(quesail::trText(QStringLiteral("请至少填写一条有效匹配条件")), QStringLiteral("error"));
        return;
    }
    const QString createdBy = creatorEdit->text().trimmed();
    const QString comment = commentEdit->text().trimmed();
    const int durationMinutes = durationSpin->value();
    const quesail::ConnectionProfile profileCopy = profile_;
    subLoading_ = true;
    updateActionStates();
    setStatus(quesail::trText(QStringLiteral("正在创建静默规则")), QStringLiteral("muted"));
    QPointer<ObsOpsWorkbenchPane> self(this);
    startObsWorker([self, profileCopy, matchers, createdBy, comment, durationMinutes]() {
        QString err;
        const QString silenceId = quesail::createAlertmanagerSilence(profileCopy, matchers, createdBy, comment, durationMinutes, &err);
        postToGui(self, [self, silenceId, err]() {
            if (!self) return;
            self->subLoading_ = false;
            if (!err.isEmpty()) {
                self->setStatus(quesail::trText(QStringLiteral("创建静默失败：%1")).arg(err), QStringLiteral("error"));
                self->updateActionStates();
                return;
            }
            self->setStatus(quesail::trText(QStringLiteral("已创建静默：%1")).arg(silenceId), QStringLiteral("success"));
            self->refreshAlertmanager();
        });
    });
}

void ObsOpsWorkbenchPane::expireSelectedSilence() {
    const QString silenceId = rowDataId(secondaryTable_);
    if (silenceId.isEmpty()) return;
    if (QMessageBox::question(this, quesail::trText(QStringLiteral("解除静默")),
                              quesail::trText(QStringLiteral("确认解除静默规则 %1？")).arg(silenceId)) != QMessageBox::Yes) {
        return;
    }
    subLoading_ = true;
    updateActionStates();
    setStatus(quesail::trText(QStringLiteral("正在解除静默规则")), QStringLiteral("muted"));
    const quesail::ConnectionProfile profileCopy = profile_;
    QPointer<ObsOpsWorkbenchPane> self(this);
    startObsWorker([self, profileCopy, silenceId]() {
        QString err;
        const bool ok = quesail::expireAlertmanagerSilence(profileCopy, silenceId, &err);
        postToGui(self, [self, ok, err]() {
            if (!self) return;
            self->subLoading_ = false;
            if (!ok) {
                self->setStatus(quesail::trText(QStringLiteral("解除静默失败：%1")).arg(err), QStringLiteral("error"));
                self->updateActionStates();
                return;
            }
            self->setStatus(quesail::trText(QStringLiteral("静默规则已解除")), QStringLiteral("success"));
            self->refreshAlertmanager();
        });
    });
}

void ObsOpsWorkbenchPane::refreshGrafana() {
    if (loading_) return;
    loading_ = true;
    const quint64 gen = ++requestGen_;
    updateActionStates();
    setStatus(quesail::trText(QStringLiteral("正在加载 Grafana 资源")), QStringLiteral("muted"));
    const quesail::ConnectionProfile profileCopy = profile_;
    QPointer<ObsOpsWorkbenchPane> self(this);
    startObsWorker([self, profileCopy, gen]() {
        QString sErr, dErr, rErr;
        const auto items = quesail::fetchGrafanaSearch(profileCopy, {}, &sErr);
        const auto sources = quesail::fetchGrafanaDataSources(profileCopy, &dErr);
        const auto rules = quesail::fetchGrafanaAlertRules(profileCopy, &rErr);
        postToGui(self, [self, items, sources, rules, sErr, dErr, rErr, gen]() {
            if (!self || gen != self->requestGen_) return;
            self->loading_ = false;
            if (!sErr.isEmpty() && !dErr.isEmpty() && !rErr.isEmpty()) {
                self->setStatus(quesail::trText(QStringLiteral("加载失败：%1")).arg(sErr), QStringLiteral("error"));
                self->updateActionStates();
                return;
            }
            self->grafanaItems_ = items;
            self->grafanaDataSources_ = sources;
            self->grafanaAlertRules_ = rules;
            self->populateGrafanaTables();
            self->setStatus(
                quesail::trText(QStringLiteral("已加载 %1 项仪表盘/目录，%2 个数据源，%3 条告警规则"))
                    .arg(int(items.size())).arg(int(sources.size())).arg(int(rules.size())),
                (!sErr.isEmpty() || !dErr.isEmpty() || !rErr.isEmpty()) ? QStringLiteral("warning") : QStringLiteral("success"));
            self->updateActionStates();
        });
    });
}

void ObsOpsWorkbenchPane::populateGrafanaTables() {
    const QString needle = filterText();
    rebuildTable(primaryTable_, [&](QTableWidget *t) {
        int row = 0;
        for (int i = 0; i < int(grafanaItems_.size()); ++i) {
            const auto &it = grafanaItems_.at(i);
            if (!containsNeedle(needle, QStringList{it.title, it.type, it.folderTitle, it.uid, it.tagsSummary})) continue;
            t->insertRow(row);
            auto *titleItem = addTextCell(t, row, 0, it.title);
            titleItem->setData(kRoleRawJson, it.rawJson);
            titleItem->setData(kRoleId, it.uid);
            titleItem->setData(kRoleType, it.type);
            titleItem->setData(kRoleTitle, it.title);
            addTextCell(t, row, 1, it.type);
            addTextCell(t, row, 2, it.folderTitle);
            addTextCell(t, row, 3, it.uid);
            addTextCell(t, row, 4, it.tagsSummary);
            ++row;
        }
    });
    rebuildTable(secondaryTable_, [&](QTableWidget *t) {
        int row = 0;
        for (int i = 0; i < int(grafanaDataSources_.size()); ++i) {
            const auto &ds = grafanaDataSources_.at(i);
            if (!containsNeedle(needle, QStringList{ds.name, ds.type, ds.url, ds.access})) continue;
            t->insertRow(row);
            addTextCell(t, row, 0, ds.name)->setData(kRoleRawJson, ds.rawJson);
            addTextCell(t, row, 1, ds.type);
            addTextCell(t, row, 2, ds.isDefault ? quesail::trText(QStringLiteral("是")) : QString());
            addTextCell(t, row, 3, ds.access);
            addTextCell(t, row, 4, ds.url);
            ++row;
        }
    });
    rebuildTable(tertiaryTable_, [&](QTableWidget *t) {
        int row = 0;
        for (int i = 0; i < int(grafanaAlertRules_.size()); ++i) {
            const auto &r = grafanaAlertRules_.at(i);
            if (!containsNeedle(needle, QStringList{r.title, r.ruleGroup, r.uid, r.condition})) continue;
            t->insertRow(row);
            addTextCell(t, row, 0, r.title)->setData(kRoleRawJson, r.rawJson);
            addTextCell(t, row, 1, r.ruleGroup);
            addTextCell(t, row, 2, r.condition);
            addTextCell(t, row, 3, r.duration);
            addTextCell(t, row, 4, r.noDataState);
            addTextCell(t, row, 5, r.uid);
            ++row;
        }
    });
}

void ObsOpsWorkbenchPane::loadSelectedGrafanaDashboard() {
    if (!primaryTable_ || primaryTable_->currentRow() < 0) return;
    auto *item = primaryTable_->item(primaryTable_->currentRow(), 0);
    if (!item) return;
    const QString uid = item->data(kRoleId).toString();
    const QString type = item->data(kRoleType).toString();
    const QString title = item->data(kRoleTitle).toString();
    if (uid.isEmpty() || type == QLatin1String("dash-folder")) {
        activeGrafanaDashboardUid_.clear();
        activeGrafanaDashboardTitle_.clear();
        activeGrafanaDashboardJson_.clear();
        updateActionStates();
        return;
    }
    const quint64 gen = ++subRequestGen_;
    subLoading_ = true;
    const quesail::ConnectionProfile profileCopy = profile_;
    QPointer<ObsOpsWorkbenchPane> self(this);
    startObsWorker([self, profileCopy, uid, title, gen]() {
        QString err;
        const QByteArray json = quesail::fetchGrafanaDashboardJson(profileCopy, uid, &err);
        postToGui(self, [self, uid, title, json, err, gen]() {
            if (!self || gen != self->subRequestGen_) return;
            self->subLoading_ = false;
            if (!err.isEmpty()) {
                self->setStatus(quesail::trText(QStringLiteral("读取仪表盘失败：%1")).arg(err), QStringLiteral("error"));
                self->updateActionStates();
                return;
            }
            self->activeGrafanaDashboardUid_ = uid;
            self->activeGrafanaDashboardTitle_ = title;
            self->activeGrafanaDashboardJson_ = json;
            if (self->detailEdit_ && self->mainTabs_ && self->mainTabs_->currentIndex() == 0)
                self->detailEdit_->setPlainText(QString::fromUtf8(json));
            self->updateActionStates();
        });
    });
}

void ObsOpsWorkbenchPane::showGrafanaDetail() {
    if (!detailEdit_ || !mainTabs_) return;
    const int idx = mainTabs_->currentIndex();
    if (idx == 0) {
        if (!activeGrafanaDashboardJson_.isEmpty() && rowDataId(primaryTable_) == activeGrafanaDashboardUid_) {
            detailEdit_->setPlainText(QString::fromUtf8(activeGrafanaDashboardJson_));
            return;
        }
        detailEdit_->setPlainText(selectedItemRawJson(primaryTable_));
    } else {
        detailEdit_->setPlainText(selectedItemRawJson(idx == 1 ? secondaryTable_ : tertiaryTable_));
    }
}

void ObsOpsWorkbenchPane::exportGrafanaDashboardJson() {
    if (activeGrafanaDashboardJson_.isEmpty()) return;
    const QString suggested = activeGrafanaDashboardUid_.isEmpty()
                                  ? QStringLiteral("dashboard.json")
                                  : (activeGrafanaDashboardUid_ + QStringLiteral(".json"));
    const QString path = QFileDialog::getSaveFileName(this, quesail::trText(QStringLiteral("导出仪表盘 JSON")),
                                                      suggested, quesail::trText(QStringLiteral("JSON 文件 (*.json)")));
    if (path.isEmpty()) return;
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly)) {
        setStatus(quesail::trText(QStringLiteral("写入文件失败：%1")).arg(file.errorString()), QStringLiteral("error"));
        return;
    }
    file.write(activeGrafanaDashboardJson_);
    if (!file.commit()) {
        setStatus(quesail::trText(QStringLiteral("保存文件失败：%1")).arg(file.errorString()), QStringLiteral("error"));
        return;
    }
    setStatus(quesail::trText(QStringLiteral("已导出仪表盘 JSON：%1")).arg(path), QStringLiteral("success"));
}

void ObsOpsWorkbenchPane::refreshSentryProjects() {
    if (loading_) return;
    loading_ = true;
    const quint64 gen = ++requestGen_;
    updateActionStates();
    setStatus(quesail::trText(QStringLiteral("正在加载 Sentry 项目")), QStringLiteral("muted"));
    const quesail::ConnectionProfile profileCopy = profile_;
    QPointer<ObsOpsWorkbenchPane> self(this);
    startObsWorker([self, profileCopy, gen]() {
        QString err;
        const auto projects = quesail::fetchSentryProjects(profileCopy, &err);
        postToGui(self, [self, projects, err, gen]() {
            if (!self || gen != self->requestGen_) return;
            self->loading_ = false;
            if (!err.isEmpty()) {
                self->setStatus(quesail::trText(QStringLiteral("加载项目失败：%1")).arg(err), QStringLiteral("error"));
                self->updateActionStates();
                return;
            }
            self->sentryProjects_ = projects;
            self->populateSentryProjectsTable();
            self->setStatus(quesail::trText(QStringLiteral("已加载 %1 个项目")).arg(int(projects.size())), QStringLiteral("success"));
            self->updateActionStates();
        });
    });
}

void ObsOpsWorkbenchPane::populateSentryProjectsTable() {
    const QString needle = filterText();
    rebuildTable(primaryTable_, [&](QTableWidget *t) {
        int row = 0;
        for (int i = 0; i < int(sentryProjects_.size()); ++i) {
            const auto &p = sentryProjects_.at(i);
            if (!containsNeedle(needle, QStringList{p.name, p.slug, p.orgSlug, p.platform})) continue;
            t->insertRow(row);
            auto *nameItem = addTextCell(t, row, 0, p.name.isEmpty() ? p.slug : p.name);
            nameItem->setData(kRoleRawJson, p.rawJson);
            nameItem->setData(kRoleId, p.slug);
            nameItem->setData(kRoleOrg, p.orgSlug);
            addTextCell(t, row, 1, p.orgSlug);
            addTextCell(t, row, 2, p.platform);
            ++row;
        }
    });
}

void ObsOpsWorkbenchPane::loadSentryIssuesForSelectedProject() {
    if (!primaryTable_ || primaryTable_->currentRow() < 0) return;
    auto *item = primaryTable_->item(primaryTable_->currentRow(), 0);
    if (!item) return;
    const QString projectSlug = item->data(kRoleId).toString();
    QString orgSlug = item->data(kRoleOrg).toString();
    if (orgSlug.isEmpty()) orgSlug = profile_.database.trimmed();
    if (orgSlug.isEmpty() || projectSlug.isEmpty()) return;

    activeSentryOrg_ = orgSlug;
    activeSentryProject_ = projectSlug;
    activeSentryIssueId_.clear();
    sentryEvents_.clear();
    populateSentryEventsTable();
    subLoading_ = true;
    const quint64 gen = ++subRequestGen_;
    updateActionStates();
    setStatus(quesail::trText(QStringLiteral("正在加载 %1 Issue")).arg(projectSlug), QStringLiteral("muted"));
    const quesail::ConnectionProfile profileCopy = profile_;
    QPointer<ObsOpsWorkbenchPane> self(this);
    startObsWorker([self, profileCopy, orgSlug, projectSlug, gen]() {
        QString err;
        const auto issues = quesail::fetchSentryIssues(profileCopy, orgSlug, projectSlug, {}, &err);
        postToGui(self, [self, issues, err, gen]() {
            if (!self || gen != self->subRequestGen_) return;
            self->subLoading_ = false;
            if (!err.isEmpty()) {
                self->setStatus(quesail::trText(QStringLiteral("加载 Issue 失败：%1")).arg(err), QStringLiteral("error"));
                self->updateActionStates();
                return;
            }
            self->sentryIssues_ = issues;
            self->populateSentryIssuesTable();
            self->setStatus(quesail::trText(QStringLiteral("已加载 %1 条 Issue")).arg(int(issues.size())), QStringLiteral("success"));
            self->updateActionStates();
        });
    });
}

void ObsOpsWorkbenchPane::loadSentryEventsForSelectedIssue() {
    const QString issueId = rowDataId(secondaryTable_);
    if (issueId.isEmpty() || issueId == activeSentryIssueId_) return;
    activeSentryIssueId_ = issueId;
    const quesail::ConnectionProfile profileCopy = profile_;
    QPointer<ObsOpsWorkbenchPane> self(this);
    startObsWorker([self, profileCopy, issueId]() {
        QString err;
        const auto events = quesail::fetchSentryEvents(profileCopy, issueId, &err);
        postToGui(self, [self, issueId, events, err]() {
            if (!self || self->activeSentryIssueId_ != issueId || !err.isEmpty()) return;
            self->sentryEvents_ = events;
            self->populateSentryEventsTable();
        });
    });
}

void ObsOpsWorkbenchPane::populateSentryIssuesTable() {
    const QString needle = filterText();
    rebuildTable(secondaryTable_, [&](QTableWidget *t) {
        int row = 0;
        for (int i = 0; i < int(sentryIssues_.size()); ++i) {
            const auto &iss = sentryIssues_.at(i);
            if (!containsNeedle(needle, QStringList{iss.shortId, iss.title, iss.culprit, iss.level, iss.status})) continue;
            t->insertRow(row);
            auto *idItem = addTextCell(t, row, 0, iss.shortId.isEmpty() ? iss.id : iss.shortId);
            idItem->setData(kRoleRawJson, iss.rawJson);
            idItem->setData(kRoleId, iss.id);
            addTextCell(t, row, 1, iss.level);
            addTextCell(t, row, 2, iss.status);
            addTextCell(t, row, 3, iss.count, true);
            addTextCell(t, row, 4, QString::number(iss.userCount), true);
            addTextCell(t, row, 5, iss.title);
            ++row;
        }
    });
}

void ObsOpsWorkbenchPane::populateSentryEventsTable() {
    const QString needle = filterText();
    rebuildTable(tertiaryTable_, [&](QTableWidget *t) {
        int row = 0;
        for (int i = 0; i < int(sentryEvents_.size()); ++i) {
            const auto &ev = sentryEvents_.at(i);
            if (!containsNeedle(needle, QStringList{ev.eventId, ev.environment, ev.title, ev.message})) continue;
            t->insertRow(row);
            addTextCell(t, row, 0, ev.eventId.isEmpty() ? ev.id : ev.eventId)->setData(kRoleRawJson, ev.rawJson);
            addTextCell(t, row, 1, ev.environment);
            addTextCell(t, row, 2, ev.dateCreated);
            addTextCell(t, row, 3, ev.title);
            addTextCell(t, row, 4, ev.message);
            ++row;
        }
    });
}

void ObsOpsWorkbenchPane::showSentryDetail() {
    if (!detailEdit_ || !mainTabs_) return;
    if (mainTabs_->currentIndex() == 1) {
        detailEdit_->setPlainText(selectedItemRawJson(tertiaryTable_));
        return;
    }
    const QString issueJson = selectedItemRawJson(secondaryTable_);
    detailEdit_->setPlainText(!issueJson.isEmpty() ? issueJson : selectedItemRawJson(primaryTable_));
}

void ObsOpsWorkbenchPane::updateSelectedSentryIssueStatus(const QString &status) {
    const QString issueId = rowDataId(secondaryTable_);
    if (issueId.isEmpty()) return;
    subLoading_ = true;
    updateActionStates();
    setStatus(quesail::trText(QStringLiteral("正在更新 Issue 状态")), QStringLiteral("muted"));
    const quesail::ConnectionProfile profileCopy = profile_;
    QPointer<ObsOpsWorkbenchPane> self(this);
    startObsWorker([self, profileCopy, issueId, status]() {
        QString err;
        const bool ok = quesail::updateSentryIssueStatus(profileCopy, issueId, status, &err);
        postToGui(self, [self, issueId, status, ok, err]() {
            if (!self) return;
            self->subLoading_ = false;
            if (!ok) {
                self->setStatus(quesail::trText(QStringLiteral("更新 Issue 状态失败：%1")).arg(err), QStringLiteral("error"));
                self->updateActionStates();
                return;
            }
            for (int i = 0; i < int(self->sentryIssues_.size()); ++i) {
                if (self->sentryIssues_[i].id == issueId)
                    self->sentryIssues_[i].status = status;
            }
            self->populateSentryIssuesTable();
            self->setStatus(quesail::trText(QStringLiteral("已更新 Issue 状态为 %1")).arg(status), QStringLiteral("success"));
            self->updateActionStates();
        });
    });
}

void ObsOpsWorkbenchPane::refreshPyroscopeApps() {
    if (loading_) return;
    loading_ = true;
    const quint64 gen = ++requestGen_;
    updateActionStates();
    setStatus(quesail::trText(QStringLiteral("正在加载 Pyroscope 应用列表")), QStringLiteral("muted"));
    const quesail::ConnectionProfile profileCopy = profile_;
    QPointer<ObsOpsWorkbenchPane> self(this);
    startObsWorker([self, profileCopy, gen]() {
        QString err;
        const auto apps = quesail::fetchPyroscopeApps(profileCopy, &err);
        postToGui(self, [self, apps, err, gen]() {
            if (!self || gen != self->requestGen_) return;
            self->loading_ = false;
            if (!err.isEmpty()) {
                self->setStatus(quesail::trText(QStringLiteral("加载应用失败：%1")).arg(err), QStringLiteral("error"));
                self->updateActionStates();
                return;
            }
            self->pyroscopeApps_ = apps;
            self->populatePyroscopeAppsTable();
            self->setStatus(quesail::trText(QStringLiteral("已加载 %1 个应用")).arg(int(apps.size())), QStringLiteral("success"));
            self->updateActionStates();
        });
    });
}

void ObsOpsWorkbenchPane::populatePyroscopeAppsTable() {
    const QString needle = filterText();
    rebuildTable(primaryTable_, [&](QTableWidget *t) {
        int row = 0;
        for (int i = 0; i < int(pyroscopeApps_.size()); ++i) {
            const auto &app = pyroscopeApps_.at(i);
            if (!containsNeedle(needle, QStringList{app.name, app.spyName, app.units})) continue;
            t->insertRow(row);
            auto *nameItem = addTextCell(t, row, 0, app.name);
            nameItem->setData(kRoleRawJson, app.rawJson);
            nameItem->setData(kRoleId, app.name);
            addTextCell(t, row, 1, app.spyName);
            addTextCell(t, row, 2, app.units);
            ++row;
        }
    });
}

void ObsOpsWorkbenchPane::loadPyroscopeRenderForSelectedApp() {
    const QString appName = rowDataId(primaryTable_);
    if (appName.isEmpty()) return;
    activePyroscopeApp_ = appName;
    const QString fromRange = pyroRangeSelect_ ? pyroRangeSelect_->currentData().toString() : QStringLiteral("now-1h");
    subLoading_ = true;
    const quint64 gen = ++subRequestGen_;
    setStatus(quesail::trText(QStringLiteral("正在分析 %1 函数耗时")).arg(appName), QStringLiteral("muted"));
    const quesail::ConnectionProfile profileCopy = profile_;
    QPointer<ObsOpsWorkbenchPane> self(this);
    startObsWorker([self, profileCopy, appName, fromRange, gen]() {
        QString err;
        const auto result = quesail::fetchPyroscopeRender(profileCopy, appName, fromRange, QStringLiteral("now"), &err);
        postToGui(self, [self, result, err, gen]() {
            if (!self || gen != self->subRequestGen_) return;
            self->subLoading_ = false;
            if (!err.isEmpty()) {
                self->setStatus(quesail::trText(QStringLiteral("加载剖析数据失败：%1")).arg(err), QStringLiteral("error"));
                return;
            }
            self->pyroscopeRender_ = result;
            self->populatePyroscopeTopFunctionsTable();
            if (self->detailEdit_) self->detailEdit_->setPlainText(result.rawJson);
            self->setStatus(quesail::trText(QStringLiteral("已解析 %1 个 Top 函数（总采样 %2）"))
                                .arg(int(result.topFunctions.size())).arg(result.numTicks),
                            QStringLiteral("success"));
        });
    });
}

void ObsOpsWorkbenchPane::populatePyroscopeTopFunctionsTable() {
    const QString needle = filterText();
    rebuildTable(secondaryTable_, [&](QTableWidget *t) {
        int row = 0;
        for (int i = 0; i < int(pyroscopeRender_.topFunctions.size()); ++i) {
            const auto &fn = pyroscopeRender_.topFunctions.at(i);
            if (!needle.isEmpty() && !fn.functionName.contains(needle, Qt::CaseInsensitive)) continue;
            t->insertRow(row);
            addTextCell(t, row, 0, fn.functionName);
            addTextCell(t, row, 1, QString::number(fn.selfSamples), true);
            addTextCell(t, row, 2, QString::number(fn.totalSamples), true);
            addTextCell(t, row, 3, QString::number(fn.selfPercent, 'f', 2) + QLatin1Char('%'), true);
            addTextCell(t, row, 4, QString::number(fn.totalPercent, 'f', 2) + QLatin1Char('%'), true);
            ++row;
        }
    });
}

void ObsOpsWorkbenchPane::showPyroscopeDetail() {
    if (!detailEdit_) return;
    detailEdit_->setPlainText(!pyroscopeRender_.rawJson.isEmpty() ? pyroscopeRender_.rawJson
                                                                  : selectedItemRawJson(primaryTable_));
}

} // namespace quesail::ui
