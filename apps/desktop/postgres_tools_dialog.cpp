// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "dba_cluster_attach.hpp"
#include "postgres_tools_dialog.hpp"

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

QString formatBytes(qint64 bytes) {
    if (bytes <= 0) return QStringLiteral("0 B");
    const double kb = double(bytes) / 1024.0;
    if (kb < 1024.0) return QStringLiteral("%1 KB").arg(QString::number(kb, 'f', 1));
    const double mb = kb / 1024.0;
    if (mb < 1024.0) return QStringLiteral("%1 MB").arg(QString::number(mb, 'f', 2));
    return QStringLiteral("%1 GB").arg(QString::number(mb / 1024.0, 'f', 2));
}

QTableWidgetItem *makeTextItem(const QString &text,
                               Qt::Alignment align = Qt::AlignLeft | Qt::AlignVCenter) {
    auto *item = new QTableWidgetItem(text);
    item->setTextAlignment(align);
    return item;
}

QString connectionSubtitle(const ConnectionProfile &profile) {
    const QString host = profile.host.trimmed().isEmpty() ? QStringLiteral("localhost") : profile.host.trimmed();
    const QString db = profile.database.trimmed().isEmpty() ? QStringLiteral("postgres") : profile.database.trimmed();
    const QString name = profile.name.trimmed().isEmpty() ? host : profile.name.trimmed();
    const int port = profile.port > 0 ? profile.port : 5432;
    return QStringLiteral("%1  ·  %2:%3  ·  %4").arg(name, host).arg(port).arg(db);
}

QString formatQueryResultSummary(const QueryResult &res) {
    if (res.cancelled) return trText(QStringLiteral("操作已取消"));
    if (!res.error.isEmpty()) return trText(QStringLiteral("执行失败：%1")).arg(res.error);
    return trText(QStringLiteral("执行成功（影响行数：%1，返回行数：%2，耗时：%3 ms）"))
        .arg(res.affectedRows).arg(int(res.rows.size())).arg(res.elapsedMs);
}

QString maintenanceLabel(PostgresMaintenanceAction action) {
    switch (action) {
    case PostgresMaintenanceAction::Vacuum: return QStringLiteral("VACUUM");
    case PostgresMaintenanceAction::VacuumAnalyze: return QStringLiteral("VACUUM ANALYZE");
    case PostgresMaintenanceAction::VacuumFull: return QStringLiteral("VACUUM FULL");
    case PostgresMaintenanceAction::Analyze: return QStringLiteral("ANALYZE");
    case PostgresMaintenanceAction::ReindexTable: return QStringLiteral("REINDEX TABLE");
    }
    return QStringLiteral("VACUUM");
}

QVBoxLayout *initCardLayout(QFrame *card, const QString &titleText = {}, int marginV = 16, int spacing = 12) {
    auto *layout = new QVBoxLayout(card);
    layout->setContentsMargins(16, marginV, 16, marginV);
    layout->setSpacing(spacing);
    if (!titleText.isEmpty()) {
        auto *title = new QLabel(titleText, card);
        applyRelativeFont(title, 1, true);
        layout->addWidget(title);
    }
    return layout;
}

void polishWidget(QWidget *w) {
    if (w && w->style()) {
        w->style()->unpolish(w);
        w->style()->polish(w);
    }
}

void setRowItems(QTableWidget *table, int row, const QStringList &values, const QVector<Qt::Alignment> &aligns = {}) {
    for (int c = 0; c < int(values.size()); ++c) {
        const Qt::Alignment align = (c < int(aligns.size())) ? aligns.at(c) : (Qt::AlignLeft | Qt::AlignVCenter);
        table->setItem(row, c, makeTextItem(values.at(c), align));
    }
}

constexpr Qt::Alignment kAlignLeft = Qt::AlignLeft | Qt::AlignVCenter;
constexpr Qt::Alignment kAlignRight = Qt::AlignRight | Qt::AlignVCenter;
constexpr Qt::Alignment kAlignCenter = Qt::AlignCenter;

} // namespace

PostgresToolsDialog::PostgresToolsDialog(const ConnectionProfile &profile, QWidget *parent)
    : Dialog(parent), profile_(profile) {
    setAttribute(Qt::WA_DeleteOnClose, true);
    setObjectName(QStringLiteral("postgresToolsDialog"));
    setWindowTitle(trText(QStringLiteral("PostgreSQL DBA 工具箱")));
    resize(1020, 700);
    setMinimumSize(860, 580);

    buildUi();
    applyTheme(this);
    bindThemeRefresh(this, [this] { refreshThemeStyles(); });
    refreshThemeStyles();
    setStatusMessage(trText(QStringLiteral("就绪")));
}

PostgresToolsDialog::~PostgresToolsDialog() {
    if (activeCancel_) activeCancel_->store(true);
}

void PostgresToolsDialog::buildUi() {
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
    sidebar_->setObjectName(QStringLiteral("postgresSidebar"));
    sidebar_->setFixedWidth(188);
    sidebar_->addItem(trText(QStringLiteral("慢 SQL 与统计")));
    sidebar_->addItem(trText(QStringLiteral("维护与膨胀诊断")));
    sidebar_->addItem(trText(QStringLiteral("锁等待与会话")));
    sidebar_->addItem(trText(QStringLiteral("复制、扩展与备份")));
    topLayout->addWidget(sidebar_);

    pages_ = new QStackedWidget(topPane);
    pages_->setObjectName(QStringLiteral("postgresPages"));
    pages_->addWidget(buildSlowSqlPage());
    pages_->addWidget(buildMaintenancePage());
    pages_->addWidget(buildLocksAndSessionsPage());
    pages_->addWidget(buildReplicationAndBackupPage());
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

QFrame *PostgresToolsDialog::makeCard(QWidget *parent) {
    auto *card = new QFrame(parent);
    styleCardPanel(card);
    cards_.append(card);
    return card;
}

QWidget *PostgresToolsDialog::wrapInScrollPage(QWidget *content) {
    auto *scroll = new QScrollArea(pages_);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    scroll->setWidget(content);
    return scroll;
}

QTableWidget *PostgresToolsDialog::makeStyledTable(const QStringList &headers,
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
        if (widths.at(i) > 0) table->setColumnWidth(i, widths.at(i));
    }
    return table;
}

QWidget *PostgresToolsDialog::buildHeaderCard() {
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
    auto *title = new QLabel(trText(QStringLiteral("PostgreSQL DBA 工具箱")), card);
    applyRelativeFont(title, 3, true);
    textCol->addWidget(title);

    auto *subtitle = new QLabel(connectionSubtitle(profile_), card);
    subtitle->setProperty("i18nSkip", true);
    subtitle->setProperty("muted", true);
    textCol->addWidget(subtitle);
    layout->addLayout(textCol, 1);

    statusBadge_ = makeBadgeLabel(trText(QStringLiteral("就绪")), QStringLiteral("default"), card);
    statusBadge_->setObjectName(QStringLiteral("postgresStatusBadge"));
    layout->addWidget(statusBadge_);

    refreshStatusBtn_ = new PushButton(trText(QStringLiteral("刷新状态")), card);
    connect(refreshStatusBtn_, &PushButton::clicked, this, [this] { onRefreshStatus(); });
    layout->addWidget(refreshStatusBtn_);
    return card;
}

QWidget *PostgresToolsDialog::buildSlowSqlPage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(0, 0, 4, 0);
    pageLayout->setSpacing(12);

    // Card 1: pg_stat_statements Top SQL
    auto *statCard = makeCard(container);
    auto *sLayout = initCardLayout(statCard, trText(QStringLiteral("pg_stat_statements 慢 SQL 分析")));

    statStatusLabel_ = new QLabel(
        trText(QStringLiteral("支持 PostgreSQL（含 TimescaleDB / PolarDB PG）；点击检查可用性")), statCard);
    statStatusLabel_->setProperty("muted", true);
    statStatusLabel_->setWordWrap(true);
    sLayout->addWidget(statStatusLabel_);

    auto *sControls = new QHBoxLayout();
    sControls->setSpacing(8);
    sControls->addWidget(new QLabel(trText(QStringLiteral("排序字段")), statCard));
    slowSortSelect_ = new Select(statCard);
    slowSortSelect_->addItem(trText(QStringLiteral("总执行时间")), QStringLiteral("total"));
    slowSortSelect_->addItem(trText(QStringLiteral("平均执行时间")), QStringLiteral("mean"));
    slowSortSelect_->addItem(trText(QStringLiteral("调用次数")), QStringLiteral("calls"));
    slowSortSelect_->addItem(trText(QStringLiteral("物理读块数")), QStringLiteral("reads"));
    slowSortSelect_->addItem(trText(QStringLiteral("返回行数")), QStringLiteral("rows"));
    sControls->addWidget(slowSortSelect_);

    sControls->addWidget(new QLabel(trText(QStringLiteral("数量上限")), statCard));
    slowLimitSpin_ = new NumberInput(statCard);
    slowLimitSpin_->setRange(1, 500);
    slowLimitSpin_->setValue(50);
    sControls->addWidget(slowLimitSpin_);

    statLegacyCheck_ = new CheckBox(trText(QStringLiteral("PG < 13 兼容列名")), statCard);
    sControls->addWidget(statLegacyCheck_);
    sControls->addStretch(1);
    sLayout->addLayout(sControls);

    auto *sActions = new QHBoxLayout();
    sActions->setSpacing(8);
    statCheckBtn_ = new PushButton(trText(QStringLiteral("检查扩展状态")), statCard);
    connect(statCheckBtn_, &PushButton::clicked, this, [this] { onCheckStatStatements(); });
    auto *previewBtn = new PushButton(trText(QStringLiteral("预览 SQL")), statCard);
    previewBtn->setObjectName(QStringLiteral("postgresPreviewSlowSqlBtn"));
    connect(previewBtn, &PushButton::clicked, this, [this] { previewSlowSql(); });
    slowLoadBtn_ = new PushButton(trText(QStringLiteral("加载 Top SQL")), statCard);
    slowLoadBtn_->setProperty("primary", true);
    connect(slowLoadBtn_, &PushButton::clicked, this, [this] { onLoadSlowSql(); });
    sActions->addWidget(statCheckBtn_);
    sActions->addWidget(previewBtn);
    sActions->addStretch(1);
    sActions->addWidget(slowLoadBtn_);
    sLayout->addLayout(sActions);

    slowTable_ = makeStyledTable(
        QStringList{QStringLiteral("Query ID"), trText(QStringLiteral("调用次数")),
                    trText(QStringLiteral("总耗时 (ms)")), trText(QStringLiteral("平均耗时 (ms)")),
                    trText(QStringLiteral("返回行")), trText(QStringLiteral("命中 / 读")),
                    trText(QStringLiteral("命中率")), trText(QStringLiteral("SQL 摘要"))},
        QVector<int>{110, 76, 92, 92, 72, 100, 70, 220}, statCard);
    slowTable_->setMinimumHeight(180);
    sLayout->addWidget(slowTable_);
    pageLayout->addWidget(statCard);

    // Card 2: EXPLAIN (ANALYZE, BUFFERS)
    auto *expCard = makeCard(container);
    auto *eLayout = initCardLayout(expCard, trText(QStringLiteral("EXPLAIN 执行计划分析")));

    explainSqlInput_ = new MultiLineInput(expCard);
    explainSqlInput_->setProperty("i18nSkip", true);
    explainSqlInput_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    explainSqlInput_->setPlaceholderText(QStringLiteral("SELECT * FROM public.orders WHERE id = 1;"));
    explainSqlInput_->setPlainText(QStringLiteral("SELECT 1"));
    explainSqlInput_->setMinimumHeight(76);
    eLayout->addWidget(explainSqlInput_);

    auto *eOpts = new QHBoxLayout();
    eOpts->setSpacing(14);
    explainAnalyzeCheck_ = new CheckBox(QStringLiteral("ANALYZE"), expCard);
    explainAnalyzeCheck_->setChecked(true);
    explainBuffersCheck_ = new CheckBox(QStringLiteral("BUFFERS"), expCard);
    explainBuffersCheck_->setChecked(true);
    explainCostsCheck_ = new CheckBox(QStringLiteral("COSTS"), expCard);
    explainCostsCheck_->setChecked(true);
    explainTimingCheck_ = new CheckBox(QStringLiteral("TIMING"), expCard);
    explainTimingCheck_->setChecked(true);
    explainJsonCheck_ = new CheckBox(QStringLiteral("FORMAT JSON"), expCard);
    eOpts->addWidget(explainAnalyzeCheck_);
    eOpts->addWidget(explainBuffersCheck_);
    eOpts->addWidget(explainCostsCheck_);
    eOpts->addWidget(explainTimingCheck_);
    eOpts->addWidget(explainJsonCheck_);
    eOpts->addStretch(1);
    eLayout->addLayout(eOpts);

    auto *eActions = new QHBoxLayout();
    auto *expPreviewBtn = new PushButton(trText(QStringLiteral("预览 EXPLAIN SQL")), expCard);
    connect(expPreviewBtn, &PushButton::clicked, this, [this] { previewExplainSql(); });
    explainRunBtn_ = new PushButton(trText(QStringLiteral("执行 EXPLAIN")), expCard);
    explainRunBtn_->setProperty("primary", true);
    connect(explainRunBtn_, &PushButton::clicked, this, [this] { onRunExplain(); });
    eActions->addWidget(expPreviewBtn);
    eActions->addStretch(1);
    eActions->addWidget(explainRunBtn_);
    eLayout->addLayout(eActions);

    pageLayout->addWidget(expCard);
    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *PostgresToolsDialog::buildMaintenancePage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(0, 0, 4, 0);
    pageLayout->setSpacing(12);

    auto *bloatCard = makeCard(container);
    auto *bLayout = initCardLayout(bloatCard, trText(QStringLiteral("表膨胀与死元组诊断")));

    auto *bForm = new QHBoxLayout();
    bForm->setSpacing(8);
    bForm->addWidget(new QLabel(trText(QStringLiteral("架构过滤")), bloatCard));
    bloatSchemaInput_ = new TextInput(bloatCard);
    bloatSchemaInput_->setProperty("i18nSkip", true);
    bloatSchemaInput_->setPlaceholderText(QStringLiteral("public"));
    bloatSchemaInput_->setMaximumWidth(140);
    bForm->addWidget(bloatSchemaInput_);

    bForm->addWidget(new QLabel(trText(QStringLiteral("最小死元组")), bloatCard));
    bloatMinDeadSpin_ = new NumberInput(bloatCard);
    bloatMinDeadSpin_->setRange(0, 100000000);
    bForm->addWidget(bloatMinDeadSpin_);

    bForm->addWidget(new QLabel(trText(QStringLiteral("数量上限")), bloatCard));
    bloatLimitSpin_ = new NumberInput(bloatCard);
    bloatLimitSpin_->setRange(1, 500);
    bloatLimitSpin_->setValue(100);
    bForm->addWidget(bloatLimitSpin_);
    bForm->addStretch(1);
    bLayout->addLayout(bForm);

    auto *bScanRow = new QHBoxLayout();
    auto *bloatPreviewBtn = new PushButton(trText(QStringLiteral("预览扫描 SQL")), bloatCard);
    connect(bloatPreviewBtn, &PushButton::clicked, this, [this] {
        try {
            appendConsole(QStringLiteral("-- Table Bloat Scan\n") +
                          buildPostgresTableBloatSql(bloatMinDeadSpin_->value(),
                                                     bloatLimitSpin_->value(),
                                                     bloatSchemaInput_->text()));
            setStatusMessage(trText(QStringLiteral("已生成表膨胀扫描 SQL 预览")));
        } catch (const std::exception &e) {
            setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
        }
    });
    bloatScanBtn_ = new PushButton(trText(QStringLiteral("扫描表膨胀")), bloatCard);
    bloatScanBtn_->setProperty("primary", true);
    connect(bloatScanBtn_, &PushButton::clicked, this, [this] { onScanBloat(); });
    bScanRow->addWidget(bloatPreviewBtn);
    bScanRow->addStretch(1);
    bScanRow->addWidget(bloatScanBtn_);
    bLayout->addLayout(bScanRow);

    bloatTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("架构")), trText(QStringLiteral("表名")),
                    trText(QStringLiteral("活元组")), trText(QStringLiteral("死元组")),
                    trText(QStringLiteral("死元组占比")), trText(QStringLiteral("总大小")),
                    trText(QStringLiteral("上次 VACUUM")), trText(QStringLiteral("上次 ANALYZE")),
                    trText(QStringLiteral("建议操作"))},
        QVector<int>{90, 140, 82, 82, 80, 84, 130, 130, 110}, bloatCard);
    bloatTable_->setMinimumHeight(250);
    bLayout->addWidget(bloatTable_);
    pageLayout->addWidget(bloatCard);

    auto *maintCard = makeCard(container);
    auto *mLayout = initCardLayout(maintCard, trText(QStringLiteral("表级维护操作")));
    auto *mNote = new QLabel(
        trText(QStringLiteral("注意：VACUUM FULL 与 REINDEX TABLE 会持有排他锁，请在业务低峰期执行")), maintCard);
    mNote->setProperty("muted", true);
    mNote->setWordWrap(true);
    mLayout->addWidget(mNote);

    auto *mActions = new QHBoxLayout();
    mActions->setSpacing(8);
    maintVacuumBtn_ = new PushButton(QStringLiteral("VACUUM"), maintCard);
    maintVacuumAnalyzeBtn_ = new PushButton(QStringLiteral("VACUUM ANALYZE"), maintCard);
    maintVacuumAnalyzeBtn_->setProperty("primary", true);
    maintVacuumFullBtn_ = new PushButton(QStringLiteral("VACUUM FULL"), maintCard);
    maintAnalyzeBtn_ = new PushButton(QStringLiteral("ANALYZE"), maintCard);
    maintReindexBtn_ = new PushButton(QStringLiteral("REINDEX TABLE"), maintCard);
    connect(maintVacuumBtn_, &PushButton::clicked, this, [this] { onRunMaintenance(PostgresMaintenanceAction::Vacuum); });
    connect(maintVacuumAnalyzeBtn_, &PushButton::clicked, this, [this] { onRunMaintenance(PostgresMaintenanceAction::VacuumAnalyze); });
    connect(maintVacuumFullBtn_, &PushButton::clicked, this, [this] { onRunMaintenance(PostgresMaintenanceAction::VacuumFull); });
    connect(maintAnalyzeBtn_, &PushButton::clicked, this, [this] { onRunMaintenance(PostgresMaintenanceAction::Analyze); });
    connect(maintReindexBtn_, &PushButton::clicked, this, [this] { onRunMaintenance(PostgresMaintenanceAction::ReindexTable); });
    mActions->addWidget(maintVacuumBtn_);
    mActions->addWidget(maintVacuumAnalyzeBtn_);
    mActions->addWidget(maintVacuumFullBtn_);
    mActions->addWidget(maintAnalyzeBtn_);
    mActions->addWidget(maintReindexBtn_);
    mActions->addStretch(1);
    mLayout->addLayout(mActions);

    pageLayout->addWidget(maintCard);
    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *PostgresToolsDialog::buildLocksAndSessionsPage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(0, 0, 4, 0);
    pageLayout->setSpacing(12);

    auto *lockCard = makeCard(container);
    auto *lLayout = initCardLayout(lockCard, trText(QStringLiteral("锁等待与阻塞链（pg_locks / pg_stat_activity）")));
    auto *lActions = new QHBoxLayout();
    lActions->setSpacing(8);
    lockLoadBtn_ = new PushButton(trText(QStringLiteral("刷新阻塞链")), lockCard);
    lockLoadBtn_->setProperty("primary", true);
    lockCancelBlockedBtn_ = new PushButton(trText(QStringLiteral("取消等待查询")), lockCard);
    lockCancelBlockingBtn_ = new PushButton(trText(QStringLiteral("取消阻塞查询")), lockCard);
    lockTermBlockingBtn_ = new PushButton(trText(QStringLiteral("终止阻塞会话")), lockCard);
    connect(lockLoadBtn_, &PushButton::clicked, this, [this] { onLoadLockWaits(); });
    connect(lockCancelBlockedBtn_, &PushButton::clicked, this, [this] { onCancelSelectedPid(true, false); });
    connect(lockCancelBlockingBtn_, &PushButton::clicked, this, [this] { onCancelSelectedPid(true, true); });
    connect(lockTermBlockingBtn_, &PushButton::clicked, this, [this] { onTerminateSelectedPid(true, true); });
    lActions->addWidget(lockLoadBtn_);
    lActions->addStretch(1);
    lActions->addWidget(lockCancelBlockedBtn_);
    lActions->addWidget(lockCancelBlockingBtn_);
    lActions->addWidget(lockTermBlockingBtn_);
    lLayout->addLayout(lActions);

    lockTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("等待 PID")), trText(QStringLiteral("等待用户")),
                    trText(QStringLiteral("阻塞 PID")), trText(QStringLiteral("阻塞用户")),
                    trText(QStringLiteral("等待事件")), trText(QStringLiteral("状态")),
                    trText(QStringLiteral("耗时 (ms)")), trText(QStringLiteral("等待 SQL")),
                    trText(QStringLiteral("阻塞 SQL"))},
        QVector<int>{74, 86, 74, 86, 120, 86, 82, 180, 180}, lockCard);
    lockTable_->setMinimumHeight(180);
    lLayout->addWidget(lockTable_);
    pageLayout->addWidget(lockCard);

    auto *idleCard = makeCard(container);
    auto *iLayout = initCardLayout(idleCard, trText(QStringLiteral("空闲事务会话（idle in transaction）")));
    auto *iActions = new QHBoxLayout();
    iActions->setSpacing(8);
    idleLoadBtn_ = new PushButton(trText(QStringLiteral("刷新空闲事务")), idleCard);
    idleLoadBtn_->setProperty("primary", true);
    idleCancelBtn_ = new PushButton(QStringLiteral("pg_cancel_backend"), idleCard);
    idleTermBtn_ = new PushButton(QStringLiteral("pg_terminate_backend"), idleCard);
    connect(idleLoadBtn_, &PushButton::clicked, this, [this] { onLoadIdleInTx(); });
    connect(idleCancelBtn_, &PushButton::clicked, this, [this] { onCancelSelectedPid(false, false); });
    connect(idleTermBtn_, &PushButton::clicked, this, [this] { onTerminateSelectedPid(false, false); });
    iActions->addWidget(idleLoadBtn_);
    iActions->addStretch(1);
    iActions->addWidget(idleCancelBtn_);
    iActions->addWidget(idleTermBtn_);
    iLayout->addLayout(iActions);

    idleTxTable_ = makeStyledTable(
        QStringList{QStringLiteral("PID"), trText(QStringLiteral("用户")),
                    trText(QStringLiteral("应用名称")), trText(QStringLiteral("客户端地址")),
                    trText(QStringLiteral("状态")), trText(QStringLiteral("持续 (ms)")),
                    trText(QStringLiteral("最近 SQL"))},
        QVector<int>{72, 90, 120, 120, 120, 86, 220}, idleCard);
    idleTxTable_->setMinimumHeight(160);
    iLayout->addWidget(idleTxTable_);
    pageLayout->addWidget(idleCard);

    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *PostgresToolsDialog::buildReplicationAndBackupPage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(0, 0, 4, 0);
    pageLayout->setSpacing(12);

    // Card 1: Replication, Pub/Sub & Slots
    auto *replCard = makeCard(container);
    auto *rLayout = initCardLayout(replCard, {}, 16, 10);
    auto *rHeader = new QHBoxLayout();
    auto *rTitle = new QLabel(trText(QStringLiteral("流复制与复制槽")), replCard);
    applyRelativeFont(rTitle, 1, true);
    rHeader->addWidget(rTitle);
    rHeader->addStretch(1);
    replLoadBtn_ = new PushButton(trText(QStringLiteral("刷新流复制")), replCard);
    slotsLoadBtn_ = new PushButton(trText(QStringLiteral("刷新复制槽")), replCard);
    pubSubLoadBtn_ = new PushButton(trText(QStringLiteral("刷新发布/订阅")), replCard);
    connect(replLoadBtn_, &PushButton::clicked, this, [this] { onRefreshReplication(); });
    connect(slotsLoadBtn_, &PushButton::clicked, this, [this] { onRefreshSlots(); });
    connect(pubSubLoadBtn_, &PushButton::clicked, this, [this] { onRefreshPubSub(); });
    rHeader->addWidget(replLoadBtn_);
    rHeader->addWidget(slotsLoadBtn_);
    rHeader->addWidget(pubSubLoadBtn_);
    rLayout->addLayout(rHeader);

    replTable_ = makeStyledTable(
        QStringList{QStringLiteral("PID"), trText(QStringLiteral("应用名")), trText(QStringLiteral("用户")),
                    trText(QStringLiteral("客户端")), trText(QStringLiteral("状态")),
                    trText(QStringLiteral("同步模式")), QStringLiteral("write_lag"),
                    QStringLiteral("flush_lag"), QStringLiteral("replay_lag")},
        QVector<int>{68, 120, 84, 110, 88, 86, 86, 86, 86}, replCard);
    replTable_->setMinimumHeight(110);
    rLayout->addWidget(replTable_);

    pubSubTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("类型")), trText(QStringLiteral("名称")),
                    trText(QStringLiteral("所有者")), trText(QStringLiteral("已启用")),
                    trText(QStringLiteral("详情"))},
        QVector<int>{108, 150, 100, 74, 240}, replCard);
    pubSubTable_->setMinimumHeight(96);
    rLayout->addWidget(pubSubTable_);

    slotsTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("槽名称")), trText(QStringLiteral("类型")),
                    trText(QStringLiteral("数据库")), trText(QStringLiteral("活跃")),
                    trText(QStringLiteral("活跃 PID")), QStringLiteral("restart_lsn")},
        QVector<int>{160, 88, 110, 68, 84, 130}, replCard);
    slotsTable_->setMinimumHeight(96);
    rLayout->addWidget(slotsTable_);
    pageLayout->addWidget(replCard);

    // Card 2: Extensions
    auto *extCard = makeCard(container);
    auto *exLayout = initCardLayout(extCard, trText(QStringLiteral("扩展管理（pg_extension）")), 16, 10);
    auto *exForm = new QHBoxLayout();
    exForm->setSpacing(8);
    exForm->addWidget(new QLabel(trText(QStringLiteral("扩展名")), extCard));
    extNameInput_ = new TextInput(extCard);
    extNameInput_->setProperty("i18nSkip", true);
    extNameInput_->setPlaceholderText(QStringLiteral("pg_stat_statements"));
    exForm->addWidget(extNameInput_);
    exForm->addWidget(new QLabel(trText(QStringLiteral("目标架构")), extCard));
    extSchemaInput_ = new TextInput(extCard);
    extSchemaInput_->setProperty("i18nSkip", true);
    extSchemaInput_->setPlaceholderText(QStringLiteral("public"));
    extSchemaInput_->setMaximumWidth(120);
    exForm->addWidget(extSchemaInput_);
    extIfNotExistsCheck_ = new CheckBox(QStringLiteral("IF NOT EXISTS"), extCard);
    extIfNotExistsCheck_->setChecked(true);
    extCascadeCheck_ = new CheckBox(QStringLiteral("CASCADE"), extCard);
    exForm->addWidget(extIfNotExistsCheck_);
    exForm->addWidget(extCascadeCheck_);
    exLayout->addLayout(exForm);

    auto *exActions = new QHBoxLayout();
    exActions->setSpacing(8);
    extLoadBtn_ = new PushButton(trText(QStringLiteral("刷新扩展")), extCard);
    auto *extPreviewBtn = new PushButton(trText(QStringLiteral("预览安装 SQL")), extCard);
    extCreateBtn_ = new PushButton(trText(QStringLiteral("安装扩展")), extCard);
    extCreateBtn_->setProperty("primary", true);
    extDropBtn_ = new PushButton(trText(QStringLiteral("卸载扩展")), extCard);
    connect(extLoadBtn_, &PushButton::clicked, this, [this] { onRefreshExtensions(); });
    connect(extPreviewBtn, &PushButton::clicked, this, [this] { previewCreateExtensionSql(); });
    connect(extCreateBtn_, &PushButton::clicked, this, [this] { onCreateExtension(); });
    connect(extDropBtn_, &PushButton::clicked, this, [this] { onDropExtension(); });
    exActions->addWidget(extLoadBtn_);
    exActions->addWidget(extPreviewBtn);
    exActions->addStretch(1);
    exActions->addWidget(extCreateBtn_);
    exActions->addWidget(extDropBtn_);
    exLayout->addLayout(exActions);

    extTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("扩展名")), trText(QStringLiteral("版本")),
                    trText(QStringLiteral("架构")), trText(QStringLiteral("说明"))},
        QVector<int>{170, 90, 120, 260}, extCard);
    extTable_->setMinimumHeight(120);
    exLayout->addWidget(extTable_);
    pageLayout->addWidget(extCard);

    // Card 3: Redacted pg_dump / pg_restore CLI wizard
    auto *bakCard = makeCard(container);
    auto *bkLayout = initCardLayout(bakCard, trText(QStringLiteral("pg_dump / pg_restore 脱敏命令向导")));
    auto *bkForm = new QFormLayout();
    bkForm->setHorizontalSpacing(12);
    bkForm->setVerticalSpacing(8);

    backupFormatSelect_ = new Select(bakCard);
    backupFormatSelect_->addItem(trText(QStringLiteral("Custom 归档 (-F c)")), int(PostgresBackupFormat::Custom));
    backupFormatSelect_->addItem(trText(QStringLiteral("Plain SQL (-F p)")), int(PostgresBackupFormat::Plain));
    backupFormatSelect_->addItem(trText(QStringLiteral("Directory 目录 (-F d)")), int(PostgresBackupFormat::Directory));
    bkForm->addRow(trText(QStringLiteral("归档格式")), backupFormatSelect_);

    backupDbInput_ = new TextInput(bakCard);
    backupDbInput_->setProperty("i18nSkip", true);
    backupDbInput_->setText(profile_.database.trimmed().isEmpty() ? QStringLiteral("postgres") : profile_.database.trimmed());
    bkForm->addRow(trText(QStringLiteral("数据库名称")), backupDbInput_);

    backupUserInput_ = new TextInput(bakCard);
    backupUserInput_->setProperty("i18nSkip", true);
    backupUserInput_->setText(profile_.user.trimmed().isEmpty() ? QStringLiteral("postgres") : profile_.user.trimmed());
    bkForm->addRow(trText(QStringLiteral("用户名")), backupUserInput_);

    backupPathInput_ = new TextInput(bakCard);
    backupPathInput_->setProperty("i18nSkip", true);
    backupPathInput_->setText(QStringLiteral("./backup.dump"));
    bkForm->addRow(trText(QStringLiteral("备份文件 / 目录")), backupPathInput_);

    auto *filterRow = new QHBoxLayout();
    filterRow->setSpacing(8);
    backupSchemaInput_ = new TextInput(bakCard);
    backupSchemaInput_->setProperty("i18nSkip", true);
    backupSchemaInput_->setPlaceholderText(trText(QStringLiteral("可选 schema 过滤")));
    backupTableInput_ = new TextInput(bakCard);
    backupTableInput_->setProperty("i18nSkip", true);
    backupTableInput_->setPlaceholderText(trText(QStringLiteral("可选 table 过滤")));
    backupJobsSpin_ = new NumberInput(bakCard);
    backupJobsSpin_->setRange(1, 64);
    backupJobsSpin_->setValue(4);
    filterRow->addWidget(backupSchemaInput_, 1);
    filterRow->addWidget(backupTableInput_, 1);
    filterRow->addWidget(new QLabel(trText(QStringLiteral("并发 (-j)")), bakCard));
    filterRow->addWidget(backupJobsSpin_);
    bkForm->addRow(trText(QStringLiteral("过滤与并发")), filterRow);
    bkLayout->addLayout(bkForm);

    auto *bkChecks = new QHBoxLayout();
    bkChecks->setSpacing(12);
    backupSchemaOnlyCheck_ = new CheckBox(trText(QStringLiteral("仅结构")), bakCard);
    backupDataOnlyCheck_ = new CheckBox(trText(QStringLiteral("仅数据")), bakCard);
    backupCleanCheck_ = new CheckBox(QStringLiteral("--clean"), bakCard);
    backupNoOwnerCheck_ = new CheckBox(QStringLiteral("--no-owner"), bakCard);
    backupNoOwnerCheck_->setChecked(true);
    backupPromptPwdCheck_ = new CheckBox(trText(QStringLiteral("交互密码 (-W)")), bakCard);
    bkChecks->addWidget(backupSchemaOnlyCheck_);
    bkChecks->addWidget(backupDataOnlyCheck_);
    bkChecks->addWidget(backupCleanCheck_);
    bkChecks->addWidget(backupNoOwnerCheck_);
    bkChecks->addWidget(backupPromptPwdCheck_);
    bkChecks->addStretch(1);
    bkLayout->addLayout(bkChecks);

    auto *bkActions = new QHBoxLayout();
    bkActions->setSpacing(8);
    auto *dumpBtn = new PushButton(trText(QStringLiteral("生成 pg_dump 命令")), bakCard);
    dumpBtn->setObjectName(QStringLiteral("postgresGenDumpBtn"));
    dumpBtn->setProperty("primary", true);
    connect(dumpBtn, &PushButton::clicked, this, [this] { previewDumpCli(); });
    auto *restoreBtn = new PushButton(trText(QStringLiteral("生成 pg_restore 命令")), bakCard);
    restoreBtn->setObjectName(QStringLiteral("postgresGenRestoreBtn"));
    connect(restoreBtn, &PushButton::clicked, this, [this] { previewRestoreCli(); });
    bkActions->addWidget(dumpBtn);
    bkActions->addWidget(restoreBtn);
    bkActions->addStretch(1);
    bkLayout->addLayout(bkActions);

    pageLayout->addWidget(bakCard);
    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *PostgresToolsDialog::buildConsoleCard() {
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
        if (auto *cb = QApplication::clipboard()) cb->setText(consoleOutput_->toPlainText());
        setStatusMessage(trText(QStringLiteral("已复制到剪贴板")));
    });
    auto *clearBtn = new PushButton(trText(QStringLiteral("清空")), card);
    connect(clearBtn, &PushButton::clicked, this, [this] { consoleOutput_->clear(); });
    header->addWidget(copyBtn);
    header->addWidget(clearBtn);
    layout->addLayout(header);

    consoleOutput_ = new MultiLineInput(card);
    consoleOutput_->setObjectName(QStringLiteral("postgresConsole"));
    consoleOutput_->setReadOnly(true);
    consoleOutput_->setProperty("i18nSkip", true);
    consoleOutput_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    layout->addWidget(consoleOutput_, 1);
    return card;
}

QWidget *PostgresToolsDialog::buildFooterBar() {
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

void PostgresToolsDialog::refreshThemeStyles() {
    applyTheme(this);
    for (int i = 0; i < int(cards_.size()); ++i) {
        if (QFrame *card = cards_.at(i)) {
            styleCardPanel(card);
            polishWidget(card);
            card->update();
        }
    }
}

void PostgresToolsDialog::switchToPage(int index) {
    if (sidebar_ && pages_ && index >= 0 && index < pages_->count()) {
        sidebar_->setCurrentRow(index);
        pages_->setCurrentIndex(index);
    }
}

int PostgresToolsDialog::currentPageIndex() const { return pages_ ? pages_->currentIndex() : -1; }
QString PostgresToolsDialog::consoleText() const { return consoleOutput_ ? consoleOutput_->toPlainText() : QString{}; }

void PostgresToolsDialog::appendConsole(const QString &text) {
    if (!consoleOutput_) return;
    if (!consoleOutput_->toPlainText().isEmpty()) consoleOutput_->appendPlainText(QString{});
    consoleOutput_->appendPlainText(text);
}

void PostgresToolsDialog::setStatusMessage(const QString &text, const QString &tone) {
    if (footerStatus_) {
        footerStatus_->setText(text);
        setStatusLabelTone(footerStatus_, tone);
    }
}

void PostgresToolsDialog::setHeaderBadge(const QString &text, const QString &kind) {
    if (!statusBadge_) return;
    statusBadge_->setText(text);
    statusBadge_->setProperty("badgeKind", kind);
    polishWidget(statusBadge_);
}

void PostgresToolsDialog::setBusy(bool busy, const QString &message) {
    busy_ = busy;
    if (cancelBtn_) cancelBtn_->setEnabled(busy);
    PushButton *const actionButtons[] = {
        refreshStatusBtn_, statCheckBtn_, slowLoadBtn_, explainRunBtn_,
        bloatScanBtn_, maintVacuumBtn_, maintVacuumAnalyzeBtn_, maintVacuumFullBtn_,
        maintAnalyzeBtn_, maintReindexBtn_, lockLoadBtn_, lockCancelBlockingBtn_,
        lockTermBlockingBtn_, lockCancelBlockedBtn_, idleLoadBtn_, idleCancelBtn_,
        idleTermBtn_, replLoadBtn_, pubSubLoadBtn_, slotsLoadBtn_,
        extLoadBtn_, extCreateBtn_, extDropBtn_
    };
    for (PushButton *btn : actionButtons) {
        if (btn) btn->setEnabled(!busy);
    }
    if (busy) {
        setHeaderBadge(trText(QStringLiteral("执行中")), QStringLiteral("warning"));
        if (!message.isEmpty()) setStatusMessage(message);
    }
}

void PostgresToolsDialog::cancelActiveTask() {
    if (activeCancel_) {
        activeCancel_->store(true);
        setStatusMessage(trText(QStringLiteral("正在取消任务")), QStringLiteral("warning"));
    }
}

void PostgresToolsDialog::startWorker(
    const QString &taskLabel,
    std::function<void(const Cancellation &, QPointer<PostgresToolsDialog>)> task) {
    if (busy_) {
        setStatusMessage(trText(QStringLiteral("已有后台任务正在运行")), QStringLiteral("warning"));
        return;
    }
    activeCancel_ = cancellation();
    const Cancellation cancel = activeCancel_;
    QPointer<PostgresToolsDialog> self(this);
    setBusy(true, taskLabel);

    QThread *thread = QThread::create([cancel, self, task = std::move(task)] {
        try {
            task(cancel, self);
        } catch (const std::exception &e) {
            const QString err = QString::fromUtf8(e.what());
            if (!self.isNull()) {
                QMetaObject::invokeMethod(self.data(), [self, err] {
                    if (!self.isNull()) {
                        self->appendConsole(trText(QStringLiteral("任务异常：%1")).arg(err));
                        self->finishWorkerWithError(err);
                    }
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

void PostgresToolsDialog::finishWorkerWithError(const QString &error) {
    appendConsole(error);
    setHeaderBadge(trText(QStringLiteral("失败")), QStringLiteral("danger"));
    setStatusMessage(error, QStringLiteral("danger"));
    setBusy(false);
}

void PostgresToolsDialog::runSqlAction(const QString &taskLabel, const QString &sql, const QString &okBadge) {
    appendConsole(sql);
    const ConnectionProfile prof = profile_;
    startWorker(taskLabel, [prof, sql, okBadge](const Cancellation &cancel, QPointer<PostgresToolsDialog> self) {
        const QueryResult res = executePostgresDbaSql(prof, sql, cancel);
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

PostgresDumpOptions PostgresToolsDialog::collectDumpOptions() const {
    PostgresDumpOptions opt;
    opt.host = profile_.host.trimmed();
    opt.port = profile_.port > 0 ? profile_.port : 5432;
    opt.username = backupUserInput_->text().trimmed();
    opt.database = backupDbInput_->text().trimmed();
    opt.outputPath = backupPathInput_->text().trimmed();
    opt.format = static_cast<PostgresBackupFormat>(backupFormatSelect_->currentData().toInt());
    opt.schemaOnly = backupSchemaOnlyCheck_->isChecked();
    opt.dataOnly = backupDataOnlyCheck_->isChecked();
    opt.jobs = backupJobsSpin_->value();
    opt.schemaFilter = backupSchemaInput_->text().trimmed();
    opt.tableFilter = backupTableInput_->text().trimmed();
    opt.interactivePasswordPrompt = backupPromptPwdCheck_->isChecked();
    return opt;
}

PostgresRestoreOptions PostgresToolsDialog::collectRestoreOptions() const {
    PostgresRestoreOptions opt;
    opt.host = profile_.host.trimmed();
    opt.port = profile_.port > 0 ? profile_.port : 5432;
    opt.username = backupUserInput_->text().trimmed();
    opt.database = backupDbInput_->text().trimmed();
    opt.inputPath = backupPathInput_->text().trimmed();
    opt.format = static_cast<PostgresBackupFormat>(backupFormatSelect_->currentData().toInt());
    opt.schemaOnly = backupSchemaOnlyCheck_->isChecked();
    opt.dataOnly = backupDataOnlyCheck_->isChecked();
    opt.clean = backupCleanCheck_->isChecked();
    opt.noOwner = backupNoOwnerCheck_->isChecked();
    opt.jobs = backupJobsSpin_->value();
    opt.interactivePasswordPrompt = backupPromptPwdCheck_->isChecked();
    return opt;
}

void PostgresToolsDialog::previewSlowSql() {
    appendConsole(QStringLiteral("-- pg_stat_statements Top SQL\n") +
                  buildPostgresStatStatementsSql(slowLimitSpin_->value(),
                                                 slowSortSelect_->currentData().toString(),
                                                 statLegacyCheck_->isChecked()));
    setStatusMessage(trText(QStringLiteral("已生成 Top SQL 预览")));
}

void PostgresToolsDialog::previewExplainSql() {
    try {
        appendConsole(QStringLiteral("-- EXPLAIN\n") +
                      buildPostgresExplainSql(explainSqlInput_->toPlainText(),
                                              explainAnalyzeCheck_->isChecked(),
                                              explainBuffersCheck_->isChecked(),
                                              explainCostsCheck_->isChecked(),
                                              explainTimingCheck_->isChecked(),
                                              explainJsonCheck_->isChecked()));
        setStatusMessage(trText(QStringLiteral("已生成 EXPLAIN SQL 预览")));
    } catch (const std::exception &e) {
        const QString msg = QString::fromUtf8(e.what());
        appendConsole(trText(QStringLiteral("参数校验失败：%1")).arg(msg));
        setStatusMessage(msg, QStringLiteral("danger"));
    }
}

void PostgresToolsDialog::previewMaintenanceSql(PostgresMaintenanceAction action) {
    try {
        const QString schema = bloatSchemaInput_->text().trimmed().isEmpty()
                                   ? QStringLiteral("public") : bloatSchemaInput_->text().trimmed();
        appendConsole(QStringLiteral("-- Maintenance\n") +
                      buildPostgresMaintenanceSql(schema, QStringLiteral("sample_table"), action));
        setStatusMessage(trText(QStringLiteral("已生成维护 SQL 预览")));
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void PostgresToolsDialog::previewCreateExtensionSql() {
    try {
        appendConsole(QStringLiteral("-- Create Extension\n") +
                      buildPostgresCreateExtensionSql(extNameInput_->text(), extSchemaInput_->text(),
                                                      extIfNotExistsCheck_->isChecked()));
        setStatusMessage(trText(QStringLiteral("已生成安装扩展 SQL 预览")));
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void PostgresToolsDialog::previewDropExtensionSql() {
    try {
        appendConsole(QStringLiteral("-- Drop Extension\n") +
                      buildPostgresDropExtensionSql(extNameInput_->text(), true, extCascadeCheck_->isChecked()));
        setStatusMessage(trText(QStringLiteral("已生成卸载扩展 SQL 预览")));
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void PostgresToolsDialog::previewDumpCli() {
    try {
        appendConsole(buildPostgresDumpCommand(collectDumpOptions()));
        setStatusMessage(trText(QStringLiteral("已生成脱敏 pg_dump 命令")));
    } catch (const std::exception &e) {
        const QString msg = QString::fromUtf8(e.what());
        appendConsole(trText(QStringLiteral("参数校验失败：%1")).arg(msg));
        setStatusMessage(msg, QStringLiteral("danger"));
    }
}

void PostgresToolsDialog::previewRestoreCli() {
    try {
        appendConsole(buildPostgresRestoreCommand(collectRestoreOptions()));
        setStatusMessage(trText(QStringLiteral("已生成脱敏 pg_restore 命令")));
    } catch (const std::exception &e) {
        const QString msg = QString::fromUtf8(e.what());
        appendConsole(trText(QStringLiteral("参数校验失败：%1")).arg(msg));
        setStatusMessage(msg, QStringLiteral("danger"));
    }
}

void PostgresToolsDialog::onRefreshStatus() { onCheckStatStatements(); }

void PostgresToolsDialog::onCheckStatStatements() {
    appendConsole(QStringLiteral("-- Version & pg_stat_statements Check\n") + buildPostgresVersionCheckSql());
    const ConnectionProfile prof = profile_;
    startWorker(trText(QStringLiteral("正在检查 PostgreSQL 版本与扩展状态")),
                [prof](const Cancellation &cancel, QPointer<PostgresToolsDialog> self) {
                    QString err;
                    const auto status = fetchPostgresStatStatementsStatus(prof, cancel, &err);
                    if (self.isNull()) return;
                    QMetaObject::invokeMethod(self.data(), [self, status, err] {
                        if (self.isNull()) return;
                        if (!err.isEmpty()) { self->finishWorkerWithError(err); return; }
                        self->useLegacyStatCols_ = !status.usesExecTimeColumns;
                        self->statLegacyCheck_->setChecked(self->useLegacyStatCols_);
                        self->statStatusLabel_->setText(status.note);
                        self->appendConsole(status.note);
                        self->setHeaderBadge(
                            status.installed ? trText(QStringLiteral("在线")) : trText(QStringLiteral("缺少扩展")),
                            status.installed ? QStringLiteral("success") : QStringLiteral("warning"));
                        self->setStatusMessage(status.note);
                        self->setBusy(false);
                    }, Qt::QueuedConnection);
                });
}

void PostgresToolsDialog::onLoadSlowSql() {
    const int limit = slowLimitSpin_->value();
    const QString sortBy = slowSortSelect_->currentData().toString();
    const bool legacy = statLegacyCheck_->isChecked();
    appendConsole(QStringLiteral("-- pg_stat_statements Top SQL\n") +
                  buildPostgresStatStatementsSql(limit, sortBy, legacy));
    const ConnectionProfile prof = profile_;
    startWorker(trText(QStringLiteral("正在加载慢 SQL 统计")),
                [prof, limit, sortBy, legacy](const Cancellation &cancel, QPointer<PostgresToolsDialog> self) {
                    QString err;
                    const auto rows = fetchPostgresSlowSql(prof, limit, sortBy, legacy, cancel, &err);
                    if (self.isNull()) return;
                    QMetaObject::invokeMethod(self.data(), [self, rows, err] {
                        if (self.isNull()) return;
                        if (!err.isEmpty()) { self->finishWorkerWithError(err); return; }
                        self->slowEntries_ = rows;
                        self->populateSlowSqlTable(rows);
                        self->setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                        self->setStatusMessage(trText(QStringLiteral("已加载 %1 条慢 SQL 记录")).arg(int(rows.size())));
                        self->setBusy(false);
                    }, Qt::QueuedConnection);
                });
}

void PostgresToolsDialog::onRunExplain() {
    try {
        const QString sql = buildPostgresExplainSql(
            explainSqlInput_->toPlainText(), explainAnalyzeCheck_->isChecked(),
            explainBuffersCheck_->isChecked(), explainCostsCheck_->isChecked(),
            explainTimingCheck_->isChecked(), explainJsonCheck_->isChecked());
        appendConsole(QStringLiteral("-- EXPLAIN\n") + sql);
        const ConnectionProfile prof = profile_;
        startWorker(trText(QStringLiteral("正在执行 EXPLAIN")),
                    [prof, sql](const Cancellation &cancel, QPointer<PostgresToolsDialog> self) {
                        const QueryResult res = executePostgresDbaSql(prof, sql, cancel);
                        if (self.isNull()) return;
                        QMetaObject::invokeMethod(self.data(), [self, res] {
                            if (self.isNull()) return;
                            if (res.cancelled) {
                                self->setHeaderBadge(trText(QStringLiteral("已取消")), QStringLiteral("default"));
                                self->setStatusMessage(trText(QStringLiteral("操作已取消")));
                            } else if (!res.error.isEmpty()) {
                                self->finishWorkerWithError(res.error);
                                return;
                            } else {
                                QStringList lines;
                                for (int r = 0; r < int(res.rows.size()); ++r) {
                                    if (!res.rows.at(r).isEmpty()) lines.append(res.rows.at(r).at(0).toString());
                                }
                                self->appendConsole(lines.join(QLatin1Char('\n')));
                                self->setHeaderBadge(trText(QStringLiteral("完成")), QStringLiteral("success"));
                                self->setStatusMessage(formatQueryResultSummary(res));
                            }
                            self->setBusy(false);
                        }, Qt::QueuedConnection);
                    });
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void PostgresToolsDialog::onScanBloat() {
    try {
        const qint64 minDead = bloatMinDeadSpin_->value();
        const int limit = bloatLimitSpin_->value();
        const QString schemaFilter = bloatSchemaInput_->text().trimmed();
        appendConsole(QStringLiteral("-- Table Bloat Scan\n") + buildPostgresTableBloatSql(minDead, limit, schemaFilter));
        const ConnectionProfile prof = profile_;
        startWorker(trText(QStringLiteral("正在扫描表膨胀与死元组")),
                    [prof, minDead, limit, schemaFilter](const Cancellation &cancel, QPointer<PostgresToolsDialog> self) {
                        QString err;
                        const auto rows = fetchPostgresTableBloat(prof, minDead, limit, schemaFilter, cancel, &err);
                        if (self.isNull()) return;
                        QMetaObject::invokeMethod(self.data(), [self, rows, err] {
                            if (self.isNull()) return;
                            if (!err.isEmpty()) { self->finishWorkerWithError(err); return; }
                            self->bloatEntries_ = rows;
                            self->populateBloatTable(rows);
                            self->setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                            self->setStatusMessage(trText(QStringLiteral("扫描完成，共 %1 张表")).arg(int(rows.size())));
                            self->setBusy(false);
                        }, Qt::QueuedConnection);
                    });
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void PostgresToolsDialog::onRunMaintenance(PostgresMaintenanceAction action) {
    const int row = bloatTable_ ? bloatTable_->currentRow() : -1;
    if (row < 0 || row >= int(bloatEntries_.size())) {
        setStatusMessage(trText(QStringLiteral("请先选择一张数据表")), QStringLiteral("warning"));
        return;
    }
    const auto &entry = bloatEntries_.at(row);
    try {
        runSqlAction(trText(QStringLiteral("正在执行 %1")).arg(maintenanceLabel(action)),
                     buildPostgresMaintenanceSql(entry.schemaName, entry.tableName, action),
                     trText(QStringLiteral("完成")));
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void PostgresToolsDialog::onLoadLockWaits() {
    appendConsole(QStringLiteral("-- Lock Waits\n") + buildPostgresLockWaitsSql(100));
    const ConnectionProfile prof = profile_;
    startWorker(trText(QStringLiteral("正在刷新锁等待阻塞链")), [prof](const Cancellation &cancel, QPointer<PostgresToolsDialog> self) {
        QString err;
        const auto rows = fetchPostgresLockWaits(prof, 100, cancel, &err);
        if (self.isNull()) return;
        QMetaObject::invokeMethod(self.data(), [self, rows, err] {
            if (self.isNull()) return;
            if (!err.isEmpty()) { self->finishWorkerWithError(err); return; }
            self->lockEntries_ = rows;
            self->populateLockWaitsTable(rows);
            self->setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
            self->setStatusMessage(trText(QStringLiteral("当前锁等待记录数：%1")).arg(int(rows.size())));
            self->setBusy(false);
        }, Qt::QueuedConnection);
    });
}

void PostgresToolsDialog::onLoadIdleInTx() {
    appendConsole(QStringLiteral("-- Idle in Transaction\n") + buildPostgresIdleInTxSql(100));
    const ConnectionProfile prof = profile_;
    startWorker(trText(QStringLiteral("正在刷新空闲事务会话")), [prof](const Cancellation &cancel, QPointer<PostgresToolsDialog> self) {
        QString err;
        const auto rows = fetchPostgresIdleInTx(prof, 100, cancel, &err);
        if (self.isNull()) return;
        QMetaObject::invokeMethod(self.data(), [self, rows, err] {
            if (self.isNull()) return;
            if (!err.isEmpty()) { self->finishWorkerWithError(err); return; }
            self->idleTxEntries_ = rows;
            self->populateIdleTxTable(rows);
            self->setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
            self->setStatusMessage(trText(QStringLiteral("当前空闲事务会话数：%1")).arg(int(rows.size())));
            self->setBusy(false);
        }, Qt::QueuedConnection);
    });
}

static qint64 resolveTargetPid(QTableWidget *lockTable, const QVector<PostgresLockWaitEntry> &lockEntries,
                               QTableWidget *idleTable, const QVector<PostgresIdleTxEntry> &idleEntries,
                               bool fromLockTable, bool blockingPid, QString *errOut) {
    if (fromLockTable) {
        const int row = lockTable ? lockTable->currentRow() : -1;
        if (row < 0 || row >= int(lockEntries.size())) {
            *errOut = trText(QStringLiteral("请先选择一条锁等待记录"));
            return 0;
        }
        return blockingPid ? lockEntries.at(row).blockingPid : lockEntries.at(row).blockedPid;
    }
    const int row = idleTable ? idleTable->currentRow() : -1;
    if (row < 0 || row >= int(idleEntries.size())) {
        *errOut = trText(QStringLiteral("请先选择一条空闲事务会话"));
        return 0;
    }
    return idleEntries.at(row).pid;
}

void PostgresToolsDialog::onCancelSelectedPid(bool fromLockTable, bool blockingPid) {
    QString err;
    const qint64 pid = resolveTargetPid(lockTable_, lockEntries_, idleTxTable_, idleTxEntries_, fromLockTable, blockingPid, &err);
    if (pid <= 0) { setStatusMessage(err, QStringLiteral("warning")); return; }
    try { runSqlAction(trText(QStringLiteral("正在取消 PID %1")).arg(pid), buildPostgresCancelBackendSql(pid), trText(QStringLiteral("完成"))); }
    catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}

void PostgresToolsDialog::onTerminateSelectedPid(bool fromLockTable, bool blockingPid) {
    QString err;
    const qint64 pid = resolveTargetPid(lockTable_, lockEntries_, idleTxTable_, idleTxEntries_, fromLockTable, blockingPid, &err);
    if (pid <= 0) { setStatusMessage(err, QStringLiteral("warning")); return; }
    try { runSqlAction(trText(QStringLiteral("正在终止 PID %1")).arg(pid), buildPostgresTerminateBackendSql(pid), trText(QStringLiteral("完成"))); }
    catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}

void PostgresToolsDialog::onRefreshReplication() {
    appendConsole(QStringLiteral("-- Streaming Replication\n") + buildPostgresReplicationSql(100));
    const ConnectionProfile prof = profile_;
    startWorker(trText(QStringLiteral("正在刷新流复制状态")), [prof](const Cancellation &cancel, QPointer<PostgresToolsDialog> self) {
        QString err;
        const auto rows = fetchPostgresReplication(prof, 100, cancel, &err);
        if (self.isNull()) return;
        QMetaObject::invokeMethod(self.data(), [self, rows, err] {
            if (self.isNull()) return;
            if (!err.isEmpty()) { self->finishWorkerWithError(err); return; }
            self->populateReplicationTable(rows);
            self->setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
            self->setStatusMessage(trText(QStringLiteral("流复制连接数：%1")).arg(int(rows.size())));
            self->setBusy(false);
        }, Qt::QueuedConnection);
    });
}

void PostgresToolsDialog::onRefreshPubSub() {
    appendConsole(QStringLiteral("-- Publications & Subscriptions\n") + buildPostgresPublicationsSql(100) + QLatin1Char('\n') + buildPostgresSubscriptionsSql(100));
    const ConnectionProfile prof = profile_;
    startWorker(trText(QStringLiteral("正在刷新发布与订阅")), [prof](const Cancellation &cancel, QPointer<PostgresToolsDialog> self) {
        QString pubErr, subErr;
        QVector<PostgresPubSubEntry> merged = fetchPostgresPublications(prof, 100, cancel, &pubErr);
        const QVector<PostgresPubSubEntry> subs = fetchPostgresSubscriptions(prof, 100, cancel, &subErr);
        for (int i = 0; i < int(subs.size()); ++i) merged.append(subs.at(i));
        if (self.isNull()) return;
        QMetaObject::invokeMethod(self.data(), [self, merged, pubErr, subErr] {
            if (self.isNull()) return;
            self->populatePubSubTable(merged);
            if (!pubErr.isEmpty()) self->appendConsole(trText(QStringLiteral("发布查询提示：%1")).arg(pubErr));
            if (!subErr.isEmpty()) self->appendConsole(trText(QStringLiteral("订阅查询提示：%1")).arg(subErr));
            self->setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
            self->setStatusMessage(trText(QStringLiteral("已加载 %1 条发布/订阅记录")).arg(int(merged.size())));
            self->setBusy(false);
        }, Qt::QueuedConnection);
    });
}

void PostgresToolsDialog::onRefreshSlots() {
    appendConsole(QStringLiteral("-- Replication Slots\n") + buildPostgresReplicationSlotsSql(100));
    const ConnectionProfile prof = profile_;
    startWorker(trText(QStringLiteral("正在刷新复制槽")), [prof](const Cancellation &cancel, QPointer<PostgresToolsDialog> self) {
        QString err;
        const auto rows = fetchPostgresReplicationSlots(prof, 100, cancel, &err);
        if (self.isNull()) return;
        QMetaObject::invokeMethod(self.data(), [self, rows, err] {
            if (self.isNull()) return;
            if (!err.isEmpty()) { self->finishWorkerWithError(err); return; }
            self->populateSlotsTable(rows);
            self->setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
            self->setStatusMessage(trText(QStringLiteral("复制槽数量：%1")).arg(int(rows.size())));
            self->setBusy(false);
        }, Qt::QueuedConnection);
    });
}

void PostgresToolsDialog::onRefreshExtensions() {
    appendConsole(QStringLiteral("-- Installed Extensions\n") + buildPostgresExtensionsSql(200));
    const ConnectionProfile prof = profile_;
    startWorker(trText(QStringLiteral("正在刷新扩展清单")), [prof](const Cancellation &cancel, QPointer<PostgresToolsDialog> self) {
        QString err;
        const auto rows = fetchPostgresExtensions(prof, 200, cancel, &err);
        if (self.isNull()) return;
        QMetaObject::invokeMethod(self.data(), [self, rows, err] {
            if (self.isNull()) return;
            if (!err.isEmpty()) { self->finishWorkerWithError(err); return; }
            self->extEntries_ = rows;
            self->populateExtensionsTable(rows);
            self->setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
            self->setStatusMessage(trText(QStringLiteral("已安装扩展数：%1")).arg(int(rows.size())));
            self->setBusy(false);
        }, Qt::QueuedConnection);
    });
}

void PostgresToolsDialog::onCreateExtension() {
    try { runSqlAction(trText(QStringLiteral("正在安装扩展")), buildPostgresCreateExtensionSql(extNameInput_->text(), extSchemaInput_->text(), extIfNotExistsCheck_->isChecked()), trText(QStringLiteral("完成"))); }
    catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}

void PostgresToolsDialog::onDropExtension() {
    QString name = extNameInput_->text().trimmed();
    if (name.isEmpty() && extTable_ && extTable_->currentRow() >= 0 && extTable_->currentRow() < int(extEntries_.size()))
        name = extEntries_.at(extTable_->currentRow()).name;
    try { runSqlAction(trText(QStringLiteral("正在卸载扩展")), buildPostgresDropExtensionSql(name, true, extCascadeCheck_->isChecked()), trText(QStringLiteral("完成"))); }
    catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}

void PostgresToolsDialog::populateSlowSqlTable(const QVector<PostgresSlowSqlEntry> &entries) {
    slowTable_->setRowCount(int(entries.size()));
    const QVector<Qt::Alignment> aligns{kAlignLeft, kAlignRight, kAlignRight, kAlignRight, kAlignRight, kAlignRight, kAlignRight, kAlignLeft};
    for (int r = 0; r < int(entries.size()); ++r) {
        const auto &e = entries.at(r);
        setRowItems(slowTable_, r, QStringList{
            e.queryId, QString::number(e.calls), QString::number(e.totalExecTimeMs, 'f', 2),
            QString::number(e.meanExecTimeMs, 'f', 2), QString::number(e.rows),
            QStringLiteral("%1 / %2").arg(e.sharedBlksHit).arg(e.sharedBlksRead),
            QStringLiteral("%1%").arg(QString::number(e.cacheHitRatio, 'f', 1)),
            e.query.simplified().left(180)
        }, aligns);
    }
}

void PostgresToolsDialog::populateBloatTable(const QVector<PostgresTableBloatEntry> &entries) {
    bloatTable_->setRowCount(int(entries.size()));
    const QVector<Qt::Alignment> aligns{kAlignLeft, kAlignLeft, kAlignRight, kAlignRight, kAlignRight, kAlignRight, kAlignLeft, kAlignLeft, kAlignCenter};
    for (int r = 0; r < int(entries.size()); ++r) {
        const auto &e = entries.at(r);
        setRowItems(bloatTable_, r, QStringList{
            e.schemaName, e.tableName, QString::number(e.liveTuples), QString::number(e.deadTuples),
            QStringLiteral("%1%").arg(QString::number(e.deadTuplePercent, 'f', 2)),
            formatBytes(e.totalSizeBytes), e.lastVacuum.isEmpty() ? e.lastAutovacuum : e.lastVacuum,
            e.lastAnalyze, e.recommendedAction
        }, aligns);
    }
}

void PostgresToolsDialog::populateLockWaitsTable(const QVector<PostgresLockWaitEntry> &entries) {
    lockTable_->setRowCount(int(entries.size()));
    const QVector<Qt::Alignment> aligns{kAlignRight, kAlignLeft, kAlignRight, kAlignLeft, kAlignLeft, kAlignLeft, kAlignRight, kAlignLeft, kAlignLeft};
    for (int r = 0; r < int(entries.size()); ++r) {
        const auto &e = entries.at(r);
        const QString ev = e.waitEventType.isEmpty() ? e.waitEvent : (e.waitEventType + QStringLiteral(":") + e.waitEvent);
        setRowItems(lockTable_, r, QStringList{
            QString::number(e.blockedPid), e.blockedUser, QString::number(e.blockingPid), e.blockingUser,
            ev, e.state, QString::number(e.durationMs, 'f', 1),
            e.blockedQuery.simplified().left(160), e.blockingQuery.simplified().left(160)
        }, aligns);
    }
}

void PostgresToolsDialog::populateIdleTxTable(const QVector<PostgresIdleTxEntry> &entries) {
    idleTxTable_->setRowCount(int(entries.size()));
    const QVector<Qt::Alignment> aligns{kAlignRight, kAlignLeft, kAlignLeft, kAlignLeft, kAlignLeft, kAlignRight, kAlignLeft};
    for (int r = 0; r < int(entries.size()); ++r) {
        const auto &e = entries.at(r);
        setRowItems(idleTxTable_, r, QStringList{
            QString::number(e.pid), e.userName, e.applicationName, e.clientAddr,
            e.state, QString::number(e.durationMs, 'f', 1), e.query.simplified().left(180)
        }, aligns);
    }
}

void PostgresToolsDialog::populateReplicationTable(const QVector<PostgresReplicationEntry> &entries) {
    replTable_->setRowCount(int(entries.size()));
    const QVector<Qt::Alignment> aligns{kAlignRight, kAlignLeft, kAlignLeft, kAlignLeft, kAlignLeft, kAlignCenter, kAlignLeft, kAlignLeft, kAlignLeft};
    for (int r = 0; r < int(entries.size()); ++r) {
        const auto &e = entries.at(r);
        setRowItems(replTable_, r, QStringList{
            QString::number(e.pid), e.applicationName, e.userName, e.clientAddr,
            e.state, e.syncState, e.writeLag, e.flushLag, e.replayLag
        }, aligns);
    }
}

void PostgresToolsDialog::populatePubSubTable(const QVector<PostgresPubSubEntry> &entries) {
    pubSubTable_->setRowCount(int(entries.size()));
    const QVector<Qt::Alignment> aligns{kAlignCenter, kAlignLeft, kAlignLeft, kAlignCenter, kAlignLeft};
    for (int r = 0; r < int(entries.size()); ++r) {
        const auto &e = entries.at(r);
        setRowItems(pubSubTable_, r, QStringList{
            e.kind, e.name, e.owner,
            e.enabled ? trText(QStringLiteral("是")) : trText(QStringLiteral("否")), e.details
        }, aligns);
    }
}

void PostgresToolsDialog::populateSlotsTable(const QVector<PostgresReplicationSlotEntry> &entries) {
    slotsTable_->setRowCount(int(entries.size()));
    const QVector<Qt::Alignment> aligns{kAlignLeft, kAlignCenter, kAlignLeft, kAlignCenter, kAlignRight, kAlignLeft};
    for (int r = 0; r < int(entries.size()); ++r) {
        const auto &e = entries.at(r);
        setRowItems(slotsTable_, r, QStringList{
            e.slotName, e.slotType, e.database,
            e.active ? trText(QStringLiteral("是")) : trText(QStringLiteral("否")),
            QString::number(e.activePid), e.restartLsn
        }, aligns);
    }
}

void PostgresToolsDialog::populateExtensionsTable(const QVector<PostgresExtensionEntry> &entries) {
    extTable_->setRowCount(int(entries.size()));
    const QVector<Qt::Alignment> aligns{kAlignLeft, kAlignCenter, kAlignLeft, kAlignLeft};
    for (int r = 0; r < int(entries.size()); ++r) {
        const auto &e = entries.at(r);
        setRowItems(extTable_, r, QStringList{e.name, e.version, e.schemaName, e.description}, aligns);
    }
}

} // namespace quesail::ui
