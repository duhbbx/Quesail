// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "dba_cluster_attach.hpp"
#include "saphana_tools_dialog.hpp"

#include "quesail/i18n.hpp"
#include "select.hpp"
#include "theme_style.hpp"

#include <QAbstractItemView>
#include <QApplication>
#include <QCheckBox>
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

NumberInput *makeLimitSpin(QWidget *parent, int value, int maxVal = 500) {
    auto *spin = new NumberInput(parent);
    spin->setRange(1, maxVal);
    spin->setValue(value);
    return spin;
}

PushButton *makeActionBtn(const QString &text, QWidget *parent, const QString &objName = {}, bool primary = false) {
    auto *btn = new PushButton(text, parent);
    if (!objName.isEmpty())
        btn->setObjectName(objName);
    if (primary)
        btn->setProperty("primary", true);
    return btn;
}

void setRowValues(QTableWidget *table, int row, const QStringList &values, const QVector<Qt::Alignment> &aligns = {}) {
    for (int c = 0; c < int(values.size()); ++c) {
        const Qt::Alignment align = (c < int(aligns.size())) ? aligns.at(c) : (Qt::AlignLeft | Qt::AlignVCenter);
        table->setItem(row, c, makeTextItem(values.at(c), align));
    }
}

QString numText(qint64 value) { return QString::number(value); }
QString pctText(double value) { return QStringLiteral("%1%").arg(QString::number(value, 'f', 2)); }
QString fixedText(double value, int prec = 2) { return QString::number(value, 'f', prec); }

QString connectionSubtitle(const ConnectionProfile &profile) {
    const QString host = profile.host.trimmed().isEmpty() ? QStringLiteral("localhost") : profile.host.trimmed();
    const QString name = profile.name.trimmed().isEmpty() ? host : profile.name.trimmed();
    const QString db = profile.database.trimmed().isEmpty() ? QStringLiteral("HXE") : profile.database.trimmed();
    const QString user = profile.user.trimmed();
    if (!user.isEmpty())
        return QStringLiteral("%1  ·  %2@%3:%4  ·  %5").arg(name, user, host).arg(profile.port).arg(db);
    return QStringLiteral("%1  ·  %2:%3  ·  %4").arg(name, host).arg(profile.port).arg(db);
}

QString formatQueryResultSummary(const QueryResult &res) {
    if (res.cancelled)
        return trText(QStringLiteral("操作已取消"));
    if (!res.error.isEmpty())
        return trText(QStringLiteral("执行失败：%1")).arg(res.error);
    return trText(QStringLiteral("执行成功（影响行数：%1，返回行数：%2，耗时：%3 ms）"))
        .arg(res.affectedRows).arg(int(res.rows.size())).arg(res.elapsedMs);
}

template <typename Fn>
void runGuarded(Fn &&fn, const std::function<void(const QString &)> &onErr) {
    try {
        fn();
    } catch (const std::exception &e) {
        onErr(QString::fromUtf8(e.what()));
    }
}

} // namespace

SapHanaToolsDialog::SapHanaToolsDialog(const ConnectionProfile &profile, QWidget *parent)
    : Dialog(parent), profile_(profile) {
    setAttribute(Qt::WA_DeleteOnClose, true);
    setObjectName(QStringLiteral("sapHanaToolsDialog"));
    setWindowTitle(trText(QStringLiteral("SAP HANA DBA 工具箱")));
    resize(1020, 700);
    setMinimumSize(860, 580);

    buildUi();
    applyTheme(this);
    bindThemeRefresh(this, [this] { refreshThemeStyles(); });
    refreshThemeStyles();
    setStatusMessage(trText(QStringLiteral("就绪")));
}

SapHanaToolsDialog::~SapHanaToolsDialog() {
    if (activeCancel_)
        activeCancel_->store(true);
}

void SapHanaToolsDialog::buildUi() {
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
    sidebar_->setObjectName(QStringLiteral("sapHanaSidebar"));
    sidebar_->setFixedWidth(188);
    sidebar_->addItems(QStringList{
        trText(QStringLiteral("内存与服务水位")),
        trText(QStringLiteral("列存表与 Delta Merge")),
        trText(QStringLiteral("阻塞事务与昂贵 SQL")),
        trText(QStringLiteral("备份目录与脚本向导"))
    });
    topLayout->addWidget(sidebar_);

    pages_ = new QStackedWidget(topPane);
    pages_->setObjectName(QStringLiteral("sapHanaPages"));
    pages_->addWidget(buildMemoryPage());
    pages_->addWidget(buildColumnStorePage());
    pages_->addWidget(buildLocksAndSqlPage());
    pages_->addWidget(buildBackupPage());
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

QFrame *SapHanaToolsDialog::makeCard(QWidget *parent) {
    auto *card = new QFrame(parent);
    styleCardPanel(card);
    cards_.append(card);
    return card;
}

QWidget *SapHanaToolsDialog::wrapInScrollPage(QWidget *content) {
    auto *scroll = new QScrollArea(pages_);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    scroll->setWidget(content);
    return scroll;
}

QTableWidget *SapHanaToolsDialog::makeStyledTable(const QStringList &headers,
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

QWidget *SapHanaToolsDialog::buildHeaderCard() {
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
    auto *title = new QLabel(trText(QStringLiteral("SAP HANA DBA 工具箱")), card);
    applyRelativeFont(title, 3, true);
    textCol->addWidget(title);
    auto *subtitle = new QLabel(connectionSubtitle(profile_), card);
    subtitle->setProperty("i18nSkip", true);
    subtitle->setProperty("muted", true);
    textCol->addWidget(subtitle);
    layout->addLayout(textCol, 1);

    statusBadge_ = makeBadgeLabel(trText(QStringLiteral("就绪")), QStringLiteral("default"), card);
    statusBadge_->setObjectName(QStringLiteral("sapHanaStatusBadge"));
    layout->addWidget(statusBadge_);

    refreshStatusBtn_ = makeActionBtn(trText(QStringLiteral("刷新状态")), card, QStringLiteral("sapHanaRefreshStatusBtn"));
    connect(refreshStatusBtn_, &PushButton::clicked, this, [this] { onRefreshStatus(); });
    layout->addWidget(refreshStatusBtn_);
    return card;
}

QWidget *SapHanaToolsDialog::buildMemoryPage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(0, 0, 4, 0);
    pageLayout->setSpacing(12);

    // Service memory
    auto *svcCard = makeCard(container);
    auto *svcLayout = makeCardLayout(svcCard);
    auto *svcHeader = new QHBoxLayout();
    svcHeader->setSpacing(8);
    svcHeader->addWidget(makeSectionTitle(trText(QStringLiteral("服务内存水位 (M_SERVICE_MEMORY)")), svcCard));
    svcHeader->addStretch(1);
    svcHeader->addWidget(new QLabel(trText(QStringLiteral("上限")), svcCard));
    serviceMemLimitSpin_ = makeLimitSpin(svcCard, 100);
    auto *svcPreviewBtn = makeActionBtn(trText(QStringLiteral("预览 SQL")), svcCard, QStringLiteral("sapHanaPreviewServiceMemBtn"));
    connect(svcPreviewBtn, &PushButton::clicked, this, [this] { previewServiceMemorySql(); });
    serviceMemLoadBtn_ = makeActionBtn(trText(QStringLiteral("刷新服务内存")), svcCard, {}, true);
    connect(serviceMemLoadBtn_, &PushButton::clicked, this, [this] { onLoadServiceMemory(); });
    svcHeader->addWidget(serviceMemLimitSpin_);
    svcHeader->addWidget(svcPreviewBtn);
    svcHeader->addWidget(serviceMemLoadBtn_);
    svcLayout->addLayout(svcHeader);

    serviceMemTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("主机")), trText(QStringLiteral("端口")), trText(QStringLiteral("服务名")),
                    trText(QStringLiteral("已用内存")), trText(QStringLiteral("有效上限")), trText(QStringLiteral("有效占比")),
                    trText(QStringLiteral("峰值内存")), trText(QStringLiteral("堆内存")), trText(QStringLiteral("共享内存"))},
        QVector<int>{120, 62, 110, 96, 96, 82, 96, 92, 92}, QStringLiteral("sapHanaServiceMemoryTable"), svcCard);
    serviceMemTable_->setMinimumHeight(150);
    svcLayout->addWidget(serviceMemTable_);
    pageLayout->addWidget(svcCard);

    // Host resources
    auto *hostCard = makeCard(container);
    auto *hostLayout = makeCardLayout(hostCard);
    auto *hostHeader = new QHBoxLayout();
    hostHeader->setSpacing(8);
    hostHeader->addWidget(makeSectionTitle(trText(QStringLiteral("主机资源利用率 (M_HOST_RESOURCE_UTILIZATION)")), hostCard));
    hostHeader->addStretch(1);
    hostHeader->addWidget(new QLabel(trText(QStringLiteral("上限")), hostCard));
    hostUtilLimitSpin_ = makeLimitSpin(hostCard, 50);
    auto *hostPreviewBtn = makeActionBtn(trText(QStringLiteral("预览 SQL")), hostCard);
    connect(hostPreviewBtn, &PushButton::clicked, this, [this] {
        previewSqlText(QStringLiteral("M_HOST_RESOURCE_UTILIZATION"),
                       buildSapHanaHostResourceSql(hostUtilLimitSpin_->value()),
                       trText(QStringLiteral("已生成主机资源查询 SQL 预览")));
    });
    hostUtilLoadBtn_ = makeActionBtn(trText(QStringLiteral("刷新主机资源")), hostCard);
    connect(hostUtilLoadBtn_, &PushButton::clicked, this, [this] { onLoadHostResources(); });
    hostHeader->addWidget(hostUtilLimitSpin_);
    hostHeader->addWidget(hostPreviewBtn);
    hostHeader->addWidget(hostUtilLoadBtn_);
    hostLayout->addLayout(hostHeader);

    hostUtilTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("主机")), trText(QStringLiteral("CPU 占比")), trText(QStringLiteral("内存占比")),
                    trText(QStringLiteral("已用物理内存")), trText(QStringLiteral("空闲物理内存")),
                    trText(QStringLiteral("磁盘占比")), trText(QStringLiteral("磁盘已用")), trText(QStringLiteral("采样时间"))},
        QVector<int>{120, 78, 78, 102, 102, 78, 96, 130}, QStringLiteral("sapHanaHostUtilTable"), hostCard);
    hostUtilTable_->setMinimumHeight(130);
    hostLayout->addWidget(hostUtilTable_);
    pageLayout->addWidget(hostCard);

    // Tenant database overview
    auto *dbCard = makeCard(container);
    auto *dbLayout = makeCardLayout(dbCard);
    auto *dbHeader = new QHBoxLayout();
    dbHeader->setSpacing(8);
    dbHeader->addWidget(makeSectionTitle(trText(QStringLiteral("数据库与租户概览 (M_DATABASE)")), dbCard));
    dbHeader->addStretch(1);
    auto *dbPreviewBtn = makeActionBtn(trText(QStringLiteral("预览 SQL")), dbCard);
    connect(dbPreviewBtn, &PushButton::clicked, this, [this] {
        previewSqlText(QStringLiteral("M_DATABASE"), buildSapHanaDatabaseOverviewSql(),
                       trText(QStringLiteral("已生成数据库概览 SQL 预览")));
    });
    databaseLoadBtn_ = makeActionBtn(trText(QStringLiteral("刷新概览")), dbCard);
    connect(databaseLoadBtn_, &PushButton::clicked, this, [this] { onLoadDatabases(); });
    dbHeader->addWidget(dbPreviewBtn);
    dbHeader->addWidget(databaseLoadBtn_);
    dbLayout->addLayout(dbHeader);

    databaseTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("数据库名")), trText(QStringLiteral("状态")),
                    trText(QStringLiteral("状态详情")), trText(QStringLiteral("重启模式")),
                    trText(QStringLiteral("OS 用户")), trText(QStringLiteral("描述"))},
        QVector<int>{120, 80, 130, 90, 96, 160}, QStringLiteral("sapHanaDatabaseTable"), dbCard);
    databaseTable_->setMinimumHeight(110);
    dbLayout->addWidget(databaseTable_);
    pageLayout->addWidget(dbCard);
    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *SapHanaToolsDialog::buildColumnStorePage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(0, 0, 4, 0);
    pageLayout->setSpacing(12);

    // Column store tables
    auto *csCard = makeCard(container);
    auto *csLayout = makeCardLayout(csCard, trText(QStringLiteral("列存表内存与 Delta 占比 (M_CS_TABLES)")));
    auto *csControls = new QHBoxLayout();
    csControls->setSpacing(8);
    csSchemaFilterInput_ = new TextInput(csCard);
    csSchemaFilterInput_->setPlaceholderText(trText(QStringLiteral("Schema 过滤")));
    csTableFilterInput_ = new TextInput(csCard);
    csTableFilterInput_->setPlaceholderText(trText(QStringLiteral("表名过滤")));
    csLimitSpin_ = makeLimitSpin(csCard, 100);
    auto *csPreviewBtn = makeActionBtn(trText(QStringLiteral("预览 SQL")), csCard);
    connect(csPreviewBtn, &PushButton::clicked, this, [this] { onPreviewCsTablesSql(); });
    csLoadBtn_ = makeActionBtn(trText(QStringLiteral("查询列存表")), csCard, {}, true);
    connect(csLoadBtn_, &PushButton::clicked, this, [this] { onLoadCsTables(); });
    csControls->addWidget(new QLabel(QStringLiteral("Schema"), csCard));
    csControls->addWidget(csSchemaFilterInput_, 1);
    csControls->addWidget(new QLabel(trText(QStringLiteral("表名")), csCard));
    csControls->addWidget(csTableFilterInput_, 1);
    csControls->addWidget(new QLabel(trText(QStringLiteral("上限")), csCard));
    csControls->addWidget(csLimitSpin_);
    csControls->addWidget(csPreviewBtn);
    csControls->addWidget(csLoadBtn_);
    csLayout->addLayout(csControls);

    csTablesTable_ = makeStyledTable(
        QStringList{QStringLiteral("Schema"), trText(QStringLiteral("表名")), trText(QStringLiteral("分区")),
                    trText(QStringLiteral("总内存")), trText(QStringLiteral("Main 内存")),
                    trText(QStringLiteral("Delta 内存")), trText(QStringLiteral("Delta 占比")),
                    trText(QStringLiteral("总行数")), trText(QStringLiteral("加载状态")), trText(QStringLiteral("上次合并"))},
        QVector<int>{100, 125, 48, 86, 86, 86, 78, 82, 74, 125}, QStringLiteral("sapHanaCsTablesTable"), csCard);
    csTablesTable_->setMinimumHeight(160);
    connect(csTablesTable_, &QTableWidget::itemSelectionChanged, this, [this] { onFillActionTargetFromSelected(); });
    csLayout->addWidget(csTablesTable_);
    pageLayout->addWidget(csCard);

    // Delta merge / unload / load wizard
    auto *opCard = makeCard(container);
    auto *opLayout = makeCardLayout(opCard, trText(QStringLiteral("列存表维护向导 (MERGE DELTA / UNLOAD / LOAD)")));
    auto *opForm = new QFormLayout();
    opForm->setSpacing(8);
    auto *targetRow = new QHBoxLayout();
    targetRow->setSpacing(8);
    csActionSchemaInput_ = new TextInput(opCard);
    csActionSchemaInput_->setObjectName(QStringLiteral("sapHanaActionSchemaInput"));
    csActionSchemaInput_->setPlaceholderText(trText(QStringLiteral("目标 Schema 名")));
    csActionTableInput_ = new TextInput(opCard);
    csActionTableInput_->setObjectName(QStringLiteral("sapHanaActionTableInput"));
    csActionTableInput_->setPlaceholderText(trText(QStringLiteral("目标列存表名")));
    targetRow->addWidget(csActionSchemaInput_, 1);
    targetRow->addWidget(csActionTableInput_, 1);
    opForm->addRow(trText(QStringLiteral("目标表")), targetRow);

    auto *optRow = new QHBoxLayout();
    optRow->setSpacing(12);
    csMemoryMergeCheck_ = new QCheckBox(QStringLiteral("MEMORY_MERGE"), opCard);
    csForceMergeCheck_ = new QCheckBox(QStringLiteral("FORCE_MERGE"), opCard);
    optRow->addWidget(csMemoryMergeCheck_);
    optRow->addWidget(csForceMergeCheck_);
    optRow->addStretch(1);
    opForm->addRow(trText(QStringLiteral("合并参数")), optRow);
    opLayout->addLayout(opForm);

    auto *btnRow = new QHBoxLayout();
    btnRow->setSpacing(8);
    auto *pMerge = makeActionBtn(trText(QStringLiteral("预览合并 SQL")), opCard, QStringLiteral("sapHanaPreviewMergeDeltaBtn"));
    connect(pMerge, &PushButton::clicked, this, [this] { previewMergeDeltaSql(); });
    csMergeExecBtn_ = makeActionBtn(trText(QStringLiteral("执行 Delta Merge")), opCard, {}, true);
    connect(csMergeExecBtn_, &PushButton::clicked, this, [this] { onExecuteMergeDelta(); });
    auto *pUnload = makeActionBtn(trText(QStringLiteral("预览卸载 SQL")), opCard, QStringLiteral("sapHanaPreviewUnloadBtn"));
    connect(pUnload, &PushButton::clicked, this, [this] { previewUnloadTableSql(); });
    csUnloadExecBtn_ = makeActionBtn(trText(QStringLiteral("执行卸载")), opCard);
    connect(csUnloadExecBtn_, &PushButton::clicked, this, [this] { onExecuteUnloadTable(); });
    auto *pLoad = makeActionBtn(trText(QStringLiteral("预览加载 SQL")), opCard, QStringLiteral("sapHanaPreviewLoadBtn"));
    connect(pLoad, &PushButton::clicked, this, [this] { previewLoadTableSql(); });
    csLoadExecBtn_ = makeActionBtn(trText(QStringLiteral("执行全量加载")), opCard);
    connect(csLoadExecBtn_, &PushButton::clicked, this, [this] { onExecuteLoadTable(); });
    btnRow->addWidget(pMerge);
    btnRow->addWidget(csMergeExecBtn_);
    btnRow->addWidget(pUnload);
    btnRow->addWidget(csUnloadExecBtn_);
    btnRow->addWidget(pLoad);
    btnRow->addWidget(csLoadExecBtn_);
    btnRow->addStretch(1);
    opLayout->addLayout(btnRow);
    pageLayout->addWidget(opCard);

    // Delta merge statistics
    auto *statCard = makeCard(container);
    auto *statLayout = makeCardLayout(statCard);
    auto *statHeader = new QHBoxLayout();
    statHeader->setSpacing(8);
    statHeader->addWidget(makeSectionTitle(trText(QStringLiteral("Delta Merge 历史统计 (M_DELTA_MERGE_STATISTICS)")), statCard));
    statHeader->addStretch(1);
    mergeOnlyFailuresCheck_ = new QCheckBox(trText(QStringLiteral("仅看失败")), statCard);
    mergeLimitSpin_ = makeLimitSpin(statCard, 50);
    auto *statPreviewBtn = makeActionBtn(trText(QStringLiteral("预览 SQL")), statCard);
    connect(statPreviewBtn, &PushButton::clicked, this, [this] { onPreviewDeltaMergeStatsSql(); });
    mergeStatsLoadBtn_ = makeActionBtn(trText(QStringLiteral("查询合并历史")), statCard);
    connect(mergeStatsLoadBtn_, &PushButton::clicked, this, [this] { onLoadDeltaMergeStats(); });
    statHeader->addWidget(mergeOnlyFailuresCheck_);
    statHeader->addWidget(new QLabel(trText(QStringLiteral("上限")), statCard));
    statHeader->addWidget(mergeLimitSpin_);
    statHeader->addWidget(statPreviewBtn);
    statHeader->addWidget(mergeStatsLoadBtn_);
    statLayout->addLayout(statHeader);

    deltaMergeTable_ = makeStyledTable(
        QStringList{QStringLiteral("Schema"), trText(QStringLiteral("表名")), trText(QStringLiteral("类型")),
                    trText(QStringLiteral("触发原因")), trText(QStringLiteral("耗时(ms)")), trText(QStringLiteral("成功")),
                    trText(QStringLiteral("合并行数")), trText(QStringLiteral("开始时间")), trText(QStringLiteral("错误描述"))},
        QVector<int>{96, 118, 70, 82, 76, 56, 82, 130, 140}, QStringLiteral("sapHanaDeltaMergeTable"), statCard);
    deltaMergeTable_->setMinimumHeight(140);
    statLayout->addWidget(deltaMergeTable_);
    pageLayout->addWidget(statCard);
    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *SapHanaToolsDialog::buildLocksAndSqlPage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(0, 0, 4, 0);
    pageLayout->setSpacing(12);

    // Blocked transactions
    auto *blkCard = makeCard(container);
    auto *blkLayout = makeCardLayout(blkCard);
    auto *blkHeader = new QHBoxLayout();
    blkHeader->setSpacing(8);
    blkHeader->addWidget(makeSectionTitle(trText(QStringLiteral("阻塞事务锁等待链 (M_BLOCKED_TRANSACTIONS)")), blkCard));
    blkHeader->addStretch(1);
    blkHeader->addWidget(new QLabel(trText(QStringLiteral("上限")), blkCard));
    blockedLimitSpin_ = makeLimitSpin(blkCard, 100);
    auto *blkPreviewBtn = makeActionBtn(trText(QStringLiteral("预览 SQL")), blkCard);
    connect(blkPreviewBtn, &PushButton::clicked, this, [this] { onPreviewBlockedTxSql(); });
    auto *blkFillBtn = makeActionBtn(trText(QStringLiteral("填入持锁会话")), blkCard);
    connect(blkFillBtn, &PushButton::clicked, this, [this] { onFillOwnerConnFromBlocked(); });
    blockedLoadBtn_ = makeActionBtn(trText(QStringLiteral("刷新阻塞链")), blkCard, {}, true);
    connect(blockedLoadBtn_, &PushButton::clicked, this, [this] { onLoadBlockedTransactions(); });
    blkHeader->addWidget(blockedLimitSpin_);
    blkHeader->addWidget(blkPreviewBtn);
    blkHeader->addWidget(blkFillBtn);
    blkHeader->addWidget(blockedLoadBtn_);
    blkLayout->addLayout(blkHeader);

    blockedTxTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("被阻塞会话")), trText(QStringLiteral("持锁会话")),
                    trText(QStringLiteral("等待秒数")), trText(QStringLiteral("锁类型")),
                    trText(QStringLiteral("锁模式")), trText(QStringLiteral("等待 Schema")),
                    trText(QStringLiteral("等待对象")), trText(QStringLiteral("阻塞时间"))},
        QVector<int>{92, 92, 76, 86, 76, 100, 120, 136}, QStringLiteral("sapHanaBlockedTxTable"), blkCard);
    blockedTxTable_->setMinimumHeight(140);
    blkLayout->addWidget(blockedTxTable_);
    pageLayout->addWidget(blkCard);

    // Expensive statements
    auto *expCard = makeCard(container);
    auto *expLayout = makeCardLayout(expCard, trText(QStringLiteral("昂贵 SQL Top 榜 (M_EXPENSIVE_STATEMENTS)")));
    auto *expControls = new QHBoxLayout();
    expControls->setSpacing(8);
    expSchemaFilterInput_ = new TextInput(expCard);
    expSchemaFilterInput_->setPlaceholderText(trText(QStringLiteral("Schema 过滤")));
    expMinMsSpin_ = new DecimalInput(expCard);
    expMinMsSpin_->setRange(0.0, 3600000.0);
    expMinMsSpin_->setDecimals(1);
    expMinMsSpin_->setValue(100.0);
    expLimitSpin_ = makeLimitSpin(expCard, 50);
    auto *expPreviewBtn = makeActionBtn(trText(QStringLiteral("预览 SQL")), expCard);
    connect(expPreviewBtn, &PushButton::clicked, this, [this] { onPreviewExpensiveSql(); });
    auto *expFillBtn = makeActionBtn(trText(QStringLiteral("填入会话 ID")), expCard);
    connect(expFillBtn, &PushButton::clicked, this, [this] { onFillConnFromExpensive(); });
    expLoadBtn_ = makeActionBtn(trText(QStringLiteral("查询昂贵 SQL")), expCard);
    connect(expLoadBtn_, &PushButton::clicked, this, [this] { onLoadExpensiveStatements(); });
    expControls->addWidget(new QLabel(QStringLiteral("Schema"), expCard));
    expControls->addWidget(expSchemaFilterInput_, 1);
    expControls->addWidget(new QLabel(trText(QStringLiteral("最小耗时(ms)")), expCard));
    expControls->addWidget(expMinMsSpin_);
    expControls->addWidget(new QLabel(trText(QStringLiteral("上限")), expCard));
    expControls->addWidget(expLimitSpin_);
    expControls->addWidget(expPreviewBtn);
    expControls->addWidget(expFillBtn);
    expControls->addWidget(expLoadBtn_);
    expLayout->addLayout(expControls);

    expensiveSqlTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("会话 ID")), trText(QStringLiteral("用户")), QStringLiteral("Schema"),
                    trText(QStringLiteral("操作")), trText(QStringLiteral("耗时(ms)")), trText(QStringLiteral("内存")),
                    trText(QStringLiteral("行数")), trText(QStringLiteral("开始时间")), trText(QStringLiteral("SQL 摘要"))},
        QVector<int>{82, 80, 90, 76, 80, 82, 68, 128, 220}, QStringLiteral("sapHanaExpensiveSqlTable"), expCard);
    expensiveSqlTable_->setMinimumHeight(150);
    expLayout->addWidget(expensiveSqlTable_);
    pageLayout->addWidget(expCard);

    // Session cancel / disconnect
    auto *sessCard = makeCard(container);
    auto *sessLayout = makeCardLayout(sessCard, trText(QStringLiteral("会话控制 (CANCEL / DISCONNECT SESSION)")));
    auto *sessRow = new QHBoxLayout();
    sessRow->setSpacing(8);
    sessionConnIdInput_ = new TextInput(sessCard);
    sessionConnIdInput_->setObjectName(QStringLiteral("sapHanaSessionConnIdInput"));
    sessionConnIdInput_->setPlaceholderText(trText(QStringLiteral("输入正整数 CONNECTION_ID")));
    auto *pCancel = makeActionBtn(trText(QStringLiteral("预览取消会话")), sessCard, QStringLiteral("sapHanaPreviewCancelSessionBtn"));
    connect(pCancel, &PushButton::clicked, this, [this] { previewCancelSessionSql(); });
    cancelSessionExecBtn_ = makeActionBtn(trText(QStringLiteral("取消会话")), sessCard);
    connect(cancelSessionExecBtn_, &PushButton::clicked, this, [this] { onExecuteCancelSession(); });
    auto *pDisc = makeActionBtn(trText(QStringLiteral("预览断开会话")), sessCard, QStringLiteral("sapHanaPreviewDisconnectSessionBtn"));
    connect(pDisc, &PushButton::clicked, this, [this] { previewDisconnectSessionSql(); });
    disconnectSessionExecBtn_ = makeActionBtn(trText(QStringLiteral("断开会话")), sessCard);
    connect(disconnectSessionExecBtn_, &PushButton::clicked, this, [this] { onExecuteDisconnectSession(); });
    sessRow->addWidget(new QLabel(QStringLiteral("CONNECTION_ID"), sessCard));
    sessRow->addWidget(sessionConnIdInput_, 1);
    sessRow->addWidget(pCancel);
    sessRow->addWidget(cancelSessionExecBtn_);
    sessRow->addWidget(pDisc);
    sessRow->addWidget(disconnectSessionExecBtn_);
    sessLayout->addLayout(sessRow);
    pageLayout->addWidget(sessCard);
    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *SapHanaToolsDialog::buildBackupPage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(0, 0, 4, 0);
    pageLayout->setSpacing(12);

    // Backup catalog
    auto *catCard = makeCard(container);
    auto *catLayout = makeCardLayout(catCard, trText(QStringLiteral("备份目录记录 (M_BACKUP_CATALOG)")));
    auto *catControls = new QHBoxLayout();
    catControls->setSpacing(8);
    backupTypeFilterSelect_ = new Select(catCard);
    backupTypeFilterSelect_->setObjectName(QStringLiteral("sapHanaBackupTypeSelect"));
    backupTypeFilterSelect_->addItem(trText(QStringLiteral("全部类型")), QStringLiteral("all"));
    backupTypeFilterSelect_->addItem(trText(QStringLiteral("全量数据备份")), QStringLiteral("complete data backup"));
    backupTypeFilterSelect_->addItem(trText(QStringLiteral("增量数据备份")), QStringLiteral("incremental data backup"));
    backupTypeFilterSelect_->addItem(trText(QStringLiteral("差异数据备份")), QStringLiteral("differential data backup"));
    backupTypeFilterSelect_->addItem(trText(QStringLiteral("日志备份")), QStringLiteral("log backup"));
    backupLimitSpin_ = makeLimitSpin(catCard, 50);
    auto *catPreviewBtn = makeActionBtn(trText(QStringLiteral("预览 SQL")), catCard);
    connect(catPreviewBtn, &PushButton::clicked, this, [this] { onPreviewBackupCatalogSql(); });
    backupCatalogLoadBtn_ = makeActionBtn(trText(QStringLiteral("刷新备份目录")), catCard, {}, true);
    connect(backupCatalogLoadBtn_, &PushButton::clicked, this, [this] { onLoadBackupCatalog(); });
    catControls->addWidget(new QLabel(trText(QStringLiteral("备份类型")), catCard));
    catControls->addWidget(backupTypeFilterSelect_, 1);
    catControls->addWidget(new QLabel(trText(QStringLiteral("上限")), catCard));
    catControls->addWidget(backupLimitSpin_);
    catControls->addWidget(catPreviewBtn);
    catControls->addWidget(backupCatalogLoadBtn_);
    catLayout->addLayout(catControls);

    backupCatalogTable_ = makeStyledTable(
        QStringList{QStringLiteral("Backup ID"), trText(QStringLiteral("类型")), trText(QStringLiteral("目标")),
                    trText(QStringLiteral("状态")), trText(QStringLiteral("大小")),
                    trText(QStringLiteral("开始时间")), trText(QStringLiteral("结束时间")), trText(QStringLiteral("备注"))},
        QVector<int>{120, 145, 72, 92, 86, 134, 134, 140}, QStringLiteral("sapHanaBackupCatalogTable"), catCard);
    backupCatalogTable_->setMinimumHeight(180);
    catLayout->addWidget(backupCatalogTable_);
    pageLayout->addWidget(catCard);

    // Backup script wizard
    auto *wizCard = makeCard(container);
    auto *wizLayout = makeCardLayout(wizCard, trText(QStringLiteral("备份与 Savepoint 脚本向导（严禁凭据）")));
    auto *wizForm = new QFormLayout();
    wizForm->setSpacing(8);
    backupPrefixInput_ = new TextInput(wizCard);
    backupPrefixInput_->setObjectName(QStringLiteral("sapHanaBackupPrefixInput"));
    backupPrefixInput_->setPlaceholderText(trText(QStringLiteral("例如 /hana/backup/COMPLETE_2026")));
    wizForm->addRow(trText(QStringLiteral("文件前缀")), backupPrefixInput_);
    backupCommentInput_ = new TextInput(wizCard);
    backupCommentInput_->setObjectName(QStringLiteral("sapHanaBackupCommentInput"));
    backupCommentInput_->setPlaceholderText(trText(QStringLiteral("可选备份备注（禁止密码或密钥关键字）")));
    wizForm->addRow(trText(QStringLiteral("备注")), backupCommentInput_);
    backupAsyncCheck_ = new QCheckBox(trText(QStringLiteral("使用 ASYNCHRONOUS 异步模式")), wizCard);
    wizForm->addRow(trText(QStringLiteral("执行方式")), backupAsyncCheck_);
    wizLayout->addLayout(wizForm);

    auto *wizBtns = new QHBoxLayout();
    wizBtns->setSpacing(8);
    auto *pFull = makeActionBtn(trText(QStringLiteral("预览全量备份")), wizCard, QStringLiteral("sapHanaPreviewBackupFullBtn"));
    connect(pFull, &PushButton::clicked, this, [this] { previewBackupFullSql(); });
    backupFullExecBtn_ = makeActionBtn(trText(QStringLiteral("执行全量备份")), wizCard, {}, true);
    connect(backupFullExecBtn_, &PushButton::clicked, this, [this] { onExecuteBackupFull(); });
    auto *pIncr = makeActionBtn(trText(QStringLiteral("预览增量备份")), wizCard, QStringLiteral("sapHanaPreviewBackupIncrBtn"));
    connect(pIncr, &PushButton::clicked, this, [this] { previewBackupIncrementalSql(); });
    backupIncrExecBtn_ = makeActionBtn(trText(QStringLiteral("执行增量备份")), wizCard);
    connect(backupIncrExecBtn_, &PushButton::clicked, this, [this] { onExecuteBackupIncremental(); });
    auto *pSp = makeActionBtn(trText(QStringLiteral("预览 Savepoint")), wizCard, QStringLiteral("sapHanaPreviewSavepointBtn"));
    connect(pSp, &PushButton::clicked, this, [this] { previewSavepointSql(); });
    savepointExecBtn_ = makeActionBtn(trText(QStringLiteral("执行 Savepoint")), wizCard);
    connect(savepointExecBtn_, &PushButton::clicked, this, [this] { onExecuteSavepoint(); });
    wizBtns->addWidget(pFull);
    wizBtns->addWidget(backupFullExecBtn_);
    wizBtns->addWidget(pIncr);
    wizBtns->addWidget(backupIncrExecBtn_);
    wizBtns->addWidget(pSp);
    wizBtns->addWidget(savepointExecBtn_);
    wizBtns->addStretch(1);
    wizLayout->addLayout(wizBtns);
    pageLayout->addWidget(wizCard);
    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *SapHanaToolsDialog::buildConsoleCard() {
    auto *card = makeCard(this);
    auto *layout = new QVBoxLayout(card);
    layout->setContentsMargins(14, 10, 14, 10);
    layout->setSpacing(6);

    auto *header = new QHBoxLayout();
    auto *title = new QLabel(trText(QStringLiteral("执行日志与 SQL 预览")), card);
    applyRelativeFont(title, 0, true);
    header->addWidget(title);
    header->addStretch(1);

    auto *copyBtn = makeActionBtn(trText(QStringLiteral("复制")), card);
    connect(copyBtn, &PushButton::clicked, this, [this] {
        if (auto *cb = QApplication::clipboard())
            cb->setText(consoleOutput_->toPlainText());
        setStatusMessage(trText(QStringLiteral("已复制到剪贴板")));
    });
    auto *clearBtn = makeActionBtn(trText(QStringLiteral("清空")), card);
    connect(clearBtn, &PushButton::clicked, this, [this] { consoleOutput_->clear(); });
    header->addWidget(copyBtn);
    header->addWidget(clearBtn);
    layout->addLayout(header);

    consoleOutput_ = new MultiLineInput(card);
    consoleOutput_->setObjectName(QStringLiteral("sapHanaConsole"));
    consoleOutput_->setReadOnly(true);
    consoleOutput_->setProperty("i18nSkip", true);
    consoleOutput_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    layout->addWidget(consoleOutput_, 1);
    return card;
}

QWidget *SapHanaToolsDialog::buildFooterBar() {
    auto *bar = new QWidget(this);
    auto *layout = new QHBoxLayout(bar);
    layout->setContentsMargins(2, 0, 2, 0);
    layout->setSpacing(8);

    footerStatus_ = new SingleLineStatusLabel(bar);
    footerStatus_->setObjectName(QStringLiteral("sapHanaStatusLabel"));
    footerStatus_->setProperty("i18nSkip", true);
    layout->addWidget(footerStatus_, 1);

    cancelBtn_ = makeActionBtn(trText(QStringLiteral("取消任务")), bar);
    cancelBtn_->setEnabled(false);
    connect(cancelBtn_, &PushButton::clicked, this, [this] { cancelActiveTask(); });
    layout->addWidget(cancelBtn_);

    closeBtn_ = makeActionBtn(trText(QStringLiteral("关闭")), bar);
    connect(closeBtn_, &PushButton::clicked, this, &QDialog::close);
    layout->addWidget(closeBtn_);
    return bar;
}

void SapHanaToolsDialog::refreshThemeStyles() {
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

void SapHanaToolsDialog::switchToPage(int index) {
    if (sidebar_ && pages_ && index >= 0 && index < pages_->count()) {
        sidebar_->setCurrentRow(index);
        pages_->setCurrentIndex(index);
    }
}

int SapHanaToolsDialog::currentPageIndex() const { return pages_ ? pages_->currentIndex() : -1; }
QString SapHanaToolsDialog::consoleText() const { return consoleOutput_ ? consoleOutput_->toPlainText() : QString{}; }

void SapHanaToolsDialog::setCsActionTarget(const QString &schema, const QString &table, bool memoryMerge, bool forceMerge) {
    if (csActionSchemaInput_) csActionSchemaInput_->setText(schema);
    if (csActionTableInput_) csActionTableInput_->setText(table);
    if (csMemoryMergeCheck_) csMemoryMergeCheck_->setChecked(memoryMerge);
    if (csForceMergeCheck_) csForceMergeCheck_->setChecked(forceMerge);
}

void SapHanaToolsDialog::setSessionTargetId(qint64 connectionId) {
    if (sessionConnIdInput_) sessionConnIdInput_->setText(QString::number(connectionId));
}

void SapHanaToolsDialog::setBackupWizardValues(const QString &prefix, const QString &comment, bool asynchronous) {
    if (backupPrefixInput_) backupPrefixInput_->setText(prefix);
    if (backupCommentInput_) backupCommentInput_->setText(comment);
    if (backupAsyncCheck_) backupAsyncCheck_->setChecked(asynchronous);
}

void SapHanaToolsDialog::appendConsole(const QString &text) {
    if (!consoleOutput_)
        return;
    if (!consoleOutput_->toPlainText().isEmpty())
        consoleOutput_->appendPlainText(QString{});
    consoleOutput_->appendPlainText(text);
}

void SapHanaToolsDialog::setStatusMessage(const QString &text, const QString &tone) {
    if (footerStatus_) {
        footerStatus_->setText(text);
        setStatusLabelTone(footerStatus_, tone);
    }
}

void SapHanaToolsDialog::setHeaderBadge(const QString &text, const QString &kind) {
    if (!statusBadge_)
        return;
    statusBadge_->setText(text);
    statusBadge_->setProperty("badgeKind", kind);
    if (auto *st = statusBadge_->style()) {
        st->unpolish(statusBadge_);
        st->polish(statusBadge_);
    }
}

void SapHanaToolsDialog::setBusy(bool busy, const QString &message) {
    busy_ = busy;
    if (cancelBtn_) cancelBtn_->setEnabled(busy);
    PushButton *const actionButtons[] = {
        refreshStatusBtn_, serviceMemLoadBtn_, hostUtilLoadBtn_, databaseLoadBtn_,
        csLoadBtn_, csMergeExecBtn_, csUnloadExecBtn_, csLoadExecBtn_,
        mergeStatsLoadBtn_, blockedLoadBtn_, expLoadBtn_,
        cancelSessionExecBtn_, disconnectSessionExecBtn_,
        backupCatalogLoadBtn_, backupFullExecBtn_, backupIncrExecBtn_, savepointExecBtn_
    };
    for (PushButton *btn : actionButtons) {
        if (btn) btn->setEnabled(!busy);
    }
    if (busy) {
        setHeaderBadge(trText(QStringLiteral("执行中")), QStringLiteral("warning"));
        if (!message.isEmpty()) setStatusMessage(message);
    }
}

void SapHanaToolsDialog::cancelActiveTask() {
    if (activeCancel_) {
        activeCancel_->store(true);
        setStatusMessage(trText(QStringLiteral("正在取消任务")), QStringLiteral("warning"));
    }
}

void SapHanaToolsDialog::startWorker(
    const QString &taskLabel,
    std::function<void(const Cancellation &, QPointer<SapHanaToolsDialog>)> task) {
    if (busy_) {
        setStatusMessage(trText(QStringLiteral("已有后台任务正在运行")), QStringLiteral("warning"));
        return;
    }
    activeCancel_ = cancellation();
    const Cancellation cancel = activeCancel_;
    QPointer<SapHanaToolsDialog> self(this);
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

void SapHanaToolsDialog::runSqlAction(const QString &taskLabel, const QString &sql, const QString &okBadge) {
    appendConsole(sql);
    const ConnectionProfile prof = profile_;
    startWorker(taskLabel, [prof, sql, okBadge](const Cancellation &cancel, QPointer<SapHanaToolsDialog> self) {
        const QueryResult res = executeSapHanaDbaSql(prof, sql, cancel);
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

void SapHanaToolsDialog::runFetchSql(const QString &taskLabel,
                                     const QString &sqlComment,
                                     const QString &sql,
                                     int maxRows,
                                     std::function<void(const QueryResult &)> onSuccess) {
    appendConsole(QStringLiteral("-- %1\n%2").arg(sqlComment, sql));
    const ConnectionProfile prof = profile_;
    const QueryLimits limits{std::max(1, std::min(maxRows, 500)), 4 * 1024 * 1024, 32768};
    startWorker(taskLabel, [prof, sql, limits, onSuccess = std::move(onSuccess)](
                               const Cancellation &cancel, QPointer<SapHanaToolsDialog> self) {
        const QueryResult res = executeSapHanaDbaSql(prof, sql, cancel, limits);
        if (self.isNull()) return;
        QMetaObject::invokeMethod(self.data(), [self, res, onSuccess] {
            if (self.isNull()) return;
            if (res.cancelled) {
                const QString msg = trText(QStringLiteral("操作已取消"));
                self->appendConsole(msg);
                self->setHeaderBadge(trText(QStringLiteral("已取消")), QStringLiteral("default"));
                self->setStatusMessage(msg);
            } else if (!res.error.isEmpty()) {
                const QString msg = trText(QStringLiteral("查询失败：%1")).arg(res.error);
                self->appendConsole(msg);
                self->setHeaderBadge(trText(QStringLiteral("失败")), QStringLiteral("danger"));
                self->setStatusMessage(msg, QStringLiteral("danger"));
            } else {
                onSuccess(res);
            }
            self->setBusy(false);
        }, Qt::QueuedConnection);
    });
}

void SapHanaToolsDialog::previewSqlText(const QString &comment, const QString &sql, const QString &statusMsg) {
    appendConsole(QStringLiteral("-- %1\n%2").arg(comment, sql));
    setStatusMessage(statusMsg);
}

bool SapHanaToolsDialog::parseTargetConnectionId(qint64 &outId) {
    bool ok = false;
    outId = (sessionConnIdInput_ ? sessionConnIdInput_->text().trimmed() : QString{}).toLongLong(&ok);
    if (!ok || outId <= 0) {
        setStatusMessage(trText(QStringLiteral("会话 ID (CONNECTION_ID) 必须为有效的正整数")), QStringLiteral("danger"));
        return false;
    }
    return true;
}

// ---------------------------------------------------------------------------
// Public Previews
// ---------------------------------------------------------------------------

void SapHanaToolsDialog::previewServiceMemorySql() {
    previewSqlText(QStringLiteral("M_SERVICE_MEMORY"),
                   buildSapHanaServiceMemorySql(serviceMemLimitSpin_ ? serviceMemLimitSpin_->value() : 100),
                   trText(QStringLiteral("已生成服务内存查询 SQL 预览")));
}

void SapHanaToolsDialog::previewMergeDeltaSql() {
    runGuarded([this] {
        previewSqlText(QStringLiteral("MERGE DELTA"),
                       buildSapHanaMergeDeltaSql(csActionSchemaInput_->text(), csActionTableInput_->text(),
                                                 csMemoryMergeCheck_ && csMemoryMergeCheck_->isChecked(),
                                                 csForceMergeCheck_ && csForceMergeCheck_->isChecked()),
                       trText(QStringLiteral("已生成 Delta Merge SQL 预览")));
    }, [this](const QString &err) { setStatusMessage(err, QStringLiteral("danger")); });
}

void SapHanaToolsDialog::previewUnloadTableSql() {
    runGuarded([this] {
        previewSqlText(QStringLiteral("UNLOAD TABLE"),
                       buildSapHanaUnloadTableSql(csActionSchemaInput_->text(), csActionTableInput_->text()),
                       trText(QStringLiteral("已生成列存表卸载 SQL 预览")));
    }, [this](const QString &err) { setStatusMessage(err, QStringLiteral("danger")); });
}

void SapHanaToolsDialog::previewLoadTableSql() {
    runGuarded([this] {
        previewSqlText(QStringLiteral("LOAD TABLE ALL"),
                       buildSapHanaLoadTableSql(csActionSchemaInput_->text(), csActionTableInput_->text()),
                       trText(QStringLiteral("已生成列存表加载 SQL 预览")));
    }, [this](const QString &err) { setStatusMessage(err, QStringLiteral("danger")); });
}

void SapHanaToolsDialog::previewCancelSessionSql() {
    qint64 connId = 0;
    if (!parseTargetConnectionId(connId)) return;
    runGuarded([this, connId] {
        previewSqlText(QStringLiteral("CANCEL SESSION"), buildSapHanaCancelSessionSql(connId),
                       trText(QStringLiteral("已生成取消会话 SQL 预览")));
    }, [this](const QString &err) { setStatusMessage(err, QStringLiteral("danger")); });
}

void SapHanaToolsDialog::previewDisconnectSessionSql() {
    qint64 connId = 0;
    if (!parseTargetConnectionId(connId)) return;
    runGuarded([this, connId] {
        previewSqlText(QStringLiteral("DISCONNECT SESSION"), buildSapHanaDisconnectSessionSql(connId),
                       trText(QStringLiteral("已生成断开会话 SQL 预览")));
    }, [this](const QString &err) { setStatusMessage(err, QStringLiteral("danger")); });
}

void SapHanaToolsDialog::previewBackupFullSql() {
    runGuarded([this] {
        previewSqlText(QStringLiteral("BACKUP DATA"),
                       buildSapHanaBackupDataSql(backupPrefixInput_->text(), backupCommentInput_->text(),
                                                 backupAsyncCheck_ && backupAsyncCheck_->isChecked()),
                       trText(QStringLiteral("已生成全量备份 SQL 预览")));
    }, [this](const QString &err) { setStatusMessage(err, QStringLiteral("danger")); });
}

void SapHanaToolsDialog::previewBackupIncrementalSql() {
    runGuarded([this] {
        previewSqlText(QStringLiteral("BACKUP DATA INCREMENTAL"),
                       buildSapHanaBackupIncrementalSql(backupPrefixInput_->text(), backupCommentInput_->text(),
                                                        backupAsyncCheck_ && backupAsyncCheck_->isChecked()),
                       trText(QStringLiteral("已生成增量备份 SQL 预览")));
    }, [this](const QString &err) { setStatusMessage(err, QStringLiteral("danger")); });
}

void SapHanaToolsDialog::previewSavepointSql() {
    previewSqlText(QStringLiteral("SAVEPOINT"), buildSapHanaSavepointSql(),
                   trText(QStringLiteral("已生成 Savepoint SQL 预览")));
}

// ---------------------------------------------------------------------------
// Page Actions
// ---------------------------------------------------------------------------

void SapHanaToolsDialog::onRefreshStatus() {
    const int page = currentPageIndex();
    if (page == 0) onLoadServiceMemory();
    else if (page == 1) onLoadCsTables();
    else if (page == 2) onLoadBlockedTransactions();
    else onLoadBackupCatalog();
}

void SapHanaToolsDialog::onLoadServiceMemory() {
    const int limit = serviceMemLimitSpin_->value();
    runFetchSql(trText(QStringLiteral("正在读取服务内存水位")), QStringLiteral("M_SERVICE_MEMORY"),
                buildSapHanaServiceMemorySql(limit), limit, [this](const QueryResult &res) {
                    const auto rows = parseSapHanaServiceMemory(res);
                    populateServiceMemoryTable(rows);
                    setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                    setStatusMessage(trText(QStringLiteral("已加载 %1 条服务内存记录")).arg(int(rows.size())));
                });
}

void SapHanaToolsDialog::onLoadHostResources() {
    const int limit = hostUtilLimitSpin_->value();
    runFetchSql(trText(QStringLiteral("正在读取主机资源利用率")), QStringLiteral("M_HOST_RESOURCE_UTILIZATION"),
                buildSapHanaHostResourceSql(limit), limit, [this](const QueryResult &res) {
                    const auto rows = parseSapHanaHostResource(res);
                    populateHostResourceTable(rows);
                    setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                    setStatusMessage(trText(QStringLiteral("已加载 %1 条主机资源记录")).arg(int(rows.size())));
                });
}

void SapHanaToolsDialog::onLoadDatabases() {
    runFetchSql(trText(QStringLiteral("正在读取数据库概览")), QStringLiteral("M_DATABASE"),
                buildSapHanaDatabaseOverviewSql(), 100, [this](const QueryResult &res) {
                    const auto rows = parseSapHanaDatabaseOverview(res);
                    populateDatabaseTable(rows);
                    setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                    setStatusMessage(trText(QStringLiteral("已加载 %1 个数据库记录")).arg(int(rows.size())));
                });
}

void SapHanaToolsDialog::onPreviewCsTablesSql() {
    runGuarded([this] {
        previewSqlText(QStringLiteral("M_CS_TABLES"),
                       buildSapHanaCsTablesSql(csSchemaFilterInput_->text(), csTableFilterInput_->text(), csLimitSpin_->value()),
                       trText(QStringLiteral("已生成列存表查询 SQL 预览")));
    }, [this](const QString &err) { setStatusMessage(err, QStringLiteral("danger")); });
}

void SapHanaToolsDialog::onLoadCsTables() {
    runGuarded([this] {
        const int limit = csLimitSpin_->value();
        runFetchSql(trText(QStringLiteral("正在读取列存表内存统计")), QStringLiteral("M_CS_TABLES"),
                    buildSapHanaCsTablesSql(csSchemaFilterInput_->text(), csTableFilterInput_->text(), limit),
                    limit, [this](const QueryResult &res) {
                        csTableEntries_ = parseSapHanaCsTables(res);
                        populateCsTablesTable(csTableEntries_);
                        setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                        setStatusMessage(trText(QStringLiteral("已加载 %1 张列存表记录")).arg(int(csTableEntries_.size())));
                    });
    }, [this](const QString &err) { setStatusMessage(err, QStringLiteral("danger")); });
}

void SapHanaToolsDialog::onFillActionTargetFromSelected() {
    if (!csTablesTable_) return;
    const int row = csTablesTable_->currentRow();
    if (row < 0 || row >= int(csTableEntries_.size())) return;
    const auto &entry = csTableEntries_.at(row);
    if (csActionSchemaInput_) csActionSchemaInput_->setText(entry.schemaName);
    if (csActionTableInput_) csActionTableInput_->setText(entry.tableName);
}

void SapHanaToolsDialog::onExecuteMergeDelta() {
    runGuarded([this] {
        runSqlAction(trText(QStringLiteral("正在执行 Delta Merge")),
                     buildSapHanaMergeDeltaSql(csActionSchemaInput_->text(), csActionTableInput_->text(),
                                               csMemoryMergeCheck_ && csMemoryMergeCheck_->isChecked(),
                                               csForceMergeCheck_ && csForceMergeCheck_->isChecked()),
                     trText(QStringLiteral("完成")));
    }, [this](const QString &err) { setStatusMessage(err, QStringLiteral("danger")); });
}

void SapHanaToolsDialog::onExecuteUnloadTable() {
    runGuarded([this] {
        runSqlAction(trText(QStringLiteral("正在卸载列存表")),
                     buildSapHanaUnloadTableSql(csActionSchemaInput_->text(), csActionTableInput_->text()),
                     trText(QStringLiteral("完成")));
    }, [this](const QString &err) { setStatusMessage(err, QStringLiteral("danger")); });
}

void SapHanaToolsDialog::onExecuteLoadTable() {
    runGuarded([this] {
        runSqlAction(trText(QStringLiteral("正在全量加载列存表")),
                     buildSapHanaLoadTableSql(csActionSchemaInput_->text(), csActionTableInput_->text()),
                     trText(QStringLiteral("完成")));
    }, [this](const QString &err) { setStatusMessage(err, QStringLiteral("danger")); });
}

void SapHanaToolsDialog::onPreviewDeltaMergeStatsSql() {
    runGuarded([this] {
        previewSqlText(QStringLiteral("M_DELTA_MERGE_STATISTICS"),
                       buildSapHanaDeltaMergeStatsSql(csSchemaFilterInput_->text(), csTableFilterInput_->text(),
                                                      mergeOnlyFailuresCheck_ && mergeOnlyFailuresCheck_->isChecked(),
                                                      mergeLimitSpin_->value()),
                       trText(QStringLiteral("已生成 Delta Merge 统计 SQL 预览")));
    }, [this](const QString &err) { setStatusMessage(err, QStringLiteral("danger")); });
}

void SapHanaToolsDialog::onLoadDeltaMergeStats() {
    runGuarded([this] {
        const int limit = mergeLimitSpin_->value();
        const QString sql = buildSapHanaDeltaMergeStatsSql(csSchemaFilterInput_->text(), csTableFilterInput_->text(),
                                                           mergeOnlyFailuresCheck_ && mergeOnlyFailuresCheck_->isChecked(),
                                                           limit);
        runFetchSql(trText(QStringLiteral("正在读取 Delta Merge 历史")), QStringLiteral("M_DELTA_MERGE_STATISTICS"),
                    sql, limit, [this](const QueryResult &res) {
                        const auto rows = parseSapHanaDeltaMergeStats(res);
                        populateDeltaMergeTable(rows);
                        setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                        setStatusMessage(trText(QStringLiteral("已加载 %1 条 Delta Merge 记录")).arg(int(rows.size())));
                    });
    }, [this](const QString &err) { setStatusMessage(err, QStringLiteral("danger")); });
}

void SapHanaToolsDialog::onPreviewBlockedTxSql() {
    previewSqlText(QStringLiteral("M_BLOCKED_TRANSACTIONS"),
                   buildSapHanaBlockedTransactionsSql(blockedLimitSpin_->value()),
                   trText(QStringLiteral("已生成阻塞事务查询 SQL 预览")));
}

void SapHanaToolsDialog::onLoadBlockedTransactions() {
    const int limit = blockedLimitSpin_->value();
    runFetchSql(trText(QStringLiteral("正在读取阻塞事务链")), QStringLiteral("M_BLOCKED_TRANSACTIONS"),
                buildSapHanaBlockedTransactionsSql(limit), limit, [this](const QueryResult &res) {
                    blockedTxEntries_ = parseSapHanaBlockedTransactions(res);
                    populateBlockedTxTable(blockedTxEntries_);
                    setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                    setStatusMessage(trText(QStringLiteral("已加载 %1 条阻塞事务记录")).arg(int(blockedTxEntries_.size())));
                });
}

void SapHanaToolsDialog::onFillOwnerConnFromBlocked() {
    if (!blockedTxTable_) return;
    const int row = blockedTxTable_->currentRow();
    if (row < 0 || row >= int(blockedTxEntries_.size())) return;
    const qint64 ownerConn = blockedTxEntries_.at(row).lockOwnerConnectionId;
    if (ownerConn > 0 && sessionConnIdInput_) {
        sessionConnIdInput_->setText(QString::number(ownerConn));
        setStatusMessage(trText(QStringLiteral("已填入持锁会话 ID：%1")).arg(ownerConn));
    }
}

void SapHanaToolsDialog::onPreviewExpensiveSql() {
    runGuarded([this] {
        previewSqlText(QStringLiteral("M_EXPENSIVE_STATEMENTS"),
                       buildSapHanaExpensiveStatementsSql(expSchemaFilterInput_->text(), expMinMsSpin_->value(), expLimitSpin_->value()),
                       trText(QStringLiteral("已生成昂贵 SQL 查询预览")));
    }, [this](const QString &err) { setStatusMessage(err, QStringLiteral("danger")); });
}

void SapHanaToolsDialog::onLoadExpensiveStatements() {
    runGuarded([this] {
        const int limit = expLimitSpin_->value();
        runFetchSql(trText(QStringLiteral("正在读取昂贵 SQL")), QStringLiteral("M_EXPENSIVE_STATEMENTS"),
                    buildSapHanaExpensiveStatementsSql(expSchemaFilterInput_->text(), expMinMsSpin_->value(), limit),
                    limit, [this](const QueryResult &res) {
                        expensiveEntries_ = parseSapHanaExpensiveStatements(res);
                        populateExpensiveSqlTable(expensiveEntries_);
                        setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                        setStatusMessage(trText(QStringLiteral("已加载 %1 条昂贵 SQL 记录")).arg(int(expensiveEntries_.size())));
                    });
    }, [this](const QString &err) { setStatusMessage(err, QStringLiteral("danger")); });
}

void SapHanaToolsDialog::onFillConnFromExpensive() {
    if (!expensiveSqlTable_) return;
    const int row = expensiveSqlTable_->currentRow();
    if (row < 0 || row >= int(expensiveEntries_.size())) return;
    const qint64 connId = expensiveEntries_.at(row).connectionId;
    if (connId > 0 && sessionConnIdInput_) {
        sessionConnIdInput_->setText(QString::number(connId));
        setStatusMessage(trText(QStringLiteral("已填入会话 ID：%1")).arg(connId));
    }
}

void SapHanaToolsDialog::onExecuteCancelSession() {
    qint64 connId = 0;
    if (!parseTargetConnectionId(connId)) return;
    runGuarded([this, connId] {
        runSqlAction(trText(QStringLiteral("正在取消会话")), buildSapHanaCancelSessionSql(connId), trText(QStringLiteral("完成")));
    }, [this](const QString &err) { setStatusMessage(err, QStringLiteral("danger")); });
}

void SapHanaToolsDialog::onExecuteDisconnectSession() {
    qint64 connId = 0;
    if (!parseTargetConnectionId(connId)) return;
    runGuarded([this, connId] {
        runSqlAction(trText(QStringLiteral("正在断开会话")), buildSapHanaDisconnectSessionSql(connId), trText(QStringLiteral("完成")));
    }, [this](const QString &err) { setStatusMessage(err, QStringLiteral("danger")); });
}

void SapHanaToolsDialog::onPreviewBackupCatalogSql() {
    runGuarded([this] {
        const QString filter = backupTypeFilterSelect_ ? backupTypeFilterSelect_->currentData().toString() : QString{};
        previewSqlText(QStringLiteral("M_BACKUP_CATALOG"), buildSapHanaBackupCatalogSql(filter, backupLimitSpin_->value()),
                       trText(QStringLiteral("已生成备份目录查询 SQL 预览")));
    }, [this](const QString &err) { setStatusMessage(err, QStringLiteral("danger")); });
}

void SapHanaToolsDialog::onLoadBackupCatalog() {
    runGuarded([this] {
        const QString filter = backupTypeFilterSelect_ ? backupTypeFilterSelect_->currentData().toString() : QString{};
        const int limit = backupLimitSpin_->value();
        runFetchSql(trText(QStringLiteral("正在读取备份目录")), QStringLiteral("M_BACKUP_CATALOG"),
                    buildSapHanaBackupCatalogSql(filter, limit), limit, [this](const QueryResult &res) {
                        const auto rows = parseSapHanaBackupCatalog(res);
                        populateBackupCatalogTable(rows);
                        setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                        setStatusMessage(trText(QStringLiteral("已加载 %1 条备份记录")).arg(int(rows.size())));
                    });
    }, [this](const QString &err) { setStatusMessage(err, QStringLiteral("danger")); });
}

void SapHanaToolsDialog::onExecuteBackupFull() {
    runGuarded([this] {
        runSqlAction(trText(QStringLiteral("正在执行全量备份")),
                     buildSapHanaBackupDataSql(backupPrefixInput_->text(), backupCommentInput_->text(),
                                               backupAsyncCheck_ && backupAsyncCheck_->isChecked()),
                     trText(QStringLiteral("完成")));
    }, [this](const QString &err) { setStatusMessage(err, QStringLiteral("danger")); });
}

void SapHanaToolsDialog::onExecuteBackupIncremental() {
    runGuarded([this] {
        runSqlAction(trText(QStringLiteral("正在执行增量备份")),
                     buildSapHanaBackupIncrementalSql(backupPrefixInput_->text(), backupCommentInput_->text(),
                                                      backupAsyncCheck_ && backupAsyncCheck_->isChecked()),
                     trText(QStringLiteral("完成")));
    }, [this](const QString &err) { setStatusMessage(err, QStringLiteral("danger")); });
}

void SapHanaToolsDialog::onExecuteSavepoint() {
    runSqlAction(trText(QStringLiteral("正在执行 Savepoint")), buildSapHanaSavepointSql(), trText(QStringLiteral("完成")));
}

// ---------------------------------------------------------------------------
// Table Populators
// ---------------------------------------------------------------------------

void SapHanaToolsDialog::populateServiceMemoryTable(const QVector<SapHanaServiceMemoryInfo> &rows) {
    serviceMemTable_->setRowCount(int(rows.size()));
    const Qt::Alignment rA = Qt::AlignRight | Qt::AlignVCenter, lA = Qt::AlignLeft | Qt::AlignVCenter;
    const QVector<Qt::Alignment> aligns{lA, rA, lA, rA, rA, rA, rA, rA, rA};
    for (int r = 0; r < int(rows.size()); ++r) {
        const auto &m = rows.at(r);
        setRowValues(serviceMemTable_, r, QStringList{
            m.host, numText(m.port), m.serviceName, formatBytes(m.totalMemoryUsedSize),
            formatBytes(m.effectiveAllocationLimit), pctText(m.effectivePct),
            formatBytes(m.totalMemoryUsedPeakSize), formatBytes(m.heapMemoryUsedSize), formatBytes(m.sharedMemoryUsedSize)
        }, aligns);
    }
}

void SapHanaToolsDialog::populateHostResourceTable(const QVector<SapHanaHostResourceInfo> &rows) {
    hostUtilTable_->setRowCount(int(rows.size()));
    const Qt::Alignment rA = Qt::AlignRight | Qt::AlignVCenter, lA = Qt::AlignLeft | Qt::AlignVCenter;
    const QVector<Qt::Alignment> aligns{lA, rA, rA, rA, rA, rA, rA, lA};
    for (int r = 0; r < int(rows.size()); ++r) {
        const auto &h = rows.at(r);
        setRowValues(hostUtilTable_, r, QStringList{
            h.host, pctText(h.cpuPct), pctText(h.memPct), formatBytes(h.usedPhysicalMemory),
            formatBytes(h.freePhysicalMemory), pctText(h.diskPct), formatBytes(h.usedDiskSize), h.snapshotTime
        }, aligns);
    }
}

void SapHanaToolsDialog::populateDatabaseTable(const QVector<SapHanaDatabaseInfo> &rows) {
    databaseTable_->setRowCount(int(rows.size()));
    const Qt::Alignment lA = Qt::AlignLeft | Qt::AlignVCenter;
    const QVector<Qt::Alignment> aligns{lA, Qt::AlignCenter, lA, Qt::AlignCenter, lA, lA};
    for (int r = 0; r < int(rows.size()); ++r) {
        const auto &d = rows.at(r);
        setRowValues(databaseTable_, r, QStringList{
            d.databaseName, d.activeStatus, d.activeStatusDetails, d.restartMode, d.osUser, d.description
        }, aligns);
    }
}

void SapHanaToolsDialog::populateCsTablesTable(const QVector<SapHanaCsTableInfo> &rows) {
    csTablesTable_->setRowCount(int(rows.size()));
    const Qt::Alignment rA = Qt::AlignRight | Qt::AlignVCenter, lA = Qt::AlignLeft | Qt::AlignVCenter;
    const QVector<Qt::Alignment> aligns{lA, lA, Qt::AlignCenter, rA, rA, rA, rA, rA, Qt::AlignCenter, lA};
    for (int r = 0; r < int(rows.size()); ++r) {
        const auto &t = rows.at(r);
        setRowValues(csTablesTable_, r, QStringList{
            t.schemaName, t.tableName, numText(t.partId), formatBytes(t.memorySizeInTotal),
            formatBytes(t.memorySizeInMain), formatBytes(t.memorySizeInDelta), pctText(t.deltaRatioPct),
            numText(t.recordCount), t.loaded, t.lastMergeTime
        }, aligns);
    }
}

void SapHanaToolsDialog::populateDeltaMergeTable(const QVector<SapHanaDeltaMergeStatInfo> &rows) {
    deltaMergeTable_->setRowCount(int(rows.size()));
    const Qt::Alignment rA = Qt::AlignRight | Qt::AlignVCenter, lA = Qt::AlignLeft | Qt::AlignVCenter;
    const QVector<Qt::Alignment> aligns{lA, lA, Qt::AlignCenter, Qt::AlignCenter, rA, Qt::AlignCenter, rA, lA, lA};
    for (int r = 0; r < int(rows.size()); ++r) {
        const auto &s = rows.at(r);
        const QString ok = s.success ? trText(QStringLiteral("是")) : trText(QStringLiteral("否"));
        setRowValues(deltaMergeTable_, r, QStringList{
            s.schemaName, s.tableName, s.type, s.motivation, numText(s.executionTimeMs),
            ok, numText(s.mergedDeltaRecords), s.startTime, s.errorDescription
        }, aligns);
    }
}

void SapHanaToolsDialog::populateBlockedTxTable(const QVector<SapHanaBlockedTxInfo> &rows) {
    blockedTxTable_->setRowCount(int(rows.size()));
    const Qt::Alignment rA = Qt::AlignRight | Qt::AlignVCenter, lA = Qt::AlignLeft | Qt::AlignVCenter;
    const QVector<Qt::Alignment> aligns{rA, rA, rA, Qt::AlignCenter, Qt::AlignCenter, lA, lA, lA};
    for (int r = 0; r < int(rows.size()); ++r) {
        const auto &b = rows.at(r);
        setRowValues(blockedTxTable_, r, QStringList{
            numText(b.blockedConnectionId), numText(b.lockOwnerConnectionId), fixedText(b.waitSeconds, 1),
            b.lockType, b.lockMode, b.waitingSchemaName, b.waitingObjectName, b.blockedTime
        }, aligns);
    }
}

void SapHanaToolsDialog::populateExpensiveSqlTable(const QVector<SapHanaExpensiveSqlInfo> &rows) {
    expensiveSqlTable_->setRowCount(int(rows.size()));
    const Qt::Alignment rA = Qt::AlignRight | Qt::AlignVCenter, lA = Qt::AlignLeft | Qt::AlignVCenter;
    const QVector<Qt::Alignment> aligns{rA, lA, lA, Qt::AlignCenter, rA, rA, rA, lA, lA};
    for (int r = 0; r < int(rows.size()); ++r) {
        const auto &e = rows.at(r);
        setRowValues(expensiveSqlTable_, r, QStringList{
            numText(e.connectionId), e.userName, e.schemaName, e.operation, fixedText(e.durationMs, 2),
            formatBytes(e.memorySize), numText(e.records), e.startTime, e.statementString.simplified().left(180)
        }, aligns);
    }
}

void SapHanaToolsDialog::populateBackupCatalogTable(const QVector<SapHanaBackupCatalogInfo> &rows) {
    backupCatalogTable_->setRowCount(int(rows.size()));
    const Qt::Alignment rA = Qt::AlignRight | Qt::AlignVCenter, lA = Qt::AlignLeft | Qt::AlignVCenter;
    const QVector<Qt::Alignment> aligns{rA, lA, Qt::AlignCenter, Qt::AlignCenter, rA, lA, lA, lA};
    for (int r = 0; r < int(rows.size()); ++r) {
        const auto &b = rows.at(r);
        setRowValues(backupCatalogTable_, r, QStringList{
            numText(b.backupId), b.entryTypeName, b.backupDestinationType, b.stateName,
            formatBytes(b.sizeBytes), b.sysStartTime, b.sysEndTime, b.comment
        }, aligns);
    }
}

} // namespace quesail::ui
