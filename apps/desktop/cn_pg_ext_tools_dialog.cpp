// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "cn_pg_ext_tools_dialog.hpp"
#include "dba_cluster_attach.hpp"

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

#include <stdexcept>

namespace quesail::ui {
namespace {

QTableWidgetItem *makeTextItem(const QString &text,
                               Qt::Alignment align = Qt::AlignLeft | Qt::AlignVCenter) {
    auto *item = new QTableWidgetItem(text);
    item->setTextAlignment(align);
    return item;
}

void setRow(QTableWidget *t, int r, const QStringList &vals, const QVector<int> &aligns = {}) {
    for (int c = 0; c < int(vals.size()); ++c) {
        Qt::Alignment a = Qt::AlignLeft | Qt::AlignVCenter;
        if (c < int(aligns.size())) {
            if (aligns.at(c) == 1) a = Qt::AlignCenter;
            else if (aligns.at(c) == 2) a = Qt::AlignRight | Qt::AlignVCenter;
        }
        t->setItem(r, c, makeTextItem(vals.at(c), a));
    }
}

QString connectionSubtitle(const ConnectionProfile &profile) {
    const QString host = profile.host.trimmed().isEmpty()
                             ? QStringLiteral("localhost")
                             : profile.host.trimmed();
    const QString db = profile.database.trimmed().isEmpty()
                           ? QStringLiteral("postgres")
                           : profile.database.trimmed();
    const QString name = profile.name.trimmed().isEmpty() ? host : profile.name.trimmed();
    return QStringLiteral("%1  ·  %2:%3  ·  %4").arg(name, host).arg(profile.port).arg(db);
}

QString formatQueryResultSummary(const QueryResult &res) {
    if (res.cancelled)
        return trText(QStringLiteral("操作已取消"));
    if (!res.error.isEmpty())
        return trText(QStringLiteral("执行失败：%1")).arg(CnPgExtDbaRedactText(res.error));
    return trText(QStringLiteral("执行成功（影响行数：%1，返回行数：%2，耗时：%3 ms）"))
        .arg(res.affectedRows)
        .arg(int(res.rows.size()))
        .arg(res.elapsedMs);
}

QString healthBadgeText(const QString &level) {
    if (level == QLatin1String("warning"))
        return trText(QStringLiteral("注意"));
    if (level == QLatin1String("info"))
        return trText(QStringLiteral("提示"));
    return trText(QStringLiteral("正常"));
}

QLabel *makeDataVal(QWidget *parent, bool wrap = false) {
    auto *l = new QLabel(QStringLiteral("-"), parent);
    l->setProperty("i18nSkip", true);
    if (wrap) l->setWordWrap(true);
    return l;
}

QVBoxLayout *makeCardVBox(QFrame *card, int spacing = 10, int pad = 16) {
    auto *l = new QVBoxLayout(card);
    l->setContentsMargins(pad, pad, pad, pad);
    l->setSpacing(spacing);
    return l;
}

QLabel *makeSectionTitle(const QString &text, QWidget *parent) {
    auto *l = new QLabel(text, parent);
    applyRelativeFont(l, 1, true);
    return l;
}

} // namespace

CnPgExtToolsDialog::CnPgExtToolsDialog(const ConnectionProfile &profile, QWidget *parent)
    : Dialog(parent), profile_(profile), caps_(CnPgExtDbaCapabilities(profile.driver)) {
    setAttribute(Qt::WA_DeleteOnClose, true);
    const QString engineName = CnPgExtDbaEngineDisplayName(profile_.driver);
    setWindowTitle(trText(QStringLiteral("%1 扩展 DBA 工具箱")).arg(engineName));
    resize(1020, 700);
    setMinimumSize(860, 580);

    buildUi();
    applyTheme(this);
    bindThemeRefresh(this, [this] { refreshThemeStyles(); });
    refreshThemeStyles();
    setStatusMessage(trText(QStringLiteral("就绪")));
}

CnPgExtToolsDialog::~CnPgExtToolsDialog() {
    if (activeCancel_)
        activeCancel_->store(true);
}

void CnPgExtToolsDialog::buildUi() {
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
    sidebar_->setObjectName(QStringLiteral("cnPgExtSidebar"));
    sidebar_->setFixedWidth(220);
    sidebar_->addItem(trText(QStringLiteral("集群节点与复制兼容")));
    sidebar_->addItem(trText(QStringLiteral("表空间倾斜与分支")));
    sidebar_->addItem(trText(QStringLiteral("会话锁等待与终止")));
    sidebar_->addItem(trText(QStringLiteral("维护参数与备份向导")));
    topLayout->addWidget(sidebar_);

    pages_ = new QStackedWidget(topPane);
    pages_->setObjectName(QStringLiteral("cnPgExtPages"));
    pages_->addWidget(buildClusterAndReplicationPage());
    pages_->addWidget(buildStorageSkewAndBranchPage());
    pages_->addWidget(buildSessionsAndLocksPage());
    pages_->addWidget(buildMaintenanceAndBackupPage());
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

QFrame *CnPgExtToolsDialog::makeCard(QWidget *parent) {
    auto *card = new QFrame(parent);
    styleCardPanel(card);
    cards_.append(card);
    return card;
}

QWidget *CnPgExtToolsDialog::wrapInScrollPage(QWidget *content) {
    auto *scroll = new QScrollArea(pages_);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    scroll->setWidget(content);
    return scroll;
}

QTableWidget *CnPgExtToolsDialog::makeStyledTable(const QStringList &headers,
                                                  const QVector<int> &widths,
                                                  QWidget *parent) {
    auto *table = new QTableWidget(0, int(headers.size()), parent);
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

QWidget *CnPgExtToolsDialog::buildHeaderCard() {
    auto *card = makeCard(this);
    card->setObjectName(QStringLiteral("cnPgExtHeaderCard"));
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

    const QString engineName = CnPgExtDbaEngineDisplayName(profile_.driver);
    headerTitleLabel_ = new QLabel(trText(QStringLiteral("%1 扩展 DBA 工具箱")).arg(engineName), card);
    headerTitleLabel_->setProperty("i18nSkip", true);
    applyRelativeFont(headerTitleLabel_, 3, true);
    textCol->addWidget(headerTitleLabel_);

    auto *subtitle = new QLabel(connectionSubtitle(profile_), card);
    subtitle->setProperty("i18nSkip", true);
    subtitle->setProperty("muted", true);
    textCol->addWidget(subtitle);
    layout->addLayout(textCol, 1);

    engineBadge_ = makeBadgeLabel(engineName, QStringLiteral("info"), card);
    engineBadge_->setObjectName(QStringLiteral("cnPgExtEngineBadge"));
    engineBadge_->setProperty("i18nSkip", true);
    layout->addWidget(engineBadge_);

    statusBadge_ = makeBadgeLabel(trText(QStringLiteral("就绪")), QStringLiteral("default"), card);
    statusBadge_->setObjectName(QStringLiteral("cnPgExtStatusBadge"));
    statusBadge_->setProperty("i18nSkip", true);
    layout->addWidget(statusBadge_);

    refreshStatusBtn_ = new PushButton(trText(QStringLiteral("刷新状态")), card);
    refreshStatusBtn_->setObjectName(QStringLiteral("cnPgExtRefreshStatusBtn"));
    connect(refreshStatusBtn_, &PushButton::clicked, this, [this] { onRefreshStatus(); });
    layout->addWidget(refreshStatusBtn_);

    return card;
}

QWidget *CnPgExtToolsDialog::buildClusterAndReplicationPage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(0, 0, 4, 0);
    pageLayout->setSpacing(12);

    auto *ovCard = makeCard(container);
    auto *ovLayout = makeCardVBox(ovCard, 12);
    ovLayout->addWidget(makeSectionTitle(trText(QStringLiteral("实例概览、HA 角色与兼容模式")), ovCard));
    ovNoteLabel_ = new QLabel(CnPgExtDbaCompatFallbackNote(profile_.driver), ovCard);
    ovNoteLabel_->setProperty("muted", true);
    ovNoteLabel_->setWordWrap(true);
    ovLayout->addWidget(ovNoteLabel_);

    auto *form = new QFormLayout();
    form->setHorizontalSpacing(14); form->setVerticalSpacing(6);
    ovVersionVal_ = makeDataVal(ovCard, true); ovDbVal_ = makeDataVal(ovCard);
    ovCompatVal_ = makeDataVal(ovCard); ovHaRoleVal_ = makeDataVal(ovCard); ovExtVal_ = makeDataVal(ovCard);
    form->addRow(trText(QStringLiteral("服务器版本")), ovVersionVal_);
    form->addRow(trText(QStringLiteral("当前数据库")), ovDbVal_);
    form->addRow(trText(QStringLiteral("兼容模式 / 分支")), ovCompatVal_);
    form->addRow(trText(QStringLiteral("角色状态")), ovHaRoleVal_);
    form->addRow(trText(QStringLiteral("扩展 / 节点摘要")), ovExtVal_);
    ovLayout->addLayout(form);

    auto *ovActions = new QHBoxLayout();
    ovActions->addStretch(1);
    auto *ovPreviewBtn = new PushButton(trText(QStringLiteral("预览 SQL")), ovCard);
    connect(ovPreviewBtn, &PushButton::clicked, this, [this] { previewOverviewSql(); });
    ovLoadBtn_ = new PushButton(trText(QStringLiteral("检测概览")), ovCard);
    ovLoadBtn_->setProperty("primary", true);
    connect(ovLoadBtn_, &PushButton::clicked, this, [this] { onLoadOverview(); });
    ovActions->addWidget(ovPreviewBtn); ovActions->addWidget(ovLoadBtn_);
    ovLayout->addLayout(ovActions);
    pageLayout->addWidget(ovCard);

    auto *nodesCard = makeCard(container);
    auto *nLayout = makeCardVBox(nodesCard);
    auto *nHeader = new QHBoxLayout();
    nHeader->addWidget(makeSectionTitle(caps_.hasDoltVersionControl
        ? trText(QStringLiteral("Doltgres 分支视图（dolt_branches）"))
        : trText(QStringLiteral("集群节点与拓扑状态")), nodesCard));
    nHeader->addStretch(1);
    auto *nPreviewBtn = new PushButton(trText(QStringLiteral("预览 SQL")), nodesCard);
    connect(nPreviewBtn, &PushButton::clicked, this, [this] { previewClusterNodesSql(); });
    nodesLoadBtn_ = new PushButton(trText(QStringLiteral("刷新节点")), nodesCard);
    nodesLoadBtn_->setProperty("primary", true);
    connect(nodesLoadBtn_, &PushButton::clicked, this, [this] { onLoadClusterNodes(); });
    nHeader->addWidget(nPreviewBtn); nHeader->addWidget(nodesLoadBtn_);
    nLayout->addLayout(nHeader);
    nodesTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("节点 ID")), trText(QStringLiteral("角色")), trText(QStringLiteral("内容 / 名称")),
                    trText(QStringLiteral("状态")), trText(QStringLiteral("主机")), trText(QStringLiteral("端口")), trText(QStringLiteral("详情"))},
        QVector<int>{88, 78, 120, 78, 120, 62, 180}, nodesCard);
    nodesTable_->setMinimumHeight(140);
    nLayout->addWidget(nodesTable_);
    pageLayout->addWidget(nodesCard);

    auto *replCard = makeCard(container);
    auto *rLayout = makeCardVBox(replCard);
    auto *rHeader = new QHBoxLayout();
    rHeader->addWidget(makeSectionTitle(trText(QStringLiteral("流复制通道与复制槽")), replCard));
    rHeader->addStretch(1);
    auto *rPreviewBtn = new PushButton(trText(QStringLiteral("预览 SQL")), replCard);
    connect(rPreviewBtn, &PushButton::clicked, this, [this] {
        appendConsole(QStringLiteral("-- Replication SQL\n") + CnPgExtDbaBuildReplicationSql(profile_.driver));
        appendConsole(QStringLiteral("-- Replication Slots SQL\n") + CnPgExtDbaBuildReplicationSlotsSql(profile_.driver));
        setStatusMessage(trText(QStringLiteral("已生成复制监控 SQL 预览")));
    });
    replLoadBtn_ = new PushButton(trText(QStringLiteral("刷新复制")), replCard);
    replLoadBtn_->setEnabled(!caps_.hasDoltVersionControl);
    connect(replLoadBtn_, &PushButton::clicked, this, [this] { onLoadReplication(); });
    slotsLoadBtn_ = new PushButton(trText(QStringLiteral("刷新复制槽")), replCard);
    slotsLoadBtn_->setEnabled(caps_.hasReplicationSlots);
    connect(slotsLoadBtn_, &PushButton::clicked, this, [this] { onLoadReplicationSlots(); });
    rHeader->addWidget(rPreviewBtn); rHeader->addWidget(replLoadBtn_); rHeader->addWidget(slotsLoadBtn_);
    rLayout->addLayout(rHeader);

    replTable_ = makeStyledTable(
        QStringList{QStringLiteral("PID"), trText(QStringLiteral("应用名")), trText(QStringLiteral("客户端")), trText(QStringLiteral("状态")),
                    trText(QStringLiteral("同步")), trText(QStringLiteral("回放延迟")), trText(QStringLiteral("发送 LSN")), trText(QStringLiteral("回放 LSN"))},
        QVector<int>{68, 110, 108, 82, 82, 90, 100, 100}, replCard);
    replTable_->setMinimumHeight(110);
    rLayout->addWidget(replTable_);
    slotsTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("槽名")), trText(QStringLiteral("类型")), trText(QStringLiteral("数据库")), trText(QStringLiteral("活跃")),
                    QStringLiteral("PID"), trText(QStringLiteral("重启 LSN")), trText(QStringLiteral("确认 LSN"))},
        QVector<int>{130, 82, 96, 62, 68, 110, 110}, replCard);
    slotsTable_->setMinimumHeight(100);
    rLayout->addWidget(slotsTable_);
    pageLayout->addWidget(replCard);
    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *CnPgExtToolsDialog::buildStorageSkewAndBranchPage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(0, 0, 4, 0);
    pageLayout->setSpacing(12);

    auto *tsCard = makeCard(container);
    auto *tLayout = makeCardVBox(tsCard);
    auto *tHeader = new QHBoxLayout();
    tHeader->addWidget(makeSectionTitle(trText(QStringLiteral("表空间与数据库容量")), tsCard));
    tHeader->addStretch(1);
    tsLoadBtn_ = new PushButton(trText(QStringLiteral("刷新表空间")), tsCard);
    connect(tsLoadBtn_, &PushButton::clicked, this, [this] { onLoadTablespaces(); });
    dbSizeLoadBtn_ = new PushButton(trText(QStringLiteral("刷新库大小")), tsCard);
    dbSizeLoadBtn_->setProperty("primary", true);
    connect(dbSizeLoadBtn_, &PushButton::clicked, this, [this] { onLoadDatabaseSizes(); });
    tHeader->addWidget(tsLoadBtn_); tHeader->addWidget(dbSizeLoadBtn_);
    tLayout->addLayout(tHeader);
    tsTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("表空间")), trText(QStringLiteral("所有者")), trText(QStringLiteral("路径")),
                    trText(QStringLiteral("字节数")), trText(QStringLiteral("大小"))},
        QVector<int>{130, 100, 240, 110, 96}, tsCard);
    tsTable_->setMinimumHeight(110); tLayout->addWidget(tsTable_);
    dbSizeTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("数据库")), trText(QStringLiteral("所有者")), trText(QStringLiteral("编码")),
                    trText(QStringLiteral("字节数")), trText(QStringLiteral("大小"))},
        QVector<int>{160, 110, 86, 120, 96}, tsCard);
    dbSizeTable_->setMinimumHeight(110); tLayout->addWidget(dbSizeTable_);
    pageLayout->addWidget(tsCard);

    auto *skewCard = makeCard(container);
    auto *skLayout = makeCardVBox(skewCard);
    skLayout->addWidget(makeSectionTitle(trText(QStringLiteral("分布倾斜与表膨胀巡检")), skewCard));
    auto *skBar = new QHBoxLayout(); skBar->setSpacing(8);
    skewSchemaInput_ = new TextInput(QStringLiteral("public"), skewCard); skewSchemaInput_->setPlaceholderText(trText(QStringLiteral("模式名")));
    skewTableInput_ = new TextInput(skewCard); skewTableInput_->setPlaceholderText(trText(QStringLiteral("可选表名")));
    skBar->addWidget(new QLabel(trText(QStringLiteral("模式")), skewCard)); skBar->addWidget(skewSchemaInput_, 1);
    skBar->addWidget(new QLabel(trText(QStringLiteral("表名")), skewCard)); skBar->addWidget(skewTableInput_, 1);
    auto *skPreviewBtn = new PushButton(trText(QStringLiteral("预览倾斜 SQL")), skewCard);
    connect(skPreviewBtn, &PushButton::clicked, this, [this] { onPreviewSkewSql(); });
    skewLoadBtn_ = new PushButton(trText(QStringLiteral("检查倾斜")), skewCard);
    skewLoadBtn_->setEnabled(caps_.hasDistributionSkew);
    connect(skewLoadBtn_, &PushButton::clicked, this, [this] { onLoadSkew(); });
    skBar->addWidget(skPreviewBtn); skBar->addWidget(skewLoadBtn_);
    skLayout->addLayout(skBar);
    skewTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("模式")), trText(QStringLiteral("表名")), trText(QStringLiteral("分片数")),
                    trText(QStringLiteral("最大行")), trText(QStringLiteral("最小行")), trText(QStringLiteral("倾斜比")), trText(QStringLiteral("建议"))},
        QVector<int>{88, 128, 66, 86, 86, 72, 180}, skewCard);
    skewTable_->setMinimumHeight(96); skLayout->addWidget(skewTable_);

    auto *bloatBar = new QHBoxLayout(); bloatBar->setSpacing(8);
    bloatMinDeadSpin_ = new NumberInput(skewCard); bloatMinDeadSpin_->setRange(0, 100000000); bloatMinDeadSpin_->setValue(100);
    bloatSchemaInput_ = new TextInput(skewCard); bloatSchemaInput_->setPlaceholderText(trText(QStringLiteral("全部模式")));
    bloatBar->addWidget(new QLabel(trText(QStringLiteral("最小死元组")), skewCard)); bloatBar->addWidget(bloatMinDeadSpin_);
    bloatBar->addWidget(new QLabel(trText(QStringLiteral("模式过滤")), skewCard)); bloatBar->addWidget(bloatSchemaInput_, 1);
    bloatLoadBtn_ = new PushButton(trText(QStringLiteral("扫描表膨胀")), skewCard); bloatLoadBtn_->setProperty("primary", true);
    connect(bloatLoadBtn_, &PushButton::clicked, this, [this] { onLoadBloat(); });
    bloatBar->addWidget(bloatLoadBtn_); skLayout->addLayout(bloatBar);
    bloatTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("模式")), trText(QStringLiteral("表名")), trText(QStringLiteral("活元组")),
                    trText(QStringLiteral("死元组")), trText(QStringLiteral("死元组占比")), trText(QStringLiteral("总字节")), trText(QStringLiteral("建议操作"))},
        QVector<int>{86, 124, 82, 82, 86, 98, 180}, skewCard);
    bloatTable_->setMinimumHeight(110); skLayout->addWidget(bloatTable_);
    pageLayout->addWidget(skewCard);

    auto *doltCard = makeCard(container);
    auto *dLayout = makeCardVBox(doltCard);
    dLayout->addWidget(makeSectionTitle(trText(QStringLiteral("Doltgres 版本分支与差异预览")), doltCard));
    auto *dForm = new QHBoxLayout(); dForm->setSpacing(8);
    doltBranchInput_ = new TextInput(QStringLiteral("feature/dba-check"), doltCard);
    doltFromRefInput_ = new TextInput(QStringLiteral("main"), doltCard);
    doltCommitMsgInput_ = new TextInput(QStringLiteral("chore: snapshot"), doltCard);
    dForm->addWidget(new QLabel(trText(QStringLiteral("分支")), doltCard)); dForm->addWidget(doltBranchInput_, 1);
    dForm->addWidget(new QLabel(trText(QStringLiteral("基准")), doltCard)); dForm->addWidget(doltFromRefInput_, 1);
    dForm->addWidget(new QLabel(trText(QStringLiteral("提交说明")), doltCard)); dForm->addWidget(doltCommitMsgInput_, 1);
    dLayout->addLayout(dForm);

    auto *dActions = new QHBoxLayout();
    auto addDoltBtn = [this, doltCard, dActions](const QString &label, CnPgExtDbaDoltAction act) {
        auto *b = new PushButton(label, doltCard);
        connect(b, &PushButton::clicked, this, [this, act] { onPreviewDoltBranchSql(act); });
        dActions->addWidget(b);
    };
    addDoltBtn(trText(QStringLiteral("创建分支 SQL")), CnPgExtDbaDoltAction::BranchCreate);
    addDoltBtn(trText(QStringLiteral("切换分支 SQL")), CnPgExtDbaDoltAction::BranchCheckout);
    addDoltBtn(trText(QStringLiteral("合并分支 SQL")), CnPgExtDbaDoltAction::BranchMerge);
    addDoltBtn(trText(QStringLiteral("差异摘要 SQL")), CnPgExtDbaDoltAction::DiffSummary);
    addDoltBtn(trText(QStringLiteral("提交 SQL")), CnPgExtDbaDoltAction::CommitAll);
    dActions->addStretch(1);
    doltLogLoadBtn_ = new PushButton(trText(QStringLiteral("读取提交日志")), doltCard);
    doltLogLoadBtn_->setEnabled(caps_.hasDoltVersionControl);
    connect(doltLogLoadBtn_, &PushButton::clicked, this, [this] { onLoadDoltLog(); });
    dActions->addWidget(doltLogLoadBtn_);
    dLayout->addLayout(dActions);
    doltLogTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("提交哈希")), trText(QStringLiteral("提交者")), trText(QStringLiteral("邮箱")),
                    trText(QStringLiteral("时间")), trText(QStringLiteral("提交信息"))},
        QVector<int>{130, 100, 140, 140, 200}, doltCard);
    doltLogTable_->setMinimumHeight(96); dLayout->addWidget(doltLogTable_);
    pageLayout->addWidget(doltCard);
    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *CnPgExtToolsDialog::buildSessionsAndLocksPage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(0, 0, 4, 0);
    pageLayout->setSpacing(12);

    // Card 1: Active Sessions
    auto *sessCard = makeCard(container);
    auto *sLayout = new QVBoxLayout(sessCard);
    sLayout->setContentsMargins(16, 16, 16, 16);
    sLayout->setSpacing(10);

    auto *sHeader = new QHBoxLayout();
    auto *sTitle = new QLabel(trText(QStringLiteral("活动会话与长事务（pg_stat_activity）")), sessCard);
    applyRelativeFont(sTitle, 1, true);
    sHeader->addWidget(sTitle);
    sHeader->addStretch(1);
    sessionsActiveOnlyCheck_ = new CheckBox(trText(QStringLiteral("仅活跃会话")), sessCard);
    sessionsActiveOnlyCheck_->setChecked(true);
    auto *sPreviewBtn = new PushButton(trText(QStringLiteral("预览 SQL")), sessCard);
    connect(sPreviewBtn, &PushButton::clicked, this, [this] {
        appendConsole(QStringLiteral("-- Sessions SQL\n") +
                      CnPgExtDbaBuildSessionsSql(profile_.driver, sessionsActiveOnlyCheck_->isChecked()));
        setStatusMessage(trText(QStringLiteral("已生成会话查询 SQL 预览")));
    });
    sessionsLoadBtn_ = new PushButton(trText(QStringLiteral("刷新会话")), sessCard);
    sessionsLoadBtn_->setProperty("primary", true);
    connect(sessionsLoadBtn_, &PushButton::clicked, this, [this] { onLoadSessions(); });
    sHeader->addWidget(sessionsActiveOnlyCheck_);
    sHeader->addWidget(sPreviewBtn);
    sHeader->addWidget(sessionsLoadBtn_);
    sLayout->addLayout(sHeader);

    sessionsTable_ = makeStyledTable(
        QStringList{QStringLiteral("PID"), trText(QStringLiteral("用户")),
                    trText(QStringLiteral("数据库")), trText(QStringLiteral("状态")),
                    trText(QStringLiteral("等待事件")), trText(QStringLiteral("耗时(ms)")),
                    trText(QStringLiteral("SQL 摘要"))},
        QVector<int>{68, 86, 92, 92, 118, 86, 220},
        sessCard);
    sessionsTable_->setMinimumHeight(160);
    connect(sessionsTable_, &QTableWidget::cellClicked, this, [this](int row, int) {
        if (row >= 0 && row < int(sessionEntries_.size()) && targetPidSpin_)
            targetPidSpin_->setValue(int(sessionEntries_.at(row).pid));
    });
    sLayout->addWidget(sessionsTable_);
    pageLayout->addWidget(sessCard);

    // Card 2: Blocking Locks & 2PC Prepared Transactions
    auto *lockCard = makeCard(container);
    auto *lLayout = new QVBoxLayout(lockCard);
    lLayout->setContentsMargins(16, 16, 16, 16);
    lLayout->setSpacing(10);

    auto *lHeader = new QHBoxLayout();
    auto *lTitle = new QLabel(trText(QStringLiteral("锁等待阻塞链与两阶段预备事务")), lockCard);
    applyRelativeFont(lTitle, 1, true);
    lHeader->addWidget(lTitle);
    lHeader->addStretch(1);
    locksLoadBtn_ = new PushButton(trText(QStringLiteral("扫描锁等待")), lockCard);
    locksLoadBtn_->setProperty("primary", true);
    connect(locksLoadBtn_, &PushButton::clicked, this, [this] { onLoadLockWaits(); });
    xactsLoadBtn_ = new PushButton(trText(QStringLiteral("读取预备事务")), lockCard);
    xactsLoadBtn_->setEnabled(caps_.hasPreparedXacts);
    connect(xactsLoadBtn_, &PushButton::clicked, this, [this] { onLoadPreparedXacts(); });
    lHeader->addWidget(locksLoadBtn_);
    lHeader->addWidget(xactsLoadBtn_);
    lLayout->addLayout(lHeader);

    locksTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("阻塞 PID")), trText(QStringLiteral("等待用户")),
                    trText(QStringLiteral("持锁 PIDs")), trText(QStringLiteral("等待类型")),
                    trText(QStringLiteral("等待事件")), trText(QStringLiteral("耗时(ms)")),
                    trText(QStringLiteral("等待 SQL"))},
        QVector<int>{74, 86, 98, 86, 108, 84, 210},
        lockCard);
    locksTable_->setMinimumHeight(120);
    connect(locksTable_, &QTableWidget::cellClicked, this, [this](int row, int) {
        if (row < 0 || row >= int(lockEntries_.size()) || !targetPidSpin_)
            return;
        const QString firstBlocker = lockEntries_.at(row).blockingPids.section(QLatin1Char(','), 0, 0).trimmed();
        const qint64 pid = firstBlocker.toLongLong();
        targetPidSpin_->setValue(int(pid > 0 ? pid : lockEntries_.at(row).blockedPid));
    });
    lLayout->addWidget(locksTable_);

    xactsTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("事务 ID")), QStringLiteral("GID"),
                    trText(QStringLiteral("预备时间")), trText(QStringLiteral("所有者")),
                    trText(QStringLiteral("数据库"))},
        QVector<int>{96, 190, 170, 100, 100},
        lockCard);
    xactsTable_->setMinimumHeight(96);
    lLayout->addWidget(xactsTable_);

    auto *killRow = new QHBoxLayout();
    killRow->setSpacing(8);
    killRow->addWidget(new QLabel(trText(QStringLiteral("目标会话 PID")), lockCard));
    targetPidSpin_ = new NumberInput(lockCard);
    targetPidSpin_->setRange(1, 2147483647);
    targetPidSpin_->setValue(1);
    killRow->addWidget(targetPidSpin_);
    killRow->addStretch(1);
    auto *previewCancelBtn = new PushButton(trText(QStringLiteral("预览取消 SQL")), lockCard);
    connect(previewCancelBtn, &PushButton::clicked, this, [this] { onPreviewControlBackend(false); });
    cancelBackendBtn_ = new PushButton(trText(QStringLiteral("取消查询")), lockCard);
    connect(cancelBackendBtn_, &PushButton::clicked, this, [this] { onControlBackend(false); });
    terminateBackendBtn_ = new PushButton(trText(QStringLiteral("终止会话")), lockCard);
    terminateBackendBtn_->setProperty("primary", true);
    connect(terminateBackendBtn_, &PushButton::clicked, this, [this] { onControlBackend(true); });
    killRow->addWidget(previewCancelBtn);
    killRow->addWidget(cancelBackendBtn_);
    killRow->addWidget(terminateBackendBtn_);
    lLayout->addLayout(killRow);

    pageLayout->addWidget(lockCard);
    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *CnPgExtToolsDialog::buildMaintenanceAndBackupPage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(0, 0, 4, 0);
    pageLayout->setSpacing(12);

    auto *paramsCard = makeCard(container);
    auto *pLayout = makeCardVBox(paramsCard);
    auto *pHeader = new QHBoxLayout();
    pHeader->addWidget(makeSectionTitle(trText(QStringLiteral("关键参数体检")), paramsCard));
    pHeader->addStretch(1);
    auto *pPreviewBtn = new PushButton(trText(QStringLiteral("预览 SQL")), paramsCard);
    connect(pPreviewBtn, &PushButton::clicked, this, [this] {
        appendConsole(QStringLiteral("-- Key Params SQL\n") + CnPgExtDbaBuildKeyParamsSql(profile_.driver));
        setStatusMessage(trText(QStringLiteral("已生成参数查询 SQL 预览")));
    });
    paramsLoadBtn_ = new PushButton(trText(QStringLiteral("采集参数")), paramsCard);
    paramsLoadBtn_->setProperty("primary", true);
    connect(paramsLoadBtn_, &PushButton::clicked, this, [this] { onLoadKeyParams(); });
    pHeader->addWidget(pPreviewBtn); pHeader->addWidget(paramsLoadBtn_);
    pLayout->addLayout(pHeader);
    paramsTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("参数名")), trText(QStringLiteral("当前值")), trText(QStringLiteral("单位")),
                    trText(QStringLiteral("来源")), trText(QStringLiteral("状态")), trText(QStringLiteral("健康建议"))},
        QVector<int>{190, 100, 56, 100, 62, 220}, paramsCard);
    paramsTable_->setMinimumHeight(140);
    pLayout->addWidget(paramsTable_);
    pageLayout->addWidget(paramsCard);

    auto *maintCard = makeCard(container);
    auto *mLayout = makeCardVBox(maintCard);
    mLayout->addWidget(makeSectionTitle(trText(QStringLiteral("例行维护与统计重置")), maintCard));
    auto *mForm = new QFormLayout();
    mForm->setHorizontalSpacing(12); mForm->setVerticalSpacing(8);
    maintActionSelect_ = new Select(maintCard);
    maintActionSelect_->addItem(trText(QStringLiteral("VACUUM (ANALYZE, VERBOSE)")), int(CnPgExtDbaMaintenanceAction::VacuumAnalyzeVerbose));
    maintActionSelect_->addItem(trText(QStringLiteral("VACUUM (FULL, ANALYZE)")), int(CnPgExtDbaMaintenanceAction::VacuumFull));
    maintActionSelect_->addItem(trText(QStringLiteral("ANALYZE")), int(CnPgExtDbaMaintenanceAction::Analyze));
    maintActionSelect_->addItem(trText(QStringLiteral("REINDEX TABLE")), int(CnPgExtDbaMaintenanceAction::ReindexTable));
    maintActionSelect_->addItem(trText(QStringLiteral("REINDEX DATABASE")), int(CnPgExtDbaMaintenanceAction::ReindexDatabase));
    maintActionSelect_->addItem(trText(QStringLiteral("CHECKPOINT")), int(CnPgExtDbaMaintenanceAction::Checkpoint));
    maintActionSelect_->addItem(trText(QStringLiteral("重置 pg_stat_statements")), int(CnPgExtDbaMaintenanceAction::ResetStatStatements));
    if (caps_.hasDoltVersionControl)
        maintActionSelect_->addItem(trText(QStringLiteral("CALL dolt_commit")), int(CnPgExtDbaMaintenanceAction::DoltCommit));
    mForm->addRow(trText(QStringLiteral("维护动作")), maintActionSelect_);

    auto *targetRow = new QHBoxLayout();
    maintSchemaInput_ = new TextInput(QStringLiteral("public"), maintCard);
    maintTableInput_ = new TextInput(maintCard);
    maintTableInput_->setPlaceholderText(trText(QStringLiteral("留空表示整库（REINDEX TABLE 必填）")));
    targetRow->addWidget(maintSchemaInput_, 1); targetRow->addWidget(new QLabel(trText(QStringLiteral("表或库名")), maintCard)); targetRow->addWidget(maintTableInput_, 2);
    mForm->addRow(trText(QStringLiteral("目标模式")), targetRow);
    maintMsgInput_ = new TextInput(QStringLiteral("chore: dba snapshot"), maintCard);
    mForm->addRow(trText(QStringLiteral("提交说明")), maintMsgInput_);
    mLayout->addLayout(mForm);

    auto *mActions = new QHBoxLayout();
    mActions->addStretch(1);
    auto *mPreviewBtn = new PushButton(trText(QStringLiteral("预览 SQL")), maintCard);
    connect(mPreviewBtn, &PushButton::clicked, this, [this] { onPreviewMaintenanceSql(); });
    maintExecBtn_ = new PushButton(trText(QStringLiteral("执行维护")), maintCard);
    maintExecBtn_->setProperty("primary", true);
    connect(maintExecBtn_, &PushButton::clicked, this, [this] { onExecuteMaintenanceSql(); });
    mActions->addWidget(mPreviewBtn); mActions->addWidget(maintExecBtn_);
    mLayout->addLayout(mActions);
    pageLayout->addWidget(maintCard);

    auto *bkCard = makeCard(container);
    auto *bLayout = makeCardVBox(bkCard);
    bLayout->addWidget(makeSectionTitle(trText(QStringLiteral("脱敏备份命令向导")), bkCard));
    auto *secNote = new QLabel(trText(QStringLiteral("安全说明：所有备份命令均采用 -W 交互或 <PASSWORD> 环境变量占位符，绝不包含明文密码。")), bkCard);
    secNote->setProperty("muted", true); secNote->setWordWrap(true);
    bLayout->addWidget(secNote);

    auto *bForm = new QFormLayout();
    bForm->setHorizontalSpacing(12); bForm->setVerticalSpacing(8);
    backupToolSelect_ = new Select(bkCard);
    backupToolSelect_->addItem(trText(QStringLiteral("自动匹配引擎默认工具")), int(CnPgExtDbaBackupTool::Auto));
    backupToolSelect_->addItem(QStringLiteral("pg_dump"), int(CnPgExtDbaBackupTool::PgDump));
    backupToolSelect_->addItem(QStringLiteral("pg_basebackup"), int(CnPgExtDbaBackupTool::PgBaseBackup));
    backupToolSelect_->addItem(QStringLiteral("gs_dump (Vastbase)"), int(CnPgExtDbaBackupTool::GsDump));
    backupToolSelect_->addItem(QStringLiteral("gpbackup (Cloudberry)"), int(CnPgExtDbaBackupTool::GpBackup));
    bForm->addRow(trText(QStringLiteral("备份工具")), backupToolSelect_);

    const QString defaultHost = profile_.host.trimmed().isEmpty() ? QStringLiteral("127.0.0.1") : profile_.host.trimmed();
    const int defaultPort = (profile_.port >= 1 && profile_.port <= 65535) ? profile_.port : 5432;
    const QString defaultUser = profile_.user.trimmed().isEmpty() ? QStringLiteral("postgres") : profile_.user.trimmed();
    const QString defaultDb = profile_.database.trimmed().isEmpty() ? QStringLiteral("postgres") : profile_.database.trimmed();

    auto *hostRow = new QHBoxLayout();
    backupHostInput_ = new TextInput(defaultHost, bkCard);
    backupPortSpin_ = new NumberInput(bkCard); backupPortSpin_->setRange(1, 65535); backupPortSpin_->setValue(defaultPort);
    hostRow->addWidget(backupHostInput_, 3); hostRow->addWidget(new QLabel(trText(QStringLiteral("端口")), bkCard)); hostRow->addWidget(backupPortSpin_, 1);
    bForm->addRow(trText(QStringLiteral("主机地址")), hostRow);

    auto *userRow = new QHBoxLayout();
    backupUserInput_ = new TextInput(defaultUser, bkCard); backupDbInput_ = new TextInput(defaultDb, bkCard);
    userRow->addWidget(backupUserInput_, 1); userRow->addWidget(new QLabel(trText(QStringLiteral("数据库")), bkCard)); userRow->addWidget(backupDbInput_, 1);
    bForm->addRow(trText(QStringLiteral("用户名")), userRow);

    auto *schemaRow = new QHBoxLayout();
    backupSchemaInput_ = new TextInput(bkCard); backupSchemaInput_->setPlaceholderText(trText(QStringLiteral("留空表示整库")));
    backupFormatSelect_ = new Select(bkCard);
    backupFormatSelect_->addItem(trText(QStringLiteral("自定义 (-F c)")), int(CnPgExtDbaDumpFormat::Custom));
    backupFormatSelect_->addItem(trText(QStringLiteral("纯文本 (-F p)")), int(CnPgExtDbaDumpFormat::Plain));
    backupFormatSelect_->addItem(trText(QStringLiteral("目录并发 (-F d)")), int(CnPgExtDbaDumpFormat::Directory));
    backupFormatSelect_->addItem(trText(QStringLiteral("归档包 (-F t)")), int(CnPgExtDbaDumpFormat::Tar));
    schemaRow->addWidget(backupSchemaInput_, 1); schemaRow->addWidget(new QLabel(trText(QStringLiteral("格式")), bkCard)); schemaRow->addWidget(backupFormatSelect_, 1);
    bForm->addRow(trText(QStringLiteral("模式名称")), schemaRow);

    auto *pathRow = new QHBoxLayout();
    backupPathInput_ = new TextInput(QStringLiteral("/backup/%1.dmp").arg(defaultDb), bkCard);
    backupJobsSpin_ = new NumberInput(bkCard); backupJobsSpin_->setRange(1, 64); backupJobsSpin_->setValue(1);
    pathRow->addWidget(backupPathInput_, 3); pathRow->addWidget(new QLabel(trText(QStringLiteral("并发")), bkCard)); pathRow->addWidget(backupJobsSpin_, 1);
    bForm->addRow(trText(QStringLiteral("输出路径")), pathRow);

    auto *optRow = new QHBoxLayout(); optRow->setSpacing(14);
    backupSchemaOnlyCheck_ = new CheckBox(trText(QStringLiteral("仅结构")), bkCard);
    backupDataOnlyCheck_ = new CheckBox(trText(QStringLiteral("仅数据")), bkCard);
    backupCleanCheck_ = new CheckBox(trText(QStringLiteral("清理重建")), bkCard);
    optRow->addWidget(backupSchemaOnlyCheck_); optRow->addWidget(backupDataOnlyCheck_); optRow->addWidget(backupCleanCheck_); optRow->addStretch(1);
    bForm->addRow(trText(QStringLiteral("选项")), optRow);
    bLayout->addLayout(bForm);

    auto *bActions = new QHBoxLayout(); bActions->addStretch(1);
    backupCopyBtn_ = new PushButton(trText(QStringLiteral("复制最新命令")), bkCard);
    connect(backupCopyBtn_, &PushButton::clicked, this, [this] { onCopyLastCommand(); });
    backupGenBtn_ = new PushButton(trText(QStringLiteral("生成备份命令")), bkCard);
    backupGenBtn_->setProperty("primary", true);
    connect(backupGenBtn_, &PushButton::clicked, this, [this] { previewBackupCommand(); });
    bActions->addWidget(backupCopyBtn_); bActions->addWidget(backupGenBtn_);
    bLayout->addLayout(bActions);
    pageLayout->addWidget(bkCard);
    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *CnPgExtToolsDialog::buildConsoleCard() {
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
    consoleOutput_->setObjectName(QStringLiteral("cnPgExtConsole"));
    consoleOutput_->setReadOnly(true);
    consoleOutput_->setProperty("i18nSkip", true);
    consoleOutput_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    layout->addWidget(consoleOutput_, 1);
    return card;
}

QWidget *CnPgExtToolsDialog::buildFooterBar() {
    auto *bar = new QWidget(this);
    auto *layout = new QHBoxLayout(bar);
    layout->setContentsMargins(2, 0, 2, 0);
    layout->setSpacing(8);

    footerStatus_ = new SingleLineStatusLabel(bar);
    footerStatus_->setObjectName(QStringLiteral("cnPgExtFooterStatus"));
    footerStatus_->setProperty("i18nSkip", true);
    layout->addWidget(footerStatus_, 1);

    cancelBtn_ = new PushButton(trText(QStringLiteral("取消任务")), bar);
    cancelBtn_->setObjectName(QStringLiteral("cnPgExtCancelBtn"));
    cancelBtn_->setEnabled(false);
    connect(cancelBtn_, &PushButton::clicked, this, [this] { cancelActiveTask(); });
    layout->addWidget(cancelBtn_);

    closeBtn_ = new PushButton(trText(QStringLiteral("关闭")), bar);
    closeBtn_->setObjectName(QStringLiteral("cnPgExtCloseBtn"));
    connect(closeBtn_, &PushButton::clicked, this, &QDialog::close);
    layout->addWidget(closeBtn_);
    return bar;
}

void CnPgExtToolsDialog::refreshThemeStyles() {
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

void CnPgExtToolsDialog::switchToPage(int index) {
    if (!sidebar_ || !pages_)
        return;
    if (index >= 0 && index < pages_->count()) {
        sidebar_->setCurrentRow(index);
        pages_->setCurrentIndex(index);
    }
}

int CnPgExtToolsDialog::currentPageIndex() const {
    return pages_ ? pages_->currentIndex() : -1;
}

QString CnPgExtToolsDialog::consoleText() const {
    return consoleOutput_ ? consoleOutput_->toPlainText() : QString{};
}

QString CnPgExtToolsDialog::headerTitleText() const {
    return headerTitleLabel_ ? headerTitleLabel_->text() : QString{};
}

QString CnPgExtToolsDialog::headerEngineBadgeText() const {
    return engineBadge_ ? engineBadge_->text() : QString{};
}

void CnPgExtToolsDialog::appendConsole(const QString &text) {
    if (!consoleOutput_)
        return;
    if (!consoleOutput_->toPlainText().isEmpty())
        consoleOutput_->appendPlainText(QString{});
    consoleOutput_->appendPlainText(CnPgExtDbaRedactText(text));
}

void CnPgExtToolsDialog::setStatusMessage(const QString &text, const QString &tone) {
    if (footerStatus_) {
        footerStatus_->setText(text);
        setStatusLabelTone(footerStatus_, tone);
    }
}

void CnPgExtToolsDialog::setHeaderBadge(const QString &text, const QString &kind) {
    if (!statusBadge_)
        return;
    statusBadge_->setText(text);
    statusBadge_->setProperty("badgeKind", kind);
    if (auto *st = statusBadge_->style()) {
        st->unpolish(statusBadge_);
        st->polish(statusBadge_);
    }
}

void CnPgExtToolsDialog::setBusy(bool busy, const QString &message) {
    busy_ = busy;
    if (cancelBtn_)
        cancelBtn_->setEnabled(busy);
    PushButton *const actionButtons[] = {
        refreshStatusBtn_, ovLoadBtn_, nodesLoadBtn_, tsLoadBtn_, dbSizeLoadBtn_,
        bloatLoadBtn_, sessionsLoadBtn_, locksLoadBtn_, cancelBackendBtn_,
        terminateBackendBtn_, paramsLoadBtn_, maintExecBtn_
    };
    for (PushButton *btn : actionButtons) {
        if (btn)
            btn->setEnabled(!busy);
    }
    if (replLoadBtn_)
        replLoadBtn_->setEnabled(!busy && !caps_.hasDoltVersionControl);
    if (slotsLoadBtn_)
        slotsLoadBtn_->setEnabled(!busy && caps_.hasReplicationSlots);
    if (skewLoadBtn_)
        skewLoadBtn_->setEnabled(!busy && caps_.hasDistributionSkew);
    if (doltLogLoadBtn_)
        doltLogLoadBtn_->setEnabled(!busy && caps_.hasDoltVersionControl);
    if (xactsLoadBtn_)
        xactsLoadBtn_->setEnabled(!busy && caps_.hasPreparedXacts);

    if (busy) {
        setHeaderBadge(trText(QStringLiteral("执行中")), QStringLiteral("warning"));
        if (!message.isEmpty())
            setStatusMessage(message);
    }
}

void CnPgExtToolsDialog::cancelActiveTask() {
    if (activeCancel_) {
        activeCancel_->store(true);
        setStatusMessage(trText(QStringLiteral("正在取消任务")), QStringLiteral("warning"));
    }
}

void CnPgExtToolsDialog::startWorker(
    const QString &taskLabel,
    std::function<void(const Cancellation &, QPointer<CnPgExtToolsDialog>)> task) {
    if (busy_) {
        setStatusMessage(trText(QStringLiteral("已有后台任务正在运行")), QStringLiteral("warning"));
        return;
    }
    activeCancel_ = cancellation();
    const Cancellation cancel = activeCancel_;
    QPointer<CnPgExtToolsDialog> self(this);
    setBusy(true, taskLabel);

    QThread *thread = QThread::create([cancel, self, task = std::move(task)] {
        try {
            task(cancel, self);
        } catch (const std::exception &e) {
            const QString err = CnPgExtDbaRedactText(QString::fromUtf8(e.what()));
            if (!self.isNull()) {
                QMetaObject::invokeMethod(self.data(), [self, err] {
                    if (self.isNull())
                        return;
                    self->finishWorkerWithError(err);
                }, Qt::QueuedConnection);
            }
        } catch (...) {
            if (!self.isNull()) {
                QMetaObject::invokeMethod(self.data(), [self] {
                    if (self.isNull())
                        return;
                    self->finishWorkerWithError(trText(QStringLiteral("任务执行发生未知异常")));
                }, Qt::QueuedConnection);
            }
        }
    });
    activeThread_ = thread;
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->start();
}

void CnPgExtToolsDialog::finishWorkerWithError(const QString &error) {
    appendConsole(error);
    setHeaderBadge(trText(QStringLiteral("失败")), QStringLiteral("danger"));
    setStatusMessage(error, QStringLiteral("danger"));
    setBusy(false);
}

void CnPgExtToolsDialog::runSqlAction(const QString &taskLabel,
                                      const QString &sql,
                                      const QString &okBadge) {
    appendConsole(sql);
    const ConnectionProfile prof = profile_;
    startWorker(taskLabel, [prof, sql, okBadge](const Cancellation &cancel, QPointer<CnPgExtToolsDialog> self) {
        const QueryResult res = CnPgExtDbaExecuteSql(prof, sql, cancel);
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

CnPgExtDbaBackupOptions CnPgExtToolsDialog::collectBackupOptions() const {
    CnPgExtDbaBackupOptions opt;
    opt.kind = profile_.driver;
    opt.tool = static_cast<CnPgExtDbaBackupTool>(backupToolSelect_->currentData().toInt());
    opt.host = backupHostInput_->text().trimmed();
    opt.port = backupPortSpin_->value();
    opt.user = backupUserInput_->text().trimmed();
    opt.database = backupDbInput_->text().trimmed();
    opt.schema = backupSchemaInput_->text().trimmed();
    opt.format = static_cast<CnPgExtDbaDumpFormat>(backupFormatSelect_->currentData().toInt());
    opt.outputPath = backupPathInput_->text().trimmed();
    opt.jobs = backupJobsSpin_->value();
    opt.schemaOnly = backupSchemaOnlyCheck_->isChecked();
    opt.dataOnly = backupDataOnlyCheck_->isChecked();
    opt.clean = backupCleanCheck_->isChecked();
    return opt;
}

void CnPgExtToolsDialog::previewOverviewSql() {
    appendConsole(QStringLiteral("-- Overview & Compatibility SQL\n") +
                  CnPgExtDbaBuildOverviewSql(profile_.driver) + QLatin1Char('\n') +
                  CnPgExtDbaBuildCompatModeSql(profile_.driver));
    setStatusMessage(trText(QStringLiteral("已生成概览与兼容模式 SQL 预览")));
}

void CnPgExtToolsDialog::previewClusterNodesSql() {
    appendConsole(QStringLiteral("-- Cluster Nodes / Branches SQL\n") +
                  CnPgExtDbaBuildClusterNodesSql(profile_.driver));
    setStatusMessage(trText(QStringLiteral("已生成集群节点 SQL 预览")));
}

void CnPgExtToolsDialog::previewBackupCommand() {
    try {
        const QString cmd = CnPgExtDbaBuildBackupCommand(collectBackupOptions());
        lastGeneratedCommand_ = cmd;
        appendConsole(QStringLiteral("-- Redacted Backup Command\n") + cmd);
        setStatusMessage(trText(QStringLiteral("已生成脱敏备份命令")));
    } catch (const std::exception &e) {
        const QString msg = QString::fromUtf8(e.what());
        appendConsole(trText(QStringLiteral("参数校验失败：%1")).arg(msg));
        setStatusMessage(msg, QStringLiteral("danger"));
    }
}

void CnPgExtToolsDialog::onRefreshStatus() { onLoadOverview(); }

void CnPgExtToolsDialog::onLoadOverview() {
    const ConnectionProfile prof = profile_;
    runFetchTask(trText(QStringLiteral("正在检测实例概览与兼容模式")),
                 QStringLiteral("-- Overview\n") + CnPgExtDbaBuildOverviewSql(prof.driver),
                 [prof](const Cancellation &c, QString *e) { return CnPgExtDbaFetchOverview(prof, c, e); },
                 [this](const CnPgExtDbaOverviewInfo &info) {
                     populateOverview(info);
                     setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                     setStatusMessage(trText(QStringLiteral("概览检测完成")));
                 });
}

void CnPgExtToolsDialog::onLoadClusterNodes() {
    const ConnectionProfile prof = profile_;
    runFetchTask(trText(QStringLiteral("正在读取集群节点")),
                 QStringLiteral("-- Cluster Nodes\n") + CnPgExtDbaBuildClusterNodesSql(prof.driver),
                 [prof](const Cancellation &c, QString *e) { return CnPgExtDbaFetchClusterNodes(prof, 200, c, e); },
                 [this](const QVector<CnPgExtDbaClusterNode> &rows) {
                     populateClusterNodesTable(rows);
                     setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                     setStatusMessage(trText(QStringLiteral("已读取 %1 个节点")).arg(int(rows.size())));
                 });
}

void CnPgExtToolsDialog::onLoadReplication() {
    const ConnectionProfile prof = profile_;
    runFetchTask(trText(QStringLiteral("正在读取流复制状态")),
                 QStringLiteral("-- Replication\n") + CnPgExtDbaBuildReplicationSql(prof.driver),
                 [prof](const Cancellation &c, QString *e) { return CnPgExtDbaFetchReplication(prof, 100, c, e); },
                 [this](const QVector<CnPgExtDbaReplicationEntry> &rows) {
                     populateReplicationTable(rows);
                     setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                     setStatusMessage(trText(QStringLiteral("已读取 %1 条复制通道")).arg(int(rows.size())));
                 });
}

void CnPgExtToolsDialog::onLoadReplicationSlots() {
    const ConnectionProfile prof = profile_;
    runFetchTask(trText(QStringLiteral("正在读取复制槽")),
                 QStringLiteral("-- Replication Slots\n") + CnPgExtDbaBuildReplicationSlotsSql(prof.driver),
                 [prof](const Cancellation &c, QString *e) { return CnPgExtDbaFetchReplicationSlots(prof, 100, c, e); },
                 [this](const QVector<CnPgExtDbaReplicationSlot> &rows) {
                     populateSlotsTable(rows);
                     setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                     setStatusMessage(trText(QStringLiteral("已读取 %1 个复制槽")).arg(int(rows.size())));
                 });
}

void CnPgExtToolsDialog::onLoadTablespaces() {
    const ConnectionProfile prof = profile_;
    runFetchTask(trText(QStringLiteral("正在读取表空间")),
                 QStringLiteral("-- Tablespaces\n") + CnPgExtDbaBuildTablespacesSql(prof.driver),
                 [prof](const Cancellation &c, QString *e) { return CnPgExtDbaFetchTablespaces(prof, 100, c, e); },
                 [this](const QVector<CnPgExtDbaTablespaceInfo> &rows) {
                     populateTablespacesTable(rows);
                     setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                     setStatusMessage(trText(QStringLiteral("已读取 %1 个表空间")).arg(int(rows.size())));
                 });
}

void CnPgExtToolsDialog::onLoadDatabaseSizes() {
    const ConnectionProfile prof = profile_;
    runFetchTask(trText(QStringLiteral("正在读取数据库容量")),
                 QStringLiteral("-- Database Sizes\n") + CnPgExtDbaBuildDatabaseSizesSql(prof.driver),
                 [prof](const Cancellation &c, QString *e) { return CnPgExtDbaFetchDatabaseSizes(prof, 100, c, e); },
                 [this](const QVector<CnPgExtDbaDatabaseSizeInfo> &rows) {
                     populateDbSizesTable(rows);
                     setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                     setStatusMessage(trText(QStringLiteral("已读取 %1 个数据库")).arg(int(rows.size())));
                 });
}

void CnPgExtToolsDialog::onPreviewSkewSql() {
    try {
        appendConsole(QStringLiteral("-- Distribution Skew SQL\n") +
                      CnPgExtDbaBuildDistributionSkewSql(profile_.driver, skewSchemaInput_->text(), skewTableInput_->text()));
        setStatusMessage(trText(QStringLiteral("已生成分布倾斜 SQL 预览")));
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void CnPgExtToolsDialog::onLoadSkew() {
    const QString schema = skewSchemaInput_->text().trimmed();
    const QString table = skewTableInput_->text().trimmed();
    QString sql;
    try {
        sql = QStringLiteral("-- Distribution Skew\n") + CnPgExtDbaBuildDistributionSkewSql(profile_.driver, schema, table);
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
        return;
    }
    const ConnectionProfile prof = profile_;
    runFetchTask(trText(QStringLiteral("正在检查分布倾斜")), sql,
                 [prof, schema, table](const Cancellation &c, QString *e) { return CnPgExtDbaFetchSkew(prof, schema, table, 100, c, e); },
                 [this](const QVector<CnPgExtDbaSkewInfo> &rows) {
                     populateSkewTable(rows);
                     setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                     setStatusMessage(trText(QStringLiteral("已读取 %1 条倾斜记录")).arg(int(rows.size())));
                 });
}

void CnPgExtToolsDialog::onLoadBloat() {
    const qint64 minDead = bloatMinDeadSpin_ ? bloatMinDeadSpin_->value() : 0;
    const QString schema = bloatSchemaInput_ ? bloatSchemaInput_->text().trimmed() : QString{};
    const ConnectionProfile prof = profile_;
    runFetchTask(trText(QStringLiteral("正在扫描表膨胀")),
                 QStringLiteral("-- Bloat Check\n") + CnPgExtDbaBuildBloatCheckSql(prof.driver, minDead, schema),
                 [prof, minDead, schema](const Cancellation &c, QString *e) { return CnPgExtDbaFetchBloat(prof, minDead, schema, 100, c, e); },
                 [this](const QVector<CnPgExtDbaBloatEntry> &rows) {
                     populateBloatTable(rows);
                     setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                     setStatusMessage(trText(QStringLiteral("发现 %1 张待关注表")).arg(int(rows.size())));
                 });
}

void CnPgExtToolsDialog::onPreviewDoltBranchSql(CnPgExtDbaDoltAction action) {
    try {
        appendConsole(QStringLiteral("-- Doltgres Branch SQL\n") +
                      CnPgExtDbaBuildDoltBranchSql(action, doltBranchInput_->text(), doltFromRefInput_->text(), doltCommitMsgInput_->text()));
        setStatusMessage(trText(QStringLiteral("已生成 Doltgres 分支 SQL 预览")));
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void CnPgExtToolsDialog::onLoadDoltLog() {
    const ConnectionProfile prof = profile_;
    runFetchTask(trText(QStringLiteral("正在读取 Doltgres 提交日志")),
                 QStringLiteral("-- Doltgres Log\n") + CnPgExtDbaBuildDoltLogSql(50),
                 [prof](const Cancellation &c, QString *e) { return CnPgExtDbaFetchDoltLog(prof, 50, c, e); },
                 [this](const QVector<CnPgExtDbaDoltLogEntry> &rows) {
                     populateDoltLogTable(rows);
                     setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                     setStatusMessage(trText(QStringLiteral("已读取 %1 条提交记录")).arg(int(rows.size())));
                 });
}

void CnPgExtToolsDialog::onLoadSessions() {
    const bool activeOnly = sessionsActiveOnlyCheck_ && sessionsActiveOnlyCheck_->isChecked();
    const ConnectionProfile prof = profile_;
    runFetchTask(trText(QStringLiteral("正在读取会话列表")),
                 QStringLiteral("-- Sessions\n") + CnPgExtDbaBuildSessionsSql(prof.driver, activeOnly),
                 [prof, activeOnly](const Cancellation &c, QString *e) { return CnPgExtDbaFetchSessions(prof, activeOnly, 100, c, e); },
                 [this](const QVector<CnPgExtDbaSessionEntry> &rows) {
                     sessionEntries_ = rows;
                     populateSessionsTable(rows);
                     setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                     setStatusMessage(trText(QStringLiteral("已读取 %1 条会话")).arg(int(rows.size())));
                 });
}

void CnPgExtToolsDialog::onLoadLockWaits() {
    const ConnectionProfile prof = profile_;
    runFetchTask(trText(QStringLiteral("正在扫描锁等待")),
                 QStringLiteral("-- Lock Waits\n") + CnPgExtDbaBuildLockWaitsSql(prof.driver),
                 [prof](const Cancellation &c, QString *e) { return CnPgExtDbaFetchLockWaits(prof, 100, c, e); },
                 [this](const QVector<CnPgExtDbaLockWaitEntry> &rows) {
                     lockEntries_ = rows;
                     populateLockWaitsTable(rows);
                     setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                     setStatusMessage(trText(QStringLiteral("发现 %1 条锁等待")).arg(int(rows.size())));
                 });
}

void CnPgExtToolsDialog::onLoadPreparedXacts() {
    const ConnectionProfile prof = profile_;
    runFetchTask(trText(QStringLiteral("正在读取预备事务")),
                 QStringLiteral("-- Prepared Xacts\n") + CnPgExtDbaBuildPreparedXactsSql(prof.driver),
                 [prof](const Cancellation &c, QString *e) { return CnPgExtDbaFetchPreparedXacts(prof, 100, c, e); },
                 [this](const QVector<CnPgExtDbaPreparedXactEntry> &rows) {
                     populatePreparedXactsTable(rows);
                     setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                     setStatusMessage(trText(QStringLiteral("发现 %1 个预备事务")).arg(int(rows.size())));
                 });
}

void CnPgExtToolsDialog::onPreviewControlBackend(bool terminate) {
    const qint64 pid = targetPidSpin_ ? targetPidSpin_->value() : 0;
    try {
        appendConsole(QStringLiteral("-- Backend Control Preview\n") +
                      (terminate ? CnPgExtDbaBuildTerminateBackendSql(pid) : CnPgExtDbaBuildCancelBackendSql(pid)));
        setStatusMessage(trText(QStringLiteral("已生成会话控制 SQL 预览")));
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void CnPgExtToolsDialog::onControlBackend(bool terminate) {
    const qint64 pid = targetPidSpin_ ? targetPidSpin_->value() : 0;
    try {
        runSqlAction(terminate ? trText(QStringLiteral("正在终止目标会话")) : trText(QStringLiteral("正在取消目标查询")),
                     terminate ? CnPgExtDbaBuildTerminateBackendSql(pid) : CnPgExtDbaBuildCancelBackendSql(pid),
                     trText(QStringLiteral("完成")));
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void CnPgExtToolsDialog::onLoadKeyParams() {
    const ConnectionProfile prof = profile_;
    runFetchTask(trText(QStringLiteral("正在采集关键参数")),
                 QStringLiteral("-- Key Params\n") + CnPgExtDbaBuildKeyParamsSql(prof.driver),
                 [prof](const Cancellation &c, QString *e) { return CnPgExtDbaFetchKeyParams(prof, 100, c, e); },
                 [this](const QVector<CnPgExtDbaParamEntry> &rows) {
                     populateParamsTable(rows);
                     setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                     setStatusMessage(trText(QStringLiteral("已采集 %1 项参数")).arg(int(rows.size())));
                 });
}

void CnPgExtToolsDialog::onPreviewMaintenanceSql() {
    try {
        const auto action = static_cast<CnPgExtDbaMaintenanceAction>(maintActionSelect_->currentData().toInt());
        const QString sql = CnPgExtDbaBuildMaintenanceSql(
            profile_.driver, action, maintSchemaInput_->text(), maintTableInput_->text(), maintMsgInput_->text());
        appendConsole(QStringLiteral("-- Maintenance SQL\n") + sql);
        setStatusMessage(trText(QStringLiteral("已生成维护 SQL 预览")));
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void CnPgExtToolsDialog::onExecuteMaintenanceSql() {
    try {
        const auto action = static_cast<CnPgExtDbaMaintenanceAction>(maintActionSelect_->currentData().toInt());
        const QString sql = CnPgExtDbaBuildMaintenanceSql(
            profile_.driver, action, maintSchemaInput_->text(), maintTableInput_->text(), maintMsgInput_->text());
        runSqlAction(trText(QStringLiteral("正在执行维护命令")), sql, trText(QStringLiteral("完成")));
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void CnPgExtToolsDialog::onCopyLastCommand() {
    if (lastGeneratedCommand_.isEmpty()) {
        setStatusMessage(trText(QStringLiteral("请先生成备份命令")), QStringLiteral("warning"));
        return;
    }
    if (auto *cb = QApplication::clipboard())
        cb->setText(lastGeneratedCommand_);
    setStatusMessage(trText(QStringLiteral("已复制最新命令到剪贴板")));
}

void CnPgExtToolsDialog::populateOverview(const CnPgExtDbaOverviewInfo &info) {
    auto set = [](QLabel *l, const QString &v) { if (l) l->setText(v.isEmpty() ? QStringLiteral("-") : v); };
    set(ovVersionVal_, info.version); set(ovDbVal_, info.currentDatabase);
    set(ovCompatVal_, info.compatibilityMode); set(ovHaRoleVal_, info.haRole); set(ovExtVal_, info.extensionSummary);
}

void CnPgExtToolsDialog::populateClusterNodesTable(const QVector<CnPgExtDbaClusterNode> &nodes) {
    nodesTable_->setRowCount(int(nodes.size()));
    for (int r = 0; r < int(nodes.size()); ++r) {
        const auto &n = nodes.at(r);
        setRow(nodesTable_, r, QStringList{n.nodeId, n.role, n.content, n.status, n.hostname, QString::number(n.port), n.details},
               QVector<int>{0, 1, 0, 1, 0, 2, 0});
    }
}

void CnPgExtToolsDialog::populateReplicationTable(const QVector<CnPgExtDbaReplicationEntry> &items) {
    replTable_->setRowCount(int(items.size()));
    for (int r = 0; r < int(items.size()); ++r) {
        const auto &e = items.at(r);
        setRow(replTable_, r, QStringList{QString::number(e.pid), e.applicationName, e.clientAddr, e.state, e.syncState, e.replayLag, e.sentLsn, e.replayLsn},
               QVector<int>{2, 0, 0, 1, 1, 2, 0, 0});
    }
}

void CnPgExtToolsDialog::populateSlotsTable(const QVector<CnPgExtDbaReplicationSlot> &items) {
    slotsTable_->setRowCount(int(items.size()));
    for (int r = 0; r < int(items.size()); ++r) {
        const auto &s = items.at(r);
        setRow(slotsTable_, r, QStringList{s.slotName, s.slotType, s.database, s.active ? trText(QStringLiteral("活跃")) : trText(QStringLiteral("空闲")),
                                           QString::number(s.activePid), s.restartLsn, s.confirmedFlushLsn},
               QVector<int>{0, 1, 0, 1, 2, 0, 0});
    }
}

void CnPgExtToolsDialog::populateTablespacesTable(const QVector<CnPgExtDbaTablespaceInfo> &items) {
    tsTable_->setRowCount(int(items.size()));
    for (int r = 0; r < int(items.size()); ++r) {
        const auto &t = items.at(r);
        setRow(tsTable_, r, QStringList{t.name, t.owner, t.location, QString::number(t.sizeBytes), t.sizePretty},
               QVector<int>{0, 0, 0, 2, 2});
    }
}

void CnPgExtToolsDialog::populateDbSizesTable(const QVector<CnPgExtDbaDatabaseSizeInfo> &items) {
    dbSizeTable_->setRowCount(int(items.size()));
    for (int r = 0; r < int(items.size()); ++r) {
        const auto &d = items.at(r);
        setRow(dbSizeTable_, r, QStringList{d.name, d.owner, d.encoding, QString::number(d.sizeBytes), d.sizePretty},
               QVector<int>{0, 0, 1, 2, 2});
    }
}

void CnPgExtToolsDialog::populateSkewTable(const QVector<CnPgExtDbaSkewInfo> &items) {
    skewTable_->setRowCount(int(items.size()));
    for (int r = 0; r < int(items.size()); ++r) {
        const auto &s = items.at(r);
        setRow(skewTable_, r, QStringList{s.schemaName, s.tableName, QString::number(s.nodeCount), QString::number(s.maxRows),
                                          QString::number(s.minRows), QString::number(s.skewRatio, 'f', 2), s.recommendation},
               QVector<int>{0, 0, 2, 2, 2, 2, 0});
    }
}

void CnPgExtToolsDialog::populateBloatTable(const QVector<CnPgExtDbaBloatEntry> &items) {
    bloatTable_->setRowCount(int(items.size()));
    for (int r = 0; r < int(items.size()); ++r) {
        const auto &b = items.at(r);
        setRow(bloatTable_, r, QStringList{b.schemaName, b.tableName, QString::number(b.liveTuples), QString::number(b.deadTuples),
                                           QString::number(b.deadRatioPercent, 'f', 2) + QLatin1Char('%'), QString::number(b.totalSizeBytes), b.recommendedAction},
               QVector<int>{0, 0, 2, 2, 2, 2, 0});
    }
}

void CnPgExtToolsDialog::populateDoltLogTable(const QVector<CnPgExtDbaDoltLogEntry> &items) {
    doltLogTable_->setRowCount(int(items.size()));
    for (int r = 0; r < int(items.size()); ++r) {
        const auto &e = items.at(r);
        setRow(doltLogTable_, r, QStringList{e.commitHash, e.committer, e.email, e.date, e.message});
    }
}

void CnPgExtToolsDialog::populateSessionsTable(const QVector<CnPgExtDbaSessionEntry> &items) {
    sessionsTable_->setRowCount(int(items.size()));
    for (int r = 0; r < int(items.size()); ++r) {
        const auto &s = items.at(r);
        setRow(sessionsTable_, r, QStringList{QString::number(s.pid), s.userName, s.database, s.state, s.waitEvent,
                                              QString::number(s.durationMs, 'f', 2), s.query.simplified().left(160)},
               QVector<int>{2, 0, 0, 1, 0, 2, 0});
    }
}

void CnPgExtToolsDialog::populateLockWaitsTable(const QVector<CnPgExtDbaLockWaitEntry> &items) {
    locksTable_->setRowCount(int(items.size()));
    for (int r = 0; r < int(items.size()); ++r) {
        const auto &e = items.at(r);
        setRow(locksTable_, r, QStringList{QString::number(e.blockedPid), e.blockedUser, e.blockingPids, e.waitEventType,
                                           e.waitEvent, QString::number(e.durationMs, 'f', 2), e.blockedQuery.simplified().left(140)},
               QVector<int>{2, 0, 0, 1, 0, 2, 0});
    }
}

void CnPgExtToolsDialog::populatePreparedXactsTable(const QVector<CnPgExtDbaPreparedXactEntry> &items) {
    xactsTable_->setRowCount(int(items.size()));
    for (int r = 0; r < int(items.size()); ++r) {
        const auto &x = items.at(r);
        setRow(xactsTable_, r, QStringList{x.transactionId, x.gid, x.preparedAt, x.owner, x.database});
    }
}

void CnPgExtToolsDialog::populateParamsTable(const QVector<CnPgExtDbaParamEntry> &items) {
    paramsTable_->setRowCount(int(items.size()));
    for (int r = 0; r < int(items.size()); ++r) {
        const auto &p = items.at(r);
        setRow(paramsTable_, r, QStringList{p.name, p.setting, p.unit, p.source, healthBadgeText(p.healthLevel), p.healthHint},
               QVector<int>{0, 0, 1, 0, 1, 0});
    }
}

} // namespace quesail::ui
