// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "dba_cluster_attach.hpp"
#include "tidb_tools_dialog.hpp"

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
QString fixedText(double value, int prec = 2) { return QString::number(value, 'f', prec); }

QString connectionSubtitle(const ConnectionProfile &profile) {
    const QString host = profile.host.trimmed().isEmpty() ? QStringLiteral("127.0.0.1") : profile.host.trimmed();
    const QString db = profile.database.trimmed().isEmpty() ? QStringLiteral("test") : profile.database.trimmed();
    const QString name = profile.name.trimmed().isEmpty() ? host : profile.name.trimmed();
    return QStringLiteral("%1  ·  %2:%3  ·  %4").arg(name, host).arg(profile.port).arg(db);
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

QString formatExplainTablePreview(const QueryResult &res) {
    QStringList lines;
    if (!res.columns.isEmpty())
        lines.append(res.columns.join(QStringLiteral(" | ")));
    const int maxPreviewRows = std::min(int(res.rows.size()), 60);
    for (int r = 0; r < maxPreviewRows; ++r) {
        const auto &row = res.rows.at(r);
        QStringList cells;
        cells.reserve(int(row.size()));
        for (int c = 0; c < int(row.size()); ++c) {
            cells.append(row.at(c).toString());
        }
        lines.append(cells.join(QStringLiteral(" | ")));
    }
    if (int(res.rows.size()) > maxPreviewRows) {
        lines.append(trText(QStringLiteral("已截断显示前 %1 行，共 %2 行"))
                         .arg(maxPreviewRows)
                         .arg(int(res.rows.size())));
    }
    return lines.join(QLatin1Char('\n'));
}

} // namespace

TidbToolsDialog::TidbToolsDialog(const ConnectionProfile &profile, QWidget *parent)
    : Dialog(parent), profile_(profile) {
    setAttribute(Qt::WA_DeleteOnClose, true);
    setObjectName(QStringLiteral("tidbToolsDialog"));
    setWindowTitle(trText(QStringLiteral("TiDB DBA 工具箱")));
    resize(1020, 700);
    setMinimumSize(860, 580);

    buildUi();
    applyTheme(this);
    bindThemeRefresh(this, [this] { refreshThemeStyles(); });
    refreshThemeStyles();
    setStatusMessage(trText(QStringLiteral("就绪")));
}

TidbToolsDialog::~TidbToolsDialog() {
    if (activeCancel_)
        activeCancel_->store(true);
}

void TidbToolsDialog::buildUi() {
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
    sidebar_->setObjectName(QStringLiteral("tidbSidebar"));
    sidebar_->setFixedWidth(188);
    sidebar_->addItems(QStringList{
        trText(QStringLiteral("集群拓扑与节点")),
        trText(QStringLiteral("Region 与热点分析")),
        trText(QStringLiteral("慢 SQL 与执行分析")),
        trText(QStringLiteral("TiFlash 与 DDL 作业"))
    });
    topLayout->addWidget(sidebar_);

    pages_ = new QStackedWidget(topPane);
    pages_->setObjectName(QStringLiteral("tidbPages"));
    pages_->addWidget(buildTopologyPage());
    pages_->addWidget(buildRegionPage());
    pages_->addWidget(buildSlowSqlPage());
    pages_->addWidget(buildTiFlashAndDdlPage());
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

QFrame *TidbToolsDialog::makeCard(QWidget *parent) {
    auto *card = new QFrame(parent);
    styleCardPanel(card);
    cards_.append(card);
    return card;
}

QWidget *TidbToolsDialog::wrapInScrollPage(QWidget *content) {
    auto *scroll = new QScrollArea(pages_);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    scroll->setWidget(content);
    return scroll;
}

QTableWidget *TidbToolsDialog::makeStyledTable(const QStringList &headers,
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

QWidget *TidbToolsDialog::buildHeaderCard() {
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

    auto *title = new QLabel(trText(QStringLiteral("TiDB DBA 工具箱")), card);
    applyRelativeFont(title, 3, true);
    textCol->addWidget(title);

    auto *subtitle = new QLabel(connectionSubtitle(profile_), card);
    subtitle->setProperty("i18nSkip", true);
    subtitle->setProperty("muted", true);
    textCol->addWidget(subtitle);
    layout->addLayout(textCol, 1);

    statusBadge_ = makeBadgeLabel(trText(QStringLiteral("就绪")), QStringLiteral("default"), card);
    statusBadge_->setObjectName(QStringLiteral("tidbStatusBadge"));
    layout->addWidget(statusBadge_);

    refreshStatusBtn_ = new PushButton(trText(QStringLiteral("刷新状态")), card);
    refreshStatusBtn_->setObjectName(QStringLiteral("tidbRefreshStatusBtn"));
    connect(refreshStatusBtn_, &PushButton::clicked, this, [this] { onRefreshStatus(); });
    layout->addWidget(refreshStatusBtn_);

    return card;
}

QWidget *TidbToolsDialog::buildTopologyPage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(0, 0, 4, 0);
    pageLayout->setSpacing(12);

    auto *clusterCard = makeCard(container);
    auto *cLayout = makeCardLayout(clusterCard);
    auto *cHeader = new QHBoxLayout();
    cHeader->addWidget(makeSectionTitle(trText(QStringLiteral("集群节点拓扑 (CLUSTER_INFO)")), clusterCard));
    cHeader->addStretch(1);
    auto *cPreviewBtn = new PushButton(trText(QStringLiteral("预览 SQL")), clusterCard);
    connect(cPreviewBtn, &PushButton::clicked, this, [this] { previewClusterSql(); });
    clusterRefreshBtn_ = new PushButton(trText(QStringLiteral("刷新拓扑")), clusterCard);
    clusterRefreshBtn_->setProperty("primary", true);
    connect(clusterRefreshBtn_, &PushButton::clicked, this, [this] { onRefreshClusterInfo(); });
    cHeader->addWidget(cPreviewBtn);
    cHeader->addWidget(clusterRefreshBtn_);
    cLayout->addLayout(cHeader);

    clusterTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("类型")), trText(QStringLiteral("实例地址")),
                    trText(QStringLiteral("状态地址")), trText(QStringLiteral("版本")),
                    QStringLiteral("Git Hash"), trText(QStringLiteral("启动时间")),
                    trText(QStringLiteral("运行时长"))},
        QVector<int>{80, 160, 160, 120, 110, 150, 100}, QStringLiteral("tidbClusterTable"), clusterCard);
    clusterTable_->setMinimumHeight(160);
    cLayout->addWidget(clusterTable_);
    pageLayout->addWidget(clusterCard);

    auto *storeCard = makeCard(container);
    auto *sLayout = makeCardLayout(storeCard);
    auto *sHeader = new QHBoxLayout();
    sHeader->addWidget(makeSectionTitle(trText(QStringLiteral("TiKV 存储节点状态 (TIKV_STORE_STATUS)")), storeCard));
    sHeader->addStretch(1);
    auto *sPreviewBtn = new PushButton(trText(QStringLiteral("预览 SQL")), storeCard);
    connect(sPreviewBtn, &PushButton::clicked, this, [this] {
        previewSqlText(QStringLiteral("TiKV Store Status"), buildTidbStoreStatusSql(),
                       trText(QStringLiteral("已生成 Store 状态 SQL 预览")));
    });
    storeRefreshBtn_ = new PushButton(trText(QStringLiteral("刷新 Store")), storeCard);
    connect(storeRefreshBtn_, &PushButton::clicked, this, [this] { onRefreshStoreStatus(); });
    sHeader->addWidget(sPreviewBtn);
    sHeader->addWidget(storeRefreshBtn_);
    sLayout->addLayout(sHeader);

    storeTable_ = makeStyledTable(
        QStringList{QStringLiteral("Store ID"), trText(QStringLiteral("地址")),
                    trText(QStringLiteral("状态")), trText(QStringLiteral("总容量")),
                    trText(QStringLiteral("可用容量")), trText(QStringLiteral("Leader 数")),
                    trText(QStringLiteral("Leader 大小")), trText(QStringLiteral("Region 数")),
                    trText(QStringLiteral("Region 大小")), trText(QStringLiteral("标签"))},
        QVector<int>{74, 150, 74, 90, 90, 78, 86, 82, 86, 120}, QStringLiteral("tidbStoreTable"), storeCard);
    storeTable_->setMinimumHeight(160);
    sLayout->addWidget(storeTable_);
    pageLayout->addWidget(storeCard);
    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *TidbToolsDialog::buildRegionPage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(0, 0, 4, 0);
    pageLayout->setSpacing(12);

    auto *regCard = makeCard(container);
    auto *rLayout = makeCardLayout(regCard, trText(QStringLiteral("Region 分布状态 (TIKV_REGION_STATUS)")));
    auto *rControls = new QHBoxLayout();
    rControls->setSpacing(8);
    regionDbInput_ = new TextInput(regCard);
    regionDbInput_->setPlaceholderText(trText(QStringLiteral("数据库过滤")));
    regionDbInput_->setText(profile_.database);
    regionTableInput_ = new TextInput(regCard);
    regionTableInput_->setPlaceholderText(trText(QStringLiteral("表名过滤")));
    regionLimitSpin_ = new NumberInput(regCard);
    regionLimitSpin_->setRange(1, 500);
    regionLimitSpin_->setValue(100);
    auto *rPreviewBtn = new PushButton(trText(QStringLiteral("预览 SQL")), regCard);
    connect(rPreviewBtn, &PushButton::clicked, this, [this] { onPreviewRegionSql(); });
    regionLoadBtn_ = new PushButton(trText(QStringLiteral("查询 Region")), regCard);
    regionLoadBtn_->setProperty("primary", true);
    connect(regionLoadBtn_, &PushButton::clicked, this, [this] { onLoadRegions(); });
    rControls->addWidget(new QLabel(trText(QStringLiteral("库名")), regCard));
    rControls->addWidget(regionDbInput_, 1);
    rControls->addWidget(new QLabel(trText(QStringLiteral("表名")), regCard));
    rControls->addWidget(regionTableInput_, 1);
    rControls->addWidget(new QLabel(trText(QStringLiteral("上限")), regCard));
    rControls->addWidget(regionLimitSpin_);
    rControls->addWidget(rPreviewBtn);
    rControls->addWidget(regionLoadBtn_);
    rLayout->addLayout(rControls);

    regionTable_ = makeStyledTable(
        QStringList{QStringLiteral("Region ID"), trText(QStringLiteral("数据库")),
                    trText(QStringLiteral("表名")), trText(QStringLiteral("索引名")),
                    trText(QStringLiteral("近似大小(MB)")), trText(QStringLiteral("近似 Key 数")),
                    trText(QStringLiteral("写入字节")), trText(QStringLiteral("读取字节"))},
        QVector<int>{88, 110, 120, 110, 96, 98, 98, 98}, QStringLiteral("tidbRegionTable"), regCard);
    regionTable_->setMinimumHeight(170);
    rLayout->addWidget(regionTable_);
    pageLayout->addWidget(regCard);

    auto *hotCard = makeCard(container);
    auto *hLayout = makeCardLayout(hotCard, trText(QStringLiteral("热点 Region 分析 (TIDB_HOT_REGIONS)")));
    auto *hControls = new QHBoxLayout();
    hControls->setSpacing(8);
    hotTypeSelect_ = new Select(hotCard);
    hotTypeSelect_->addItem(trText(QStringLiteral("全部")), QStringLiteral("all"));
    hotTypeSelect_->addItem(trText(QStringLiteral("读热点 (read)")), QStringLiteral("read"));
    hotTypeSelect_->addItem(trText(QStringLiteral("写热点 (write)")), QStringLiteral("write"));
    hotLimitSpin_ = new NumberInput(hotCard);
    hotLimitSpin_->setRange(1, 500);
    hotLimitSpin_->setValue(100);
    auto *hPreviewBtn = new PushButton(trText(QStringLiteral("预览 SQL")), hotCard);
    connect(hPreviewBtn, &PushButton::clicked, this, [this] { onPreviewHotRegionSql(); });
    hotLoadBtn_ = new PushButton(trText(QStringLiteral("查询热点")), hotCard);
    connect(hotLoadBtn_, &PushButton::clicked, this, [this] { onLoadHotRegions(); });
    hControls->addWidget(new QLabel(trText(QStringLiteral("热点类型")), hotCard));
    hControls->addWidget(hotTypeSelect_);
    hControls->addWidget(new QLabel(trText(QStringLiteral("上限")), hotCard));
    hControls->addWidget(hotLimitSpin_);
    hControls->addStretch(1);
    hControls->addWidget(hPreviewBtn);
    hControls->addWidget(hotLoadBtn_);
    hLayout->addLayout(hControls);

    hotRegionTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("类型")), trText(QStringLiteral("表名")),
                    trText(QStringLiteral("索引名")), QStringLiteral("Region ID"),
                    QStringLiteral("Store ID"), QStringLiteral("Leader"),
                    trText(QStringLiteral("流量字节")), trText(QStringLiteral("流量 Key")),
                    trText(QStringLiteral("热度"))},
        QVector<int>{68, 120, 110, 88, 76, 62, 92, 86, 68}, QStringLiteral("tidbHotRegionTable"), hotCard);
    hotRegionTable_->setMinimumHeight(170);
    hLayout->addWidget(hotRegionTable_);
    pageLayout->addWidget(hotCard);
    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *TidbToolsDialog::buildSlowSqlPage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(0, 0, 4, 0);
    pageLayout->setSpacing(12);

    auto *sumCard = makeCard(container);
    auto *sLayout = makeCardLayout(sumCard, trText(QStringLiteral("语句执行汇总 (STATEMENTS_SUMMARY)")));
    auto *sControls = new QHBoxLayout();
    sControls->setSpacing(8);
    summarySchemaInput_ = new TextInput(sumCard);
    summarySchemaInput_->setPlaceholderText(trText(QStringLiteral("Schema 过滤")));
    summarySortSelect_ = new Select(sumCard);
    summarySortSelect_->addItem(trText(QStringLiteral("平均耗时")), QStringLiteral("avg_latency"));
    summarySortSelect_->addItem(trText(QStringLiteral("最大耗时")), QStringLiteral("max_latency"));
    summarySortSelect_->addItem(trText(QStringLiteral("执行次数")), QStringLiteral("exec_count"));
    summarySortSelect_->addItem(trText(QStringLiteral("平均内存")), QStringLiteral("avg_mem"));
    summarySortSelect_->addItem(trText(QStringLiteral("处理 Key 数")), QStringLiteral("avg_processed_keys"));
    summaryLimitSpin_ = new NumberInput(sumCard);
    summaryLimitSpin_->setRange(1, 500);
    summaryLimitSpin_->setValue(50);
    auto *sPreviewBtn = new PushButton(trText(QStringLiteral("预览 SQL")), sumCard);
    connect(sPreviewBtn, &PushButton::clicked, this, [this] { onPreviewSummarySql(); });
    summaryLoadBtn_ = new PushButton(trText(QStringLiteral("查询汇总")), sumCard);
    summaryLoadBtn_->setProperty("primary", true);
    connect(summaryLoadBtn_, &PushButton::clicked, this, [this] { onLoadSummary(); });
    sControls->addWidget(new QLabel(QStringLiteral("Schema"), sumCard));
    sControls->addWidget(summarySchemaInput_, 1);
    sControls->addWidget(new QLabel(trText(QStringLiteral("排序")), sumCard));
    sControls->addWidget(summarySortSelect_);
    sControls->addWidget(new QLabel(trText(QStringLiteral("上限")), sumCard));
    sControls->addWidget(summaryLimitSpin_);
    sControls->addWidget(sPreviewBtn);
    sControls->addWidget(summaryLoadBtn_);
    sLayout->addLayout(sControls);

    summaryTable_ = makeStyledTable(
        QStringList{QStringLiteral("Digest"), QStringLiteral("Schema"),
                    trText(QStringLiteral("执行次数")), trText(QStringLiteral("平均耗时(ms)")),
                    trText(QStringLiteral("最大耗时(ms)")), trText(QStringLiteral("平均内存")),
                    trText(QStringLiteral("平均 Cop")), trText(QStringLiteral("扫描 Key")),
                    trText(QStringLiteral("处理 Key")), trText(QStringLiteral("语句模板"))},
        QVector<int>{100, 90, 72, 92, 92, 86, 72, 78, 78, 220}, QStringLiteral("tidbSummaryTable"), sumCard);
    summaryTable_->setMinimumHeight(150);
    sLayout->addWidget(summaryTable_);
    pageLayout->addWidget(sumCard);

    auto *slowCard = makeCard(container);
    auto *qLayout = makeCardLayout(slowCard, trText(QStringLiteral("慢查询明细 (SLOW_QUERY)")));
    auto *qControls = new QHBoxLayout();
    qControls->setSpacing(8);
    slowMinTimeSpin_ = new DecimalInput(slowCard);
    slowMinTimeSpin_->setRange(0.0, 36000.0);
    slowMinTimeSpin_->setDecimals(3);
    slowMinTimeSpin_->setSingleStep(0.1);
    slowMinTimeSpin_->setValue(0.3);
    slowLimitSpin_ = new NumberInput(slowCard);
    slowLimitSpin_->setRange(1, 500);
    slowLimitSpin_->setValue(50);
    auto *qPreviewBtn = new PushButton(trText(QStringLiteral("预览 SQL")), slowCard);
    connect(qPreviewBtn, &PushButton::clicked, this, [this] { onPreviewSlowQuerySql(); });
    slowLoadBtn_ = new PushButton(trText(QStringLiteral("查询慢 SQL")), slowCard);
    connect(slowLoadBtn_, &PushButton::clicked, this, [this] { onLoadSlowQueries(); });
    qControls->addWidget(new QLabel(trText(QStringLiteral("最小耗时(s)")), slowCard));
    qControls->addWidget(slowMinTimeSpin_);
    qControls->addWidget(new QLabel(trText(QStringLiteral("上限")), slowCard));
    qControls->addWidget(slowLimitSpin_);
    qControls->addStretch(1);
    qControls->addWidget(qPreviewBtn);
    qControls->addWidget(slowLoadBtn_);
    qLayout->addLayout(qControls);

    slowTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("耗时(s)")), trText(QStringLiteral("处理(s)")),
                    trText(QStringLiteral("等待(s)")), trText(QStringLiteral("峰值内存")),
                    trText(QStringLiteral("SQL 语句"))},
        QVector<int>{80, 80, 80, 96, 360}, QStringLiteral("tidbSlowTable"), slowCard);
    slowTable_->setMinimumHeight(140);
    qLayout->addWidget(slowTable_);
    pageLayout->addWidget(slowCard);

    auto *exCard = makeCard(container);
    auto *eLayout = makeCardLayout(exCard, QStringLiteral("EXPLAIN ANALYZE"));
    explainInput_ = new MultiLineInput(exCard);
    explainInput_->setObjectName(QStringLiteral("tidbExplainInput"));
    explainInput_->setProperty("i18nSkip", true);
    explainInput_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    explainInput_->setPlaceholderText(trText(QStringLiteral("输入单条待分析 SQL 语句")));
    explainInput_->setMinimumHeight(76);
    explainInput_->setMaximumHeight(120);
    eLayout->addWidget(explainInput_);

    auto *eActions = new QHBoxLayout();
    auto *fillBtn = new PushButton(trText(QStringLiteral("从选中慢 SQL 填充")), exCard);
    connect(fillBtn, &PushButton::clicked, this, [this] { onFillExplainFromSelected(); });
    auto *exPreviewBtn = new PushButton(trText(QStringLiteral("预览 SQL")), exCard);
    connect(exPreviewBtn, &PushButton::clicked, this, [this] { onPreviewExplainSql(); });
    explainRunBtn_ = new PushButton(trText(QStringLiteral("执行分析")), exCard);
    explainRunBtn_->setProperty("primary", true);
    connect(explainRunBtn_, &PushButton::clicked, this, [this] { onRunExplainAnalyze(); });
    eActions->addWidget(fillBtn);
    eActions->addStretch(1);
    eActions->addWidget(exPreviewBtn);
    eActions->addWidget(explainRunBtn_);
    eLayout->addLayout(eActions);
    pageLayout->addWidget(exCard);
    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *TidbToolsDialog::buildTiFlashAndDdlPage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(0, 0, 4, 0);
    pageLayout->setSpacing(12);

    auto *tfCard = makeCard(container);
    auto *tLayout = makeCardLayout(tfCard, trText(QStringLiteral("TiFlash 副本管理 (TIFLASH_REPLICA)")));
    auto *tFilter = new QHBoxLayout();
    tFilter->setSpacing(8);
    tiFlashFilterSchemaInput_ = new TextInput(tfCard);
    tiFlashFilterSchemaInput_->setPlaceholderText(trText(QStringLiteral("按 Schema 过滤")));
    auto *tfQueryPreviewBtn = new PushButton(trText(QStringLiteral("预览查询 SQL")), tfCard);
    connect(tfQueryPreviewBtn, &PushButton::clicked, this, [this] { onPreviewTiFlashQuerySql(); });
    tiFlashLoadBtn_ = new PushButton(trText(QStringLiteral("刷新副本")), tfCard);
    tiFlashLoadBtn_->setProperty("primary", true);
    connect(tiFlashLoadBtn_, &PushButton::clicked, this, [this] { onLoadTiFlashReplicas(); });
    tFilter->addWidget(new QLabel(QStringLiteral("Schema"), tfCard));
    tFilter->addWidget(tiFlashFilterSchemaInput_, 1);
    tFilter->addWidget(tfQueryPreviewBtn);
    tFilter->addWidget(tiFlashLoadBtn_);
    tLayout->addLayout(tFilter);

    tiFlashTable_ = makeStyledTable(
        QStringList{QStringLiteral("Schema"), trText(QStringLiteral("表名")),
                    trText(QStringLiteral("副本数")), trText(QStringLiteral("位置标签")),
                    trText(QStringLiteral("可用")), trText(QStringLiteral("进度"))},
        QVector<int>{120, 140, 72, 160, 68, 90}, QStringLiteral("tidbTiFlashTable"), tfCard);
    tiFlashTable_->setMinimumHeight(140);
    connect(tiFlashTable_, &QTableWidget::itemSelectionChanged, this, [this] {
        const int row = tiFlashTable_->currentRow();
        if (row >= 0 && row < int(tiFlashEntries_.size())) {
            const auto &e = tiFlashEntries_.at(row);
            setTiFlashFormValues(e.tableSchema, e.tableName,
                                 std::max(0, std::min(e.replicaCount, 10)), e.locationLabels);
        }
    });
    tLayout->addWidget(tiFlashTable_);

    auto *tfForm = new QFormLayout();
    tfForm->setHorizontalSpacing(12);
    tfForm->setVerticalSpacing(8);
    tiFlashSchemaInput_ = new TextInput(tfCard);
    tiFlashSchemaInput_->setObjectName(QStringLiteral("tidbTiFlashSchemaInput"));
    tiFlashSchemaInput_->setText(profile_.database);
    tiFlashTableInput_ = new TextInput(tfCard);
    tiFlashTableInput_->setObjectName(QStringLiteral("tidbTiFlashTableInput"));
    tiFlashTableInput_->setPlaceholderText(trText(QStringLiteral("输入表名")));
    tiFlashReplicaSpin_ = new NumberInput(tfCard);
    tiFlashReplicaSpin_->setObjectName(QStringLiteral("tidbTiFlashReplicaSpin"));
    tiFlashReplicaSpin_->setRange(0, 10);
    tiFlashReplicaSpin_->setValue(1);
    tiFlashLabelsInput_ = new TextInput(tfCard);
    tiFlashLabelsInput_->setObjectName(QStringLiteral("tidbTiFlashLabelsInput"));
    tiFlashLabelsInput_->setPlaceholderText(trText(QStringLiteral("可选，例如 'zone','host'")));

    auto *tfTargetRow = new QHBoxLayout();
    tfTargetRow->setSpacing(8);
    tfTargetRow->addWidget(tiFlashSchemaInput_, 1);
    tfTargetRow->addWidget(new QLabel(QStringLiteral("."), tfCard));
    tfTargetRow->addWidget(tiFlashTableInput_, 1);
    tfForm->addRow(trText(QStringLiteral("目标表")), tfTargetRow);

    auto *tfOptsRow = new QHBoxLayout();
    tfOptsRow->setSpacing(8);
    tfOptsRow->addWidget(tiFlashReplicaSpin_);
    tfOptsRow->addWidget(new QLabel(trText(QStringLiteral("位置标签")), tfCard));
    tfOptsRow->addWidget(tiFlashLabelsInput_, 1);
    tfForm->addRow(trText(QStringLiteral("副本数 (0-10)")), tfOptsRow);
    tLayout->addLayout(tfForm);

    auto *tfActions = new QHBoxLayout();
    tfActions->addStretch(1);
    auto *tfPreviewSetBtn = new PushButton(trText(QStringLiteral("预览设置 SQL")), tfCard);
    tfPreviewSetBtn->setObjectName(QStringLiteral("tidbPreviewTiFlashBtn"));
    connect(tfPreviewSetBtn, &PushButton::clicked, this, [this] { previewTiFlashReplicaSql(); });
    tiFlashApplyBtn_ = new PushButton(trText(QStringLiteral("应用设置")), tfCard);
    tiFlashApplyBtn_->setProperty("primary", true);
    connect(tiFlashApplyBtn_, &PushButton::clicked, this, [this] { onApplyTiFlashReplica(); });
    tfActions->addWidget(tfPreviewSetBtn);
    tfActions->addWidget(tiFlashApplyBtn_);
    tLayout->addLayout(tfActions);
    pageLayout->addWidget(tfCard);

    auto *ddlCard = makeCard(container);
    auto *dLayout = makeCardLayout(ddlCard, trText(QStringLiteral("DDL 作业管理 (ADMIN SHOW DDL JOBS)")));
    auto *dFilter = new QHBoxLayout();
    dFilter->setSpacing(8);
    ddlLimitSpin_ = new NumberInput(ddlCard);
    ddlLimitSpin_->setRange(1, 200);
    ddlLimitSpin_->setValue(20);
    auto *dPreviewBtn = new PushButton(trText(QStringLiteral("预览查询 SQL")), ddlCard);
    connect(dPreviewBtn, &PushButton::clicked, this, [this] { onPreviewDdlJobsSql(); });
    ddlLoadBtn_ = new PushButton(trText(QStringLiteral("刷新作业")), ddlCard);
    ddlLoadBtn_->setProperty("primary", true);
    connect(ddlLoadBtn_, &PushButton::clicked, this, [this] { onLoadDdlJobs(); });
    dFilter->addWidget(new QLabel(trText(QStringLiteral("上限")), ddlCard));
    dFilter->addWidget(ddlLimitSpin_);
    dFilter->addStretch(1);
    dFilter->addWidget(dPreviewBtn);
    dFilter->addWidget(ddlLoadBtn_);
    dLayout->addLayout(dFilter);

    ddlTable_ = makeStyledTable(
        QStringList{QStringLiteral("Job ID"), trText(QStringLiteral("数据库")),
                    trText(QStringLiteral("表名")), trText(QStringLiteral("类型")),
                    trText(QStringLiteral("Schema 状态")), trText(QStringLiteral("影响行数")),
                    trText(QStringLiteral("开始时间")), trText(QStringLiteral("结束时间")),
                    trText(QStringLiteral("状态"))},
        QVector<int>{78, 100, 110, 110, 96, 80, 136, 136, 82}, QStringLiteral("tidbDdlTable"), ddlCard);
    ddlTable_->setMinimumHeight(140);
    connect(ddlTable_, &QTableWidget::itemSelectionChanged, this, [this] {
        const int row = ddlTable_->currentRow();
        if (row >= 0 && row < int(ddlEntries_.size()))
            setCancelDdlJobId(ddlEntries_.at(row).jobId);
    });
    dLayout->addWidget(ddlTable_);

    auto *dCancelRow = new QHBoxLayout();
    dCancelRow->setSpacing(8);
    ddlCancelIdInput_ = new TextInput(ddlCard);
    ddlCancelIdInput_->setObjectName(QStringLiteral("tidbCancelDdlIdInput"));
    ddlCancelIdInput_->setPlaceholderText(trText(QStringLiteral("输入正整数 DDL Job ID")));
    auto *dPreviewCancelBtn = new PushButton(trText(QStringLiteral("预览取消 SQL")), ddlCard);
    dPreviewCancelBtn->setObjectName(QStringLiteral("tidbPreviewCancelDdlBtn"));
    connect(dPreviewCancelBtn, &PushButton::clicked, this, [this] { previewCancelDdlJobSql(); });
    ddlCancelBtn_ = new PushButton(trText(QStringLiteral("取消作业")), ddlCard);
    connect(ddlCancelBtn_, &PushButton::clicked, this, [this] { onCancelDdlJob(); });
    dCancelRow->addWidget(new QLabel(QStringLiteral("Job ID"), ddlCard));
    dCancelRow->addWidget(ddlCancelIdInput_, 1);
    dCancelRow->addWidget(dPreviewCancelBtn);
    dCancelRow->addWidget(ddlCancelBtn_);
    dLayout->addLayout(dCancelRow);
    pageLayout->addWidget(ddlCard);
    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *TidbToolsDialog::buildConsoleCard() {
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
    consoleOutput_->setObjectName(QStringLiteral("tidbConsole"));
    consoleOutput_->setReadOnly(true);
    consoleOutput_->setProperty("i18nSkip", true);
    consoleOutput_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    layout->addWidget(consoleOutput_, 1);
    return card;
}

QWidget *TidbToolsDialog::buildFooterBar() {
    auto *bar = new QWidget(this);
    auto *layout = new QHBoxLayout(bar);
    layout->setContentsMargins(2, 0, 2, 0);
    layout->setSpacing(8);

    footerStatus_ = new SingleLineStatusLabel(bar);
    footerStatus_->setObjectName(QStringLiteral("tidbStatusLabel"));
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

void TidbToolsDialog::refreshThemeStyles() {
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

void TidbToolsDialog::switchToPage(int index) {
    if (!sidebar_ || !pages_)
        return;
    if (index >= 0 && index < pages_->count()) {
        sidebar_->setCurrentRow(index);
        pages_->setCurrentIndex(index);
    }
}

int TidbToolsDialog::currentPageIndex() const {
    return pages_ ? pages_->currentIndex() : -1;
}

QString TidbToolsDialog::consoleText() const {
    return consoleOutput_ ? consoleOutput_->toPlainText() : QString{};
}

void TidbToolsDialog::setTiFlashFormValues(const QString &schema,
                                           const QString &table,
                                           int replicas,
                                           const QString &labels) {
    if (tiFlashSchemaInput_)
        tiFlashSchemaInput_->setText(schema);
    if (tiFlashTableInput_)
        tiFlashTableInput_->setText(table);
    if (tiFlashReplicaSpin_)
        tiFlashReplicaSpin_->setValue(replicas);
    if (tiFlashLabelsInput_)
        tiFlashLabelsInput_->setText(labels);
}

void TidbToolsDialog::setCancelDdlJobId(qint64 jobId) {
    if (ddlCancelIdInput_)
        ddlCancelIdInput_->setText(QString::number(jobId));
}

void TidbToolsDialog::appendConsole(const QString &text) {
    if (!consoleOutput_)
        return;
    if (!consoleOutput_->toPlainText().isEmpty())
        consoleOutput_->appendPlainText(QString{});
    consoleOutput_->appendPlainText(text);
}

void TidbToolsDialog::setStatusMessage(const QString &text, const QString &tone) {
    if (footerStatus_) {
        footerStatus_->setText(text);
        setStatusLabelTone(footerStatus_, tone);
    }
}

void TidbToolsDialog::setHeaderBadge(const QString &text, const QString &kind) {
    if (!statusBadge_)
        return;
    statusBadge_->setText(text);
    statusBadge_->setProperty("badgeKind", kind);
    if (auto *st = statusBadge_->style()) {
        st->unpolish(statusBadge_);
        st->polish(statusBadge_);
    }
}

void TidbToolsDialog::setBusy(bool busy, const QString &message) {
    busy_ = busy;
    if (cancelBtn_)
        cancelBtn_->setEnabled(busy);
    PushButton *const actionButtons[] = {
        refreshStatusBtn_, clusterRefreshBtn_, storeRefreshBtn_,
        regionLoadBtn_, hotLoadBtn_, summaryLoadBtn_, slowLoadBtn_,
        explainRunBtn_, tiFlashLoadBtn_, tiFlashApplyBtn_,
        ddlLoadBtn_, ddlCancelBtn_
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

void TidbToolsDialog::cancelActiveTask() {
    if (activeCancel_) {
        activeCancel_->store(true);
        setStatusMessage(trText(QStringLiteral("正在取消任务")), QStringLiteral("warning"));
    }
}

void TidbToolsDialog::startWorker(
    const QString &taskLabel,
    std::function<void(const Cancellation &, QPointer<TidbToolsDialog>)> task) {
    if (busy_) {
        setStatusMessage(trText(QStringLiteral("已有后台任务正在运行")), QStringLiteral("warning"));
        return;
    }
    activeCancel_ = cancellation();
    const Cancellation cancel = activeCancel_;
    QPointer<TidbToolsDialog> self(this);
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

void TidbToolsDialog::finishWorkerWithError(const QString &error) {
    appendConsole(error);
    setHeaderBadge(trText(QStringLiteral("失败")), QStringLiteral("danger"));
    setStatusMessage(error, QStringLiteral("danger"));
    setBusy(false);
}

void TidbToolsDialog::runSqlAction(const QString &taskLabel,
                                   const QString &sql,
                                   const QString &okBadge) {
    appendConsole(sql);
    const ConnectionProfile prof = profile_;
    startWorker(taskLabel, [prof, sql, okBadge](const Cancellation &cancel, QPointer<TidbToolsDialog> self) {
        const QueryResult res = executeTidbDbaSql(prof, sql, cancel);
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

void TidbToolsDialog::runFetchSql(const QString &taskLabel,
                                  const QString &sqlComment,
                                  const QString &sql,
                                  int maxRows,
                                  std::function<void(const QueryResult &)> onSuccess) {
    appendConsole(QStringLiteral("-- %1\n%2").arg(sqlComment, sql));
    const ConnectionProfile prof = profile_;
    const int boundedRows = std::max(1, std::min(maxRows, 500));
    const QueryLimits limits{boundedRows, 4 * 1024 * 1024, 32768};
    startWorker(taskLabel, [prof, sql, limits, onSuccess = std::move(onSuccess)](
                               const Cancellation &cancel, QPointer<TidbToolsDialog> self) mutable {
        const QueryResult res = executeTidbDbaSql(prof, sql, cancel, limits);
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

void TidbToolsDialog::previewSqlText(const QString &comment,
                                     const QString &sql,
                                     const QString &statusMsg) {
    appendConsole(QStringLiteral("-- %1\n%2").arg(comment, sql));
    setStatusMessage(statusMsg);
}

void TidbToolsDialog::previewClusterSql() {
    previewSqlText(QStringLiteral("Cluster Info"),
                   buildTidbClusterInfoSql(),
                   trText(QStringLiteral("已生成集群拓扑 SQL 预览")));
}

void TidbToolsDialog::previewTiFlashReplicaSql() {
    try {
        previewSqlText(QStringLiteral("Set TiFlash Replica"),
                       buildTidbSetTiFlashReplicaSql(
                           tiFlashSchemaInput_->text(),
                           tiFlashTableInput_->text(),
                           tiFlashReplicaSpin_->value(),
                           tiFlashLabelsInput_->text()),
                       trText(QStringLiteral("已生成 TiFlash 副本设置 SQL 预览")));
    } catch (const std::exception &e) {
        const QString msg = QString::fromUtf8(e.what());
        appendConsole(trText(QStringLiteral("参数校验失败：%1")).arg(msg));
        setStatusMessage(msg, QStringLiteral("danger"));
    }
}

void TidbToolsDialog::previewCancelDdlJobSql() {
    bool ok = false;
    const qint64 jobId = ddlCancelIdInput_->text().trimmed().toLongLong(&ok);
    if (!ok) {
        const QString msg = trText(QStringLiteral("DDL 作业 ID 必须为有效的正整数"));
        appendConsole(msg);
        setStatusMessage(msg, QStringLiteral("danger"));
        return;
    }
    try {
        previewSqlText(QStringLiteral("Cancel DDL Job"),
                       buildTidbCancelDdlJobSql(jobId),
                       trText(QStringLiteral("已生成取消 DDL 作业 SQL 预览")));
    } catch (const std::exception &e) {
        const QString msg = QString::fromUtf8(e.what());
        appendConsole(trText(QStringLiteral("参数校验失败：%1")).arg(msg));
        setStatusMessage(msg, QStringLiteral("danger"));
    }
}

void TidbToolsDialog::onRefreshStatus() {
    onRefreshClusterInfo();
}

void TidbToolsDialog::onRefreshClusterInfo() {
    runFetchSql(trText(QStringLiteral("正在读取集群节点拓扑")),
                QStringLiteral("Cluster Info"),
                buildTidbClusterInfoSql(),
                200,
                [this](const QueryResult &res) {
                    const auto nodes = parseTidbClusterInfo(res);
                    populateClusterTable(nodes);
                    setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                    setStatusMessage(trText(QStringLiteral("已加载 %1 个集群节点")).arg(int(nodes.size())));
                });
}

void TidbToolsDialog::onRefreshStoreStatus() {
    runFetchSql(trText(QStringLiteral("正在读取 TiKV 存储节点状态")),
                QStringLiteral("TiKV Store Status"),
                buildTidbStoreStatusSql(),
                200,
                [this](const QueryResult &res) {
                    const auto stores = parseTidbStoreStatus(res);
                    populateStoreTable(stores);
                    setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                    setStatusMessage(trText(QStringLiteral("已加载 %1 个 Store 节点")).arg(int(stores.size())));
                });
}

void TidbToolsDialog::onPreviewRegionSql() {
    try {
        previewSqlText(QStringLiteral("Region Status"),
                       buildTidbRegionStatusSql(
                           regionDbInput_->text(), regionTableInput_->text(), regionLimitSpin_->value()),
                       trText(QStringLiteral("已生成 Region 查询 SQL 预览")));
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void TidbToolsDialog::onLoadRegions() {
    const int limit = regionLimitSpin_->value();
    try {
        const QString sql = buildTidbRegionStatusSql(
            regionDbInput_->text().trimmed(), regionTableInput_->text().trimmed(), limit);
        runFetchSql(trText(QStringLiteral("正在查询 Region 状态")),
                    QStringLiteral("Region Status"),
                    sql,
                    std::max(200, limit),
                    [this](const QueryResult &res) {
                        const auto rows = parseTidbRegionStatus(res);
                        populateRegionTable(rows);
                        setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                        setStatusMessage(trText(QStringLiteral("已加载 %1 个 Region")).arg(int(rows.size())));
                    });
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void TidbToolsDialog::onPreviewHotRegionSql() {
    try {
        previewSqlText(QStringLiteral("Hot Regions"),
                       buildTidbHotRegionsSql(
                           hotTypeSelect_->currentData().toString(), hotLimitSpin_->value()),
                       trText(QStringLiteral("已生成热点 Region 查询 SQL 预览")));
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void TidbToolsDialog::onLoadHotRegions() {
    const int limit = hotLimitSpin_->value();
    try {
        const QString sql = buildTidbHotRegionsSql(
            hotTypeSelect_->currentData().toString(), limit);
        runFetchSql(trText(QStringLiteral("正在分析热点 Region")),
                    QStringLiteral("Hot Regions"),
                    sql,
                    std::max(200, limit),
                    [this](const QueryResult &res) {
                        const auto rows = parseTidbHotRegions(res);
                        populateHotRegionTable(rows);
                        setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                        setStatusMessage(trText(QStringLiteral("已加载 %1 条热点 Region")).arg(int(rows.size())));
                    });
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void TidbToolsDialog::onPreviewSummarySql() {
    try {
        previewSqlText(QStringLiteral("Statements Summary"),
                       buildTidbStatementsSummarySql(
                           summarySchemaInput_->text(),
                           summarySortSelect_->currentData().toString(),
                           summaryLimitSpin_->value()),
                       trText(QStringLiteral("已生成语句汇总 SQL 预览")));
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void TidbToolsDialog::onLoadSummary() {
    const int limit = summaryLimitSpin_->value();
    try {
        const QString sql = buildTidbStatementsSummarySql(
            summarySchemaInput_->text().trimmed(),
            summarySortSelect_->currentData().toString(),
            limit);
        runFetchSql(trText(QStringLiteral("正在读取语句执行汇总")),
                    QStringLiteral("Statements Summary"),
                    sql,
                    std::max(200, limit),
                    [this](const QueryResult &res) {
                        summaryEntries_ = parseTidbStatementsSummary(res);
                        populateSummaryTable(summaryEntries_);
                        setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                        setStatusMessage(
                            trText(QStringLiteral("已加载 %1 条语句汇总")).arg(int(summaryEntries_.size())));
                    });
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void TidbToolsDialog::onPreviewSlowQuerySql() {
    try {
        previewSqlText(QStringLiteral("Slow Query"),
                       buildTidbSlowQuerySql(slowMinTimeSpin_->value(), slowLimitSpin_->value()),
                       trText(QStringLiteral("已生成慢查询 SQL 预览")));
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void TidbToolsDialog::onLoadSlowQueries() {
    const int limit = slowLimitSpin_->value();
    try {
        const QString sql = buildTidbSlowQuerySql(slowMinTimeSpin_->value(), limit);
        runFetchSql(trText(QStringLiteral("正在查询慢查询明细")),
                    QStringLiteral("Slow Query"),
                    sql,
                    std::max(200, limit),
                    [this](const QueryResult &res) {
                        slowEntries_ = parseTidbSlowQuery(res);
                        populateSlowTable(slowEntries_);
                        setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                        setStatusMessage(
                            trText(QStringLiteral("已加载 %1 条慢查询")).arg(int(slowEntries_.size())));
                    });
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void TidbToolsDialog::onFillExplainFromSelected() {
    const int row = slowTable_ ? slowTable_->currentRow() : -1;
    if (row >= 0 && row < int(slowEntries_.size())) {
        explainInput_->setPlainText(slowEntries_.at(row).query);
        setStatusMessage(trText(QStringLiteral("已从选中慢查询填充 SQL")));
        return;
    }
    setStatusMessage(trText(QStringLiteral("请先在慢查询表中选择一条记录")), QStringLiteral("warning"));
}

void TidbToolsDialog::onPreviewExplainSql() {
    try {
        previewSqlText(QStringLiteral("EXPLAIN ANALYZE"),
                       buildTidbExplainAnalyzeSql(explainInput_->toPlainText()),
                       trText(QStringLiteral("已生成 EXPLAIN ANALYZE 预览")));
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void TidbToolsDialog::onRunExplainAnalyze() {
    try {
        const QString sql = buildTidbExplainAnalyzeSql(explainInput_->toPlainText());
        runFetchSql(trText(QStringLiteral("正在执行 EXPLAIN ANALYZE")),
                    QStringLiteral("EXPLAIN ANALYZE"),
                    sql,
                    200,
                    [this](const QueryResult &res) {
                        appendConsole(formatExplainTablePreview(res));
                        setHeaderBadge(trText(QStringLiteral("完成")), QStringLiteral("success"));
                        setStatusMessage(formatQueryResultSummary(res));
                    });
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void TidbToolsDialog::onPreviewTiFlashQuerySql() {
    try {
        previewSqlText(QStringLiteral("TiFlash Replicas"),
                       buildTidbTiFlashReplicaSql(tiFlashFilterSchemaInput_->text()),
                       trText(QStringLiteral("已生成 TiFlash 副本查询 SQL 预览")));
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void TidbToolsDialog::onLoadTiFlashReplicas() {
    try {
        const QString sql = buildTidbTiFlashReplicaSql(tiFlashFilterSchemaInput_->text().trimmed());
        runFetchSql(trText(QStringLiteral("正在读取 TiFlash 副本状态")),
                    QStringLiteral("TiFlash Replicas"),
                    sql,
                    200,
                    [this](const QueryResult &res) {
                        tiFlashEntries_ = parseTidbTiFlashReplicas(res);
                        populateTiFlashTable(tiFlashEntries_);
                        setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                        setStatusMessage(
                            trText(QStringLiteral("已加载 %1 条 TiFlash 副本记录")).arg(int(tiFlashEntries_.size())));
                    });
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void TidbToolsDialog::onApplyTiFlashReplica() {
    try {
        const QString sql = buildTidbSetTiFlashReplicaSql(
            tiFlashSchemaInput_->text(),
            tiFlashTableInput_->text(),
            tiFlashReplicaSpin_->value(),
            tiFlashLabelsInput_->text());
        runSqlAction(trText(QStringLiteral("正在更新 TiFlash 副本配置")),
                     sql,
                     trText(QStringLiteral("完成")));
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void TidbToolsDialog::onPreviewDdlJobsSql() {
    previewSqlText(QStringLiteral("DDL Jobs"),
                   buildTidbShowDdlJobsSql(ddlLimitSpin_->value()),
                   trText(QStringLiteral("已生成 DDL 作业查询 SQL 预览")));
}

void TidbToolsDialog::onLoadDdlJobs() {
    const int limit = ddlLimitSpin_->value();
    runFetchSql(trText(QStringLiteral("正在读取 DDL 作业列表")),
                QStringLiteral("DDL Jobs"),
                buildTidbShowDdlJobsSql(limit),
                200,
                [this](const QueryResult &res) {
                    ddlEntries_ = parseTidbDdlJobs(res);
                    populateDdlTable(ddlEntries_);
                    setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                    setStatusMessage(
                        trText(QStringLiteral("已加载 %1 条 DDL 作业")).arg(int(ddlEntries_.size())));
                });
}

void TidbToolsDialog::onCancelDdlJob() {
    bool ok = false;
    const qint64 jobId = ddlCancelIdInput_->text().trimmed().toLongLong(&ok);
    if (!ok) {
        setStatusMessage(trText(QStringLiteral("DDL 作业 ID 必须为有效的正整数")), QStringLiteral("danger"));
        return;
    }
    try {
        runSqlAction(trText(QStringLiteral("正在取消 DDL 作业")),
                     buildTidbCancelDdlJobSql(jobId),
                     trText(QStringLiteral("完成")));
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void TidbToolsDialog::populateClusterTable(const QVector<TidbClusterNodeInfo> &nodes) {
    clusterTable_->setRowCount(int(nodes.size()));
    const QVector<Qt::Alignment> aligns{Qt::AlignCenter};
    for (int r = 0; r < int(nodes.size()); ++r) {
        const auto &n = nodes.at(r);
        setRowValues(clusterTable_, r, QStringList{n.type, n.instance, n.statusAddress, n.version, n.gitHash, n.startTime, n.uptime}, aligns);
    }
}

void TidbToolsDialog::populateStoreTable(const QVector<TidbStoreStatus> &stores) {
    storeTable_->setRowCount(int(stores.size()));
    const Qt::Alignment rA = Qt::AlignRight | Qt::AlignVCenter;
    const Qt::Alignment lA = Qt::AlignLeft | Qt::AlignVCenter;
    const QVector<Qt::Alignment> aligns{rA, lA, Qt::AlignCenter, rA, rA, rA, rA, rA, rA, lA};
    for (int r = 0; r < int(stores.size()); ++r) {
        const auto &s = stores.at(r);
        setRowValues(storeTable_, r, QStringList{numText(s.storeId), s.address, s.storeStateName, s.capacity, s.available, numText(s.leaderCount), numText(s.leaderSize), numText(s.regionCount), numText(s.regionSize), s.label}, aligns);
    }
}

void TidbToolsDialog::populateRegionTable(const QVector<TidbRegionStatus> &regions) {
    regionTable_->setRowCount(int(regions.size()));
    const Qt::Alignment rA = Qt::AlignRight | Qt::AlignVCenter;
    const Qt::Alignment lA = Qt::AlignLeft | Qt::AlignVCenter;
    const QVector<Qt::Alignment> aligns{rA, lA, lA, lA, rA, rA, rA, rA};
    for (int r = 0; r < int(regions.size()); ++r) {
        const auto &reg = regions.at(r);
        setRowValues(regionTable_, r, QStringList{numText(reg.regionId), reg.dbName, reg.tableName, reg.indexName, numText(reg.approximateSize), numText(reg.approximateKeys), formatBytes(reg.writtenBytes), formatBytes(reg.readBytes)}, aligns);
    }
}

void TidbToolsDialog::populateHotRegionTable(const QVector<TidbHotRegionInfo> &hotRegions) {
    hotRegionTable_->setRowCount(int(hotRegions.size()));
    const Qt::Alignment rA = Qt::AlignRight | Qt::AlignVCenter;
    const Qt::Alignment lA = Qt::AlignLeft | Qt::AlignVCenter;
    const QVector<Qt::Alignment> aligns{Qt::AlignCenter, lA, lA, rA, rA, Qt::AlignCenter, rA, rA, rA};
    for (int r = 0; r < int(hotRegions.size()); ++r) {
        const auto &h = hotRegions.at(r);
        const QString leader = h.isLeader ? trText(QStringLiteral("是")) : trText(QStringLiteral("否"));
        setRowValues(hotRegionTable_, r, QStringList{h.type, h.tableName, h.indexName, numText(h.regionId), numText(h.storeId), leader, formatBytes(h.flowBytes), numText(h.flowKeys), numText(h.hotDegree)}, aligns);
    }
}

void TidbToolsDialog::populateSummaryTable(const QVector<TidbStatementSummary> &summaries) {
    summaryTable_->setRowCount(int(summaries.size()));
    const Qt::Alignment rA = Qt::AlignRight | Qt::AlignVCenter;
    const Qt::Alignment lA = Qt::AlignLeft | Qt::AlignVCenter;
    const QVector<Qt::Alignment> aligns{lA, lA, rA, rA, rA, rA, rA, rA, rA, lA};
    for (int r = 0; r < int(summaries.size()); ++r) {
        const auto &s = summaries.at(r);
        setRowValues(summaryTable_, r, QStringList{s.digest.left(12), s.schemaName, numText(s.execCount), fixedText(s.avgLatencyMs), fixedText(s.maxLatencyMs), formatBytes(s.avgMem), fixedText(s.avgCopTasks, 1), fixedText(s.avgTotalKeys, 1), fixedText(s.avgProcessedKeys, 1), s.digestText.simplified().left(160)}, aligns);
    }
}

void TidbToolsDialog::populateSlowTable(const QVector<TidbSlowQueryInfo> &slowQueries) {
    slowTable_->setRowCount(int(slowQueries.size()));
    const Qt::Alignment rA = Qt::AlignRight | Qt::AlignVCenter;
    const QVector<Qt::Alignment> aligns{rA, rA, rA, rA, Qt::AlignLeft | Qt::AlignVCenter};
    for (int r = 0; r < int(slowQueries.size()); ++r) {
        const auto &q = slowQueries.at(r);
        setRowValues(slowTable_, r, QStringList{fixedText(q.queryTime, 3), fixedText(q.processTime, 3), fixedText(q.waitTime, 3), formatBytes(q.memMax), q.query.simplified().left(200)}, aligns);
    }
}

void TidbToolsDialog::populateTiFlashTable(const QVector<TidbTiFlashReplicaInfo> &replicas) {
    tiFlashTable_->setRowCount(int(replicas.size()));
    const Qt::Alignment lA = Qt::AlignLeft | Qt::AlignVCenter;
    const QVector<Qt::Alignment> aligns{lA, lA, Qt::AlignCenter, lA, Qt::AlignCenter, Qt::AlignRight | Qt::AlignVCenter};
    for (int r = 0; r < int(replicas.size()); ++r) {
        const auto &tf = replicas.at(r);
        const QString avail = tf.available ? trText(QStringLiteral("是")) : trText(QStringLiteral("否"));
        setRowValues(tiFlashTable_, r, QStringList{tf.tableSchema, tf.tableName, numText(tf.replicaCount), tf.locationLabels, avail, QStringLiteral("%1%").arg(fixedText(tf.progress * 100.0, 1))}, aligns);
    }
}

void TidbToolsDialog::populateDdlTable(const QVector<TidbDdlJobInfo> &jobs) {
    ddlTable_->setRowCount(int(jobs.size()));
    const Qt::Alignment rA = Qt::AlignRight | Qt::AlignVCenter;
    const Qt::Alignment lA = Qt::AlignLeft | Qt::AlignVCenter;
    const QVector<Qt::Alignment> aligns{rA, lA, lA, lA, Qt::AlignCenter, rA, lA, lA, Qt::AlignCenter};
    for (int r = 0; r < int(jobs.size()); ++r) {
        const auto &j = jobs.at(r);
        setRowValues(ddlTable_, r, QStringList{numText(j.jobId), j.dbName, j.tableName, j.jobType, j.schemaState, numText(j.rowCount), j.startTime, j.endTime, j.state}, aligns);
    }
}

} // namespace quesail::ui
