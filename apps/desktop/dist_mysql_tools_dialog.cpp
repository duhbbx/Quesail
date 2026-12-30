// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "dba_cluster_attach.hpp"
#include "dist_mysql_tools_dialog.hpp"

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

QString numText(qint64 value) { return QString::number(value); }
QString fixedText(double value, int prec = 2) { return QString::number(value, 'f', prec); }

QString connectionSubtitle(const ConnectionProfile &profile) {
    const QString host =
        profile.host.trimmed().isEmpty() ? QStringLiteral("127.0.0.1") : profile.host.trimmed();
    const QString db =
        profile.database.trimmed().isEmpty() ? QStringLiteral("default") : profile.database.trimmed();
    const QString user =
        profile.user.trimmed().isEmpty() ? QStringLiteral("-") : profile.user.trimmed();
    const QString name = profile.name.trimmed().isEmpty() ? host : profile.name.trimmed();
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

void polishBadge(QLabel *badge, const QString &text, const QString &kind) {
    if (!badge)
        return;
    badge->setText(text);
    badge->setProperty("badgeKind", kind);
    if (auto *st = badge->style()) {
        st->unpolish(badge);
        st->polish(badge);
    }
}

PushButton *makeBtn(const QString &text, QWidget *parent, bool primary,
                    QVector<PushButton *> *track, std::function<void()> onClick) {
    auto *btn = new PushButton(text, parent);
    if (primary)
        btn->setProperty("primary", true);
    QObject::connect(btn, &PushButton::clicked, parent, std::move(onClick));
    if (track)
        track->append(btn);
    return btn;
}

template <typename Fn>
void runSafe(const Fn &fn, const std::function<void(const QString &)> &onErr) {
    try {
        fn();
    } catch (const std::exception &e) {
        onErr(QString::fromUtf8(e.what()));
    }
}

} // namespace

DistMysqlToolsDialog::DistMysqlToolsDialog(const ConnectionProfile &profile, QWidget *parent)
    : Dialog(parent), profile_(profile), engine_(DistMysqlDbaEngineFor(profile.driver)) {
    setAttribute(Qt::WA_DeleteOnClose, true);
    setObjectName(QStringLiteral("distMysqlToolsDialog"));
    setWindowTitle(
        trText(QStringLiteral("%1 DBA 工具箱")).arg(DistMysqlDbaEngineDisplayName(engine_)));
    resize(1020, 700);
    setMinimumSize(860, 580);

    buildUi();
    applyTheme(this);
    bindThemeRefresh(this, [this] { refreshThemeStyles(); });
    refreshThemeStyles();
    setStatusMessage(trText(QStringLiteral("就绪")));
}

DistMysqlToolsDialog::~DistMysqlToolsDialog() {
    if (activeCancel_)
        activeCancel_->store(true);
}

void DistMysqlToolsDialog::buildUi() {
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
    sidebar_->setObjectName(QStringLiteral("distMysqlSidebar"));
    sidebar_->setFixedWidth(216);
    sidebar_->addItems(QStringList{
        trText(QStringLiteral("集群与复制拓扑")),
        trText(QStringLiteral("分片与倾斜诊断")),
        trText(QStringLiteral("事务锁与慢 SQL")),
        trText(QStringLiteral("DDL 管控与备份"))
    });
    topLayout->addWidget(sidebar_);

    pages_ = new QStackedWidget(topPane);
    pages_->setObjectName(QStringLiteral("distMysqlPages"));
    pages_->addWidget(buildTopologyPage());
    pages_->addWidget(buildShardingPage());
    pages_->addWidget(buildSessionAndSlowPage());
    pages_->addWidget(buildDdlAndBackupPage());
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

QFrame *DistMysqlToolsDialog::makeCard(QWidget *parent) {
    auto *card = new QFrame(parent);
    styleCardPanel(card);
    cards_.append(card);
    return card;
}

QWidget *DistMysqlToolsDialog::wrapInScrollPage(QWidget *content) {
    auto *scroll = new QScrollArea(pages_);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    scroll->setWidget(content);
    return scroll;
}

QTableWidget *DistMysqlToolsDialog::makeStyledTable(const QStringList &headers,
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

QWidget *DistMysqlToolsDialog::buildHeaderCard() {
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
        trText(QStringLiteral("%1 DBA 工具箱")).arg(DistMysqlDbaEngineDisplayName(engine_)), card);
    applyRelativeFont(title, 3, true);
    textCol->addWidget(title);

    auto *subtitle = new QLabel(connectionSubtitle(profile_), card);
    subtitle->setProperty("i18nSkip", true);
    subtitle->setProperty("muted", true);
    textCol->addWidget(subtitle);
    layout->addLayout(textCol, 1);

    engineBadge_ = makeBadgeLabel(DistMysqlDbaEngineDisplayName(engine_),
                                  QStringLiteral("info"), card);
    engineBadge_->setObjectName(QStringLiteral("distMysqlEngineBadge"));
    engineBadge_->setProperty("i18nSkip", true);
    layout->addWidget(engineBadge_);

    statusBadge_ = makeBadgeLabel(trText(QStringLiteral("就绪")), QStringLiteral("default"), card);
    statusBadge_->setObjectName(QStringLiteral("distMysqlStatusBadge"));
    layout->addWidget(statusBadge_);

    refreshStatusBtn_ = new PushButton(trText(QStringLiteral("刷新状态")), card);
    refreshStatusBtn_->setObjectName(QStringLiteral("distMysqlRefreshStatusBtn"));
    connect(refreshStatusBtn_, &PushButton::clicked, this, [this] { onRefreshStatus(); });
    actionButtons_.append(refreshStatusBtn_);
    layout->addWidget(refreshStatusBtn_);
    return card;
}

QWidget *DistMysqlToolsDialog::buildTopologyPage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(0, 0, 4, 0);
    pageLayout->setSpacing(12);

    auto *nodesCard = makeCard(container);
    auto *nLayout = makeCardLayout(nodesCard);
    auto *nHeader = new QHBoxLayout();
    nHeader->addWidget(makeSectionTitle(trText(QStringLiteral("集群节点与存储状态")), nodesCard));
    nHeader->addStretch(1);
    auto *nPreviewBtn = makeBtn(trText(QStringLiteral("预览 SQL")), nodesCard, false, nullptr, [this] { previewClusterSql(); });
    auto *nLoadBtn = makeBtn(trText(QStringLiteral("刷新节点")), nodesCard, true, &actionButtons_, [this] { onLoadClusterNodes(); });
    nHeader->addWidget(nPreviewBtn);
    nHeader->addWidget(nLoadBtn);
    nLayout->addLayout(nHeader);

    nodesTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("节点 ID")), trText(QStringLiteral("角色")),
                    trText(QStringLiteral("主机地址")), trText(QStringLiteral("端口")),
                    trText(QStringLiteral("状态")), trText(QStringLiteral("健康度")),
                    trText(QStringLiteral("详情"))},
        QVector<int>{130, 100, 150, 68, 90, 90, 140},
        QStringLiteral("distMysqlNodesTable"), nodesCard);
    nodesTable_->setMinimumHeight(150);
    nLayout->addWidget(nodesTable_);
    pageLayout->addWidget(nodesCard);

    auto *topoCard = makeCard(container);
    auto *tLayout = makeCardLayout(topoCard, trText(QStringLiteral("分片拓扑与复制状态")));
    auto *tControls = new QHBoxLayout();
    tControls->setSpacing(8);
    topoTableInput_ = new TextInput(topoCard);
    topoTableInput_->setPlaceholderText(trText(QStringLiteral("可选：指定表名查询 SHOW TOPOLOGY")));
    auto *tPreviewBtn = makeBtn(trText(QStringLiteral("预览拓扑 SQL")), topoCard, false, nullptr, [this] { previewTopologySql(); });
    auto *tLoadBtn = makeBtn(trText(QStringLiteral("查询拓扑")), topoCard, false, &actionButtons_, [this] { onLoadTopology(); });
    auto *extraBtn = makeBtn(engine_ == DistMysqlDbaEngine::PolarDbX ? trText(QStringLiteral("查询 MPP"))
                                                                     : trText(QStringLiteral("强同步状态")),
                             topoCard, false, &actionButtons_, [this] { onLoadExtraTopology(); });
    auto *replBtn = makeBtn(trText(QStringLiteral("复制延迟")), topoCard, false, &actionButtons_, [this] { onLoadReplication(); });

    tControls->addWidget(new QLabel(trText(QStringLiteral("表名")), topoCard));
    tControls->addWidget(topoTableInput_, 1);
    tControls->addWidget(tPreviewBtn);
    tControls->addWidget(tLoadBtn);
    tControls->addWidget(extraBtn);
    tControls->addWidget(replBtn);
    tLayout->addLayout(tControls);

    topoTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("分片组")), trText(QStringLiteral("表名")),
                    trText(QStringLiteral("分区")), trText(QStringLiteral("子分区")),
                    trText(QStringLiteral("节点地址")), trText(QStringLiteral("角色")),
                    trText(QStringLiteral("状态"))},
        QVector<int>{120, 120, 110, 96, 140, 80, 90},
        QStringLiteral("distMysqlTopoTable"), topoCard);
    topoTable_->setMinimumHeight(130);
    tLayout->addWidget(topoTable_);

    replTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("源主机 / 参数名")), trText(QStringLiteral("端口")),
                    QStringLiteral("IO"), QStringLiteral("SQL"),
                    trText(QStringLiteral("延迟(秒)")), trText(QStringLiteral("GTID / 参数值")),
                    trText(QStringLiteral("最近错误"))},
        QVector<int>{140, 62, 62, 62, 78, 170, 140},
        QStringLiteral("distMysqlReplTable"), topoCard);
    replTable_->setMinimumHeight(120);
    tLayout->addWidget(replTable_);
    pageLayout->addWidget(topoCard);
    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *DistMysqlToolsDialog::buildShardingPage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(0, 0, 4, 0);
    pageLayout->setSpacing(12);

    auto *shardCard = makeCard(container);
    auto *sLayout = makeCardLayout(shardCard, trText(QStringLiteral("分布式表、表组与倾斜诊断")));
    auto *sControls = new QHBoxLayout();
    sControls->setSpacing(8);
    shardSchemaInput_ = new TextInput(shardCard);
    shardSchemaInput_->setPlaceholderText(trText(QStringLiteral("库名过滤")));
    shardSchemaInput_->setText(profile_.database);
    shardTableInput_ = new TextInput(shardCard);
    shardTableInput_->setPlaceholderText(trText(QStringLiteral("表名")));
    auto *sRuleBtn = makeBtn(trText(QStringLiteral("拆分规则")), shardCard, true, &actionButtons_, [this] { onLoadShards(); });
    auto *sGroupBtn = makeBtn(trText(QStringLiteral("表组列表")), shardCard, false, &actionButtons_, [this] { onLoadTableGroups(); });
    auto *sPartBtn = makeBtn(trText(QStringLiteral("分区分布")), shardCard, false, &actionButtons_, [this] { onLoadPartitions(); });
    auto *sPreviewBtn = makeBtn(trText(QStringLiteral("预览 SQL")), shardCard, false, nullptr, [this] { previewSkewCheckSql(); });

    sControls->addWidget(new QLabel(trText(QStringLiteral("库名")), shardCard));
    sControls->addWidget(shardSchemaInput_, 1);
    sControls->addWidget(new QLabel(trText(QStringLiteral("表名")), shardCard));
    sControls->addWidget(shardTableInput_, 1);
    sControls->addWidget(sPreviewBtn);
    sControls->addWidget(sRuleBtn);
    sControls->addWidget(sGroupBtn);
    sControls->addWidget(sPartBtn);
    sLayout->addLayout(sControls);

    auto *skewRow = new QHBoxLayout();
    skewRow->setSpacing(8);
    skewBadge_ = makeBadgeLabel(trText(QStringLiteral("待检测")), QStringLiteral("default"), shardCard);
    skewSummaryLabel_ = new QLabel(trText(QStringLiteral("加载分片或分区数据后自动评估数据倾斜比例")), shardCard);
    skewSummaryLabel_->setProperty("i18nSkip", true);
    skewSummaryLabel_->setProperty("muted", true);
    skewRow->addWidget(skewBadge_);
    skewRow->addWidget(skewSummaryLabel_, 1);
    sLayout->addLayout(skewRow);

    shardTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("表名")), trText(QStringLiteral("表组 / 分区")),
                    trText(QStringLiteral("拆分键")), trText(QStringLiteral("策略 / 引擎")),
                    trText(QStringLiteral("行数")), trText(QStringLiteral("数据大小")),
                    trText(QStringLiteral("详情"))},
        QVector<int>{130, 120, 120, 100, 90, 92, 130},
        QStringLiteral("distMysqlShardTable"), shardCard);
    shardTable_->setMinimumHeight(160);
    sLayout->addWidget(shardTable_);
    pageLayout->addWidget(shardCard);

    auto *tblCard = makeCard(container);
    auto *tLayout = makeCardLayout(tblCard, trText(QStringLiteral("大表容量与表检查")));
    auto *tControls = new QHBoxLayout();
    tControls->setSpacing(8);
    tablePatternInput_ = new TextInput(tblCard);
    tablePatternInput_->setPlaceholderText(trText(QStringLiteral("表名匹配或待检查表名")));
    tableLimitSpin_ = new NumberInput(tblCard);
    tableLimitSpin_->setRange(1, 500);
    tableLimitSpin_->setValue(100);
    auto *tLoadBtn = makeBtn(trText(QStringLiteral("查询表容量")), tblCard, false, &actionButtons_, [this] { onLoadTableStatus(); });
    auto *tCheckBtn = makeBtn(trText(QStringLiteral("检查表")), tblCard, false, &actionButtons_, [this] { onCheckTable(); });

    tControls->addWidget(new QLabel(trText(QStringLiteral("表名")), tblCard));
    tControls->addWidget(tablePatternInput_, 1);
    tControls->addWidget(new QLabel(trText(QStringLiteral("上限")), tblCard));
    tControls->addWidget(tableLimitSpin_);
    tControls->addWidget(tLoadBtn);
    tControls->addWidget(tCheckBtn);
    tLayout->addLayout(tControls);

    tableStatusTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("数据库")), trText(QStringLiteral("表名")),
                    trText(QStringLiteral("引擎")), trText(QStringLiteral("估算行数")),
                    trText(QStringLiteral("数据大小")), trText(QStringLiteral("索引大小")),
                    trText(QStringLiteral("备注"))},
        QVector<int>{100, 140, 82, 92, 92, 92, 130},
        QStringLiteral("distMysqlTableStatusTable"), tblCard);
    tableStatusTable_->setMinimumHeight(150);
    tLayout->addWidget(tableStatusTable_);
    pageLayout->addWidget(tblCard);
    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *DistMysqlToolsDialog::buildSessionAndSlowPage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(0, 0, 4, 0);
    pageLayout->setSpacing(12);

    auto *sessCard = makeCard(container);
    auto *seLayout = makeCardLayout(sessCard, trText(QStringLiteral("活跃会话与安全终止")));
    auto *seControls = new QHBoxLayout();
    seControls->setSpacing(8);
    fullProcessCheck_ = new CheckBox(trText(QStringLiteral("显示完整 SQL (FULL)")), sessCard);
    fullProcessCheck_->setChecked(true);
    auto *seLoadBtn = makeBtn(trText(QStringLiteral("刷新会话")), sessCard, true, &actionButtons_, [this] { onLoadSessions(); });
    seControls->addWidget(fullProcessCheck_);
    seControls->addStretch(1);
    seControls->addWidget(seLoadBtn);
    seLayout->addLayout(seControls);

    sessionTable_ = makeStyledTable(
        QStringList{QStringLiteral("ID"), trText(QStringLiteral("用户")),
                    trText(QStringLiteral("来源主机")), trText(QStringLiteral("库名")),
                    trText(QStringLiteral("命令")), trText(QStringLiteral("耗时(秒)")),
                    trText(QStringLiteral("状态")), QStringLiteral("SQL")},
        QVector<int>{72, 90, 130, 86, 78, 72, 110, 180},
        QStringLiteral("distMysqlSessionTable"), sessCard);
    sessionTable_->setMinimumHeight(140);
    seLayout->addWidget(sessionTable_);

    auto *killRow = new QHBoxLayout();
    killRow->setSpacing(8);
    killSessionIdInput_ = new TextInput(sessCard);
    killSessionIdInput_->setObjectName(QStringLiteral("distMysqlKillSessionInput"));
    killSessionIdInput_->setPlaceholderText(trText(QStringLiteral("输入正整数会话 ID")));
    auto *killPreviewBtn = makeBtn(trText(QStringLiteral("预览 KILL SQL")), sessCard, false, nullptr, [this] { previewKillSessionSql(); });
    auto *killQueryBtn = makeBtn(trText(QStringLiteral("终止查询")), sessCard, false, &actionButtons_, [this] { onKillSession(true); });
    auto *killConnBtn = makeBtn(trText(QStringLiteral("终止连接")), sessCard, false, &actionButtons_, [this] { onKillSession(false); });
    killRow->addWidget(new QLabel(trText(QStringLiteral("会话 ID")), sessCard));
    killRow->addWidget(killSessionIdInput_, 1);
    killRow->addWidget(killPreviewBtn);
    killRow->addWidget(killQueryBtn);
    killRow->addWidget(killConnBtn);
    seLayout->addLayout(killRow);
    connect(sessionTable_, &QTableWidget::currentCellChanged, this, [this](int row) {
        if (row >= 0 && sessionTable_->item(row, 0))
            killSessionIdInput_->setText(sessionTable_->item(row, 0)->text());
    });
    pageLayout->addWidget(sessCard);

    auto *trxCard = makeCard(container);
    auto *txLayout = makeCardLayout(trxCard, trText(QStringLiteral("分布式事务与锁等待")));
    auto *txControls = new QHBoxLayout();
    txControls->setSpacing(8);
    trxLimitSpin_ = new NumberInput(trxCard);
    trxLimitSpin_->setRange(1, 500);
    trxLimitSpin_->setValue(100);
    auto *txLoadBtn = makeBtn(trText(QStringLiteral("查询事务")), trxCard, false, &actionButtons_, [this] { onLoadTransactions(); });
    auto *txLockBtn = makeBtn(trText(QStringLiteral("锁等待链")), trxCard, false, &actionButtons_, [this] { onLoadLockWaits(); });
    txControls->addWidget(new QLabel(trText(QStringLiteral("上限")), trxCard));
    txControls->addWidget(trxLimitSpin_);
    txControls->addStretch(1);
    txControls->addWidget(txLoadBtn);
    txControls->addWidget(txLockBtn);
    txLayout->addLayout(txControls);

    transTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("事务 ID")), trText(QStringLiteral("状态")),
                    trText(QStringLiteral("开始时间")), trText(QStringLiteral("等待目标")),
                    trText(QStringLiteral("线程 ID")), trText(QStringLiteral("锁行数")),
                    trText(QStringLiteral("修改行数")), QStringLiteral("SQL")},
        QVector<int>{106, 86, 130, 100, 74, 68, 72, 160},
        QStringLiteral("distMysqlTransTable"), trxCard);
    transTable_->setMinimumHeight(130);
    txLayout->addWidget(transTable_);
    pageLayout->addWidget(trxCard);

    auto *slowCard = makeCard(container);
    auto *slLayout = makeCardLayout(slowCard, trText(QStringLiteral("慢 SQL 与 DDL 作业")));
    auto *slControls = new QHBoxLayout();
    slControls->setSpacing(8);
    slowLimitSpin_ = new NumberInput(slowCard);
    slowLimitSpin_->setRange(1, 500);
    slowLimitSpin_->setValue(50);
    auto *slLogicalBtn = makeBtn(trText(QStringLiteral("慢 SQL")), slowCard, false, &actionButtons_, [this] { onLoadSlowSql(false); });
    auto *slPhysBtn = makeBtn(trText(QStringLiteral("物理慢 SQL")), slowCard, false, &actionButtons_, [this] { onLoadSlowSql(true); });
    auto *slDdlBtn = makeBtn(trText(QStringLiteral("DDL 作业")), slowCard, false, &actionButtons_, [this] { onLoadDdlJobs(); });
    cancelDdlIdInput_ = new TextInput(slowCard);
    cancelDdlIdInput_->setPlaceholderText(trText(QStringLiteral("DDL Job ID")));
    auto *slCancelBtn = makeBtn(trText(QStringLiteral("取消 DDL")), slowCard, false, &actionButtons_, [this] { onCancelDdlJob(); });

    slControls->addWidget(new QLabel(trText(QStringLiteral("上限")), slowCard));
    slControls->addWidget(slowLimitSpin_);
    slControls->addWidget(slLogicalBtn);
    slControls->addWidget(slPhysBtn);
    slControls->addWidget(slDdlBtn);
    slControls->addWidget(cancelDdlIdInput_, 1);
    slControls->addWidget(slCancelBtn);
    slLayout->addLayout(slControls);

    slowTable_ = makeStyledTable(
        QStringList{QStringLiteral("ID"), trText(QStringLiteral("用户 / 来源")),
                    trText(QStringLiteral("数据库")), trText(QStringLiteral("耗时(ms)")),
                    trText(QStringLiteral("影响行 / 进度")), trText(QStringLiteral("时间 / 状态")),
                    QStringLiteral("SQL")},
        QVector<int>{100, 100, 90, 86, 86, 120, 180},
        QStringLiteral("distMysqlSlowTable"), slowCard);
    slowTable_->setMinimumHeight(130);
    slLayout->addWidget(slowTable_);
    pageLayout->addWidget(slowCard);
    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *DistMysqlToolsDialog::buildDdlAndBackupPage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(0, 0, 4, 0);
    pageLayout->setSpacing(12);

    auto *ddlCard = makeCard(container);
    auto *dLayout = makeCardLayout(ddlCard, trText(QStringLiteral("在线 DDL 调度与分区拆分预览")));
    auto *dForm = new QFormLayout();
    dForm->setHorizontalSpacing(12);
    dForm->setVerticalSpacing(8);

    auto *rebRow = new QHBoxLayout();
    rebalanceTargetInput_ = new TextInput(ddlCard);
    rebalanceTargetInput_->setPlaceholderText(trText(QStringLiteral("目标表名或库名")));
    rebalanceIsTableCheck_ = new CheckBox(trText(QStringLiteral("按表均衡")), ddlCard);
    rebalanceIsTableCheck_->setChecked(true);
    auto *rebPreviewBtn = makeBtn(trText(QStringLiteral("预览均衡 SQL")), ddlCard, false, nullptr, [this] { previewRebalanceSql(); });
    auto *rebRunBtn = makeBtn(trText(QStringLiteral("执行均衡")), ddlCard, false, &actionButtons_, [this] { onApplyRebalance(); });
    rebRow->addWidget(rebalanceTargetInput_, 1);
    rebRow->addWidget(rebalanceIsTableCheck_);
    rebRow->addWidget(rebPreviewBtn);
    rebRow->addWidget(rebRunBtn);
    dForm->addRow(trText(QStringLiteral("数据均衡")), rebRow);

    auto *moveRow = new QHBoxLayout();
    moveDbInput_ = new TextInput(ddlCard);
    moveDbInput_->setPlaceholderText(trText(QStringLiteral("逻辑库名")));
    moveStorageInput_ = new TextInput(ddlCard);
    moveStorageInput_->setPlaceholderText(trText(QStringLiteral("目标 Storage ID")));
    auto *movePreviewBtn = makeBtn(trText(QStringLiteral("预览迁库 SQL")), ddlCard, false, nullptr, [this] { onPreviewMoveDb(); });
    moveRow->addWidget(moveDbInput_, 1);
    moveRow->addWidget(moveStorageInput_, 1);
    moveRow->addWidget(movePreviewBtn);
    dForm->addRow(trText(QStringLiteral("迁移数据库")), moveRow);

    auto *splitRow = new QHBoxLayout();
    splitTableInput_ = new TextInput(ddlCard);
    splitTableInput_->setPlaceholderText(trText(QStringLiteral("表名")));
    splitPartInput_ = new TextInput(ddlCard);
    splitPartInput_->setPlaceholderText(trText(QStringLiteral("分区名")));
    splitSpecInput_ = new TextInput(ddlCard);
    splitSpecInput_->setPlaceholderText(trText(QStringLiteral("如 PARTITION p1a VALUES LESS THAN (100)")));
    auto *splitPreviewBtn = makeBtn(trText(QStringLiteral("预览拆分 SQL")), ddlCard, false, nullptr, [this] { onPreviewSplitPartition(); });
    splitRow->addWidget(splitTableInput_, 1);
    splitRow->addWidget(splitPartInput_, 1);
    splitRow->addWidget(splitSpecInput_, 2);
    splitRow->addWidget(splitPreviewBtn);
    dForm->addRow(trText(QStringLiteral("拆分分区")), splitRow);
    dLayout->addLayout(dForm);
    pageLayout->addWidget(ddlCard);

    auto *paramCard = makeCard(container);
    auto *pLayout = makeCardLayout(paramCard, trText(QStringLiteral("GTID 一致性与关键参数")));
    auto *pControls = new QHBoxLayout();
    pControls->setSpacing(8);
    paramPatternInput_ = new TextInput(paramCard);
    paramPatternInput_->setPlaceholderText(trText(QStringLiteral("参数名关键字过滤")));
    auto *gtidBtn = makeBtn(trText(QStringLiteral("GTID 检查")), paramCard, false, &actionButtons_, [this] { onLoadGtidCheck(); });
    auto *paramLoadBtn = makeBtn(trText(QStringLiteral("查询参数")), paramCard, true, &actionButtons_, [this] { onLoadParameters(); });
    pControls->addWidget(new QLabel(trText(QStringLiteral("关键字")), paramCard));
    pControls->addWidget(paramPatternInput_, 1);
    pControls->addWidget(gtidBtn);
    pControls->addWidget(paramLoadBtn);
    pLayout->addLayout(pControls);

    paramTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("参数名")), trText(QStringLiteral("当前值"))},
        QVector<int>{260, 420},
        QStringLiteral("distMysqlParamTable"), paramCard);
    paramTable_->setMinimumHeight(130);
    pLayout->addWidget(paramTable_);

    auto *setRow = new QHBoxLayout();
    setRow->setSpacing(8);
    setParamNameInput_ = new TextInput(paramCard);
    setParamNameInput_->setPlaceholderText(trText(QStringLiteral("参数名")));
    setParamValueInput_ = new TextInput(paramCard);
    setParamValueInput_->setPlaceholderText(trText(QStringLiteral("参数值")));
    setParamGlobalCheck_ = new CheckBox(QStringLiteral("GLOBAL"), paramCard);
    setParamGlobalCheck_->setChecked(true);
    auto *setPreviewBtn = makeBtn(trText(QStringLiteral("预览修改 SQL")), paramCard, false, nullptr, [this] { onPreviewSetParameter(); });
    setRow->addWidget(setParamNameInput_, 1);
    setRow->addWidget(setParamValueInput_, 1);
    setRow->addWidget(setParamGlobalCheck_);
    setRow->addWidget(setPreviewBtn);
    pLayout->addLayout(setRow);
    pageLayout->addWidget(paramCard);

    auto *bkCard = makeCard(container);
    auto *bLayout = makeCardLayout(bkCard, trText(QStringLiteral("脱敏备份命令向导")));
    auto *bForm = new QFormLayout();
    bForm->setHorizontalSpacing(12);
    bForm->setVerticalSpacing(8);

    backupToolSelect_ = new Select(bkCard);
    backupToolSelect_->setObjectName(QStringLiteral("distMysqlBackupToolSelect"));
    backupToolSelect_->addItem(QStringLiteral("mysqldump"), int(DistMysqlDbaBackupTool::Mysqldump));
    backupToolSelect_->addItem(QStringLiteral("mydumper"), int(DistMysqlDbaBackupTool::Mydumper));
    backupToolSelect_->addItem(QStringLiteral("xtrabackup"), int(DistMysqlDbaBackupTool::Xtrabackup));
    bForm->addRow(trText(QStringLiteral("备份工具")), backupToolSelect_);

    backupDbInput_ = new TextInput(bkCard);
    backupDbInput_->setText(profile_.database);
    backupDbInput_->setPlaceholderText(trText(QStringLiteral("留空表示全库")));
    bForm->addRow(trText(QStringLiteral("目标数据库")), backupDbInput_);

    backupOutputInput_ = new TextInput(bkCard);
    backupOutputInput_->setPlaceholderText(trText(QStringLiteral("备份输出文件或目录")));
    bForm->addRow(trText(QStringLiteral("输出路径")), backupOutputInput_);

    auto *optRow = new QHBoxLayout();
    optRow->setSpacing(12);
    backupThreadsSpin_ = new NumberInput(bkCard);
    backupThreadsSpin_->setRange(1, 64);
    backupThreadsSpin_->setValue(4);
    backupSingleTrxCheck_ = new CheckBox(QStringLiteral("single-transaction"), bkCard);
    backupSingleTrxCheck_->setChecked(true);
    backupGtidOffCheck_ = new CheckBox(QStringLiteral("set-gtid-purged=OFF"), bkCard);
    backupCompressCheck_ = new CheckBox(trText(QStringLiteral("启用压缩")), bkCard);
    backupPasswordlessCheck_ = new CheckBox(trText(QStringLiteral("无密码模式")), bkCard);
    optRow->addWidget(new QLabel(trText(QStringLiteral("并发线程")), bkCard));
    optRow->addWidget(backupThreadsSpin_);
    optRow->addWidget(backupSingleTrxCheck_);
    optRow->addWidget(backupGtidOffCheck_);
    optRow->addWidget(backupCompressCheck_);
    optRow->addWidget(backupPasswordlessCheck_);
    optRow->addStretch(1);
    bForm->addRow(trText(QStringLiteral("备份选项")), optRow);
    bLayout->addLayout(bForm);

    auto *bActions = new QHBoxLayout();
    bActions->addStretch(1);
    auto *bkPreviewBtn = new PushButton(trText(QStringLiteral("生成脱敏命令")), bkCard);
    bkPreviewBtn->setObjectName(QStringLiteral("distMysqlPreviewBackupBtn"));
    bkPreviewBtn->setProperty("primary", true);
    connect(bkPreviewBtn, &PushButton::clicked, this, [this] { previewBackupCommand(); });
    bActions->addWidget(bkPreviewBtn);
    bLayout->addLayout(bActions);
    pageLayout->addWidget(bkCard);
    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *DistMysqlToolsDialog::buildConsoleCard() {
    auto *card = makeCard(this);
    auto *layout = new QVBoxLayout(card);
    layout->setContentsMargins(14, 10, 14, 10);
    layout->setSpacing(6);

    auto *header = new QHBoxLayout();
    auto *title = new QLabel(trText(QStringLiteral("执行日志与 SQL 预览")), card);
    applyRelativeFont(title, 0, true);
    header->addWidget(title);
    header->addStretch(1);

    auto *copyBtn = makeBtn(trText(QStringLiteral("复制")), card, false, nullptr, [this] {
        if (auto *cb = QApplication::clipboard()) cb->setText(consoleOutput_->toPlainText());
        setStatusMessage(trText(QStringLiteral("已复制到剪贴板")));
    });
    auto *clearBtn = makeBtn(trText(QStringLiteral("清空")), card, false, nullptr, [this] { consoleOutput_->clear(); });
    header->addWidget(copyBtn);
    header->addWidget(clearBtn);
    layout->addLayout(header);

    consoleOutput_ = new MultiLineInput(card);
    consoleOutput_->setObjectName(QStringLiteral("distMysqlConsole"));
    consoleOutput_->setReadOnly(true);
    consoleOutput_->setProperty("i18nSkip", true);
    consoleOutput_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    layout->addWidget(consoleOutput_, 1);
    return card;
}

QWidget *DistMysqlToolsDialog::buildFooterBar() {
    auto *bar = new QWidget(this);
    auto *layout = new QHBoxLayout(bar);
    layout->setContentsMargins(2, 0, 2, 0);
    layout->setSpacing(8);

    footerStatus_ = new SingleLineStatusLabel(bar);
    footerStatus_->setObjectName(QStringLiteral("distMysqlStatusLabel"));
    footerStatus_->setProperty("i18nSkip", true);
    layout->addWidget(footerStatus_, 1);

    cancelBtn_ = makeBtn(trText(QStringLiteral("取消任务")), bar, false, nullptr, [this] { cancelActiveTask(); });
    cancelBtn_->setEnabled(false);
    layout->addWidget(cancelBtn_);

    closeBtn_ = makeBtn(trText(QStringLiteral("关闭")), bar, false, nullptr, [this] { close(); });
    layout->addWidget(closeBtn_);
    return bar;
}

void DistMysqlToolsDialog::refreshThemeStyles() {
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

void DistMysqlToolsDialog::switchToPage(int index) {
    if (!sidebar_ || !pages_)
        return;
    if (index >= 0 && index < pages_->count()) {
        sidebar_->setCurrentRow(index);
        pages_->setCurrentIndex(index);
    }
}

int DistMysqlToolsDialog::currentPageIndex() const {
    return pages_ ? pages_->currentIndex() : -1;
}

QString DistMysqlToolsDialog::consoleText() const {
    return consoleOutput_ ? consoleOutput_->toPlainText() : QString{};
}

void DistMysqlToolsDialog::setBackupFormValues(DistMysqlDbaBackupTool tool, const QString &database,
                                               const QString &outputPath, int threads, bool passwordless) {
    if (backupToolSelect_) {
        const int idx = backupToolSelect_->findData(int(tool));
        if (idx >= 0) backupToolSelect_->setCurrentIndex(idx);
    }
    if (backupDbInput_) backupDbInput_->setText(database);
    if (backupOutputInput_) backupOutputInput_->setText(outputPath);
    if (backupThreadsSpin_) backupThreadsSpin_->setValue(threads);
    if (backupPasswordlessCheck_) backupPasswordlessCheck_->setChecked(passwordless);
}

void DistMysqlToolsDialog::setSessionActionId(qint64 sessionId) {
    if (killSessionIdInput_)
        killSessionIdInput_->setText(QString::number(sessionId));
}

void DistMysqlToolsDialog::appendConsole(const QString &text) {
    if (!consoleOutput_)
        return;
    if (!consoleOutput_->toPlainText().isEmpty())
        consoleOutput_->appendPlainText(QString{});
    consoleOutput_->appendPlainText(text);
}

void DistMysqlToolsDialog::setStatusMessage(const QString &text, const QString &tone) {
    if (footerStatus_) {
        footerStatus_->setText(text);
        setStatusLabelTone(footerStatus_, tone);
    }
}

void DistMysqlToolsDialog::setHeaderBadge(const QString &text, const QString &kind) {
    polishBadge(statusBadge_, text, kind);
}

void DistMysqlToolsDialog::setBusy(bool busy, const QString &message) {
    busy_ = busy;
    if (cancelBtn_)
        cancelBtn_->setEnabled(busy);
    for (int i = 0; i < int(actionButtons_.size()); ++i) {
        if (actionButtons_.at(i))
            actionButtons_.at(i)->setEnabled(!busy);
    }
    if (busy) {
        setHeaderBadge(trText(QStringLiteral("执行中")), QStringLiteral("warning"));
        if (!message.isEmpty())
            setStatusMessage(message);
    }
}

void DistMysqlToolsDialog::cancelActiveTask() {
    if (activeCancel_) {
        activeCancel_->store(true);
        setStatusMessage(trText(QStringLiteral("正在取消任务")), QStringLiteral("warning"));
    }
}

void DistMysqlToolsDialog::startWorker(
    const QString &taskLabel,
    std::function<void(const Cancellation &, QPointer<DistMysqlToolsDialog>)> task) {
    if (busy_) {
        setStatusMessage(trText(QStringLiteral("已有后台任务正在运行")), QStringLiteral("warning"));
        return;
    }
    activeCancel_ = cancellation();
    const Cancellation cancel = activeCancel_;
    QPointer<DistMysqlToolsDialog> self(this);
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
                    self->finishWorkerWithError(trText(QStringLiteral("任务异常：%1")).arg(err));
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

void DistMysqlToolsDialog::finishWorkerWithError(const QString &error) {
    appendConsole(error);
    setHeaderBadge(trText(QStringLiteral("失败")), QStringLiteral("danger"));
    setStatusMessage(error, QStringLiteral("danger"));
    setBusy(false);
}

void DistMysqlToolsDialog::runSqlAction(const QString &taskLabel,
                                        const QString &sql,
                                        const QString &okBadge) {
    appendConsole(sql);
    const ConnectionProfile prof = profile_;
    startWorker(taskLabel, [prof, sql, okBadge](const Cancellation &cancel,
                                                QPointer<DistMysqlToolsDialog> self) {
        const QueryResult res = DistMysqlDbaExecuteSql(prof, sql, cancel);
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

void DistMysqlToolsDialog::runFetchSql(const QString &taskLabel,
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
                               QPointer<DistMysqlToolsDialog> self) mutable {
        const QueryResult res = DistMysqlDbaExecuteSql(prof, sql, cancel, limits);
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

void DistMysqlToolsDialog::previewSqlText(const QString &comment,
                                          const QString &sql,
                                          const QString &statusMsg) {
    appendConsole(QStringLiteral("-- %1\n%2").arg(comment, sql));
    setStatusMessage(statusMsg);
}

DistMysqlDbaBackupOptions DistMysqlToolsDialog::currentBackupOptions() const {
    DistMysqlDbaBackupOptions opts;
    if (backupToolSelect_)
        opts.tool = static_cast<DistMysqlDbaBackupTool>(backupToolSelect_->currentData().toInt());
    opts.host = profile_.host;
    opts.port = profile_.port;
    opts.user = profile_.user;
    opts.database = backupDbInput_ ? backupDbInput_->text().trimmed() : QString{};
    opts.outputPath = backupOutputInput_ ? backupOutputInput_->text().trimmed() : QString{};
    opts.threads = backupThreadsSpin_ ? backupThreadsSpin_->value() : 4;
    opts.singleTransaction = backupSingleTrxCheck_ ? backupSingleTrxCheck_->isChecked() : true;
    opts.gtidPurgedOff = backupGtidOffCheck_ ? backupGtidOffCheck_->isChecked() : false;
    opts.compress = backupCompressCheck_ ? backupCompressCheck_->isChecked() : false;
    opts.passwordless = backupPasswordlessCheck_ ? backupPasswordlessCheck_->isChecked() : false;
    return opts;
}

void DistMysqlToolsDialog::previewClusterSql() {
    previewSqlText(QStringLiteral("Cluster Nodes"), DistMysqlDbaBuildClusterNodesSql(engine_),
                   trText(QStringLiteral("已生成集群节点 SQL 预览")));
}

void DistMysqlToolsDialog::previewTopologySql() {
    runSafe([this] {
        previewSqlText(QStringLiteral("Topology"),
                       DistMysqlDbaBuildTopologySql(engine_, topoTableInput_->text()),
                       trText(QStringLiteral("已生成分片拓扑 SQL 预览")));
    }, [this](const QString &e) { setStatusMessage(e, QStringLiteral("danger")); });
}

void DistMysqlToolsDialog::previewSkewCheckSql() {
    runSafe([this] {
        const QString tbl = shardTableInput_->text().trimmed();
        const QString sql = tbl.isEmpty() ? DistMysqlDbaBuildTableRulesSql(engine_)
                                          : DistMysqlDbaBuildPartitionsSql(engine_, tbl, shardSchemaInput_->text());
        previewSqlText(QStringLiteral("Sharding / Partitions"), sql,
                       trText(QStringLiteral("已生成分片与分区查询 SQL 预览")));
    }, [this](const QString &e) { setStatusMessage(e, QStringLiteral("danger")); });
}

void DistMysqlToolsDialog::previewKillSessionSql() {
    bool ok = false;
    const qint64 sid = killSessionIdInput_->text().trimmed().toLongLong(&ok);
    if (!ok) {
        setStatusMessage(trText(QStringLiteral("会话 ID 必须为有效的正整数")), QStringLiteral("danger"));
        return;
    }
    runSafe([this, sid] {
        previewSqlText(QStringLiteral("Kill Session"), DistMysqlDbaBuildKillSessionSql(sid, true),
                       trText(QStringLiteral("已生成终止会话 SQL 预览")));
    }, [this](const QString &e) { setStatusMessage(e, QStringLiteral("danger")); });
}

void DistMysqlToolsDialog::previewRebalanceSql() {
    runSafe([this] {
        previewSqlText(QStringLiteral("Rebalance"),
                       DistMysqlDbaBuildRebalanceSql(engine_, rebalanceTargetInput_->text(), rebalanceIsTableCheck_->isChecked()),
                       trText(QStringLiteral("已生成数据均衡 SQL 预览")));
    }, [this](const QString &e) { setStatusMessage(e, QStringLiteral("danger")); });
}

void DistMysqlToolsDialog::previewBackupCommand() {
    runSafe([this] {
        appendConsole(QStringLiteral("# Backup CLI (redacted)\n%1").arg(DistMysqlDbaBuildBackupCommand(currentBackupOptions())));
        setStatusMessage(trText(QStringLiteral("已生成脱敏备份命令")));
    }, [this](const QString &e) { setStatusMessage(e, QStringLiteral("danger")); });
}

void DistMysqlToolsDialog::onRefreshStatus() { onLoadClusterNodes(); }

void DistMysqlToolsDialog::onLoadClusterNodes() {
    runFetchSql(trText(QStringLiteral("正在读取集群节点")), QStringLiteral("Cluster Nodes"),
                DistMysqlDbaBuildClusterNodesSql(engine_), 200, [this](const QueryResult &res) {
        const auto nodes = DistMysqlDbaParseClusterNodes(res, engine_);
        populateNodesTable(nodes);
        setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
        setStatusMessage(trText(QStringLiteral("已加载 %1 条节点记录")).arg(int(nodes.size())));
    });
}

void DistMysqlToolsDialog::onLoadTopology() {
    runSafe([this] {
        runFetchSql(trText(QStringLiteral("正在读取分片拓扑")), QStringLiteral("Topology"),
                    DistMysqlDbaBuildTopologySql(engine_, topoTableInput_->text()), 200,
                    [this](const QueryResult &res) {
            const auto entries = DistMysqlDbaParseTopology(res);
            populateTopologyTable(entries);
            setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
            setStatusMessage(trText(QStringLiteral("已加载 %1 条拓扑记录")).arg(int(entries.size())));
        });
    }, [this](const QString &e) { setStatusMessage(e, QStringLiteral("danger")); });
}

void DistMysqlToolsDialog::onLoadReplication() {
    runFetchSql(trText(QStringLiteral("正在读取复制状态")), QStringLiteral("Replication Status"),
                DistMysqlDbaBuildReplicationStatusSql(engine_), 200, [this](const QueryResult &res) {
        const auto entries = DistMysqlDbaParseReplicationStatus(res);
        populateReplTable(entries);
        setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
        setStatusMessage(trText(QStringLiteral("已加载 %1 条复制状态")).arg(int(entries.size())));
    });
}

void DistMysqlToolsDialog::onLoadExtraTopology() {
    const bool isPx = (engine_ == DistMysqlDbaEngine::PolarDbX);
    runFetchSql(isPx ? trText(QStringLiteral("正在读取 MPP 节点")) : trText(QStringLiteral("正在读取强同步状态")),
                QStringLiteral("Extended Topology"),
                isPx ? DistMysqlDbaBuildPolarDbXMppSql() : DistMysqlDbaBuildTdSqlStrongSyncSql(), 200,
                [this, isPx](const QueryResult &res) {
        if (isPx) populateNodesTable(DistMysqlDbaParseClusterNodes(res, engine_));
        else populateReplTable(DistMysqlDbaParseReplicationStatus(res));
        setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
        setStatusMessage(formatQueryResultSummary(res));
    });
}

void DistMysqlToolsDialog::onLoadShards() {
    runSafe([this] {
        runFetchSql(trText(QStringLiteral("正在读取拆分规则")), QStringLiteral("Table Rules"),
                    DistMysqlDbaBuildTableRulesSql(engine_, shardTableInput_->text()), 200,
                    [this](const QueryResult &res) {
            const auto shards = DistMysqlDbaParseShards(res);
            populateShardTable(shards);
            setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
            setStatusMessage(trText(QStringLiteral("已加载 %1 条分片规则")).arg(int(shards.size())));
        });
    }, [this](const QString &e) { setStatusMessage(e, QStringLiteral("danger")); });
}

void DistMysqlToolsDialog::onLoadTableGroups() {
    runFetchSql(trText(QStringLiteral("正在读取表组信息")), QStringLiteral("Table Groups"),
                DistMysqlDbaBuildTableGroupSql(engine_), 200, [this](const QueryResult &res) {
        const auto shards = DistMysqlDbaParseShards(res);
        populateShardTable(shards);
        setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
        setStatusMessage(trText(QStringLiteral("已加载 %1 条表组记录")).arg(int(shards.size())));
    });
}

void DistMysqlToolsDialog::onLoadPartitions() {
    runSafe([this] {
        runFetchSql(trText(QStringLiteral("正在读取分区分布")), QStringLiteral("Partitions"),
                    DistMysqlDbaBuildPartitionsSql(engine_, shardTableInput_->text(), shardSchemaInput_->text()), 200,
                    [this](const QueryResult &res) {
            const auto shards = DistMysqlDbaParseShards(res);
            populateShardTable(shards);
            setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
            setStatusMessage(trText(QStringLiteral("已加载 %1 条分区记录")).arg(int(shards.size())));
        });
    }, [this](const QString &e) { setStatusMessage(e, QStringLiteral("danger")); });
}

void DistMysqlToolsDialog::onLoadTableStatus() {
    runSafe([this] {
        const int lim = tableLimitSpin_->value();
        runFetchSql(trText(QStringLiteral("正在读取表容量")), QStringLiteral("Table Status"),
                    DistMysqlDbaBuildTableStatusSql(tablePatternInput_->text(), lim), lim,
                    [this](const QueryResult &res) {
            const auto tables = DistMysqlDbaParseTableStatus(res);
            populateTableStatusTable(tables);
            setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
            setStatusMessage(trText(QStringLiteral("已加载 %1 张表状态")).arg(int(tables.size())));
        });
    }, [this](const QString &e) { setStatusMessage(e, QStringLiteral("danger")); });
}

void DistMysqlToolsDialog::onCheckTable() {
    runSafe([this] {
        runSqlAction(trText(QStringLiteral("正在检查表完整性")),
                     DistMysqlDbaBuildCheckTableSql(tablePatternInput_->text()), trText(QStringLiteral("完成")));
    }, [this](const QString &e) { setStatusMessage(e, QStringLiteral("danger")); });
}

void DistMysqlToolsDialog::onLoadSessions() {
    runFetchSql(trText(QStringLiteral("正在读取活跃会话")), QStringLiteral("Sessions"),
                DistMysqlDbaBuildSessionsSql(engine_, fullProcessCheck_->isChecked()), 200,
                [this](const QueryResult &res) {
        const auto sessions = DistMysqlDbaParseSessions(res);
        populateSessionTable(sessions);
        setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
        setStatusMessage(trText(QStringLiteral("已加载 %1 个活跃会话")).arg(int(sessions.size())));
    });
}

void DistMysqlToolsDialog::onKillSession(bool queryOnly) {
    bool ok = false;
    const qint64 sid = killSessionIdInput_->text().trimmed().toLongLong(&ok);
    if (!ok) {
        setStatusMessage(trText(QStringLiteral("会话 ID 必须为有效的正整数")), QStringLiteral("danger"));
        return;
    }
    runSafe([this, sid, queryOnly] {
        runSqlAction(queryOnly ? trText(QStringLiteral("正在终止查询")) : trText(QStringLiteral("正在终止连接")),
                     DistMysqlDbaBuildKillSessionSql(sid, queryOnly), trText(QStringLiteral("完成")));
    }, [this](const QString &e) { setStatusMessage(e, QStringLiteral("danger")); });
}

void DistMysqlToolsDialog::onLoadTransactions() {
    const int lim = trxLimitSpin_->value();
    runFetchSql(trText(QStringLiteral("正在读取分布式事务")), QStringLiteral("Transactions"),
                DistMysqlDbaBuildTransactionsSql(engine_, lim), lim, [this](const QueryResult &res) {
        const auto entries = DistMysqlDbaParseTransactions(res);
        populateTransTable(entries);
        setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
        setStatusMessage(trText(QStringLiteral("已加载 %1 条事务记录")).arg(int(entries.size())));
    });
}

void DistMysqlToolsDialog::onLoadLockWaits() {
    const int lim = trxLimitSpin_->value();
    runFetchSql(trText(QStringLiteral("正在检测锁等待链")), QStringLiteral("Lock Waits"),
                DistMysqlDbaBuildLockWaitsSql(engine_, lim), lim, [this](const QueryResult &res) {
        const auto entries = DistMysqlDbaParseTransactions(res);
        populateTransTable(entries);
        setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
        setStatusMessage(trText(QStringLiteral("检测到 %1 条锁等待记录")).arg(int(entries.size())));
    });
}

void DistMysqlToolsDialog::onLoadSlowSql(bool physical) {
    const int lim = slowLimitSpin_->value();
    runFetchSql(physical ? trText(QStringLiteral("正在读取物理慢 SQL")) : trText(QStringLiteral("正在读取慢 SQL")),
                physical ? QStringLiteral("Physical Slow SQL") : QStringLiteral("Slow SQL"),
                DistMysqlDbaBuildSlowSqlSql(engine_, physical, lim), lim, [this](const QueryResult &res) {
        const auto entries = DistMysqlDbaParseSlowSql(res);
        populateSlowTable(entries);
        setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
        setStatusMessage(trText(QStringLiteral("已加载 %1 条慢 SQL 记录")).arg(int(entries.size())));
    });
}

void DistMysqlToolsDialog::onLoadDdlJobs() {
    runFetchSql(trText(QStringLiteral("正在读取 DDL 作业")), QStringLiteral("DDL Jobs"),
                DistMysqlDbaBuildDdlJobsSql(engine_, slowLimitSpin_->value()), 200,
                [this](const QueryResult &res) {
        const auto entries = DistMysqlDbaParseSlowSql(res);
        populateSlowTable(entries);
        setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
        setStatusMessage(trText(QStringLiteral("已加载 %1 条 DDL 作业")).arg(int(entries.size())));
    });
}

void DistMysqlToolsDialog::onCancelDdlJob() {
    bool ok = false;
    const qint64 jobId = cancelDdlIdInput_->text().trimmed().toLongLong(&ok);
    if (!ok) {
        setStatusMessage(trText(QStringLiteral("DDL 作业 ID 必须为有效的正整数")), QStringLiteral("danger"));
        return;
    }
    runSafe([this, jobId] {
        runSqlAction(trText(QStringLiteral("正在取消 DDL 作业")),
                     DistMysqlDbaBuildCancelDdlSql(engine_, jobId), trText(QStringLiteral("完成")));
    }, [this](const QString &e) { setStatusMessage(e, QStringLiteral("danger")); });
}

void DistMysqlToolsDialog::onApplyRebalance() {
    runSafe([this] {
        runSqlAction(trText(QStringLiteral("正在执行数据均衡")),
                     DistMysqlDbaBuildRebalanceSql(engine_, rebalanceTargetInput_->text(), rebalanceIsTableCheck_->isChecked()),
                     trText(QStringLiteral("完成")));
    }, [this](const QString &e) { setStatusMessage(e, QStringLiteral("danger")); });
}

void DistMysqlToolsDialog::onPreviewMoveDb() {
    runSafe([this] {
        previewSqlText(QStringLiteral("Move Database"),
                       DistMysqlDbaBuildMoveDatabaseSql(moveDbInput_->text(), moveStorageInput_->text()),
                       trText(QStringLiteral("已生成迁库 SQL 预览")));
    }, [this](const QString &e) { setStatusMessage(e, QStringLiteral("danger")); });
}

void DistMysqlToolsDialog::onPreviewSplitPartition() {
    runSafe([this] {
        previewSqlText(QStringLiteral("Split Partition"),
                       DistMysqlDbaBuildSplitPartitionSql(splitTableInput_->text(), splitPartInput_->text(), splitSpecInput_->text()),
                       trText(QStringLiteral("已生成分区拆分 SQL 预览")));
    }, [this](const QString &e) { setStatusMessage(e, QStringLiteral("danger")); });
}

void DistMysqlToolsDialog::onLoadGtidCheck() {
    runFetchSql(trText(QStringLiteral("正在检查 GTID 一致性")), QStringLiteral("GTID Check"),
                DistMysqlDbaBuildGtidCheckSql(engine_), 100, [this](const QueryResult &res) {
        const auto params = DistMysqlDbaParseParameters(res);
        populateParamTable(params);
        setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
        setStatusMessage(trText(QStringLiteral("已读取 %1 项 GTID 状态")).arg(int(params.size())));
    });
}

void DistMysqlToolsDialog::onLoadParameters() {
    runSafe([this] {
        runFetchSql(trText(QStringLiteral("正在读取参数列表")), QStringLiteral("Parameters"),
                    DistMysqlDbaBuildParametersSql(engine_, paramPatternInput_->text()), 200,
                    [this](const QueryResult &res) {
            const auto params = DistMysqlDbaParseParameters(res);
            populateParamTable(params);
            setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
            setStatusMessage(trText(QStringLiteral("已加载 %1 项参数")).arg(int(params.size())));
        });
    }, [this](const QString &e) { setStatusMessage(e, QStringLiteral("danger")); });
}

void DistMysqlToolsDialog::onPreviewSetParameter() {
    runSafe([this] {
        previewSqlText(QStringLiteral("Set Parameter"),
                       DistMysqlDbaBuildSetParameterSql(setParamNameInput_->text(), setParamValueInput_->text(), setParamGlobalCheck_->isChecked()),
                       trText(QStringLiteral("已生成参数修改 SQL 预览")));
    }, [this](const QString &e) { setStatusMessage(e, QStringLiteral("danger")); });
}

void DistMysqlToolsDialog::populateNodesTable(const QVector<DistMysqlDbaNodeEntry> &nodes) {
    nodesTable_->setRowCount(int(nodes.size()));
    const Qt::Alignment lA = Qt::AlignLeft | Qt::AlignVCenter;
    const QVector<Qt::Alignment> aligns{lA, Qt::AlignCenter, lA, Qt::AlignRight | Qt::AlignVCenter, Qt::AlignCenter, Qt::AlignCenter, lA};
    for (int r = 0; r < int(nodes.size()); ++r) {
        const auto &n = nodes.at(r);
        setRowValues(nodesTable_, r, QStringList{n.id, n.role, n.host, n.port > 0 ? numText(n.port) : QString{}, n.status, n.health, n.detail}, aligns);
    }
}

void DistMysqlToolsDialog::populateTopologyTable(const QVector<DistMysqlDbaTopologyEntry> &entries) {
    topoTable_->setRowCount(int(entries.size()));
    for (int r = 0; r < int(entries.size()); ++r) {
        const auto &t = entries.at(r);
        setRowValues(topoTable_, r, QStringList{t.groupName, t.tableName, t.partitionName, t.subpartitionName, t.endpoint, t.role, t.status});
    }
}

void DistMysqlToolsDialog::populateReplTable(const QVector<DistMysqlDbaReplStatusEntry> &entries) {
    replTable_->setRowCount(int(entries.size()));
    const Qt::Alignment lA = Qt::AlignLeft | Qt::AlignVCenter;
    const Qt::Alignment rA = Qt::AlignRight | Qt::AlignVCenter;
    const QVector<Qt::Alignment> aligns{lA, rA, Qt::AlignCenter, Qt::AlignCenter, rA, lA, lA};
    for (int r = 0; r < int(entries.size()); ++r) {
        const auto &e = entries.at(r);
        const QString col0 = e.sourceHost.isEmpty() ? e.extraName : e.sourceHost;
        const QString col5 = e.executedGtidSet.isEmpty() ? e.extraValue : e.executedGtidSet;
        const QString lag = e.secondsBehind >= 0 ? numText(e.secondsBehind) : QString{};
        setRowValues(replTable_, r, QStringList{col0, e.sourcePort > 0 ? numText(e.sourcePort) : QString{}, e.ioRunning, e.sqlRunning, lag, col5, e.lastError}, aligns);
    }
}

void DistMysqlToolsDialog::populateShardTable(const QVector<DistMysqlDbaShardEntry> &shards) {
    shardTable_->setRowCount(int(shards.size()));
    const Qt::Alignment lA = Qt::AlignLeft | Qt::AlignVCenter;
    const Qt::Alignment rA = Qt::AlignRight | Qt::AlignVCenter;
    const QVector<Qt::Alignment> aligns{lA, lA, lA, lA, rA, rA, lA};
    for (int r = 0; r < int(shards.size()); ++r) {
        const auto &s = shards.at(r);
        setRowValues(shardTable_, r, QStringList{s.tableName, s.groupOrPartition, s.shardKey, s.ruleOrMethod, numText(s.rowCount), formatBytes(s.dataBytes), s.detail}, aligns);
    }
    const DistMysqlDbaSkewReport report = DistMysqlDbaAnalyzeSkew(shards);
    if (skewSummaryLabel_)
        skewSummaryLabel_->setText(report.summary);
    if (report.severity == QLatin1String("critical"))
        polishBadge(skewBadge_, trText(QStringLiteral("严重倾斜")), QStringLiteral("danger"));
    else if (report.severity == QLatin1String("warning"))
        polishBadge(skewBadge_, trText(QStringLiteral("轻度倾斜")), QStringLiteral("warning"));
    else
        polishBadge(skewBadge_, trText(QStringLiteral("分布均衡")), QStringLiteral("success"));
}

void DistMysqlToolsDialog::populateTableStatusTable(const QVector<DistMysqlDbaTableStatusEntry> &tables) {
    tableStatusTable_->setRowCount(int(tables.size()));
    const Qt::Alignment lA = Qt::AlignLeft | Qt::AlignVCenter;
    const Qt::Alignment rA = Qt::AlignRight | Qt::AlignVCenter;
    const QVector<Qt::Alignment> aligns{lA, lA, Qt::AlignCenter, rA, rA, rA, lA};
    for (int r = 0; r < int(tables.size()); ++r) {
        const auto &t = tables.at(r);
        setRowValues(tableStatusTable_, r, QStringList{t.schemaName, t.tableName, t.engine, numText(t.rowCount), formatBytes(t.dataBytes), formatBytes(t.indexBytes), t.comment}, aligns);
    }
}

void DistMysqlToolsDialog::populateSessionTable(const QVector<DistMysqlDbaSessionEntry> &sessions) {
    sessionTable_->setRowCount(int(sessions.size()));
    const Qt::Alignment lA = Qt::AlignLeft | Qt::AlignVCenter;
    const Qt::Alignment rA = Qt::AlignRight | Qt::AlignVCenter;
    const QVector<Qt::Alignment> aligns{rA, lA, lA, lA, Qt::AlignCenter, rA, lA, lA};
    for (int r = 0; r < int(sessions.size()); ++r) {
        const auto &s = sessions.at(r);
        setRowValues(sessionTable_, r, QStringList{numText(s.id), s.user, s.host, s.db, s.command, numText(s.timeSec), s.state, s.info.simplified().left(200)}, aligns);
    }
}

void DistMysqlToolsDialog::populateTransTable(const QVector<DistMysqlDbaTransEntry> &entries) {
    transTable_->setRowCount(int(entries.size()));
    const Qt::Alignment lA = Qt::AlignLeft | Qt::AlignVCenter;
    const Qt::Alignment rA = Qt::AlignRight | Qt::AlignVCenter;
    const QVector<Qt::Alignment> aligns{lA, Qt::AlignCenter, lA, lA, rA, rA, rA, lA};
    for (int r = 0; r < int(entries.size()); ++r) {
        const auto &t = entries.at(r);
        setRowValues(transTable_, r, QStringList{t.trxId, t.state, t.started, t.waitingOn, numText(t.threadId), numText(t.rowsLocked), numText(t.rowsModified), t.query.simplified().left(180)}, aligns);
    }
}

void DistMysqlToolsDialog::populateSlowTable(const QVector<DistMysqlDbaSlowSqlEntry> &entries) {
    slowTable_->setRowCount(int(entries.size()));
    const Qt::Alignment lA = Qt::AlignLeft | Qt::AlignVCenter;
    const Qt::Alignment rA = Qt::AlignRight | Qt::AlignVCenter;
    const QVector<Qt::Alignment> aligns{lA, lA, lA, rA, rA, lA, lA};
    for (int r = 0; r < int(entries.size()); ++r) {
        const auto &s = entries.at(r);
        setRowValues(slowTable_, r, QStringList{s.id, s.user, s.db, fixedText(s.elapsedMs, 1), numText(s.rowsOrAffected), s.startTime, s.sqlText.simplified().left(200)}, aligns);
    }
}

void DistMysqlToolsDialog::populateParamTable(const QVector<DistMysqlDbaParamEntry> &params) {
    paramTable_->setRowCount(int(params.size()));
    for (int r = 0; r < int(params.size()); ++r) {
        const auto &p = params.at(r);
        setRowValues(paramTable_, r, QStringList{p.name, p.value});
    }
}

} // namespace quesail::ui
