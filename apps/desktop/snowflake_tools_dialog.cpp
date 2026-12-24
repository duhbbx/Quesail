// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "snowflake_tools_dialog.hpp"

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
    if (bytes <= 0) return QStringLiteral("0 B");
    const double kb = double(bytes) / 1024.0;
    if (kb < 1024.0) return QStringLiteral("%1 KB").arg(QString::number(kb, 'f', 1));
    const double mb = kb / 1024.0;
    if (mb < 1024.0) return QStringLiteral("%1 MB").arg(QString::number(mb, 'f', 2));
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
    if (!title.isEmpty()) layout->addWidget(makeSectionTitle(title, card));
    return layout;
}

TextInput *makeTextInput(QWidget *parent, const QString &placeholder = {}, const QString &initial = {}) {
    auto *input = new TextInput(parent);
    if (!placeholder.isEmpty()) input->setPlaceholderText(placeholder);
    if (!initial.isEmpty()) input->setText(initial);
    return input;
}

NumberInput *makeNumberInput(QWidget *parent, int minVal, int maxVal, int value) {
    auto *spin = new NumberInput(parent);
    spin->setRange(minVal, maxVal);
    spin->setValue(value);
    return spin;
}

PushButton *makeActionBtn(const QString &text, QWidget *parent, const QString &objectName = {}, bool primary = false) {
    auto *btn = new PushButton(text, parent);
    if (!objectName.isEmpty()) btn->setObjectName(objectName);
    if (primary) btn->setProperty("primary", true);
    return btn;
}

Select *makeObjectTypeSelect(QWidget *parent) {
    auto *sel = new Select(parent);
    sel->addItem(QStringLiteral("TABLE"), QStringLiteral("TABLE"));
    sel->addItem(QStringLiteral("SCHEMA"), QStringLiteral("SCHEMA"));
    sel->addItem(QStringLiteral("DATABASE"), QStringLiteral("DATABASE"));
    return sel;
}

void setRowValues(QTableWidget *table, int row, const QStringList &values, const QVector<Qt::Alignment> &aligns = {}) {
    for (int c = 0; c < int(values.size()); ++c) {
        const Qt::Alignment align = (c < int(aligns.size())) ? aligns.at(c) : (Qt::AlignLeft | Qt::AlignVCenter);
        table->setItem(row, c, makeTextItem(values.at(c), align));
    }
}

QString numText(qint64 value) { return QString::number(value); }
QString fixedText(double value, int prec = 4) { return QString::number(value, 'f', prec); }

QString connectionSubtitle(const ConnectionProfile &profile) {
    const QString host = profile.host.trimmed().isEmpty() ? QStringLiteral("snowflake") : profile.host.trimmed();
    const QString db = profile.database.trimmed().isEmpty() ? QStringLiteral("PUBLIC") : profile.database.trimmed();
    const QString user = profile.user.trimmed().isEmpty() ? QStringLiteral("-") : profile.user.trimmed();
    const QString name = profile.name.trimmed().isEmpty() ? host : profile.name.trimmed();
    return QStringLiteral("%1  ·  %2  ·  %3  ·  %4").arg(name, host, user, db);
}

QString formatQueryResultSummary(const QueryResult &res) {
    if (res.cancelled) return trText(QStringLiteral("操作已取消"));
    if (!res.error.isEmpty()) return trText(QStringLiteral("执行失败：%1")).arg(res.error);
    return trText(QStringLiteral("执行成功（影响行数：%1，返回行数：%2，耗时：%3 ms）"))
        .arg(res.affectedRows).arg(int(res.rows.size())).arg(res.elapsedMs);
}

QString formatResultPreview(const QueryResult &res) {
    QStringList lines;
    if (!res.columns.isEmpty()) lines.append(res.columns.join(QStringLiteral(" | ")));
    const int maxPreviewRows = std::min(int(res.rows.size()), 50);
    for (int r = 0; r < maxPreviewRows; ++r) {
        const auto &row = res.rows.at(r);
        QStringList cells;
        cells.reserve(int(row.size()));
        for (int c = 0; c < int(row.size()); ++c) cells.append(row.at(c).toString());
        lines.append(cells.join(QStringLiteral(" | ")));
    }
    if (int(res.rows.size()) > maxPreviewRows) {
        lines.append(trText(QStringLiteral("已截断显示前 %1 行，共 %2 行")).arg(maxPreviewRows).arg(int(res.rows.size())));
    }
    return lines.join(QLatin1Char('\n'));
}

void selectComboData(Select *select, const QString &dataValue) {
    if (!select) return;
    const QString upper = dataValue.trimmed().toUpper();
    for (int i = 0; i < select->count(); ++i) {
        if (select->itemData(i).toString().toUpper() == upper || select->itemText(i).toUpper() == upper) {
            select->setCurrentIndex(i);
            return;
        }
    }
}

} // namespace

SnowflakeToolsDialog::SnowflakeToolsDialog(const ConnectionProfile &profile, QWidget *parent)
    : Dialog(parent), profile_(profile) {
    setAttribute(Qt::WA_DeleteOnClose, true);
    setObjectName(QStringLiteral("snowflakeToolsDialog"));
    setWindowTitle(trText(QStringLiteral("Snowflake DBA 工具箱")));
    resize(1020, 700);
    setMinimumSize(860, 580);

    buildUi();
    applyTheme(this);
    bindThemeRefresh(this, [this] { refreshThemeStyles(); });
    refreshThemeStyles();
    setStatusMessage(trText(QStringLiteral("就绪")));
}

SnowflakeToolsDialog::~SnowflakeToolsDialog() {
    if (activeCancel_) activeCancel_->store(true);
}

void SnowflakeToolsDialog::buildUi() {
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
    sidebar_->setObjectName(QStringLiteral("snowflakeSidebar"));
    sidebar_->setFixedWidth(188);
    sidebar_->addItems(QStringList{
        trText(QStringLiteral("Warehouse 与算力计量")),
        trText(QStringLiteral("查询历史与慢 SQL")),
        trText(QStringLiteral("Time Travel 与恢复")),
        trText(QStringLiteral("Stage / Snowpipe / Task"))
    });
    topLayout->addWidget(sidebar_);

    pages_ = new QStackedWidget(topPane);
    pages_->setObjectName(QStringLiteral("snowflakePages"));
    pages_->addWidget(buildWarehousePage());
    pages_->addWidget(buildQueryHistoryPage());
    pages_->addWidget(buildTimeTravelPage());
    pages_->addWidget(buildPipelinePage());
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

QFrame *SnowflakeToolsDialog::makeCard(QWidget *parent) {
    auto *card = new QFrame(parent);
    styleCardPanel(card);
    cards_.append(card);
    return card;
}

QWidget *SnowflakeToolsDialog::wrapInScrollPage(QWidget *content) {
    auto *scroll = new QScrollArea(pages_);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    scroll->setWidget(content);
    return scroll;
}

QTableWidget *SnowflakeToolsDialog::makeStyledTable(const QStringList &headers,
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

QWidget *SnowflakeToolsDialog::buildHeaderCard() {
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
    auto *title = new QLabel(trText(QStringLiteral("Snowflake DBA 工具箱")), card);
    applyRelativeFont(title, 3, true);
    textCol->addWidget(title);

    auto *subtitle = new QLabel(connectionSubtitle(profile_), card);
    subtitle->setProperty("i18nSkip", true);
    subtitle->setProperty("muted", true);
    textCol->addWidget(subtitle);
    layout->addLayout(textCol, 1);

    auto *engineBadge = makeBadgeLabel(QStringLiteral("Snowflake"), QStringLiteral("info"), card);
    engineBadge->setProperty("i18nSkip", true);
    layout->addWidget(engineBadge);

    statusBadge_ = makeBadgeLabel(trText(QStringLiteral("就绪")), QStringLiteral("default"), card);
    statusBadge_->setObjectName(QStringLiteral("snowflakeStatusBadge"));
    layout->addWidget(statusBadge_);

    refreshStatusBtn_ = makeActionBtn(trText(QStringLiteral("刷新状态")), card, QStringLiteral("snowflakeRefreshStatusBtn"));
    connect(refreshStatusBtn_, &PushButton::clicked, this, [this] { onRefreshStatus(); });
    layout->addWidget(refreshStatusBtn_);
    return card;
}

QWidget *SnowflakeToolsDialog::buildWarehousePage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(0, 0, 4, 0);
    pageLayout->setSpacing(12);

    auto *whCard = makeCard(container);
    auto *whLayout = makeCardLayout(whCard, trText(QStringLiteral("Warehouse 列表 (SHOW WAREHOUSES)")));
    auto *whToolbar = new QHBoxLayout();
    whLikeInput_ = makeTextInput(whCard, trText(QStringLiteral("名称匹配（可选，如 COMPUTE_%）")));
    auto *whPreviewBtn = makeActionBtn(trText(QStringLiteral("预览 SQL")), whCard, QStringLiteral("snowflakePreviewWarehousesBtn"));
    whLoadBtn_ = makeActionBtn(trText(QStringLiteral("加载列表")), whCard, {}, true);
    connect(whPreviewBtn, &PushButton::clicked, this, [this] { previewWarehousesSql(); });
    connect(whLoadBtn_, &PushButton::clicked, this, [this] { onLoadWarehouses(); });
    whToolbar->addWidget(new QLabel(trText(QStringLiteral("过滤模式")), whCard));
    whToolbar->addWidget(whLikeInput_, 1);
    whToolbar->addWidget(whPreviewBtn);
    whToolbar->addWidget(whLoadBtn_);
    whLayout->addLayout(whToolbar);

    whTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("名称")), trText(QStringLiteral("状态")),
                    trText(QStringLiteral("规格")), trText(QStringLiteral("类型")),
                    trText(QStringLiteral("集群范围")), trText(QStringLiteral("运行/排队")),
                    trText(QStringLiteral("自动挂起(秒)")), trText(QStringLiteral("自动恢复")),
                    trText(QStringLiteral("所有者")), trText(QStringLiteral("备注"))},
        QVector<int>{140, 88, 90, 90, 80, 84, 96, 72, 110, 140}, QStringLiteral("snowflakeWarehousesTable"), whCard);
    whTable_->setMinimumHeight(160);
    connect(whTable_, &QTableWidget::itemSelectionChanged, this, [this] {
        const int row = whTable_->currentRow();
        if (row >= 0 && row < int(whEntries_.size())) {
            const auto &wh = whEntries_.at(row);
            alterWhNameInput_->setText(wh.name);
            selectComboData(alterWhSizeSelect_, wh.size);
            meterWhInput_->setText(wh.name);
        }
    });
    whLayout->addWidget(whTable_);
    pageLayout->addWidget(whCard);

    auto *alterCard = makeCard(container);
    auto *alterLayout = makeCardLayout(alterCard, trText(QStringLiteral("Warehouse 控制与扩缩容")));
    auto *alterForm = new QFormLayout();
    alterForm->setSpacing(8);
    alterWhNameInput_ = makeTextInput(alterCard, QStringLiteral("COMPUTE_WH"));
    alterWhSizeSelect_ = new Select(alterCard);
    alterWhSizeSelect_->setObjectName(QStringLiteral("snowflakeWhSizeSelect"));
    alterWhSizeSelect_->addItems(QStringList{
        QStringLiteral("XSMALL"), QStringLiteral("SMALL"), QStringLiteral("MEDIUM"),
        QStringLiteral("LARGE"), QStringLiteral("XLARGE"), QStringLiteral("2XLARGE"),
        QStringLiteral("3XLARGE"), QStringLiteral("4XLARGE"), QStringLiteral("5XLARGE"),
        QStringLiteral("6XLARGE")});
    alterWhIfExistsCheck_ = new CheckBox(trText(QStringLiteral("附加 IF EXISTS 子句")), alterCard);
    alterForm->addRow(trText(QStringLiteral("Warehouse 名称")), alterWhNameInput_);
    alterForm->addRow(trText(QStringLiteral("目标规格")), alterWhSizeSelect_);
    alterForm->addRow(QString{}, alterWhIfExistsCheck_);
    alterLayout->addLayout(alterForm);

    auto *alterBtns = new QHBoxLayout();
    alterBtns->addStretch(1);
    auto *alterPreviewBtn = makeActionBtn(trText(QStringLiteral("预览改配 SQL")), alterCard, QStringLiteral("snowflakePreviewAlterWhBtn"));
    alterWhSuspendBtn_ = makeActionBtn(trText(QStringLiteral("挂起 (SUSPEND)")), alterCard);
    alterWhResumeBtn_ = makeActionBtn(trText(QStringLiteral("恢复 (RESUME)")), alterCard);
    alterWhResizeBtn_ = makeActionBtn(trText(QStringLiteral("调整规格")), alterCard, {}, true);
    connect(alterPreviewBtn, &PushButton::clicked, this, [this] { previewAlterWarehouseSql(QStringLiteral("SET_SIZE")); });
    connect(alterWhSuspendBtn_, &PushButton::clicked, this, [this] { onExecuteAlterWarehouse(QStringLiteral("SUSPEND")); });
    connect(alterWhResumeBtn_, &PushButton::clicked, this, [this] { onExecuteAlterWarehouse(QStringLiteral("RESUME")); });
    connect(alterWhResizeBtn_, &PushButton::clicked, this, [this] { onExecuteAlterWarehouse(QStringLiteral("SET_SIZE")); });
    alterBtns->addWidget(alterPreviewBtn);
    alterBtns->addWidget(alterWhSuspendBtn_);
    alterBtns->addWidget(alterWhResumeBtn_);
    alterBtns->addWidget(alterWhResizeBtn_);
    alterLayout->addLayout(alterBtns);
    pageLayout->addWidget(alterCard);

    auto *meterCard = makeCard(container);
    auto *meterLayout = makeCardLayout(meterCard, trText(QStringLiteral("算力计量历史 (ACCOUNT_USAGE.WAREHOUSE_METERING_HISTORY)")));
    auto *meterBar = new QHBoxLayout();
    meterWhInput_ = makeTextInput(meterCard, trText(QStringLiteral("全部 Warehouse（可选）")));
    meterDaysSpin_ = makeNumberInput(meterCard, 1, 365, 7);
    meterLimitSpin_ = makeNumberInput(meterCard, 1, 500, 200);
    auto *meterPreviewBtn = makeActionBtn(trText(QStringLiteral("预览 SQL")), meterCard, QStringLiteral("snowflakePreviewMeteringBtn"));
    meterLoadBtn_ = makeActionBtn(trText(QStringLiteral("查询计量")), meterCard, {}, true);
    connect(meterPreviewBtn, &PushButton::clicked, this, [this] { previewMeteringSql(); });
    connect(meterLoadBtn_, &PushButton::clicked, this, [this] { onLoadMetering(); });
    meterBar->addWidget(new QLabel(QStringLiteral("Warehouse"), meterCard));
    meterBar->addWidget(meterWhInput_, 1);
    meterBar->addWidget(new QLabel(trText(QStringLiteral("天数")), meterCard));
    meterBar->addWidget(meterDaysSpin_);
    meterBar->addWidget(new QLabel(trText(QStringLiteral("条数")), meterCard));
    meterBar->addWidget(meterLimitSpin_);
    meterBar->addWidget(meterPreviewBtn);
    meterBar->addWidget(meterLoadBtn_);
    meterLayout->addLayout(meterBar);

    meterTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("开始时间")), trText(QStringLiteral("结束时间")),
                    QStringLiteral("Warehouse"), trText(QStringLiteral("总 Credits")),
                    trText(QStringLiteral("计算 Credits")), trText(QStringLiteral("云服务 Credits"))},
        QVector<int>{160, 160, 150, 110, 110, 110}, QStringLiteral("snowflakeMeteringTable"), meterCard);
    meterTable_->setMinimumHeight(150);
    meterLayout->addWidget(meterTable_);
    pageLayout->addWidget(meterCard);
    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *SnowflakeToolsDialog::buildQueryHistoryPage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(0, 0, 4, 0);
    pageLayout->setSpacing(12);

    auto *qhCard = makeCard(container);
    auto *qhLayout = makeCardLayout(qhCard, trText(QStringLiteral("查询历史与慢 SQL (INFORMATION_SCHEMA.QUERY_HISTORY)")));
    auto *filterRow1 = new QHBoxLayout();
    qhWhInput_ = makeTextInput(qhCard, trText(QStringLiteral("Warehouse（可选）")));
    qhUserInput_ = makeTextInput(qhCard, trText(QStringLiteral("用户名（可选）")));
    filterRow1->addWidget(new QLabel(QStringLiteral("Warehouse"), qhCard));
    filterRow1->addWidget(qhWhInput_, 1);
    filterRow1->addWidget(new QLabel(trText(QStringLiteral("用户")), qhCard));
    filterRow1->addWidget(qhUserInput_, 1);
    qhLayout->addLayout(filterRow1);

    auto *filterRow2 = new QHBoxLayout();
    qhMinElapsedSpin_ = new DecimalInput(qhCard);
    qhMinElapsedSpin_->setRange(0.0, 86400000.0);
    qhMinElapsedSpin_->setDecimals(0);
    qhMinElapsedSpin_->setSingleStep(500.0);
    qhHoursSpin_ = makeNumberInput(qhCard, 1, 168, 24);
    qhLimitSpin_ = makeNumberInput(qhCard, 1, 500, 100);
    auto *qhPreviewBtn = makeActionBtn(trText(QStringLiteral("预览 SQL")), qhCard, QStringLiteral("snowflakePreviewQueryHistoryBtn"));
    qhLoadBtn_ = makeActionBtn(trText(QStringLiteral("查询历史")), qhCard, {}, true);
    connect(qhPreviewBtn, &PushButton::clicked, this, [this] { previewQueryHistorySql(); });
    connect(qhLoadBtn_, &PushButton::clicked, this, [this] { onLoadQueryHistory(); });
    filterRow2->addWidget(new QLabel(trText(QStringLiteral("最小耗时(ms)")), qhCard));
    filterRow2->addWidget(qhMinElapsedSpin_);
    filterRow2->addWidget(new QLabel(trText(QStringLiteral("回溯小时")), qhCard));
    filterRow2->addWidget(qhHoursSpin_);
    filterRow2->addWidget(new QLabel(trText(QStringLiteral("条数")), qhCard));
    filterRow2->addWidget(qhLimitSpin_);
    filterRow2->addStretch(1);
    filterRow2->addWidget(qhPreviewBtn);
    filterRow2->addWidget(qhLoadBtn_);
    qhLayout->addLayout(filterRow2);

    qhTable_ = makeStyledTable(
        QStringList{QStringLiteral("Query ID"), trText(QStringLiteral("状态")),
                    trText(QStringLiteral("耗时(ms)")), trText(QStringLiteral("扫描字节")),
                    trText(QStringLiteral("返回行")), QStringLiteral("Warehouse"),
                    trText(QStringLiteral("用户")), trText(QStringLiteral("开始时间")),
                    trText(QStringLiteral("SQL 文本"))},
        QVector<int>{170, 88, 90, 96, 80, 120, 96, 140, 220}, QStringLiteral("snowflakeQueryHistoryTable"), qhCard);
    qhTable_->setMinimumHeight(230);
    connect(qhTable_, &QTableWidget::itemSelectionChanged, this, [this] {
        const int row = qhTable_->currentRow();
        if (row >= 0 && row < int(qhEntries_.size())) cancelQueryIdInput_->setText(qhEntries_.at(row).queryId);
    });
    qhLayout->addWidget(qhTable_);
    pageLayout->addWidget(qhCard);

    auto *cancelCard = makeCard(container);
    auto *cancelLayout = makeCardLayout(cancelCard, trText(QStringLiteral("取消运行中查询 (SYSTEM$CANCEL_QUERY)")));
    auto *cancelRow = new QHBoxLayout();
    cancelQueryIdInput_ = makeTextInput(cancelCard, QStringLiteral("01b2c3d4-0001-2345-0000-000123456789"));
    auto *cancelPreviewBtn = makeActionBtn(trText(QStringLiteral("预览 SQL")), cancelCard, QStringLiteral("snowflakePreviewCancelQueryBtn"));
    cancelQueryExecBtn_ = makeActionBtn(trText(QStringLiteral("取消查询")), cancelCard, {}, true);
    connect(cancelPreviewBtn, &PushButton::clicked, this, [this] { previewCancelQuerySql(); });
    connect(cancelQueryExecBtn_, &PushButton::clicked, this, [this] { onExecuteCancelQuery(); });
    cancelRow->addWidget(new QLabel(QStringLiteral("Query ID"), cancelCard));
    cancelRow->addWidget(cancelQueryIdInput_, 1);
    cancelRow->addWidget(cancelPreviewBtn);
    cancelRow->addWidget(cancelQueryExecBtn_);
    cancelLayout->addLayout(cancelRow);
    pageLayout->addWidget(cancelCard);
    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *SnowflakeToolsDialog::buildTimeTravelPage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(0, 0, 4, 0);
    pageLayout->setSpacing(12);
    const QString defaultDb = profile_.database.trimmed();

    auto *ttCard = makeCard(container);
    auto *ttLayout = makeCardLayout(ttCard, trText(QStringLiteral("Time Travel 历史快照查询 (AT / BEFORE)")));
    auto *ttForm = new QFormLayout();
    ttForm->setSpacing(8);
    ttDbInput_ = makeTextInput(ttCard, {}, defaultDb);
    ttSchemaInput_ = makeTextInput(ttCard, QStringLiteral("PUBLIC"));
    ttTableInput_ = makeTextInput(ttCard, QStringLiteral("ORDERS"));
    ttModeSelect_ = new Select(ttCard);
    ttModeSelect_->addItem(trText(QStringLiteral("OFFSET（相对秒数，如 -300）")), QStringLiteral("OFFSET"));
    ttModeSelect_->addItem(trText(QStringLiteral("TIMESTAMP（时间戳）")), QStringLiteral("TIMESTAMP"));
    ttModeSelect_->addItem(trText(QStringLiteral("STATEMENT（Query ID 之前）")), QStringLiteral("STATEMENT"));
    ttValueInput_ = makeTextInput(ttCard, QStringLiteral("-300"));
    ttLimitSpin_ = makeNumberInput(ttCard, 1, 500, 50);
    ttForm->addRow(trText(QStringLiteral("数据库")), ttDbInput_);
    ttForm->addRow(QStringLiteral("Schema"), ttSchemaInput_);
    ttForm->addRow(trText(QStringLiteral("表名")), ttTableInput_);
    ttForm->addRow(trText(QStringLiteral("定位模式")), ttModeSelect_);
    ttForm->addRow(trText(QStringLiteral("定位参数")), ttValueInput_);
    ttForm->addRow(trText(QStringLiteral("最大行数")), ttLimitSpin_);
    ttLayout->addLayout(ttForm);

    auto *ttBtns = new QHBoxLayout();
    ttBtns->addStretch(1);
    auto *ttPreviewBtn = makeActionBtn(trText(QStringLiteral("预览 SQL")), ttCard, QStringLiteral("snowflakePreviewTimeTravelBtn"));
    ttRunBtn_ = makeActionBtn(trText(QStringLiteral("执行快照查询")), ttCard, {}, true);
    connect(ttPreviewBtn, &PushButton::clicked, this, [this] { previewTimeTravelSelectSql(); });
    connect(ttRunBtn_, &PushButton::clicked, this, [this] { onExecuteTimeTravelSelect(); });
    ttBtns->addWidget(ttPreviewBtn);
    ttBtns->addWidget(ttRunBtn_);
    ttLayout->addLayout(ttBtns);
    pageLayout->addWidget(ttCard);

    auto *undropCard = makeCard(container);
    auto *undropLayout = makeCardLayout(undropCard, trText(QStringLiteral("对象恢复 (UNDROP TABLE / SCHEMA / DATABASE)")));
    auto *undropForm = new QFormLayout();
    undropForm->setSpacing(8);
    undropTypeSelect_ = makeObjectTypeSelect(undropCard);
    undropDbInput_ = makeTextInput(undropCard, {}, defaultDb);
    undropSchemaInput_ = makeTextInput(undropCard, QStringLiteral("PUBLIC"));
    undropNameInput_ = makeTextInput(undropCard, QStringLiteral("ORDERS"));
    undropForm->addRow(trText(QStringLiteral("对象类型")), undropTypeSelect_);
    undropForm->addRow(trText(QStringLiteral("数据库")), undropDbInput_);
    undropForm->addRow(QStringLiteral("Schema"), undropSchemaInput_);
    undropForm->addRow(trText(QStringLiteral("对象名")), undropNameInput_);
    undropLayout->addLayout(undropForm);

    auto *undropBtns = new QHBoxLayout();
    undropBtns->addStretch(1);
    auto *undropPreviewBtn = makeActionBtn(trText(QStringLiteral("预览 SQL")), undropCard, QStringLiteral("snowflakePreviewUndropBtn"));
    undropExecBtn_ = makeActionBtn(trText(QStringLiteral("执行 UNDROP")), undropCard, {}, true);
    connect(undropPreviewBtn, &PushButton::clicked, this, [this] { previewUndropSql(); });
    connect(undropExecBtn_, &PushButton::clicked, this, [this] { onExecuteUndrop(); });
    undropBtns->addWidget(undropPreviewBtn);
    undropBtns->addWidget(undropExecBtn_);
    undropLayout->addLayout(undropBtns);
    pageLayout->addWidget(undropCard);

    auto *cloneCard = makeCard(container);
    auto *cloneLayout = makeCardLayout(cloneCard, trText(QStringLiteral("零拷贝克隆 (CREATE CLONE)")));
    auto *cloneForm = new QFormLayout();
    cloneForm->setSpacing(8);
    cloneTypeSelect_ = makeObjectTypeSelect(cloneCard);
    cloneTargetDbInput_ = makeTextInput(cloneCard, {}, defaultDb);
    cloneTargetSchemaInput_ = makeTextInput(cloneCard, QStringLiteral("PUBLIC"));
    cloneTargetNameInput_ = makeTextInput(cloneCard, QStringLiteral("ORDERS_BACKUP"));
    cloneSourceDbInput_ = makeTextInput(cloneCard, {}, defaultDb);
    cloneSourceSchemaInput_ = makeTextInput(cloneCard, QStringLiteral("PUBLIC"));
    cloneSourceNameInput_ = makeTextInput(cloneCard, QStringLiteral("ORDERS"));
    cloneTtModeSelect_ = new Select(cloneCard);
    cloneTtModeSelect_->addItem(trText(QStringLiteral("无（当前状态）")), QStringLiteral("NONE"));
    cloneTtModeSelect_->addItem(QStringLiteral("OFFSET"), QStringLiteral("OFFSET"));
    cloneTtModeSelect_->addItem(QStringLiteral("TIMESTAMP"), QStringLiteral("TIMESTAMP"));
    cloneTtModeSelect_->addItem(QStringLiteral("STATEMENT"), QStringLiteral("STATEMENT"));
    cloneTtValueInput_ = makeTextInput(cloneCard, trText(QStringLiteral("可选，如 -600")));
    cloneForm->addRow(trText(QStringLiteral("对象类型")), cloneTypeSelect_);
    cloneForm->addRow(trText(QStringLiteral("目标数据库")), cloneTargetDbInput_);
    cloneForm->addRow(trText(QStringLiteral("目标 Schema")), cloneTargetSchemaInput_);
    cloneForm->addRow(trText(QStringLiteral("目标对象名")), cloneTargetNameInput_);
    cloneForm->addRow(trText(QStringLiteral("源数据库")), cloneSourceDbInput_);
    cloneForm->addRow(trText(QStringLiteral("源 Schema")), cloneSourceSchemaInput_);
    cloneForm->addRow(trText(QStringLiteral("源对象名")), cloneSourceNameInput_);
    cloneForm->addRow(trText(QStringLiteral("Time Travel")), cloneTtModeSelect_);
    cloneForm->addRow(trText(QStringLiteral("快照参数")), cloneTtValueInput_);
    cloneLayout->addLayout(cloneForm);

    auto *cloneBtns = new QHBoxLayout();
    cloneBtns->addStretch(1);
    auto *clonePreviewBtn = makeActionBtn(trText(QStringLiteral("预览 SQL")), cloneCard, QStringLiteral("snowflakePreviewCloneBtn"));
    cloneExecBtn_ = makeActionBtn(trText(QStringLiteral("执行克隆")), cloneCard, {}, true);
    connect(clonePreviewBtn, &PushButton::clicked, this, [this] { previewCloneSql(); });
    connect(cloneExecBtn_, &PushButton::clicked, this, [this] { onExecuteClone(); });
    cloneBtns->addWidget(clonePreviewBtn);
    cloneBtns->addWidget(cloneExecBtn_);
    cloneLayout->addLayout(cloneBtns);
    pageLayout->addWidget(cloneCard);
    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *SnowflakeToolsDialog::buildPipelinePage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(0, 0, 4, 0);
    pageLayout->setSpacing(12);

    auto *scopeCard = makeCard(container);
    auto *scopeLayout = new QHBoxLayout(scopeCard);
    scopeLayout->setContentsMargins(16, 12, 16, 12);
    scopeLayout->setSpacing(10);
    pipeDbInput_ = makeTextInput(scopeCard, trText(QStringLiteral("全部数据库（可选）")), profile_.database.trimmed());
    pipeSchemaInput_ = makeTextInput(scopeCard, trText(QStringLiteral("全部 Schema（可选）")));
    scopeLayout->addWidget(new QLabel(trText(QStringLiteral("作用域数据库")), scopeCard));
    scopeLayout->addWidget(pipeDbInput_, 1);
    scopeLayout->addWidget(new QLabel(QStringLiteral("Schema"), scopeCard));
    scopeLayout->addWidget(pipeSchemaInput_, 1);
    pageLayout->addWidget(scopeCard);

    auto *stagesCard = makeCard(container);
    auto *stagesLayout = makeCardLayout(stagesCard);
    auto *stagesHeader = new QHBoxLayout();
    stagesHeader->addWidget(makeSectionTitle(trText(QStringLiteral("Stage 列表 (SHOW STAGES)")), stagesCard));
    stagesHeader->addStretch(1);
    auto *stagesPreviewBtn = makeActionBtn(trText(QStringLiteral("预览 SQL")), stagesCard, QStringLiteral("snowflakePreviewStagesBtn"));
    stagesLoadBtn_ = makeActionBtn(trText(QStringLiteral("加载 Stage")), stagesCard, {}, true);
    connect(stagesPreviewBtn, &PushButton::clicked, this, [this] { previewStagesSql(); });
    connect(stagesLoadBtn_, &PushButton::clicked, this, [this] { onLoadStages(); });
    stagesHeader->addWidget(stagesPreviewBtn);
    stagesHeader->addWidget(stagesLoadBtn_);
    stagesLayout->addLayout(stagesHeader);
    stagesTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("名称")), trText(QStringLiteral("库/Schema")),
                    trText(QStringLiteral("类型")), QStringLiteral("URL"),
                    trText(QStringLiteral("云/区域")), trText(QStringLiteral("存储集成")),
                    trText(QStringLiteral("所有者")), trText(QStringLiteral("备注"))},
        QVector<int>{130, 140, 88, 190, 110, 130, 100, 120}, QStringLiteral("snowflakeStagesTable"), stagesCard);
    stagesTable_->setMinimumHeight(140);
    stagesLayout->addWidget(stagesTable_);
    pageLayout->addWidget(stagesCard);

    auto *pipesCard = makeCard(container);
    auto *pipesLayout = makeCardLayout(pipesCard);
    auto *pipesHeader = new QHBoxLayout();
    pipesHeader->addWidget(makeSectionTitle(trText(QStringLiteral("Snowpipe 列表 (SHOW PIPES)")), pipesCard));
    pipesHeader->addStretch(1);
    auto *pipesPreviewBtn = makeActionBtn(trText(QStringLiteral("预览 SQL")), pipesCard, QStringLiteral("snowflakePreviewPipesBtn"));
    pipesLoadBtn_ = makeActionBtn(trText(QStringLiteral("加载 Pipe")), pipesCard, {}, true);
    connect(pipesPreviewBtn, &PushButton::clicked, this, [this] { previewPipesSql(); });
    connect(pipesLoadBtn_, &PushButton::clicked, this, [this] { onLoadPipes(); });
    pipesHeader->addWidget(pipesPreviewBtn);
    pipesHeader->addWidget(pipesLoadBtn_);
    pipesLayout->addLayout(pipesHeader);
    pipesTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("名称")), trText(QStringLiteral("库/Schema")),
                    trText(QStringLiteral("所有者")), trText(QStringLiteral("通知通道")),
                    trText(QStringLiteral("定义")), trText(QStringLiteral("创建时间"))},
        QVector<int>{130, 140, 100, 200, 240, 140}, QStringLiteral("snowflakePipesTable"), pipesCard);
    pipesTable_->setMinimumHeight(140);
    pipesLayout->addWidget(pipesTable_);
    pageLayout->addWidget(pipesCard);

    auto *tasksCard = makeCard(container);
    auto *tasksLayout = makeCardLayout(tasksCard);
    auto *tasksHeader = new QHBoxLayout();
    tasksHeader->addWidget(makeSectionTitle(trText(QStringLiteral("Task 列表与启停控制 (SHOW / ALTER TASK)")), tasksCard));
    tasksHeader->addStretch(1);
    auto *tasksPreviewBtn = makeActionBtn(trText(QStringLiteral("预览 SQL")), tasksCard, QStringLiteral("snowflakePreviewTasksBtn"));
    tasksLoadBtn_ = makeActionBtn(trText(QStringLiteral("加载 Task")), tasksCard, {}, true);
    connect(tasksPreviewBtn, &PushButton::clicked, this, [this] { previewTasksSql(); });
    connect(tasksLoadBtn_, &PushButton::clicked, this, [this] { onLoadTasks(); });
    tasksHeader->addWidget(tasksPreviewBtn);
    tasksHeader->addWidget(tasksLoadBtn_);
    tasksLayout->addLayout(tasksHeader);
    tasksTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("名称")), trText(QStringLiteral("库/Schema")),
                    trText(QStringLiteral("状态")), QStringLiteral("Warehouse"),
                    trText(QStringLiteral("调度")), trText(QStringLiteral("前置任务")),
                    trText(QStringLiteral("所有者")), trText(QStringLiteral("定义"))},
        QVector<int>{130, 140, 88, 120, 140, 120, 100, 200}, QStringLiteral("snowflakeTasksTable"), tasksCard);
    tasksTable_->setMinimumHeight(150);
    connect(tasksTable_, &QTableWidget::itemSelectionChanged, this, [this] {
        const int row = tasksTable_->currentRow();
        if (row >= 0 && row < int(taskEntries_.size())) {
            const auto &t = taskEntries_.at(row);
            taskDbInput_->setText(t.databaseName);
            taskSchemaInput_->setText(t.schemaName);
            taskNameInput_->setText(t.name);
        }
    });
    tasksLayout->addWidget(tasksTable_);

    auto *taskCtrlRow = new QHBoxLayout();
    taskDbInput_ = makeTextInput(tasksCard, trText(QStringLiteral("数据库")));
    taskSchemaInput_ = makeTextInput(tasksCard, QStringLiteral("Schema"));
    taskNameInput_ = makeTextInput(tasksCard, trText(QStringLiteral("Task 名称")));
    auto *taskPreviewBtn = makeActionBtn(trText(QStringLiteral("预览启停 SQL")), tasksCard, QStringLiteral("snowflakePreviewAlterTaskBtn"));
    taskResumeBtn_ = makeActionBtn(trText(QStringLiteral("恢复 (RESUME)")), tasksCard, {}, true);
    taskSuspendBtn_ = makeActionBtn(trText(QStringLiteral("挂起 (SUSPEND)")), tasksCard);
    connect(taskPreviewBtn, &PushButton::clicked, this, [this] { previewAlterTaskSql(QStringLiteral("RESUME")); });
    connect(taskResumeBtn_, &PushButton::clicked, this, [this] { onExecuteAlterTask(QStringLiteral("RESUME")); });
    connect(taskSuspendBtn_, &PushButton::clicked, this, [this] { onExecuteAlterTask(QStringLiteral("SUSPEND")); });
    taskCtrlRow->addWidget(taskDbInput_, 1);
    taskCtrlRow->addWidget(taskSchemaInput_, 1);
    taskCtrlRow->addWidget(taskNameInput_, 1);
    taskCtrlRow->addWidget(taskPreviewBtn);
    taskCtrlRow->addWidget(taskResumeBtn_);
    taskCtrlRow->addWidget(taskSuspendBtn_);
    tasksLayout->addLayout(taskCtrlRow);
    pageLayout->addWidget(tasksCard);
    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *SnowflakeToolsDialog::buildConsoleCard() {
    auto *card = makeCard(this);
    auto *layout = new QVBoxLayout(card);
    layout->setContentsMargins(14, 10, 14, 10);
    layout->setSpacing(6);

    auto *header = new QHBoxLayout();
    auto *title = new QLabel(trText(QStringLiteral("执行日志与 SQL 预览")), card);
    applyRelativeFont(title, 0, true);
    header->addWidget(title);
    header->addStretch(1);
    auto *copyBtn = makeActionBtn(trText(QStringLiteral("复制")), card);
    auto *clearBtn = makeActionBtn(trText(QStringLiteral("清空")), card);
    connect(copyBtn, &PushButton::clicked, this, [this] {
        if (auto *cb = QApplication::clipboard()) cb->setText(consoleOutput_->toPlainText());
        setStatusMessage(trText(QStringLiteral("已复制到剪贴板")));
    });
    connect(clearBtn, &PushButton::clicked, this, [this] { consoleOutput_->clear(); });
    header->addWidget(copyBtn);
    header->addWidget(clearBtn);
    layout->addLayout(header);

    consoleOutput_ = new MultiLineInput(card);
    consoleOutput_->setObjectName(QStringLiteral("snowflakeConsole"));
    consoleOutput_->setReadOnly(true);
    consoleOutput_->setProperty("i18nSkip", true);
    consoleOutput_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    layout->addWidget(consoleOutput_, 1);
    return card;
}

QWidget *SnowflakeToolsDialog::buildFooterBar() {
    auto *bar = new QWidget(this);
    auto *layout = new QHBoxLayout(bar);
    layout->setContentsMargins(2, 0, 2, 0);
    layout->setSpacing(8);

    footerStatus_ = new SingleLineStatusLabel(bar);
    footerStatus_->setObjectName(QStringLiteral("snowflakeStatusLabel"));
    footerStatus_->setProperty("i18nSkip", true);
    layout->addWidget(footerStatus_, 1);

    cancelBtn_ = makeActionBtn(trText(QStringLiteral("取消任务")), bar);
    cancelBtn_->setEnabled(false);
    connect(cancelBtn_, &PushButton::clicked, this, [this] { cancelActiveTask(); });
    layout->addWidget(cancelBtn_);

    closeBtn_ = makeActionBtn(trText(QStringLiteral("关闭")), bar);
    connect(closeBtn_, &PushButton::clicked, this, &QDialog::close);
    layout->addWidget(closeBtn_);
    return bar;
}

void SnowflakeToolsDialog::refreshThemeStyles() {
    applyTheme(this);
    for (int i = 0; i < int(cards_.size()); ++i) {
        QFrame *card = cards_.at(i);
        if (!card) continue;
        styleCardPanel(card);
        if (auto *st = card->style()) {
            st->unpolish(card);
            st->polish(card);
        }
        card->update();
    }
}

void SnowflakeToolsDialog::switchToPage(int index) {
    if (sidebar_ && pages_ && index >= 0 && index < pages_->count()) {
        sidebar_->setCurrentRow(index);
        pages_->setCurrentIndex(index);
    }
}

int SnowflakeToolsDialog::currentPageIndex() const { return pages_ ? pages_->currentIndex() : -1; }
QString SnowflakeToolsDialog::consoleText() const { return consoleOutput_ ? consoleOutput_->toPlainText() : QString{}; }

void SnowflakeToolsDialog::setAlterWarehouseFormValues(const QString &warehouseName, const QString &size, bool ifExists) {
    if (alterWhNameInput_) alterWhNameInput_->setText(warehouseName);
    selectComboData(alterWhSizeSelect_, size);
    if (alterWhIfExistsCheck_) alterWhIfExistsCheck_->setChecked(ifExists);
}

void SnowflakeToolsDialog::setCancelQueryId(const QString &queryId) {
    if (cancelQueryIdInput_) cancelQueryIdInput_->setText(queryId);
}

void SnowflakeToolsDialog::setTimeTravelFormValues(
    const QString &database, const QString &schema, const QString &tableName,
    const QString &mode, const QString &value) {
    if (ttDbInput_) ttDbInput_->setText(database);
    if (ttSchemaInput_) ttSchemaInput_->setText(schema);
    if (ttTableInput_) ttTableInput_->setText(tableName);
    selectComboData(ttModeSelect_, mode);
    if (ttValueInput_) ttValueInput_->setText(value);
}

void SnowflakeToolsDialog::setUndropFormValues(
    const QString &objectType, const QString &database, const QString &schema, const QString &objectName) {
    selectComboData(undropTypeSelect_, objectType);
    if (undropDbInput_) undropDbInput_->setText(database);
    if (undropSchemaInput_) undropSchemaInput_->setText(schema);
    if (undropNameInput_) undropNameInput_->setText(objectName);
}

void SnowflakeToolsDialog::setCloneFormValues(
    const QString &objectType, const QString &targetDb, const QString &targetSchema, const QString &targetName,
    const QString &sourceDb, const QString &sourceSchema, const QString &sourceName,
    const QString &ttMode, const QString &ttValue) {
    selectComboData(cloneTypeSelect_, objectType);
    if (cloneTargetDbInput_) cloneTargetDbInput_->setText(targetDb);
    if (cloneTargetSchemaInput_) cloneTargetSchemaInput_->setText(targetSchema);
    if (cloneTargetNameInput_) cloneTargetNameInput_->setText(targetName);
    if (cloneSourceDbInput_) cloneSourceDbInput_->setText(sourceDb);
    if (cloneSourceSchemaInput_) cloneSourceSchemaInput_->setText(sourceSchema);
    if (cloneSourceNameInput_) cloneSourceNameInput_->setText(sourceName);
    if (!ttMode.isEmpty()) selectComboData(cloneTtModeSelect_, ttMode);
    if (cloneTtValueInput_) cloneTtValueInput_->setText(ttValue);
}

void SnowflakeToolsDialog::setAlterTaskFormValues(const QString &database, const QString &schema, const QString &taskName) {
    if (taskDbInput_) taskDbInput_->setText(database);
    if (taskSchemaInput_) taskSchemaInput_->setText(schema);
    if (taskNameInput_) taskNameInput_->setText(taskName);
}

void SnowflakeToolsDialog::appendConsole(const QString &text) {
    if (!consoleOutput_) return;
    if (!consoleOutput_->toPlainText().isEmpty()) consoleOutput_->appendPlainText(QString{});
    consoleOutput_->appendPlainText(text);
}

void SnowflakeToolsDialog::setStatusMessage(const QString &text, const QString &tone) {
    if (footerStatus_) {
        footerStatus_->setText(text);
        setStatusLabelTone(footerStatus_, tone);
    }
}

void SnowflakeToolsDialog::setHeaderBadge(const QString &text, const QString &kind) {
    if (!statusBadge_) return;
    statusBadge_->setText(text);
    statusBadge_->setProperty("badgeKind", kind);
    if (auto *st = statusBadge_->style()) {
        st->unpolish(statusBadge_);
        st->polish(statusBadge_);
    }
}

void SnowflakeToolsDialog::setBusy(bool busy, const QString &message) {
    busy_ = busy;
    if (cancelBtn_) cancelBtn_->setEnabled(busy);
    PushButton *const actionButtons[] = {
        refreshStatusBtn_, whLoadBtn_, alterWhSuspendBtn_, alterWhResumeBtn_,
        alterWhResizeBtn_, meterLoadBtn_, qhLoadBtn_, cancelQueryExecBtn_,
        ttRunBtn_, undropExecBtn_, cloneExecBtn_, stagesLoadBtn_,
        pipesLoadBtn_, tasksLoadBtn_, taskResumeBtn_, taskSuspendBtn_
    };
    for (PushButton *btn : actionButtons) {
        if (btn) btn->setEnabled(!busy);
    }
    if (busy) {
        setHeaderBadge(trText(QStringLiteral("执行中")), QStringLiteral("warning"));
        if (!message.isEmpty()) setStatusMessage(message);
    }
}

void SnowflakeToolsDialog::cancelActiveTask() {
    if (activeCancel_) {
        activeCancel_->store(true);
        setStatusMessage(trText(QStringLiteral("正在取消任务")), QStringLiteral("warning"));
    }
}

void SnowflakeToolsDialog::startWorker(
    const QString &taskLabel,
    std::function<void(const Cancellation &, QPointer<SnowflakeToolsDialog>)> task) {
    if (busy_) {
        setStatusMessage(trText(QStringLiteral("已有后台任务正在运行")), QStringLiteral("warning"));
        return;
    }
    activeCancel_ = cancellation();
    const Cancellation cancel = activeCancel_;
    QPointer<SnowflakeToolsDialog> self(this);
    setBusy(true, taskLabel);

    QThread *thread = QThread::create([cancel, self, task = std::move(task)] {
        try {
            task(cancel, self);
        } catch (const std::exception &e) {
            const QString err = QString::fromUtf8(e.what());
            if (!self.isNull()) {
                QMetaObject::invokeMethod(self.data(), [self, err] {
                    if (self.isNull()) return;
                    self->appendConsole(trText(QStringLiteral("任务异常：%1")).arg(err));
                    self->setHeaderBadge(trText(QStringLiteral("失败")), QStringLiteral("danger"));
                    self->setStatusMessage(err, QStringLiteral("danger"));
                    self->setBusy(false);
                }, Qt::QueuedConnection);
            }
        } catch (...) {
            if (!self.isNull()) {
                QMetaObject::invokeMethod(self.data(), [self] {
                    if (self.isNull()) return;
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

void SnowflakeToolsDialog::finishWorkerWithError(const QString &error) {
    appendConsole(error);
    setHeaderBadge(trText(QStringLiteral("失败")), QStringLiteral("danger"));
    setStatusMessage(error, QStringLiteral("danger"));
    setBusy(false);
}

void SnowflakeToolsDialog::runSqlAction(const QString &taskLabel, const QString &sql, const QString &okBadge) {
    appendConsole(sql);
    const ConnectionProfile prof = profile_;
    startWorker(taskLabel, [prof, sql, okBadge](const Cancellation &cancel, QPointer<SnowflakeToolsDialog> self) {
        const QueryResult res = executeSnowflakeDbaSql(prof, sql, cancel);
        if (self.isNull()) return;
        QMetaObject::invokeMethod(self.data(), [self, res, okBadge] {
            if (self.isNull()) return;
            const QString summary = formatQueryResultSummary(res);
            self->appendConsole(summary);
            if (!res.rows.isEmpty()) self->appendConsole(formatResultPreview(res));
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

void SnowflakeToolsDialog::runFetchSql(const QString &taskLabel,
                                       const QString &sqlComment,
                                       const QString &sql,
                                       int maxRows,
                                       std::function<void(const QueryResult &)> onSuccess) {
    appendConsole(QStringLiteral("-- %1\n%2").arg(sqlComment, sql));
    const ConnectionProfile prof = profile_;
    const QueryLimits limits{std::max(1, std::min(maxRows, 500)), 4 * 1024 * 1024, 32768};
    startWorker(taskLabel, [prof, sql, limits, onSuccess = std::move(onSuccess)](
                               const Cancellation &cancel, QPointer<SnowflakeToolsDialog> self) mutable {
        const QueryResult res = executeSnowflakeDbaSql(prof, sql, cancel, limits);
        if (self.isNull()) return;
        QMetaObject::invokeMethod(self.data(), [self, res, onSuccess = std::move(onSuccess)]() mutable {
            if (self.isNull()) return;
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

void SnowflakeToolsDialog::previewSqlText(const QString &comment, const QString &sql, const QString &statusMsg) {
    appendConsole(QStringLiteral("-- %1\n%2").arg(comment, sql));
    setStatusMessage(statusMsg);
}

void SnowflakeToolsDialog::runPreviewAction(const QString &comment,
                                            const QString &statusMsg,
                                            const std::function<QString()> &builder) {
    try {
        previewSqlText(comment, builder(), statusMsg);
    } catch (const std::exception &e) {
        const QString msg = QString::fromUtf8(e.what());
        appendConsole(trText(QStringLiteral("参数校验失败：%1")).arg(msg));
        setStatusMessage(msg, QStringLiteral("danger"));
    }
}

void SnowflakeToolsDialog::runBuilderAction(const QString &taskLabel,
                                            const QString &okBadge,
                                            const std::function<QString()> &builder) {
    try {
        runSqlAction(taskLabel, builder(), okBadge);
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void SnowflakeToolsDialog::runBuilderFetch(const QString &taskLabel,
                                           const QString &sqlComment,
                                           int maxRows,
                                           const std::function<QString()> &builder,
                                           std::function<void(const QueryResult &)> onSuccess) {
    try {
        runFetchSql(taskLabel, sqlComment, builder(), maxRows, std::move(onSuccess));
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void SnowflakeToolsDialog::previewWarehousesSql() {
    runPreviewAction(QStringLiteral("Show Warehouses"), trText(QStringLiteral("已生成 Warehouse 列表 SQL 预览")),
                     [this] { return buildSnowflakeDbaShowWarehousesSql(whLikeInput_->text()); });
}

void SnowflakeToolsDialog::previewMeteringSql() {
    runPreviewAction(QStringLiteral("Warehouse Metering History"), trText(QStringLiteral("已生成算力计量 SQL 预览")),
                     [this] { return buildSnowflakeDbaMeteringHistorySql(meterWhInput_->text(), meterDaysSpin_->value(), meterLimitSpin_->value()); });
}

void SnowflakeToolsDialog::previewAlterWarehouseSql(const QString &action) {
    runPreviewAction(QStringLiteral("Alter Warehouse"), trText(QStringLiteral("已生成 Warehouse 变更 SQL 预览")),
                     [this, action] { return buildSnowflakeDbaAlterWarehouseSql(alterWhNameInput_->text(), action, alterWhSizeSelect_->currentText(), alterWhIfExistsCheck_->isChecked()); });
}

void SnowflakeToolsDialog::previewQueryHistorySql() {
    runPreviewAction(QStringLiteral("Query History"), trText(QStringLiteral("已生成查询历史 SQL 预览")),
                     [this] { return buildSnowflakeDbaQueryHistorySql(qhWhInput_->text(), qhUserInput_->text(), qhMinElapsedSpin_->value(), qhHoursSpin_->value(), qhLimitSpin_->value()); });
}

void SnowflakeToolsDialog::previewCancelQuerySql() {
    runPreviewAction(QStringLiteral("Cancel Query"), trText(QStringLiteral("已生成取消查询 SQL 预览")),
                     [this] { return buildSnowflakeDbaCancelQuerySql(cancelQueryIdInput_->text()); });
}

void SnowflakeToolsDialog::previewTimeTravelSelectSql() {
    runPreviewAction(QStringLiteral("Time Travel SELECT"), trText(QStringLiteral("已生成 Time Travel 查询 SQL 预览")),
                     [this] { return buildSnowflakeDbaTimeTravelSelectSql(ttDbInput_->text(), ttSchemaInput_->text(), ttTableInput_->text(), ttModeSelect_->currentData().toString(), ttValueInput_->text(), ttLimitSpin_->value()); });
}

void SnowflakeToolsDialog::previewUndropSql() {
    runPreviewAction(QStringLiteral("UNDROP"), trText(QStringLiteral("已生成 UNDROP SQL 预览")),
                     [this] { return buildSnowflakeDbaUndropSql(undropTypeSelect_->currentData().toString(), undropDbInput_->text(), undropSchemaInput_->text(), undropNameInput_->text()); });
}

void SnowflakeToolsDialog::previewCloneSql() {
    runPreviewAction(QStringLiteral("CLONE"), trText(QStringLiteral("已生成 CLONE SQL 预览")),
                     [this] { return buildSnowflakeDbaCloneSql(cloneTypeSelect_->currentData().toString(), cloneTargetDbInput_->text(), cloneTargetSchemaInput_->text(), cloneTargetNameInput_->text(), cloneSourceDbInput_->text(), cloneSourceSchemaInput_->text(), cloneSourceNameInput_->text(), cloneTtModeSelect_->currentData().toString(), cloneTtValueInput_->text()); });
}

void SnowflakeToolsDialog::previewStagesSql() {
    runPreviewAction(QStringLiteral("Show Stages"), trText(QStringLiteral("已生成 Stage 列表 SQL 预览")),
                     [this] { return buildSnowflakeDbaShowStagesSql(pipeDbInput_->text(), pipeSchemaInput_->text()); });
}

void SnowflakeToolsDialog::previewPipesSql() {
    runPreviewAction(QStringLiteral("Show Pipes"), trText(QStringLiteral("已生成 Snowpipe 列表 SQL 预览")),
                     [this] { return buildSnowflakeDbaShowPipesSql(pipeDbInput_->text(), pipeSchemaInput_->text()); });
}

void SnowflakeToolsDialog::previewTasksSql() {
    runPreviewAction(QStringLiteral("Show Tasks"), trText(QStringLiteral("已生成 Task 列表 SQL 预览")),
                     [this] { return buildSnowflakeDbaShowTasksSql(pipeDbInput_->text(), pipeSchemaInput_->text()); });
}

void SnowflakeToolsDialog::previewAlterTaskSql(const QString &action) {
    runPreviewAction(QStringLiteral("Alter Task"), trText(QStringLiteral("已生成 Task 启停 SQL 预览")),
                     [this, action] { return buildSnowflakeDbaAlterTaskSql(taskDbInput_->text(), taskSchemaInput_->text(), taskNameInput_->text(), action); });
}

void SnowflakeToolsDialog::onRefreshStatus() { onLoadWarehouses(); }

void SnowflakeToolsDialog::onLoadWarehouses() {
    runBuilderFetch(trText(QStringLiteral("正在读取 Warehouse 列表")), QStringLiteral("Show Warehouses"), 200,
                    [this] { return buildSnowflakeDbaShowWarehousesSql(whLikeInput_->text()); },
                    [this](const QueryResult &res) {
                        whEntries_ = parseSnowflakeDbaWarehouses(res);
                        populateWarehousesTable(whEntries_);
                        setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                        setStatusMessage(trText(QStringLiteral("已加载 %1 个 Warehouse")).arg(int(whEntries_.size())));
                    });
}

void SnowflakeToolsDialog::onLoadMetering() {
    const int limit = meterLimitSpin_->value();
    runBuilderFetch(trText(QStringLiteral("正在读取算力计量历史")), QStringLiteral("Warehouse Metering History"), std::max(200, limit),
                    [this, limit] { return buildSnowflakeDbaMeteringHistorySql(meterWhInput_->text(), meterDaysSpin_->value(), limit); },
                    [this](const QueryResult &res) {
                        const auto items = parseSnowflakeDbaMeteringHistory(res);
                        populateMeteringTable(items);
                        setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                        setStatusMessage(trText(QStringLiteral("已加载 %1 条计量记录")).arg(int(items.size())));
                    });
}

void SnowflakeToolsDialog::onExecuteAlterWarehouse(const QString &action) {
    runBuilderAction(trText(QStringLiteral("正在执行 Warehouse 变更")), trText(QStringLiteral("完成")),
                     [this, action] { return buildSnowflakeDbaAlterWarehouseSql(alterWhNameInput_->text(), action, alterWhSizeSelect_->currentText(), alterWhIfExistsCheck_->isChecked()); });
}

void SnowflakeToolsDialog::onLoadQueryHistory() {
    const int limit = qhLimitSpin_->value();
    runBuilderFetch(trText(QStringLiteral("正在读取查询历史")), QStringLiteral("Query History"), std::max(200, limit),
                    [this, limit] { return buildSnowflakeDbaQueryHistorySql(qhWhInput_->text(), qhUserInput_->text(), qhMinElapsedSpin_->value(), qhHoursSpin_->value(), limit); },
                    [this](const QueryResult &res) {
                        qhEntries_ = parseSnowflakeDbaQueryHistory(res);
                        populateQueryHistoryTable(qhEntries_);
                        setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                        setStatusMessage(trText(QStringLiteral("已加载 %1 条查询记录")).arg(int(qhEntries_.size())));
                    });
}

void SnowflakeToolsDialog::onExecuteCancelQuery() {
    runBuilderAction(trText(QStringLiteral("正在取消指定查询")), trText(QStringLiteral("完成")),
                     [this] { return buildSnowflakeDbaCancelQuerySql(cancelQueryIdInput_->text()); });
}

void SnowflakeToolsDialog::onExecuteTimeTravelSelect() {
    const int limit = ttLimitSpin_->value();
    runBuilderFetch(trText(QStringLiteral("正在执行 Time Travel 快照查询")), QStringLiteral("Time Travel SELECT"), std::max(100, limit),
                    [this, limit] { return buildSnowflakeDbaTimeTravelSelectSql(ttDbInput_->text(), ttSchemaInput_->text(), ttTableInput_->text(), ttModeSelect_->currentData().toString(), ttValueInput_->text(), limit); },
                    [this](const QueryResult &res) {
                        appendConsole(formatResultPreview(res));
                        setHeaderBadge(trText(QStringLiteral("完成")), QStringLiteral("success"));
                        setStatusMessage(formatQueryResultSummary(res));
                    });
}

void SnowflakeToolsDialog::onExecuteUndrop() {
    runBuilderAction(trText(QStringLiteral("正在执行 UNDROP 恢复")), trText(QStringLiteral("完成")),
                     [this] { return buildSnowflakeDbaUndropSql(undropTypeSelect_->currentData().toString(), undropDbInput_->text(), undropSchemaInput_->text(), undropNameInput_->text()); });
}

void SnowflakeToolsDialog::onExecuteClone() {
    runBuilderAction(trText(QStringLiteral("正在执行零拷贝克隆")), trText(QStringLiteral("完成")),
                     [this] { return buildSnowflakeDbaCloneSql(cloneTypeSelect_->currentData().toString(), cloneTargetDbInput_->text(), cloneTargetSchemaInput_->text(), cloneTargetNameInput_->text(), cloneSourceDbInput_->text(), cloneSourceSchemaInput_->text(), cloneSourceNameInput_->text(), cloneTtModeSelect_->currentData().toString(), cloneTtValueInput_->text()); });
}

void SnowflakeToolsDialog::onLoadStages() {
    runBuilderFetch(trText(QStringLiteral("正在读取 Stage 列表")), QStringLiteral("Show Stages"), 200,
                    [this] { return buildSnowflakeDbaShowStagesSql(pipeDbInput_->text(), pipeSchemaInput_->text()); },
                    [this](const QueryResult &res) {
                        const auto items = parseSnowflakeDbaStages(res);
                        populateStagesTable(items);
                        setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                        setStatusMessage(trText(QStringLiteral("已加载 %1 个 Stage")).arg(int(items.size())));
                    });
}

void SnowflakeToolsDialog::onLoadPipes() {
    runBuilderFetch(trText(QStringLiteral("正在读取 Snowpipe 列表")), QStringLiteral("Show Pipes"), 200,
                    [this] { return buildSnowflakeDbaShowPipesSql(pipeDbInput_->text(), pipeSchemaInput_->text()); },
                    [this](const QueryResult &res) {
                        const auto items = parseSnowflakeDbaPipes(res);
                        populatePipesTable(items);
                        setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                        setStatusMessage(trText(QStringLiteral("已加载 %1 个 Snowpipe")).arg(int(items.size())));
                    });
}

void SnowflakeToolsDialog::onLoadTasks() {
    runBuilderFetch(trText(QStringLiteral("正在读取 Task 列表")), QStringLiteral("Show Tasks"), 200,
                    [this] { return buildSnowflakeDbaShowTasksSql(pipeDbInput_->text(), pipeSchemaInput_->text()); },
                    [this](const QueryResult &res) {
                        taskEntries_ = parseSnowflakeDbaTasks(res);
                        populateTasksTable(taskEntries_);
                        setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
                        setStatusMessage(trText(QStringLiteral("已加载 %1 个 Task")).arg(int(taskEntries_.size())));
                    });
}

void SnowflakeToolsDialog::onExecuteAlterTask(const QString &action) {
    runBuilderAction(trText(QStringLiteral("正在变更 Task 状态")), trText(QStringLiteral("完成")),
                     [this, action] { return buildSnowflakeDbaAlterTaskSql(taskDbInput_->text(), taskSchemaInput_->text(), taskNameInput_->text(), action); });
}

void SnowflakeToolsDialog::populateWarehousesTable(const QVector<SnowflakeDbaWarehouseInfo> &items) {
    whTable_->setRowCount(int(items.size()));
    const Qt::Alignment lA = Qt::AlignLeft | Qt::AlignVCenter;
    const QVector<Qt::Alignment> aligns{lA, Qt::AlignCenter, Qt::AlignCenter, Qt::AlignCenter, Qt::AlignCenter, Qt::AlignCenter, Qt::AlignRight | Qt::AlignVCenter, Qt::AlignCenter, lA, lA};
    for (int r = 0; r < int(items.size()); ++r) {
        const auto &w = items.at(r);
        setRowValues(whTable_, r, QStringList{
            w.name, w.state, w.size, w.type,
            QStringLiteral("%1-%2").arg(w.minClusterCount).arg(w.maxClusterCount),
            QStringLiteral("%1/%2").arg(w.running).arg(w.queued),
            numText(w.autoSuspend), w.autoResume ? trText(QStringLiteral("是")) : trText(QStringLiteral("否")),
            w.owner, w.comment
        }, aligns);
    }
}

void SnowflakeToolsDialog::populateMeteringTable(const QVector<SnowflakeDbaMeteringEntry> &items) {
    meterTable_->setRowCount(int(items.size()));
    const Qt::Alignment lA = Qt::AlignLeft | Qt::AlignVCenter;
    const Qt::Alignment rA = Qt::AlignRight | Qt::AlignVCenter;
    const QVector<Qt::Alignment> aligns{lA, lA, lA, rA, rA, rA};
    for (int r = 0; r < int(items.size()); ++r) {
        const auto &m = items.at(r);
        setRowValues(meterTable_, r, QStringList{m.startTime, m.endTime, m.warehouseName, fixedText(m.creditsUsed), fixedText(m.creditsUsedCompute), fixedText(m.creditsUsedCloudServices)}, aligns);
    }
}

void SnowflakeToolsDialog::populateQueryHistoryTable(const QVector<SnowflakeDbaQueryHistoryEntry> &items) {
    qhTable_->setRowCount(int(items.size()));
    const Qt::Alignment lA = Qt::AlignLeft | Qt::AlignVCenter;
    const Qt::Alignment rA = Qt::AlignRight | Qt::AlignVCenter;
    const QVector<Qt::Alignment> aligns{lA, Qt::AlignCenter, rA, rA, rA, lA, lA, lA, lA};
    for (int r = 0; r < int(items.size()); ++r) {
        const auto &q = items.at(r);
        setRowValues(qhTable_, r, QStringList{q.queryId, q.executionStatus, numText(q.totalElapsedMs), formatBytes(q.bytesScanned), numText(q.rowsProduced), q.warehouseName, q.userName, q.startTime, q.queryText.simplified().left(200)}, aligns);
    }
}

void SnowflakeToolsDialog::populateStagesTable(const QVector<SnowflakeDbaStageInfo> &items) {
    stagesTable_->setRowCount(int(items.size()));
    const Qt::Alignment lA = Qt::AlignLeft | Qt::AlignVCenter;
    const QVector<Qt::Alignment> aligns{lA, lA, Qt::AlignCenter, lA, lA, lA, lA, lA};
    for (int r = 0; r < int(items.size()); ++r) {
        const auto &s = items.at(r);
        setRowValues(stagesTable_, r, QStringList{s.name, QStringLiteral("%1.%2").arg(s.databaseName, s.schemaName), s.type, s.url, s.region.isEmpty() ? s.cloud : QStringLiteral("%1/%2").arg(s.cloud, s.region), s.storageIntegration, s.owner, s.comment}, aligns);
    }
}

void SnowflakeToolsDialog::populatePipesTable(const QVector<SnowflakeDbaPipeInfo> &items) {
    pipesTable_->setRowCount(int(items.size()));
    const Qt::Alignment lA = Qt::AlignLeft | Qt::AlignVCenter;
    const QVector<Qt::Alignment> aligns{lA, lA, lA, lA, lA, lA};
    for (int r = 0; r < int(items.size()); ++r) {
        const auto &p = items.at(r);
        setRowValues(pipesTable_, r, QStringList{p.name, QStringLiteral("%1.%2").arg(p.databaseName, p.schemaName), p.owner, p.notificationChannel, p.definition.simplified().left(160), p.createdOn}, aligns);
    }
}

void SnowflakeToolsDialog::populateTasksTable(const QVector<SnowflakeDbaTaskInfo> &items) {
    tasksTable_->setRowCount(int(items.size()));
    const Qt::Alignment lA = Qt::AlignLeft | Qt::AlignVCenter;
    const QVector<Qt::Alignment> aligns{lA, lA, Qt::AlignCenter, lA, lA, lA, lA, lA};
    for (int r = 0; r < int(items.size()); ++r) {
        const auto &t = items.at(r);
        setRowValues(tasksTable_, r, QStringList{t.name, QStringLiteral("%1.%2").arg(t.databaseName, t.schemaName), t.state, t.warehouse, t.schedule, t.predecessors, t.owner, t.definition.simplified().left(160)}, aligns);
    }
}

} // namespace quesail::ui
