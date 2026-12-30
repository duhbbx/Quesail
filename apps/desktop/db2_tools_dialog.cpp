// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "dba_cluster_attach.hpp"
#include "db2_tools_dialog.hpp"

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

QString formatKb(qint64 kb) {
    if (kb <= 0)
        return QStringLiteral("0 KB");
    if (kb < 1024)
        return QStringLiteral("%1 KB").arg(kb);
    const double mb = static_cast<double>(kb) / 1024.0;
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

void setRowValues(QTableWidget *table,
                  int row,
                  const QStringList &values,
                  const QVector<Qt::Alignment> &aligns = {}) {
    for (int c = 0; c < int(values.size()); ++c) {
        const Qt::Alignment align = (c < int(aligns.size()))
            ? aligns.at(c)
            : (Qt::AlignLeft | Qt::AlignVCenter);
        table->setItem(row, c, makeTextItem(values.at(c), align));
    }
}

QString numText(qint64 value) { return QString::number(value); }
QString fixedText(double value, int prec = 2) { return QString::number(value, 'f', prec); }

QString connectionSubtitle(const ConnectionProfile &profile) {
    const QString host = profile.host.trimmed().isEmpty() ? QStringLiteral("127.0.0.1") : profile.host.trimmed();
    const QString db = profile.database.trimmed().isEmpty() ? QStringLiteral("SAMPLE") : profile.database.trimmed();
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

QString boolLabel(bool flag) {
    return flag ? trText(QStringLiteral("是")) : trText(QStringLiteral("否"));
}

template <typename Fn>
void runGuardedPreview(Fn &&fn, const std::function<void(const QString &)> &onError) {
    try {
        fn();
    } catch (const std::exception &e) {
        onError(QString::fromUtf8(e.what()));
    }
}

PushButton *makeActionBtn(const QString &text, QWidget *parent,
                          const std::function<void()> &onClick,
                          bool primary = false,
                          const QString &objectName = {}) {
    auto *btn = new PushButton(text, parent);
    if (!objectName.isEmpty())
        btn->setObjectName(objectName);
    if (primary)
        btn->setProperty("primary", true);
    QObject::connect(btn, &PushButton::clicked, parent, onClick);
    return btn;
}

} // namespace

Db2ToolsDialog::Db2ToolsDialog(const ConnectionProfile &profile, QWidget *parent)
    : Dialog(parent), profile_(profile) {
    setAttribute(Qt::WA_DeleteOnClose, true);
    setObjectName(QStringLiteral("db2ToolsDialog"));
    setWindowTitle(trText(QStringLiteral("IBM Db2 DBA 工具箱")));
    resize(1020, 700);
    setMinimumSize(860, 580);

    buildUi();
    applyTheme(this);
    bindThemeRefresh(this, [this] { refreshThemeStyles(); });
    refreshThemeStyles();
    setStatusMessage(trText(QStringLiteral("就绪")));
}

Db2ToolsDialog::~Db2ToolsDialog() {
    if (activeCancel_)
        activeCancel_->store(true);
}

void Db2ToolsDialog::buildUi() {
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
    sidebar_->setObjectName(QStringLiteral("db2Sidebar"));
    sidebar_->setFixedWidth(188);
    sidebar_->addItems(QStringList{
        trText(QStringLiteral("表空间与缓冲池")),
        trText(QStringLiteral("锁等待与会话")),
        trText(QStringLiteral("统计与重组维护")),
        trText(QStringLiteral("备份与导入导出向导"))
    });
    topLayout->addWidget(sidebar_);

    pages_ = new QStackedWidget(topPane);
    pages_->setObjectName(QStringLiteral("db2Pages"));
    pages_->addWidget(buildTablespacePage());
    pages_->addWidget(buildLocksAndSessionsPage());
    pages_->addWidget(buildMaintenancePage());
    pages_->addWidget(buildBackupAndTransferPage());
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

QFrame *Db2ToolsDialog::makeCard(QWidget *parent) {
    auto *card = new QFrame(parent);
    styleCardPanel(card);
    cards_.append(card);
    return card;
}

QWidget *Db2ToolsDialog::wrapInScrollPage(QWidget *content) {
    auto *scroll = new QScrollArea(pages_);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    scroll->setWidget(content);
    return scroll;
}

QTableWidget *Db2ToolsDialog::makeStyledTable(const QStringList &headers,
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

QWidget *Db2ToolsDialog::buildHeaderCard() {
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

    auto *title = new QLabel(trText(QStringLiteral("IBM Db2 DBA 工具箱")), card);
    applyRelativeFont(title, 3, true);
    textCol->addWidget(title);

    auto *subtitle = new QLabel(connectionSubtitle(profile_), card);
    subtitle->setProperty("i18nSkip", true);
    subtitle->setProperty("muted", true);
    textCol->addWidget(subtitle);
    layout->addLayout(textCol, 1);

    statusBadge_ = makeBadgeLabel(trText(QStringLiteral("就绪")), QStringLiteral("default"), card);
    statusBadge_->setObjectName(QStringLiteral("db2StatusBadge"));
    layout->addWidget(statusBadge_);

    refreshStatusBtn_ = new PushButton(trText(QStringLiteral("刷新状态")), card);
    refreshStatusBtn_->setObjectName(QStringLiteral("db2RefreshStatusBtn"));
    connect(refreshStatusBtn_, &PushButton::clicked, this, [this] { onRefreshStatus(); });
    layout->addWidget(refreshStatusBtn_);

    return card;
}

QWidget *Db2ToolsDialog::buildTablespacePage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(0, 0, 4, 0);
    pageLayout->setSpacing(12);

    // Tablespace Card
    auto *tbspCard = makeCard(container);
    auto *tLayout = makeCardLayout(tbspCard, trText(QStringLiteral("表空间容量与状态")));

    auto *tFilterRow = new QHBoxLayout();
    tFilterRow->setSpacing(8);
    tbspSourceSelect_ = new Select(tbspCard);
    tbspSourceSelect_->addItem(QStringLiteral("SYSIBMADM.TBSP_UTILIZATION"), QStringLiteral("adm"));
    tbspSourceSelect_->addItem(QStringLiteral("MON_GET_TABLESPACE"), QStringLiteral("mon"));
    tbspSourceSelect_->setMinimumWidth(210);
    tbspFilterInput_ = new TextInput(tbspCard);
    tbspFilterInput_->setPlaceholderText(trText(QStringLiteral("按表空间名称过滤")));
    auto *tPreviewBtn = makeActionBtn(trText(QStringLiteral("预览 SQL")), tbspCard, [this] { onPreviewTablespacesSql(); });
    tbspLoadBtn_ = makeActionBtn(trText(QStringLiteral("刷新表空间")), tbspCard, [this] { onLoadTablespaces(); }, true);
    tFilterRow->addWidget(tbspSourceSelect_);
    tFilterRow->addWidget(tbspFilterInput_, 1);
    tFilterRow->addWidget(tPreviewBtn);
    tFilterRow->addWidget(tbspLoadBtn_);
    tLayout->addLayout(tFilterRow);

    tbspTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("表空间")), trText(QStringLiteral("类型")),
                    trText(QStringLiteral("内容")), trText(QStringLiteral("状态")),
                    trText(QStringLiteral("页大小")), trText(QStringLiteral("总页数")),
                    trText(QStringLiteral("已用页")), trText(QStringLiteral("总容量")),
                    trText(QStringLiteral("使用率")), trText(QStringLiteral("自动扩容"))},
        QVector<int>{130, 80, 65, 90, 70, 80, 80, 90, 75, 70},
        QStringLiteral("db2TablespaceTable"), tbspCard);
    tbspTable_->setMinimumHeight(150);
    connect(tbspTable_, &QTableWidget::currentCellChanged, this, [this](int row, int, int, int) {
        if (row >= 0 && row < int(tbspEntries_.size()))
            alterTbspNameInput_->setText(tbspEntries_.at(row).tbspName);
    });
    tLayout->addWidget(tbspTable_);

    auto *alterRow = new QHBoxLayout();
    alterRow->setSpacing(8);
    alterTbspNameInput_ = new TextInput(tbspCard);
    alterTbspNameInput_->setPlaceholderText(trText(QStringLiteral("目标表空间名")));
    alterTbspActionSelect_ = new Select(tbspCard);
    alterTbspActionSelect_->addItem(QStringLiteral("EXTEND"), int(Db2TablespaceResizeAction::Extend));
    alterTbspActionSelect_->addItem(QStringLiteral("RESIZE"), int(Db2TablespaceResizeAction::Resize));
    alterTbspActionSelect_->addItem(QStringLiteral("REDUCE"), int(Db2TablespaceResizeAction::Reduce));
    alterTbspSizeSpin_ = new NumberInput(tbspCard);
    alterTbspSizeSpin_->setRange(1, 1024 * 1024);
    alterTbspSizeSpin_->setValue(256);
    alterTbspUnitSelect_ = new Select(tbspCard);
    alterTbspUnitSelect_->addItems(QStringList{
        QStringLiteral("M"), QStringLiteral("G"), QStringLiteral("K"), QStringLiteral("PAGES")});
    alterTbspAllCheck_ = new CheckBox(trText(QStringLiteral("全部容器 (ALL)")), tbspCard);
    alterTbspAllCheck_->setChecked(true);
    auto *alterPreviewBtn = makeActionBtn(trText(QStringLiteral("预览 ALTER SQL")), tbspCard, [this] { previewAlterTablespaceSql(); }, false, QStringLiteral("db2PreviewAlterTbspBtn"));
    alterTbspExecBtn_ = makeActionBtn(trText(QStringLiteral("执行调整")), tbspCard, [this] { onExecuteAlterTablespace(); });

    alterRow->addWidget(alterTbspNameInput_, 1);
    alterRow->addWidget(alterTbspActionSelect_);
    alterRow->addWidget(alterTbspSizeSpin_);
    alterRow->addWidget(alterTbspUnitSelect_);
    alterRow->addWidget(alterTbspAllCheck_);
    alterRow->addWidget(alterPreviewBtn);
    alterRow->addWidget(alterTbspExecBtn_);
    tLayout->addLayout(alterRow);
    pageLayout->addWidget(tbspCard);

    // Bufferpool Card
    auto *bpCard = makeCard(container);
    auto *bLayout = makeCardLayout(bpCard, trText(QStringLiteral("缓冲池命中率 (MON_GET_BUFFERPOOL)")));

    auto *bRow = new QHBoxLayout();
    bRow->setSpacing(8);
    bpFilterInput_ = new TextInput(bpCard);
    bpFilterInput_->setPlaceholderText(trText(QStringLiteral("缓冲池名称（留空查询全部）")));
    auto *bPreviewBtn = makeActionBtn(trText(QStringLiteral("预览 SQL")), bpCard, [this] { onPreviewBufferpoolsSql(); });
    bpLoadBtn_ = makeActionBtn(trText(QStringLiteral("刷新缓冲池")), bpCard, [this] { onLoadBufferpools(); }, true);
    bRow->addWidget(bpFilterInput_, 1);
    bRow->addWidget(bPreviewBtn);
    bRow->addWidget(bpLoadBtn_);
    bLayout->addLayout(bRow);

    bpTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("缓冲池")), trText(QStringLiteral("数据逻辑读")),
                    trText(QStringLiteral("数据物理读")), trText(QStringLiteral("索引逻辑读")),
                    trText(QStringLiteral("索引物理读")), trText(QStringLiteral("数据命中率")),
                    trText(QStringLiteral("索引命中率")), trText(QStringLiteral("综合命中率"))},
        QVector<int>{130, 100, 100, 100, 100, 90, 90, 90},
        QStringLiteral("db2BufferpoolTable"), bpCard);
    bpTable_->setMinimumHeight(140);
    bLayout->addWidget(bpTable_);
    pageLayout->addWidget(bpCard);

    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *Db2ToolsDialog::buildLocksAndSessionsPage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(0, 0, 4, 0);
    pageLayout->setSpacing(12);

    // Lock waits Card
    auto *lockCard = makeCard(container);
    auto *lLayout = makeCardLayout(lockCard, trText(QStringLiteral("锁等待监控")));

    auto *lRow = new QHBoxLayout();
    lRow->setSpacing(8);
    lockSourceSelect_ = new Select(lockCard);
    lockSourceSelect_->addItem(QStringLiteral("SYSIBMADM.LOCKWAITS"), QStringLiteral("adm"));
    lockSourceSelect_->addItem(QStringLiteral("MON_GET_APPL_LOCKWAIT"), QStringLiteral("mon"));
    lockSourceSelect_->setMinimumWidth(210);
    auto *lPreviewBtn = makeActionBtn(trText(QStringLiteral("预览 SQL")), lockCard, [this] { onPreviewLockWaitsSql(); });
    lockLoadBtn_ = makeActionBtn(trText(QStringLiteral("刷新锁等待")), lockCard, [this] { onLoadLockWaits(); }, true);
    lRow->addWidget(lockSourceSelect_);
    lRow->addStretch(1);
    lRow->addWidget(lPreviewBtn);
    lRow->addWidget(lockLoadBtn_);
    lLayout->addLayout(lRow);

    lockTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("等待句柄")), trText(QStringLiteral("持锁句柄")),
                    trText(QStringLiteral("持有锁")), trText(QStringLiteral("请求锁")),
                    trText(QStringLiteral("对象类型")), trText(QStringLiteral("模式")),
                    trText(QStringLiteral("表名")), trText(QStringLiteral("等待(ms)")),
                    trText(QStringLiteral("请求用户"))},
        QVector<int>{80, 80, 70, 70, 85, 95, 110, 80, 100},
        QStringLiteral("db2LockWaitTable"), lockCard);
    lockTable_->setMinimumHeight(140);
    lLayout->addWidget(lockTable_);
    pageLayout->addWidget(lockCard);

    // Connections Card
    auto *connCard = makeCard(container);
    auto *cLayout = makeCardLayout(connCard, trText(QStringLiteral("活跃会话与强制中断 (MON_GET_CONNECTION)")));

    auto *cRow = new QHBoxLayout();
    cRow->setSpacing(8);
    connAuthFilterInput_ = new TextInput(connCard);
    connAuthFilterInput_->setPlaceholderText(trText(QStringLiteral("按认证用户过滤（可选）")));
    auto *cPreviewBtn = makeActionBtn(trText(QStringLiteral("预览 SQL")), connCard, [this] { onPreviewConnectionsSql(); });
    connLoadBtn_ = makeActionBtn(trText(QStringLiteral("刷新会话")), connCard, [this] { onLoadConnections(); }, true);
    cRow->addWidget(connAuthFilterInput_, 1);
    cRow->addWidget(cPreviewBtn);
    cRow->addWidget(connLoadBtn_);
    cLayout->addLayout(cRow);

    connTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("句柄")), trText(QStringLiteral("应用名")),
                    trText(QStringLiteral("认证用户")), trText(QStringLiteral("客户端主机")),
                    trText(QStringLiteral("PID")), trText(QStringLiteral("读行数")),
                    trText(QStringLiteral("返回行数")), trText(QStringLiteral("CPU 时间")),
                    trText(QStringLiteral("连接时间"))},
        QVector<int>{70, 120, 90, 120, 65, 80, 80, 85, 130},
        QStringLiteral("db2ConnectionTable"), connCard);
    connTable_->setMinimumHeight(140);
    cLayout->addWidget(connTable_);

    auto *forceRow = new QHBoxLayout();
    forceRow->setSpacing(8);
    forceHandleInput_ = new TextInput(connCard);
    forceHandleInput_->setPlaceholderText(trText(QStringLiteral("输入应用句柄 (Application Handle)")));
    auto *fillBtn = makeActionBtn(trText(QStringLiteral("填充选中句柄")), connCard, [this] { onFillSelectedHandle(); });
    auto *previewForceBtn = makeActionBtn(trText(QStringLiteral("预览 FORCE SQL")), connCard, [this] { previewForceApplicationSql(); }, false, QStringLiteral("db2PreviewForceBtn"));
    auto *previewForceCliBtn = makeActionBtn(trText(QStringLiteral("预览 CLI")), connCard, [this] { onPreviewForceCli(); });
    forceExecBtn_ = makeActionBtn(trText(QStringLiteral("强制中断会话")), connCard, [this] { onExecuteForceApplication(); });

    forceRow->addWidget(forceHandleInput_, 1);
    forceRow->addWidget(fillBtn);
    forceRow->addWidget(previewForceBtn);
    forceRow->addWidget(previewForceCliBtn);
    forceRow->addWidget(forceExecBtn_);
    cLayout->addLayout(forceRow);
    pageLayout->addWidget(connCard);

    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *Db2ToolsDialog::buildMaintenancePage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(0, 0, 4, 0);
    pageLayout->setSpacing(12);

    // Scan Card
    auto *scanCard = makeCard(container);
    auto *sLayout = makeCardLayout(scanCard, trText(QStringLiteral("过期统计与待重组表扫描 (SYSCAT.TABLES)")));

    auto *filterRow = new QHBoxLayout();
    filterRow->setSpacing(8);
    maintSchemaFilterInput_ = new TextInput(scanCard);
    maintSchemaFilterInput_->setPlaceholderText(trText(QStringLiteral("模式名（留空排除 SYS*）")));
    auto *staleLabel = new QLabel(trText(QStringLiteral("过期天数")), scanCard);
    maintStaleDaysSpin_ = new NumberInput(scanCard);
    maintStaleDaysSpin_->setRange(0, 3650);
    maintStaleDaysSpin_->setValue(7);
    auto *ovLabel = new QLabel(trText(QStringLiteral("溢出阈值(%)")), scanCard);
    maintMinOverflowSpin_ = new DecimalInput(scanCard);
    maintMinOverflowSpin_->setRange(0.0, 100.0);
    maintMinOverflowSpin_->setDecimals(1);
    maintMinOverflowSpin_->setValue(5.0);
    auto *previewScanBtn = makeActionBtn(trText(QStringLiteral("预览 SQL")), scanCard, [this] { onPreviewMaintScanSql(); });
    maintScanBtn_ = makeActionBtn(trText(QStringLiteral("扫描待维护表")), scanCard, [this] { onScanMaintenanceTables(); }, true);

    filterRow->addWidget(maintSchemaFilterInput_, 1);
    filterRow->addWidget(staleLabel);
    filterRow->addWidget(maintStaleDaysSpin_);
    filterRow->addWidget(ovLabel);
    filterRow->addWidget(maintMinOverflowSpin_);
    filterRow->addWidget(previewScanBtn);
    filterRow->addWidget(maintScanBtn_);
    sLayout->addLayout(filterRow);

    maintTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("模式")), trText(QStringLiteral("表名")),
                    trText(QStringLiteral("基数 (CARD)")), trText(QStringLiteral("数据页 (NPAGES)")),
                    trText(QStringLiteral("溢出数")), trText(QStringLiteral("溢出率")),
                    trText(QStringLiteral("统计时间")), trText(QStringLiteral("建议"))},
        QVector<int>{100, 130, 85, 100, 75, 70, 145, 110},
        QStringLiteral("db2MaintTable"), scanCard);
    maintTable_->setMinimumHeight(160);
    connect(maintTable_, &QTableWidget::currentCellChanged, this, [this](int row, int, int, int) {
        if (row >= 0 && row < int(maintEntries_.size())) {
            maintTargetSchemaInput_->setText(maintEntries_.at(row).tabSchema);
            maintTargetTableInput_->setText(maintEntries_.at(row).tabName);
        }
    });
    sLayout->addWidget(maintTable_);
    pageLayout->addWidget(scanCard);

    // Actions Card
    auto *actCard = makeCard(container);
    auto *aLayout = makeCardLayout(actCard, trText(QStringLiteral("RUNSTATS 与 REORG 维护命令")));

    auto *form = new QFormLayout();
    form->setHorizontalSpacing(12);
    form->setVerticalSpacing(8);
    auto *targetRow = new QHBoxLayout();
    targetRow->setSpacing(8);
    maintTargetSchemaInput_ = new TextInput(actCard);
    maintTargetSchemaInput_->setPlaceholderText(trText(QStringLiteral("模式名 (Schema)")));
    maintTargetTableInput_ = new TextInput(actCard);
    maintTargetTableInput_->setPlaceholderText(trText(QStringLiteral("表名 (Table)")));
    targetRow->addWidget(maintTargetSchemaInput_, 1);
    targetRow->addWidget(maintTargetTableInput_, 1);
    form->addRow(trText(QStringLiteral("目标对象")), targetRow);

    auto *rsRow = new QHBoxLayout();
    rsRow->setSpacing(12);
    runstatsDistCheck_ = new CheckBox(QStringLiteral("WITH DISTRIBUTION"), actCard);
    runstatsDistCheck_->setChecked(true);
    runstatsIdxCheck_ = new CheckBox(QStringLiteral("DETAILED INDEXES ALL"), actCard);
    runstatsIdxCheck_->setChecked(true);
    runstatsSampledCheck_ = new CheckBox(QStringLiteral("SAMPLED"), actCard);
    runstatsAllowWriteCheck_ = new CheckBox(QStringLiteral("ALLOW WRITE ACCESS"), actCard);
    runstatsAllowWriteCheck_->setChecked(true);
    rsRow->addWidget(runstatsDistCheck_);
    rsRow->addWidget(runstatsIdxCheck_);
    rsRow->addWidget(runstatsSampledCheck_);
    rsRow->addWidget(runstatsAllowWriteCheck_);
    rsRow->addStretch(1);
    form->addRow(QStringLiteral("RUNSTATS"), rsRow);

    auto *roRow = new QHBoxLayout();
    roRow->setSpacing(12);
    reorgInplaceCheck_ = new CheckBox(QStringLiteral("INPLACE"), actCard);
    reorgInplaceCheck_->setChecked(true);
    reorgIndexesOnlyCheck_ = new CheckBox(trText(QStringLiteral("仅重组索引 (REORG INDEXES ALL)")), actCard);
    reorgTempTbspInput_ = new TextInput(actCard);
    reorgTempTbspInput_->setPlaceholderText(trText(QStringLiteral("离线临时表空间（可选）")));
    roRow->addWidget(reorgInplaceCheck_);
    roRow->addWidget(reorgIndexesOnlyCheck_);
    roRow->addWidget(reorgTempTbspInput_, 1);
    form->addRow(QStringLiteral("REORG"), roRow);
    aLayout->addLayout(form);

    auto *btnRow = new QHBoxLayout();
    btnRow->setSpacing(8);
    auto *previewRsBtn = makeActionBtn(trText(QStringLiteral("预览 RUNSTATS")), actCard, [this] { previewRunstatsSql(); }, false, QStringLiteral("db2PreviewRunstatsBtn"));
    runstatsExecBtn_ = makeActionBtn(trText(QStringLiteral("执行 RUNSTATS")), actCard, [this] { onExecuteRunstats(); }, true);
    auto *previewRoBtn = makeActionBtn(trText(QStringLiteral("预览 REORG")), actCard, [this] { previewReorgSql(); }, false, QStringLiteral("db2PreviewReorgBtn"));
    reorgExecBtn_ = makeActionBtn(trText(QStringLiteral("执行 REORG")), actCard, [this] { onExecuteReorg(); });
    btnRow->addStretch(1);
    btnRow->addWidget(previewRsBtn);
    btnRow->addWidget(runstatsExecBtn_);
    btnRow->addWidget(previewRoBtn);
    btnRow->addWidget(reorgExecBtn_);
    aLayout->addLayout(btnRow);
    pageLayout->addWidget(actCard);

    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *Db2ToolsDialog::buildBackupAndTransferPage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(0, 0, 4, 0);
    pageLayout->setSpacing(12);

    // History Card
    auto *histCard = makeCard(container);
    auto *hLayout = makeCardLayout(histCard, trText(QStringLiteral("备份与恢复历史 (SYSIBMADM.DB_HISTORY)")));

    auto *hRow = new QHBoxLayout();
    hRow->setSpacing(8);
    auto *limLabel = new QLabel(trText(QStringLiteral("显示条数")), histCard);
    historyLimitSpin_ = new NumberInput(histCard);
    historyLimitSpin_->setRange(1, 200);
    historyLimitSpin_->setValue(50);
    auto *hPreviewBtn = makeActionBtn(trText(QStringLiteral("预览 SQL")), histCard, [this] { onPreviewBackupHistorySql(); });
    historyLoadBtn_ = makeActionBtn(trText(QStringLiteral("刷新历史")), histCard, [this] { onLoadBackupHistory(); }, true);
    hRow->addWidget(limLabel);
    hRow->addWidget(historyLimitSpin_);
    hRow->addStretch(1);
    hRow->addWidget(hPreviewBtn);
    hRow->addWidget(historyLoadBtn_);
    hLayout->addLayout(hRow);

    historyTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("开始时间")), trText(QStringLiteral("结束时间")),
                    trText(QStringLiteral("操作")), trText(QStringLiteral("类型")),
                    trText(QStringLiteral("对象")), trText(QStringLiteral("设备")),
                    trText(QStringLiteral("路径")), QStringLiteral("SQLCODE")},
        QVector<int>{130, 130, 55, 55, 55, 55, 220, 75},
        QStringLiteral("db2BackupHistoryTable"), histCard);
    historyTable_->setMinimumHeight(130);
    hLayout->addWidget(historyTable_);
    pageLayout->addWidget(histCard);

    // Backup / Restore CLI Wizard Card
    auto *brCard = makeCard(container);
    auto *brLayout = makeCardLayout(brCard, trText(QStringLiteral("脱敏备份与恢复命令向导（不含明文密码）")));
    auto *brForm = new QFormLayout();
    brForm->setHorizontalSpacing(12);
    brForm->setVerticalSpacing(8);

    backupDirInput_ = new TextInput(brCard);
    backupDirInput_->setText(QStringLiteral("/db2backup"));
    brForm->addRow(trText(QStringLiteral("备份目录")), backupDirInput_);

    auto *restRow = new QHBoxLayout();
    restRow->setSpacing(8);
    backupTakenAtInput_ = new TextInput(brCard);
    backupTakenAtInput_->setPlaceholderText(trText(QStringLiteral("时间戳 YYYYMMDDHHMMSS（可选）")));
    backupTargetDbInput_ = new TextInput(brCard);
    backupTargetDbInput_->setPlaceholderText(trText(QStringLiteral("恢复目标库名（可选）")));
    restRow->addWidget(backupTakenAtInput_, 1);
    restRow->addWidget(backupTargetDbInput_, 1);
    brForm->addRow(trText(QStringLiteral("恢复选项")), restRow);

    auto *optRow = new QHBoxLayout();
    optRow->setSpacing(12);
    backupOnlineCheck_ = new CheckBox(QStringLiteral("ONLINE"), brCard);
    backupOnlineCheck_->setChecked(true);
    backupCompressCheck_ = new CheckBox(QStringLiteral("COMPRESS"), brCard);
    backupCompressCheck_->setChecked(true);
    backupLogsCheck_ = new CheckBox(QStringLiteral("INCLUDE LOGS"), brCard);
    backupLogsCheck_->setChecked(true);
    backupIncrCheck_ = new CheckBox(QStringLiteral("INCREMENTAL"), brCard);
    restoreReplaceCheck_ = new CheckBox(QStringLiteral("REPLACE EXISTING"), brCard);
    restoreReplaceCheck_->setChecked(true);
    restoreNoRollfwdCheck_ = new CheckBox(QStringLiteral("WITHOUT ROLLING FORWARD"), brCard);
    optRow->addWidget(backupOnlineCheck_);
    optRow->addWidget(backupCompressCheck_);
    optRow->addWidget(backupLogsCheck_);
    optRow->addWidget(backupIncrCheck_);
    optRow->addWidget(restoreReplaceCheck_);
    optRow->addWidget(restoreNoRollfwdCheck_);
    optRow->addStretch(1);
    brForm->addRow(trText(QStringLiteral("常用参数")), optRow);
    brLayout->addLayout(brForm);

    auto *brBtnRow = new QHBoxLayout();
    brBtnRow->setSpacing(8);
    auto *previewBackupBtn = makeActionBtn(trText(QStringLiteral("生成备份命令")), brCard, [this] { previewBackupCli(); }, true, QStringLiteral("db2PreviewBackupCliBtn"));
    auto *previewRestoreBtn = makeActionBtn(trText(QStringLiteral("生成恢复命令")), brCard, [this] { previewRestoreCli(); }, false, QStringLiteral("db2PreviewRestoreCliBtn"));
    brBtnRow->addStretch(1);
    brBtnRow->addWidget(previewBackupBtn);
    brBtnRow->addWidget(previewRestoreBtn);
    brLayout->addLayout(brBtnRow);
    pageLayout->addWidget(brCard);

    // db2move / EXPORT / LOAD Wizard Card
    auto *trCard = makeCard(container);
    auto *trLayout = makeCardLayout(trCard, trText(QStringLiteral("db2move / EXPORT / LOAD 数据迁移向导")));
    auto *trForm = new QFormLayout();
    trForm->setHorizontalSpacing(12);
    trForm->setVerticalSpacing(8);

    auto *modeRow = new QHBoxLayout();
    modeRow->setSpacing(8);
    transferToolSelect_ = new Select(trCard);
    transferToolSelect_->addItems(QStringList{
        QStringLiteral("db2move"), QStringLiteral("EXPORT"), QStringLiteral("LOAD")});
    transferActionSelect_ = new Select(trCard);
    transferActionSelect_->addItems(QStringList{
        QStringLiteral("export"), QStringLiteral("import"), QStringLiteral("load"),
        QStringLiteral("INSERT"), QStringLiteral("REPLACE")});
    transferFormatSelect_ = new Select(trCard);
    transferFormatSelect_->addItems(QStringList{
        QStringLiteral("DEL"), QStringLiteral("IXF"), QStringLiteral("ASC")});
    transferNonRecovCheck_ = new CheckBox(QStringLiteral("NONRECOVERABLE"), trCard);
    modeRow->addWidget(transferToolSelect_);
    modeRow->addWidget(transferActionSelect_);
    modeRow->addWidget(transferFormatSelect_);
    modeRow->addWidget(transferNonRecovCheck_);
    modeRow->addStretch(1);
    trForm->addRow(trText(QStringLiteral("工具与格式")), modeRow);

    auto *objRow = new QHBoxLayout();
    objRow->setSpacing(8);
    transferSchemaInput_ = new TextInput(trCard);
    transferSchemaInput_->setPlaceholderText(trText(QStringLiteral("模式名 (Schema)")));
    transferTableInput_ = new TextInput(trCard);
    transferTableInput_->setPlaceholderText(trText(QStringLiteral("表名 (Table)")));
    objRow->addWidget(transferSchemaInput_, 1);
    objRow->addWidget(transferTableInput_, 1);
    trForm->addRow(trText(QStringLiteral("目标对象")), objRow);

    transferFileInput_ = new TextInput(trCard);
    transferFileInput_->setText(QStringLiteral("/tmp/db2_export.del"));
    trForm->addRow(trText(QStringLiteral("文件路径")), transferFileInput_);
    trLayout->addLayout(trForm);

    auto *trBtnRow = new QHBoxLayout();
    trBtnRow->addStretch(1);
    auto *previewTrBtn = makeActionBtn(trText(QStringLiteral("生成数据命令")), trCard, [this] { previewTransferCli(); }, true, QStringLiteral("db2PreviewTransferCliBtn"));
    trBtnRow->addWidget(previewTrBtn);
    trLayout->addLayout(trBtnRow);
    pageLayout->addWidget(trCard);

    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *Db2ToolsDialog::buildConsoleCard() {
    auto *card = makeCard(this);
    auto *layout = new QVBoxLayout(card);
    layout->setContentsMargins(12, 10, 12, 10);
    layout->setSpacing(8);

    auto *header = new QHBoxLayout();
    header->setContentsMargins(0, 0, 0, 0);
    header->addWidget(makeSectionTitle(trText(QStringLiteral("执行日志与 SQL 预览")), card, 0));
    header->addStretch(1);
    auto *copyBtn = makeActionBtn(trText(QStringLiteral("复制")), card, [this] {
        if (auto *cb = QApplication::clipboard())
            cb->setText(consoleOutput_->toPlainText());
        setStatusMessage(trText(QStringLiteral("已复制到剪贴板")));
    });
    auto *clearBtn = makeActionBtn(trText(QStringLiteral("清空")), card, [this] { consoleOutput_->clear(); });
    header->addWidget(copyBtn);
    header->addWidget(clearBtn);
    layout->addLayout(header);

    consoleOutput_ = new MultiLineInput(card);
    consoleOutput_->setObjectName(QStringLiteral("db2Console"));
    consoleOutput_->setReadOnly(true);
    consoleOutput_->setProperty("i18nSkip", true);
    consoleOutput_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    layout->addWidget(consoleOutput_, 1);
    return card;
}

QWidget *Db2ToolsDialog::buildFooterBar() {
    auto *bar = new QWidget(this);
    auto *layout = new QHBoxLayout(bar);
    layout->setContentsMargins(2, 0, 2, 0);
    layout->setSpacing(8);

    footerStatus_ = new SingleLineStatusLabel(trText(QStringLiteral("就绪")), bar);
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

void Db2ToolsDialog::switchToPage(int index) {
    if (!pages_ || !sidebar_)
        return;
    if (index < 0 || index >= pages_->count())
        return;
    sidebar_->setCurrentRow(index);
    pages_->setCurrentIndex(index);
}

int Db2ToolsDialog::currentPageIndex() const {
    return pages_ ? pages_->currentIndex() : -1;
}

QString Db2ToolsDialog::consoleText() const {
    return consoleOutput_ ? consoleOutput_->toPlainText() : QString{};
}

void Db2ToolsDialog::refreshThemeStyles() {
    for (int i = 0; i < int(cards_.size()); ++i) {
        if (cards_.at(i))
            styleCardPanel(cards_.at(i));
    }
    if (statusBadge_ && statusBadge_->style()) {
        statusBadge_->style()->unpolish(statusBadge_);
        statusBadge_->style()->polish(statusBadge_);
    }
}

void Db2ToolsDialog::setAlterTablespaceValues(const QString &tbspName,
                                              Db2TablespaceResizeAction action,
                                              qint64 sizeValue,
                                              const QString &unit) {
    alterTbspNameInput_->setText(tbspName);
    const int idx = alterTbspActionSelect_->findData(int(action));
    if (idx >= 0)
        alterTbspActionSelect_->setCurrentIndex(idx);
    alterTbspSizeSpin_->setValue(int(sizeValue));
    const int uIdx = alterTbspUnitSelect_->findText(unit.trimmed().toUpper());
    if (uIdx >= 0)
        alterTbspUnitSelect_->setCurrentIndex(uIdx);
}

void Db2ToolsDialog::setForceHandleValue(qint64 handle) {
    forceHandleInput_->setText(QString::number(handle));
}

void Db2ToolsDialog::setMaintenanceTargetValues(const QString &schema, const QString &table) {
    maintTargetSchemaInput_->setText(schema);
    maintTargetTableInput_->setText(table);
}

void Db2ToolsDialog::setBackupWizardValues(const QString &dir, const QString &takenAt) {
    backupDirInput_->setText(dir);
    backupTakenAtInput_->setText(takenAt);
}

void Db2ToolsDialog::setTransferWizardValues(const QString &tool,
                                             const QString &schema,
                                             const QString &table,
                                             const QString &filePath) {
    const int idx = transferToolSelect_->findText(tool, Qt::MatchFixedString);
    if (idx >= 0)
        transferToolSelect_->setCurrentIndex(idx);
    transferSchemaInput_->setText(schema);
    transferTableInput_->setText(table);
    transferFileInput_->setText(filePath);
}

void Db2ToolsDialog::appendConsole(const QString &text) {
    if (!consoleOutput_)
        return;
    if (!consoleOutput_->toPlainText().isEmpty())
        consoleOutput_->appendPlainText(QString{});
    consoleOutput_->appendPlainText(text);
}

void Db2ToolsDialog::setStatusMessage(const QString &text, const QString &tone) {
    if (footerStatus_) {
        footerStatus_->setText(text);
        setStatusLabelTone(footerStatus_, tone);
    }
}

void Db2ToolsDialog::setHeaderBadge(const QString &text, const QString &kind) {
    if (!statusBadge_)
        return;
    statusBadge_->setText(text);
    statusBadge_->setProperty("badgeKind", kind);
    if (auto *st = statusBadge_->style()) {
        st->unpolish(statusBadge_);
        st->polish(statusBadge_);
    }
}

void Db2ToolsDialog::setBusy(bool busy, const QString &message) {
    busy_ = busy;
    if (cancelBtn_)
        cancelBtn_->setEnabled(busy);
    PushButton *const actionButtons[] = {
        refreshStatusBtn_, tbspLoadBtn_, alterTbspExecBtn_, bpLoadBtn_,
        lockLoadBtn_, connLoadBtn_, forceExecBtn_, maintScanBtn_,
        runstatsExecBtn_, reorgExecBtn_, historyLoadBtn_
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

void Db2ToolsDialog::cancelActiveTask() {
    if (activeCancel_) {
        activeCancel_->store(true);
        setStatusMessage(trText(QStringLiteral("正在取消任务")), QStringLiteral("warning"));
    }
}

void Db2ToolsDialog::startWorker(
    const QString &taskLabel,
    std::function<void(const Cancellation &, QPointer<Db2ToolsDialog>)> task) {
    if (busy_) {
        setStatusMessage(trText(QStringLiteral("已有后台任务正在运行")), QStringLiteral("warning"));
        return;
    }
    activeCancel_ = cancellation();
    const Cancellation cancel = activeCancel_;
    QPointer<Db2ToolsDialog> self(this);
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

void Db2ToolsDialog::finishWorkerWithError(const QString &error) {
    appendConsole(error);
    setHeaderBadge(trText(QStringLiteral("失败")), QStringLiteral("danger"));
    setStatusMessage(error, QStringLiteral("danger"));
    setBusy(false);
}

void Db2ToolsDialog::runSqlAction(const QString &taskLabel,
                                  const QString &sql,
                                  const QString &okBadge) {
    appendConsole(sql);
    const ConnectionProfile prof = profile_;
    startWorker(taskLabel, [prof, sql, okBadge](const Cancellation &cancel, QPointer<Db2ToolsDialog> self) {
        const QueryResult res = executeDb2DbaSql(prof, sql, cancel);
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

void Db2ToolsDialog::runFetchSql(const QString &taskLabel,
                                 const QString &sqlComment,
                                 const QString &sql,
                                 int maxRows,
                                 std::function<void(const QueryResult &)> onSuccess) {
    appendConsole(QStringLiteral("-- %1\n%2").arg(sqlComment, sql));
    const ConnectionProfile prof = profile_;
    const int boundedRows = std::max(1, std::min(maxRows, 500));
    const QueryLimits limits{boundedRows, 4 * 1024 * 1024, 32768};
    startWorker(taskLabel, [prof, sql, limits, onSuccess = std::move(onSuccess)](
                               const Cancellation &cancel, QPointer<Db2ToolsDialog> self) mutable {
        const QueryResult res = executeDb2DbaSql(prof, sql, cancel, limits);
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

void Db2ToolsDialog::previewTextBlock(const QString &comment,
                                      const QString &body,
                                      const QString &statusMsg) {
    appendConsole(QStringLiteral("-- %1\n%2").arg(comment, body));
    setStatusMessage(statusMsg);
}

Db2TablespaceResizeOptions Db2ToolsDialog::collectAlterTbspOptions() const {
    Db2TablespaceResizeOptions opts;
    opts.tbspName = alterTbspNameInput_->text();
    opts.action = static_cast<Db2TablespaceResizeAction>(alterTbspActionSelect_->currentData().toInt());
    opts.sizeValue = alterTbspSizeSpin_->value();
    opts.sizeUnit = alterTbspUnitSelect_->currentText();
    opts.allContainers = alterTbspAllCheck_->isChecked();
    return opts;
}

Db2RunstatsOptions Db2ToolsDialog::collectRunstatsOptions() const {
    Db2RunstatsOptions opts;
    opts.tabSchema = maintTargetSchemaInput_->text();
    opts.tabName = maintTargetTableInput_->text();
    opts.withDistribution = runstatsDistCheck_->isChecked();
    opts.detailedIndexesAll = runstatsIdxCheck_->isChecked();
    opts.sampledDetailed = runstatsSampledCheck_->isChecked();
    opts.allowWriteAccess = runstatsAllowWriteCheck_->isChecked();
    return opts;
}

Db2ReorgOptions Db2ToolsDialog::collectReorgOptions() const {
    Db2ReorgOptions opts;
    opts.tabSchema = maintTargetSchemaInput_->text();
    opts.tabName = maintTargetTableInput_->text();
    opts.inplace = reorgInplaceCheck_->isChecked();
    opts.indexesOnly = reorgIndexesOnlyCheck_->isChecked();
    opts.useTempTbsp = reorgTempTbspInput_->text();
    opts.allowWriteAccess = true;
    return opts;
}

Db2BackupCommandOptions Db2ToolsDialog::collectBackupCliOptions() const {
    Db2BackupCommandOptions opts;
    opts.database = profile_.database.trimmed().isEmpty() ? QStringLiteral("SAMPLE") : profile_.database.trimmed();
    opts.user = profile_.user.trimmed();
    opts.targetDir = backupDirInput_->text();
    opts.online = backupOnlineCheck_->isChecked();
    opts.compress = backupCompressCheck_->isChecked();
    opts.includeLogs = backupLogsCheck_->isChecked();
    opts.incremental = backupIncrCheck_->isChecked();
    return opts;
}

Db2RestoreCommandOptions Db2ToolsDialog::collectRestoreCliOptions() const {
    Db2RestoreCommandOptions opts;
    opts.database = profile_.database.trimmed().isEmpty() ? QStringLiteral("SAMPLE") : profile_.database.trimmed();
    opts.user = profile_.user.trimmed();
    opts.sourceDir = backupDirInput_->text();
    opts.takenAt = backupTakenAtInput_->text();
    opts.targetDatabase = backupTargetDbInput_->text();
    opts.replaceExisting = restoreReplaceCheck_->isChecked();
    opts.withoutRollingForward = restoreNoRollfwdCheck_->isChecked();
    return opts;
}

void Db2ToolsDialog::previewAlterTablespaceSql() {
    runGuardedPreview([this] {
        previewTextBlock(QStringLiteral("ALTER TABLESPACE"), buildDb2AlterTablespaceSql(collectAlterTbspOptions()), trText(QStringLiteral("已生成表空间调整 SQL 预览")));
    }, [this](const QString &msg) { appendConsole(trText(QStringLiteral("参数校验失败：%1")).arg(msg)); setStatusMessage(msg, QStringLiteral("danger")); });
}

void Db2ToolsDialog::previewForceApplicationSql() {
    bool ok = false;
    const qint64 handle = forceHandleInput_->text().trimmed().toLongLong(&ok);
    if (!ok) {
        const QString msg = trText(QStringLiteral("应用句柄必须为有效的正整数"));
        appendConsole(msg);
        setStatusMessage(msg, QStringLiteral("danger"));
        return;
    }
    runGuardedPreview([this, handle] {
        previewTextBlock(QStringLiteral("FORCE APPLICATION"), buildDb2ForceApplicationSql(handle), trText(QStringLiteral("已生成强制中断会话 SQL 预览")));
    }, [this](const QString &msg) { appendConsole(trText(QStringLiteral("参数校验失败：%1")).arg(msg)); setStatusMessage(msg, QStringLiteral("danger")); });
}

void Db2ToolsDialog::previewRunstatsSql() {
    runGuardedPreview([this] {
        previewTextBlock(QStringLiteral("RUNSTATS"), buildDb2RunstatsSql(collectRunstatsOptions()), trText(QStringLiteral("已生成 RUNSTATS SQL 预览")));
    }, [this](const QString &msg) { appendConsole(trText(QStringLiteral("参数校验失败：%1")).arg(msg)); setStatusMessage(msg, QStringLiteral("danger")); });
}

void Db2ToolsDialog::previewReorgSql() {
    runGuardedPreview([this] {
        previewTextBlock(QStringLiteral("REORG"), buildDb2ReorgTableSql(collectReorgOptions()), trText(QStringLiteral("已生成 REORG SQL 预览")));
    }, [this](const QString &msg) { appendConsole(trText(QStringLiteral("参数校验失败：%1")).arg(msg)); setStatusMessage(msg, QStringLiteral("danger")); });
}

void Db2ToolsDialog::previewBackupCli() {
    runGuardedPreview([this] {
        previewTextBlock(QStringLiteral("db2 backup db"), buildDb2BackupCli(collectBackupCliOptions()), trText(QStringLiteral("已生成脱敏备份命令")));
    }, [this](const QString &msg) { appendConsole(trText(QStringLiteral("参数校验失败：%1")).arg(msg)); setStatusMessage(msg, QStringLiteral("danger")); });
}

void Db2ToolsDialog::previewRestoreCli() {
    runGuardedPreview([this] {
        previewTextBlock(QStringLiteral("db2 restore db"), buildDb2RestoreCli(collectRestoreCliOptions()), trText(QStringLiteral("已生成脱敏恢复命令")));
    }, [this](const QString &msg) { appendConsole(trText(QStringLiteral("参数校验失败：%1")).arg(msg)); setStatusMessage(msg, QStringLiteral("danger")); });
}

void Db2ToolsDialog::previewTransferCli() {
    runGuardedPreview([this] {
        const QString tool = transferToolSelect_->currentText();
        const QString db = profile_.database.trimmed().isEmpty() ? QStringLiteral("SAMPLE") : profile_.database.trimmed();
        if (tool == QLatin1String("db2move")) {
            Db2MoveCommandOptions opts;
            opts.database = db;
            opts.user = profile_.user.trimmed();
            opts.action = transferActionSelect_->currentText().toLower();
            if (opts.action == QLatin1String("insert") || opts.action == QLatin1String("replace")) {
                opts.mode = transferActionSelect_->currentText().toUpper();
                opts.action = QStringLiteral("import");
            }
            if (!transferSchemaInput_->text().trimmed().isEmpty()) opts.schemas.append(transferSchemaInput_->text().trimmed());
            if (!transferTableInput_->text().trimmed().isEmpty()) opts.tables.append(transferTableInput_->text().trimmed());
            previewTextBlock(QStringLiteral("db2move"), buildDb2MoveCli(opts), trText(QStringLiteral("已生成脱敏 db2move 命令")));
        } else {
            Db2DataTransferOptions opts;
            opts.mode = tool;
            opts.tabSchema = transferSchemaInput_->text();
            opts.tabName = transferTableInput_->text();
            opts.filePath = transferFileInput_->text();
            opts.fileFormat = transferFormatSelect_->currentText();
            const QString act = transferActionSelect_->currentText().toUpper();
            if (act == QLatin1String("INSERT") || act == QLatin1String("REPLACE") || act == QLatin1String("TERMINATE")) opts.loadAction = act;
            opts.nonRecoverable = transferNonRecovCheck_->isChecked();
            previewTextBlock(tool, buildDb2ExportLoadCli(opts), trText(QStringLiteral("已生成 %1 数据命令")).arg(tool));
        }
    }, [this](const QString &msg) { appendConsole(trText(QStringLiteral("参数校验失败：%1")).arg(msg)); setStatusMessage(msg, QStringLiteral("danger")); });
}

void Db2ToolsDialog::onRefreshStatus() { onLoadTablespaces(); }

void Db2ToolsDialog::onPreviewTablespacesSql() {
    runGuardedPreview([this] {
        const bool useMon = tbspSourceSelect_->currentData().toString() == QLatin1String("mon");
        const QString sql = useMon ? buildDb2MonGetTablespaceSql(tbspFilterInput_->text()) : buildDb2TablespaceUtilizationSql(tbspFilterInput_->text());
        previewTextBlock(trText(QStringLiteral("表空间状态查询")), sql, trText(QStringLiteral("已生成表空间查询 SQL 预览")));
    }, [this](const QString &msg) { setStatusMessage(msg, QStringLiteral("danger")); });
}

void Db2ToolsDialog::onLoadTablespaces() {
    runGuardedPreview([this] {
        const bool useMon = tbspSourceSelect_->currentData().toString() == QLatin1String("mon");
        const QString sql = useMon ? buildDb2MonGetTablespaceSql(tbspFilterInput_->text()) : buildDb2TablespaceUtilizationSql(tbspFilterInput_->text());
        runFetchSql(trText(QStringLiteral("正在读取表空间状态")), QStringLiteral("Tablespaces"), sql, 200, [this](const QueryResult &res) {
            tbspEntries_ = parseDb2Tablespaces(res);
            populateTablespacesTable(tbspEntries_);
            setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
            setStatusMessage(trText(QStringLiteral("已加载 %1 个表空间")).arg(int(tbspEntries_.size())));
        });
    }, [this](const QString &msg) { setStatusMessage(msg, QStringLiteral("danger")); });
}

void Db2ToolsDialog::onExecuteAlterTablespace() {
    runGuardedPreview([this] {
        runSqlAction(trText(QStringLiteral("正在调整表空间容量")), buildDb2AlterTablespaceSql(collectAlterTbspOptions()), trText(QStringLiteral("完成")));
    }, [this](const QString &msg) { setStatusMessage(msg, QStringLiteral("danger")); });
}

void Db2ToolsDialog::onPreviewBufferpoolsSql() {
    runGuardedPreview([this] {
        previewTextBlock(QStringLiteral("MON_GET_BUFFERPOOL"), buildDb2BufferpoolSql(bpFilterInput_->text()), trText(QStringLiteral("已生成缓冲池查询 SQL 预览")));
    }, [this](const QString &msg) { setStatusMessage(msg, QStringLiteral("danger")); });
}

void Db2ToolsDialog::onLoadBufferpools() {
    runGuardedPreview([this] {
        runFetchSql(trText(QStringLiteral("正在读取缓冲池命中率")), QStringLiteral("MON_GET_BUFFERPOOL"), buildDb2BufferpoolSql(bpFilterInput_->text()), 100, [this](const QueryResult &res) {
            const auto items = parseDb2Bufferpools(res);
            populateBufferpoolsTable(items);
            setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
            setStatusMessage(trText(QStringLiteral("已加载 %1 个缓冲池")).arg(int(items.size())));
        });
    }, [this](const QString &msg) { setStatusMessage(msg, QStringLiteral("danger")); });
}

void Db2ToolsDialog::onPreviewLockWaitsSql() {
    const bool useMon = lockSourceSelect_->currentData().toString() == QLatin1String("mon");
    previewTextBlock(trText(QStringLiteral("锁等待监控查询")), useMon ? buildDb2MonGetLockWaitSql() : buildDb2LockWaitsSql(), trText(QStringLiteral("已生成锁等待查询 SQL 预览")));
}

void Db2ToolsDialog::onLoadLockWaits() {
    const bool useMon = lockSourceSelect_->currentData().toString() == QLatin1String("mon");
    runFetchSql(trText(QStringLiteral("正在读取锁等待信息")), QStringLiteral("Lock Waits"), useMon ? buildDb2MonGetLockWaitSql() : buildDb2LockWaitsSql(), 100, [this](const QueryResult &res) {
        lockEntries_ = parseDb2LockWaits(res);
        populateLockWaitsTable(lockEntries_);
        setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
        setStatusMessage(trText(QStringLiteral("检测到 %1 条锁等待记录")).arg(int(lockEntries_.size())));
    });
}

void Db2ToolsDialog::onPreviewConnectionsSql() {
    runGuardedPreview([this] {
        previewTextBlock(QStringLiteral("MON_GET_CONNECTION"), buildDb2ConnectionsSql(connAuthFilterInput_->text()), trText(QStringLiteral("已生成活跃会话查询 SQL 预览")));
    }, [this](const QString &msg) { setStatusMessage(msg, QStringLiteral("danger")); });
}

void Db2ToolsDialog::onLoadConnections() {
    runGuardedPreview([this] {
        runFetchSql(trText(QStringLiteral("正在读取活跃会话")), QStringLiteral("MON_GET_CONNECTION"), buildDb2ConnectionsSql(connAuthFilterInput_->text()), 200, [this](const QueryResult &res) {
            connEntries_ = parseDb2Connections(res);
            populateConnectionsTable(connEntries_);
            setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
            setStatusMessage(trText(QStringLiteral("已加载 %1 条活跃会话")).arg(int(connEntries_.size())));
        });
    }, [this](const QString &msg) { setStatusMessage(msg, QStringLiteral("danger")); });
}

void Db2ToolsDialog::onFillSelectedHandle() {
    const int connRow = connTable_->currentRow();
    if (connRow >= 0 && connRow < int(connEntries_.size())) {
        forceHandleInput_->setText(QString::number(connEntries_.at(connRow).applicationHandle));
        setStatusMessage(trText(QStringLiteral("已填充会话句柄")));
        return;
    }
    const int lockRow = lockTable_->currentRow();
    if (lockRow >= 0 && lockRow < int(lockEntries_.size())) {
        forceHandleInput_->setText(QString::number(lockEntries_.at(lockRow).agentIdHoldingLk));
        setStatusMessage(trText(QStringLiteral("已填充持锁句柄")));
        return;
    }
    setStatusMessage(trText(QStringLiteral("请先在会话或锁等待列表中选中一行")), QStringLiteral("warning"));
}

void Db2ToolsDialog::onPreviewForceCli() {
    bool ok = false;
    const qint64 handle = forceHandleInput_->text().trimmed().toLongLong(&ok);
    if (!ok) { setStatusMessage(trText(QStringLiteral("应用句柄必须为有效的正整数")), QStringLiteral("danger")); return; }
    runGuardedPreview([this, handle] {
        previewTextBlock(QStringLiteral("db2 force application"), buildDb2ForceApplicationCli(handle), trText(QStringLiteral("已生成 force application CLI 命令")));
    }, [this](const QString &msg) { setStatusMessage(msg, QStringLiteral("danger")); });
}

void Db2ToolsDialog::onExecuteForceApplication() {
    bool ok = false;
    const qint64 handle = forceHandleInput_->text().trimmed().toLongLong(&ok);
    if (!ok) { setStatusMessage(trText(QStringLiteral("应用句柄必须为有效的正整数")), QStringLiteral("danger")); return; }
    runGuardedPreview([this, handle] {
        runSqlAction(trText(QStringLiteral("正在强制中断会话")), buildDb2ForceApplicationSql(handle), trText(QStringLiteral("完成")));
    }, [this](const QString &msg) { setStatusMessage(msg, QStringLiteral("danger")); });
}

void Db2ToolsDialog::onPreviewMaintScanSql() {
    runGuardedPreview([this] {
        const QString sql = buildDb2TableMaintenanceScanSql(maintSchemaFilterInput_->text(), maintStaleDaysSpin_->value(), maintMinOverflowSpin_->value());
        previewTextBlock(QStringLiteral("SYSCAT.TABLES Maintenance Scan"), sql, trText(QStringLiteral("已生成统计与重组扫描 SQL 预览")));
    }, [this](const QString &msg) { setStatusMessage(msg, QStringLiteral("danger")); });
}

void Db2ToolsDialog::onScanMaintenanceTables() {
    runGuardedPreview([this] {
        const int staleDays = maintStaleDaysSpin_->value();
        const double minOv = maintMinOverflowSpin_->value();
        const QString sql = buildDb2TableMaintenanceScanSql(maintSchemaFilterInput_->text(), staleDays, minOv);
        runFetchSql(trText(QStringLiteral("正在扫描待维护表")), QStringLiteral("SYSCAT.TABLES"), sql, 200, [this, staleDays, minOv](const QueryResult &res) {
            maintEntries_ = parseDb2TableMaintenance(res, staleDays, minOv);
            populateMaintTable(maintEntries_);
            setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
            setStatusMessage(trText(QStringLiteral("扫描到 %1 张待维护表")).arg(int(maintEntries_.size())));
        });
    }, [this](const QString &msg) { setStatusMessage(msg, QStringLiteral("danger")); });
}

void Db2ToolsDialog::onExecuteRunstats() {
    runGuardedPreview([this] {
        runSqlAction(trText(QStringLiteral("正在执行 RUNSTATS")), buildDb2RunstatsSql(collectRunstatsOptions()), trText(QStringLiteral("完成")));
    }, [this](const QString &msg) { setStatusMessage(msg, QStringLiteral("danger")); });
}

void Db2ToolsDialog::onExecuteReorg() {
    runGuardedPreview([this] {
        runSqlAction(trText(QStringLiteral("正在执行 REORG")), buildDb2ReorgTableSql(collectReorgOptions()), trText(QStringLiteral("完成")));
    }, [this](const QString &msg) { setStatusMessage(msg, QStringLiteral("danger")); });
}

void Db2ToolsDialog::onPreviewBackupHistorySql() {
    previewTextBlock(QStringLiteral("SYSIBMADM.DB_HISTORY"), buildDb2BackupHistorySql(historyLimitSpin_->value()), trText(QStringLiteral("已生成备份历史查询 SQL 预览")));
}

void Db2ToolsDialog::onLoadBackupHistory() {
    runFetchSql(trText(QStringLiteral("正在读取备份历史")), QStringLiteral("SYSIBMADM.DB_HISTORY"), buildDb2BackupHistorySql(historyLimitSpin_->value()), 200, [this](const QueryResult &res) {
        const auto items = parseDb2BackupHistory(res);
        populateBackupHistoryTable(items);
        setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
        setStatusMessage(trText(QStringLiteral("已加载 %1 条备份恢复记录")).arg(int(items.size())));
    });
}

void Db2ToolsDialog::populateTablespacesTable(const QVector<Db2TablespaceInfo> &items) {
    tbspTable_->setRowCount(int(items.size()));
    const Qt::Alignment lA = Qt::AlignLeft | Qt::AlignVCenter;
    const Qt::Alignment rA = Qt::AlignRight | Qt::AlignVCenter;
    const QVector<Qt::Alignment> aligns{lA, Qt::AlignCenter, Qt::AlignCenter, Qt::AlignCenter, rA, rA, rA, rA, rA, Qt::AlignCenter};
    for (int r = 0; r < int(items.size()); ++r) {
        const auto &t = items.at(r);
        setRowValues(tbspTable_, r, QStringList{
            t.tbspName, t.tbspType, t.tbspContentType, t.tbspState,
            numText(t.pageSize), numText(t.totalPages), numText(t.usedPages),
            formatKb(t.totalSizeKb), QStringLiteral("%1%").arg(fixedText(t.utilizationPct, 1)),
            boolLabel(t.autoResizeEnabled)
        }, aligns);
    }
}

void Db2ToolsDialog::populateBufferpoolsTable(const QVector<Db2BufferpoolInfo> &items) {
    bpTable_->setRowCount(int(items.size()));
    const Qt::Alignment rA = Qt::AlignRight | Qt::AlignVCenter;
    const QVector<Qt::Alignment> aligns{Qt::AlignLeft | Qt::AlignVCenter, rA, rA, rA, rA, rA, rA, rA};
    for (int r = 0; r < int(items.size()); ++r) {
        const auto &b = items.at(r);
        setRowValues(bpTable_, r, QStringList{
            b.bpName, numText(b.dataLogicalReads), numText(b.dataPhysicalReads),
            numText(b.indexLogicalReads), numText(b.indexPhysicalReads),
            QStringLiteral("%1%").arg(fixedText(b.dataHitRatioPct)),
            QStringLiteral("%1%").arg(fixedText(b.indexHitRatioPct)),
            QStringLiteral("%1%").arg(fixedText(b.overallHitRatioPct))
        }, aligns);
    }
}

void Db2ToolsDialog::populateLockWaitsTable(const QVector<Db2LockWaitInfo> &items) {
    lockTable_->setRowCount(int(items.size()));
    const Qt::Alignment lA = Qt::AlignLeft | Qt::AlignVCenter;
    const Qt::Alignment rA = Qt::AlignRight | Qt::AlignVCenter;
    const QVector<Qt::Alignment> aligns{rA, rA, Qt::AlignCenter, Qt::AlignCenter, Qt::AlignCenter, lA, lA, rA, lA};
    for (int r = 0; r < int(items.size()); ++r) {
        const auto &lw = items.at(r);
        setRowValues(lockTable_, r, QStringList{
            numText(lw.agentId), numText(lw.agentIdHoldingLk),
            lw.lockMode, lw.lockModeRequested, lw.lockObjectType,
            lw.tabSchema, lw.tabName, numText(lw.lockWaitElapsedMs), lw.reqAuthId
        }, aligns);
    }
}

void Db2ToolsDialog::populateConnectionsTable(const QVector<Db2ConnectionInfo> &items) {
    connTable_->setRowCount(int(items.size()));
    const Qt::Alignment lA = Qt::AlignLeft | Qt::AlignVCenter;
    const Qt::Alignment rA = Qt::AlignRight | Qt::AlignVCenter;
    const QVector<Qt::Alignment> aligns{rA, lA, lA, lA, rA, rA, rA, rA, lA};
    for (int r = 0; r < int(items.size()); ++r) {
        const auto &c = items.at(r);
        setRowValues(connTable_, r, QStringList{
            numText(c.applicationHandle), c.applicationName, c.sessionAuthId,
            c.clientHost, numText(c.clientPid), numText(c.rowsRead),
            numText(c.rowsReturned), numText(c.totalCpuTime), c.connectionStartTime
        }, aligns);
    }
}

void Db2ToolsDialog::populateMaintTable(const QVector<Db2TableMaintenanceInfo> &items) {
    maintTable_->setRowCount(int(items.size()));
    const Qt::Alignment lA = Qt::AlignLeft | Qt::AlignVCenter;
    const Qt::Alignment rA = Qt::AlignRight | Qt::AlignVCenter;
    const QVector<Qt::Alignment> aligns{lA, lA, rA, rA, rA, rA, lA, Qt::AlignCenter};
    for (int r = 0; r < int(items.size()); ++r) {
        const auto &m = items.at(r);
        QStringList advice;
        if (m.needsRunstats)
            advice.append(QStringLiteral("RUNSTATS"));
        if (m.needsReorg)
            advice.append(QStringLiteral("REORG"));
        setRowValues(maintTable_, r, QStringList{
            m.tabSchema, m.tabName, numText(m.card), numText(m.npages),
            numText(m.overflow), QStringLiteral("%1%").arg(fixedText(m.overflowRatioPct)),
            m.statsTime.isEmpty() ? trText(QStringLiteral("从未统计")) : m.statsTime,
            advice.isEmpty() ? trText(QStringLiteral("正常")) : advice.join(QStringLiteral(" + "))
        }, aligns);
    }
}

void Db2ToolsDialog::populateBackupHistoryTable(const QVector<Db2BackupHistoryEntry> &items) {
    historyTable_->setRowCount(int(items.size()));
    const Qt::Alignment lA = Qt::AlignLeft | Qt::AlignVCenter;
    const QVector<Qt::Alignment> aligns{lA, lA, Qt::AlignCenter, Qt::AlignCenter, Qt::AlignCenter, Qt::AlignCenter, lA, Qt::AlignRight | Qt::AlignVCenter};
    for (int r = 0; r < int(items.size()); ++r) {
        const auto &h = items.at(r);
        setRowValues(historyTable_, r, QStringList{
            h.startTime, h.endTime, h.operation, h.operationType,
            h.objType, h.devType, h.location, numText(h.sqlCode)
        }, aligns);
    }
}

} // namespace quesail::ui
