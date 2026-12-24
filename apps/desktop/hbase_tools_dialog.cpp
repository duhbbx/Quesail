// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "hbase_tools_dialog.hpp"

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

QFont fixedMonospaceFont() {
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    return QFontDatabase::systemFont(QFontDatabase::FixedFont);
#else
    QFont f(QStringLiteral("Menlo"));
    f.setStyleHint(QFont::Monospace);
    return f;
#endif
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

PushButton *makeBtn(const QString &text,
                    QWidget *parent,
                    const QString &objName = {},
                    bool primary = false) {
    auto *btn = new PushButton(text, parent);
    if (!objName.isEmpty())
        btn->setObjectName(objName);
    if (primary)
        btn->setProperty("primary", true);
    return btn;
}

NumberInput *makeSpin(int minVal,
                      int maxVal,
                      int val,
                      QWidget *parent,
                      const QString &suffix = {},
                      const QString &objName = {}) {
    auto *spin = new NumberInput(parent);
    if (!objName.isEmpty())
        spin->setObjectName(objName);
    spin->setRange(minVal, maxVal);
    spin->setValue(val);
    if (!suffix.isEmpty())
        spin->setSuffix(suffix);
    return spin;
}

TextInput *makeField(const QString &placeholder,
                     QWidget *parent,
                     const QString &text = {},
                     const QString &objName = {}) {
    auto *edit = new TextInput(parent);
    if (!objName.isEmpty())
        edit->setObjectName(objName);
    if (!placeholder.isEmpty())
        edit->setPlaceholderText(placeholder);
    if (!text.isEmpty())
        edit->setText(text);
    return edit;
}

void setRowValues(QTableWidget *table,
                  int row,
                  const QStringList &values,
                  const QVector<Qt::Alignment> &aligns = {}) {
    for (int c = 0; c < int(values.size()); ++c) {
        auto *item = new QTableWidgetItem(values.at(c));
        item->setTextAlignment(c < int(aligns.size()) ? aligns.at(c) : (Qt::AlignLeft | Qt::AlignVCenter));
        table->setItem(row, c, item);
    }
}

QString connectionSubtitle(const ConnectionProfile &profile) {
    const QString host = profile.host.trimmed().isEmpty() ? QStringLiteral("127.0.0.1") : profile.host.trimmed();
    const QString name = profile.name.trimmed().isEmpty() ? host : profile.name.trimmed();
    const int port = profile.port > 0 ? profile.port : 8080;
    const QString user = profile.user.trimmed().isEmpty() ? trText(QStringLiteral("匿名")) : profile.user.trimmed();
    return QStringLiteral("%1  ·  %2:%3  ·  REST  ·  %4").arg(name, host).arg(port).arg(user);
}

QString yn(bool v) {
    return v ? trText(QStringLiteral("是")) : trText(QStringLiteral("否"));
}

Select *makeStringSelect(const QStringList &items, QWidget *parent, const QString &objName = {}) {
    auto *sel = new Select(parent);
    if (!objName.isEmpty())
        sel->setObjectName(objName);
    for (int i = 0; i < int(items.size()); ++i)
        sel->addItem(items.at(i), items.at(i));
    return sel;
}

} // namespace

HBaseToolsDialog::HBaseToolsDialog(const ConnectionProfile &profile,
                                   QWidget *parent,
                                   int initialTab,
                                   const QString &initialTable)
    : Dialog(parent), profile_(profile) {
    setAttribute(Qt::WA_DeleteOnClose, true);
    setObjectName(QStringLiteral("hbaseDbaDialog"));
    setWindowTitle(trText(QStringLiteral("Apache HBase 工具箱")));
    resize(1040, 720);
    setMinimumSize(880, 600);
    buildUi();

    const QString seedTable = initialTable.trimmed();
    if (!seedTable.isEmpty()) {
        schemaTableInput_->setText(seedTable);
        scanTableInput_->setText(seedTable);
        crudTableInput_->setText(seedTable);
        opsTableInput_->setText(seedTable);
    }

    if (initialTab >= 0 && initialTab < pages_->count())
        switchToPage(initialTab);

    applyTheme(this);
    bindThemeRefresh(this, [this] { refreshThemeStyles(); });
    refreshThemeStyles();
    setStatusMessage(trText(QStringLiteral("就绪")));
}

HBaseToolsDialog::~HBaseToolsDialog() {
    if (activeCancel_)
        activeCancel_->store(true);
}

void HBaseToolsDialog::buildUi() {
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
    sidebar_->setObjectName(QStringLiteral("hbaseDbaSidebar"));
    sidebar_->setFixedWidth(196);
    sidebar_->addItems(QStringList{
        trText(QStringLiteral("表与列族结构")),
        trText(QStringLiteral("RowKey 扫描与多版本")),
        trText(QStringLiteral("数据读写模板")),
        trText(QStringLiteral("Region、压缩与快照"))
    });
    topLayout->addWidget(sidebar_);

    pages_ = new QStackedWidget(topPane);
    pages_->setObjectName(QStringLiteral("hbaseDbaPages"));
    pages_->addWidget(buildSchemaPage());
    pages_->addWidget(buildScannerPage());
    pages_->addWidget(buildCrudPage());
    pages_->addWidget(buildDbaOpsPage());
    topLayout->addWidget(pages_, 1);

    connect(sidebar_, &CategoryList::currentRowChanged, pages_, &QStackedWidget::setCurrentIndex);
    sidebar_->setCurrentRow(0);

    splitter->addWidget(topPane);
    splitter->addWidget(buildConsoleCard());
    splitter->setStretchFactor(0, 4);
    splitter->setStretchFactor(1, 1);
    splitter->setSizes(QList<int>{510, 145});
    root->addWidget(splitter, 1);
    root->addWidget(buildFooterBar());
}

QFrame *HBaseToolsDialog::makeCard(QWidget *parent) {
    auto *card = new QFrame(parent);
    styleCardPanel(card);
    cards_.append(card);
    return card;
}

QWidget *HBaseToolsDialog::wrapInScrollPage(QWidget *content) {
    auto *scroll = new QScrollArea(pages_);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    scroll->setWidget(content);
    return scroll;
}

QTableWidget *HBaseToolsDialog::makeStyledTable(const QStringList &headers,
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

QWidget *HBaseToolsDialog::buildHeaderCard() {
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
    auto *title = new QLabel(trText(QStringLiteral("Apache HBase 工具箱")), card);
    applyRelativeFont(title, 3, true);
    textCol->addWidget(title);

    auto *subtitle = new QLabel(connectionSubtitle(profile_), card);
    subtitle->setProperty("i18nSkip", true);
    subtitle->setProperty("muted", true);
    textCol->addWidget(subtitle);
    layout->addLayout(textCol, 1);

    engineBadge_ = makeBadgeLabel(QStringLiteral("Apache HBase"), QStringLiteral("info"), card);
    engineBadge_->setObjectName(QStringLiteral("hbaseDbaEngineBadge"));
    engineBadge_->setProperty("i18nSkip", true);
    statusBadge_ = makeBadgeLabel(trText(QStringLiteral("就绪")), QStringLiteral("default"), card);
    statusBadge_->setObjectName(QStringLiteral("hbaseDbaStatusBadge"));
    refreshTablesBtn_ = makeBtn(trText(QStringLiteral("刷新表目录")), card, QStringLiteral("hbaseRefreshTablesBtn"));
    connect(refreshTablesBtn_, &PushButton::clicked, this, [this] { onLoadTables(); });

    layout->addWidget(engineBadge_);
    layout->addWidget(statusBadge_);
    layout->addWidget(refreshTablesBtn_);
    return card;
}

QWidget *HBaseToolsDialog::buildSchemaPage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(0, 0, 4, 0);
    pageLayout->setSpacing(10);

    // Inspector card
    auto *inspectCard = makeCard(container);
    auto *iLayout = makeCardLayout(inspectCard, trText(QStringLiteral("表与列族结构检查")));
    auto *topRow = new QHBoxLayout();
    topRow->setSpacing(8);

    tablesSelect_ = new Select(inspectCard);
    tablesSelect_->setObjectName(QStringLiteral("hbaseTablesSelect"));
    tablesSelect_->setMinimumWidth(180);
    connect(tablesSelect_, &QComboBox::currentTextChanged, this, [this](const QString &t) {
        if (!t.trimmed().isEmpty()) {
            schemaTableInput_->setText(t.trimmed());
            scanTableInput_->setText(t.trimmed());
            crudTableInput_->setText(t.trimmed());
            opsTableInput_->setText(t.trimmed());
        }
    });
    schemaTableInput_ = makeField(trText(QStringLiteral("表名，例如 ns:users")), inspectCard,
                                  QStringLiteral("default:users"), QStringLiteral("hbaseSchemaTableInput"));
    loadTablesBtn_ = makeBtn(trText(QStringLiteral("读取表目录")), inspectCard, QStringLiteral("hbaseLoadTablesBtn"));
    loadSchemaBtn_ = makeBtn(trText(QStringLiteral("读取 Schema")), inspectCard, QStringLiteral("hbaseLoadSchemaBtn"), true);
    auto *prevTablesBtn = makeBtn(trText(QStringLiteral("预览 tables")), inspectCard, QStringLiteral("hbasePreviewTablesBtn"));
    auto *prevSchemaBtn = makeBtn(trText(QStringLiteral("预览 schema")), inspectCard, QStringLiteral("hbasePreviewSchemaBtn"));
    connect(loadTablesBtn_, &PushButton::clicked, this, [this] { onLoadTables(); });
    connect(loadSchemaBtn_, &PushButton::clicked, this, [this] { onLoadSchema(); });
    connect(prevTablesBtn, &PushButton::clicked, this, [this] { previewTablesCommand(); });
    connect(prevSchemaBtn, &PushButton::clicked, this, [this] { previewSchemaCommand(); });

    topRow->addWidget(new QLabel(trText(QStringLiteral("表")), inspectCard));
    topRow->addWidget(schemaTableInput_, 1);
    topRow->addWidget(tablesSelect_);
    topRow->addWidget(loadTablesBtn_);
    topRow->addWidget(loadSchemaBtn_);
    topRow->addWidget(prevTablesBtn);
    topRow->addWidget(prevSchemaBtn);
    iLayout->addLayout(topRow);

    schemaSummaryLabel_ = new QLabel(trText(QStringLiteral("尚未加载表结构，可直接编辑下方列族草稿生成 DDL 或 REST JSON")), inspectCard);
    schemaSummaryLabel_->setProperty("muted", true);
    schemaSummaryLabel_->setWordWrap(true);
    iLayout->addWidget(schemaSummaryLabel_);

    schemaTable_ = makeStyledTable(
        QStringList{
            trText(QStringLiteral("列族")), QStringLiteral("VERSIONS"), QStringLiteral("MIN_VER"),
            trText(QStringLiteral("TTL (秒)")), QStringLiteral("COMPRESSION"), QStringLiteral("BLOOMFILTER"),
            QStringLiteral("BLOCKSIZE"), QStringLiteral("IN_MEMORY"), QStringLiteral("DATA_BLOCK_ENCODING")
        },
        QVector<int>{100, 78, 74, 82, 108, 108, 90, 86, 130},
        QStringLiteral("hbaseSchemaTable"), inspectCard);
    schemaTable_->setMinimumHeight(140);
    iLayout->addWidget(schemaTable_);
    pageLayout->addWidget(inspectCard);

    // Designer card
    auto *designCard = makeCard(container);
    auto *dLayout = makeCardLayout(designCard, trText(QStringLiteral("表与列族设计器")));
    auto *form = new QFormLayout();
    form->setHorizontalSpacing(12);
    form->setVerticalSpacing(8);

    auto *row1 = new QHBoxLayout();
    cfNameInput_ = makeField(trText(QStringLiteral("列族名称，例如 cf")), designCard, QStringLiteral("cf"), QStringLiteral("hbaseCfNameInput"));
    cfVersionsSpin_ = makeSpin(1, 65535, 3, designCard, {}, QStringLiteral("hbaseCfVersionsSpin"));
    cfMinVersionsSpin_ = makeSpin(0, 65535, 0, designCard, {}, QStringLiteral("hbaseCfMinVersionsSpin"));
    cfTtlSpin_ = makeSpin(-1, 2147483646, -1, designCard, {}, QStringLiteral("hbaseCfTtlSpin"));
    cfTtlSpin_->setToolTip(trText(QStringLiteral("-1 表示 FOREVER（永不过期）")));
    row1->addWidget(cfNameInput_, 1);
    row1->addWidget(new QLabel(QStringLiteral("VERSIONS"), designCard));
    row1->addWidget(cfVersionsSpin_);
    row1->addWidget(new QLabel(QStringLiteral("MIN_VER"), designCard));
    row1->addWidget(cfMinVersionsSpin_);
    row1->addWidget(new QLabel(QStringLiteral("TTL"), designCard));
    row1->addWidget(cfTtlSpin_);
    form->addRow(trText(QStringLiteral("列族与版本")), row1);

    auto *row2 = new QHBoxLayout();
    cfCompressionSelect_ = makeStringSelect(
        QStringList{QStringLiteral("SNAPPY"), QStringLiteral("NONE"), QStringLiteral("GZ"),
                    QStringLiteral("LZ4"), QStringLiteral("ZSTD"), QStringLiteral("BZIP2")},
        designCard, QStringLiteral("hbaseCfCompressionSelect"));
    cfBloomSelect_ = makeStringSelect(
        QStringList{QStringLiteral("ROW"), QStringLiteral("ROWCOL"), QStringLiteral("NONE")},
        designCard, QStringLiteral("hbaseCfBloomSelect"));
    cfEncodingSelect_ = makeStringSelect(
        QStringList{QStringLiteral("FAST_DIFF"), QStringLiteral("NONE"), QStringLiteral("DIFF"),
                    QStringLiteral("PREFIX"), QStringLiteral("ROW_INDEX_V1")},
        designCard, QStringLiteral("hbaseCfEncodingSelect"));
    cfBlockSizeSpin_ = makeSpin(1024, 16 * 1024 * 1024, 65536, designCard, {}, QStringLiteral("hbaseCfBlockSizeSpin"));
    cfInMemoryCheck_ = new CheckBox(QStringLiteral("IN_MEMORY"), designCard);
    cfInMemoryCheck_->setObjectName(QStringLiteral("hbaseCfInMemoryCheck"));
    row2->addWidget(cfCompressionSelect_);
    row2->addWidget(new QLabel(QStringLiteral("BLOOM"), designCard));
    row2->addWidget(cfBloomSelect_);
    row2->addWidget(new QLabel(trText(QStringLiteral("编码")), designCard));
    row2->addWidget(cfEncodingSelect_);
    row2->addWidget(new QLabel(QStringLiteral("BLOCK"), designCard));
    row2->addWidget(cfBlockSizeSpin_);
    row2->addWidget(cfInMemoryCheck_);
    form->addRow(trText(QStringLiteral("存储选项")), row2);

    splitKeysInput_ = makeField(trText(QStringLiteral("预分区键（逗号分隔），例如 202601,202602,202603")),
                                designCard, {}, QStringLiteral("hbaseSplitKeysInput"));
    form->addRow(trText(QStringLiteral("预分区 Split")), splitKeysInput_);
    dLayout->addLayout(form);

    auto *btnRow = new QHBoxLayout();
    btnRow->setSpacing(8);
    auto *addCfBtn = makeBtn(trText(QStringLiteral("加入草稿")), designCard, QStringLiteral("hbaseAddCfBtn"));
    auto *rmCfBtn = makeBtn(trText(QStringLiteral("移除选中列族")), designCard, QStringLiteral("hbaseRemoveCfBtn"));
    auto *createBtn = makeBtn(trText(QStringLiteral("预览 create DDL")), designCard, QStringLiteral("hbasePreviewCreateBtn"), true);
    auto *alterBtn = makeBtn(trText(QStringLiteral("预览 alter 列族")), designCard, QStringLiteral("hbasePreviewAlterBtn"));
    auto *delCfBtn = makeBtn(trText(QStringLiteral("预览删除列族")), designCard, QStringLiteral("hbasePreviewDeleteCfBtn"));
    auto *restBtn = makeBtn(trText(QStringLiteral("预览 REST Schema")), designCard, QStringLiteral("hbasePreviewRestSchemaBtn"));
    connect(addCfBtn, &PushButton::clicked, this, [this] { onAddOrUpdateCfDraft(); });
    connect(rmCfBtn, &PushButton::clicked, this, [this] { onRemoveSelectedCfDraft(); });
    connect(createBtn, &PushButton::clicked, this, [this] { previewCreateTableShell(); });
    connect(alterBtn, &PushButton::clicked, this, [this] { previewAlterColumnFamilyShell(false); });
    connect(delCfBtn, &PushButton::clicked, this, [this] { previewAlterColumnFamilyShell(true); });
    connect(restBtn, &PushButton::clicked, this, [this] { previewRestSchemaJson(); });
    btnRow->addWidget(addCfBtn);
    btnRow->addWidget(rmCfBtn);
    btnRow->addStretch(1);
    btnRow->addWidget(createBtn);
    btnRow->addWidget(alterBtn);
    btnRow->addWidget(delCfBtn);
    btnRow->addWidget(restBtn);
    dLayout->addLayout(btnRow);

    pageLayout->addWidget(designCard);
    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *HBaseToolsDialog::buildScannerPage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(0, 0, 4, 0);
    pageLayout->setSpacing(10);

    auto *card = makeCard(container);
    auto *layout = makeCardLayout(card, trText(QStringLiteral("RowKey 前缀与范围扫描（多版本时间轴）")));

    auto *formRow = new QHBoxLayout();
    formRow->setSpacing(8);
    scanTableInput_ = makeField(trText(QStringLiteral("表名")), card, QStringLiteral("default:users"), QStringLiteral("hbaseScanTableInput"));
    scanStartRowInput_ = makeField(trText(QStringLiteral("起始 RowKey / 前缀（可选）")), card, {}, QStringLiteral("hbaseScanStartRowInput"));
    scanMaxRowsSpin_ = makeSpin(1, 100, 50, card, {}, QStringLiteral("hbaseScanMaxRowsSpin"));
    valueEncodingSelect_ = new Select(card);
    valueEncodingSelect_->setObjectName(QStringLiteral("hbaseValueEncodingSelect"));
    valueEncodingSelect_->addItem(QStringLiteral("UTF-8"), int(HBaseValueEncoding::Utf8));
    valueEncodingSelect_->addItem(QStringLiteral("Hex"), int(HBaseValueEncoding::Hex));
    connect(valueEncodingSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this] {
        populateRowsTable();
    });

    formRow->addWidget(new QLabel(trText(QStringLiteral("表")), card));
    formRow->addWidget(scanTableInput_, 1);
    formRow->addWidget(new QLabel(QStringLiteral("startRow"), card));
    formRow->addWidget(scanStartRowInput_, 2);
    formRow->addWidget(new QLabel(trText(QStringLiteral("行数")), card));
    formRow->addWidget(scanMaxRowsSpin_);
    formRow->addWidget(new QLabel(trText(QStringLiteral("解码")), card));
    formRow->addWidget(valueEncodingSelect_);
    layout->addLayout(formRow);

    auto *btnRow = new QHBoxLayout();
    btnRow->setSpacing(8);
    scanLoadBtn_ = makeBtn(trText(QStringLiteral("执行扫描")), card, QStringLiteral("hbaseScanLoadBtn"), true);
    auto *prevCmdBtn = makeBtn(trText(QStringLiteral("预览 rows 命令")), card, QStringLiteral("hbasePreviewRowsBtn"));
    auto *expJsonBtn = makeBtn(trText(QStringLiteral("导出 JSON")), card, QStringLiteral("hbaseExportJsonBtn"));
    auto *expCsvBtn = makeBtn(trText(QStringLiteral("导出 CSV")), card, QStringLiteral("hbaseExportCsvBtn"));
    connect(scanLoadBtn_, &PushButton::clicked, this, [this] { onLoadRows(); });
    connect(prevCmdBtn, &PushButton::clicked, this, [this] { previewRowsCommand(); });
    connect(expJsonBtn, &PushButton::clicked, this, [this] { exportLoadedRowsJson(); });
    connect(expCsvBtn, &PushButton::clicked, this, [this] { exportLoadedRowsCsv(); });
    btnRow->addWidget(scanLoadBtn_);
    btnRow->addWidget(prevCmdBtn);
    btnRow->addStretch(1);
    btnRow->addWidget(expJsonBtn);
    btnRow->addWidget(expCsvBtn);
    layout->addLayout(btnRow);

    scanSummaryLabel_ = new QLabel(trText(QStringLiteral("结果按 RowKey -> cf:qualifier -> 时间戳降序排列；可随时在 UTF-8 与 Hex 之间切换")), card);
    scanSummaryLabel_->setProperty("muted", true);
    scanSummaryLabel_->setWordWrap(true);
    layout->addWidget(scanSummaryLabel_);

    scanTable_ = makeStyledTable(
        QStringList{
            QStringLiteral("RowKey"), trText(QStringLiteral("列 (cf:qualifier)")),
            trText(QStringLiteral("版本序号")), trText(QStringLiteral("时间戳 (ms)")),
            trText(QStringLiteral("UTC 时间")), trText(QStringLiteral("值（已解码）"))
        },
        QVector<int>{170, 150, 74, 125, 175, 220},
        QStringLiteral("hbaseScanTable"), card);
    scanTable_->setMinimumHeight(260);
    layout->addWidget(scanTable_);

    pageLayout->addWidget(card);
    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *HBaseToolsDialog::buildCrudPage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(0, 0, 4, 0);
    pageLayout->setSpacing(10);

    auto *card = makeCard(container);
    auto *layout = makeCardLayout(card, trText(QStringLiteral("Get / Put / Delete / Increment / Append Shell 模板")));
    auto *form = new QFormLayout();
    form->setHorizontalSpacing(12);
    form->setVerticalSpacing(8);

    crudTableInput_ = makeField(trText(QStringLiteral("表名")), card, QStringLiteral("default:users"), QStringLiteral("hbaseCrudTableInput"));
    crudRowKeyInput_ = makeField(trText(QStringLiteral("RowKey")), card, QStringLiteral("user#1001"), QStringLiteral("hbaseCrudRowKeyInput"));
    auto *rkRow = new QHBoxLayout();
    rkRow->addWidget(crudTableInput_, 1);
    rkRow->addWidget(new QLabel(QStringLiteral("RowKey"), card));
    rkRow->addWidget(crudRowKeyInput_, 1);
    form->addRow(trText(QStringLiteral("目标表与键")), rkRow);

    crudCfInput_ = makeField(trText(QStringLiteral("列族")), card, QStringLiteral("cf"), QStringLiteral("hbaseCrudCfInput"));
    crudQualifierInput_ = makeField(trText(QStringLiteral("Qualifier")), card, QStringLiteral("name"), QStringLiteral("hbaseCrudQualifierInput"));
    auto *colRow = new QHBoxLayout();
    colRow->addWidget(crudCfInput_, 1);
    colRow->addWidget(new QLabel(QStringLiteral(":"), card));
    colRow->addWidget(crudQualifierInput_, 1);
    form->addRow(trText(QStringLiteral("列族与列名")), colRow);

    crudValueInput_ = makeField(trText(QStringLiteral("写入或追加值")), card, QStringLiteral("alice"), QStringLiteral("hbaseCrudValueInput"));
    form->addRow(trText(QStringLiteral("单元格值")), crudValueInput_);

    crudTimestampInput_ = makeField(trText(QStringLiteral("留空或 0 使用服务端时间戳")), card, {}, QStringLiteral("hbaseCrudTimestampInput"));
    crudIncrSpin_ = makeSpin(-1000000, 1000000, 1, card, {}, QStringLiteral("hbaseCrudIncrSpin"));
    crudGetVersionsSpin_ = makeSpin(1, 1000, 3, card, {}, QStringLiteral("hbaseCrudGetVersionsSpin"));
    crudDeleteAllCheck_ = new CheckBox(trText(QStringLiteral("deleteall 删除所有版本")), card);
    crudDeleteAllCheck_->setObjectName(QStringLiteral("hbaseCrudDeleteAllCheck"));
    auto *optRow = new QHBoxLayout();
    optRow->addWidget(crudTimestampInput_, 1);
    optRow->addWidget(new QLabel(trText(QStringLiteral("步长")), card));
    optRow->addWidget(crudIncrSpin_);
    optRow->addWidget(new QLabel(QStringLiteral("VERSIONS"), card));
    optRow->addWidget(crudGetVersionsSpin_);
    optRow->addWidget(crudDeleteAllCheck_);
    form->addRow(trText(QStringLiteral("版本与选项")), optRow);
    layout->addLayout(form);

    auto *btnRow = new QHBoxLayout();
    btnRow->setSpacing(8);
    auto *getBtn = makeBtn(trText(QStringLiteral("预览 Get")), card, QStringLiteral("hbasePreviewGetBtn"));
    auto *putBtn = makeBtn(trText(QStringLiteral("预览 Put")), card, QStringLiteral("hbasePreviewPutBtn"), true);
    auto *delBtn = makeBtn(trText(QStringLiteral("预览 Delete")), card, QStringLiteral("hbasePreviewDeleteBtn"));
    auto *incrBtn = makeBtn(trText(QStringLiteral("预览 Increment")), card, QStringLiteral("hbasePreviewIncrBtn"));
    auto *appBtn = makeBtn(trText(QStringLiteral("预览 Append")), card, QStringLiteral("hbasePreviewAppendBtn"));
    connect(getBtn, &PushButton::clicked, this, [this] { previewGetShell(); });
    connect(putBtn, &PushButton::clicked, this, [this] { previewPutShell(); });
    connect(delBtn, &PushButton::clicked, this, [this] { previewDeleteShell(); });
    connect(incrBtn, &PushButton::clicked, this, [this] { previewIncrementShell(); });
    connect(appBtn, &PushButton::clicked, this, [this] { previewAppendShell(); });
    btnRow->addWidget(getBtn);
    btnRow->addWidget(putBtn);
    btnRow->addWidget(delBtn);
    btnRow->addWidget(incrBtn);
    btnRow->addWidget(appBtn);
    btnRow->addStretch(1);
    layout->addLayout(btnRow);
    pageLayout->addWidget(card);

    // Quick Base64 utility card
    auto *b64Card = makeCard(container);
    auto *b64Layout = makeCardLayout(b64Card, trText(QStringLiteral("Base64 编解码小工具")));
    auto *b64Row = new QHBoxLayout();
    b64ToolInput_ = makeField(trText(QStringLiteral("输入文本或 Base64")), b64Card, {}, QStringLiteral("hbaseB64Input"));
    b64ToolOutput_ = makeField(trText(QStringLiteral("输出")), b64Card, {}, QStringLiteral("hbaseB64Output"));
    b64ToolOutput_->setReadOnly(true);
    auto *encBtn = makeBtn(trText(QStringLiteral("编码为 Base64")), b64Card);
    auto *decUtf8Btn = makeBtn(trText(QStringLiteral("解码 UTF-8")), b64Card);
    auto *decHexBtn = makeBtn(trText(QStringLiteral("解码 Hex")), b64Card);
    connect(encBtn, &PushButton::clicked, this, [this] {
        b64ToolOutput_->setText(encodeHBaseBase64(b64ToolInput_->text()));
    });
    connect(decUtf8Btn, &PushButton::clicked, this, [this] {
        b64ToolOutput_->setText(decodeHBaseBase64(b64ToolInput_->text(), HBaseValueEncoding::Utf8));
    });
    connect(decHexBtn, &PushButton::clicked, this, [this] {
        b64ToolOutput_->setText(decodeHBaseBase64(b64ToolInput_->text(), HBaseValueEncoding::Hex));
    });
    b64Row->addWidget(b64ToolInput_, 1);
    b64Row->addWidget(encBtn);
    b64Row->addWidget(decUtf8Btn);
    b64Row->addWidget(decHexBtn);
    b64Row->addWidget(b64ToolOutput_, 1);
    b64Layout->addLayout(b64Row);
    pageLayout->addWidget(b64Card);

    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *HBaseToolsDialog::buildDbaOpsPage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(0, 0, 4, 0);
    pageLayout->setSpacing(10);

    // Region distribution & skew card
    auto *regionCard = makeCard(container);
    auto *rLayout = makeCardLayout(regionCard, trText(QStringLiteral("Region 分布与热点倾斜诊断")));
    auto *rTopRow = new QHBoxLayout();
    opsTableInput_ = makeField(trText(QStringLiteral("表名或 Region 名")), regionCard, QStringLiteral("default:users"), QStringLiteral("hbaseOpsTableInput"));
    auto *statusDetBtn = makeBtn(trText(QStringLiteral("status 'detailed'")), regionCard, QStringLiteral("hbaseStatusDetailedBtn"));
    auto *statusSimpleBtn = makeBtn(trText(QStringLiteral("status 'simple'")), regionCard);
    auto *metaScanBtn = makeBtn(trText(QStringLiteral("扫描 hbase:meta")), regionCard, QStringLiteral("hbaseMetaScanBtn"), true);
    connect(statusDetBtn, &PushButton::clicked, this, [this] { previewClusterStatusShell(true); });
    connect(statusSimpleBtn, &PushButton::clicked, this, [this] { previewClusterStatusShell(false); });
    connect(metaScanBtn, &PushButton::clicked, this, [this] { previewMetaRegionScanShell(); });
    rTopRow->addWidget(new QLabel(trText(QStringLiteral("目标")), regionCard));
    rTopRow->addWidget(opsTableInput_, 1);
    rTopRow->addWidget(statusDetBtn);
    rTopRow->addWidget(statusSimpleBtn);
    rTopRow->addWidget(metaScanBtn);
    rLayout->addLayout(rTopRow);

    regionSamplesInput_ = new MultiLineInput(regionCard);
    regionSamplesInput_->setObjectName(QStringLiteral("hbaseRegionSamplesInput"));
    regionSamplesInput_->setMaximumHeight(72);
    regionSamplesInput_->setFont(fixedMonospaceFont());
    regionSamplesInput_->setProperty("i18nSkip", true);
    regionSamplesInput_->setPlaceholderText(QStringLiteral("rs-1:16020,region_a,1200,512\nrs-1:16020,region_b,900,480\nrs-2:16020,region_c,300,200"));
    rLayout->addWidget(regionSamplesInput_);

    auto *skewBtnRow = new QHBoxLayout();
    skewSummaryLabel_ = new QLabel(trText(QStringLiteral("按 server,region,requests,storefileMB 粘贴样本后可计算倾斜比")), regionCard);
    skewSummaryLabel_->setProperty("muted", true);
    skewSummaryLabel_->setWordWrap(true);
    auto *analyzeBtn = makeBtn(trText(QStringLiteral("分析 Region 倾斜")), regionCard, QStringLiteral("hbaseAnalyzeSkewBtn"));
    connect(analyzeBtn, &PushButton::clicked, this, [this] { analyzeManualRegionSkew(); });
    skewBtnRow->addWidget(skewSummaryLabel_, 1);
    skewBtnRow->addWidget(analyzeBtn);
    rLayout->addLayout(skewBtnRow);

    skewTable_ = makeStyledTable(
        QStringList{QStringLiteral("RegionServer"), trText(QStringLiteral("Region 数量")), trText(QStringLiteral("占比"))},
        QVector<int>{260, 110, 100}, QStringLiteral("hbaseSkewTable"), regionCard);
    skewTable_->setMinimumHeight(96);
    skewTable_->setMaximumHeight(130);
    rLayout->addWidget(skewTable_);
    pageLayout->addWidget(regionCard);

    // Table lifecycle, Flush, Compaction, Split & Merge card
    auto *maintCard = makeCard(container);
    auto *mLayout = makeCardLayout(maintCard, trText(QStringLiteral("启停表、Flush、压缩与 Split / Merge")));
    auto *mBtnRow = new QHBoxLayout();
    mBtnRow->setSpacing(8);
    auto *enableBtn = makeBtn(trText(QStringLiteral("预览 enable")), maintCard, QStringLiteral("hbaseEnableBtn"));
    auto *disableBtn = makeBtn(trText(QStringLiteral("预览 disable")), maintCard, QStringLiteral("hbaseDisableBtn"));
    auto *flushBtn = makeBtn(trText(QStringLiteral("预览 flush")), maintCard, QStringLiteral("hbaseFlushBtn"));
    auto *minorBtn = makeBtn(trText(QStringLiteral("预览 Minor 压缩")), maintCard, QStringLiteral("hbaseMinorCompactBtn"));
    auto *majorBtn = makeBtn(trText(QStringLiteral("预览 Major 压缩")), maintCard, QStringLiteral("hbaseMajorCompactBtn"), true);
    connect(enableBtn, &PushButton::clicked, this, [this] { previewTableToggleShell(true); });
    connect(disableBtn, &PushButton::clicked, this, [this] { previewTableToggleShell(false); });
    connect(flushBtn, &PushButton::clicked, this, [this] { previewFlushShell(); });
    connect(minorBtn, &PushButton::clicked, this, [this] { previewCompactionShell(false); });
    connect(majorBtn, &PushButton::clicked, this, [this] { previewCompactionShell(true); });
    mBtnRow->addWidget(enableBtn);
    mBtnRow->addWidget(disableBtn);
    mBtnRow->addWidget(flushBtn);
    mBtnRow->addWidget(minorBtn);
    mBtnRow->addWidget(majorBtn);
    mBtnRow->addStretch(1);
    mLayout->addLayout(mBtnRow);

    auto *splitRow = new QHBoxLayout();
    opsSplitPointInput_ = makeField(trText(QStringLiteral("Split 点（留空自动切分）")), maintCard, {}, QStringLiteral("hbaseSplitPointInput"));
    auto *splitBtn = makeBtn(trText(QStringLiteral("预览 split")), maintCard, QStringLiteral("hbaseSplitBtn"));
    connect(splitBtn, &PushButton::clicked, this, [this] { previewSplitShell(); });
    splitRow->addWidget(new QLabel(QStringLiteral("splitKey"), maintCard));
    splitRow->addWidget(opsSplitPointInput_, 1);
    splitRow->addWidget(splitBtn);
    mLayout->addLayout(splitRow);

    auto *mergeRow = new QHBoxLayout();
    opsMergeRegionAInput_ = makeField(trText(QStringLiteral("encoded Region A")), maintCard, {}, QStringLiteral("hbaseMergeRegionAInput"));
    opsMergeRegionBInput_ = makeField(trText(QStringLiteral("encoded Region B")), maintCard, {}, QStringLiteral("hbaseMergeRegionBInput"));
    opsMergeForceCheck_ = new CheckBox(QStringLiteral("force"), maintCard);
    auto *mergeBtn = makeBtn(trText(QStringLiteral("预览 merge_region")), maintCard, QStringLiteral("hbaseMergeBtn"));
    connect(mergeBtn, &PushButton::clicked, this, [this] { previewMergeRegionShell(); });
    mergeRow->addWidget(opsMergeRegionAInput_, 1);
    mergeRow->addWidget(opsMergeRegionBInput_, 1);
    mergeRow->addWidget(opsMergeForceCheck_);
    mergeRow->addWidget(mergeBtn);
    mLayout->addLayout(mergeRow);
    pageLayout->addWidget(maintCard);

    // Snapshot & Balancer card
    auto *snapCard = makeCard(container);
    auto *sLayout = makeCardLayout(snapCard, trText(QStringLiteral("快照管理与集群均衡器")));
    auto *sForm = new QHBoxLayout();
    opsSnapshotInput_ = makeField(trText(QStringLiteral("快照名，例如 snap_20261224")), snapCard, QStringLiteral("snap_backup"), QStringLiteral("hbaseSnapshotInput"));
    opsCloneTargetInput_ = makeField(trText(QStringLiteral("克隆目标表名")), snapCard, QStringLiteral("default:users_clone"), QStringLiteral("hbaseCloneTargetInput"));
    sForm->addWidget(new QLabel(trText(QStringLiteral("快照名")), snapCard));
    sForm->addWidget(opsSnapshotInput_, 1);
    sForm->addWidget(new QLabel(trText(QStringLiteral("克隆表")), snapCard));
    sForm->addWidget(opsCloneTargetInput_, 1);
    sLayout->addLayout(sForm);

    auto *sBtnRow = new QHBoxLayout();
    sBtnRow->setSpacing(8);
    auto *snapCreateBtn = makeBtn(trText(QStringLiteral("预览 snapshot")), snapCard, QStringLiteral("hbaseSnapshotBtn"), true);
    auto *snapListBtn = makeBtn(trText(QStringLiteral("预览 list_snapshots")), snapCard);
    auto *snapCloneBtn = makeBtn(trText(QStringLiteral("预览 clone_snapshot")), snapCard);
    auto *snapRestoreBtn = makeBtn(trText(QStringLiteral("预览 restore_snapshot")), snapCard);
    auto *snapDelBtn = makeBtn(trText(QStringLiteral("预览 delete_snapshot")), snapCard);
    connect(snapCreateBtn, &PushButton::clicked, this, [this] { previewSnapshotShell(); });
    connect(snapListBtn, &PushButton::clicked, this, [this] { previewListSnapshotsShell(); });
    connect(snapCloneBtn, &PushButton::clicked, this, [this] { previewCloneSnapshotShell(); });
    connect(snapRestoreBtn, &PushButton::clicked, this, [this] { previewRestoreSnapshotShell(); });
    connect(snapDelBtn, &PushButton::clicked, this, [this] { previewDeleteSnapshotShell(); });
    sBtnRow->addWidget(snapCreateBtn);
    sBtnRow->addWidget(snapListBtn);
    sBtnRow->addWidget(snapCloneBtn);
    sBtnRow->addWidget(snapRestoreBtn);
    sBtnRow->addWidget(snapDelBtn);
    sBtnRow->addStretch(1);
    sLayout->addLayout(sBtnRow);

    auto *balRow = new QHBoxLayout();
    opsBalancerSwitchCheck_ = new CheckBox(trText(QStringLiteral("同时生成 balance_switch")), snapCard);
    opsBalancerRunCheck_ = new CheckBox(trText(QStringLiteral("立即执行 balancer")), snapCard);
    opsBalancerRunCheck_->setChecked(true);
    auto *balBtn = makeBtn(trText(QStringLiteral("预览均衡器命令")), snapCard, QStringLiteral("hbaseBalancerBtn"));
    connect(balBtn, &PushButton::clicked, this, [this] { previewBalancerShell(); });
    balRow->addWidget(opsBalancerSwitchCheck_);
    balRow->addWidget(opsBalancerRunCheck_);
    balRow->addStretch(1);
    balRow->addWidget(balBtn);
    sLayout->addLayout(balRow);

    pageLayout->addWidget(snapCard);
    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *HBaseToolsDialog::buildConsoleCard() {
    auto *card = makeCard(this);
    auto *layout = new QVBoxLayout(card);
    layout->setContentsMargins(14, 10, 14, 10);
    layout->setSpacing(6);

    auto *header = new QHBoxLayout();
    auto *title = new QLabel(trText(QStringLiteral("命令预览与执行日志")), card);
    applyRelativeFont(title, 0, true);
    auto *copyBtn = makeBtn(trText(QStringLiteral("复制")), card);
    auto *clearBtn = makeBtn(trText(QStringLiteral("清空")), card);
    connect(copyBtn, &PushButton::clicked, this, [this] {
        if (auto *cb = QApplication::clipboard())
            cb->setText(consoleOutput_->toPlainText());
        setStatusMessage(trText(QStringLiteral("已复制到剪贴板")));
    });
    connect(clearBtn, &PushButton::clicked, this, [this] { consoleOutput_->clear(); });
    header->addWidget(title);
    header->addStretch(1);
    header->addWidget(copyBtn);
    header->addWidget(clearBtn);
    layout->addLayout(header);

    consoleOutput_ = new MultiLineInput(card);
    consoleOutput_->setObjectName(QStringLiteral("hbaseDbaConsole"));
    consoleOutput_->setReadOnly(true);
    consoleOutput_->setProperty("i18nSkip", true);
    consoleOutput_->setFont(fixedMonospaceFont());
    layout->addWidget(consoleOutput_, 1);
    return card;
}

QWidget *HBaseToolsDialog::buildFooterBar() {
    auto *bar = new QWidget(this);
    auto *layout = new QHBoxLayout(bar);
    layout->setContentsMargins(2, 0, 2, 0);
    layout->setSpacing(8);

    footerStatus_ = new SingleLineStatusLabel(bar);
    footerStatus_->setObjectName(QStringLiteral("hbaseDbaStatusLabel"));
    footerStatus_->setProperty("i18nSkip", true);
    cancelBtn_ = makeBtn(trText(QStringLiteral("取消任务")), bar);
    cancelBtn_->setEnabled(false);
    closeBtn_ = makeBtn(trText(QStringLiteral("关闭")), bar);
    connect(cancelBtn_, &PushButton::clicked, this, [this] { cancelActiveTask(); });
    connect(closeBtn_, &PushButton::clicked, this, &QDialog::close);

    layout->addWidget(footerStatus_, 1);
    layout->addWidget(cancelBtn_);
    layout->addWidget(closeBtn_);
    return bar;
}

void HBaseToolsDialog::refreshThemeStyles() {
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

void HBaseToolsDialog::switchToPage(int index) {
    if (sidebar_ && pages_ && index >= 0 && index < pages_->count()) {
        sidebar_->setCurrentRow(index);
        pages_->setCurrentIndex(index);
    }
}

int HBaseToolsDialog::currentPageIndex() const {
    return pages_ ? pages_->currentIndex() : -1;
}

QString HBaseToolsDialog::consoleText() const {
    return consoleOutput_ ? consoleOutput_->toPlainText() : QString{};
}

void HBaseToolsDialog::setTableFormValues(const QString &tableName,
                                          const QString &cfName,
                                          int versions,
                                          const QString &compression,
                                          const QString &bloomFilter) {
    if (schemaTableInput_)
        schemaTableInput_->setText(tableName);
    if (cfNameInput_)
        cfNameInput_->setText(cfName);
    if (cfVersionsSpin_)
        cfVersionsSpin_->setValue(versions);
    if (cfCompressionSelect_ && !compression.trimmed().isEmpty()) {
        const int idx = cfCompressionSelect_->findData(compression.trimmed().toUpper());
        if (idx >= 0)
            cfCompressionSelect_->setCurrentIndex(idx);
    }
    if (cfBloomSelect_ && !bloomFilter.trimmed().isEmpty()) {
        const int idx = cfBloomSelect_->findData(bloomFilter.trimmed().toUpper());
        if (idx >= 0)
            cfBloomSelect_->setCurrentIndex(idx);
    }
}

void HBaseToolsDialog::setScanFormValues(const QString &tableName,
                                         const QString &startRow,
                                         int maxRows,
                                         HBaseValueEncoding encoding) {
    if (scanTableInput_)
        scanTableInput_->setText(tableName);
    if (scanStartRowInput_)
        scanStartRowInput_->setText(startRow);
    if (scanMaxRowsSpin_)
        scanMaxRowsSpin_->setValue(maxRows);
    if (valueEncodingSelect_) {
        const int idx = valueEncodingSelect_->findData(int(encoding));
        if (idx >= 0)
            valueEncodingSelect_->setCurrentIndex(idx);
    }
}

void HBaseToolsDialog::setCrudFormValues(const QString &tableName,
                                         const QString &rowKey,
                                         const QString &cf,
                                         const QString &qualifier,
                                         const QString &value,
                                         qint64 timestampMs,
                                         qint64 incrementAmount) {
    if (crudTableInput_)
        crudTableInput_->setText(tableName);
    if (crudRowKeyInput_)
        crudRowKeyInput_->setText(rowKey);
    if (crudCfInput_)
        crudCfInput_->setText(cf);
    if (crudQualifierInput_)
        crudQualifierInput_->setText(qualifier);
    if (crudValueInput_)
        crudValueInput_->setText(value);
    if (crudTimestampInput_)
        crudTimestampInput_->setText(timestampMs > 0 ? QString::number(timestampMs) : QString{});
    if (crudIncrSpin_)
        crudIncrSpin_->setValue(int(incrementAmount));
}

void HBaseToolsDialog::setOpsFormValues(const QString &tableOrRegion,
                                        const QString &splitPoint,
                                        const QString &snapshotName,
                                        const QString &cloneTargetTable) {
    if (opsTableInput_)
        opsTableInput_->setText(tableOrRegion);
    if (opsSplitPointInput_)
        opsSplitPointInput_->setText(splitPoint);
    if (opsSnapshotInput_ && !snapshotName.isEmpty())
        opsSnapshotInput_->setText(snapshotName);
    if (opsCloneTargetInput_ && !cloneTargetTable.isEmpty())
        opsCloneTargetInput_->setText(cloneTargetTable);
}

void HBaseToolsDialog::loadRowsForDisplay(const QVector<HBaseRowEntry> &rows) {
    loadedRows_ = rows;
    populateRowsTable();
}

void HBaseToolsDialog::appendConsole(const QString &text) {
    if (!consoleOutput_)
        return;
    if (!consoleOutput_->toPlainText().isEmpty())
        consoleOutput_->appendPlainText(QString{});
    consoleOutput_->appendPlainText(text);
}

void HBaseToolsDialog::setStatusMessage(const QString &text, const QString &tone) {
    if (footerStatus_) {
        footerStatus_->setText(text);
        setStatusLabelTone(footerStatus_, tone);
    }
}

void HBaseToolsDialog::setHeaderBadge(const QString &text, const QString &kind) {
    if (!statusBadge_)
        return;
    statusBadge_->setText(text);
    statusBadge_->setProperty("badgeKind", kind);
    if (auto *st = statusBadge_->style()) {
        st->unpolish(statusBadge_);
        st->polish(statusBadge_);
    }
}

void HBaseToolsDialog::setBusy(bool busy, const QString &message) {
    busy_ = busy;
    if (cancelBtn_)
        cancelBtn_->setEnabled(busy);
    PushButton *const btns[] = {refreshTablesBtn_, loadTablesBtn_, loadSchemaBtn_, scanLoadBtn_};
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

void HBaseToolsDialog::cancelActiveTask() {
    if (activeCancel_) {
        activeCancel_->store(true);
        setStatusMessage(trText(QStringLiteral("正在取消任务")), QStringLiteral("warning"));
    }
}

void HBaseToolsDialog::startWorker(
    const QString &taskLabel,
    std::function<void(const Cancellation &, QPointer<HBaseToolsDialog>)> task) {
    if (busy_) {
        setStatusMessage(trText(QStringLiteral("已有后台任务正在运行")), QStringLiteral("warning"));
        return;
    }
    activeCancel_ = cancellation();
    const Cancellation cancel = activeCancel_;
    QPointer<HBaseToolsDialog> self(this);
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

void HBaseToolsDialog::finishWorkerWithError(const QString &error) {
    appendConsole(error);
    setHeaderBadge(trText(QStringLiteral("失败")), QStringLiteral("danger"));
    setStatusMessage(error, QStringLiteral("danger"));
    setBusy(false);
}

void HBaseToolsDialog::runFetchCommand(const QString &taskLabel,
                                       const QString &title,
                                       const QString &commandJson,
                                       int maxRows,
                                       std::function<void(const QueryResult &)> onSuccess) {
    appendConsole(QStringLiteral("// %1\n%2").arg(title, commandJson));
    const ConnectionProfile prof = profile_;
    const QueryLimits limits{std::max(1, std::min(maxRows, 100)), 4 * 1024 * 1024, 65536};
    startWorker(taskLabel, [prof, commandJson, limits, onSuccess = std::move(onSuccess)](
                               const Cancellation &cancel, QPointer<HBaseToolsDialog> self) mutable {
        const QueryResult res = executeHBaseCommand(prof, commandJson, cancel, limits);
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

void HBaseToolsDialog::previewText(const QString &title, const QString &body, const QString &statusMsg) {
    appendConsole(QStringLiteral("// %1\n%2").arg(title, body));
    setStatusMessage(statusMsg);
}

HBaseColumnFamilySpec HBaseToolsDialog::currentCfDraft() const {
    HBaseColumnFamilySpec cf;
    cf.name = cfNameInput_ ? cfNameInput_->text().trimmed() : QString{};
    cf.versions = cfVersionsSpin_ ? cfVersionsSpin_->value() : 1;
    cf.minVersions = cfMinVersionsSpin_ ? cfMinVersionsSpin_->value() : 0;
    cf.ttlSeconds = cfTtlSpin_ ? cfTtlSpin_->value() : -1;
    cf.compression = cfCompressionSelect_ ? cfCompressionSelect_->currentData().toString() : QStringLiteral("NONE");
    cf.bloomFilter = cfBloomSelect_ ? cfBloomSelect_->currentData().toString() : QStringLiteral("ROW");
    cf.blockSizeBytes = cfBlockSizeSpin_ ? cfBlockSizeSpin_->value() : 65536;
    cf.inMemory = cfInMemoryCheck_ && cfInMemoryCheck_->isChecked();
    cf.dataBlockEncoding = cfEncodingSelect_ ? cfEncodingSelect_->currentData().toString() : QStringLiteral("NONE");
    return cf;
}

HBaseCrudInput HBaseToolsDialog::currentCrudInput() const {
    HBaseCrudInput in;
    in.table = effectiveTable(crudTableInput_);
    in.rowKey = crudRowKeyInput_ ? crudRowKeyInput_->text() : QString{};
    in.columnFamily = crudCfInput_ ? crudCfInput_->text().trimmed() : QString{};
    in.qualifier = crudQualifierInput_ ? crudQualifierInput_->text() : QString{};
    in.value = crudValueInput_ ? crudValueInput_->text() : QString{};
    if (crudTimestampInput_) {
        bool ok = false;
        const qint64 ts = crudTimestampInput_->text().trimmed().toLongLong(&ok);
        in.timestampMs = (ok && ts > 0) ? ts : 0;
    }
    in.incrementAmount = crudIncrSpin_ ? qint64(crudIncrSpin_->value()) : 1;
    return in;
}

HBaseValueEncoding HBaseToolsDialog::currentValueEncoding() const {
    if (!valueEncodingSelect_)
        return HBaseValueEncoding::Utf8;
    return static_cast<HBaseValueEncoding>(valueEncodingSelect_->currentData().toInt());
}

QString HBaseToolsDialog::effectiveTable(TextInput *input) const {
    if (input && !input->text().trimmed().isEmpty())
        return input->text().trimmed();
    return QStringLiteral("default:users");
}

QStringList HBaseToolsDialog::parseSplitKeys() const {
    if (!splitKeysInput_)
        return {};
    const QStringList raw = splitKeysInput_->text().split(QLatin1Char(','));
    QStringList out;
    for (int i = 0; i < int(raw.size()); ++i) {
        const QString item = raw.at(i).trimmed();
        if (!item.isEmpty())
            out.append(item);
    }
    return out;
}

void HBaseToolsDialog::previewTablesCommand() {
    previewText(QStringLiteral("HBase REST tables"), buildHBaseTablesCommand(), trText(QStringLiteral("已生成表目录 REST 命令预览")));
}
void HBaseToolsDialog::previewSchemaCommand() {
    try { previewText(QStringLiteral("HBase REST schema"), buildHBaseSchemaCommand(effectiveTable(schemaTableInput_)), trText(QStringLiteral("已生成表结构 REST 命令预览"))); }
    catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void HBaseToolsDialog::previewCreateTableShell() {
    try {
        QVector<HBaseColumnFamilySpec> families = cfDrafts_.isEmpty() ? QVector<HBaseColumnFamilySpec>{currentCfDraft()} : cfDrafts_;
        previewText(QStringLiteral("HBase Shell create"), buildHBaseCreateTableShell(effectiveTable(schemaTableInput_), families, parseSplitKeys()), trText(QStringLiteral("已生成建表 Shell DDL 预览")));
    } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void HBaseToolsDialog::previewAlterColumnFamilyShell(bool isDelete) {
    try { previewText(isDelete ? QStringLiteral("HBase Shell delete CF") : QStringLiteral("HBase Shell alter CF"), buildHBaseAlterColumnFamilyShell(effectiveTable(schemaTableInput_), currentCfDraft(), isDelete), trText(QStringLiteral("已生成列族变更 Shell DDL 预览"))); }
    catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void HBaseToolsDialog::previewRestSchemaJson() {
    try {
        QVector<HBaseColumnFamilySpec> families = cfDrafts_.isEmpty() ? QVector<HBaseColumnFamilySpec>{currentCfDraft()} : cfDrafts_;
        previewText(QStringLiteral("HBase REST Schema JSON"), buildHBaseRestSchemaJson(effectiveTable(schemaTableInput_), families), trText(QStringLiteral("已生成 REST Schema JSON 预览")));
    } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void HBaseToolsDialog::previewRowsCommand() {
    try { previewText(QStringLiteral("HBase REST rows"), buildHBaseRowsCommand(effectiveTable(scanTableInput_), scanStartRowInput_ ? scanStartRowInput_->text() : QString{}), trText(QStringLiteral("已生成 RowKey 扫描 REST 命令预览"))); }
    catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void HBaseToolsDialog::previewGetShell() {
    try {
        const HBaseCrudInput in = currentCrudInput();
        previewText(QStringLiteral("HBase Shell get"), buildHBaseGetShell(in.table, in.rowKey, in.columnFamily, in.qualifier, crudGetVersionsSpin_ ? crudGetVersionsSpin_->value() : 1), trText(QStringLiteral("已生成 get 命令预览")));
    } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void HBaseToolsDialog::previewPutShell() {
    try { previewText(QStringLiteral("HBase Shell put"), buildHBasePutShell(currentCrudInput()), trText(QStringLiteral("已生成 put 命令预览"))); }
    catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void HBaseToolsDialog::previewDeleteShell() {
    try { previewText(QStringLiteral("HBase Shell delete"), buildHBaseDeleteShell(currentCrudInput(), crudDeleteAllCheck_ && crudDeleteAllCheck_->isChecked()), trText(QStringLiteral("已生成 delete 命令预览"))); }
    catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void HBaseToolsDialog::previewIncrementShell() {
    try { previewText(QStringLiteral("HBase Shell incr"), buildHBaseIncrementShell(currentCrudInput()), trText(QStringLiteral("已生成 incr 命令预览"))); }
    catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void HBaseToolsDialog::previewAppendShell() {
    try { previewText(QStringLiteral("HBase Shell append"), buildHBaseAppendShell(currentCrudInput()), trText(QStringLiteral("已生成 append 命令预览"))); }
    catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void HBaseToolsDialog::previewClusterStatusShell(bool detailed) {
    previewText(QStringLiteral("HBase Shell status"), buildHBaseClusterStatusShell(detailed), trText(QStringLiteral("已生成集群状态命令预览")));
}
void HBaseToolsDialog::previewMetaRegionScanShell() {
    try { previewText(QStringLiteral("HBase Shell hbase:meta scan"), buildHBaseMetaRegionScanShell(opsTableInput_ ? opsTableInput_->text().trimmed() : QString{}), trText(QStringLiteral("已生成 Region 分布扫描脚本预览"))); }
    catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void HBaseToolsDialog::previewTableToggleShell(bool enable) {
    try { previewText(enable ? QStringLiteral("HBase Shell enable") : QStringLiteral("HBase Shell disable"), buildHBaseTableToggleShell(effectiveTable(opsTableInput_), enable), trText(QStringLiteral("已生成表启停脚本预览"))); }
    catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void HBaseToolsDialog::previewFlushShell() {
    try { previewText(QStringLiteral("HBase Shell flush"), buildHBaseFlushShell(effectiveTable(opsTableInput_)), trText(QStringLiteral("已生成 flush 脚本预览"))); }
    catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void HBaseToolsDialog::previewCompactionShell(bool major) {
    try { previewText(major ? QStringLiteral("HBase Shell major_compact") : QStringLiteral("HBase Shell compact"), buildHBaseCompactionShell(effectiveTable(opsTableInput_), major), trText(QStringLiteral("已生成压缩脚本预览"))); }
    catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void HBaseToolsDialog::previewSplitShell() {
    try { previewText(QStringLiteral("HBase Shell split"), buildHBaseSplitShell(effectiveTable(opsTableInput_), opsSplitPointInput_ ? opsSplitPointInput_->text() : QString{}), trText(QStringLiteral("已生成 split 脚本预览"))); }
    catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void HBaseToolsDialog::previewMergeRegionShell() {
    try { previewText(QStringLiteral("HBase Shell merge_region"), buildHBaseMergeRegionShell(opsMergeRegionAInput_ ? opsMergeRegionAInput_->text() : QString{}, opsMergeRegionBInput_ ? opsMergeRegionBInput_->text() : QString{}, opsMergeForceCheck_ && opsMergeForceCheck_->isChecked()), trText(QStringLiteral("已生成 merge_region 脚本预览"))); }
    catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void HBaseToolsDialog::previewSnapshotShell() {
    try { previewText(QStringLiteral("HBase Shell snapshot"), buildHBaseSnapshotShell(effectiveTable(opsTableInput_), opsSnapshotInput_ ? opsSnapshotInput_->text() : QString{}), trText(QStringLiteral("已生成 snapshot 脚本预览"))); }
    catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void HBaseToolsDialog::previewCloneSnapshotShell() {
    try { previewText(QStringLiteral("HBase Shell clone_snapshot"), buildHBaseCloneSnapshotShell(opsSnapshotInput_ ? opsSnapshotInput_->text() : QString{}, opsCloneTargetInput_ ? opsCloneTargetInput_->text() : QString{}), trText(QStringLiteral("已生成 clone_snapshot 脚本预览"))); }
    catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void HBaseToolsDialog::previewRestoreSnapshotShell() {
    try { previewText(QStringLiteral("HBase Shell restore_snapshot"), buildHBaseRestoreSnapshotShell(opsSnapshotInput_ ? opsSnapshotInput_->text() : QString{}), trText(QStringLiteral("已生成 restore_snapshot 脚本预览"))); }
    catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void HBaseToolsDialog::previewDeleteSnapshotShell() {
    try { previewText(QStringLiteral("HBase Shell delete_snapshot"), buildHBaseDeleteSnapshotShell(opsSnapshotInput_ ? opsSnapshotInput_->text() : QString{}), trText(QStringLiteral("已生成 delete_snapshot 脚本预览"))); }
    catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void HBaseToolsDialog::previewListSnapshotsShell() {
    previewText(QStringLiteral("HBase Shell list_snapshots"), buildHBaseListSnapshotsShell(), trText(QStringLiteral("已生成 list_snapshots 脚本预览")));
}
void HBaseToolsDialog::previewBalancerShell() {
    previewText(QStringLiteral("HBase Shell balancer"), buildHBaseBalancerShell(opsBalancerRunCheck_ && opsBalancerRunCheck_->isChecked(), true, opsBalancerSwitchCheck_ && opsBalancerSwitchCheck_->isChecked()), trText(QStringLiteral("已生成均衡器脚本预览")));
}

void HBaseToolsDialog::analyzeManualRegionSkew() {
    const QString text = regionSamplesInput_ ? regionSamplesInput_->toPlainText() : QString{};
    const QStringList lines = text.split(QLatin1Char('\n'));
    QVector<HBaseRegionMetric> metrics;
    for (int i = 0; i < int(lines.size()); ++i) {
        const QString line = lines.at(i).trimmed();
        if (line.isEmpty())
            continue;
        const QStringList cols = line.split(QLatin1Char(','));
        HBaseRegionMetric m;
        m.serverName = cols.at(0).trimmed();
        m.regionName = (cols.size() >= 2) ? cols.at(1).trimmed() : QStringLiteral("region_%1").arg(i);
        m.requestCount = (cols.size() >= 3) ? cols.at(2).trimmed().toLongLong() : 0;
        m.storefileSizeMb = (cols.size() >= 4) ? cols.at(3).trimmed().toLongLong() : 0;
        metrics.append(m);
    }
    const HBaseRegionSkewReport report = analyzeHBaseRegionSkew(metrics);
    if (skewSummaryLabel_)
        skewSummaryLabel_->setText(report.summary);
    populateSkewTable(report);
    appendConsole(QStringLiteral("// Region skew analysis\n%1").arg(report.summary));
    setStatusMessage(report.summary, report.isHotSpot ? QStringLiteral("warning") : QString{});
}

void HBaseToolsDialog::exportLoadedRowsJson() {
    const QString json = exportHBaseCellsJson(loadedRows_, currentValueEncoding());
    previewText(QStringLiteral("Export JSON"), json,
                trText(QStringLiteral("已将扫描结果导出为 JSON 到预览区")));
}

void HBaseToolsDialog::exportLoadedRowsCsv() {
    const QString csv = exportHBaseCellsCsv(loadedRows_, currentValueEncoding());
    previewText(QStringLiteral("Export CSV"), csv,
                trText(QStringLiteral("已将扫描结果导出为 CSV 到预览区")));
}

void HBaseToolsDialog::onLoadTables() {
    runFetchCommand(trText(QStringLiteral("正在读取 HBase 表目录")),
                    QStringLiteral("tables"), buildHBaseTablesCommand(), 100,
                    [this](const QueryResult &res) {
        const QStringList tables = parseHBaseTablesResult(res);
        tablesSelect_->clear();
        for (int i = 0; i < int(tables.size()); ++i)
            tablesSelect_->addItem(tables.at(i), tables.at(i));
        setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
        setStatusMessage(trText(QStringLiteral("已加载 %1 张表")).arg(int(tables.size())));
    });
}

void HBaseToolsDialog::onLoadSchema() {
    try {
        const QString cmd = buildHBaseSchemaCommand(effectiveTable(schemaTableInput_));
        runFetchCommand(trText(QStringLiteral("正在读取表结构")), QStringLiteral("schema"), cmd, 10,
                        [this](const QueryResult &res) {
            const HBaseTableSchema schema = parseHBaseTableSchema(res);
            cfDrafts_ = schema.columnFamilies;
            populateSchemaTable(cfDrafts_);
            if (schemaSummaryLabel_) {
                schemaSummaryLabel_->setText(
                    trText(QStringLiteral("表：%1  ·  列族数量：%2"))
                        .arg(schema.name.isEmpty() ? QStringLiteral("-") : schema.name)
                        .arg(int(schema.columnFamilies.size())));
            }
            setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
            setStatusMessage(trText(QStringLiteral("已加载表 %1 的列族定义")).arg(schema.name));
        });
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void HBaseToolsDialog::onAddOrUpdateCfDraft() {
    try {
        HBaseColumnFamilySpec draft = currentCfDraft();
        draft.name = validateHBaseColumnFamily(draft.name);
        bool replaced = false;
        for (int i = 0; i < int(cfDrafts_.size()); ++i) {
            if (cfDrafts_.at(i).name == draft.name) {
                cfDrafts_[i] = draft;
                replaced = true;
                break;
            }
        }
        if (!replaced)
            cfDrafts_.append(draft);
        populateSchemaTable(cfDrafts_);
        setStatusMessage(trText(QStringLiteral("已更新列族草稿：%1")).arg(draft.name));
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void HBaseToolsDialog::onRemoveSelectedCfDraft() {
    if (!schemaTable_)
        return;
    const int row = schemaTable_->currentRow();
    if (row < 0 || row >= int(cfDrafts_.size()))
        return;
    const QString name = cfDrafts_.at(row).name;
    cfDrafts_.removeAt(row);
    populateSchemaTable(cfDrafts_);
    setStatusMessage(trText(QStringLiteral("已从草稿移除列族：%1")).arg(name));
}

void HBaseToolsDialog::onLoadRows() {
    try {
        const QString startRow = scanStartRowInput_ ? scanStartRowInput_->text() : QString{};
        const int maxRows = scanMaxRowsSpin_ ? scanMaxRowsSpin_->value() : 50;
        const QString cmd = buildHBaseRowsCommand(effectiveTable(scanTableInput_), startRow);
        runFetchCommand(trText(QStringLiteral("正在扫描 RowKey")), QStringLiteral("rows"), cmd, maxRows,
                        [this](const QueryResult &res) {
            loadedRows_ = parseHBaseRowsResult(res);
            populateRowsTable();
            setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
            setStatusMessage(trText(QStringLiteral("已扫描 %1 行")).arg(int(loadedRows_.size())));
        });
    } catch (const std::exception &e) {
        setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void HBaseToolsDialog::populateSchemaTable(const QVector<HBaseColumnFamilySpec> &families) {
    if (!schemaTable_)
        return;
    schemaTable_->setRowCount(int(families.size()));
    const QVector<Qt::Alignment> aligns{
        Qt::AlignLeft | Qt::AlignVCenter, Qt::AlignRight | Qt::AlignVCenter,
        Qt::AlignRight | Qt::AlignVCenter, Qt::AlignRight | Qt::AlignVCenter,
        Qt::AlignCenter, Qt::AlignCenter, Qt::AlignRight | Qt::AlignVCenter,
        Qt::AlignCenter, Qt::AlignCenter
    };
    for (int r = 0; r < int(families.size()); ++r) {
        const auto &cf = families.at(r);
        const QString ttlText = (cf.ttlSeconds < 0) ? QStringLiteral("FOREVER") : QString::number(cf.ttlSeconds);
        setRowValues(schemaTable_, r, QStringList{
            cf.name, QString::number(cf.versions), QString::number(cf.minVersions),
            ttlText, cf.compression, cf.bloomFilter, QString::number(cf.blockSizeBytes),
            yn(cf.inMemory), cf.dataBlockEncoding
        }, aligns);
    }
}

void HBaseToolsDialog::populateRowsTable() {
    if (!scanTable_)
        return;
    const HBaseValueEncoding enc = currentValueEncoding();
    int totalCells = 0;
    for (int r = 0; r < int(loadedRows_.size()); ++r)
        totalCells += int(loadedRows_.at(r).allCells.size());
    scanTable_->setRowCount(totalCells);

    const QVector<Qt::Alignment> aligns{
        Qt::AlignLeft | Qt::AlignVCenter, Qt::AlignLeft | Qt::AlignVCenter,
        Qt::AlignCenter, Qt::AlignRight | Qt::AlignVCenter,
        Qt::AlignLeft | Qt::AlignVCenter, Qt::AlignLeft | Qt::AlignVCenter
    };
    int rowIdx = 0;
    for (int r = 0; r < int(loadedRows_.size()); ++r) {
        const auto &entry = loadedRows_.at(r);
        const QString keyText = (enc == HBaseValueEncoding::Hex) ? entry.keyHex : entry.keyUtf8;
        for (int t = 0; t < int(entry.timelines.size()); ++t) {
            const auto &tl = entry.timelines.at(t);
            for (int v = 0; v < int(tl.versions.size()); ++v) {
                const auto &cell = tl.versions.at(v);
                const QString valText = (enc == HBaseValueEncoding::Hex) ? cell.valueHex : cell.valueUtf8;
                setRowValues(scanTable_, rowIdx, QStringList{
                    keyText, cell.column, QStringLiteral("v%1").arg(v + 1),
                    QString::number(cell.timestampMs), cell.timestampFormatted, valText
                }, aligns);
                ++rowIdx;
            }
        }
    }
    if (scanSummaryLabel_) {
        scanSummaryLabel_->setText(
            trText(QStringLiteral("已加载 %1 行 / %2 个单元格版本（当前显示：%3）"))
                .arg(int(loadedRows_.size()))
                .arg(totalCells)
                .arg(enc == HBaseValueEncoding::Hex ? QStringLiteral("Hex") : QStringLiteral("UTF-8")));
    }
}

void HBaseToolsDialog::populateSkewTable(const HBaseRegionSkewReport &report) {
    if (!skewTable_)
        return;
    skewTable_->setRowCount(int(report.regionsPerServer.size()));
    const QVector<Qt::Alignment> aligns{
        Qt::AlignLeft | Qt::AlignVCenter, Qt::AlignRight | Qt::AlignVCenter, Qt::AlignRight | Qt::AlignVCenter
    };
    for (int r = 0; r < int(report.regionsPerServer.size()); ++r) {
        const auto &pair = report.regionsPerServer.at(r);
        const double pct = report.totalRegions > 0
            ? (double(pair.second) * 100.0 / double(report.totalRegions)) : 0.0;
        setRowValues(skewTable_, r, QStringList{
            pair.first, QString::number(pair.second),
            QStringLiteral("%1%").arg(QString::number(pct, 'f', 1))
        }, aligns);
    }
}

} // namespace quesail::ui
