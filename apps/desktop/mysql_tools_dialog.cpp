// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "dba_cluster_attach.hpp"
#include "mysql_tools_dialog.hpp"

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
#include <QPair>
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

QString sampleInnoDbStatusText() {
    return QStringLiteral(
        "=====================================\n"
        "2026-12-24 10:15:30 0x7f1a2c3d4700 INNODB MONITOR OUTPUT\n"
        "=====================================\n"
        "Per second averages calculated from the last 12 seconds\n"
        "------------\n"
        "TRANSACTIONS\n"
        "------------\n"
        "Trx id counter 948211\n"
        "Purge done for trx's n:o < 948190 undo n:o < 0 state: running but idle\n"
        "History list length 38\n"
        "LIST OF TRANSACTIONS FOR EACH SESSION:\n"
        "---TRANSACTION 421234567890, not started\n"
        "0 lock struct(s), heap size 1136, 0 row lock(s)\n"
        "---TRANSACTION 948208, ACTIVE 14 sec starting index read\n"
        "mysql tables in use 1, locked 1\n"
        "LOCK WAIT 3 lock struct(s), heap size 1136, 2 row lock(s)\n"
        "---TRANSACTION 948205, ACTIVE 21 sec\n"
        "2 lock struct(s), heap size 1136, 1 row lock(s)\n"
        "------------------------\n"
        "LATEST DETECTED DEADLOCK\n"
        "------------------------\n"
        "2026-12-24 10:14:52 0x7f1a2c3d4700\n"
        "*** (1) TRANSACTION:\n"
        "TRANSACTION 948188, ACTIVE 4 sec starting index read\n"
        "UPDATE app_db.orders SET status = 'PAID' WHERE id = 1001;\n"
        "*** (1) WAITING FOR THIS LOCK TO BE GRANTED:\n"
        "RECORD LOCKS space id 42 page no 4 n bits 72 index PRIMARY of table `app_db`.`orders` lock_mode X waiting\n"
        "*** (2) TRANSACTION:\n"
        "TRANSACTION 948189, ACTIVE 3 sec updating or deleting\n"
        "UPDATE app_db.orders SET status = 'CANCELLED' WHERE id = 1001;\n"
        "*** WE ROLL BACK TRANSACTION (1)\n"
        "----------------------\n"
        "BUFFER POOL AND MEMORY\n"
        "----------------------\n"
        "Total large memory allocated 2198863872\n"
        "Buffer pool size   131072\n"
        "Free buffers       8192\n"
        "Database pages     121450\n"
        "Buffer pool hit rate 998 / 1000, young-making rate 0 / 1000 not 0 / 1000\n"
        "----------------------------\n"
        "END OF INNODB MONITOR OUTPUT\n"
        "============================\n");
}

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

QString connectionSubtitle(const ConnectionProfile &profile) {
    const QString host = profile.host.trimmed().isEmpty() ? QStringLiteral("127.0.0.1") : profile.host.trimmed();
    const QString db = profile.database.trimmed().isEmpty() ? QStringLiteral("(default)") : profile.database.trimmed();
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

void fillRow(QTableWidget *table, int row, const QVector<QPair<QString, Qt::Alignment>> &cells) {
    for (int c = 0; c < int(cells.size()); ++c) {
        table->setItem(row, c, makeTextItem(cells.at(c).first, cells.at(c).second));
    }
}

void updateBadge(QLabel *label, const QString &text, const QString &kind) {
    if (!label)
        return;
    label->setText(text);
    label->setProperty("badgeKind", kind);
    if (auto *st = label->style()) {
        st->unpolish(label);
        st->polish(label);
    }
}

QVBoxLayout *makePageLayout(QWidget *container) {
    auto *layout = new QVBoxLayout(container);
    layout->setContentsMargins(0, 0, 4, 0);
    layout->setSpacing(12);
    return layout;
}

QVBoxLayout *makeCardLayout(QFrame *card, const QString &title = {}) {
    auto *layout = new QVBoxLayout(card);
    layout->setContentsMargins(16, 16, 16, 16);
    layout->setSpacing(10);
    if (!title.isEmpty()) {
        auto *lbl = new QLabel(trText(title), card);
        applyRelativeFont(lbl, 1, true);
        layout->addWidget(lbl);
    }
    return layout;
}

QHBoxLayout *makeCardHeader(QFrame *card, const QString &title) {
    auto *header = new QHBoxLayout();
    auto *lbl = new QLabel(trText(title), card);
    applyRelativeFont(lbl, 1, true);
    header->addWidget(lbl);
    header->addStretch(1);
    return header;
}

} // namespace

MysqlToolsDialog::MysqlToolsDialog(const ConnectionProfile &profile, QWidget *parent)
    : Dialog(parent), profile_(profile) {
    setAttribute(Qt::WA_DeleteOnClose, true);
    setObjectName(QStringLiteral("mysqlToolsDialog"));
    setWindowTitle(trText(QStringLiteral("MySQL / MariaDB DBA 工具箱")));
    resize(1020, 700);
    setMinimumSize(860, 580);

    buildUi();
    applyTheme(this);
    bindThemeRefresh(this, [this] { refreshThemeStyles(); });
    refreshThemeStyles();
    setStatusMessage(trText(QStringLiteral("就绪")));
}

MysqlToolsDialog::~MysqlToolsDialog() {
    if (activeCancel_)
        activeCancel_->store(true);
}

bool MysqlToolsDialog::isMariaDbProfile() const {
    return profile_.driver == DatabaseKind::MariaDB ||
           profile_.serverVersion.contains(QStringLiteral("MariaDB"), Qt::CaseInsensitive);
}

void MysqlToolsDialog::buildUi() {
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
    sidebar_->setObjectName(QStringLiteral("mysqlSidebar"));
    sidebar_->setFixedWidth(188);
    sidebar_->addItem(trText(QStringLiteral("慢 SQL 与摘要")));
    sidebar_->addItem(trText(QStringLiteral("InnoDB 锁与状态")));
    sidebar_->addItem(trText(QStringLiteral("复制与 Binlog")));
    sidebar_->addItem(trText(QStringLiteral("表碎片与备份向导")));
    topLayout->addWidget(sidebar_);

    pages_ = new QStackedWidget(topPane);
    pages_->setObjectName(QStringLiteral("mysqlPages"));
    pages_->addWidget(buildSlowDigestPage());
    pages_->addWidget(buildInnoDbPage());
    pages_->addWidget(buildReplicationPage());
    pages_->addWidget(buildFragBackupPage());
    attachClusterPagesToDbaDialog(sidebar_, pages_, profile_, [this](const QString &msg) { appendConsole(msg); });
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

QFrame *MysqlToolsDialog::makeCard(QWidget *parent) {
    auto *card = new QFrame(parent);
    styleCardPanel(card);
    cards_.append(card);
    return card;
}

QWidget *MysqlToolsDialog::wrapInScrollPage(QWidget *content) {
    auto *scroll = new QScrollArea(pages_);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    scroll->setWidget(content);
    return scroll;
}

QTableWidget *MysqlToolsDialog::makeStyledTable(const QStringList &headers,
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

QWidget *MysqlToolsDialog::buildHeaderCard() {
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

    auto *title = new QLabel(trText(QStringLiteral("MySQL / MariaDB DBA 工具箱")), card);
    applyRelativeFont(title, 3, true);
    textCol->addWidget(title);

    auto *subtitle = new QLabel(connectionSubtitle(profile_), card);
    subtitle->setProperty("i18nSkip", true);
    subtitle->setProperty("muted", true);
    textCol->addWidget(subtitle);
    layout->addLayout(textCol, 1);

    statusBadge_ = makeBadgeLabel(trText(QStringLiteral("就绪")), QStringLiteral("default"), card);
    layout->addWidget(statusBadge_);

    refreshStatusBtn_ = new PushButton(trText(QStringLiteral("刷新状态")), card);
    connect(refreshStatusBtn_, &PushButton::clicked, this, [this] { onRefreshStatus(); });
    layout->addWidget(refreshStatusBtn_);

    return card;
}

QWidget *MysqlToolsDialog::buildSlowDigestPage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = makePageLayout(container);

    // Card 1: Top Digest SQL
    auto *digestCard = makeCard(container);
    auto *dLayout = makeCardLayout(digestCard, QStringLiteral("Top Digest 慢 SQL 摘要"));

    auto *dBar = new QHBoxLayout();
    dBar->setSpacing(8);
    dBar->addWidget(new QLabel(trText(QStringLiteral("数据库过滤")), digestCard));
    digestSchemaInput_ = new TextInput(digestCard);
    digestSchemaInput_->setText(profile_.database.trimmed());
    digestSchemaInput_->setPlaceholderText(trText(QStringLiteral("留空表示全部")));
    digestSchemaInput_->setMaximumWidth(150);
    dBar->addWidget(digestSchemaInput_);

    dBar->addWidget(new QLabel(trText(QStringLiteral("排序")), digestCard));
    digestSortSelect_ = new Select(digestCard);
    digestSortSelect_->addItem(trText(QStringLiteral("平均耗时")), QStringLiteral("avg_time"));
    digestSortSelect_->addItem(trText(QStringLiteral("最大耗时")), QStringLiteral("max_time"));
    digestSortSelect_->addItem(trText(QStringLiteral("执行次数")), QStringLiteral("count"));
    digestSortSelect_->addItem(trText(QStringLiteral("扫描行数")), QStringLiteral("rows_examined"));
    digestSortSelect_->addItem(trText(QStringLiteral("未用索引")), QStringLiteral("no_index"));
    dBar->addWidget(digestSortSelect_);

    dBar->addWidget(new QLabel(trText(QStringLiteral("条数")), digestCard));
    digestLimitSpin_ = new NumberInput(digestCard);
    digestLimitSpin_->setRange(1, 500);
    digestLimitSpin_->setValue(50);
    dBar->addWidget(digestLimitSpin_);
    dBar->addStretch(1);

    auto *previewBtn = new PushButton(trText(QStringLiteral("预览 SQL")), digestCard);
    connect(previewBtn, &PushButton::clicked, this, [this] { onPreviewDigestsSql(); });
    dBar->addWidget(previewBtn);

    digestLoadBtn_ = new PushButton(trText(QStringLiteral("加载摘要")), digestCard);
    digestLoadBtn_->setProperty("primary", true);
    connect(digestLoadBtn_, &PushButton::clicked, this, [this] { onLoadDigests(); });
    dBar->addWidget(digestLoadBtn_);
    dLayout->addLayout(dBar);

    digestTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("库名")), trText(QStringLiteral("执行次数")),
                    trText(QStringLiteral("平均(ms)")), trText(QStringLiteral("最大(ms)")),
                    trText(QStringLiteral("扫描行数")), trText(QStringLiteral("返回行数")),
                    trText(QStringLiteral("未走索引")), QStringLiteral("DIGEST_TEXT")},
        QVector<int>{90, 74, 80, 80, 84, 78, 74, 240},
        digestCard);
    digestTable_->setMinimumHeight(165);
    dLayout->addWidget(digestTable_);
    pageLayout->addWidget(digestCard);

    // Card 2: Processlist & Kill
    auto *procCard = makeCard(container);
    auto *pLayout = makeCardLayout(procCard);
    auto *pHeader = makeCardHeader(procCard, QStringLiteral("实时会话列表 (SHOW FULL PROCESSLIST)"));

    procLoadBtn_ = new PushButton(trText(QStringLiteral("刷新会话")), procCard);
    procLoadBtn_->setProperty("primary", true);
    connect(procLoadBtn_, &PushButton::clicked, this, [this] { onLoadProcesslist(); });
    killQueryBtn_ = new PushButton(QStringLiteral("KILL QUERY"), procCard);
    connect(killQueryBtn_, &PushButton::clicked, this, [this] { onKillSelectedProcess(true); });
    killConnBtn_ = new PushButton(QStringLiteral("KILL"), procCard);
    connect(killConnBtn_, &PushButton::clicked, this, [this] { onKillSelectedProcess(false); });
    pHeader->addWidget(procLoadBtn_);
    pHeader->addWidget(killQueryBtn_);
    pHeader->addWidget(killConnBtn_);
    pLayout->addLayout(pHeader);

    procTable_ = makeStyledTable(
        QStringList{QStringLiteral("ID"), trText(QStringLiteral("用户")),
                    trText(QStringLiteral("主机")), trText(QStringLiteral("数据库")),
                    trText(QStringLiteral("命令")), trText(QStringLiteral("耗时(s)")),
                    trText(QStringLiteral("状态")), trText(QStringLiteral("SQL 语句"))},
        QVector<int>{64, 86, 128, 86, 74, 68, 120, 200},
        procCard);
    procTable_->setMinimumHeight(150);
    pLayout->addWidget(procTable_);
    pageLayout->addWidget(procCard);
    pageLayout->addStretch(1);

    return wrapInScrollPage(container);
}

QWidget *MysqlToolsDialog::buildInnoDbPage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = makePageLayout(container);

    // Card 1: Lock Waits
    auto *lockCard = makeCard(container);
    auto *lLayout = makeCardLayout(lockCard);
    auto *lHeader = makeCardHeader(lockCard, QStringLiteral("InnoDB 锁等待监控 (data_lock_waits)"));

    auto *lSqlBtn = new PushButton(trText(QStringLiteral("预览 SQL")), lockCard);
    connect(lSqlBtn, &PushButton::clicked, this, [this] { appendConsole(buildMysqlLockWaitsSql()); });
    lockLoadBtn_ = new PushButton(trText(QStringLiteral("刷新锁等待")), lockCard);
    lockLoadBtn_->setProperty("primary", true);
    connect(lockLoadBtn_, &PushButton::clicked, this, [this] { onLoadLockWaits(); });
    lHeader->addWidget(lSqlBtn);
    lHeader->addWidget(lockLoadBtn_);
    lLayout->addLayout(lHeader);

    lockTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("等待事务")), trText(QStringLiteral("等待会话")),
                    trText(QStringLiteral("阻塞事务")), trText(QStringLiteral("阻塞会话")),
                    trText(QStringLiteral("对象")), trText(QStringLiteral("锁类型/模式")),
                    trText(QStringLiteral("等待(s)")), trText(QStringLiteral("等待 SQL"))},
        QVector<int>{88, 72, 88, 72, 130, 108, 68, 190},
        lockCard);
    lockTable_->setMinimumHeight(140);
    lLayout->addWidget(lockTable_);
    pageLayout->addWidget(lockCard);

    // Card 2: InnoDB Status Inspector
    auto *stCard = makeCard(container);
    auto *sLayout = makeCardLayout(stCard);
    auto *sHeader = makeCardHeader(stCard, QStringLiteral("SHOW ENGINE INNODB STATUS 解析器"));

    innoDbSampleBtn_ = new PushButton(trText(QStringLiteral("加载示例")), stCard);
    innoDbSampleBtn_->setObjectName(QStringLiteral("mysqlInnoDbSampleBtn"));
    connect(innoDbSampleBtn_, &PushButton::clicked, this, [this] { loadSampleInnoDbStatus(); });
    innoDbParseBtn_ = new PushButton(trText(QStringLiteral("解析文本")), stCard);
    connect(innoDbParseBtn_, &PushButton::clicked, this, [this] { analyzeInnoDbStatus(); });
    innoDbFetchBtn_ = new PushButton(trText(QStringLiteral("拉取实时状态")), stCard);
    innoDbFetchBtn_->setProperty("primary", true);
    connect(innoDbFetchBtn_, &PushButton::clicked, this, [this] { onFetchInnoDbStatus(); });
    sHeader->addWidget(innoDbSampleBtn_);
    sHeader->addWidget(innoDbParseBtn_);
    sHeader->addWidget(innoDbFetchBtn_);
    sLayout->addLayout(sHeader);

    auto *badgesRow = new QHBoxLayout();
    badgesRow->setSpacing(8);
    bpHitBadge_ = makeBadgeLabel(trText(QStringLiteral("命中率: --")), QStringLiteral("default"), stCard);
    bpHitBadge_->setProperty("i18nSkip", true);
    bpPagesBadge_ = makeBadgeLabel(trText(QStringLiteral("页数(空闲/总): --")), QStringLiteral("default"), stCard);
    bpPagesBadge_->setProperty("i18nSkip", true);
    historyLenBadge_ = makeBadgeLabel(trText(QStringLiteral("History List: --")), QStringLiteral("default"), stCard);
    historyLenBadge_->setProperty("i18nSkip", true);
    activeTrxBadge_ = makeBadgeLabel(trText(QStringLiteral("活跃事务: --")), QStringLiteral("default"), stCard);
    activeTrxBadge_->setProperty("i18nSkip", true);
    badgesRow->addWidget(bpHitBadge_);
    badgesRow->addWidget(bpPagesBadge_);
    badgesRow->addWidget(historyLenBadge_);
    badgesRow->addWidget(activeTrxBadge_);
    badgesRow->addStretch(1);
    sLayout->addLayout(badgesRow);

    innoDbRawInput_ = new MultiLineInput(stCard);
    innoDbRawInput_->setObjectName(QStringLiteral("mysqlInnoDbRawInput"));
    innoDbRawInput_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    innoDbRawInput_->setProperty("i18nSkip", true);
    innoDbRawInput_->setPlaceholderText(trText(QStringLiteral("在此粘贴 SHOW ENGINE INNODB STATUS 输出或点击加载示例")));
    innoDbRawInput_->setMinimumHeight(110);
    innoDbRawInput_->setMaximumHeight(150);
    sLayout->addWidget(innoDbRawInput_);

    auto *dlLabel = new QLabel(trText(QStringLiteral("最近死锁摘要 (LATEST DETECTED DEADLOCK)")), stCard);
    sLayout->addWidget(dlLabel);

    innoDbDeadlockOutput_ = new MultiLineInput(stCard);
    innoDbDeadlockOutput_->setObjectName(QStringLiteral("mysqlInnoDbDeadlockOutput"));
    innoDbDeadlockOutput_->setReadOnly(true);
    innoDbDeadlockOutput_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    innoDbDeadlockOutput_->setProperty("i18nSkip", true);
    innoDbDeadlockOutput_->setMinimumHeight(92);
    innoDbDeadlockOutput_->setMaximumHeight(140);
    sLayout->addWidget(innoDbDeadlockOutput_);

    pageLayout->addWidget(stCard);
    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *MysqlToolsDialog::buildReplicationPage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = makePageLayout(container);

    // Card 1: Replica / Slave & GTID
    auto *repCard = makeCard(container);
    auto *rLayout = makeCardLayout(repCard, QStringLiteral("主从复制与 GTID 状态"));

    auto *rBar = new QHBoxLayout();
    rBar->setSpacing(8);
    replicaSyntaxSelect_ = new Select(repCard);
    replicaSyntaxSelect_->addItem(QStringLiteral("SHOW REPLICA STATUS"), true);
    replicaSyntaxSelect_->addItem(QStringLiteral("SHOW SLAVE STATUS"), false);
    if (isMariaDbProfile())
        replicaSyntaxSelect_->setCurrentIndex(1);
    rBar->addWidget(replicaSyntaxSelect_);

    rBar->addWidget(new QLabel(trText(QStringLiteral("通道名")), repCard));
    replicaChannelInput_ = new TextInput(repCard);
    replicaChannelInput_->setPlaceholderText(trText(QStringLiteral("默认通道可留空")));
    replicaChannelInput_->setMaximumWidth(140);
    rBar->addWidget(replicaChannelInput_);
    rBar->addStretch(1);

    gtidLoadBtn_ = new PushButton(trText(QStringLiteral("查询 GTID")), repCard);
    connect(gtidLoadBtn_, &PushButton::clicked, this, [this] { onLoadGtidStatus(); });
    replicaLoadBtn_ = new PushButton(trText(QStringLiteral("刷新复制状态")), repCard);
    replicaLoadBtn_->setProperty("primary", true);
    connect(replicaLoadBtn_, &PushButton::clicked, this, [this] { onLoadReplicaStatus(); });
    rBar->addWidget(gtidLoadBtn_);
    rBar->addWidget(replicaLoadBtn_);
    rLayout->addLayout(rBar);

    gtidSummaryLabel_ = new QLabel(trText(QStringLiteral("GTID: 尚未查询")), repCard);
    gtidSummaryLabel_->setProperty("i18nSkip", true);
    gtidSummaryLabel_->setProperty("muted", true);
    rLayout->addWidget(gtidSummaryLabel_);

    replicaTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("通道")), QStringLiteral("IO"), QStringLiteral("SQL"),
                    trText(QStringLiteral("源主机")), trText(QStringLiteral("Binlog 文件")),
                    trText(QStringLiteral("位点")), trText(QStringLiteral("延迟(s)")),
                    trText(QStringLiteral("最后错误"))},
        QVector<int>{84, 52, 52, 120, 130, 88, 70, 200},
        repCard);
    replicaTable_->setMinimumHeight(110);
    rLayout->addWidget(replicaTable_);
    pageLayout->addWidget(repCard);

    // Card 2: Group Replication & Galera
    auto *clCard = makeCard(container);
    auto *cLayout = makeCardLayout(clCard);
    auto *cHeader = makeCardHeader(clCard, QStringLiteral("集群状态 (Group Replication / MariaDB Galera)"));

    groupLoadBtn_ = new PushButton(trText(QStringLiteral("加载 MGR 成员")), clCard);
    connect(groupLoadBtn_, &PushButton::clicked, this, [this] { onLoadGroupMembers(); });
    wsrepLoadBtn_ = new PushButton(trText(QStringLiteral("加载 wsrep 状态")), clCard);
    connect(wsrepLoadBtn_, &PushButton::clicked, this, [this] { onLoadWsrepStatus(); });
    cHeader->addWidget(groupLoadBtn_);
    cHeader->addWidget(wsrepLoadBtn_);
    cLayout->addLayout(cHeader);

    clusterTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("成员/变量")), trText(QStringLiteral("角色/值")),
                    trText(QStringLiteral("主机")), trText(QStringLiteral("端口")),
                    trText(QStringLiteral("状态")), trText(QStringLiteral("版本"))},
        QVector<int>{180, 120, 140, 70, 100, 100},
        clCard);
    clusterTable_->setMinimumHeight(120);
    cLayout->addWidget(clusterTable_);
    pageLayout->addWidget(clCard);

    // Card 3: Binary Logs
    auto *blCard = makeCard(container);
    auto *bLayout = makeCardLayout(blCard);
    auto *bHeader = makeCardHeader(blCard, QStringLiteral("Binlog 文件清单 (SHOW BINARY LOGS)"));

    binlogLoadBtn_ = new PushButton(trText(QStringLiteral("加载 Binlog")), blCard);
    binlogLoadBtn_->setProperty("primary", true);
    connect(binlogLoadBtn_, &PushButton::clicked, this, [this] { onLoadBinaryLogs(); });
    bHeader->addWidget(binlogLoadBtn_);
    bLayout->addLayout(bHeader);

    binlogTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("文件名")), trText(QStringLiteral("大小")),
                    trText(QStringLiteral("加密"))},
        QVector<int>{240, 140, 80},
        blCard);
    binlogTable_->setMinimumHeight(110);
    bLayout->addWidget(binlogTable_);
    pageLayout->addWidget(blCard);
    pageLayout->addStretch(1);

    return wrapInScrollPage(container);
}

QWidget *MysqlToolsDialog::buildFragBackupPage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = makePageLayout(container);

    // Card 1: Table Fragmentation
    auto *fragCard = makeCard(container);
    auto *fLayout = makeCardLayout(fragCard, QStringLiteral("表碎片扫描与维护"));

    auto *fBar = new QHBoxLayout();
    fBar->setSpacing(8);
    fBar->addWidget(new QLabel(trText(QStringLiteral("数据库")), fragCard));
    fragSchemaInput_ = new TextInput(fragCard);
    fragSchemaInput_->setText(profile_.database.trimmed());
    fragSchemaInput_->setPlaceholderText(trText(QStringLiteral("留空扫描用户库")));
    fragSchemaInput_->setMaximumWidth(130);
    fBar->addWidget(fragSchemaInput_);

    fBar->addWidget(new QLabel(trText(QStringLiteral("最小碎片(%)")), fragCard));
    fragMinPctSpin_ = new DecimalInput(fragCard);
    fragMinPctSpin_->setRange(0.0, 100.0);
    fragMinPctSpin_->setValue(10.0);
    fBar->addWidget(fragMinPctSpin_);

    fBar->addWidget(new QLabel(trText(QStringLiteral("最小空闲(MB)")), fragCard));
    fragMinMbSpin_ = new NumberInput(fragCard);
    fragMinMbSpin_->setRange(0, 102400);
    fragMinMbSpin_->setValue(1);
    fBar->addWidget(fragMinMbSpin_);
    fBar->addStretch(1);

    fragScanBtn_ = new PushButton(trText(QStringLiteral("扫描碎片")), fragCard);
    fragScanBtn_->setProperty("primary", true);
    connect(fragScanBtn_, &PushButton::clicked, this, [this] { onScanTableFrag(); });
    fBar->addWidget(fragScanBtn_);
    fLayout->addLayout(fBar);

    fragTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("库名")), trText(QStringLiteral("表名")),
                    trText(QStringLiteral("引擎")), trText(QStringLiteral("预估行数")),
                    trText(QStringLiteral("数据大小")), trText(QStringLiteral("索引大小")),
                    trText(QStringLiteral("空闲空间")), trText(QStringLiteral("碎片率(%)"))},
        QVector<int>{92, 130, 74, 82, 86, 86, 86, 84},
        fragCard);
    fragTable_->setMinimumHeight(140);
    fLayout->addWidget(fragTable_);

    auto *fActions = new QHBoxLayout();
    fActions->addStretch(1);
    analyzeBtn_ = new PushButton(QStringLiteral("ANALYZE TABLE"), fragCard);
    connect(analyzeBtn_, &PushButton::clicked, this, [this] { onMaintainSelectedTable(false); });
    optimizeBtn_ = new PushButton(QStringLiteral("OPTIMIZE TABLE"), fragCard);
    connect(optimizeBtn_, &PushButton::clicked, this, [this] { onMaintainSelectedTable(true); });
    fActions->addWidget(analyzeBtn_);
    fActions->addWidget(optimizeBtn_);
    fLayout->addLayout(fActions);
    pageLayout->addWidget(fragCard);

    // Card 2: Redacted CLI Backup Wizard
    auto *cliCard = makeCard(container);
    auto *cLayout = makeCardLayout(cliCard, QStringLiteral("脱敏备份命令向导 (mysqldump / mydumper)"));

    auto *form = new QFormLayout();
    form->setHorizontalSpacing(12);
    form->setVerticalSpacing(8);

    cliToolSelect_ = new Select(cliCard);
    cliToolSelect_->addItem(QStringLiteral("mysqldump"), false);
    cliToolSelect_->addItem(QStringLiteral("mydumper"), true);
    form->addRow(trText(QStringLiteral("备份工具")), cliToolSelect_);

    auto *connRow = new QHBoxLayout();
    connRow->setSpacing(8);
    cliHostInput_ = new TextInput(cliCard);
    cliHostInput_->setText(profile_.host.trimmed().isEmpty() ? QStringLiteral("127.0.0.1") : profile_.host.trimmed());
    cliPortSpin_ = new NumberInput(cliCard);
    cliPortSpin_->setRange(1, 65535);
    cliPortSpin_->setValue(profile_.port > 0 ? profile_.port : 3306);
    cliUserInput_ = new TextInput(cliCard);
    cliUserInput_->setText(profile_.user.trimmed());
    cliUserInput_->setPlaceholderText(QStringLiteral("<USER>"));
    connRow->addWidget(cliHostInput_, 2);
    connRow->addWidget(cliPortSpin_);
    connRow->addWidget(cliUserInput_, 1);
    form->addRow(trText(QStringLiteral("主机 / 端口 / 用户")), connRow);

    auto *dbRow = new QHBoxLayout();
    dbRow->setSpacing(8);
    cliDbInput_ = new TextInput(cliCard);
    cliDbInput_->setText(profile_.database.trimmed());
    cliDbInput_->setPlaceholderText(trText(QStringLiteral("留空则导出全部库")));
    cliTablesInput_ = new TextInput(cliCard);
    cliTablesInput_->setPlaceholderText(trText(QStringLiteral("表名（逗号分隔，可选）")));
    dbRow->addWidget(cliDbInput_, 1);
    dbRow->addWidget(cliTablesInput_, 1);
    form->addRow(trText(QStringLiteral("目标库 / 表")), dbRow);

    cliOutputInput_ = new TextInput(cliCard);
    cliOutputInput_->setText(QStringLiteral("./mysql_backup.sql"));
    form->addRow(trText(QStringLiteral("输出路径")), cliOutputInput_);

    auto *optRow = new QHBoxLayout();
    optRow->setSpacing(10);
    cliGtidSelect_ = new Select(cliCard);
    cliGtidSelect_->addItem(QStringLiteral("OFF"), QStringLiteral("OFF"));
    cliGtidSelect_->addItem(QStringLiteral("AUTO"), QStringLiteral("AUTO"));
    cliGtidSelect_->addItem(QStringLiteral("ON"), QStringLiteral("ON"));
    cliGtidSelect_->addItem(QStringLiteral("COMMENTED"), QStringLiteral("COMMENTED"));
    cliThreadsSpin_ = new NumberInput(cliCard);
    cliThreadsSpin_->setRange(1, 64);
    cliThreadsSpin_->setValue(4);
    optRow->addWidget(new QLabel(QStringLiteral("set-gtid-purged"), cliCard));
    optRow->addWidget(cliGtidSelect_);
    optRow->addWidget(new QLabel(trText(QStringLiteral("并发线程")), cliCard));
    optRow->addWidget(cliThreadsSpin_);
    optRow->addStretch(1);
    form->addRow(trText(QStringLiteral("高级参数")), optRow);

    cliDefaultsPathInput_ = new TextInput(cliCard);
    cliDefaultsPathInput_->setText(QStringLiteral("~/.my.cnf"));
    form->addRow(trText(QStringLiteral("凭据文件路径")), cliDefaultsPathInput_);
    cLayout->addLayout(form);

    auto *checksRow = new QHBoxLayout();
    checksRow->setSpacing(10);
    cliSingleTxCheck_ = new CheckBox(QStringLiteral("single-transaction"), cliCard);
    cliSingleTxCheck_->setChecked(true);
    cliRoutinesCheck_ = new CheckBox(QStringLiteral("routines"), cliCard);
    cliRoutinesCheck_->setChecked(true);
    cliTriggersCheck_ = new CheckBox(QStringLiteral("triggers"), cliCard);
    cliTriggersCheck_->setChecked(true);
    cliEventsCheck_ = new CheckBox(QStringLiteral("events"), cliCard);
    cliCompressCheck_ = new CheckBox(QStringLiteral("compress"), cliCard);
    cliDefaultsCheck_ = new CheckBox(QStringLiteral("defaults-extra-file"), cliCard);
    checksRow->addWidget(cliSingleTxCheck_);
    checksRow->addWidget(cliRoutinesCheck_);
    checksRow->addWidget(cliTriggersCheck_);
    checksRow->addWidget(cliEventsCheck_);
    checksRow->addWidget(cliCompressCheck_);
    checksRow->addWidget(cliDefaultsCheck_);
    checksRow->addStretch(1);
    cLayout->addLayout(checksRow);

    auto *btnRow = new QHBoxLayout();
    auto *hint = new QLabel(trText(QStringLiteral("命令自动脱敏：使用 -p'<PASSWORD>' 占位符或 --defaults-extra-file")), cliCard);
    hint->setProperty("muted", true);
    btnRow->addWidget(hint, 1);

    cliPreviewBtn_ = new PushButton(trText(QStringLiteral("生成命令预览")), cliCard);
    cliPreviewBtn_->setObjectName(QStringLiteral("mysqlCliPreviewBtn"));
    cliPreviewBtn_->setProperty("primary", true);
    connect(cliPreviewBtn_, &PushButton::clicked, this, [this] { previewBackupCliCommand(); });
    btnRow->addWidget(cliPreviewBtn_);
    cLayout->addLayout(btnRow);

    pageLayout->addWidget(cliCard);
    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *MysqlToolsDialog::buildConsoleCard() {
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
    consoleOutput_->setObjectName(QStringLiteral("mysqlConsole"));
    consoleOutput_->setReadOnly(true);
    consoleOutput_->setProperty("i18nSkip", true);
    consoleOutput_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    layout->addWidget(consoleOutput_, 1);
    return card;
}

QWidget *MysqlToolsDialog::buildFooterBar() {
    auto *bar = new QWidget(this);
    auto *layout = new QHBoxLayout(bar);
    layout->setContentsMargins(2, 0, 2, 0);
    layout->setSpacing(8);

    footerStatus_ = new SingleLineStatusLabel(bar);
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

void MysqlToolsDialog::refreshThemeStyles() {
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

void MysqlToolsDialog::switchToPage(int index) {
    if (!sidebar_ || !pages_)
        return;
    if (index >= 0 && index < pages_->count()) {
        sidebar_->setCurrentRow(index);
        pages_->setCurrentIndex(index);
    }
}

int MysqlToolsDialog::currentPageIndex() const {
    return pages_ ? pages_->currentIndex() : -1;
}

QString MysqlToolsDialog::consoleText() const {
    return consoleOutput_ ? consoleOutput_->toPlainText() : QString{};
}

QString MysqlToolsDialog::innoDbHitRateText() const {
    return bpHitBadge_ ? bpHitBadge_->text() : QString{};
}

QString MysqlToolsDialog::innoDbDeadlockText() const {
    return innoDbDeadlockOutput_ ? innoDbDeadlockOutput_->toPlainText() : QString{};
}

void MysqlToolsDialog::appendConsole(const QString &text) {
    if (!consoleOutput_)
        return;
    if (!consoleOutput_->toPlainText().isEmpty())
        consoleOutput_->appendPlainText(QString{});
    consoleOutput_->appendPlainText(text);
}

void MysqlToolsDialog::setStatusMessage(const QString &text, const QString &tone) {
    if (footerStatus_) {
        footerStatus_->setText(text);
        setStatusLabelTone(footerStatus_, tone);
    }
}

void MysqlToolsDialog::setHeaderBadge(const QString &text, const QString &kind) {
    updateBadge(statusBadge_, text, kind);
}

void MysqlToolsDialog::setBusy(bool busy, const QString &message) {
    busy_ = busy;
    if (cancelBtn_)
        cancelBtn_->setEnabled(busy);
    PushButton *const actionButtons[] = {
        refreshStatusBtn_, digestLoadBtn_, procLoadBtn_, killQueryBtn_, killConnBtn_,
        lockLoadBtn_, innoDbFetchBtn_, replicaLoadBtn_, gtidLoadBtn_, groupLoadBtn_,
        wsrepLoadBtn_, binlogLoadBtn_, fragScanBtn_, optimizeBtn_, analyzeBtn_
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

void MysqlToolsDialog::cancelActiveTask() {
    if (activeCancel_) {
        activeCancel_->store(true);
        setStatusMessage(trText(QStringLiteral("正在取消任务")), QStringLiteral("warning"));
    }
}

void MysqlToolsDialog::startWorker(
    const QString &taskLabel,
    std::function<void(const Cancellation &, QPointer<MysqlToolsDialog>)> task) {
    if (busy_) {
        setStatusMessage(trText(QStringLiteral("已有后台任务正在运行")), QStringLiteral("warning"));
        return;
    }
    activeCancel_ = cancellation();
    const Cancellation cancel = activeCancel_;
    QPointer<MysqlToolsDialog> self(this);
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

void MysqlToolsDialog::finishWorkerWithError(const QString &error) {
    appendConsole(error);
    setHeaderBadge(trText(QStringLiteral("失败")), QStringLiteral("danger"));
    setStatusMessage(error, QStringLiteral("danger"));
    setBusy(false);
}

void MysqlToolsDialog::runSqlAction(const QString &taskLabel,
                                    const QString &sql,
                                    const QString &okBadge) {
    appendConsole(sql);
    const ConnectionProfile prof = profile_;
    startWorker(taskLabel, [prof, sql, okBadge](const Cancellation &cancel, QPointer<MysqlToolsDialog> self) {
        const QueryResult res = executeMysqlDbaSql(prof, sql, cancel);
        if (self.isNull())
            return;
        QMetaObject::invokeMethod(self.data(), [self, res, okBadge] {
            if (self.isNull())
                return;
            const QString summary = formatQueryResultSummary(res);
            self->appendConsole(summary);
            if (!res.error.isEmpty()) {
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

void MysqlToolsDialog::onRefreshStatus() {
    runSqlAction(trText(QStringLiteral("正在检查服务器状态")),
                 QStringLiteral("SELECT VERSION() AS server_version, DATABASE() AS current_db, NOW() AS server_time;"),
                 trText(QStringLiteral("在线")));
}

void MysqlToolsDialog::onPreviewDigestsSql() {
    try {
        const QString sql = buildMysqlTopDigestsSql(
            digestSchemaInput_->text(),
            digestLimitSpin_->value(),
            digestSortSelect_->currentData().toString());
        appendConsole(sql);
        setStatusMessage(trText(QStringLiteral("已生成 Digest 查询 SQL")));
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void MysqlToolsDialog::onLoadDigests() {
    const QString schema = digestSchemaInput_->text(), sortBy = digestSortSelect_->currentData().toString();
    const int limit = digestLimitSpin_->value();
    try { appendConsole(buildMysqlTopDigestsSql(schema, limit, sortBy)); }
    catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); return; }
    const ConnectionProfile prof = profile_;
    startWorker(trText(QStringLiteral("正在加载慢 SQL 摘要")), [prof, schema, limit, sortBy](const Cancellation &c, QPointer<MysqlToolsDialog> s) {
        const auto rows = fetchMysqlTopDigests(prof, schema, limit, sortBy, c);
        if (s.isNull()) return;
        QMetaObject::invokeMethod(s.data(), [s, rows] {
            if (s.isNull()) return;
            s->digests_ = rows;
            s->populateDigestsTable(rows);
            s->setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
            s->setStatusMessage(trText(QStringLiteral("已加载 %1 条摘要")).arg(int(rows.size())));
            s->setBusy(false);
        }, Qt::QueuedConnection);
    });
}

void MysqlToolsDialog::onLoadProcesslist() {
    appendConsole(buildMysqlProcesslistSql());
    const ConnectionProfile prof = profile_;
    startWorker(trText(QStringLiteral("正在刷新会话列表")), [prof](const Cancellation &c, QPointer<MysqlToolsDialog> s) {
        const auto rows = fetchMysqlProcesslist(prof, c);
        if (s.isNull()) return;
        QMetaObject::invokeMethod(s.data(), [s, rows] {
            if (s.isNull()) return;
            s->processes_ = rows;
            s->populateProcessTable(rows);
            s->setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
            s->setStatusMessage(trText(QStringLiteral("当前会话数：%1")).arg(int(rows.size())));
            s->setBusy(false);
        }, Qt::QueuedConnection);
    });
}

void MysqlToolsDialog::onKillSelectedProcess(bool queryOnly) {
    const int row = procTable_ ? procTable_->currentRow() : -1;
    if (row < 0 || row >= int(processes_.size())) {
        setStatusMessage(trText(QStringLiteral("请先选择一个会话")), QStringLiteral("warning"));
        return;
    }
    try {
        runSqlAction(queryOnly ? trText(QStringLiteral("正在执行 KILL QUERY")) : trText(QStringLiteral("正在执行 KILL")),
                     buildMysqlKillSql(processes_.at(row).id, queryOnly), trText(QStringLiteral("完成")));
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void MysqlToolsDialog::onLoadLockWaits() {
    appendConsole(buildMysqlLockWaitsSql());
    const ConnectionProfile prof = profile_;
    startWorker(trText(QStringLiteral("正在刷新 InnoDB 锁等待")), [prof](const Cancellation &c, QPointer<MysqlToolsDialog> s) {
        const auto rows = fetchMysqlLockWaits(prof, c);
        if (s.isNull()) return;
        QMetaObject::invokeMethod(s.data(), [s, rows] {
            if (s.isNull()) return;
            s->lockWaits_ = rows;
            s->populateLockWaitsTable(rows);
            s->setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
            s->setStatusMessage(trText(QStringLiteral("锁等待记录：%1 条")).arg(int(rows.size())));
            s->setBusy(false);
        }, Qt::QueuedConnection);
    });
}

void MysqlToolsDialog::onFetchInnoDbStatus() {
    appendConsole(buildMysqlInnoDbStatusSql());
    const ConnectionProfile prof = profile_;
    startWorker(trText(QStringLiteral("正在读取 InnoDB 状态")),
                [prof](const Cancellation &cancel, QPointer<MysqlToolsDialog> self) {
                    QString raw;
                    const auto summary = fetchMysqlInnoDbStatus(prof, &raw, cancel);
                    if (self.isNull())
                        return;
                    QMetaObject::invokeMethod(self.data(), [self, raw, summary] {
                        if (self.isNull())
                            return;
                        self->innoDbRawInput_->setPlainText(raw);
                        self->applyInnoDbSummary(summary);
                        self->setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                        self->setStatusMessage(summary.valid
                                                   ? trText(QStringLiteral("已解析 InnoDB 引擎状态"))
                                                   : summary.error);
                        self->setBusy(false);
                    }, Qt::QueuedConnection);
                });
}

void MysqlToolsDialog::loadSampleInnoDbStatus() {
    if (!innoDbRawInput_)
        return;
    const QString sample = sampleInnoDbStatusText();
    innoDbRawInput_->setPlainText(sample);
    analyzeInnoDbStatus(sample);
    setStatusMessage(trText(QStringLiteral("已加载并解析示例 InnoDB 状态")));
}

void MysqlToolsDialog::analyzeInnoDbStatus(const QString &rawStatus) {
    const QString text = rawStatus.isEmpty() && innoDbRawInput_
                             ? innoDbRawInput_->toPlainText()
                             : rawStatus;
    if (!rawStatus.isEmpty() && innoDbRawInput_) {
        innoDbRawInput_->setPlainText(rawStatus);
    }
    const MysqlInnoDbStatusSummary summary = parseInnoDbStatus(text);
    applyInnoDbSummary(summary);
    if (summary.valid) {
        setStatusMessage(trText(QStringLiteral("InnoDB 状态解析完成")));
    } else {
        setStatusMessage(summary.error, QStringLiteral("warning"));
    }
}

void MysqlToolsDialog::applyInnoDbSummary(const MysqlInnoDbStatusSummary &summary) {
    if (!summary.valid) {
        updateBadge(bpHitBadge_, trText(QStringLiteral("命中率: --")), QStringLiteral("default"));
        updateBadge(bpPagesBadge_, trText(QStringLiteral("页数(空闲/总): --")), QStringLiteral("default"));
        updateBadge(historyLenBadge_, trText(QStringLiteral("History List: --")), QStringLiteral("default"));
        updateBadge(activeTrxBadge_, trText(QStringLiteral("活跃事务: --")), QStringLiteral("default"));
        if (innoDbDeadlockOutput_)
            innoDbDeadlockOutput_->setPlainText(summary.error);
        return;
    }

    const QString hitText = summary.bufferPoolHitRatePct >= 0.0
                                ? trText(QStringLiteral("命中率: %1%")).arg(QString::number(summary.bufferPoolHitRatePct, 'f', 2))
                                : trText(QStringLiteral("命中率: --"));
    updateBadge(bpHitBadge_, hitText, summary.bufferPoolHitRatePct >= 99.0 ? QStringLiteral("success") : QStringLiteral("warning"));

    updateBadge(bpPagesBadge_,
                trText(QStringLiteral("页数(空闲/总): %1 / %2"))
                    .arg(summary.bufferPoolFreePages)
                    .arg(summary.bufferPoolTotalPages),
                QStringLiteral("default"));

    updateBadge(historyLenBadge_,
                trText(QStringLiteral("History List: %1")).arg(summary.historyListLength),
                summary.historyListLength > 100000 ? QStringLiteral("warning") : QStringLiteral("default"));

    updateBadge(activeTrxBadge_,
                trText(QStringLiteral("活跃事务: %1 / %2"))
                    .arg(summary.activeTransactionCount)
                    .arg(summary.totalTransactionCount),
                summary.activeTransactionCount > 0 ? QStringLiteral("warning") : QStringLiteral("success"));

    if (innoDbDeadlockOutput_) {
        innoDbDeadlockOutput_->setPlainText(
            summary.deadlockSnippet.isEmpty()
                ? trText(QStringLiteral("未检测到最近死锁记录"))
                : summary.deadlockSnippet);
    }
}

void MysqlToolsDialog::onLoadReplicaStatus() {
    const bool useReplica = replicaSyntaxSelect_->currentData().toBool();
    const QString channel = replicaChannelInput_->text();
    try { appendConsole(buildMysqlReplicaStatusSql(useReplica, channel)); }
    catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); return; }
    const ConnectionProfile prof = profile_;
    startWorker(trText(QStringLiteral("正在读取复制状态")), [prof, useReplica, channel](const Cancellation &c, QPointer<MysqlToolsDialog> s) {
        const auto rows = fetchMysqlReplicaStatus(prof, useReplica, channel, c);
        if (s.isNull()) return;
        QMetaObject::invokeMethod(s.data(), [s, rows] {
            if (s.isNull()) return;
            s->replicas_ = rows;
            s->populateReplicaTable(rows);
            s->setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
            s->setStatusMessage(trText(QStringLiteral("复制通道数：%1")).arg(int(rows.size())));
            s->setBusy(false);
        }, Qt::QueuedConnection);
    });
}

void MysqlToolsDialog::onLoadGtidStatus() {
    const bool maria = isMariaDbProfile();
    appendConsole(buildMysqlGtidStatusSql(maria));
    const ConnectionProfile prof = profile_;
    startWorker(trText(QStringLiteral("正在读取 GTID 状态")), [prof, maria](const Cancellation &c, QPointer<MysqlToolsDialog> s) {
        const auto info = fetchMysqlGtidStatus(prof, maria, c);
        if (s.isNull()) return;
        QMetaObject::invokeMethod(s.data(), [s, info, maria] {
            if (s.isNull()) return;
            const QString text = maria
                ? trText(QStringLiteral("MariaDB gtid_current_pos: %1")).arg(info.gtidCurrentPos)
                : trText(QStringLiteral("gtid_mode: %1  ·  gtid_executed: %2")).arg(info.gtidMode, info.gtidExecuted);
            s->gtidSummaryLabel_->setText(text);
            s->appendConsole(text);
            s->setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
            s->setStatusMessage(trText(QStringLiteral("GTID 状态已更新")));
            s->setBusy(false);
        }, Qt::QueuedConnection);
    });
}

void MysqlToolsDialog::onLoadGroupMembers() {
    appendConsole(buildMysqlGroupMembersSql());
    const ConnectionProfile prof = profile_;
    startWorker(trText(QStringLiteral("正在加载 MGR 成员")), [prof](const Cancellation &c, QPointer<MysqlToolsDialog> s) {
        const auto rows = fetchMysqlGroupMembers(prof, c);
        if (s.isNull()) return;
        QMetaObject::invokeMethod(s.data(), [s, rows] {
            if (s.isNull()) return;
            s->populateClusterTableForGroup(rows);
            s->setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
            s->setStatusMessage(trText(QStringLiteral("MGR 成员数：%1")).arg(int(rows.size())));
            s->setBusy(false);
        }, Qt::QueuedConnection);
    });
}

void MysqlToolsDialog::onLoadWsrepStatus() {
    appendConsole(buildMysqlWsrepStatusSql());
    const ConnectionProfile prof = profile_;
    startWorker(trText(QStringLiteral("正在加载 Galera wsrep 状态")), [prof](const Cancellation &c, QPointer<MysqlToolsDialog> s) {
        const auto rows = fetchMysqlWsrepStatus(prof, c);
        if (s.isNull()) return;
        QMetaObject::invokeMethod(s.data(), [s, rows] {
            if (s.isNull()) return;
            s->populateClusterTableForWsrep(rows);
            s->setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
            s->setStatusMessage(trText(QStringLiteral("wsrep 状态项：%1")).arg(int(rows.size())));
            s->setBusy(false);
        }, Qt::QueuedConnection);
    });
}

void MysqlToolsDialog::onLoadBinaryLogs() {
    appendConsole(buildMysqlBinaryLogsSql());
    const ConnectionProfile prof = profile_;
    startWorker(trText(QStringLiteral("正在加载 Binlog 清单")), [prof](const Cancellation &c, QPointer<MysqlToolsDialog> s) {
        const auto rows = fetchMysqlBinaryLogs(prof, c);
        if (s.isNull()) return;
        QMetaObject::invokeMethod(s.data(), [s, rows] {
            if (s.isNull()) return;
            s->populateBinlogsTable(rows);
            s->setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
            s->setStatusMessage(trText(QStringLiteral("Binlog 文件数：%1")).arg(int(rows.size())));
            s->setBusy(false);
        }, Qt::QueuedConnection);
    });
}

void MysqlToolsDialog::onScanTableFrag() {
    const QString schema = fragSchemaInput_->text();
    const double minPct = fragMinPctSpin_->value();
    const qint64 minFreeBytes = qint64(fragMinMbSpin_->value()) * 1024LL * 1024LL;
    try { appendConsole(buildMysqlTableFragSql(schema, minPct, minFreeBytes, 200)); }
    catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); return; }
    const ConnectionProfile prof = profile_;
    startWorker(trText(QStringLiteral("正在扫描表碎片")), [prof, schema, minPct, minFreeBytes](const Cancellation &c, QPointer<MysqlToolsDialog> s) {
        const auto rows = fetchMysqlTableFrag(prof, schema, minPct, minFreeBytes, 200, c);
        if (s.isNull()) return;
        QMetaObject::invokeMethod(s.data(), [s, rows] {
            if (s.isNull()) return;
            s->fragEntries_ = rows;
            s->populateFragTable(rows);
            s->setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
            s->setStatusMessage(trText(QStringLiteral("扫描完成，共 %1 张表")).arg(int(rows.size())));
            s->setBusy(false);
        }, Qt::QueuedConnection);
    });
}

void MysqlToolsDialog::onMaintainSelectedTable(bool optimize) {
    const int row = fragTable_ ? fragTable_->currentRow() : -1;
    if (row < 0 || row >= int(fragEntries_.size())) {
        setStatusMessage(trText(QStringLiteral("请先选择一张表")), QStringLiteral("warning"));
        return;
    }
    const auto &e = fragEntries_.at(row);
    try {
        const QString sql = optimize ? buildMysqlOptimizeTableSql(e.tableSchema, e.tableName)
                                     : buildMysqlAnalyzeTableSql(e.tableSchema, e.tableName);
        runSqlAction(optimize ? trText(QStringLiteral("正在执行 OPTIMIZE TABLE"))
                              : trText(QStringLiteral("正在执行 ANALYZE TABLE")),
                     sql,
                     trText(QStringLiteral("完成")));
    } catch (const std::exception &ex) {
        setStatusMessage(QString::fromUtf8(ex.what()), QStringLiteral("danger"));
    }
}

MysqlBackupCliOptions MysqlToolsDialog::collectBackupCliOptions() const {
    MysqlBackupCliOptions opt;
    opt.useMydumper = cliToolSelect_->currentData().toBool();
    opt.host = cliHostInput_->text().trimmed();
    opt.port = cliPortSpin_->value();
    opt.user = cliUserInput_->text().trimmed();
    opt.database = cliDbInput_->text().trimmed();
    const QString rawTables = cliTablesInput_->text().trimmed();
    if (!rawTables.isEmpty()) {
        const QStringList split = rawTables.split(QLatin1Char(','), Qt::SkipEmptyParts);
        for (int i = 0; i < int(split.size()); ++i) {
            const QString t = split.at(i).trimmed();
            if (!t.isEmpty())
                opt.tables.append(t);
        }
    }
    opt.outputPath = cliOutputInput_->text().trimmed();
    opt.threads = cliThreadsSpin_->value();
    opt.setGtidPurged = cliGtidSelect_->currentData().toString();
    opt.singleTransaction = cliSingleTxCheck_->isChecked();
    opt.routines = cliRoutinesCheck_->isChecked();
    opt.triggers = cliTriggersCheck_->isChecked();
    opt.events = cliEventsCheck_->isChecked();
    opt.compress = cliCompressCheck_->isChecked();
    opt.useDefaultsExtraFile = cliDefaultsCheck_->isChecked();
    opt.defaultsExtraFilePath = cliDefaultsPathInput_->text().trimmed();
    return opt;
}

QString MysqlToolsDialog::previewBackupCliCommand() {
    try {
        const QString cmd = buildMysqlBackupCliCommand(collectBackupCliOptions());
        appendConsole(cmd);
        setStatusMessage(trText(QStringLiteral("已生成脱敏备份命令")));
        return cmd;
    } catch (const std::exception &e) {
        const QString err = QString::fromUtf8(e.what());
        setStatusMessage(err, QStringLiteral("danger"));
        return {};
    }
}

void MysqlToolsDialog::populateDigestsTable(const QVector<MysqlDigestEntry> &entries) {
    digestTable_->setRowCount(int(entries.size()));
    const Qt::Alignment l = Qt::AlignLeft | Qt::AlignVCenter, r = Qt::AlignRight | Qt::AlignVCenter;
    for (int i = 0; i < int(entries.size()); ++i) {
        const auto &e = entries.at(i);
        fillRow(digestTable_, i, {
            {e.schemaName, l}, {QString::number(e.countStar), r},
            {QString::number(e.avgTimerWaitMs, 'f', 2), r}, {QString::number(e.maxTimerWaitMs, 'f', 2), r},
            {QString::number(e.sumRowsExamined), r}, {QString::number(e.sumRowsSent), r},
            {QString::number(e.sumNoIndexUsed), r}, {e.digestText.simplified().left(180), l}
        });
    }
}

void MysqlToolsDialog::populateProcessTable(const QVector<MysqlProcessEntry> &entries) {
    procTable_->setRowCount(int(entries.size()));
    const Qt::Alignment l = Qt::AlignLeft | Qt::AlignVCenter, r = Qt::AlignRight | Qt::AlignVCenter;
    for (int i = 0; i < int(entries.size()); ++i) {
        const auto &e = entries.at(i);
        fillRow(procTable_, i, {
            {QString::number(e.id), r}, {e.user, l}, {e.host, l}, {e.db, l},
            {e.command, l}, {QString::number(e.timeSec), r}, {e.state, l}, {e.info.simplified().left(180), l}
        });
    }
}

void MysqlToolsDialog::populateLockWaitsTable(const QVector<MysqlLockWaitEntry> &entries) {
    lockTable_->setRowCount(int(entries.size()));
    const Qt::Alignment l = Qt::AlignLeft | Qt::AlignVCenter, c = Qt::AlignCenter, r = Qt::AlignRight | Qt::AlignVCenter;
    for (int i = 0; i < int(entries.size()); ++i) {
        const auto &e = entries.at(i);
        const QString obj = e.objectSchema.isEmpty() ? e.objectName : (e.objectSchema + QLatin1Char('.') + e.objectName);
        const QString lockDesc = e.lockType.isEmpty() ? e.lockMode : (e.lockType + QLatin1Char('/') + e.lockMode);
        fillRow(lockTable_, i, {
            {e.waitingTrxId, l}, {e.waitingThreadId, c}, {e.blockingTrxId, l}, {e.blockingThreadId, c},
            {obj, l}, {lockDesc, c}, {QString::number(e.waitSeconds, 'f', 1), r}, {e.waitingQuery.simplified().left(160), l}
        });
    }
}

void MysqlToolsDialog::populateReplicaTable(const QVector<MysqlReplicaStatusEntry> &entries) {
    replicaTable_->setRowCount(int(entries.size()));
    const Qt::Alignment l = Qt::AlignLeft | Qt::AlignVCenter, c = Qt::AlignCenter, r = Qt::AlignRight | Qt::AlignVCenter;
    for (int i = 0; i < int(entries.size()); ++i) {
        const auto &e = entries.at(i);
        fillRow(replicaTable_, i, {
            {e.channelName, l}, {e.ioRunning, c}, {e.sqlRunning, c}, {e.sourceHost, l}, {e.sourceLogFile, l},
            {e.readSourceLogPos, r}, {e.secondsBehind >= 0 ? QString::number(e.secondsBehind) : QStringLiteral("--"), r},
            {e.lastError.simplified().left(180), l}
        });
    }
}

void MysqlToolsDialog::populateClusterTableForGroup(const QVector<MysqlGroupMemberEntry> &entries) {
    clusterTable_->setHorizontalHeaderLabels(
        QStringList{QStringLiteral("MEMBER_ID"), trText(QStringLiteral("角色")),
                    trText(QStringLiteral("主机")), trText(QStringLiteral("端口")),
                    trText(QStringLiteral("状态")), trText(QStringLiteral("版本"))});
    clusterTable_->setRowCount(int(entries.size()));
    const Qt::Alignment l = Qt::AlignLeft | Qt::AlignVCenter, c = Qt::AlignCenter;
    for (int i = 0; i < int(entries.size()); ++i) {
        const auto &e = entries.at(i);
        fillRow(clusterTable_, i, {
            {e.memberId, l}, {e.memberRole, c}, {e.memberHost, l},
            {QString::number(e.memberPort), c}, {e.memberState, c}, {e.memberVersion, l}
        });
    }
}

void MysqlToolsDialog::populateClusterTableForWsrep(const QVector<MysqlWsrepStatusEntry> &entries) {
    clusterTable_->setHorizontalHeaderLabels(
        QStringList{QStringLiteral("Variable_name"), QStringLiteral("Value"), QString{}, QString{}, QString{}, QString{}});
    clusterTable_->setRowCount(int(entries.size()));
    for (int i = 0; i < int(entries.size()); ++i) {
        fillRow(clusterTable_, i, {{entries.at(i).name, Qt::AlignLeft | Qt::AlignVCenter}, {entries.at(i).value, Qt::AlignLeft | Qt::AlignVCenter}});
    }
}

void MysqlToolsDialog::populateBinlogsTable(const QVector<MysqlBinlogEntry> &entries) {
    binlogTable_->setRowCount(int(entries.size()));
    for (int i = 0; i < int(entries.size()); ++i) {
        const auto &e = entries.at(i);
        fillRow(binlogTable_, i, {
            {e.logName, Qt::AlignLeft | Qt::AlignVCenter},
            {formatBytes(e.fileSize), Qt::AlignRight | Qt::AlignVCenter},
            {e.encrypted, Qt::AlignCenter}
        });
    }
}

void MysqlToolsDialog::populateFragTable(const QVector<MysqlTableFragEntry> &entries) {
    fragTable_->setRowCount(int(entries.size()));
    const Qt::Alignment l = Qt::AlignLeft | Qt::AlignVCenter, c = Qt::AlignCenter, r = Qt::AlignRight | Qt::AlignVCenter;
    for (int i = 0; i < int(entries.size()); ++i) {
        const auto &e = entries.at(i);
        fillRow(fragTable_, i, {
            {e.tableSchema, l}, {e.tableName, l}, {e.engine, c}, {QString::number(e.tableRows), r},
            {formatBytes(e.dataLength), r}, {formatBytes(e.indexLength), r},
            {formatBytes(e.dataFree), r}, {QString::number(e.fragPercent, 'f', 2), r}
        });
    }
}

} // namespace quesail::ui
