// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "timeseries_tools_dialog.hpp"

#include "quesail/i18n.hpp"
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
    const QString name = profile.name.trimmed().isEmpty()
                             ? TimeSeriesDbaEngineDisplayName(profile.driver)
                             : profile.name.trimmed();
    const QString host = profile.host.trimmed().isEmpty()
                             ? QStringLiteral("127.0.0.1")
                             : profile.host.trimmed();
    const int port = (profile.port > 0 && profile.port <= 65535)
                         ? profile.port
                         : TimeSeriesDbaDefaultPort(profile.driver);
    const QString user = profile.user.trimmed().isEmpty()
                             ? QStringLiteral("-")
                             : profile.user.trimmed();
    const QString db = profile.database.trimmed().isEmpty()
                           ? QStringLiteral("-")
                           : profile.database.trimmed();
    return QStringLiteral("%1  ·  %2@%3:%4  ·  %5")
        .arg(name, user, host)
        .arg(port)
        .arg(db);
}

QString formatQueryResultSummary(const QueryResult &res) {
    if (res.cancelled)
        return trText(QStringLiteral("操作已取消"));
    if (!res.error.isEmpty())
        return trText(QStringLiteral("执行失败：%1")).arg(TimeSeriesDbaRedactSecrets(res.error));
    return trText(QStringLiteral("执行成功（影响行数：%1，返回行数：%2，耗时：%3 ms）"))
        .arg(res.affectedRows)
        .arg(int(res.rows.size()))
        .arg(res.elapsedMs);
}

} // namespace

TimeSeriesToolsDialog::TimeSeriesToolsDialog(const ConnectionProfile &profile, QWidget *parent)
    : Dialog(parent), profile_(profile) {
    setAttribute(Qt::WA_DeleteOnClose, true);
    setObjectName(QStringLiteral("timeSeriesToolsDialog"));
    setWindowTitle(trText(QStringLiteral("时序数据库 DBA 工具箱")));
    resize(1020, 700);
    setMinimumSize(860, 580);

    buildUi();
    populateEndpointsTable();
    applyTheme(this);
    bindThemeRefresh(this, [this] { refreshThemeStyles(); });
    refreshThemeStyles();

    if (TimeSeriesDbaSupportsLiveSql(profile_.driver)) {
        setStatusMessage(trText(QStringLiteral("就绪")));
    } else {
        setStatusMessage(trText(QStringLiteral("当前引擎以 HTTP API 与 CLI 预览为主")));
    }
}

TimeSeriesToolsDialog::~TimeSeriesToolsDialog() {
    if (activeCancel_)
        activeCancel_->store(true);
}

void TimeSeriesToolsDialog::buildUi() {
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
    sidebar_->setObjectName(QStringLiteral("timeSeriesSidebar"));
    sidebar_->setFixedWidth(188);
    sidebar_->addItems(QStringList{
        trText(QStringLiteral("集群节点与存储引擎")),
        trText(QStringLiteral("保留策略与高基数诊断")),
        trText(QStringLiteral("合并、WAL 与压缩维护")),
        trText(QStringLiteral("查询诊断与导出向导"))
    });
    topLayout->addWidget(sidebar_);

    pages_ = new QStackedWidget(topPane);
    pages_->setObjectName(QStringLiteral("timeSeriesPages"));
    pages_->addWidget(buildClusterPage());
    pages_->addWidget(buildRetentionPage());
    pages_->addWidget(buildMaintenancePage());
    pages_->addWidget(buildDiagnosticsPage());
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

QFrame *TimeSeriesToolsDialog::makeCard(QWidget *parent) {
    auto *card = new QFrame(parent);
    styleCardPanel(card);
    cards_.append(card);
    return card;
}

QWidget *TimeSeriesToolsDialog::wrapInScrollPage(QWidget *content) {
    auto *scroll = new QScrollArea(pages_);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    scroll->setWidget(content);
    return scroll;
}

QTableWidget *TimeSeriesToolsDialog::makeStyledTable(const QStringList &headers,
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

QWidget *TimeSeriesToolsDialog::buildHeaderCard() {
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

    auto *title = new QLabel(trText(QStringLiteral("时序数据库 DBA 工具箱")), card);
    applyRelativeFont(title, 3, true);
    textCol->addWidget(title);

    auto *subtitle = new QLabel(connectionSubtitle(profile_), card);
    subtitle->setProperty("i18nSkip", true);
    subtitle->setProperty("muted", true);
    textCol->addWidget(subtitle);
    layout->addLayout(textCol, 1);

    engineBadge_ = makeBadgeLabel(TimeSeriesDbaEngineDisplayName(profile_.driver),
                                  QStringLiteral("info"),
                                  card);
    engineBadge_->setObjectName(QStringLiteral("timeSeriesEngineBadge"));
    engineBadge_->setProperty("i18nSkip", true);
    layout->addWidget(engineBadge_);

    const bool liveSql = TimeSeriesDbaSupportsLiveSql(profile_.driver);
    statusBadge_ = makeBadgeLabel(
        liveSql ? trText(QStringLiteral("就绪")) : trText(QStringLiteral("预览模式")),
        liveSql ? QStringLiteral("default") : QStringLiteral("warning"),
        card);
    statusBadge_->setObjectName(QStringLiteral("timeSeriesStatusBadge"));
    layout->addWidget(statusBadge_);

    refreshStatusBtn_ = new PushButton(trText(QStringLiteral("刷新状态")), card);
    refreshStatusBtn_->setObjectName(QStringLiteral("timeSeriesRefreshStatusBtn"));
    connect(refreshStatusBtn_, &PushButton::clicked, this, [this] { onRefreshStatus(); });
    layout->addWidget(refreshStatusBtn_);

    return card;
}

QWidget *TimeSeriesToolsDialog::buildClusterPage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(0, 0, 6, 6);
    pageLayout->setSpacing(12);

    auto *clusterCard = makeCard(container);
    auto *cLayout = makeCardLayout(clusterCard, trText(QStringLiteral("集群节点与概览")));
    auto *cActions = new QHBoxLayout();
    cActions->setSpacing(8);
    auto *cHint = new QLabel(
        trText(QStringLiteral("支持 IoTDB SHOW CLUSTER、QuestDB tables()、CnosDB SHOW DATABASES 及 HTTP 概览")),
        clusterCard);
    cHint->setProperty("muted", true);
    cActions->addWidget(cHint, 1);

    auto *cPreviewBtn = new PushButton(trText(QStringLiteral("预览 SQL")), clusterCard);
    cPreviewBtn->setObjectName(QStringLiteral("timeSeriesPreviewClusterBtn"));
    connect(cPreviewBtn, &PushButton::clicked, this, [this] { previewClusterOverviewSql(); });
    cActions->addWidget(cPreviewBtn);

    clusterLoadBtn_ = new PushButton(trText(QStringLiteral("读取节点")), clusterCard);
    clusterLoadBtn_->setProperty("primary", true);
    clusterLoadBtn_->setEnabled(TimeSeriesDbaSupportsLiveSql(profile_.driver));
    connect(clusterLoadBtn_, &PushButton::clicked, this, [this] { onLoadClusterOverview(); });
    cActions->addWidget(clusterLoadBtn_);
    cLayout->addLayout(cActions);

    clusterTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("标识")), trText(QStringLiteral("角色 / 名称")),
                    trText(QStringLiteral("状态")), trText(QStringLiteral("地址")),
                    trText(QStringLiteral("版本 / 分区")), trText(QStringLiteral("详情"))},
        QVector<int>{90, 140, 88, 160, 110, 160},
        QStringLiteral("timeSeriesClusterTable"),
        clusterCard);
    clusterTable_->setMinimumHeight(140);
    cLayout->addWidget(clusterTable_);
    pageLayout->addWidget(clusterCard);

    auto *storageCard = makeCard(container);
    auto *sLayout = makeCardLayout(storageCard, trText(QStringLiteral("Region、存储与 WAL 表")));
    auto *sActions = new QHBoxLayout();
    sActions->setSpacing(8);
    sActions->addStretch(1);
    auto *sPreviewBtn = new PushButton(trText(QStringLiteral("预览存储 SQL")), storageCard);
    connect(sPreviewBtn, &PushButton::clicked, this, [this] {
        previewText(QStringLiteral("Regions / Storage"),
                    TimeSeriesDbaBuildRegionsOrStorageSql(profile_.driver),
                    trText(QStringLiteral("已生成存储与 Region 查询预览")));
    });
    sActions->addWidget(sPreviewBtn);

    storageLoadBtn_ = new PushButton(trText(QStringLiteral("读取存储")), storageCard);
    storageLoadBtn_->setEnabled(TimeSeriesDbaSupportsLiveSql(profile_.driver));
    connect(storageLoadBtn_, &PushButton::clicked, this, [this] { onLoadStorageTables(); });
    sActions->addWidget(storageLoadBtn_);
    sLayout->addLayout(sActions);

    storageTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("名称 / ID")), trText(QStringLiteral("引擎 / 类型")),
                    trText(QStringLiteral("分区策略")), trText(QStringLiteral("WAL")),
                    trText(QStringLiteral("时间列")), trText(QStringLiteral("TTL / 保留期")),
                    trText(QStringLiteral("详情"))},
        QVector<int>{130, 110, 96, 62, 110, 100, 120},
        QStringLiteral("timeSeriesStorageTable"),
        storageCard);
    storageTable_->setMinimumHeight(140);
    sLayout->addWidget(storageTable_);
    pageLayout->addWidget(storageCard);

    auto *epCard = makeCard(container);
    auto *eLayout = makeCardLayout(epCard, trText(QStringLiteral("引擎端点与接口速查")));
    endpointsTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("端点名称")), trText(QStringLiteral("协议 / 方法")),
                    trText(QStringLiteral("路径 / 端口")), trText(QStringLiteral("用途说明"))},
        QVector<int>{140, 96, 220, 260},
        QStringLiteral("timeSeriesEndpointsTable"),
        epCard);
    endpointsTable_->setMinimumHeight(130);
    eLayout->addWidget(endpointsTable_);
    pageLayout->addWidget(epCard);
    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *TimeSeriesToolsDialog::buildRetentionPage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(0, 0, 6, 6);
    pageLayout->setSpacing(12);

    auto *listCard = makeCard(container);
    auto *lLayout = makeCardLayout(listCard, trText(QStringLiteral("保留策略（TTL）查看")));
    auto *filterRow = new QHBoxLayout();
    filterRow->setSpacing(8);
    ttlFilterInput_ = new TextInput(listCard);
    ttlFilterInput_->setPlaceholderText(trText(QStringLiteral("可选：IoTDB 路径如 root.sg")));
    auto *ttlQueryPreviewBtn = new PushButton(trText(QStringLiteral("预览查询")), listCard);
    connect(ttlQueryPreviewBtn, &PushButton::clicked, this, [this] { onPreviewShowTtl(); });
    ttlLoadBtn_ = new PushButton(trText(QStringLiteral("读取策略")), listCard);
    ttlLoadBtn_->setProperty("primary", true);
    ttlLoadBtn_->setEnabled(TimeSeriesDbaSupportsLiveSql(profile_.driver));
    connect(ttlLoadBtn_, &PushButton::clicked, this, [this] { onLoadTtlPolicies(); });
    filterRow->addWidget(new QLabel(trText(QStringLiteral("目标筛选")), listCard));
    filterRow->addWidget(ttlFilterInput_, 1);
    filterRow->addWidget(ttlQueryPreviewBtn);
    filterRow->addWidget(ttlLoadBtn_);
    lLayout->addLayout(filterRow);

    ttlTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("引擎")), trText(QStringLiteral("目标对象")),
                    trText(QStringLiteral("策略类型")), trText(QStringLiteral("时长 / 分区")),
                    trText(QStringLiteral("状态"))},
        QVector<int>{120, 190, 96, 150, 96},
        QStringLiteral("timeSeriesTtlTable"),
        listCard);
    ttlTable_->setMinimumHeight(130);
    lLayout->addWidget(ttlTable_);
    pageLayout->addWidget(listCard);

    auto *setCard = makeCard(container);
    auto *setLayout = makeCardLayout(setCard, trText(QStringLiteral("配置 TTL / 保留策略")));
    auto *form = new QFormLayout();
    form->setSpacing(8);
    ttlTargetInput_ = new TextInput(setCard);
    ttlTargetInput_->setObjectName(QStringLiteral("timeSeriesTtlTargetInput"));
    ttlTargetInput_->setPlaceholderText(trText(QStringLiteral("例如 root.sg / metrics_db / telemetry")));
    ttlExprInput_ = new TextInput(setCard);
    ttlExprInput_->setObjectName(QStringLiteral("timeSeriesTtlExprInput"));
    ttlExprInput_->setPlaceholderText(trText(QStringLiteral("例如 7d / 24h / 86400000 / 7 DAYS / INF")));
    form->addRow(trText(QStringLiteral("目标路径或库表")), ttlTargetInput_);
    form->addRow(trText(QStringLiteral("保留时长")), ttlExprInput_);
    setLayout->addLayout(form);

    auto *setBtns = new QHBoxLayout();
    setBtns->addStretch(1);
    auto *previewTtlBtn = new PushButton(trText(QStringLiteral("预览 TTL SQL")), setCard);
    previewTtlBtn->setObjectName(QStringLiteral("timeSeriesPreviewTtlBtn"));
    connect(previewTtlBtn, &PushButton::clicked, this, [this] { previewSetTtlSql(); });
    ttlApplyBtn_ = new PushButton(trText(QStringLiteral("应用 TTL")), setCard);
    ttlApplyBtn_->setEnabled(TimeSeriesDbaSupportsLiveSql(profile_.driver));
    connect(ttlApplyBtn_, &PushButton::clicked, this, [this] { onExecuteSetTtl(); });
    setBtns->addWidget(previewTtlBtn);
    setBtns->addWidget(ttlApplyBtn_);
    setLayout->addLayout(setBtns);
    pageLayout->addWidget(setCard);

    auto *dropCard = makeCard(container);
    auto *dropLayout = makeCardLayout(dropCard, trText(QStringLiteral("分区清理（QuestDB DROP PARTITION LIST）")));
    auto *dropForm = new QFormLayout();
    dropForm->setSpacing(8);
    dropPartTableInput_ = new TextInput(dropCard);
    dropPartTableInput_->setObjectName(QStringLiteral("timeSeriesDropPartTableInput"));
    dropPartTableInput_->setPlaceholderText(trText(QStringLiteral("目标表名或 IoTDB 路径")));
    dropPartListInput_ = new TextInput(dropCard);
    dropPartListInput_->setObjectName(QStringLiteral("timeSeriesDropPartListInput"));
    dropPartListInput_->setPlaceholderText(trText(QStringLiteral("逗号分隔，如 2026-01-01, 2026-01-02")));
    dropForm->addRow(trText(QStringLiteral("目标表 / 路径")), dropPartTableInput_);
    dropForm->addRow(trText(QStringLiteral("分区列表")), dropPartListInput_);
    dropLayout->addLayout(dropForm);

    auto *dropBtns = new QHBoxLayout();
    dropBtns->addStretch(1);
    auto *previewDropBtn = new PushButton(trText(QStringLiteral("预览分区清理 SQL")), dropCard);
    previewDropBtn->setObjectName(QStringLiteral("timeSeriesPreviewDropPartitionBtn"));
    connect(previewDropBtn, &PushButton::clicked, this, [this] { previewDropPartitionSql(); });
    dropPartExecBtn_ = new PushButton(trText(QStringLiteral("执行清理")), dropCard);
    dropPartExecBtn_->setEnabled(profile_.driver == DatabaseKind::QuestDb);
    connect(dropPartExecBtn_, &PushButton::clicked, this, [this] { onExecuteDropPartition(); });
    dropBtns->addWidget(previewDropBtn);
    dropBtns->addWidget(dropPartExecBtn_);
    dropLayout->addLayout(dropBtns);
    pageLayout->addWidget(dropCard);

    auto *cardCard = makeCard(container);
    auto *cardLayout = makeCardLayout(cardCard, trText(QStringLiteral("高基数诊断建议")));
    auto *cardRow = new QHBoxLayout();
    cardRow->setSpacing(8);
    cardBucketInput_ = new TextInput(cardCard);
    cardBucketInput_->setPlaceholderText(trText(QStringLiteral("Bucket / 数据库 / root.sg")));
    cardMeasInput_ = new TextInput(cardCard);
    cardMeasInput_->setPlaceholderText(trText(QStringLiteral("Measurement / 表名")));
    auto *hintsBtn = new PushButton(trText(QStringLiteral("生成诊断建议")), cardCard);
    hintsBtn->setObjectName(QStringLiteral("timeSeriesCardinalityHintsBtn"));
    connect(hintsBtn, &PushButton::clicked, this, [this] { onShowCardinalityHints(); });
    cardRow->addWidget(cardBucketInput_, 1);
    cardRow->addWidget(cardMeasInput_, 1);
    cardRow->addWidget(hintsBtn);
    cardLayout->addLayout(cardRow);
    pageLayout->addWidget(cardCard);
    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *TimeSeriesToolsDialog::buildMaintenancePage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(0, 0, 6, 6);
    pageLayout->setSpacing(12);

    auto *flushCard = makeCard(container);
    auto *fLayout = makeCardLayout(flushCard, trText(QStringLiteral("刷盘（FLUSH）与合并（MERGE）")));
    auto *fRow = new QHBoxLayout();
    fRow->setSpacing(8);
    flushTargetInput_ = new TextInput(flushCard);
    flushTargetInput_->setPlaceholderText(trText(QStringLiteral("可选：IoTDB 路径如 root.sg")));
    fRow->addWidget(new QLabel(trText(QStringLiteral("目标路径")), flushCard));
    fRow->addWidget(flushTargetInput_, 1);

    auto *fPreviewBtn = new PushButton(trText(QStringLiteral("预览 FLUSH")), flushCard);
    connect(fPreviewBtn, &PushButton::clicked, this, [this] { onPreviewFlushSql(); });
    flushExecBtn_ = new PushButton(trText(QStringLiteral("执行 FLUSH")), flushCard);
    flushExecBtn_->setEnabled(profile_.driver == DatabaseKind::IoTDb);
    connect(flushExecBtn_, &PushButton::clicked, this, [this] { onExecuteFlush(); });
    fRow->addWidget(fPreviewBtn);
    fRow->addWidget(flushExecBtn_);
    fLayout->addLayout(fRow);

    auto *mRow = new QHBoxLayout();
    mRow->setSpacing(8);
    mRow->addStretch(1);
    auto *mPreviewBtn = new PushButton(trText(QStringLiteral("预览 MERGE")), flushCard);
    connect(mPreviewBtn, &PushButton::clicked, this, [this] { onPreviewMergeSql(false); });
    mergeExecBtn_ = new PushButton(trText(QStringLiteral("执行 MERGE")), flushCard);
    mergeExecBtn_->setEnabled(profile_.driver == DatabaseKind::IoTDb);
    connect(mergeExecBtn_, &PushButton::clicked, this, [this] { onExecuteMerge(false); });
    auto *fmPreviewBtn = new PushButton(trText(QStringLiteral("预览 FULL MERGE")), flushCard);
    connect(fmPreviewBtn, &PushButton::clicked, this, [this] { onPreviewMergeSql(true); });
    fullMergeExecBtn_ = new PushButton(trText(QStringLiteral("执行 FULL MERGE")), flushCard);
    fullMergeExecBtn_->setEnabled(profile_.driver == DatabaseKind::IoTDb);
    connect(fullMergeExecBtn_, &PushButton::clicked, this, [this] { onExecuteMerge(true); });
    mRow->addWidget(mPreviewBtn);
    mRow->addWidget(mergeExecBtn_);
    mRow->addWidget(fmPreviewBtn);
    mRow->addWidget(fullMergeExecBtn_);
    fLayout->addLayout(mRow);
    pageLayout->addWidget(flushCard);

    auto *walCard = makeCard(container);
    auto *wLayout = makeCardLayout(walCard, trText(QStringLiteral("WAL 状态与恢复（QuestDB RESUME WAL）")));
    auto *wTop = new QHBoxLayout();
    wTop->addStretch(1);
    walLoadBtn_ = new PushButton(trText(QStringLiteral("刷新 WAL 状态")), walCard);
    walLoadBtn_->setProperty("primary", true);
    walLoadBtn_->setEnabled(TimeSeriesDbaSupportsLiveSql(profile_.driver));
    connect(walLoadBtn_, &PushButton::clicked, this, [this] { onLoadWalStatus(); });
    wTop->addWidget(walLoadBtn_);
    wLayout->addLayout(wTop);

    walTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("表 / 目标")), trText(QStringLiteral("状态")),
                    QStringLiteral("Sequencer TXN"), QStringLiteral("Writer TXN"),
                    trText(QStringLiteral("错误标签")), trText(QStringLiteral("错误信息"))},
        QVector<int>{140, 100, 104, 96, 110, 200},
        QStringLiteral("timeSeriesWalTable"),
        walCard);
    walTable_->setMinimumHeight(140);
    connect(walTable_, &QTableWidget::itemSelectionChanged, this, [this] {
        const int row = walTable_->currentRow();
        if (row >= 0 && row < int(walEntries_.size()))
            setResumeWalFormValues(walEntries_.at(row).target);
    });
    wLayout->addWidget(walTable_);

    auto *rRow = new QHBoxLayout();
    rRow->setSpacing(8);
    resumeWalTableInput_ = new TextInput(walCard);
    resumeWalTableInput_->setObjectName(QStringLiteral("timeSeriesResumeWalTableInput"));
    resumeWalTableInput_->setPlaceholderText(trText(QStringLiteral("QuestDB 表名")));
    resumeWalTxnInput_ = new TextInput(walCard);
    resumeWalTxnInput_->setObjectName(QStringLiteral("timeSeriesResumeWalTxnInput"));
    resumeWalTxnInput_->setPlaceholderText(trText(QStringLiteral("可选：FROM TXN 编号")));
    auto *rPreviewBtn = new PushButton(trText(QStringLiteral("预览恢复 SQL")), walCard);
    rPreviewBtn->setObjectName(QStringLiteral("timeSeriesPreviewResumeWalBtn"));
    connect(rPreviewBtn, &PushButton::clicked, this, [this] { previewResumeWalSql(); });
    resumeWalExecBtn_ = new PushButton(trText(QStringLiteral("恢复 WAL")), walCard);
    resumeWalExecBtn_->setEnabled(profile_.driver == DatabaseKind::QuestDb);
    connect(resumeWalExecBtn_, &PushButton::clicked, this, [this] { onExecuteResumeWal(); });
    rRow->addWidget(resumeWalTableInput_, 1);
    rRow->addWidget(resumeWalTxnInput_);
    rRow->addWidget(rPreviewBtn);
    rRow->addWidget(resumeWalExecBtn_);
    wLayout->addLayout(rRow);
    pageLayout->addWidget(walCard);

    auto *compactCard = makeCard(container);
    auto *compLayout = makeCardLayout(compactCard, trText(QStringLiteral("压缩（Compaction）维护预览")));
    auto *compRow = new QHBoxLayout();
    compRow->setSpacing(8);
    compactTargetInput_ = new TextInput(compactCard);
    compactTargetInput_->setPlaceholderText(trText(QStringLiteral("可选：数据库名、表名或 root.sg")));
    auto *compPreviewBtn = new PushButton(trText(QStringLiteral("预览压缩命令")), compactCard);
    compPreviewBtn->setObjectName(QStringLiteral("timeSeriesPreviewCompactionBtn"));
    connect(compPreviewBtn, &PushButton::clicked, this, [this] { previewCompactionSql(); });
    compRow->addWidget(new QLabel(trText(QStringLiteral("维护目标")), compactCard));
    compRow->addWidget(compactTargetInput_, 1);
    compRow->addWidget(compPreviewBtn);
    compLayout->addLayout(compRow);
    pageLayout->addWidget(compactCard);
    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *TimeSeriesToolsDialog::buildDiagnosticsPage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(0, 0, 6, 6);
    pageLayout->setSpacing(12);

    auto *qCard = makeCard(container);
    auto *qLayout = makeCardLayout(qCard, trText(QStringLiteral("活跃查询与取消控制")));
    auto *qTop = new QHBoxLayout();
    qTop->setSpacing(8);
    activeLimitSpin_ = new NumberInput(qCard);
    activeLimitSpin_->setRange(1, 500);
    activeLimitSpin_->setValue(100);
    auto *qPreviewBtn = new PushButton(trText(QStringLiteral("预览查询")), qCard);
    connect(qPreviewBtn, &PushButton::clicked, this, [this] { onPreviewActiveQueries(); });
    activeLoadBtn_ = new PushButton(trText(QStringLiteral("刷新活跃查询")), qCard);
    activeLoadBtn_->setProperty("primary", true);
    activeLoadBtn_->setEnabled(TimeSeriesDbaSupportsLiveSql(profile_.driver));
    connect(activeLoadBtn_, &PushButton::clicked, this, [this] { onLoadActiveQueries(); });
    qTop->addWidget(new QLabel(trText(QStringLiteral("上限")), qCard));
    qTop->addWidget(activeLimitSpin_);
    qTop->addStretch(1);
    qTop->addWidget(qPreviewBtn);
    qTop->addWidget(activeLoadBtn_);
    qLayout->addLayout(qTop);

    activeQueriesTable_ = makeStyledTable(
        QStringList{QStringLiteral("Query ID"), trText(QStringLiteral("用户")),
                    trText(QStringLiteral("状态")), trText(QStringLiteral("耗时 / 开始")),
                    trText(QStringLiteral("客户端")), trText(QStringLiteral("查询语句"))},
        QVector<int>{100, 90, 90, 120, 120, 240},
        QStringLiteral("timeSeriesActiveQueriesTable"),
        qCard);
    activeQueriesTable_->setMinimumHeight(130);
    connect(activeQueriesTable_, &QTableWidget::itemSelectionChanged, this, [this] {
        const int row = activeQueriesTable_->currentRow();
        if (row >= 0 && row < int(activeQueryEntries_.size()))
            setCancelQueryId(activeQueryEntries_.at(row).queryId);
    });
    qLayout->addWidget(activeQueriesTable_);

    auto *cancelRow = new QHBoxLayout();
    cancelRow->setSpacing(8);
    cancelQueryIdInput_ = new TextInput(qCard);
    cancelQueryIdInput_->setObjectName(QStringLiteral("timeSeriesCancelQueryIdInput"));
    cancelQueryIdInput_->setPlaceholderText(trText(QStringLiteral("输入待取消的 Query ID")));
    auto *cancelPreviewBtn = new PushButton(trText(QStringLiteral("预览取消 SQL")), qCard);
    cancelPreviewBtn->setObjectName(QStringLiteral("timeSeriesPreviewCancelQueryBtn"));
    connect(cancelPreviewBtn, &PushButton::clicked, this, [this] { previewCancelQuerySql(); });
    cancelQueryExecBtn_ = new PushButton(trText(QStringLiteral("取消查询")), qCard);
    cancelQueryExecBtn_->setEnabled(profile_.driver == DatabaseKind::IoTDb ||
                                    profile_.driver == DatabaseKind::QuestDb ||
                                    profile_.driver == DatabaseKind::CnosDb);
    connect(cancelQueryExecBtn_, &PushButton::clicked, this, [this] { onExecuteCancelQuery(); });
    cancelRow->addWidget(new QLabel(QStringLiteral("Query ID"), qCard));
    cancelRow->addWidget(cancelQueryIdInput_, 1);
    cancelRow->addWidget(cancelPreviewBtn);
    cancelRow->addWidget(cancelQueryExecBtn_);
    qLayout->addLayout(cancelRow);
    pageLayout->addWidget(qCard);

    auto *expCard = makeCard(container);
    auto *expLayout = makeCardLayout(expCard, trText(QStringLiteral("脱敏 CLI 与 cURL 导出向导")));
    auto *expForm = new QFormLayout();
    expForm->setSpacing(8);
    exportTargetInput_ = new TextInput(expCard);
    exportTargetInput_->setObjectName(QStringLiteral("timeSeriesExportTargetInput"));
    exportTargetInput_->setPlaceholderText(trText(QStringLiteral("数据库 / Bucket / Org")));
    exportEndpointInput_ = new TextInput(expCard);
    exportEndpointInput_->setObjectName(QStringLiteral("timeSeriesExportEndpointInput"));
    exportEndpointInput_->setPlaceholderText(trText(QStringLiteral("可选：如 /api/v1/status/tsdb")));
    exportQueryInput_ = new MultiLineInput(expCard);
    exportQueryInput_->setObjectName(QStringLiteral("timeSeriesExportQueryInput"));
    exportQueryInput_->setPlaceholderText(trText(QStringLiteral("可选：SQL / Flux / PromQL 查询表达式")));
    exportQueryInput_->setMaximumHeight(68);
    exportQueryInput_->setProperty("i18nSkip", true);
    expForm->addRow(trText(QStringLiteral("目标库 / Bucket")), exportTargetInput_);
    expForm->addRow(trText(QStringLiteral("HTTP 诊断端点")), exportEndpointInput_);
    expForm->addRow(trText(QStringLiteral("导出查询")), exportQueryInput_);
    expLayout->addLayout(expForm);

    auto *expBtns = new QHBoxLayout();
    expBtns->setSpacing(8);
    auto *redactNote = new QLabel(
        trText(QStringLiteral("所有生成命令均使用 <TOKEN> 或 <PASSWORD> 占位符，绝不包含明文凭据")),
        expCard);
    redactNote->setProperty("muted", true);
    expBtns->addWidget(redactNote, 1);

    auto *cliBtn = new PushButton(trText(QStringLiteral("生成 CLI 命令")), expCard);
    cliBtn->setObjectName(QStringLiteral("timeSeriesPreviewExportCliBtn"));
    connect(cliBtn, &PushButton::clicked, this, [this] { previewExportCli(); });
    auto *curlBtn = new PushButton(trText(QStringLiteral("生成 cURL 命令")), expCard);
    curlBtn->setObjectName(QStringLiteral("timeSeriesPreviewCurlBtn"));
    connect(curlBtn, &PushButton::clicked, this, [this] { previewCurlTemplate(); });
    expBtns->addWidget(cliBtn);
    expBtns->addWidget(curlBtn);
    expLayout->addLayout(expBtns);
    pageLayout->addWidget(expCard);
    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *TimeSeriesToolsDialog::buildConsoleCard() {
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
    consoleOutput_->setObjectName(QStringLiteral("timeSeriesConsole"));
    consoleOutput_->setReadOnly(true);
    consoleOutput_->setProperty("i18nSkip", true);
    consoleOutput_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    layout->addWidget(consoleOutput_, 1);
    return card;
}

QWidget *TimeSeriesToolsDialog::buildFooterBar() {
    auto *bar = new QWidget(this);
    auto *layout = new QHBoxLayout(bar);
    layout->setContentsMargins(2, 0, 2, 0);
    layout->setSpacing(8);

    footerStatus_ = new SingleLineStatusLabel(bar);
    footerStatus_->setObjectName(QStringLiteral("timeSeriesStatusLabel"));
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

void TimeSeriesToolsDialog::refreshThemeStyles() {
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

void TimeSeriesToolsDialog::switchToPage(int index) {
    if (!sidebar_ || !pages_)
        return;
    if (index >= 0 && index < pages_->count()) {
        sidebar_->setCurrentRow(index);
        pages_->setCurrentIndex(index);
    }
}

int TimeSeriesToolsDialog::currentPageIndex() const {
    return pages_ ? pages_->currentIndex() : -1;
}

QString TimeSeriesToolsDialog::consoleText() const {
    return consoleOutput_ ? consoleOutput_->toPlainText() : QString{};
}

void TimeSeriesToolsDialog::setTtlFormValues(const QString &target, const QString &ttlExpr) {
    if (ttlTargetInput_)
        ttlTargetInput_->setText(target);
    if (ttlExprInput_)
        ttlExprInput_->setText(ttlExpr);
}

void TimeSeriesToolsDialog::setDropPartitionFormValues(const QString &tableName,
                                                       const QString &partitionList) {
    if (dropPartTableInput_)
        dropPartTableInput_->setText(tableName);
    if (dropPartListInput_)
        dropPartListInput_->setText(partitionList);
}

void TimeSeriesToolsDialog::setResumeWalFormValues(const QString &tableName,
                                                   const QString &fromSeqTxn) {
    if (resumeWalTableInput_)
        resumeWalTableInput_->setText(tableName);
    if (resumeWalTxnInput_)
        resumeWalTxnInput_->setText(fromSeqTxn);
}

void TimeSeriesToolsDialog::setCancelQueryId(const QString &queryId) {
    if (cancelQueryIdInput_)
        cancelQueryIdInput_->setText(queryId);
}

void TimeSeriesToolsDialog::setExportFormValues(const QString &target,
                                                const QString &query,
                                                const QString &endpointPath) {
    if (exportTargetInput_)
        exportTargetInput_->setText(target);
    if (exportQueryInput_)
        exportQueryInput_->setPlainText(query);
    if (exportEndpointInput_)
        exportEndpointInput_->setText(endpointPath);
}

void TimeSeriesToolsDialog::appendConsole(const QString &text) {
    if (!consoleOutput_)
        return;
    if (!consoleOutput_->toPlainText().isEmpty())
        consoleOutput_->appendPlainText(QString{});
    consoleOutput_->appendPlainText(text);
}

void TimeSeriesToolsDialog::setStatusMessage(const QString &text, const QString &tone) {
    if (footerStatus_) {
        footerStatus_->setText(text);
        setStatusLabelTone(footerStatus_, tone);
    }
}

void TimeSeriesToolsDialog::setHeaderBadge(const QString &text, const QString &kind) {
    if (!statusBadge_)
        return;
    statusBadge_->setText(text);
    statusBadge_->setProperty("badgeKind", kind);
    if (auto *st = statusBadge_->style()) {
        st->unpolish(statusBadge_);
        st->polish(statusBadge_);
    }
}

void TimeSeriesToolsDialog::setBusy(bool busy, const QString &message) {
    busy_ = busy;
    if (cancelBtn_)
        cancelBtn_->setEnabled(busy);
    const bool liveSql = TimeSeriesDbaSupportsLiveSql(profile_.driver);
    if (refreshStatusBtn_)
        refreshStatusBtn_->setEnabled(!busy);
    if (clusterLoadBtn_)
        clusterLoadBtn_->setEnabled(!busy && liveSql);
    if (storageLoadBtn_)
        storageLoadBtn_->setEnabled(!busy && liveSql);
    if (ttlLoadBtn_)
        ttlLoadBtn_->setEnabled(!busy && liveSql);
    if (ttlApplyBtn_)
        ttlApplyBtn_->setEnabled(!busy && liveSql);
    if (dropPartExecBtn_)
        dropPartExecBtn_->setEnabled(!busy && profile_.driver == DatabaseKind::QuestDb);
    if (flushExecBtn_)
        flushExecBtn_->setEnabled(!busy && profile_.driver == DatabaseKind::IoTDb);
    if (mergeExecBtn_)
        mergeExecBtn_->setEnabled(!busy && profile_.driver == DatabaseKind::IoTDb);
    if (fullMergeExecBtn_)
        fullMergeExecBtn_->setEnabled(!busy && profile_.driver == DatabaseKind::IoTDb);
    if (walLoadBtn_)
        walLoadBtn_->setEnabled(!busy && liveSql);
    if (resumeWalExecBtn_)
        resumeWalExecBtn_->setEnabled(!busy && profile_.driver == DatabaseKind::QuestDb);
    if (activeLoadBtn_)
        activeLoadBtn_->setEnabled(!busy && liveSql);
    if (cancelQueryExecBtn_) {
        const bool canCancel = profile_.driver == DatabaseKind::IoTDb ||
                               profile_.driver == DatabaseKind::QuestDb ||
                               profile_.driver == DatabaseKind::CnosDb;
        cancelQueryExecBtn_->setEnabled(!busy && canCancel);
    }
    if (busy) {
        setHeaderBadge(trText(QStringLiteral("执行中")), QStringLiteral("warning"));
        if (!message.isEmpty())
            setStatusMessage(message);
    }
}

void TimeSeriesToolsDialog::cancelActiveTask() {
    if (activeCancel_) {
        activeCancel_->store(true);
        setStatusMessage(trText(QStringLiteral("正在取消任务")), QStringLiteral("warning"));
    }
}

void TimeSeriesToolsDialog::startWorker(
    const QString &taskLabel,
    std::function<void(const Cancellation &, QPointer<TimeSeriesToolsDialog>)> task) {
    if (busy_) {
        setStatusMessage(trText(QStringLiteral("已有后台任务正在运行")), QStringLiteral("warning"));
        return;
    }
    activeCancel_ = cancellation();
    const Cancellation cancel = activeCancel_;
    QPointer<TimeSeriesToolsDialog> self(this);
    setBusy(true, taskLabel);

    QThread *thread = QThread::create([cancel, self, task = std::move(task)] {
        try {
            task(cancel, self);
        } catch (const std::exception &e) {
            const QString err = TimeSeriesDbaRedactSecrets(QString::fromUtf8(e.what()));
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

void TimeSeriesToolsDialog::finishWorkerWithError(const QString &error) {
    const QString clean = TimeSeriesDbaRedactSecrets(error);
    appendConsole(clean);
    setHeaderBadge(trText(QStringLiteral("失败")), QStringLiteral("danger"));
    setStatusMessage(clean, QStringLiteral("danger"));
    setBusy(false);
}

void TimeSeriesToolsDialog::runSqlAction(const QString &taskLabel,
                                         const QString &sql,
                                         const QString &okBadge) {
    appendConsole(sql);
    const ConnectionProfile prof = profile_;
    startWorker(taskLabel, [prof, sql, okBadge](const Cancellation &cancel,
                                                QPointer<TimeSeriesToolsDialog> self) {
        if (cancel && cancel->load())
            return;
        const QueryResult res = TimeSeriesDbaExecuteSql(prof, sql, cancel);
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

void TimeSeriesToolsDialog::runFetchSql(const QString &taskLabel,
                                        const QString &sqlComment,
                                        const QString &sql,
                                        int maxRows,
                                        std::function<void(const QueryResult &)> onSuccess) {
    appendConsole(QStringLiteral("-- %1\n%2").arg(sqlComment, sql));
    const ConnectionProfile prof = profile_;
    const int boundedRows = std::max(1, std::min(maxRows, 500));
    const QueryLimits limits{boundedRows, 4 * 1024 * 1024, 32768};
    startWorker(taskLabel, [prof, sql, limits, onSuccess = std::move(onSuccess)](
                               const Cancellation &cancel,
                               QPointer<TimeSeriesToolsDialog> self) mutable {
        if (cancel && cancel->load())
            return;
        const QueryResult res = TimeSeriesDbaExecuteSql(prof, sql, cancel, limits);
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

void TimeSeriesToolsDialog::previewText(const QString &comment,
                                        const QString &text,
                                        const QString &statusMsg) {
    appendConsole(QStringLiteral("-- %1\n%2").arg(comment, text));
    setStatusMessage(statusMsg);
}

void TimeSeriesToolsDialog::previewClusterOverviewSql() {
    previewText(QStringLiteral("Cluster Overview"),
                TimeSeriesDbaBuildClusterOverviewSql(profile_.driver),
                trText(QStringLiteral("已生成集群概览预览")));
}

void TimeSeriesToolsDialog::previewSetTtlSql() {
    try {
        previewText(QStringLiteral("Set TTL"),
                    TimeSeriesDbaBuildSetTtlSql(
                        profile_.driver, ttlTargetInput_->text(), ttlExprInput_->text()),
                    trText(QStringLiteral("已生成 TTL 配置预览")));
    } catch (const std::exception &e) {
        const QString msg = QString::fromUtf8(e.what());
        appendConsole(trText(QStringLiteral("参数校验失败：%1")).arg(msg));
        setStatusMessage(msg, QStringLiteral("danger"));
    }
}

void TimeSeriesToolsDialog::previewDropPartitionSql() {
    try {
        previewText(QStringLiteral("Drop Partition"),
                    TimeSeriesDbaBuildDropPartitionSql(
                        profile_.driver, dropPartTableInput_->text(), dropPartListInput_->text()),
                    trText(QStringLiteral("已生成分区清理预览")));
    } catch (const std::exception &e) {
        const QString msg = QString::fromUtf8(e.what());
        appendConsole(trText(QStringLiteral("参数校验失败：%1")).arg(msg));
        setStatusMessage(msg, QStringLiteral("danger"));
    }
}

void TimeSeriesToolsDialog::previewResumeWalSql() {
    try {
        previewText(QStringLiteral("Resume WAL"),
                    TimeSeriesDbaBuildResumeWalSql(
                        profile_.driver, resumeWalTableInput_->text(), resumeWalTxnInput_->text()),
                    trText(QStringLiteral("已生成 RESUME WAL 预览")));
    } catch (const std::exception &e) {
        const QString msg = QString::fromUtf8(e.what());
        appendConsole(trText(QStringLiteral("参数校验失败：%1")).arg(msg));
        setStatusMessage(msg, QStringLiteral("danger"));
    }
}

void TimeSeriesToolsDialog::previewCompactionSql() {
    try {
        previewText(QStringLiteral("Compaction Preview"),
                    TimeSeriesDbaBuildCompactionPreviewSql(
                        profile_.driver, compactTargetInput_->text()),
                    trText(QStringLiteral("已生成压缩维护预览")));
    } catch (const std::exception &e) {
        const QString msg = QString::fromUtf8(e.what());
        appendConsole(trText(QStringLiteral("参数校验失败：%1")).arg(msg));
        setStatusMessage(msg, QStringLiteral("danger"));
    }
}

void TimeSeriesToolsDialog::previewCancelQuerySql() {
    try {
        previewText(QStringLiteral("Cancel Query"),
                    TimeSeriesDbaBuildCancelQuerySql(
                        profile_.driver, cancelQueryIdInput_->text()),
                    trText(QStringLiteral("已生成取消查询预览")));
    } catch (const std::exception &e) {
        const QString msg = QString::fromUtf8(e.what());
        appendConsole(trText(QStringLiteral("参数校验失败：%1")).arg(msg));
        setStatusMessage(msg, QStringLiteral("danger"));
    }
}

void TimeSeriesToolsDialog::previewExportCli() {
    try {
        previewText(QStringLiteral("Redacted CLI Export"),
                    TimeSeriesDbaBuildExportCliTemplate(
                        profile_, exportTargetInput_->text(), exportQueryInput_->toPlainText()),
                    trText(QStringLiteral("已生成脱敏 CLI 导出命令")));
    } catch (const std::exception &e) {
        const QString msg = QString::fromUtf8(e.what());
        appendConsole(trText(QStringLiteral("参数校验失败：%1")).arg(msg));
        setStatusMessage(msg, QStringLiteral("danger"));
    }
}

void TimeSeriesToolsDialog::previewCurlTemplate() {
    try {
        previewText(QStringLiteral("Redacted cURL Diagnostics"),
                    TimeSeriesDbaBuildCurlDiagnosticsTemplate(
                        profile_, exportEndpointInput_->text(), exportQueryInput_->toPlainText()),
                    trText(QStringLiteral("已生成脱敏 cURL 诊断命令")));
    } catch (const std::exception &e) {
        const QString msg = QString::fromUtf8(e.what());
        appendConsole(trText(QStringLiteral("参数校验失败：%1")).arg(msg));
        setStatusMessage(msg, QStringLiteral("danger"));
    }
}

void TimeSeriesToolsDialog::onRefreshStatus() {
    populateEndpointsTable();
    if (TimeSeriesDbaSupportsLiveSql(profile_.driver)) {
        onLoadClusterOverview();
    } else {
        previewClusterOverviewSql();
    }
}

void TimeSeriesToolsDialog::onLoadClusterOverview() {
    const QString sql = TimeSeriesDbaBuildClusterOverviewSql(profile_.driver);
    runFetchSql(trText(QStringLiteral("正在读取集群与存储概览")),
                QStringLiteral("Cluster Overview"),
                sql,
                200,
                [this](const QueryResult &res) {
                    const auto nodes = TimeSeriesDbaParseClusterNodes(profile_.driver, res);
                    populateClusterTable(nodes);
                    setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                    setStatusMessage(trText(QStringLiteral("已加载 %1 条节点/概览记录")).arg(int(nodes.size())));
                });
}

void TimeSeriesToolsDialog::onLoadStorageTables() {
    const QString sql = TimeSeriesDbaBuildRegionsOrStorageSql(profile_.driver);
    runFetchSql(trText(QStringLiteral("正在读取存储与 Region 信息")),
                QStringLiteral("Regions / Storage"),
                sql,
                200,
                [this](const QueryResult &res) {
                    const auto tables = TimeSeriesDbaParseStorageTables(profile_.driver, res);
                    populateStorageTable(tables);
                    setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                    setStatusMessage(trText(QStringLiteral("已加载 %1 条存储记录")).arg(int(tables.size())));
                });
}

void TimeSeriesToolsDialog::populateEndpointsTable() {
    const auto items = TimeSeriesDbaEndpointsForKind(profile_.driver, profile_.database);
    endpointsTable_->setRowCount(int(items.size()));
    const QVector<Qt::Alignment> aligns{
        Qt::AlignLeft | Qt::AlignVCenter, Qt::AlignCenter,
        Qt::AlignLeft | Qt::AlignVCenter, Qt::AlignLeft | Qt::AlignVCenter};
    for (int r = 0; r < int(items.size()); ++r) {
        const auto &ep = items.at(r);
        setRowValues(endpointsTable_, r, QStringList{ep.label, ep.method, ep.path, ep.purpose}, aligns);
    }
}

void TimeSeriesToolsDialog::onPreviewShowTtl() {
    try {
        previewText(QStringLiteral("Show TTL"),
                    TimeSeriesDbaBuildShowTtlSql(profile_.driver, ttlFilterInput_->text()),
                    trText(QStringLiteral("已生成 TTL 查询预览")));
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void TimeSeriesToolsDialog::onLoadTtlPolicies() {
    try {
        const QString sql = TimeSeriesDbaBuildShowTtlSql(profile_.driver, ttlFilterInput_->text());
        runFetchSql(trText(QStringLiteral("正在读取保留策略")),
                    QStringLiteral("Show TTL"),
                    sql,
                    200,
                    [this](const QueryResult &res) {
                        const auto rows = TimeSeriesDbaParseTtlPolicies(profile_.driver, res);
                        populateTtlTable(rows);
                        setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                        setStatusMessage(trText(QStringLiteral("已加载 %1 条策略记录")).arg(int(rows.size())));
                    });
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void TimeSeriesToolsDialog::onExecuteSetTtl() {
    try {
        const QString sql = TimeSeriesDbaBuildSetTtlSql(
            profile_.driver, ttlTargetInput_->text(), ttlExprInput_->text());
        runSqlAction(trText(QStringLiteral("正在应用 TTL 配置")),
                     sql,
                     trText(QStringLiteral("完成")));
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void TimeSeriesToolsDialog::onExecuteDropPartition() {
    try {
        const QString sql = TimeSeriesDbaBuildDropPartitionSql(
            profile_.driver, dropPartTableInput_->text(), dropPartListInput_->text());
        runSqlAction(trText(QStringLiteral("正在执行分区清理")),
                     sql,
                     trText(QStringLiteral("完成")));
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void TimeSeriesToolsDialog::onShowCardinalityHints() {
    previewText(QStringLiteral("Cardinality Hints"),
                TimeSeriesDbaBuildCardinalityHints(
                    profile_.driver, cardBucketInput_->text(), cardMeasInput_->text()),
                trText(QStringLiteral("已生成高基数诊断建议")));
}

void TimeSeriesToolsDialog::onPreviewFlushSql() {
    try {
        previewText(QStringLiteral("FLUSH"),
                    TimeSeriesDbaBuildFlushSql(profile_.driver, flushTargetInput_->text()),
                    trText(QStringLiteral("已生成 FLUSH 预览")));
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void TimeSeriesToolsDialog::onExecuteFlush() {
    try {
        const QString sql = TimeSeriesDbaBuildFlushSql(profile_.driver, flushTargetInput_->text());
        runSqlAction(trText(QStringLiteral("正在执行 FLUSH")),
                     sql,
                     trText(QStringLiteral("完成")));
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void TimeSeriesToolsDialog::onPreviewMergeSql(bool fullMerge) {
    previewText(fullMerge ? QStringLiteral("FULL MERGE") : QStringLiteral("MERGE"),
                TimeSeriesDbaBuildMergeSql(profile_.driver, fullMerge),
                trText(QStringLiteral("已生成 MERGE 预览")));
}

void TimeSeriesToolsDialog::onExecuteMerge(bool fullMerge) {
    runSqlAction(fullMerge ? trText(QStringLiteral("正在执行 FULL MERGE"))
                           : trText(QStringLiteral("正在执行 MERGE")),
                 TimeSeriesDbaBuildMergeSql(profile_.driver, fullMerge),
                 trText(QStringLiteral("完成")));
}

void TimeSeriesToolsDialog::onLoadWalStatus() {
    const QString sql = TimeSeriesDbaBuildWalTablesSql(profile_.driver);
    runFetchSql(trText(QStringLiteral("正在读取 WAL 状态")),
                QStringLiteral("WAL Status"),
                sql,
                200,
                [this](const QueryResult &res) {
                    walEntries_ = TimeSeriesDbaParseWalStatus(profile_.driver, res);
                    populateWalTable(walEntries_);
                    setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                    setStatusMessage(trText(QStringLiteral("已加载 %1 条 WAL 状态记录")).arg(int(walEntries_.size())));
                });
}

void TimeSeriesToolsDialog::onExecuteResumeWal() {
    try {
        const QString sql = TimeSeriesDbaBuildResumeWalSql(
            profile_.driver, resumeWalTableInput_->text(), resumeWalTxnInput_->text());
        runSqlAction(trText(QStringLiteral("正在执行 RESUME WAL")),
                     sql,
                     trText(QStringLiteral("完成")));
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void TimeSeriesToolsDialog::onPreviewActiveQueries() {
    previewText(QStringLiteral("Active Queries"),
                TimeSeriesDbaBuildActiveQueriesSql(profile_.driver, activeLimitSpin_->value()),
                trText(QStringLiteral("已生成活跃查询预览")));
}

void TimeSeriesToolsDialog::onLoadActiveQueries() {
    const int limit = activeLimitSpin_->value();
    const QString sql = TimeSeriesDbaBuildActiveQueriesSql(profile_.driver, limit);
    runFetchSql(trText(QStringLiteral("正在读取活跃查询")),
                QStringLiteral("Active Queries"),
                sql,
                std::max(200, limit),
                [this](const QueryResult &res) {
                    activeQueryEntries_ = TimeSeriesDbaParseActiveQueries(profile_.driver, res);
                    populateActiveQueriesTable(activeQueryEntries_);
                    setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                    setStatusMessage(
                        trText(QStringLiteral("已加载 %1 条活跃查询")).arg(int(activeQueryEntries_.size())));
                });
}

void TimeSeriesToolsDialog::onExecuteCancelQuery() {
    try {
        const QString sql = TimeSeriesDbaBuildCancelQuerySql(
            profile_.driver, cancelQueryIdInput_->text());
        runSqlAction(trText(QStringLiteral("正在取消查询")),
                     sql,
                     trText(QStringLiteral("完成")));
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void TimeSeriesToolsDialog::populateClusterTable(const QVector<TimeSeriesDbaNodeInfo> &nodes) {
    clusterTable_->setRowCount(int(nodes.size()));
    const QVector<Qt::Alignment> aligns{
        Qt::AlignLeft | Qt::AlignVCenter, Qt::AlignLeft | Qt::AlignVCenter, Qt::AlignCenter};
    for (int r = 0; r < int(nodes.size()); ++r) {
        const auto &n = nodes.at(r);
        setRowValues(clusterTable_, r,
                     QStringList{n.nodeId, n.role, n.status, n.address, n.version, n.detail},
                     aligns);
    }
}

void TimeSeriesToolsDialog::populateStorageTable(const QVector<TimeSeriesDbaTableInfo> &tables) {
    storageTable_->setRowCount(int(tables.size()));
    const QVector<Qt::Alignment> aligns{
        Qt::AlignLeft | Qt::AlignVCenter, Qt::AlignLeft | Qt::AlignVCenter,
        Qt::AlignCenter, Qt::AlignCenter};
    for (int r = 0; r < int(tables.size()); ++r) {
        const auto &t = tables.at(r);
        const QString wal = t.walEnabled ? trText(QStringLiteral("是")) : trText(QStringLiteral("否"));
        setRowValues(storageTable_, r,
                     QStringList{t.name, t.storageEngine, t.partitionBy, wal,
                                 t.designatedTimestamp, t.ttlOrRetention, t.detail},
                     aligns);
    }
}

void TimeSeriesToolsDialog::populateTtlTable(const QVector<TimeSeriesDbaTtlPolicy> &policies) {
    ttlTable_->setRowCount(int(policies.size()));
    const QVector<Qt::Alignment> aligns{
        Qt::AlignLeft | Qt::AlignVCenter, Qt::AlignLeft | Qt::AlignVCenter,
        Qt::AlignCenter, Qt::AlignLeft | Qt::AlignVCenter, Qt::AlignCenter};
    for (int r = 0; r < int(policies.size()); ++r) {
        const auto &p = policies.at(r);
        setRowValues(ttlTable_, r,
                     QStringList{p.scope, p.target, p.policy, p.durationExpr, p.status},
                     aligns);
    }
}

void TimeSeriesToolsDialog::populateWalTable(const QVector<TimeSeriesDbaWalOrCompactionInfo> &items) {
    walTable_->setRowCount(int(items.size()));
    const Qt::Alignment rA = Qt::AlignRight | Qt::AlignVCenter;
    const QVector<Qt::Alignment> aligns{
        Qt::AlignLeft | Qt::AlignVCenter, Qt::AlignCenter, rA, rA,
        Qt::AlignLeft | Qt::AlignVCenter, Qt::AlignLeft | Qt::AlignVCenter};
    for (int r = 0; r < int(items.size()); ++r) {
        const auto &item = items.at(r);
        setRowValues(walTable_, r,
                     QStringList{item.target, item.state,
                                 QString::number(item.sequencerTxn),
                                 QString::number(item.writerTxn),
                                 item.errorTag, item.errorMessage},
                     aligns);
    }
}

void TimeSeriesToolsDialog::populateActiveQueriesTable(
    const QVector<TimeSeriesDbaActiveQueryInfo> &queries) {
    activeQueriesTable_->setRowCount(int(queries.size()));
    const QVector<Qt::Alignment> aligns{
        Qt::AlignLeft | Qt::AlignVCenter, Qt::AlignLeft | Qt::AlignVCenter,
        Qt::AlignCenter, Qt::AlignLeft | Qt::AlignVCenter,
        Qt::AlignLeft | Qt::AlignVCenter, Qt::AlignLeft | Qt::AlignVCenter};
    for (int r = 0; r < int(queries.size()); ++r) {
        const auto &q = queries.at(r);
        setRowValues(activeQueriesTable_, r,
                     QStringList{q.queryId, q.user, q.state, q.elapsed,
                                 q.clientAddress, q.sqlOrQuery.simplified().left(200)},
                     aligns);
    }
}

} // namespace quesail::ui
