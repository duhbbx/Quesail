// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "search_tools_dialog.hpp"

#include "quesail/i18n.hpp"
#include "select.hpp"
#include "theme_style.hpp"

#include <QAbstractItemView>
#include <QApplication>
#include <QClipboard>
#include <QFontDatabase>
#include <QFormLayout>
#include <QFrame>
#include <QGridLayout>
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

#include <stdexcept>
#include <utility>

namespace quesail::ui {
namespace {

QString formatBytes(qint64 bytes) {
    if (bytes <= 0) return QStringLiteral("0 B");
    const double kb = double(bytes) / 1024.0;
    if (kb < 1024.0) return QStringLiteral("%1 KB").arg(QString::number(kb, 'f', 1));
    const double mb = kb / 1024.0;
    if (mb < 1024.0) return QStringLiteral("%1 MB").arg(QString::number(mb, 'f', 2));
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

QLabel *makeDataValueLabel(const QString &initialText, QWidget *parent) {
    auto *label = new QLabel(initialText, parent);
    label->setProperty("i18nSkip", true);
    applyRelativeFont(label, 1, true);
    return label;
}

QVBoxLayout *makeCardLayout(QFrame *card, const QString &title = {}) {
    auto *layout = new QVBoxLayout(card);
    layout->setContentsMargins(16, 16, 16, 16);
    layout->setSpacing(12);
    if (!title.isEmpty()) layout->addWidget(makeSectionTitle(title, card));
    return layout;
}

QFormLayout *makeAlignedForm() {
    auto *form = new QFormLayout();
    form->setHorizontalSpacing(12);
    form->setVerticalSpacing(8);
    return form;
}

void setRowValues(QTableWidget *table, int row, const QStringList &values,
                  const QVector<Qt::Alignment> &aligns = {}) {
    for (int c = 0; c < int(values.size()); ++c) {
        const Qt::Alignment align = (c < int(aligns.size())) ? aligns.at(c) : (Qt::AlignLeft | Qt::AlignVCenter);
        table->setItem(row, c, makeTextItem(values.at(c), align));
    }
}

template <typename Fn>
PushButton *makeActionBtn(const QString &text, const QString &objectName, QWidget *parent,
                          Fn &&onClick, bool primary = false, bool enabled = true) {
    auto *btn = new PushButton(text, parent);
    if (!objectName.isEmpty()) btn->setObjectName(objectName);
    if (primary) btn->setProperty("primary", true);
    btn->setEnabled(enabled);
    QObject::connect(btn, &PushButton::clicked, parent, std::forward<Fn>(onClick));
    return btn;
}

QString connectionSubtitle(const ConnectionProfile &profile) {
    const QString host = profile.host.trimmed().isEmpty() ? QStringLiteral("127.0.0.1") : profile.host.trimmed();
    const int port = (profile.port > 0) ? profile.port : SearchDbaDefaultPort(SearchDbaResolveEngine(profile.driver));
    const QString name = profile.name.trimmed().isEmpty() ? host : profile.name.trimmed();
    const QString user = profile.user.trimmed();
    if (!user.isEmpty()) return QStringLiteral("%1  ·  %2@%3:%4").arg(name, user, host).arg(port);
    return QStringLiteral("%1  ·  %2:%3").arg(name, host).arg(port);
}

QString statusKindForClusterHealth(const QString &status) {
    const QString lower = status.trimmed().toLower();
    if (lower == QStringLiteral("green") || lower == QStringLiteral("available")) return QStringLiteral("success");
    if (lower == QStringLiteral("yellow")) return QStringLiteral("warning");
    if (lower == QStringLiteral("red")) return QStringLiteral("danger");
    return QStringLiteral("default");
}

} // namespace

SearchToolsDialog::SearchToolsDialog(const ConnectionProfile &profile, QWidget *parent)
    : Dialog(parent), profile_(profile), engine_(SearchDbaResolveEngine(profile.driver)) {
    setAttribute(Qt::WA_DeleteOnClose, true);
    setObjectName(QStringLiteral("searchToolsDialog"));
    setWindowTitle(trText(QStringLiteral("搜索服务 DBA 运维工具箱")));
    resize(1020, 700);
    setMinimumSize(860, 580);
    buildUi();
    applyTheme(this);
    bindThemeRefresh(this, [this] { refreshThemeStyles(); });
    refreshThemeStyles();
    setStatusMessage(trText(QStringLiteral("就绪")));
}

SearchToolsDialog::~SearchToolsDialog() {
    if (activeCancel_) activeCancel_->store(true);
}

void SearchToolsDialog::buildUi() {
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
    sidebar_->setObjectName(QStringLiteral("searchDbaSidebar"));
    sidebar_->setFixedWidth(216);
    sidebar_->addItems(QStringList{
        trText(QStringLiteral("集群健康与未分配分片")),
        trText(QStringLiteral("节点水位与 JVM 熔断")),
        trText(QStringLiteral("索引生命周期与 Segment 维护")),
        trText(QStringLiteral("Snapshot 快照仓库向导"))
    });
    topLayout->addWidget(sidebar_);

    pages_ = new QStackedWidget(topPane);
    pages_->setObjectName(QStringLiteral("searchDbaPages"));
    pages_->addWidget(buildHealthAndShardsPage());
    pages_->addWidget(buildNodesAndJvmPage());
    pages_->addWidget(buildLifecycleAndSegmentPage());
    pages_->addWidget(buildSnapshotPage());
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

QFrame *SearchToolsDialog::makeCard(QWidget *parent) {
    auto *card = new QFrame(parent);
    styleCardPanel(card);
    cards_.append(card);
    return card;
}

QWidget *SearchToolsDialog::wrapInScrollPage(QWidget *content) {
    auto *scroll = new QScrollArea(pages_);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    scroll->setWidget(content);
    return scroll;
}

QTableWidget *SearchToolsDialog::makeStyledTable(const QStringList &headers, const QVector<int> &widths,
                                                 const QString &objectName, QWidget *parent) {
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
        if (widths.at(i) > 0) table->setColumnWidth(i, widths.at(i));
    }
    return table;
}

QWidget *SearchToolsDialog::buildHeaderCard() {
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
    auto *title = new QLabel(trText(QStringLiteral("搜索服务 DBA 运维工具箱")), card);
    applyRelativeFont(title, 3, true);
    textCol->addWidget(title);

    auto *subtitle = new QLabel(connectionSubtitle(profile_), card);
    subtitle->setProperty("i18nSkip", true);
    subtitle->setProperty("muted", true);
    textCol->addWidget(subtitle);
    layout->addLayout(textCol, 1);

    engineBadge_ = makeBadgeLabel(SearchDbaEngineLabel(engine_), QStringLiteral("info"), card);
    engineBadge_->setObjectName(QStringLiteral("searchDbaEngineBadge"));
    engineBadge_->setProperty("i18nSkip", true);
    layout->addWidget(engineBadge_);

    statusBadge_ = makeBadgeLabel(trText(QStringLiteral("就绪")), QStringLiteral("default"), card);
    statusBadge_->setObjectName(QStringLiteral("searchDbaStatusBadge"));
    layout->addWidget(statusBadge_);

    refreshStatusBtn_ = makeActionBtn(trText(QStringLiteral("刷新状态")),
                                      QStringLiteral("searchDbaRefreshStatusBtn"), card,
                                      [this] { onRefreshStatus(); });
    layout->addWidget(refreshStatusBtn_);
    return card;
}

QWidget *SearchToolsDialog::buildHealthAndShardsPage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(0, 0, 4, 0);
    pageLayout->setSpacing(12);
    const bool liveRest = SearchDbaSupportsLiveRest(profile_.driver);

    auto *healthCard = makeCard(container);
    auto *hLayout = makeCardLayout(healthCard);
    auto *hHeader = new QHBoxLayout();
    hHeader->addWidget(makeSectionTitle(trText(QStringLiteral("集群健康概况")), healthCard));
    hHeader->addStretch(1);
    hHeader->addWidget(makeActionBtn(trText(QStringLiteral("预览请求")),
                                     QStringLiteral("searchDbaPreviewHealthBtn"), healthCard,
                                     [this] { onPreviewHealth(); }));
    healthLoadBtn_ = makeActionBtn(trText(QStringLiteral("查询健康")), {}, healthCard,
                                   [this] { onLoadHealth(); }, true, liveRest);
    hHeader->addWidget(healthLoadBtn_);
    hLayout->addLayout(hHeader);

    auto *metrics = new QGridLayout();
    metrics->setHorizontalSpacing(20);
    metrics->setVerticalSpacing(6);
    healthClusterVal_ = makeDataValueLabel(QStringLiteral("-"), healthCard);
    healthNodesVal_ = makeDataValueLabel(QStringLiteral("-"), healthCard);
    healthActiveShardsVal_ = makeDataValueLabel(QStringLiteral("-"), healthCard);
    healthUnassignedVal_ = makeDataValueLabel(QStringLiteral("-"), healthCard);
    healthPendingVal_ = makeDataValueLabel(QStringLiteral("-"), healthCard);
    healthActivePctVal_ = makeDataValueLabel(QStringLiteral("-"), healthCard);
    metrics->addWidget(new QLabel(trText(QStringLiteral("集群名称")), healthCard), 0, 0);
    metrics->addWidget(healthClusterVal_, 1, 0);
    metrics->addWidget(new QLabel(trText(QStringLiteral("节点 / 数据节点")), healthCard), 0, 1);
    metrics->addWidget(healthNodesVal_, 1, 1);
    metrics->addWidget(new QLabel(trText(QStringLiteral("活跃分片")), healthCard), 0, 2);
    metrics->addWidget(healthActiveShardsVal_, 1, 2);
    metrics->addWidget(new QLabel(trText(QStringLiteral("未分配分片")), healthCard), 0, 3);
    metrics->addWidget(healthUnassignedVal_, 1, 3);
    metrics->addWidget(new QLabel(trText(QStringLiteral("挂起任务")), healthCard), 0, 4);
    metrics->addWidget(healthPendingVal_, 1, 4);
    metrics->addWidget(new QLabel(trText(QStringLiteral("活跃分片占比")), healthCard), 0, 5);
    metrics->addWidget(healthActivePctVal_, 1, 5);
    hLayout->addLayout(metrics);
    pageLayout->addWidget(healthCard);

    auto *shardsCard = makeCard(container);
    auto *sLayout = makeCardLayout(shardsCard, trText(QStringLiteral("分片分布与未分配列表")));
    auto *sFilterRow = new QHBoxLayout();
    shardIndexInput_ = new TextInput(shardsCard);
    shardIndexInput_->setPlaceholderText(trText(QStringLiteral("可选索引过滤（支持 * 通配）")));
    shardUnassignedOnlyCheck_ = new CheckBox(trText(QStringLiteral("仅显示未分配分片")), shardsCard);
    shardUnassignedOnlyCheck_->setChecked(true);
    sFilterRow->addWidget(new QLabel(trText(QStringLiteral("索引")), shardsCard));
    sFilterRow->addWidget(shardIndexInput_, 1);
    sFilterRow->addWidget(shardUnassignedOnlyCheck_);
    sFilterRow->addWidget(makeActionBtn(trText(QStringLiteral("预览请求")),
                                        QStringLiteral("searchDbaPreviewShardsBtn"), shardsCard,
                                        [this] { onPreviewShards(); }));
    shardsLoadBtn_ = makeActionBtn(trText(QStringLiteral("加载分片")), {}, shardsCard,
                                   [this] { onLoadShards(); }, false, liveRest);
    sFilterRow->addWidget(shardsLoadBtn_);
    sLayout->addLayout(sFilterRow);

    shardsTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("索引")), trText(QStringLiteral("分片")),
                    trText(QStringLiteral("主/副")), trText(QStringLiteral("状态")),
                    trText(QStringLiteral("文档数")), trText(QStringLiteral("存储")),
                    trText(QStringLiteral("节点")), trText(QStringLiteral("未分配原因"))},
        QVector<int>{180, 56, 56, 100, 80, 80, 120, 180}, QStringLiteral("searchDbaShardsTable"), shardsCard);
    shardsTable_->setMinimumHeight(150);
    connect(shardsTable_, &QTableWidget::cellClicked, this, [this](int row, int) {
        if (row < 0 || row >= int(shardEntries_.size())) return;
        const auto &sh = shardEntries_.at(row);
        explainIndexInput_->setText(sh.index);
        explainShardSpin_->setValue(sh.shard.toInt());
        explainPrimaryCheck_->setChecked(sh.prirep.compare(QStringLiteral("p"), Qt::CaseInsensitive) == 0);
    });
    sLayout->addWidget(shardsTable_);
    pageLayout->addWidget(shardsCard);

    auto *exCard = makeCard(container);
    auto *exLayout = makeCardLayout(exCard, trText(QStringLiteral("分配解释与重路由预览")));
    auto *exForm = makeAlignedForm();
    explainIndexInput_ = new TextInput(exCard);
    explainIndexInput_->setPlaceholderText(QStringLiteral("logs-2026.01"));
    explainShardSpin_ = new NumberInput(exCard);
    explainShardSpin_->setRange(0, 10000);
    explainPrimaryCheck_ = new CheckBox(trText(QStringLiteral("主分片 (Primary)")), exCard);
    auto *shardRow = new QHBoxLayout();
    shardRow->addWidget(explainShardSpin_);
    shardRow->addWidget(explainPrimaryCheck_);
    shardRow->addStretch(1);

    rerouteCmdSelect_ = new Select(exCard);
    rerouteCmdSelect_->addItem(trText(QStringLiteral("重试失败分配 (retry_failed)")), QStringLiteral("retry_failed"));
    rerouteCmdSelect_->addItem(trText(QStringLiteral("分配副本分片 (allocate_replica)")), QStringLiteral("allocate_replica"));
    rerouteCmdSelect_->addItem(trText(QStringLiteral("迁移分片 (move)")), QStringLiteral("move"));
    rerouteCmdSelect_->addItem(trText(QStringLiteral("分配空主分片 (高风险)")), QStringLiteral("allocate_empty_primary"));
    rerouteCmdSelect_->addItem(trText(QStringLiteral("分配过期主分片 (高风险)")), QStringLiteral("allocate_stale_primary"));
    rerouteNodeInput_ = new TextInput(exCard);
    rerouteNodeInput_->setPlaceholderText(trText(QStringLiteral("目标节点名称（move/allocate 必填）")));
    rerouteAllowPrimaryCheck_ = new CheckBox(trText(QStringLiteral("确认允许主分片强制分配（可能导致数据丢失）")), exCard);

    exForm->addRow(trText(QStringLiteral("索引名称")), explainIndexInput_);
    exForm->addRow(trText(QStringLiteral("分片编号")), shardRow);
    exForm->addRow(trText(QStringLiteral("重路由命令")), rerouteCmdSelect_);
    exForm->addRow(trText(QStringLiteral("目标节点")), rerouteNodeInput_);
    exForm->addRow(QString{}, rerouteAllowPrimaryCheck_);
    exLayout->addLayout(exForm);

    auto *exBtnRow = new QHBoxLayout();
    exBtnRow->addStretch(1);
    exBtnRow->addWidget(makeActionBtn(trText(QStringLiteral("预览解释请求")),
                                      QStringLiteral("searchDbaPreviewExplainBtn"), exCard,
                                      [this] { onPreviewExplain(); }));
    explainLoadBtn_ = makeActionBtn(trText(QStringLiteral("执行解释")), {}, exCard,
                                    [this] { onLoadExplain(); }, false, liveRest);
    exBtnRow->addWidget(explainLoadBtn_);
    exBtnRow->addWidget(makeActionBtn(trText(QStringLiteral("预览重路由请求")),
                                      QStringLiteral("searchDbaPreviewRerouteBtn"), exCard,
                                      [this] { onPreviewReroute(); }));
    exLayout->addLayout(exBtnRow);
    pageLayout->addWidget(exCard);
    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *SearchToolsDialog::buildNodesAndJvmPage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(0, 0, 4, 0);
    pageLayout->setSpacing(12);
    const bool liveRest = SearchDbaSupportsLiveRest(profile_.driver);

    auto *nodesCard = makeCard(container);
    auto *nLayout = makeCardLayout(nodesCard);
    auto *nHeader = new QHBoxLayout();
    nHeader->addWidget(makeSectionTitle(trText(QStringLiteral("节点水位概况 (_cat/nodes)")), nodesCard));
    nHeader->addStretch(1);
    nHeader->addWidget(makeActionBtn(trText(QStringLiteral("预览请求")),
                                     QStringLiteral("searchDbaPreviewNodesBtn"), nodesCard,
                                     [this] { onPreviewNodes(); }));
    nodesLoadBtn_ = makeActionBtn(trText(QStringLiteral("加载节点水位")), {}, nodesCard,
                                  [this] { onLoadNodes(); }, true, liveRest);
    nHeader->addWidget(nodesLoadBtn_);
    nLayout->addLayout(nHeader);
    nodesTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("节点")), QStringLiteral("IP"), trText(QStringLiteral("角色")),
                    trText(QStringLiteral("堆%")), trText(QStringLiteral("内存%")), QStringLiteral("CPU%"),
                    trText(QStringLiteral("磁盘%")), trText(QStringLiteral("可用磁盘")), trText(QStringLiteral("运行时间"))},
        QVector<int>{140, 120, 72, 62, 62, 62, 68, 90, 90}, QStringLiteral("searchDbaNodesTable"), nodesCard);
    nodesTable_->setMinimumHeight(140);
    nLayout->addWidget(nodesTable_);
    pageLayout->addWidget(nodesCard);

    auto *jvmCard = makeCard(container);
    auto *jLayout = makeCardLayout(jvmCard);
    auto *jHeader = new QHBoxLayout();
    jHeader->addWidget(makeSectionTitle(trText(QStringLiteral("JVM 堆与熔断器统计 (_nodes/stats/jvm,breaker)")), jvmCard));
    jHeader->addStretch(1);
    jHeader->addWidget(makeActionBtn(trText(QStringLiteral("预览请求")),
                                     QStringLiteral("searchDbaPreviewJvmBtn"), jvmCard,
                                     [this] { onPreviewJvmBreakers(); }));
    jvmLoadBtn_ = makeActionBtn(trText(QStringLiteral("加载 JVM 与熔断")), {}, jvmCard,
                                [this] { onLoadJvmBreakers(); }, false, liveRest);
    jHeader->addWidget(jvmLoadBtn_);
    jLayout->addLayout(jHeader);
    jvmBreakerTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("节点")), trText(QStringLiteral("堆使用%")),
                    trText(QStringLiteral("堆已用 / 上限")), QStringLiteral("GC (Y/O)"),
                    trText(QStringLiteral("熔断器")), trText(QStringLiteral("估算 / 限额")),
                    trText(QStringLiteral("触发次数"))},
        QVector<int>{130, 72, 150, 100, 130, 150, 72}, QStringLiteral("searchDbaJvmBreakerTable"), jvmCard);
    jvmBreakerTable_->setMinimumHeight(150);
    jLayout->addWidget(jvmBreakerTable_);
    pageLayout->addWidget(jvmCard);

    auto *wmCard = makeCard(container);
    auto *wLayout = makeCardLayout(wmCard, trText(QStringLiteral("磁盘水位阈值设置预览")));
    auto *wForm = makeAlignedForm();
    watermarkLowInput_ = new TextInput(QStringLiteral("85%"), wmCard);
    watermarkHighInput_ = new TextInput(QStringLiteral("90%"), wmCard);
    watermarkFloodInput_ = new TextInput(QStringLiteral("95%"), wmCard);
    watermarkPersistentCheck_ = new CheckBox(trText(QStringLiteral("写入 persistent（重启保留）")), wmCard);
    watermarkPersistentCheck_->setChecked(true);
    watermarkRebalanceSelect_ = new Select(wmCard);
    for (const QString &opt : QStringList{QStringLiteral("all"), QStringLiteral("primaries"),
                                          QStringLiteral("replicas"), QStringLiteral("none")}) {
        watermarkRebalanceSelect_->addItem(opt, opt);
    }
    wForm->addRow(trText(QStringLiteral("低水位 (low)")), watermarkLowInput_);
    wForm->addRow(trText(QStringLiteral("高水位 (high)")), watermarkHighInput_);
    wForm->addRow(trText(QStringLiteral("洪泛水位 (flood_stage)")), watermarkFloodInput_);
    wForm->addRow(trText(QStringLiteral("分配策略")), watermarkRebalanceSelect_);
    wForm->addRow(QString{}, watermarkPersistentCheck_);
    wLayout->addLayout(wForm);

    auto *wBtnRow = new QHBoxLayout();
    wBtnRow->addStretch(1);
    wBtnRow->addWidget(makeActionBtn(trText(QStringLiteral("预览水位配置")),
                                     QStringLiteral("searchDbaPreviewWatermarkBtn"), wmCard,
                                     [this] { onPreviewWatermarkSettings(); }));
    wLayout->addLayout(wBtnRow);
    pageLayout->addWidget(wmCard);
    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *SearchToolsDialog::buildLifecycleAndSegmentPage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(0, 0, 4, 0);
    pageLayout->setSpacing(12);
    const bool liveRest = SearchDbaSupportsLiveRest(profile_.driver);
    const QString policyTitle = SearchDbaIsOpenSearchLike(engine_)
        ? trText(QStringLiteral("OpenSearch ISM 生命周期策略 (_plugins/_ism/policies)"))
        : trText(QStringLiteral("ILM 索引生命周期策略 (_ilm/policy)"));

    auto *policyCard = makeCard(container);
    auto *pLayout = makeCardLayout(policyCard);
    auto *pHeader = new QHBoxLayout();
    pHeader->addWidget(makeSectionTitle(policyTitle, policyCard));
    pHeader->addStretch(1);
    pHeader->addWidget(makeActionBtn(trText(QStringLiteral("预览列表请求")),
                                     QStringLiteral("searchDbaPreviewPolicyListBtn"), policyCard,
                                     [this] { onPreviewLifecycleList(); }));
    lifecycleLoadBtn_ = makeActionBtn(trText(QStringLiteral("加载策略")), {}, policyCard,
                                      [this] { onLoadLifecyclePolicies(); }, true, liveRest);
    pHeader->addWidget(lifecycleLoadBtn_);
    pLayout->addLayout(pHeader);
    lifecycleTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("策略名称")), trText(QStringLiteral("类型")),
                    trText(QStringLiteral("版本")), trText(QStringLiteral("阶段流程")),
                    trText(QStringLiteral("更新时间"))},
        QVector<int>{170, 64, 64, 240, 140}, QStringLiteral("searchDbaLifecycleTable"), policyCard);
    lifecycleTable_->setMinimumHeight(110);
    pLayout->addWidget(lifecycleTable_);

    auto *pForm = makeAlignedForm();
    policyNameInput_ = new TextInput(QStringLiteral("logs-lifecycle-policy"), policyCard);
    policyRolloverDaysSpin_ = new NumberInput(policyCard);
    policyRolloverDaysSpin_->setRange(1, 3650);
    policyRolloverDaysSpin_->setValue(7);
    policyRolloverSizeSpin_ = new NumberInput(policyCard);
    policyRolloverSizeSpin_->setRange(1, 10000);
    policyRolloverSizeSpin_->setValue(50);
    policyDeleteDaysSpin_ = new NumberInput(policyCard);
    policyDeleteDaysSpin_->setRange(1, 36500);
    policyDeleteDaysSpin_->setValue(30);
    pForm->addRow(trText(QStringLiteral("策略名称")), policyNameInput_);
    pForm->addRow(trText(QStringLiteral("滚动周期 (天)")), policyRolloverDaysSpin_);
    pForm->addRow(trText(QStringLiteral("滚动分片大小 (GB)")), policyRolloverSizeSpin_);
    pForm->addRow(trText(QStringLiteral("删除保留 (天)")), policyDeleteDaysSpin_);
    pLayout->addLayout(pForm);
    auto *pBtnRow = new QHBoxLayout();
    pBtnRow->addStretch(1);
    pBtnRow->addWidget(makeActionBtn(trText(QStringLiteral("预览策略创建请求")),
                                     QStringLiteral("searchDbaPreviewPolicyPutBtn"), policyCard,
                                     [this] { onPreviewLifecyclePut(); }));
    pLayout->addLayout(pBtnRow);
    pageLayout->addWidget(policyCard);

    auto *segCard = makeCard(container);
    auto *segLayout = makeCardLayout(segCard, trText(QStringLiteral("Segment 维护 (_forcemerge / _refresh)")));
    auto *segForm = makeAlignedForm();
    segmentIndexInput_ = new TextInput(QStringLiteral("logs-*"), segCard);
    segmentMaxSpin_ = new NumberInput(segCard);
    segmentMaxSpin_->setRange(1, 100);
    segmentMaxSpin_->setValue(1);
    segmentExpungeCheck_ = new CheckBox(trText(QStringLiteral("仅清理已删除文档 (only_expunge_deletes)")), segCard);
    segForm->addRow(trText(QStringLiteral("目标索引")), segmentIndexInput_);
    segForm->addRow(trText(QStringLiteral("最大 Segment 数")), segmentMaxSpin_);
    segForm->addRow(QString{}, segmentExpungeCheck_);
    segLayout->addLayout(segForm);
    auto *segBtnRow = new QHBoxLayout();
    segBtnRow->addStretch(1);
    segBtnRow->addWidget(makeActionBtn(trText(QStringLiteral("预览 ForceMerge")),
                                       QStringLiteral("searchDbaPreviewForceMergeBtn"), segCard,
                                       [this] { onPreviewForceMerge(); }));
    segBtnRow->addWidget(makeActionBtn(trText(QStringLiteral("预览 Refresh")),
                                       QStringLiteral("searchDbaPreviewRefreshBtn"), segCard,
                                       [this] { onPreviewRefresh(); }));
    segLayout->addLayout(segBtnRow);
    pageLayout->addWidget(segCard);

    auto *slowCard = makeCard(container);
    auto *slowLayout = makeCardLayout(slowCard, trText(QStringLiteral("慢日志阈值配置生成器 (_settings)")));
    auto *slowForm = makeAlignedForm();
    slowlogIndexInput_ = new TextInput(QStringLiteral("logs-*"), slowCard);
    slowlogQueryWarnInput_ = new TextInput(QStringLiteral("10s"), slowCard);
    slowlogQueryInfoInput_ = new TextInput(QStringLiteral("5s"), slowCard);
    slowlogFetchWarnInput_ = new TextInput(QStringLiteral("1s"), slowCard);
    slowlogIndexWarnInput_ = new TextInput(QStringLiteral("10s"), slowCard);
    slowlogIndexInfoInput_ = new TextInput(QStringLiteral("5s"), slowCard);
    slowForm->addRow(trText(QStringLiteral("目标索引")), slowlogIndexInput_);
    slowForm->addRow(trText(QStringLiteral("查询 Warn 阈值")), slowlogQueryWarnInput_);
    slowForm->addRow(trText(QStringLiteral("查询 Info 阈值")), slowlogQueryInfoInput_);
    slowForm->addRow(trText(QStringLiteral("Fetch Warn 阈值")), slowlogFetchWarnInput_);
    slowForm->addRow(trText(QStringLiteral("写入 Warn 阈值")), slowlogIndexWarnInput_);
    slowForm->addRow(trText(QStringLiteral("写入 Info 阈值")), slowlogIndexInfoInput_);
    slowLayout->addLayout(slowForm);
    auto *slowBtnRow = new QHBoxLayout();
    slowBtnRow->addStretch(1);
    slowBtnRow->addWidget(makeActionBtn(trText(QStringLiteral("预览慢日志配置")),
                                        QStringLiteral("searchDbaPreviewSlowlogBtn"), slowCard,
                                        [this] { onPreviewSlowlogSettings(); }));
    slowLayout->addLayout(slowBtnRow);
    pageLayout->addWidget(slowCard);
    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *SearchToolsDialog::buildSnapshotPage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(0, 0, 4, 0);
    pageLayout->setSpacing(12);
    const bool liveRest = SearchDbaSupportsLiveRest(profile_.driver);

    auto *repoCard = makeCard(container);
    auto *rLayout = makeCardLayout(repoCard);
    auto *rHeader = new QHBoxLayout();
    rHeader->addWidget(makeSectionTitle(trText(QStringLiteral("快照仓库管理 (_snapshot)")), repoCard));
    rHeader->addStretch(1);
    rHeader->addWidget(makeActionBtn(trText(QStringLiteral("预览仓库列表")),
                                     QStringLiteral("searchDbaPreviewRepoListBtn"), repoCard,
                                     [this] { onPreviewSnapshotRepos(); }));
    repoLoadBtn_ = makeActionBtn(trText(QStringLiteral("加载仓库")), {}, repoCard,
                                 [this] { onLoadSnapshotRepos(); }, true, liveRest);
    rHeader->addWidget(repoLoadBtn_);
    rLayout->addLayout(rHeader);
    snapshotRepoTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("仓库名称")), trText(QStringLiteral("类型")),
                    trText(QStringLiteral("压缩")), trText(QStringLiteral("路径 / Bucket"))},
        QVector<int>{160, 72, 64, 320}, QStringLiteral("searchDbaSnapshotRepoTable"), repoCard);
    snapshotRepoTable_->setMinimumHeight(100);
    rLayout->addWidget(snapshotRepoTable_);

    auto *rForm = makeAlignedForm();
    snapRepoNameInput_ = new TextInput(QStringLiteral("backup_repo"), repoCard);
    snapRepoTypeSelect_ = new Select(repoCard);
    snapRepoTypeSelect_->addItem(trText(QStringLiteral("文件系统 (fs)")), QStringLiteral("fs"));
    snapRepoTypeSelect_->addItem(trText(QStringLiteral("Amazon S3 / 兼容对象存储 (s3)")), QStringLiteral("s3"));
    snapRepoTypeSelect_->addItem(trText(QStringLiteral("Google Cloud Storage (gcs)")), QStringLiteral("gcs"));
    snapRepoTypeSelect_->addItem(trText(QStringLiteral("Azure Blob (azure)")), QStringLiteral("azure"));
    snapRepoLocationInput_ = new TextInput(QStringLiteral("/mnt/es-snapshots"), repoCard);
    snapRepoCompressCheck_ = new CheckBox(trText(QStringLiteral("启用快照压缩 (compress)")), repoCard);
    snapRepoCompressCheck_->setChecked(true);
    rForm->addRow(trText(QStringLiteral("仓库名称")), snapRepoNameInput_);
    rForm->addRow(trText(QStringLiteral("仓库类型")), snapRepoTypeSelect_);
    rForm->addRow(trText(QStringLiteral("路径 / Bucket")), snapRepoLocationInput_);
    rForm->addRow(QString{}, snapRepoCompressCheck_);
    rLayout->addLayout(rForm);

    auto *rBtnRow = new QHBoxLayout();
    auto *secNote = new QLabel(trText(QStringLiteral("提示：云存储凭证必须通过集群 keystore 配置，预览命令绝不包含密码或密钥")), repoCard);
    secNote->setProperty("muted", true);
    rBtnRow->addWidget(secNote, 1);
    rBtnRow->addWidget(makeActionBtn(trText(QStringLiteral("预览注册仓库")),
                                     QStringLiteral("searchDbaPreviewRepoRegBtn"), repoCard,
                                     [this] { onPreviewRegisterRepo(); }));
    rLayout->addLayout(rBtnRow);
    pageLayout->addWidget(repoCard);

    auto *snapCard = makeCard(container);
    auto *sLayout = makeCardLayout(snapCard);
    auto *sHeader = new QHBoxLayout();
    sHeader->addWidget(makeSectionTitle(trText(QStringLiteral("快照创建与恢复向导")), snapCard));
    sHeader->addStretch(1);
    sHeader->addWidget(makeActionBtn(trText(QStringLiteral("预览快照列表")),
                                     QStringLiteral("searchDbaPreviewSnapListBtn"), snapCard,
                                     [this] { onPreviewSnapshots(); }));
    snapshotLoadBtn_ = makeActionBtn(trText(QStringLiteral("加载快照")), {}, snapCard,
                                     [this] { onLoadSnapshots(); }, false, liveRest);
    sHeader->addWidget(snapshotLoadBtn_);
    sLayout->addLayout(sHeader);
    snapshotTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("快照名称")), trText(QStringLiteral("状态")),
                    trText(QStringLiteral("索引数")), trText(QStringLiteral("分片 (成功/失败)")),
                    trText(QStringLiteral("耗时 (ms)")), trText(QStringLiteral("开始时间"))},
        QVector<int>{170, 90, 68, 120, 86, 150}, QStringLiteral("searchDbaSnapshotTable"), snapCard);
    snapshotTable_->setMinimumHeight(100);
    sLayout->addWidget(snapshotTable_);

    auto *sForm = makeAlignedForm();
    snapNameInput_ = new TextInput(QStringLiteral("snap_20260101"), snapCard);
    snapIndicesInput_ = new TextInput(snapCard);
    snapIndicesInput_->setPlaceholderText(trText(QStringLiteral("可选，留空表示全集群索引（如 logs-*）")));
    snapIgnoreUnavailCheck_ = new CheckBox(trText(QStringLiteral("忽略不可用索引 (ignore_unavailable)")), snapCard);
    snapIgnoreUnavailCheck_->setChecked(true);
    snapGlobalStateCheck_ = new CheckBox(trText(QStringLiteral("包含全局集群状态 (include_global_state)")), snapCard);
    snapWaitCheck_ = new CheckBox(trText(QStringLiteral("等待操作完成 (wait_for_completion)")), snapCard);
    snapRenamePatInput_ = new TextInput(snapCard);
    snapRenamePatInput_->setPlaceholderText(QStringLiteral("logs-(.+)"));
    snapRenameRepInput_ = new TextInput(snapCard);
    snapRenameRepInput_->setPlaceholderText(QStringLiteral("restored-logs-$1"));
    snapRestoreRateInput_ = new TextInput(snapCard);
    snapRestoreRateInput_->setPlaceholderText(QStringLiteral("40mb"));
    sForm->addRow(trText(QStringLiteral("快照名称")), snapNameInput_);
    sForm->addRow(trText(QStringLiteral("目标索引")), snapIndicesInput_);
    sForm->addRow(QString{}, snapIgnoreUnavailCheck_);
    sForm->addRow(QString{}, snapGlobalStateCheck_);
    sForm->addRow(QString{}, snapWaitCheck_);
    sForm->addRow(trText(QStringLiteral("恢复重命名正则")), snapRenamePatInput_);
    sForm->addRow(trText(QStringLiteral("恢复重命名模板")), snapRenameRepInput_);
    sForm->addRow(trText(QStringLiteral("恢复限速")), snapRestoreRateInput_);
    sLayout->addLayout(sForm);

    auto *sBtnRow = new QHBoxLayout();
    sBtnRow->addStretch(1);
    sBtnRow->addWidget(makeActionBtn(trText(QStringLiteral("预览创建快照")),
                                     QStringLiteral("searchDbaPreviewSnapCreateBtn"), snapCard,
                                     [this] { onPreviewCreateSnapshot(); }));
    sBtnRow->addWidget(makeActionBtn(trText(QStringLiteral("预览恢复快照")),
                                     QStringLiteral("searchDbaPreviewSnapRestoreBtn"), snapCard,
                                     [this] { onPreviewRestoreSnapshot(); }));
    sLayout->addLayout(sBtnRow);
    pageLayout->addWidget(snapCard);
    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *SearchToolsDialog::buildConsoleCard() {
    auto *card = makeCard(this);
    auto *layout = new QVBoxLayout(card);
    layout->setContentsMargins(14, 10, 14, 10);
    layout->setSpacing(6);

    auto *header = new QHBoxLayout();
    auto *title = new QLabel(trText(QStringLiteral("执行日志与请求预览")), card);
    applyRelativeFont(title, 0, true);
    header->addWidget(title);
    header->addStretch(1);
    header->addWidget(makeActionBtn(trText(QStringLiteral("复制")), {}, card, [this] {
        if (auto *cb = QApplication::clipboard()) cb->setText(consoleOutput_->toPlainText());
        setStatusMessage(trText(QStringLiteral("已复制到剪贴板")));
    }));
    header->addWidget(makeActionBtn(trText(QStringLiteral("清空")), {}, card, [this] {
        consoleOutput_->clear();
    }));
    layout->addLayout(header);

    consoleOutput_ = new MultiLineInput(card);
    consoleOutput_->setObjectName(QStringLiteral("searchDbaConsole"));
    consoleOutput_->setReadOnly(true);
    consoleOutput_->setProperty("i18nSkip", true);
    consoleOutput_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    layout->addWidget(consoleOutput_, 1);
    return card;
}

QWidget *SearchToolsDialog::buildFooterBar() {
    auto *bar = new QWidget(this);
    auto *layout = new QHBoxLayout(bar);
    layout->setContentsMargins(2, 0, 2, 0);
    layout->setSpacing(8);
    footerStatus_ = new SingleLineStatusLabel(bar);
    footerStatus_->setObjectName(QStringLiteral("searchDbaStatusLabel"));
    footerStatus_->setProperty("i18nSkip", true);
    layout->addWidget(footerStatus_, 1);
    cancelBtn_ = makeActionBtn(trText(QStringLiteral("取消任务")), {}, bar, [this] { cancelActiveTask(); }, false, false);
    layout->addWidget(cancelBtn_);
    closeBtn_ = makeActionBtn(trText(QStringLiteral("关闭")), {}, bar, [this] { close(); });
    layout->addWidget(closeBtn_);
    return bar;
}

void SearchToolsDialog::refreshThemeStyles() {
    applyTheme(this);
    for (int i = 0; i < int(cards_.size()); ++i) {
        QFrame *card = cards_.at(i);
        if (!card) continue;
        styleCardPanel(card);
        if (auto *st = card->style()) {
            st->unpolish(card);
            st->polish(card);
        }
        card->update();
    }
}

void SearchToolsDialog::switchToPage(int index) {
    if (sidebar_ && pages_ && index >= 0 && index < pages_->count()) {
        sidebar_->setCurrentRow(index);
        pages_->setCurrentIndex(index);
    }
}

int SearchToolsDialog::currentPageIndex() const { return pages_ ? pages_->currentIndex() : -1; }
QString SearchToolsDialog::consoleText() const { return consoleOutput_ ? consoleOutput_->toPlainText() : QString{}; }

void SearchToolsDialog::setExplainFormValues(const QString &indexName, int shardId, bool primary) {
    if (explainIndexInput_) explainIndexInput_->setText(indexName);
    if (explainShardSpin_) explainShardSpin_->setValue(shardId);
    if (explainPrimaryCheck_) explainPrimaryCheck_->setChecked(primary);
}

void SearchToolsDialog::setRerouteFormValues(const QString &commandType, const QString &indexName,
                                             int shardId, const QString &nodeName, bool allowPrimary) {
    setExplainFormValues(indexName, shardId, allowPrimary);
    if (rerouteCmdSelect_) {
        const int idx = rerouteCmdSelect_->findData(commandType);
        if (idx >= 0) rerouteCmdSelect_->setCurrentIndex(idx);
    }
    if (rerouteNodeInput_) rerouteNodeInput_->setText(nodeName);
    if (rerouteAllowPrimaryCheck_) rerouteAllowPrimaryCheck_->setChecked(allowPrimary);
}

void SearchToolsDialog::setWatermarkFormValues(const QString &low, const QString &high,
                                               const QString &floodStage, bool persistent) {
    if (watermarkLowInput_) watermarkLowInput_->setText(low);
    if (watermarkHighInput_) watermarkHighInput_->setText(high);
    if (watermarkFloodInput_) watermarkFloodInput_->setText(floodStage);
    if (watermarkPersistentCheck_) watermarkPersistentCheck_->setChecked(persistent);
}

void SearchToolsDialog::setLifecycleFormValues(const QString &policyName, int rolloverDays,
                                               int rolloverSizeGb, int deleteDays) {
    if (policyNameInput_) policyNameInput_->setText(policyName);
    if (policyRolloverDaysSpin_) policyRolloverDaysSpin_->setValue(rolloverDays);
    if (policyRolloverSizeSpin_) policyRolloverSizeSpin_->setValue(rolloverSizeGb);
    if (policyDeleteDaysSpin_) policyDeleteDaysSpin_->setValue(deleteDays);
}

void SearchToolsDialog::setSegmentFormValues(const QString &indexName, int maxNumSegments, bool onlyExpungeDeletes) {
    if (segmentIndexInput_) segmentIndexInput_->setText(indexName);
    if (segmentMaxSpin_) segmentMaxSpin_->setValue(maxNumSegments);
    if (segmentExpungeCheck_) segmentExpungeCheck_->setChecked(onlyExpungeDeletes);
}

void SearchToolsDialog::setSlowlogFormValues(const QString &indexName, const QString &queryWarn,
                                             const QString &queryInfo, const QString &fetchWarn,
                                             const QString &indexWarn, const QString &indexInfo) {
    if (slowlogIndexInput_) slowlogIndexInput_->setText(indexName);
    if (slowlogQueryWarnInput_) slowlogQueryWarnInput_->setText(queryWarn);
    if (slowlogQueryInfoInput_) slowlogQueryInfoInput_->setText(queryInfo);
    if (slowlogFetchWarnInput_) slowlogFetchWarnInput_->setText(fetchWarn);
    if (slowlogIndexWarnInput_) slowlogIndexWarnInput_->setText(indexWarn);
    if (slowlogIndexInfoInput_) slowlogIndexInfoInput_->setText(indexInfo);
}

void SearchToolsDialog::setSnapshotFormValues(const QString &repoName, const QString &repoType,
                                              const QString &location, const QString &snapshotName,
                                              const QString &indices) {
    if (snapRepoNameInput_) snapRepoNameInput_->setText(repoName);
    if (snapRepoTypeSelect_) {
        const int idx = snapRepoTypeSelect_->findData(repoType);
        if (idx >= 0) snapRepoTypeSelect_->setCurrentIndex(idx);
    }
    if (snapRepoLocationInput_) snapRepoLocationInput_->setText(location);
    if (snapNameInput_) snapNameInput_->setText(snapshotName);
    if (snapIndicesInput_) snapIndicesInput_->setText(indices);
}

void SearchToolsDialog::appendConsole(const QString &text) {
    if (!consoleOutput_) return;
    if (!consoleOutput_->toPlainText().isEmpty()) consoleOutput_->appendPlainText(QString{});
    consoleOutput_->appendPlainText(SearchDbaRedactSecrets(text));
}

void SearchToolsDialog::setStatusMessage(const QString &text, const QString &tone) {
    if (footerStatus_) {
        footerStatus_->setText(text);
        setStatusLabelTone(footerStatus_, tone);
    }
}

void SearchToolsDialog::setHeaderBadge(const QString &text, const QString &kind) {
    if (!statusBadge_) return;
    statusBadge_->setText(text);
    statusBadge_->setProperty("badgeKind", kind);
    if (auto *st = statusBadge_->style()) {
        st->unpolish(statusBadge_);
        st->polish(statusBadge_);
    }
}

void SearchToolsDialog::setBusy(bool busy, const QString &message) {
    busy_ = busy;
    if (cancelBtn_) cancelBtn_->setEnabled(busy);
    if (refreshStatusBtn_) refreshStatusBtn_->setEnabled(!busy);
    const bool liveRest = SearchDbaSupportsLiveRest(profile_.driver);
    PushButton *const restButtons[] = {healthLoadBtn_, shardsLoadBtn_, explainLoadBtn_, nodesLoadBtn_,
                                       jvmLoadBtn_, lifecycleLoadBtn_, repoLoadBtn_, snapshotLoadBtn_};
    for (PushButton *btn : restButtons) {
        if (btn) btn->setEnabled(!busy && liveRest);
    }
    if (busy) {
        setHeaderBadge(trText(QStringLiteral("执行中")), QStringLiteral("warning"));
        if (!message.isEmpty()) setStatusMessage(message);
    }
}

void SearchToolsDialog::cancelActiveTask() {
    if (activeCancel_) {
        activeCancel_->store(true);
        setStatusMessage(trText(QStringLiteral("正在取消任务")), QStringLiteral("warning"));
    }
}

void SearchToolsDialog::startWorker(
    const QString &taskLabel,
    std::function<void(const Cancellation &, QPointer<SearchToolsDialog>)> task) {
    if (busy_) {
        setStatusMessage(trText(QStringLiteral("已有后台任务正在运行")), QStringLiteral("warning"));
        return;
    }
    activeCancel_ = cancellation();
    const Cancellation cancel = activeCancel_;
    QPointer<SearchToolsDialog> self(this);
    setBusy(true, taskLabel);

    QThread *thread = QThread::create([cancel, self, task = std::move(task)] {
        try {
            task(cancel, self);
        } catch (const std::exception &e) {
            const QString err = SearchDbaRedactSecrets(QString::fromUtf8(e.what()));
            if (!self.isNull()) {
                QMetaObject::invokeMethod(self.data(), [self, err] {
                    if (!self.isNull()) self->finishWorkerWithError(trText(QStringLiteral("任务异常：%1")).arg(err));
                }, Qt::QueuedConnection);
            }
        } catch (...) {
            if (!self.isNull()) {
                QMetaObject::invokeMethod(self.data(), [self] {
                    if (!self.isNull()) self->finishWorkerWithError(trText(QStringLiteral("任务执行发生未知异常")));
                }, Qt::QueuedConnection);
            }
        }
    });
    activeThread_ = thread;
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->start();
}

void SearchToolsDialog::finishWorkerWithError(const QString &error) {
    appendConsole(error);
    setHeaderBadge(trText(QStringLiteral("失败")), QStringLiteral("danger"));
    setStatusMessage(error, QStringLiteral("danger"));
    setBusy(false);
}

void SearchToolsDialog::handleBuildError(const std::exception &e) {
    const QString msg = QString::fromUtf8(e.what());
    appendConsole(trText(QStringLiteral("参数校验失败：%1")).arg(msg));
    setStatusMessage(msg, QStringLiteral("danger"));
}

void SearchToolsDialog::previewRequest(const SearchDbaRequestSpec &req) {
    QStringList lines;
    lines.append(trText(QStringLiteral("# %1")).arg(req.description));
    lines.append(QStringLiteral("%1 %2").arg(req.method, req.path));
    if (!req.body.trimmed().isEmpty()) lines.append(req.body.trimmed());
    lines.append(trText(QStringLiteral("# curl (已脱敏)")));
    lines.append(SearchDbaBuildCurlPreview(profile_, req));
    appendConsole(lines.join(QLatin1Char('\n')));
    setStatusMessage(trText(QStringLiteral("已生成脱敏请求与 curl 预览")));
}

void SearchToolsDialog::executeLiveRequest(
    const QString &taskLabel, const SearchDbaRequestSpec &req,
    std::function<void(const SearchDbaLiveResponse &)> onSuccess) {
    const ConnectionProfile profile = profile_;
    startWorker(taskLabel, [profile, req, onSuccess = std::move(onSuccess)](
                               const Cancellation &cancel, QPointer<SearchToolsDialog> self) {
        const SearchDbaLiveResponse resp = SearchDbaExecuteRequest(profile, req, cancel);
        if (self.isNull()) return;
        QMetaObject::invokeMethod(self.data(), [self, resp, onSuccess] {
            if (self.isNull()) return;
            if (resp.cancelled) {
                self->appendConsole(trText(QStringLiteral("任务已取消")));
                self->setHeaderBadge(trText(QStringLiteral("已取消")), QStringLiteral("warning"));
                self->setStatusMessage(trText(QStringLiteral("任务已取消")), QStringLiteral("warning"));
                self->setBusy(false);
                return;
            }
            if (!resp.error.isEmpty()) {
                self->finishWorkerWithError(resp.error);
                return;
            }
            try {
                onSuccess(resp);
            } catch (const std::exception &e) {
                self->finishWorkerWithError(QString::fromUtf8(e.what()));
                return;
            }
            self->setBusy(false);
        }, Qt::QueuedConnection);
    });
}

SearchDbaWatermarkConfig SearchToolsDialog::readWatermarkConfig() const {
    return SearchDbaWatermarkConfig{
        watermarkLowInput_->text(), watermarkHighInput_->text(), watermarkFloodInput_->text(),
        watermarkPersistentCheck_->isChecked(), watermarkRebalanceSelect_->currentData().toString()
    };
}

SearchDbaSlowlogConfig SearchToolsDialog::readSlowlogConfig() const {
    return SearchDbaSlowlogConfig{
        slowlogIndexInput_->text(), slowlogQueryWarnInput_->text(), slowlogQueryInfoInput_->text(),
        slowlogFetchWarnInput_->text(), slowlogIndexWarnInput_->text(), slowlogIndexInfoInput_->text()
    };
}

SearchDbaSnapshotConfig SearchToolsDialog::readSnapshotConfig() const {
    return SearchDbaSnapshotConfig{
        snapRepoNameInput_->text(), snapRepoTypeSelect_->currentData().toString(),
        snapRepoLocationInput_->text(), snapRepoCompressCheck_->isChecked(),
        snapNameInput_->text(), snapIndicesInput_->text(),
        snapIgnoreUnavailCheck_->isChecked(), snapGlobalStateCheck_->isChecked(),
        snapWaitCheck_->isChecked(), snapRenamePatInput_->text(),
        snapRenameRepInput_->text(), snapRestoreRateInput_->text()
    };
}

// Actions
void SearchToolsDialog::onRefreshStatus() {
    const ConnectionProfile profile = profile_;
    startWorker(trText(QStringLiteral("正在探测搜索服务状态")),
                [profile](const Cancellation &cancel, QPointer<SearchToolsDialog> self) {
                    const QueryResult info = SearchDbaProbeConnectionInfo(profile, cancel);
                    if (self.isNull()) return;
                    QMetaObject::invokeMethod(self.data(), [self, info] {
                        if (self.isNull()) return;
                        if (info.cancelled) {
                            self->setHeaderBadge(trText(QStringLiteral("已取消")), QStringLiteral("warning"));
                            self->setStatusMessage(trText(QStringLiteral("已取消")), QStringLiteral("warning"));
                            self->setBusy(false);
                            return;
                        }
                        if (!info.error.isEmpty()) {
                            self->finishWorkerWithError(info.error);
                            return;
                        }
                        const QString ver = (!info.rows.isEmpty() && int(info.rows.at(0).size()) >= 2)
                            ? info.rows.at(0).at(1).toString() : QStringLiteral("online");
                        self->appendConsole(trText(QStringLiteral("服务在线，版本：%1")).arg(ver));
                        self->setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                        self->setStatusMessage(trText(QStringLiteral("连接正常，版本：%1")).arg(ver), QStringLiteral("success"));
                        self->setBusy(false);
                    }, Qt::QueuedConnection);
                });
}

void SearchToolsDialog::onPreviewHealth() {
    try { previewRequest(SearchDbaBuildClusterHealthRequest(engine_)); } catch (const std::exception &e) { handleBuildError(e); }
}

void SearchToolsDialog::onLoadHealth() {
    try {
        const auto req = SearchDbaBuildClusterHealthRequest(engine_);
        const SearchDbaEngine eng = engine_;
        executeLiveRequest(trText(QStringLiteral("正在查询集群健康")), req, [this, eng](const SearchDbaLiveResponse &resp) {
            const auto h = SearchDbaParseClusterHealth(resp.body, eng);
            populateHealthSummary(h);
            setHeaderBadge(h.status.isEmpty() ? trText(QStringLiteral("在线")) : h.status.toUpper(),
                           statusKindForClusterHealth(h.status));
            appendConsole(trText(QStringLiteral("集群健康查询完成（HTTP %1，%2 ms）：%3"))
                              .arg(resp.httpStatus).arg(resp.elapsedMs).arg(h.rawSummary));
            setStatusMessage(trText(QStringLiteral("集群状态：%1，未分配分片：%2")).arg(h.status).arg(h.unassignedShards));
        });
    } catch (const std::exception &e) { handleBuildError(e); }
}

void SearchToolsDialog::onPreviewShards() {
    try {
        previewRequest(SearchDbaBuildShardsRequest(engine_, shardIndexInput_->text(), shardUnassignedOnlyCheck_->isChecked()));
    } catch (const std::exception &e) { handleBuildError(e); }
}

void SearchToolsDialog::onLoadShards() {
    try {
        const bool unassignedOnly = shardUnassignedOnlyCheck_->isChecked();
        const auto req = SearchDbaBuildShardsRequest(engine_, shardIndexInput_->text(), unassignedOnly);
        executeLiveRequest(trText(QStringLiteral("正在加载分片列表")), req, [this, unassignedOnly](const SearchDbaLiveResponse &resp) {
            const auto shards = SearchDbaParseShards(resp.body, unassignedOnly);
            populateShardsTable(shards);
            setHeaderBadge(trText(QStringLiteral("已完成")), QStringLiteral("success"));
            setStatusMessage(trText(QStringLiteral("已加载 %1 条分片记录")).arg(int(shards.size())));
        });
    } catch (const std::exception &e) { handleBuildError(e); }
}

void SearchToolsDialog::onPreviewExplain() {
    try {
        previewRequest(SearchDbaBuildAllocationExplainRequest(
            engine_, explainIndexInput_->text(), explainShardSpin_->value(), explainPrimaryCheck_->isChecked()));
    } catch (const std::exception &e) { handleBuildError(e); }
}

void SearchToolsDialog::onLoadExplain() {
    try {
        const auto req = SearchDbaBuildAllocationExplainRequest(
            engine_, explainIndexInput_->text(), explainShardSpin_->value(), explainPrimaryCheck_->isChecked());
        executeLiveRequest(trText(QStringLiteral("正在解释分片分配")), req, [this](const SearchDbaLiveResponse &resp) {
            const auto ex = SearchDbaParseAllocationExplain(resp.body);
            QStringList lines;
            lines.append(trText(QStringLiteral("分片 %1[%2] (%3) 当前状态：%4"))
                             .arg(ex.index).arg(ex.shard)
                             .arg(ex.primary ? QStringLiteral("primary") : QStringLiteral("replica"), ex.currentState));
            if (!ex.unassignedReason.isEmpty())
                lines.append(trText(QStringLiteral("未分配原因：%1 (%2)")).arg(ex.unassignedReason, ex.unassignedDetails));
            if (!ex.canAllocate.isEmpty())
                lines.append(trText(QStringLiteral("能否分配：%1 - %2")).arg(ex.canAllocate, ex.allocateExplanation));
            for (int i = 0; i < int(ex.nodeDecisions.size()); ++i)
                lines.append(QStringLiteral("  - ") + ex.nodeDecisions.at(i));
            appendConsole(lines.join(QLatin1Char('\n')));
            setHeaderBadge(trText(QStringLiteral("已完成")), QStringLiteral("success"));
            setStatusMessage(trText(QStringLiteral("分片分配解释完成")));
        });
    } catch (const std::exception &e) { handleBuildError(e); }
}

void SearchToolsDialog::onPreviewReroute() {
    try {
        previewRequest(SearchDbaBuildReroutePreviewRequest(
            engine_, rerouteCmdSelect_->currentData().toString(), explainIndexInput_->text(),
            explainShardSpin_->value(), rerouteNodeInput_->text(), rerouteAllowPrimaryCheck_->isChecked()));
    } catch (const std::exception &e) { handleBuildError(e); }
}

void SearchToolsDialog::onPreviewNodes() {
    try { previewRequest(SearchDbaBuildNodesRequest(engine_)); } catch (const std::exception &e) { handleBuildError(e); }
}

void SearchToolsDialog::onLoadNodes() {
    try {
        executeLiveRequest(trText(QStringLiteral("正在加载节点水位")), SearchDbaBuildNodesRequest(engine_),
                           [this](const SearchDbaLiveResponse &resp) {
                               const auto nodes = SearchDbaParseNodes(resp.body);
                               populateNodesTable(nodes);
                               setHeaderBadge(trText(QStringLiteral("已完成")), QStringLiteral("success"));
                               setStatusMessage(trText(QStringLiteral("已加载 %1 个节点")).arg(int(nodes.size())));
                           });
    } catch (const std::exception &e) { handleBuildError(e); }
}

void SearchToolsDialog::onPreviewJvmBreakers() {
    try { previewRequest(SearchDbaBuildNodesStatsRequest(engine_)); } catch (const std::exception &e) { handleBuildError(e); }
}

void SearchToolsDialog::onLoadJvmBreakers() {
    try {
        executeLiveRequest(trText(QStringLiteral("正在加载 JVM 与熔断统计")), SearchDbaBuildNodesStatsRequest(engine_),
                           [this](const SearchDbaLiveResponse &resp) {
                               const auto rows = SearchDbaParseNodeJvmBreakers(resp.body);
                               populateJvmBreakerTable(rows);
                               setHeaderBadge(trText(QStringLiteral("已完成")), QStringLiteral("success"));
                               setStatusMessage(trText(QStringLiteral("已加载 %1 条 JVM/熔断记录")).arg(int(rows.size())));
                           });
    } catch (const std::exception &e) { handleBuildError(e); }
}

void SearchToolsDialog::onPreviewWatermarkSettings() {
    try { previewRequest(SearchDbaBuildWatermarkSettingsRequest(engine_, readWatermarkConfig())); } catch (const std::exception &e) { handleBuildError(e); }
}

void SearchToolsDialog::onPreviewLifecycleList() {
    try { previewRequest(SearchDbaBuildListLifecyclePoliciesRequest(engine_)); } catch (const std::exception &e) { handleBuildError(e); }
}

void SearchToolsDialog::onLoadLifecyclePolicies() {
    try {
        const SearchDbaEngine eng = engine_;
        executeLiveRequest(trText(QStringLiteral("正在加载生命周期策略")), SearchDbaBuildListLifecyclePoliciesRequest(eng),
                           [this, eng](const SearchDbaLiveResponse &resp) {
                               const auto policies = SearchDbaParseLifecyclePolicies(resp.body, eng);
                               populateLifecycleTable(policies);
                               setHeaderBadge(trText(QStringLiteral("已完成")), QStringLiteral("success"));
                               setStatusMessage(trText(QStringLiteral("已加载 %1 条生命周期策略")).arg(int(policies.size())));
                           });
    } catch (const std::exception &e) { handleBuildError(e); }
}

void SearchToolsDialog::onPreviewLifecyclePut() {
    try {
        previewRequest(SearchDbaBuildPutLifecyclePolicyRequest(
            engine_, policyNameInput_->text(), policyRolloverDaysSpin_->value(),
            policyRolloverSizeSpin_->value(), policyDeleteDaysSpin_->value()));
    } catch (const std::exception &e) { handleBuildError(e); }
}

void SearchToolsDialog::onPreviewForceMerge() {
    try {
        previewRequest(SearchDbaBuildForceMergeRequest(
            engine_, segmentIndexInput_->text(), segmentMaxSpin_->value(), segmentExpungeCheck_->isChecked()));
    } catch (const std::exception &e) { handleBuildError(e); }
}

void SearchToolsDialog::onPreviewRefresh() {
    try { previewRequest(SearchDbaBuildRefreshRequest(engine_, segmentIndexInput_->text())); } catch (const std::exception &e) { handleBuildError(e); }
}

void SearchToolsDialog::onPreviewSlowlogSettings() {
    try { previewRequest(SearchDbaBuildSlowlogSettingsRequest(engine_, readSlowlogConfig())); } catch (const std::exception &e) { handleBuildError(e); }
}

void SearchToolsDialog::onPreviewSnapshotRepos() {
    try { previewRequest(SearchDbaBuildListSnapshotReposRequest(engine_)); } catch (const std::exception &e) { handleBuildError(e); }
}

void SearchToolsDialog::onLoadSnapshotRepos() {
    try {
        executeLiveRequest(trText(QStringLiteral("正在加载快照仓库")), SearchDbaBuildListSnapshotReposRequest(engine_),
                           [this](const SearchDbaLiveResponse &resp) {
                               const auto repos = SearchDbaParseSnapshotRepos(resp.body);
                               populateSnapshotRepoTable(repos);
                               setHeaderBadge(trText(QStringLiteral("已完成")), QStringLiteral("success"));
                               setStatusMessage(trText(QStringLiteral("已加载 %1 个快照仓库")).arg(int(repos.size())));
                           });
    } catch (const std::exception &e) { handleBuildError(e); }
}

void SearchToolsDialog::onPreviewRegisterRepo() {
    try { previewRequest(SearchDbaBuildRegisterSnapshotRepoRequest(engine_, readSnapshotConfig())); } catch (const std::exception &e) { handleBuildError(e); }
}

void SearchToolsDialog::onPreviewSnapshots() {
    try { previewRequest(SearchDbaBuildListSnapshotsRequest(engine_, snapRepoNameInput_->text())); } catch (const std::exception &e) { handleBuildError(e); }
}

void SearchToolsDialog::onLoadSnapshots() {
    try {
        const QString repo = snapRepoNameInput_->text().trimmed();
        executeLiveRequest(trText(QStringLiteral("正在加载快照列表")), SearchDbaBuildListSnapshotsRequest(engine_, repo),
                           [this, repo](const SearchDbaLiveResponse &resp) {
                               const auto snaps = SearchDbaParseSnapshots(resp.body, repo);
                               populateSnapshotTable(snaps);
                               setHeaderBadge(trText(QStringLiteral("已完成")), QStringLiteral("success"));
                               setStatusMessage(trText(QStringLiteral("已加载 %1 个快照")).arg(int(snaps.size())));
                           });
    } catch (const std::exception &e) { handleBuildError(e); }
}

void SearchToolsDialog::onPreviewCreateSnapshot() {
    try { previewRequest(SearchDbaBuildCreateSnapshotRequest(engine_, readSnapshotConfig())); } catch (const std::exception &e) { handleBuildError(e); }
}

void SearchToolsDialog::onPreviewRestoreSnapshot() {
    try { previewRequest(SearchDbaBuildRestoreSnapshotRequest(engine_, readSnapshotConfig())); } catch (const std::exception &e) { handleBuildError(e); }
}

// Table Populators
void SearchToolsDialog::populateHealthSummary(const SearchDbaClusterHealth &h) {
    healthClusterVal_->setText(h.clusterName.isEmpty() ? QStringLiteral("-") : h.clusterName);
    healthNodesVal_->setText(QStringLiteral("%1 / %2").arg(h.numberOfNodes).arg(h.numberOfDataNodes));
    healthActiveShardsVal_->setText(QString::number(h.activeShards));
    healthUnassignedVal_->setText(QString::number(h.unassignedShards));
    healthPendingVal_->setText(QString::number(h.pendingTasks));
    healthActivePctVal_->setText(QStringLiteral("%1%").arg(QString::number(h.activeShardsPercent, 'f', 1)));
}

void SearchToolsDialog::populateShardsTable(const QVector<SearchDbaShardInfo> &shards) {
    shardEntries_ = shards;
    shardsTable_->setRowCount(int(shards.size()));
    const QVector<Qt::Alignment> aligns = {
        Qt::AlignLeft | Qt::AlignVCenter, Qt::AlignRight | Qt::AlignVCenter, Qt::AlignCenter, Qt::AlignCenter,
        Qt::AlignRight | Qt::AlignVCenter, Qt::AlignRight | Qt::AlignVCenter,
        Qt::AlignLeft | Qt::AlignVCenter, Qt::AlignLeft | Qt::AlignVCenter
    };
    for (int i = 0; i < int(shards.size()); ++i) {
        const auto &sh = shards.at(i);
        setRowValues(shardsTable_, i, QStringList{sh.index, sh.shard, sh.prirep, sh.state,
                                                  sh.docs, sh.store, sh.node, sh.unassignedReason}, aligns);
    }
}

void SearchToolsDialog::populateNodesTable(const QVector<SearchDbaNodeInfo> &nodes) {
    nodesTable_->setRowCount(int(nodes.size()));
    const QVector<Qt::Alignment> aligns = {
        Qt::AlignLeft | Qt::AlignVCenter, Qt::AlignLeft | Qt::AlignVCenter, Qt::AlignCenter,
        Qt::AlignRight | Qt::AlignVCenter, Qt::AlignRight | Qt::AlignVCenter, Qt::AlignRight | Qt::AlignVCenter,
        Qt::AlignRight | Qt::AlignVCenter, Qt::AlignRight | Qt::AlignVCenter, Qt::AlignLeft | Qt::AlignVCenter
    };
    for (int i = 0; i < int(nodes.size()); ++i) {
        const auto &n = nodes.at(i);
        setRowValues(nodesTable_, i, QStringList{
            n.name, n.ip, n.role, QString::number(n.heapPercent, 'f', 0), QString::number(n.ramPercent, 'f', 0),
            QString::number(n.cpuPercent, 'f', 0), QString::number(n.diskUsedPercent, 'f', 1), n.diskAvail, n.uptime
        }, aligns);
    }
}

void SearchToolsDialog::populateJvmBreakerTable(const QVector<SearchDbaNodeJvmBreaker> &items) {
    jvmBreakerTable_->setRowCount(int(items.size()));
    const QVector<Qt::Alignment> aligns = {
        Qt::AlignLeft | Qt::AlignVCenter, Qt::AlignRight | Qt::AlignVCenter, Qt::AlignRight | Qt::AlignVCenter,
        Qt::AlignCenter, Qt::AlignLeft | Qt::AlignVCenter, Qt::AlignRight | Qt::AlignVCenter,
        Qt::AlignRight | Qt::AlignVCenter
    };
    for (int i = 0; i < int(items.size()); ++i) {
        const auto &row = items.at(i);
        setRowValues(jvmBreakerTable_, i, QStringList{
            row.nodeName, QStringLiteral("%1%").arg(QString::number(row.heapUsedPercent, 'f', 1)),
            QStringLiteral("%1 / %2").arg(formatBytes(row.heapUsedBytes), formatBytes(row.heapMaxBytes)),
            QStringLiteral("%1 / %2").arg(row.youngGcCount).arg(row.oldGcCount), row.breakerName,
            QStringLiteral("%1 / %2").arg(formatBytes(row.breakerEstimatedBytes), formatBytes(row.breakerLimitBytes)),
            QString::number(row.breakerTrippedCount)
        }, aligns);
    }
}

void SearchToolsDialog::populateLifecycleTable(const QVector<SearchDbaLifecyclePolicy> &policies) {
    lifecycleTable_->setRowCount(int(policies.size()));
    for (int i = 0; i < int(policies.size()); ++i) {
        const auto &p = policies.at(i);
        setRowValues(lifecycleTable_, i, QStringList{p.name, p.engineKind, p.version, p.phaseSummary, p.modifiedDate});
    }
}

void SearchToolsDialog::populateSnapshotRepoTable(const QVector<SearchDbaSnapshotRepo> &repos) {
    snapshotRepoTable_->setRowCount(int(repos.size()));
    for (int i = 0; i < int(repos.size()); ++i) {
        const auto &r = repos.at(i);
        setRowValues(snapshotRepoTable_, i, QStringList{
            r.name, r.type, r.compress ? QStringLiteral("true") : QStringLiteral("false"), r.location
        });
    }
}

void SearchToolsDialog::populateSnapshotTable(const QVector<SearchDbaSnapshotInfo> &snapshots) {
    snapshotTable_->setRowCount(int(snapshots.size()));
    for (int i = 0; i < int(snapshots.size()); ++i) {
        const auto &s = snapshots.at(i);
        setRowValues(snapshotTable_, i, QStringList{
            s.name, s.state, QString::number(s.indicesCount),
            QStringLiteral("%1 / %2").arg(s.shardsSuccessful).arg(s.shardsFailed),
            QString::number(s.durationInMillis), s.startTime
        });
    }
}

} // namespace quesail::ui
