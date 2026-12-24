// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "dynamodb_tools_dialog.hpp"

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

QFont monospaceFont() {
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    return QFontDatabase::systemFont(QFontDatabase::FixedFont);
#else
    return QFontDatabase().systemFont(QFontDatabase::FixedFont);
#endif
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

QLabel *makeSectionTitle(const QString &text, QWidget *parent, int deltaPx = 1) {
    auto *label = new QLabel(text, parent);
    applyRelativeFont(label, deltaPx, true);
    return label;
}

QVBoxLayout *makeCardLayout(QFrame *card, const QString &title = {}) {
    auto *layout = new QVBoxLayout(card);
    layout->setContentsMargins(16, 14, 16, 14);
    layout->setSpacing(10);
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

NumberInput *makeSpin(int minVal, int maxVal, int val, QWidget *parent, const QString &suffix = {}) {
    auto *spin = new NumberInput(parent);
    spin->setRange(minVal, maxVal);
    spin->setValue(val);
    if (!suffix.isEmpty())
        spin->setSuffix(suffix);
    return spin;
}

Select *makeTypeSelect(QWidget *parent) {
    auto *sel = new Select(parent);
    sel->addItem(QStringLiteral("S"), QStringLiteral("S"));
    sel->addItem(QStringLiteral("N"), QStringLiteral("N"));
    sel->addItem(QStringLiteral("B"), QStringLiteral("B"));
    return sel;
}

Select *makeBillingSelect(QWidget *parent) {
    auto *sel = new Select(parent);
    sel->addItem(trText(QStringLiteral("按需 (PAY_PER_REQUEST)")), QStringLiteral("PAY_PER_REQUEST"));
    sel->addItem(trText(QStringLiteral("预置 (PROVISIONED)")), QStringLiteral("PROVISIONED"));
    return sel;
}

MultiLineInput *makeMonoEdit(QWidget *parent, const QString &placeholder, int maxH = 0, int minH = 0) {
    auto *edit = new MultiLineInput(parent);
    edit->setProperty("i18nSkip", true);
    edit->setFont(monospaceFont());
    edit->setPlaceholderText(placeholder);
    if (maxH > 0) edit->setMaximumHeight(maxH);
    if (minH > 0) edit->setMinimumHeight(minH);
    return edit;
}

DecimalInput *makeDecSpin(QWidget *parent, double maxVal, int decimals = 2, const QString &suffix = {}) {
    auto *spin = new DecimalInput(parent);
    spin->setRange(0.0, maxVal);
    spin->setDecimals(decimals);
    if (!suffix.isEmpty()) spin->setSuffix(suffix);
    return spin;
}

void setRowValues(QTableWidget *table, int row, const QStringList &values, const QVector<Qt::Alignment> &aligns = {}) {
    for (int c = 0; c < int(values.size()); ++c) {
        auto *item = new QTableWidgetItem(values.at(c));
        item->setTextAlignment(c < int(aligns.size()) ? aligns.at(c) : (Qt::AlignLeft | Qt::AlignVCenter));
        table->setItem(row, c, item);
    }
}

QString connectionSubtitle(const ConnectionProfile &profile) {
    const QString name = profile.name.trimmed().isEmpty() ? QStringLiteral("DynamoDB") : profile.name.trimmed();
    const QString region = profile.database.trimmed().isEmpty() ? QStringLiteral("default-region") : profile.database.trimmed();
    const QString endpoint = profile.host.trimmed().isEmpty() ? QStringLiteral("dynamodb.amazonaws.com") : profile.host.trimmed();
    return QStringLiteral("%1  ·  %2  ·  %3").arg(name, region, endpoint);
}

QString formatResultSummary(const QueryResult &res) {
    if (res.cancelled)
        return trText(QStringLiteral("操作已取消"));
    if (!res.error.isEmpty())
        return trText(QStringLiteral("执行失败：%1")).arg(res.error);
    return trText(QStringLiteral("执行成功（返回行数：%1，耗时：%2 ms）"))
        .arg(int(res.rows.size())).arg(res.elapsedMs);
}

QString severityText(const QString &severity) {
    if (severity == QLatin1String("critical"))
        return trText(QStringLiteral("严重"));
    if (severity == QLatin1String("warning"))
        return trText(QStringLiteral("警告"));
    return trText(QStringLiteral("建议"));
}

} // namespace

DynamoDbToolsDialog::DynamoDbToolsDialog(const ConnectionProfile &profile,
                                         QWidget *parent,
                                         int initialTab,
                                         const QString &initialTable)
    : Dialog(parent), profile_(profile) {
    setAttribute(Qt::WA_DeleteOnClose, true);
    setObjectName(QStringLiteral("dynamoDbaDialog"));
    setWindowTitle(trText(QStringLiteral("AWS DynamoDB 工具箱")));
    resize(1040, 720);
    setMinimumSize(880, 580);
    buildUi(initialTab, initialTable);
    applyTheme(this);
    bindThemeRefresh(this, [this] { refreshThemeStyles(); });
    refreshThemeStyles();
    setStatusMessage(trText(QStringLiteral("就绪")));
}

DynamoDbToolsDialog::~DynamoDbToolsDialog() {
    if (activeCancel_)
        activeCancel_->store(true);
}

void DynamoDbToolsDialog::buildUi(int initialTab, const QString &initialTable) {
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
    sidebar_->setObjectName(QStringLiteral("dynamoDbaSidebar"));
    sidebar_->setFixedWidth(188);
    sidebar_->addItems(QStringList{
        trText(QStringLiteral("表与二级索引")),
        trText(QStringLiteral("Query / Scan / PartiQL")),
        trText(QStringLiteral("数据项编辑")),
        trText(QStringLiteral("容量、TTL 与备份"))
    });
    topLayout->addWidget(sidebar_);

    pages_ = new QStackedWidget(topPane);
    pages_->setObjectName(QStringLiteral("dynamoDbaPages"));
    pages_->addWidget(buildTablePage(initialTable));
    pages_->addWidget(buildQueryPage());
    pages_->addWidget(buildItemPage());
    pages_->addWidget(buildDbaPage());
    topLayout->addWidget(pages_, 1);
    connect(sidebar_, &CategoryList::currentRowChanged, pages_, &QStackedWidget::setCurrentIndex);

    const int safeTab = std::max(0, std::min(initialTab, pages_->count() - 1));
    sidebar_->setCurrentRow(safeTab);
    pages_->setCurrentIndex(safeTab);

    splitter->addWidget(topPane);
    splitter->addWidget(buildConsoleCard());
    splitter->setStretchFactor(0, 4);
    splitter->setStretchFactor(1, 1);
    splitter->setSizes(QList<int>{510, 145});
    root->addWidget(splitter, 1);
    root->addWidget(buildFooterBar());
}

QFrame *DynamoDbToolsDialog::makeCard(QWidget *parent) {
    auto *card = new QFrame(parent);
    styleCardPanel(card);
    cards_.append(card);
    return card;
}

QWidget *DynamoDbToolsDialog::wrapInScrollPage(QWidget *content) {
    auto *scroll = new QScrollArea(pages_);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    scroll->setWidget(content);
    return scroll;
}

QTableWidget *DynamoDbToolsDialog::makeStyledTable(const QStringList &headers,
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
    table->verticalHeader()->setDefaultSectionSize(28);
    table->horizontalHeader()->setStretchLastSection(true);
    for (int i = 0; i < int(widths.size()) && i < int(headers.size()); ++i) {
        if (widths.at(i) > 0)
            table->setColumnWidth(i, widths.at(i));
    }
    return table;
}

QWidget *DynamoDbToolsDialog::buildHeaderCard() {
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
    auto *title = new QLabel(trText(QStringLiteral("AWS DynamoDB 工具箱")), card);
    applyRelativeFont(title, 3, true);
    textCol->addWidget(title);
    auto *subtitle = new QLabel(connectionSubtitle(profile_), card);
    subtitle->setProperty("i18nSkip", true);
    subtitle->setProperty("muted", true);
    textCol->addWidget(subtitle);
    layout->addLayout(textCol, 1);

    engineBadge_ = makeBadgeLabel(QStringLiteral("Amazon DynamoDB"), QStringLiteral("info"), card);
    engineBadge_->setObjectName(QStringLiteral("dynamoDbaEngineBadge"));
    engineBadge_->setProperty("i18nSkip", true);
    statusBadge_ = makeBadgeLabel(trText(QStringLiteral("就绪")), QStringLiteral("default"), card);
    statusBadge_->setObjectName(QStringLiteral("dynamoDbaStatusBadge"));
    refreshBtn_ = makeBtn(trText(QStringLiteral("刷新表目录")), card, QStringLiteral("dynamoDbaRefreshBtn"));
    connect(refreshBtn_, &PushButton::clicked, this, [this] { onLoadTables(); });
    layout->addWidget(engineBadge_);
    layout->addWidget(statusBadge_);
    layout->addWidget(refreshBtn_);
    return card;
}

QWidget *DynamoDbToolsDialog::buildTablePage(const QString &initialTable) {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(0, 0, 4, 0);
    pageLayout->setSpacing(12);

    auto *descCard = makeCard(container);
    auto *dLayout = makeCardLayout(descCard, trText(QStringLiteral("表定义与状态")));
    auto *topRow = new QHBoxLayout();
    topRow->setSpacing(8);
    tableNameInput_ = makeField(trText(QStringLiteral("输入表名（3-255 字符）")), descCard, initialTable, QStringLiteral("dynamoDbaTableNameInput"));
    tableIdInput_ = makeField(trText(QStringLiteral("TableId（加载表定义后自动填充）")), descCard, {}, QStringLiteral("dynamoDbaTableIdInput"));
    loadTablesBtn_ = makeBtn(trText(QStringLiteral("列出表")), descCard);
    describeBtn_ = makeBtn(trText(QStringLiteral("读取定义")), descCard, {}, true);
    auto *prevDescBtn = makeBtn(trText(QStringLiteral("预览 Describe")), descCard, QStringLiteral("dynamoDbaPreviewDescribeBtn"));
    connect(loadTablesBtn_, &PushButton::clicked, this, [this] { onLoadTables(); });
    connect(describeBtn_, &PushButton::clicked, this, [this] { onDescribeTable(); });
    connect(prevDescBtn, &PushButton::clicked, this, [this] { previewDescribeTableCommand(); });
    topRow->addWidget(new QLabel(trText(QStringLiteral("表名")), descCard)); topRow->addWidget(tableNameInput_, 2);
    topRow->addWidget(new QLabel(QStringLiteral("TableId"), descCard)); topRow->addWidget(tableIdInput_, 2);
    topRow->addWidget(loadTablesBtn_); topRow->addWidget(prevDescBtn); topRow->addWidget(describeBtn_);
    dLayout->addLayout(topRow);
    tableSummaryLabel_ = new QLabel(trText(QStringLiteral("尚未加载表定义")), descCard);
    tableSummaryLabel_->setObjectName(QStringLiteral("dynamoDbaTableSummary"));
    tableSummaryLabel_->setProperty("muted", true);
    tableSummaryLabel_->setWordWrap(true);
    dLayout->addWidget(tableSummaryLabel_);
    pageLayout->addWidget(descCard);

    auto *designCard = makeCard(container);
    auto *sLayout = makeCardLayout(designCard, trText(QStringLiteral("建表与 GSI / LSI 设计器")));
    auto *keyGrid = new QGridLayout();
    keyGrid->setSpacing(8);
    pkNameInput_ = makeField(trText(QStringLiteral("分区键名称")), designCard, QStringLiteral("pk"), QStringLiteral("dynamoDbaPkInput"));
    pkTypeSelect_ = makeTypeSelect(designCard);
    skNameInput_ = makeField(trText(QStringLiteral("可选排序键名称")), designCard, {}, QStringLiteral("dynamoDbaSkInput"));
    skTypeSelect_ = makeTypeSelect(designCard);
    billingModeSelect_ = makeBillingSelect(designCard);
    rcuSpin_ = makeSpin(1, 40000, 5, designCard, QStringLiteral(" RCU"));
    wcuSpin_ = makeSpin(1, 40000, 5, designCard, QStringLiteral(" WCU"));
    protectCheck_ = new CheckBox(trText(QStringLiteral("开启删除保护")), designCard);

    keyGrid->addWidget(new QLabel(trText(QStringLiteral("分区键 (HASH)")), designCard), 0, 0); keyGrid->addWidget(pkNameInput_, 0, 1); keyGrid->addWidget(pkTypeSelect_, 0, 2);
    keyGrid->addWidget(new QLabel(trText(QStringLiteral("排序键 (RANGE)")), designCard), 0, 3); keyGrid->addWidget(skNameInput_, 0, 4); keyGrid->addWidget(skTypeSelect_, 0, 5);
    keyGrid->addWidget(new QLabel(trText(QStringLiteral("计费模式")), designCard), 1, 0); keyGrid->addWidget(billingModeSelect_, 1, 1); keyGrid->addWidget(rcuSpin_, 1, 2); keyGrid->addWidget(wcuSpin_, 1, 3); keyGrid->addWidget(protectCheck_, 1, 4, 1, 2);
    sLayout->addLayout(keyGrid);

    auto *idxRow = new QHBoxLayout();
    idxRow->setSpacing(6);
    idxNameInput_ = makeField(trText(QStringLiteral("索引名")), designCard);
    idxKindSelect_ = new Select(designCard);
    idxKindSelect_->addItem(QStringLiteral("GSI"), false);
    idxKindSelect_->addItem(QStringLiteral("LSI"), true);
    idxPkInput_ = makeField(trText(QStringLiteral("GSI 分区键")), designCard);
    idxPkTypeSelect_ = makeTypeSelect(designCard);
    idxSkInput_ = makeField(trText(QStringLiteral("排序键（LSI 必填）")), designCard);
    idxProjSelect_ = new Select(designCard);
    idxProjSelect_->addItem(QStringLiteral("ALL"), QStringLiteral("ALL"));
    idxProjSelect_->addItem(QStringLiteral("KEYS_ONLY"), QStringLiteral("KEYS_ONLY"));
    idxProjSelect_->addItem(QStringLiteral("INCLUDE"), QStringLiteral("INCLUDE"));
    auto *addIdxBtn = makeBtn(trText(QStringLiteral("添加索引")), designCard);
    auto *rmIdxBtn = makeBtn(trText(QStringLiteral("移除选中")), designCard);
    connect(addIdxBtn, &PushButton::clicked, this, [this] { onAddIndexRow(); });
    connect(rmIdxBtn, &PushButton::clicked, this, [this] { onRemoveIndexRow(); });
    idxRow->addWidget(idxNameInput_, 2); idxRow->addWidget(idxKindSelect_); idxRow->addWidget(idxPkInput_, 2);
    idxRow->addWidget(idxPkTypeSelect_); idxRow->addWidget(idxSkInput_, 2); idxRow->addWidget(idxProjSelect_);
    idxRow->addWidget(addIdxBtn); idxRow->addWidget(rmIdxBtn);
    sLayout->addLayout(idxRow);

    indexesTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("索引名")), trText(QStringLiteral("类型")),
                    trText(QStringLiteral("键模式")), trText(QStringLiteral("投影")),
                    trText(QStringLiteral("状态")), trText(QStringLiteral("容量/大小"))},
        QVector<int>{170, 60, 210, 90, 90, 0},
        QStringLiteral("dynamoDbaIndexesTable"), designCard);
    indexesTable_->setMinimumHeight(110);
    sLayout->addWidget(indexesTable_);

    auto *actionRow = new QHBoxLayout();
    actionRow->setSpacing(8);
    confirmDropTableInput_ = makeField(trText(QStringLiteral("删除前输入完整表名确认")), designCard);
    auto *prevCreateBtn = makeBtn(trText(QStringLiteral("预览建表命令")), designCard, QStringLiteral("dynamoDbaPreviewCreateBtn"));
    auto *prevCreateCliBtn = makeBtn(trText(QStringLiteral("预览建表 CLI")), designCard, QStringLiteral("dynamoDbaPreviewCreateCliBtn"));
    createTableBtn_ = makeBtn(trText(QStringLiteral("创建表")), designCard, {}, true);
    applyProtectBtn_ = makeBtn(trText(QStringLiteral("更新删除保护")), designCard);
    deleteTableBtn_ = makeBtn(trText(QStringLiteral("删除表")), designCard);
    connect(prevCreateBtn, &PushButton::clicked, this, [this] { previewCreateTableCommand(); });
    connect(prevCreateCliBtn, &PushButton::clicked, this, [this] { previewCreateTableCli(); });
    connect(createTableBtn_, &PushButton::clicked, this, [this] { onCreateTable(); });
    connect(applyProtectBtn_, &PushButton::clicked, this, [this] { onApplyProtection(); });
    connect(deleteTableBtn_, &PushButton::clicked, this, [this] { onDeleteTable(); });
    actionRow->addWidget(confirmDropTableInput_, 1);
    for (PushButton *b : {prevCreateBtn, prevCreateCliBtn, createTableBtn_, applyProtectBtn_, deleteTableBtn_}) actionRow->addWidget(b);
    sLayout->addLayout(actionRow);
    pageLayout->addWidget(designCard);
    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *DynamoDbToolsDialog::buildQueryPage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(0, 0, 4, 0);
    pageLayout->setSpacing(12);

    auto *qCard = makeCard(container);
    auto *qLayout = makeCardLayout(qCard, trText(QStringLiteral("可视化 Query / Scan 构建器")));
    auto *grid = new QGridLayout();
    grid->setSpacing(8);
    qTableInput_ = makeField(trText(QStringLiteral("表名")), qCard, tableNameInput_ ? tableNameInput_->text() : QString{});
    qIndexInput_ = makeField(trText(QStringLiteral("可选 GSI / LSI 索引名")), qCard);
    qPkNameInput_ = makeField(trText(QStringLiteral("分区键名")), qCard, QStringLiteral("pk"));
    qPkTypeSelect_ = makeTypeSelect(qCard);
    qPkValueInput_ = makeField(trText(QStringLiteral("分区键值")), qCard);
    qSkNameInput_ = makeField(trText(QStringLiteral("排序键名（可选）")), qCard);
    qSkTypeSelect_ = makeTypeSelect(qCard);
    qSkOpSelect_ = new Select(qCard);
    for (const QString &op : QStringList{QStringLiteral("="), QStringLiteral("<"), QStringLiteral("<="),
                                         QStringLiteral(">"), QStringLiteral(">="),
                                         QStringLiteral("BETWEEN"), QStringLiteral("begins_with")}) {
        qSkOpSelect_->addItem(op, op);
    }
    qSkValueInput_ = makeField(trText(QStringLiteral("排序键值")), qCard);
    qSkEndInput_ = makeField(trText(QStringLiteral("BETWEEN 结束值")), qCard);
    qFilterInput_ = makeField(trText(QStringLiteral("FilterExpression（可选）")), qCard);
    qProjInput_ = makeField(trText(QStringLiteral("ProjectionExpression（CLI 预览）")), qCard);
    qConsistentCheck_ = new CheckBox(trText(QStringLiteral("强一致读（CLI）")), qCard);
    qForwardCheck_ = new CheckBox(trText(QStringLiteral("升序排列")), qCard);
    qForwardCheck_->setChecked(true);
    qLimitSpin_ = makeSpin(1, 1000, 100, qCard);

    grid->addWidget(new QLabel(trText(QStringLiteral("表名")), qCard), 0, 0); grid->addWidget(qTableInput_, 0, 1, 1, 2);
    grid->addWidget(new QLabel(trText(QStringLiteral("索引")), qCard), 0, 3); grid->addWidget(qIndexInput_, 0, 4, 1, 2);
    grid->addWidget(new QLabel(trText(QStringLiteral("分区键")), qCard), 1, 0); grid->addWidget(qPkNameInput_, 1, 1);
    grid->addWidget(qPkTypeSelect_, 1, 2); grid->addWidget(qPkValueInput_, 1, 3, 1, 3);
    grid->addWidget(new QLabel(trText(QStringLiteral("排序键")), qCard), 2, 0); grid->addWidget(qSkNameInput_, 2, 1);
    grid->addWidget(qSkTypeSelect_, 2, 2); grid->addWidget(qSkOpSelect_, 2, 3); grid->addWidget(qSkValueInput_, 2, 4); grid->addWidget(qSkEndInput_, 2, 5);
    grid->addWidget(new QLabel(trText(QStringLiteral("过滤")), qCard), 3, 0); grid->addWidget(qFilterInput_, 3, 1, 1, 2);
    grid->addWidget(new QLabel(trText(QStringLiteral("投影")), qCard), 3, 3); grid->addWidget(qProjInput_, 3, 4, 1, 2);
    qLayout->addLayout(grid);

    auto *qBtns = new QHBoxLayout();
    qBtns->setSpacing(8);
    qBtns->addWidget(qConsistentCheck_); qBtns->addWidget(qForwardCheck_);
    qBtns->addWidget(new QLabel(QStringLiteral("Limit"), qCard)); qBtns->addWidget(qLimitSpin_); qBtns->addStretch(1);
    auto *prevQBtn = makeBtn(trText(QStringLiteral("预览 Query")), qCard, QStringLiteral("dynamoDbaPreviewQueryBtn"));
    auto *prevQCliBtn = makeBtn(trText(QStringLiteral("Query CLI")), qCard);
    execQueryBtn_ = makeBtn(trText(QStringLiteral("执行 Query")), qCard, {}, true);
    auto *prevSBtn = makeBtn(trText(QStringLiteral("预览 Scan")), qCard, QStringLiteral("dynamoDbaPreviewScanBtn"));
    execScanBtn_ = makeBtn(trText(QStringLiteral("执行 Scan")), qCard);
    connect(prevQBtn, &PushButton::clicked, this, [this] { previewQueryCommand(); });
    connect(prevQCliBtn, &PushButton::clicked, this, [this] { previewQueryCli(); });
    connect(execQueryBtn_, &PushButton::clicked, this, [this] { onExecuteQuery(); });
    connect(prevSBtn, &PushButton::clicked, this, [this] { previewScanCommand(); });
    connect(execScanBtn_, &PushButton::clicked, this, [this] { onExecuteScan(); });
    for (PushButton *b : {prevQBtn, prevQCliBtn, execQueryBtn_, prevSBtn, execScanBtn_}) qBtns->addWidget(b);
    qLayout->addLayout(qBtns);
    pageLayout->addWidget(qCard);

    auto *pCard = makeCard(container);
    auto *pLayout = makeCardLayout(pCard, trText(QStringLiteral("PartiQL 只读查询模板")));
    auto *pBar = new QHBoxLayout();
    partiqlTplSelect_ = new Select(pCard);
    partiqlTplSelect_->addItem(trText(QStringLiteral("查询全表")), QStringLiteral("selectAll"));
    partiqlTplSelect_->addItem(trText(QStringLiteral("按分区键查询")), QStringLiteral("selectByPk"));
    partiqlTplSelect_->addItem(trText(QStringLiteral("分区键 + 排序键前缀")), QStringLiteral("selectByPkSk"));
    partiqlTplSelect_->addItem(trText(QStringLiteral("contains 过滤")), QStringLiteral("selectContains"));
    partiqlTplSelect_->addItem(trText(QStringLiteral("查询二级索引")), QStringLiteral("selectIndex"));
    partiqlTplSelect_->addItem(trText(QStringLiteral("按排序键倒序")), QStringLiteral("selectOrdered"));
    auto *tplBtn = makeBtn(trText(QStringLiteral("填充模板")), pCard);
    auto *prevPBtn = makeBtn(trText(QStringLiteral("预览 PartiQL")), pCard, QStringLiteral("dynamoDbaPreviewPartiqlBtn"));
    execPartiqlBtn_ = makeBtn(trText(QStringLiteral("执行 PartiQL")), pCard, {}, true);
    connect(tplBtn, &PushButton::clicked, this, [this] { onFillPartiqlTemplate(); });
    connect(prevPBtn, &PushButton::clicked, this, [this] { previewPartiqlCommand(); });
    connect(execPartiqlBtn_, &PushButton::clicked, this, [this] { onExecutePartiql(); });
    pBar->addWidget(partiqlTplSelect_, 1); pBar->addWidget(tplBtn); pBar->addWidget(prevPBtn); pBar->addWidget(execPartiqlBtn_);
    pLayout->addLayout(pBar);

    partiqlEdit_ = makeMonoEdit(pCard, QStringLiteral("SELECT * FROM \"my-table\" WHERE \"pk\" = 'value'"), 68);
    pLayout->addWidget(partiqlEdit_);

    queryResultsTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("主键")), trText(QStringLiteral("文档")),
                    trText(QStringLiteral("DynamoDB 属性值"))},
        QVector<int>{220, 320, 0},
        QStringLiteral("dynamoDbaQueryResultsTable"), pCard);
    queryResultsTable_->setMinimumHeight(115);
    connect(queryResultsTable_, &QTableWidget::cellDoubleClicked, this, [this](int row, int) {
        if (row < 0 || row >= int(lastQueryItems_.size()))
            return;
        const DynamoDbaItemEntry &e = lastQueryItems_.at(row);
        setItemFormValues(qTableInput_->text(), loadedTableId_, e.keyJson, e.attributeJson, e.attributeJson);
        switchToPage(2);
    });
    pLayout->addWidget(queryResultsTable_);
    pageLayout->addWidget(pCard);
    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *DynamoDbToolsDialog::buildItemPage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(0, 0, 4, 0);
    pageLayout->setSpacing(12);

    auto *crudCard = makeCard(container);
    auto *cLayout = makeCardLayout(crudCard, trText(QStringLiteral("数据项 CRUD（乐观并发条件校验）")));
    auto *topRow = new QHBoxLayout();
    topRow->setSpacing(8);
    itemTableInput_ = makeField(trText(QStringLiteral("表名")), crudCard, tableNameInput_ ? tableNameInput_->text() : QString{});
    itemTableIdInput_ = makeField(trText(QStringLiteral("TableId")), crudCard);
    itemConfirmInput_ = makeField(trText(QStringLiteral("删除确认（输入表名）")), crudCard);
    topRow->addWidget(new QLabel(trText(QStringLiteral("表名")), crudCard)); topRow->addWidget(itemTableInput_, 2);
    topRow->addWidget(new QLabel(QStringLiteral("TableId"), crudCard)); topRow->addWidget(itemTableIdInput_, 2);
    topRow->addWidget(itemConfirmInput_, 2); cLayout->addLayout(topRow);

    auto *editors = new QGridLayout();
    editors->setSpacing(8);
    itemKeyEdit_ = makeMonoEdit(crudCard, QStringLiteral("{\"pk\":{\"S\":\"id-1\"}}"), 68);
    itemOriginalEdit_ = makeMonoEdit(crudCard, trText(QStringLiteral("更新或删除前填入原始项目 JSON（读取项目或双击查询结果自动填充）")), 96);
    itemBodyEdit_ = makeMonoEdit(crudCard, QStringLiteral("{\"pk\":{\"S\":\"id-1\"},\"name\":{\"S\":\"Ada\"}}"), 0, 110);

    editors->addWidget(new QLabel(trText(QStringLiteral("主键 JSON")), crudCard), 0, 0);
    editors->addWidget(itemKeyEdit_, 1, 0);
    editors->addWidget(new QLabel(trText(QStringLiteral("原始项目 JSON")), crudCard), 0, 1);
    editors->addWidget(itemOriginalEdit_, 1, 1);
    editors->addWidget(new QLabel(trText(QStringLiteral("目标项目 JSON（DynamoDB 原生类型标记）")), crudCard), 2, 0, 1, 2);
    editors->addWidget(itemBodyEdit_, 3, 0, 1, 2);
    cLayout->addLayout(editors);

    auto *btnRow = new QHBoxLayout();
    btnRow->setSpacing(6);
    auto *prevGetBtn = makeBtn(trText(QStringLiteral("预览 Get")), crudCard);
    getItemBtn_ = makeBtn(trText(QStringLiteral("读取项目")), crudCard);
    auto *prevInsBtn = makeBtn(trText(QStringLiteral("预览新增")), crudCard);
    insertItemBtn_ = makeBtn(trText(QStringLiteral("新增项目")), crudCard, {}, true);
    auto *prevUpdBtn = makeBtn(trText(QStringLiteral("预览更新")), crudCard);
    updateItemBtn_ = makeBtn(trText(QStringLiteral("更新项目")), crudCard);
    auto *prevDelBtn = makeBtn(trText(QStringLiteral("预览删除")), crudCard);
    deleteItemBtn_ = makeBtn(trText(QStringLiteral("删除项目")), crudCard);
    connect(prevGetBtn, &PushButton::clicked, this, [this] { previewGetItemCommand(); });
    connect(getItemBtn_, &PushButton::clicked, this, [this] { onGetItem(); });
    connect(prevInsBtn, &PushButton::clicked, this, [this] { previewInsertItemCommand(); });
    connect(insertItemBtn_, &PushButton::clicked, this, [this] { onInsertItem(); });
    connect(prevUpdBtn, &PushButton::clicked, this, [this] { previewUpdateItemCommand(); });
    connect(updateItemBtn_, &PushButton::clicked, this, [this] { onUpdateItem(); });
    connect(prevDelBtn, &PushButton::clicked, this, [this] { previewDeleteItemCommand(); });
    connect(deleteItemBtn_, &PushButton::clicked, this, [this] { onDeleteItem(); });
    for (PushButton *b : {prevGetBtn, getItemBtn_, prevInsBtn, insertItemBtn_, prevUpdBtn, updateItemBtn_, prevDelBtn, deleteItemBtn_})
        btnRow->addWidget(b);
    cLayout->addLayout(btnRow);
    pageLayout->addWidget(crudCard);

    auto *jsonlCard = makeCard(container);
    auto *jLayout = makeCardLayout(jsonlCard, trText(QStringLiteral("JSONL 导入校验与导出")));
    jsonlEdit_ = makeMonoEdit(jsonlCard, trText(QStringLiteral("每行一条 JSON 对象，可用于导出当前查询结果或校验待导入数据")), 0, 90);
    jLayout->addWidget(jsonlEdit_);
    auto *jBtns = new QHBoxLayout();
    jBtns->addStretch(1);
    auto *exportBtn = makeBtn(trText(QStringLiteral("导出最近查询为 JSONL")), jsonlCard);
    auto *validateBtn = makeBtn(trText(QStringLiteral("校验 JSONL")), jsonlCard);
    connect(exportBtn, &PushButton::clicked, this, [this] { onExportItemsJsonl(); });
    connect(validateBtn, &PushButton::clicked, this, [this] { onValidateJsonl(); });
    jBtns->addWidget(exportBtn);
    jBtns->addWidget(validateBtn);
    jLayout->addLayout(jBtns);
    pageLayout->addWidget(jsonlCard);
    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *DynamoDbToolsDialog::buildDbaPage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(0, 0, 4, 0);
    pageLayout->setSpacing(12);

    auto *ctxCard = makeCard(container);
    auto *ctxLayout = new QHBoxLayout(ctxCard);
    ctxLayout->setContentsMargins(16, 12, 16, 12);
    ctxLayout->setSpacing(8);
    dbaTableInput_ = makeField(trText(QStringLiteral("目标表名")), ctxCard, tableNameInput_ ? tableNameInput_->text() : QString{});
    dbaRegionInput_ = makeField(trText(QStringLiteral("AWS 区域（可选，如 us-east-1）")), ctxCard, profile_.database);
    dbaTargetBillingSelect_ = makeBillingSelect(ctxCard);
    dbaTargetRcuSpin_ = makeSpin(1, 40000, 10, ctxCard, QStringLiteral(" RCU"));
    dbaTargetWcuSpin_ = makeSpin(1, 40000, 10, ctxCard, QStringLiteral(" WCU"));
    auto *billingCliBtn = makeBtn(trText(QStringLiteral("计费切换 CLI")), ctxCard, QStringLiteral("dynamoDbaPreviewBillingBtn"), true);
    connect(billingCliBtn, &PushButton::clicked, this, [this] { previewBillingModeCli(); });
    ctxLayout->addWidget(new QLabel(trText(QStringLiteral("表名")), ctxCard)); ctxLayout->addWidget(dbaTableInput_, 2);
    ctxLayout->addWidget(new QLabel(trText(QStringLiteral("区域")), ctxCard)); ctxLayout->addWidget(dbaRegionInput_, 1);
    ctxLayout->addWidget(dbaTargetBillingSelect_); ctxLayout->addWidget(dbaTargetRcuSpin_); ctxLayout->addWidget(dbaTargetWcuSpin_);
    ctxLayout->addWidget(billingCliBtn);
    pageLayout->addWidget(ctxCard);

    auto *advCard = makeCard(container);
    auto *aLayout = makeCardLayout(advCard, trText(QStringLiteral("容量与热分区评估顾问")));
    auto *aGrid = new QGridLayout();
    aGrid->setSpacing(8);
    advItemsSpin_ = makeSpin(0, 2000000000, 0, advCard);
    advSizeMbSpin_ = makeDecSpin(advCard, 10000000.0, 2, QStringLiteral(" MB"));
    advGsiSpin_ = makeSpin(0, 50, 0, advCard);
    advLsiSpin_ = makeSpin(0, 10, 0, advCard);
    advReadThrottleSpin_ = makeDecSpin(advCard, 10000000.0);
    advWriteThrottleSpin_ = makeDecSpin(advCard, 10000000.0);
    advReadUtilSpin_ = makeDecSpin(advCard, 100.0, 1, QStringLiteral(" %"));
    advWriteUtilSpin_ = makeDecSpin(advCard, 100.0, 1, QStringLiteral(" %"));
    auto *advBtn = makeBtn(trText(QStringLiteral("运行评估")), advCard, QStringLiteral("dynamoDbaRunAdvisorBtn"), true);
    connect(advBtn, &PushButton::clicked, this, [this] { runCapacityAdvisor(); });
    aGrid->addWidget(new QLabel(trText(QStringLiteral("条目数")), advCard), 0, 0); aGrid->addWidget(advItemsSpin_, 0, 1);
    aGrid->addWidget(new QLabel(trText(QStringLiteral("表大小")), advCard), 0, 2); aGrid->addWidget(advSizeMbSpin_, 0, 3);
    aGrid->addWidget(new QLabel(QStringLiteral("GSI"), advCard), 0, 4); aGrid->addWidget(advGsiSpin_, 0, 5);
    aGrid->addWidget(new QLabel(QStringLiteral("LSI"), advCard), 0, 6); aGrid->addWidget(advLsiSpin_, 0, 7);
    aGrid->addWidget(new QLabel(trText(QStringLiteral("读限流")), advCard), 1, 0); aGrid->addWidget(advReadThrottleSpin_, 1, 1);
    aGrid->addWidget(new QLabel(trText(QStringLiteral("写限流")), advCard), 1, 2); aGrid->addWidget(advWriteThrottleSpin_, 1, 3);
    aGrid->addWidget(new QLabel(trText(QStringLiteral("读利用率")), advCard), 1, 4); aGrid->addWidget(advReadUtilSpin_, 1, 5);
    aGrid->addWidget(new QLabel(trText(QStringLiteral("写利用率")), advCard), 1, 6); aGrid->addWidget(advWriteUtilSpin_, 1, 7);
    aLayout->addLayout(aGrid);

    auto *advBar = new QHBoxLayout();
    advBar->addStretch(1);
    advBar->addWidget(advBtn);
    aLayout->addLayout(advBar);

    advisorTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("级别")), trText(QStringLiteral("发现")),
                    trText(QStringLiteral("详情")), trText(QStringLiteral("建议"))},
        QVector<int>{70, 160, 220, 0},
        QStringLiteral("dynamoDbaAdvisorTable"), advCard);
    advisorTable_->setMinimumHeight(110);
    aLayout->addWidget(advisorTable_);
    pageLayout->addWidget(advCard);

    auto *cliCard = makeCard(container);
    auto *cliLayout = makeCardLayout(cliCard, trText(QStringLiteral("TTL、Streams、PITR、备份与 Global Tables CLI 生成器")));
    auto *form = new QGridLayout();
    form->setSpacing(8);
    ttlAttrInput_ = makeField(trText(QStringLiteral("TTL 属性名")), cliCard, QStringLiteral("expiresAt"));
    ttlEnabledCheck_ = new CheckBox(trText(QStringLiteral("启用")), cliCard);
    ttlEnabledCheck_->setChecked(true);
    auto *ttlBtn = makeBtn(trText(QStringLiteral("TTL CLI")), cliCard, QStringLiteral("dynamoDbaTtlCliBtn"));
    connect(ttlBtn, &PushButton::clicked, this, [this] { previewTtlCli(); });

    streamsViewSelect_ = new Select(cliCard);
    for (const QString &vt : QStringList{QStringLiteral("NEW_AND_OLD_IMAGES"), QStringLiteral("NEW_IMAGE"),
                                         QStringLiteral("OLD_IMAGE"), QStringLiteral("KEYS_ONLY")}) {
        streamsViewSelect_->addItem(vt, vt);
    }
    streamsEnabledCheck_ = new CheckBox(trText(QStringLiteral("启用")), cliCard);
    streamsEnabledCheck_->setChecked(true);
    auto *streamsBtn = makeBtn(trText(QStringLiteral("Streams CLI")), cliCard, QStringLiteral("dynamoDbaStreamsCliBtn"));
    connect(streamsBtn, &PushButton::clicked, this, [this] { previewStreamsCli(); });

    pitrEnabledCheck_ = new CheckBox(trText(QStringLiteral("启用 35 天连续备份 (PITR)")), cliCard);
    pitrEnabledCheck_->setChecked(true);
    auto *pitrBtn = makeBtn(trText(QStringLiteral("PITR CLI")), cliCard, QStringLiteral("dynamoDbaPitrCliBtn"));
    connect(pitrBtn, &PushButton::clicked, this, [this] { previewPitrCli(); });

    backupNameInput_ = makeField(trText(QStringLiteral("备份名称")), cliCard, QStringLiteral("manual-backup"));
    auto *bakBtn = makeBtn(trText(QStringLiteral("创建备份 CLI")), cliCard, QStringLiteral("dynamoDbaBackupCliBtn"));
    connect(bakBtn, &PushButton::clicked, this, [this] { previewCreateBackupCli(); });

    restoreTargetInput_ = makeField(trText(QStringLiteral("恢复目标表名")), cliCard);
    restoreArnInput_ = makeField(trText(QStringLiteral("BackupArn")), cliCard);
    auto *resBtn = makeBtn(trText(QStringLiteral("恢复备份 CLI")), cliCard, QStringLiteral("dynamoDbaRestoreCliBtn"));
    connect(resBtn, &PushButton::clicked, this, [this] { previewRestoreBackupCli(); });

    replicaRegionInput_ = makeField(trText(QStringLiteral("副本区域（如 ap-northeast-1）")), cliCard);
    replicaAddCheck_ = new CheckBox(trText(QStringLiteral("新增（取消则删除）")), cliCard);
    replicaAddCheck_->setChecked(true);
    auto *gtBtn = makeBtn(trText(QStringLiteral("Global Table CLI")), cliCard, QStringLiteral("dynamoDbaGlobalTableCliBtn"));
    connect(gtBtn, &PushButton::clicked, this, [this] { previewGlobalTableCli(); });

    form->addWidget(new QLabel(QStringLiteral("TTL"), cliCard), 0, 0); form->addWidget(ttlAttrInput_, 0, 1); form->addWidget(ttlEnabledCheck_, 0, 2); form->addWidget(ttlBtn, 0, 3);
    form->addWidget(new QLabel(QStringLiteral("Streams"), cliCard), 1, 0); form->addWidget(streamsViewSelect_, 1, 1); form->addWidget(streamsEnabledCheck_, 1, 2); form->addWidget(streamsBtn, 1, 3);
    form->addWidget(new QLabel(QStringLiteral("PITR"), cliCard), 2, 0); form->addWidget(pitrEnabledCheck_, 2, 1, 1, 2); form->addWidget(pitrBtn, 2, 3);
    form->addWidget(new QLabel(trText(QStringLiteral("按需备份")), cliCard), 3, 0); form->addWidget(backupNameInput_, 3, 1, 1, 2); form->addWidget(bakBtn, 3, 3);
    form->addWidget(new QLabel(trText(QStringLiteral("备份恢复")), cliCard), 4, 0); form->addWidget(restoreTargetInput_, 4, 1); form->addWidget(restoreArnInput_, 4, 2); form->addWidget(resBtn, 4, 3);
    form->addWidget(new QLabel(QStringLiteral("Global Table"), cliCard), 5, 0); form->addWidget(replicaRegionInput_, 5, 1); form->addWidget(replicaAddCheck_, 5, 2); form->addWidget(gtBtn, 5, 3);
    cliLayout->addLayout(form);

    auto *tipsLabel = new QLabel(dynamoDbaGlobalTableTips().join(QStringLiteral(" ")), cliCard);
    tipsLabel->setProperty("muted", true);
    tipsLabel->setWordWrap(true);
    cliLayout->addWidget(tipsLabel);
    pageLayout->addWidget(cliCard);
    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *DynamoDbToolsDialog::buildConsoleCard() {
    auto *card = makeCard(this);
    auto *layout = new QVBoxLayout(card);
    layout->setContentsMargins(14, 10, 14, 10);
    layout->setSpacing(6);
    auto *header = new QHBoxLayout();
    auto *title = new QLabel(trText(QStringLiteral("执行日志与命令 / CLI 预览")), card);
    applyRelativeFont(title, 0, true);
    auto *copyBtn = makeBtn(trText(QStringLiteral("复制")), card);
    auto *clearBtn = makeBtn(trText(QStringLiteral("清空")), card);
    connect(copyBtn, &PushButton::clicked, this, [this] {
        if (auto *cb = QApplication::clipboard())
            cb->setText(consoleOutput_->toPlainText());
        setStatusMessage(trText(QStringLiteral("已复制到剪贴板")));
    });
    connect(clearBtn, &PushButton::clicked, this, [this] { consoleOutput_->clear(); });
    header->addWidget(title); header->addStretch(1); header->addWidget(copyBtn); header->addWidget(clearBtn);
    layout->addLayout(header);

    consoleOutput_ = makeMonoEdit(card, {});
    consoleOutput_->setObjectName(QStringLiteral("dynamoDbaConsole"));
    consoleOutput_->setReadOnly(true);
    layout->addWidget(consoleOutput_, 1);
    return card;
}

QWidget *DynamoDbToolsDialog::buildFooterBar() {
    auto *bar = new QWidget(this);
    auto *layout = new QHBoxLayout(bar);
    layout->setContentsMargins(2, 0, 2, 0); layout->setSpacing(8);
    footerStatus_ = new SingleLineStatusLabel(bar);
    footerStatus_->setObjectName(QStringLiteral("dynamoDbaStatusLabel"));
    footerStatus_->setProperty("i18nSkip", true);
    cancelBtn_ = makeBtn(trText(QStringLiteral("取消任务")), bar); cancelBtn_->setEnabled(false);
    closeBtn_ = makeBtn(trText(QStringLiteral("关闭")), bar);
    connect(cancelBtn_, &PushButton::clicked, this, [this] { cancelActiveTask(); });
    connect(closeBtn_, &PushButton::clicked, this, &QDialog::close);
    layout->addWidget(footerStatus_, 1); layout->addWidget(cancelBtn_); layout->addWidget(closeBtn_);
    return bar;
}

void DynamoDbToolsDialog::refreshThemeStyles() {
    applyTheme(this);
    for (int i = 0; i < int(cards_.size()); ++i) {
        if (QFrame *card = cards_.at(i)) {
            styleCardPanel(card);
            if (auto *st = card->style()) { st->unpolish(card); st->polish(card); }
            card->update();
        }
    }
}

void DynamoDbToolsDialog::switchToPage(int index) {
    if (sidebar_ && pages_ && index >= 0 && index < pages_->count()) {
        sidebar_->setCurrentRow(index);
        pages_->setCurrentIndex(index);
    }
}

int DynamoDbToolsDialog::currentPageIndex() const { return pages_ ? pages_->currentIndex() : -1; }
QString DynamoDbToolsDialog::consoleText() const { return consoleOutput_ ? consoleOutput_->toPlainText() : QString{}; }

void DynamoDbToolsDialog::setTableFormValues(const QString &tableName, const QString &partitionKey,
                                             const QString &partitionType, const QString &sortKey,
                                             const QString &sortType, const QString &billingMode,
                                             bool deletionProtection) {
    if (tableNameInput_) tableNameInput_->setText(tableName);
    if (qTableInput_) qTableInput_->setText(tableName);
    if (itemTableInput_) itemTableInput_->setText(tableName);
    if (dbaTableInput_) dbaTableInput_->setText(tableName);
    if (pkNameInput_) pkNameInput_->setText(partitionKey);
    if (pkTypeSelect_) {
        const int i = pkTypeSelect_->findData(partitionType.toUpper());
        if (i >= 0) pkTypeSelect_->setCurrentIndex(i);
    }
    if (skNameInput_) skNameInput_->setText(sortKey);
    if (skTypeSelect_) {
        const int i = skTypeSelect_->findData(sortType.toUpper());
        if (i >= 0) skTypeSelect_->setCurrentIndex(i);
    }
    if (billingModeSelect_) {
        const int i = billingModeSelect_->findData(billingMode.toUpper());
        if (i >= 0) billingModeSelect_->setCurrentIndex(i);
    }
    if (protectCheck_) protectCheck_->setChecked(deletionProtection);
}

void DynamoDbToolsDialog::setQueryFormValues(const QString &tableName, const QString &indexName,
                                             const QString &pkName, const QString &pkValue,
                                             const QString &skName, const QString &skOp,
                                             const QString &skValue, const QString &filterExpr,
                                             int limit) {
    if (qTableInput_) qTableInput_->setText(tableName); if (qIndexInput_) qIndexInput_->setText(indexName);
    if (qPkNameInput_) qPkNameInput_->setText(pkName); if (qPkValueInput_) qPkValueInput_->setText(pkValue);
    if (qSkNameInput_) qSkNameInput_->setText(skName);
    if (qSkOpSelect_) { const int i = qSkOpSelect_->findData(skOp); if (i >= 0) qSkOpSelect_->setCurrentIndex(i); }
    if (qSkValueInput_) qSkValueInput_->setText(skValue); if (qFilterInput_) qFilterInput_->setText(filterExpr);
    if (qLimitSpin_) qLimitSpin_->setValue(limit);
}

void DynamoDbToolsDialog::setItemFormValues(const QString &tableName, const QString &tableId,
                                            const QString &keyJson, const QString &originalJson,
                                            const QString &itemJson, const QString &confirmTable) {
    if (itemTableInput_) itemTableInput_->setText(tableName);
    if (itemTableIdInput_) itemTableIdInput_->setText(tableId);
    loadedTableId_ = tableId;
    if (itemKeyEdit_) itemKeyEdit_->setPlainText(keyJson);
    if (itemOriginalEdit_) itemOriginalEdit_->setPlainText(originalJson);
    if (itemBodyEdit_) itemBodyEdit_->setPlainText(itemJson);
    if (itemConfirmInput_) itemConfirmInput_->setText(confirmTable);
}

void DynamoDbToolsDialog::appendConsole(const QString &text) {
    if (!consoleOutput_)
        return;
    if (!consoleOutput_->toPlainText().isEmpty())
        consoleOutput_->appendPlainText(QString{});
    consoleOutput_->appendPlainText(text);
}

void DynamoDbToolsDialog::setStatusMessage(const QString &text, const QString &tone) {
    if (footerStatus_) {
        footerStatus_->setText(text);
        setStatusLabelTone(footerStatus_, tone);
    }
}

void DynamoDbToolsDialog::setHeaderBadge(const QString &text, const QString &kind) {
    if (!statusBadge_)
        return;
    statusBadge_->setText(text);
    statusBadge_->setProperty("badgeKind", kind);
    if (auto *st = statusBadge_->style()) {
        st->unpolish(statusBadge_);
        st->polish(statusBadge_);
    }
}

void DynamoDbToolsDialog::setBusy(bool busy, const QString &message) {
    busy_ = busy;
    if (cancelBtn_)
        cancelBtn_->setEnabled(busy);
    PushButton *const btns[] = {
        refreshBtn_, loadTablesBtn_, describeBtn_, createTableBtn_, applyProtectBtn_, deleteTableBtn_,
        execQueryBtn_, execScanBtn_, execPartiqlBtn_, getItemBtn_, insertItemBtn_, updateItemBtn_, deleteItemBtn_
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

void DynamoDbToolsDialog::cancelActiveTask() {
    if (activeCancel_) {
        activeCancel_->store(true);
        setStatusMessage(trText(QStringLiteral("正在取消任务")), QStringLiteral("warning"));
    }
}

void DynamoDbToolsDialog::startWorker(
    const QString &taskLabel,
    std::function<void(const Cancellation &, QPointer<DynamoDbToolsDialog>)> task) {
    if (busy_) {
        setStatusMessage(trText(QStringLiteral("已有后台任务正在运行")), QStringLiteral("warning"));
        return;
    }
    activeCancel_ = cancellation();
    const Cancellation cancel = activeCancel_;
    QPointer<DynamoDbToolsDialog> self(this);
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

void DynamoDbToolsDialog::finishWorkerWithError(const QString &error) {
    appendConsole(error);
    setHeaderBadge(trText(QStringLiteral("失败")), QStringLiteral("danger"));
    setStatusMessage(error, QStringLiteral("danger"));
    setBusy(false);
}

void DynamoDbToolsDialog::runDynamoCommand(const QString &taskLabel, const QString &title,
                                           const QString &commandJson, int maxRows,
                                           std::function<void(const QueryResult &)> onSuccess) {
    appendConsole(QStringLiteral("// %1\n%2").arg(title, commandJson));
    const ConnectionProfile prof = profile_;
    const QueryLimits limits{std::max(1, std::min(maxRows, 1000)), 4 * 1024 * 1024, 32768};
    startWorker(taskLabel, [prof, commandJson, limits, onSuccess = std::move(onSuccess)](
                               const Cancellation &cancel, QPointer<DynamoDbToolsDialog> self) mutable {
        const QueryResult res = dynamoDbaExecuteCommand(prof, commandJson, cancel, limits);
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

void DynamoDbToolsDialog::previewText(const QString &title, const QString &text, const QString &statusMsg) {
    appendConsole(QStringLiteral("// %1\n%2").arg(title, text));
    setStatusMessage(statusMsg);
}

void DynamoDbToolsDialog::runSafely(const std::function<void()> &fn) {
    try { fn(); } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}

void DynamoDbToolsDialog::previewSafely(const QString &title, const QString &statusMsg, const std::function<QString()> &builder) {
    runSafely([this, &title, &statusMsg, &builder] { previewText(title, builder(), statusMsg); });
}

QString DynamoDbToolsDialog::currentTableName() const {
    return tableNameInput_ ? tableNameInput_->text().trimmed() : QString{};
}

QString DynamoDbToolsDialog::currentRegion() const {
    return dbaRegionInput_ ? dbaRegionInput_->text().trimmed() : profile_.database.trimmed();
}

DynamoDbaCreateTableSpec DynamoDbToolsDialog::currentCreateTableSpec() const {
    DynamoDbaCreateTableSpec spec;
    spec.tableName = currentTableName();
    spec.partitionKey = pkNameInput_ ? pkNameInput_->text().trimmed() : QString{};
    spec.partitionType = pkTypeSelect_ ? pkTypeSelect_->currentData().toString() : QStringLiteral("S");
    spec.sortKey = skNameInput_ ? skNameInput_->text().trimmed() : QString{};
    spec.sortType = skTypeSelect_ ? skTypeSelect_->currentData().toString() : QStringLiteral("S");
    spec.billingMode = billingModeSelect_ ? billingModeSelect_->currentData().toString() : QStringLiteral("PAY_PER_REQUEST");
    spec.readCapacityUnits = rcuSpin_ ? rcuSpin_->value() : 5;
    spec.writeCapacityUnits = wcuSpin_ ? wcuSpin_->value() : 5;
    spec.deletionProtection = protectCheck_ && protectCheck_->isChecked();
    for (int i = 0; i < int(designedIndexes_.size()); ++i) {
        if (designedIndexes_.at(i).isLocal)
            spec.lsis.append(designedIndexes_.at(i));
        else
            spec.gsis.append(designedIndexes_.at(i));
    }
    return spec;
}

DynamoDbaQuerySpec DynamoDbToolsDialog::currentQuerySpec() const {
    DynamoDbaQuerySpec spec;
    spec.tableName = qTableInput_ ? qTableInput_->text().trimmed() : currentTableName();
    spec.indexName = qIndexInput_ ? qIndexInput_->text().trimmed() : QString{};
    spec.partitionKey = qPkNameInput_ ? qPkNameInput_->text().trimmed() : QString{};
    spec.partitionType = qPkTypeSelect_ ? qPkTypeSelect_->currentData().toString() : QStringLiteral("S");
    spec.partitionValue = qPkValueInput_ ? qPkValueInput_->text() : QString{};
    spec.sortKey = qSkNameInput_ ? qSkNameInput_->text().trimmed() : QString{};
    spec.sortType = qSkTypeSelect_ ? qSkTypeSelect_->currentData().toString() : QStringLiteral("S");
    spec.sortOp = dynamoDbaKeyOpFromName(qSkOpSelect_ ? qSkOpSelect_->currentData().toString() : QStringLiteral("="));
    spec.sortValue = qSkValueInput_ ? qSkValueInput_->text() : QString{};
    spec.sortValueEnd = qSkEndInput_ ? qSkEndInput_->text() : QString{};
    spec.filterExpression = qFilterInput_ ? qFilterInput_->text().trimmed() : QString{};
    spec.projectionExpression = qProjInput_ ? qProjInput_->text().trimmed() : QString{};
    spec.consistentRead = qConsistentCheck_ && qConsistentCheck_->isChecked();
    spec.scanIndexForward = !qForwardCheck_ || qForwardCheck_->isChecked();
    spec.limit = qLimitSpin_ ? qLimitSpin_->value() : 100;
    return spec;
}

DynamoDbaScanSpec DynamoDbToolsDialog::currentScanSpec() const {
    DynamoDbaScanSpec spec;
    spec.tableName = qTableInput_ ? qTableInput_->text().trimmed() : currentTableName();
    spec.indexName = qIndexInput_ ? qIndexInput_->text().trimmed() : QString{};
    spec.filterExpression = qFilterInput_ ? qFilterInput_->text().trimmed() : QString{};
    spec.projectionExpression = qProjInput_ ? qProjInput_->text().trimmed() : QString{};
    spec.consistentRead = qConsistentCheck_ && qConsistentCheck_->isChecked();
    spec.limit = qLimitSpin_ ? qLimitSpin_->value() : 100;
    return spec;
}

void DynamoDbToolsDialog::previewListTablesCommand() {
    previewText(QStringLiteral("ListTables"), dynamoDbaBuildListTablesCommand(100), trText(QStringLiteral("已生成表目录命令预览")));
}
void DynamoDbToolsDialog::previewDescribeTableCommand() {
    previewSafely(QStringLiteral("DescribeTable"), trText(QStringLiteral("已生成 DescribeTable 命令预览")),
                  [this] { return dynamoDbaBuildDescribeTableCommand(currentTableName()); });
}
void DynamoDbToolsDialog::previewCreateTableCommand() {
    previewSafely(QStringLiteral("CreateTable (driver JSON)"), trText(QStringLiteral("已生成在线建表命令预览")),
                  [this] { return dynamoDbaBuildCreateTableCommand(currentCreateTableSpec()); });
}
void DynamoDbToolsDialog::previewCreateTableCli() {
    previewSafely(QStringLiteral("CreateTable (AWS CLI with GSI/LSI)"), trText(QStringLiteral("已生成含二级索引的建表 AWS CLI 预览")),
                  [this] { return dynamoDbaBuildCreateTableCli(currentCreateTableSpec(), currentRegion()); });
}
void DynamoDbToolsDialog::previewUpdateProtectionCommand() {
    previewSafely(QStringLiteral("UpdateTable (DeletionProtection)"), trText(QStringLiteral("已生成删除保护更新命令预览")),
                  [this] { return dynamoDbaBuildUpdateTableProtectionCommand(currentTableName(), tableIdInput_->text(), protectCheck_->isChecked()); });
}
void DynamoDbToolsDialog::previewDeleteTableCommand() {
    previewSafely(QStringLiteral("DeleteTable"), trText(QStringLiteral("已生成 DeleteTable 命令预览")),
                  [this] { return dynamoDbaBuildDeleteTableCommand(currentTableName(), tableIdInput_->text(), confirmDropTableInput_->text()); });
}
void DynamoDbToolsDialog::previewQueryCommand() {
    previewSafely(QStringLiteral("Query"), trText(QStringLiteral("已生成 Query 命令预览")),
                  [this] { return dynamoDbaBuildQueryCommand(currentQuerySpec()); });
}
void DynamoDbToolsDialog::previewQueryCli() {
    previewSafely(QStringLiteral("Query (AWS CLI)"), trText(QStringLiteral("已生成 Query AWS CLI 预览")),
                  [this] { return dynamoDbaBuildQueryCli(currentQuerySpec(), currentRegion()); });
}
void DynamoDbToolsDialog::previewScanCommand() {
    previewSafely(QStringLiteral("Scan"), trText(QStringLiteral("已生成 Scan 命令预览")),
                  [this] { return dynamoDbaBuildScanCommand(currentScanSpec()); });
}
void DynamoDbToolsDialog::previewScanCli() {
    previewSafely(QStringLiteral("Scan (AWS CLI)"), trText(QStringLiteral("已生成 Scan AWS CLI 预览")),
                  [this] { return dynamoDbaBuildScanCli(currentScanSpec(), currentRegion()); });
}
void DynamoDbToolsDialog::previewPartiqlCommand() {
    previewSafely(QStringLiteral("PartiQL"), trText(QStringLiteral("已生成 PartiQL 命令预览")),
                  [this] { return dynamoDbaBuildPartiqlCommand(partiqlEdit_->toPlainText(), qLimitSpin_->value()); });
}
void DynamoDbToolsDialog::previewGetItemCommand() {
    previewSafely(QStringLiteral("GetItem"), trText(QStringLiteral("已生成 GetItem 命令预览")),
                  [this] { return dynamoDbaBuildGetItemCommand(itemTableInput_->text(), itemKeyEdit_->toPlainText()); });
}
void DynamoDbToolsDialog::previewInsertItemCommand() {
    previewSafely(QStringLiteral("PutItem"), trText(QStringLiteral("已生成 PutItem 命令预览")),
                  [this] { return dynamoDbaBuildInsertItemCommand(itemTableInput_->text(), itemTableIdInput_->text(), itemBodyEdit_->toPlainText()); });
}
void DynamoDbToolsDialog::previewUpdateItemCommand() {
    previewSafely(QStringLiteral("UpdateItem"), trText(QStringLiteral("已生成 UpdateItem 命令预览")),
                  [this] { return dynamoDbaBuildUpdateItemCommand(itemTableInput_->text(), itemTableIdInput_->text(), itemKeyEdit_->toPlainText(), itemOriginalEdit_->toPlainText(), itemBodyEdit_->toPlainText()); });
}
void DynamoDbToolsDialog::previewDeleteItemCommand() {
    previewSafely(QStringLiteral("DeleteItem"), trText(QStringLiteral("已生成 DeleteItem 命令预览")),
                  [this] { return dynamoDbaBuildDeleteItemCommand(itemTableInput_->text(), itemTableIdInput_->text(), itemKeyEdit_->toPlainText(), itemOriginalEdit_->toPlainText(), itemConfirmInput_->text()); });
}
void DynamoDbToolsDialog::previewBillingModeCli() {
    previewSafely(QStringLiteral("UpdateTable BillingMode (AWS CLI)"), trText(QStringLiteral("已生成计费模式切换 CLI")), [this] {
        DynamoDbaBillingSwitchSpec spec;
        spec.tableName = dbaTableInput_->text().trimmed();
        spec.targetMode = dbaTargetBillingSelect_->currentData().toString();
        spec.readCapacityUnits = dbaTargetRcuSpin_->value();
        spec.writeCapacityUnits = dbaTargetWcuSpin_->value();
        return dynamoDbaBuildBillingModeCli(spec, currentRegion());
    });
}
void DynamoDbToolsDialog::previewTtlCli() {
    previewSafely(QStringLiteral("TTL (AWS CLI)"), trText(QStringLiteral("已生成 TTL 配置 CLI")),
                  [this] { return dynamoDbaBuildTtlCli(dbaTableInput_->text(), ttlAttrInput_->text(), ttlEnabledCheck_->isChecked(), currentRegion()); });
}
void DynamoDbToolsDialog::previewStreamsCli() {
    previewSafely(QStringLiteral("Streams (AWS CLI)"), trText(QStringLiteral("已生成 DynamoDB Streams CLI")),
                  [this] { return dynamoDbaBuildStreamsCli(dbaTableInput_->text(), streamsEnabledCheck_->isChecked(), streamsViewSelect_->currentData().toString(), currentRegion()); });
}
void DynamoDbToolsDialog::previewPitrCli() {
    previewSafely(QStringLiteral("PITR (AWS CLI)"), trText(QStringLiteral("已生成连续备份 PITR CLI")),
                  [this] { return dynamoDbaBuildPitrCli(dbaTableInput_->text(), pitrEnabledCheck_->isChecked(), currentRegion()); });
}
void DynamoDbToolsDialog::previewCreateBackupCli() {
    previewSafely(QStringLiteral("CreateBackup (AWS CLI)"), trText(QStringLiteral("已生成按需备份 CLI")),
                  [this] { return dynamoDbaBuildCreateBackupCli(dbaTableInput_->text(), backupNameInput_->text(), currentRegion()); });
}
void DynamoDbToolsDialog::previewRestoreBackupCli() {
    previewSafely(QStringLiteral("RestoreTableFromBackup (AWS CLI)"), trText(QStringLiteral("已生成备份恢复 CLI")),
                  [this] { return dynamoDbaBuildRestoreBackupCli(restoreTargetInput_->text(), restoreArnInput_->text(), currentRegion()); });
}
void DynamoDbToolsDialog::previewGlobalTableCli() {
    previewSafely(QStringLiteral("Global Table Replica (AWS CLI)"), trText(QStringLiteral("已生成 Global Table 副本 CLI")),
                  [this] { return dynamoDbaBuildGlobalTableReplicaCli(dbaTableInput_->text(), replicaRegionInput_->text(), replicaAddCheck_->isChecked(), currentRegion()); });
}

void DynamoDbToolsDialog::runCapacityAdvisor() {
    DynamoDbaCapacityInput input;
    input.tableName = dbaTableInput_ ? dbaTableInput_->text().trimmed() : currentTableName();
    input.billingMode = dbaTargetBillingSelect_ ? dbaTargetBillingSelect_->currentData().toString() : QStringLiteral("PAY_PER_REQUEST");
    input.itemCount = advItemsSpin_ ? advItemsSpin_->value() : 0;
    input.sizeBytes = advSizeMbSpin_ ? static_cast<qint64>(advSizeMbSpin_->value() * 1024.0 * 1024.0) : 0;
    input.readCapacityUnits = dbaTargetRcuSpin_ ? dbaTargetRcuSpin_->value() : 0;
    input.writeCapacityUnits = dbaTargetWcuSpin_ ? dbaTargetWcuSpin_->value() : 0;
    input.gsiCount = advGsiSpin_ ? advGsiSpin_->value() : 0;
    input.lsiCount = advLsiSpin_ ? advLsiSpin_->value() : 0;
    input.readThrottleCount = advReadThrottleSpin_ ? advReadThrottleSpin_->value() : 0.0;
    input.writeThrottleCount = advWriteThrottleSpin_ ? advWriteThrottleSpin_->value() : 0.0;
    input.peakReadUtilization = advReadUtilSpin_ ? advReadUtilSpin_->value() : 0.0;
    input.peakWriteUtilization = advWriteUtilSpin_ ? advWriteUtilSpin_->value() : 0.0;
    const auto findings = dynamoDbaAdviseCapacity(input);
    populateAdvisorTable(findings);
    setStatusMessage(trText(QStringLiteral("容量评估完成，共生成 %1 条建议")).arg(int(findings.size())));
}

void DynamoDbToolsDialog::onLoadTables() {
    runDynamoCommand(trText(QStringLiteral("正在列出 DynamoDB 表")), QStringLiteral("ListTables"),
                     dynamoDbaBuildListTablesCommand(100), 100, [this](const QueryResult &res) {
        const QStringList names = dynamoDbaParseTableList(res);
        appendConsole(trText(QStringLiteral("表列表（%1）：%2")).arg(int(names.size())).arg(names.join(QStringLiteral(", "))));
        if (!names.isEmpty() && currentTableName().isEmpty())
            tableNameInput_->setText(names.first());
        setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
        setStatusMessage(trText(QStringLiteral("已读取 %1 个表")).arg(int(names.size())));
    });
}

void DynamoDbToolsDialog::onDescribeTable() {
    runSafely([this] {
        runDynamoCommand(trText(QStringLiteral("正在读取表定义")), QStringLiteral("DescribeTable"),
                         dynamoDbaBuildDescribeTableCommand(currentTableName()), 5, [this](const QueryResult &res) {
            applyTableDescription(dynamoDbaParseTableDescription(res));
            setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
            setStatusMessage(formatResultSummary(res));
        });
    });
}
void DynamoDbToolsDialog::onCreateTable() {
    runSafely([this] {
        runDynamoCommand(trText(QStringLiteral("正在创建表")), QStringLiteral("CreateTable"),
                         dynamoDbaBuildCreateTableCommand(currentCreateTableSpec()), 5, [this](const QueryResult &res) {
            appendConsole(formatResultSummary(res));
            setHeaderBadge(trText(QStringLiteral("已提交")), QStringLiteral("success"));
            setStatusMessage(trText(QStringLiteral("建表请求已提交")));
        });
    });
}
void DynamoDbToolsDialog::onApplyProtection() {
    runSafely([this] {
        runDynamoCommand(trText(QStringLiteral("正在更新删除保护")), QStringLiteral("UpdateTable"),
                         dynamoDbaBuildUpdateTableProtectionCommand(currentTableName(), tableIdInput_->text(), protectCheck_->isChecked()),
                         5, [this](const QueryResult &res) {
            appendConsole(formatResultSummary(res));
            setHeaderBadge(trText(QStringLiteral("完成")), QStringLiteral("success"));
            setStatusMessage(trText(QStringLiteral("删除保护已更新")));
        });
    });
}
void DynamoDbToolsDialog::onDeleteTable() {
    runSafely([this] {
        runDynamoCommand(trText(QStringLiteral("正在删除表")), QStringLiteral("DeleteTable"),
                         dynamoDbaBuildDeleteTableCommand(currentTableName(), tableIdInput_->text(), confirmDropTableInput_->text()),
                         5, [this](const QueryResult &res) {
            appendConsole(formatResultSummary(res));
            setHeaderBadge(trText(QStringLiteral("已删除")), QStringLiteral("warning"));
            setStatusMessage(trText(QStringLiteral("删表请求已提交")));
        });
    });
}
void DynamoDbToolsDialog::onAddIndexRow() {
    runSafely([this] {
        DynamoDbaIndexSpec idx;
        idx.indexName = dynamoDbaValidateTableName(idxNameInput_->text());
        idx.isLocal = idxKindSelect_->currentData().toBool();
        idx.partitionKey = idx.isLocal ? pkNameInput_->text().trimmed() : dynamoDbaValidateAttributeName(idxPkInput_->text());
        idx.partitionType = idx.isLocal ? pkTypeSelect_->currentData().toString() : idxPkTypeSelect_->currentData().toString();
        idx.sortKey = idxSkInput_->text().trimmed();
        idx.sortType = QStringLiteral("S");
        idx.projectionType = idxProjSelect_->currentData().toString();
        idx.readCapacityUnits = rcuSpin_->value();
        idx.writeCapacityUnits = wcuSpin_->value();
        if (idx.isLocal && idx.sortKey.isEmpty())
            throw std::runtime_error(trText(QStringLiteral("LSI 必须填写排序键。")).toStdString());
        designedIndexes_.append(idx);
        populateIndexTable(designedIndexes_);
        idxNameInput_->clear();
    });
}
void DynamoDbToolsDialog::onRemoveIndexRow() {
    const int row = indexesTable_ ? indexesTable_->currentRow() : -1;
    if (row >= 0 && row < int(designedIndexes_.size())) {
        designedIndexes_.removeAt(row);
        populateIndexTable(designedIndexes_);
    }
}
void DynamoDbToolsDialog::onExecuteQuery() {
    runSafely([this] {
        const DynamoDbaQuerySpec spec = currentQuerySpec();
        runDynamoCommand(trText(QStringLiteral("正在执行 Query")), QStringLiteral("Query"),
                         dynamoDbaBuildQueryCommand(spec), spec.limit, [this](const QueryResult &res) {
            lastQueryItems_ = dynamoDbaParseItems(res);
            populateQueryItemsTable(lastQueryItems_);
            setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
            setStatusMessage(trText(QStringLiteral("Query 返回 %1 条数据项")).arg(int(lastQueryItems_.size())));
        });
    });
}
void DynamoDbToolsDialog::onExecuteScan() {
    runSafely([this] {
        const DynamoDbaScanSpec spec = currentScanSpec();
        runDynamoCommand(trText(QStringLiteral("正在执行 Scan")), QStringLiteral("Scan"),
                         dynamoDbaBuildScanCommand(spec), spec.limit, [this](const QueryResult &res) {
            lastQueryItems_ = dynamoDbaParseItems(res);
            populateQueryItemsTable(lastQueryItems_);
            setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
            setStatusMessage(trText(QStringLiteral("Scan 返回 %1 条数据项")).arg(int(lastQueryItems_.size())));
        });
    });
}
void DynamoDbToolsDialog::onFillPartiqlTemplate() {
    runSafely([this] {
        partiqlEdit_->setPlainText(dynamoDbaBuildPartiqlTemplate(
            partiqlTplSelect_->currentData().toString(), qTableInput_->text(), qPkNameInput_->text(), qSkNameInput_->text()));
    });
}
void DynamoDbToolsDialog::onExecutePartiql() {
    runSafely([this] {
        const int limit = qLimitSpin_->value();
        runDynamoCommand(trText(QStringLiteral("正在执行 PartiQL")), QStringLiteral("PartiQL"),
                         dynamoDbaBuildPartiqlCommand(partiqlEdit_->toPlainText(), limit), limit, [this](const QueryResult &res) {
            lastQueryItems_ = dynamoDbaParseItems(res);
            populateQueryItemsTable(lastQueryItems_);
            setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
            setStatusMessage(trText(QStringLiteral("PartiQL 返回 %1 条数据项")).arg(int(lastQueryItems_.size())));
        });
    });
}
void DynamoDbToolsDialog::onGetItem() {
    runSafely([this] {
        runDynamoCommand(trText(QStringLiteral("正在读取数据项")), QStringLiteral("GetItem"),
                         dynamoDbaBuildGetItemCommand(itemTableInput_->text(), itemKeyEdit_->toPlainText()), 5, [this](const QueryResult &res) {
            const auto items = dynamoDbaParseItems(res);
            if (!items.isEmpty()) {
                itemOriginalEdit_->setPlainText(items.first().attributeJson);
                itemBodyEdit_->setPlainText(items.first().attributeJson);
            }
            setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
            setStatusMessage(items.isEmpty() ? trText(QStringLiteral("未找到匹配主键的数据项")) : trText(QStringLiteral("已读取数据项")));
        });
    });
}
void DynamoDbToolsDialog::onInsertItem() {
    runSafely([this] {
        runDynamoCommand(trText(QStringLiteral("正在新增数据项")), QStringLiteral("PutItem"),
                         dynamoDbaBuildInsertItemCommand(itemTableInput_->text(), itemTableIdInput_->text(), itemBodyEdit_->toPlainText()),
                         5, [this](const QueryResult &res) {
            appendConsole(formatResultSummary(res));
            setHeaderBadge(trText(QStringLiteral("完成")), QStringLiteral("success"));
            setStatusMessage(trText(QStringLiteral("新增数据项已提交")));
        });
    });
}
void DynamoDbToolsDialog::onUpdateItem() {
    runSafely([this] {
        runDynamoCommand(trText(QStringLiteral("正在更新数据项")), QStringLiteral("UpdateItem"),
                         dynamoDbaBuildUpdateItemCommand(itemTableInput_->text(), itemTableIdInput_->text(), itemKeyEdit_->toPlainText(), itemOriginalEdit_->toPlainText(), itemBodyEdit_->toPlainText()),
                         5, [this](const QueryResult &res) {
            const auto items = dynamoDbaParseItems(res);
            if (!items.isEmpty()) {
                itemOriginalEdit_->setPlainText(items.first().attributeJson);
                itemBodyEdit_->setPlainText(items.first().attributeJson);
            }
            setHeaderBadge(trText(QStringLiteral("完成")), QStringLiteral("success"));
            setStatusMessage(trText(QStringLiteral("数据项已更新")));
        });
    });
}
void DynamoDbToolsDialog::onDeleteItem() {
    runSafely([this] {
        runDynamoCommand(trText(QStringLiteral("正在删除数据项")), QStringLiteral("DeleteItem"),
                         dynamoDbaBuildDeleteItemCommand(itemTableInput_->text(), itemTableIdInput_->text(), itemKeyEdit_->toPlainText(), itemOriginalEdit_->toPlainText(), itemConfirmInput_->text()),
                         5, [this](const QueryResult &res) {
            appendConsole(formatResultSummary(res));
            setHeaderBadge(trText(QStringLiteral("完成")), QStringLiteral("success"));
            setStatusMessage(trText(QStringLiteral("数据项已删除")));
        });
    });
}

void DynamoDbToolsDialog::onExportItemsJsonl() {
    if (lastQueryItems_.isEmpty()) {
        setStatusMessage(trText(QStringLiteral("尚无可导出的查询结果")), QStringLiteral("warning"));
        return;
    }
    const QString text = dynamoDbaExportItemsJsonl(lastQueryItems_, true);
    jsonlEdit_->setPlainText(text);
    setStatusMessage(trText(QStringLiteral("已导出 %1 条记录为 JSONL")).arg(int(lastQueryItems_.size())));
}

void DynamoDbToolsDialog::onValidateJsonl() {
    const auto parsed = dynamoDbaParseItemsJsonl(jsonlEdit_->toPlainText(), 1000);
    if (!parsed.errors.isEmpty()) {
        appendConsole(parsed.errors.join(QLatin1Char('\n')));
        setStatusMessage(trText(QStringLiteral("JSONL 校验发现 %1 个问题，有效 %2 条"))
                             .arg(int(parsed.errors.size())).arg(int(parsed.itemsJson.size())),
                         QStringLiteral("warning"));
    } else {
        setStatusMessage(trText(QStringLiteral("JSONL 校验通过：共 %1 条有效记录")).arg(int(parsed.itemsJson.size())));
    }
}

void DynamoDbToolsDialog::applyTableDescription(const DynamoDbaTableDescription &desc) {
    if (!desc.valid) {
        tableSummaryLabel_->setText(trText(QStringLiteral("无法解析表定义")));
        return;
    }
    loadedTableId_ = desc.tableId;
    if (tableIdInput_) tableIdInput_->setText(desc.tableId);
    if (itemTableIdInput_) itemTableIdInput_->setText(desc.tableId);
    if (qTableInput_) qTableInput_->setText(desc.tableName);
    if (itemTableInput_) itemTableInput_->setText(desc.tableName);
    if (dbaTableInput_) dbaTableInput_->setText(desc.tableName);
    if (protectCheck_) protectCheck_->setChecked(desc.deletionProtection);

    if (!desc.keySchema.isEmpty()) {
        pkNameInput_->setText(desc.keySchema.at(0).name);
        qPkNameInput_->setText(desc.keySchema.at(0).name);
        const int i = pkTypeSelect_->findData(desc.keySchema.at(0).type);
        if (i >= 0) pkTypeSelect_->setCurrentIndex(i);
        if (desc.keySchema.size() >= 2) {
            skNameInput_->setText(desc.keySchema.at(1).name);
            qSkNameInput_->setText(desc.keySchema.at(1).name);
            const int j = skTypeSelect_->findData(desc.keySchema.at(1).type);
            if (j >= 0) skTypeSelect_->setCurrentIndex(j);
        }
    }

    designedIndexes_.clear();
    for (int i = 0; i < int(desc.gsis.size()); ++i)
        designedIndexes_.append(desc.gsis.at(i));
    for (int i = 0; i < int(desc.lsis.size()); ++i)
        designedIndexes_.append(desc.lsis.at(i));
    populateIndexTable(designedIndexes_);

    if (advItemsSpin_) advItemsSpin_->setValue(int(std::min<qint64>(desc.itemCount, 2000000000)));
    if (advSizeMbSpin_) advSizeMbSpin_->setValue(double(desc.sizeBytes) / (1024.0 * 1024.0));
    if (advGsiSpin_) advGsiSpin_->setValue(int(desc.gsis.size()));
    if (advLsiSpin_) advLsiSpin_->setValue(int(desc.lsis.size()));
    if (dbaTargetBillingSelect_) {
        const int i = dbaTargetBillingSelect_->findData(desc.billingMode);
        if (i >= 0) dbaTargetBillingSelect_->setCurrentIndex(i);
    }

    const QString streamText = desc.streamEnabled
        ? trText(QStringLiteral("已开启（%1）")).arg(desc.streamViewType) : trText(QStringLiteral("未开启"));
    tableSummaryLabel_->setText(
        trText(QStringLiteral("状态：%1  ·  计费：%2  ·  条目：%3  ·  大小：%4  ·  RCU/WCU：%5/%6  ·  Streams：%7  ·  GSI：%8  ·  LSI：%9"))
            .arg(desc.status, desc.billingMode).arg(desc.itemCount).arg(formatBytes(desc.sizeBytes))
            .arg(desc.readCapacityUnits).arg(desc.writeCapacityUnits).arg(streamText)
            .arg(int(desc.gsis.size())).arg(int(desc.lsis.size())));
}

void DynamoDbToolsDialog::populateIndexTable(const QVector<DynamoDbaIndexSpec> &indexes) {
    indexesTable_->setRowCount(int(indexes.size()));
    for (int r = 0; r < int(indexes.size()); ++r) {
        const DynamoDbaIndexSpec &idx = indexes.at(r);
        const QString keyText = idx.sortKey.isEmpty()
            ? QStringLiteral("HASH(%1:%2)").arg(idx.partitionKey, idx.partitionType)
            : QStringLiteral("HASH(%1) / RANGE(%2)").arg(idx.partitionKey, idx.sortKey);
        const QString capText = idx.sizeBytes > 0 ? formatBytes(idx.sizeBytes)
            : QStringLiteral("%1/%2").arg(idx.readCapacityUnits).arg(idx.writeCapacityUnits);
        setRowValues(indexesTable_, r, QStringList{idx.indexName, idx.isLocal ? QStringLiteral("LSI") : QStringLiteral("GSI"),
            keyText, idx.projectionType, idx.status.isEmpty() ? trText(QStringLiteral("待创建")) : idx.status, capText});
    }
}

void DynamoDbToolsDialog::populateQueryItemsTable(const QVector<DynamoDbaItemEntry> &items) {
    queryResultsTable_->setRowCount(int(items.size()));
    for (int r = 0; r < int(items.size()); ++r) {
        const DynamoDbaItemEntry &e = items.at(r);
        setRowValues(queryResultsTable_, r, QStringList{e.keyJson, e.documentJson, e.attributeJson});
    }
}

void DynamoDbToolsDialog::populateAdvisorTable(const QVector<DynamoDbaAdvisorFinding> &findings) {
    advisorTable_->setRowCount(int(findings.size()));
    const QVector<Qt::Alignment> aligns{Qt::AlignCenter, Qt::AlignLeft | Qt::AlignVCenter, Qt::AlignLeft | Qt::AlignVCenter, Qt::AlignLeft | Qt::AlignVCenter};
    for (int r = 0; r < int(findings.size()); ++r) {
        const DynamoDbaAdvisorFinding &f = findings.at(r);
        setRowValues(advisorTable_, r, QStringList{severityText(f.severity), f.title, f.detail, f.recommendation}, aligns);
    }
}

} // namespace quesail::ui
