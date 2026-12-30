// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "dba_cluster_attach.hpp"
#include "sqlserver_tools_dialog.hpp"
#include "sqlserver_tools_ops_page.hpp"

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

QString sampleDeadlockXml() {
    return QStringLiteral(
        "<deadlock>\n"
        "  <victim-list>\n"
        "    <victimProcess id=\"process1001\" />\n"
        "  </victim-list>\n"
        "  <process-list>\n"
        "    <process id=\"process1001\" spid=\"54\" loginname=\"app_writer\" hostname=\"APP-01\" "
        "waitresource=\"KEY: 6:72057594043105280 (a1b2c3d4e5f6)\" status=\"suspended\">\n"
        "      <inputbuf>UPDATE dbo.Orders SET Status = 'PAID' WHERE Id = 100;</inputbuf>\n"
        "    </process>\n"
        "    <process id=\"process1002\" spid=\"61\" loginname=\"app_billing\" hostname=\"APP-02\" "
        "waitresource=\"KEY: 6:72057594043170816 (112233445566)\" status=\"suspended\">\n"
        "      <inputbuf>UPDATE dbo.Invoices SET Paid = 1 WHERE OrderId = 100;</inputbuf>\n"
        "    </process>\n"
        "  </process-list>\n"
        "  <resource-list>\n"
        "    <keylock objectname=\"AppDb.dbo.Orders\" indexname=\"PK_Orders\" mode=\"X\">\n"
        "      <owner-list><owner id=\"process1002\" mode=\"S\" /></owner-list>\n"
        "      <waiter-list><waiter id=\"process1001\" mode=\"X\" /></waiter-list>\n"
        "    </keylock>\n"
        "    <keylock objectname=\"AppDb.dbo.Invoices\" indexname=\"PK_Invoices\" mode=\"X\">\n"
        "      <owner-list><owner id=\"process1001\" mode=\"S\" /></owner-list>\n"
        "      <waiter-list><waiter id=\"process1002\" mode=\"X\" /></waiter-list>\n"
        "    </keylock>\n"
        "  </resource-list>\n"
        "</deadlock>");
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
    const QString host = profile.host.trimmed().isEmpty() ? QStringLiteral("localhost") : profile.host.trimmed();
    const QString db = profile.database.trimmed().isEmpty() ? QStringLiteral("master") : profile.database.trimmed();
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

} // namespace

SqlServerToolsDialog::SqlServerToolsDialog(const ConnectionProfile &profile, QWidget *parent)
    : Dialog(parent), profile_(profile) {
    setAttribute(Qt::WA_DeleteOnClose, true);
    setWindowTitle(trText(QStringLiteral("SQL Server DBA 工具箱")));
    resize(1020, 700);
    setMinimumSize(860, 580);

    buildUi();
    applyTheme(this);
    bindThemeRefresh(this, [this] { refreshThemeStyles(); });
    refreshThemeStyles();
    setStatusMessage(trText(QStringLiteral("就绪")));
}

SqlServerToolsDialog::~SqlServerToolsDialog() {
    if (activeCancel_)
        activeCancel_->store(true);
}

void SqlServerToolsDialog::buildUi() {
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(14, 14, 14, 12);
    root->setSpacing(10);

    root->addWidget(buildHeaderCard());

    auto *splitter = new QSplitter(Qt::Vertical, this);
    splitter->setChildrenCollapsible(false);

    // Top pane: 188px sidebar + stacked pages
    auto *topPane = new QWidget(splitter);
    auto *topLayout = new QHBoxLayout(topPane);
    topLayout->setContentsMargins(0, 0, 0, 0);
    topLayout->setSpacing(10);

    sidebar_ = new CategoryList(topPane);
    sidebar_->setFixedWidth(188);
    sidebar_->addItem(trText(QStringLiteral("概览与备份还原")));
    sidebar_->addItem(trText(QStringLiteral("Query Store")));
    sidebar_->addItem(trText(QStringLiteral("链接服务器与注释")));
    sidebar_->addItem(trText(QStringLiteral("死锁与索引维护")));
    sidebar_->addItem(trText(QStringLiteral("作业、高可用与阻塞")));
    topLayout->addWidget(sidebar_);

    pages_ = new QStackedWidget(topPane);
    pages_->addWidget(buildBackupRestorePage());
    pages_->addWidget(buildQueryStorePage());
    pages_->addWidget(buildLinkedServersAndPropsPage());
    pages_->addWidget(buildDeadlockAndIndexPage());
    opsPage_ = new SqlServerOpsPage(profile_, [this](const QString &msg) { appendConsole(msg); }, pages_);
    pages_->addWidget(opsPage_);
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

QFrame *SqlServerToolsDialog::makeCard(QWidget *parent) {
    auto *card = new QFrame(parent);
    styleCardPanel(card);
    cards_.append(card);
    return card;
}

QWidget *SqlServerToolsDialog::wrapInScrollPage(QWidget *content) {
    auto *scroll = new QScrollArea(pages_);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    scroll->setWidget(content);
    return scroll;
}

QTableWidget *SqlServerToolsDialog::makeStyledTable(const QStringList &headers,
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

QWidget *SqlServerToolsDialog::buildHeaderCard() {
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

    auto *title = new QLabel(trText(QStringLiteral("SQL Server DBA 工具箱")), card);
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

QWidget *SqlServerToolsDialog::buildBackupRestorePage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(0, 0, 4, 0);
    pageLayout->setSpacing(12);

    // Card 1: .bak Backup
    auto *backupCard = makeCard(container);
    auto *bLayout = new QVBoxLayout(backupCard);
    bLayout->setContentsMargins(16, 16, 16, 16);
    bLayout->setSpacing(12);

    auto *bTitle = new QLabel(trText(QStringLiteral(".bak 数据库备份")), backupCard);
    applyRelativeFont(bTitle, 1, true);
    bLayout->addWidget(bTitle);

    auto *bForm = new QFormLayout();
    bForm->setHorizontalSpacing(12);
    bForm->setVerticalSpacing(8);

    backupTypeSelect_ = new Select(backupCard);
    backupTypeSelect_->addItem(trText(QStringLiteral("完整备份 (FULL)")), int(SqlServerBackupType::Full));
    backupTypeSelect_->addItem(trText(QStringLiteral("差异备份 (DIFFERENTIAL)")), int(SqlServerBackupType::Differential));
    backupTypeSelect_->addItem(trText(QStringLiteral("事务日志 (LOG)")), int(SqlServerBackupType::TransactionLog));
    bForm->addRow(trText(QStringLiteral("备份类型")), backupTypeSelect_);

    const QString defaultDb = profile_.database.trimmed().isEmpty() ? QStringLiteral("master") : profile_.database.trimmed();
    backupDbInput_ = new TextInput(defaultDb, backupCard);
    backupDbInput_->setPlaceholderText(trText(QStringLiteral("输入数据库名称")));
    bForm->addRow(trText(QStringLiteral("数据库")), backupDbInput_);

    backupPathInput_ = new TextInput(QStringLiteral("/var/opt/mssql/backup/%1.bak").arg(defaultDb), backupCard);
    backupPathInput_->setPlaceholderText(trText(QStringLiteral("服务器本地 .bak 文件路径")));
    bForm->addRow(trText(QStringLiteral("备份路径")), backupPathInput_);

    backupDescInput_ = new TextInput(backupCard);
    backupDescInput_->setPlaceholderText(trText(QStringLiteral("可选备份描述")));
    bForm->addRow(trText(QStringLiteral("描述")), backupDescInput_);

    auto *bOpts = new QHBoxLayout();
    bOpts->setSpacing(14);
    backupCopyOnly_ = new CheckBox(QStringLiteral("COPY_ONLY"), backupCard);
    backupCompression_ = new CheckBox(QStringLiteral("COMPRESSION"), backupCard);
    backupCompression_->setChecked(true);
    backupChecksum_ = new CheckBox(QStringLiteral("CHECKSUM"), backupCard);
    backupChecksum_->setChecked(true);
    backupInit_ = new CheckBox(QStringLiteral("INIT"), backupCard);
    bOpts->addWidget(backupCopyOnly_);
    bOpts->addWidget(backupCompression_);
    bOpts->addWidget(backupChecksum_);
    bOpts->addWidget(backupInit_);
    bOpts->addStretch(1);
    bOpts->addWidget(new QLabel(QStringLiteral("STATS %"), backupCard));
    backupStatsSpin_ = new NumberInput(backupCard);
    backupStatsSpin_->setRange(0, 100);
    backupStatsSpin_->setValue(10);
    bOpts->addWidget(backupStatsSpin_);
    bForm->addRow(trText(QStringLiteral("选项")), bOpts);
    bLayout->addLayout(bForm);

    auto *bActions = new QHBoxLayout();
    bActions->addStretch(1);
    auto *bPreviewBtn = new PushButton(trText(QStringLiteral("预览 SQL")), backupCard);
    connect(bPreviewBtn, &PushButton::clicked, this, [this] { previewBackupSql(); });
    backupExecBtn_ = new PushButton(trText(QStringLiteral("执行备份")), backupCard);
    backupExecBtn_->setProperty("primary", true);
    connect(backupExecBtn_, &PushButton::clicked, this, [this] { onExecuteBackup(); });
    bActions->addWidget(bPreviewBtn);
    bActions->addWidget(backupExecBtn_);
    bLayout->addLayout(bActions);
    pageLayout->addWidget(backupCard);

    // Card 2: .bak Restore
    auto *restoreCard = makeCard(container);
    auto *rLayout = new QVBoxLayout(restoreCard);
    rLayout->setContentsMargins(16, 16, 16, 16);
    rLayout->setSpacing(12);

    auto *rTitle = new QLabel(trText(QStringLiteral(".bak 数据库还原")), restoreCard);
    applyRelativeFont(rTitle, 1, true);
    rLayout->addWidget(rTitle);

    auto *rForm = new QFormLayout();
    rForm->setHorizontalSpacing(12);
    rForm->setVerticalSpacing(8);

    restoreDbInput_ = new TextInput(defaultDb, restoreCard);
    restoreDbInput_->setPlaceholderText(trText(QStringLiteral("目标数据库名称")));
    rForm->addRow(trText(QStringLiteral("目标数据库")), restoreDbInput_);

    auto *rPathRow = new QHBoxLayout();
    restorePathInput_ = new TextInput(QStringLiteral("/var/opt/mssql/backup/%1.bak").arg(defaultDb), restoreCard);
    restorePathInput_->setPlaceholderText(trText(QStringLiteral("待还原的 .bak 文件路径")));
    restoreLoadFilesBtn_ = new PushButton(trText(QStringLiteral("读取文件清单")), restoreCard);
    connect(restoreLoadFilesBtn_, &PushButton::clicked, this, [this] { onLoadBackupFiles(); });
    rPathRow->addWidget(restorePathInput_, 1);
    rPathRow->addWidget(restoreLoadFilesBtn_);
    rForm->addRow(trText(QStringLiteral("备份文件")), rPathRow);

    auto *rMoveRow = new QHBoxLayout();
    restoreTargetDirInput_ = new TextInput(QStringLiteral("/var/opt/mssql/data"), restoreCard);
    restoreTargetDirInput_->setPlaceholderText(trText(QStringLiteral("目标数据文件目录（用于 MOVE 映射）")));
    auto *applyDirBtn = new PushButton(trText(QStringLiteral("映射目标路径")), restoreCard);
    connect(applyDirBtn, &PushButton::clicked, this, [this] { applyTargetDirToMoves(); });
    rMoveRow->addWidget(restoreTargetDirInput_, 1);
    rMoveRow->addWidget(applyDirBtn);
    rForm->addRow(trText(QStringLiteral("MOVE 目录")), rMoveRow);

    auto *rOpts = new QHBoxLayout();
    rOpts->setSpacing(14);
    restoreReplace_ = new CheckBox(QStringLiteral("REPLACE"), restoreCard);
    restoreRecovery_ = new CheckBox(QStringLiteral("RECOVERY"), restoreCard);
    restoreRecovery_->setChecked(true);
    restoreSingleUser_ = new CheckBox(QStringLiteral("SINGLE_USER"), restoreCard);
    rOpts->addWidget(restoreReplace_);
    rOpts->addWidget(restoreRecovery_);
    rOpts->addWidget(restoreSingleUser_);
    rOpts->addStretch(1);
    rOpts->addWidget(new QLabel(QStringLiteral("STATS %"), restoreCard));
    restoreStatsSpin_ = new NumberInput(restoreCard);
    restoreStatsSpin_->setRange(0, 100);
    restoreStatsSpin_->setValue(10);
    rOpts->addWidget(restoreStatsSpin_);
    rForm->addRow(trText(QStringLiteral("选项")), rOpts);
    rLayout->addLayout(rForm);

    restoreFilesTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("逻辑名")), trText(QStringLiteral("类型")),
                    trText(QStringLiteral("文件组")), trText(QStringLiteral("大小")),
                    trText(QStringLiteral("原物理路径")), trText(QStringLiteral("目标 MOVE 路径"))},
        QVector<int>{130, 52, 95, 90, 210, 220},
        restoreCard);
    restoreFilesTable_->setMinimumHeight(140);
    rLayout->addWidget(restoreFilesTable_);

    auto *rActions = new QHBoxLayout();
    rActions->addStretch(1);
    auto *rPreviewBtn = new PushButton(trText(QStringLiteral("预览 SQL")), restoreCard);
    connect(rPreviewBtn, &PushButton::clicked, this, [this] { onPreviewRestoreSql(); });
    restoreExecBtn_ = new PushButton(trText(QStringLiteral("执行还原")), restoreCard);
    restoreExecBtn_->setProperty("primary", true);
    connect(restoreExecBtn_, &PushButton::clicked, this, [this] { onExecuteRestore(); });
    rActions->addWidget(rPreviewBtn);
    rActions->addWidget(restoreExecBtn_);
    rLayout->addLayout(rActions);
    pageLayout->addWidget(restoreCard);
    pageLayout->addStretch(1);

    return wrapInScrollPage(container);
}

QWidget *SqlServerToolsDialog::buildQueryStorePage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(0, 0, 4, 0);
    pageLayout->setSpacing(12);

    auto *card = makeCard(container);
    auto *layout = new QVBoxLayout(card);
    layout->setContentsMargins(16, 16, 16, 16);
    layout->setSpacing(12);

    auto *title = new QLabel(trText(QStringLiteral("Query Store 诊断与计划强制")), card);
    applyRelativeFont(title, 1, true);
    layout->addWidget(title);

    auto *toolbar = new QHBoxLayout();
    toolbar->setSpacing(8);
    toolbar->addWidget(new QLabel(trText(QStringLiteral("排序指标")), card));
    qsSortSelect_ = new Select(card);
    qsSortSelect_->addItem(trText(QStringLiteral("平均耗时")), QStringLiteral("duration"));
    qsSortSelect_->addItem(trText(QStringLiteral("平均 CPU")), QStringLiteral("cpu"));
    qsSortSelect_->addItem(trText(QStringLiteral("逻辑读")), QStringLiteral("reads"));
    qsSortSelect_->addItem(trText(QStringLiteral("执行次数")), QStringLiteral("executions"));
    toolbar->addWidget(qsSortSelect_);

    toolbar->addWidget(new QLabel(trText(QStringLiteral("条数")), card));
    qsLimitSpin_ = new NumberInput(card);
    qsLimitSpin_->setRange(1, 200);
    qsLimitSpin_->setValue(50);
    toolbar->addWidget(qsLimitSpin_);

    toolbar->addStretch(1);
    auto *statusBtn = new PushButton(trText(QStringLiteral("检查状态")), card);
    connect(statusBtn, &PushButton::clicked, this, [this] { onCheckQueryStoreStatus(); });
    qsLoadBtn_ = new PushButton(trText(QStringLiteral("读取 Top SQL")), card);
    qsLoadBtn_->setProperty("primary", true);
    connect(qsLoadBtn_, &PushButton::clicked, this, [this] { onLoadQueryStore(); });
    toolbar->addWidget(statusBtn);
    toolbar->addWidget(qsLoadBtn_);
    layout->addLayout(toolbar);

    qsTable_ = makeStyledTable(
        QStringList{QStringLiteral("Query ID"), QStringLiteral("Plan ID"),
                    trText(QStringLiteral("执行次数")), trText(QStringLiteral("平均耗时(ms)")),
                    trText(QStringLiteral("平均CPU(ms)")), trText(QStringLiteral("逻辑读")),
                    trText(QStringLiteral("状态")), trText(QStringLiteral("SQL 摘要"))},
        QVector<int>{82, 76, 84, 102, 102, 86, 94, 240},
        card);
    qsTable_->setMinimumHeight(290);
    layout->addWidget(qsTable_, 1);

    auto *actions = new QHBoxLayout();
    actions->addStretch(1);
    auto *previewBtn = new PushButton(trText(QStringLiteral("预览 SQL")), card);
    connect(previewBtn, &PushButton::clicked, this, [this] { onPreviewForcePlanSql(true); });
    qsUnforceBtn_ = new PushButton(trText(QStringLiteral("取消强制")), card);
    connect(qsUnforceBtn_, &PushButton::clicked, this, [this] { onForceSelectedPlan(false); });
    qsForceBtn_ = new PushButton(trText(QStringLiteral("强制选定计划")), card);
    qsForceBtn_->setProperty("primary", true);
    connect(qsForceBtn_, &PushButton::clicked, this, [this] { onForceSelectedPlan(true); });
    actions->addWidget(previewBtn);
    actions->addWidget(qsUnforceBtn_);
    actions->addWidget(qsForceBtn_);
    layout->addLayout(actions);

    pageLayout->addWidget(card);
    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *SqlServerToolsDialog::buildLinkedServersAndPropsPage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(0, 0, 4, 0);
    pageLayout->setSpacing(12);

    // Card 1: Linked Servers
    auto *linkedCard = makeCard(container);
    auto *lLayout = new QVBoxLayout(linkedCard);
    lLayout->setContentsMargins(16, 16, 16, 16);
    lLayout->setSpacing(10);

    auto *lTitle = new QLabel(trText(QStringLiteral("链接服务器管理")), linkedCard);
    applyRelativeFont(lTitle, 1, true);
    lLayout->addWidget(lTitle);

    linkedTable_ = makeStyledTable(
        QStringList{QStringLiteral("ID"), trText(QStringLiteral("名称")),
                    trText(QStringLiteral("产品")), trText(QStringLiteral("提供程序")),
                    trText(QStringLiteral("数据源")), QStringLiteral("RPC Out"),
                    trText(QStringLiteral("数据访问"))},
        QVector<int>{48, 130, 100, 130, 170, 74, 78},
        linkedCard);
    linkedTable_->setMinimumHeight(130);
    lLayout->addWidget(linkedTable_);

    auto *lBtns = new QHBoxLayout();
    linkedRefreshBtn_ = new PushButton(trText(QStringLiteral("刷新")), linkedCard);
    connect(linkedRefreshBtn_, &PushButton::clicked, this, [this] { onRefreshLinkedServers(); });
    linkedTestBtn_ = new PushButton(trText(QStringLiteral("测试连接")), linkedCard);
    connect(linkedTestBtn_, &PushButton::clicked, this, [this] { onTestSelectedLinkedServer(); });
    auto *lCreatePreviewBtn = new PushButton(trText(QStringLiteral("新建 SQL 预览")), linkedCard);
    connect(lCreatePreviewBtn, &PushButton::clicked, this, [this] { onPreviewCreateLinkedServer(); });
    auto *lDropPreviewBtn = new PushButton(trText(QStringLiteral("删除 SQL 预览")), linkedCard);
    connect(lDropPreviewBtn, &PushButton::clicked, this, [this] { onPreviewDropLinkedServer(); });
    lBtns->addWidget(linkedRefreshBtn_);
    lBtns->addWidget(linkedTestBtn_);
    lBtns->addStretch(1);
    lBtns->addWidget(lCreatePreviewBtn);
    lBtns->addWidget(lDropPreviewBtn);
    lLayout->addLayout(lBtns);

    auto *lForm = new QFormLayout();
    lForm->setHorizontalSpacing(12);
    lForm->setVerticalSpacing(6);
    auto *row1 = new QHBoxLayout();
    linkedNameInput_ = new TextInput(linkedCard);
    linkedNameInput_->setPlaceholderText(trText(QStringLiteral("链接服务器名称")));
    linkedProductInput_ = new TextInput(linkedCard);
    linkedProductInput_->setPlaceholderText(trText(QStringLiteral("产品名称（可选）")));
    row1->addWidget(linkedNameInput_, 1);
    row1->addWidget(linkedProductInput_, 1);
    lForm->addRow(trText(QStringLiteral("名称 / 产品")), row1);

    auto *row2 = new QHBoxLayout();
    linkedProviderInput_ = new TextInput(QStringLiteral("MSOLEDBSQL"), linkedCard);
    linkedProviderInput_->setPlaceholderText(trText(QStringLiteral("提供程序")));
    linkedDataSourceInput_ = new TextInput(linkedCard);
    linkedDataSourceInput_->setPlaceholderText(trText(QStringLiteral("目标主机或数据源")));
    row2->addWidget(linkedProviderInput_, 1);
    row2->addWidget(linkedDataSourceInput_, 1);
    lForm->addRow(trText(QStringLiteral("提供程序 / 数据源")), row2);
    lLayout->addLayout(lForm);

    pageLayout->addWidget(linkedCard);

    // Card 2: Extended Properties
    auto *propCard = makeCard(container);
    auto *pLayout = new QVBoxLayout(propCard);
    pLayout->setContentsMargins(16, 16, 16, 16);
    pLayout->setSpacing(10);

    auto *pTitle = new QLabel(trText(QStringLiteral("扩展属性与双向注释")), propCard);
    applyRelativeFont(pTitle, 1, true);
    pLayout->addWidget(pTitle);

    auto *pForm = new QFormLayout();
    pForm->setHorizontalSpacing(12);
    pForm->setVerticalSpacing(6);
    auto *pTargetRow = new QHBoxLayout();
    propSchemaInput_ = new TextInput(QStringLiteral("dbo"), propCard);
    propSchemaInput_->setPlaceholderText(trText(QStringLiteral("架构")));
    propTableInput_ = new TextInput(propCard);
    propTableInput_->setPlaceholderText(trText(QStringLiteral("表名")));
    propColumnInput_ = new TextInput(propCard);
    propColumnInput_->setPlaceholderText(trText(QStringLiteral("列名（留空为表级注释）")));
    pTargetRow->addWidget(propSchemaInput_, 1);
    pTargetRow->addWidget(propTableInput_, 2);
    pTargetRow->addWidget(propColumnInput_, 2);
    pForm->addRow(trText(QStringLiteral("目标对象")), pTargetRow);

    auto *pValueRow = new QHBoxLayout();
    propNameInput_ = new TextInput(QStringLiteral("MS_Description"), propCard);
    propValueInput_ = new TextInput(propCard);
    propValueInput_->setPlaceholderText(trText(QStringLiteral("注释或属性内容")));
    pValueRow->addWidget(propNameInput_, 1);
    pValueRow->addWidget(propValueInput_, 2);
    pForm->addRow(trText(QStringLiteral("属性名 / 值")), pValueRow);
    pLayout->addLayout(pForm);

    auto *pBtns = new QHBoxLayout();
    propLoadBtn_ = new PushButton(trText(QStringLiteral("读取注释")), propCard);
    connect(propLoadBtn_, &PushButton::clicked, this, [this] { onLoadExtendedProperties(); });
    propDropBtn_ = new PushButton(trText(QStringLiteral("删除注释")), propCard);
    connect(propDropBtn_, &PushButton::clicked, this, [this] { onDropExtendedProperty(); });
    propSaveBtn_ = new PushButton(trText(QStringLiteral("保存注释")), propCard);
    propSaveBtn_->setProperty("primary", true);
    connect(propSaveBtn_, &PushButton::clicked, this, [this] { onSaveExtendedProperty(); });
    pBtns->addWidget(propLoadBtn_);
    pBtns->addStretch(1);
    pBtns->addWidget(propDropBtn_);
    pBtns->addWidget(propSaveBtn_);
    pLayout->addLayout(pBtns);

    propTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("架构")), trText(QStringLiteral("对象")),
                    trText(QStringLiteral("列")), trText(QStringLiteral("属性名")),
                    trText(QStringLiteral("属性值"))},
        QVector<int>{88, 140, 120, 140, 220},
        propCard);
    propTable_->setMinimumHeight(140);
    connect(propTable_, &QTableWidget::cellClicked, this, [this](int row, int) {
        if (row < 0 || row >= int(extendedProps_.size()))
            return;
        const auto &p = extendedProps_.at(row);
        propSchemaInput_->setText(p.schemaName);
        propTableInput_->setText(p.objectName);
        propColumnInput_->setText(p.columnName);
        propNameInput_->setText(p.propertyName);
        propValueInput_->setText(p.value);
    });
    pLayout->addWidget(propTable_);

    pageLayout->addWidget(propCard);
    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *SqlServerToolsDialog::buildDeadlockAndIndexPage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(0, 0, 4, 0);
    pageLayout->setSpacing(12);

    // Card 1: XML Deadlock Graph Analyzer
    auto *dlCard = makeCard(container);
    auto *dlLayout = new QVBoxLayout(dlCard);
    dlLayout->setContentsMargins(16, 16, 16, 16);
    dlLayout->setSpacing(10);

    auto *dlHeader = new QHBoxLayout();
    auto *dlTitle = new QLabel(trText(QStringLiteral("XML 死锁图分析")), dlCard);
    applyRelativeFont(dlTitle, 1, true);
    dlHeader->addWidget(dlTitle);
    dlHeader->addStretch(1);
    auto *dlSampleBtn = new PushButton(trText(QStringLiteral("加载示例")), dlCard);
    connect(dlSampleBtn, &PushButton::clicked, this, [this] { onLoadDeadlockSample(); });
    auto *dlAnalyzeBtn = new PushButton(trText(QStringLiteral("解析死锁图")), dlCard);
    dlAnalyzeBtn->setProperty("primary", true);
    connect(dlAnalyzeBtn, &PushButton::clicked, this, [this] { analyzeDeadlockXml(); });
    dlHeader->addWidget(dlSampleBtn);
    dlHeader->addWidget(dlAnalyzeBtn);
    dlLayout->addLayout(dlHeader);

    deadlockXmlInput_ = new MultiLineInput(dlCard);
    deadlockXmlInput_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    deadlockXmlInput_->setPlaceholderText(trText(QStringLiteral("在此粘贴 SQL Server <deadlock> XML 报告")));
    deadlockXmlInput_->setMinimumHeight(96);
    deadlockXmlInput_->setMaximumHeight(130);
    dlLayout->addWidget(deadlockXmlInput_);

    deadlockVictimLabel_ = makeBadgeLabel(trText(QStringLiteral("尚未解析死锁图")), QStringLiteral("default"), dlCard);
    deadlockVictimLabel_->setProperty("i18nSkip", true);
    dlLayout->addWidget(deadlockVictimLabel_, 0, Qt::AlignLeft);

    deadlockProcTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("进程 ID")), QStringLiteral("SPID"),
                    trText(QStringLiteral("登录名")), trText(QStringLiteral("主机")),
                    trText(QStringLiteral("等待资源")), trText(QStringLiteral("牺牲者")),
                    QStringLiteral("InputBuf")},
        QVector<int>{100, 56, 98, 86, 150, 68, 190},
        dlCard);
    deadlockProcTable_->setMinimumHeight(106);
    dlLayout->addWidget(deadlockProcTable_);

    deadlockResTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("资源类型")), trText(QStringLiteral("对象名")),
                    trText(QStringLiteral("索引")), trText(QStringLiteral("模式")),
                    trText(QStringLiteral("持有者")), trText(QStringLiteral("等待者"))},
        QVector<int>{90, 160, 110, 58, 140, 140},
        dlCard);
    deadlockResTable_->setMinimumHeight(96);
    dlLayout->addWidget(deadlockResTable_);
    pageLayout->addWidget(dlCard);

    // Card 2: Index Fragmentation
    auto *fragCard = makeCard(container);
    auto *fLayout = new QVBoxLayout(fragCard);
    fLayout->setContentsMargins(16, 16, 16, 16);
    fLayout->setSpacing(10);

    auto *fTitle = new QLabel(trText(QStringLiteral("索引碎片扫描与维护")), fragCard);
    applyRelativeFont(fTitle, 1, true);
    fLayout->addWidget(fTitle);

    auto *fBar = new QHBoxLayout();
    fBar->setSpacing(8);
    fBar->addWidget(new QLabel(trText(QStringLiteral("最小碎片(%)")), fragCard));
    fragMinPctSpin_ = new DecimalInput(fragCard);
    fragMinPctSpin_->setRange(0.0, 100.0);
    fragMinPctSpin_->setValue(10.0);
    fBar->addWidget(fragMinPctSpin_);

    fBar->addWidget(new QLabel(trText(QStringLiteral("最小页数")), fragCard));
    fragMinPagesSpin_ = new NumberInput(fragCard);
    fragMinPagesSpin_->setRange(0, 10000000);
    fragMinPagesSpin_->setValue(100);
    fBar->addWidget(fragMinPagesSpin_);

    fragOnlineCheck_ = new CheckBox(QStringLiteral("ONLINE"), fragCard);
    fragFullScanCheck_ = new CheckBox(QStringLiteral("FULLSCAN"), fragCard);
    fBar->addWidget(fragOnlineCheck_);
    fBar->addWidget(fragFullScanCheck_);
    fBar->addStretch(1);

    fragScanBtn_ = new PushButton(trText(QStringLiteral("扫描碎片")), fragCard);
    fragScanBtn_->setProperty("primary", true);
    connect(fragScanBtn_, &PushButton::clicked, this, [this] { onScanIndexFrag(); });
    fBar->addWidget(fragScanBtn_);
    fLayout->addLayout(fBar);

    fragTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("架构")), trText(QStringLiteral("表")),
                    trText(QStringLiteral("索引")), trText(QStringLiteral("类型")),
                    trText(QStringLiteral("碎片率(%)")), trText(QStringLiteral("页数")),
                    trText(QStringLiteral("建议操作"))},
        QVector<int>{78, 130, 140, 120, 90, 76, 98},
        fragCard);
    fragTable_->setMinimumHeight(140);
    fLayout->addWidget(fragTable_);

    auto *fActions = new QHBoxLayout();
    fActions->addStretch(1);
    fragReorgBtn_ = new PushButton(QStringLiteral("REORGANIZE"), fragCard);
    connect(fragReorgBtn_, &PushButton::clicked, this, [this] { onMaintainSelectedIndex(false); });
    fragRebuildBtn_ = new PushButton(QStringLiteral("REBUILD"), fragCard);
    connect(fragRebuildBtn_, &PushButton::clicked, this, [this] { onMaintainSelectedIndex(true); });
    fragStatsBtn_ = new PushButton(trText(QStringLiteral("更新统计信息")), fragCard);
    connect(fragStatsBtn_, &PushButton::clicked, this, [this] { onUpdateSelectedStatistics(); });
    fActions->addWidget(fragReorgBtn_);
    fActions->addWidget(fragRebuildBtn_);
    fActions->addWidget(fragStatsBtn_);
    fLayout->addLayout(fActions);

    pageLayout->addWidget(fragCard);
    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *SqlServerToolsDialog::buildConsoleCard() {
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
    consoleOutput_->setReadOnly(true);
    consoleOutput_->setProperty("i18nSkip", true);
    consoleOutput_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    layout->addWidget(consoleOutput_, 1);
    return card;
}

QWidget *SqlServerToolsDialog::buildFooterBar() {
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

void SqlServerToolsDialog::refreshThemeStyles() {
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
    if (opsPage_) opsPage_->refreshThemeStyles();
}

void SqlServerToolsDialog::switchToPage(int index) {
    if (!sidebar_ || !pages_)
        return;
    if (index >= 0 && index < pages_->count()) {
        sidebar_->setCurrentRow(index);
        pages_->setCurrentIndex(index);
    }
}

int SqlServerToolsDialog::currentPageIndex() const {
    return pages_ ? pages_->currentIndex() : -1;
}

QString SqlServerToolsDialog::consoleText() const {
    return consoleOutput_ ? consoleOutput_->toPlainText() : QString{};
}

int SqlServerToolsDialog::deadlockProcessRowCount() const {
    return deadlockProcTable_ ? deadlockProcTable_->rowCount() : 0;
}

int SqlServerToolsDialog::deadlockResourceRowCount() const {
    return deadlockResTable_ ? deadlockResTable_->rowCount() : 0;
}

QString SqlServerToolsDialog::deadlockVictimText() const {
    return deadlockVictimLabel_ ? deadlockVictimLabel_->text() : QString{};
}

void SqlServerToolsDialog::appendConsole(const QString &text) {
    if (!consoleOutput_)
        return;
    if (!consoleOutput_->toPlainText().isEmpty())
        consoleOutput_->appendPlainText(QString{});
    consoleOutput_->appendPlainText(text);
}

void SqlServerToolsDialog::setStatusMessage(const QString &text, const QString &tone) {
    if (footerStatus_) {
        footerStatus_->setText(text);
        setStatusLabelTone(footerStatus_, tone);
    }
}

void SqlServerToolsDialog::setHeaderBadge(const QString &text, const QString &kind) {
    if (!statusBadge_)
        return;
    statusBadge_->setText(text);
    statusBadge_->setProperty("badgeKind", kind);
    if (auto *st = statusBadge_->style()) {
        st->unpolish(statusBadge_);
        st->polish(statusBadge_);
    }
}

void SqlServerToolsDialog::setBusy(bool busy, const QString &message) {
    busy_ = busy;
    if (cancelBtn_)
        cancelBtn_->setEnabled(busy);
    PushButton *const actionButtons[] = {
        refreshStatusBtn_, backupExecBtn_, restoreLoadFilesBtn_, restoreExecBtn_,
        qsLoadBtn_, qsForceBtn_, qsUnforceBtn_, linkedRefreshBtn_, linkedTestBtn_,
        propLoadBtn_, propSaveBtn_, propDropBtn_, fragScanBtn_, fragReorgBtn_,
        fragRebuildBtn_, fragStatsBtn_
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

void SqlServerToolsDialog::cancelActiveTask() {
    if (opsPage_) opsPage_->cancelActiveTask();
    if (activeCancel_) {
        activeCancel_->store(true);
        setStatusMessage(trText(QStringLiteral("正在取消任务")), QStringLiteral("warning"));
    }
}

void SqlServerToolsDialog::startWorker(
    const QString &taskLabel,
    std::function<void(const Cancellation &, QPointer<SqlServerToolsDialog>)> task) {
    if (busy_) {
        setStatusMessage(trText(QStringLiteral("已有后台任务正在运行")), QStringLiteral("warning"));
        return;
    }
    activeCancel_ = cancellation();
    const Cancellation cancel = activeCancel_;
    QPointer<SqlServerToolsDialog> self(this);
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

void SqlServerToolsDialog::finishWorkerWithError(const QString &error) {
    appendConsole(error);
    setHeaderBadge(trText(QStringLiteral("失败")), QStringLiteral("danger"));
    setStatusMessage(error, QStringLiteral("danger"));
    setBusy(false);
}

void SqlServerToolsDialog::runSqlAction(const QString &taskLabel,
                                        const QString &sql,
                                        const QString &okBadge) {
    appendConsole(sql);
    const ConnectionProfile prof = profile_;
    startWorker(taskLabel, [prof, sql, okBadge](const Cancellation &cancel, QPointer<SqlServerToolsDialog> self) {
        const QueryResult res = executeSqlServerDbaSql(prof, sql, cancel);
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

SqlServerBackupOptions SqlServerToolsDialog::collectBackupOptions() const {
    SqlServerBackupOptions opt;
    opt.database = backupDbInput_->text().trimmed();
    opt.backupPath = backupPathInput_->text().trimmed();
    opt.type = static_cast<SqlServerBackupType>(backupTypeSelect_->currentData().toInt());
    opt.copyOnly = backupCopyOnly_->isChecked();
    opt.compression = backupCompression_->isChecked();
    opt.checksum = backupChecksum_->isChecked();
    opt.init = backupInit_->isChecked();
    opt.statsPercent = backupStatsSpin_->value();
    opt.description = backupDescInput_->text().trimmed();
    return opt;
}

SqlServerRestoreOptions SqlServerToolsDialog::collectRestoreOptions() const {
    SqlServerRestoreOptions opt;
    opt.database = restoreDbInput_->text().trimmed();
    opt.backupPath = restorePathInput_->text().trimmed();
    opt.moves = restoreMoves_;
    opt.replace = restoreReplace_->isChecked();
    opt.recovery = restoreRecovery_->isChecked();
    opt.singleUser = restoreSingleUser_->isChecked();
    opt.statsPercent = restoreStatsSpin_->value();
    return opt;
}

void SqlServerToolsDialog::applyTargetDirToMoves() {
    const QString targetDir = restoreTargetDirInput_->text().trimmed();
    if (targetDir.isEmpty() || backupFiles_.isEmpty()) {
        setStatusMessage(trText(QStringLiteral("请先读取备份文件清单并填写目标目录")), QStringLiteral("warning"));
        return;
    }
    const QString dbName = restoreDbInput_->text().trimmed().isEmpty()
                               ? QStringLiteral("restored")
                               : restoreDbInput_->text().trimmed();
    const bool useBackslash = targetDir.contains(QLatin1Char('\\'));
    const QChar sep = useBackslash ? QLatin1Char('\\') : QLatin1Char('/');
    QString cleanDir = targetDir;
    while (cleanDir.endsWith(QLatin1Char('/')) || cleanDir.endsWith(QLatin1Char('\\')))
        cleanDir.chop(1);

    restoreMoves_.clear();
    for (int i = 0; i < int(backupFiles_.size()); ++i) {
        const auto &f = backupFiles_.at(i);
        const bool isLog = f.type.compare(QStringLiteral("L"), Qt::CaseInsensitive) == 0;
        const QString suffix = isLog ? QStringLiteral("_log.ldf")
                                     : (i == 0 ? QStringLiteral(".mdf") : QStringLiteral("_%1.ndf").arg(i));
        SqlServerRestoreMove m;
        m.logicalName = f.logicalName;
        m.targetPhysicalPath = cleanDir + sep + dbName + suffix;
        restoreMoves_.append(m);
    }
    populateBackupFilesTable(backupFiles_);
    setStatusMessage(trText(QStringLiteral("已生成 %1 条 MOVE 映射")).arg(int(restoreMoves_.size())));
}

void SqlServerToolsDialog::previewBackupSql() {
    try {
        const QString sql = buildSqlServerBackupSql(collectBackupOptions());
        appendConsole(QStringLiteral("-- Backup SQL\n") + sql);
        setStatusMessage(trText(QStringLiteral("已生成备份 SQL 预览")));
    } catch (const std::exception &e) {
        const QString msg = QString::fromUtf8(e.what());
        appendConsole(trText(QStringLiteral("参数校验失败：%1")).arg(msg));
        setStatusMessage(msg, QStringLiteral("danger"));
    }
}

void SqlServerToolsDialog::onRefreshStatus() {
    runSqlAction(trText(QStringLiteral("正在检查 SQL Server 状态")),
                 buildSqlServerQueryStoreStatusSql(),
                 trText(QStringLiteral("在线")));
}

void SqlServerToolsDialog::onExecuteBackup() {
    try {
        runSqlAction(trText(QStringLiteral("正在执行 .bak 备份")),
                     buildSqlServerBackupSql(collectBackupOptions()),
                     trText(QStringLiteral("完成")));
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void SqlServerToolsDialog::onLoadBackupFiles() {
    const QString path = restorePathInput_->text().trimmed();
    try {
        appendConsole(QStringLiteral("-- Read Backup File List\n") + buildSqlServerRestoreFileListOnlySql(path));
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
        return;
    }
    const ConnectionProfile prof = profile_;
    startWorker(trText(QStringLiteral("正在读取备份文件清单")),
                [prof, path](const Cancellation &cancel, QPointer<SqlServerToolsDialog> self) {
                    QString err;
                    const auto files = fetchSqlServerBackupFiles(prof, path, cancel, &err);
                    if (self.isNull())
                        return;
                    QMetaObject::invokeMethod(self.data(), [self, files, err] {
                        if (self.isNull())
                            return;
                        if (!err.isEmpty()) {
                            self->finishWorkerWithError(err);
                            return;
                        }
                        self->backupFiles_ = files;
                        self->restoreMoves_.clear();
                        self->populateBackupFilesTable(files);
                        self->setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                        self->setStatusMessage(trText(QStringLiteral("已读取 %1 个备份文件")).arg(int(files.size())));
                        self->setBusy(false);
                    }, Qt::QueuedConnection);
                });
}

void SqlServerToolsDialog::onPreviewRestoreSql() {
    try {
        appendConsole(QStringLiteral("-- Restore SQL\n") + buildSqlServerRestoreSql(collectRestoreOptions()));
        setStatusMessage(trText(QStringLiteral("已生成还原 SQL 预览")));
    } catch (const std::exception &e) {
        const QString msg = QString::fromUtf8(e.what());
        appendConsole(trText(QStringLiteral("参数校验失败：%1")).arg(msg));
        setStatusMessage(msg, QStringLiteral("danger"));
    }
}

void SqlServerToolsDialog::onExecuteRestore() {
    try {
        runSqlAction(trText(QStringLiteral("正在执行 .bak 还原")),
                     buildSqlServerRestoreSql(collectRestoreOptions()),
                     trText(QStringLiteral("完成")));
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void SqlServerToolsDialog::onCheckQueryStoreStatus() {
    onRefreshStatus();
}

void SqlServerToolsDialog::onLoadQueryStore() {
    const int limit = qsLimitSpin_->value();
    const QString sortBy = qsSortSelect_->currentData().toString();
    appendConsole(QStringLiteral("-- Query Store Top SQL\n") + buildSqlServerQueryStoreTopSql(limit, sortBy));
    const ConnectionProfile prof = profile_;
    startWorker(trText(QStringLiteral("正在读取 Query Store Top SQL")),
                [prof, limit, sortBy](const Cancellation &cancel, QPointer<SqlServerToolsDialog> self) {
                    QString err;
                    const auto entries = fetchSqlServerQueryStore(prof, limit, sortBy, cancel, &err);
                    if (self.isNull())
                        return;
                    QMetaObject::invokeMethod(self.data(), [self, entries, err] {
                        if (self.isNull())
                            return;
                        if (!err.isEmpty()) {
                            self->finishWorkerWithError(err);
                            return;
                        }
                        self->qsEntries_ = entries;
                        self->populateQueryStoreTable(entries);
                        self->setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                        self->setStatusMessage(trText(QStringLiteral("已加载 %1 条查询记录")).arg(int(entries.size())));
                        self->setBusy(false);
                    }, Qt::QueuedConnection);
                });
}

void SqlServerToolsDialog::onPreviewForcePlanSql(bool force) {
    const int row = qsTable_ ? qsTable_->currentRow() : -1;
    if (row < 0 || row >= int(qsEntries_.size())) {
        setStatusMessage(trText(QStringLiteral("请先选择一条 Query Store 记录")), QStringLiteral("warning"));
        return;
    }
    const auto &e = qsEntries_.at(row);
    try {
        appendConsole(QStringLiteral("-- Force Plan Preview\n") + buildSqlServerForcePlanSql(e.queryId, e.planId, force));
        setStatusMessage(trText(QStringLiteral("已生成计划操作 SQL 预览")));
    } catch (const std::exception &ex) {
        setStatusMessage(QString::fromUtf8(ex.what()), QStringLiteral("danger"));
    }
}

void SqlServerToolsDialog::onForceSelectedPlan(bool force) {
    const int row = qsTable_ ? qsTable_->currentRow() : -1;
    if (row < 0 || row >= int(qsEntries_.size())) {
        setStatusMessage(trText(QStringLiteral("请先选择一条 Query Store 记录")), QStringLiteral("warning"));
        return;
    }
    const auto &e = qsEntries_.at(row);
    try {
        runSqlAction(force ? trText(QStringLiteral("正在强制执行计划")) : trText(QStringLiteral("正在取消强制计划")),
                     buildSqlServerForcePlanSql(e.queryId, e.planId, force),
                     trText(QStringLiteral("完成")));
    } catch (const std::exception &ex) {
        setStatusMessage(QString::fromUtf8(ex.what()), QStringLiteral("danger"));
    }
}

void SqlServerToolsDialog::onRefreshLinkedServers() {
    appendConsole(QStringLiteral("-- Linked Servers\n") + buildSqlServerLinkedServersSql());
    const ConnectionProfile prof = profile_;
    startWorker(trText(QStringLiteral("正在读取链接服务器")),
                [prof](const Cancellation &cancel, QPointer<SqlServerToolsDialog> self) {
                    QString err;
                    const auto servers = fetchSqlServerLinkedServers(prof, cancel, &err);
                    if (self.isNull())
                        return;
                    QMetaObject::invokeMethod(self.data(), [self, servers, err] {
                        if (self.isNull())
                            return;
                        if (!err.isEmpty()) {
                            self->finishWorkerWithError(err);
                            return;
                        }
                        self->linkedServers_ = servers;
                        self->populateLinkedServersTable(servers);
                        self->setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                        self->setStatusMessage(trText(QStringLiteral("已读取 %1 个链接服务器")).arg(int(servers.size())));
                        self->setBusy(false);
                    }, Qt::QueuedConnection);
                });
}

void SqlServerToolsDialog::onTestSelectedLinkedServer() {
    const int row = linkedTable_ ? linkedTable_->currentRow() : -1;
    const QString name = (row >= 0 && row < int(linkedServers_.size()))
                             ? linkedServers_.at(row).name
                             : linkedNameInput_->text().trimmed();
    try {
        runSqlAction(trText(QStringLiteral("正在测试链接服务器")),
                     buildSqlServerTestLinkedServerSql(name),
                     trText(QStringLiteral("连通")));
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void SqlServerToolsDialog::onPreviewCreateLinkedServer() {
    try {
        appendConsole(QStringLiteral("-- Create Linked Server\n") +
                      buildSqlServerCreateLinkedServerSql(linkedNameInput_->text(), linkedProductInput_->text(),
                                                          linkedProviderInput_->text(), linkedDataSourceInput_->text()));
        setStatusMessage(trText(QStringLiteral("已生成创建链接服务器 SQL 预览")));
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void SqlServerToolsDialog::onPreviewDropLinkedServer() {
    const int row = linkedTable_ ? linkedTable_->currentRow() : -1;
    const QString name = (row >= 0 && row < int(linkedServers_.size()))
                             ? linkedServers_.at(row).name
                             : linkedNameInput_->text().trimmed();
    try {
        appendConsole(QStringLiteral("-- Drop Linked Server\n") + buildSqlServerDropLinkedServerSql(name, true));
        setStatusMessage(trText(QStringLiteral("已生成删除链接服务器 SQL 预览")));
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void SqlServerToolsDialog::onLoadExtendedProperties() {
    const QString schema = propSchemaInput_->text().trimmed();
    const QString table = propTableInput_->text().trimmed();
    try {
        appendConsole(QStringLiteral("-- Extended Properties\n") + buildSqlServerExtendedPropertiesSql(schema, table));
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
        return;
    }
    const ConnectionProfile prof = profile_;
    startWorker(trText(QStringLiteral("正在读取扩展属性")),
                [prof, schema, table](const Cancellation &cancel, QPointer<SqlServerToolsDialog> self) {
                    QString err;
                    const auto props = fetchSqlServerExtendedProperties(prof, schema, table, cancel, &err);
                    if (self.isNull())
                        return;
                    QMetaObject::invokeMethod(self.data(), [self, props, err] {
                        if (self.isNull())
                            return;
                        if (!err.isEmpty()) {
                            self->finishWorkerWithError(err);
                            return;
                        }
                        self->extendedProps_ = props;
                        self->populateExtendedPropsTable(props);
                        self->setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                        self->setStatusMessage(trText(QStringLiteral("已读取 %1 条扩展属性")).arg(int(props.size())));
                        self->setBusy(false);
                    }, Qt::QueuedConnection);
                });
}

void SqlServerToolsDialog::onSaveExtendedProperty() {
    const QString schema = propSchemaInput_->text().trimmed();
    const QString table = propTableInput_->text().trimmed();
    const QString column = propColumnInput_->text().trimmed();
    const QString propName = propNameInput_->text().trimmed();
    bool exists = false;
    for (int i = 0; i < int(extendedProps_.size()); ++i) {
        const auto &p = extendedProps_.at(i);
        if (p.schemaName.compare(schema, Qt::CaseInsensitive) == 0 &&
            p.objectName.compare(table, Qt::CaseInsensitive) == 0 &&
            p.columnName.compare(column, Qt::CaseInsensitive) == 0 &&
            p.propertyName.compare(propName, Qt::CaseInsensitive) == 0) {
            exists = true;
            break;
        }
    }
    try {
        runSqlAction(trText(QStringLiteral("正在保存扩展属性")),
                     buildSqlServerUpsertExtendedPropertySql(schema, table, column, propName, propValueInput_->text(), exists),
                     trText(QStringLiteral("完成")));
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void SqlServerToolsDialog::onDropExtendedProperty() {
    try {
        runSqlAction(trText(QStringLiteral("正在删除扩展属性")),
                     buildSqlServerDropExtendedPropertySql(
                         propSchemaInput_->text().trimmed(), propTableInput_->text().trimmed(),
                         propColumnInput_->text().trimmed(), propNameInput_->text().trimmed()),
                     trText(QStringLiteral("完成")));
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void SqlServerToolsDialog::onLoadDeadlockSample() {
    if (deadlockXmlInput_)
        deadlockXmlInput_->setPlainText(sampleDeadlockXml());
    analyzeDeadlockXml();
}

void SqlServerToolsDialog::analyzeDeadlockXml(const QString &xmlText) {
    if (!xmlText.isEmpty() && deadlockXmlInput_)
        deadlockXmlInput_->setPlainText(xmlText);
    const QString source = !xmlText.isEmpty()
                               ? xmlText
                               : (deadlockXmlInput_ ? deadlockXmlInput_->toPlainText() : QString{});
    const SqlServerDeadlockReport report = parseSqlServerDeadlockXml(source);
    populateDeadlockReport(report);
    if (!report.valid) {
        appendConsole(trText(QStringLiteral("死锁图解析失败：%1")).arg(report.error));
        setStatusMessage(report.error, QStringLiteral("danger"));
    } else {
        setStatusMessage(trText(QStringLiteral("死锁图解析完成：%1 个进程，%2 个资源"))
                             .arg(int(report.processes.size()))
                             .arg(int(report.resources.size())));
    }
}

void SqlServerToolsDialog::onScanIndexFrag() {
    const double minPct = fragMinPctSpin_->value();
    const qint64 minPages = fragMinPagesSpin_->value();
    appendConsole(QStringLiteral("-- Index Fragmentation\n") + buildSqlServerIndexFragSql(minPct, minPages));
    const ConnectionProfile prof = profile_;
    startWorker(trText(QStringLiteral("正在扫描索引碎片")),
                [prof, minPct, minPages](const Cancellation &cancel, QPointer<SqlServerToolsDialog> self) {
                    QString err;
                    const auto rows = fetchSqlServerIndexFragmentation(prof, minPct, minPages, cancel, &err);
                    if (self.isNull())
                        return;
                    QMetaObject::invokeMethod(self.data(), [self, rows, err] {
                        if (self.isNull())
                            return;
                        if (!err.isEmpty()) {
                            self->finishWorkerWithError(err);
                            return;
                        }
                        self->fragEntries_ = rows;
                        self->populateIndexFragTable(rows);
                        self->setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                        self->setStatusMessage(trText(QStringLiteral("扫描完成，共 %1 个索引")).arg(int(rows.size())));
                        self->setBusy(false);
                    }, Qt::QueuedConnection);
                });
}

void SqlServerToolsDialog::onMaintainSelectedIndex(bool rebuild) {
    const int row = fragTable_ ? fragTable_->currentRow() : -1;
    if (row < 0 || row >= int(fragEntries_.size())) {
        setStatusMessage(trText(QStringLiteral("请先选择一条索引记录")), QStringLiteral("warning"));
        return;
    }
    const auto &entry = fragEntries_.at(row);
    try {
        runSqlAction(rebuild ? trText(QStringLiteral("正在执行 REBUILD")) : trText(QStringLiteral("正在执行 REORGANIZE")),
                     buildSqlServerIndexMaintainSql(entry.schemaName, entry.tableName, entry.indexName,
                                                    rebuild, fragOnlineCheck_->isChecked()),
                     trText(QStringLiteral("完成")));
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void SqlServerToolsDialog::onUpdateSelectedStatistics() {
    const int row = fragTable_ ? fragTable_->currentRow() : -1;
    if (row < 0 || row >= int(fragEntries_.size())) {
        setStatusMessage(trText(QStringLiteral("请先选择一条索引记录")), QStringLiteral("warning"));
        return;
    }
    const auto &entry = fragEntries_.at(row);
    try {
        runSqlAction(trText(QStringLiteral("正在更新统计信息")),
                     buildSqlServerUpdateStatisticsSql(entry.schemaName, entry.tableName, fragFullScanCheck_->isChecked()),
                     trText(QStringLiteral("完成")));
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void SqlServerToolsDialog::populateBackupFilesTable(const QVector<SqlServerBackupFileInfo> &files) {
    restoreFilesTable_->setRowCount(int(files.size()));
    for (int r = 0; r < int(files.size()); ++r) {
        const auto &f = files.at(r);
        const QString target = (r < int(restoreMoves_.size()))
                                   ? restoreMoves_.at(r).targetPhysicalPath
                                   : QString{};
        restoreFilesTable_->setItem(r, 0, makeTextItem(f.logicalName));
        restoreFilesTable_->setItem(r, 1, makeTextItem(f.type, Qt::AlignCenter));
        restoreFilesTable_->setItem(r, 2, makeTextItem(f.fileGroupName));
        restoreFilesTable_->setItem(r, 3, makeTextItem(formatBytes(f.sizeBytes), Qt::AlignRight | Qt::AlignVCenter));
        restoreFilesTable_->setItem(r, 4, makeTextItem(f.physicalName));
        restoreFilesTable_->setItem(r, 5, makeTextItem(target));
    }
}

void SqlServerToolsDialog::populateQueryStoreTable(const QVector<SqlServerQueryStoreEntry> &entries) {
    qsTable_->setRowCount(int(entries.size()));
    for (int r = 0; r < int(entries.size()); ++r) {
        const auto &e = entries.at(r);
        QString state = trText(QStringLiteral("正常"));
        if (e.isForcedPlan && e.hasRegression)
            state = trText(QStringLiteral("强制 / 回归"));
        else if (e.isForcedPlan)
            state = trText(QStringLiteral("已强制"));
        else if (e.hasRegression)
            state = trText(QStringLiteral("疑似回归"));
        const QString summary = e.sqlText.simplified().left(160);
        qsTable_->setItem(r, 0, makeTextItem(QString::number(e.queryId), Qt::AlignRight | Qt::AlignVCenter));
        qsTable_->setItem(r, 1, makeTextItem(QString::number(e.planId), Qt::AlignRight | Qt::AlignVCenter));
        qsTable_->setItem(r, 2, makeTextItem(QString::number(e.countExecutions), Qt::AlignRight | Qt::AlignVCenter));
        qsTable_->setItem(r, 3, makeTextItem(QString::number(e.avgDurationMs, 'f', 2), Qt::AlignRight | Qt::AlignVCenter));
        qsTable_->setItem(r, 4, makeTextItem(QString::number(e.avgCpuMs, 'f', 2), Qt::AlignRight | Qt::AlignVCenter));
        qsTable_->setItem(r, 5, makeTextItem(QString::number(e.avgLogicalReads, 'f', 1), Qt::AlignRight | Qt::AlignVCenter));
        qsTable_->setItem(r, 6, makeTextItem(state, Qt::AlignCenter));
        qsTable_->setItem(r, 7, makeTextItem(summary));
    }
}

void SqlServerToolsDialog::populateLinkedServersTable(const QVector<SqlServerLinkedServerInfo> &servers) {
    linkedTable_->setRowCount(int(servers.size()));
    for (int r = 0; r < int(servers.size()); ++r) {
        const auto &s = servers.at(r);
        linkedTable_->setItem(r, 0, makeTextItem(QString::number(s.serverId), Qt::AlignRight | Qt::AlignVCenter));
        linkedTable_->setItem(r, 1, makeTextItem(s.name));
        linkedTable_->setItem(r, 2, makeTextItem(s.product));
        linkedTable_->setItem(r, 3, makeTextItem(s.provider));
        linkedTable_->setItem(r, 4, makeTextItem(s.dataSource));
        linkedTable_->setItem(r, 5, makeTextItem(s.isRpcOutEnabled ? trText(QStringLiteral("是")) : trText(QStringLiteral("否")), Qt::AlignCenter));
        linkedTable_->setItem(r, 6, makeTextItem(s.isDataAccessEnabled ? trText(QStringLiteral("是")) : trText(QStringLiteral("否")), Qt::AlignCenter));
    }
}

void SqlServerToolsDialog::populateExtendedPropsTable(const QVector<SqlServerExtendedProperty> &props) {
    propTable_->setRowCount(int(props.size()));
    for (int r = 0; r < int(props.size()); ++r) {
        const auto &p = props.at(r);
        propTable_->setItem(r, 0, makeTextItem(p.schemaName));
        propTable_->setItem(r, 1, makeTextItem(p.objectName));
        propTable_->setItem(r, 2, makeTextItem(p.columnName));
        propTable_->setItem(r, 3, makeTextItem(p.propertyName));
        propTable_->setItem(r, 4, makeTextItem(p.value));
    }
}

void SqlServerToolsDialog::populateDeadlockReport(const SqlServerDeadlockReport &report) {
    deadlockProcTable_->setRowCount(0);
    deadlockResTable_->setRowCount(0);

    if (!report.valid) {
        deadlockVictimLabel_->setText(report.error);
        deadlockVictimLabel_->setProperty("badgeKind", QStringLiteral("danger"));
        if (auto *st = deadlockVictimLabel_->style()) {
            st->unpolish(deadlockVictimLabel_);
            st->polish(deadlockVictimLabel_);
        }
        return;
    }

    const QString victimText = report.victimId.isEmpty()
                                   ? trText(QStringLiteral("解析成功（未标记牺牲者进程）"))
                                   : trText(QStringLiteral("牺牲者进程：%1")).arg(report.victimId);
    deadlockVictimLabel_->setText(victimText);
    deadlockVictimLabel_->setProperty("badgeKind", report.victimId.isEmpty() ? QStringLiteral("warning") : QStringLiteral("danger"));
    if (auto *st = deadlockVictimLabel_->style()) {
        st->unpolish(deadlockVictimLabel_);
        st->polish(deadlockVictimLabel_);
    }

    deadlockProcTable_->setRowCount(int(report.processes.size()));
    for (int r = 0; r < int(report.processes.size()); ++r) {
        const auto &p = report.processes.at(r);
        deadlockProcTable_->setItem(r, 0, makeTextItem(p.id));
        deadlockProcTable_->setItem(r, 1, makeTextItem(p.spid, Qt::AlignCenter));
        deadlockProcTable_->setItem(r, 2, makeTextItem(p.loginName));
        deadlockProcTable_->setItem(r, 3, makeTextItem(p.hostName));
        deadlockProcTable_->setItem(r, 4, makeTextItem(p.waitResource));
        deadlockProcTable_->setItem(r, 5, makeTextItem(p.isVictim ? trText(QStringLiteral("是")) : trText(QStringLiteral("否")), Qt::AlignCenter));
        deadlockProcTable_->setItem(r, 6, makeTextItem(p.inputBuf.simplified()));
    }

    deadlockResTable_->setRowCount(int(report.resources.size()));
    for (int r = 0; r < int(report.resources.size()); ++r) {
        const auto &res = report.resources.at(r);
        deadlockResTable_->setItem(r, 0, makeTextItem(res.kind));
        deadlockResTable_->setItem(r, 1, makeTextItem(res.objectName));
        deadlockResTable_->setItem(r, 2, makeTextItem(res.indexName));
        deadlockResTable_->setItem(r, 3, makeTextItem(res.mode, Qt::AlignCenter));
        deadlockResTable_->setItem(r, 4, makeTextItem(res.ownerIds));
        deadlockResTable_->setItem(r, 5, makeTextItem(res.waiterIds));
    }
}

void SqlServerToolsDialog::populateIndexFragTable(const QVector<SqlServerIndexFragEntry> &entries) {
    fragTable_->setRowCount(int(entries.size()));
    for (int r = 0; r < int(entries.size()); ++r) {
        const auto &e = entries.at(r);
        fragTable_->setItem(r, 0, makeTextItem(e.schemaName));
        fragTable_->setItem(r, 1, makeTextItem(e.tableName));
        fragTable_->setItem(r, 2, makeTextItem(e.indexName));
        fragTable_->setItem(r, 3, makeTextItem(e.indexType));
        fragTable_->setItem(r, 4, makeTextItem(QString::number(e.avgFragmentationPercent, 'f', 2), Qt::AlignRight | Qt::AlignVCenter));
        fragTable_->setItem(r, 5, makeTextItem(QString::number(e.pageCount), Qt::AlignRight | Qt::AlignVCenter));
        fragTable_->setItem(r, 6, makeTextItem(e.recommendedAction, Qt::AlignCenter));
    }
}

} // namespace quesail::ui
