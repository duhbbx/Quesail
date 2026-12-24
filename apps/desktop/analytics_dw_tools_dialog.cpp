// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "analytics_dw_tools_dialog.hpp"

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

QTableWidgetItem *makeTextItem(const QString &text,
                               Qt::Alignment align = Qt::AlignLeft | Qt::AlignVCenter) {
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

void setRowValues(QTableWidget *table,
                  int row,
                  const QStringList &values,
                  const QVector<Qt::Alignment> &aligns = {}) {
    for (int c = 0; c < int(values.size()); ++c) {
        const Qt::Alignment align =
            (c < int(aligns.size())) ? aligns.at(c) : (Qt::AlignLeft | Qt::AlignVCenter);
        table->setItem(row, c, makeTextItem(values.at(c), align));
    }
}

QString connectionSubtitle(const ConnectionProfile &profile) {
    const QString host =
        profile.host.trimmed().isEmpty() ? QStringLiteral("127.0.0.1") : profile.host.trimmed();
    const QString db =
        profile.database.trimmed().isEmpty() ? QStringLiteral("default") : profile.database.trimmed();
    const QString name = profile.name.trimmed().isEmpty() ? host : profile.name.trimmed();
    const QString user = profile.user.trimmed().isEmpty() ? QStringLiteral("<USER>") : profile.user.trimmed();
    return QStringLiteral("%1  ·  %2@%3:%4  ·  %5")
        .arg(name, user, host)
        .arg(profile.port)
        .arg(db);
}

QString formatQueryResultSummary(const QueryResult &res) {
    if (res.cancelled)
        return trText(QStringLiteral("操作已取消"));
    if (!res.error.isEmpty())
        return trText(QStringLiteral("执行失败：%1")).arg(res.error);
    return trText(QStringLiteral("执行成功（影响行数：%1，返回行数：%2，耗时：%3 ms）"))
        .arg(res.affectedRows)
        .arg(int(res.rows.size()))
        .arg(res.elapsedMs);
}

QString nodesTitleForEngine(AnalyticsDwDbaEngine engine) {
    switch (engine) {
    case AnalyticsDwDbaEngine::Databend:
        return trText(QStringLiteral("集群节点拓扑 (system.clusters)"));
    case AnalyticsDwDbaEngine::Vertica:
        return trText(QStringLiteral("集群节点状态 (NODES)"));
    case AnalyticsDwDbaEngine::Teradata:
        return trText(QStringLiteral("AMP 与磁盘空间 (DBC.DiskSpaceV)"));
    case AnalyticsDwDbaEngine::Exasol:
        return trText(QStringLiteral("集群负载概览 (EXA_LOADAVG)"));
    }
    return trText(QStringLiteral("集群节点"));
}

QString resourcesTitleForEngine(AnalyticsDwDbaEngine engine) {
    switch (engine) {
    case AnalyticsDwDbaEngine::Databend:
        return trText(QStringLiteral("计算集群资源 (system.warehouses)"));
    case AnalyticsDwDbaEngine::Vertica:
        return trText(QStringLiteral("资源池配置 (RESOURCE_POOLS)"));
    case AnalyticsDwDbaEngine::Teradata:
        return trText(QStringLiteral("数据库空间汇总 (DBC.DiskSpaceV)"));
    case AnalyticsDwDbaEngine::Exasol:
        return trText(QStringLiteral("负载与资源趋势 (EXA_LOADAVG)"));
    }
    return trText(QStringLiteral("资源配额"));
}

QString storageTitleForEngine(AnalyticsDwDbaEngine engine) {
    switch (engine) {
    case AnalyticsDwDbaEngine::Databend:
        return trText(QStringLiteral("快照与表存储 (FUSE_SNAPSHOT / system.tables)"));
    case AnalyticsDwDbaEngine::Vertica:
        return trText(QStringLiteral("Projection 存储分布 (PROJECTION_STORAGE)"));
    case AnalyticsDwDbaEngine::Teradata:
        return trText(QStringLiteral("表空间与倾斜度 (DBC.TableSizeV)"));
    case AnalyticsDwDbaEngine::Exasol:
        return trText(QStringLiteral("对象存储占用 (EXA_DBA_OBJECT_SIZES)"));
    }
    return trText(QStringLiteral("存储分析"));
}

QString optimizeButtonLabel(AnalyticsDwDbaEngine engine) {
    switch (engine) {
    case AnalyticsDwDbaEngine::Databend:
        return trText(QStringLiteral("执行 COMPACT"));
    case AnalyticsDwDbaEngine::Vertica:
        return trText(QStringLiteral("执行 Mergeout"));
    case AnalyticsDwDbaEngine::Teradata:
        return trText(QStringLiteral("收集统计信息"));
    case AnalyticsDwDbaEngine::Exasol:
        return trText(QStringLiteral("执行 REORGANIZE"));
    }
    return trText(QStringLiteral("执行维护"));
}

QString sessionsTitleForEngine(AnalyticsDwDbaEngine engine) {
    switch (engine) {
    case AnalyticsDwDbaEngine::Databend:
        return trText(QStringLiteral("活动查询与耗时 (system.processes)"));
    case AnalyticsDwDbaEngine::Vertica:
        return trText(QStringLiteral("活动会话列表 (SESSIONS)"));
    case AnalyticsDwDbaEngine::Teradata:
        return trText(QStringLiteral("高耗查询日志 (DBC.QryLogV)"));
    case AnalyticsDwDbaEngine::Exasol:
        return trText(QStringLiteral("会话与运行状态 (EXA_DBA_SESSIONS)"));
    }
    return trText(QStringLiteral("慢查询与会话"));
}

QStringList splitColumnsText(const QString &raw) {
    QStringList out;
    const QStringList parts = raw.split(QLatin1Char(','));
    for (int i = 0; i < int(parts.size()); ++i) {
        const QString col = parts.at(i).trimmed();
        if (!col.isEmpty())
            out.append(col);
    }
    return out;
}

} // namespace

AnalyticsDwToolsDialog::AnalyticsDwToolsDialog(const ConnectionProfile &profile, QWidget *parent)
    : Dialog(parent),
      profile_(profile),
      engine_(analyticsDwDbaEngineForKind(profile.driver)) {
    setAttribute(Qt::WA_DeleteOnClose, true);
    setObjectName(QStringLiteral("analyticsDwToolsDialog"));
    setWindowTitle(
        trText(QStringLiteral("%1 分析型数仓 DBA 工具箱"))
            .arg(analyticsDwDbaEngineDisplayName(engine_)));
    resize(1020, 700);
    setMinimumSize(860, 580);

    buildUi();
    applyTheme(this);
    bindThemeRefresh(this, [this] { refreshThemeStyles(); });
    refreshThemeStyles();
    setStatusMessage(trText(QStringLiteral("就绪")));
}

AnalyticsDwToolsDialog::~AnalyticsDwToolsDialog() {
    if (activeCancel_)
        activeCancel_->store(true);
}

void AnalyticsDwToolsDialog::buildUi() {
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
    sidebar_->setObjectName(QStringLiteral("analyticsDwSidebar"));
    sidebar_->setFixedWidth(188);
    sidebar_->addItems(QStringList{
        trText(QStringLiteral("集群节点与资源")),
        trText(QStringLiteral("存储、压缩与 Projection")),
        trText(QStringLiteral("慢查询与会话查杀")),
        trText(QStringLiteral("统计维护与脱敏导出向导"))
    });
    topLayout->addWidget(sidebar_);

    pages_ = new QStackedWidget(topPane);
    pages_->setObjectName(QStringLiteral("analyticsDwPages"));
    pages_->addWidget(buildNodesAndResourcesPage());
    pages_->addWidget(buildStorageAndProjectionPage());
    pages_->addWidget(buildSlowQueriesAndSessionsPage());
    pages_->addWidget(buildStatsAndExportPage());
    topLayout->addWidget(pages_, 1);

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

QFrame *AnalyticsDwToolsDialog::makeCard(QWidget *parent) {
    auto *card = new QFrame(parent);
    styleCardPanel(card);
    cards_.append(card);
    return card;
}

QWidget *AnalyticsDwToolsDialog::wrapInScrollPage(QWidget *content) {
    auto *scroll = new QScrollArea(pages_);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    scroll->setWidget(content);
    return scroll;
}

QTableWidget *AnalyticsDwToolsDialog::makeStyledTable(const QStringList &headers,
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

QWidget *AnalyticsDwToolsDialog::buildHeaderCard() {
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

    auto *title = new QLabel(
        trText(QStringLiteral("%1 分析型数仓 DBA 工具箱"))
            .arg(analyticsDwDbaEngineDisplayName(engine_)),
        card);
    applyRelativeFont(title, 3, true);
    textCol->addWidget(title);

    auto *subtitle = new QLabel(connectionSubtitle(profile_), card);
    subtitle->setProperty("i18nSkip", true);
    subtitle->setProperty("muted", true);
    textCol->addWidget(subtitle);
    layout->addLayout(textCol, 1);

    engineBadge_ = makeBadgeLabel(analyticsDwDbaEngineDisplayName(engine_), QStringLiteral("default"), card);
    engineBadge_->setObjectName(QStringLiteral("analyticsDwEngineBadge"));
    engineBadge_->setProperty("i18nSkip", true);
    layout->addWidget(engineBadge_);

    statusBadge_ = makeBadgeLabel(trText(QStringLiteral("就绪")), QStringLiteral("default"), card);
    statusBadge_->setObjectName(QStringLiteral("analyticsDwStatusBadge"));
    layout->addWidget(statusBadge_);

    refreshStatusBtn_ = new PushButton(trText(QStringLiteral("刷新状态")), card);
    refreshStatusBtn_->setObjectName(QStringLiteral("analyticsDwRefreshStatusBtn"));
    connect(refreshStatusBtn_, &PushButton::clicked, this, [this] { onRefreshStatus(); });
    layout->addWidget(refreshStatusBtn_);

    return card;
}

QWidget *AnalyticsDwToolsDialog::buildNodesAndResourcesPage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(0, 0, 4, 0);
    pageLayout->setSpacing(12);

    // Card 1: Cluster nodes
    auto *nodesCard = makeCard(container);
    auto *nLayout = makeCardLayout(nodesCard);
    auto *nHeader = new QHBoxLayout();
    nHeader->addWidget(makeSectionTitle(nodesTitleForEngine(engine_), nodesCard));
    nHeader->addStretch(1);

    nodesLimitSpin_ = new NumberInput(nodesCard);
    nodesLimitSpin_->setRange(1, 500);
    nodesLimitSpin_->setValue(100);
    nHeader->addWidget(new QLabel(trText(QStringLiteral("上限")), nodesCard));
    nHeader->addWidget(nodesLimitSpin_);

    auto *nPreviewBtn = new PushButton(trText(QStringLiteral("预览 SQL")), nodesCard);
    nPreviewBtn->setObjectName(QStringLiteral("analyticsDwPreviewNodesBtn"));
    connect(nPreviewBtn, &PushButton::clicked, this, [this] { previewNodesSql(); });
    nodesLoadBtn_ = new PushButton(trText(QStringLiteral("查询节点")), nodesCard);
    nodesLoadBtn_->setProperty("primary", true);
    connect(nodesLoadBtn_, &PushButton::clicked, this, [this] { onLoadNodes(); });
    nHeader->addWidget(nPreviewBtn);
    nHeader->addWidget(nodesLoadBtn_);
    nLayout->addLayout(nHeader);

    nodesTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("名称/时间")), trText(QStringLiteral("类型")),
                    trText(QStringLiteral("地址/指标")), trText(QStringLiteral("状态")),
                    trText(QStringLiteral("版本/明细"))},
        QVector<int>{170, 110, 180, 130, 180},
        QStringLiteral("analyticsDwNodesTable"),
        nodesCard);
    nodesTable_->setMinimumHeight(160);
    nLayout->addWidget(nodesTable_);
    pageLayout->addWidget(nodesCard);

    // Card 2: Resources / Warehouses / Resource Pools
    auto *resCard = makeCard(container);
    auto *rLayout = makeCardLayout(resCard);
    auto *rHeader = new QHBoxLayout();
    rHeader->addWidget(makeSectionTitle(resourcesTitleForEngine(engine_), resCard));
    rHeader->addStretch(1);

    auto *rPreviewBtn = new PushButton(trText(QStringLiteral("预览 SQL")), resCard);
    rPreviewBtn->setObjectName(QStringLiteral("analyticsDwPreviewResourcesBtn"));
    connect(rPreviewBtn, &PushButton::clicked, this, [this] { previewResourcesSql(); });
    resourcesLoadBtn_ = new PushButton(trText(QStringLiteral("查询资源")), resCard);
    connect(resourcesLoadBtn_, &PushButton::clicked, this, [this] { onLoadResources(); });
    rHeader->addWidget(rPreviewBtn);
    rHeader->addWidget(resourcesLoadBtn_);
    rLayout->addLayout(rHeader);

    auto *rFilterRow = new QHBoxLayout();
    rFilterRow->setSpacing(8);
    resourceFilterInput_ = new TextInput(resCard);
    resourceFilterInput_->setPlaceholderText(trText(QStringLiteral("可选：按名称/库名精确过滤")));
    resourceLimitSpin_ = new NumberInput(resCard);
    resourceLimitSpin_->setRange(1, 500);
    resourceLimitSpin_->setValue(100);
    rFilterRow->addWidget(new QLabel(trText(QStringLiteral("过滤")), resCard));
    rFilterRow->addWidget(resourceFilterInput_, 1);
    rFilterRow->addWidget(new QLabel(trText(QStringLiteral("上限")), resCard));
    rFilterRow->addWidget(resourceLimitSpin_);
    rLayout->addLayout(rFilterRow);

    resourcesTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("资源名称")), trText(QStringLiteral("指标 A")),
                    trText(QStringLiteral("指标 B")), trText(QStringLiteral("指标 C")),
                    trText(QStringLiteral("状态/备注"))},
        QVector<int>{170, 130, 130, 130, 180},
        QStringLiteral("analyticsDwResourcesTable"),
        resCard);
    resourcesTable_->setMinimumHeight(150);
    rLayout->addWidget(resourcesTable_);
    pageLayout->addWidget(resCard);
    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *AnalyticsDwToolsDialog::buildStorageAndProjectionPage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(0, 0, 4, 0);
    pageLayout->setSpacing(12);

    auto *storageCard = makeCard(container);
    auto *sLayout = makeCardLayout(storageCard, storageTitleForEngine(engine_));

    auto *form = new QFormLayout();
    form->setHorizontalSpacing(12);
    form->setVerticalSpacing(8);

    storageSchemaInput_ = new TextInput(storageCard);
    storageSchemaInput_->setObjectName(QStringLiteral("analyticsDwStorageSchemaInput"));
    storageSchemaInput_->setText(profile_.database.trimmed());
    storageSchemaInput_->setPlaceholderText(trText(QStringLiteral("库或模式名（可选查询，维护时建议填写）")));

    storageTableInput_ = new TextInput(storageCard);
    storageTableInput_->setObjectName(QStringLiteral("analyticsDwStorageTableInput"));
    storageTableInput_->setPlaceholderText(trText(QStringLiteral("目标表名")));

    auto *optsRow = new QHBoxLayout();
    optsRow->setSpacing(12);
    storageLimitSpin_ = new NumberInput(storageCard);
    storageLimitSpin_->setRange(1, 500);
    storageLimitSpin_->setValue(100);
    optimizeDeepCheck_ = new CheckBox(trText(QStringLiteral("深度压缩 (COMPACT SEGMENT)")), storageCard);
    optimizeDeepCheck_->setVisible(engine_ == AnalyticsDwDbaEngine::Databend);
    optsRow->addWidget(new QLabel(trText(QStringLiteral("上限")), storageCard));
    optsRow->addWidget(storageLimitSpin_);
    optsRow->addWidget(optimizeDeepCheck_);
    optsRow->addStretch(1);

    form->addRow(trText(QStringLiteral("库/模式")), storageSchemaInput_);
    form->addRow(trText(QStringLiteral("表名")), storageTableInput_);
    form->addRow(trText(QStringLiteral("选项")), optsRow);
    sLayout->addLayout(form);

    auto *btnRow = new QHBoxLayout();
    btnRow->setSpacing(8);
    auto *sPreviewBtn = new PushButton(trText(QStringLiteral("预览存储 SQL")), storageCard);
    sPreviewBtn->setObjectName(QStringLiteral("analyticsDwPreviewStorageBtn"));
    connect(sPreviewBtn, &PushButton::clicked, this, [this] { previewStorageSql(); });

    storageLoadBtn_ = new PushButton(trText(QStringLiteral("查询存储")), storageCard);
    storageLoadBtn_->setProperty("primary", true);
    connect(storageLoadBtn_, &PushButton::clicked, this, [this] { onLoadStorage(); });

    auto *optPreviewBtn = new PushButton(trText(QStringLiteral("预览维护 SQL")), storageCard);
    optPreviewBtn->setObjectName(QStringLiteral("analyticsDwPreviewOptimizeBtn"));
    connect(optPreviewBtn, &PushButton::clicked, this, [this] { previewOptimizeSql(); });

    optimizeExecBtn_ = new PushButton(optimizeButtonLabel(engine_), storageCard);
    connect(optimizeExecBtn_, &PushButton::clicked, this, [this] { onExecuteOptimize(); });

    btnRow->addWidget(sPreviewBtn);
    btnRow->addWidget(storageLoadBtn_);
    btnRow->addStretch(1);
    btnRow->addWidget(optPreviewBtn);
    btnRow->addWidget(optimizeExecBtn_);
    sLayout->addLayout(btnRow);

    storageTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("库/模式")), trText(QStringLiteral("对象")),
                    trText(QStringLiteral("子对象/Projection")), trText(QStringLiteral("行数/原始大小")),
                    trText(QStringLiteral("占用空间")), trText(QStringLiteral("附加指标"))},
        QVector<int>{130, 150, 180, 120, 110, 120},
        QStringLiteral("analyticsDwStorageTable"),
        storageCard);
    storageTable_->setMinimumHeight(210);
    connect(storageTable_, &QTableWidget::cellClicked, this, [this](int row, int) {
        if (row >= 0 && row < int(storageEntries_.size())) {
            const auto &e = storageEntries_.at(row);
            if (!e.schemaName.isEmpty() && e.schemaName != QLatin1String("FUSE_SNAPSHOT"))
                storageSchemaInput_->setText(e.schemaName);
            if (!e.objectName.isEmpty() && e.schemaName != QLatin1String("FUSE_SNAPSHOT"))
                storageTableInput_->setText(e.objectName);
        }
    });
    sLayout->addWidget(storageTable_);

    pageLayout->addWidget(storageCard);
    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *AnalyticsDwToolsDialog::buildSlowQueriesAndSessionsPage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(0, 0, 4, 0);
    pageLayout->setSpacing(12);

    auto *sessCard = makeCard(container);
    auto *sLayout = makeCardLayout(sessCard);
    auto *sHeader = new QHBoxLayout();
    sHeader->addWidget(makeSectionTitle(sessionsTitleForEngine(engine_), sessCard));
    sHeader->addStretch(1);

    auto *sPreviewBtn = new PushButton(trText(QStringLiteral("预览 SQL")), sessCard);
    sPreviewBtn->setObjectName(QStringLiteral("analyticsDwPreviewSessionsBtn"));
    connect(sPreviewBtn, &PushButton::clicked, this, [this] { previewSessionsSql(); });

    sessionsLoadBtn_ = new PushButton(trText(QStringLiteral("刷新会话")), sessCard);
    sessionsLoadBtn_->setProperty("primary", true);
    connect(sessionsLoadBtn_, &PushButton::clicked, this, [this] { onLoadSessions(); });

    sHeader->addWidget(sPreviewBtn);
    sHeader->addWidget(sessionsLoadBtn_);
    sLayout->addLayout(sHeader);

    auto *filterRow = new QHBoxLayout();
    filterRow->setSpacing(8);
    sessionMinThresholdSpin_ = new DecimalInput(sessCard);
    sessionMinThresholdSpin_->setRange(0.0, 86400.0);
    sessionMinThresholdSpin_->setDecimals(2);
    sessionMinThresholdSpin_->setValue(0.0);
    sessionLimitSpin_ = new NumberInput(sessCard);
    sessionLimitSpin_->setRange(1, 500);
    sessionLimitSpin_->setValue(100);
    filterRow->addWidget(new QLabel(trText(QStringLiteral("最小耗时/CPU")), sessCard));
    filterRow->addWidget(sessionMinThresholdSpin_);
    filterRow->addSpacing(12);
    filterRow->addWidget(new QLabel(trText(QStringLiteral("上限")), sessCard));
    filterRow->addWidget(sessionLimitSpin_);
    filterRow->addStretch(1);
    sLayout->addLayout(filterRow);

    sessionsTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("会话/查询 ID")), trText(QStringLiteral("用户")),
                    trText(QStringLiteral("客户端/时间")), trText(QStringLiteral("状态/IO")),
                    trText(QStringLiteral("耗时/CPU")), trText(QStringLiteral("SQL 摘要"))},
        QVector<int>{140, 100, 140, 100, 100, 220},
        QStringLiteral("analyticsDwSessionsTable"),
        sessCard);
    sessionsTable_->setMinimumHeight(190);
    connect(sessionsTable_, &QTableWidget::cellClicked, this, [this](int row, int) {
        if (row >= 0 && row < int(sessionEntries_.size()))
            killSessionIdInput_->setText(sessionEntries_.at(row).sessionOrQueryId);
    });
    sLayout->addWidget(sessionsTable_);
    pageLayout->addWidget(sessCard);

    auto *killCard = makeCard(container);
    auto *kLayout = makeCardLayout(killCard, trText(QStringLiteral("终止异常会话或查询")));
    auto *kRow = new QHBoxLayout();
    kRow->setSpacing(8);
    killSessionIdInput_ = new TextInput(killCard);
    killSessionIdInput_->setObjectName(QStringLiteral("analyticsDwKillSessionIdInput"));
    killSessionIdInput_->setPlaceholderText(trText(QStringLiteral("点击上方表格行自动填充，或手动输入 ID")));

    auto *kPreviewBtn = new PushButton(trText(QStringLiteral("预览查杀 SQL")), killCard);
    kPreviewBtn->setObjectName(QStringLiteral("analyticsDwPreviewKillSessionBtn"));
    connect(kPreviewBtn, &PushButton::clicked, this, [this] { previewKillSessionSql(); });

    killSessionExecBtn_ = new PushButton(trText(QStringLiteral("终止会话")), killCard);
    connect(killSessionExecBtn_, &PushButton::clicked, this, [this] { onExecuteKillSession(); });

    kRow->addWidget(new QLabel(trText(QStringLiteral("目标 ID")), killCard));
    kRow->addWidget(killSessionIdInput_, 1);
    kRow->addWidget(kPreviewBtn);
    kRow->addWidget(killSessionExecBtn_);
    kLayout->addLayout(kRow);

    pageLayout->addWidget(killCard);
    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *AnalyticsDwToolsDialog::buildStatsAndExportPage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(0, 0, 4, 0);
    pageLayout->setSpacing(12);

    // Card 1: Statistics Maintenance
    auto *statsCard = makeCard(container);
    auto *stLayout = makeCardLayout(statsCard, trText(QStringLiteral("统计信息收集与维护")));
    auto *stForm = new QFormLayout();
    stForm->setHorizontalSpacing(12);
    stForm->setVerticalSpacing(8);

    statsSchemaInput_ = new TextInput(statsCard);
    statsSchemaInput_->setText(profile_.database.trimmed());
    statsSchemaInput_->setPlaceholderText(trText(QStringLiteral("库或模式名")));
    statsTableInput_ = new TextInput(statsCard);
    statsTableInput_->setPlaceholderText(trText(QStringLiteral("表名（Vertica/Exasol 可留空表示全库/全模式）")));
    statsColumnsInput_ = new TextInput(statsCard);
    statsColumnsInput_->setPlaceholderText(trText(QStringLiteral("可选：逗号分隔列名")));

    stForm->addRow(trText(QStringLiteral("库/模式")), statsSchemaInput_);
    stForm->addRow(trText(QStringLiteral("表名")), statsTableInput_);
    stForm->addRow(trText(QStringLiteral("指定列")), statsColumnsInput_);
    stLayout->addLayout(stForm);

    auto *stBtnRow = new QHBoxLayout();
    stBtnRow->addStretch(1);
    auto *stPreviewBtn = new PushButton(trText(QStringLiteral("预览统计 SQL")), statsCard);
    stPreviewBtn->setObjectName(QStringLiteral("analyticsDwPreviewAnalyzeStatsBtn"));
    connect(stPreviewBtn, &PushButton::clicked, this, [this] { previewAnalyzeStatsSql(); });
    statsExecBtn_ = new PushButton(trText(QStringLiteral("执行统计收集")), statsCard);
    statsExecBtn_->setProperty("primary", true);
    connect(statsExecBtn_, &PushButton::clicked, this, [this] { onExecuteAnalyzeStats(); });
    stBtnRow->addWidget(stPreviewBtn);
    stBtnRow->addWidget(statsExecBtn_);
    stLayout->addLayout(stBtnRow);
    pageLayout->addWidget(statsCard);

    // Card 2: Redacted Export Wizard
    auto *exportCard = makeCard(container);
    auto *exLayout = makeCardLayout(exportCard, trText(QStringLiteral("脱敏导出向导（SQL / CLI 模板）")));
    auto *exHint = new QLabel(
        trText(QStringLiteral("生成模板时自动脱敏密码与密钥，始终使用 <PASSWORD> 占位符。")),
        exportCard);
    exHint->setProperty("muted", true);
    exLayout->addWidget(exHint);

    auto *exForm = new QFormLayout();
    exForm->setHorizontalSpacing(12);
    exForm->setVerticalSpacing(8);

    exportSchemaInput_ = new TextInput(exportCard);
    exportSchemaInput_->setText(profile_.database.trimmed());
    exportTableInput_ = new TextInput(exportCard);
    exportTableInput_->setPlaceholderText(trText(QStringLiteral("需要导出的表名")));
    exportPathInput_ = new TextInput(exportCard);
    exportPathInput_->setPlaceholderText(trText(QStringLiteral("如 s3://bucket/prefix/ 或 export.csv")));

    auto *fmtRow = new QHBoxLayout();
    fmtRow->setSpacing(12);
    exportFormatSelect_ = new Select(exportCard);
    exportFormatSelect_->addItems(QStringList{
        QStringLiteral("parquet"),
        QStringLiteral("csv"),
        QStringLiteral("tsv"),
        QStringLiteral("ndjson"),
        QStringLiteral("json")
    });
    exportRemoteCheck_ = new CheckBox(trText(QStringLiteral("远程存储目标 (Exasol AT URL)")), exportCard);
    exportRemoteCheck_->setVisible(engine_ == AnalyticsDwDbaEngine::Exasol);
    fmtRow->addWidget(exportFormatSelect_);
    fmtRow->addWidget(exportRemoteCheck_);
    fmtRow->addStretch(1);

    exForm->addRow(trText(QStringLiteral("库/模式")), exportSchemaInput_);
    exForm->addRow(trText(QStringLiteral("表名")), exportTableInput_);
    exForm->addRow(trText(QStringLiteral("目标路径")), exportPathInput_);
    exForm->addRow(trText(QStringLiteral("导出格式")), fmtRow);
    exLayout->addLayout(exForm);

    auto *exBtnRow = new QHBoxLayout();
    exBtnRow->addStretch(1);
    auto *exSqlBtn = new PushButton(trText(QStringLiteral("生成导出 SQL 模板")), exportCard);
    exSqlBtn->setObjectName(QStringLiteral("analyticsDwPreviewExportSqlBtn"));
    connect(exSqlBtn, &PushButton::clicked, this, [this] { previewExportSqlTemplate(); });

    auto *exCliBtn = new PushButton(trText(QStringLiteral("生成脱敏 CLI 命令")), exportCard);
    exCliBtn->setObjectName(QStringLiteral("analyticsDwPreviewExportCliBtn"));
    connect(exCliBtn, &PushButton::clicked, this, [this] { previewExportCliTemplate(); });

    exBtnRow->addWidget(exSqlBtn);
    exBtnRow->addWidget(exCliBtn);
    exLayout->addLayout(exBtnRow);
    pageLayout->addWidget(exportCard);

    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *AnalyticsDwToolsDialog::buildConsoleCard() {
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
    consoleOutput_->setObjectName(QStringLiteral("analyticsDwConsole"));
    consoleOutput_->setReadOnly(true);
    consoleOutput_->setProperty("i18nSkip", true);
    consoleOutput_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    layout->addWidget(consoleOutput_, 1);
    return card;
}

QWidget *AnalyticsDwToolsDialog::buildFooterBar() {
    auto *bar = new QWidget(this);
    auto *layout = new QHBoxLayout(bar);
    layout->setContentsMargins(2, 0, 2, 0);
    layout->setSpacing(8);

    footerStatus_ = new SingleLineStatusLabel(bar);
    footerStatus_->setObjectName(QStringLiteral("analyticsDwStatusLabel"));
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

void AnalyticsDwToolsDialog::refreshThemeStyles() {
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
    if (engineBadge_) {
        if (auto *st = engineBadge_->style()) {
            st->unpolish(engineBadge_);
            st->polish(engineBadge_);
        }
    }
    if (statusBadge_) {
        if (auto *st = statusBadge_->style()) {
            st->unpolish(statusBadge_);
            st->polish(statusBadge_);
        }
    }
}

void AnalyticsDwToolsDialog::switchToPage(int index) {
    if (!sidebar_ || !pages_)
        return;
    if (index >= 0 && index < pages_->count()) {
        sidebar_->setCurrentRow(index);
        pages_->setCurrentIndex(index);
    }
}

int AnalyticsDwToolsDialog::currentPageIndex() const {
    return pages_ ? pages_->currentIndex() : -1;
}

QString AnalyticsDwToolsDialog::consoleText() const {
    return consoleOutput_ ? consoleOutput_->toPlainText() : QString{};
}

void AnalyticsDwToolsDialog::setStorageFormValues(const QString &schemaName,
                                                  const QString &tableName,
                                                  bool deepOption) {
    if (storageSchemaInput_)
        storageSchemaInput_->setText(schemaName);
    if (storageTableInput_)
        storageTableInput_->setText(tableName);
    if (optimizeDeepCheck_)
        optimizeDeepCheck_->setChecked(deepOption);
}

void AnalyticsDwToolsDialog::setKillSessionId(const QString &sessionOrQueryId) {
    if (killSessionIdInput_)
        killSessionIdInput_->setText(sessionOrQueryId);
}

void AnalyticsDwToolsDialog::setExportFormValues(const QString &schemaName,
                                                 const QString &tableName,
                                                 const QString &targetPath,
                                                 const QString &format,
                                                 bool remoteTarget) {
    if (exportSchemaInput_)
        exportSchemaInput_->setText(schemaName);
    if (exportTableInput_)
        exportTableInput_->setText(tableName);
    if (exportPathInput_)
        exportPathInput_->setText(targetPath);
    if (exportFormatSelect_) {
        const int idx = exportFormatSelect_->findText(format.trimmed().toLower(), Qt::MatchFixedString);
        if (idx >= 0)
            exportFormatSelect_->setCurrentIndex(idx);
    }
    if (exportRemoteCheck_)
        exportRemoteCheck_->setChecked(remoteTarget);
}

void AnalyticsDwToolsDialog::appendConsole(const QString &text) {
    if (!consoleOutput_)
        return;
    if (!consoleOutput_->toPlainText().isEmpty())
        consoleOutput_->appendPlainText(QString{});
    consoleOutput_->appendPlainText(text);
}

void AnalyticsDwToolsDialog::setStatusMessage(const QString &text, const QString &tone) {
    if (footerStatus_) {
        footerStatus_->setText(text);
        setStatusLabelTone(footerStatus_, tone);
    }
}

void AnalyticsDwToolsDialog::setHeaderBadge(const QString &text, const QString &kind) {
    if (!statusBadge_)
        return;
    statusBadge_->setText(text);
    statusBadge_->setProperty("badgeKind", kind);
    if (auto *st = statusBadge_->style()) {
        st->unpolish(statusBadge_);
        st->polish(statusBadge_);
    }
}

void AnalyticsDwToolsDialog::setBusy(bool busy, const QString &message) {
    busy_ = busy;
    if (cancelBtn_)
        cancelBtn_->setEnabled(busy);
    PushButton *const actionButtons[] = {
        refreshStatusBtn_, nodesLoadBtn_, resourcesLoadBtn_,
        storageLoadBtn_, optimizeExecBtn_, sessionsLoadBtn_,
        killSessionExecBtn_, statsExecBtn_
    };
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

void AnalyticsDwToolsDialog::cancelActiveTask() {
    if (activeCancel_) {
        activeCancel_->store(true);
        setStatusMessage(trText(QStringLiteral("正在取消任务")), QStringLiteral("warning"));
    }
}

void AnalyticsDwToolsDialog::startWorker(
    const QString &taskLabel,
    std::function<void(const Cancellation &, QPointer<AnalyticsDwToolsDialog>)> task) {
    if (busy_) {
        setStatusMessage(trText(QStringLiteral("已有后台任务正在运行")), QStringLiteral("warning"));
        return;
    }
    activeCancel_ = cancellation();
    const Cancellation cancel = activeCancel_;
    QPointer<AnalyticsDwToolsDialog> self(this);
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

void AnalyticsDwToolsDialog::runSqlAction(const QString &taskLabel,
                                          const QString &sql,
                                          const QString &okBadge) {
    appendConsole(sql);
    const ConnectionProfile prof = profile_;
    startWorker(taskLabel, [prof, sql, okBadge](const Cancellation &cancel,
                                                QPointer<AnalyticsDwToolsDialog> self) {
        const QueryResult res = executeAnalyticsDwDbaSql(prof, sql, cancel);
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

void AnalyticsDwToolsDialog::runFetchSql(const QString &taskLabel,
                                         const QString &sqlComment,
                                         const QString &sql,
                                         int maxRows,
                                         std::function<void(const QueryResult &)> onSuccess) {
    appendConsole(QStringLiteral("-- %1\n%2").arg(sqlComment, sql));
    const ConnectionProfile prof = profile_;
    const int boundedRows = std::max(1, std::min(maxRows, 500));
    const QueryLimits limits{boundedRows, 4 * 1024 * 1024, 32768};
    startWorker(taskLabel, [prof, sql, limits, onSuccess = std::move(onSuccess)](
                               const Cancellation &cancel, QPointer<AnalyticsDwToolsDialog> self) {
        const QueryResult res = executeAnalyticsDwDbaSql(prof, sql, cancel, limits);
        if (self.isNull())
            return;
        QMetaObject::invokeMethod(self.data(), [self, res, onSuccess] {
            if (self.isNull())
                return;
            if (res.cancelled) {
                self->setHeaderBadge(trText(QStringLiteral("已取消")), QStringLiteral("default"));
                self->setStatusMessage(trText(QStringLiteral("操作已取消")));
            } else if (!res.error.isEmpty()) {
                self->appendConsole(trText(QStringLiteral("查询失败：%1")).arg(res.error));
                self->setHeaderBadge(trText(QStringLiteral("失败")), QStringLiteral("danger"));
                self->setStatusMessage(res.error, QStringLiteral("danger"));
            } else {
                onSuccess(res);
            }
            self->setBusy(false);
        }, Qt::QueuedConnection);
    });
}

void AnalyticsDwToolsDialog::previewSqlText(const QString &comment,
                                            const QString &sql,
                                            const QString &statusMsg) {
    appendConsole(QStringLiteral("-- %1\n%2").arg(comment, sql));
    setStatusMessage(statusMsg);
}

AnalyticsDwDbaExportSpec AnalyticsDwToolsDialog::currentExportSpec() const {
    AnalyticsDwDbaExportSpec spec;
    spec.schemaName = exportSchemaInput_ ? exportSchemaInput_->text() : QString{};
    spec.tableName = exportTableInput_ ? exportTableInput_->text() : QString{};
    spec.targetPath = exportPathInput_ ? exportPathInput_->text() : QString{};
    spec.format = exportFormatSelect_ ? exportFormatSelect_->currentText() : QStringLiteral("parquet");
    spec.host = profile_.host;
    spec.port = profile_.port;
    spec.user = profile_.user;
    spec.database = profile_.database;
    spec.remoteTarget = exportRemoteCheck_ && exportRemoteCheck_->isChecked();
    return spec;
}

void AnalyticsDwToolsDialog::previewNodesSql() {
    previewSqlText(QStringLiteral("Cluster Nodes"),
                   buildAnalyticsDwDbaNodesSql(engine_, nodesLimitSpin_->value()),
                   trText(QStringLiteral("已生成集群节点 SQL 预览")));
}

void AnalyticsDwToolsDialog::previewResourcesSql() {
    try {
        previewSqlText(QStringLiteral("Resources"),
                       buildAnalyticsDwDbaResourcesSql(engine_,
                                                       resourceFilterInput_->text(),
                                                       resourceLimitSpin_->value()),
                       trText(QStringLiteral("已生成资源查询 SQL 预览")));
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void AnalyticsDwToolsDialog::previewStorageSql() {
    try {
        previewSqlText(QStringLiteral("Storage"),
                       buildAnalyticsDwDbaStorageSql(engine_,
                                                     storageSchemaInput_->text(),
                                                     storageTableInput_->text(),
                                                     storageLimitSpin_->value()),
                       trText(QStringLiteral("已生成存储查询 SQL 预览")));
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void AnalyticsDwToolsDialog::previewOptimizeSql() {
    try {
        previewSqlText(QStringLiteral("Optimize / Maintenance"),
                       buildAnalyticsDwDbaOptimizeSql(engine_,
                                                      storageSchemaInput_->text(),
                                                      storageTableInput_->text(),
                                                      optimizeDeepCheck_ && optimizeDeepCheck_->isChecked()),
                       trText(QStringLiteral("已生成维护 SQL 预览")));
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void AnalyticsDwToolsDialog::previewSessionsSql() {
    try {
        previewSqlText(QStringLiteral("Sessions / Slow Queries"),
                       buildAnalyticsDwDbaSessionsSql(engine_,
                                                      sessionMinThresholdSpin_->value(),
                                                      sessionLimitSpin_->value()),
                       trText(QStringLiteral("已生成会话查询 SQL 预览")));
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void AnalyticsDwToolsDialog::previewKillSessionSql() {
    try {
        previewSqlText(QStringLiteral("Kill Session"),
                       buildAnalyticsDwDbaKillSessionSql(engine_, killSessionIdInput_->text()),
                       trText(QStringLiteral("已生成会话查杀 SQL 预览")));
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void AnalyticsDwToolsDialog::previewAnalyzeStatsSql() {
    try {
        previewSqlText(QStringLiteral("Analyze Statistics"),
                       buildAnalyticsDwDbaAnalyzeStatsSql(engine_,
                                                          statsSchemaInput_->text(),
                                                          statsTableInput_->text(),
                                                          splitColumnsText(statsColumnsInput_->text())),
                       trText(QStringLiteral("已生成统计维护 SQL 预览")));
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void AnalyticsDwToolsDialog::previewExportSqlTemplate() {
    try {
        previewSqlText(QStringLiteral("Redacted Export SQL"),
                       buildAnalyticsDwDbaExportSqlTemplate(engine_, currentExportSpec()),
                       trText(QStringLiteral("已生成脱敏导出 SQL 模板")));
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void AnalyticsDwToolsDialog::previewExportCliTemplate() {
    try {
        previewSqlText(QStringLiteral("Redacted Export CLI"),
                       buildAnalyticsDwDbaExportCliTemplate(engine_, currentExportSpec()),
                       trText(QStringLiteral("已生成脱敏导出 CLI 命令模板")));
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void AnalyticsDwToolsDialog::onRefreshStatus() {
    onLoadNodes();
}

void AnalyticsDwToolsDialog::onLoadNodes() {
    const int limit = nodesLimitSpin_->value();
    runFetchSql(trText(QStringLiteral("正在查询集群节点")),
                QStringLiteral("Cluster Nodes"),
                buildAnalyticsDwDbaNodesSql(engine_, limit),
                limit,
                [this](const QueryResult &res) {
                    const auto items = parseAnalyticsDwDbaNodes(engine_, res);
                    populateNodesTable(items);
                    setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                    setStatusMessage(trText(QStringLiteral("已加载 %1 条节点记录")).arg(int(items.size())));
                });
}

void AnalyticsDwToolsDialog::onLoadResources() {
    const int limit = resourceLimitSpin_->value();
    try {
        const QString sql = buildAnalyticsDwDbaResourcesSql(engine_, resourceFilterInput_->text(), limit);
        runFetchSql(trText(QStringLiteral("正在查询集群资源")),
                    QStringLiteral("Resources"),
                    sql,
                    limit,
                    [this](const QueryResult &res) {
                        const auto items = parseAnalyticsDwDbaResources(engine_, res);
                        populateResourcesTable(items);
                        setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                        setStatusMessage(trText(QStringLiteral("已加载 %1 条资源记录")).arg(int(items.size())));
                    });
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void AnalyticsDwToolsDialog::onLoadStorage() {
    const int limit = storageLimitSpin_->value();
    try {
        const QString sql = buildAnalyticsDwDbaStorageSql(engine_,
                                                          storageSchemaInput_->text(),
                                                          storageTableInput_->text(),
                                                          limit);
        runFetchSql(trText(QStringLiteral("正在查询存储与 Projection")),
                    QStringLiteral("Storage"),
                    sql,
                    limit,
                    [this](const QueryResult &res) {
                        storageEntries_ = parseAnalyticsDwDbaStorage(engine_, res);
                        populateStorageTable(storageEntries_);
                        setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                        setStatusMessage(trText(QStringLiteral("已加载 %1 条存储记录")).arg(int(storageEntries_.size())));
                    });
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void AnalyticsDwToolsDialog::onExecuteOptimize() {
    try {
        const QString sql = buildAnalyticsDwDbaOptimizeSql(
            engine_,
            storageSchemaInput_->text(),
            storageTableInput_->text(),
            optimizeDeepCheck_ && optimizeDeepCheck_->isChecked());
        runSqlAction(trText(QStringLiteral("正在执行存储维护")), sql, trText(QStringLiteral("完成")));
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void AnalyticsDwToolsDialog::onLoadSessions() {
    const int limit = sessionLimitSpin_->value();
    try {
        const QString sql = buildAnalyticsDwDbaSessionsSql(engine_,
                                                           sessionMinThresholdSpin_->value(),
                                                           limit);
        runFetchSql(trText(QStringLiteral("正在查询慢查询与活动会话")),
                    QStringLiteral("Sessions"),
                    sql,
                    limit,
                    [this](const QueryResult &res) {
                        sessionEntries_ = parseAnalyticsDwDbaSessions(engine_, res);
                        populateSessionsTable(sessionEntries_);
                        setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                        setStatusMessage(trText(QStringLiteral("已加载 %1 条会话记录")).arg(int(sessionEntries_.size())));
                    });
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void AnalyticsDwToolsDialog::onExecuteKillSession() {
    try {
        const QString sql = buildAnalyticsDwDbaKillSessionSql(engine_, killSessionIdInput_->text());
        runSqlAction(trText(QStringLiteral("正在终止目标会话")), sql, trText(QStringLiteral("完成")));
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void AnalyticsDwToolsDialog::onExecuteAnalyzeStats() {
    try {
        const QString sql = buildAnalyticsDwDbaAnalyzeStatsSql(
            engine_,
            statsSchemaInput_->text(),
            statsTableInput_->text(),
            splitColumnsText(statsColumnsInput_->text()));
        runSqlAction(trText(QStringLiteral("正在收集统计信息")), sql, trText(QStringLiteral("完成")));
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void AnalyticsDwToolsDialog::populateNodesTable(const QVector<AnalyticsDwDbaNodeInfo> &items) {
    nodesTable_->setRowCount(int(items.size()));
    for (int r = 0; r < int(items.size()); ++r) {
        const auto &n = items.at(r);
        setRowValues(nodesTable_, r, QStringList{n.name, n.roleOrType, n.address, n.state, n.versionOrDetail});
    }
}

void AnalyticsDwToolsDialog::populateResourcesTable(const QVector<AnalyticsDwDbaResourceInfo> &items) {
    resourcesTable_->setRowCount(int(items.size()));
    const Qt::Alignment lA = Qt::AlignLeft | Qt::AlignVCenter;
    const Qt::Alignment rA = Qt::AlignRight | Qt::AlignVCenter;
    const QVector<Qt::Alignment> aligns{lA, rA, rA, rA, lA};
    for (int r = 0; r < int(items.size()); ++r) {
        const auto &res = items.at(r);
        setRowValues(resourcesTable_, r, QStringList{res.name, res.metricA, res.metricB, res.metricC, res.stateOrNote}, aligns);
    }
}

void AnalyticsDwToolsDialog::populateStorageTable(const QVector<AnalyticsDwDbaStorageInfo> &items) {
    storageTable_->setRowCount(int(items.size()));
    const Qt::Alignment lA = Qt::AlignLeft | Qt::AlignVCenter;
    const Qt::Alignment rA = Qt::AlignRight | Qt::AlignVCenter;
    const QVector<Qt::Alignment> aligns{lA, lA, lA, rA, rA, lA};
    for (int r = 0; r < int(items.size()); ++r) {
        const auto &s = items.at(r);
        setRowValues(storageTable_, r,
                     QStringList{s.schemaName, s.objectName, s.subObject,
                                 QString::number(s.rowCount), formatBytes(s.usedBytes), s.extraMetric},
                     aligns);
    }
}

void AnalyticsDwToolsDialog::populateSessionsTable(const QVector<AnalyticsDwDbaSessionInfo> &items) {
    sessionsTable_->setRowCount(int(items.size()));
    const Qt::Alignment lA = Qt::AlignLeft | Qt::AlignVCenter;
    const Qt::Alignment rA = Qt::AlignRight | Qt::AlignVCenter;
    const QVector<Qt::Alignment> aligns{lA, lA, lA, Qt::AlignCenter, rA, lA};
    for (int r = 0; r < int(items.size()); ++r) {
        const auto &s = items.at(r);
        setRowValues(sessionsTable_, r,
                     QStringList{s.sessionOrQueryId, s.userName, s.clientOrHost,
                                 s.state, s.durationOrCpu, s.queryText.simplified().left(200)},
                     aligns);
    }
}

} // namespace quesail::ui
