// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "neo4j_tools_dialog.hpp"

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

TextInput *makeField(const QString &placeholder, QWidget *parent,
                     const QString &text = {}, const QString &objName = {}) {
    auto *edit = new TextInput(parent);
    if (!objName.isEmpty())
        edit->setObjectName(objName);
    if (!placeholder.isEmpty())
        edit->setPlaceholderText(placeholder);
    if (!text.isEmpty())
        edit->setText(text);
    return edit;
}

NumberInput *makeSpin(int minVal, int maxVal, int val, QWidget *parent,
                      const QString &objName = {}) {
    auto *spin = new NumberInput(parent);
    if (!objName.isEmpty())
        spin->setObjectName(objName);
    spin->setRange(minVal, maxVal);
    spin->setValue(val);
    return spin;
}

void setRowValues(QTableWidget *table, int row, const QStringList &values,
                  const QVector<Qt::Alignment> &aligns = {}) {
    for (int c = 0; c < int(values.size()); ++c) {
        auto *item = new QTableWidgetItem(values.at(c));
        item->setTextAlignment(c < int(aligns.size()) ? aligns.at(c)
                                                      : (Qt::AlignLeft | Qt::AlignVCenter));
        table->setItem(row, c, item);
    }
}

QStringList splitCsvList(const QString &csv) {
    QStringList out;
    const QStringList parts = csv.split(QLatin1Char(','));
    for (int i = 0; i < int(parts.size()); ++i) {
        const QString item = parts.at(i).trimmed();
        if (!item.isEmpty())
            out.append(item);
    }
    return out;
}

QString connectionSubtitle(const ConnectionProfile &profile) {
    const QString host = profile.host.trimmed().isEmpty() ? QStringLiteral("127.0.0.1") : profile.host.trimmed();
    const QString db = profile.database.trimmed().isEmpty() ? QStringLiteral("neo4j") : profile.database.trimmed();
    const QString name = profile.name.trimmed().isEmpty() ? host : profile.name.trimmed();
    const QString user = profile.user.trimmed().isEmpty() ? trText(QStringLiteral("匿名")) : profile.user.trimmed();
    return QStringLiteral("%1  ·  %2:%3  ·  %4  ·  %5").arg(name, host).arg(profile.port).arg(db, user);
}

QString formatResultSummary(const QueryResult &res) {
    if (res.cancelled)
        return trText(QStringLiteral("操作已取消"));
    if (!res.error.isEmpty())
        return trText(QStringLiteral("执行失败：%1")).arg(res.error);
    return trText(QStringLiteral("执行成功（返回行数：%1，耗时：%2 ms）"))
        .arg(int(res.rows.size())).arg(res.elapsedMs);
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

PushButton *makeActionBtn(const QString &text, QWidget *parent, QVector<PushButton *> *busyList,
                          const QString &objName = {}, bool primary = false) {
    auto *btn = new PushButton(text, parent);
    if (!objName.isEmpty())
        btn->setObjectName(objName);
    if (primary)
        btn->setProperty("primary", true);
    if (busyList)
        busyList->append(btn);
    return btn;
}

template <typename Fn>
PushButton *bindBtn(QWidget *receiver, const QString &text, QWidget *parent,
                    QVector<PushButton *> *busyList, Fn &&fn,
                    const QString &objName = {}, bool primary = false) {
    auto *btn = makeActionBtn(text, parent, busyList, objName, primary);
    QObject::connect(btn, &PushButton::clicked, receiver, std::forward<Fn>(fn));
    return btn;
}

void addGridPair(QGridLayout *grid, int row, int col, const QString &label, QWidget *field, QWidget *parent) {
    grid->addWidget(new QLabel(label, parent), row, col);
    grid->addWidget(field, row, col + 1);
}

} // namespace

Neo4jToolsDialog::Neo4jToolsDialog(const ConnectionProfile &profile,
                                   QWidget *parent,
                                   int initialTab,
                                   const QString &initialLabel)
    : Dialog(parent), profile_(profile), isNebula_(Neo4jDbaIsNebula(profile.driver)) {
    setAttribute(Qt::WA_DeleteOnClose, true);
    setObjectName(QStringLiteral("neo4jDbaDialog"));
    setWindowTitle(isNebula_ ? trText(QStringLiteral("NebulaGraph DBA 工具箱"))
                             : trText(QStringLiteral("Neo4j 图数据库工具箱")));
    resize(1060, 720);
    setMinimumSize(880, 600);
    buildUi();

    const QString label = initialLabel.trimmed();
    if (!label.isEmpty()) {
        if (nodeLabelInput_) nodeLabelInput_->setText(label);
        if (csvLabelInput_) csvLabelInput_->setText(label);
        if (indexTokenInput_) indexTokenInput_->setText(label);
        if (constraintTokenInput_) constraintTokenInput_->setText(label);
        if (planCypherInput_) {
            try {
                planCypherInput_->setPlainText(
                    QStringLiteral("MATCH (n:%1) RETURN n LIMIT 25").arg(Neo4jDbaValidateIdentifier(label)));
            } catch (const std::exception &) {
                planCypherInput_->setPlainText(QStringLiteral("MATCH (n) RETURN n LIMIT 25"));
            }
        }
    }

    switchToPage(std::max(0, std::min(initialTab, pages_ ? pages_->count() - 1 : 0)));
    applyTheme(this);
    bindThemeRefresh(this, [this] { refreshThemeStyles(); });
    refreshThemeStyles();
    setStatusMessage(trText(QStringLiteral("就绪")));
}

Neo4jToolsDialog::~Neo4jToolsDialog() {
    if (activeCancel_)
        activeCancel_->store(true);
}

void Neo4jToolsDialog::buildUi() {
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
    sidebar_->setObjectName(QStringLiteral("neo4jDbaSidebar"));
    sidebar_->setFixedWidth(182);
    sidebar_->addItems(QStringList{
        trText(QStringLiteral("图数据与 Schema")),
        trText(QStringLiteral("约束与索引")),
        trText(QStringLiteral("事务与执行计划")),
        trText(QStringLiteral("数据库与集群运维"))
    });
    topLayout->addWidget(sidebar_);

    pages_ = new QStackedWidget(topPane);
    pages_->setObjectName(QStringLiteral("neo4jDbaPages"));
    pages_->addWidget(buildDataAndSchemaPage());
    pages_->addWidget(buildSchemaAndIndexesPage());
    pages_->addWidget(buildTransactionsAndPlanPage());
    pages_->addWidget(buildDatabaseAndOpsPage());
    topLayout->addWidget(pages_, 1);
    connect(sidebar_, &CategoryList::currentRowChanged, pages_, &QStackedWidget::setCurrentIndex);

    splitter->addWidget(topPane);
    splitter->addWidget(buildConsoleCard());
    splitter->setStretchFactor(0, 4);
    splitter->setStretchFactor(1, 1);
    splitter->setSizes(QList<int>{510, 145});
    root->addWidget(splitter, 1);
    root->addWidget(buildFooterBar());
}

QFrame *Neo4jToolsDialog::makeCard(QWidget *parent) {
    auto *card = new QFrame(parent);
    styleCardPanel(card);
    cards_.append(card);
    return card;
}

QWidget *Neo4jToolsDialog::wrapInScrollPage(QWidget *content) {
    auto *scroll = new QScrollArea(pages_);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    scroll->setWidget(content);
    return scroll;
}

QTableWidget *Neo4jToolsDialog::makeStyledTable(const QStringList &headers,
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

QWidget *Neo4jToolsDialog::buildHeaderCard() {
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
    auto *title = new QLabel(isNebula_ ? trText(QStringLiteral("NebulaGraph DBA 工具箱"))
                                       : trText(QStringLiteral("Neo4j 图数据库工具箱")), card);
    applyRelativeFont(title, 3, true);
    textCol->addWidget(title);
    auto *subtitle = new QLabel(connectionSubtitle(profile_), card);
    subtitle->setProperty("i18nSkip", true);
    subtitle->setProperty("muted", true);
    textCol->addWidget(subtitle);
    layout->addLayout(textCol, 1);

    engineBadge_ = makeBadgeLabel(
        isNebula_ ? QStringLiteral("NebulaGraph (nGQL)") : QStringLiteral("Neo4j (Cypher)"),
        QStringLiteral("info"), card);
    engineBadge_->setObjectName(QStringLiteral("neo4jDbaEngineBadge"));
    engineBadge_->setProperty("i18nSkip", true);
    statusBadge_ = makeBadgeLabel(trText(QStringLiteral("就绪")), QStringLiteral("default"), card);
    statusBadge_->setObjectName(QStringLiteral("neo4jDbaStatusBadge"));
    refreshStatusBtn_ = makeActionBtn(trText(QStringLiteral("刷新概览")), card, &busyButtons_,
                                      QStringLiteral("neo4jDbaRefreshStatusBtn"));
    connect(refreshStatusBtn_, &PushButton::clicked, this, [this] {
        if (isNebula_)
            onExecuteNebulaStatement(QStringLiteral("SHOW SPACES"), NebulaDbaBuildShowSpacesNgql());
        else
            onLoadSchemaTable(QStringLiteral("labels"), Neo4jDbaBuildListLabelsCypher());
    });
    layout->addWidget(engineBadge_);
    layout->addWidget(statusBadge_);
    layout->addWidget(refreshStatusBtn_);
    return card;
}

QWidget *Neo4jToolsDialog::buildDataAndSchemaPage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(0, 0, 4, 0);
    pageLayout->setSpacing(12);

    // Card 1: Schema Overview
    auto *schemaCard = makeCard(container);
    auto *sLayout = makeCardLayout(schemaCard, trText(QStringLiteral("Schema 概览")));
    auto *sBtns = new QHBoxLayout();
    sBtns->setSpacing(8);
    sBtns->addWidget(bindBtn(this, trText(QStringLiteral("读取标签")), schemaCard, &busyButtons_,
                             [this] { onLoadSchemaTable(QStringLiteral("db.labels"), Neo4jDbaBuildListLabelsCypher()); }));
    sBtns->addWidget(bindBtn(this, trText(QStringLiteral("读取关系类型")), schemaCard, &busyButtons_,
                             [this] { onLoadSchemaTable(QStringLiteral("db.relationshipTypes"), Neo4jDbaBuildListRelationshipTypesCypher()); }));
    sBtns->addWidget(bindBtn(this, trText(QStringLiteral("读取属性键")), schemaCard, &busyButtons_,
                             [this] { onLoadSchemaTable(QStringLiteral("db.propertyKeys"), Neo4jDbaBuildListPropertyKeysCypher()); }));
    sBtns->addWidget(bindBtn(this, trText(QStringLiteral("Schema 拓扑")), schemaCard, &busyButtons_,
                             [this] { onLoadSchemaTable(QStringLiteral("db.schema.visualization"), Neo4jDbaBuildSchemaVisualizationCypher()); }));
    sBtns->addStretch(1);
    sBtns->addWidget(bindBtn(this, trText(QStringLiteral("预览查询")), schemaCard, nullptr,
                             [this] { previewSchemaOverviewCypher(); }, QStringLiteral("neo4jDbaPreviewSchemaBtn")));
    sLayout->addLayout(sBtns);
    schemaTable_ = makeStyledTable(QStringList{trText(QStringLiteral("名称 / 结果"))}, QVector<int>{320},
                                   QStringLiteral("neo4jDbaSchemaTable"), schemaCard);
    schemaTable_->setMinimumHeight(110);
    sLayout->addWidget(schemaTable_);
    pageLayout->addWidget(schemaCard);

    // Card 2: Node CRUD Builder
    auto *nodeCard = makeCard(container);
    auto *nLayout = makeCardLayout(nodeCard, trText(QStringLiteral("节点 CRUD 构建器")));
    auto *nGrid = new QGridLayout();
    nGrid->setSpacing(8);
    nodeLabelInput_ = makeField(QStringLiteral("Person"), nodeCard, QStringLiteral("Person"), QStringLiteral("neo4jDbaNodeLabelInput"));
    nodeModeSelect_ = new Select(nodeCard);
    nodeModeSelect_->setObjectName(QStringLiteral("neo4jDbaNodeModeSelect"));
    nodeModeSelect_->addItem(trText(QStringLiteral("CREATE 创建")), int(Neo4jDbaNodeWriteMode::Create));
    nodeModeSelect_->addItem(trText(QStringLiteral("MERGE 幂等合并")), int(Neo4jDbaNodeWriteMode::Merge));
    nodeModeSelect_->addItem(trText(QStringLiteral("SET 更新属性")), int(Neo4jDbaNodeWriteMode::Set));
    nodeModeSelect_->addItem(trText(QStringLiteral("DETACH DELETE 删除")), int(Neo4jDbaNodeWriteMode::DetachDelete));
    nodeModeSelect_->setCurrentIndex(1);
    nodeKeyPropInput_ = makeField(QStringLiteral("id"), nodeCard, QStringLiteral("id"), QStringLiteral("neo4jDbaNodeKeyPropInput"));
    nodeKeyValInput_ = makeField(QStringLiteral("\"u-1001\""), nodeCard, QStringLiteral("\"u-1001\""), QStringLiteral("neo4jDbaNodeKeyValInput"));
    nodePropsInput_ = makeField(QStringLiteral("{\"name\":\"Alice\",\"age\":30}"), nodeCard,
                                QStringLiteral("{\"name\":\"Alice\"}"), QStringLiteral("neo4jDbaNodePropsInput"));
    addGridPair(nGrid, 0, 0, trText(QStringLiteral("标签")), nodeLabelInput_, nodeCard);
    addGridPair(nGrid, 0, 2, trText(QStringLiteral("操作")), nodeModeSelect_, nodeCard);
    addGridPair(nGrid, 1, 0, trText(QStringLiteral("匹配键")), nodeKeyPropInput_, nodeCard);
    addGridPair(nGrid, 1, 2, trText(QStringLiteral("匹配值(JSON)")), nodeKeyValInput_, nodeCard);
    nGrid->addWidget(new QLabel(trText(QStringLiteral("属性(JSON)")), nodeCard), 2, 0);
    nGrid->addWidget(nodePropsInput_, 2, 1, 1, 3);
    nLayout->addLayout(nGrid);
    auto *nBtns = new QHBoxLayout();
    nBtns->addStretch(1);
    nBtns->addWidget(bindBtn(this, trText(QStringLiteral("预览节点 Cypher")), nodeCard, nullptr,
                             [this] { previewNodeCrudCypher(); }, QStringLiteral("neo4jDbaPreviewNodeCrudBtn")));
    nBtns->addWidget(bindBtn(this, trText(QStringLiteral("执行节点操作")), nodeCard, &busyButtons_,
                             [this] { onExecuteNodeCrud(); }, {}, true));
    nLayout->addLayout(nBtns);
    pageLayout->addWidget(nodeCard);

    // Card 3: Relationship CRUD Builder
    auto *relCard = makeCard(container);
    auto *rLayout = makeCardLayout(relCard, trText(QStringLiteral("关系连接与移除构建器")));
    auto *rGrid = new QGridLayout();
    rGrid->setSpacing(8);
    relFromLabelInput_ = makeField(QStringLiteral("Person"), relCard, QStringLiteral("Person"));
    relFromKeyInput_ = makeField(QStringLiteral("id"), relCard, QStringLiteral("id"));
    relFromValInput_ = makeField(QStringLiteral("\"u-1\""), relCard, QStringLiteral("\"u-1\""));
    relTypeInput_ = makeField(QStringLiteral("KNOWS"), relCard, QStringLiteral("KNOWS"));
    relModeSelect_ = new Select(relCard);
    relModeSelect_->addItem(trText(QStringLiteral("MERGE 合并关系")), int(Neo4jDbaRelWriteMode::Merge));
    relModeSelect_->addItem(trText(QStringLiteral("CREATE 创建关系")), int(Neo4jDbaRelWriteMode::Connect));
    relModeSelect_->addItem(trText(QStringLiteral("DELETE 移除关系")), int(Neo4jDbaRelWriteMode::Disconnect));
    relToLabelInput_ = makeField(QStringLiteral("Person"), relCard, QStringLiteral("Person"));
    relToKeyInput_ = makeField(QStringLiteral("id"), relCard, QStringLiteral("id"));
    relToValInput_ = makeField(QStringLiteral("\"u-2\""), relCard, QStringLiteral("\"u-2\""));
    relPropsInput_ = makeField(QStringLiteral("{\"since\":2024}"), relCard);
    addGridPair(rGrid, 0, 0, trText(QStringLiteral("起点标签")), relFromLabelInput_, relCard);
    addGridPair(rGrid, 0, 2, trText(QStringLiteral("键名")), relFromKeyInput_, relCard);
    addGridPair(rGrid, 0, 4, trText(QStringLiteral("键值")), relFromValInput_, relCard);
    addGridPair(rGrid, 1, 0, trText(QStringLiteral("终点标签")), relToLabelInput_, relCard);
    addGridPair(rGrid, 1, 2, trText(QStringLiteral("键名")), relToKeyInput_, relCard);
    addGridPair(rGrid, 1, 4, trText(QStringLiteral("键值")), relToValInput_, relCard);
    addGridPair(rGrid, 2, 0, trText(QStringLiteral("关系类型")), relTypeInput_, relCard);
    addGridPair(rGrid, 2, 2, trText(QStringLiteral("操作")), relModeSelect_, relCard);
    addGridPair(rGrid, 2, 4, trText(QStringLiteral("属性")), relPropsInput_, relCard);
    rLayout->addLayout(rGrid);
    auto *rBtns = new QHBoxLayout();
    rBtns->addStretch(1);
    rBtns->addWidget(bindBtn(this, trText(QStringLiteral("预览关系 Cypher")), relCard, nullptr,
                             [this] { previewRelCrudCypher(); }));
    rBtns->addWidget(bindBtn(this, trText(QStringLiteral("执行关系操作")), relCard, &busyButtons_,
                             [this] { onExecuteRelCrud(); }));
    rLayout->addLayout(rBtns);
    pageLayout->addWidget(relCard);

    // Card 4: LOAD CSV Bulk Import
    auto *csvCard = makeCard(container);
    auto *cLayout = makeCardLayout(csvCard, trText(QStringLiteral("LOAD CSV 批量导入生成器")));
    auto *cForm = new QFormLayout();
    cForm->setSpacing(8);
    csvUrlInput_ = makeField(QStringLiteral("file:///import/users.csv"), csvCard,
                             QStringLiteral("file:///import/users.csv"));
    csvLabelInput_ = makeField(QStringLiteral("Person"), csvCard, QStringLiteral("Person"));
    csvMappingInput_ = makeField(QStringLiteral("{\"id\":\"id\",\"name\":\"name\"}"), csvCard,
                                 QStringLiteral("{\"id\":\"id\",\"name\":\"name\"}"));
    csvMergeKeyInput_ = makeField(QStringLiteral("id"), csvCard, QStringLiteral("id"));
    csvBatchSpin_ = makeSpin(1, 100000, 1000, csvCard);
    csvHeadersCheck_ = new CheckBox(trText(QStringLiteral("包含表头(WITH HEADERS)")), csvCard);
    csvHeadersCheck_->setChecked(true);
    csvMergeCheck_ = new CheckBox(trText(QStringLiteral("使用 MERGE 幂等导入")), csvCard);
    csvMergeCheck_->setChecked(true);
    cForm->addRow(trText(QStringLiteral("CSV URL")), csvUrlInput_);
    auto *csvRow = new QHBoxLayout();
    csvRow->addWidget(csvLabelInput_, 1);
    csvRow->addWidget(new QLabel(trText(QStringLiteral("主键属性")), csvCard));
    csvRow->addWidget(csvMergeKeyInput_, 1);
    csvRow->addWidget(new QLabel(trText(QStringLiteral("批次行数")), csvCard));
    csvRow->addWidget(csvBatchSpin_);
    cForm->addRow(trText(QStringLiteral("目标标签")), csvRow);
    cForm->addRow(trText(QStringLiteral("字段映射 JSON")), csvMappingInput_);
    auto *csvOptRow = new QHBoxLayout();
    csvOptRow->addWidget(csvHeadersCheck_);
    csvOptRow->addWidget(csvMergeCheck_);
    csvOptRow->addStretch(1);
    cForm->addRow(trText(QStringLiteral("导入选项")), csvOptRow);
    cLayout->addLayout(cForm);
    auto *cBtns = new QHBoxLayout();
    cBtns->addStretch(1);
    auto *prevCsvBtn = makeActionBtn(trText(QStringLiteral("预览 LOAD CSV")), csvCard, nullptr,
                                     QStringLiteral("neo4jDbaPreviewCsvBtn"));
    auto *execCsvBtn = makeActionBtn(trText(QStringLiteral("执行导入")), csvCard, &busyButtons_);
    connect(prevCsvBtn, &PushButton::clicked, this, [this] { previewLoadCsvCypher(); });
    connect(execCsvBtn, &PushButton::clicked, this, [this] { onExecuteLoadCsv(); });
    cBtns->addWidget(prevCsvBtn);
    cBtns->addWidget(execCsvBtn);
    cLayout->addLayout(cBtns);
    pageLayout->addWidget(csvCard);
    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *Neo4jToolsDialog::buildSchemaAndIndexesPage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(0, 0, 4, 0);
    pageLayout->setSpacing(12);

    // Index manager card
    auto *idxCard = makeCard(container);
    auto *iLayout = makeCardLayout(idxCard, trText(QStringLiteral("索引管理 (RANGE / TEXT / POINT / FULLTEXT / VECTOR)")));
    auto *iBar = new QHBoxLayout();
    iBar->addStretch(1);
    iBar->addWidget(bindBtn(this, trText(QStringLiteral("预览 SHOW INDEXES")), idxCard, nullptr, [this] { previewShowIndexesCypher(); }));
    iBar->addWidget(bindBtn(this, trText(QStringLiteral("刷新索引")), idxCard, &busyButtons_, [this] { onLoadIndexes(); }));
    iBar->addWidget(bindBtn(this, trText(QStringLiteral("删除选中索引")), idxCard, &busyButtons_, [this] { onExecuteDropSelectedIndex(); }));
    iLayout->addLayout(iBar);
    indexesTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("名称")), trText(QStringLiteral("状态")), trText(QStringLiteral("类型")),
                    trText(QStringLiteral("实体")), trText(QStringLiteral("标签/类型")), trText(QStringLiteral("属性")),
                    trText(QStringLiteral("进度")), trText(QStringLiteral("所属约束"))},
        QVector<int>{140, 80, 90, 70, 120, 120, 65, 110},
        QStringLiteral("neo4jDbaIndexesTable"), idxCard);
    indexesTable_->setMinimumHeight(130);
    iLayout->addWidget(indexesTable_);

    auto *iGrid = new QGridLayout();
    iGrid->setSpacing(8);
    indexKindSelect_ = new Select(idxCard);
    indexKindSelect_->setObjectName(QStringLiteral("neo4jDbaIndexKindSelect"));
    indexKindSelect_->addItem(QStringLiteral("RANGE"), int(Neo4jDbaIndexKind::Range));
    indexKindSelect_->addItem(QStringLiteral("TEXT"), int(Neo4jDbaIndexKind::Text));
    indexKindSelect_->addItem(QStringLiteral("POINT"), int(Neo4jDbaIndexKind::Point));
    indexKindSelect_->addItem(QStringLiteral("FULLTEXT"), int(Neo4jDbaIndexKind::Fulltext));
    indexKindSelect_->addItem(QStringLiteral("VECTOR"), int(Neo4jDbaIndexKind::Vector));
    indexNameInput_ = makeField(QStringLiteral("idx_person_email"), idxCard, {}, QStringLiteral("neo4jDbaIndexNameInput"));
    indexTokenInput_ = makeField(QStringLiteral("Person"), idxCard, QStringLiteral("Person"), QStringLiteral("neo4jDbaIndexTokenInput"));
    indexPropsInput_ = makeField(QStringLiteral("email,name"), idxCard, QStringLiteral("email"), QStringLiteral("neo4jDbaIndexPropsInput"));
    indexVectorDimSpin_ = makeSpin(1, 4096, 1536, idxCard);
    indexVectorSimSelect_ = new Select(idxCard);
    indexVectorSimSelect_->addItem(QStringLiteral("cosine"), QStringLiteral("cosine"));
    indexVectorSimSelect_->addItem(QStringLiteral("euclidean"), QStringLiteral("euclidean"));
    indexRelCheck_ = new CheckBox(trText(QStringLiteral("关系索引")), idxCard);
    indexIfNotExistsCheck_ = new CheckBox(QStringLiteral("IF NOT EXISTS"), idxCard);
    indexIfNotExistsCheck_->setChecked(true);
    addGridPair(iGrid, 0, 0, trText(QStringLiteral("类型")), indexKindSelect_, idxCard);
    addGridPair(iGrid, 0, 2, trText(QStringLiteral("索引名")), indexNameInput_, idxCard);
    addGridPair(iGrid, 1, 0, trText(QStringLiteral("标签/关系(逗号分隔)")), indexTokenInput_, idxCard);
    addGridPair(iGrid, 1, 2, trText(QStringLiteral("属性(逗号分隔)")), indexPropsInput_, idxCard);
    addGridPair(iGrid, 2, 0, trText(QStringLiteral("向量维度")), indexVectorDimSpin_, idxCard);
    addGridPair(iGrid, 2, 2, trText(QStringLiteral("相似度")), indexVectorSimSelect_, idxCard);
    iLayout->addLayout(iGrid);
    auto *iBtns = new QHBoxLayout();
    iBtns->addWidget(indexRelCheck_);
    iBtns->addWidget(indexIfNotExistsCheck_);
    iBtns->addStretch(1);
    iBtns->addWidget(bindBtn(this, trText(QStringLiteral("预览创建索引")), idxCard, nullptr,
                             [this] { previewCreateIndexCypher(); }, QStringLiteral("neo4jDbaPreviewCreateIndexBtn")));
    iBtns->addWidget(bindBtn(this, trText(QStringLiteral("创建索引")), idxCard, &busyButtons_,
                             [this] { onExecuteCreateIndex(); }, {}, true));
    iLayout->addLayout(iBtns);
    pageLayout->addWidget(idxCard);

    // Constraint manager card
    auto *conCard = makeCard(container);
    auto *cLayout = makeCardLayout(conCard, trText(QStringLiteral("约束管理 (UNIQUE / NOT NULL / NODE KEY / RELATIONSHIP KEY)")));
    auto *cBar = new QHBoxLayout();
    cBar->addStretch(1);
    cBar->addWidget(bindBtn(this, trText(QStringLiteral("预览 SHOW CONSTRAINTS")), conCard, nullptr, [this] { previewShowConstraintsCypher(); }));
    cBar->addWidget(bindBtn(this, trText(QStringLiteral("刷新约束")), conCard, &busyButtons_, [this] { onLoadConstraints(); }));
    cBar->addWidget(bindBtn(this, trText(QStringLiteral("删除选中约束")), conCard, &busyButtons_, [this] { onExecuteDropSelectedConstraint(); }));
    cLayout->addLayout(cBar);
    constraintsTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("名称")), trText(QStringLiteral("约束类型")),
                    trText(QStringLiteral("实体")), trText(QStringLiteral("标签/类型")), trText(QStringLiteral("属性"))},
        QVector<int>{170, 140, 80, 140, 180},
        QStringLiteral("neo4jDbaConstraintsTable"), conCard);
    constraintsTable_->setMinimumHeight(120);
    cLayout->addWidget(constraintsTable_);

    auto *cGrid = new QGridLayout();
    cGrid->setSpacing(8);
    constraintKindSelect_ = new Select(conCard);
    constraintKindSelect_->addItem(QStringLiteral("UNIQUE"), int(Neo4jDbaConstraintKind::Unique));
    constraintKindSelect_->addItem(QStringLiteral("NOT NULL"), int(Neo4jDbaConstraintKind::NotNull));
    constraintKindSelect_->addItem(QStringLiteral("NODE KEY"), int(Neo4jDbaConstraintKind::NodeKey));
    constraintKindSelect_->addItem(QStringLiteral("RELATIONSHIP KEY"), int(Neo4jDbaConstraintKind::RelationshipKey));
    constraintNameInput_ = makeField(QStringLiteral("uniq_person_id"), conCard);
    constraintTokenInput_ = makeField(QStringLiteral("Person"), conCard, QStringLiteral("Person"));
    constraintPropsInput_ = makeField(QStringLiteral("id"), conCard, QStringLiteral("id"));
    constraintRelCheck_ = new CheckBox(trText(QStringLiteral("关系约束")), conCard);
    constraintIfNotExistsCheck_ = new CheckBox(QStringLiteral("IF NOT EXISTS"), conCard);
    constraintIfNotExistsCheck_->setChecked(true);
    addGridPair(cGrid, 0, 0, trText(QStringLiteral("类型")), constraintKindSelect_, conCard);
    addGridPair(cGrid, 0, 2, trText(QStringLiteral("约束名")), constraintNameInput_, conCard);
    addGridPair(cGrid, 1, 0, trText(QStringLiteral("标签/关系")), constraintTokenInput_, conCard);
    addGridPair(cGrid, 1, 2, trText(QStringLiteral("属性(逗号分隔)")), constraintPropsInput_, conCard);
    cLayout->addLayout(cGrid);
    auto *cBtns = new QHBoxLayout();
    cBtns->addWidget(constraintRelCheck_);
    cBtns->addWidget(constraintIfNotExistsCheck_);
    cBtns->addStretch(1);
    cBtns->addWidget(bindBtn(this, trText(QStringLiteral("预览创建约束")), conCard, nullptr, [this] { previewCreateConstraintCypher(); }));
    cBtns->addWidget(bindBtn(this, trText(QStringLiteral("创建约束")), conCard, &busyButtons_, [this] { onExecuteCreateConstraint(); }, {}, true));
    cLayout->addLayout(cBtns);
    pageLayout->addWidget(conCard);
    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *Neo4jToolsDialog::buildTransactionsAndPlanPage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(0, 0, 4, 0);
    pageLayout->setSpacing(12);

    // Card 1: EXPLAIN / PROFILE Analyzer
    auto *planCard = makeCard(container);
    auto *pLayout = makeCardLayout(planCard, trText(QStringLiteral("Cypher EXPLAIN / PROFILE 执行计划与瓶颈分析")));
    planCypherInput_ = new MultiLineInput(planCard);
    planCypherInput_->setObjectName(QStringLiteral("neo4jDbaPlanCypherInput"));
    planCypherInput_->setProperty("i18nSkip", true);
    planCypherInput_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    planCypherInput_->setMinimumHeight(82);
    planCypherInput_->setPlainText(QStringLiteral("MATCH (n:Person)-[:KNOWS]->(m) RETURN n, m LIMIT 50"));
    pLayout->addWidget(planCypherInput_);
    auto *pBtns = new QHBoxLayout();
    planSummaryLabel_ = new QLabel(trText(QStringLiteral("尚未分析执行计划")), planCard);
    planSummaryLabel_->setProperty("muted", true);
    pBtns->addWidget(planSummaryLabel_, 1);
    pBtns->addWidget(bindBtn(this, trText(QStringLiteral("预览 EXPLAIN")), planCard, nullptr,
                             [this] { previewExplainCypher(false); }, QStringLiteral("neo4jDbaPreviewExplainBtn")));
    pBtns->addWidget(bindBtn(this, trText(QStringLiteral("运行 EXPLAIN")), planCard, &busyButtons_, [this] { onRunPlan(false); }));
    pBtns->addWidget(bindBtn(this, trText(QStringLiteral("运行 PROFILE")), planCard, &busyButtons_, [this] { onRunPlan(true); }, {}, true));
    pLayout->addLayout(pBtns);
    planFindingsTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("级别")), trText(QStringLiteral("算子/指标")),
                    trText(QStringLiteral("问题诊断")), trText(QStringLiteral("优化建议"))},
        QVector<int>{80, 140, 260, 280},
        QStringLiteral("neo4jDbaPlanFindingsTable"), planCard);
    planFindingsTable_->setMinimumHeight(130);
    pLayout->addWidget(planFindingsTable_);
    pageLayout->addWidget(planCard);

    // Card 2: Active Transactions Monitor
    auto *txCard = makeCard(container);
    auto *tLayout = makeCardLayout(txCard, trText(QStringLiteral("活跃事务监控与终止")));
    auto *tBar = new QHBoxLayout();
    tBar->addStretch(1);
    tBar->addWidget(bindBtn(this, trText(QStringLiteral("预览 SHOW TRANSACTIONS")), txCard, nullptr, [this] { previewShowTransactionsCypher(); }));
    tBar->addWidget(bindBtn(this, trText(QStringLiteral("刷新事务")), txCard, &busyButtons_, [this] { onLoadTransactions(); }));
    tLayout->addLayout(tBar);
    txTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("事务 ID")), trText(QStringLiteral("数据库")), trText(QStringLiteral("用户")),
                    trText(QStringLiteral("状态")), trText(QStringLiteral("耗时")), trText(QStringLiteral("内存")),
                    trText(QStringLiteral("当前查询"))},
        QVector<int>{150, 90, 80, 80, 85, 80, 220},
        QStringLiteral("neo4jDbaTxTable"), txCard);
    txTable_->setMinimumHeight(135);
    connect(txTable_, &QTableWidget::itemSelectionChanged, this, [this] {
        const int r = txTable_->currentRow();
        if (r >= 0 && txTable_->item(r, 0))
            txTerminateIdInput_->setText(txTable_->item(r, 0)->text());
    });
    tLayout->addWidget(txTable_);

    auto *killRow = new QHBoxLayout();
    txTerminateIdInput_ = makeField(QStringLiteral("neo4j-transaction-123"), txCard);
    killRow->addWidget(new QLabel(trText(QStringLiteral("目标事务 ID")), txCard));
    killRow->addWidget(txTerminateIdInput_, 1);
    killRow->addWidget(bindBtn(this, trText(QStringLiteral("预览终止语句")), txCard, nullptr, [this] { previewTerminateTransactionCypher(); }));
    killRow->addWidget(bindBtn(this, trText(QStringLiteral("终止事务")), txCard, &busyButtons_, [this] { onExecuteTerminateTransaction(); }));
    tLayout->addLayout(killRow);
    pageLayout->addWidget(txCard);
    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *Neo4jToolsDialog::buildDatabaseAndOpsPage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(0, 0, 4, 0);
    pageLayout->setSpacing(12);

    // Card 1: Multi-database lifecycle
    auto *dbCard = makeCard(container);
    auto *dLayout = makeCardLayout(dbCard, trText(QStringLiteral("多数据库生命周期管理")));
    auto *dTop = new QHBoxLayout();
    dbNameInput_ = makeField(QStringLiteral("analytics"), dbCard, QStringLiteral("analytics"));
    dTop->addWidget(new QLabel(trText(QStringLiteral("数据库名")), dbCard));
    dTop->addWidget(dbNameInput_, 1);
    dTop->addWidget(bindBtn(this, trText(QStringLiteral("刷新列表")), dbCard, &busyButtons_, [this] { onLoadDatabases(); }));
    dTop->addWidget(bindBtn(this, trText(QStringLiteral("创建")), dbCard, &busyButtons_, [this] { onExecuteDatabaseAction(QStringLiteral("create")); }));
    dTop->addWidget(bindBtn(this, trText(QStringLiteral("启动")), dbCard, &busyButtons_, [this] { onExecuteDatabaseAction(QStringLiteral("start")); }));
    dTop->addWidget(bindBtn(this, trText(QStringLiteral("停止")), dbCard, &busyButtons_, [this] { onExecuteDatabaseAction(QStringLiteral("stop")); }));
    dTop->addWidget(bindBtn(this, trText(QStringLiteral("删除")), dbCard, &busyButtons_, [this] { onExecuteDatabaseAction(QStringLiteral("drop")); }));
    dTop->addWidget(bindBtn(this, trText(QStringLiteral("预览 DDL")), dbCard, nullptr, [this] { previewDatabaseLifecycleCypher(QStringLiteral("create")); }));
    dLayout->addLayout(dTop);
    dbTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("数据库")), trText(QStringLiteral("角色")),
                    trText(QStringLiteral("期望状态")), trText(QStringLiteral("当前状态")),
                    trText(QStringLiteral("默认")), trText(QStringLiteral("Home")), trText(QStringLiteral("错误"))},
        QVector<int>{130, 80, 90, 90, 55, 55, 160},
        QStringLiteral("neo4jDbaDatabasesTable"), dbCard);
    dbTable_->setMinimumHeight(110);
    dLayout->addWidget(dbTable_);
    pageLayout->addWidget(dbCard);

    // Card 2: Server Diagnostics & RBAC
    auto *diagCard = makeCard(container);
    auto *gLayout = makeCardLayout(diagCard, trText(QStringLiteral("组件信息、参数配置、统计诊断与 RBAC")));
    auto *diagRow = new QHBoxLayout();
    settingsFilterInput_ = makeField(QStringLiteral("pagecache"), diagCard, QStringLiteral("pagecache"));
    statsSectionSelect_ = new Select(diagCard);
    statsSectionSelect_->addItem(QStringLiteral("GRAPH COUNTS"), QStringLiteral("GRAPH COUNTS"));
    statsSectionSelect_->addItem(QStringLiteral("QUERIES"), QStringLiteral("QUERIES"));
    statsSectionSelect_->addItem(QStringLiteral("QUERY INVOCATIONS"), QStringLiteral("QUERY INVOCATIONS"));
    diagRow->addWidget(bindBtn(this, trText(QStringLiteral("组件版本")), diagCard, &busyButtons_,
                               [this] { onLoadGenericResult(QStringLiteral("dbms.components"), Neo4jDbaBuildComponentsCypher(), opsResultTable_); }));
    diagRow->addWidget(settingsFilterInput_, 1);
    diagRow->addWidget(bindBtn(this, trText(QStringLiteral("查询参数")), diagCard, &busyButtons_, [this] {
        try { onLoadGenericResult(QStringLiteral("SHOW SETTINGS"), Neo4jDbaBuildShowSettingsCypher(settingsFilterInput_->text()), opsResultTable_); }
        catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
    }));
    diagRow->addWidget(statsSectionSelect_);
    diagRow->addWidget(bindBtn(this, trText(QStringLiteral("读取统计")), diagCard, &busyButtons_, [this] {
        try { onLoadGenericResult(QStringLiteral("db.stats.retrieve"), Neo4jDbaBuildStatsRetrieveCypher(statsSectionSelect_->currentData().toString()), opsResultTable_); }
        catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
    }));
    diagRow->addWidget(bindBtn(this, trText(QStringLiteral("预览诊断")), diagCard, nullptr, [this] { previewDiagnosticsCypher(); }));
    gLayout->addLayout(diagRow);

    auto *rbacRow = new QHBoxLayout();
    rbacUserInput_ = makeField(QStringLiteral("alice"), diagCard, QStringLiteral("alice"));
    rbacRoleInput_ = makeField(QStringLiteral("reader"), diagCard, QStringLiteral("reader"));
    rbacDbInput_ = makeField(QStringLiteral("neo4j"), diagCard, QStringLiteral("neo4j"));
    rbacPrivSelect_ = new Select(diagCard);
    rbacPrivSelect_->addItem(QStringLiteral("READ {*}"), QStringLiteral("READ {*}"));
    rbacPrivSelect_->addItem(QStringLiteral("WRITE"), QStringLiteral("WRITE"));
    rbacPrivSelect_->addItem(QStringLiteral("TRAVERSE"), QStringLiteral("TRAVERSE"));
    rbacPrivSelect_->addItem(QStringLiteral("ACCESS"), QStringLiteral("ACCESS"));
    rbacRow->addWidget(new QLabel(trText(QStringLiteral("用户")), diagCard));
    rbacRow->addWidget(rbacUserInput_);
    rbacRow->addWidget(new QLabel(trText(QStringLiteral("角色")), diagCard));
    rbacRow->addWidget(rbacRoleInput_);
    rbacRow->addWidget(new QLabel(trText(QStringLiteral("库")), diagCard));
    rbacRow->addWidget(rbacDbInput_);
    rbacRow->addWidget(rbacPrivSelect_);
    gLayout->addLayout(rbacRow);
    auto *rbacBtns = new QHBoxLayout();
    rbacBtns->addWidget(bindBtn(this, trText(QStringLiteral("用户列表")), diagCard, &busyButtons_,
                                [this] { onLoadGenericResult(QStringLiteral("SHOW USERS"), Neo4jDbaBuildShowUsersCypher(), opsResultTable_); }));
    rbacBtns->addWidget(bindBtn(this, trText(QStringLiteral("角色列表")), diagCard, &busyButtons_,
                                [this] { onLoadGenericResult(QStringLiteral("SHOW ROLES"), Neo4jDbaBuildShowRolesCypher(), opsResultTable_); }));
    rbacBtns->addStretch(1);
    rbacBtns->addWidget(bindBtn(this, trText(QStringLiteral("授予角色")), diagCard, &busyButtons_, [this] { onExecuteRbacRole(true); }));
    rbacBtns->addWidget(bindBtn(this, trText(QStringLiteral("撤销角色")), diagCard, &busyButtons_, [this] { onExecuteRbacRole(false); }));
    rbacBtns->addWidget(bindBtn(this, trText(QStringLiteral("授权权限")), diagCard, &busyButtons_, [this] { onExecuteRbacPrivilege(true); }));
    rbacBtns->addWidget(bindBtn(this, trText(QStringLiteral("撤回权限")), diagCard, &busyButtons_, [this] { onExecuteRbacPrivilege(false); }));
    rbacBtns->addWidget(bindBtn(this, trText(QStringLiteral("预览 RBAC")), diagCard, nullptr, [this] { previewRbacCypher(); }));
    gLayout->addLayout(rbacBtns);

    opsResultTable_ = makeStyledTable(QStringList{trText(QStringLiteral("结果"))}, QVector<int>{300},
                                      QStringLiteral("neo4jDbaOpsResultTable"), diagCard);
    opsResultTable_->setMinimumHeight(110);
    gLayout->addWidget(opsResultTable_);
    pageLayout->addWidget(diagCard);

    // Card 3: NebulaGraph nGQL Ops
    auto *nebulaCard = makeCard(container);
    auto *nebLayout = makeCardLayout(nebulaCard, trText(QStringLiteral("NebulaGraph nGQL 集群运维")));
    auto *nebRow1 = new QHBoxLayout();
    nebRow1->addWidget(bindBtn(this, QStringLiteral("SHOW SPACES"), nebulaCard, &busyButtons_,
                               [this] { onExecuteNebulaStatement(QStringLiteral("SHOW SPACES"), NebulaDbaBuildShowSpacesNgql()); }));
    nebRow1->addWidget(bindBtn(this, QStringLiteral("SHOW HOSTS"), nebulaCard, &busyButtons_,
                               [this] { onExecuteNebulaStatement(QStringLiteral("SHOW HOSTS"), NebulaDbaBuildShowHostsNgql()); }));
    nebRow1->addWidget(bindBtn(this, QStringLiteral("SHOW SESSIONS"), nebulaCard, &busyButtons_,
                               [this] { onExecuteNebulaStatement(QStringLiteral("SHOW SESSIONS"), NebulaDbaBuildShowSessionsNgql()); }));
    nebRow1->addWidget(bindBtn(this, QStringLiteral("SHOW JOBS"), nebulaCard, &busyButtons_,
                               [this] { onExecuteNebulaStatement(QStringLiteral("SHOW JOBS"), NebulaDbaBuildShowJobsNgql()); }));
    nebRow1->addWidget(bindBtn(this, QStringLiteral("BALANCE DATA"), nebulaCard, &busyButtons_,
                               [this] { onExecuteNebulaStatement(QStringLiteral("BALANCE DATA"), NebulaDbaBuildBalanceDataNgql()); }));
    nebRow1->addStretch(1);
    nebRow1->addWidget(bindBtn(this, trText(QStringLiteral("预览 nGQL")), nebulaCard, nullptr,
                               [this] { previewNebulaOpsNgql(); }, QStringLiteral("neo4jDbaPreviewNebulaBtn")));
    nebLayout->addLayout(nebRow1);

    auto *nebRow2 = new QHBoxLayout();
    nebulaSessionSpin_ = makeSpin(1, 2000000000, 1, nebulaCard);
    nebulaPlanSpin_ = makeSpin(1, 2000000000, 1, nebulaCard);
    nebulaJobSelect_ = new Select(nebulaCard);
    nebulaJobSelect_->addItem(QStringLiteral("COMPACT"), QStringLiteral("COMPACT"));
    nebulaJobSelect_->addItem(QStringLiteral("STATS"), QStringLiteral("STATS"));
    nebulaJobSelect_->addItem(QStringLiteral("FLUSH"), QStringLiteral("FLUSH"));
    nebRow2->addWidget(new QLabel(QStringLiteral("session"), nebulaCard));
    nebRow2->addWidget(nebulaSessionSpin_);
    nebRow2->addWidget(new QLabel(QStringLiteral("plan"), nebulaCard));
    nebRow2->addWidget(nebulaPlanSpin_);
    nebRow2->addWidget(bindBtn(this, QStringLiteral("KILL QUERY"), nebulaCard, &busyButtons_, [this] {
        try { onExecuteNebulaStatement(QStringLiteral("KILL QUERY"), NebulaDbaBuildKillQueryNgql(nebulaSessionSpin_->value(), nebulaPlanSpin_->value())); }
        catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
    }));
    nebRow2->addStretch(1);
    nebRow2->addWidget(nebulaJobSelect_);
    nebRow2->addWidget(bindBtn(this, QStringLiteral("SUBMIT JOB"), nebulaCard, &busyButtons_, [this] {
        try { onExecuteNebulaStatement(QStringLiteral("SUBMIT JOB"), NebulaDbaBuildSubmitJobNgql(nebulaJobSelect_->currentData().toString())); }
        catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
    }));
    nebLayout->addLayout(nebRow2);
    pageLayout->addWidget(nebulaCard);
    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *Neo4jToolsDialog::buildConsoleCard() {
    auto *card = makeCard(this);
    auto *layout = new QVBoxLayout(card);
    layout->setContentsMargins(14, 10, 14, 10);
    layout->setSpacing(6);
    auto *header = new QHBoxLayout();
    auto *title = new QLabel(trText(QStringLiteral("Cypher / nGQL 预览与执行日志")), card);
    applyRelativeFont(title, 0, true);
    auto *copyBtn = makeActionBtn(trText(QStringLiteral("复制")), card, nullptr);
    auto *clearBtn = makeActionBtn(trText(QStringLiteral("清空")), card, nullptr);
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
    consoleOutput_->setObjectName(QStringLiteral("neo4jDbaConsole"));
    consoleOutput_->setReadOnly(true);
    consoleOutput_->setProperty("i18nSkip", true);
    consoleOutput_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    layout->addWidget(consoleOutput_, 1);
    return card;
}

QWidget *Neo4jToolsDialog::buildFooterBar() {
    auto *bar = new QWidget(this);
    auto *layout = new QHBoxLayout(bar);
    layout->setContentsMargins(2, 0, 2, 0);
    layout->setSpacing(8);
    footerStatus_ = new SingleLineStatusLabel(bar);
    footerStatus_->setObjectName(QStringLiteral("neo4jDbaStatusLabel"));
    footerStatus_->setProperty("i18nSkip", true);
    cancelBtn_ = makeActionBtn(trText(QStringLiteral("取消任务")), bar, nullptr);
    cancelBtn_->setEnabled(false);
    closeBtn_ = makeActionBtn(trText(QStringLiteral("关闭")), bar, nullptr);
    connect(cancelBtn_, &PushButton::clicked, this, [this] { cancelActiveTask(); });
    connect(closeBtn_, &PushButton::clicked, this, &QDialog::close);
    layout->addWidget(footerStatus_, 1);
    layout->addWidget(cancelBtn_);
    layout->addWidget(closeBtn_);
    return bar;
}

void Neo4jToolsDialog::refreshThemeStyles() {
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

void Neo4jToolsDialog::switchToPage(int index) {
    if (sidebar_ && pages_ && index >= 0 && index < pages_->count()) {
        sidebar_->setCurrentRow(index);
        pages_->setCurrentIndex(index);
    }
}

int Neo4jToolsDialog::currentPageIndex() const { return pages_ ? pages_->currentIndex() : -1; }
QString Neo4jToolsDialog::consoleText() const { return consoleOutput_ ? consoleOutput_->toPlainText() : QString{}; }

void Neo4jToolsDialog::setCrudFormValues(const QString &label, const QString &keyProperty,
                                         const QString &keyValueJson, const QString &propertiesJson, int modeIndex) {
    if (nodeLabelInput_) nodeLabelInput_->setText(label);
    if (nodeKeyPropInput_) nodeKeyPropInput_->setText(keyProperty);
    if (nodeKeyValInput_) nodeKeyValInput_->setText(keyValueJson);
    if (nodePropsInput_) nodePropsInput_->setText(propertiesJson);
    if (nodeModeSelect_ && modeIndex >= 0 && modeIndex < nodeModeSelect_->count())
        nodeModeSelect_->setCurrentIndex(modeIndex);
}

void Neo4jToolsDialog::setSchemaFormValues(const QString &name, const QString &token,
                                           const QString &propertiesCsv, int kindIndex, bool relationship) {
    if (indexNameInput_) indexNameInput_->setText(name);
    if (indexTokenInput_) indexTokenInput_->setText(token);
    if (indexPropsInput_) indexPropsInput_->setText(propertiesCsv);
    if (indexKindSelect_ && kindIndex >= 0 && kindIndex < indexKindSelect_->count())
        indexKindSelect_->setCurrentIndex(kindIndex);
    if (indexRelCheck_) indexRelCheck_->setChecked(relationship);
}

void Neo4jToolsDialog::setPlanCypher(const QString &cypher) {
    if (planCypherInput_) planCypherInput_->setPlainText(cypher);
}

void Neo4jToolsDialog::appendConsole(const QString &text) {
    if (!consoleOutput_)
        return;
    if (!consoleOutput_->toPlainText().isEmpty())
        consoleOutput_->appendPlainText(QString{});
    consoleOutput_->appendPlainText(text);
}

void Neo4jToolsDialog::setStatusMessage(const QString &text, const QString &tone) {
    if (footerStatus_) {
        footerStatus_->setText(text);
        setStatusLabelTone(footerStatus_, tone);
    }
}

void Neo4jToolsDialog::setHeaderBadge(const QString &text, const QString &kind) {
    if (!statusBadge_)
        return;
    statusBadge_->setText(text);
    statusBadge_->setProperty("badgeKind", kind);
    if (auto *st = statusBadge_->style()) {
        st->unpolish(statusBadge_);
        st->polish(statusBadge_);
    }
}

void Neo4jToolsDialog::setBusy(bool busy, const QString &message) {
    busy_ = busy;
    if (cancelBtn_)
        cancelBtn_->setEnabled(busy);
    for (int i = 0; i < int(busyButtons_.size()); ++i) {
        if (busyButtons_.at(i))
            busyButtons_.at(i)->setEnabled(!busy);
    }
    if (busy) {
        setHeaderBadge(trText(QStringLiteral("执行中")), QStringLiteral("warning"));
        if (!message.isEmpty())
            setStatusMessage(message);
    }
}

void Neo4jToolsDialog::cancelActiveTask() {
    if (activeCancel_) {
        activeCancel_->store(true);
        setStatusMessage(trText(QStringLiteral("正在取消任务")), QStringLiteral("warning"));
    }
}

void Neo4jToolsDialog::startWorker(
    const QString &taskLabel,
    std::function<void(const Cancellation &, QPointer<Neo4jToolsDialog>)> task) {
    if (busy_) {
        setStatusMessage(trText(QStringLiteral("已有后台任务正在运行")), QStringLiteral("warning"));
        return;
    }
    activeCancel_ = cancellation();
    const Cancellation cancel = activeCancel_;
    QPointer<Neo4jToolsDialog> self(this);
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

void Neo4jToolsDialog::finishWorkerWithError(const QString &error) {
    appendConsole(error);
    setHeaderBadge(trText(QStringLiteral("失败")), QStringLiteral("danger"));
    setStatusMessage(error, QStringLiteral("danger"));
    setBusy(false);
}

void Neo4jToolsDialog::runCypherTask(const QString &taskLabel,
                                     const QString &database,
                                     const QString &title,
                                     const QString &statement,
                                     int maxRows,
                                     std::function<void(const QueryResult &)> onSuccess) {
    appendConsole(QStringLiteral("// %1\n%2").arg(title, statement));
    const ConnectionProfile prof = profile_;
    const QueryLimits limits{std::max(1, std::min(maxRows, 500)), 4 * 1024 * 1024, 32768};
    startWorker(taskLabel, [prof, database, statement, limits, onSuccess = std::move(onSuccess)](
                               const Cancellation &cancel, QPointer<Neo4jToolsDialog> self) mutable {
        const QueryResult res = Neo4jDbaExecuteCypher(prof, database, statement, cancel, limits);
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

void Neo4jToolsDialog::previewStatement(const QString &title,
                                        const QString &statement,
                                        const QString &statusMsg) {
    appendConsole(QStringLiteral("// %1\n%2").arg(title, statement));
    setStatusMessage(statusMsg);
}

QString Neo4jToolsDialog::activeDatabase(const QString &fallback) const {
    return profile_.database.trimmed().isEmpty() ? fallback : profile_.database.trimmed();
}

Neo4jDbaNodeCrudOptions Neo4jToolsDialog::currentNodeCrudOptions() const {
    Neo4jDbaNodeCrudOptions o;
    o.label = nodeLabelInput_ ? nodeLabelInput_->text() : QString{};
    o.keyProperty = nodeKeyPropInput_ ? nodeKeyPropInput_->text() : QString{};
    o.keyValueJson = nodeKeyValInput_ ? nodeKeyValInput_->text() : QString{};
    o.propertiesJson = nodePropsInput_ ? nodePropsInput_->text() : QString{};
    o.mode = static_cast<Neo4jDbaNodeWriteMode>(nodeModeSelect_ ? nodeModeSelect_->currentData().toInt() : 1);
    return o;
}

Neo4jDbaRelCrudOptions Neo4jToolsDialog::currentRelCrudOptions() const {
    Neo4jDbaRelCrudOptions o;
    o.fromLabel = relFromLabelInput_ ? relFromLabelInput_->text() : QString{};
    o.fromKeyProperty = relFromKeyInput_ ? relFromKeyInput_->text() : QString{};
    o.fromKeyValueJson = relFromValInput_ ? relFromValInput_->text() : QString{};
    o.relationshipType = relTypeInput_ ? relTypeInput_->text() : QString{};
    o.toLabel = relToLabelInput_ ? relToLabelInput_->text() : QString{};
    o.toKeyProperty = relToKeyInput_ ? relToKeyInput_->text() : QString{};
    o.toKeyValueJson = relToValInput_ ? relToValInput_->text() : QString{};
    o.propertiesJson = relPropsInput_ ? relPropsInput_->text() : QString{};
    o.mode = static_cast<Neo4jDbaRelWriteMode>(relModeSelect_ ? relModeSelect_->currentData().toInt() : 1);
    return o;
}

Neo4jDbaCsvImportOptions Neo4jToolsDialog::currentCsvImportOptions() const {
    Neo4jDbaCsvImportOptions o;
    o.csvUrl = csvUrlInput_ ? csvUrlInput_->text() : QString{};
    o.label = csvLabelInput_ ? csvLabelInput_->text() : QString{};
    o.fieldMappingJson = csvMappingInput_ ? csvMappingInput_->text() : QString{};
    o.mergeKeyProperty = csvMergeKeyInput_ ? csvMergeKeyInput_->text() : QString{};
    o.batchSize = csvBatchSpin_ ? csvBatchSpin_->value() : 1000;
    o.withHeaders = csvHeadersCheck_ && csvHeadersCheck_->isChecked();
    o.useMerge = csvMergeCheck_ && csvMergeCheck_->isChecked();
    return o;
}

Neo4jDbaIndexSpec Neo4jToolsDialog::currentIndexSpec() const {
    Neo4jDbaIndexSpec s;
    s.kind = static_cast<Neo4jDbaIndexKind>(indexKindSelect_ ? indexKindSelect_->currentData().toInt() : 0);
    s.isRelationship = indexRelCheck_ && indexRelCheck_->isChecked();
    s.ifNotExists = indexIfNotExistsCheck_ && indexIfNotExistsCheck_->isChecked();
    s.name = indexNameInput_ ? indexNameInput_->text() : QString{};
    s.tokens = splitCsvList(indexTokenInput_ ? indexTokenInput_->text() : QString{});
    s.properties = splitCsvList(indexPropsInput_ ? indexPropsInput_->text() : QString{});
    s.vectorDimensions = indexVectorDimSpin_ ? indexVectorDimSpin_->value() : 1536;
    s.vectorSimilarity = indexVectorSimSelect_ ? indexVectorSimSelect_->currentData().toString() : QStringLiteral("cosine");
    return s;
}

Neo4jDbaConstraintSpec Neo4jToolsDialog::currentConstraintSpec() const {
    Neo4jDbaConstraintSpec s;
    s.kind = static_cast<Neo4jDbaConstraintKind>(constraintKindSelect_ ? constraintKindSelect_->currentData().toInt() : 0);
    s.isRelationship = constraintRelCheck_ && constraintRelCheck_->isChecked();
    s.ifNotExists = constraintIfNotExistsCheck_ && constraintIfNotExistsCheck_->isChecked();
    s.name = constraintNameInput_ ? constraintNameInput_->text() : QString{};
    s.token = constraintTokenInput_ ? constraintTokenInput_->text() : QString{};
    s.properties = splitCsvList(constraintPropsInput_ ? constraintPropsInput_->text() : QString{});
    return s;
}

// Preview hooks
void Neo4jToolsDialog::previewSchemaOverviewCypher() {
    const QString text = QStringLiteral("%1;\n%2;\n%3;\n%4;")
                             .arg(Neo4jDbaBuildListLabelsCypher(),
                                  Neo4jDbaBuildListRelationshipTypesCypher(),
                                  Neo4jDbaBuildListPropertyKeysCypher(),
                                  Neo4jDbaBuildSchemaVisualizationCypher());
    previewStatement(QStringLiteral("Schema overview"), text, trText(QStringLiteral("已生成 Schema 概览查询预览")));
}
void Neo4jToolsDialog::previewNodeCrudCypher() {
    try { previewStatement(QStringLiteral("Node CRUD"), Neo4jDbaBuildNodeCrudCypher(currentNodeCrudOptions()), trText(QStringLiteral("已生成节点 Cypher 预览"))); }
    catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void Neo4jToolsDialog::previewRelCrudCypher() {
    try { previewStatement(QStringLiteral("Relationship CRUD"), Neo4jDbaBuildRelCrudCypher(currentRelCrudOptions()), trText(QStringLiteral("已生成关系 Cypher 预览"))); }
    catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void Neo4jToolsDialog::previewLoadCsvCypher() {
    try { previewStatement(QStringLiteral("LOAD CSV"), Neo4jDbaBuildLoadCsvCypher(currentCsvImportOptions()), trText(QStringLiteral("已生成 LOAD CSV 导入语句预览"))); }
    catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void Neo4jToolsDialog::previewShowIndexesCypher() {
    previewStatement(QStringLiteral("SHOW INDEXES"), Neo4jDbaBuildShowIndexesCypher(), trText(QStringLiteral("已生成 SHOW INDEXES 预览")));
}
void Neo4jToolsDialog::previewCreateIndexCypher() {
    try { previewStatement(QStringLiteral("CREATE INDEX"), Neo4jDbaBuildCreateIndexCypher(currentIndexSpec()), trText(QStringLiteral("已生成创建索引 DDL 预览"))); }
    catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void Neo4jToolsDialog::previewShowConstraintsCypher() {
    previewStatement(QStringLiteral("SHOW CONSTRAINTS"), Neo4jDbaBuildShowConstraintsCypher(), trText(QStringLiteral("已生成 SHOW CONSTRAINTS 预览")));
}
void Neo4jToolsDialog::previewCreateConstraintCypher() {
    try { previewStatement(QStringLiteral("CREATE CONSTRAINT"), Neo4jDbaBuildCreateConstraintCypher(currentConstraintSpec()), trText(QStringLiteral("已生成创建约束 DDL 预览"))); }
    catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void Neo4jToolsDialog::previewExplainCypher(bool profile) {
    try { previewStatement(profile ? QStringLiteral("PROFILE") : QStringLiteral("EXPLAIN"), Neo4jDbaBuildExplainCypher(planCypherInput_->toPlainText(), profile), trText(QStringLiteral("已生成执行计划语句预览"))); }
    catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void Neo4jToolsDialog::previewShowTransactionsCypher() {
    previewStatement(QStringLiteral("SHOW TRANSACTIONS"), Neo4jDbaBuildShowTransactionsCypher(), trText(QStringLiteral("已生成 SHOW TRANSACTIONS 预览")));
}
void Neo4jToolsDialog::previewTerminateTransactionCypher() {
    try { previewStatement(QStringLiteral("TERMINATE TRANSACTIONS"), Neo4jDbaBuildTerminateTransactionCypher(txTerminateIdInput_->text()), trText(QStringLiteral("已生成终止事务语句预览"))); }
    catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void Neo4jToolsDialog::previewDatabaseLifecycleCypher(const QString &action) {
    try {
        const QString name = dbNameInput_->text();
        QString stmt;
        if (action == QStringLiteral("start")) stmt = Neo4jDbaBuildStartDatabaseCypher(name);
        else if (action == QStringLiteral("stop")) stmt = Neo4jDbaBuildStopDatabaseCypher(name);
        else if (action == QStringLiteral("drop")) stmt = Neo4jDbaBuildDropDatabaseCypher(name);
        else stmt = Neo4jDbaBuildCreateDatabaseCypher(name);
        previewStatement(QStringLiteral("Database lifecycle"), stmt, trText(QStringLiteral("已生成数据库管理 DDL 预览")));
    } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void Neo4jToolsDialog::previewDiagnosticsCypher() {
    try {
        const QString text = QStringLiteral("%1;\n%2;\n%3;")
                                 .arg(Neo4jDbaBuildComponentsCypher(),
                                      Neo4jDbaBuildShowSettingsCypher(settingsFilterInput_->text()),
                                      Neo4jDbaBuildStatsRetrieveCypher(statsSectionSelect_->currentData().toString()));
        previewStatement(QStringLiteral("Diagnostics"), text, trText(QStringLiteral("已生成诊断查询预览")));
    } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void Neo4jToolsDialog::previewRbacCypher() {
    try {
        const QString text = QStringLiteral("%1;\n%2;\n%3;\n%4;")
                                 .arg(Neo4jDbaBuildShowUsersCypher(),
                                      Neo4jDbaBuildShowRolesCypher(),
                                      Neo4jDbaBuildRoleAssignmentCypher(true, rbacRoleInput_->text(), rbacUserInput_->text()),
                                      Neo4jDbaBuildPrivilegeCypher(true, rbacPrivSelect_->currentData().toString(),
                                                                   rbacDbInput_->text(), rbacRoleInput_->text()));
        previewStatement(QStringLiteral("RBAC"), text, trText(QStringLiteral("已生成用户与角色 RBAC 预览")));
    } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void Neo4jToolsDialog::previewNebulaOpsNgql() {
    try {
        const QString text = QStringLiteral("%1\n%2\n%3\n%4\n%5\n%6\n%7")
                                 .arg(NebulaDbaBuildShowSpacesNgql(),
                                      NebulaDbaBuildShowHostsNgql(),
                                      NebulaDbaBuildShowSessionsNgql(),
                                      NebulaDbaBuildShowJobsNgql(),
                                      NebulaDbaBuildKillQueryNgql(nebulaSessionSpin_->value(), nebulaPlanSpin_->value()),
                                      NebulaDbaBuildSubmitJobNgql(nebulaJobSelect_->currentData().toString()),
                                      NebulaDbaBuildBalanceDataNgql());
        previewStatement(QStringLiteral("NebulaGraph nGQL"), text, trText(QStringLiteral("已生成 NebulaGraph nGQL 运维预览")));
    } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}

// Execution handlers
namespace {
QString buildDbLifecycleStmt(const QString &action, const QString &name) {
    if (action == QStringLiteral("start")) return Neo4jDbaBuildStartDatabaseCypher(name);
    if (action == QStringLiteral("stop")) return Neo4jDbaBuildStopDatabaseCypher(name);
    if (action == QStringLiteral("drop")) return Neo4jDbaBuildDropDatabaseCypher(name);
    return Neo4jDbaBuildCreateDatabaseCypher(name);
}
} // namespace

void Neo4jToolsDialog::onLoadSchemaTable(const QString &title, const QString &cypher) {
    runCypherTask(trText(QStringLiteral("正在读取 Schema 信息")), activeDatabase(), title, cypher, 500,
                  [this](const QueryResult &res) {
        populateGenericTable(schemaTable_, res);
        setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
        setStatusMessage(formatResultSummary(res));
    });
}
void Neo4jToolsDialog::onExecuteNodeCrud() {
    try { runCypherTask(trText(QStringLiteral("正在执行节点操作")), activeDatabase(), QStringLiteral("Node CRUD"),
                        Neo4jDbaBuildNodeCrudCypher(currentNodeCrudOptions()), 50,
                        [this](const QueryResult &res) { appendConsole(formatResultSummary(res)); setHeaderBadge(trText(QStringLiteral("完成")), QStringLiteral("success")); setStatusMessage(formatResultSummary(res)); }); }
    catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void Neo4jToolsDialog::onExecuteRelCrud() {
    try { runCypherTask(trText(QStringLiteral("正在执行关系操作")), activeDatabase(), QStringLiteral("Relationship CRUD"),
                        Neo4jDbaBuildRelCrudCypher(currentRelCrudOptions()), 50,
                        [this](const QueryResult &res) { appendConsole(formatResultSummary(res)); setHeaderBadge(trText(QStringLiteral("完成")), QStringLiteral("success")); setStatusMessage(formatResultSummary(res)); }); }
    catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void Neo4jToolsDialog::onExecuteLoadCsv() {
    try { runCypherTask(trText(QStringLiteral("正在执行 LOAD CSV 导入")), activeDatabase(), QStringLiteral("LOAD CSV"),
                        Neo4jDbaBuildLoadCsvCypher(currentCsvImportOptions()), 50,
                        [this](const QueryResult &res) { appendConsole(formatResultSummary(res)); setHeaderBadge(trText(QStringLiteral("完成")), QStringLiteral("success")); setStatusMessage(formatResultSummary(res)); }); }
    catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void Neo4jToolsDialog::onLoadIndexes() {
    runCypherTask(trText(QStringLiteral("正在读取索引列表")), activeDatabase(), QStringLiteral("SHOW INDEXES"),
                  Neo4jDbaBuildShowIndexesCypher(), 500, [this](const QueryResult &res) {
        const auto items = Neo4jDbaParseIndexes(res); populateIndexesTable(items);
        setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
        setStatusMessage(trText(QStringLiteral("已加载 %1 个索引")).arg(int(items.size())));
    });
}
void Neo4jToolsDialog::onExecuteCreateIndex() {
    try { runCypherTask(trText(QStringLiteral("正在创建索引")), activeDatabase(), QStringLiteral("CREATE INDEX"),
                        Neo4jDbaBuildCreateIndexCypher(currentIndexSpec()), 10,
                        [this](const QueryResult &res) { appendConsole(formatResultSummary(res)); setHeaderBadge(trText(QStringLiteral("完成")), QStringLiteral("success")); setStatusMessage(trText(QStringLiteral("索引创建命令已执行"))); }); }
    catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void Neo4jToolsDialog::onExecuteDropSelectedIndex() {
    const int row = indexesTable_ ? indexesTable_->currentRow() : -1;
    if (row < 0 || !indexesTable_->item(row, 0)) { setStatusMessage(trText(QStringLiteral("请先在表格中选择要删除的索引")), QStringLiteral("warning")); return; }
    try { const QString name = indexesTable_->item(row, 0)->text();
          runCypherTask(trText(QStringLiteral("正在删除索引")), activeDatabase(), QStringLiteral("DROP INDEX"), Neo4jDbaBuildDropIndexCypher(name), 10,
                        [this, name](const QueryResult &res) { appendConsole(formatResultSummary(res)); setHeaderBadge(trText(QStringLiteral("完成")), QStringLiteral("success")); setStatusMessage(trText(QStringLiteral("已执行删除索引：%1")).arg(name)); }); }
    catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void Neo4jToolsDialog::onLoadConstraints() {
    runCypherTask(trText(QStringLiteral("正在读取约束列表")), activeDatabase(), QStringLiteral("SHOW CONSTRAINTS"),
                  Neo4jDbaBuildShowConstraintsCypher(), 500, [this](const QueryResult &res) {
        const auto items = Neo4jDbaParseConstraints(res); populateConstraintsTable(items);
        setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
        setStatusMessage(trText(QStringLiteral("已加载 %1 个约束")).arg(int(items.size())));
    });
}
void Neo4jToolsDialog::onExecuteCreateConstraint() {
    try { runCypherTask(trText(QStringLiteral("正在创建约束")), activeDatabase(), QStringLiteral("CREATE CONSTRAINT"),
                        Neo4jDbaBuildCreateConstraintCypher(currentConstraintSpec()), 10,
                        [this](const QueryResult &res) { appendConsole(formatResultSummary(res)); setHeaderBadge(trText(QStringLiteral("完成")), QStringLiteral("success")); setStatusMessage(trText(QStringLiteral("约束创建命令已执行"))); }); }
    catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void Neo4jToolsDialog::onExecuteDropSelectedConstraint() {
    const int row = constraintsTable_ ? constraintsTable_->currentRow() : -1;
    if (row < 0 || !constraintsTable_->item(row, 0)) { setStatusMessage(trText(QStringLiteral("请先在表格中选择要删除的约束")), QStringLiteral("warning")); return; }
    try { const QString name = constraintsTable_->item(row, 0)->text();
          runCypherTask(trText(QStringLiteral("正在删除约束")), activeDatabase(), QStringLiteral("DROP CONSTRAINT"), Neo4jDbaBuildDropConstraintCypher(name), 10,
                        [this, name](const QueryResult &res) { appendConsole(formatResultSummary(res)); setHeaderBadge(trText(QStringLiteral("完成")), QStringLiteral("success")); setStatusMessage(trText(QStringLiteral("已执行删除约束：%1")).arg(name)); }); }
    catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void Neo4jToolsDialog::onRunPlan(bool profile) {
    try { runCypherTask(profile ? trText(QStringLiteral("正在执行 PROFILE")) : trText(QStringLiteral("正在执行 EXPLAIN")),
                        activeDatabase(), profile ? QStringLiteral("PROFILE") : QStringLiteral("EXPLAIN"),
                        Neo4jDbaBuildExplainCypher(planCypherInput_->toPlainText(), profile), 200,
                        [this](const QueryResult &res) { displayPlanAnalysis(analyzeNeo4jQueryPlan(res)); setHeaderBadge(trText(QStringLiteral("完成")), QStringLiteral("success")); }); }
    catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void Neo4jToolsDialog::onLoadTransactions() {
    runCypherTask(trText(QStringLiteral("正在读取活跃事务")), QStringLiteral("system"), QStringLiteral("SHOW TRANSACTIONS"),
                  Neo4jDbaBuildShowTransactionsCypher(), 200, [this](const QueryResult &res) {
        const auto items = Neo4jDbaParseTransactions(res); populateTransactionsTable(items);
        setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
        setStatusMessage(trText(QStringLiteral("已加载 %1 个活跃事务")).arg(int(items.size())));
    });
}
void Neo4jToolsDialog::onExecuteTerminateTransaction() {
    try { const QString id = txTerminateIdInput_->text();
          runCypherTask(trText(QStringLiteral("正在终止事务")), QStringLiteral("system"), QStringLiteral("TERMINATE TRANSACTIONS"),
                        Neo4jDbaBuildTerminateTransactionCypher(id), 10,
                        [this, id](const QueryResult &res) { appendConsole(formatResultSummary(res)); setHeaderBadge(trText(QStringLiteral("完成")), QStringLiteral("success")); setStatusMessage(trText(QStringLiteral("已发送终止事务指令：%1")).arg(id.trimmed())); }); }
    catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void Neo4jToolsDialog::onLoadDatabases() {
    runCypherTask(trText(QStringLiteral("正在读取数据库列表")), QStringLiteral("system"), QStringLiteral("SHOW DATABASES"),
                  Neo4jDbaBuildShowDatabasesCypher(), 200, [this](const QueryResult &res) {
        const auto items = Neo4jDbaParseDatabases(res); populateDatabasesTable(items);
        setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success"));
        setStatusMessage(trText(QStringLiteral("已加载 %1 个数据库")).arg(int(items.size())));
    });
}
void Neo4jToolsDialog::onExecuteDatabaseAction(const QString &action) {
    try { runCypherTask(trText(QStringLiteral("正在执行数据库管理操作")), QStringLiteral("system"), QStringLiteral("Database DDL"),
                        buildDbLifecycleStmt(action, dbNameInput_->text()), 10,
                        [this](const QueryResult &res) { appendConsole(formatResultSummary(res)); setHeaderBadge(trText(QStringLiteral("完成")), QStringLiteral("success")); setStatusMessage(formatResultSummary(res)); }); }
    catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void Neo4jToolsDialog::onLoadGenericResult(const QString &title, const QString &statement, QTableWidget *table) {
    runCypherTask(trText(QStringLiteral("正在查询运维信息")), QStringLiteral("system"), title, statement, 500,
                  [this, table](const QueryResult &res) { populateGenericTable(table, res); setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success")); setStatusMessage(formatResultSummary(res)); });
}
void Neo4jToolsDialog::onExecuteRbacRole(bool grant) {
    try { runCypherTask(trText(QStringLiteral("正在更新角色授权")), QStringLiteral("system"),
                        grant ? QStringLiteral("GRANT ROLE") : QStringLiteral("REVOKE ROLE"),
                        Neo4jDbaBuildRoleAssignmentCypher(grant, rbacRoleInput_->text(), rbacUserInput_->text()), 10,
                        [this](const QueryResult &res) { appendConsole(formatResultSummary(res)); setHeaderBadge(trText(QStringLiteral("完成")), QStringLiteral("success")); setStatusMessage(formatResultSummary(res)); }); }
    catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void Neo4jToolsDialog::onExecuteRbacPrivilege(bool grant) {
    try { runCypherTask(trText(QStringLiteral("正在更新图权限")), QStringLiteral("system"),
                        grant ? QStringLiteral("GRANT PRIVILEGE") : QStringLiteral("REVOKE PRIVILEGE"),
                        Neo4jDbaBuildPrivilegeCypher(grant, rbacPrivSelect_->currentData().toString(), rbacDbInput_->text(), rbacRoleInput_->text()), 10,
                        [this](const QueryResult &res) { appendConsole(formatResultSummary(res)); setHeaderBadge(trText(QStringLiteral("完成")), QStringLiteral("success")); setStatusMessage(formatResultSummary(res)); }); }
    catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void Neo4jToolsDialog::onExecuteNebulaStatement(const QString &title, const QString &ngql) {
    runCypherTask(trText(QStringLiteral("正在执行 NebulaGraph nGQL")), activeDatabase(QString{}), title, ngql, 500,
                  [this](const QueryResult &res) { populateGenericTable(opsResultTable_, res); setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success")); setStatusMessage(formatResultSummary(res)); });
}

// Table populators
void Neo4jToolsDialog::populateGenericTable(QTableWidget *table, const QueryResult &result) {
    if (!table)
        return;
    const int cols = std::max(1, int(result.columns.size()));
    table->clear();
    table->setColumnCount(cols);
    if (!result.columns.isEmpty())
        table->setHorizontalHeaderLabels(result.columns);
    else
        table->setHorizontalHeaderLabels(QStringList{trText(QStringLiteral("结果"))});
    table->setRowCount(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        QStringList values;
        for (int c = 0; c < int(row.size()); ++c)
            values.append(row.at(c).toString());
        setRowValues(table, r, values);
    }
}
void Neo4jToolsDialog::populateIndexesTable(const QVector<Neo4jDbaIndexEntry> &items) {
    indexesTable_->setRowCount(int(items.size()));
    for (int r = 0; r < int(items.size()); ++r) {
        const auto &e = items.at(r);
        setRowValues(indexesTable_, r, QStringList{
            e.name, e.state, e.type, e.entityType, e.labelsOrTypes, e.properties,
            QStringLiteral("%1%").arg(QString::number(e.populationPercent, 'f', 1)), e.owningConstraint
        });
    }
}
void Neo4jToolsDialog::populateConstraintsTable(const QVector<Neo4jDbaConstraintEntry> &items) {
    constraintsTable_->setRowCount(int(items.size()));
    for (int r = 0; r < int(items.size()); ++r) {
        const auto &e = items.at(r);
        setRowValues(constraintsTable_, r, QStringList{e.name, e.type, e.entityType, e.labelsOrTypes, e.properties});
    }
}
void Neo4jToolsDialog::populateTransactionsTable(const QVector<Neo4jDbaTransactionEntry> &items) {
    txTable_->setRowCount(int(items.size()));
    for (int r = 0; r < int(items.size()); ++r) {
        const auto &e = items.at(r);
        setRowValues(txTable_, r, QStringList{
            e.transactionId, e.database, e.username, e.status, e.elapsedTime,
            formatBytes(e.allocatedBytes), e.currentQuery
        });
    }
}
void Neo4jToolsDialog::populateDatabasesTable(const QVector<Neo4jDbaDatabaseEntry> &items) {
    dbTable_->setRowCount(int(items.size()));
    for (int r = 0; r < int(items.size()); ++r) {
        const auto &e = items.at(r);
        setRowValues(dbTable_, r, QStringList{
            e.name, e.role, e.requestedStatus, e.currentStatus,
            e.isDefault ? trText(QStringLiteral("是")) : trText(QStringLiteral("否")),
            e.isHome ? trText(QStringLiteral("是")) : trText(QStringLiteral("否")),
            e.error
        });
    }
}
void Neo4jToolsDialog::displayPlanAnalysis(const Neo4jDbaPlanAnalysis &analysis) {
    if (planSummaryLabel_)
        planSummaryLabel_->setText(analysis.summary);
    planFindingsTable_->setRowCount(int(analysis.findings.size()));
    for (int r = 0; r < int(analysis.findings.size()); ++r) {
        const auto &f = analysis.findings.at(r);
        setRowValues(planFindingsTable_, r, QStringList{f.severity, f.operatorName, f.issue, f.recommendation});
    }
    appendConsole(analysis.summary);
    setStatusMessage(analysis.summary);
}

} // namespace quesail::ui
