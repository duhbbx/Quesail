// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "dba_cluster_attach.hpp"
#include "gbase_tools_dialog.hpp"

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
#include <atomic>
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
                             ? GbaseDbaEngineDisplayName(profile.driver)
                             : profile.name.trimmed();
    const QString host = profile.host.trimmed().isEmpty()
                             ? QStringLiteral("127.0.0.1")
                             : profile.host.trimmed();
    const int port = (profile.port > 0 && profile.port <= 65535)
                         ? profile.port
                         : GbaseDbaDefaultPort(profile.driver);
    const QString user = profile.user.trimmed().isEmpty()
                             ? GbaseDbaDefaultUser(profile.driver)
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
        return trText(QStringLiteral("执行失败：%1")).arg(GbaseDbaRedactSecrets(res.error));
    return trText(QStringLiteral("执行成功（影响行数：%1，返回行数：%2，耗时：%3 ms）"))
        .arg(res.affectedRows)
        .arg(int(res.rows.size()))
        .arg(res.elapsedMs);
}

} // namespace

GbaseToolsDialog::GbaseToolsDialog(const ConnectionProfile &profile, QWidget *parent)
    : Dialog(parent), profile_(profile) {
    setAttribute(Qt::WA_DeleteOnClose, true);
    setObjectName(QStringLiteral("gbaseToolsDialog"));
    setWindowTitle(trText(QStringLiteral("GBase DBA 运维工具箱")));
    resize(1020, 700);
    setMinimumSize(860, 580);

    buildUi();
    applyTheme(this);
    bindThemeRefresh(this, [this] { refreshThemeStyles(); });
    refreshThemeStyles();
    setStatusMessage(trText(QStringLiteral("就绪")));
}

GbaseToolsDialog::~GbaseToolsDialog() {
    if (activeCancel_)
        activeCancel_->store(true);
}

void GbaseToolsDialog::buildUi() {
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
    sidebar_->setObjectName(QStringLiteral("gbaseSidebar"));
    sidebar_->setFixedWidth(212);
    sidebar_->addItems(QStringList{
        trText(QStringLiteral("集群节点与协调器拓扑")),
        trText(QStringLiteral("存储空间与分布键诊断")),
        trText(QStringLiteral("会话、锁等待与慢查询")),
        trText(QStringLiteral("运维维护与备份向导"))
    });
    topLayout->addWidget(sidebar_);

    pages_ = new QStackedWidget(topPane);
    pages_->setObjectName(QStringLiteral("gbasePages"));
    pages_->addWidget(buildClusterPage());
    pages_->addWidget(buildStoragePage());
    pages_->addWidget(buildSessionsPage());
    pages_->addWidget(buildMaintenancePage());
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

QFrame *GbaseToolsDialog::makeCard(QWidget *parent) {
    auto *card = new QFrame(parent);
    styleCardPanel(card);
    cards_.append(card);
    return card;
}

QWidget *GbaseToolsDialog::wrapInScrollPage(QWidget *content) {
    auto *scroll = new QScrollArea(pages_);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    scroll->setWidget(content);
    return scroll;
}

QTableWidget *GbaseToolsDialog::makeStyledTable(const QStringList &headers,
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

QWidget *GbaseToolsDialog::buildHeaderCard() {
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

    auto *title = new QLabel(trText(QStringLiteral("GBase DBA 运维工具箱")), card);
    applyRelativeFont(title, 3, true);
    textCol->addWidget(title);

    auto *subtitle = new QLabel(connectionSubtitle(profile_), card);
    subtitle->setProperty("i18nSkip", true);
    subtitle->setProperty("muted", true);
    textCol->addWidget(subtitle);
    layout->addLayout(textCol, 1);

    engineBadge_ = makeBadgeLabel(GbaseDbaEngineDisplayName(profile_.driver),
                                  QStringLiteral("info"),
                                  card);
    engineBadge_->setObjectName(QStringLiteral("gbaseEngineBadge"));
    engineBadge_->setProperty("i18nSkip", true);
    layout->addWidget(engineBadge_);

    statusBadge_ = makeBadgeLabel(trText(QStringLiteral("就绪")),
                                  QStringLiteral("default"),
                                  card);
    statusBadge_->setObjectName(QStringLiteral("gbaseStatusBadge"));
    layout->addWidget(statusBadge_);

    refreshStatusBtn_ = new PushButton(trText(QStringLiteral("刷新状态")), card);
    refreshStatusBtn_->setObjectName(QStringLiteral("gbaseRefreshStatusBtn"));
    connect(refreshStatusBtn_, &PushButton::clicked, this, [this] { onRefreshStatus(); });
    busyButtons_.append(refreshStatusBtn_);
    layout->addWidget(refreshStatusBtn_);

    return card;
}

QWidget *GbaseToolsDialog::buildClusterPage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(0, 0, 6, 6);
    pageLayout->setSpacing(12);

    auto *nodeCard = makeCard(container);
    auto *nLayout = makeCardLayout(nodeCard, trText(QStringLiteral("集群节点与协调器状态")));
    auto *nActions = new QHBoxLayout();
    nActions->setSpacing(8);

    QString hintText = trText(QStringLiteral("8a: SHOW NODES / SHOW CLUSTER STATUS"));
    if (profile_.driver == DatabaseKind::GBase8s)
        hintText = trText(QStringLiteral("8s: sysmaster:syschunks / syschecks / onstat -"));
    else if (profile_.driver == DatabaseKind::GBase8c)
        hintText = trText(QStringLiteral("8c: pgxc_node / pg_stat_replication / CN-DN"));
    auto *nHint = new QLabel(hintText, nodeCard);
    nHint->setProperty("muted", true);
    nActions->addWidget(nHint, 1);

    auto *previewNodeBtn = new PushButton(trText(QStringLiteral("预览节点 SQL")), nodeCard);
    previewNodeBtn->setObjectName(QStringLiteral("gbasePreviewClusterNodesBtn"));
    connect(previewNodeBtn, &PushButton::clicked, this, [this] { previewClusterNodesSql(); });
    nActions->addWidget(previewNodeBtn);

    auto *previewStatusBtn = new PushButton(trText(QStringLiteral("预览状态 SQL")), nodeCard);
    connect(previewStatusBtn, &PushButton::clicked, this, [this] {
        previewText(QStringLiteral("Cluster Status"),
                    GbaseDbaBuildClusterStatusSql(profile_.driver),
                    trText(QStringLiteral("已生成集群状态 SQL 预览")));
    });
    nActions->addWidget(previewStatusBtn);

    auto *previewCliBtn = new PushButton(trText(QStringLiteral("预览 CLI")), nodeCard);
    previewCliBtn->setObjectName(QStringLiteral("gbasePreviewClusterCliBtn"));
    connect(previewCliBtn, &PushButton::clicked, this, [this] { previewClusterCli(); });
    nActions->addWidget(previewCliBtn);

    auto *loadNodesBtn = new PushButton(trText(QStringLiteral("读取节点")), nodeCard);
    loadNodesBtn->setProperty("primary", true);
    connect(loadNodesBtn, &PushButton::clicked, this, [this] { onLoadClusterNodes(); });
    busyButtons_.append(loadNodesBtn);
    nActions->addWidget(loadNodesBtn);
    nLayout->addLayout(nActions);

    nodesTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("ID")), trText(QStringLiteral("节点 / Chunk")),
                    trText(QStringLiteral("角色")), trText(QStringLiteral("状态")),
                    trText(QStringLiteral("主机 / 路径")), trText(QStringLiteral("端口")),
                    trText(QStringLiteral("详情"))},
        QVector<int>{64, 150, 96, 92, 160, 72, 160},
        QStringLiteral("gbaseNodesTable"),
        nodeCard);
    nodesTable_->setMinimumHeight(150);
    nLayout->addWidget(nodesTable_);
    pageLayout->addWidget(nodeCard);

    auto *topoCard = makeCard(container);
    auto *tLayout = makeCardLayout(topoCard, trText(QStringLiteral("分片表 / 复制拓扑概览")));
    auto *tActions = new QHBoxLayout();
    tActions->setSpacing(8);
    tActions->addStretch(1);

    auto *previewTopoBtn = new PushButton(trText(QStringLiteral("预览拓扑 SQL")), topoCard);
    connect(previewTopoBtn, &PushButton::clicked, this, [this] {
        previewText(QStringLiteral("Cluster Topology"),
                    GbaseDbaBuildClusterTopologySql(profile_.driver),
                    trText(QStringLiteral("已生成分片与复制拓扑 SQL 预览")));
    });
    tActions->addWidget(previewTopoBtn);

    auto *loadTopoBtn = new PushButton(trText(QStringLiteral("读取拓扑")), topoCard);
    connect(loadTopoBtn, &PushButton::clicked, this, [this] { onLoadClusterTopology(); });
    busyButtons_.append(loadTopoBtn);
    tActions->addWidget(loadTopoBtn);
    tLayout->addLayout(tActions);

    clusterTablesTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("库 / 类型")), trText(QStringLiteral("表 / 节点")),
                    trText(QStringLiteral("分片组 / 主机")), trText(QStringLiteral("分布 / 角色")),
                    trText(QStringLiteral("分布列 / 同步")), trText(QStringLiteral("大小 / 端口")),
                    trText(QStringLiteral("详情"))},
        QVector<int>{100, 140, 120, 96, 110, 96, 140},
        QStringLiteral("gbaseClusterTablesTable"),
        topoCard);
    clusterTablesTable_->setMinimumHeight(150);
    tLayout->addWidget(clusterTablesTable_);
    pageLayout->addWidget(topoCard);
    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *GbaseToolsDialog::buildStoragePage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(0, 0, 6, 6);
    pageLayout->setSpacing(12);

    auto *storageCard = makeCard(container);
    auto *sLayout = makeCardLayout(storageCard, trText(QStringLiteral("存储空间、Chunk 与表空间")));
    auto *sActions = new QHBoxLayout();
    sActions->setSpacing(8);
    sActions->addStretch(1);

    auto *previewStorageBtn = new PushButton(trText(QStringLiteral("预览存储 SQL")), storageCard);
    previewStorageBtn->setObjectName(QStringLiteral("gbasePreviewStorageBtn"));
    connect(previewStorageBtn, &PushButton::clicked, this, [this] { previewStorageSql(); });
    sActions->addWidget(previewStorageBtn);

    auto *loadStorageBtn = new PushButton(trText(QStringLiteral("读取存储")), storageCard);
    loadStorageBtn->setProperty("primary", true);
    connect(loadStorageBtn, &PushButton::clicked, this, [this] { onLoadStorage(); });
    busyButtons_.append(loadStorageBtn);
    sActions->addWidget(loadStorageBtn);
    sLayout->addLayout(sActions);

    storageTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("名称")), trText(QStringLiteral("类型")),
                    trText(QStringLiteral("属主 / 库")), trText(QStringLiteral("路径 / 分布键")),
                    trText(QStringLiteral("容量")), trText(QStringLiteral("状态")),
                    trText(QStringLiteral("详情"))},
        QVector<int>{140, 96, 96, 160, 96, 84, 140},
        QStringLiteral("gbaseStorageTable"),
        storageCard);
    storageTable_->setMinimumHeight(140);
    sLayout->addWidget(storageTable_);
    pageLayout->addWidget(storageCard);

    auto *skewCard = makeCard(container);
    auto *kLayout = makeCardLayout(skewCard, trText(QStringLiteral("分布键与数据倾斜诊断")));
    auto *kForm = new QFormLayout();
    kForm->setSpacing(8);
    skewSchemaInput_ = new TextInput(skewCard);
    skewSchemaInput_->setObjectName(QStringLiteral("gbaseSkewSchemaInput"));
    skewSchemaInput_->setPlaceholderText(trText(QStringLiteral("可选：库名或 Schema")));
    skewTableInput_ = new TextInput(skewCard);
    skewTableInput_->setObjectName(QStringLiteral("gbaseSkewTableInput"));
    skewTableInput_->setPlaceholderText(trText(QStringLiteral("可选：表名（8c 填写后调用 pgxc_get_table_skewness）")));
    kForm->addRow(trText(QStringLiteral("库 / Schema")), skewSchemaInput_);
    kForm->addRow(trText(QStringLiteral("目标表")), skewTableInput_);
    kLayout->addLayout(kForm);

    auto *kActions = new QHBoxLayout();
    kActions->setSpacing(8);
    kActions->addStretch(1);
    auto *previewSkewBtn = new PushButton(trText(QStringLiteral("预览倾斜 SQL")), skewCard);
    previewSkewBtn->setObjectName(QStringLiteral("gbasePreviewSkewBtn"));
    connect(previewSkewBtn, &PushButton::clicked, this, [this] { previewSkewSql(); });
    kActions->addWidget(previewSkewBtn);

    auto *loadSkewBtn = new PushButton(trText(QStringLiteral("检测倾斜")), skewCard);
    connect(loadSkewBtn, &PushButton::clicked, this, [this] { onLoadSkew(); });
    busyButtons_.append(loadSkewBtn);
    kActions->addWidget(loadSkewBtn);
    kLayout->addLayout(kActions);

    skewTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("库 / Schema")), trText(QStringLiteral("表名")),
                    trText(QStringLiteral("节点 / 组")), trText(QStringLiteral("行数")),
                    trText(QStringLiteral("分布键")), trText(QStringLiteral("倾斜 / 类型")),
                    trText(QStringLiteral("状态"))},
        QVector<int>{100, 140, 110, 90, 110, 110, 80},
        QStringLiteral("gbaseSkewTable"),
        skewCard);
    skewTable_->setMinimumHeight(130);
    kLayout->addWidget(skewTable_);
    pageLayout->addWidget(skewCard);

    auto *onspacesCard = makeCard(container);
    auto *oLayout = makeCardLayout(onspacesCard, trText(QStringLiteral("GBase 8s onspaces 命令预览")));
    auto *oForm = new QFormLayout();
    oForm->setSpacing(8);
    onspaceNameInput_ = new TextInput(onspacesCard);
    onspaceNameInput_->setText(QStringLiteral("datadbs1"));
    onspacePathInput_ = new TextInput(onspacesCard);
    onspacePathInput_->setText(QStringLiteral("/opt/gbase/chunks/datadbs1_chk2"));
    onspaceSizeSpin_ = new NumberInput(onspacesCard);
    onspaceSizeSpin_->setRange(1, 1048576);
    onspaceSizeSpin_->setValue(2048);
    onspaceOffsetSpin_ = new NumberInput(onspacesCard);
    onspaceOffsetSpin_->setRange(0, 104857600);
    onspaceOffsetSpin_->setValue(0);
    oForm->addRow(trText(QStringLiteral("DBSpace 名称")), onspaceNameInput_);
    oForm->addRow(trText(QStringLiteral("Chunk 文件路径")), onspacePathInput_);
    oForm->addRow(trText(QStringLiteral("大小（MB）")), onspaceSizeSpin_);
    oForm->addRow(trText(QStringLiteral("偏移量（KB）")), onspaceOffsetSpin_);
    oLayout->addLayout(oForm);

    auto *oActions = new QHBoxLayout();
    oActions->addStretch(1);
    auto *previewOnspacesBtn = new PushButton(trText(QStringLiteral("生成 onspaces 预览")), onspacesCard);
    previewOnspacesBtn->setObjectName(QStringLiteral("gbasePreviewOnspacesBtn"));
    connect(previewOnspacesBtn, &PushButton::clicked, this, [this] { previewOnspacesCli(); });
    oActions->addWidget(previewOnspacesBtn);
    oLayout->addLayout(oActions);
    pageLayout->addWidget(onspacesCard);

    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *GbaseToolsDialog::buildSessionsPage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(0, 0, 6, 6);
    pageLayout->setSpacing(12);

    auto *sessCard = makeCard(container);
    auto *sLayout = makeCardLayout(sessCard, trText(QStringLiteral("活跃会话与进程列表")));
    auto *sActions = new QHBoxLayout();
    sActions->setSpacing(8);
    sActions->addWidget(new QLabel(trText(QStringLiteral("返回上限")), sessCard));
    sessionLimitSpin_ = new NumberInput(sessCard);
    sessionLimitSpin_->setRange(10, 500);
    sessionLimitSpin_->setValue(100);
    sActions->addWidget(sessionLimitSpin_);
    sActions->addStretch(1);

    auto *previewSessBtn = new PushButton(trText(QStringLiteral("预览会话 SQL")), sessCard);
    previewSessBtn->setObjectName(QStringLiteral("gbasePreviewSessionsBtn"));
    connect(previewSessBtn, &PushButton::clicked, this, [this] { previewSessionsSql(); });
    sActions->addWidget(previewSessBtn);

    auto *loadSessBtn = new PushButton(trText(QStringLiteral("读取会话")), sessCard);
    loadSessBtn->setProperty("primary", true);
    connect(loadSessBtn, &PushButton::clicked, this, [this] { onLoadSessions(); });
    busyButtons_.append(loadSessBtn);
    sActions->addWidget(loadSessBtn);
    sLayout->addLayout(sActions);

    sessionsTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("会话 ID")), trText(QStringLiteral("用户")),
                    trText(QStringLiteral("库 / 终端")), trText(QStringLiteral("客户端")),
                    trText(QStringLiteral("状态")), trText(QStringLiteral("等待")),
                    trText(QStringLiteral("SQL / 详情"))},
        QVector<int>{82, 92, 96, 130, 88, 100, 200},
        QStringLiteral("gbaseSessionsTable"),
        sessCard);
    sessionsTable_->setMinimumHeight(140);
    connect(sessionsTable_, &QTableWidget::cellClicked, this, [this](int row, int) {
        if (auto *item = sessionsTable_->item(row, 0))
            terminateIdInput_->setText(item->text());
    });
    sLayout->addWidget(sessionsTable_);
    pageLayout->addWidget(sessCard);

    auto *lockCard = makeCard(container);
    auto *lLayout = makeCardLayout(lockCard, trText(QStringLiteral("锁等待链诊断")));
    auto *lActions = new QHBoxLayout();
    lActions->setSpacing(8);
    lActions->addStretch(1);
    auto *previewLocksBtn = new PushButton(trText(QStringLiteral("预览锁等待 SQL")), lockCard);
    connect(previewLocksBtn, &PushButton::clicked, this, [this] { previewLockWaitsSql(); });
    lActions->addWidget(previewLocksBtn);

    auto *loadLocksBtn = new PushButton(trText(QStringLiteral("读取锁等待")), lockCard);
    connect(loadLocksBtn, &PushButton::clicked, this, [this] { onLoadLockWaits(); });
    busyButtons_.append(loadLocksBtn);
    lActions->addWidget(loadLocksBtn);
    lLayout->addLayout(lActions);

    locksTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("被阻塞 ID")), trText(QStringLiteral("被阻塞用户")),
                    trText(QStringLiteral("阻塞源 ID")), trText(QStringLiteral("阻塞源用户")),
                    trText(QStringLiteral("锁对象")), trText(QStringLiteral("模式")),
                    trText(QStringLiteral("等待信息"))},
        QVector<int>{90, 96, 90, 96, 140, 100, 120},
        QStringLiteral("gbaseLocksTable"),
        lockCard);
    locksTable_->setMinimumHeight(120);
    lLayout->addWidget(locksTable_);
    pageLayout->addWidget(lockCard);

    auto *slowCard = makeCard(container);
    auto *slLayout = makeCardLayout(slowCard, trText(QStringLiteral("慢查询诊断")));
    auto *slActions = new QHBoxLayout();
    slActions->setSpacing(8);
    slActions->addWidget(new QLabel(trText(QStringLiteral("最小耗时（秒）")), slowCard));
    slowMinSecSpin_ = new NumberInput(slowCard);
    slowMinSecSpin_->setRange(0, 86400);
    slowMinSecSpin_->setValue(1);
    slActions->addWidget(slowMinSecSpin_);
    slActions->addStretch(1);
    auto *previewSlowBtn = new PushButton(trText(QStringLiteral("预览慢 SQL")), slowCard);
    connect(previewSlowBtn, &PushButton::clicked, this, [this] { previewSlowSql(); });
    slActions->addWidget(previewSlowBtn);

    auto *loadSlowBtn = new PushButton(trText(QStringLiteral("读取慢 SQL")), slowCard);
    connect(loadSlowBtn, &PushButton::clicked, this, [this] { onLoadSlowSql(); });
    busyButtons_.append(loadSlowBtn);
    slActions->addWidget(loadSlowBtn);
    slLayout->addLayout(slActions);

    slowSqlTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("ID")), trText(QStringLiteral("用户")),
                    trText(QStringLiteral("库")), trText(QStringLiteral("次数")),
                    trText(QStringLiteral("总耗时 ms")), trText(QStringLiteral("SQL 摘要"))},
        QVector<int>{78, 86, 86, 62, 100, 260},
        QStringLiteral("gbaseSlowSqlTable"),
        slowCard);
    slowSqlTable_->setMinimumHeight(120);
    slLayout->addWidget(slowSqlTable_);
    pageLayout->addWidget(slowCard);

    auto *termCard = makeCard(container);
    auto *trLayout = makeCardLayout(termCard, trText(QStringLiteral("安全取消与终止会话")));
    auto *trRow = new QHBoxLayout();
    trRow->setSpacing(8);
    trRow->addWidget(new QLabel(trText(QStringLiteral("会话 ID / PID")), termCard));
    terminateIdInput_ = new TextInput(termCard);
    terminateIdInput_->setObjectName(QStringLiteral("gbaseTerminateIdInput"));
    terminateIdInput_->setPlaceholderText(trText(QStringLiteral("输入正整数会话 ID，或点击上方会话行")));
    trRow->addWidget(terminateIdInput_, 1);

    auto *previewCancelBtn = new PushButton(trText(QStringLiteral("预览取消")), termCard);
    connect(previewCancelBtn, &PushButton::clicked, this, [this] { previewTerminateSessionSql(true); });
    trRow->addWidget(previewCancelBtn);

    auto *previewKillBtn = new PushButton(trText(QStringLiteral("预览终止")), termCard);
    previewKillBtn->setObjectName(QStringLiteral("gbasePreviewKillBtn"));
    connect(previewKillBtn, &PushButton::clicked, this, [this] { previewTerminateSessionSql(false); });
    trRow->addWidget(previewKillBtn);

    auto *cancelSessBtn = new PushButton(trText(QStringLiteral("取消查询")), termCard);
    connect(cancelSessBtn, &PushButton::clicked, this, [this] { onExecuteTerminate(true); });
    busyButtons_.append(cancelSessBtn);
    trRow->addWidget(cancelSessBtn);

    auto *killSessBtn = new PushButton(trText(QStringLiteral("终止会话")), termCard);
    connect(killSessBtn, &PushButton::clicked, this, [this] { onExecuteTerminate(false); });
    busyButtons_.append(killSessBtn);
    trRow->addWidget(killSessBtn);

    trLayout->addLayout(trRow);
    pageLayout->addWidget(termCard);
    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *GbaseToolsDialog::buildMaintenancePage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(0, 0, 6, 6);
    pageLayout->setSpacing(12);

    auto *maintCard = makeCard(container);
    auto *mLayout = makeCardLayout(maintCard, trText(QStringLiteral("表级维护与检查点")));
    auto *mForm = new QFormLayout();
    mForm->setSpacing(8);
    maintSchemaInput_ = new TextInput(maintCard);
    maintSchemaInput_->setObjectName(QStringLiteral("gbaseMaintSchemaInput"));
    maintSchemaInput_->setPlaceholderText(trText(QStringLiteral("可选：库名或 Schema")));
    maintTableInput_ = new TextInput(maintCard);
    maintTableInput_->setObjectName(QStringLiteral("gbaseMaintTableInput"));
    maintTableInput_->setPlaceholderText(trText(QStringLiteral("输入需要维护的表名")));
    mForm->addRow(trText(QStringLiteral("库 / Schema")), maintSchemaInput_);
    mForm->addRow(trText(QStringLiteral("目标表")), maintTableInput_);
    mLayout->addLayout(mForm);

    auto *mActions = new QHBoxLayout();
    mActions->setSpacing(8);
    mActions->addStretch(1);

    auto *previewOptBtn = new PushButton(trText(QStringLiteral("预览优化 SQL")), maintCard);
    previewOptBtn->setObjectName(QStringLiteral("gbasePreviewMaintBtn"));
    connect(previewOptBtn, &PushButton::clicked, this, [this] { previewMaintenanceSql(QStringLiteral("optimize")); });
    mActions->addWidget(previewOptBtn);

    auto *previewCkptBtn = new PushButton(trText(QStringLiteral("预览检查点")), maintCard);
    connect(previewCkptBtn, &PushButton::clicked, this, [this] { previewMaintenanceSql(QStringLiteral("checkpoint")); });
    mActions->addWidget(previewCkptBtn);

    auto *previewMaintCliBtn = new PushButton(trText(QStringLiteral("预览运维 CLI")), maintCard);
    connect(previewMaintCliBtn, &PushButton::clicked, this, [this] {
        previewText(QStringLiteral("Maintenance CLI"),
                    GbaseDbaBuildMaintenanceCliPreview(profile_.driver, profile_, QStringLiteral("checkpoint")),
                    trText(QStringLiteral("已生成脱敏运维命令预览")));
    });
    mActions->addWidget(previewMaintCliBtn);

    auto *runOptBtn = new PushButton(trText(QStringLiteral("执行表优化")), maintCard);
    runOptBtn->setProperty("primary", true);
    connect(runOptBtn, &PushButton::clicked, this, [this] { onExecuteMaintenance(QStringLiteral("optimize")); });
    busyButtons_.append(runOptBtn);
    mActions->addWidget(runOptBtn);

    auto *runCkptBtn = new PushButton(trText(QStringLiteral("执行检查点")), maintCard);
    connect(runCkptBtn, &PushButton::clicked, this, [this] { onExecuteMaintenance(QStringLiteral("checkpoint")); });
    busyButtons_.append(runCkptBtn);
    mActions->addWidget(runCkptBtn);
    mLayout->addLayout(mActions);
    pageLayout->addWidget(maintCard);

    auto *bakCard = makeCard(container);
    auto *bLayout = makeCardLayout(bakCard, trText(QStringLiteral("脱敏备份向导")));
    auto *bForm = new QFormLayout();
    bForm->setSpacing(8);

    backupToolSelect_ = new Select(bakCard);
    backupToolSelect_->setObjectName(QStringLiteral("gbaseBackupToolSelect"));
    if (profile_.driver == DatabaseKind::GBase8a) {
        backupToolSelect_->addItem(QStringLiteral("gcrcman"), QStringLiteral("gcrcman"));
        backupToolSelect_->addItem(QStringLiteral("gccli"), QStringLiteral("gccli"));
    } else if (profile_.driver == DatabaseKind::GBase8s) {
        backupToolSelect_->addItem(QStringLiteral("ontape"), QStringLiteral("ontape"));
        backupToolSelect_->addItem(QStringLiteral("onbar"), QStringLiteral("onbar"));
    } else {
        backupToolSelect_->addItem(QStringLiteral("gs_dump"), QStringLiteral("gs_dump"));
        backupToolSelect_->addItem(QStringLiteral("gs_basebackup"), QStringLiteral("gs_basebackup"));
    }

    backupLevelSelect_ = new Select(bakCard);
    backupLevelSelect_->addItem(trText(QStringLiteral("0 级（全量备份）")), 0);
    backupLevelSelect_->addItem(trText(QStringLiteral("1 级（增量备份）")), 1);

    backupDbInput_ = new TextInput(bakCard);
    backupDbInput_->setText(profile_.database.trimmed().isEmpty()
                                ? QStringLiteral("test")
                                : profile_.database.trimmed());
    backupSchemaInput_ = new TextInput(bakCard);
    backupSchemaInput_->setPlaceholderText(trText(QStringLiteral("可选：仅 8c gs_dump 生效")));
    backupTableInput_ = new TextInput(bakCard);
    backupTableInput_->setPlaceholderText(trText(QStringLiteral("可选：仅导出指定表")));
    backupOutInput_ = new TextInput(bakCard);
    backupOutInput_->setObjectName(QStringLiteral("gbaseBackupOutInput"));
    backupOutInput_->setText(QStringLiteral("/backup/gbase_backup"));
    backupSetInput_ = new TextInput(bakCard);
    backupSetInput_->setText(QStringLiteral("daily_bak"));

    backupJobsSpin_ = new NumberInput(bakCard);
    backupJobsSpin_->setRange(1, 32);
    backupJobsSpin_->setValue(1);

    auto *flagsRow = new QHBoxLayout();
    flagsRow->setSpacing(14);
    backupCompressCheck_ = new CheckBox(trText(QStringLiteral("启用压缩")), bakCard);
    backupCompressCheck_->setChecked(true);
    backupSchemaOnlyCheck_ = new CheckBox(trText(QStringLiteral("仅结构")), bakCard);
    backupDataOnlyCheck_ = new CheckBox(trText(QStringLiteral("仅数据")), bakCard);
    flagsRow->addWidget(backupCompressCheck_);
    flagsRow->addWidget(backupSchemaOnlyCheck_);
    flagsRow->addWidget(backupDataOnlyCheck_);
    flagsRow->addStretch(1);

    bForm->addRow(trText(QStringLiteral("备份工具")), backupToolSelect_);
    bForm->addRow(trText(QStringLiteral("备份级别（8s）")), backupLevelSelect_);
    bForm->addRow(trText(QStringLiteral("目标数据库")), backupDbInput_);
    bForm->addRow(trText(QStringLiteral("Schema 过滤")), backupSchemaInput_);
    bForm->addRow(trText(QStringLiteral("表过滤")), backupTableInput_);
    bForm->addRow(trText(QStringLiteral("输出路径")), backupOutInput_);
    bForm->addRow(trText(QStringLiteral("备份集备注（8a）")), backupSetInput_);
    bForm->addRow(trText(QStringLiteral("并行度（8c）")), backupJobsSpin_);
    bForm->addRow(trText(QStringLiteral("选项")), flagsRow);
    bLayout->addLayout(bForm);

    auto *bActions = new QHBoxLayout();
    bActions->addStretch(1);
    auto *previewBakBtn = new PushButton(trText(QStringLiteral("生成脱敏备份命令")), bakCard);
    previewBakBtn->setObjectName(QStringLiteral("gbasePreviewBackupBtn"));
    previewBakBtn->setProperty("primary", true);
    connect(previewBakBtn, &PushButton::clicked, this, [this] { previewBackupCommand(); });
    bActions->addWidget(previewBakBtn);
    bLayout->addLayout(bActions);
    pageLayout->addWidget(bakCard);

    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *GbaseToolsDialog::buildConsoleCard() {
    auto *card = makeCard(this);
    auto *layout = new QVBoxLayout(card);
    layout->setContentsMargins(12, 10, 12, 10);
    layout->setSpacing(6);

    auto *header = new QHBoxLayout();
    header->setSpacing(8);
    header->addWidget(makeSectionTitle(trText(QStringLiteral("执行日志与 SQL 预览")), card, 0));
    header->addStretch(1);

    auto *copyBtn = new PushButton(trText(QStringLiteral("复制")), card);
    connect(copyBtn, &PushButton::clicked, this, [this] {
        if (QClipboard *cb = QApplication::clipboard()) {
            cb->setText(consoleOutput_->toPlainText());
            setStatusMessage(trText(QStringLiteral("已复制到剪贴板")));
        }
    });
    header->addWidget(copyBtn);

    auto *clearBtn = new PushButton(trText(QStringLiteral("清空")), card);
    connect(clearBtn, &PushButton::clicked, this, [this] {
        consoleOutput_->clear();
        setStatusMessage(trText(QStringLiteral("日志已清空")));
    });
    header->addWidget(clearBtn);
    layout->addLayout(header);

    consoleOutput_ = new MultiLineInput(card);
    consoleOutput_->setObjectName(QStringLiteral("gbaseConsoleOutput"));
    consoleOutput_->setReadOnly(true);
    consoleOutput_->setProperty("i18nSkip", true);
    consoleOutput_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    consoleOutput_->setPlaceholderText(
        trText(QStringLiteral("点击任意预览或读取按钮，此处显示脱敏 SQL、CLI 命令与执行结果")));
    layout->addWidget(consoleOutput_, 1);
    return card;
}

QWidget *GbaseToolsDialog::buildFooterBar() {
    auto *bar = new QWidget(this);
    auto *layout = new QHBoxLayout(bar);
    layout->setContentsMargins(2, 0, 2, 0);
    layout->setSpacing(8);

    footerStatus_ = new SingleLineStatusLabel(trText(QStringLiteral("就绪")), bar);
    footerStatus_->setObjectName(QStringLiteral("gbaseFooterStatus"));
    layout->addWidget(footerStatus_, 1);

    cancelBtn_ = new PushButton(trText(QStringLiteral("取消任务")), bar);
    cancelBtn_->setEnabled(false);
    connect(cancelBtn_, &PushButton::clicked, this, [this] { cancelActiveTask(); });
    layout->addWidget(cancelBtn_);

    closeBtn_ = new PushButton(trText(QStringLiteral("关闭")), bar);
    connect(closeBtn_, &PushButton::clicked, this, &Dialog::close);
    layout->addWidget(closeBtn_);
    return bar;
}

void GbaseToolsDialog::refreshThemeStyles() {
    for (int i = 0; i < int(cards_.size()); ++i) {
        if (QFrame *card = cards_.at(i))
            styleCardPanel(card);
    }
    if (engineBadge_) {
        engineBadge_->style()->unpolish(engineBadge_);
        engineBadge_->style()->polish(engineBadge_);
    }
    if (statusBadge_) {
        statusBadge_->style()->unpolish(statusBadge_);
        statusBadge_->style()->polish(statusBadge_);
    }
}

void GbaseToolsDialog::switchToPage(int index) {
    if (!pages_ || !sidebar_)
        return;
    const int clamped = std::max(0, std::min(index, pages_->count() - 1));
    sidebar_->setCurrentRow(clamped);
    pages_->setCurrentIndex(clamped);
}

int GbaseToolsDialog::currentPageIndex() const {
    return pages_ ? pages_->currentIndex() : 0;
}

QString GbaseToolsDialog::consoleText() const {
    return consoleOutput_ ? consoleOutput_->toPlainText() : QString{};
}

void GbaseToolsDialog::setSkewFormValues(const QString &schema, const QString &table) {
    if (skewSchemaInput_) skewSchemaInput_->setText(schema);
    if (skewTableInput_) skewTableInput_->setText(table);
}

void GbaseToolsDialog::setOnspacesFormValues(const QString &dbspace,
                                             const QString &chunkPath,
                                             int sizeMb) {
    if (onspaceNameInput_) onspaceNameInput_->setText(dbspace);
    if (onspacePathInput_) onspacePathInput_->setText(chunkPath);
    if (onspaceSizeSpin_) onspaceSizeSpin_->setValue(sizeMb);
}

void GbaseToolsDialog::setTerminateSessionId(const QString &sessionId) {
    if (terminateIdInput_) terminateIdInput_->setText(sessionId);
}

void GbaseToolsDialog::setMaintenanceFormValues(const QString &schema, const QString &table) {
    if (maintSchemaInput_) maintSchemaInput_->setText(schema);
    if (maintTableInput_) maintTableInput_->setText(table);
}

void GbaseToolsDialog::setBackupFormValues(const QString &outputPath,
                                           const QString &database,
                                           const QString &tool,
                                           int level) {
    if (backupOutInput_) backupOutInput_->setText(outputPath);
    if (backupDbInput_ && !database.isEmpty()) backupDbInput_->setText(database);
    if (backupToolSelect_ && !tool.isEmpty()) {
        const int idx = backupToolSelect_->findData(tool.trimmed().toLower());
        if (idx >= 0) backupToolSelect_->setCurrentIndex(idx);
    }
    if (backupLevelSelect_) {
        const int idx = backupLevelSelect_->findData(level == 1 ? 1 : 0);
        if (idx >= 0) backupLevelSelect_->setCurrentIndex(idx);
    }
}

void GbaseToolsDialog::appendConsole(const QString &text) {
    if (!consoleOutput_)
        return;
    consoleOutput_->appendPlainText(GbaseDbaRedactSecrets(text));
}

void GbaseToolsDialog::setStatusMessage(const QString &text, const QString &tone) {
    if (!footerStatus_)
        return;
    footerStatus_->setText(text);
    setStatusLabelTone(footerStatus_, tone);
}

void GbaseToolsDialog::setHeaderBadge(const QString &text, const QString &kind) {
    if (!statusBadge_)
        return;
    statusBadge_->setText(text);
    statusBadge_->setProperty("badgeKind", kind);
    statusBadge_->style()->unpolish(statusBadge_);
    statusBadge_->style()->polish(statusBadge_);
}

void GbaseToolsDialog::setBusy(bool busy, const QString &message) {
    busy_ = busy;
    if (cancelBtn_) cancelBtn_->setEnabled(busy);
    for (int i = 0; i < int(busyButtons_.size()); ++i) {
        if (PushButton *btn = busyButtons_.at(i))
            btn->setEnabled(!busy);
    }
    if (!message.isEmpty())
        setStatusMessage(message);
}

void GbaseToolsDialog::cancelActiveTask() {
    if (activeCancel_) {
        activeCancel_->store(true);
        setStatusMessage(trText(QStringLiteral("正在取消当前任务")));
    }
}

void GbaseToolsDialog::startWorker(
    const QString &taskLabel,
    std::function<void(const Cancellation &, QPointer<GbaseToolsDialog>)> task) {
    if (busy_) {
        setStatusMessage(trText(QStringLiteral("已有后台任务正在执行，请稍候")));
        return;
    }
    activeCancel_ = std::make_shared<std::atomic_bool>(false);
    const Cancellation cancel = activeCancel_;
    setBusy(true, taskLabel);
    setHeaderBadge(trText(QStringLiteral("执行中")), QStringLiteral("info"));

    QPointer<GbaseToolsDialog> self(this);
    QThread *thread = QThread::create([self, cancel, task = std::move(task)]() mutable {
        try {
            task(cancel, self);
        } catch (const std::exception &e) {
            const QString err = GbaseDbaRedactSecrets(QString::fromUtf8(e.what()));
            if (self) {
                QMetaObject::invokeMethod(self.data(), [self, err] {
                    if (self) self->finishWorkerWithError(err);
                }, Qt::QueuedConnection);
            }
        } catch (...) {
            if (self) {
                QMetaObject::invokeMethod(self.data(), [self] {
                    if (self) self->finishWorkerWithError(
                        trText(QStringLiteral("执行后台任务时发生未知异常")));
                }, Qt::QueuedConnection);
            }
        }
    });
    activeThread_ = thread;
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->start();
}

void GbaseToolsDialog::finishWorkerWithError(const QString &error) {
    activeThread_ = nullptr;
    setBusy(false);
    setHeaderBadge(trText(QStringLiteral("异常")), QStringLiteral("danger"));
    appendConsole(trText(QStringLiteral("[ERROR] %1")).arg(error));
    setStatusMessage(error, QStringLiteral("danger"));
}

void GbaseToolsDialog::runSqlAction(const QString &taskLabel,
                                    const QString &sql,
                                    const QString &okBadge) {
    const ConnectionProfile profile = profile_;
    appendConsole(QStringLiteral("-- %1\n%2").arg(taskLabel, sql));
    startWorker(taskLabel, [profile, sql, okBadge](const Cancellation &cancel,
                                                    QPointer<GbaseToolsDialog> self) {
        const QueryResult res = GbaseDbaExecuteSql(
            profile, sql, cancel, QueryLimits{200, 4 * 1024 * 1024, 32768});
        if (!self) return;
        QMetaObject::invokeMethod(self.data(), [self, res, okBadge] {
            if (!self) return;
            self->activeThread_ = nullptr;
            self->setBusy(false);
            const QString summary = formatQueryResultSummary(res);
            self->appendConsole(summary);
            if (res.cancelled) {
                self->setHeaderBadge(trText(QStringLiteral("已取消")), QStringLiteral("warning"));
                self->setStatusMessage(summary, QStringLiteral("warning"));
            } else if (!res.error.isEmpty()) {
                self->setHeaderBadge(trText(QStringLiteral("异常")), QStringLiteral("danger"));
                self->setStatusMessage(summary, QStringLiteral("danger"));
            } else {
                self->setHeaderBadge(okBadge, QStringLiteral("success"));
                self->setStatusMessage(summary);
            }
        }, Qt::QueuedConnection);
    });
}

void GbaseToolsDialog::runFetchSql(const QString &taskLabel,
                                   const QString &sqlComment,
                                   const QString &sql,
                                   int maxRows,
                                   std::function<void(const QueryResult &)> onSuccess) {
    const ConnectionProfile profile = profile_;
    appendConsole(QStringLiteral("-- %1\n%2").arg(sqlComment, sql));
    startWorker(taskLabel, [profile, sql, maxRows, onSuccess = std::move(onSuccess)](
                               const Cancellation &cancel,
                               QPointer<GbaseToolsDialog> self) mutable {
        const QueryResult res = GbaseDbaExecuteSql(
            profile, sql, cancel, QueryLimits{maxRows, 4 * 1024 * 1024, 32768});
        if (!self) return;
        QMetaObject::invokeMethod(self.data(), [self, res, onSuccess = std::move(onSuccess)]() mutable {
            if (!self) return;
            self->activeThread_ = nullptr;
            self->setBusy(false);
            if (res.cancelled) {
                self->setHeaderBadge(trText(QStringLiteral("已取消")), QStringLiteral("warning"));
                self->setStatusMessage(trText(QStringLiteral("操作已取消")), QStringLiteral("warning"));
                return;
            }
            if (!res.error.isEmpty()) {
                const QString msg = formatQueryResultSummary(res);
                self->appendConsole(msg);
                self->setHeaderBadge(trText(QStringLiteral("异常")), QStringLiteral("danger"));
                self->setStatusMessage(msg, QStringLiteral("danger"));
                return;
            }
            self->appendConsole(formatQueryResultSummary(res));
            if (onSuccess) onSuccess(res);
        }, Qt::QueuedConnection);
    });
}

void GbaseToolsDialog::previewText(const QString &comment, const QString &text, const QString &statusMsg) {
    if (consoleOutput_)
        consoleOutput_->appendPlainText(QStringLiteral("-- %1\n%2").arg(comment, text));
    setStatusMessage(statusMsg);
}

void GbaseToolsDialog::previewClusterNodesSql() {
    previewText(QStringLiteral("Cluster Nodes"),
                GbaseDbaBuildClusterNodesSql(profile_.driver),
                trText(QStringLiteral("已生成集群节点查询预览")));
}

void GbaseToolsDialog::previewClusterCli() {
    previewText(QStringLiteral("Cluster CLI"),
                GbaseDbaBuildClusterCliPreview(profile_.driver, profile_),
                trText(QStringLiteral("已生成集群 CLI 检查预览")));
}

void GbaseToolsDialog::previewStorageSql() {
    previewText(QStringLiteral("Storage Spaces"),
                GbaseDbaBuildStorageSql(profile_.driver),
                trText(QStringLiteral("已生成存储空间查询预览")));
}

void GbaseToolsDialog::previewSkewSql() {
    try {
        const QString sql = GbaseDbaBuildSkewCheckSql(
            profile_.driver,
            skewSchemaInput_ ? skewSchemaInput_->text() : QString{},
            skewTableInput_ ? skewTableInput_->text() : QString{});
        previewText(QStringLiteral("Skew Check"), sql,
                    trText(QStringLiteral("已生成分布键与倾斜诊断预览")));
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void GbaseToolsDialog::previewOnspacesCli() {
    try {
        const QString cmd = GbaseDbaBuildOnspacesPreview(
            profile_,
            onspaceNameInput_ ? onspaceNameInput_->text() : QString{},
            onspacePathInput_ ? onspacePathInput_->text() : QString{},
            onspaceSizeSpin_ ? onspaceSizeSpin_->value() : 1024,
            onspaceOffsetSpin_ ? onspaceOffsetSpin_->value() : 0);
        previewText(QStringLiteral("onspaces"), cmd,
                    trText(QStringLiteral("已生成 onspaces 命令预览")));
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void GbaseToolsDialog::previewSessionsSql() {
    const int limit = sessionLimitSpin_ ? sessionLimitSpin_->value() : 100;
    previewText(QStringLiteral("Active Sessions"),
                GbaseDbaBuildSessionsSql(profile_.driver, limit),
                trText(QStringLiteral("已生成活跃会话查询预览")));
}

void GbaseToolsDialog::previewLockWaitsSql() {
    previewText(QStringLiteral("Lock Waits"),
                GbaseDbaBuildLockWaitsSql(profile_.driver),
                trText(QStringLiteral("已生成锁等待链查询预览")));
}

void GbaseToolsDialog::previewSlowSql() {
    const int minSec = slowMinSecSpin_ ? slowMinSecSpin_->value() : 1;
    previewText(QStringLiteral("Slow SQL"),
                GbaseDbaBuildSlowSql(profile_.driver, 50, minSec),
                trText(QStringLiteral("已生成慢查询诊断预览")));
}

void GbaseToolsDialog::previewTerminateSessionSql(bool cancelOnly) {
    try {
        const QString sql = GbaseDbaBuildTerminateSessionSql(
            profile_.driver,
            terminateIdInput_ ? terminateIdInput_->text() : QString{},
            cancelOnly);
        previewText(cancelOnly ? QStringLiteral("Cancel Query") : QStringLiteral("Terminate Session"),
                    sql,
                    trText(QStringLiteral("已生成会话控制 SQL 预览")));
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void GbaseToolsDialog::previewMaintenanceSql(const QString &action) {
    try {
        const QString sql = GbaseDbaBuildMaintenanceSql(
            profile_.driver,
            maintSchemaInput_ ? maintSchemaInput_->text() : QString{},
            maintTableInput_ ? maintTableInput_->text() : QString{},
            action);
        previewText(QStringLiteral("Maintenance"), sql,
                    trText(QStringLiteral("已生成维护 SQL 预览")));
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void GbaseToolsDialog::previewBackupCommand() {
    try {
        GbaseDbaBackupOptions opt;
        opt.kind = profile_.driver;
        opt.host = profile_.host;
        opt.port = profile_.port;
        opt.user = profile_.user;
        opt.database = backupDbInput_ ? backupDbInput_->text() : profile_.database;
        opt.schema = backupSchemaInput_ ? backupSchemaInput_->text() : QString{};
        opt.table = backupTableInput_ ? backupTableInput_->text() : QString{};
        opt.outputPath = backupOutInput_ ? backupOutInput_->text() : QString{};
        opt.backupSet = backupSetInput_ ? backupSetInput_->text() : QString{};
        opt.tool = backupToolSelect_ ? backupToolSelect_->currentData().toString() : QString{};
        opt.level = backupLevelSelect_ ? backupLevelSelect_->currentData().toInt() : 0;
        opt.parallel = backupJobsSpin_ ? backupJobsSpin_->value() : 1;
        opt.compress = backupCompressCheck_ ? backupCompressCheck_->isChecked() : true;
        opt.schemaOnly = backupSchemaOnlyCheck_ ? backupSchemaOnlyCheck_->isChecked() : false;
        opt.dataOnly = backupDataOnlyCheck_ ? backupDataOnlyCheck_->isChecked() : false;
        previewText(QStringLiteral("Backup CLI"),
                    GbaseDbaBuildBackupCommand(opt),
                    trText(QStringLiteral("已生成脱敏备份命令预览")));
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void GbaseToolsDialog::onRefreshStatus() {
    onLoadClusterNodes();
}

void GbaseToolsDialog::onLoadClusterNodes() {
    runFetchSql(trText(QStringLiteral("正在读取集群节点")),
                QStringLiteral("Cluster Nodes"),
                GbaseDbaBuildClusterNodesSql(profile_.driver),
                200,
                [this](const QueryResult &res) {
                    const auto nodes = GbaseDbaParseClusterNodes(profile_.driver, res);
                    populateNodesTable(nodes);
                    setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                    setStatusMessage(trText(QStringLiteral("已加载 %1 个节点 / Chunk"))
                                         .arg(int(nodes.size())));
                });
}

void GbaseToolsDialog::onLoadClusterTopology() {
    runFetchSql(trText(QStringLiteral("正在读取分片与复制拓扑")),
                QStringLiteral("Cluster Topology"),
                GbaseDbaBuildClusterTopologySql(profile_.driver),
                200,
                [this](const QueryResult &res) {
                    const auto items = GbaseDbaParseClusterTables(profile_.driver, res);
                    populateClusterTablesTable(items);
                    setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                    setStatusMessage(trText(QStringLiteral("已加载 %1 条拓扑记录"))
                                         .arg(int(items.size())));
                });
}

void GbaseToolsDialog::onLoadStorage() {
    runFetchSql(trText(QStringLiteral("正在读取存储空间")),
                QStringLiteral("Storage Spaces"),
                GbaseDbaBuildStorageSql(profile_.driver),
                200,
                [this](const QueryResult &res) {
                    const auto items = GbaseDbaParseStorage(profile_.driver, res);
                    populateStorageTable(items);
                    setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                    setStatusMessage(trText(QStringLiteral("已加载 %1 条存储记录"))
                                         .arg(int(items.size())));
                });
}

void GbaseToolsDialog::onLoadSkew() {
    try {
        const QString sql = GbaseDbaBuildSkewCheckSql(
            profile_.driver,
            skewSchemaInput_->text(),
            skewTableInput_->text());
        runFetchSql(trText(QStringLiteral("正在检测分布倾斜")),
                    QStringLiteral("Skew Check"),
                    sql,
                    200,
                    [this](const QueryResult &res) {
                        const auto items = GbaseDbaParseSkew(profile_.driver, res);
                        populateSkewTable(items);
                        setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                        setStatusMessage(trText(QStringLiteral("已加载 %1 条倾斜诊断记录"))
                                             .arg(int(items.size())));
                    });
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void GbaseToolsDialog::onLoadSessions() {
    const int limit = sessionLimitSpin_ ? sessionLimitSpin_->value() : 100;
    runFetchSql(trText(QStringLiteral("正在读取活跃会话")),
                QStringLiteral("Active Sessions"),
                GbaseDbaBuildSessionsSql(profile_.driver, limit),
                std::max(200, limit),
                [this](const QueryResult &res) {
                    const auto sessions = GbaseDbaParseSessions(profile_.driver, res);
                    populateSessionsTable(sessions);
                    setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                    setStatusMessage(trText(QStringLiteral("已加载 %1 条活跃会话"))
                                         .arg(int(sessions.size())));
                });
}

void GbaseToolsDialog::onLoadLockWaits() {
    runFetchSql(trText(QStringLiteral("正在读取锁等待链")),
                QStringLiteral("Lock Waits"),
                GbaseDbaBuildLockWaitsSql(profile_.driver),
                200,
                [this](const QueryResult &res) {
                    const auto locks = GbaseDbaParseLockWaits(profile_.driver, res);
                    populateLockWaitsTable(locks);
                    setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                    setStatusMessage(trText(QStringLiteral("已加载 %1 条锁等待记录"))
                                         .arg(int(locks.size())));
                });
}

void GbaseToolsDialog::onLoadSlowSql() {
    const int minSec = slowMinSecSpin_ ? slowMinSecSpin_->value() : 1;
    runFetchSql(trText(QStringLiteral("正在读取慢查询")),
                QStringLiteral("Slow SQL"),
                GbaseDbaBuildSlowSql(profile_.driver, 50, minSec),
                200,
                [this](const QueryResult &res) {
                    const auto queries = GbaseDbaParseSlowSql(profile_.driver, res);
                    populateSlowSqlTable(queries);
                    setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                    setStatusMessage(trText(QStringLiteral("已加载 %1 条慢查询记录"))
                                         .arg(int(queries.size())));
                });
}

void GbaseToolsDialog::onExecuteTerminate(bool cancelOnly) {
    try {
        const QString sql = GbaseDbaBuildTerminateSessionSql(
            profile_.driver, terminateIdInput_->text(), cancelOnly);
        runSqlAction(cancelOnly ? trText(QStringLiteral("正在取消查询"))
                                : trText(QStringLiteral("正在终止会话")),
                     sql,
                     trText(QStringLiteral("完成")));
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void GbaseToolsDialog::onExecuteMaintenance(const QString &action) {
    try {
        const QString sql = GbaseDbaBuildMaintenanceSql(
            profile_.driver,
            maintSchemaInput_->text(),
            maintTableInput_->text(),
            action);
        runSqlAction(trText(QStringLiteral("正在执行维护命令")),
                     sql,
                     trText(QStringLiteral("完成")));
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void GbaseToolsDialog::populateNodesTable(const QVector<GbaseDbaNodeInfo> &nodes) {
    nodesTable_->setRowCount(int(nodes.size()));
    const QVector<Qt::Alignment> aligns{
        Qt::AlignLeft | Qt::AlignVCenter, Qt::AlignLeft | Qt::AlignVCenter,
        Qt::AlignCenter, Qt::AlignCenter, Qt::AlignLeft | Qt::AlignVCenter,
        Qt::AlignCenter, Qt::AlignLeft | Qt::AlignVCenter};
    for (int r = 0; r < int(nodes.size()); ++r) {
        const auto &n = nodes.at(r);
        setRowValues(nodesTable_, r,
                     QStringList{n.nodeId, n.nodeName, n.role, n.status, n.host, n.port, n.detail},
                     aligns);
    }
}

void GbaseToolsDialog::populateClusterTablesTable(const QVector<GbaseDbaClusterTableInfo> &tables) {
    clusterTablesTable_->setRowCount(int(tables.size()));
    const QVector<Qt::Alignment> aligns{
        Qt::AlignLeft | Qt::AlignVCenter, Qt::AlignLeft | Qt::AlignVCenter,
        Qt::AlignLeft | Qt::AlignVCenter, Qt::AlignCenter,
        Qt::AlignLeft | Qt::AlignVCenter, Qt::AlignRight | Qt::AlignVCenter,
        Qt::AlignLeft | Qt::AlignVCenter};
    for (int r = 0; r < int(tables.size()); ++r) {
        const auto &t = tables.at(r);
        setRowValues(clusterTablesTable_, r,
                     QStringList{t.schema, t.tableName, t.nodeGroup, t.distribution,
                                 t.hashColumn, t.sizePretty, t.detail},
                     aligns);
    }
}

void GbaseToolsDialog::populateStorageTable(const QVector<GbaseDbaStorageInfo> &items) {
    storageTable_->setRowCount(int(items.size()));
    const QVector<Qt::Alignment> aligns{
        Qt::AlignLeft | Qt::AlignVCenter, Qt::AlignCenter,
        Qt::AlignLeft | Qt::AlignVCenter, Qt::AlignLeft | Qt::AlignVCenter,
        Qt::AlignRight | Qt::AlignVCenter, Qt::AlignCenter,
        Qt::AlignLeft | Qt::AlignVCenter};
    for (int r = 0; r < int(items.size()); ++r) {
        const auto &s = items.at(r);
        setRowValues(storageTable_, r,
                     QStringList{s.name, s.kind, s.owner, s.pathOrTarget,
                                 s.sizePretty, s.status, s.detail},
                     aligns);
    }
}

void GbaseToolsDialog::populateSkewTable(const QVector<GbaseDbaSkewInfo> &items) {
    skewTable_->setRowCount(int(items.size()));
    const QVector<Qt::Alignment> aligns{
        Qt::AlignLeft | Qt::AlignVCenter, Qt::AlignLeft | Qt::AlignVCenter,
        Qt::AlignLeft | Qt::AlignVCenter, Qt::AlignRight | Qt::AlignVCenter,
        Qt::AlignLeft | Qt::AlignVCenter, Qt::AlignCenter, Qt::AlignCenter};
    for (int r = 0; r < int(items.size()); ++r) {
        const auto &s = items.at(r);
        setRowValues(skewTable_, r,
                     QStringList{s.schema, s.tableName, s.nodeName,
                                 QString::number(s.rowCount), s.distributionKey,
                                 s.skewRatio, s.status},
                     aligns);
    }
}

void GbaseToolsDialog::populateSessionsTable(const QVector<GbaseDbaSessionInfo> &sessions) {
    sessionsTable_->setRowCount(int(sessions.size()));
    const QVector<Qt::Alignment> aligns{
        Qt::AlignRight | Qt::AlignVCenter, Qt::AlignLeft | Qt::AlignVCenter,
        Qt::AlignLeft | Qt::AlignVCenter, Qt::AlignLeft | Qt::AlignVCenter,
        Qt::AlignCenter, Qt::AlignCenter, Qt::AlignLeft | Qt::AlignVCenter};
    for (int r = 0; r < int(sessions.size()); ++r) {
        const auto &s = sessions.at(r);
        setRowValues(sessionsTable_, r,
                     QStringList{s.sessionId, s.user, s.database, s.clientAddr,
                                 s.state, s.waitEvent, s.sqlText.simplified().left(200)},
                     aligns);
    }
}

void GbaseToolsDialog::populateLockWaitsTable(const QVector<GbaseDbaLockWaitInfo> &locks) {
    locksTable_->setRowCount(int(locks.size()));
    const QVector<Qt::Alignment> aligns{
        Qt::AlignRight | Qt::AlignVCenter, Qt::AlignLeft | Qt::AlignVCenter,
        Qt::AlignRight | Qt::AlignVCenter, Qt::AlignLeft | Qt::AlignVCenter,
        Qt::AlignLeft | Qt::AlignVCenter, Qt::AlignCenter,
        Qt::AlignLeft | Qt::AlignVCenter};
    for (int r = 0; r < int(locks.size()); ++r) {
        const auto &l = locks.at(r);
        setRowValues(locksTable_, r,
                     QStringList{l.blockedId, l.blockedUser, l.blockingId, l.blockingUser,
                                 l.lockObject, l.lockMode, l.waitInfo},
                     aligns);
    }
}

void GbaseToolsDialog::populateSlowSqlTable(const QVector<GbaseDbaSlowSqlInfo> &queries) {
    slowSqlTable_->setRowCount(int(queries.size()));
    const QVector<Qt::Alignment> aligns{
        Qt::AlignRight | Qt::AlignVCenter, Qt::AlignLeft | Qt::AlignVCenter,
        Qt::AlignLeft | Qt::AlignVCenter, Qt::AlignRight | Qt::AlignVCenter,
        Qt::AlignRight | Qt::AlignVCenter, Qt::AlignLeft | Qt::AlignVCenter};
    for (int r = 0; r < int(queries.size()); ++r) {
        const auto &q = queries.at(r);
        setRowValues(slowSqlTable_, r,
                     QStringList{q.queryId, q.user, q.database,
                                 QString::number(q.calls),
                                 QString::number(q.totalTimeMs, 'f', 1),
                                 q.sqlText.simplified().left(200)},
                     aligns);
    }
}

} // namespace quesail::ui
