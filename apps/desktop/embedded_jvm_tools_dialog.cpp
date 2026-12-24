// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "embedded_jvm_tools_dialog.hpp"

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

void setRowValues(QTableWidget *table,
                  int row,
                  const QStringList &values,
                  const QVector<Qt::Alignment> &aligns = {}) {
    for (int c = 0; c < int(values.size()); ++c) {
        const Qt::Alignment align = (c < int(aligns.size())) ? aligns.at(c) : (Qt::AlignLeft | Qt::AlignVCenter);
        table->setItem(row, c, makeTextItem(values.at(c), align));
    }
}

QString connectionSubtitle(const ConnectionProfile &profile) {
    const QString name = profile.name.trimmed().isEmpty()
                             ? EmbeddedJvmDbaEngineDisplayName(profile.driver)
                             : profile.name.trimmed();
    const QString user = profile.user.trimmed().isEmpty() ? QStringLiteral("sa") : profile.user.trimmed();
    const QString host = profile.host.trimmed().isEmpty() ? QStringLiteral("localhost") : profile.host.trimmed();
    const QString db = profile.database.trimmed().isEmpty() ? QStringLiteral("test") : profile.database.trimmed();
    if (profile.h2File) {
        return QStringLiteral("%1  ·  %2  ·  %3").arg(name, user, db);
    }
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

void selectComboByData(Select *combo, const QString &data) {
    if (!combo)
        return;
    const QString wanted = data.trimmed().toLower();
    for (int i = 0; i < combo->count(); ++i) {
        if (combo->itemData(i).toString().trimmed().toLower() == wanted) {
            combo->setCurrentIndex(i);
            return;
        }
    }
}

} // namespace

EmbeddedJvmToolsDialog::EmbeddedJvmToolsDialog(const ConnectionProfile &profile, QWidget *parent)
    : Dialog(parent), profile_(profile) {
    setAttribute(Qt::WA_DeleteOnClose, true);
    setObjectName(QStringLiteral("embeddedJvmToolsDialog"));
    setWindowTitle(trText(QStringLiteral("嵌入式 JVM SQL DBA 工具箱")));
    resize(1020, 700);
    setMinimumSize(860, 580);

    buildUi();
    populateActionCombos();
    applyTheme(this);
    bindThemeRefresh(this, [this] { refreshThemeStyles(); });
    refreshThemeStyles();
    setStatusMessage(trText(QStringLiteral("就绪")));
}

EmbeddedJvmToolsDialog::~EmbeddedJvmToolsDialog() {
    if (activeCancel_)
        activeCancel_->store(true);
}

void EmbeddedJvmToolsDialog::buildUi() {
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
    sidebar_->setObjectName(QStringLiteral("embeddedJvmSidebar"));
    sidebar_->setFixedWidth(188);
    sidebar_->addItems(QStringList{
        trText(QStringLiteral("存储引擎与压缩瘦身")),
        trText(QStringLiteral("会话、锁与事务诊断")),
        trText(QStringLiteral("在线备份与脚本导入导出")),
        trText(QStringLiteral("索引统计与诊断日志"))
    });
    topLayout->addWidget(sidebar_);

    pages_ = new QStackedWidget(topPane);
    pages_->setObjectName(QStringLiteral("embeddedJvmPages"));
    pages_->addWidget(buildStoragePage());
    pages_->addWidget(buildDiagnosticsPage());
    pages_->addWidget(buildBackupPage());
    pages_->addWidget(buildStatsAndLogsPage());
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

QFrame *EmbeddedJvmToolsDialog::makeCard(QWidget *parent) {
    auto *card = new QFrame(parent);
    styleCardPanel(card);
    cards_.append(card);
    return card;
}

QWidget *EmbeddedJvmToolsDialog::wrapInScrollPage(QWidget *content) {
    auto *scroll = new QScrollArea(pages_);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    scroll->setWidget(content);
    return scroll;
}

QTableWidget *EmbeddedJvmToolsDialog::makeStyledTable(const QStringList &headers,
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

QWidget *EmbeddedJvmToolsDialog::buildHeaderCard() {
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

    auto *title = new QLabel(trText(QStringLiteral("嵌入式 JVM SQL DBA 工具箱")), card);
    applyRelativeFont(title, 3, true);
    textCol->addWidget(title);

    auto *subtitle = new QLabel(connectionSubtitle(profile_), card);
    subtitle->setProperty("i18nSkip", true);
    subtitle->setProperty("muted", true);
    textCol->addWidget(subtitle);
    layout->addLayout(textCol, 1);

    engineBadge_ = makeBadgeLabel(EmbeddedJvmDbaEngineDisplayName(profile_.driver), QStringLiteral("default"), card);
    engineBadge_->setObjectName(QStringLiteral("embeddedJvmEngineBadge"));
    engineBadge_->setProperty("i18nSkip", true);
    layout->addWidget(engineBadge_);

    statusBadge_ = makeBadgeLabel(trText(QStringLiteral("就绪")), QStringLiteral("default"), card);
    statusBadge_->setObjectName(QStringLiteral("embeddedJvmStatusBadge"));
    layout->addWidget(statusBadge_);

    refreshStatusBtn_ = new PushButton(trText(QStringLiteral("刷新状态")), card);
    refreshStatusBtn_->setObjectName(QStringLiteral("embeddedJvmRefreshStatusBtn"));
    connect(refreshStatusBtn_, &PushButton::clicked, this, [this] { onRefreshStatus(); });
    layout->addWidget(refreshStatusBtn_);

    return card;
}

QWidget *EmbeddedJvmToolsDialog::buildStoragePage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(0, 0, 4, 0);
    pageLayout->setSpacing(12);

    auto *settingsCard = makeCard(container);
    auto *sLayout = makeCardLayout(settingsCard);
    auto *sHeader = new QHBoxLayout();
    sHeader->setSpacing(8);
    sHeader->addWidget(makeSectionTitle(trText(QStringLiteral("存储引擎参数")), settingsCard));
    sHeader->addStretch(1);
    sHeader->addWidget(new QLabel(trText(QStringLiteral("上限")), settingsCard));
    settingsLimitSpin_ = new NumberInput(settingsCard);
    settingsLimitSpin_->setRange(10, 500);
    settingsLimitSpin_->setValue(200);
    sHeader->addWidget(settingsLimitSpin_);
    auto *sPreviewBtn = new PushButton(trText(QStringLiteral("预览 SQL")), settingsCard);
    sPreviewBtn->setObjectName(QStringLiteral("embeddedJvmPreviewSettingsBtn"));
    connect(sPreviewBtn, &PushButton::clicked, this, [this] { previewSettingsSql(); });
    settingsLoadBtn_ = new PushButton(trText(QStringLiteral("刷新参数")), settingsCard);
    settingsLoadBtn_->setObjectName(QStringLiteral("embeddedJvmLoadSettingsBtn"));
    connect(settingsLoadBtn_, &PushButton::clicked, this, [this] { onLoadSettings(); });
    sHeader->addWidget(sPreviewBtn);
    sHeader->addWidget(settingsLoadBtn_);
    sLayout->addLayout(sHeader);

    settingsTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("参数名")), trText(QStringLiteral("当前值"))},
        QVector<int>{280, 380},
        QStringLiteral("embeddedJvmSettingsTable"),
        settingsCard);
    settingsTable_->setMinimumHeight(180);
    sLayout->addWidget(settingsTable_);
    pageLayout->addWidget(settingsCard);

    auto *compactCard = makeCard(container);
    auto *cLayout = makeCardLayout(compactCard, trText(QStringLiteral("压缩瘦身与检查点")));
    auto *cForm = new QFormLayout();
    cForm->setSpacing(10);

    compactActionSelect_ = new Select(compactCard);
    compactActionSelect_->setObjectName(QStringLiteral("embeddedJvmCompactActionSelect"));
    cForm->addRow(trText(QStringLiteral("维护操作")), compactActionSelect_);

    compactSchemaInput_ = new TextInput(compactCard);
    compactSchemaInput_->setObjectName(QStringLiteral("embeddedJvmCompactSchemaInput"));
    compactSchemaInput_->setPlaceholderText(QStringLiteral("APP"));
    compactSchemaInput_->setText(QStringLiteral("APP"));
    cForm->addRow(trText(QStringLiteral("Schema (Derby)")), compactSchemaInput_);

    compactTableInput_ = new TextInput(compactCard);
    compactTableInput_->setObjectName(QStringLiteral("embeddedJvmCompactTableInput"));
    compactTableInput_->setPlaceholderText(trText(QStringLiteral("目标表名")));
    cForm->addRow(trText(QStringLiteral("表名 (Derby)")), compactTableInput_);

    compactPurgeCheck_ = new CheckBox(trText(QStringLiteral("释放未使用空间 (purge)")), compactCard);
    compactPurgeCheck_->setObjectName(QStringLiteral("embeddedJvmCompactPurgeCheck"));
    compactPurgeCheck_->setChecked(true);
    cForm->addRow(QString{}, compactPurgeCheck_);
    cLayout->addLayout(cForm);

    auto *cHint = new QLabel(
        trText(QStringLiteral("提示：H2 的 SHUTDOWN COMPACT/DEFRAG 会关闭当前数据库，建议先做好在线备份")),
        compactCard);
    cHint->setWordWrap(true);
    cHint->setProperty("muted", true);
    cLayout->addWidget(cHint);

    auto *cBtns = new QHBoxLayout();
    cBtns->addStretch(1);
    auto *cPreviewBtn = new PushButton(trText(QStringLiteral("预览 SQL")), compactCard);
    cPreviewBtn->setObjectName(QStringLiteral("embeddedJvmPreviewCompactBtn"));
    connect(cPreviewBtn, &PushButton::clicked, this, [this] { previewCompactSql(); });
    compactExecBtn_ = new PushButton(trText(QStringLiteral("执行维护")), compactCard);
    compactExecBtn_->setObjectName(QStringLiteral("embeddedJvmExecCompactBtn"));
    compactExecBtn_->setProperty("primary", true);
    connect(compactExecBtn_, &PushButton::clicked, this, [this] { onExecuteCompact(); });
    cBtns->addWidget(cPreviewBtn);
    cBtns->addWidget(compactExecBtn_);
    cLayout->addLayout(cBtns);

    pageLayout->addWidget(compactCard);
    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *EmbeddedJvmToolsDialog::buildDiagnosticsPage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(0, 0, 4, 0);
    pageLayout->setSpacing(12);

    auto *ctrlCard = makeCard(container);
    auto *ctrlRow = new QHBoxLayout(ctrlCard);
    ctrlRow->setContentsMargins(16, 10, 16, 10);
    ctrlRow->setSpacing(10);
    ctrlRow->addWidget(new QLabel(trText(QStringLiteral("查询行数上限")), ctrlCard));
    diagLimitSpin_ = new NumberInput(ctrlCard);
    diagLimitSpin_->setRange(10, 500);
    diagLimitSpin_->setValue(200);
    ctrlRow->addWidget(diagLimitSpin_);
    ctrlRow->addStretch(1);
    pageLayout->addWidget(ctrlCard);

    // Sessions card
    auto *sessCard = makeCard(container);
    auto *sessLayout = makeCardLayout(sessCard);
    auto *sessHeader = new QHBoxLayout();
    sessHeader->addWidget(makeSectionTitle(trText(QStringLiteral("活动会话")), sessCard));
    sessHeader->addStretch(1);
    auto *sessPreviewBtn = new PushButton(trText(QStringLiteral("预览 SQL")), sessCard);
    sessPreviewBtn->setObjectName(QStringLiteral("embeddedJvmPreviewSessionsBtn"));
    connect(sessPreviewBtn, &PushButton::clicked, this, [this] { previewSessionsSql(); });
    sessionsLoadBtn_ = new PushButton(trText(QStringLiteral("刷新会话")), sessCard);
    sessionsLoadBtn_->setObjectName(QStringLiteral("embeddedJvmLoadSessionsBtn"));
    sessionsLoadBtn_->setProperty("primary", true);
    connect(sessionsLoadBtn_, &PushButton::clicked, this, [this] { onLoadSessions(); });
    sessHeader->addWidget(sessPreviewBtn);
    sessHeader->addWidget(sessionsLoadBtn_);
    sessLayout->addLayout(sessHeader);

    sessionsTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("会话 ID")), trText(QStringLiteral("用户")),
                    trText(QStringLiteral("启动时间")), trText(QStringLiteral("状态")),
                    trText(QStringLiteral("客户端/隔离级别")), trText(QStringLiteral("当前 SQL"))},
        QVector<int>{88, 92, 148, 92, 130, 260},
        QStringLiteral("embeddedJvmSessionsTable"),
        sessCard);
    sessionsTable_->setMinimumHeight(140);
    sessLayout->addWidget(sessionsTable_);
    pageLayout->addWidget(sessCard);

    // Locks card
    auto *lockCard = makeCard(container);
    auto *lockLayout = makeCardLayout(lockCard);
    auto *lockHeader = new QHBoxLayout();
    lockHeader->addWidget(makeSectionTitle(trText(QStringLiteral("锁信息与等待")), lockCard));
    lockHeader->addStretch(1);
    auto *lockPreviewBtn = new PushButton(trText(QStringLiteral("预览 SQL")), lockCard);
    lockPreviewBtn->setObjectName(QStringLiteral("embeddedJvmPreviewLocksBtn"));
    connect(lockPreviewBtn, &PushButton::clicked, this, [this] { previewLocksSql(); });
    locksLoadBtn_ = new PushButton(trText(QStringLiteral("刷新锁信息")), lockCard);
    locksLoadBtn_->setObjectName(QStringLiteral("embeddedJvmLoadLocksBtn"));
    connect(locksLoadBtn_, &PushButton::clicked, this, [this] { onLoadLocks(); });
    lockHeader->addWidget(lockPreviewBtn);
    lockHeader->addWidget(locksLoadBtn_);
    lockLayout->addLayout(lockHeader);

    locksTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("会话/事务")), trText(QStringLiteral("对象/表")),
                    trText(QStringLiteral("锁类型")), trText(QStringLiteral("锁模式")),
                    trText(QStringLiteral("状态")), trText(QStringLiteral("事务 ID"))},
        QVector<int>{100, 160, 110, 110, 96, 120},
        QStringLiteral("embeddedJvmLocksTable"),
        lockCard);
    locksTable_->setMinimumHeight(130);
    lockLayout->addWidget(locksTable_);
    pageLayout->addWidget(lockCard);

    // Transactions card
    auto *txCard = makeCard(container);
    auto *txLayout = makeCardLayout(txCard);
    auto *txHeader = new QHBoxLayout();
    txHeader->addWidget(makeSectionTitle(trText(QStringLiteral("事务诊断")), txCard));
    txHeader->addStretch(1);
    auto *txPreviewBtn = new PushButton(trText(QStringLiteral("预览 SQL")), txCard);
    txPreviewBtn->setObjectName(QStringLiteral("embeddedJvmPreviewTxBtn"));
    connect(txPreviewBtn, &PushButton::clicked, this, [this] { previewTransactionsSql(); });
    txLoadBtn_ = new PushButton(trText(QStringLiteral("刷新事务")), txCard);
    txLoadBtn_->setObjectName(QStringLiteral("embeddedJvmLoadTxBtn"));
    connect(txLoadBtn_, &PushButton::clicked, this, [this] { onLoadTransactions(); });
    txHeader->addWidget(txPreviewBtn);
    txHeader->addWidget(txLoadBtn_);
    txLayout->addLayout(txHeader);

    txTable_ = makeStyledTable(
        QStringList{QStringLiteral("XID"), trText(QStringLiteral("全局 XID")),
                    trText(QStringLiteral("用户")), trText(QStringLiteral("类型")),
                    trText(QStringLiteral("状态")), trText(QStringLiteral("起始时间")),
                    trText(QStringLiteral("关联 SQL"))},
        QVector<int>{86, 110, 86, 90, 90, 140, 220},
        QStringLiteral("embeddedJvmTxTable"),
        txCard);
    txTable_->setMinimumHeight(130);
    txLayout->addWidget(txTable_);
    pageLayout->addWidget(txCard);
    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *EmbeddedJvmToolsDialog::buildBackupPage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(0, 0, 4, 0);
    pageLayout->setSpacing(12);

    // Online backup card
    auto *backupCard = makeCard(container);
    auto *bLayout = makeCardLayout(backupCard, trText(QStringLiteral("在线备份")));
    auto *bForm = new QFormLayout();
    bForm->setSpacing(10);
    backupPathInput_ = new TextInput(backupCard);
    backupPathInput_->setObjectName(QStringLiteral("embeddedJvmBackupPathInput"));
    backupPathInput_->setPlaceholderText(QStringLiteral("/path/to/backup.zip"));
    bForm->addRow(trText(QStringLiteral("目标路径")), backupPathInput_);
    backupBlockingCheck_ = new CheckBox(trText(QStringLiteral("阻塞模式 (HSQLDB BLOCKING)")), backupCard);
    backupBlockingCheck_->setObjectName(QStringLiteral("embeddedJvmBackupBlockingCheck"));
    backupBlockingCheck_->setChecked(true);
    bForm->addRow(QString{}, backupBlockingCheck_);
    bLayout->addLayout(bForm);
    auto *bBtns = new QHBoxLayout();
    bBtns->addStretch(1);
    auto *bPreviewBtn = new PushButton(trText(QStringLiteral("预览 SQL")), backupCard);
    bPreviewBtn->setObjectName(QStringLiteral("embeddedJvmPreviewBackupBtn"));
    connect(bPreviewBtn, &PushButton::clicked, this, [this] { previewBackupSql(); });
    backupExecBtn_ = new PushButton(trText(QStringLiteral("执行备份")), backupCard);
    backupExecBtn_->setObjectName(QStringLiteral("embeddedJvmExecBackupBtn"));
    backupExecBtn_->setProperty("primary", true);
    connect(backupExecBtn_, &PushButton::clicked, this, [this] { onExecuteBackup(); });
    bBtns->addWidget(bPreviewBtn);
    bBtns->addWidget(backupExecBtn_);
    bLayout->addLayout(bBtns);
    pageLayout->addWidget(backupCard);

    // Script export card
    auto *exportCard = makeCard(container);
    auto *eLayout = makeCardLayout(exportCard, trText(QStringLiteral("脚本或表数据导出")));
    auto *eForm = new QFormLayout();
    eForm->setSpacing(10);
    exportPathInput_ = new TextInput(exportCard);
    exportPathInput_->setObjectName(QStringLiteral("embeddedJvmExportPathInput"));
    exportPathInput_->setPlaceholderText(QStringLiteral("/path/to/export.sql"));
    eForm->addRow(trText(QStringLiteral("输出路径")), exportPathInput_);
    exportSchemaInput_ = new TextInput(exportCard);
    exportSchemaInput_->setObjectName(QStringLiteral("embeddedJvmExportSchemaInput"));
    exportSchemaInput_->setText(QStringLiteral("APP"));
    eForm->addRow(trText(QStringLiteral("Schema (Derby)")), exportSchemaInput_);
    exportTableInput_ = new TextInput(exportCard);
    exportTableInput_->setObjectName(QStringLiteral("embeddedJvmExportTableInput"));
    exportTableInput_->setPlaceholderText(trText(QStringLiteral("Derby 导出表名")));
    eForm->addRow(trText(QStringLiteral("表名 (Derby)")), exportTableInput_);
    auto *eFlags = new QHBoxLayout();
    exportDataCheck_ = new CheckBox(trText(QStringLiteral("包含数据 (H2)")), exportCard);
    exportDataCheck_->setChecked(true);
    exportGzipCheck_ = new CheckBox(trText(QStringLiteral("GZIP 压缩 (H2)")), exportCard);
    eFlags->addWidget(exportDataCheck_);
    eFlags->addWidget(exportGzipCheck_);
    eFlags->addStretch(1);
    eForm->addRow(QString{}, eFlags);
    eLayout->addLayout(eForm);
    auto *eBtns = new QHBoxLayout();
    eBtns->addStretch(1);
    auto *ePreviewBtn = new PushButton(trText(QStringLiteral("预览 SQL")), exportCard);
    ePreviewBtn->setObjectName(QStringLiteral("embeddedJvmPreviewExportBtn"));
    connect(ePreviewBtn, &PushButton::clicked, this, [this] { previewExportScriptSql(); });
    exportExecBtn_ = new PushButton(trText(QStringLiteral("执行导出")), exportCard);
    exportExecBtn_->setObjectName(QStringLiteral("embeddedJvmExecExportBtn"));
    connect(exportExecBtn_, &PushButton::clicked, this, [this] { onExecuteExportScript(); });
    eBtns->addWidget(ePreviewBtn);
    eBtns->addWidget(exportExecBtn_);
    eLayout->addLayout(eBtns);
    pageLayout->addWidget(exportCard);

    // Script import card
    auto *importCard = makeCard(container);
    auto *iLayout = makeCardLayout(importCard, trText(QStringLiteral("脚本导入执行")));
    auto *iForm = new QFormLayout();
    iForm->setSpacing(10);
    importPathInput_ = new TextInput(importCard);
    importPathInput_->setObjectName(QStringLiteral("embeddedJvmImportPathInput"));
    importPathInput_->setPlaceholderText(QStringLiteral("/path/to/init.sql"));
    iForm->addRow(trText(QStringLiteral("脚本路径")), importPathInput_);
    importGzipCheck_ = new CheckBox(trText(QStringLiteral("GZIP 压缩脚本 (H2)")), importCard);
    iForm->addRow(QString{}, importGzipCheck_);
    iLayout->addLayout(iForm);
    auto *iBtns = new QHBoxLayout();
    iBtns->addStretch(1);
    auto *iPreviewBtn = new PushButton(trText(QStringLiteral("预览 SQL")), importCard);
    iPreviewBtn->setObjectName(QStringLiteral("embeddedJvmPreviewImportBtn"));
    connect(iPreviewBtn, &PushButton::clicked, this, [this] { previewRunScriptSql(); });
    importExecBtn_ = new PushButton(trText(QStringLiteral("执行导入")), importCard);
    importExecBtn_->setObjectName(QStringLiteral("embeddedJvmExecImportBtn"));
    connect(importExecBtn_, &PushButton::clicked, this, [this] { onExecuteRunScript(); });
    iBtns->addWidget(iPreviewBtn);
    iBtns->addWidget(importExecBtn_);
    iLayout->addLayout(iBtns);
    pageLayout->addWidget(importCard);
    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *EmbeddedJvmToolsDialog::buildStatsAndLogsPage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(0, 0, 4, 0);
    pageLayout->setSpacing(12);

    // Index statistics card
    auto *statsCard = makeCard(container);
    auto *stLayout = makeCardLayout(statsCard, trText(QStringLiteral("索引与表统计信息更新")));
    auto *stForm = new QFormLayout();
    stForm->setSpacing(10);
    analyzeSchemaInput_ = new TextInput(statsCard);
    analyzeSchemaInput_->setObjectName(QStringLiteral("embeddedJvmAnalyzeSchemaInput"));
    analyzeSchemaInput_->setText(QStringLiteral("APP"));
    stForm->addRow(trText(QStringLiteral("Schema (Derby)")), analyzeSchemaInput_);
    analyzeTableInput_ = new TextInput(statsCard);
    analyzeTableInput_->setObjectName(QStringLiteral("embeddedJvmAnalyzeTableInput"));
    analyzeTableInput_->setPlaceholderText(trText(QStringLiteral("目标表名")));
    stForm->addRow(trText(QStringLiteral("表名 (Derby)")), analyzeTableInput_);
    analyzeSampleSpin_ = new NumberInput(statsCard);
    analyzeSampleSpin_->setObjectName(QStringLiteral("embeddedJvmAnalyzeSampleSpin"));
    analyzeSampleSpin_->setRange(0, 10000000);
    analyzeSampleSpin_->setValue(0);
    stForm->addRow(trText(QStringLiteral("采样行数 (H2, 0 默认)")), analyzeSampleSpin_);
    stLayout->addLayout(stForm);
    auto *stBtns = new QHBoxLayout();
    stBtns->addStretch(1);
    auto *stPreviewBtn = new PushButton(trText(QStringLiteral("预览 SQL")), statsCard);
    stPreviewBtn->setObjectName(QStringLiteral("embeddedJvmPreviewAnalyzeBtn"));
    connect(stPreviewBtn, &PushButton::clicked, this, [this] { previewAnalyzeSql(); });
    analyzeExecBtn_ = new PushButton(trText(QStringLiteral("执行统计")), statsCard);
    analyzeExecBtn_->setObjectName(QStringLiteral("embeddedJvmExecAnalyzeBtn"));
    analyzeExecBtn_->setProperty("primary", true);
    connect(analyzeExecBtn_, &PushButton::clicked, this, [this] { onExecuteAnalyze(); });
    stBtns->addWidget(stPreviewBtn);
    stBtns->addWidget(analyzeExecBtn_);
    stLayout->addLayout(stBtns);
    pageLayout->addWidget(statsCard);

    // Trace level card
    auto *traceCard = makeCard(container);
    auto *trLayout = makeCardLayout(traceCard, trText(QStringLiteral("跟踪与诊断日志级别")));
    auto *trForm = new QFormLayout();
    trForm->setSpacing(10);
    traceTargetSelect_ = new Select(traceCard);
    traceTargetSelect_->setObjectName(QStringLiteral("embeddedJvmTraceTargetSelect"));
    trForm->addRow(trText(QStringLiteral("日志目标/属性")), traceTargetSelect_);
    traceLevelSpin_ = new NumberInput(traceCard);
    traceLevelSpin_->setObjectName(QStringLiteral("embeddedJvmTraceLevelSpin"));
    traceLevelSpin_->setRange(0, 4);
    traceLevelSpin_->setValue(1);
    trForm->addRow(trText(QStringLiteral("日志级别")), traceLevelSpin_);
    trLayout->addLayout(trForm);
    auto *trBtns = new QHBoxLayout();
    trBtns->addStretch(1);
    auto *trPreviewBtn = new PushButton(trText(QStringLiteral("预览 SQL")), traceCard);
    trPreviewBtn->setObjectName(QStringLiteral("embeddedJvmPreviewTraceBtn"));
    connect(trPreviewBtn, &PushButton::clicked, this, [this] { previewTraceLevelSql(); });
    traceApplyBtn_ = new PushButton(trText(QStringLiteral("应用级别")), traceCard);
    traceApplyBtn_->setObjectName(QStringLiteral("embeddedJvmApplyTraceBtn"));
    connect(traceApplyBtn_, &PushButton::clicked, this, [this] { onApplyTraceLevel(); });
    trBtns->addWidget(trPreviewBtn);
    trBtns->addWidget(traceApplyBtn_);
    trLayout->addLayout(trBtns);
    pageLayout->addWidget(traceCard);

    // Redacted JDBC CLI template card
    auto *cliCard = makeCard(container);
    auto *cliLayout = makeCardLayout(cliCard, trText(QStringLiteral("JDBC 命令行模板（已脱敏）")));
    auto *cliForm = new QFormLayout();
    cliForm->setSpacing(10);
    cliScriptInput_ = new TextInput(cliCard);
    cliScriptInput_->setObjectName(QStringLiteral("embeddedJvmCliScriptInput"));
    cliScriptInput_->setPlaceholderText(QStringLiteral("/path/to/script.sql"));
    cliForm->addRow(trText(QStringLiteral("可选脚本路径")), cliScriptInput_);
    cliLayout->addLayout(cliForm);
    auto *cliHint = new QLabel(
        trText(QStringLiteral("生成的命令行始终以 <PASSWORD> 占位符脱敏，不会包含连接密码")),
        cliCard);
    cliHint->setWordWrap(true);
    cliHint->setProperty("muted", true);
    cliLayout->addWidget(cliHint);
    auto *cliBtns = new QHBoxLayout();
    cliBtns->addStretch(1);
    cliPreviewBtn_ = new PushButton(trText(QStringLiteral("生成 CLI 模板")), cliCard);
    cliPreviewBtn_->setObjectName(QStringLiteral("embeddedJvmPreviewCliBtn"));
    connect(cliPreviewBtn_, &PushButton::clicked, this, [this] { previewCliTemplate(); });
    cliBtns->addWidget(cliPreviewBtn_);
    cliLayout->addLayout(cliBtns);
    pageLayout->addWidget(cliCard);
    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *EmbeddedJvmToolsDialog::buildConsoleCard() {
    auto *card = makeCard(this);
    auto *layout = new QVBoxLayout(card);
    layout->setContentsMargins(12, 10, 12, 10);
    layout->setSpacing(6);

    auto *header = new QHBoxLayout();
    header->addWidget(makeSectionTitle(trText(QStringLiteral("执行日志与 SQL 预览")), card, 0));
    header->addStretch(1);
    auto *copyBtn = new PushButton(trText(QStringLiteral("复制")), card);
    connect(copyBtn, &PushButton::clicked, this, [this] {
        if (consoleOutput_ && QApplication::clipboard()) {
            QApplication::clipboard()->setText(consoleOutput_->toPlainText());
            setStatusMessage(trText(QStringLiteral("已复制控制台内容")));
        }
    });
    auto *clearBtn = new PushButton(trText(QStringLiteral("清空")), card);
    connect(clearBtn, &PushButton::clicked, this, [this] {
        if (consoleOutput_)
            consoleOutput_->clear();
    });
    header->addWidget(copyBtn);
    header->addWidget(clearBtn);
    layout->addLayout(header);

    consoleOutput_ = new MultiLineInput(card);
    consoleOutput_->setObjectName(QStringLiteral("embeddedJvmConsole"));
    consoleOutput_->setReadOnly(true);
    consoleOutput_->setProperty("i18nSkip", true);
    consoleOutput_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    layout->addWidget(consoleOutput_, 1);
    return card;
}

QWidget *EmbeddedJvmToolsDialog::buildFooterBar() {
    auto *bar = new QWidget(this);
    auto *layout = new QHBoxLayout(bar);
    layout->setContentsMargins(2, 0, 2, 0);
    layout->setSpacing(8);

    footerStatus_ = new SingleLineStatusLabel(bar);
    footerStatus_->setObjectName(QStringLiteral("embeddedJvmStatusLabel"));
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

void EmbeddedJvmToolsDialog::populateActionCombos() {
    if (compactActionSelect_) {
        compactActionSelect_->clear();
        if (isH2Family(profile_.driver)) {
            compactActionSelect_->addItem(trText(QStringLiteral("关闭并压缩 (SHUTDOWN COMPACT)")),
                                          QStringLiteral("shutdown_compact"));
            compactActionSelect_->addItem(trText(QStringLiteral("关闭并整理碎片 (SHUTDOWN DEFRAG)")),
                                          QStringLiteral("shutdown_defrag"));
            compactActionSelect_->addItem(trText(QStringLiteral("同步检查点 (CHECKPOINT SYNC)")),
                                          QStringLiteral("checkpoint_sync"));
            compactActionSelect_->addItem(trText(QStringLiteral("检查点 (CHECKPOINT)")),
                                          QStringLiteral("checkpoint"));
        } else if (profile_.driver == DatabaseKind::HsqlDb) {
            compactActionSelect_->addItem(trText(QStringLiteral("检查点整理碎片 (CHECKPOINT DEFRAG)")),
                                          QStringLiteral("checkpoint_defrag"));
            compactActionSelect_->addItem(trText(QStringLiteral("检查点 (CHECKPOINT)")),
                                          QStringLiteral("checkpoint"));
            compactActionSelect_->addItem(trText(QStringLiteral("关闭并压缩 (SHUTDOWN COMPACT)")),
                                          QStringLiteral("shutdown_compact"));
        } else if (profile_.driver == DatabaseKind::Derby) {
            compactActionSelect_->addItem(trText(QStringLiteral("离线压缩表 (SYSCS_COMPRESS_TABLE)")),
                                          QStringLiteral("compress_table"));
            compactActionSelect_->addItem(trText(QStringLiteral("原地压缩表 (SYSCS_INPLACE_COMPRESS_TABLE)")),
                                          QStringLiteral("inplace_compress"));
            compactActionSelect_->addItem(trText(QStringLiteral("检查点 (SYSCS_CHECKPOINT_DATABASE)")),
                                          QStringLiteral("checkpoint"));
        }
    }
    if (traceTargetSelect_) {
        traceTargetSelect_->clear();
        if (isH2Family(profile_.driver)) {
            traceTargetSelect_->addItem(trText(QStringLiteral("文件跟踪 (TRACE_LEVEL_FILE, 0-4)")),
                                        QStringLiteral("file"));
            traceTargetSelect_->addItem(trText(QStringLiteral("标准输出 (TRACE_LEVEL_SYSTEM_OUT, 0-4)")),
                                        QStringLiteral("system_out"));
            if (traceLevelSpin_)
                traceLevelSpin_->setRange(0, 4);
        } else if (profile_.driver == DatabaseKind::HsqlDb) {
            traceTargetSelect_->addItem(trText(QStringLiteral("事件日志 (EVENT LOG LEVEL, 0-4)")),
                                        QStringLiteral("event"));
            traceTargetSelect_->addItem(trText(QStringLiteral("SQL 日志 (EVENT LOG SQL LEVEL, 0-3)")),
                                        QStringLiteral("sql"));
            if (traceLevelSpin_)
                traceLevelSpin_->setRange(0, 4);
        } else if (profile_.driver == DatabaseKind::Derby) {
            traceTargetSelect_->addItem(trText(QStringLiteral("记录 SQL (derby.language.logStatementText)")),
                                        QStringLiteral("log_statement"));
            traceTargetSelect_->addItem(trText(QStringLiteral("死锁跟踪 (derby.locks.deadlockTrace)")),
                                        QStringLiteral("deadlock_trace"));
            traceTargetSelect_->addItem(trText(QStringLiteral("追加日志 (derby.infolog.append)")),
                                        QStringLiteral("infolog_append"));
            if (traceLevelSpin_) {
                traceLevelSpin_->setRange(0, 1);
                traceLevelSpin_->setValue(1);
            }
        }
    }
}

void EmbeddedJvmToolsDialog::refreshThemeStyles() {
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

void EmbeddedJvmToolsDialog::switchToPage(int index) {
    if (!sidebar_ || !pages_)
        return;
    if (index >= 0 && index < pages_->count()) {
        sidebar_->setCurrentRow(index);
        pages_->setCurrentIndex(index);
    }
}

int EmbeddedJvmToolsDialog::currentPageIndex() const {
    return pages_ ? pages_->currentIndex() : -1;
}

QString EmbeddedJvmToolsDialog::consoleText() const {
    return consoleOutput_ ? consoleOutput_->toPlainText() : QString{};
}

void EmbeddedJvmToolsDialog::setCompactFormValues(const QString &action,
                                                  const QString &schema,
                                                  const QString &table,
                                                  bool purge) {
    selectComboByData(compactActionSelect_, action);
    if (compactSchemaInput_)
        compactSchemaInput_->setText(schema);
    if (compactTableInput_)
        compactTableInput_->setText(table);
    if (compactPurgeCheck_)
        compactPurgeCheck_->setChecked(purge);
}

void EmbeddedJvmToolsDialog::setBackupPath(const QString &path, bool blocking) {
    if (backupPathInput_)
        backupPathInput_->setText(path);
    if (backupBlockingCheck_)
        backupBlockingCheck_->setChecked(blocking);
}

void EmbeddedJvmToolsDialog::setExportFormValues(const QString &path,
                                                 bool includeData,
                                                 bool gzip,
                                                 const QString &schema,
                                                 const QString &table) {
    if (exportPathInput_)
        exportPathInput_->setText(path);
    if (exportDataCheck_)
        exportDataCheck_->setChecked(includeData);
    if (exportGzipCheck_)
        exportGzipCheck_->setChecked(gzip);
    if (exportSchemaInput_)
        exportSchemaInput_->setText(schema);
    if (exportTableInput_)
        exportTableInput_->setText(table);
}

void EmbeddedJvmToolsDialog::setImportPath(const QString &path, bool gzip) {
    if (importPathInput_)
        importPathInput_->setText(path);
    if (importGzipCheck_)
        importGzipCheck_->setChecked(gzip);
}

void EmbeddedJvmToolsDialog::setAnalyzeFormValues(const QString &schema, const QString &table, int sampleSize) {
    if (analyzeSchemaInput_)
        analyzeSchemaInput_->setText(schema);
    if (analyzeTableInput_)
        analyzeTableInput_->setText(table);
    if (analyzeSampleSpin_)
        analyzeSampleSpin_->setValue(sampleSize);
}

void EmbeddedJvmToolsDialog::setTraceFormValues(const QString &target, int level) {
    selectComboByData(traceTargetSelect_, target);
    if (traceLevelSpin_)
        traceLevelSpin_->setValue(level);
}

void EmbeddedJvmToolsDialog::setCliScriptPath(const QString &path) {
    if (cliScriptInput_)
        cliScriptInput_->setText(path);
}

void EmbeddedJvmToolsDialog::appendConsole(const QString &text) {
    if (!consoleOutput_)
        return;
    if (!consoleOutput_->toPlainText().isEmpty())
        consoleOutput_->appendPlainText(QString{});
    consoleOutput_->appendPlainText(text);
}

void EmbeddedJvmToolsDialog::setStatusMessage(const QString &text, const QString &tone) {
    if (footerStatus_) {
        footerStatus_->setText(text);
        setStatusLabelTone(footerStatus_, tone);
    }
}

void EmbeddedJvmToolsDialog::setHeaderBadge(const QString &text, const QString &kind) {
    if (!statusBadge_)
        return;
    statusBadge_->setText(text);
    statusBadge_->setProperty("badgeKind", kind);
    if (auto *st = statusBadge_->style()) {
        st->unpolish(statusBadge_);
        st->polish(statusBadge_);
    }
}

void EmbeddedJvmToolsDialog::setBusy(bool busy, const QString &message) {
    busy_ = busy;
    if (cancelBtn_)
        cancelBtn_->setEnabled(busy);
    PushButton *const actionButtons[] = {
        refreshStatusBtn_, settingsLoadBtn_, compactExecBtn_,
        sessionsLoadBtn_, locksLoadBtn_, txLoadBtn_,
        backupExecBtn_, exportExecBtn_, importExecBtn_,
        analyzeExecBtn_, traceApplyBtn_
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

void EmbeddedJvmToolsDialog::cancelActiveTask() {
    if (activeCancel_) {
        activeCancel_->store(true);
        setStatusMessage(trText(QStringLiteral("正在取消任务")), QStringLiteral("warning"));
    }
}

void EmbeddedJvmToolsDialog::startWorker(
    const QString &taskLabel,
    std::function<void(const Cancellation &, QPointer<EmbeddedJvmToolsDialog>)> task) {
    if (busy_) {
        setStatusMessage(trText(QStringLiteral("已有后台任务正在运行")), QStringLiteral("warning"));
        return;
    }
    activeCancel_ = cancellation();
    const Cancellation cancel = activeCancel_;
    QPointer<EmbeddedJvmToolsDialog> self(this);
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

void EmbeddedJvmToolsDialog::finishWorkerWithError(const QString &error) {
    appendConsole(error);
    setHeaderBadge(trText(QStringLiteral("失败")), QStringLiteral("danger"));
    setStatusMessage(error, QStringLiteral("danger"));
    setBusy(false);
}

void EmbeddedJvmToolsDialog::runSqlAction(const QString &taskLabel,
                                          const QString &sql,
                                          const QString &okBadge) {
    appendConsole(sql);
    const ConnectionProfile prof = profile_;
    startWorker(taskLabel, [prof, sql, okBadge](const Cancellation &cancel, QPointer<EmbeddedJvmToolsDialog> self) {
        const QueryResult res = EmbeddedJvmDbaExecuteSql(prof, sql, cancel);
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

void EmbeddedJvmToolsDialog::runFetchSql(const QString &taskLabel,
                                         const QString &sqlComment,
                                         const QString &sql,
                                         int maxRows,
                                         std::function<void(const QueryResult &)> onSuccess) {
    appendConsole(QStringLiteral("-- %1\n%2").arg(sqlComment, sql));
    const ConnectionProfile prof = profile_;
    const int boundedRows = std::max(1, std::min(maxRows, 500));
    const QueryLimits limits{boundedRows, 4 * 1024 * 1024, 32768};
    startWorker(taskLabel, [prof, sql, limits, onSuccess = std::move(onSuccess)](
                               const Cancellation &cancel, QPointer<EmbeddedJvmToolsDialog> self) mutable {
        const QueryResult res = EmbeddedJvmDbaExecuteSql(prof, sql, cancel, limits);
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

void EmbeddedJvmToolsDialog::previewSqlText(const QString &comment,
                                            const QString &sql,
                                            const QString &statusMsg) {
    appendConsole(QStringLiteral("-- %1\n%2").arg(comment, sql));
    setStatusMessage(statusMsg);
}

void EmbeddedJvmToolsDialog::previewSettingsSql() {
    try {
        previewSqlText(QStringLiteral("Engine Settings"),
                       EmbeddedJvmDbaBuildSettingsSql(profile_.driver, settingsLimitSpin_->value()),
                       trText(QStringLiteral("已生成引擎参数查询 SQL 预览")));
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void EmbeddedJvmToolsDialog::previewCompactSql() {
    try {
        const QString action = compactActionSelect_->currentData().toString();
        const QString sql = EmbeddedJvmDbaBuildCompactSql(
            profile_.driver,
            action,
            compactSchemaInput_->text(),
            compactTableInput_->text(),
            compactPurgeCheck_->isChecked());
        previewSqlText(QStringLiteral("Storage Compaction"), sql,
                       trText(QStringLiteral("已生成压缩维护 SQL 预览")));
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void EmbeddedJvmToolsDialog::previewSessionsSql() {
    try {
        previewSqlText(QStringLiteral("Sessions"),
                       EmbeddedJvmDbaBuildSessionsSql(profile_.driver, diagLimitSpin_->value()),
                       trText(QStringLiteral("已生成活动会话查询 SQL 预览")));
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void EmbeddedJvmToolsDialog::previewLocksSql() {
    try {
        previewSqlText(QStringLiteral("Locks"),
                       EmbeddedJvmDbaBuildLocksSql(profile_.driver, diagLimitSpin_->value()),
                       trText(QStringLiteral("已生成锁信息查询 SQL 预览")));
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void EmbeddedJvmToolsDialog::previewTransactionsSql() {
    try {
        previewSqlText(QStringLiteral("Transactions"),
                       EmbeddedJvmDbaBuildTransactionsSql(profile_.driver, diagLimitSpin_->value()),
                       trText(QStringLiteral("已生成事务诊断查询 SQL 预览")));
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void EmbeddedJvmToolsDialog::previewBackupSql() {
    try {
        const QString sql = EmbeddedJvmDbaBuildBackupSql(
            profile_.driver, backupPathInput_->text(), backupBlockingCheck_->isChecked());
        previewSqlText(QStringLiteral("Online Backup"), sql,
                       trText(QStringLiteral("已生成在线备份 SQL 预览")));
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void EmbeddedJvmToolsDialog::previewExportScriptSql() {
    try {
        const QString sql = EmbeddedJvmDbaBuildExportScriptSql(
            profile_.driver,
            exportPathInput_->text(),
            exportDataCheck_->isChecked(),
            exportGzipCheck_->isChecked(),
            exportSchemaInput_->text(),
            exportTableInput_->text());
        previewSqlText(QStringLiteral("Script Export"), sql,
                       trText(QStringLiteral("已生成脚本导出 SQL 预览")));
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void EmbeddedJvmToolsDialog::previewRunScriptSql() {
    try {
        const QString sql = EmbeddedJvmDbaBuildRunScriptSql(
            profile_.driver, importPathInput_->text(), importGzipCheck_->isChecked());
        previewSqlText(QStringLiteral("Script Import"), sql,
                       trText(QStringLiteral("已生成脚本导入预览")));
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void EmbeddedJvmToolsDialog::previewAnalyzeSql() {
    try {
        const QString sql = EmbeddedJvmDbaBuildAnalyzeSql(
            profile_.driver,
            analyzeSchemaInput_->text(),
            analyzeTableInput_->text(),
            analyzeSampleSpin_->value());
        previewSqlText(QStringLiteral("Update Statistics"), sql,
                       trText(QStringLiteral("已生成统计更新 SQL 预览")));
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void EmbeddedJvmToolsDialog::previewTraceLevelSql() {
    try {
        const QString sql = EmbeddedJvmDbaBuildTraceLevelSql(
            profile_.driver,
            traceTargetSelect_->currentData().toString(),
            traceLevelSpin_->value());
        previewSqlText(QStringLiteral("Trace Level"), sql,
                       trText(QStringLiteral("已生成日志级别 SQL 预览")));
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void EmbeddedJvmToolsDialog::previewCliTemplate() {
    try {
        const QString cmd = EmbeddedJvmDbaBuildCliCommand(profile_, {}, cliScriptInput_->text());
        previewSqlText(QStringLiteral("Redacted JDBC CLI"), cmd,
                       trText(QStringLiteral("已生成脱敏 JDBC CLI 模板")));
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void EmbeddedJvmToolsDialog::onRefreshStatus() {
    onLoadSettings();
}

void EmbeddedJvmToolsDialog::onLoadSettings() {
    try {
        const int limit = settingsLimitSpin_->value();
        const QString sql = EmbeddedJvmDbaBuildSettingsSql(profile_.driver, limit);
        runFetchSql(trText(QStringLiteral("正在读取存储引擎参数")),
                    QStringLiteral("Engine Settings"),
                    sql,
                    limit,
                    [this](const QueryResult &res) {
                        const auto entries = EmbeddedJvmDbaParseSettings(res);
                        populateSettingsTable(entries);
                        setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                        setStatusMessage(
                            trText(QStringLiteral("已加载 %1 条引擎参数")).arg(int(entries.size())));
                    });
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void EmbeddedJvmToolsDialog::onExecuteCompact() {
    try {
        const QString sql = EmbeddedJvmDbaBuildCompactSql(
            profile_.driver,
            compactActionSelect_->currentData().toString(),
            compactSchemaInput_->text(),
            compactTableInput_->text(),
            compactPurgeCheck_->isChecked());
        runSqlAction(trText(QStringLiteral("正在执行存储引擎维护")), sql, trText(QStringLiteral("完成")));
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void EmbeddedJvmToolsDialog::onLoadSessions() {
    try {
        const int limit = diagLimitSpin_->value();
        const QString sql = EmbeddedJvmDbaBuildSessionsSql(profile_.driver, limit);
        const DatabaseKind kind = profile_.driver;
        runFetchSql(trText(QStringLiteral("正在读取活动会话")),
                    QStringLiteral("Sessions"),
                    sql,
                    limit,
                    [this, kind](const QueryResult &res) {
                        const auto entries = EmbeddedJvmDbaParseSessions(kind, res);
                        populateSessionsTable(entries);
                        setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                        setStatusMessage(
                            trText(QStringLiteral("已加载 %1 条会话记录")).arg(int(entries.size())));
                    });
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void EmbeddedJvmToolsDialog::onLoadLocks() {
    try {
        const int limit = diagLimitSpin_->value();
        const QString sql = EmbeddedJvmDbaBuildLocksSql(profile_.driver, limit);
        const DatabaseKind kind = profile_.driver;
        runFetchSql(trText(QStringLiteral("正在读取锁信息")),
                    QStringLiteral("Locks"),
                    sql,
                    limit,
                    [this, kind](const QueryResult &res) {
                        const auto entries = EmbeddedJvmDbaParseLocks(kind, res);
                        populateLocksTable(entries);
                        setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                        setStatusMessage(
                            trText(QStringLiteral("已加载 %1 条锁记录")).arg(int(entries.size())));
                    });
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void EmbeddedJvmToolsDialog::onLoadTransactions() {
    try {
        const int limit = diagLimitSpin_->value();
        const QString sql = EmbeddedJvmDbaBuildTransactionsSql(profile_.driver, limit);
        const DatabaseKind kind = profile_.driver;
        runFetchSql(trText(QStringLiteral("正在读取事务状态")),
                    QStringLiteral("Transactions"),
                    sql,
                    limit,
                    [this, kind](const QueryResult &res) {
                        const auto entries = EmbeddedJvmDbaParseTransactions(kind, res);
                        populateTransactionsTable(entries);
                        setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                        setStatusMessage(
                            trText(QStringLiteral("已加载 %1 条事务记录")).arg(int(entries.size())));
                    });
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void EmbeddedJvmToolsDialog::onExecuteBackup() {
    try {
        const QString sql = EmbeddedJvmDbaBuildBackupSql(
            profile_.driver, backupPathInput_->text(), backupBlockingCheck_->isChecked());
        runSqlAction(trText(QStringLiteral("正在执行在线备份")), sql, trText(QStringLiteral("完成")));
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void EmbeddedJvmToolsDialog::onExecuteExportScript() {
    try {
        const QString sql = EmbeddedJvmDbaBuildExportScriptSql(
            profile_.driver,
            exportPathInput_->text(),
            exportDataCheck_->isChecked(),
            exportGzipCheck_->isChecked(),
            exportSchemaInput_->text(),
            exportTableInput_->text());
        runSqlAction(trText(QStringLiteral("正在执行脚本导出")), sql, trText(QStringLiteral("完成")));
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void EmbeddedJvmToolsDialog::onExecuteRunScript() {
    try {
        const QString sql = EmbeddedJvmDbaBuildRunScriptSql(
            profile_.driver, importPathInput_->text(), importGzipCheck_->isChecked());
        if (!isH2Family(profile_.driver)) {
            previewSqlText(QStringLiteral("Script Import Guidance"), sql,
                           trText(QStringLiteral("当前引擎请使用对应 CLI 工具执行导入脚本")));
            return;
        }
        runSqlAction(trText(QStringLiteral("正在执行导入脚本")), sql, trText(QStringLiteral("完成")));
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void EmbeddedJvmToolsDialog::onExecuteAnalyze() {
    try {
        const QString sql = EmbeddedJvmDbaBuildAnalyzeSql(
            profile_.driver,
            analyzeSchemaInput_->text(),
            analyzeTableInput_->text(),
            analyzeSampleSpin_->value());
        runSqlAction(trText(QStringLiteral("正在更新索引统计信息")), sql, trText(QStringLiteral("完成")));
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void EmbeddedJvmToolsDialog::onApplyTraceLevel() {
    try {
        const QString sql = EmbeddedJvmDbaBuildTraceLevelSql(
            profile_.driver,
            traceTargetSelect_->currentData().toString(),
            traceLevelSpin_->value());
        runSqlAction(trText(QStringLiteral("正在更新诊断日志级别")), sql, trText(QStringLiteral("完成")));
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void EmbeddedJvmToolsDialog::populateSettingsTable(const QVector<EmbeddedJvmDbaSettingEntry> &entries) {
    settingsTable_->setRowCount(int(entries.size()));
    for (int r = 0; r < int(entries.size()); ++r) {
        const auto &e = entries.at(r);
        setRowValues(settingsTable_, r, QStringList{e.name, e.value});
    }
}

void EmbeddedJvmToolsDialog::populateSessionsTable(const QVector<EmbeddedJvmDbaSessionEntry> &entries) {
    sessionsTable_->setRowCount(int(entries.size()));
    for (int r = 0; r < int(entries.size()); ++r) {
        const auto &e = entries.at(r);
        setRowValues(sessionsTable_, r,
                     QStringList{e.sessionId, e.userName, e.startedAt, e.state,
                                 e.clientInfo, e.currentSql.simplified().left(200)});
    }
}

void EmbeddedJvmToolsDialog::populateLocksTable(const QVector<EmbeddedJvmDbaLockEntry> &entries) {
    locksTable_->setRowCount(int(entries.size()));
    for (int r = 0; r < int(entries.size()); ++r) {
        const auto &e = entries.at(r);
        setRowValues(locksTable_, r,
                     QStringList{e.sessionId, e.tableOrResource, e.lockType,
                                 e.lockMode, e.state, e.transactionId});
    }
}

void EmbeddedJvmToolsDialog::populateTransactionsTable(const QVector<EmbeddedJvmDbaTransactionEntry> &entries) {
    txTable_->setRowCount(int(entries.size()));
    for (int r = 0; r < int(entries.size()); ++r) {
        const auto &e = entries.at(r);
        setRowValues(txTable_, r,
                     QStringList{e.xid, e.globalXid, e.userName, e.type,
                                 e.status, e.firstInstant, e.sqlText.simplified().left(200)});
    }
}

} // namespace quesail::ui
