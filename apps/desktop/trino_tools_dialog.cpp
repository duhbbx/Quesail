// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "dba_cluster_attach.hpp"
#include "trino_tools_dialog.hpp"

#include "quesail/i18n.hpp"
#include "select.hpp"
#include "theme_style.hpp"

#include <QAbstractItemView>
#include <QApplication>
#include <QClipboard>
#include <QFontDatabase>
#include <QFormLayout>
#include <QFrame>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QMetaObject>
#include <QScrollArea>
#include <QSplitter>
#include <QStackedWidget>
#include <QStyle>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QThread>
#include <QVBoxLayout>

#include <algorithm>
#include <stdexcept>
#include <utility>

namespace quesail::ui {
namespace {

QString formatBytes(qint64 bytes) {
    if (bytes <= 0)
        return QStringLiteral("0 B");
    const double kb = double(bytes) / 1024.0;
    if (kb < 1024.0)
        return QStringLiteral("%1 KB").arg(QString::number(kb, 'f', 1));
    const double mb = kb / 1024.0;
    if (mb < 1024.0)
        return QStringLiteral("%1 MB").arg(QString::number(mb, 'f', 2));
    return QStringLiteral("%1 GB").arg(QString::number(mb / 1024.0, 'f', 2));
}

QTableWidgetItem *makeTextItem(const QString &text, Qt::Alignment align = Qt::AlignLeft | Qt::AlignVCenter) {
    auto *item = new QTableWidgetItem(text);
    item->setTextAlignment(align);
    return item;
}

QLabel *makeSectionTitle(const QString &text, QWidget *parent, int deltaPx = 1) {
    auto *label = new QLabel(text, parent);
    applyRelativeFont(label, deltaPx, true);
    return label;
}

QVBoxLayout *makeCardLayout(QFrame *card, const QString &title = {}) {
    auto *layout = new QVBoxLayout(card);
    layout->setContentsMargins(16, 16, 16, 16);
    layout->setSpacing(12);
    if (!title.isEmpty())
        layout->addWidget(makeSectionTitle(title, card));
    return layout;
}

void setRowValues(QTableWidget *table, int row, const QStringList &values, const QVector<Qt::Alignment> &aligns = {}) {
    for (int c = 0; c < int(values.size()); ++c) {
        const Qt::Alignment align = (c < int(aligns.size())) ? aligns.at(c) : (Qt::AlignLeft | Qt::AlignVCenter);
        table->setItem(row, c, makeTextItem(values.at(c), align));
    }
}

QString numText(qint64 value) { return QString::number(value); }

QString connectionSubtitle(const ConnectionProfile &profile) {
    const QString host = profile.host.trimmed().isEmpty() ? QStringLiteral("127.0.0.1") : profile.host.trimmed();
    const QString db = profile.database.trimmed().isEmpty() ? QStringLiteral("default") : profile.database.trimmed();
    const QString name = profile.name.trimmed().isEmpty() ? host : profile.name.trimmed();
    const QString user = profile.user.trimmed();
    if (user.isEmpty())
        return QStringLiteral("%1  ·  %2:%3  ·  %4").arg(name, host).arg(profile.port).arg(db);
    return QStringLiteral("%1  ·  %2@%3:%4  ·  %5").arg(name, user, host).arg(profile.port).arg(db);
}

QString formatQueryResultSummary(const QueryResult &res) {
    if (res.cancelled)
        return trText(QStringLiteral("操作已取消"));
    if (!res.error.isEmpty())
        return trText(QStringLiteral("执行失败：%1")).arg(res.error);
    return trText(QStringLiteral("执行成功（影响行数：%1，返回行数：%2，耗时：%3 ms）"))
        .arg(res.affectedRows).arg(int(res.rows.size())).arg(res.elapsedMs);
}

QString formatTablePreview(const QueryResult &res) {
    QStringList lines;
    if (!res.columns.isEmpty())
        lines.append(res.columns.join(QStringLiteral(" | ")));
    const int maxPreviewRows = std::min(int(res.rows.size()), 80);
    for (int r = 0; r < maxPreviewRows; ++r) {
        const auto &row = res.rows.at(r);
        QStringList cells;
        cells.reserve(int(row.size()));
        for (int c = 0; c < int(row.size()); ++c)
            cells.append(row.at(c).toString());
        lines.append(cells.join(QStringLiteral(" | ")));
    }
    if (int(res.rows.size()) > maxPreviewRows) {
        lines.append(trText(QStringLiteral("已截断显示前 %1 行，共 %2 行")).arg(maxPreviewRows).arg(int(res.rows.size())));
    }
    return lines.join(QLatin1Char('\n'));
}

QString selectDataOrText(const Select *select) {
    if (!select)
        return {};
    const QVariant data = select->currentData();
    if (data.isValid() && !data.toString().isEmpty())
        return data.toString();
    return select->currentText().trimmed();
}

void setSelectByData(Select *select, const QString &value) {
    if (!select)
        return;
    const QString target = value.trimmed().toUpper();
    for (int i = 0; i < select->count(); ++i) {
        if (select->itemData(i).toString().toUpper() == target) {
            select->setCurrentIndex(i);
            return;
        }
    }
}

template <typename Fn>
void runGuarded(Fn &&fn, const std::function<void(const QString &)> &onError) {
    try {
        fn();
    } catch (const std::exception &e) {
        onError(QString::fromUtf8(e.what()));
    }
}

} // namespace

TrinoToolsDialog::TrinoToolsDialog(const ConnectionProfile &profile, QWidget *parent)
    : Dialog(parent), profile_(profile), engine_(resolveTrinoDbaEngine(profile.driver)) {
    setAttribute(Qt::WA_DeleteOnClose, true);
    setObjectName(QStringLiteral("trinoToolsDialog"));
    setWindowTitle(trText(QStringLiteral("%1 DBA 工具箱")).arg(formatTrinoDbaEngineLabel(engine_)));
    resize(1020, 700);
    setMinimumSize(860, 580);

    buildUi();
    applyTheme(this);
    bindThemeRefresh(this, [this] { refreshThemeStyles(); });
    refreshThemeStyles();
    setStatusMessage(trText(QStringLiteral("就绪")));
}

TrinoToolsDialog::~TrinoToolsDialog() {
    if (activeCancel_)
        activeCancel_->store(true);
}

void TrinoToolsDialog::buildUi() {
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(14, 14, 14, 12);
    root->setSpacing(10);
    root->addWidget(buildHeaderCard());

    auto *splitter = new QSplitter(Qt::Vertical, this);
    splitter->setChildrenCollapsible(false);

    auto *topPane = new QWidget(splitter);
    auto *topLayout = new QHBoxLayout(topPane);
    topLayout->setContentsMargins(0, 0, 0, 0);
    topLayout->setSpacing(10);

    sidebar_ = new CategoryList(topPane);
    sidebar_->setObjectName(QStringLiteral("trinoSidebar"));
    sidebar_->setFixedWidth(188);
    sidebar_->addItems(QStringList{
        trText(QStringLiteral("Worker 节点与内存池")),
        trText(QStringLiteral("活跃查询与查杀")),
        trText(QStringLiteral("Catalog 与连接器诊断")),
        trText(QStringLiteral("执行计划与统计维护"))
    });
    topLayout->addWidget(sidebar_);

    pages_ = new QStackedWidget(topPane);
    pages_->setObjectName(QStringLiteral("trinoPages"));
    pages_->addWidget(buildNodesPage());
    pages_->addWidget(buildQueriesPage());
    pages_->addWidget(buildCatalogsAndSessionPage());
    pages_->addWidget(buildExplainAndStatsPage());
    topLayout->addWidget(pages_, 1);
    attachClusterPagesToDbaDialog(sidebar_, pages_, profile_, [this](const QString &msg) { appendConsole(msg); });

    connect(sidebar_, &CategoryList::currentRowChanged, pages_, &QStackedWidget::setCurrentIndex);
    sidebar_->setCurrentRow(0);

    splitter->addWidget(topPane);
    splitter->addWidget(buildConsoleCard());
    splitter->setStretchFactor(0, 4);
    splitter->setStretchFactor(1, 1);
    splitter->setSizes(QList<int>{500, 140});

    root->addWidget(splitter, 1);
    root->addWidget(buildFooterBar());
}

QFrame *TrinoToolsDialog::makeCard(QWidget *parent) {
    auto *card = new QFrame(parent);
    styleCardPanel(card);
    cards_.append(card);
    return card;
}

QWidget *TrinoToolsDialog::wrapInScrollPage(QWidget *content) {
    auto *scroll = new QScrollArea(pages_);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    scroll->setWidget(content);
    return scroll;
}

QTableWidget *TrinoToolsDialog::makeStyledTable(const QStringList &headers,
                                                const QVector<int> &widths,
                                                const QString &objectName,
                                                QWidget *parent) {
    auto *table = new QTableWidget(0, int(headers.size()), parent);
    table->setObjectName(objectName);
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

QWidget *TrinoToolsDialog::buildHeaderCard() {
    auto *card = makeCard(this);
    auto *layout = new QHBoxLayout(card);
    layout->setContentsMargins(16, 12, 16, 12);
    layout->setSpacing(12);

    auto *iconLabel = new QLabel(card);
    iconLabel->setFixedSize(28, 28);
    iconLabel->setPixmap(databaseIcon(profile_.driver).pixmap(28, 28));
    layout->addWidget(iconLabel);

    auto *textCol = new QVBoxLayout();
    textCol->setContentsMargins(0, 0, 0, 0);
    textCol->setSpacing(2);

    const QString engineLabel = formatTrinoDbaEngineLabel(engine_);
    auto *title = new QLabel(trText(QStringLiteral("%1 DBA 工具箱")).arg(engineLabel), card);
    applyRelativeFont(title, 3, true);
    textCol->addWidget(title);

    auto *subtitle = new QLabel(connectionSubtitle(profile_), card);
    subtitle->setProperty("i18nSkip", true);
    subtitle->setProperty("muted", true);
    textCol->addWidget(subtitle);
    layout->addLayout(textCol, 1);

    engineBadge_ = makeBadgeLabel(engineLabel, QStringLiteral("default"), card);
    engineBadge_->setObjectName(QStringLiteral("trinoEngineBadge"));
    engineBadge_->setProperty("i18nSkip", true);
    layout->addWidget(engineBadge_);

    statusBadge_ = makeBadgeLabel(trText(QStringLiteral("就绪")), QStringLiteral("default"), card);
    statusBadge_->setObjectName(QStringLiteral("trinoStatusBadge"));
    layout->addWidget(statusBadge_);

    refreshStatusBtn_ = new PushButton(trText(QStringLiteral("刷新状态")), card);
    refreshStatusBtn_->setObjectName(QStringLiteral("trinoRefreshStatusBtn"));
    connect(refreshStatusBtn_, &PushButton::clicked, this, [this] { onRefreshStatus(); });
    layout->addWidget(refreshStatusBtn_);
    return card;
}

QWidget *TrinoToolsDialog::buildNodesPage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(0, 0, 4, 0);
    pageLayout->setSpacing(12);

    auto *nodesCard = makeCard(container);
    auto *nLayout = makeCardLayout(nodesCard);
    auto *nHeader = new QHBoxLayout();
    const QString nodeTitle = engine_ == TrinoDbaEngine::Dremio
                                  ? trText(QStringLiteral("集群节点状态 (sys.nodes)"))
                                  : trText(QStringLiteral("Worker 节点列表 (system.runtime.nodes)"));
    nHeader->addWidget(makeSectionTitle(nodeTitle, nodesCard));
    nHeader->addStretch(1);
    nHeader->addWidget(new QLabel(trText(QStringLiteral("上限")), nodesCard));
    nodesLimitSpin_ = new NumberInput(nodesCard);
    nodesLimitSpin_->setRange(1, 500);
    nodesLimitSpin_->setValue(200);
    nHeader->addWidget(nodesLimitSpin_);
    auto *previewNodesBtn = new PushButton(trText(QStringLiteral("预览 SQL")), nodesCard);
    previewNodesBtn->setObjectName(QStringLiteral("trinoPreviewNodesBtn"));
    connect(previewNodesBtn, &PushButton::clicked, this, [this] { previewNodesSql(); });
    nodesLoadBtn_ = new PushButton(trText(QStringLiteral("刷新节点")), nodesCard);
    nodesLoadBtn_->setProperty("primary", true);
    connect(nodesLoadBtn_, &PushButton::clicked, this, [this] { onLoadNodes(); });
    nHeader->addWidget(previewNodesBtn);
    nHeader->addWidget(nodesLoadBtn_);
    nLayout->addLayout(nHeader);

    nodesTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("节点 ID / 主机")), trText(QStringLiteral("地址 / URI")),
                    trText(QStringLiteral("角色")), trText(QStringLiteral("版本")),
                    trText(QStringLiteral("状态")), trText(QStringLiteral("直接内存上限")),
                    trText(QStringLiteral("核心数"))},
        QVector<int>{170, 200, 120, 90, 90, 120, 70}, QStringLiteral("trinoNodesTable"), nodesCard);
    nodesTable_->setMinimumHeight(180);
    nLayout->addWidget(nodesTable_);
    pageLayout->addWidget(nodesCard);

    auto *tasksCard = makeCard(container);
    auto *tLayout = makeCardLayout(tasksCard);
    auto *tHeader = new QHBoxLayout();
    const QString taskTitle = engine_ == TrinoDbaEngine::Dremio
                                  ? trText(QStringLiteral("直接内存池监控 (sys.memory)"))
                                  : trText(QStringLiteral("运行时任务与吞吐 (system.runtime.tasks)"));
    tHeader->addWidget(makeSectionTitle(taskTitle, tasksCard));
    tHeader->addStretch(1);
    if (engine_ != TrinoDbaEngine::Dremio) {
        tHeader->addWidget(new QLabel(trText(QStringLiteral("状态")), tasksCard));
        taskStateSelect_ = new Select(tasksCard);
        taskStateSelect_->addItem(trText(QStringLiteral("全部")), QStringLiteral("ALL"));
        const QStringList taskStates = QStringList{
            QStringLiteral("RUNNING"), QStringLiteral("PLANNED"), QStringLiteral("FINISHED"),
            QStringLiteral("FAILED"), QStringLiteral("CANCELED"), QStringLiteral("ABORTED")};
        for (int i = 0; i < int(taskStates.size()); ++i)
            taskStateSelect_->addItem(taskStates.at(i), taskStates.at(i));
        tHeader->addWidget(taskStateSelect_);
    }
    tHeader->addWidget(new QLabel(trText(QStringLiteral("上限")), tasksCard));
    tasksLimitSpin_ = new NumberInput(tasksCard);
    tasksLimitSpin_->setRange(1, 500);
    tasksLimitSpin_->setValue(100);
    tHeader->addWidget(tasksLimitSpin_);
    auto *previewTasksBtn = new PushButton(trText(QStringLiteral("预览 SQL")), tasksCard);
    previewTasksBtn->setObjectName(QStringLiteral("trinoPreviewTasksBtn"));
    connect(previewTasksBtn, &PushButton::clicked, this, [this] { previewTasksSql(); });
    tasksLoadBtn_ = new PushButton(trText(QStringLiteral("加载任务")), tasksCard);
    connect(tasksLoadBtn_, &PushButton::clicked, this, [this] { onLoadTasks(); });
    tHeader->addWidget(previewTasksBtn);
    tHeader->addWidget(tasksLoadBtn_);
    tLayout->addLayout(tHeader);

    tasksTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("节点")), trText(QStringLiteral("任务 / 池")),
                    trText(QStringLiteral("Stage")), trText(QStringLiteral("状态")),
                    QStringLiteral("Splits"), trText(QStringLiteral("运行/排队/完成")),
                    trText(QStringLiteral("输入行数")), trText(QStringLiteral("输入 / 当前内存")),
                    trText(QStringLiteral("输出 / 上限内存"))},
        QVector<int>{130, 140, 90, 80, 70, 110, 90, 120, 120}, QStringLiteral("trinoTasksTable"), tasksCard);
    tasksTable_->setMinimumHeight(200);
    tLayout->addWidget(tasksTable_);
    pageLayout->addWidget(tasksCard);
    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *TrinoToolsDialog::buildQueriesPage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(0, 0, 4, 0);
    pageLayout->setSpacing(12);

    auto *queryCard = makeCard(container);
    auto *qLayout = makeCardLayout(queryCard);
    auto *qHeader = new QHBoxLayout();
    const QString qTitle = engine_ == TrinoDbaEngine::Dremio
                               ? trText(QStringLiteral("活跃与历史查询 (sys.queries)"))
                               : trText(QStringLiteral("活跃查询列表 (system.runtime.queries)"));
    qHeader->addWidget(makeSectionTitle(qTitle, queryCard));
    qHeader->addStretch(1);
    auto *previewQueriesBtn = new PushButton(trText(QStringLiteral("预览 SQL")), queryCard);
    previewQueriesBtn->setObjectName(QStringLiteral("trinoPreviewQueriesBtn"));
    connect(previewQueriesBtn, &PushButton::clicked, this, [this] { previewQueriesSql(); });
    queriesLoadBtn_ = new PushButton(trText(QStringLiteral("刷新查询")), queryCard);
    queriesLoadBtn_->setProperty("primary", true);
    connect(queriesLoadBtn_, &PushButton::clicked, this, [this] { onLoadQueries(); });
    qHeader->addWidget(previewQueriesBtn);
    qHeader->addWidget(queriesLoadBtn_);
    qLayout->addLayout(qHeader);

    auto *filterRow = new QHBoxLayout();
    filterRow->addWidget(new QLabel(trText(QStringLiteral("状态")), queryCard));
    queryStateSelect_ = new Select(queryCard);
    queryStateSelect_->addItem(trText(QStringLiteral("全部")), QStringLiteral("ALL"));
    QStringList qStates = QStringList{
        QStringLiteral("RUNNING"), QStringLiteral("QUEUED"), QStringLiteral("PLANNING"),
        QStringLiteral("FINISHED"), QStringLiteral("FAILED"), QStringLiteral("CANCELED")};
    if (engine_ == TrinoDbaEngine::Dremio) {
        qStates.append(QStringLiteral("PENDING"));
        qStates.append(QStringLiteral("ENQUEUED"));
        qStates.append(QStringLiteral("COMPLETED"));
    }
    for (int i = 0; i < int(qStates.size()); ++i)
        queryStateSelect_->addItem(qStates.at(i), qStates.at(i));
    filterRow->addWidget(queryStateSelect_);
    filterRow->addWidget(new QLabel(trText(QStringLiteral("用户")), queryCard));
    queryUserInput_ = new TextInput(queryCard);
    queryUserInput_->setPlaceholderText(trText(QStringLiteral("可选，按用户名过滤")));
    filterRow->addWidget(queryUserInput_, 1);
    filterRow->addWidget(new QLabel(trText(QStringLiteral("上限")), queryCard));
    queryLimitSpin_ = new NumberInput(queryCard);
    queryLimitSpin_->setRange(1, 500);
    queryLimitSpin_->setValue(100);
    filterRow->addWidget(queryLimitSpin_);
    qLayout->addLayout(filterRow);

    queriesTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("查询 ID")), trText(QStringLiteral("状态")),
                    trText(QStringLiteral("用户")), trText(QStringLiteral("来源/类型")),
                    trText(QStringLiteral("资源组/队列")), trText(QStringLiteral("排队(ms)")),
                    trText(QStringLiteral("创建时间")), trText(QStringLiteral("内存")),
                    trText(QStringLiteral("SQL 摘要"))},
        QVector<int>{170, 90, 90, 100, 110, 80, 145, 90, 220}, QStringLiteral("trinoQueriesTable"), queryCard);
    queriesTable_->setMinimumHeight(230);
    connect(queriesTable_, &QTableWidget::currentCellChanged, this, [this](int row, int, int, int) {
        if (row >= 0 && row < int(queryEntries_.size()) && killQueryIdInput_)
            killQueryIdInput_->setText(queryEntries_.at(row).queryId);
    });
    qLayout->addWidget(queriesTable_);
    pageLayout->addWidget(queryCard);

    auto *killCard = makeCard(container);
    auto *kLayout = makeCardLayout(
        killCard, engine_ == TrinoDbaEngine::Dremio ? trText(QStringLiteral("取消 Dremio 作业 (CANCEL JOB)"))
                                                     : trText(QStringLiteral("安全查杀查询 (kill_query)")));
    auto *form = new QFormLayout();
    form->setHorizontalSpacing(12);
    form->setVerticalSpacing(8);
    killQueryIdInput_ = new TextInput(killCard);
    killQueryIdInput_->setObjectName(QStringLiteral("trinoKillQueryIdInput"));
    killQueryIdInput_->setPlaceholderText(QStringLiteral("20261224_040112_00001_abcde"));
    form->addRow(trText(QStringLiteral("查询 ID")), killQueryIdInput_);
    killReasonInput_ = new TextInput(killCard);
    killReasonInput_->setObjectName(QStringLiteral("trinoKillReasonInput"));
    killReasonInput_->setPlaceholderText(trText(QStringLiteral("可选，填写查杀原因")));
    form->addRow(trText(QStringLiteral("查杀原因")), killReasonInput_);
    kLayout->addLayout(form);

    auto *kActions = new QHBoxLayout();
    kActions->addStretch(1);
    auto *previewKillBtn = new PushButton(trText(QStringLiteral("预览查杀 SQL")), killCard);
    previewKillBtn->setObjectName(QStringLiteral("trinoPreviewKillQueryBtn"));
    connect(previewKillBtn, &PushButton::clicked, this, [this] { previewKillQuerySql(); });
    killQueryExecBtn_ = new PushButton(trText(QStringLiteral("执行查杀")), killCard);
    killQueryExecBtn_->setProperty("danger", true);
    connect(killQueryExecBtn_, &PushButton::clicked, this, [this] { onKillQuery(); });
    kActions->addWidget(previewKillBtn);
    kActions->addWidget(killQueryExecBtn_);
    kLayout->addLayout(kActions);
    pageLayout->addWidget(killCard);
    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *TrinoToolsDialog::buildCatalogsAndSessionPage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(0, 0, 4, 0);
    pageLayout->setSpacing(12);

    auto *catCard = makeCard(container);
    auto *cLayout = makeCardLayout(catCard);
    auto *cHeader = new QHBoxLayout();
    cHeader->addWidget(makeSectionTitle(trText(QStringLiteral("Catalog 与连接器诊断")), catCard));
    cHeader->addStretch(1);
    auto *previewShowCatBtn = new PushButton(trText(QStringLiteral("预览 SHOW")), catCard);
    previewShowCatBtn->setObjectName(QStringLiteral("trinoPreviewCatalogsBtn"));
    connect(previewShowCatBtn, &PushButton::clicked, this, [this] { previewShowCatalogsSql(); });
    showCatalogsLoadBtn_ = new PushButton(trText(QStringLiteral("列出 Catalog")), catCard);
    connect(showCatalogsLoadBtn_, &PushButton::clicked, this, [this] { onLoadShowCatalogs(); });
    auto *previewMetaBtn = new PushButton(trText(QStringLiteral("预览元数据")), catCard);
    previewMetaBtn->setObjectName(QStringLiteral("trinoPreviewCatalogMetaBtn"));
    connect(previewMetaBtn, &PushButton::clicked, this, [this] { previewCatalogMetadataSql(); });
    catalogMetaLoadBtn_ = new PushButton(trText(QStringLiteral("诊断连接器")), catCard);
    catalogMetaLoadBtn_->setProperty("primary", true);
    connect(catalogMetaLoadBtn_, &PushButton::clicked, this, [this] { onLoadCatalogMetadata(); });
    cHeader->addWidget(previewShowCatBtn);
    cHeader->addWidget(showCatalogsLoadBtn_);
    cHeader->addWidget(previewMetaBtn);
    cHeader->addWidget(catalogMetaLoadBtn_);
    cLayout->addLayout(cHeader);

    catalogsTable_ = makeStyledTable(
        QStringList{QStringLiteral("Catalog"), trText(QStringLiteral("连接器 ID")),
                    trText(QStringLiteral("连接器名称")), QStringLiteral("Schema"),
                    trText(QStringLiteral("所有者"))},
        QVector<int>{170, 170, 170, 160, 120}, QStringLiteral("trinoCatalogsTable"), catCard);
    catalogsTable_->setMinimumHeight(160);
    cLayout->addWidget(catalogsTable_);
    pageLayout->addWidget(catCard);

    auto *sessCard = makeCard(container);
    auto *sLayout = makeCardLayout(sessCard);
    auto *sHeader = new QHBoxLayout();
    sHeader->addWidget(makeSectionTitle(trText(QStringLiteral("会话参数 (SHOW / SET SESSION)")), sessCard));
    sHeader->addStretch(1);
    sessionFilterInput_ = new TextInput(sessCard);
    sessionFilterInput_->setPlaceholderText(trText(QStringLiteral("LIKE 过滤，例如 %memory%")));
    sessionFilterInput_->setMinimumWidth(180);
    sHeader->addWidget(sessionFilterInput_);
    auto *previewShowSessBtn = new PushButton(trText(QStringLiteral("预览 SQL")), sessCard);
    previewShowSessBtn->setObjectName(QStringLiteral("trinoPreviewShowSessionBtn"));
    connect(previewShowSessBtn, &PushButton::clicked, this, [this] { previewShowSessionSql(); });
    sessionLoadBtn_ = new PushButton(trText(QStringLiteral("刷新参数")), sessCard);
    connect(sessionLoadBtn_, &PushButton::clicked, this, [this] { onLoadSessionProps(); });
    sHeader->addWidget(previewShowSessBtn);
    sHeader->addWidget(sessionLoadBtn_);
    sLayout->addLayout(sHeader);

    sessionTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("参数名")), trText(QStringLiteral("当前值")),
                    trText(QStringLiteral("默认值")), trText(QStringLiteral("类型")),
                    trText(QStringLiteral("说明"))},
        QVector<int>{220, 120, 120, 90, 220}, QStringLiteral("trinoSessionTable"), sessCard);
    sessionTable_->setMinimumHeight(180);
    connect(sessionTable_, &QTableWidget::currentCellChanged, this, [this](int row, int, int, int) {
        if (row >= 0 && row < int(sessionEntries_.size())) {
            if (sessionKeyInput_) sessionKeyInput_->setText(sessionEntries_.at(row).name);
            if (sessionValueInput_) sessionValueInput_->setText(sessionEntries_.at(row).value);
        }
    });
    sLayout->addWidget(sessionTable_);

    auto *setForm = new QFormLayout();
    setForm->setHorizontalSpacing(12);
    setForm->setVerticalSpacing(8);
    sessionKeyInput_ = new TextInput(sessCard);
    sessionKeyInput_->setObjectName(QStringLiteral("trinoSessionKeyInput"));
    sessionKeyInput_->setPlaceholderText(QStringLiteral("query_max_memory / hive.insert_existing_partitions_behavior"));
    setForm->addRow(trText(QStringLiteral("参数名")), sessionKeyInput_);
    sessionValueInput_ = new TextInput(sessCard);
    sessionValueInput_->setObjectName(QStringLiteral("trinoSessionValueInput"));
    sessionValueInput_->setPlaceholderText(QStringLiteral("10GB / true / 1000"));
    setForm->addRow(trText(QStringLiteral("参数值")), sessionValueInput_);
    sLayout->addLayout(setForm);

    auto *setActions = new QHBoxLayout();
    setActions->addStretch(1);
    auto *previewSetSessBtn = new PushButton(trText(QStringLiteral("预览 SET SQL")), sessCard);
    previewSetSessBtn->setObjectName(QStringLiteral("trinoPreviewSetSessionBtn"));
    connect(previewSetSessBtn, &PushButton::clicked, this, [this] { previewSetSessionSql(); });
    sessionApplyBtn_ = new PushButton(trText(QStringLiteral("应用参数")), sessCard);
    sessionApplyBtn_->setProperty("primary", true);
    connect(sessionApplyBtn_, &PushButton::clicked, this, [this] { onApplySessionProp(); });
    setActions->addWidget(previewSetSessBtn);
    setActions->addWidget(sessionApplyBtn_);
    sLayout->addLayout(setActions);
    pageLayout->addWidget(sessCard);
    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *TrinoToolsDialog::buildExplainAndStatsPage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(0, 0, 4, 0);
    pageLayout->setSpacing(12);

    auto *explainCard = makeCard(container);
    auto *eLayout = makeCardLayout(explainCard, trText(QStringLiteral("分布式执行计划 (EXPLAIN)")));
    auto *eOpts = new QHBoxLayout();
    eOpts->addWidget(new QLabel(trText(QStringLiteral("计划类型")), explainCard));
    explainTypeSelect_ = new Select(explainCard);
    const QStringList expTypes = QStringList{
        QStringLiteral("DISTRIBUTED"), QStringLiteral("IO"),
        QStringLiteral("VALIDATE"), QStringLiteral("LOGICAL")};
    for (int i = 0; i < int(expTypes.size()); ++i)
        explainTypeSelect_->addItem(expTypes.at(i), expTypes.at(i));
    eOpts->addWidget(explainTypeSelect_);
    eOpts->addWidget(new QLabel(trText(QStringLiteral("输出格式")), explainCard));
    explainFormatSelect_ = new Select(explainCard);
    explainFormatSelect_->addItem(trText(QStringLiteral("默认")), QString{});
    const QStringList expFmts = QStringList{QStringLiteral("TEXT"), QStringLiteral("GRAPHVIZ"), QStringLiteral("JSON")};
    for (int i = 0; i < int(expFmts.size()); ++i)
        explainFormatSelect_->addItem(expFmts.at(i), expFmts.at(i));
    eOpts->addWidget(explainFormatSelect_);
    eOpts->addStretch(1);
    eLayout->addLayout(eOpts);

    explainSqlInput_ = new MultiLineInput(explainCard);
    explainSqlInput_->setObjectName(QStringLiteral("trinoExplainSqlInput"));
    explainSqlInput_->setPlaceholderText(QStringLiteral("SELECT * FROM catalog.schema.table LIMIT 100"));
    explainSqlInput_->setFixedHeight(88);
    explainSqlInput_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    eLayout->addWidget(explainSqlInput_);

    auto *eActions = new QHBoxLayout();
    eActions->addStretch(1);
    auto *previewExplainBtn = new PushButton(trText(QStringLiteral("预览 EXPLAIN SQL")), explainCard);
    previewExplainBtn->setObjectName(QStringLiteral("trinoPreviewExplainBtn"));
    connect(previewExplainBtn, &PushButton::clicked, this, [this] { previewExplainSql(); });
    explainRunBtn_ = new PushButton(trText(QStringLiteral("执行 EXPLAIN")), explainCard);
    explainRunBtn_->setProperty("primary", true);
    connect(explainRunBtn_, &PushButton::clicked, this, [this] { onRunExplain(); });
    eActions->addWidget(previewExplainBtn);
    eActions->addWidget(explainRunBtn_);
    eLayout->addLayout(eActions);
    pageLayout->addWidget(explainCard);

    auto *analyzeCard = makeCard(container);
    auto *aLayout = makeCardLayout(analyzeCard, trText(QStringLiteral("表统计信息收集 (ANALYZE)")));
    auto *aRow = new QHBoxLayout();
    aRow->addWidget(new QLabel(trText(QStringLiteral("目标表")), analyzeCard));
    analyzeTableInput_ = new TextInput(analyzeCard);
    analyzeTableInput_->setObjectName(QStringLiteral("trinoAnalyzeTableInput"));
    analyzeTableInput_->setPlaceholderText(QStringLiteral("catalog.schema.table"));
    aRow->addWidget(analyzeTableInput_, 1);
    auto *previewAnalyzeBtn = new PushButton(trText(QStringLiteral("预览 SQL")), analyzeCard);
    previewAnalyzeBtn->setObjectName(QStringLiteral("trinoPreviewAnalyzeBtn"));
    connect(previewAnalyzeBtn, &PushButton::clicked, this, [this] { previewAnalyzeTableSql(); });
    analyzeRunBtn_ = new PushButton(trText(QStringLiteral("执行 ANALYZE")), analyzeCard);
    connect(analyzeRunBtn_, &PushButton::clicked, this, [this] { onRunAnalyzeTable(); });
    aRow->addWidget(previewAnalyzeBtn);
    aRow->addWidget(analyzeRunBtn_);
    aLayout->addLayout(aRow);
    pageLayout->addWidget(analyzeCard);

    auto *refCard = makeCard(container);
    auto *rLayout = makeCardLayout(refCard);
    auto *rHeader = new QHBoxLayout();
    rHeader->addWidget(makeSectionTitle(trText(QStringLiteral("Dremio 反射加速维护 (sys.reflections)")), refCard));
    rHeader->addStretch(1);
    reflectionFilterInput_ = new TextInput(refCard);
    reflectionFilterInput_->setPlaceholderText(trText(QStringLiteral("按数据集名过滤")));
    rHeader->addWidget(reflectionFilterInput_);
    reflectionLimitSpin_ = new NumberInput(refCard);
    reflectionLimitSpin_->setRange(1, 500);
    reflectionLimitSpin_->setValue(200);
    rHeader->addWidget(reflectionLimitSpin_);
    auto *previewRefBtn = new PushButton(trText(QStringLiteral("预览 SQL")), refCard);
    previewRefBtn->setObjectName(QStringLiteral("trinoPreviewReflectionsBtn"));
    connect(previewRefBtn, &PushButton::clicked, this, [this] { previewReflectionsSql(); });
    reflectionsLoadBtn_ = new PushButton(trText(QStringLiteral("加载反射")), refCard);
    connect(reflectionsLoadBtn_, &PushButton::clicked, this, [this] { onLoadReflections(); });
    rHeader->addWidget(previewRefBtn);
    rHeader->addWidget(reflectionsLoadBtn_);
    rLayout->addLayout(rHeader);

    reflectionsTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("反射 ID")), trText(QStringLiteral("名称")),
                    trText(QStringLiteral("数据集")), trText(QStringLiteral("类型")),
                    trText(QStringLiteral("状态")), trText(QStringLiteral("失败次数")),
                    trText(QStringLiteral("占用大小")), trText(QStringLiteral("最近成功刷新"))},
        QVector<int>{130, 130, 170, 80, 90, 75, 95, 145}, QStringLiteral("trinoReflectionsTable"), refCard);
    reflectionsTable_->setMinimumHeight(150);
    connect(reflectionsTable_, &QTableWidget::currentCellChanged, this, [this](int row, int, int, int) {
        if (row >= 0 && row < int(reflectionEntries_.size()) && refreshReflectionTableInput_)
            refreshReflectionTableInput_->setText(reflectionEntries_.at(row).datasetName);
    });
    rLayout->addWidget(reflectionsTable_);

    auto *refreshRow = new QHBoxLayout();
    refreshRow->addWidget(new QLabel(trText(QStringLiteral("PDS 表")), refCard));
    refreshReflectionTableInput_ = new TextInput(refCard);
    refreshReflectionTableInput_->setObjectName(QStringLiteral("trinoRefreshReflectionTableInput"));
    refreshReflectionTableInput_->setPlaceholderText(QStringLiteral("source.schema.table"));
    refreshRow->addWidget(refreshReflectionTableInput_, 1);
    auto *previewRefreshRefBtn = new PushButton(trText(QStringLiteral("预览刷新 SQL")), refCard);
    previewRefreshRefBtn->setObjectName(QStringLiteral("trinoPreviewRefreshReflectionsBtn"));
    connect(previewRefreshRefBtn, &PushButton::clicked, this, [this] { previewRefreshReflectionsSql(); });
    refreshReflectionsBtn_ = new PushButton(trText(QStringLiteral("刷新反射")), refCard);
    connect(refreshReflectionsBtn_, &PushButton::clicked, this, [this] { onRefreshReflections(); });
    refreshRow->addWidget(previewRefreshRefBtn);
    refreshRow->addWidget(refreshReflectionsBtn_);
    rLayout->addLayout(refreshRow);
    pageLayout->addWidget(refCard);
    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *TrinoToolsDialog::buildConsoleCard() {
    auto *card = makeCard(this);
    auto *layout = new QVBoxLayout(card);
    layout->setContentsMargins(14, 10, 14, 10);
    layout->setSpacing(6);

    auto *header = new QHBoxLayout();
    auto *title = new QLabel(trText(QStringLiteral("执行日志与 SQL 预览")), card);
    applyRelativeFont(title, 0, true);
    header->addWidget(title);
    header->addStretch(1);
    auto *copyBtn = new PushButton(trText(QStringLiteral("复制")), card);
    connect(copyBtn, &PushButton::clicked, this, [this] {
        if (auto *cb = QApplication::clipboard())
            cb->setText(consoleOutput_->toPlainText());
        setStatusMessage(trText(QStringLiteral("已复制到剪贴板")));
    });
    auto *clearBtn = new PushButton(trText(QStringLiteral("清空")), card);
    connect(clearBtn, &PushButton::clicked, this, [this] { consoleOutput_->clear(); });
    header->addWidget(copyBtn);
    header->addWidget(clearBtn);
    layout->addLayout(header);

    consoleOutput_ = new MultiLineInput(card);
    consoleOutput_->setObjectName(QStringLiteral("trinoConsole"));
    consoleOutput_->setReadOnly(true);
    consoleOutput_->setProperty("i18nSkip", true);
    consoleOutput_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    layout->addWidget(consoleOutput_, 1);
    return card;
}

QWidget *TrinoToolsDialog::buildFooterBar() {
    auto *bar = new QWidget(this);
    auto *layout = new QHBoxLayout(bar);
    layout->setContentsMargins(2, 0, 2, 0);
    layout->setSpacing(8);
    footerStatus_ = new SingleLineStatusLabel(bar);
    footerStatus_->setObjectName(QStringLiteral("trinoStatusLabel"));
    footerStatus_->setProperty("i18nSkip", true);
    layout->addWidget(footerStatus_, 1);
    cancelBtn_ = new PushButton(trText(QStringLiteral("取消任务")), bar);
    cancelBtn_->setEnabled(false);
    connect(cancelBtn_, &PushButton::clicked, this, [this] { cancelActiveTask(); });
    layout->addWidget(cancelBtn_);
    closeBtn_ = new PushButton(trText(QStringLiteral("关闭")), bar);
    connect(closeBtn_, &PushButton::clicked, this, &QDialog::close);
    layout->addWidget(closeBtn_);
    return bar;
}

void TrinoToolsDialog::refreshThemeStyles() {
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
    QLabel *const badges[] = {engineBadge_, statusBadge_};
    for (QLabel *badge : badges) {
        if (!badge)
            continue;
        if (auto *st = badge->style()) {
            st->unpolish(badge);
            st->polish(badge);
        }
        badge->update();
    }
}

void TrinoToolsDialog::switchToPage(int index) {
    if (sidebar_ && pages_ && index >= 0 && index < pages_->count()) {
        sidebar_->setCurrentRow(index);
        pages_->setCurrentIndex(index);
    }
}

int TrinoToolsDialog::currentPageIndex() const { return pages_ ? pages_->currentIndex() : -1; }
QString TrinoToolsDialog::consoleText() const { return consoleOutput_ ? consoleOutput_->toPlainText() : QString{}; }

void TrinoToolsDialog::setKillQueryFormValues(const QString &queryId, const QString &reason) {
    if (killQueryIdInput_) killQueryIdInput_->setText(queryId);
    if (killReasonInput_) killReasonInput_->setText(reason);
}

void TrinoToolsDialog::setSessionFormValues(const QString &key, const QString &value) {
    if (sessionKeyInput_) sessionKeyInput_->setText(key);
    if (sessionValueInput_) sessionValueInput_->setText(value);
}

void TrinoToolsDialog::setExplainFormValues(const QString &sql, const QString &explainType, const QString &format) {
    if (explainSqlInput_) explainSqlInput_->setPlainText(sql);
    setSelectByData(explainTypeSelect_, explainType);
    setSelectByData(explainFormatSelect_, format);
}

void TrinoToolsDialog::setAnalyzeTableValue(const QString &tableRef) {
    if (analyzeTableInput_) analyzeTableInput_->setText(tableRef);
}

void TrinoToolsDialog::setRefreshReflectionTableValue(const QString &tableRef) {
    if (refreshReflectionTableInput_) refreshReflectionTableInput_->setText(tableRef);
}

void TrinoToolsDialog::appendConsole(const QString &text) {
    if (!consoleOutput_)
        return;
    if (!consoleOutput_->toPlainText().isEmpty())
        consoleOutput_->appendPlainText(QString{});
    consoleOutput_->appendPlainText(text);
}

void TrinoToolsDialog::setStatusMessage(const QString &text, const QString &tone) {
    if (footerStatus_) {
        footerStatus_->setText(text);
        setStatusLabelTone(footerStatus_, tone);
    }
}

void TrinoToolsDialog::setHeaderBadge(const QString &text, const QString &kind) {
    if (!statusBadge_)
        return;
    statusBadge_->setText(text);
    statusBadge_->setProperty("badgeKind", kind);
    if (auto *st = statusBadge_->style()) {
        st->unpolish(statusBadge_);
        st->polish(statusBadge_);
    }
}

void TrinoToolsDialog::setBusy(bool busy, const QString &message) {
    busy_ = busy;
    if (cancelBtn_)
        cancelBtn_->setEnabled(busy);
    PushButton *const actionButtons[] = {
        refreshStatusBtn_, nodesLoadBtn_, tasksLoadBtn_, queriesLoadBtn_, killQueryExecBtn_,
        showCatalogsLoadBtn_, catalogMetaLoadBtn_, sessionLoadBtn_, sessionApplyBtn_,
        explainRunBtn_, analyzeRunBtn_, reflectionsLoadBtn_, refreshReflectionsBtn_};
    for (PushButton *btn : actionButtons) {
        if (btn)
            btn->setEnabled(!busy);
    }
    if (busy) {
        setHeaderBadge(trText(QStringLiteral("执行中")), QStringLiteral("warning"));
        if (!message.isEmpty())
            setStatusMessage(message);
    }
}

void TrinoToolsDialog::cancelActiveTask() {
    if (activeCancel_) {
        activeCancel_->store(true);
        setStatusMessage(trText(QStringLiteral("正在取消任务")), QStringLiteral("warning"));
    }
}

void TrinoToolsDialog::startWorker(const QString &taskLabel,
                                   std::function<void(const Cancellation &, QPointer<TrinoToolsDialog>)> task) {
    if (busy_) {
        setStatusMessage(trText(QStringLiteral("已有后台任务正在运行")), QStringLiteral("warning"));
        return;
    }
    activeCancel_ = cancellation();
    const Cancellation cancel = activeCancel_;
    QPointer<TrinoToolsDialog> self(this);
    setBusy(true, taskLabel);

    QThread *thread = QThread::create([cancel, self, task = std::move(task)] {
        try {
            task(cancel, self);
        } catch (const std::exception &e) {
            const QString err = QString::fromUtf8(e.what());
            if (!self.isNull()) {
                QMetaObject::invokeMethod(self.data(), [self, err] {
                    if (self.isNull())
                        return;
                    self->appendConsole(trText(QStringLiteral("任务异常：%1")).arg(err));
                    self->setHeaderBadge(trText(QStringLiteral("失败")), QStringLiteral("danger"));
                    self->setStatusMessage(err, QStringLiteral("danger"));
                    self->setBusy(false);
                }, Qt::QueuedConnection);
            }
        } catch (...) {
            if (!self.isNull()) {
                QMetaObject::invokeMethod(self.data(), [self] {
                    if (self.isNull())
                        return;
                    const QString err = trText(QStringLiteral("任务执行发生未知异常"));
                    self->appendConsole(err);
                    self->setHeaderBadge(trText(QStringLiteral("失败")), QStringLiteral("danger"));
                    self->setStatusMessage(err, QStringLiteral("danger"));
                    self->setBusy(false);
                }, Qt::QueuedConnection);
            }
        }
    });
    activeThread_ = thread;
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->start();
}

void TrinoToolsDialog::finishWorkerWithError(const QString &error) {
    appendConsole(error);
    setHeaderBadge(trText(QStringLiteral("失败")), QStringLiteral("danger"));
    setStatusMessage(error, QStringLiteral("danger"));
    setBusy(false);
}

void TrinoToolsDialog::runSqlAction(const QString &taskLabel, const QString &sql, const QString &okBadge) {
    appendConsole(sql);
    const ConnectionProfile prof = profile_;
    startWorker(taskLabel, [prof, sql, okBadge](const Cancellation &cancel, QPointer<TrinoToolsDialog> self) {
        const QueryResult res = executeTrinoDbaSql(prof, sql, cancel);
        if (self.isNull())
            return;
        QMetaObject::invokeMethod(self.data(), [self, res, okBadge] {
            if (self.isNull())
                return;
            const QString summary = formatQueryResultSummary(res);
            self->appendConsole(summary);
            if (res.cancelled) {
                self->setHeaderBadge(trText(QStringLiteral("已取消")), QStringLiteral("default"));
                self->setStatusMessage(summary);
            } else if (!res.error.isEmpty()) {
                self->setHeaderBadge(trText(QStringLiteral("失败")), QStringLiteral("danger"));
                self->setStatusMessage(summary, QStringLiteral("danger"));
            } else {
                self->setHeaderBadge(okBadge, QStringLiteral("success"));
                self->setStatusMessage(summary);
            }
            self->setBusy(false);
        }, Qt::QueuedConnection);
    });
}

void TrinoToolsDialog::runFetchSql(const QString &taskLabel,
                                   const QString &sqlComment,
                                   const QString &sql,
                                   int maxRows,
                                   std::function<void(const QueryResult &)> onSuccess) {
    appendConsole(QStringLiteral("-- %1\n%2").arg(sqlComment, sql));
    const ConnectionProfile prof = profile_;
    const QueryLimits limits{std::max(1, std::min(maxRows, 500)), 4 * 1024 * 1024, 32768};
    startWorker(taskLabel, [prof, sql, limits, onSuccess = std::move(onSuccess)](
                               const Cancellation &cancel, QPointer<TrinoToolsDialog> self) mutable {
        const QueryResult res = executeTrinoDbaSql(prof, sql, cancel, limits);
        if (self.isNull())
            return;
        QMetaObject::invokeMethod(self.data(), [self, res, onSuccess = std::move(onSuccess)]() mutable {
            if (self.isNull())
                return;
            if (res.cancelled) {
                const QString msg = trText(QStringLiteral("操作已取消"));
                self->appendConsole(msg);
                self->setHeaderBadge(trText(QStringLiteral("已取消")), QStringLiteral("default"));
                self->setStatusMessage(msg);
            } else if (!res.error.isEmpty()) {
                self->finishWorkerWithError(res.error);
                return;
            } else if (onSuccess) {
                onSuccess(res);
            }
            self->setBusy(false);
        }, Qt::QueuedConnection);
    });
}

void TrinoToolsDialog::previewSqlText(const QString &comment, const QString &sql, const QString &statusMsg) {
    appendConsole(QStringLiteral("-- %1\n%2").arg(comment, sql));
    setStatusMessage(statusMsg);
}

void TrinoToolsDialog::previewNodesSql() {
    previewSqlText(QStringLiteral("Cluster Nodes"),
                   buildTrinoDbaNodesSql(engine_, nodesLimitSpin_ ? nodesLimitSpin_->value() : 200),
                   trText(QStringLiteral("已生成节点状态查询 SQL 预览")));
}

void TrinoToolsDialog::previewTasksSql() {
    runGuarded([this] {
        previewSqlText(QStringLiteral("Runtime Tasks / Memory Pool"),
                       buildTrinoDbaTasksSql(engine_, selectDataOrText(taskStateSelect_), tasksLimitSpin_ ? tasksLimitSpin_->value() : 100),
                       trText(QStringLiteral("已生成任务与内存池 SQL 预览")));
    }, [this](const QString &msg) {
        appendConsole(trText(QStringLiteral("参数校验失败：%1")).arg(msg));
        setStatusMessage(msg, QStringLiteral("danger"));
    });
}

void TrinoToolsDialog::previewQueriesSql() {
    runGuarded([this] {
        previewSqlText(QStringLiteral("Active Queries"),
                       buildTrinoDbaQueriesSql(engine_, selectDataOrText(queryStateSelect_),
                                               queryUserInput_ ? queryUserInput_->text() : QString{},
                                               queryLimitSpin_ ? queryLimitSpin_->value() : 100),
                       trText(QStringLiteral("已生成活跃查询 SQL 预览")));
    }, [this](const QString &msg) {
        appendConsole(trText(QStringLiteral("参数校验失败：%1")).arg(msg));
        setStatusMessage(msg, QStringLiteral("danger"));
    });
}

void TrinoToolsDialog::previewKillQuerySql() {
    runGuarded([this] {
        previewSqlText(QStringLiteral("Kill Query"),
                       buildTrinoDbaKillQuerySql(killQueryIdInput_ ? killQueryIdInput_->text() : QString{},
                                                 killReasonInput_ ? killReasonInput_->text() : QString{}, engine_),
                       trText(QStringLiteral("已生成查杀查询 SQL 预览")));
    }, [this](const QString &msg) {
        appendConsole(trText(QStringLiteral("参数校验失败：%1")).arg(msg));
        setStatusMessage(msg, QStringLiteral("danger"));
    });
}

void TrinoToolsDialog::previewShowCatalogsSql() {
    previewSqlText(QStringLiteral("Show Catalogs"), buildTrinoDbaShowCatalogsSql(engine_),
                   trText(QStringLiteral("已生成 Catalog 列表 SQL 预览")));
}

void TrinoToolsDialog::previewCatalogMetadataSql() {
    previewSqlText(QStringLiteral("Catalog Metadata"), buildTrinoDbaCatalogMetadataSql(engine_, 200),
                   trText(QStringLiteral("已生成连接器元数据 SQL 预览")));
}

void TrinoToolsDialog::previewShowSessionSql() {
    runGuarded([this] {
        previewSqlText(QStringLiteral("Show Session"),
                       buildTrinoDbaShowSessionSql(sessionFilterInput_ ? sessionFilterInput_->text() : QString{}),
                       trText(QStringLiteral("已生成会话参数查询 SQL 预览")));
    }, [this](const QString &msg) {
        appendConsole(trText(QStringLiteral("参数校验失败：%1")).arg(msg));
        setStatusMessage(msg, QStringLiteral("danger"));
    });
}

void TrinoToolsDialog::previewSetSessionSql() {
    runGuarded([this] {
        previewSqlText(QStringLiteral("Set Session"),
                       buildTrinoDbaSetSessionSql(sessionKeyInput_ ? sessionKeyInput_->text() : QString{},
                                                  sessionValueInput_ ? sessionValueInput_->text() : QString{}),
                       trText(QStringLiteral("已生成 SET SESSION SQL 预览")));
    }, [this](const QString &msg) {
        appendConsole(trText(QStringLiteral("参数校验失败：%1")).arg(msg));
        setStatusMessage(msg, QStringLiteral("danger"));
    });
}

void TrinoToolsDialog::previewExplainSql() {
    runGuarded([this] {
        previewSqlText(QStringLiteral("EXPLAIN Plan"),
                       buildTrinoDbaExplainSql(explainSqlInput_ ? explainSqlInput_->toPlainText() : QString{},
                                               selectDataOrText(explainTypeSelect_),
                                               selectDataOrText(explainFormatSelect_)),
                       trText(QStringLiteral("已生成 EXPLAIN SQL 预览")));
    }, [this](const QString &msg) {
        appendConsole(trText(QStringLiteral("参数校验失败：%1")).arg(msg));
        setStatusMessage(msg, QStringLiteral("danger"));
    });
}

void TrinoToolsDialog::previewAnalyzeTableSql() {
    runGuarded([this] {
        previewSqlText(QStringLiteral("ANALYZE Table"),
                       buildTrinoDbaAnalyzeTableSql(analyzeTableInput_ ? analyzeTableInput_->text() : QString{}),
                       trText(QStringLiteral("已生成 ANALYZE SQL 预览")));
    }, [this](const QString &msg) {
        appendConsole(trText(QStringLiteral("参数校验失败：%1")).arg(msg));
        setStatusMessage(msg, QStringLiteral("danger"));
    });
}

void TrinoToolsDialog::previewReflectionsSql() {
    runGuarded([this] {
        previewSqlText(QStringLiteral("Dremio Reflections"),
                       buildTrinoDbaReflectionsSql(reflectionFilterInput_ ? reflectionFilterInput_->text() : QString{},
                                                   reflectionLimitSpin_ ? reflectionLimitSpin_->value() : 200),
                       trText(QStringLiteral("已生成反射查询 SQL 预览")));
    }, [this](const QString &msg) {
        appendConsole(trText(QStringLiteral("参数校验失败：%1")).arg(msg));
        setStatusMessage(msg, QStringLiteral("danger"));
    });
}

void TrinoToolsDialog::previewRefreshReflectionsSql() {
    runGuarded([this] {
        previewSqlText(QStringLiteral("Refresh Reflections"),
                       buildTrinoDbaRefreshReflectionsSql(refreshReflectionTableInput_ ? refreshReflectionTableInput_->text() : QString{}),
                       trText(QStringLiteral("已生成刷新反射 SQL 预览")));
    }, [this](const QString &msg) {
        appendConsole(trText(QStringLiteral("参数校验失败：%1")).arg(msg));
        setStatusMessage(msg, QStringLiteral("danger"));
    });
}

void TrinoToolsDialog::onRefreshStatus() { onLoadNodes(); }

void TrinoToolsDialog::onLoadNodes() {
    const int limit = nodesLimitSpin_ ? nodesLimitSpin_->value() : 200;
    runFetchSql(trText(QStringLiteral("正在读取集群节点状态")), QStringLiteral("Cluster Nodes"),
                buildTrinoDbaNodesSql(engine_, limit), std::max(200, limit),
                [this](const QueryResult &res) {
                    const auto nodes = parseTrinoDbaNodes(res);
                    populateNodesTable(nodes);
                    setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                    setStatusMessage(trText(QStringLiteral("已加载 %1 个节点")).arg(int(nodes.size())));
                });
}

void TrinoToolsDialog::onLoadTasks() {
    runGuarded([this] {
        const int limit = tasksLimitSpin_ ? tasksLimitSpin_->value() : 100;
        const QString sql = buildTrinoDbaTasksSql(engine_, selectDataOrText(taskStateSelect_), limit);
        runFetchSql(trText(QStringLiteral("正在读取任务与内存池状态")), QStringLiteral("Runtime Tasks / Memory Pool"),
                    sql, std::max(200, limit), [this](const QueryResult &res) {
                        const auto tasks = parseTrinoDbaTasks(res);
                        populateTasksTable(tasks);
                        setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                        setStatusMessage(trText(QStringLiteral("已加载 %1 条任务/内存池记录")).arg(int(tasks.size())));
                    });
    }, [this](const QString &msg) { setStatusMessage(msg, QStringLiteral("danger")); });
}

void TrinoToolsDialog::onLoadQueries() {
    runGuarded([this] {
        const int limit = queryLimitSpin_ ? queryLimitSpin_->value() : 100;
        const QString sql = buildTrinoDbaQueriesSql(engine_, selectDataOrText(queryStateSelect_),
                                                    queryUserInput_ ? queryUserInput_->text() : QString{}, limit);
        runFetchSql(trText(QStringLiteral("正在读取活跃查询")), QStringLiteral("Active Queries"),
                    sql, std::max(200, limit), [this](const QueryResult &res) {
                        queryEntries_ = parseTrinoDbaQueries(res);
                        populateQueriesTable(queryEntries_);
                        setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                        setStatusMessage(trText(QStringLiteral("已加载 %1 条查询记录")).arg(int(queryEntries_.size())));
                    });
    }, [this](const QString &msg) { setStatusMessage(msg, QStringLiteral("danger")); });
}

void TrinoToolsDialog::onKillQuery() {
    runGuarded([this] {
        const QString sql = buildTrinoDbaKillQuerySql(killQueryIdInput_ ? killQueryIdInput_->text() : QString{},
                                                      killReasonInput_ ? killReasonInput_->text() : QString{}, engine_);
        runSqlAction(trText(QStringLiteral("正在查杀查询")), sql, trText(QStringLiteral("完成")));
    }, [this](const QString &msg) { setStatusMessage(msg, QStringLiteral("danger")); });
}

void TrinoToolsDialog::onLoadShowCatalogs() {
    runFetchSql(trText(QStringLiteral("正在列出 Catalog")), QStringLiteral("Show Catalogs"),
                buildTrinoDbaShowCatalogsSql(engine_), 200, [this](const QueryResult &res) {
                    const auto catalogs = parseTrinoDbaCatalogs(res);
                    populateCatalogsTable(catalogs);
                    setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                    setStatusMessage(trText(QStringLiteral("已加载 %1 个 Catalog/Schema")).arg(int(catalogs.size())));
                });
}

void TrinoToolsDialog::onLoadCatalogMetadata() {
    runFetchSql(trText(QStringLiteral("正在诊断连接器元数据")), QStringLiteral("Catalog Metadata"),
                buildTrinoDbaCatalogMetadataSql(engine_, 200), 200, [this](const QueryResult &res) {
                    const auto catalogs = parseTrinoDbaCatalogs(res);
                    populateCatalogsTable(catalogs);
                    setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                    setStatusMessage(trText(QStringLiteral("已加载 %1 条连接器记录")).arg(int(catalogs.size())));
                });
}

void TrinoToolsDialog::onLoadSessionProps() {
    runGuarded([this] {
        const QString sql = buildTrinoDbaShowSessionSql(sessionFilterInput_ ? sessionFilterInput_->text() : QString{});
        runFetchSql(trText(QStringLiteral("正在读取会话参数")), QStringLiteral("Show Session"),
                    sql, 500, [this](const QueryResult &res) {
                        sessionEntries_ = parseTrinoDbaSessionProps(res);
                        populateSessionTable(sessionEntries_);
                        setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                        setStatusMessage(trText(QStringLiteral("已加载 %1 项会话参数")).arg(int(sessionEntries_.size())));
                    });
    }, [this](const QString &msg) { setStatusMessage(msg, QStringLiteral("danger")); });
}

void TrinoToolsDialog::onApplySessionProp() {
    runGuarded([this] {
        const QString sql = buildTrinoDbaSetSessionSql(sessionKeyInput_ ? sessionKeyInput_->text() : QString{},
                                                       sessionValueInput_ ? sessionValueInput_->text() : QString{});
        runSqlAction(trText(QStringLiteral("正在应用会话参数")), sql, trText(QStringLiteral("完成")));
    }, [this](const QString &msg) { setStatusMessage(msg, QStringLiteral("danger")); });
}

void TrinoToolsDialog::onRunExplain() {
    runGuarded([this] {
        const QString sql = buildTrinoDbaExplainSql(explainSqlInput_ ? explainSqlInput_->toPlainText() : QString{},
                                                    selectDataOrText(explainTypeSelect_),
                                                    selectDataOrText(explainFormatSelect_));
        runFetchSql(trText(QStringLiteral("正在生成执行计划")), QStringLiteral("EXPLAIN Plan"),
                    sql, 200, [this](const QueryResult &res) {
                        appendConsole(formatTablePreview(res));
                        setHeaderBadge(trText(QStringLiteral("完成")), QStringLiteral("success"));
                        setStatusMessage(formatQueryResultSummary(res));
                    });
    }, [this](const QString &msg) { setStatusMessage(msg, QStringLiteral("danger")); });
}

void TrinoToolsDialog::onRunAnalyzeTable() {
    runGuarded([this] {
        runSqlAction(trText(QStringLiteral("正在收集表统计信息")),
                     buildTrinoDbaAnalyzeTableSql(analyzeTableInput_ ? analyzeTableInput_->text() : QString{}),
                     trText(QStringLiteral("完成")));
    }, [this](const QString &msg) { setStatusMessage(msg, QStringLiteral("danger")); });
}

void TrinoToolsDialog::onLoadReflections() {
    runGuarded([this] {
        const int limit = reflectionLimitSpin_ ? reflectionLimitSpin_->value() : 200;
        const QString sql = buildTrinoDbaReflectionsSql(reflectionFilterInput_ ? reflectionFilterInput_->text() : QString{}, limit);
        runFetchSql(trText(QStringLiteral("正在读取 Dremio 反射状态")), QStringLiteral("Dremio Reflections"),
                    sql, std::max(200, limit), [this](const QueryResult &res) {
                        reflectionEntries_ = parseTrinoDbaReflections(res);
                        populateReflectionsTable(reflectionEntries_);
                        setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                        setStatusMessage(trText(QStringLiteral("已加载 %1 条反射记录")).arg(int(reflectionEntries_.size())));
                    });
    }, [this](const QString &msg) { setStatusMessage(msg, QStringLiteral("danger")); });
}

void TrinoToolsDialog::onRefreshReflections() {
    runGuarded([this] {
        runSqlAction(trText(QStringLiteral("正在触发反射刷新")),
                     buildTrinoDbaRefreshReflectionsSql(refreshReflectionTableInput_ ? refreshReflectionTableInput_->text() : QString{}),
                     trText(QStringLiteral("完成")));
    }, [this](const QString &msg) { setStatusMessage(msg, QStringLiteral("danger")); });
}

void TrinoToolsDialog::populateNodesTable(const QVector<TrinoDbaNodeInfo> &nodes) {
    nodesTable_->setRowCount(int(nodes.size()));
    const Qt::Alignment lA = Qt::AlignLeft | Qt::AlignVCenter;
    const Qt::Alignment rA = Qt::AlignRight | Qt::AlignVCenter;
    const QVector<Qt::Alignment> aligns{lA, lA, Qt::AlignCenter, lA, Qt::AlignCenter, rA, rA};
    for (int r = 0; r < int(nodes.size()); ++r) {
        const auto &n = nodes.at(r);
        setRowValues(nodesTable_, r, QStringList{
            n.nodeId, n.httpUri, n.role, n.nodeVersion, n.state,
            n.maxDirectMemory > 0 ? formatBytes(n.maxDirectMemory) : QStringLiteral("-"),
            n.availableCores > 0 ? numText(n.availableCores) : QStringLiteral("-")}, aligns);
    }
}

void TrinoToolsDialog::populateTasksTable(const QVector<TrinoDbaTaskInfo> &tasks) {
    tasksTable_->setRowCount(int(tasks.size()));
    const Qt::Alignment lA = Qt::AlignLeft | Qt::AlignVCenter;
    const Qt::Alignment rA = Qt::AlignRight | Qt::AlignVCenter;
    const QVector<Qt::Alignment> aligns{lA, lA, lA, Qt::AlignCenter, rA, Qt::AlignCenter, rA, rA, rA};
    for (int r = 0; r < int(tasks.size()); ++r) {
        const auto &t = tasks.at(r);
        const QString drivers = QStringLiteral("%1/%2/%3").arg(t.runningDrivers).arg(t.queuedDrivers).arg(t.completedDrivers);
        setRowValues(tasksTable_, r, QStringList{
            t.nodeId, t.taskId, t.stageId, t.state, numText(t.splits), drivers,
            numText(t.rawInputRows), formatBytes(t.rawInputBytes), formatBytes(t.outputBytes)}, aligns);
    }
}

void TrinoToolsDialog::populateQueriesTable(const QVector<TrinoDbaQueryInfo> &queries) {
    queriesTable_->setRowCount(int(queries.size()));
    const Qt::Alignment lA = Qt::AlignLeft | Qt::AlignVCenter;
    const Qt::Alignment rA = Qt::AlignRight | Qt::AlignVCenter;
    const QVector<Qt::Alignment> aligns{lA, Qt::AlignCenter, lA, lA, lA, rA, lA, rA, lA};
    for (int r = 0; r < int(queries.size()); ++r) {
        const auto &q = queries.at(r);
        setRowValues(queriesTable_, r, QStringList{
            q.queryId, q.state, q.user, q.source, q.resourceGroupId, numText(q.queuedTimeMs),
            q.created, q.memoryAllocated > 0 ? formatBytes(q.memoryAllocated) : QStringLiteral("-"),
            q.query.simplified().left(200)}, aligns);
    }
}

void TrinoToolsDialog::populateCatalogsTable(const QVector<TrinoDbaCatalogInfo> &catalogs) {
    catalogsTable_->setRowCount(int(catalogs.size()));
    for (int r = 0; r < int(catalogs.size()); ++r) {
        const auto &c = catalogs.at(r);
        setRowValues(catalogsTable_, r, QStringList{c.catalogName, c.connectorId, c.connectorName, c.schemaName, c.schemaOwner});
    }
}

void TrinoToolsDialog::populateSessionTable(const QVector<TrinoDbaSessionPropInfo> &props) {
    sessionTable_->setRowCount(int(props.size()));
    for (int r = 0; r < int(props.size()); ++r) {
        const auto &p = props.at(r);
        setRowValues(sessionTable_, r, QStringList{p.name, p.value, p.defaultValue, p.type, p.description});
    }
}

void TrinoToolsDialog::populateReflectionsTable(const QVector<TrinoDbaReflectionInfo> &reflections) {
    reflectionsTable_->setRowCount(int(reflections.size()));
    const Qt::Alignment lA = Qt::AlignLeft | Qt::AlignVCenter;
    const Qt::Alignment rA = Qt::AlignRight | Qt::AlignVCenter;
    const QVector<Qt::Alignment> aligns{lA, lA, lA, Qt::AlignCenter, Qt::AlignCenter, rA, rA, lA};
    for (int r = 0; r < int(reflections.size()); ++r) {
        const auto &ref = reflections.at(r);
        setRowValues(reflectionsTable_, r, QStringList{
            ref.reflectionId, ref.name, ref.datasetName, ref.type, ref.status,
            numText(ref.numFailures), formatBytes(ref.totalSizeBytes), ref.lastSuccessfulRefresh}, aligns);
    }
}

} // namespace quesail::ui
