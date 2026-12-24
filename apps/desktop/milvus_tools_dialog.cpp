// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "milvus_tools_dialog.hpp"

#include "quesail/i18n.hpp"
#include "select.hpp"
#include "theme_style.hpp"

#include <QAbstractItemView>
#include <QApplication>
#include <QClipboard>
#include <QFontDatabase>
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

QVBoxLayout *makeCardLayout(QFrame *card, const QString &title = {}) {
    auto *layout = new QVBoxLayout(card);
    layout->setContentsMargins(16, 14, 16, 14);
    layout->setSpacing(10);
    if (!title.isEmpty()) {
        auto *lbl = new QLabel(title, card);
        applyRelativeFont(lbl, 1, true);
        layout->addWidget(lbl);
    }
    return layout;
}

TextInput *makeField(const QString &ph, QWidget *parent, const QString &text = {}, const QString &objName = {}) {
    auto *edit = new TextInput(parent);
    if (!objName.isEmpty()) edit->setObjectName(objName);
    if (!ph.isEmpty()) edit->setPlaceholderText(ph);
    if (!text.isEmpty()) edit->setText(text);
    return edit;
}

NumberInput *makeSpin(int minVal, int maxVal, int val, QWidget *parent, const QString &objName = {}) {
    auto *spin = new NumberInput(parent);
    if (!objName.isEmpty()) spin->setObjectName(objName);
    spin->setRange(minVal, maxVal);
    spin->setValue(val);
    return spin;
}

void setRowValues(QTableWidget *table, int row, const QStringList &values) {
    for (int c = 0; c < int(values.size()); ++c) table->setItem(row, c, new QTableWidgetItem(values.at(c)));
}

QString connectionSubtitle(const ConnectionProfile &profile) {
    const QString host = profile.host.trimmed().isEmpty() ? QStringLiteral("127.0.0.1") : profile.host.trimmed();
    const QString db = profile.database.trimmed().isEmpty() ? QStringLiteral("default") : profile.database.trimmed();
    const QString name = profile.name.trimmed().isEmpty() ? host : profile.name.trimmed();
    return QStringLiteral("%1  ·  %2:%3  ·  %4").arg(name, host).arg(profile.port).arg(db);
}

QString formatExecSummary(const QueryResult &res) {
    if (res.cancelled) return trText(QStringLiteral("操作已取消"));
    if (!res.error.isEmpty()) return trText(QStringLiteral("执行失败：%1")).arg(res.error);
    return trText(QStringLiteral("执行成功（返回行数：%1，耗时：%2 ms）")).arg(int(res.rows.size())).arg(res.elapsedMs);
}

PushButton *addBtn(QVector<PushButton *> &reg, const QString &text, QWidget *parent,
                   std::function<void()> slot, bool primary = false, bool trackBusy = false, const QString &obj = {}) {
    auto *btn = new PushButton(text, parent);
    if (!obj.isEmpty()) btn->setObjectName(obj);
    if (primary) btn->setProperty("primary", true);
    if (trackBusy) reg.append(btn);
    QObject::connect(btn, &PushButton::clicked, parent, std::move(slot));
    return btn;
}

} // namespace

MilvusToolsDialog::MilvusToolsDialog(const ConnectionProfile &profile, int initialTab,
                                     const QString &initialCollection, QWidget *parent)
    : Dialog(parent), profile_(profile), engine_(milvusDbaEngineForKind(profile.driver)) {
    setAttribute(Qt::WA_DeleteOnClose, true);
    setObjectName(QStringLiteral("milvusDbaDialog"));
    setWindowTitle(engine_ == VectorDbaEngine::Qdrant
                       ? trText(QStringLiteral("向量数据库 DBA 工具箱（Qdrant）"))
                       : trText(QStringLiteral("Milvus 向量库工具箱")));
    resize(1040, 720);
    setMinimumSize(880, 600);
    buildUi(initialTab, initialCollection);
    applyTheme(this);
    bindThemeRefresh(this, [this] { refreshThemeStyles(); });
    refreshThemeStyles();
    setStatusMessage(trText(QStringLiteral("就绪")));
}

MilvusToolsDialog::~MilvusToolsDialog() {
    if (activeCancel_) activeCancel_->store(true);
}

void MilvusToolsDialog::buildUi(int initialTab, const QString &initialCollection) {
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
    sidebar_->setObjectName(QStringLiteral("milvusDbaSidebar"));
    sidebar_->setFixedWidth(182);
    sidebar_->addItems(QStringList{trText(QStringLiteral("集合与结构")), trText(QStringLiteral("向量检索与数据")),
                                   trText(QStringLiteral("索引与分区")), trText(QStringLiteral("运维与脚本"))});
    topLayout->addWidget(sidebar_);

    pages_ = new QStackedWidget(topPane);
    pages_->setObjectName(QStringLiteral("milvusDbaPages"));
    pages_->addWidget(buildCollectionPage(initialCollection));
    pages_->addWidget(buildSearchAndDataPage(initialCollection));
    pages_->addWidget(buildIndexAndPartitionPage());
    pages_->addWidget(buildOpsAndScriptsPage());
    topLayout->addWidget(pages_, 1);
    connect(sidebar_, &CategoryList::currentRowChanged, pages_, &QStackedWidget::setCurrentIndex);

    const int safeTab = std::max(0, std::min(initialTab, pages_->count() - 1));
    sidebar_->setCurrentRow(safeTab);
    pages_->setCurrentIndex(safeTab);

    splitter->addWidget(topPane);
    splitter->addWidget(buildConsoleCard());
    splitter->setStretchFactor(0, 4);
    splitter->setStretchFactor(1, 1);
    splitter->setSizes(QList<int>{510, 150});
    root->addWidget(splitter, 1);
    root->addWidget(buildFooterBar());
}

QFrame *MilvusToolsDialog::makeCard(QWidget *parent) {
    auto *card = new QFrame(parent);
    styleCardPanel(card);
    cards_.append(card);
    return card;
}

QWidget *MilvusToolsDialog::wrapInScrollPage(QWidget *content) {
    auto *scroll = new QScrollArea(pages_);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    scroll->setWidget(content);
    return scroll;
}

QTableWidget *MilvusToolsDialog::makeStyledTable(const QStringList &headers, const QVector<int> &widths,
                                                 const QString &objectName, QWidget *parent) {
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
        if (widths.at(i) > 0) table->setColumnWidth(i, widths.at(i));
    }
    return table;
}

QWidget *MilvusToolsDialog::buildHeaderCard() {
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
    auto *title = new QLabel(windowTitle(), card);
    applyRelativeFont(title, 3, true);
    textCol->addWidget(title);
    auto *subtitle = new QLabel(connectionSubtitle(profile_), card);
    subtitle->setProperty("i18nSkip", true);
    subtitle->setProperty("muted", true);
    textCol->addWidget(subtitle);
    layout->addLayout(textCol, 1);

    engineBadge_ = makeBadgeLabel(milvusDbaEngineLabel(engine_), QStringLiteral("info"), card);
    engineBadge_->setObjectName(QStringLiteral("milvusDbaEngineBadge"));
    engineBadge_->setProperty("i18nSkip", true);
    statusBadge_ = makeBadgeLabel(trText(QStringLiteral("就绪")), QStringLiteral("default"), card);
    statusBadge_->setObjectName(QStringLiteral("milvusDbaStatusBadge"));
    refreshStatusBtn_ = addBtn(busyButtons_, trText(QStringLiteral("刷新状态")), card,
                               [this] { onRefreshStatus(); }, false, true, QStringLiteral("milvusDbaRefreshStatusBtn"));
    layout->addWidget(engineBadge_);
    layout->addWidget(statusBadge_);
    layout->addWidget(refreshStatusBtn_);
    return card;
}

QWidget *MilvusToolsDialog::buildCollectionPage(const QString &initialCollection) {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(0, 0, 4, 0);
    pageLayout->setSpacing(12);

    auto *scopeCard = makeCard(container);
    auto *sLayout = makeCardLayout(scopeCard, trText(QStringLiteral("数据库与集合设计")));
    auto *grid = new QGridLayout();
    grid->setHorizontalSpacing(10);
    grid->setVerticalSpacing(8);

    const QString initDb = profile_.database.trimmed().isEmpty() ? QStringLiteral("default") : profile_.database.trimmed();
    dbNameInput_ = makeField(QStringLiteral("default"), scopeCard, initDb, QStringLiteral("milvusDbaDbInput"));
    newDbNameInput_ = makeField(trText(QStringLiteral("新建数据库名称")), scopeCard, {}, QStringLiteral("milvusDbaNewDbInput"));
    collectionInput_ = makeField(trText(QStringLiteral("集合名称")), scopeCard, initialCollection, QStringLiteral("milvusDbaCollectionInput"));
    dimensionSpin_ = makeSpin(1, 32768, 128, scopeCard, QStringLiteral("milvusDbaDimensionSpin"));
    idTypeSelect_ = new Select(scopeCard); idTypeSelect_->addItems(QStringList{QStringLiteral("Int64"), QStringLiteral("VarChar")});
    metricSelect_ = new Select(scopeCard); metricSelect_->addItems(supportedMilvusMetricTypes());
    autoIdCheck_ = new CheckBox(trText(QStringLiteral("自动生成主键")), scopeCard); autoIdCheck_->setChecked(true);
    primaryFieldInput_ = makeField(QStringLiteral("id"), scopeCard, QStringLiteral("id"));
    vectorFieldInput_ = makeField(QStringLiteral("vector"), scopeCard, QStringLiteral("vector"));
    collectionDescInput_ = makeField(trText(QStringLiteral("集合说明（可选）")), scopeCard);
    confirmInput_ = makeField(trText(QStringLiteral("危险操作 confirm（如 default/coll）")), scopeCard);

    grid->addWidget(new QLabel(trText(QStringLiteral("数据库")), scopeCard), 0, 0); grid->addWidget(dbNameInput_, 0, 1);
    grid->addWidget(new QLabel(trText(QStringLiteral("新建库")), scopeCard), 0, 2); grid->addWidget(newDbNameInput_, 0, 3);
    grid->addWidget(new QLabel(trText(QStringLiteral("集合名")), scopeCard), 1, 0); grid->addWidget(collectionInput_, 1, 1);
    grid->addWidget(new QLabel(trText(QStringLiteral("向量维度")), scopeCard), 1, 2); grid->addWidget(dimensionSpin_, 1, 3);
    grid->addWidget(new QLabel(trText(QStringLiteral("主键类型")), scopeCard), 2, 0); grid->addWidget(idTypeSelect_, 2, 1);
    grid->addWidget(new QLabel(trText(QStringLiteral("距离度量")), scopeCard), 2, 2); grid->addWidget(metricSelect_, 2, 3);
    grid->addWidget(new QLabel(trText(QStringLiteral("主键字段")), scopeCard), 3, 0); grid->addWidget(primaryFieldInput_, 3, 1);
    grid->addWidget(new QLabel(trText(QStringLiteral("向量字段")), scopeCard), 3, 2); grid->addWidget(vectorFieldInput_, 3, 3);
    grid->addWidget(new QLabel(trText(QStringLiteral("说明")), scopeCard), 4, 0); grid->addWidget(collectionDescInput_, 4, 1);
    grid->addWidget(autoIdCheck_, 4, 2, 1, 2);
    grid->addWidget(new QLabel(QStringLiteral("confirm"), scopeCard), 5, 0); grid->addWidget(confirmInput_, 5, 1, 1, 3);
    sLayout->addLayout(grid);

    auto *btnRow = new QHBoxLayout();
    btnRow->addWidget(addBtn(busyButtons_, trText(QStringLiteral("列出数据库")), scopeCard, [this] { onListDatabases(); }, false, true));
    btnRow->addWidget(addBtn(busyButtons_, trText(QStringLiteral("新建数据库")), scopeCard, [this] { onCreateDatabase(); }, false, true));
    btnRow->addWidget(addBtn(busyButtons_, trText(QStringLiteral("列出集合")), scopeCard, [this] { onListCollections(); }, false, true));
    btnRow->addWidget(addBtn(busyButtons_, trText(QStringLiteral("查看结构")), scopeCard, [this] { onDescribeCollection(); }, false, true));
    btnRow->addStretch(1);
    btnRow->addWidget(addBtn(busyButtons_, trText(QStringLiteral("预览建集合")), scopeCard, [this] { previewCreateCollectionCommand(); }));
    btnRow->addWidget(addBtn(busyButtons_, trText(QStringLiteral("创建集合")), scopeCard, [this] { onCreateCollection(); }, true, true));
    btnRow->addWidget(addBtn(busyButtons_, trText(QStringLiteral("删除集合")), scopeCard, [this] { onDropCollection(); }, false, true));
    sLayout->addLayout(btnRow);
    pageLayout->addWidget(scopeCard);

    auto *fieldCard = makeCard(container);
    auto *fLayout = makeCardLayout(fieldCard, trText(QStringLiteral("新增可空字段（nullable=true）")));
    auto *fRow = new QHBoxLayout();
    addFieldNameInput_ = makeField(trText(QStringLiteral("字段名称")), fieldCard);
    addFieldTypeSelect_ = new Select(fieldCard); addFieldTypeSelect_->addItems(supportedMilvusScalarFieldTypes());
    addFieldMaxLenSpin_ = makeSpin(1, 65535, 256, fieldCard);
    addFieldDescInput_ = makeField(trText(QStringLiteral("字段说明")), fieldCard);
    fRow->addWidget(addFieldNameInput_, 1); fRow->addWidget(addFieldTypeSelect_);
    fRow->addWidget(new QLabel(trText(QStringLiteral("长度")), fieldCard)); fRow->addWidget(addFieldMaxLenSpin_);
    fRow->addWidget(addFieldDescInput_, 1);
    fRow->addWidget(addBtn(busyButtons_, trText(QStringLiteral("预览新增字段")), fieldCard, [this] { previewAddFieldCommand(); }));
    fRow->addWidget(addBtn(busyButtons_, trText(QStringLiteral("新增字段")), fieldCard, [this] { onAddField(); }, false, true));
    fLayout->addLayout(fRow);
    pageLayout->addWidget(fieldCard);

    auto *listCard = makeCard(container);
    auto *lLayout = makeCardLayout(listCard, trText(QStringLiteral("集合列表与字段结构")));
    auto *tablesRow = new QHBoxLayout();
    collectionsTable_ = makeStyledTable(QStringList{trText(QStringLiteral("集合名称"))}, QVector<int>{240}, QStringLiteral("milvusDbaCollectionsTable"), listCard);
    fieldsTable_ = makeStyledTable(QStringList{trText(QStringLiteral("字段名")), trText(QStringLiteral("类型")), trText(QStringLiteral("主键"))}, QVector<int>{180, 140, 80}, QStringLiteral("milvusDbaFieldsTable"), listCard);
    connect(collectionsTable_, &QTableWidget::cellClicked, this, [this](int row, int) {
        if (auto *item = collectionsTable_->item(row, 0)) collectionInput_->setText(item->text());
    });
    tablesRow->addWidget(collectionsTable_, 1); tablesRow->addWidget(fieldsTable_, 2);
    lLayout->addLayout(tablesRow);
    pageLayout->addWidget(listCard);
    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *MilvusToolsDialog::buildSearchAndDataPage(const QString &) {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(0, 0, 4, 0);
    pageLayout->setSpacing(12);

    auto *searchCard = makeCard(container);
    auto *sLayout = makeCardLayout(searchCard, trText(QStringLiteral("Top-K 向量相似度检索")));
    auto *grid = new QGridLayout();
    grid->setHorizontalSpacing(10); grid->setVerticalSpacing(8);
    searchVectorInput_ = makeField(trText(QStringLiteral("例如 [0.1, 0.2, 0.3] 或空格/逗号分隔浮点数")), searchCard);
    searchAnnsFieldInput_ = makeField(trText(QStringLiteral("向量字段（可选）")), searchCard);
    searchFilterInput_ = makeField(trText(QStringLiteral("过滤表达式，例如 status == \"active\"")), searchCard);
    searchOutputFieldsInput_ = makeField(trText(QStringLiteral("输出字段，逗号分隔")), searchCard, QStringLiteral("*"));
    searchPartitionsInput_ = makeField(trText(QStringLiteral("分区名，逗号分隔（可选）")), searchCard);
    searchLimitSpin_ = makeSpin(1, 16384, 10, searchCard);
    searchOffsetSpin_ = makeSpin(0, 16383, 0, searchCard);
    consistencySelect_ = new Select(searchCard);
    consistencySelect_->addItems(QStringList{QString{}, QStringLiteral("Strong"), QStringLiteral("Bounded"), QStringLiteral("Session"), QStringLiteral("Eventually")});
    searchParamsInput_ = makeField(QStringLiteral("{\"ef\": 64}"), searchCard);

    grid->addWidget(new QLabel(trText(QStringLiteral("查询向量")), searchCard), 0, 0); grid->addWidget(searchVectorInput_, 0, 1, 1, 3);
    grid->addWidget(new QLabel(trText(QStringLiteral("向量字段")), searchCard), 1, 0); grid->addWidget(searchAnnsFieldInput_, 1, 1);
    grid->addWidget(new QLabel(trText(QStringLiteral("过滤条件")), searchCard), 1, 2); grid->addWidget(searchFilterInput_, 1, 3);
    grid->addWidget(new QLabel(trText(QStringLiteral("输出字段")), searchCard), 2, 0); grid->addWidget(searchOutputFieldsInput_, 2, 1);
    grid->addWidget(new QLabel(trText(QStringLiteral("目标分区")), searchCard), 2, 2); grid->addWidget(searchPartitionsInput_, 2, 3);
    grid->addWidget(new QLabel(QStringLiteral("Top-K"), searchCard), 3, 0); grid->addWidget(searchLimitSpin_, 3, 1);
    grid->addWidget(new QLabel(QStringLiteral("Offset"), searchCard), 3, 2); grid->addWidget(searchOffsetSpin_, 3, 3);
    grid->addWidget(new QLabel(trText(QStringLiteral("一致性")), searchCard), 4, 0); grid->addWidget(consistencySelect_, 4, 1);
    grid->addWidget(new QLabel(QStringLiteral("searchParams"), searchCard), 4, 2); grid->addWidget(searchParamsInput_, 4, 3);
    sLayout->addLayout(grid);

    auto *sBtns = new QHBoxLayout();
    sBtns->addStretch(1);
    sBtns->addWidget(addBtn(busyButtons_, trText(QStringLiteral("预览查询")), searchCard, [this] { previewQueryCommand(); }));
    sBtns->addWidget(addBtn(busyButtons_, trText(QStringLiteral("执行查询")), searchCard, [this] { onRunQuery(); }, false, true));
    sBtns->addWidget(addBtn(busyButtons_, trText(QStringLiteral("预览检索")), searchCard, [this] { previewSearchCommand(); }));
    sBtns->addWidget(addBtn(busyButtons_, trText(QStringLiteral("执行检索")), searchCard, [this] { onRunSearch(); }, true, true));
    sLayout->addLayout(sBtns);
    searchHitsTable_ = makeStyledTable(QStringList{QStringLiteral("ID"), trText(QStringLiteral("距离 / 分数")), trText(QStringLiteral("字段详情"))},
                                       QVector<int>{140, 120, 420}, QStringLiteral("milvusDbaSearchHitsTable"), searchCard);
    searchHitsTable_->setMinimumHeight(140);
    sLayout->addWidget(searchHitsTable_);
    pageLayout->addWidget(searchCard);

    auto *crudCard = makeCard(container);
    auto *cLayout = makeCardLayout(crudCard, trText(QStringLiteral("实体读写与 JSONL 批量数据")));
    auto *idRow = new QHBoxLayout();
    getIdsInput_ = makeField(trText(QStringLiteral("主键 ID 列表，逗号分隔")), crudCard);
    deleteFilterInput_ = makeField(trText(QStringLiteral("删除条件 filter（必填）")), crudCard);
    idRow->addWidget(getIdsInput_, 1);
    idRow->addWidget(addBtn(busyButtons_, trText(QStringLiteral("按 ID 读取")), crudCard, [this] { onRunGet(); }, false, true));
    idRow->addWidget(deleteFilterInput_, 1);
    idRow->addWidget(addBtn(busyButtons_, trText(QStringLiteral("预览删除")), crudCard, [this] { previewDeleteCommand(); }));
    idRow->addWidget(addBtn(busyButtons_, trText(QStringLiteral("删除实体")), crudCard, [this] { onRunDelete(); }, false, true));
    cLayout->addLayout(idRow);

    jsonlInput_ = new MultiLineInput(crudCard);
    jsonlInput_->setObjectName(QStringLiteral("milvusDbaJsonlInput"));
    jsonlInput_->setPlaceholderText(trText(QStringLiteral("每行一个 JSON 实体对象，用于 insert / upsert 导入")));
    jsonlInput_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    jsonlInput_->setMinimumHeight(96);
    cLayout->addWidget(jsonlInput_);

    auto *wBtns = new QHBoxLayout();
    partialUpdateCheck_ = new CheckBox(trText(QStringLiteral("部分更新（partialUpdate）")), crudCard);
    wBtns->addWidget(partialUpdateCheck_); wBtns->addStretch(1);
    wBtns->addWidget(addBtn(busyButtons_, trText(QStringLiteral("预览 Upsert")), crudCard, [this] { previewUpsertCommand(); }));
    wBtns->addWidget(addBtn(busyButtons_, trText(QStringLiteral("插入")), crudCard, [this] { onRunInsert(); }, false, true));
    wBtns->addWidget(addBtn(busyButtons_, trText(QStringLiteral("Upsert")), crudCard, [this] { onRunUpsert(); }, false, true));
    cLayout->addLayout(wBtns);
    pageLayout->addWidget(crudCard);
    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *MilvusToolsDialog::buildIndexAndPartitionPage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(0, 0, 4, 0);
    pageLayout->setSpacing(12);

    auto *idxCard = makeCard(container);
    auto *iLayout = makeCardLayout(idxCard, trText(QStringLiteral("索引管理")));
    auto *iGrid = new QGridLayout();
    indexFieldInput_ = makeField(QStringLiteral("vector"), idxCard, QStringLiteral("vector"));
    indexNameInput_ = makeField(QStringLiteral("idx_vector_hnsw"), idxCard);
    indexTypeSelect_ = new Select(idxCard); indexTypeSelect_->addItems(supportedMilvusIndexTypes());
    indexMetricSelect_ = new Select(idxCard); indexMetricSelect_->addItems(supportedMilvusMetricTypes());
    indexParamsInput_ = makeField(defaultMilvusIndexParamsJson(QStringLiteral("HNSW")), idxCard, defaultMilvusIndexParamsJson(QStringLiteral("HNSW")));
    connect(indexTypeSelect_, &QComboBox::currentTextChanged, this, [this](const QString &type) {
        if (indexParamsInput_) indexParamsInput_->setText(defaultMilvusIndexParamsJson(type));
    });
    iGrid->addWidget(new QLabel(trText(QStringLiteral("字段名")), idxCard), 0, 0); iGrid->addWidget(indexFieldInput_, 0, 1);
    iGrid->addWidget(new QLabel(trText(QStringLiteral("索引名")), idxCard), 0, 2); iGrid->addWidget(indexNameInput_, 0, 3);
    iGrid->addWidget(new QLabel(trText(QStringLiteral("索引类型")), idxCard), 1, 0); iGrid->addWidget(indexTypeSelect_, 1, 1);
    iGrid->addWidget(new QLabel(trText(QStringLiteral("距离度量")), idxCard), 1, 2); iGrid->addWidget(indexMetricSelect_, 1, 3);
    iGrid->addWidget(new QLabel(QStringLiteral("params"), idxCard), 2, 0); iGrid->addWidget(indexParamsInput_, 2, 1, 1, 3);
    iLayout->addLayout(iGrid);

    auto *iBtns = new QHBoxLayout();
    iBtns->addWidget(addBtn(busyButtons_, trText(QStringLiteral("列出索引")), idxCard, [this] { onListIndexes(); }, false, true));
    iBtns->addStretch(1);
    iBtns->addWidget(addBtn(busyButtons_, trText(QStringLiteral("预览创建索引")), idxCard, [this] { previewCreateIndexCommand(); }));
    iBtns->addWidget(addBtn(busyButtons_, trText(QStringLiteral("创建索引")), idxCard, [this] { onCreateIndex(); }, true, true));
    iBtns->addWidget(addBtn(busyButtons_, trText(QStringLiteral("删除索引")), idxCard, [this] { onDropIndex(); }, false, true));
    iLayout->addLayout(iBtns);
    indexesTable_ = makeStyledTable(QStringList{trText(QStringLiteral("索引名")), trText(QStringLiteral("字段名")), trText(QStringLiteral("类型")), trText(QStringLiteral("度量"))},
                                    QVector<int>{180, 140, 120, 100}, QStringLiteral("milvusDbaIndexesTable"), idxCard);
    indexesTable_->setMinimumHeight(110);
    iLayout->addWidget(indexesTable_);
    pageLayout->addWidget(idxCard);

    auto *loadCard = makeCard(container);
    auto *lLayout = makeCardLayout(loadCard, trText(QStringLiteral("内存加载与集合统计")));
    statsSummaryLabel_ = new QLabel(trText(QStringLiteral("尚未读取集合统计")), loadCard); statsSummaryLabel_->setProperty("muted", true);
    loadStateSummaryLabel_ = new QLabel(trText(QStringLiteral("尚未检查加载状态")), loadCard); loadStateSummaryLabel_->setProperty("muted", true);
    lLayout->addWidget(statsSummaryLabel_); lLayout->addWidget(loadStateSummaryLabel_);
    auto *lBtns = new QHBoxLayout();
    lBtns->addWidget(addBtn(busyButtons_, trText(QStringLiteral("读取统计")), loadCard, [this] { onLoadStats(); }, false, true));
    lBtns->addWidget(addBtn(busyButtons_, trText(QStringLiteral("预览状态")), loadCard, [this] { previewLoadStateCommand(); }));
    lBtns->addWidget(addBtn(busyButtons_, trText(QStringLiteral("检查加载状态")), loadCard, [this] { onCheckLoadState(); }, false, true));
    lBtns->addStretch(1);
    lBtns->addWidget(addBtn(busyButtons_, trText(QStringLiteral("加载到内存")), loadCard, [this] { onLoadCollection(); }, true, true));
    lBtns->addWidget(addBtn(busyButtons_, trText(QStringLiteral("释放内存")), loadCard, [this] { onReleaseCollection(); }, false, true));
    lLayout->addLayout(lBtns);
    pageLayout->addWidget(loadCard);

    auto *partCard = makeCard(container);
    auto *pLayout = makeCardLayout(partCard, trText(QStringLiteral("分区管理")));
    auto *pRow = new QHBoxLayout();
    partitionNameInput_ = makeField(trText(QStringLiteral("分区名称")), partCard);
    pRow->addWidget(partitionNameInput_, 1);
    pRow->addWidget(addBtn(busyButtons_, trText(QStringLiteral("列出分区")), partCard, [this] { onListPartitions(); }, false, true));
    pRow->addWidget(addBtn(busyButtons_, trText(QStringLiteral("创建分区")), partCard, [this] { onCreatePartition(); }, false, true));
    pRow->addWidget(addBtn(busyButtons_, trText(QStringLiteral("删除分区")), partCard, [this] { onDropPartition(); }, false, true));
    pLayout->addLayout(pRow);
    partitionsTable_ = makeStyledTable(QStringList{trText(QStringLiteral("分区名称"))}, QVector<int>{280}, QStringLiteral("milvusDbaPartitionsTable"), partCard);
    partitionsTable_->setMinimumHeight(96);
    pLayout->addWidget(partitionsTable_);
    pageLayout->addWidget(partCard);
    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *MilvusToolsDialog::buildOpsAndScriptsPage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(0, 0, 4, 0);
    pageLayout->setSpacing(12);

    auto *maintCard = makeCard(container);
    auto *mLayout = makeCardLayout(maintCard, trText(QStringLiteral("PyMilvus 与 REST 运维脚本")));
    auto *mRow = new QHBoxLayout();
    aliasNameInput_ = makeField(trText(QStringLiteral("别名，例如 prod_vectors")), maintCard);
    aliasTargetInput_ = makeField(trText(QStringLiteral("目标集合名称")), maintCard);
    compactWaitCheck_ = new CheckBox(trText(QStringLiteral("等待 Compaction 状态查询")), maintCard); compactWaitCheck_->setChecked(true);
    mRow->addWidget(new QLabel(trText(QStringLiteral("别名")), maintCard)); mRow->addWidget(aliasNameInput_, 1);
    mRow->addWidget(new QLabel(trText(QStringLiteral("目标集合")), maintCard)); mRow->addWidget(aliasTargetInput_, 1);
    mRow->addWidget(compactWaitCheck_);
    mLayout->addLayout(mRow);
    auto *mBtns = new QHBoxLayout();
    mBtns->addStretch(1);
    mBtns->addWidget(addBtn(busyButtons_, trText(QStringLiteral("生成 Flush 脚本")), maintCard, [this] { previewFlushScript(); }));
    mBtns->addWidget(addBtn(busyButtons_, trText(QStringLiteral("生成 Compaction 脚本")), maintCard, [this] { previewCompactionScript(); }));
    mBtns->addWidget(addBtn(busyButtons_, trText(QStringLiteral("生成别名切换脚本")), maintCard, [this] { previewAliasSwitchScript(); }));
    mLayout->addLayout(mBtns);
    pageLayout->addWidget(maintCard);

    auto *rbacCard = makeCard(container);
    auto *rLayout = makeCardLayout(rbacCard, trText(QStringLiteral("RBAC 权限与角色")));
    auto *rRow = new QHBoxLayout();
    rbacUserInput_ = makeField(trText(QStringLiteral("用户名")), rbacCard);
    rbacRoleInput_ = makeField(trText(QStringLiteral("角色名")), rbacCard);
    rbacPrivilegeInput_ = makeField(trText(QStringLiteral("权限名（如 Search / Query）")), rbacCard);
    rbacRevokeCheck_ = new CheckBox(trText(QStringLiteral("生成回收脚本")), rbacCard);
    rRow->addWidget(rbacUserInput_, 1); rRow->addWidget(rbacRoleInput_, 1);
    rRow->addWidget(rbacPrivilegeInput_, 1); rRow->addWidget(rbacRevokeCheck_);
    rLayout->addLayout(rRow);
    auto *rBtns = new QHBoxLayout();
    rBtns->addWidget(addBtn(busyButtons_, trText(QStringLiteral("列出用户")), rbacCard, [this] { onListUsers(); }, false, true));
    rBtns->addWidget(addBtn(busyButtons_, trText(QStringLiteral("列出角色")), rbacCard, [this] { onListRoles(); }, false, true));
    rBtns->addStretch(1);
    rBtns->addWidget(addBtn(busyButtons_, trText(QStringLiteral("授予角色")), rbacCard, [this] { onGrantRole(); }, false, true));
    rBtns->addWidget(addBtn(busyButtons_, trText(QStringLiteral("授予权限")), rbacCard, [this] { onGrantPrivilege(); }, false, true));
    rBtns->addWidget(addBtn(busyButtons_, trText(QStringLiteral("生成 RBAC 脚本")), rbacCard, [this] { previewRbacScript(); }));
    rLayout->addLayout(rBtns);
    pageLayout->addWidget(rbacCard);

    auto *qCard = makeCard(container);
    auto *qLayout = makeCardLayout(qCard, trText(QStringLiteral("Qdrant 集合、检索与快照模板")));
    auto *qRow = new QHBoxLayout();
    qdrantDimSpin_ = makeSpin(1, 65536, 128, qCard);
    qdrantDistSelect_ = new Select(qCard); qdrantDistSelect_->addItems(QStringList{QStringLiteral("Cosine"), QStringLiteral("Dot"), QStringLiteral("Euclid"), QStringLiteral("Manhattan")});
    qdrantOnDiskCheck_ = new CheckBox(QStringLiteral("on_disk_payload"), qCard);
    qdrantFilterInput_ = makeField(trText(QStringLiteral("Qdrant filter JSON（可选）")), qCard);
    qRow->addWidget(new QLabel(trText(QStringLiteral("维度")), qCard)); qRow->addWidget(qdrantDimSpin_);
    qRow->addWidget(qdrantDistSelect_); qRow->addWidget(qdrantOnDiskCheck_); qRow->addWidget(qdrantFilterInput_, 1);
    qLayout->addLayout(qRow);
    auto *qBtns = new QHBoxLayout();
    qBtns->addStretch(1);
    qBtns->addWidget(addBtn(busyButtons_, trText(QStringLiteral("预览 Qdrant 建集合")), qCard, [this] { previewQdrantCollectionCommand(); }));
    qBtns->addWidget(addBtn(busyButtons_, trText(QStringLiteral("预览 Qdrant 检索")), qCard, [this] { previewQdrantSearchCommand(); }));
    qBtns->addWidget(addBtn(busyButtons_, trText(QStringLiteral("预览 Qdrant 快照")), qCard, [this] { previewQdrantSnapshotTemplate(); }));
    qLayout->addLayout(qBtns);
    pageLayout->addWidget(qCard);
    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *MilvusToolsDialog::buildConsoleCard() {
    auto *card = makeCard(this);
    auto *layout = new QVBoxLayout(card);
    layout->setContentsMargins(14, 10, 14, 10); layout->setSpacing(6);
    auto *header = new QHBoxLayout();
    auto *title = new QLabel(trText(QStringLiteral("命令预览与执行日志")), card);
    applyRelativeFont(title, 0, true);
    header->addWidget(title); header->addStretch(1);
    header->addWidget(addBtn(busyButtons_, trText(QStringLiteral("复制")), card, [this] {
        if (auto *cb = QApplication::clipboard()) cb->setText(consoleOutput_->toPlainText());
        setStatusMessage(trText(QStringLiteral("已复制到剪贴板")));
    }));
    header->addWidget(addBtn(busyButtons_, trText(QStringLiteral("清空")), card, [this] { consoleOutput_->clear(); }));
    layout->addLayout(header);
    consoleOutput_ = new MultiLineInput(card);
    consoleOutput_->setObjectName(QStringLiteral("milvusDbaConsole"));
    consoleOutput_->setReadOnly(true);
    consoleOutput_->setProperty("i18nSkip", true);
    consoleOutput_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    layout->addWidget(consoleOutput_, 1);
    return card;
}

QWidget *MilvusToolsDialog::buildFooterBar() {
    auto *bar = new QWidget(this);
    auto *layout = new QHBoxLayout(bar);
    layout->setContentsMargins(2, 0, 2, 0); layout->setSpacing(8);
    footerStatus_ = new SingleLineStatusLabel(bar);
    footerStatus_->setObjectName(QStringLiteral("milvusDbaStatusLabel"));
    footerStatus_->setProperty("i18nSkip", true);
    cancelBtn_ = addBtn(busyButtons_, trText(QStringLiteral("取消任务")), bar, [this] { cancelActiveTask(); });
    cancelBtn_->setEnabled(false);
    closeBtn_ = addBtn(busyButtons_, trText(QStringLiteral("关闭")), bar, [this] { close(); });
    layout->addWidget(footerStatus_, 1); layout->addWidget(cancelBtn_); layout->addWidget(closeBtn_);
    return bar;
}

void MilvusToolsDialog::refreshThemeStyles() {
    applyTheme(this);
    for (int i = 0; i < int(cards_.size()); ++i) {
        if (QFrame *card = cards_.at(i)) {
            styleCardPanel(card);
            if (auto *st = card->style()) { st->unpolish(card); st->polish(card); }
            card->update();
        }
    }
}

void MilvusToolsDialog::switchToPage(int index) {
    if (sidebar_ && pages_ && index >= 0 && index < pages_->count()) { sidebar_->setCurrentRow(index); pages_->setCurrentIndex(index); }
}

int MilvusToolsDialog::currentPageIndex() const { return pages_ ? pages_->currentIndex() : -1; }
QString MilvusToolsDialog::consoleText() const { return consoleOutput_ ? consoleOutput_->toPlainText() : QString{}; }

void MilvusToolsDialog::setCollectionFormValues(const QString &dbName, const QString &collectionName, int dimension,
                                                const QString &metricType, const QString &idType, bool autoId,
                                                const QString &primaryField, const QString &vectorField, const QString &description) {
    if (dbNameInput_) dbNameInput_->setText(dbName);
    if (collectionInput_) collectionInput_->setText(collectionName);
    if (dimensionSpin_) dimensionSpin_->setValue(dimension);
    if (metricSelect_) metricSelect_->setCurrentText(metricType);
    if (idTypeSelect_) idTypeSelect_->setCurrentText(idType);
    if (autoIdCheck_) autoIdCheck_->setChecked(autoId);
    if (primaryFieldInput_) primaryFieldInput_->setText(primaryField);
    if (vectorFieldInput_) vectorFieldInput_->setText(vectorField);
    if (collectionDescInput_) collectionDescInput_->setText(description);
}

void MilvusToolsDialog::setAddFieldFormValues(const QString &fieldName, const QString &dataType, int maxLength, const QString &description) {
    if (addFieldNameInput_) addFieldNameInput_->setText(fieldName);
    if (addFieldTypeSelect_) addFieldTypeSelect_->setCurrentText(dataType);
    if (addFieldMaxLenSpin_) addFieldMaxLenSpin_->setValue(maxLength);
    if (addFieldDescInput_) addFieldDescInput_->setText(description);
}

void MilvusToolsDialog::setSearchFormValues(const QString &collectionName, const QString &vectorText, int limit,
                                            const QString &filter, const QString &outputFieldsCsv, const QString &annsField) {
    if (collectionInput_) collectionInput_->setText(collectionName);
    if (searchVectorInput_) searchVectorInput_->setText(vectorText);
    if (searchLimitSpin_) searchLimitSpin_->setValue(limit);
    if (searchFilterInput_) searchFilterInput_->setText(filter);
    if (searchOutputFieldsInput_) searchOutputFieldsInput_->setText(outputFieldsCsv);
    if (searchAnnsFieldInput_) searchAnnsFieldInput_->setText(annsField);
}

void MilvusToolsDialog::setIndexFormValues(const QString &fieldName, const QString &indexName, const QString &indexType,
                                           const QString &metricType, const QString &paramsJson) {
    if (indexFieldInput_) indexFieldInput_->setText(fieldName);
    if (indexNameInput_) indexNameInput_->setText(indexName);
    if (indexTypeSelect_) indexTypeSelect_->setCurrentText(indexType);
    if (indexMetricSelect_) indexMetricSelect_->setCurrentText(metricType);
    if (indexParamsInput_) indexParamsInput_->setText(paramsJson.trimmed().isEmpty() ? defaultMilvusIndexParamsJson(indexType) : paramsJson);
}

void MilvusToolsDialog::setPartitionName(const QString &partitionName) { if (partitionNameInput_) partitionNameInput_->setText(partitionName); }
void MilvusToolsDialog::setAliasFormValues(const QString &aliasName, const QString &targetCollection) {
    if (aliasNameInput_) aliasNameInput_->setText(aliasName);
    if (aliasTargetInput_) aliasTargetInput_->setText(targetCollection);
}
void MilvusToolsDialog::setRbacFormValues(const QString &userName, const QString &roleName, const QString &privilege, bool revoke) {
    if (rbacUserInput_) rbacUserInput_->setText(userName);
    if (rbacRoleInput_) rbacRoleInput_->setText(roleName);
    if (rbacPrivilegeInput_) rbacPrivilegeInput_->setText(privilege);
    if (rbacRevokeCheck_) rbacRevokeCheck_->setChecked(revoke);
}

void MilvusToolsDialog::appendConsole(const QString &text) {
    if (!consoleOutput_) return;
    if (!consoleOutput_->toPlainText().isEmpty()) consoleOutput_->appendPlainText(QString{});
    consoleOutput_->appendPlainText(text);
}

void MilvusToolsDialog::setStatusMessage(const QString &text, const QString &tone) {
    if (footerStatus_) { footerStatus_->setText(text); setStatusLabelTone(footerStatus_, tone); }
}

void MilvusToolsDialog::setHeaderBadge(const QString &text, const QString &kind) {
    if (!statusBadge_) return;
    statusBadge_->setText(text);
    statusBadge_->setProperty("badgeKind", kind);
    if (auto *st = statusBadge_->style()) { st->unpolish(statusBadge_); st->polish(statusBadge_); }
}

void MilvusToolsDialog::setBusy(bool busy, const QString &message) {
    busy_ = busy;
    if (cancelBtn_) cancelBtn_->setEnabled(busy);
    for (int i = 0; i < int(busyButtons_.size()); ++i) {
        if (busyButtons_.at(i)) busyButtons_.at(i)->setEnabled(!busy);
    }
    if (busy) { setHeaderBadge(trText(QStringLiteral("执行中")), QStringLiteral("warning")); if (!message.isEmpty()) setStatusMessage(message); }
}

void MilvusToolsDialog::cancelActiveTask() {
    if (activeCancel_) { activeCancel_->store(true); setStatusMessage(trText(QStringLiteral("正在取消任务")), QStringLiteral("warning")); }
}

void MilvusToolsDialog::startWorker(const QString &taskLabel, std::function<void(const Cancellation &, QPointer<MilvusToolsDialog>)> task) {
    if (busy_) { setStatusMessage(trText(QStringLiteral("已有后台任务正在运行")), QStringLiteral("warning")); return; }
    activeCancel_ = cancellation();
    const Cancellation cancel = activeCancel_;
    QPointer<MilvusToolsDialog> self(this);
    setBusy(true, taskLabel);
    QThread *thread = QThread::create([cancel, self, task = std::move(task)] {
        try { task(cancel, self); }
        catch (const std::exception &e) {
            const QString err = QString::fromUtf8(e.what());
            if (!self.isNull()) QMetaObject::invokeMethod(self.data(), [self, err] { if (!self.isNull()) self->finishWorkerWithError(trText(QStringLiteral("任务异常：%1")).arg(err)); }, Qt::QueuedConnection);
        } catch (...) {
            if (!self.isNull()) QMetaObject::invokeMethod(self.data(), [self] { if (!self.isNull()) self->finishWorkerWithError(trText(QStringLiteral("任务执行发生未知异常"))); }, Qt::QueuedConnection);
        }
    });
    activeThread_ = thread;
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->start();
}

void MilvusToolsDialog::finishWorkerWithError(const QString &error) {
    appendConsole(error); setHeaderBadge(trText(QStringLiteral("失败")), QStringLiteral("danger"));
    setStatusMessage(error, QStringLiteral("danger")); setBusy(false);
}

void MilvusToolsDialog::runFetchCommand(const QString &taskLabel, const QString &title, const QString &commandJson,
                                        int maxRows, std::function<void(const QueryResult &)> onSuccess) {
    appendConsole(QStringLiteral("// %1\n%2").arg(title, commandJson));
    const ConnectionProfile prof = profile_;
    const QueryLimits limits{std::max(1, std::min(maxRows, 500)), 4 * 1024 * 1024, 32768};
    startWorker(taskLabel, [prof, commandJson, limits, onSuccess = std::move(onSuccess)](const Cancellation &cancel, QPointer<MilvusToolsDialog> self) mutable {
        const QueryResult res = milvusDbaExecuteCommand(prof, commandJson, cancel, limits);
        if (self.isNull()) return;
        QMetaObject::invokeMethod(self.data(), [self, res, onSuccess = std::move(onSuccess)]() mutable {
            if (self.isNull()) return;
            if (res.cancelled) {
                const QString msg = trText(QStringLiteral("操作已取消"));
                self->appendConsole(msg); self->setHeaderBadge(trText(QStringLiteral("已取消")), QStringLiteral("default")); self->setStatusMessage(msg);
            } else if (!res.error.isEmpty()) { self->finishWorkerWithError(res.error); return; }
            else if (onSuccess) onSuccess(res);
            self->setBusy(false);
        }, Qt::QueuedConnection);
    });
}

void MilvusToolsDialog::previewText(const QString &title, const QString &body, const QString &statusMsg) {
    appendConsole(QStringLiteral("// %1\n%2").arg(title, body));
    setStatusMessage(statusMsg);
}

QString MilvusToolsDialog::activeDb() const {
    const QString db = dbNameInput_ ? dbNameInput_->text().trimmed() : profile_.database.trimmed();
    return db.isEmpty() ? QStringLiteral("default") : db;
}

QString MilvusToolsDialog::activeCollection() const { return collectionInput_ ? collectionInput_->text().trimmed() : QString{}; }

QString MilvusToolsDialog::serviceUri() const {
    const QString scheme = profile_.tls ? QStringLiteral("https") : QStringLiteral("http");
    const QString host = profile_.host.trimmed().isEmpty() ? QStringLiteral("localhost") : profile_.host.trimmed();
    const int port = profile_.port > 0 ? profile_.port : (engine_ == VectorDbaEngine::Qdrant ? 6333 : 19530);
    return QStringLiteral("%1://%2:%3").arg(scheme, host).arg(port);
}

MilvusCollectionCreateOptions MilvusToolsDialog::currentCollectionOptions() const {
    return MilvusCollectionCreateOptions{
        activeDb(), activeCollection(), dimensionSpin_ ? dimensionSpin_->value() : 128,
        idTypeSelect_ ? idTypeSelect_->currentText() : QStringLiteral("Int64"),
        autoIdCheck_ && autoIdCheck_->isChecked(),
        primaryFieldInput_ ? primaryFieldInput_->text().trimmed() : QStringLiteral("id"),
        vectorFieldInput_ ? vectorFieldInput_->text().trimmed() : QStringLiteral("vector"),
        metricSelect_ ? metricSelect_->currentText() : QStringLiteral("COSINE"),
        collectionDescInput_ ? collectionDescInput_->text().trimmed() : QString{}
    };
}

MilvusAddFieldOptions MilvusToolsDialog::currentAddFieldOptions() const {
    return MilvusAddFieldOptions{
        activeDb(), activeCollection(),
        addFieldNameInput_ ? addFieldNameInput_->text().trimmed() : QString{},
        addFieldTypeSelect_ ? addFieldTypeSelect_->currentText() : QStringLiteral("VarChar"),
        addFieldMaxLenSpin_ ? addFieldMaxLenSpin_->value() : 256,
        addFieldDescInput_ ? addFieldDescInput_->text().trimmed() : QString{},
        QString{}
    };
}

MilvusSearchOptions MilvusToolsDialog::currentSearchOptions() const {
    return MilvusSearchOptions{
        activeDb(), activeCollection(),
        searchVectorInput_ ? searchVectorInput_->text().trimmed() : QString{},
        searchAnnsFieldInput_ ? searchAnnsFieldInput_->text().trimmed() : QString{},
        searchFilterInput_ ? searchFilterInput_->text().trimmed() : QString{},
        searchOutputFieldsInput_ ? milvusDbaParseCsvNames(searchOutputFieldsInput_->text()) : QStringList{},
        searchPartitionsInput_ ? milvusDbaParseCsvNames(searchPartitionsInput_->text()) : QStringList{},
        searchLimitSpin_ ? searchLimitSpin_->value() : 10,
        searchOffsetSpin_ ? searchOffsetSpin_->value() : 0,
        consistencySelect_ ? consistencySelect_->currentText().trimmed() : QString{},
        searchParamsInput_ ? searchParamsInput_->text().trimmed() : QString{}
    };
}

MilvusIndexOptions MilvusToolsDialog::currentIndexOptions() const {
    return MilvusIndexOptions{
        activeDb(), activeCollection(),
        indexFieldInput_ ? indexFieldInput_->text().trimmed() : QString{},
        indexNameInput_ ? indexNameInput_->text().trimmed() : QString{},
        indexTypeSelect_ ? indexTypeSelect_->currentText() : QStringLiteral("HNSW"),
        indexMetricSelect_ ? indexMetricSelect_->currentText() : QStringLiteral("COSINE"),
        indexParamsInput_ ? indexParamsInput_->text().trimmed() : QString{}
    };
}

MilvusRbacGrantOptions MilvusToolsDialog::currentRbacOptions() const {
    return MilvusRbacGrantOptions{
        rbacUserInput_ ? rbacUserInput_->text().trimmed() : QString{},
        rbacRoleInput_ ? rbacRoleInput_->text().trimmed() : QString{},
        activeDb(), activeCollection().isEmpty() ? QStringLiteral("*") : activeCollection(),
        rbacPrivilegeInput_ ? rbacPrivilegeInput_->text().trimmed() : QString{},
        rbacRevokeCheck_ && rbacRevokeCheck_->isChecked()
    };
}

// ---------------------------------------------------------------------------
// Preview Hooks & Live Actions
// ---------------------------------------------------------------------------

void MilvusToolsDialog::previewCreateCollectionCommand() {
    try { previewText(QStringLiteral("createCollection"), buildMilvusCreateCollectionCommand(currentCollectionOptions()), trText(QStringLiteral("已生成创建集合命令预览"))); }
    catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void MilvusToolsDialog::previewAddFieldCommand() {
    try { previewText(QStringLiteral("addField"), buildMilvusAddFieldCommand(currentAddFieldOptions()), trText(QStringLiteral("已生成新增可空字段命令预览"))); }
    catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void MilvusToolsDialog::previewDropCollectionCommand() {
    try { previewText(QStringLiteral("dropCollection"), buildMilvusDropCollectionCommand(activeDb(), activeCollection(), confirmInput_->text()), trText(QStringLiteral("已生成删除集合命令预览"))); }
    catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void MilvusToolsDialog::previewSearchCommand() {
    try { previewText(QStringLiteral("search"), buildMilvusSearchCommand(currentSearchOptions()), trText(QStringLiteral("已生成向量检索命令预览"))); }
    catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void MilvusToolsDialog::previewQueryCommand() {
    try {
        MilvusQueryOptions o{activeDb(), activeCollection(), searchFilterInput_->text().trimmed(), milvusDbaParseCsvNames(searchOutputFieldsInput_->text()),
                             milvusDbaParseCsvNames(searchPartitionsInput_->text()), searchLimitSpin_->value(), searchOffsetSpin_->value(), consistencySelect_->currentText().trimmed()};
        previewText(QStringLiteral("query"), buildMilvusQueryCommand(o), trText(QStringLiteral("已生成标量查询命令预览")));
    } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void MilvusToolsDialog::previewUpsertCommand() {
    try {
        const auto parsed = parseMilvusEntitiesJsonl(jsonlInput_->toPlainText());
        if (!parsed.errors.isEmpty()) throw std::runtime_error(parsed.errors.join(QStringLiteral("; ")).toUtf8().constData());
        MilvusEntityWriteOptions o{activeDb(), activeCollection(), partitionNameInput_ ? partitionNameInput_->text().trimmed() : QString{},
                                   partialUpdateCheck_ && partialUpdateCheck_->isChecked(), confirmInput_ ? confirmInput_->text() : QString{}};
        previewText(QStringLiteral("upsert"), buildMilvusUpsertCommand(o, parsed.entities), trText(QStringLiteral("已生成 Upsert 命令预览")));
    } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void MilvusToolsDialog::previewDeleteCommand() {
    try {
        previewText(QStringLiteral("delete"), buildMilvusDeleteCommand(activeDb(), activeCollection(), deleteFilterInput_->text(),
                                                                       partitionNameInput_ ? partitionNameInput_->text() : QString{},
                                                                       confirmInput_ ? confirmInput_->text() : QString{}),
                    trText(QStringLiteral("已生成删除实体命令预览")));
    } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void MilvusToolsDialog::previewCreateIndexCommand() {
    try { previewText(QStringLiteral("createIndex"), buildMilvusCreateIndexCommand(currentIndexOptions()), trText(QStringLiteral("已生成创建索引命令预览"))); }
    catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void MilvusToolsDialog::previewDropIndexCommand() {
    try { previewText(QStringLiteral("dropIndex"), buildMilvusDropIndexCommand(activeDb(), activeCollection(), indexNameInput_->text(), confirmInput_ ? confirmInput_->text() : QString{}), trText(QStringLiteral("已生成删除索引命令预览"))); }
    catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void MilvusToolsDialog::previewLoadStateCommand() {
    try { previewText(QStringLiteral("loadState"), buildMilvusLoadStateCommand(activeDb(), activeCollection()), trText(QStringLiteral("已生成加载状态查询命令预览"))); }
    catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void MilvusToolsDialog::previewFlushScript() {
    try { previewText(QStringLiteral("PyMilvus Flush"), buildMilvusFlushScript(activeDb(), activeCollection(), serviceUri()), trText(QStringLiteral("已生成 Flush 脚本"))); }
    catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void MilvusToolsDialog::previewCompactionScript() {
    try { previewText(QStringLiteral("PyMilvus Compaction"), buildMilvusCompactionScript(activeDb(), activeCollection(), compactWaitCheck_ && compactWaitCheck_->isChecked(), serviceUri()), trText(QStringLiteral("已生成 Compaction 脚本"))); }
    catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void MilvusToolsDialog::previewAliasSwitchScript() {
    try {
        const QString target = aliasTargetInput_->text().trimmed().isEmpty() ? activeCollection() : aliasTargetInput_->text().trimmed();
        previewText(QStringLiteral("PyMilvus Alias Switch"), buildMilvusAliasSwitchScript(activeDb(), aliasNameInput_->text(), target, serviceUri()), trText(QStringLiteral("已生成别名切换脚本")));
    } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void MilvusToolsDialog::previewRbacScript() {
    try { previewText(QStringLiteral("PyMilvus RBAC"), buildMilvusRbacScript(currentRbacOptions(), serviceUri()), trText(QStringLiteral("已生成 RBAC 脚本"))); }
    catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void MilvusToolsDialog::previewQdrantCollectionCommand() {
    try {
        QdrantCollectionTemplateOptions o{activeCollection(), qdrantDimSpin_ ? qdrantDimSpin_->value() : 128,
                                          qdrantDistSelect_ ? qdrantDistSelect_->currentText() : QStringLiteral("Cosine"),
                                          qdrantOnDiskCheck_ && qdrantOnDiskCheck_->isChecked()};
        previewText(QStringLiteral("Qdrant createCollection"), buildQdrantCreateCollectionCommand(o), trText(QStringLiteral("已生成 Qdrant 建集合模板")));
    } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void MilvusToolsDialog::previewQdrantSearchCommand() {
    try {
        QdrantSearchTemplateOptions o{activeCollection(), searchVectorInput_ ? searchVectorInput_->text() : QString{},
                                      searchLimitSpin_ ? searchLimitSpin_->value() : 10, qdrantFilterInput_ ? qdrantFilterInput_->text() : QString{}, true, false};
        previewText(QStringLiteral("Qdrant query"), buildQdrantSearchCommand(o), trText(QStringLiteral("已生成 Qdrant 检索模板")));
    } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void MilvusToolsDialog::previewQdrantSnapshotTemplate() {
    try { previewText(QStringLiteral("Qdrant snapshot"), buildQdrantSnapshotTemplate(activeCollection(), serviceUri()), trText(QStringLiteral("已生成 Qdrant 快照模板"))); }
    catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}

void MilvusToolsDialog::onRefreshStatus() {
    if (engine_ == VectorDbaEngine::Qdrant) {
        runFetchCommand(trText(QStringLiteral("正在刷新 Qdrant 集合")), QStringLiteral("Qdrant collections"),
                        buildQdrantListCollectionsCommand(), 200, [this](const QueryResult &res) {
            const QStringList names = parseMilvusNameList(res);
            populateNameTable(collectionsTable_, names);
            setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
            setStatusMessage(trText(QStringLiteral("已加载 %1 个 Qdrant 集合")).arg(int(names.size())));
        });
        return;
    }
    onListCollections();
}
void MilvusToolsDialog::onListDatabases() {
    runFetchCommand(trText(QStringLiteral("正在列出数据库")), QStringLiteral("databases"), buildMilvusListDatabasesCommand(), 200, [this](const QueryResult &res) {
        const QStringList dbs = parseMilvusNameList(res);
        appendConsole(trText(QStringLiteral("数据库：%1")).arg(dbs.join(QStringLiteral(", "))));
        setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
        setStatusMessage(trText(QStringLiteral("已读取 %1 个数据库")).arg(int(dbs.size())));
    });
}
void MilvusToolsDialog::onCreateDatabase() {
    try { runFetchCommand(trText(QStringLiteral("正在创建数据库")), QStringLiteral("createDatabase"), buildMilvusCreateDatabaseCommand(newDbNameInput_->text()), 10,
                          [this](const QueryResult &res) { appendConsole(formatExecSummary(res)); setHeaderBadge(trText(QStringLiteral("完成")), QStringLiteral("success")); setStatusMessage(trText(QStringLiteral("数据库创建成功"))); }); }
    catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void MilvusToolsDialog::onListCollections() {
    try { runFetchCommand(trText(QStringLiteral("正在列出集合")), QStringLiteral("collections"), buildMilvusListCollectionsCommand(activeDb()), 200, [this](const QueryResult &res) {
        const QStringList names = parseMilvusNameList(res);
        populateNameTable(collectionsTable_, names); setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
        setStatusMessage(trText(QStringLiteral("已加载 %1 个集合")).arg(int(names.size())));
    }); } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void MilvusToolsDialog::onDescribeCollection() {
    try { runFetchCommand(trText(QStringLiteral("正在读取字段结构")), QStringLiteral("fields"), buildMilvusListFieldsCommand(activeDb(), activeCollection()), 256, [this](const QueryResult &res) {
        const auto fields = parseMilvusFields(res);
        populateFieldsTable(fields); setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
        setStatusMessage(trText(QStringLiteral("已读取 %1 个字段")).arg(int(fields.size())));
    }); } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void MilvusToolsDialog::onCreateCollection() {
    try { runFetchCommand(trText(QStringLiteral("正在创建集合")), QStringLiteral("createCollection"), buildMilvusCreateCollectionCommand(currentCollectionOptions()), 10,
                          [this](const QueryResult &res) { appendConsole(formatExecSummary(res)); setHeaderBadge(trText(QStringLiteral("完成")), QStringLiteral("success")); setStatusMessage(trText(QStringLiteral("集合创建成功"))); }); }
    catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void MilvusToolsDialog::onAddField() {
    try { runFetchCommand(trText(QStringLiteral("正在新增字段")), QStringLiteral("addField"), buildMilvusAddFieldCommand(currentAddFieldOptions()), 10,
                          [this](const QueryResult &res) { appendConsole(formatExecSummary(res)); setHeaderBadge(trText(QStringLiteral("完成")), QStringLiteral("success")); setStatusMessage(trText(QStringLiteral("字段已添加"))); }); }
    catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void MilvusToolsDialog::onDropCollection() {
    try { runFetchCommand(trText(QStringLiteral("正在删除集合")), QStringLiteral("dropCollection"), buildMilvusDropCollectionCommand(activeDb(), activeCollection(), confirmInput_->text()), 10,
                          [this](const QueryResult &res) { appendConsole(formatExecSummary(res)); setHeaderBadge(trText(QStringLiteral("完成")), QStringLiteral("success")); setStatusMessage(trText(QStringLiteral("集合已删除"))); }); }
    catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void MilvusToolsDialog::onRunSearch() {
    try { runFetchCommand(trText(QStringLiteral("正在执行向量检索")), QStringLiteral("search"), buildMilvusSearchCommand(currentSearchOptions()), searchLimitSpin_->value(), [this](const QueryResult &res) {
        const auto hits = parseMilvusSearchHits(res);
        populateSearchHitsTable(hits); setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
        setStatusMessage(trText(QStringLiteral("检索完成，命中 %1 条")).arg(int(hits.size())));
    }); } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void MilvusToolsDialog::onRunQuery() {
    try {
        MilvusQueryOptions o{activeDb(), activeCollection(), searchFilterInput_->text().trimmed(), milvusDbaParseCsvNames(searchOutputFieldsInput_->text()),
                             milvusDbaParseCsvNames(searchPartitionsInput_->text()), searchLimitSpin_->value(), searchOffsetSpin_->value(), consistencySelect_->currentText().trimmed()};
        runFetchCommand(trText(QStringLiteral("正在执行标量查询")), QStringLiteral("query"), buildMilvusQueryCommand(o), o.limit, [this](const QueryResult &res) {
            populateSearchHitsTable(parseMilvusSearchHits(res)); appendConsole(exportMilvusEntitiesJsonl(res));
            setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success")); setStatusMessage(formatExecSummary(res));
        });
    } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void MilvusToolsDialog::onRunGet() {
    try {
        const QString cmd = buildMilvusGetCommand(activeDb(), activeCollection(), milvusDbaParseCsvNames(getIdsInput_->text()),
                                                  milvusDbaParseCsvNames(searchOutputFieldsInput_->text()),
                                                  milvusDbaParseCsvNames(searchPartitionsInput_->text()), consistencySelect_->currentText().trimmed());
        runFetchCommand(trText(QStringLiteral("正在按 ID 读取")), QStringLiteral("get"), cmd, 200, [this](const QueryResult &res) {
            populateSearchHitsTable(parseMilvusSearchHits(res)); setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success")); setStatusMessage(formatExecSummary(res));
        });
    } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void MilvusToolsDialog::onRunInsert() {
    try {
        const auto parsed = parseMilvusEntitiesJsonl(jsonlInput_->toPlainText());
        if (!parsed.errors.isEmpty()) throw std::runtime_error(parsed.errors.join(QStringLiteral("; ")).toUtf8().constData());
        MilvusEntityWriteOptions o{activeDb(), activeCollection(), partitionNameInput_ ? partitionNameInput_->text().trimmed() : QString{}, false, {}};
        runFetchCommand(trText(QStringLiteral("正在插入实体")), QStringLiteral("insert"), buildMilvusInsertCommand(o, parsed.entities), 20,
                        [this](const QueryResult &res) { appendConsole(formatExecSummary(res)); setHeaderBadge(trText(QStringLiteral("完成")), QStringLiteral("success")); setStatusMessage(trText(QStringLiteral("实体插入完成"))); });
    } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void MilvusToolsDialog::onRunUpsert() {
    try {
        const auto parsed = parseMilvusEntitiesJsonl(jsonlInput_->toPlainText());
        if (!parsed.errors.isEmpty()) throw std::runtime_error(parsed.errors.join(QStringLiteral("; ")).toUtf8().constData());
        MilvusEntityWriteOptions o{activeDb(), activeCollection(), partitionNameInput_ ? partitionNameInput_->text().trimmed() : QString{},
                                   partialUpdateCheck_ && partialUpdateCheck_->isChecked(), confirmInput_ ? confirmInput_->text() : QString{}};
        runFetchCommand(trText(QStringLiteral("正在 Upsert 实体")), QStringLiteral("upsert"), buildMilvusUpsertCommand(o, parsed.entities), 20,
                        [this](const QueryResult &res) { appendConsole(formatExecSummary(res)); setHeaderBadge(trText(QStringLiteral("完成")), QStringLiteral("success")); setStatusMessage(trText(QStringLiteral("实体 Upsert 完成"))); });
    } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void MilvusToolsDialog::onRunDelete() {
    try {
        const QString cmd = buildMilvusDeleteCommand(activeDb(), activeCollection(), deleteFilterInput_->text(),
                                                     partitionNameInput_ ? partitionNameInput_->text() : QString{}, confirmInput_ ? confirmInput_->text() : QString{});
        runFetchCommand(trText(QStringLiteral("正在删除实体")), QStringLiteral("delete"), cmd, 20,
                        [this](const QueryResult &res) { appendConsole(formatExecSummary(res)); setHeaderBadge(trText(QStringLiteral("完成")), QStringLiteral("success")); setStatusMessage(trText(QStringLiteral("实体删除完成"))); });
    } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void MilvusToolsDialog::onLoadStats() {
    try { runFetchCommand(trText(QStringLiteral("正在读取集合统计")), QStringLiteral("collectionStats"), buildMilvusCollectionStatsCommand(activeDb(), activeCollection()), 50, [this](const QueryResult &res) {
        const auto stats = parseMilvusCollectionStats(res);
        const QString msg = stats.hasRowCount ? trText(QStringLiteral("集合行数：%1")).arg(stats.rowCount) : trText(QStringLiteral("已读取 %1 项统计属性")).arg(int(stats.properties.size()));
        if (statsSummaryLabel_) statsSummaryLabel_->setText(msg);
        setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success")); setStatusMessage(msg);
    }); } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void MilvusToolsDialog::onCheckLoadState() {
    try { runFetchCommand(trText(QStringLiteral("正在检查加载状态")), QStringLiteral("loadState"), buildMilvusLoadStateCommand(activeDb(), activeCollection()), 50, [this](const QueryResult &res) {
        const auto info = parseMilvusLoadState(res);
        const QString msg = info.rawSummary.isEmpty() ? info.loadState : info.rawSummary;
        if (loadStateSummaryLabel_) loadStateSummaryLabel_->setText(msg);
        setHeaderBadge(info.loaded ? trText(QStringLiteral("已加载")) : trText(QStringLiteral("未加载")), info.loaded ? QStringLiteral("success") : QStringLiteral("warning"));
        setStatusMessage(msg);
    }); } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void MilvusToolsDialog::onLoadCollection() {
    try { runFetchCommand(trText(QStringLiteral("正在加载集合")), QStringLiteral("loadCollection"), buildMilvusLoadCollectionCommand(activeDb(), activeCollection()), 10,
                          [this](const QueryResult &res) { appendConsole(formatExecSummary(res)); setHeaderBadge(trText(QStringLiteral("已加载")), QStringLiteral("success")); setStatusMessage(trText(QStringLiteral("已发送加载集合指令"))); }); }
    catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void MilvusToolsDialog::onReleaseCollection() {
    try { runFetchCommand(trText(QStringLiteral("正在释放集合")), QStringLiteral("releaseCollection"), buildMilvusReleaseCollectionCommand(activeDb(), activeCollection(), confirmInput_->text()), 10,
                          [this](const QueryResult &res) { appendConsole(formatExecSummary(res)); setHeaderBadge(trText(QStringLiteral("已释放")), QStringLiteral("default")); setStatusMessage(trText(QStringLiteral("集合已从内存释放"))); }); }
    catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void MilvusToolsDialog::onListPartitions() {
    try { runFetchCommand(trText(QStringLiteral("正在列出分区")), QStringLiteral("partitions"), buildMilvusListPartitionsCommand(activeDb(), activeCollection()), 200, [this](const QueryResult &res) {
        const QStringList parts = parseMilvusNameList(res);
        populateNameTable(partitionsTable_, parts); setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
        setStatusMessage(trText(QStringLiteral("已加载 %1 个分区")).arg(int(parts.size())));
    }); } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void MilvusToolsDialog::onCreatePartition() {
    try { runFetchCommand(trText(QStringLiteral("正在创建分区")), QStringLiteral("createPartition"), buildMilvusCreatePartitionCommand(activeDb(), activeCollection(), partitionNameInput_->text()), 10,
                          [this](const QueryResult &res) { appendConsole(formatExecSummary(res)); setHeaderBadge(trText(QStringLiteral("完成")), QStringLiteral("success")); setStatusMessage(trText(QStringLiteral("分区创建成功"))); }); }
    catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void MilvusToolsDialog::onDropPartition() {
    try { runFetchCommand(trText(QStringLiteral("正在删除分区")), QStringLiteral("dropPartition"), buildMilvusDropPartitionCommand(activeDb(), activeCollection(), partitionNameInput_->text(), confirmInput_->text()), 10,
                          [this](const QueryResult &res) { appendConsole(formatExecSummary(res)); setHeaderBadge(trText(QStringLiteral("完成")), QStringLiteral("success")); setStatusMessage(trText(QStringLiteral("分区已删除"))); }); }
    catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void MilvusToolsDialog::onListIndexes() {
    try { runFetchCommand(trText(QStringLiteral("正在列出索引")), QStringLiteral("indexes"), buildMilvusListIndexesCommand(activeDb(), activeCollection()), 200, [this](const QueryResult &res) {
        const QStringList names = parseMilvusNameList(res);
        QVector<MilvusIndexInfo> rows;
        for (int i = 0; i < int(names.size()); ++i) rows.append(MilvusIndexInfo{names.at(i), {}, {}, {}});
        populateIndexesTable(rows); setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
        setStatusMessage(trText(QStringLiteral("已加载 %1 个索引")).arg(int(names.size())));
    }); } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void MilvusToolsDialog::onCreateIndex() {
    try { runFetchCommand(trText(QStringLiteral("正在创建索引")), QStringLiteral("createIndex"), buildMilvusCreateIndexCommand(currentIndexOptions()), 10,
                          [this](const QueryResult &res) { appendConsole(formatExecSummary(res)); setHeaderBadge(trText(QStringLiteral("完成")), QStringLiteral("success")); setStatusMessage(trText(QStringLiteral("索引创建成功"))); }); }
    catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void MilvusToolsDialog::onDropIndex() {
    try { runFetchCommand(trText(QStringLiteral("正在删除索引")), QStringLiteral("dropIndex"), buildMilvusDropIndexCommand(activeDb(), activeCollection(), indexNameInput_->text(), confirmInput_->text()), 10,
                          [this](const QueryResult &res) { appendConsole(formatExecSummary(res)); setHeaderBadge(trText(QStringLiteral("完成")), QStringLiteral("success")); setStatusMessage(trText(QStringLiteral("索引已删除"))); }); }
    catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void MilvusToolsDialog::onListUsers() {
    runFetchCommand(trText(QStringLiteral("正在列出用户")), QStringLiteral("accountListUsers"), buildMilvusListUsersCommand(), 200, [this](const QueryResult &res) {
        const QStringList users = parseMilvusNameList(res);
        appendConsole(trText(QStringLiteral("用户：%1")).arg(users.join(QStringLiteral(", "))));
        setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success")); setStatusMessage(trText(QStringLiteral("已读取 %1 个用户")).arg(int(users.size())));
    });
}
void MilvusToolsDialog::onListRoles() {
    runFetchCommand(trText(QStringLiteral("正在列出角色")), QStringLiteral("accountListRoles"), buildMilvusListRolesCommand(), 200, [this](const QueryResult &res) {
        const QStringList roles = parseMilvusNameList(res);
        appendConsole(trText(QStringLiteral("角色：%1")).arg(roles.join(QStringLiteral(", "))));
        setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success")); setStatusMessage(trText(QStringLiteral("已读取 %1 个角色")).arg(int(roles.size())));
    });
}
void MilvusToolsDialog::onGrantRole() {
    try { runFetchCommand(trText(QStringLiteral("正在授予角色")), QStringLiteral("accountGrantRole"), buildMilvusGrantRoleCommand(rbacUserInput_->text(), rbacRoleInput_->text()), 10,
                          [this](const QueryResult &res) { appendConsole(formatExecSummary(res)); setHeaderBadge(trText(QStringLiteral("完成")), QStringLiteral("success")); setStatusMessage(trText(QStringLiteral("角色授予成功"))); }); }
    catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void MilvusToolsDialog::onGrantPrivilege() {
    try {
        const QString coll = activeCollection().isEmpty() ? QStringLiteral("*") : activeCollection();
        runFetchCommand(trText(QStringLiteral("正在授予权限")), QStringLiteral("accountGrantPrivilege"), buildMilvusGrantPrivilegeCommand(rbacRoleInput_->text(), activeDb(), coll, rbacPrivilegeInput_->text()), 10,
                        [this](const QueryResult &res) { appendConsole(formatExecSummary(res)); setHeaderBadge(trText(QStringLiteral("完成")), QStringLiteral("success")); setStatusMessage(trText(QStringLiteral("权限授予成功"))); });
    } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}

void MilvusToolsDialog::populateNameTable(QTableWidget *table, const QStringList &names) {
    if (!table) return;
    table->setRowCount(int(names.size()));
    for (int r = 0; r < int(names.size()); ++r) setRowValues(table, r, QStringList{names.at(r)});
}
void MilvusToolsDialog::populateFieldsTable(const QVector<MilvusFieldInfo> &fields) {
    if (!fieldsTable_) return;
    fieldsTable_->setRowCount(int(fields.size()));
    for (int r = 0; r < int(fields.size()); ++r)
        setRowValues(fieldsTable_, r, QStringList{fields.at(r).name, fields.at(r).type, fields.at(r).primaryKey ? trText(QStringLiteral("是")) : trText(QStringLiteral("否"))});
}
void MilvusToolsDialog::populateSearchHitsTable(const QVector<MilvusSearchHit> &hits) {
    if (!searchHitsTable_) return;
    searchHitsTable_->setRowCount(int(hits.size()));
    for (int r = 0; r < int(hits.size()); ++r)
        setRowValues(searchHitsTable_, r, QStringList{hits.at(r).id, hits.at(r).hasDistance ? QString::number(hits.at(r).distance, 'f', 6) : QStringLiteral("-"), hits.at(r).fieldsJson});
}
void MilvusToolsDialog::populateIndexesTable(const QVector<MilvusIndexInfo> &indexes) {
    if (!indexesTable_) return;
    indexesTable_->setRowCount(int(indexes.size()));
    for (int r = 0; r < int(indexes.size()); ++r)
        setRowValues(indexesTable_, r, QStringList{indexes.at(r).indexName, indexes.at(r).fieldName, indexes.at(r).indexType, indexes.at(r).metricType});
}

} // namespace quesail::ui
