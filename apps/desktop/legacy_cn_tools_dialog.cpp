// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "legacy_cn_tools_dialog.hpp"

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

QLabel *makeMutedHint(const QString &text, QWidget *parent) {
    auto *label = new QLabel(text, parent);
    label->setProperty("muted", true);
    label->setWordWrap(true);
    return label;
}

QVBoxLayout *makeCardLayout(QFrame *card, const QString &title = {}, const QString &hint = {}) {
    auto *layout = new QVBoxLayout(card);
    layout->setContentsMargins(16, 16, 16, 16);
    layout->setSpacing(12);
    if (!title.isEmpty()) layout->addWidget(makeSectionTitle(title, card));
    if (!hint.isEmpty()) layout->addWidget(makeMutedHint(hint, card));
    return layout;
}

template <typename Fn>
PushButton *makeBtn(QWidget *parent, const QString &text, const char *objName, Fn &&fn,
                    bool primary = false, QVector<PushButton *> *trackBusy = nullptr) {
    auto *btn = new PushButton(text, parent);
    btn->setObjectName(QLatin1String(objName));
    if (primary) btn->setProperty("primary", true);
    QObject::connect(btn, &PushButton::clicked, parent, std::forward<Fn>(fn));
    if (trackBusy) trackBusy->append(btn);
    return btn;
}

void setRowValues(QTableWidget *table, int row, const QStringList &values,
                  const QVector<Qt::Alignment> &aligns = {}) {
    for (int c = 0; c < int(values.size()); ++c) {
        const Qt::Alignment align = (c < int(aligns.size()))
                                        ? aligns.at(c)
                                        : (Qt::AlignLeft | Qt::AlignVCenter);
        table->setItem(row, c, makeTextItem(values.at(c), align));
    }
}

QString connectionSubtitle(const ConnectionProfile &profile) {
    const QString host = profile.host.trimmed().isEmpty() ? QStringLiteral("127.0.0.1") : profile.host.trimmed();
    const QString db = profile.database.trimmed().isEmpty() ? QStringLiteral("default") : profile.database.trimmed();
    const QString user = profile.user.trimmed().isEmpty() ? QStringLiteral("-") : profile.user.trimmed();
    const QString name = profile.name.trimmed().isEmpty() ? host : profile.name.trimmed();
    return QStringLiteral("%1  ·  %2:%3  ·  %4  ·  %5").arg(name, host).arg(profile.port).arg(db, user);
}

QString formatResultSummary(const QueryResult &res) {
    if (res.cancelled) return trText(QStringLiteral("操作已取消"));
    if (!res.error.isEmpty())
        return trText(QStringLiteral("执行失败：%1")).arg(redactLegacyCnDbaSecrets(res.error));
    return trText(QStringLiteral("执行成功（影响行数：%1，返回行数：%2，耗时：%3 ms）"))
        .arg(res.affectedRows).arg(int(res.rows.size())).arg(res.elapsedMs);
}

void polishWidgetStyle(QWidget *widget) {
    if (!widget) return;
    if (auto *st = widget->style()) {
        st->unpolish(widget);
        st->polish(widget);
    }
}

template <typename Fn>
void runGuarded(Fn &&fn, const std::function<void(const QString &)> &onError) {
    try {
        fn();
    } catch (const std::exception &e) {
        onError(redactLegacyCnDbaSecrets(QString::fromUtf8(e.what())));
    }
}

} // namespace

LegacyCnToolsDialog::LegacyCnToolsDialog(const ConnectionProfile &profile, QWidget *parent)
    : Dialog(parent), profile_(profile) {
    setAttribute(Qt::WA_DeleteOnClose, true);
    setObjectName(QStringLiteral("legacyCnToolsDialog"));
    setWindowTitle(trText(QStringLiteral("国产企业级与 Informix DBA 工具箱")));
    resize(1020, 700);
    setMinimumSize(860, 580);

    buildUi();
    applyTheme(this);
    bindThemeRefresh(this, [this] { refreshThemeStyles(); });
    refreshThemeStyles();
    setStatusMessage(trText(QStringLiteral("就绪")));
}

LegacyCnToolsDialog::~LegacyCnToolsDialog() {
    if (activeCancel_) activeCancel_->store(true);
}

void LegacyCnToolsDialog::buildUi() {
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
    sidebar_->setObjectName(QStringLiteral("legacyCnSidebar"));
    sidebar_->setFixedWidth(216);
    sidebar_->addItems(QStringList{
        trText(QStringLiteral("实例与高可用拓扑")),
        trText(QStringLiteral("表空间与存储压缩")),
        trText(QStringLiteral("会话锁等待与终止")),
        trText(QStringLiteral("归档维护与脱敏备份"))
    });
    topLayout->addWidget(sidebar_);

    pages_ = new QStackedWidget(topPane);
    pages_->setObjectName(QStringLiteral("legacyCnPages"));
    pages_->addWidget(buildTopologyPage());
    pages_->addWidget(buildStoragePage());
    pages_->addWidget(buildSessionPage());
    pages_->addWidget(buildBackupPage());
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

QFrame *LegacyCnToolsDialog::makeCard(QWidget *parent) {
    auto *card = new QFrame(parent);
    styleCardPanel(card);
    cards_.append(card);
    return card;
}

QWidget *LegacyCnToolsDialog::wrapInScrollPage(QWidget *content) {
    auto *scroll = new QScrollArea(pages_);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    scroll->setWidget(content);
    return scroll;
}

QTableWidget *LegacyCnToolsDialog::makeStyledTable(const QStringList &headers,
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
        if (widths.at(i) > 0) table->setColumnWidth(i, widths.at(i));
    }
    return table;
}

QWidget *LegacyCnToolsDialog::buildHeaderCard() {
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
    auto *title = new QLabel(trText(QStringLiteral("国产企业级与 Informix DBA 工具箱")), card);
    applyRelativeFont(title, 3, true);
    textCol->addWidget(title);

    auto *subtitle = new QLabel(connectionSubtitle(profile_), card);
    subtitle->setProperty("i18nSkip", true);
    subtitle->setProperty("muted", true);
    textCol->addWidget(subtitle);
    layout->addLayout(textCol, 1);

    engineBadge_ = makeBadgeLabel(legacyCnDbaEngineLabel(profile_.driver), QStringLiteral("info"), card);
    engineBadge_->setObjectName(QStringLiteral("legacyCnEngineBadge"));
    engineBadge_->setProperty("i18nSkip", true);
    layout->addWidget(engineBadge_);

    statusBadge_ = makeBadgeLabel(trText(QStringLiteral("就绪")), QStringLiteral("default"), card);
    statusBadge_->setObjectName(QStringLiteral("legacyCnStatusBadge"));
    layout->addWidget(statusBadge_);

    refreshStatusBtn_ = makeBtn(card, trText(QStringLiteral("刷新状态")), "legacyCnRefreshStatusBtn",
                                [this] { onRefreshStatus(); }, false, &runButtons_);
    layout->addWidget(refreshStatusBtn_);
    return card;
}

QWidget *LegacyCnToolsDialog::buildTopologyPage() {
    auto *page = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(page);
    pageLayout->setContentsMargins(0, 0, 6, 0);
    pageLayout->setSpacing(12);

    auto *instCard = makeCard(page);
    auto *instLayout = makeCardLayout(
        instCard, trText(QStringLiteral("实例状态与节点清单")),
        trText(QStringLiteral("按引擎方言巡检 V$INSTANCE / SYS_NODES / sysmaster:sysdbspaces / SHOW DATABASES")));
    auto *instBtns = new QHBoxLayout();
    instBtns->setSpacing(8);
    instBtns->addWidget(makeBtn(instCard, trText(QStringLiteral("预览实例 SQL")), "legacyCnPreviewInstanceBtn", [this] { onPreviewInstanceSql(); }));
    instBtns->addWidget(makeBtn(instCard, trText(QStringLiteral("查询实例")), "legacyCnRunInstanceBtn", [this] { onRunInstanceSql(); }, true, &runButtons_));
    instBtns->addWidget(makeBtn(instCard, trText(QStringLiteral("预览巡检 CLI")), "legacyCnPreviewTopoCliBtn", [this] { onPreviewTopologyCli(); }));
    instBtns->addStretch(1);
    instLayout->addLayout(instBtns);

    instanceTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("名称")), trText(QStringLiteral("主机 / 属主")), trText(QStringLiteral("状态")),
                    trText(QStringLiteral("版本 / 页大小")), trText(QStringLiteral("角色 / 镜像")), trText(QStringLiteral("附加详情"))},
        QVector<int>{130, 130, 90, 100, 90, 0}, QStringLiteral("legacyCnInstanceTable"), instCard);
    instanceTable_->setMinimumHeight(140);
    instLayout->addWidget(instanceTable_);
    pageLayout->addWidget(instCard);

    auto *topoCard = makeCard(page);
    auto *topoLayout = makeCardLayout(
        topoCard, trText(QStringLiteral("集群拓扑、存储引擎与运行参数")),
        trText(QStringLiteral("支持 SHOW NODE / syslogs / DBA_TABLESPACES、星环 Holodesk/Argodb 存储检查与参数查询")));
    auto *topoForm = new QFormLayout();
    topoForm->setSpacing(8);
    topoSchemaInput_ = new TextInput(topoCard);
    topoSchemaInput_->setObjectName(QStringLiteral("legacyCnTopoSchemaInput"));
    topoSchemaInput_->setPlaceholderText(trText(QStringLiteral("可选，如 default 或业务 Schema")));
    if (!profile_.database.trimmed().isEmpty()) topoSchemaInput_->setText(profile_.database.trimmed());
    topoForm->addRow(trText(QStringLiteral("数据库 / Schema")), topoSchemaInput_);
    topoTableInput_ = new TextInput(topoCard);
    topoTableInput_->setObjectName(QStringLiteral("legacyCnTopoTableInput"));
    topoTableInput_->setPlaceholderText(trText(QStringLiteral("星环 DESCRIBE FORMATTED 目标表（db.table）")));
    topoForm->addRow(trText(QStringLiteral("存储检查目标表")), topoTableInput_);
    paramFilterInput_ = new TextInput(topoCard);
    paramFilterInput_->setObjectName(QStringLiteral("legacyCnParamFilterInput"));
    paramFilterInput_->setPlaceholderText(trText(QStringLiteral("可选，参数前缀或关键字")));
    topoForm->addRow(trText(QStringLiteral("运行参数过滤")), paramFilterInput_);
    topoLayout->addLayout(topoForm);

    auto *topoBtns = new QHBoxLayout();
    topoBtns->setSpacing(8);
    topoBtns->addWidget(makeBtn(topoCard, trText(QStringLiteral("预览拓扑 SQL")), "legacyCnPreviewTopoBtn", [this] { onPreviewTopologySql(); }));
    topoBtns->addWidget(makeBtn(topoCard, trText(QStringLiteral("查询拓扑")), "legacyCnRunTopoBtn", [this] { onRunTopologySql(); }, false, &runButtons_));
    topoBtns->addWidget(makeBtn(topoCard, trText(QStringLiteral("预览引擎检查")), "legacyCnPreviewEngineBtn", [this] { onPreviewEngineCheckSql(); }));
    topoBtns->addWidget(makeBtn(topoCard, trText(QStringLiteral("执行引擎检查")), "legacyCnRunEngineBtn", [this] { onRunEngineCheckSql(); }, false, &runButtons_));
    topoBtns->addWidget(makeBtn(topoCard, trText(QStringLiteral("预览参数 SQL")), "legacyCnPreviewParamBtn", [this] { onPreviewRuntimeParamSql(); }));
    topoBtns->addWidget(makeBtn(topoCard, trText(QStringLiteral("读取参数")), "legacyCnRunParamBtn", [this] { onRunRuntimeParamSql(); }, false, &runButtons_));
    topoBtns->addStretch(1);
    topoLayout->addLayout(topoBtns);

    topologyTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("类别")), trText(QStringLiteral("对象 / 参数")), trText(QStringLiteral("状态 / 当前值")), trText(QStringLiteral("附加详情"))},
        QVector<int>{100, 170, 130, 0}, QStringLiteral("legacyCnTopologyTable"), topoCard);
    topologyTable_->setMinimumHeight(150);
    topoLayout->addWidget(topologyTable_);
    pageLayout->addWidget(topoCard);

    pageLayout->addStretch(1);
    return wrapInScrollPage(page);
}

QWidget *LegacyCnToolsDialog::buildStoragePage() {
    auto *page = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(page);
    pageLayout->setContentsMargins(0, 0, 6, 0);
    pageLayout->setSpacing(12);

    auto *usageCard = makeCard(page);
    auto *usageLayout = makeCardLayout(
        usageCard, trText(QStringLiteral("表空间 / dbspace / Compaction 监控")),
        trText(QStringLiteral("查询 DBA_TABLESPACES / SYS_TABLESPACES / syschunks 或星环 SHOW COMPACTIONS")));
    auto *filterRow = new QHBoxLayout();
    filterRow->setSpacing(8);
    filterRow->addWidget(new QLabel(trText(QStringLiteral("名称过滤")), usageCard));
    storageFilterInput_ = new TextInput(usageCard);
    storageFilterInput_->setObjectName(QStringLiteral("legacyCnStorageFilterInput"));
    storageFilterInput_->setPlaceholderText(trText(QStringLiteral("可选，留空查看全部")));
    filterRow->addWidget(storageFilterInput_, 1);
    filterRow->addWidget(makeBtn(usageCard, trText(QStringLiteral("预览存储 SQL")), "legacyCnPreviewStorageBtn", [this] { onPreviewStorageSql(); }));
    filterRow->addWidget(makeBtn(usageCard, trText(QStringLiteral("查询存储")), "legacyCnRunStorageBtn", [this] { onRunStorageSql(); }, true, &runButtons_));
    usageLayout->addLayout(filterRow);

    storageTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("名称")), trText(QStringLiteral("类型")), trText(QStringLiteral("总量")),
                    trText(QStringLiteral("空闲")), trText(QStringLiteral("使用率")), trText(QStringLiteral("状态")), trText(QStringLiteral("详情"))},
        QVector<int>{130, 95, 80, 80, 75, 85, 0}, QStringLiteral("legacyCnStorageTable"), usageCard);
    storageTable_->setMinimumHeight(130);
    usageLayout->addWidget(storageTable_);
    pageLayout->addWidget(usageCard);

    auto *ddlCard = makeCard(page);
    auto *ddlLayout = makeCardLayout(
        ddlCard, trText(QStringLiteral("数据文件扩容与 onspaces 预览")),
        trText(QStringLiteral("生成 Oscar/SunDB/XuguDB ADD DATAFILE 与 RESIZE DDL，或 Informix onspaces 命令")));
    auto *ddlForm = new QFormLayout();
    ddlForm->setSpacing(8);
    datafileTsInput_ = new TextInput(ddlCard);
    datafileTsInput_->setObjectName(QStringLiteral("legacyCnDatafileTsInput"));
    datafileTsInput_->setPlaceholderText(trText(QStringLiteral("表空间名 / dbspace 名")));
    ddlForm->addRow(trText(QStringLiteral("目标空间")), datafileTsInput_);
    datafilePathInput_ = new TextInput(ddlCard);
    datafilePathInput_->setObjectName(QStringLiteral("legacyCnDatafilePathInput"));
    datafilePathInput_->setPlaceholderText(QStringLiteral("/data/db/data_02.dbf"));
    ddlForm->addRow(trText(QStringLiteral("文件路径")), datafilePathInput_);
    auto *sizeRow = new QHBoxLayout();
    sizeRow->setSpacing(12);
    datafileSizeSpin_ = new NumberInput(ddlCard);
    datafileSizeSpin_->setRange(1, 1048576);
    datafileSizeSpin_->setValue(512);
    sizeRow->addWidget(datafileSizeSpin_);
    sizeRow->addWidget(new QLabel(QStringLiteral("MB"), ddlCard));
    datafileAutoExtendCheck_ = new CheckBox(trText(QStringLiteral("自动扩展")), ddlCard);
    datafileAutoExtendCheck_->setChecked(true);
    datafileResizeCheck_ = new CheckBox(trText(QStringLiteral("调整现有文件大小")), ddlCard);
    sizeRow->addWidget(datafileAutoExtendCheck_);
    sizeRow->addWidget(datafileResizeCheck_);
    sizeRow->addStretch(1);
    ddlForm->addRow(trText(QStringLiteral("文件大小")), sizeRow);
    ddlLayout->addLayout(ddlForm);

    auto *ddlBtns = new QHBoxLayout();
    ddlBtns->setSpacing(8);
    ddlBtns->addWidget(makeBtn(ddlCard, trText(QStringLiteral("生成扩容预览")), "legacyCnPreviewTsDdlBtn", [this] { onPreviewTablespaceDdl(); }));
    ddlBtns->addStretch(1);
    ddlLayout->addLayout(ddlBtns);
    pageLayout->addWidget(ddlCard);

    auto *partCard = makeCard(page);
    auto *partLayout = makeCardLayout(
        partCard, trText(QStringLiteral("分区查询、统计信息与事务 Compaction")),
        trText(QStringLiteral("支持 UPDATE STATISTICS / ANALYZE TABLE、星环 MAJOR/MINOR COMPACT 与分区清理预览")));
    auto *partForm = new QFormLayout();
    partForm->setSpacing(8);
    partTableInput_ = new TextInput(partCard);
    partTableInput_->setObjectName(QStringLiteral("legacyCnPartTableInput"));
    partTableInput_->setPlaceholderText(trText(QStringLiteral("如 db.orders 或 ORDERS")));
    partForm->addRow(trText(QStringLiteral("目标表名")), partTableInput_);
    partSpecInput_ = new TextInput(partCard);
    partSpecInput_->setObjectName(QStringLiteral("legacyCnPartSpecInput"));
    partSpecInput_->setPlaceholderText(trText(QStringLiteral("如 p_202601 或 dt='2026-01-01'")));
    partForm->addRow(trText(QStringLiteral("分区名 / 条件")), partSpecInput_);
    auto *optRow = new QHBoxLayout();
    optRow->setSpacing(14);
    compactMajorCheck_ = new CheckBox(trText(QStringLiteral("执行 Major Compaction")), partCard);
    compactMajorCheck_->setChecked(true);
    statsHighCheck_ = new CheckBox(trText(QStringLiteral("高精度统计（HIGH / FOR COLUMNS）")), partCard);
    optRow->addWidget(compactMajorCheck_);
    optRow->addWidget(statsHighCheck_);
    optRow->addStretch(1);
    partForm->addRow(trText(QStringLiteral("选项")), optRow);
    partLayout->addLayout(partForm);

    auto *partBtns = new QHBoxLayout();
    partBtns->setSpacing(8);
    partBtns->addWidget(makeBtn(partCard, trText(QStringLiteral("预览分区 SQL")), "legacyCnPreviewPartsBtn", [this] { onPreviewPartitionsSql(); }));
    partBtns->addWidget(makeBtn(partCard, trText(QStringLiteral("查询分区")), "legacyCnRunPartsBtn", [this] { onRunPartitionsSql(); }, false, &runButtons_));
    partBtns->addWidget(makeBtn(partCard, trText(QStringLiteral("预览统计 DDL")), "legacyCnPreviewStatsBtn", [this] { onPreviewUpdateStats(); }));
    partBtns->addWidget(makeBtn(partCard, trText(QStringLiteral("预览 Compaction")), "legacyCnPreviewCompactBtn", [this] { onPreviewCompaction(); }));
    partBtns->addWidget(makeBtn(partCard, trText(QStringLiteral("预览分区清理")), "legacyCnPreviewDropPartBtn", [this] { onPreviewPartitionCleanup(); }));
    partBtns->addStretch(1);
    partLayout->addLayout(partBtns);

    partitionsTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("分区 / 表名")), trText(QStringLiteral("详情"))},
        QVector<int>{220, 0}, QStringLiteral("legacyCnPartitionsTable"), partCard);
    partitionsTable_->setMinimumHeight(110);
    partLayout->addWidget(partitionsTable_);

    compactionsTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("ID")), trText(QStringLiteral("库名")), trText(QStringLiteral("表名")),
                    trText(QStringLiteral("分区")), trText(QStringLiteral("类型")), trText(QStringLiteral("状态")),
                    trText(QStringLiteral("Worker")), trText(QStringLiteral("开始时间")), trText(QStringLiteral("耗时"))},
        QVector<int>{55, 90, 110, 110, 75, 85, 80, 125, 0}, QStringLiteral("legacyCnCompactionsTable"), partCard);
    compactionsTable_->setMinimumHeight(100);
    partLayout->addWidget(compactionsTable_);
    pageLayout->addWidget(partCard);

    pageLayout->addStretch(1);
    return wrapInScrollPage(page);
}

QWidget *LegacyCnToolsDialog::buildSessionPage() {
    auto *page = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(page);
    pageLayout->setContentsMargins(0, 0, 6, 0);
    pageLayout->setSpacing(12);

    auto *sessCard = makeCard(page);
    auto *sessLayout = makeCardLayout(
        sessCard, trText(QStringLiteral("活动会话与慢查询监控")),
        trText(QStringLiteral("查询 V$SESSION / SYS_SESSIONS / sysmaster:syssessions 或星环 SHOW PROCESSLIST")));
    auto *sessRow = new QHBoxLayout();
    sessRow->setSpacing(8);
    sessRow->addWidget(new QLabel(trText(QStringLiteral("用户过滤")), sessCard));
    sessionUserFilterInput_ = new TextInput(sessCard);
    sessionUserFilterInput_->setObjectName(QStringLiteral("legacyCnSessionUserFilterInput"));
    sessionUserFilterInput_->setPlaceholderText(trText(QStringLiteral("可选，按用户名模糊过滤")));
    sessRow->addWidget(sessionUserFilterInput_, 1);
    sessRow->addWidget(makeBtn(sessCard, trText(QStringLiteral("预览会话 SQL")), "legacyCnPreviewSessionsBtn", [this] { onPreviewSessionsSql(); }));
    sessRow->addWidget(makeBtn(sessCard, trText(QStringLiteral("查询会话")), "legacyCnRunSessionsBtn", [this] { onRunSessionsSql(); }, true, &runButtons_));
    sessLayout->addLayout(sessRow);

    sessionsTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("SID")), trText(QStringLiteral("Serial / PID")), trText(QStringLiteral("用户")),
                    trText(QStringLiteral("主机")), trText(QStringLiteral("状态")), trText(QStringLiteral("库名")),
                    trText(QStringLiteral("等待 / 程序")), trText(QStringLiteral("当前 SQL"))},
        QVector<int>{65, 85, 95, 115, 80, 90, 110, 0}, QStringLiteral("legacyCnSessionsTable"), sessCard);
    sessionsTable_->setMinimumHeight(160);
    sessLayout->addWidget(sessionsTable_);
    pageLayout->addWidget(sessCard);

    auto *lockCard = makeCard(page);
    auto *lockLayout = makeCardLayout(
        lockCard, trText(QStringLiteral("锁等待与阻塞诊断")),
        trText(QStringLiteral("查询 V$LOCK / SYS_LOCKS / sysmaster:syslocks 或星环 SHOW LOCKS")));
    auto *lockBtns = new QHBoxLayout();
    lockBtns->setSpacing(8);
    lockBtns->addWidget(makeBtn(lockCard, trText(QStringLiteral("预览锁 SQL")), "legacyCnPreviewLocksBtn", [this] { onPreviewLocksSql(); }));
    lockBtns->addWidget(makeBtn(lockCard, trText(QStringLiteral("查询锁等待")), "legacyCnRunLocksBtn", [this] { onRunLocksSql(); }, false, &runButtons_));
    lockBtns->addStretch(1);
    lockLayout->addLayout(lockBtns);

    locksTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("会话 / 持有者")), trText(QStringLiteral("锁类型")), trText(QStringLiteral("锁模式")),
                    trText(QStringLiteral("对象")), trText(QStringLiteral("状态")), trText(QStringLiteral("阻塞 / 等待者")), trText(QStringLiteral("等待信息"))},
        QVector<int>{100, 80, 80, 130, 85, 95, 0}, QStringLiteral("legacyCnLocksTable"), lockCard);
    locksTable_->setMinimumHeight(140);
    lockLayout->addWidget(locksTable_);
    pageLayout->addWidget(lockCard);

    auto *killCard = makeCard(page);
    auto *killLayout = makeCardLayout(
        killCard, trText(QStringLiteral("安全终止会话 / 查询预览")),
        trText(QStringLiteral("仅生成经参数校验的 KILL / onmode -z / YARN 命令预览，绝不自动中断生产会话")));
    auto *killRow = new QHBoxLayout();
    killRow->setSpacing(8);
    killRow->addWidget(new QLabel(trText(QStringLiteral("会话 / 查询 ID")), killCard));
    killSessionIdInput_ = new TextInput(killCard);
    killSessionIdInput_->setObjectName(QStringLiteral("legacyCnKillSidInput"));
    killSessionIdInput_->setPlaceholderText(trText(QStringLiteral("数字 SID 或星环 Query ID")));
    killRow->addWidget(killSessionIdInput_, 1);
    killRow->addWidget(new QLabel(trText(QStringLiteral("Serial#（可选）")), killCard));
    killSerialInput_ = new TextInput(killCard);
    killSerialInput_->setObjectName(QStringLiteral("legacyCnKillSerialInput"));
    killSerialInput_->setPlaceholderText(trText(QStringLiteral("如 12345")));
    killRow->addWidget(killSerialInput_);
    killRow->addWidget(makeBtn(killCard, trText(QStringLiteral("生成终止预览")), "legacyCnPreviewKillBtn", [this] { onPreviewKillSession(); }));
    killLayout->addLayout(killRow);
    pageLayout->addWidget(killCard);

    pageLayout->addStretch(1);
    return wrapInScrollPage(page);
}

QWidget *LegacyCnToolsDialog::buildBackupPage() {
    auto *page = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(page);
    pageLayout->setContentsMargins(0, 0, 6, 0);
    pageLayout->setSpacing(12);

    auto *bakCard = makeCard(page);
    auto *bakLayout = makeCardLayout(
        bakCard, trText(QStringLiteral("脱敏备份、导出与恢复向导")),
        trText(QStringLiteral("覆盖 osql/exp/imp、SunDB 归档、XuguDB BACKUP、Informix ontape/onbar/dbexport 及星环 beeline（密码强制脱敏）")));
    auto *bakForm = new QFormLayout();
    bakForm->setSpacing(8);
    backupTargetInput_ = new TextInput(bakCard);
    backupTargetInput_->setObjectName(QStringLiteral("legacyCnBackupTargetInput"));
    backupTargetInput_->setPlaceholderText(QStringLiteral("/backup/db_backup"));
    bakForm->addRow(trText(QStringLiteral("目标 / 源路径")), backupTargetInput_);
    backupObjectInput_ = new TextInput(bakCard);
    backupObjectInput_->setObjectName(QStringLiteral("legacyCnBackupObjectInput"));
    backupObjectInput_->setPlaceholderText(trText(QStringLiteral("可选，Schema 或 db.table")));
    bakForm->addRow(trText(QStringLiteral("Schema / 表")), backupObjectInput_);
    backupExtraArgsInput_ = new TextInput(bakCard);
    backupExtraArgsInput_->setObjectName(QStringLiteral("legacyCnBackupExtraInput"));
    backupExtraArgsInput_->setPlaceholderText(trText(QStringLiteral("可选附加参数（任何密码参数将被自动脱敏）")));
    bakForm->addRow(trText(QStringLiteral("附加参数")), backupExtraArgsInput_);

    auto *bakOpts = new QHBoxLayout();
    bakOpts->setSpacing(14);
    backupCompressCheck_ = new CheckBox(trText(QStringLiteral("启用压缩")), bakCard);
    backupCompressCheck_->setChecked(true);
    backupOnlineCheck_ = new CheckBox(trText(QStringLiteral("在线归档模式")), bakCard);
    backupOnlineCheck_->setChecked(true);
    backupSchemaOnlyCheck_ = new CheckBox(trText(QStringLiteral("仅导出结构")), bakCard);
    bakOpts->addWidget(backupCompressCheck_);
    bakOpts->addWidget(backupOnlineCheck_);
    bakOpts->addWidget(backupSchemaOnlyCheck_);
    bakOpts->addStretch(1);
    bakForm->addRow(trText(QStringLiteral("备份选项")), bakOpts);
    bakLayout->addLayout(bakForm);

    auto *bakBtns = new QHBoxLayout();
    bakBtns->setSpacing(8);
    bakBtns->addWidget(makeBtn(bakCard, trText(QStringLiteral("生成备份预览")), "legacyCnPreviewBackupBtn", [this] { onPreviewBackupCli(); }, true));
    bakBtns->addWidget(makeBtn(bakCard, trText(QStringLiteral("生成恢复预览")), "legacyCnPreviewRestoreBtn", [this] { onPreviewRestoreCli(); }));
    bakBtns->addStretch(1);
    bakLayout->addLayout(bakBtns);
    pageLayout->addWidget(bakCard);

    auto *maintCard = makeCard(page);
    auto *maintLayout = makeCardLayout(
        maintCard, trText(QStringLiteral("检查点、日志查看与归档维护")),
        trText(QStringLiteral("按引擎方言生成 CHECKPOINT / 日志切换 / 日志状态查询命令")));
    auto *maintRow = new QHBoxLayout();
    maintRow->setSpacing(8);
    maintRow->addWidget(new QLabel(trText(QStringLiteral("维护动作")), maintCard));
    maintActionSelect_ = new Select(maintCard);
    maintActionSelect_->setObjectName(QStringLiteral("legacyCnMaintActionSelect"));
    maintActionSelect_->addItem(trText(QStringLiteral("检查点（CHECKPOINT / onmode -c）")), QStringLiteral("checkpoint"));
    maintActionSelect_->addItem(trText(QStringLiteral("日志与归档状态（syslogs / V$DATABASE）")), QStringLiteral("show_logs"));
    maintActionSelect_->addItem(trText(QStringLiteral("归档与日志切换（ARCHIVE / SWITCH LOGFILE）")), QStringLiteral("archive"));
    maintRow->addWidget(maintActionSelect_, 1);
    maintRow->addWidget(makeBtn(maintCard, trText(QStringLiteral("预览维护命令")), "legacyCnPreviewMaintBtn", [this] { onPreviewMaintenanceSql(); }));
    maintRow->addWidget(makeBtn(maintCard, trText(QStringLiteral("执行只读检查")), "legacyCnRunMaintBtn", [this] { onRunMaintenanceSql(); }, false, &runButtons_));
    maintLayout->addLayout(maintRow);

    maintResultTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("名称 / ID")), trText(QStringLiteral("状态 / 值")), trText(QStringLiteral("详情"))},
        QVector<int>{170, 140, 0}, QStringLiteral("legacyCnMaintResultTable"), maintCard);
    maintResultTable_->setMinimumHeight(140);
    maintLayout->addWidget(maintResultTable_);
    pageLayout->addWidget(maintCard);

    pageLayout->addStretch(1);
    return wrapInScrollPage(page);
}

QWidget *LegacyCnToolsDialog::buildConsoleCard() {
    auto *card = makeCard(this);
    auto *layout = new QVBoxLayout(card);
    layout->setContentsMargins(12, 10, 12, 10);
    layout->setSpacing(6);

    auto *header = new QHBoxLayout();
    header->setContentsMargins(0, 0, 0, 0);
    header->setSpacing(8);
    header->addWidget(makeSectionTitle(trText(QStringLiteral("执行日志与 SQL 预览")), card, 0));
    header->addStretch(1);
    header->addWidget(makeBtn(card, trText(QStringLiteral("复制")), "legacyCnCopyConsoleBtn", [this] {
        if (consoleOutput_) {
            if (auto *cb = QApplication::clipboard()) cb->setText(consoleOutput_->toPlainText());
            setStatusMessage(trText(QStringLiteral("已复制日志内容")));
        }
    }));
    header->addWidget(makeBtn(card, trText(QStringLiteral("清空")), "legacyCnClearConsoleBtn", [this] {
        if (consoleOutput_) consoleOutput_->clear();
        setStatusMessage(trText(QStringLiteral("已清空日志")));
    }));
    layout->addLayout(header);

    consoleOutput_ = new MultiLineInput(card);
    consoleOutput_->setObjectName(QStringLiteral("legacyCnConsole"));
    consoleOutput_->setReadOnly(true);
    consoleOutput_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    consoleOutput_->setProperty("i18nSkip", true);
    layout->addWidget(consoleOutput_, 1);
    return card;
}

QWidget *LegacyCnToolsDialog::buildFooterBar() {
    auto *bar = new QWidget(this);
    auto *layout = new QHBoxLayout(bar);
    layout->setContentsMargins(2, 2, 2, 0);
    layout->setSpacing(8);

    footerStatus_ = new SingleLineStatusLabel(bar);
    footerStatus_->setObjectName(QStringLiteral("legacyCnFooterStatus"));
    layout->addWidget(footerStatus_, 1);

    cancelBtn_ = makeBtn(bar, trText(QStringLiteral("取消任务")), "legacyCnCancelTaskBtn",
                         [this] { cancelActiveTask(); });
    cancelBtn_->setEnabled(false);
    layout->addWidget(cancelBtn_);

    closeBtn_ = makeBtn(bar, trText(QStringLiteral("关闭")), "legacyCnCloseBtn", [this] { close(); });
    layout->addWidget(closeBtn_);
    return bar;
}

void LegacyCnToolsDialog::refreshThemeStyles() {
    for (int i = 0; i < int(cards_.size()); ++i) {
        if (cards_.at(i)) styleCardPanel(cards_.at(i));
    }
    polishWidgetStyle(engineBadge_);
    polishWidgetStyle(statusBadge_);
}

void LegacyCnToolsDialog::switchToPage(int index) {
    if (!sidebar_ || !pages_) return;
    if (index >= 0 && index < pages_->count()) {
        sidebar_->setCurrentRow(index);
        pages_->setCurrentIndex(index);
    }
}

int LegacyCnToolsDialog::currentPageIndex() const { return pages_ ? pages_->currentIndex() : -1; }
QString LegacyCnToolsDialog::consoleText() const { return consoleOutput_ ? consoleOutput_->toPlainText() : QString{}; }

void LegacyCnToolsDialog::setTopologyFormValues(const QString &schema, const QString &tablePath, const QString &paramFilter) {
    if (topoSchemaInput_) topoSchemaInput_->setText(schema);
    if (topoTableInput_) topoTableInput_->setText(tablePath);
    if (paramFilterInput_) paramFilterInput_->setText(paramFilter);
}

void LegacyCnToolsDialog::setStorageFormValues(const QString &tablespaceOrDbspace, const QString &datafilePath,
                                               int sizeMb, const QString &tablePath, const QString &partitionSpec) {
    if (datafileTsInput_) datafileTsInput_->setText(tablespaceOrDbspace);
    if (datafilePathInput_) datafilePathInput_->setText(datafilePath);
    if (datafileSizeSpin_) datafileSizeSpin_->setValue(sizeMb);
    if (partTableInput_) partTableInput_->setText(tablePath);
    if (partSpecInput_) partSpecInput_->setText(partitionSpec);
}

void LegacyCnToolsDialog::setSessionFormValues(const QString &userFilter, const QString &sessionOrQueryId, const QString &serialOrPid) {
    if (sessionUserFilterInput_) sessionUserFilterInput_->setText(userFilter);
    if (killSessionIdInput_) killSessionIdInput_->setText(sessionOrQueryId);
    if (killSerialInput_) killSerialInput_->setText(serialOrPid);
}

void LegacyCnToolsDialog::setBackupFormValues(const QString &targetPath, const QString &schemaOrTable,
                                              const QString &extraArgs, bool schemaOnly) {
    if (backupTargetInput_) backupTargetInput_->setText(targetPath);
    if (backupObjectInput_) backupObjectInput_->setText(schemaOrTable);
    if (backupExtraArgsInput_) backupExtraArgsInput_->setText(extraArgs);
    if (backupSchemaOnlyCheck_) backupSchemaOnlyCheck_->setChecked(schemaOnly);
}

void LegacyCnToolsDialog::appendConsole(const QString &text) {
    if (!consoleOutput_) return;
    if (!consoleOutput_->toPlainText().isEmpty()) consoleOutput_->appendPlainText(QString{});
    consoleOutput_->appendPlainText(redactLegacyCnDbaSecrets(text));
}

void LegacyCnToolsDialog::setStatusMessage(const QString &text, const QString &tone) {
    if (footerStatus_) {
        footerStatus_->setText(text);
        setStatusLabelTone(footerStatus_, tone);
    }
}

void LegacyCnToolsDialog::setHeaderBadge(const QString &text, const QString &kind) {
    if (!statusBadge_) return;
    statusBadge_->setText(text);
    statusBadge_->setProperty("badgeKind", kind);
    polishWidgetStyle(statusBadge_);
}

void LegacyCnToolsDialog::setBusy(bool busy, const QString &message) {
    busy_ = busy;
    if (cancelBtn_) cancelBtn_->setEnabled(busy);
    for (int i = 0; i < int(runButtons_.size()); ++i) {
        if (runButtons_.at(i)) runButtons_.at(i)->setEnabled(!busy);
    }
    if (busy) {
        setHeaderBadge(trText(QStringLiteral("执行中")), QStringLiteral("warning"));
        if (!message.isEmpty()) setStatusMessage(message);
    }
}

void LegacyCnToolsDialog::cancelActiveTask() {
    if (activeCancel_) {
        activeCancel_->store(true);
        setStatusMessage(trText(QStringLiteral("正在取消任务")), QStringLiteral("warning"));
    }
}

void LegacyCnToolsDialog::startWorker(
    const QString &taskLabel,
    std::function<void(const Cancellation &, QPointer<LegacyCnToolsDialog>)> task) {
    if (busy_) {
        setStatusMessage(trText(QStringLiteral("已有后台任务正在运行")), QStringLiteral("warning"));
        return;
    }
    activeCancel_ = cancellation();
    const Cancellation cancel = activeCancel_;
    QPointer<LegacyCnToolsDialog> self(this);
    setBusy(true, taskLabel);

    QThread *thread = QThread::create([cancel, self, task = std::move(task)] {
        try {
            if (cancel && cancel->load()) return;
            task(cancel, self);
        } catch (const std::exception &e) {
            const QString err = redactLegacyCnDbaSecrets(QString::fromUtf8(e.what()));
            if (!self.isNull()) {
                QMetaObject::invokeMethod(self.data(), [self, err] {
                    if (!self.isNull()) self->finishWorkerWithError(err);
                }, Qt::QueuedConnection);
            }
        } catch (...) {
            if (!self.isNull()) {
                QMetaObject::invokeMethod(self.data(), [self] {
                    if (!self.isNull())
                        self->finishWorkerWithError(trText(QStringLiteral("任务执行发生未知异常")));
                }, Qt::QueuedConnection);
            }
        }
    });
    activeThread_ = thread;
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->start();
}

void LegacyCnToolsDialog::finishWorkerWithError(const QString &error) {
    appendConsole(error);
    setHeaderBadge(trText(QStringLiteral("失败")), QStringLiteral("danger"));
    setStatusMessage(error, QStringLiteral("danger"));
    setBusy(false);
}

void LegacyCnToolsDialog::previewText(const QString &comment, const QString &body, const QString &statusMsg) {
    appendConsole(comment.isEmpty() ? body : QStringLiteral("-- %1\n%2").arg(comment, body));
    setStatusMessage(statusMsg);
}

void LegacyCnToolsDialog::runFetchSql(const QString &taskLabel, const QString &sqlComment,
                                      const QString &sql, int maxRows,
                                      std::function<void(const QueryResult &)> onSuccess) {
    appendConsole(QStringLiteral("-- %1\n%2").arg(sqlComment, sql));
    const ConnectionProfile profile = profile_;
    const QueryLimits limits{maxRows, 4 * 1024 * 1024, 32768};
    startWorker(taskLabel, [profile, sql, limits, onSuccess = std::move(onSuccess)](
                               const Cancellation &cancel, QPointer<LegacyCnToolsDialog> self) {
        if (cancel && cancel->load()) return;
        const QueryResult res = executeLegacyCnDbaSql(profile, sql, cancel, limits);
        if (self.isNull()) return;
        QMetaObject::invokeMethod(self.data(), [self, res, onSuccess] {
            if (self.isNull()) return;
            self->appendConsole(formatResultSummary(res));
            if (res.cancelled) {
                self->setHeaderBadge(trText(QStringLiteral("已取消")), QStringLiteral("warning"));
                self->setStatusMessage(trText(QStringLiteral("操作已取消")), QStringLiteral("warning"));
            } else if (!res.error.isEmpty()) {
                const QString redacted = redactLegacyCnDbaSecrets(res.error);
                self->setHeaderBadge(trText(QStringLiteral("失败")), QStringLiteral("danger"));
                self->setStatusMessage(redacted, QStringLiteral("danger"));
            } else {
                onSuccess(res);
            }
            self->setBusy(false);
        }, Qt::QueuedConnection);
    });
}

LegacyCnDbaDatafileOptions LegacyCnToolsDialog::collectDatafileOptions() const {
    LegacyCnDbaDatafileOptions opts;
    opts.tablespace = datafileTsInput_ ? datafileTsInput_->text() : QString{};
    opts.datafilePath = datafilePathInput_ ? datafilePathInput_->text() : QString{};
    opts.sizeMb = datafileSizeSpin_ ? datafileSizeSpin_->value() : 512;
    opts.autoExtend = datafileAutoExtendCheck_ ? datafileAutoExtendCheck_->isChecked() : true;
    opts.resizeExisting = datafileResizeCheck_ ? datafileResizeCheck_->isChecked() : false;
    return opts;
}

LegacyCnDbaBackupOptions LegacyCnToolsDialog::collectBackupOptions() const {
    LegacyCnDbaBackupOptions opts;
    opts.database = profile_.database;
    opts.host = profile_.host;
    opts.port = profile_.port;
    opts.user = profile_.user;
    opts.targetPath = backupTargetInput_ ? backupTargetInput_->text() : QString{};
    const QString obj = backupObjectInput_ ? backupObjectInput_->text().trimmed() : QString{};
    if (isLegacyCnDbaTranswarp(profile_.driver)) opts.table = obj;
    else opts.schema = obj;
    opts.extraArgs = backupExtraArgsInput_ ? backupExtraArgsInput_->text() : QString{};
    opts.compress = backupCompressCheck_ ? backupCompressCheck_->isChecked() : true;
    opts.online = backupOnlineCheck_ ? backupOnlineCheck_->isChecked() : true;
    opts.schemaOnly = backupSchemaOnlyCheck_ ? backupSchemaOnlyCheck_->isChecked() : false;
    return opts;
}

// ---------------------------------------------------------------------------
// Slots / Actions
// ---------------------------------------------------------------------------

void LegacyCnToolsDialog::onRefreshStatus() { onRunInstanceSql(); }

void LegacyCnToolsDialog::onPreviewInstanceSql() {
    runGuarded([this] { previewText(QStringLiteral("Instance Info"), buildLegacyCnDbaInstanceInfoSql(profile_.driver), trText(QStringLiteral("已生成实例查询 SQL 预览"))); },
               [this](const QString &err) { setStatusMessage(err, QStringLiteral("danger")); });
}
void LegacyCnToolsDialog::onRunInstanceSql() {
    runGuarded([this] {
        runFetchSql(trText(QStringLiteral("正在读取实例状态")), QStringLiteral("Instance Info"),
                    buildLegacyCnDbaInstanceInfoSql(profile_.driver), 200, [this](const QueryResult &res) {
                        const auto rows = parseLegacyCnDbaInstanceInfo(res);
                        populateInstanceTable(rows);
                        setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                        setStatusMessage(trText(QStringLiteral("已加载 %1 条实例 / 节点记录")).arg(int(rows.size())));
                    });
    }, [this](const QString &err) { setStatusMessage(err, QStringLiteral("danger")); });
}

void LegacyCnToolsDialog::onPreviewTopologySql() {
    runGuarded([this] { previewText(QStringLiteral("Cluster Topology"), buildLegacyCnDbaClusterTopologySql(profile_.driver, topoSchemaInput_->text()), trText(QStringLiteral("已生成拓扑查询 SQL 预览"))); },
               [this](const QString &err) { setStatusMessage(err, QStringLiteral("danger")); });
}
void LegacyCnToolsDialog::onRunTopologySql() {
    runGuarded([this] {
        runFetchSql(trText(QStringLiteral("正在读取拓扑信息")), QStringLiteral("Cluster Topology"),
                    buildLegacyCnDbaClusterTopologySql(profile_.driver, topoSchemaInput_->text()), 200, [this](const QueryResult &res) {
                        const auto rows = parseLegacyCnDbaTopology(res, trText(QStringLiteral("拓扑")));
                        populateTopologyTable(rows);
                        setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                        setStatusMessage(trText(QStringLiteral("已加载 %1 条拓扑记录")).arg(int(rows.size())));
                    });
    }, [this](const QString &err) { setStatusMessage(err, QStringLiteral("danger")); });
}

void LegacyCnToolsDialog::onPreviewEngineCheckSql() {
    runGuarded([this] { previewText(QStringLiteral("Storage Engine Check"), buildLegacyCnDbaStorageEngineCheckSql(profile_.driver, topoTableInput_->text()), trText(QStringLiteral("已生成存储引擎检查 SQL 预览"))); },
               [this](const QString &err) { setStatusMessage(err, QStringLiteral("danger")); });
}
void LegacyCnToolsDialog::onRunEngineCheckSql() {
    runGuarded([this] {
        runFetchSql(trText(QStringLiteral("正在检查存储引擎")), QStringLiteral("Storage Engine Check"),
                    buildLegacyCnDbaStorageEngineCheckSql(profile_.driver, topoTableInput_->text()), 200, [this](const QueryResult &res) {
                        const auto rows = parseLegacyCnDbaTopology(res, trText(QStringLiteral("引擎")));
                        populateTopologyTable(rows);
                        setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                        setStatusMessage(trText(QStringLiteral("已加载 %1 条存储引擎详情")).arg(int(rows.size())));
                    });
    }, [this](const QString &err) { setStatusMessage(err, QStringLiteral("danger")); });
}

void LegacyCnToolsDialog::onPreviewRuntimeParamSql() {
    runGuarded([this] { previewText(QStringLiteral("Runtime Parameters"), buildLegacyCnDbaRuntimeParamSql(profile_.driver, paramFilterInput_->text()), trText(QStringLiteral("已生成运行参数查询 SQL 预览"))); },
               [this](const QString &err) { setStatusMessage(err, QStringLiteral("danger")); });
}
void LegacyCnToolsDialog::onRunRuntimeParamSql() {
    runGuarded([this] {
        runFetchSql(trText(QStringLiteral("正在读取运行参数")), QStringLiteral("Runtime Parameters"),
                    buildLegacyCnDbaRuntimeParamSql(profile_.driver, paramFilterInput_->text()), 200, [this](const QueryResult &res) {
                        const auto rows = parseLegacyCnDbaTopology(res, trText(QStringLiteral("参数")));
                        populateTopologyTable(rows);
                        setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                        setStatusMessage(trText(QStringLiteral("已加载 %1 项运行参数")).arg(int(rows.size())));
                    });
    }, [this](const QString &err) { setStatusMessage(err, QStringLiteral("danger")); });
}

void LegacyCnToolsDialog::onPreviewTopologyCli() {
    runGuarded([this] {
        appendConsole(buildLegacyCnDbaTopologyCliPreview(profile_.driver, profile_.host, profile_.port, profile_.user, profile_.database));
        setStatusMessage(trText(QStringLiteral("已生成巡检 CLI 命令预览（密码已脱敏）")));
    }, [this](const QString &err) { setStatusMessage(err, QStringLiteral("danger")); });
}

void LegacyCnToolsDialog::onPreviewStorageSql() {
    runGuarded([this] { previewText(QStringLiteral("Storage Usage"), buildLegacyCnDbaStorageUsageSql(profile_.driver, storageFilterInput_->text()), trText(QStringLiteral("已生成存储查询 SQL 预览"))); },
               [this](const QString &err) { setStatusMessage(err, QStringLiteral("danger")); });
}
void LegacyCnToolsDialog::onRunStorageSql() {
    runGuarded([this] {
        runFetchSql(trText(QStringLiteral("正在读取存储信息")), QStringLiteral("Storage Usage"),
                    buildLegacyCnDbaStorageUsageSql(profile_.driver, storageFilterInput_->text()), 200, [this](const QueryResult &res) {
                        if (isLegacyCnDbaTranswarp(profile_.driver)) {
                            const auto comps = parseLegacyCnDbaCompactions(res);
                            populateCompactionsTable(comps);
                            setStatusMessage(trText(QStringLiteral("已加载 %1 条 Compaction 记录")).arg(int(comps.size())));
                        } else {
                            const auto rows = parseLegacyCnDbaStorageUsage(res);
                            populateStorageTable(rows);
                            setStatusMessage(trText(QStringLiteral("已加载 %1 条存储空间记录")).arg(int(rows.size())));
                        }
                        setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                    });
    }, [this](const QString &err) { setStatusMessage(err, QStringLiteral("danger")); });
}

void LegacyCnToolsDialog::onPreviewTablespaceDdl() {
    runGuarded([this] { previewText(QStringLiteral("Tablespace / Datafile DDL"), buildLegacyCnDbaTablespaceDdlPreview(profile_.driver, collectDatafileOptions()), trText(QStringLiteral("已生成空间扩容预览"))); },
               [this](const QString &err) { setStatusMessage(err, QStringLiteral("danger")); });
}

void LegacyCnToolsDialog::onPreviewPartitionsSql() {
    runGuarded([this] { previewText(QStringLiteral("Partitions"), buildLegacyCnDbaPartitionsSql(profile_.driver, partTableInput_->text()), trText(QStringLiteral("已生成分区查询 SQL 预览"))); },
               [this](const QString &err) { setStatusMessage(err, QStringLiteral("danger")); });
}
void LegacyCnToolsDialog::onRunPartitionsSql() {
    runGuarded([this] {
        runFetchSql(trText(QStringLiteral("正在读取分区信息")), QStringLiteral("Partitions"),
                    buildLegacyCnDbaPartitionsSql(profile_.driver, partTableInput_->text()), 200, [this](const QueryResult &res) {
                        const auto rows = parseLegacyCnDbaPartitions(res);
                        populatePartitionsTable(rows);
                        setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                        setStatusMessage(trText(QStringLiteral("已加载 %1 条分区记录")).arg(int(rows.size())));
                    });
    }, [this](const QString &err) { setStatusMessage(err, QStringLiteral("danger")); });
}

void LegacyCnToolsDialog::onPreviewCompaction() {
    runGuarded([this] {
        previewText(QStringLiteral("Compaction Preview"),
                    buildLegacyCnDbaCompactionPreview(profile_.driver, partTableInput_->text(), partSpecInput_->text(), compactMajorCheck_->isChecked()),
                    trText(QStringLiteral("已生成 Compaction 预览")));
    }, [this](const QString &err) { setStatusMessage(err, QStringLiteral("danger")); });
}

void LegacyCnToolsDialog::onPreviewUpdateStats() {
    runGuarded([this] {
        previewText(QStringLiteral("Update Statistics"),
                    buildLegacyCnDbaUpdateStatsPreview(profile_.driver, partTableInput_->text(), statsHighCheck_->isChecked()),
                    trText(QStringLiteral("已生成统计信息更新预览")));
    }, [this](const QString &err) { setStatusMessage(err, QStringLiteral("danger")); });
}

void LegacyCnToolsDialog::onPreviewPartitionCleanup() {
    runGuarded([this] {
        previewText(QStringLiteral("Partition Cleanup"),
                    buildLegacyCnDbaPartitionCleanupPreview(profile_.driver, partTableInput_->text(), partSpecInput_->text()),
                    trText(QStringLiteral("已生成分区清理预览")));
    }, [this](const QString &err) { setStatusMessage(err, QStringLiteral("danger")); });
}

void LegacyCnToolsDialog::onPreviewSessionsSql() {
    runGuarded([this] { previewText(QStringLiteral("Active Sessions"), buildLegacyCnDbaSessionsSql(profile_.driver, sessionUserFilterInput_->text()), trText(QStringLiteral("已生成会话查询 SQL 预览"))); },
               [this](const QString &err) { setStatusMessage(err, QStringLiteral("danger")); });
}
void LegacyCnToolsDialog::onRunSessionsSql() {
    runGuarded([this] {
        runFetchSql(trText(QStringLiteral("正在读取活动会话")), QStringLiteral("Active Sessions"),
                    buildLegacyCnDbaSessionsSql(profile_.driver, sessionUserFilterInput_->text()), 200, [this](const QueryResult &res) {
                        const auto rows = parseLegacyCnDbaSessions(res);
                        populateSessionsTable(rows);
                        setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                        setStatusMessage(trText(QStringLiteral("已加载 %1 个活动会话")).arg(int(rows.size())));
                    });
    }, [this](const QString &err) { setStatusMessage(err, QStringLiteral("danger")); });
}

void LegacyCnToolsDialog::onPreviewLocksSql() {
    runGuarded([this] { previewText(QStringLiteral("Lock Waits"), buildLegacyCnDbaLockWaitsSql(profile_.driver), trText(QStringLiteral("已生成锁等待查询 SQL 预览"))); },
               [this](const QString &err) { setStatusMessage(err, QStringLiteral("danger")); });
}
void LegacyCnToolsDialog::onRunLocksSql() {
    runGuarded([this] {
        runFetchSql(trText(QStringLiteral("正在读取锁等待信息")), QStringLiteral("Lock Waits"),
                    buildLegacyCnDbaLockWaitsSql(profile_.driver), 200, [this](const QueryResult &res) {
                        const auto rows = parseLegacyCnDbaLocks(res);
                        populateLocksTable(rows);
                        setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                        setStatusMessage(trText(QStringLiteral("已加载 %1 条锁记录")).arg(int(rows.size())));
                    });
    }, [this](const QString &err) { setStatusMessage(err, QStringLiteral("danger")); });
}

void LegacyCnToolsDialog::onPreviewKillSession() {
    runGuarded([this] {
        previewText(QStringLiteral("Kill Session Preview"),
                    buildLegacyCnDbaKillSessionPreview(profile_.driver, killSessionIdInput_->text(), killSerialInput_->text()),
                    trText(QStringLiteral("已生成会话终止命令预览（未自动执行）")));
    }, [this](const QString &err) { setStatusMessage(err, QStringLiteral("danger")); });
}

void LegacyCnToolsDialog::onPreviewBackupCli() {
    runGuarded([this] {
        appendConsole(buildLegacyCnDbaBackupCliPreview(profile_.driver, collectBackupOptions()));
        setStatusMessage(trText(QStringLiteral("已生成脱敏备份向导预览")));
    }, [this](const QString &err) { setStatusMessage(err, QStringLiteral("danger")); });
}

void LegacyCnToolsDialog::onPreviewRestoreCli() {
    runGuarded([this] {
        appendConsole(buildLegacyCnDbaRestoreCliPreview(profile_.driver, collectBackupOptions()));
        setStatusMessage(trText(QStringLiteral("已生成脱敏恢复向导预览")));
    }, [this](const QString &err) { setStatusMessage(err, QStringLiteral("danger")); });
}

void LegacyCnToolsDialog::onPreviewMaintenanceSql() {
    const QString action = maintActionSelect_ ? maintActionSelect_->currentData().toString() : QStringLiteral("checkpoint");
    runGuarded([this, action] {
        previewText(QStringLiteral("Maintenance Action"),
                    buildLegacyCnDbaMaintenanceSql(profile_.driver, action, backupObjectInput_->text()),
                    trText(QStringLiteral("已生成维护命令预览")));
    }, [this](const QString &err) { setStatusMessage(err, QStringLiteral("danger")); });
}

void LegacyCnToolsDialog::onRunMaintenanceSql() {
    const QString action = maintActionSelect_ ? maintActionSelect_->currentData().toString() : QStringLiteral("show_logs");
    if (action != QLatin1String("show_logs")) {
        onPreviewMaintenanceSql();
        setStatusMessage(trText(QStringLiteral("写操作仅生成预览，请核对后在查询窗口执行")), QStringLiteral("warning"));
        return;
    }
    runGuarded([this, action] {
        const QString sql = buildLegacyCnDbaMaintenanceSql(profile_.driver, action, backupObjectInput_->text());
        runFetchSql(trText(QStringLiteral("正在查询日志状态")), QStringLiteral("Log Status"), sql, 200,
                    [this](const QueryResult &res) {
                        const auto rows = parseLegacyCnDbaTopology(res, trText(QStringLiteral("日志")));
                        maintResultTable_->setRowCount(int(rows.size()));
                        for (int r = 0; r < int(rows.size()); ++r)
                            setRowValues(maintResultTable_, r, QStringList{rows.at(r).name, rows.at(r).status, rows.at(r).detail});
                        setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                        setStatusMessage(trText(QStringLiteral("已加载 %1 条日志状态记录")).arg(int(rows.size())));
                    });
    }, [this](const QString &err) { setStatusMessage(err, QStringLiteral("danger")); });
}

// ---------------------------------------------------------------------------
// Table Populators
// ---------------------------------------------------------------------------

void LegacyCnToolsDialog::populateInstanceTable(const QVector<LegacyCnDbaInstanceInfo> &rows) {
    instanceTable_->setRowCount(int(rows.size()));
    for (int r = 0; r < int(rows.size()); ++r) {
        const auto &i = rows.at(r);
        setRowValues(instanceTable_, r, QStringList{i.name, i.host, i.status, i.version, i.role, i.extra});
    }
}

void LegacyCnToolsDialog::populateTopologyTable(const QVector<LegacyCnDbaTopologyEntry> &rows) {
    topologyTable_->setRowCount(int(rows.size()));
    for (int r = 0; r < int(rows.size()); ++r) {
        const auto &e = rows.at(r);
        setRowValues(topologyTable_, r, QStringList{e.category, e.name, e.status, e.detail});
    }
}

void LegacyCnToolsDialog::populateStorageTable(const QVector<LegacyCnDbaStorageUsageEntry> &rows) {
    storageTable_->setRowCount(int(rows.size()));
    for (int r = 0; r < int(rows.size()); ++r) {
        const auto &e = rows.at(r);
        const QString pct = e.totalUnits > 0 ? QString::number(e.usagePct, 'f', 1) + QLatin1Char('%') : QStringLiteral("-");
        setRowValues(storageTable_, r, QStringList{
            e.name, e.kind, e.totalUnits > 0 ? QString::number(e.totalUnits) : QStringLiteral("-"),
            e.freeUnits > 0 ? QString::number(e.freeUnits) : QStringLiteral("-"), pct, e.status, e.extra
        });
    }
}

void LegacyCnToolsDialog::populatePartitionsTable(const QVector<LegacyCnDbaPartitionEntry> &rows) {
    partitionsTable_->setRowCount(int(rows.size()));
    for (int r = 0; r < int(rows.size()); ++r) {
        const auto &p = rows.at(r);
        setRowValues(partitionsTable_, r, QStringList{p.name, p.detail});
    }
}

void LegacyCnToolsDialog::populateCompactionsTable(const QVector<LegacyCnDbaCompactionEntry> &rows) {
    compactionsTable_->setRowCount(int(rows.size()));
    for (int r = 0; r < int(rows.size()); ++r) {
        const auto &c = rows.at(r);
        setRowValues(compactionsTable_, r, QStringList{
            c.compactionId, c.database, c.table, c.partition, c.type, c.state, c.worker, c.startTime, c.duration
        });
    }
}

void LegacyCnToolsDialog::populateSessionsTable(const QVector<LegacyCnDbaSessionEntry> &rows) {
    sessionsTable_->setRowCount(int(rows.size()));
    for (int r = 0; r < int(rows.size()); ++r) {
        const auto &s = rows.at(r);
        setRowValues(sessionsTable_, r, QStringList{
            s.sid, s.serialOrPid, s.user, s.host, s.state, s.database, s.waitEvent, s.sqlText
        });
    }
}

void LegacyCnToolsDialog::populateLocksTable(const QVector<LegacyCnDbaLockEntry> &rows) {
    locksTable_->setRowCount(int(rows.size()));
    for (int r = 0; r < int(rows.size()); ++r) {
        const auto &l = rows.at(r);
        setRowValues(locksTable_, r, QStringList{
            l.sessionId, l.lockType, l.lockMode, l.objectName, l.status, l.blocker, l.waitInfo
        });
    }
}

} // namespace quesail::ui
