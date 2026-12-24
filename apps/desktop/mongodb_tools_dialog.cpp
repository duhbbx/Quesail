// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "mongodb_tools_dialog.hpp"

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

PushButton *makeBtn(const QString &text, QWidget *parent, const QString &objName = {}, bool primary = false) {
    auto *btn = new PushButton(text, parent);
    if (!objName.isEmpty())
        btn->setObjectName(objName);
    if (primary)
        btn->setProperty("primary", true);
    return btn;
}

NumberInput *makeSpin(int minVal, int maxVal, int val, QWidget *parent, const QString &suffix = {}, const QString &objName = {}) {
    auto *spin = new NumberInput(parent);
    if (!objName.isEmpty())
        spin->setObjectName(objName);
    spin->setRange(minVal, maxVal);
    spin->setValue(val);
    if (!suffix.isEmpty())
        spin->setSuffix(suffix);
    return spin;
}

TextInput *makeField(const QString &placeholder, QWidget *parent, const QString &text = {}, const QString &objName = {}) {
    auto *edit = new TextInput(parent);
    if (!objName.isEmpty())
        edit->setObjectName(objName);
    if (!placeholder.isEmpty())
        edit->setPlaceholderText(placeholder);
    if (!text.isEmpty())
        edit->setText(text);
    return edit;
}

void setRowValues(QTableWidget *table, int row, const QStringList &values, const QVector<Qt::Alignment> &aligns = {}) {
    for (int c = 0; c < int(values.size()); ++c) {
        auto *item = new QTableWidgetItem(values.at(c));
        item->setTextAlignment(c < int(aligns.size()) ? aligns.at(c) : (Qt::AlignLeft | Qt::AlignVCenter));
        table->setItem(row, c, item);
    }
}

QString connectionSubtitle(const ConnectionProfile &profile) {
    const QString host = profile.host.trimmed().isEmpty() ? QStringLiteral("127.0.0.1") : profile.host.trimmed();
    const QString db = profile.database.trimmed().isEmpty() ? QStringLiteral("admin") : profile.database.trimmed();
    const QString name = profile.name.trimmed().isEmpty() ? host : profile.name.trimmed();
    const QString user = profile.user.trimmed().isEmpty() ? trText(QStringLiteral("匿名")) : profile.user.trimmed();
    return QStringLiteral("%1  ·  %2:%3  ·  %4  ·  %5").arg(name, host).arg(profile.port).arg(db, user);
}

QString formatErrorSummary(const QueryResult &res) {
    if (res.cancelled)
        return trText(QStringLiteral("操作已取消"));
    if (!res.error.isEmpty())
        return trText(QStringLiteral("执行失败：%1")).arg(res.error);
    return trText(QStringLiteral("执行成功（返回文档数：%1，耗时：%2 ms）"))
        .arg(int(res.rows.size())).arg(res.elapsedMs);
}

QString yn(bool v) {
    return v ? trText(QStringLiteral("是")) : trText(QStringLiteral("否"));
}

} // namespace

MongoDbToolsDialog::MongoDbToolsDialog(const ConnectionProfile &profile, QWidget *parent)
    : Dialog(parent), profile_(profile) {
    setAttribute(Qt::WA_DeleteOnClose, true);
    setObjectName(QStringLiteral("mongoDbaDialog"));
    setWindowTitle(trText(QStringLiteral("MongoDB DBA 工具箱")));
    resize(1020, 700);
    setMinimumSize(860, 580);
    buildUi();
    applyTheme(this);
    bindThemeRefresh(this, [this] { refreshThemeStyles(); });
    refreshThemeStyles();
    setStatusMessage(trText(QStringLiteral("就绪")));
}

MongoDbToolsDialog::~MongoDbToolsDialog() {
    if (activeCancel_)
        activeCancel_->store(true);
}

void MongoDbToolsDialog::buildUi() {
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
    sidebar_->setObjectName(QStringLiteral("mongoDbaSidebar"));
    sidebar_->setFixedWidth(188);
    sidebar_->addItems(QStringList{
        trText(QStringLiteral("慢日志 Profiler 与操作")),
        trText(QStringLiteral("副本集与 Oplog 延迟")),
        trText(QStringLiteral("分片与 Chunk 均衡")),
        trText(QStringLiteral("索引命中与脱敏备份向导"))
    });
    topLayout->addWidget(sidebar_);

    pages_ = new QStackedWidget(topPane);
    pages_->setObjectName(QStringLiteral("mongoDbaPages"));
    pages_->addWidget(buildProfilerPage());
    pages_->addWidget(buildReplicaSetPage());
    pages_->addWidget(buildShardingPage());
    pages_->addWidget(buildIndexAndBackupPage());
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

QFrame *MongoDbToolsDialog::makeCard(QWidget *parent) {
    auto *card = new QFrame(parent);
    styleCardPanel(card);
    cards_.append(card);
    return card;
}

QWidget *MongoDbToolsDialog::wrapInScrollPage(QWidget *content) {
    auto *scroll = new QScrollArea(pages_);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    scroll->setWidget(content);
    return scroll;
}

QTableWidget *MongoDbToolsDialog::makeStyledTable(const QStringList &headers, const QVector<int> &widths,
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

QWidget *MongoDbToolsDialog::buildHeaderCard() {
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
    auto *title = new QLabel(trText(QStringLiteral("MongoDB DBA 工具箱")), card);
    applyRelativeFont(title, 3, true);
    textCol->addWidget(title);
    auto *subtitle = new QLabel(connectionSubtitle(profile_), card);
    subtitle->setProperty("i18nSkip", true);
    subtitle->setProperty("muted", true);
    textCol->addWidget(subtitle);
    layout->addLayout(textCol, 1);

    const QString engineText = (profile_.driver == DatabaseKind::DocumentDb)
        ? QStringLiteral("Amazon DocumentDB") : QStringLiteral("MongoDB");
    engineBadge_ = makeBadgeLabel(engineText, QStringLiteral("info"), card);
    engineBadge_->setObjectName(QStringLiteral("mongoDbaEngineBadge"));
    engineBadge_->setProperty("i18nSkip", true);
    statusBadge_ = makeBadgeLabel(trText(QStringLiteral("就绪")), QStringLiteral("default"), card);
    statusBadge_->setObjectName(QStringLiteral("mongoDbaStatusBadge"));
    refreshStatusBtn_ = makeBtn(trText(QStringLiteral("刷新状态")), card, QStringLiteral("mongoDbaRefreshStatusBtn"));
    connect(refreshStatusBtn_, &PushButton::clicked, this, [this] { onRefreshStatus(); });
    layout->addWidget(engineBadge_);
    layout->addWidget(statusBadge_);
    layout->addWidget(refreshStatusBtn_);
    return card;
}

QWidget *MongoDbToolsDialog::buildProfilerPage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(0, 0, 4, 0);
    pageLayout->setSpacing(12);

    auto *profCard = makeCard(container);
    auto *pLayout = makeCardLayout(profCard, trText(QStringLiteral("Profiler 慢日志配置")));
    auto *pRow1 = new QHBoxLayout();
    pRow1->setSpacing(8);
    profilerDbInput_ = makeField(trText(QStringLiteral("目标数据库（留空使用当前库）")), profCard, profile_.database, QStringLiteral("mongoDbaProfilerDbInput"));
    profilerLevelSelect_ = new Select(profCard);
    profilerLevelSelect_->setObjectName(QStringLiteral("mongoDbaProfilerLevelSelect"));
    profilerLevelSelect_->addItem(trText(QStringLiteral("0 - 关闭")), 0);
    profilerLevelSelect_->addItem(trText(QStringLiteral("1 - 仅慢操作")), 1);
    profilerLevelSelect_->addItem(trText(QStringLiteral("2 - 全部操作")), 2);
    profilerLevelSelect_->setCurrentIndex(1);
    profilerSlowMsSpin_ = makeSpin(0, 3600000, 100, profCard, QStringLiteral(" ms"), QStringLiteral("mongoDbaProfilerSlowMsSpin"));
    profilerSampleRateSpin_ = new DecimalInput(profCard);
    profilerSampleRateSpin_->setObjectName(QStringLiteral("mongoDbaProfilerSampleRateSpin"));
    profilerSampleRateSpin_->setRange(0.0, 1.0);
    profilerSampleRateSpin_->setSingleStep(0.1);
    profilerSampleRateSpin_->setDecimals(2);
    profilerSampleRateSpin_->setValue(1.0);
    pRow1->addWidget(new QLabel(trText(QStringLiteral("数据库")), profCard));
    pRow1->addWidget(profilerDbInput_, 1);
    pRow1->addWidget(new QLabel(trText(QStringLiteral("级别")), profCard));
    pRow1->addWidget(profilerLevelSelect_);
    pRow1->addWidget(new QLabel(QStringLiteral("slowms"), profCard));
    pRow1->addWidget(profilerSlowMsSpin_);
    pRow1->addWidget(new QLabel(trText(QStringLiteral("采样率")), profCard));
    pRow1->addWidget(profilerSampleRateSpin_);
    pLayout->addLayout(pRow1);

    auto *pRow2 = new QHBoxLayout();
    pRow2->setSpacing(8);
    profilerSummaryLabel_ = new QLabel(trText(QStringLiteral("尚未读取当前 Profiler 状态")), profCard);
    profilerSummaryLabel_->setObjectName(QStringLiteral("mongoDbaProfilerSummaryLabel"));
    profilerSummaryLabel_->setProperty("muted", true);
    auto *prevProfBtn = makeBtn(trText(QStringLiteral("预览状态命令")), profCard, QStringLiteral("mongoDbaPreviewProfilerBtn"));
    profilerLoadBtn_ = makeBtn(trText(QStringLiteral("读取状态")), profCard);
    auto *prevSetBtn = makeBtn(trText(QStringLiteral("预览设置命令")), profCard, QStringLiteral("mongoDbaPreviewSetProfilerBtn"));
    profilerApplyBtn_ = makeBtn(trText(QStringLiteral("应用配置")), profCard, {}, true);
    connect(prevProfBtn, &PushButton::clicked, this, [this] { previewProfilerStatusCommand(); });
    connect(profilerLoadBtn_, &PushButton::clicked, this, [this] { onLoadProfilerStatus(); });
    connect(prevSetBtn, &PushButton::clicked, this, [this] { previewSetProfilerCommand(); });
    connect(profilerApplyBtn_, &PushButton::clicked, this, [this] { onApplyProfiler(); });
    pRow2->addWidget(profilerSummaryLabel_, 1);
    pRow2->addWidget(prevProfBtn);
    pRow2->addWidget(profilerLoadBtn_);
    pRow2->addWidget(prevSetBtn);
    pRow2->addWidget(profilerApplyBtn_);
    pLayout->addLayout(pRow2);
    pageLayout->addWidget(profCard);

    auto *slowCard = makeCard(container);
    auto *sLayout = makeCardLayout(slowCard, trText(QStringLiteral("慢操作记录 (system.profile)")));
    auto *sBar = new QHBoxLayout();
    sBar->setSpacing(8);
    slowMinMsSpin_ = makeSpin(0, 3600000, 100, slowCard, QStringLiteral(" ms"));
    slowLimitSpin_ = makeSpin(1, 500, 50, slowCard);
    auto *prevSlowBtn = makeBtn(trText(QStringLiteral("预览命令")), slowCard, QStringLiteral("mongoDbaPreviewSlowOpsBtn"));
    slowOpsLoadBtn_ = makeBtn(trText(QStringLiteral("查询慢操作")), slowCard, {}, true);
    connect(prevSlowBtn, &PushButton::clicked, this, [this] { previewSlowOpsCommand(); });
    connect(slowOpsLoadBtn_, &PushButton::clicked, this, [this] { onLoadSlowOps(); });
    sBar->addWidget(new QLabel(trText(QStringLiteral("最小耗时")), slowCard));
    sBar->addWidget(slowMinMsSpin_);
    sBar->addWidget(new QLabel(trText(QStringLiteral("数量上限")), slowCard));
    sBar->addWidget(slowLimitSpin_);
    sBar->addStretch(1);
    sBar->addWidget(prevSlowBtn);
    sBar->addWidget(slowOpsLoadBtn_);
    sLayout->addLayout(sBar);
    slowOpsTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("时间")), trText(QStringLiteral("操作")), trText(QStringLiteral("命名空间")),
                    trText(QStringLiteral("耗时(ms)")), trText(QStringLiteral("扫描文档")), trText(QStringLiteral("扫描索引")),
                    trText(QStringLiteral("返回行数")), trText(QStringLiteral("执行计划")), trText(QStringLiteral("命令摘要"))},
        QVector<int>{145, 70, 140, 78, 78, 78, 78, 120, 200}, QStringLiteral("mongoDbaSlowOpsTable"), slowCard);
    slowOpsTable_->setMinimumHeight(160);
    sLayout->addWidget(slowOpsTable_);
    pageLayout->addWidget(slowCard);

    auto *opCard = makeCard(container);
    auto *oLayout = makeCardLayout(opCard, trText(QStringLiteral("活跃操作与终止 (currentOp / killOp)")));
    auto *oBar = new QHBoxLayout();
    oBar->setSpacing(8);
    currentOpActiveCheck_ = new CheckBox(trText(QStringLiteral("仅活跃操作")), opCard);
    currentOpActiveCheck_->setChecked(true);
    currentOpMinSecsSpin_ = makeSpin(0, 86400, 0, opCard, QStringLiteral(" s"));
    auto *prevOpBtn = makeBtn(trText(QStringLiteral("预览命令")), opCard, QStringLiteral("mongoDbaPreviewCurrentOpBtn"));
    currentOpsLoadBtn_ = makeBtn(trText(QStringLiteral("刷新 currentOp")), opCard);
    connect(prevOpBtn, &PushButton::clicked, this, [this] { previewCurrentOpCommand(); });
    connect(currentOpsLoadBtn_, &PushButton::clicked, this, [this] { onLoadCurrentOps(); });
    oBar->addWidget(currentOpActiveCheck_);
    oBar->addWidget(new QLabel(trText(QStringLiteral("最小时长")), opCard));
    oBar->addWidget(currentOpMinSecsSpin_);
    oBar->addStretch(1);
    oBar->addWidget(prevOpBtn);
    oBar->addWidget(currentOpsLoadBtn_);
    oLayout->addLayout(oBar);
    currentOpsTable_ = makeStyledTable(
        QStringList{QStringLiteral("opid"), trText(QStringLiteral("状态")), trText(QStringLiteral("耗时(s)")),
                    trText(QStringLiteral("操作")), trText(QStringLiteral("命名空间")), trText(QStringLiteral("客户端")),
                    trText(QStringLiteral("等锁")), trText(QStringLiteral("命令摘要"))},
        QVector<int>{88, 66, 72, 72, 140, 128, 56, 200}, QStringLiteral("mongoDbaCurrentOpsTable"), opCard);
    currentOpsTable_->setMinimumHeight(150);
    connect(currentOpsTable_, &QTableWidget::cellClicked, this, [this](int row, int) {
        if (row >= 0 && row < int(currentOpEntries_.size()) && killOpIdInput_)
            killOpIdInput_->setText(QString::number(currentOpEntries_.at(row).opId));
    });
    oLayout->addWidget(currentOpsTable_);

    auto *killRow = new QHBoxLayout();
    killRow->setSpacing(8);
    killOpIdInput_ = makeField(trText(QStringLiteral("输入正整数 opid")), opCard, {}, QStringLiteral("mongoDbaKillOpIdInput"));
    auto *prevKillBtn = makeBtn(trText(QStringLiteral("预览 killOp")), opCard, QStringLiteral("mongoDbaPreviewKillOpBtn"));
    killOpExecBtn_ = makeBtn(trText(QStringLiteral("终止操作")), opCard);
    connect(prevKillBtn, &PushButton::clicked, this, [this] { previewKillOpCommand(); });
    connect(killOpExecBtn_, &PushButton::clicked, this, [this] { onExecuteKillOp(); });
    killRow->addWidget(new QLabel(QStringLiteral("opid"), opCard));
    killRow->addWidget(killOpIdInput_, 1);
    killRow->addWidget(prevKillBtn);
    killRow->addWidget(killOpExecBtn_);
    oLayout->addLayout(killRow);
    pageLayout->addWidget(opCard);
    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *MongoDbToolsDialog::buildReplicaSetPage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(0, 0, 4, 0);
    pageLayout->setSpacing(12);

    auto *rsCard = makeCard(container);
    auto *rsLayout = makeCardLayout(rsCard);
    auto *rsHeader = new QHBoxLayout();
    auto *prevRsBtn = makeBtn(trText(QStringLiteral("预览命令")), rsCard, QStringLiteral("mongoDbaPreviewReplSetBtn"));
    replSetLoadBtn_ = makeBtn(trText(QStringLiteral("刷新副本集")), rsCard, {}, true);
    connect(prevRsBtn, &PushButton::clicked, this, [this] { previewReplSetStatusCommand(); });
    connect(replSetLoadBtn_, &PushButton::clicked, this, [this] { onLoadReplSetStatus(); });
    rsHeader->addWidget(makeSectionTitle(trText(QStringLiteral("副本集成员状态 (replSetGetStatus)")), rsCard));
    rsHeader->addStretch(1);
    rsHeader->addWidget(prevRsBtn);
    rsHeader->addWidget(replSetLoadBtn_);
    rsLayout->addLayout(rsHeader);

    replSetSummaryLabel_ = new QLabel(trText(QStringLiteral("尚未获取副本集状态")), rsCard);
    replSetSummaryLabel_->setObjectName(QStringLiteral("mongoDbaReplSetSummaryLabel"));
    replSetSummaryLabel_->setProperty("i18nSkip", true);
    replSetSummaryLabel_->setProperty("muted", true);
    rsLayout->addWidget(replSetSummaryLabel_);
    replMembersTable_ = makeStyledTable(
        QStringList{QStringLiteral("ID"), trText(QStringLiteral("节点地址")), trText(QStringLiteral("健康")),
                    trText(QStringLiteral("角色状态")), trText(QStringLiteral("Optime 时间")),
                    trText(QStringLiteral("延迟(秒)")), QStringLiteral("Ping(ms)"), trText(QStringLiteral("同步源"))},
        QVector<int>{44, 175, 58, 108, 165, 80, 74, 140}, QStringLiteral("mongoDbaReplMembersTable"), rsCard);
    replMembersTable_->setMinimumHeight(180);
    rsLayout->addWidget(replMembersTable_);
    pageLayout->addWidget(rsCard);

    auto *opCard = makeCard(container);
    auto *oLayout = makeCardLayout(opCard);
    auto *oHeader = new QHBoxLayout();
    auto *prevOplogBtn = makeBtn(trText(QStringLiteral("预览命令")), opCard, QStringLiteral("mongoDbaPreviewOplogBtn"));
    oplogLoadBtn_ = makeBtn(trText(QStringLiteral("采集窗口")), opCard, {}, true);
    connect(prevOplogBtn, &PushButton::clicked, this, [this] { previewOplogBoundsCommand(); });
    connect(oplogLoadBtn_, &PushButton::clicked, this, [this] { onLoadOplogWindow(); });
    oHeader->addWidget(makeSectionTitle(trText(QStringLiteral("Oplog 窗口与容量计算 (local.oplog.rs)")), opCard));
    oHeader->addStretch(1);
    oHeader->addWidget(prevOplogBtn);
    oHeader->addWidget(oplogLoadBtn_);
    oLayout->addLayout(oHeader);

    oplogSummaryLabel_ = new QLabel(trText(QStringLiteral("可点击采集窗口从主节点读取，或在下方输入时间戳手动核算")), opCard);
    oplogSummaryLabel_->setObjectName(QStringLiteral("mongoDbaOplogSummaryLabel"));
    oplogSummaryLabel_->setProperty("i18nSkip", true);
    oplogSummaryLabel_->setWordWrap(true);
    oLayout->addWidget(oplogSummaryLabel_);

    auto *calcForm = new QGridLayout();
    calcForm->setSpacing(8);
    oplogFirstEpochInput_ = makeField(trText(QStringLiteral("例如 1700000000")), opCard);
    oplogLastEpochInput_ = makeField(trText(QStringLiteral("例如 1700086400")), opCard);
    oplogSizeMbInput_ = makeField(QStringLiteral("MB"), opCard);
    oplogMaxMbInput_ = makeField(QStringLiteral("MB"), opCard);
    auto *calcBtn = makeBtn(trText(QStringLiteral("计算窗口")), opCard);
    connect(calcBtn, &PushButton::clicked, this, [this] { onCalculateManualOplogWindow(); });
    calcForm->addWidget(new QLabel(trText(QStringLiteral("最早 Epoch 秒")), opCard), 0, 0);
    calcForm->addWidget(oplogFirstEpochInput_, 0, 1);
    calcForm->addWidget(new QLabel(trText(QStringLiteral("最新 Epoch 秒")), opCard), 0, 2);
    calcForm->addWidget(oplogLastEpochInput_, 0, 3);
    calcForm->addWidget(new QLabel(trText(QStringLiteral("已用大小(MB)")), opCard), 1, 0);
    calcForm->addWidget(oplogSizeMbInput_, 1, 1);
    calcForm->addWidget(new QLabel(trText(QStringLiteral("最大容量(MB)")), opCard), 1, 2);
    calcForm->addWidget(oplogMaxMbInput_, 1, 3);
    calcForm->addWidget(calcBtn, 1, 4);
    oLayout->addLayout(calcForm);
    pageLayout->addWidget(opCard);
    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *MongoDbToolsDialog::buildShardingPage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(0, 0, 4, 0);
    pageLayout->setSpacing(12);

    auto *shardCard = makeCard(container);
    auto *sLayout = makeCardLayout(shardCard);
    auto *sHeader = new QHBoxLayout();
    auto *prevShardsBtn = makeBtn(trText(QStringLiteral("预览命令")), shardCard, QStringLiteral("mongoDbaPreviewShardsBtn"));
    shardsLoadBtn_ = makeBtn(trText(QStringLiteral("刷新分片")), shardCard, {}, true);
    connect(prevShardsBtn, &PushButton::clicked, this, [this] { previewListShardsCommand(); });
    connect(shardsLoadBtn_, &PushButton::clicked, this, [this] { onLoadShards(); });
    sHeader->addWidget(makeSectionTitle(trText(QStringLiteral("分片列表 (listShards)")), shardCard));
    sHeader->addStretch(1);
    sHeader->addWidget(prevShardsBtn);
    sHeader->addWidget(shardsLoadBtn_);
    sLayout->addLayout(sHeader);
    shardsTable_ = makeStyledTable(
        QStringList{QStringLiteral("Shard ID"), trText(QStringLiteral("主机地址")),
                    trText(QStringLiteral("状态")), trText(QStringLiteral("排空中")), trText(QStringLiteral("标签"))},
        QVector<int>{120, 260, 68, 74, 160}, QStringLiteral("mongoDbaShardsTable"), shardCard);
    shardsTable_->setMinimumHeight(140);
    sLayout->addWidget(shardsTable_);
    pageLayout->addWidget(shardCard);

    auto *balCard = makeCard(container);
    auto *bLayout = makeCardLayout(balCard, trText(QStringLiteral("均衡器状态与控制 (balancerStatus)")));
    auto *bRow = new QHBoxLayout();
    bRow->setSpacing(8);
    balancerSummaryLabel_ = new QLabel(trText(QStringLiteral("尚未获取均衡器状态")), balCard);
    balancerSummaryLabel_->setObjectName(QStringLiteral("mongoDbaBalancerSummaryLabel"));
    balancerSummaryLabel_->setProperty("i18nSkip", true);
    balancerSummaryLabel_->setProperty("muted", true);
    balancerMaxMsSpin_ = makeSpin(1000, 600000, 60000, balCard, QStringLiteral(" ms"));
    auto *prevBalBtn = makeBtn(trText(QStringLiteral("预览命令")), balCard, QStringLiteral("mongoDbaPreviewBalancerBtn"));
    balancerLoadBtn_ = makeBtn(trText(QStringLiteral("读取状态")), balCard);
    balancerStartBtn_ = makeBtn(trText(QStringLiteral("启动均衡器")), balCard, {}, true);
    balancerStopBtn_ = makeBtn(trText(QStringLiteral("停止均衡器")), balCard);
    connect(prevBalBtn, &PushButton::clicked, this, [this] { previewBalancerStatusCommand(); });
    connect(balancerLoadBtn_, &PushButton::clicked, this, [this] { onLoadBalancerStatus(); });
    connect(balancerStartBtn_, &PushButton::clicked, this, [this] { onStartBalancer(); });
    connect(balancerStopBtn_, &PushButton::clicked, this, [this] { onStopBalancer(); });
    bRow->addWidget(balancerSummaryLabel_, 1);
    bRow->addWidget(new QLabel(QStringLiteral("maxTimeMS"), balCard));
    bRow->addWidget(balancerMaxMsSpin_);
    bRow->addWidget(prevBalBtn);
    bRow->addWidget(balancerLoadBtn_);
    bRow->addWidget(balancerStartBtn_);
    bRow->addWidget(balancerStopBtn_);
    bLayout->addLayout(bRow);
    pageLayout->addWidget(balCard);

    auto *chunkCard = makeCard(container);
    auto *cLayout = makeCardLayout(chunkCard, trText(QStringLiteral("Chunk 分片分布 (config.chunks)")));
    auto *cBar = new QHBoxLayout();
    cBar->setSpacing(8);
    chunkNsInput_ = makeField(trText(QStringLiteral("命名空间过滤，例如 shop.orders")), chunkCard);
    chunkLimitSpin_ = makeSpin(1, 500, 200, chunkCard);
    auto *prevChunksBtn = makeBtn(trText(QStringLiteral("预览命令")), chunkCard, QStringLiteral("mongoDbaPreviewChunksBtn"));
    chunksLoadBtn_ = makeBtn(trText(QStringLiteral("分析分布")), chunkCard, {}, true);
    connect(prevChunksBtn, &PushButton::clicked, this, [this] { previewChunkDistributionCommand(); });
    connect(chunksLoadBtn_, &PushButton::clicked, this, [this] { onLoadChunkDistribution(); });
    cBar->addWidget(new QLabel(trText(QStringLiteral("命名空间")), chunkCard));
    cBar->addWidget(chunkNsInput_, 1);
    cBar->addWidget(new QLabel(trText(QStringLiteral("上限")), chunkCard));
    cBar->addWidget(chunkLimitSpin_);
    cBar->addWidget(prevChunksBtn);
    cBar->addWidget(chunksLoadBtn_);
    cLayout->addLayout(cBar);
    chunksTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("命名空间")), QStringLiteral("Shard"),
                    trText(QStringLiteral("Chunk 数量")), trText(QStringLiteral("占比"))},
        QVector<int>{240, 160, 110, 100}, QStringLiteral("mongoDbaChunksTable"), chunkCard);
    chunksTable_->setMinimumHeight(160);
    cLayout->addWidget(chunksTable_);
    pageLayout->addWidget(chunkCard);
    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *MongoDbToolsDialog::buildIndexAndBackupPage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(0, 0, 4, 0);
    pageLayout->setSpacing(12);

    auto *idxCard = makeCard(container);
    auto *iLayout = makeCardLayout(idxCard, trText(QStringLiteral("索引命中与集合统计 ($indexStats / collStats)")));
    auto *iBar = new QHBoxLayout();
    iBar->setSpacing(8);
    statsDbInput_ = makeField(trText(QStringLiteral("数据库")), idxCard, profile_.database, QStringLiteral("mongoDbaStatsDbInput"));
    statsCollInput_ = makeField(trText(QStringLiteral("集合名，例如 orders")), idxCard, {}, QStringLiteral("mongoDbaStatsCollInput"));
    auto *prevIdxBtn = makeBtn(trText(QStringLiteral("预览索引统计")), idxCard, QStringLiteral("mongoDbaPreviewIndexStatsBtn"));
    indexStatsLoadBtn_ = makeBtn(trText(QStringLiteral("读取索引命中")), idxCard, {}, true);
    auto *prevCollBtn = makeBtn(trText(QStringLiteral("预览 collStats")), idxCard, QStringLiteral("mongoDbaPreviewCollStatsBtn"));
    collStatsLoadBtn_ = makeBtn(trText(QStringLiteral("读取集合统计")), idxCard);
    connect(prevIdxBtn, &PushButton::clicked, this, [this] { previewIndexStatsCommand(); });
    connect(indexStatsLoadBtn_, &PushButton::clicked, this, [this] { onLoadIndexStats(); });
    connect(prevCollBtn, &PushButton::clicked, this, [this] { previewCollStatsCommand(); });
    connect(collStatsLoadBtn_, &PushButton::clicked, this, [this] { onLoadCollStats(); });
    iBar->addWidget(new QLabel(trText(QStringLiteral("库名")), idxCard));
    iBar->addWidget(statsDbInput_, 1);
    iBar->addWidget(new QLabel(trText(QStringLiteral("集合")), idxCard));
    iBar->addWidget(statsCollInput_, 1);
    iBar->addWidget(prevIdxBtn);
    iBar->addWidget(indexStatsLoadBtn_);
    iBar->addWidget(prevCollBtn);
    iBar->addWidget(collStatsLoadBtn_);
    iLayout->addLayout(iBar);
    collStatsSummaryLabel_ = new QLabel(trText(QStringLiteral("尚未加载 collStats 集合统计")), idxCard);
    collStatsSummaryLabel_->setObjectName(QStringLiteral("mongoDbaCollStatsSummaryLabel"));
    collStatsSummaryLabel_->setProperty("i18nSkip", true);
    collStatsSummaryLabel_->setProperty("muted", true);
    iLayout->addWidget(collStatsSummaryLabel_);
    indexStatsTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("索引名称")), trText(QStringLiteral("键定义")), trText(QStringLiteral("命中次数")),
                    trText(QStringLiteral("统计起始")), trText(QStringLiteral("节点")), trText(QStringLiteral("状态建议"))},
        QVector<int>{150, 190, 88, 150, 140, 110}, QStringLiteral("mongoDbaIndexStatsTable"), idxCard);
    indexStatsTable_->setMinimumHeight(150);
    iLayout->addWidget(indexStatsTable_);
    pageLayout->addWidget(idxCard);

    auto *bakCard = makeCard(container);
    auto *bLayout = makeCardLayout(bakCard, trText(QStringLiteral("脱敏备份与恢复 CLI 向导 (mongodump / mongorestore)")));
    auto *form = new QFormLayout();
    form->setSpacing(8);
    auto *hostRow = new QHBoxLayout();
    hostRow->setSpacing(8);
    backupHostInput_ = makeField({}, bakCard, profile_.host.trimmed().isEmpty() ? QStringLiteral("127.0.0.1") : profile_.host.trimmed());
    backupPortSpin_ = makeSpin(1, 65535, profile_.port > 0 ? profile_.port : 27017, bakCard);
    backupUserInput_ = makeField(trText(QStringLiteral("留空表示无认证")), bakCard, profile_.user.trimmed());
    backupAuthDbInput_ = makeField({}, bakCard, profile_.mongoAuthDatabase.trimmed().isEmpty() ? QStringLiteral("admin") : profile_.mongoAuthDatabase.trimmed());
    hostRow->addWidget(backupHostInput_, 2);
    hostRow->addWidget(new QLabel(trText(QStringLiteral("端口")), bakCard));
    hostRow->addWidget(backupPortSpin_);
    hostRow->addWidget(new QLabel(trText(QStringLiteral("用户")), bakCard));
    hostRow->addWidget(backupUserInput_, 1);
    hostRow->addWidget(new QLabel(trText(QStringLiteral("认证库")), bakCard));
    hostRow->addWidget(backupAuthDbInput_, 1);
    form->addRow(trText(QStringLiteral("连接目标")), hostRow);

    auto *nsRow = new QHBoxLayout();
    nsRow->setSpacing(8);
    backupDbInput_ = makeField(trText(QStringLiteral("留空表示全库")), bakCard, profile_.database, QStringLiteral("mongoDbaBackupDbInput"));
    backupCollInput_ = makeField(trText(QStringLiteral("可选集合名")), bakCard, {}, QStringLiteral("mongoDbaBackupCollInput"));
    backupNsIncludeInput_ = makeField(trText(QStringLiteral("仅恢复使用，如 shop.*")), bakCard);
    nsRow->addWidget(backupDbInput_, 1);
    nsRow->addWidget(new QLabel(trText(QStringLiteral("集合")), bakCard));
    nsRow->addWidget(backupCollInput_, 1);
    nsRow->addWidget(new QLabel(QStringLiteral("nsInclude"), bakCard));
    nsRow->addWidget(backupNsIncludeInput_, 1);
    form->addRow(trText(QStringLiteral("库与集合")), nsRow);

    auto *pathRow = new QHBoxLayout();
    pathRow->setSpacing(8);
    backupPathInput_ = makeField({}, bakCard, QStringLiteral("./mongo_backup"), QStringLiteral("mongoDbaBackupPathInput"));
    backupParallelSpin_ = makeSpin(1, 64, 4, bakCard, {}, QStringLiteral("mongoDbaBackupParallelSpin"));
    pathRow->addWidget(backupPathInput_, 1);
    pathRow->addWidget(new QLabel(trText(QStringLiteral("并行集合数")), bakCard));
    pathRow->addWidget(backupParallelSpin_);
    form->addRow(trText(QStringLiteral("输出/输入路径")), pathRow);

    auto *optRow = new QHBoxLayout();
    optRow->setSpacing(14);
    backupGzipCheck_ = new CheckBox(QStringLiteral("--gzip"), bakCard);
    backupGzipCheck_->setChecked(true);
    backupOplogCheck_ = new CheckBox(QStringLiteral("--oplog / --oplogReplay"), bakCard);
    backupArchiveCheck_ = new CheckBox(QStringLiteral("--archive"), bakCard);
    backupDropCheck_ = new CheckBox(trText(QStringLiteral("恢复前 --drop")), bakCard);
    backupTlsCheck_ = new CheckBox(QStringLiteral("--tls"), bakCard);
    backupTlsCheck_->setChecked(profile_.tls);
    optRow->addWidget(backupGzipCheck_);
    optRow->addWidget(backupOplogCheck_);
    optRow->addWidget(backupArchiveCheck_);
    optRow->addWidget(backupDropCheck_);
    optRow->addWidget(backupTlsCheck_);
    optRow->addStretch(1);
    form->addRow(trText(QStringLiteral("选项")), optRow);
    bLayout->addLayout(form);

    auto *tip = new QLabel(trText(QStringLiteral("安全提示：生成的命令行始终使用 --password='<PASSWORD>' 占位符，绝不包含明文密码。")), bakCard);
    tip->setProperty("muted", true);
    tip->setWordWrap(true);
    bLayout->addWidget(tip);

    auto *btnRow = new QHBoxLayout();
    btnRow->addStretch(1);
    auto *prevDumpBtn = makeBtn(trText(QStringLiteral("预览 mongodump")), bakCard, QStringLiteral("mongoDbaPreviewDumpCliBtn"), true);
    auto *prevRestoreBtn = makeBtn(trText(QStringLiteral("预览 mongorestore")), bakCard, QStringLiteral("mongoDbaPreviewRestoreCliBtn"));
    connect(prevDumpBtn, &PushButton::clicked, this, [this] { previewDumpCli(); });
    connect(prevRestoreBtn, &PushButton::clicked, this, [this] { previewRestoreCli(); });
    btnRow->addWidget(prevDumpBtn);
    btnRow->addWidget(prevRestoreBtn);
    bLayout->addLayout(btnRow);
    pageLayout->addWidget(bakCard);
    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *MongoDbToolsDialog::buildConsoleCard() {
    auto *card = makeCard(this);
    auto *layout = new QVBoxLayout(card);
    layout->setContentsMargins(14, 10, 14, 10);
    layout->setSpacing(6);
    auto *header = new QHBoxLayout();
    auto *title = new QLabel(trText(QStringLiteral("执行日志与命令预览")), card);
    applyRelativeFont(title, 0, true);
    auto *copyBtn = makeBtn(trText(QStringLiteral("复制")), card);
    auto *clearBtn = makeBtn(trText(QStringLiteral("清空")), card);
    connect(copyBtn, &PushButton::clicked, this, [this] {
        if (auto *cb = QApplication::clipboard())
            cb->setText(consoleOutput_->toPlainText());
        setStatusMessage(trText(QStringLiteral("已复制到剪贴板")));
    });
    connect(clearBtn, &PushButton::clicked, this, [this] { consoleOutput_->clear(); });
    header->addWidget(title);
    header->addStretch(1);
    header->addWidget(copyBtn);
    header->addWidget(clearBtn);
    layout->addLayout(header);

    consoleOutput_ = new MultiLineInput(card);
    consoleOutput_->setObjectName(QStringLiteral("mongoDbaConsole"));
    consoleOutput_->setReadOnly(true);
    consoleOutput_->setProperty("i18nSkip", true);
    consoleOutput_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    layout->addWidget(consoleOutput_, 1);
    return card;
}

QWidget *MongoDbToolsDialog::buildFooterBar() {
    auto *bar = new QWidget(this);
    auto *layout = new QHBoxLayout(bar);
    layout->setContentsMargins(2, 0, 2, 0);
    layout->setSpacing(8);
    footerStatus_ = new SingleLineStatusLabel(bar);
    footerStatus_->setObjectName(QStringLiteral("mongoDbaStatusLabel"));
    footerStatus_->setProperty("i18nSkip", true);
    cancelBtn_ = makeBtn(trText(QStringLiteral("取消任务")), bar);
    cancelBtn_->setEnabled(false);
    closeBtn_ = makeBtn(trText(QStringLiteral("关闭")), bar);
    connect(cancelBtn_, &PushButton::clicked, this, [this] { cancelActiveTask(); });
    connect(closeBtn_, &PushButton::clicked, this, &QDialog::close);
    layout->addWidget(footerStatus_, 1);
    layout->addWidget(cancelBtn_);
    layout->addWidget(closeBtn_);
    return bar;
}

void MongoDbToolsDialog::refreshThemeStyles() {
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

void MongoDbToolsDialog::switchToPage(int index) {
    if (sidebar_ && pages_ && index >= 0 && index < pages_->count()) {
        sidebar_->setCurrentRow(index);
        pages_->setCurrentIndex(index);
    }
}

int MongoDbToolsDialog::currentPageIndex() const { return pages_ ? pages_->currentIndex() : -1; }
QString MongoDbToolsDialog::consoleText() const { return consoleOutput_ ? consoleOutput_->toPlainText() : QString{}; }

void MongoDbToolsDialog::setProfilerFormValues(const QString &dbName, int level, int slowMs, double sampleRate) {
    if (profilerDbInput_)
        profilerDbInput_->setText(dbName);
    if (profilerLevelSelect_) {
        const int idx = profilerLevelSelect_->findData(level);
        if (idx >= 0)
            profilerLevelSelect_->setCurrentIndex(idx);
    }
    if (profilerSlowMsSpin_)
        profilerSlowMsSpin_->setValue(slowMs);
    if (profilerSampleRateSpin_)
        profilerSampleRateSpin_->setValue(sampleRate);
}

void MongoDbToolsDialog::setKillOpId(qint64 opId) {
    if (killOpIdInput_)
        killOpIdInput_->setText(QString::number(opId));
}

void MongoDbToolsDialog::setIndexStatsCollection(const QString &dbName, const QString &collection) {
    if (statsDbInput_)
        statsDbInput_->setText(dbName);
    if (statsCollInput_)
        statsCollInput_->setText(collection);
}

void MongoDbToolsDialog::setBackupFormValues(const QString &database, const QString &collection,
                                             const QString &targetPath, bool gzip, bool oplog, int parallel) {
    if (backupDbInput_)
        backupDbInput_->setText(database);
    if (backupCollInput_)
        backupCollInput_->setText(collection);
    if (backupPathInput_)
        backupPathInput_->setText(targetPath);
    if (backupGzipCheck_)
        backupGzipCheck_->setChecked(gzip);
    if (backupOplogCheck_)
        backupOplogCheck_->setChecked(oplog);
    if (backupParallelSpin_)
        backupParallelSpin_->setValue(parallel);
}

void MongoDbToolsDialog::appendConsole(const QString &text) {
    if (!consoleOutput_)
        return;
    if (!consoleOutput_->toPlainText().isEmpty())
        consoleOutput_->appendPlainText(QString{});
    consoleOutput_->appendPlainText(text);
}

void MongoDbToolsDialog::setStatusMessage(const QString &text, const QString &tone) {
    if (footerStatus_) {
        footerStatus_->setText(text);
        setStatusLabelTone(footerStatus_, tone);
    }
}

void MongoDbToolsDialog::setHeaderBadge(const QString &text, const QString &kind) {
    if (!statusBadge_)
        return;
    statusBadge_->setText(text);
    statusBadge_->setProperty("badgeKind", kind);
    if (auto *st = statusBadge_->style()) {
        st->unpolish(statusBadge_);
        st->polish(statusBadge_);
    }
}

void MongoDbToolsDialog::setBusy(bool busy, const QString &message) {
    busy_ = busy;
    if (cancelBtn_)
        cancelBtn_->setEnabled(busy);
    PushButton *const btns[] = {
        refreshStatusBtn_, profilerLoadBtn_, profilerApplyBtn_, slowOpsLoadBtn_,
        currentOpsLoadBtn_, killOpExecBtn_, replSetLoadBtn_, oplogLoadBtn_,
        shardsLoadBtn_, balancerLoadBtn_, balancerStartBtn_, balancerStopBtn_,
        chunksLoadBtn_, indexStatsLoadBtn_, collStatsLoadBtn_
    };
    for (PushButton *btn : btns) {
        if (btn)
            btn->setEnabled(!busy);
    }
    if (busy) {
        setHeaderBadge(trText(QStringLiteral("执行中")), QStringLiteral("warning"));
        if (!message.isEmpty())
            setStatusMessage(message);
    }
}

void MongoDbToolsDialog::cancelActiveTask() {
    if (activeCancel_) {
        activeCancel_->store(true);
        setStatusMessage(trText(QStringLiteral("正在取消任务")), QStringLiteral("warning"));
    }
}

void MongoDbToolsDialog::startWorker(
    const QString &taskLabel,
    std::function<void(const Cancellation &, QPointer<MongoDbToolsDialog>)> task) {
    if (busy_) {
        setStatusMessage(trText(QStringLiteral("已有后台任务正在运行")), QStringLiteral("warning"));
        return;
    }
    activeCancel_ = cancellation();
    const Cancellation cancel = activeCancel_;
    QPointer<MongoDbToolsDialog> self(this);
    setBusy(true, taskLabel);
    QThread *thread = QThread::create([cancel, self, task = std::move(task)] {
        try {
            task(cancel, self);
        } catch (const std::exception &e) {
            const QString err = QString::fromUtf8(e.what());
            if (!self.isNull()) {
                QMetaObject::invokeMethod(self.data(), [self, err] {
                    if (!self.isNull())
                        self->finishWorkerWithError(trText(QStringLiteral("任务异常：%1")).arg(err));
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

void MongoDbToolsDialog::finishWorkerWithError(const QString &error) {
    appendConsole(error);
    setHeaderBadge(trText(QStringLiteral("失败")), QStringLiteral("danger"));
    setStatusMessage(error, QStringLiteral("danger"));
    setBusy(false);
}

void MongoDbToolsDialog::runFetchCommand(const QString &taskLabel, const QString &database,
                                         const QString &title, const QString &commandJson,
                                         int maxRows, std::function<void(const QueryResult &)> onSuccess) {
    appendConsole(QStringLiteral("// %1 (db: %2)\n%3").arg(title, database, commandJson));
    const ConnectionProfile prof = profile_;
    const QueryLimits limits{std::max(1, std::min(maxRows, 500)), 4 * 1024 * 1024, 32768};
    startWorker(taskLabel, [prof, database, commandJson, limits, onSuccess = std::move(onSuccess)](
                               const Cancellation &cancel, QPointer<MongoDbToolsDialog> self) mutable {
        const QueryResult res = MongoDbaExecuteCommand(prof, database, commandJson, cancel, limits);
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

void MongoDbToolsDialog::previewCommandText(const QString &title, const QString &commandJson, const QString &statusMsg) {
    appendConsole(QStringLiteral("// %1\n%2").arg(title, commandJson));
    setStatusMessage(statusMsg);
}

QString MongoDbToolsDialog::effectiveDatabase(TextInput *input, const QString &fallback) const {
    if (input && !input->text().trimmed().isEmpty())
        return input->text().trimmed();
    return profile_.database.trimmed().isEmpty() ? fallback : profile_.database.trimmed();
}

MongoDbaBackupCliOptions MongoDbToolsDialog::currentBackupOptions() const {
    MongoDbaBackupCliOptions opts;
    opts.host = backupHostInput_ ? backupHostInput_->text().trimmed() : profile_.host;
    opts.port = backupPortSpin_ ? backupPortSpin_->value() : profile_.port;
    opts.username = backupUserInput_ ? backupUserInput_->text().trimmed() : profile_.user;
    opts.authDatabase = backupAuthDbInput_ ? backupAuthDbInput_->text().trimmed() : profile_.mongoAuthDatabase;
    opts.database = backupDbInput_ ? backupDbInput_->text().trimmed() : profile_.database;
    opts.collection = backupCollInput_ ? backupCollInput_->text().trimmed() : QString{};
    opts.nsInclude = backupNsIncludeInput_ ? backupNsIncludeInput_->text().trimmed() : QString{};
    opts.targetPath = backupPathInput_ ? backupPathInput_->text().trimmed() : QString{};
    opts.useArchive = backupArchiveCheck_ && backupArchiveCheck_->isChecked();
    opts.gzip = backupGzipCheck_ && backupGzipCheck_->isChecked();
    opts.oplog = backupOplogCheck_ && backupOplogCheck_->isChecked();
    opts.dropBeforeRestore = backupDropCheck_ && backupDropCheck_->isChecked();
    opts.tls = backupTlsCheck_ && backupTlsCheck_->isChecked();
    opts.numParallelCollections = backupParallelSpin_ ? backupParallelSpin_->value() : 4;
    return opts;
}

void MongoDbToolsDialog::previewProfilerStatusCommand() {
    previewCommandText(QStringLiteral("profile status"), MongoDbaBuildProfilerStatusCommand(),
                       trText(QStringLiteral("已生成 Profiler 状态查询命令预览")));
}

void MongoDbToolsDialog::previewSetProfilerCommand() {
    try {
        previewCommandText(QStringLiteral("set profile"),
                           MongoDbaBuildSetProfilerCommand(profilerLevelSelect_->currentData().toInt(),
                                                           profilerSlowMsSpin_->value(), profilerSampleRateSpin_->value()),
                           trText(QStringLiteral("已生成 Profiler 配置命令预览")));
    } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}

void MongoDbToolsDialog::previewSlowOpsCommand() {
    try {
        previewCommandText(QStringLiteral("system.profile"),
                           MongoDbaBuildSlowOpsCommand(slowLimitSpin_->value(), slowMinMsSpin_->value()),
                           trText(QStringLiteral("已生成慢操作查询命令预览")));
    } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}

void MongoDbToolsDialog::previewCurrentOpCommand() {
    try {
        previewCommandText(QStringLiteral("currentOp"),
                           MongoDbaBuildCurrentOpCommand(currentOpActiveCheck_->isChecked(), currentOpMinSecsSpin_->value()),
                           trText(QStringLiteral("已生成 currentOp 命令预览")));
    } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}

void MongoDbToolsDialog::previewKillOpCommand() {
    bool ok = false;
    const qint64 opId = killOpIdInput_->text().trimmed().toLongLong(&ok);
    if (!ok) {
        setStatusMessage(trText(QStringLiteral("opid 必须为有效的正整数")), QStringLiteral("danger"));
        return;
    }
    try {
        previewCommandText(QStringLiteral("killOp"), MongoDbaBuildKillOpCommand(opId),
                           trText(QStringLiteral("已生成 killOp 命令预览")));
    } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}

void MongoDbToolsDialog::previewReplSetStatusCommand() {
    previewCommandText(QStringLiteral("replSetGetStatus"), MongoDbaBuildReplSetGetStatusCommand(),
                       trText(QStringLiteral("已生成副本集状态命令预览")));
}

void MongoDbToolsDialog::previewOplogBoundsCommand() {
    previewCommandText(QStringLiteral("oplog.rs bounds (db: local)"),
                       QStringLiteral("%1\n%2\n{\"collStats\":\"oplog.rs\"}")
                           .arg(MongoDbaBuildOplogBoundsCommand(true), MongoDbaBuildOplogBoundsCommand(false)),
                       trText(QStringLiteral("已生成 Oplog 窗口采集命令预览")));
}

void MongoDbToolsDialog::previewListShardsCommand() {
    previewCommandText(QStringLiteral("listShards"), MongoDbaBuildListShardsCommand(),
                       trText(QStringLiteral("已生成分片列表命令预览")));
}

void MongoDbToolsDialog::previewBalancerStatusCommand() {
    previewCommandText(QStringLiteral("balancerStatus"), MongoDbaBuildBalancerStatusCommand(),
                       trText(QStringLiteral("已生成均衡器状态命令预览")));
}

void MongoDbToolsDialog::previewChunkDistributionCommand() {
    try {
        previewCommandText(QStringLiteral("config.chunks distribution"),
                           MongoDbaBuildChunkDistributionCommand(chunkNsInput_->text(), chunkLimitSpin_->value()),
                           trText(QStringLiteral("已生成 Chunk 分布聚合命令预览")));
    } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}

void MongoDbToolsDialog::previewIndexStatsCommand() {
    try {
        previewCommandText(QStringLiteral("$indexStats"), MongoDbaBuildIndexStatsCommand(statsCollInput_->text()),
                           trText(QStringLiteral("已生成索引命中统计命令预览")));
    } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}

void MongoDbToolsDialog::previewCollStatsCommand() {
    try {
        previewCommandText(QStringLiteral("collStats"), MongoDbaBuildCollStatsCommand(statsCollInput_->text()),
                           trText(QStringLiteral("已生成集合统计命令预览")));
    } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}

void MongoDbToolsDialog::previewDumpCli() {
    try {
        previewCommandText(QStringLiteral("mongodump (redacted)"), MongoDbaBuildDumpCliCommand(currentBackupOptions()),
                           trText(QStringLiteral("已生成脱敏 mongodump 命令行预览")));
    } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}

void MongoDbToolsDialog::previewRestoreCli() {
    try {
        previewCommandText(QStringLiteral("mongorestore (redacted)"), MongoDbaBuildRestoreCliCommand(currentBackupOptions()),
                           trText(QStringLiteral("已生成脱敏 mongorestore 命令行预览")));
    } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}

void MongoDbToolsDialog::onRefreshStatus() { onLoadReplSetStatus(); }

void MongoDbToolsDialog::onLoadProfilerStatus() {
    runFetchCommand(trText(QStringLiteral("正在读取 Profiler 状态")), effectiveDatabase(profilerDbInput_, QStringLiteral("admin")),
                    QStringLiteral("profile status"), MongoDbaBuildProfilerStatusCommand(), 10,
                    [this](const QueryResult &res) {
        const MongoDbaProfilerStatus st = MongoDbaParseProfilerStatus(res);
        if (profilerSummaryLabel_) {
            profilerSummaryLabel_->setText(
                trText(QStringLiteral("当前级别：%1  ·  slowms：%2 ms  ·  采样率：%3"))
                    .arg(st.level).arg(st.slowMs).arg(QString::number(st.sampleRate, 'f', 2)));
        }
        setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
        setStatusMessage(formatErrorSummary(res));
    });
}

void MongoDbToolsDialog::onApplyProfiler() {
    try {
        const QString cmd = MongoDbaBuildSetProfilerCommand(
            profilerLevelSelect_->currentData().toInt(), profilerSlowMsSpin_->value(), profilerSampleRateSpin_->value());
        runFetchCommand(trText(QStringLiteral("正在更新 Profiler 配置")), effectiveDatabase(profilerDbInput_, QStringLiteral("admin")),
                        QStringLiteral("set profile"), cmd, 10, [this](const QueryResult &res) {
            appendConsole(formatErrorSummary(res));
            setHeaderBadge(trText(QStringLiteral("完成")), QStringLiteral("success"));
            setStatusMessage(trText(QStringLiteral("Profiler 配置已更新")));
        });
    } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}

void MongoDbToolsDialog::onLoadSlowOps() {
    try {
        const int limit = slowLimitSpin_->value();
        runFetchCommand(trText(QStringLiteral("正在查询慢操作记录")), effectiveDatabase(profilerDbInput_, QStringLiteral("admin")),
                        QStringLiteral("system.profile"), MongoDbaBuildSlowOpsCommand(limit, slowMinMsSpin_->value()),
                        limit, [this](const QueryResult &res) {
            const auto entries = MongoDbaParseSlowOps(res);
            populateSlowOpsTable(entries);
            setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
            setStatusMessage(trText(QStringLiteral("已加载 %1 条慢操作记录")).arg(int(entries.size())));
        });
    } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}

void MongoDbToolsDialog::onLoadCurrentOps() {
    try {
        const QString cmd = MongoDbaBuildCurrentOpCommand(currentOpActiveCheck_->isChecked(), currentOpMinSecsSpin_->value());
        runFetchCommand(trText(QStringLiteral("正在查询 currentOp")), QStringLiteral("admin"),
                        QStringLiteral("currentOp"), cmd, 200, [this](const QueryResult &res) {
            currentOpEntries_ = MongoDbaParseCurrentOps(res);
            populateCurrentOpsTable(currentOpEntries_);
            setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
            setStatusMessage(trText(QStringLiteral("已加载 %1 条活跃操作")).arg(int(currentOpEntries_.size())));
        });
    } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}

void MongoDbToolsDialog::onExecuteKillOp() {
    bool ok = false;
    const qint64 opId = killOpIdInput_->text().trimmed().toLongLong(&ok);
    if (!ok) {
        setStatusMessage(trText(QStringLiteral("opid 必须为有效的正整数")), QStringLiteral("danger"));
        return;
    }
    try {
        runFetchCommand(trText(QStringLiteral("正在终止操作")), QStringLiteral("admin"),
                        QStringLiteral("killOp"), MongoDbaBuildKillOpCommand(opId), 10,
                        [this, opId](const QueryResult &res) {
            appendConsole(formatErrorSummary(res));
            setHeaderBadge(trText(QStringLiteral("完成")), QStringLiteral("success"));
            setStatusMessage(trText(QStringLiteral("已发送 killOp 指令（opid：%1）")).arg(opId));
        });
    } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}

void MongoDbToolsDialog::onLoadReplSetStatus() {
    runFetchCommand(trText(QStringLiteral("正在获取副本集状态")), QStringLiteral("admin"),
                    QStringLiteral("replSetGetStatus"), MongoDbaBuildReplSetGetStatusCommand(), 50,
                    [this](const QueryResult &res) {
        const MongoDbaReplicaSetStatus status = MongoDbaParseReplSetStatus(res);
        populateReplicaMembersTable(status);
        setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
        setStatusMessage(trText(QStringLiteral("已加载 %1 个副本集成员")).arg(int(status.members.size())));
    });
}

void MongoDbToolsDialog::onLoadOplogWindow() {
    const ConnectionProfile prof = profile_;
    appendConsole(QStringLiteral("// oplog.rs window (db: local)"));
    startWorker(trText(QStringLiteral("正在采集 Oplog 窗口")),
                [prof](const Cancellation &cancel, QPointer<MongoDbToolsDialog> self) {
        const QueryLimits limits{5, 1024 * 1024, 32768};
        const QueryResult oldest = MongoDbaExecuteCommand(
            prof, QStringLiteral("local"), MongoDbaBuildOplogBoundsCommand(true), cancel, limits);
        if (oldest.cancelled || !oldest.error.isEmpty()) {
            if (!self.isNull()) {
                QMetaObject::invokeMethod(self.data(), [self, oldest] {
                    if (self.isNull())
                        return;
                    if (oldest.cancelled)
                        self->setStatusMessage(trText(QStringLiteral("操作已取消")));
                    else
                        self->finishWorkerWithError(oldest.error);
                    self->setBusy(false);
                }, Qt::QueuedConnection);
            }
            return;
        }
        const QueryResult newest = MongoDbaExecuteCommand(
            prof, QStringLiteral("local"), MongoDbaBuildOplogBoundsCommand(false), cancel, limits);
        const QueryResult stats = MongoDbaExecuteCommand(
            prof, QStringLiteral("local"), MongoDbaBuildCollStatsCommand(QStringLiteral("oplog.rs")), cancel, limits);
        if (self.isNull())
            return;
        QMetaObject::invokeMethod(self.data(), [self, oldest, newest, stats] {
            if (self.isNull())
                return;
            if (!newest.error.isEmpty()) {
                self->finishWorkerWithError(newest.error);
                return;
            }
            self->displayOplogWindow(MongoDbaParseOplogWindowFromResults(oldest, newest, stats));
            self->setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
            self->setBusy(false);
        }, Qt::QueuedConnection);
    });
}

void MongoDbToolsDialog::onCalculateManualOplogWindow() {
    bool okFirst = false, okLast = false;
    const qint64 firstEpoch = oplogFirstEpochInput_->text().trimmed().toLongLong(&okFirst);
    const qint64 lastEpoch = oplogLastEpochInput_->text().trimmed().toLongLong(&okLast);
    if (!okFirst || !okLast) {
        setStatusMessage(trText(QStringLiteral("请输入有效的 Epoch 秒整数")), QStringLiteral("danger"));
        return;
    }
    try {
        displayOplogWindow(MongoDbaCalculateOplogWindow(
            firstEpoch, lastEpoch,
            qint64(std::max(0.0, oplogSizeMbInput_->text().trimmed().toDouble()) * 1024.0 * 1024.0),
            qint64(std::max(0.0, oplogMaxMbInput_->text().trimmed().toDouble()) * 1024.0 * 1024.0)));
    } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}

void MongoDbToolsDialog::onLoadShards() {
    runFetchCommand(trText(QStringLiteral("正在查询分片列表")), QStringLiteral("admin"),
                    QStringLiteral("listShards"), MongoDbaBuildListShardsCommand(), 50,
                    [this](const QueryResult &res) {
        const auto shards = MongoDbaParseShards(res);
        populateShardsTable(shards);
        setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
        setStatusMessage(trText(QStringLiteral("已加载 %1 个分片")).arg(int(shards.size())));
    });
}

void MongoDbToolsDialog::onLoadBalancerStatus() {
    runFetchCommand(trText(QStringLiteral("正在读取均衡器状态")), QStringLiteral("admin"),
                    QStringLiteral("balancerStatus"), MongoDbaBuildBalancerStatusCommand(), 10,
                    [this](const QueryResult &res) {
        displayBalancerStatus(MongoDbaParseBalancerStatus(res));
        setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
    });
}

void MongoDbToolsDialog::onStartBalancer() {
    try {
        runFetchCommand(trText(QStringLiteral("正在启动均衡器")), QStringLiteral("admin"),
                        QStringLiteral("balancerStart"), MongoDbaBuildBalancerStartCommand(balancerMaxMsSpin_->value()),
                        10, [this](const QueryResult &res) {
            appendConsole(formatErrorSummary(res));
            setHeaderBadge(trText(QStringLiteral("完成")), QStringLiteral("success"));
            setStatusMessage(trText(QStringLiteral("均衡器启动指令已执行")));
        });
    } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}

void MongoDbToolsDialog::onStopBalancer() {
    try {
        runFetchCommand(trText(QStringLiteral("正在停止均衡器")), QStringLiteral("admin"),
                        QStringLiteral("balancerStop"), MongoDbaBuildBalancerStopCommand(balancerMaxMsSpin_->value()),
                        10, [this](const QueryResult &res) {
            appendConsole(formatErrorSummary(res));
            setHeaderBadge(trText(QStringLiteral("完成")), QStringLiteral("success"));
            setStatusMessage(trText(QStringLiteral("均衡器停止指令已执行")));
        });
    } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}

void MongoDbToolsDialog::onLoadChunkDistribution() {
    try {
        const int limit = chunkLimitSpin_->value();
        runFetchCommand(trText(QStringLiteral("正在分析 Chunk 分布")), QStringLiteral("config"),
                        QStringLiteral("config.chunks"), MongoDbaBuildChunkDistributionCommand(chunkNsInput_->text(), limit),
                        limit, [this](const QueryResult &res) {
            const auto items = MongoDbaParseChunkDistribution(res);
            populateChunksTable(items);
            setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
            setStatusMessage(trText(QStringLiteral("已加载 %1 条 Chunk 分布汇总")).arg(int(items.size())));
        });
    } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}

void MongoDbToolsDialog::onLoadIndexStats() {
    try {
        runFetchCommand(trText(QStringLiteral("正在读取索引命中统计")), effectiveDatabase(statsDbInput_, QStringLiteral("admin")),
                        QStringLiteral("$indexStats"), MongoDbaBuildIndexStatsCommand(statsCollInput_->text()),
                        200, [this](const QueryResult &res) {
            const auto items = MongoDbaParseIndexStats(res);
            populateIndexStatsTable(items);
            setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
            int unusedCount = 0;
            for (int i = 0; i < int(items.size()); ++i)
                unusedCount += items.at(i).isUnused ? 1 : 0;
            setStatusMessage(trText(QStringLiteral("已加载 %1 个索引，其中 %2 个未使用")).arg(int(items.size())).arg(unusedCount));
        });
    } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}

void MongoDbToolsDialog::onLoadCollStats() {
    try {
        runFetchCommand(trText(QStringLiteral("正在读取集合统计")), effectiveDatabase(statsDbInput_, QStringLiteral("admin")),
                        QStringLiteral("collStats"), MongoDbaBuildCollStatsCommand(statsCollInput_->text()),
                        10, [this](const QueryResult &res) {
            displayCollStats(MongoDbaParseCollStats(res));
            setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
        });
    } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}

void MongoDbToolsDialog::populateSlowOpsTable(const QVector<MongoDbaSlowOpEntry> &items) {
    slowOpsTable_->setRowCount(int(items.size()));
    const QVector<Qt::Alignment> aligns{Qt::AlignLeft | Qt::AlignVCenter, Qt::AlignCenter, Qt::AlignLeft | Qt::AlignVCenter, Qt::AlignRight | Qt::AlignVCenter, Qt::AlignRight | Qt::AlignVCenter, Qt::AlignRight | Qt::AlignVCenter, Qt::AlignRight | Qt::AlignVCenter, Qt::AlignLeft | Qt::AlignVCenter, Qt::AlignLeft | Qt::AlignVCenter};
    for (int r = 0; r < int(items.size()); ++r) {
        const auto &e = items.at(r);
        setRowValues(slowOpsTable_, r, QStringList{e.timestamp, e.op, e.ns, QString::number(e.millis), QString::number(e.docsExamined), QString::number(e.keysExamined), QString::number(e.nReturned), e.planSummary, e.commandSummary}, aligns);
    }
}
void MongoDbToolsDialog::populateCurrentOpsTable(const QVector<MongoDbaCurrentOpEntry> &items) {
    currentOpsTable_->setRowCount(int(items.size()));
    const QVector<Qt::Alignment> aligns{Qt::AlignRight | Qt::AlignVCenter, Qt::AlignCenter, Qt::AlignRight | Qt::AlignVCenter, Qt::AlignCenter, Qt::AlignLeft | Qt::AlignVCenter, Qt::AlignLeft | Qt::AlignVCenter, Qt::AlignCenter, Qt::AlignLeft | Qt::AlignVCenter};
    for (int r = 0; r < int(items.size()); ++r) {
        const auto &e = items.at(r);
        setRowValues(currentOpsTable_, r, QStringList{QString::number(e.opId), e.active ? trText(QStringLiteral("活跃")) : trText(QStringLiteral("空闲")), QString::number(e.secsRunning), e.op, e.ns, e.client, yn(e.waitingForLock), e.commandSummary}, aligns);
    }
}
void MongoDbToolsDialog::populateReplicaMembersTable(const MongoDbaReplicaSetStatus &status) {
    if (replSetSummaryLabel_)
        replSetSummaryLabel_->setText(trText(QStringLiteral("副本集：%1  ·  Primary：%2  ·  最大延迟：%3 秒")).arg(status.setName.isEmpty() ? QStringLiteral("-") : status.setName, status.primaryName.isEmpty() ? QStringLiteral("-") : status.primaryName, QString::number(status.maxLagSeconds, 'f', 1)));
    replMembersTable_->setRowCount(int(status.members.size()));
    const QVector<Qt::Alignment> aligns{Qt::AlignRight | Qt::AlignVCenter, Qt::AlignLeft | Qt::AlignVCenter, Qt::AlignCenter, Qt::AlignCenter, Qt::AlignLeft | Qt::AlignVCenter, Qt::AlignRight | Qt::AlignVCenter, Qt::AlignRight | Qt::AlignVCenter, Qt::AlignLeft | Qt::AlignVCenter};
    for (int r = 0; r < int(status.members.size()); ++r) {
        const auto &m = status.members.at(r);
        setRowValues(replMembersTable_, r, QStringList{QString::number(m.id), m.name, m.health > 0 ? trText(QStringLiteral("正常")) : trText(QStringLiteral("异常")), m.stateStr, m.optimeDate, QString::number(m.lagSeconds, 'f', 1), QString::number(m.pingMs, 'f', 1), m.syncSourceHost}, aligns);
    }
}
void MongoDbToolsDialog::displayOplogWindow(const MongoDbaOplogWindowInfo &info) {
    if (!oplogSummaryLabel_) return;
    if (!info.valid) { oplogSummaryLabel_->setText(trText(QStringLiteral("无法解析完整的 Oplog 时间窗口"))); return; }
    const QString text = trText(QStringLiteral("Oplog 窗口：%1（%2 小时）  ·  已用：%3 / %4（%5%）")).arg(info.formattedWindow, QString::number(info.windowHours, 'f', 2), formatBytes(info.usedBytes), formatBytes(info.oplogMaxSizeBytes), QString::number(info.usedPercent, 'f', 1));
    oplogSummaryLabel_->setText(text); appendConsole(text); setStatusMessage(text);
}
void MongoDbToolsDialog::populateShardsTable(const QVector<MongoDbaShardInfo> &items) {
    shardsTable_->setRowCount(int(items.size()));
    const QVector<Qt::Alignment> aligns{Qt::AlignLeft | Qt::AlignVCenter, Qt::AlignLeft | Qt::AlignVCenter, Qt::AlignCenter, Qt::AlignCenter, Qt::AlignLeft | Qt::AlignVCenter};
    for (int r = 0; r < int(items.size()); ++r) {
        const auto &s = items.at(r);
        setRowValues(shardsTable_, r, QStringList{s.id, s.host, QString::number(s.state), yn(s.draining), s.tags}, aligns);
    }
}
void MongoDbToolsDialog::displayBalancerStatus(const MongoDbaBalancerStatus &status) {
    if (!balancerSummaryLabel_) return;
    const QString text = trText(QStringLiteral("模式：%1  ·  均衡中：%2  ·  历史轮次：%3")).arg(status.mode.isEmpty() ? QStringLiteral("-") : status.mode, yn(status.inBalancerRound), QString::number(status.numBalancerRounds));
    balancerSummaryLabel_->setText(text); setStatusMessage(text);
}
void MongoDbToolsDialog::populateChunksTable(const QVector<MongoDbaChunkDistribution> &items) {
    chunksTable_->setRowCount(int(items.size()));
    const QVector<Qt::Alignment> aligns{Qt::AlignLeft | Qt::AlignVCenter, Qt::AlignLeft | Qt::AlignVCenter, Qt::AlignRight | Qt::AlignVCenter, Qt::AlignRight | Qt::AlignVCenter};
    for (int r = 0; r < int(items.size()); ++r) {
        const auto &c = items.at(r);
        setRowValues(chunksTable_, r, QStringList{c.ns, c.shard, QString::number(c.chunkCount), QStringLiteral("%1%").arg(QString::number(c.sharePercent, 'f', 1))}, aligns);
    }
}
void MongoDbToolsDialog::populateIndexStatsTable(const QVector<MongoDbaIndexStatEntry> &items) {
    indexStatsTable_->setRowCount(int(items.size()));
    const QVector<Qt::Alignment> aligns{Qt::AlignLeft | Qt::AlignVCenter, Qt::AlignLeft | Qt::AlignVCenter, Qt::AlignRight | Qt::AlignVCenter, Qt::AlignLeft | Qt::AlignVCenter, Qt::AlignLeft | Qt::AlignVCenter, Qt::AlignCenter};
    for (int r = 0; r < int(items.size()); ++r) {
        const auto &idx = items.at(r);
        setRowValues(indexStatsTable_, r, QStringList{idx.name, idx.keyJson, QString::number(idx.accessesOps), idx.since, idx.host, idx.isUnused ? trText(QStringLiteral("未使用（待评估）")) : trText(QStringLiteral("正常"))}, aligns);
    }
}
void MongoDbToolsDialog::displayCollStats(const MongoDbaCollStatsInfo &info) {
    if (!collStatsSummaryLabel_) return;
    const QString text = trText(QStringLiteral("命名空间：%1  ·  文档数：%2  ·  数据大小：%3  ·  存储大小：%4  ·  索引总大小：%5（%6 个）")).arg(info.ns.isEmpty() ? QStringLiteral("-") : info.ns, QString::number(info.count), formatBytes(info.sizeBytes), formatBytes(info.storageSizeBytes), formatBytes(info.totalIndexSizeBytes), QString::number(info.nIndexes));
    collStatsSummaryLabel_->setText(text); setStatusMessage(text);
}

} // namespace quesail::ui
