// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "dba_cluster_attach.hpp"
#include "newsql_tools_dialog.hpp"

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

QVBoxLayout *makeCardLayout(QFrame *card, const QString &title = {}) {
    auto *layout = new QVBoxLayout(card);
    layout->setContentsMargins(16, 16, 16, 16);
    layout->setSpacing(12);
    if (!title.isEmpty()) {
        auto *label = new QLabel(title, card);
        applyRelativeFont(label, 1, true);
        layout->addWidget(label);
    }
    return layout;
}

NumberInput *makeLimitSpin(QWidget *parent, int value, int minVal = 1, int maxVal = 500) {
    auto *spin = new NumberInput(parent);
    spin->setRange(minVal, maxVal);
    spin->setValue(value);
    spin->setPrefix(trText(QStringLiteral("上限 ")));
    return spin;
}

void setRowValues(QTableWidget *table, int row, const QStringList &values,
                  const QVector<Qt::Alignment> &aligns = {}) {
    for (int c = 0; c < int(values.size()); ++c) {
        const Qt::Alignment align = (c < int(aligns.size())) ? aligns.at(c) : (Qt::AlignLeft | Qt::AlignVCenter);
        table->setItem(row, c, makeTextItem(values.at(c), align));
    }
}

QString numText(qint64 value) { return QString::number(value); }
QString fixedText(double value, int prec = 2) { return QString::number(value, 'f', prec); }

QString connectionSubtitle(const ConnectionProfile &profile, NewSqlEngine engine) {
    const QString host = profile.host.trimmed().isEmpty() ? QStringLiteral("127.0.0.1") : profile.host.trimmed();
    const int port = profile.port > 0 ? profile.port : (engine == NewSqlEngine::YugabyteDb ? 5433 : 26257);
    const QString defDb = (engine == NewSqlEngine::YugabyteDb) ? QStringLiteral("yugabyte") : QStringLiteral("defaultdb");
    const QString db = profile.database.trimmed().isEmpty() ? defDb : profile.database.trimmed();
    const QString name = profile.name.trimmed().isEmpty() ? host : profile.name.trimmed();
    return QStringLiteral("%1  ·  %2:%3  ·  %4").arg(name, host).arg(port).arg(db);
}

QString formatQueryResultSummary(const QueryResult &res) {
    if (res.cancelled)
        return trText(QStringLiteral("操作已取消"));
    if (!res.error.isEmpty())
        return trText(QStringLiteral("执行失败：%1")).arg(res.error);
    return trText(QStringLiteral("执行成功（影响行数：%1，返回行数：%2，耗时：%3 ms）"))
        .arg(res.affectedRows).arg(int(res.rows.size())).arg(res.elapsedMs);
}

QString dialogTitleForEngine(NewSqlEngine engine) {
    return engine == NewSqlEngine::YugabyteDb
               ? trText(QStringLiteral("YugabyteDB DBA 工具箱"))
               : trText(QStringLiteral("CockroachDB DBA 工具箱"));
}

} // namespace

NewSqlToolsDialog::NewSqlToolsDialog(const ConnectionProfile &profile, QWidget *parent)
    : Dialog(parent), profile_(profile), engine_(resolveNewSqlEngine(profile.driver)) {
    setAttribute(Qt::WA_DeleteOnClose, true);
    setObjectName(QStringLiteral("newSqlToolsDialog"));
    setWindowTitle(dialogTitleForEngine(engine_));
    resize(1020, 700);
    setMinimumSize(860, 580);

    buildUi();
    applyTheme(this);
    bindThemeRefresh(this, [this] { refreshThemeStyles(); });
    refreshThemeStyles();
    setStatusMessage(trText(QStringLiteral("就绪")));
}

NewSqlToolsDialog::~NewSqlToolsDialog() {
    if (activeCancel_)
        activeCancel_->store(true);
}

void NewSqlToolsDialog::buildUi() {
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
    sidebar_->setObjectName(QStringLiteral("newSqlSidebar"));
    sidebar_->setFixedWidth(188);
    sidebar_->addItems(QStringList{
        trText(QStringLiteral("集群节点与租约")),
        trText(QStringLiteral("Range / Tablet 与热点")),
        trText(QStringLiteral("慢 SQL 与事务冲突")),
        trText(QStringLiteral("集群参数与备份向导"))
    });
    topLayout->addWidget(sidebar_);

    pages_ = new QStackedWidget(topPane);
    pages_->setObjectName(QStringLiteral("newSqlPages"));
    pages_->addWidget(buildNodesPage());
    pages_->addWidget(buildRangeTabletPage());
    pages_->addWidget(buildSlowSqlPage());
    pages_->addWidget(buildSettingsAndBackupPage());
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

QFrame *NewSqlToolsDialog::makeCard(QWidget *parent) {
    auto *card = new QFrame(parent);
    styleCardPanel(card);
    cards_.append(card);
    return card;
}

QWidget *NewSqlToolsDialog::wrapInScrollPage(QWidget *content) {
    auto *scroll = new QScrollArea(pages_);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    scroll->setWidget(content);
    return scroll;
}

QTableWidget *NewSqlToolsDialog::makeStyledTable(const QStringList &headers, const QVector<int> &widths,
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
        if (widths.at(i) > 0)
            table->setColumnWidth(i, widths.at(i));
    }
    return table;
}

QWidget *NewSqlToolsDialog::buildHeaderCard() {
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
    auto *title = new QLabel(dialogTitleForEngine(engine_), card);
    applyRelativeFont(title, 3, true);
    textCol->addWidget(title);

    auto *subtitle = new QLabel(connectionSubtitle(profile_, engine_), card);
    subtitle->setProperty("i18nSkip", true);
    subtitle->setProperty("muted", true);
    textCol->addWidget(subtitle);
    layout->addLayout(textCol, 1);

    const QString kind = (engine_ == NewSqlEngine::YugabyteDb) ? QStringLiteral("staging") : QStringLiteral("dev");
    engineBadge_ = makeBadgeLabel(newSqlEngineLabel(engine_), kind, card);
    engineBadge_->setObjectName(QStringLiteral("newSqlEngineBadge"));
    engineBadge_->setProperty("i18nSkip", true);
    layout->addWidget(engineBadge_);

    statusBadge_ = makeBadgeLabel(trText(QStringLiteral("就绪")), QStringLiteral("default"), card);
    statusBadge_->setObjectName(QStringLiteral("newSqlStatusBadge"));
    layout->addWidget(statusBadge_);

    refreshStatusBtn_ = new PushButton(trText(QStringLiteral("刷新状态")), card);
    refreshStatusBtn_->setObjectName(QStringLiteral("newSqlRefreshStatusBtn"));
    connect(refreshStatusBtn_, &PushButton::clicked, this, [this] { onRefreshStatus(); });
    actionButtons_.append(refreshStatusBtn_);
    layout->addWidget(refreshStatusBtn_);
    return card;
}

QWidget *NewSqlToolsDialog::buildNodesPage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(4, 0, 4, 8);
    pageLayout->setSpacing(12);

    if (engine_ == NewSqlEngine::CockroachDb) {
        auto *card = makeCard(container);
        auto *layout = makeCardLayout(card, trText(QStringLiteral("CockroachDB 节点状态与租约")));
        auto *bar = new QHBoxLayout();
        auto *hint = new QLabel(trText(QStringLiteral("来源：crdb_internal.kv_node_status / crdb_internal.gossip_nodes")), card);
        hint->setProperty("muted", true);
        bar->addWidget(hint, 1);

        auto *previewBtn = new PushButton(trText(QStringLiteral("预览 SQL")), card);
        previewBtn->setObjectName(QStringLiteral("newSqlPreviewNodesBtn"));
        connect(previewBtn, &PushButton::clicked, this, [this] { previewNodesSql(); });
        bar->addWidget(previewBtn);

        loadNodesBtn_ = new PushButton(trText(QStringLiteral("刷新节点状态")), card);
        loadNodesBtn_->setProperty("primary", true);
        connect(loadNodesBtn_, &PushButton::clicked, this, [this] { onLoadNodes(); });
        actionButtons_.append(loadNodesBtn_);
        bar->addWidget(loadNodesBtn_);
        layout->addLayout(bar);

        primaryNodeTable_ = makeStyledTable(
            QStringList{trText(QStringLiteral("节点 ID")), trText(QStringLiteral("地址")), trText(QStringLiteral("拓扑区域")), trText(QStringLiteral("版本")), trText(QStringLiteral("在线")),
                        QStringLiteral("Ranges"), QStringLiteral("Leases"),
                        trText(QStringLiteral("总容量")), trText(QStringLiteral("已用")), trText(QStringLiteral("可用")), trText(QStringLiteral("启动时间"))},
            QVector<int>{68, 150, 120, 100, 56, 72, 72, 86, 86, 86, 140},
            QStringLiteral("newSqlCrdbNodesTable"), card);
        primaryNodeTable_->setMinimumHeight(320);
        layout->addWidget(primaryNodeTable_, 1);
        pageLayout->addWidget(card);
    } else {
        auto *serversCard = makeCard(container);
        auto *sLayout = makeCardLayout(serversCard, trText(QStringLiteral("YugabyteDB 节点拓扑 (yb_servers)")));
        auto *sBar = new QHBoxLayout();
        auto *sHint = new QLabel(trText(QStringLiteral("来源：yb_servers()")), serversCard);
        sHint->setProperty("muted", true);
        sBar->addWidget(sHint, 1);

        auto *previewBtn = new PushButton(trText(QStringLiteral("预览 SQL")), serversCard);
        previewBtn->setObjectName(QStringLiteral("newSqlPreviewNodesBtn"));
        connect(previewBtn, &PushButton::clicked, this, [this] { previewNodesSql(); });
        sBar->addWidget(previewBtn);

        loadNodesBtn_ = new PushButton(trText(QStringLiteral("刷新节点")), serversCard);
        loadNodesBtn_->setProperty("primary", true);
        connect(loadNodesBtn_, &PushButton::clicked, this, [this] { onLoadNodes(); });
        actionButtons_.append(loadNodesBtn_);
        sBar->addWidget(loadNodesBtn_);
        sLayout->addLayout(sBar);

        primaryNodeTable_ = makeStyledTable(
            QStringList{trText(QStringLiteral("主机")), trText(QStringLiteral("端口")), trText(QStringLiteral("连接数")), trText(QStringLiteral("节点类型")),
                        QStringLiteral("Cloud"), QStringLiteral("Region"), QStringLiteral("Zone"),
                        trText(QStringLiteral("公网 IP")), QStringLiteral("UUID")},
            QVector<int>{130, 64, 68, 86, 80, 96, 86, 110, 140},
            QStringLiteral("newSqlYbServersTable"), serversCard);
        primaryNodeTable_->setMinimumHeight(175);
        sLayout->addWidget(primaryNodeTable_);
        pageLayout->addWidget(serversCard);

        auto *connCard = makeCard(container);
        auto *cLayout = makeCardLayout(connCard, trText(QStringLiteral("活跃节点连接分布")));
        auto *cBar = new QHBoxLayout();
        auto *cHint = new QLabel(trText(QStringLiteral("来源：pg_stat_activity 聚合统计")), connCard);
        cHint->setProperty("muted", true);
        cBar->addWidget(cHint, 1);

        auto *cPreviewBtn = new PushButton(trText(QStringLiteral("预览 SQL")), connCard);
        connect(cPreviewBtn, &PushButton::clicked, this, [this] {
            previewText(QStringLiteral("Active Connections"), buildYbActiveNodeConnectionsSql(),
                        trText(QStringLiteral("已生成活跃连接 SQL 预览")));
        });
        cBar->addWidget(cPreviewBtn);

        loadYbConnsBtn_ = new PushButton(trText(QStringLiteral("刷新连接分布")), connCard);
        connect(loadYbConnsBtn_, &PushButton::clicked, this, [this] { onLoadYbConnections(); });
        actionButtons_.append(loadYbConnsBtn_);
        cBar->addWidget(loadYbConnsBtn_);
        cLayout->addLayout(cBar);

        secondaryNodeTable_ = makeStyledTable(
            QStringList{trText(QStringLiteral("应用名称")), trText(QStringLiteral("数据库")), trText(QStringLiteral("用户")), trText(QStringLiteral("状态")), trText(QStringLiteral("连接数"))},
            QVector<int>{180, 130, 120, 120, 90}, QStringLiteral("newSqlYbConnsTable"), connCard);
        secondaryNodeTable_->setMinimumHeight(165);
        cLayout->addWidget(secondaryNodeTable_);
        pageLayout->addWidget(connCard);
    }

    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *NewSqlToolsDialog::buildRangeTabletPage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(4, 0, 4, 8);
    pageLayout->setSpacing(12);

    if (engine_ == NewSqlEngine::CockroachDb) {
        auto *rangeCard = makeCard(container);
        auto *rLayout = makeCardLayout(rangeCard, trText(QStringLiteral("Range 分布与租约排查")));
        auto *formRow = new QHBoxLayout();
        rangeDbOrSchemaInput_ = new TextInput(rangeCard);
        rangeDbOrSchemaInput_->setPlaceholderText(trText(QStringLiteral("数据库 / Schema")));
        rangeTableInput_ = new TextInput(rangeCard);
        rangeTableInput_->setPlaceholderText(trText(QStringLiteral("表名")));
        rangeLimitSpin_ = makeLimitSpin(rangeCard, 100);
        formRow->addWidget(rangeDbOrSchemaInput_, 1);
        formRow->addWidget(rangeTableInput_, 1);
        formRow->addWidget(rangeLimitSpin_);
        rLayout->addLayout(formRow);

        auto *btnRow = new QHBoxLayout();
        auto *previewRangeBtn = new PushButton(trText(QStringLiteral("预览 Range SQL")), rangeCard);
        previewRangeBtn->setObjectName(QStringLiteral("newSqlPreviewRangeBtn"));
        connect(previewRangeBtn, &PushButton::clicked, this, [this] { onPreviewRangesOrTablesSql(); });
        btnRow->addWidget(previewRangeBtn);

        loadShowRangeBtn_ = new PushButton(trText(QStringLiteral("查询表 Ranges")), rangeCard);
        connect(loadShowRangeBtn_, &PushButton::clicked, this, [this] { onLoadCrdbShowRanges(); });
        actionButtons_.append(loadShowRangeBtn_);
        btnRow->addWidget(loadShowRangeBtn_);

        loadRangeBtn_ = new PushButton(trText(QStringLiteral("加载无租约视图")), rangeCard);
        loadRangeBtn_->setProperty("primary", true);
        connect(loadRangeBtn_, &PushButton::clicked, this, [this] { onLoadCrdbRangesNoLeases(); });
        actionButtons_.append(loadRangeBtn_);
        btnRow->addWidget(loadRangeBtn_);
        btnRow->addStretch(1);
        rLayout->addLayout(btnRow);

        rangeTable_ = makeStyledTable(
            QStringList{QStringLiteral("Range ID"), trText(QStringLiteral("数据库")), QStringLiteral("Schema"), trText(QStringLiteral("表名")),
                        trText(QStringLiteral("起始键")), trText(QStringLiteral("结束键")), trText(QStringLiteral("租约节点")), trText(QStringLiteral("副本")), trText(QStringLiteral("大小"))},
            QVector<int>{78, 96, 86, 110, 120, 120, 74, 96, 88},
            QStringLiteral("newSqlCrdbRangesTable"), rangeCard);
        rangeTable_->setMinimumHeight(180);
        rLayout->addWidget(rangeTable_);
        pageLayout->addWidget(rangeCard);

        auto *hotCard = makeCard(container);
        auto *hLayout = makeCardLayout(hotCard, trText(QStringLiteral("热点 Ranges (crdb_internal.hot_ranges)")));
        auto *hBar = new QHBoxLayout();
        hotLimitSpin_ = makeLimitSpin(hotCard, 50);
        hBar->addWidget(hotLimitSpin_);
        hBar->addStretch(1);

        auto *previewHotBtn = new PushButton(trText(QStringLiteral("预览热点 SQL")), hotCard);
        previewHotBtn->setObjectName(QStringLiteral("newSqlPreviewHotOrSplitBtn"));
        connect(previewHotBtn, &PushButton::clicked, this, [this] { onPreviewHotRangesSql(); });
        hBar->addWidget(previewHotBtn);

        loadHotBtn_ = new PushButton(trText(QStringLiteral("加载热点 Ranges")), hotCard);
        connect(loadHotBtn_, &PushButton::clicked, this, [this] { onLoadCrdbHotRanges(); });
        actionButtons_.append(loadHotBtn_);
        hBar->addWidget(loadHotBtn_);
        hLayout->addLayout(hBar);

        hotRangeTable_ = makeStyledTable(
            QStringList{trText(QStringLiteral("节点 ID")), QStringLiteral("Store ID"), QStringLiteral("Range ID"), trText(QStringLiteral("数据库")),
                        trText(QStringLiteral("表名")), trText(QStringLiteral("索引")), QStringLiteral("QPS"), trText(QStringLiteral("写吞吐/s")), trText(QStringLiteral("读吞吐/s"))},
            QVector<int>{68, 72, 78, 96, 110, 100, 82, 96, 96},
            QStringLiteral("newSqlCrdbHotRangesTable"), hotCard);
        hotRangeTable_->setMinimumHeight(165);
        hLayout->addWidget(hotRangeTable_);
        pageLayout->addWidget(hotCard);
    } else {
        auto *statsCard = makeCard(container);
        auto *sLayout = makeCardLayout(statsCard, trText(QStringLiteral("表扫描统计与 Tablet 属性")));
        auto *sBar = new QHBoxLayout();
        rangeDbOrSchemaInput_ = new TextInput(statsCard);
        rangeDbOrSchemaInput_->setPlaceholderText(trText(QStringLiteral("Schema 过滤（留空查全部）")));
        rangeLimitSpin_ = makeLimitSpin(statsCard, 100);
        sBar->addWidget(rangeDbOrSchemaInput_, 1);
        sBar->addWidget(rangeLimitSpin_);

        auto *previewStatsBtn = new PushButton(trText(QStringLiteral("预览 SQL")), statsCard);
        previewStatsBtn->setObjectName(QStringLiteral("newSqlPreviewRangeBtn"));
        connect(previewStatsBtn, &PushButton::clicked, this, [this] { onPreviewRangesOrTablesSql(); });
        sBar->addWidget(previewStatsBtn);

        loadRangeBtn_ = new PushButton(trText(QStringLiteral("加载表与 Tablet")), statsCard);
        loadRangeBtn_->setProperty("primary", true);
        connect(loadRangeBtn_, &PushButton::clicked, this, [this] { onLoadYbTableStats(); });
        actionButtons_.append(loadRangeBtn_);
        sBar->addWidget(loadRangeBtn_);
        sLayout->addLayout(sBar);

        rangeTable_ = makeStyledTable(
            QStringList{QStringLiteral("Schema"), trText(QStringLiteral("表名")), trText(QStringLiteral("顺序扫描")), trText(QStringLiteral("索引扫描")), trText(QStringLiteral("插入行")),
                        trText(QStringLiteral("更新行")), trText(QStringLiteral("删除行")), trText(QStringLiteral("估计活行")), QStringLiteral("Tablets"), trText(QStringLiteral("分布模式"))},
            QVector<int>{88, 120, 78, 78, 74, 74, 74, 80, 68, 86},
            QStringLiteral("newSqlYbTableStatsTable"), statsCard);
        rangeTable_->setMinimumHeight(185);
        sLayout->addWidget(rangeTable_);
        pageLayout->addWidget(statsCard);

        auto *splitCard = makeCard(container);
        auto *spLayout = makeCardLayout(splitCard, trText(QStringLiteral("SPLIT INTO N TABLETS 建表 DDL 预览")));
        auto *form = new QFormLayout();
        form->setSpacing(8);
        splitSchemaInput_ = new TextInput(splitCard);
        splitSchemaInput_->setText(QStringLiteral("public"));
        form->addRow(QStringLiteral("Schema"), splitSchemaInput_);
        splitTableInput_ = new TextInput(splitCard);
        splitTableInput_->setPlaceholderText(trText(QStringLiteral("例如 orders")));
        form->addRow(trText(QStringLiteral("表名")), splitTableInput_);
        splitCountSpin_ = new NumberInput(splitCard);
        splitCountSpin_->setRange(1, 1024);
        splitCountSpin_->setValue(8);
        form->addRow(trText(QStringLiteral("Tablet 数量")), splitCountSpin_);
        splitPkInput_ = new TextInput(splitCard);
        splitPkInput_->setPlaceholderText(QStringLiteral("id BIGINT PRIMARY KEY"));
        form->addRow(trText(QStringLiteral("主键列定义")), splitPkInput_);
        spLayout->addLayout(form);

        auto *spBtnRow = new QHBoxLayout();
        spBtnRow->addStretch(1);
        auto *previewSplitBtn = new PushButton(trText(QStringLiteral("预览 SPLIT DDL")), splitCard);
        previewSplitBtn->setObjectName(QStringLiteral("newSqlPreviewHotOrSplitBtn"));
        previewSplitBtn->setProperty("primary", true);
        connect(previewSplitBtn, &PushButton::clicked, this, [this] { onPreviewYbSplitTabletsSql(); });
        spBtnRow->addWidget(previewSplitBtn);
        spLayout->addLayout(spBtnRow);
        pageLayout->addWidget(splitCard);
    }

    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *NewSqlToolsDialog::buildSlowSqlPage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(4, 0, 4, 8);
    pageLayout->setSpacing(12);
    const bool isYb = (engine_ == NewSqlEngine::YugabyteDb);

    auto *statsCard = makeCard(container);
    auto *sLayout = makeCardLayout(statsCard,
        isYb ? trText(QStringLiteral("慢 SQL 汇总 (pg_stat_statements)")) : trText(QStringLiteral("语句执行统计与争用 (node_statement_statistics)")));
    auto *sBar = new QHBoxLayout();
    if (!isYb) {
        crdbAppFilterInput_ = new TextInput(statsCard);
        crdbAppFilterInput_->setPlaceholderText(trText(QStringLiteral("应用名过滤（可选）")));
        sBar->addWidget(crdbAppFilterInput_, 1);
    } else {
        auto *hint = new QLabel(trText(QStringLiteral("按平均执行耗时降序排列")), statsCard);
        hint->setProperty("muted", true);
        sBar->addWidget(hint, 1);
    }
    slowLimitSpin_ = makeLimitSpin(statsCard, 50);
    sBar->addWidget(slowLimitSpin_);

    auto *previewSlowBtn = new PushButton(trText(QStringLiteral("预览 SQL")), statsCard);
    previewSlowBtn->setObjectName(QStringLiteral("newSqlPreviewSlowBtn"));
    connect(previewSlowBtn, &PushButton::clicked, this, [this] { onPreviewSlowStatsSql(); });
    sBar->addWidget(previewSlowBtn);

    loadSlowBtn_ = new PushButton(trText(QStringLiteral("加载统计")), statsCard);
    loadSlowBtn_->setProperty("primary", true);
    connect(loadSlowBtn_, &PushButton::clicked, this, [this] { onLoadSlowStats(); });
    actionButtons_.append(loadSlowBtn_);
    sBar->addWidget(loadSlowBtn_);
    sLayout->addLayout(sBar);

    slowStatsTable_ = isYb
        ? makeStyledTable(
              QStringList{QStringLiteral("Query ID"), trText(QStringLiteral("调用次数")), trText(QStringLiteral("总耗时(ms)")),
                          trText(QStringLiteral("平均耗时(ms)")), trText(QStringLiteral("最大耗时(ms)")), trText(QStringLiteral("返回行数")), trText(QStringLiteral("语句"))},
              QVector<int>{110, 76, 92, 92, 92, 76, 240}, QStringLiteral("newSqlYbStatsTable"), statsCard)
        : makeStyledTable(
              QStringList{trText(QStringLiteral("指纹")), trText(QStringLiteral("应用")), trText(QStringLiteral("执行次数")), trText(QStringLiteral("平均耗时(ms)")),
                          trText(QStringLiteral("最大耗时(ms)")), trText(QStringLiteral("争用(ms)")), trText(QStringLiteral("峰值内存")), trText(QStringLiteral("语句"))},
              QVector<int>{88, 100, 74, 92, 92, 76, 86, 220}, QStringLiteral("newSqlCrdbStatsTable"), statsCard);
    slowStatsTable_->setMinimumHeight(175);
    sLayout->addWidget(slowStatsTable_);
    pageLayout->addWidget(statsCard);

    auto *activeCard = makeCard(container);
    auto *aLayout = makeCardLayout(activeCard,
        isYb ? trText(QStringLiteral("锁等待链与会话终止 (pg_locks)")) : trText(QStringLiteral("活跃集群查询与取消 (SHOW CLUSTER QUERIES)")));
    auto *aBar = new QHBoxLayout();
    if (isYb) {
        lockLimitSpin_ = makeLimitSpin(activeCard, 100);
        aBar->addWidget(lockLimitSpin_);
    }
    aBar->addStretch(1);

    auto *fillBtn = new PushButton(isYb ? trText(QStringLiteral("填充阻塞 PID")) : trText(QStringLiteral("填充查询 ID")), activeCard);
    connect(fillBtn, &PushButton::clicked, this, [this] { onFillCancelTargetFromSelected(); });
    aBar->addWidget(fillBtn);

    auto *previewActiveBtn = new PushButton(trText(QStringLiteral("预览查询 SQL")), activeCard);
    connect(previewActiveBtn, &PushButton::clicked, this, [this] { onPreviewActiveOrLocksSql(); });
    aBar->addWidget(previewActiveBtn);

    loadActiveBtn_ = new PushButton(isYb ? trText(QStringLiteral("加载锁等待链")) : trText(QStringLiteral("加载运行中查询")), activeCard);
    connect(loadActiveBtn_, &PushButton::clicked, this, [this] { onLoadActiveOrLocks(); });
    actionButtons_.append(loadActiveBtn_);
    aBar->addWidget(loadActiveBtn_);
    aLayout->addLayout(aBar);

    activeOrLocksTable_ = isYb
        ? makeStyledTable(
              QStringList{trText(QStringLiteral("被阻塞 PID")), trText(QStringLiteral("被阻塞用户")), trText(QStringLiteral("阻塞 PID")), trText(QStringLiteral("阻塞用户")),
                          trText(QStringLiteral("锁类型")), trText(QStringLiteral("模式")), trText(QStringLiteral("被阻塞语句")), trText(QStringLiteral("阻塞语句"))},
              QVector<int>{86, 88, 76, 88, 86, 100, 150, 150}, QStringLiteral("newSqlYbLocksTable"), activeCard)
        : makeStyledTable(
              QStringList{trText(QStringLiteral("查询 ID")), trText(QStringLiteral("节点")), trText(QStringLiteral("用户")), trText(QStringLiteral("应用")), trText(QStringLiteral("开始时间")), trText(QStringLiteral("阶段")), trText(QStringLiteral("查询语句"))},
              QVector<int>{130, 56, 86, 100, 140, 80, 200}, QStringLiteral("newSqlCrdbQueriesTable"), activeCard);
    activeOrLocksTable_->setMinimumHeight(165);
    aLayout->addWidget(activeOrLocksTable_);

    auto *cancelRow = new QHBoxLayout();
    cancelTargetInput_ = new TextInput(activeCard);
    cancelTargetInput_->setPlaceholderText(isYb ? trText(QStringLiteral("输入要终止的后端 PID")) : trText(QStringLiteral("输入要取消的查询 ID")));
    cancelRow->addWidget(cancelTargetInput_, 1);

    auto *previewCancelBtn = new PushButton(isYb ? trText(QStringLiteral("预览终止 SQL")) : trText(QStringLiteral("预览取消 SQL")), activeCard);
    previewCancelBtn->setObjectName(QStringLiteral("newSqlPreviewCancelBtn"));
    connect(previewCancelBtn, &PushButton::clicked, this, [this] { onPreviewCancelActionSql(); });
    cancelRow->addWidget(previewCancelBtn);

    executeCancelBtn_ = new PushButton(isYb ? trText(QStringLiteral("终止会话")) : trText(QStringLiteral("取消查询")), activeCard);
    connect(executeCancelBtn_, &PushButton::clicked, this, [this] { onExecuteCancelAction(); });
    actionButtons_.append(executeCancelBtn_);
    cancelRow->addWidget(executeCancelBtn_);
    aLayout->addLayout(cancelRow);

    pageLayout->addWidget(activeCard);
    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *NewSqlToolsDialog::buildSettingsAndBackupPage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(4, 0, 4, 8);
    pageLayout->setSpacing(12);
    const bool isYb = (engine_ == NewSqlEngine::YugabyteDb);

    auto *settingsCard = makeCard(container);
    auto *sLayout = makeCardLayout(settingsCard,
        isYb ? trText(QStringLiteral("核心参数 (pg_settings)")) : trText(QStringLiteral("集群参数 (SHOW CLUSTER SETTINGS)")));
    auto *sBar = new QHBoxLayout();
    settingFilterInput_ = new TextInput(settingsCard);
    settingFilterInput_->setPlaceholderText(trText(QStringLiteral("按参数名关键字过滤（可选）")));
    sBar->addWidget(settingFilterInput_, 1);

    auto *previewSettingsBtn = new PushButton(trText(QStringLiteral("预览 SQL")), settingsCard);
    previewSettingsBtn->setObjectName(QStringLiteral("newSqlPreviewSettingsBtn"));
    connect(previewSettingsBtn, &PushButton::clicked, this, [this] { onPreviewSettingsSql(); });
    sBar->addWidget(previewSettingsBtn);

    loadSettingsBtn_ = new PushButton(trText(QStringLiteral("加载参数")), settingsCard);
    loadSettingsBtn_->setProperty("primary", true);
    connect(loadSettingsBtn_, &PushButton::clicked, this, [this] { onLoadSettings(); });
    actionButtons_.append(loadSettingsBtn_);
    sBar->addWidget(loadSettingsBtn_);
    sLayout->addLayout(sBar);

    settingsTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("参数名")), trText(QStringLiteral("当前值")), trText(QStringLiteral("类型")), trText(QStringLiteral("说明"))},
        QVector<int>{220, 140, 86, 260}, QStringLiteral("newSqlSettingsTable"), settingsCard);
    settingsTable_->setMinimumHeight(180);
    sLayout->addWidget(settingsTable_);
    pageLayout->addWidget(settingsCard);

    auto *backupCard = makeCard(container);
    auto *bLayout = makeCardLayout(backupCard,
        isYb ? trText(QStringLiteral("备份 CLI 向导（脱敏 ysql_dump / yb-admin）")) : trText(QStringLiteral("备份与恢复 SQL 向导（BACKUP / RESTORE）")));
    auto *form = new QFormLayout();
    form->setSpacing(8);

    const QString defaultDb = profile_.database.trimmed().isEmpty()
                                  ? (isYb ? QStringLiteral("yugabyte") : QStringLiteral("defaultdb"))
                                  : profile_.database.trimmed();
    backupDbInput_ = new TextInput(backupCard);
    backupDbInput_->setText(defaultDb);
    form->addRow(trText(QStringLiteral("数据库名")), backupDbInput_);

    backupTargetInput_ = new TextInput(backupCard);
    backupTargetInput_->setPlaceholderText(
        isYb ? QStringLiteral("/backups/yugabyte_dump.sql") : QStringLiteral("s3://bucket/path/backup"));
    form->addRow(isYb ? trText(QStringLiteral("导出文件路径")) : trText(QStringLiteral("备份 URI")), backupTargetInput_);

    if (!isYb) {
        backupRevisionCheck_ = new CheckBox(trText(QStringLiteral("包含历史版本 (WITH revision_history)")), backupCard);
        form->addRow(QString{}, backupRevisionCheck_);
    } else {
        const QString host = profile_.host.trimmed().isEmpty() ? QStringLiteral("127.0.0.1") : profile_.host.trimmed();
        ybMasterInput_ = new TextInput(backupCard);
        ybMasterInput_->setText(QStringLiteral("%1:7100").arg(host));
        form->addRow(trText(QStringLiteral("Master 地址")), ybMasterInput_);
        ybBackupDirInput_ = new TextInput(backupCard);
        ybBackupDirInput_->setPlaceholderText(QStringLiteral("/backups/yb_snapshot"));
        form->addRow(trText(QStringLiteral("快照导出目录")), ybBackupDirInput_);
    }
    bLayout->addLayout(form);

    auto *hint = new QLabel(
        isYb ? trText(QStringLiteral("安全提示：生成的命令自动使用 <PASSWORD> 占位符，绝不包含明文密码"))
             : trText(QStringLiteral("安全提示：URI 中的凭据参数会自动脱敏为 <PASSWORD>")),
        backupCard);
    hint->setProperty("muted", true);
    bLayout->addWidget(hint);

    auto *bBtnRow = new QHBoxLayout();
    bBtnRow->addStretch(1);
    auto *previewPrimaryBtn = new PushButton(isYb ? trText(QStringLiteral("预览 ysql_dump 命令")) : trText(QStringLiteral("预览 BACKUP SQL")), backupCard);
    previewPrimaryBtn->setObjectName(QStringLiteral("newSqlPreviewBackupBtn"));
    previewPrimaryBtn->setProperty("primary", true);
    connect(previewPrimaryBtn, &PushButton::clicked, this, [this] { onPreviewPrimaryBackup(); });
    bBtnRow->addWidget(previewPrimaryBtn);

    auto *previewSecondaryBtn = new PushButton(isYb ? trText(QStringLiteral("预览 yb-admin 命令")) : trText(QStringLiteral("预览 RESTORE SQL")), backupCard);
    previewSecondaryBtn->setObjectName(QStringLiteral("newSqlPreviewRestoreOrAdminBtn"));
    connect(previewSecondaryBtn, &PushButton::clicked, this, [this] { onPreviewSecondaryBackup(); });
    bBtnRow->addWidget(previewSecondaryBtn);
    bLayout->addLayout(bBtnRow);

    pageLayout->addWidget(backupCard);
    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *NewSqlToolsDialog::buildConsoleCard() {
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
    consoleOutput_->setObjectName(QStringLiteral("newSqlConsole"));
    consoleOutput_->setReadOnly(true);
    consoleOutput_->setProperty("i18nSkip", true);
    consoleOutput_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    layout->addWidget(consoleOutput_, 1);
    return card;
}

QWidget *NewSqlToolsDialog::buildFooterBar() {
    auto *bar = new QWidget(this);
    auto *layout = new QHBoxLayout(bar);
    layout->setContentsMargins(2, 0, 2, 0);
    layout->setSpacing(8);

    footerStatus_ = new SingleLineStatusLabel(bar);
    footerStatus_->setObjectName(QStringLiteral("newSqlStatusLabel"));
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

void NewSqlToolsDialog::refreshThemeStyles() {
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

void NewSqlToolsDialog::switchToPage(int index) {
    if (sidebar_ && pages_ && index >= 0 && index < pages_->count()) {
        sidebar_->setCurrentRow(index);
        pages_->setCurrentIndex(index);
    }
}

int NewSqlToolsDialog::currentPageIndex() const { return pages_ ? pages_->currentIndex() : -1; }
QString NewSqlToolsDialog::consoleText() const { return consoleOutput_ ? consoleOutput_->toPlainText() : QString{}; }

void NewSqlToolsDialog::setBackupFormValues(const QString &database, const QString &uriOrOutput, bool withRevisionHistory) {
    if (backupDbInput_) backupDbInput_->setText(database);
    if (backupTargetInput_) backupTargetInput_->setText(uriOrOutput);
    if (backupRevisionCheck_) backupRevisionCheck_->setChecked(withRevisionHistory);
}

void NewSqlToolsDialog::setSplitTabletFormValues(const QString &schema, const QString &table,
                                                 int tabletCount, const QString &primaryKeyDef) {
    if (splitSchemaInput_) splitSchemaInput_->setText(schema);
    if (splitTableInput_) splitTableInput_->setText(table);
    if (splitCountSpin_) splitCountSpin_->setValue(tabletCount);
    if (splitPkInput_) splitPkInput_->setText(primaryKeyDef);
}

void NewSqlToolsDialog::setCancelTarget(const QString &value) {
    if (cancelTargetInput_) cancelTargetInput_->setText(value);
}

void NewSqlToolsDialog::appendConsole(const QString &text) {
    if (!consoleOutput_) return;
    if (!consoleOutput_->toPlainText().isEmpty())
        consoleOutput_->appendPlainText(QString{});
    consoleOutput_->appendPlainText(text);
}

void NewSqlToolsDialog::setStatusMessage(const QString &text, const QString &tone) {
    if (footerStatus_) {
        footerStatus_->setText(text);
        setStatusLabelTone(footerStatus_, tone);
    }
}

void NewSqlToolsDialog::setHeaderBadge(const QString &text, const QString &kind) {
    if (!statusBadge_) return;
    statusBadge_->setText(text);
    statusBadge_->setProperty("badgeKind", kind);
    if (auto *st = statusBadge_->style()) {
        st->unpolish(statusBadge_);
        st->polish(statusBadge_);
    }
}

void NewSqlToolsDialog::setBusy(bool busy, const QString &message) {
    busy_ = busy;
    if (cancelBtn_) cancelBtn_->setEnabled(busy);
    for (int i = 0; i < int(actionButtons_.size()); ++i) {
        if (actionButtons_.at(i))
            actionButtons_.at(i)->setEnabled(!busy);
    }
    if (busy) {
        setHeaderBadge(trText(QStringLiteral("执行中")), QStringLiteral("warning"));
        if (!message.isEmpty()) setStatusMessage(message);
    }
}

void NewSqlToolsDialog::cancelActiveTask() {
    if (activeCancel_) {
        activeCancel_->store(true);
        setStatusMessage(trText(QStringLiteral("正在取消任务")), QStringLiteral("warning"));
    }
}

void NewSqlToolsDialog::startWorker(
    const QString &taskLabel,
    std::function<void(const Cancellation &, QPointer<NewSqlToolsDialog>)> task) {
    if (busy_) {
        setStatusMessage(trText(QStringLiteral("已有后台任务正在运行")), QStringLiteral("warning"));
        return;
    }
    activeCancel_ = cancellation();
    const Cancellation cancel = activeCancel_;
    QPointer<NewSqlToolsDialog> self(this);
    setBusy(true, taskLabel);

    QThread *thread = QThread::create([cancel, self, task = std::move(task)] {
        try {
            task(cancel, self);
        } catch (const std::exception &e) {
            const QString err = QString::fromUtf8(e.what());
            if (!self.isNull()) {
                QMetaObject::invokeMethod(self.data(), [self, err] {
                    if (self.isNull()) return;
                    self->appendConsole(trText(QStringLiteral("任务异常：%1")).arg(err));
                    self->setHeaderBadge(trText(QStringLiteral("失败")), QStringLiteral("danger"));
                    self->setStatusMessage(err, QStringLiteral("danger"));
                    self->setBusy(false);
                }, Qt::QueuedConnection);
            }
        } catch (...) {
            if (!self.isNull()) {
                QMetaObject::invokeMethod(self.data(), [self] {
                    if (self.isNull()) return;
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

void NewSqlToolsDialog::finishWorkerWithError(const QString &error) {
    appendConsole(error);
    setHeaderBadge(trText(QStringLiteral("失败")), QStringLiteral("danger"));
    setStatusMessage(error, QStringLiteral("danger"));
    setBusy(false);
}

void NewSqlToolsDialog::runSqlAction(const QString &taskLabel, const QString &sql, const QString &okBadge) {
    appendConsole(sql);
    const ConnectionProfile prof = profile_;
    startWorker(taskLabel, [prof, sql, okBadge](const Cancellation &cancel, QPointer<NewSqlToolsDialog> self) {
        const QueryResult res = executeNewSqlDbaSql(prof, sql, cancel);
        if (self.isNull()) return;
        QMetaObject::invokeMethod(self.data(), [self, res, okBadge] {
            if (self.isNull()) return;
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

void NewSqlToolsDialog::runFetchSql(const QString &taskLabel, const QString &sqlComment, const QString &sql,
                                    int maxRows, std::function<void(const QueryResult &)> onSuccess) {
    appendConsole(QStringLiteral("-- %1\n%2").arg(sqlComment, sql));
    const ConnectionProfile prof = profile_;
    const QueryLimits limits{std::max(1, std::min(maxRows, 500)), 4 * 1024 * 1024, 32768};
    startWorker(taskLabel, [prof, sql, limits, onSuccess = std::move(onSuccess)](
                               const Cancellation &cancel, QPointer<NewSqlToolsDialog> self) mutable {
        const QueryResult res = executeNewSqlDbaSql(prof, sql, cancel, limits);
        if (self.isNull()) return;
        QMetaObject::invokeMethod(self.data(), [self, res, onSuccess = std::move(onSuccess)]() mutable {
            if (self.isNull()) return;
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

void NewSqlToolsDialog::previewText(const QString &comment, const QString &content, const QString &statusMsg) {
    appendConsole(QStringLiteral("-- %1\n%2").arg(comment, content));
    setStatusMessage(statusMsg);
}

void NewSqlToolsDialog::previewNodesSql() {
    if (engine_ == NewSqlEngine::YugabyteDb)
        previewText(QStringLiteral("yb_servers"), buildYbServersSql(), trText(QStringLiteral("已生成 YugabyteDB 节点查询 SQL 预览")));
    else
        previewText(QStringLiteral("kv_node_status"), buildCrdbNodeStatusSql(), trText(QStringLiteral("已生成 CockroachDB 节点状态 SQL 预览")));
}

void NewSqlToolsDialog::previewBackupAction() { onPreviewPrimaryBackup(); }
void NewSqlToolsDialog::onRefreshStatus() { onLoadNodes(); }

void NewSqlToolsDialog::onLoadNodes() {
    if (engine_ == NewSqlEngine::CockroachDb) {
        runFetchSql(trText(QStringLiteral("正在读取集群节点状态")), QStringLiteral("kv_node_status"), buildCrdbNodeStatusSql(), 200,
                    [this](const QueryResult &res) {
                        const auto nodes = parseCrdbNodeStatus(res);
                        populateCrdbNodesTable(nodes);
                        setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                        setStatusMessage(trText(QStringLiteral("已加载 %1 个节点")).arg(int(nodes.size())));
                    });
    } else {
        runFetchSql(trText(QStringLiteral("正在读取 yb_servers")), QStringLiteral("yb_servers"), buildYbServersSql(), 200,
                    [this](const QueryResult &res) {
                        const auto servers = parseYbServers(res);
                        populateYbServersTable(servers);
                        setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                        setStatusMessage(trText(QStringLiteral("已加载 %1 个节点")).arg(int(servers.size())));
                    });
    }
}

void NewSqlToolsDialog::onLoadYbConnections() {
    runFetchSql(trText(QStringLiteral("正在统计活跃连接")), QStringLiteral("Active Connections"), buildYbActiveNodeConnectionsSql(), 200,
                [this](const QueryResult &res) {
                    const auto conns = parseYbActiveNodeConnections(res);
                    populateYbConnsTable(conns);
                    setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                    setStatusMessage(trText(QStringLiteral("已加载 %1 条连接分组")).arg(int(conns.size())));
                });
}

void NewSqlToolsDialog::onPreviewRangesOrTablesSql() {
    try {
        if (engine_ == NewSqlEngine::CockroachDb) {
            previewText(QStringLiteral("ranges_no_leases"),
                        buildCrdbRangesNoLeasesSql(rangeDbOrSchemaInput_->text(), rangeTableInput_->text(), rangeLimitSpin_->value()),
                        trText(QStringLiteral("已生成 Range 查询 SQL 预览")));
        } else {
            previewText(QStringLiteral("pg_stat_user_tables + yb_table_properties"),
                        buildYbTableStatsAndPropertiesSql(rangeDbOrSchemaInput_->text(), rangeLimitSpin_->value()),
                        trText(QStringLiteral("已生成表与 Tablet 统计 SQL 预览")));
        }
    } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}

void NewSqlToolsDialog::onLoadCrdbShowRanges() {
    try {
        runFetchSql(trText(QStringLiteral("正在执行 SHOW RANGES")), QStringLiteral("SHOW RANGES"),
                    buildCrdbShowRangesSql(rangeDbOrSchemaInput_->text(), rangeTableInput_->text()), 500,
                    [this](const QueryResult &res) {
                        const auto ranges = parseCrdbRanges(res);
                        populateCrdbRangesTable(ranges);
                        setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                        setStatusMessage(trText(QStringLiteral("已加载 %1 条 Range")).arg(int(ranges.size())));
                    });
    } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}

void NewSqlToolsDialog::onLoadCrdbRangesNoLeases() {
    const int limit = rangeLimitSpin_->value();
    try {
        runFetchSql(trText(QStringLiteral("正在查询 ranges_no_leases")), QStringLiteral("ranges_no_leases"),
                    buildCrdbRangesNoLeasesSql(rangeDbOrSchemaInput_->text(), rangeTableInput_->text(), limit), limit,
                    [this](const QueryResult &res) {
                        const auto ranges = parseCrdbRanges(res);
                        populateCrdbRangesTable(ranges);
                        setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                        setStatusMessage(trText(QStringLiteral("已加载 %1 条 Range")).arg(int(ranges.size())));
                    });
    } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}

void NewSqlToolsDialog::onPreviewHotRangesSql() {
    previewText(QStringLiteral("hot_ranges"), buildCrdbHotRangesSql(hotLimitSpin_->value()), trText(QStringLiteral("已生成热点 Ranges SQL 预览")));
}

void NewSqlToolsDialog::onLoadCrdbHotRanges() {
    const int limit = hotLimitSpin_->value();
    runFetchSql(trText(QStringLiteral("正在查询热点 Ranges")), QStringLiteral("hot_ranges"), buildCrdbHotRangesSql(limit), limit,
                [this](const QueryResult &res) {
                    const auto hot = parseCrdbHotRanges(res);
                    populateCrdbHotRangesTable(hot);
                    setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                    setStatusMessage(trText(QStringLiteral("已加载 %1 条热点 Range")).arg(int(hot.size())));
                });
}

void NewSqlToolsDialog::onLoadYbTableStats() {
    const int limit = rangeLimitSpin_->value();
    try {
        runFetchSql(trText(QStringLiteral("正在读取表与 Tablet 统计")), QStringLiteral("yb_table_properties"),
                    buildYbTableStatsAndPropertiesSql(rangeDbOrSchemaInput_->text(), limit), limit,
                    [this](const QueryResult &res) {
                        const auto tables = parseYbTableTabletStats(res);
                        populateYbTableStatsTable(tables);
                        setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                        setStatusMessage(trText(QStringLiteral("已加载 %1 张表统计")).arg(int(tables.size())));
                    });
    } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}

void NewSqlToolsDialog::onPreviewYbSplitTabletsSql() {
    try {
        previewText(QStringLiteral("SPLIT INTO TABLETS"),
                    buildYbSplitTabletsSql(splitSchemaInput_->text(), splitTableInput_->text(),
                                           splitCountSpin_->value(), splitPkInput_->text()),
                    trText(QStringLiteral("已生成 SPLIT INTO TABLETS DDL 预览")));
    } catch (const std::exception &e) {
        const QString msg = QString::fromUtf8(e.what());
        appendConsole(trText(QStringLiteral("参数校验失败：%1")).arg(msg));
        setStatusMessage(msg, QStringLiteral("danger"));
    }
}

void NewSqlToolsDialog::onPreviewSlowStatsSql() {
    try {
        if (engine_ == NewSqlEngine::CockroachDb)
            previewText(QStringLiteral("node_statement_statistics"),
                        buildCrdbNodeStatementStatsSql(crdbAppFilterInput_->text(), slowLimitSpin_->value()),
                        trText(QStringLiteral("已生成语句统计 SQL 预览")));
        else
            previewText(QStringLiteral("pg_stat_statements"),
                        buildYbStatStatementsSql(slowLimitSpin_->value()),
                        trText(QStringLiteral("已生成 pg_stat_statements SQL 预览")));
    } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}

void NewSqlToolsDialog::onLoadSlowStats() {
    const int limit = slowLimitSpin_->value();
    try {
        if (engine_ == NewSqlEngine::CockroachDb) {
            runFetchSql(trText(QStringLiteral("正在读取语句统计")), QStringLiteral("node_statement_statistics"),
                        buildCrdbNodeStatementStatsSql(crdbAppFilterInput_->text(), limit), limit,
                        [this](const QueryResult &res) {
                            const auto stats = parseCrdbStatementStats(res);
                            populateCrdbStatsTable(stats);
                            setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                            setStatusMessage(trText(QStringLiteral("已加载 %1 条语句统计")).arg(int(stats.size())));
                        });
        } else {
            runFetchSql(trText(QStringLiteral("正在读取 pg_stat_statements")), QStringLiteral("pg_stat_statements"),
                        buildYbStatStatementsSql(limit), limit,
                        [this](const QueryResult &res) {
                            const auto stats = parseYbStatStatements(res);
                            populateYbStatsTable(stats);
                            setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                            setStatusMessage(trText(QStringLiteral("已加载 %1 条慢 SQL 汇总")).arg(int(stats.size())));
                        });
        }
    } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}

void NewSqlToolsDialog::onPreviewActiveOrLocksSql() {
    if (engine_ == NewSqlEngine::CockroachDb)
        previewText(QStringLiteral("SHOW CLUSTER QUERIES"), buildCrdbShowClusterQueriesSql(), trText(QStringLiteral("已生成集群查询列表 SQL 预览")));
    else
        previewText(QStringLiteral("pg_locks wait chain"), buildYbLockWaitChainSql(lockLimitSpin_->value()), trText(QStringLiteral("已生成锁等待链 SQL 预览")));
}

void NewSqlToolsDialog::onLoadActiveOrLocks() {
    if (engine_ == NewSqlEngine::CockroachDb) {
        runFetchSql(trText(QStringLiteral("正在查询集群运行中查询")), QStringLiteral("SHOW CLUSTER QUERIES"),
                    buildCrdbShowClusterQueriesSql(), 200,
                    [this](const QueryResult &res) {
                        crdbQueryEntries_ = parseCrdbClusterQueries(res);
                        populateCrdbQueriesTable(crdbQueryEntries_);
                        setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                        setStatusMessage(trText(QStringLiteral("已加载 %1 条运行中查询")).arg(int(crdbQueryEntries_.size())));
                    });
    } else {
        const int limit = lockLimitSpin_->value();
        runFetchSql(trText(QStringLiteral("正在查询锁等待链")), QStringLiteral("pg_locks"), buildYbLockWaitChainSql(limit), limit,
                    [this](const QueryResult &res) {
                        ybLockEntries_ = parseYbLockWaitChain(res);
                        populateYbLocksTable(ybLockEntries_);
                        setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                        setStatusMessage(trText(QStringLiteral("已加载 %1 条锁等待记录")).arg(int(ybLockEntries_.size())));
                    });
    }
}

void NewSqlToolsDialog::onFillCancelTargetFromSelected() {
    const int row = activeOrLocksTable_ ? activeOrLocksTable_->currentRow() : -1;
    if (engine_ == NewSqlEngine::CockroachDb && row >= 0 && row < int(crdbQueryEntries_.size())) {
        cancelTargetInput_->setText(crdbQueryEntries_.at(row).queryId);
        setStatusMessage(trText(QStringLiteral("已填充选中的查询 ID")));
        return;
    }
    if (engine_ == NewSqlEngine::YugabyteDb && row >= 0 && row < int(ybLockEntries_.size())) {
        cancelTargetInput_->setText(QString::number(ybLockEntries_.at(row).blockingPid));
        setStatusMessage(trText(QStringLiteral("已填充选中的阻塞 PID")));
        return;
    }
    setStatusMessage(trText(QStringLiteral("请先在列表中选择一条记录")), QStringLiteral("warning"));
}

void NewSqlToolsDialog::onPreviewCancelActionSql() {
    try {
        if (engine_ == NewSqlEngine::CockroachDb) {
            previewText(QStringLiteral("CANCEL QUERY"), buildCrdbCancelQuerySql(cancelTargetInput_->text()), trText(QStringLiteral("已生成取消查询 SQL 预览")));
        } else {
            bool ok = false;
            const qint64 pid = cancelTargetInput_->text().trimmed().toLongLong(&ok);
            if (!ok) throw std::runtime_error(trText(QStringLiteral("进程 PID 必须为有效的正整数")).toStdString());
            previewText(QStringLiteral("pg_terminate_backend"), buildYbTerminateBackendSql(pid), trText(QStringLiteral("已生成终止会话 SQL 预览")));
        }
    } catch (const std::exception &e) {
        const QString msg = QString::fromUtf8(e.what());
        appendConsole(trText(QStringLiteral("参数校验失败：%1")).arg(msg));
        setStatusMessage(msg, QStringLiteral("danger"));
    }
}

void NewSqlToolsDialog::onExecuteCancelAction() {
    try {
        if (engine_ == NewSqlEngine::CockroachDb) {
            runSqlAction(trText(QStringLiteral("正在取消查询")), buildCrdbCancelQuerySql(cancelTargetInput_->text()), trText(QStringLiteral("完成")));
        } else {
            bool ok = false;
            const qint64 pid = cancelTargetInput_->text().trimmed().toLongLong(&ok);
            if (!ok) throw std::runtime_error(trText(QStringLiteral("进程 PID 必须为有效的正整数")).toStdString());
            runSqlAction(trText(QStringLiteral("正在终止会话")), buildYbTerminateBackendSql(pid), trText(QStringLiteral("完成")));
        }
    } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}

void NewSqlToolsDialog::onPreviewSettingsSql() {
    try {
        const QString filter = settingFilterInput_->text();
        if (engine_ == NewSqlEngine::CockroachDb)
            previewText(QStringLiteral("SHOW CLUSTER SETTINGS"), buildCrdbClusterSettingsSql(filter), trText(QStringLiteral("已生成集群参数 SQL 预览")));
        else
            previewText(QStringLiteral("pg_settings"), buildYbKeySettingsSql(filter), trText(QStringLiteral("已生成核心参数 SQL 预览")));
    } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}

void NewSqlToolsDialog::onLoadSettings() {
    try {
        const QString filter = settingFilterInput_->text();
        const QString sql = (engine_ == NewSqlEngine::YugabyteDb) ? buildYbKeySettingsSql(filter) : buildCrdbClusterSettingsSql(filter);
        runFetchSql(trText(QStringLiteral("正在读取参数配置")), QStringLiteral("Cluster Settings"), sql, 200,
                    [this](const QueryResult &res) {
                        const auto items = parseNewSqlSettings(res);
                        populateSettingsTable(items);
                        setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                        setStatusMessage(trText(QStringLiteral("已加载 %1 项参数")).arg(int(items.size())));
                    });
    } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}

void NewSqlToolsDialog::onPreviewPrimaryBackup() {
    try {
        if (engine_ == NewSqlEngine::CockroachDb) {
            const bool rev = backupRevisionCheck_ && backupRevisionCheck_->isChecked();
            previewText(QStringLiteral("BACKUP DATABASE"),
                        buildCrdbBackupSql(backupDbInput_->text(), backupTargetInput_->text(), rev),
                        trText(QStringLiteral("已生成脱敏 BACKUP SQL 预览")));
        } else {
            previewText(QStringLiteral("ysql_dump (redacted)"),
                        buildYbDumpCommand(profile_, backupDbInput_->text(), backupTargetInput_->text()),
                        trText(QStringLiteral("已生成脱敏 ysql_dump 命令预览")));
        }
    } catch (const std::exception &e) {
        const QString msg = QString::fromUtf8(e.what());
        appendConsole(trText(QStringLiteral("参数校验失败：%1")).arg(msg));
        setStatusMessage(msg, QStringLiteral("danger"));
    }
}

void NewSqlToolsDialog::onPreviewSecondaryBackup() {
    try {
        if (engine_ == NewSqlEngine::CockroachDb) {
            previewText(QStringLiteral("RESTORE DATABASE"),
                        buildCrdbRestoreSql(backupDbInput_->text(), backupTargetInput_->text()),
                        trText(QStringLiteral("已生成脱敏 RESTORE SQL 预览")));
        } else {
            previewText(QStringLiteral("yb-admin snapshot backup"),
                        buildYbAdminBackupCommand(ybMasterInput_->text(), backupDbInput_->text(), ybBackupDirInput_->text()),
                        trText(QStringLiteral("已生成 yb-admin 备份命令预览")));
        }
    } catch (const std::exception &e) {
        const QString msg = QString::fromUtf8(e.what());
        appendConsole(trText(QStringLiteral("参数校验失败：%1")).arg(msg));
        setStatusMessage(msg, QStringLiteral("danger"));
    }
}

void NewSqlToolsDialog::populateCrdbNodesTable(const QVector<CrdbNodeStatus> &nodes) {
    primaryNodeTable_->setRowCount(int(nodes.size()));
    const Qt::Alignment rA = Qt::AlignRight | Qt::AlignVCenter, lA = Qt::AlignLeft | Qt::AlignVCenter;
    const QVector<Qt::Alignment> aligns{rA, lA, lA, lA, Qt::AlignCenter, rA, rA, rA, rA, rA, lA};
    for (int r = 0; r < int(nodes.size()); ++r) {
        const auto &n = nodes.at(r);
        setRowValues(primaryNodeTable_, r, QStringList{numText(n.nodeId), n.address, n.locality, n.buildTag,
            n.isLive ? trText(QStringLiteral("是")) : trText(QStringLiteral("否")), numText(n.ranges), numText(n.leases), formatBytes(n.capacityBytes),
            formatBytes(n.usedBytes), formatBytes(n.availableBytes), n.startedAt}, aligns);
    }
}

void NewSqlToolsDialog::populateYbServersTable(const QVector<YbServerInfo> &servers) {
    primaryNodeTable_->setRowCount(int(servers.size()));
    const Qt::Alignment rA = Qt::AlignRight | Qt::AlignVCenter, lA = Qt::AlignLeft | Qt::AlignVCenter;
    const QVector<Qt::Alignment> aligns{lA, rA, rA, Qt::AlignCenter, lA, lA, lA, lA, lA};
    for (int r = 0; r < int(servers.size()); ++r) {
        const auto &s = servers.at(r);
        setRowValues(primaryNodeTable_, r, QStringList{s.host, numText(s.port), numText(s.numConnections),
            s.nodeType, s.cloud, s.region, s.zone, s.publicIp, s.uuid}, aligns);
    }
}

void NewSqlToolsDialog::populateYbConnsTable(const QVector<YbNodeConnectionSummary> &conns) {
    if (!secondaryNodeTable_) return;
    secondaryNodeTable_->setRowCount(int(conns.size()));
    const Qt::Alignment lA = Qt::AlignLeft | Qt::AlignVCenter;
    const QVector<Qt::Alignment> aligns{lA, lA, lA, Qt::AlignCenter, Qt::AlignRight | Qt::AlignVCenter};
    for (int r = 0; r < int(conns.size()); ++r) {
        const auto &c = conns.at(r);
        setRowValues(secondaryNodeTable_, r, QStringList{c.applicationName, c.databaseName, c.userName, c.state, numText(c.connectionCount)}, aligns);
    }
}

void NewSqlToolsDialog::populateCrdbRangesTable(const QVector<CrdbRangeInfo> &ranges) {
    rangeTable_->setRowCount(int(ranges.size()));
    const Qt::Alignment rA = Qt::AlignRight | Qt::AlignVCenter, lA = Qt::AlignLeft | Qt::AlignVCenter;
    const QVector<Qt::Alignment> aligns{rA, lA, lA, lA, lA, lA, rA, lA, rA};
    for (int r = 0; r < int(ranges.size()); ++r) {
        const auto &it = ranges.at(r);
        setRowValues(rangeTable_, r, QStringList{numText(it.rangeId), it.databaseName, it.schemaName, it.tableName,
            it.startKey, it.endKey, numText(it.leaseHolder), it.replicas, formatBytes(it.rangeSizeBytes)}, aligns);
    }
}

void NewSqlToolsDialog::populateCrdbHotRangesTable(const QVector<CrdbHotRangeInfo> &hotRanges) {
    if (!hotRangeTable_) return;
    hotRangeTable_->setRowCount(int(hotRanges.size()));
    const Qt::Alignment rA = Qt::AlignRight | Qt::AlignVCenter, lA = Qt::AlignLeft | Qt::AlignVCenter;
    const QVector<Qt::Alignment> aligns{rA, rA, rA, lA, lA, lA, rA, rA, rA};
    for (int r = 0; r < int(hotRanges.size()); ++r) {
        const auto &h = hotRanges.at(r);
        setRowValues(hotRangeTable_, r, QStringList{numText(h.nodeId), numText(h.storeId), numText(h.rangeId),
            h.databaseName, h.tableName, h.indexName, fixedText(h.qps, 1),
            formatBytes(static_cast<qint64>(h.writtenBytesPerSec)), formatBytes(static_cast<qint64>(h.readBytesPerSec))}, aligns);
    }
}

void NewSqlToolsDialog::populateYbTableStatsTable(const QVector<YbTableTabletInfo> &tables) {
    rangeTable_->setRowCount(int(tables.size()));
    const Qt::Alignment rA = Qt::AlignRight | Qt::AlignVCenter, lA = Qt::AlignLeft | Qt::AlignVCenter;
    const QVector<Qt::Alignment> aligns{lA, lA, rA, rA, rA, rA, rA, rA, rA, Qt::AlignCenter};
    for (int r = 0; r < int(tables.size()); ++r) {
        const auto &t = tables.at(r);
        setRowValues(rangeTable_, r, QStringList{t.schemaName, t.tableName, numText(t.seqScan), numText(t.idxScan),
            numText(t.nTupIns), numText(t.nTupUpd), numText(t.nTupDel), numText(t.nLiveTup),
            numText(t.numTablets), t.colocationInfo}, aligns);
    }
}

void NewSqlToolsDialog::populateCrdbStatsTable(const QVector<CrdbStatementStat> &stats) {
    slowStatsTable_->setRowCount(int(stats.size()));
    const Qt::Alignment rA = Qt::AlignRight | Qt::AlignVCenter, lA = Qt::AlignLeft | Qt::AlignVCenter;
    const QVector<Qt::Alignment> aligns{lA, lA, rA, rA, rA, rA, rA, lA};
    for (int r = 0; r < int(stats.size()); ++r) {
        const auto &s = stats.at(r);
        setRowValues(slowStatsTable_, r, QStringList{s.key.left(12), s.appName, numText(s.execCount),
            fixedText(s.avgLatencyMs), fixedText(s.maxLatencyMs), fixedText(s.contentionMs),
            formatBytes(s.maxMemBytes), s.query.simplified().left(180)}, aligns);
    }
}

void NewSqlToolsDialog::populateCrdbQueriesTable(const QVector<CrdbClusterQuery> &queries) {
    activeOrLocksTable_->setRowCount(int(queries.size()));
    const Qt::Alignment lA = Qt::AlignLeft | Qt::AlignVCenter;
    const QVector<Qt::Alignment> aligns{lA, Qt::AlignRight | Qt::AlignVCenter, lA, lA, lA, Qt::AlignCenter, lA};
    for (int r = 0; r < int(queries.size()); ++r) {
        const auto &q = queries.at(r);
        setRowValues(activeOrLocksTable_, r, QStringList{q.queryId, numText(q.nodeId), q.userName,
            q.applicationName, q.startTime, q.phase, q.query.simplified().left(180)}, aligns);
    }
}

void NewSqlToolsDialog::populateYbStatsTable(const QVector<YbStatementStat> &stats) {
    slowStatsTable_->setRowCount(int(stats.size()));
    const Qt::Alignment rA = Qt::AlignRight | Qt::AlignVCenter, lA = Qt::AlignLeft | Qt::AlignVCenter;
    const QVector<Qt::Alignment> aligns{lA, rA, rA, rA, rA, rA, lA};
    for (int r = 0; r < int(stats.size()); ++r) {
        const auto &s = stats.at(r);
        setRowValues(slowStatsTable_, r, QStringList{s.queryId, numText(s.calls), fixedText(s.totalExecTimeMs),
            fixedText(s.meanExecTimeMs), fixedText(s.maxExecTimeMs), numText(s.rows), s.query.simplified().left(180)}, aligns);
    }
}

void NewSqlToolsDialog::populateYbLocksTable(const QVector<YbLockWaitInfo> &locks) {
    activeOrLocksTable_->setRowCount(int(locks.size()));
    const Qt::Alignment rA = Qt::AlignRight | Qt::AlignVCenter, lA = Qt::AlignLeft | Qt::AlignVCenter;
    const QVector<Qt::Alignment> aligns{rA, lA, rA, lA, Qt::AlignCenter, lA, lA, lA};
    for (int r = 0; r < int(locks.size()); ++r) {
        const auto &l = locks.at(r);
        setRowValues(activeOrLocksTable_, r, QStringList{numText(l.blockedPid), l.blockedUser,
            numText(l.blockingPid), l.blockingUser, l.lockType, l.mode,
            l.blockedQuery.simplified().left(140), l.blockingQuery.simplified().left(140)}, aligns);
    }
}

void NewSqlToolsDialog::populateSettingsTable(const QVector<NewSqlSettingItem> &items) {
    settingsTable_->setRowCount(int(items.size()));
    const Qt::Alignment lA = Qt::AlignLeft | Qt::AlignVCenter;
    const QVector<Qt::Alignment> aligns{lA, lA, Qt::AlignCenter, lA};
    for (int r = 0; r < int(items.size()); ++r) {
        const auto &it = items.at(r);
        setRowValues(settingsTable_, r, QStringList{it.variable, it.value, it.settingType, it.description}, aligns);
    }
}

} // namespace quesail::ui
