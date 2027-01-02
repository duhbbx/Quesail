// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "partition_ops_pane.hpp"
#include "editor.hpp"
#include "message_dialog.hpp"
#include "navigation_partition_actions.hpp"
#include "quesail/database.hpp"
#include "quesail/database_scope.hpp"
#include "quesail/i18n.hpp"
#include "quesail/ui_theme.hpp"
#include "table_auto_fit.hpp"

#include <QApplication>
#include <QClipboard>
#include <QFrame>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLocale>
#include <QMetaObject>
#include <QPointer>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QSplitter>
#include <QThread>
#include <QToolButton>
#include <QVBoxLayout>
#include <algorithm>

namespace quesail::ui {
namespace {

constexpr int kColCheck = 0;
constexpr int kColName = 1;
constexpr int kColOrdinal = 2;
constexpr int kColBound = 3;
constexpr int kColSub = 4;
constexpr int kColStorage = 5;
constexpr int kColRows = 6;
constexpr int kColData = 7;
constexpr int kColIndex = 8;
constexpr int kColShare = 9;
constexpr int kColComment = 10;

QString formatBytesReadablePane(qint64 bytes) {
    if (bytes < 0)
        return QStringLiteral("-");
    if (bytes < 1024)
        return QStringLiteral("%1 B").arg(bytes);
    if (bytes < 1024LL * 1024)
        return QStringLiteral("%1 KB").arg(double(bytes) / 1024.0, 0, 'f', 1);
    if (bytes < 1024LL * 1024 * 1024)
        return QStringLiteral("%1 MB").arg(double(bytes) / (1024.0 * 1024.0), 0, 'f', 1);
    return QStringLiteral("%1 GB").arg(double(bytes) / (1024.0 * 1024.0 * 1024.0), 0, 'f', 2);
}

QWidget* formRow(const QString& labelText, QWidget* field, QWidget* parent) {
    auto* row = new QWidget(parent);
    auto* layout = new QHBoxLayout(row);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(8);
    auto* lbl = new QLabel(labelText, row);
    lbl->setFixedWidth(100);
    lbl->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    layout->addWidget(lbl);
    layout->addWidget(field, 1);
    return row;
}

QFrame* makeSummaryCard(const QString& objName, const QString& caption, QLabel** valOut, QWidget* parent) {
    auto* card = new QFrame(parent);
    card->setObjectName(objName);
    auto* lay = new QVBoxLayout(card);
    lay->setContentsMargins(10, 6, 10, 6);
    lay->setSpacing(2);
    auto* cap = new QLabel(caption, card);
    cap->setProperty("role", QStringLiteral("caption"));
    auto* val = new QLabel(QStringLiteral("-"), card);
    applyRelativeFont(val, 1, true);
    lay->addWidget(cap);
    lay->addWidget(val);
    if (valOut)
        *valOut = val;
    return card;
}

bool isDestructiveOp(PartitionOpKind op) {
    return op == PartitionOpKind::Drop || op == PartitionOpKind::Truncate ||
           op == PartitionOpKind::RemovePartitioning || op == PartitionOpKind::Detach;
}

} // namespace

PartitionOpsPane::PartitionOpsPane(const quesail::ConnectionProfile& profile,
                                   const quesail::CatalogNode& targetNode,
                                   quesail::PartitionOpKind initialOp,
                                   const QString& initialPartition,
                                   ProfileResolver resolveProfile,
                                   QWidget* parent)
    : WorkspacePane(parent),
      profile_(profile),
      tableNode_(targetNode),
      caps_(quesail::partitionCapabilitiesFor(profile.driver)),
      initialOp_(initialOp),
      initialPartition_(initialPartition),
      resolveProfile_(std::move(resolveProfile)),
      cancel_(std::make_shared<std::atomic_bool>(false)) {
    kind = quesail::WorkspaceTabKind::TableData;
    profileId = profile.id;
    database = targetNode.database;

    if (tableNode_.kind == QLatin1String("partition") || tableNode_.kind == QLatin1String("subpartition")) {
        if (initialPartition_.isEmpty())
            initialPartition_ = tableNode_.tableProperties.value(QStringLiteral("partitionName"), tableNode_.name).toString();
        tableNode_.object = tableNode_.tableProperties.value(QStringLiteral("parentTable"), tableNode_.object).toString();
        tableNode_.name = tableNode_.object;
        tableNode_.kind = QStringLiteral("table");
    } else if (tableNode_.kind == QLatin1String("subpartitions") || tableNode_.kind == QLatin1String("partitions")) {
        if (tableNode_.tableProperties.contains(QStringLiteral("parentTable")))
            tableNode_.object = tableNode_.name = tableNode_.tableProperties.value(QStringLiteral("parentTable")).toString();
        tableNode_.kind = QStringLiteral("table");
    }

    setObjectName(QStringLiteral("partitionOpsPane"));
    buildUi();
    populateOperations();
    selectOperation(initialOp_, initialPartition_);
    applyThemeColors();
    bindThemeRefresh(this, [this] { applyThemeColors(); });
}

PartitionOpsPane::~PartitionOpsPane() {
    closing_ = true;
    if (cancel_)
        cancel_->store(true);
}

bool PartitionOpsPane::matchesTable(const QString& pid, const quesail::CatalogNode& node) const {
    if (pid != profileId)
        return false;
    QString obj = node.object;
    if (node.kind == QLatin1String("partition") || node.kind == QLatin1String("subpartition") ||
        node.kind == QLatin1String("subpartitions")) {
        obj = node.tableProperties.value(QStringLiteral("parentTable"), obj).toString();
    }
    return tableNode_.database.compare(node.database, Qt::CaseInsensitive) == 0 &&
           tableNode_.schema.compare(node.schema, Qt::CaseInsensitive) == 0 &&
           tableNode_.object.compare(obj, Qt::CaseInsensitive) == 0;
}

QString PartitionOpsPane::tabTitle() const {
    const QString tbl = tableNode_.object.isEmpty() ? profile_.name : tableNode_.object;
    return quesail::trText(QStringLiteral("%1 · 分区管理")).arg(tbl);
}

void PartitionOpsPane::setBusy(bool busy) {
    opBusy_ = busy;
    const bool en = !busy && !profile_.readOnly;
    if (refreshBtn_) refreshBtn_->setEnabled(!busy);
    if (execBtn_) execBtn_->setEnabled(en);
    updateMultiSelectionButtons();
}

void PartitionOpsPane::buildUi() {
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(12, 10, 12, 10);
    root->setSpacing(8);

    // Header bar
    headerCard_ = new QFrame(this);
    headerCard_->setObjectName(QStringLiteral("partitionOpsHeader"));
    auto* hLay = new QHBoxLayout(headerCard_);
    hLay->setContentsMargins(10, 8, 10, 8);
    hLay->setSpacing(8);

    auto* dbIcon = new QLabel(headerCard_);
    dbIcon->setPixmap(databaseIcon(profile_.driver).pixmap(18, 18));
    QString scopePath = profile_.name;
    if (!tableNode_.database.isEmpty()) scopePath += QStringLiteral(" / ") + tableNode_.database;
    if (!tableNode_.schema.isEmpty() && tableNode_.schema != tableNode_.database) scopePath += QStringLiteral(" / ") + tableNode_.schema;
    if (!tableNode_.object.isEmpty()) scopePath += QStringLiteral(" / ") + tableNode_.object;
    titleLabel_ = new QLabel(scopePath, headerCard_);
    titleLabel_->setProperty("i18nSkip", true);
    applyRelativeFont(titleLabel_, 1, true);

    strategyBadge_ = new QLabel(databaseKindName(profile_.driver), headerCard_);
    strategyBadge_->setObjectName(QStringLiteral("partitionOpsBadge"));

    openTableBtn_ = new Button(trText(QStringLiteral("打开表数据")), QStringLiteral("partitionOpsOpenTable"), QuickActionIcon::Tables, headerCard_);
    refreshBtn_ = new Button(trText(QStringLiteral("刷新")), QStringLiteral("partitionOpsRefresh"), QuickActionIcon::Refresh, headerCard_);

    hLay->addWidget(dbIcon);
    hLay->addWidget(titleLabel_, 1);
    hLay->addWidget(strategyBadge_);
    hLay->addWidget(openTableBtn_);
    hLay->addWidget(refreshBtn_);
    root->addWidget(headerCard_);

    // Production warning banner
    prodBanner_ = new QFrame(this);
    prodBanner_->setObjectName(QStringLiteral("partitionOpsProdBanner"));
    auto* pLay = new QHBoxLayout(prodBanner_);
    pLay->setContentsMargins(10, 5, 10, 5);
    prodLabel_ = new QLabel(trText(QStringLiteral("当前连接为生产环境，删除/清空/取消分区等操作不可逆，请确认已核对 SQL。")), prodBanner_);
    prodLabel_->setWordWrap(true);
    pLay->addWidget(prodLabel_);
    root->addWidget(prodBanner_);
    prodBanner_->setVisible(profile_.environment == ConnectionEnvironment::Production);

    // 4-card overview bar
    auto* cardsLay = new QHBoxLayout;
    cardsLay->setSpacing(8);
    cardTotal_ = makeSummaryCard(QStringLiteral("partCardTotal"), trText(QStringLiteral("总分区数")), &valTotal_, this);
    cardRows_ = makeSummaryCard(QStringLiteral("partCardRows"), trText(QStringLiteral("总估算行数")), &valRows_, this);
    cardSize_ = makeSummaryCard(QStringLiteral("partCardSize"), trText(QStringLiteral("总数据大小")), &valSize_, this);
    cardSkew_ = makeSummaryCard(QStringLiteral("partCardSkew"), trText(QStringLiteral("热点占比 / 空分区")), &valSkew_, this);
    cardsLay->addWidget(cardTotal_, 1);
    cardsLay->addWidget(cardRows_, 1);
    cardsLay->addWidget(cardSize_, 1);
    cardsLay->addWidget(cardSkew_, 1);
    root->addLayout(cardsLay);

    auto* vSplit = new QSplitter(Qt::Vertical, this);
    vSplit->setChildrenCollapsible(false);

    // Top section: filter/action toolbar + multi-select partition list
    auto* topBox = new QWidget(vSplit);
    auto* topLay = new QVBoxLayout(topBox);
    topLay->setContentsMargins(0, 0, 0, 0);
    topLay->setSpacing(6);

    auto* toolLay = new QHBoxLayout;
    toolLay->setSpacing(6);
    filterInput_ = new TextInput(topBox);
    filterInput_->setObjectName(QStringLiteral("partitionOpsFilter"));
    filterInput_->setPlaceholderText(trText(QStringLiteral("筛选分区名或边界")));
    filterInput_->setMaximumWidth(240);

    viewDataBtn_ = new Button(trText(QStringLiteral("查看分区数据")), QStringLiteral("partitionOpsViewData"), QuickActionIcon::Tables, topBox);
    newQueryBtn_ = new Button(trText(QStringLiteral("新建分区查询")), QStringLiteral("partitionOpsNewQuery"), QuickActionIcon::Query, topBox);
    mergeCheckedBtn_ = new Button(trText(QStringLiteral("合并选中分区")), QStringLiteral("partitionOpsMergeChecked"), QuickActionIcon::Fold, topBox);
    truncateCheckedBtn_ = new Button(trText(QStringLiteral("批量清空")), QStringLiteral("partitionOpsTruncateChecked"), QuickActionIcon::Erase, topBox);
    dropCheckedBtn_ = new Button(trText(QStringLiteral("批量删除")), QStringLiteral("partitionOpsDropChecked"), QuickActionIcon::Remove, topBox);

    toolLay->addWidget(filterInput_);
    toolLay->addWidget(viewDataBtn_);
    toolLay->addWidget(newQueryBtn_);
    toolLay->addStretch(1);
    toolLay->addWidget(mergeCheckedBtn_);
    toolLay->addWidget(truncateCheckedBtn_);
    toolLay->addWidget(dropCheckedBtn_);
    topLay->addLayout(toolLay);

    tableModel_ = new QStandardItemModel(this);
    tableModel_->setHorizontalHeaderLabels(QStringList{
        trText(QStringLiteral("选择")), trText(QStringLiteral("分区名")), trText(QStringLiteral("序号")),
        trText(QStringLiteral("边界 / 范围")), trText(QStringLiteral("子分区")), trText(QStringLiteral("表空间 / 介质")),
        trText(QStringLiteral("估算行数")), trText(QStringLiteral("数据大小")), trText(QStringLiteral("索引大小")),
        trText(QStringLiteral("占比")), trText(QStringLiteral("注释"))
    });
    tableView_ = new QTableView(topBox);
    tableView_->setObjectName(QStringLiteral("partitionOpsTableView"));
    tableView_->setModel(tableModel_);
    tableView_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    tableView_->setSelectionBehavior(QAbstractItemView::SelectRows);
    tableView_->setSelectionMode(QAbstractItemView::SingleSelection);
    tableView_->setAlternatingRowColors(true);
    tableView_->verticalHeader()->setVisible(false);
    attachTableAutoFit(tableView_);
    topLay->addWidget(tableView_, 1);
    vSplit->addWidget(topBox);

    // Bottom section: smart operation form + live SQL preview
    auto* bSplit = new QSplitter(Qt::Horizontal, vSplit);
    bSplit->setChildrenCollapsible(false);

    auto* leftScroll = new QScrollArea(bSplit);
    leftScroll->setWidgetResizable(true);
    leftScroll->setFrameShape(QFrame::NoFrame);
    auto* leftPane = new QWidget(leftScroll);
    auto* leftLay = new QVBoxLayout(leftPane);
    leftLay->setContentsMargins(0, 4, 8, 0);
    leftLay->setSpacing(6);

    opSelect_ = new Select(leftPane);
    opSelect_->setObjectName(QStringLiteral("partitionOpsOpSelect"));
    leftLay->addWidget(formRow(trText(QStringLiteral("执行操作")), opSelect_, leftPane));

    smartHintLabel_ = new QLabel(leftPane);
    smartHintLabel_->setObjectName(QStringLiteral("partitionOpsSmartHint"));
    smartHintLabel_->setWordWrap(true);
    smartHintLabel_->setVisible(false);
    leftLay->addWidget(smartHintLabel_);

    warningLabel_ = new QLabel(leftPane);
    warningLabel_->setObjectName(QStringLiteral("partitionOpsWarning"));
    warningLabel_->setWordWrap(true);
    warningLabel_->setVisible(false);
    leftLay->addWidget(warningLabel_);

    singleForm_ = new QWidget(leftPane);
    auto* sfLay = new QVBoxLayout(singleForm_);
    sfLay->setContentsMargins(0, 0, 0, 0);
    sfLay->setSpacing(5);

    partNameInput_ = new TextInput(singleForm_);
    partNameRow_ = formRow(trText(QStringLiteral("分区名 / ID")), partNameInput_, singleForm_);
    sfLay->addWidget(partNameRow_);

    secondPartInput_ = new TextInput(singleForm_);
    secondPartRow_ = formRow(trText(QStringLiteral("高区 / 第二分区")), secondPartInput_, singleForm_);
    sfLay->addWidget(secondPartRow_);

    boundKindSelect_ = new Select(singleForm_);
    if (caps_.usesChildTablePartitions) {
        boundKindSelect_->addItem(QStringLiteral("FROM ... TO ..."), int(PartitionBoundKind::RangeFromTo));
        boundKindSelect_->addItem(QStringLiteral("VALUES IN (...)"), int(PartitionBoundKind::ListValues));
        boundKindSelect_->addItem(QStringLiteral("HASH MODULUS"), int(PartitionBoundKind::HashModulus));
        boundKindSelect_->addItem(QStringLiteral("DEFAULT"), int(PartitionBoundKind::Default));
    } else {
        boundKindSelect_->addItem(QStringLiteral("VALUES LESS THAN"), int(PartitionBoundKind::LessThan));
        boundKindSelect_->addItem(QStringLiteral("VALUES IN (...)"), int(PartitionBoundKind::ListValues));
        if (caps_.supportsDefaultPartition)
            boundKindSelect_->addItem(QStringLiteral("DEFAULT"), int(PartitionBoundKind::Default));
        boundKindSelect_->addItem(QStringLiteral("HASH PARTITIONS"), int(PartitionBoundKind::AutoHash));
    }
    boundKindRow_ = formRow(trText(QStringLiteral("边界类型")), boundKindSelect_, singleForm_);
    sfLay->addWidget(boundKindRow_);

    lowerBoundInput_ = new TextInput(singleForm_);
    lowerRow_ = formRow(trText(QStringLiteral("下界 FROM")), lowerBoundInput_, singleForm_);
    sfLay->addWidget(lowerRow_);

    upperBoundInput_ = new TextInput(singleForm_);
    upperRow_ = formRow(trText(QStringLiteral("上界 / 切分值")), upperBoundInput_, singleForm_);
    sfLay->addWidget(upperRow_);

    listValuesInput_ = new TextInput(singleForm_);
    listRow_ = formRow(trText(QStringLiteral("枚举值列表")), listValuesInput_, singleForm_);
    sfLay->addWidget(listRow_);

    hashCountInput_ = new NumberInput(singleForm_);
    hashCountInput_->setRange(1, 1024);
    hashCountInput_->setValue(1);
    hashRow_ = formRow(trText(QStringLiteral("分区数量")), hashCountInput_, singleForm_);
    sfLay->addWidget(hashRow_);

    auto* modWrap = new QWidget(singleForm_);
    auto* modLay = new QHBoxLayout(modWrap);
    modLay->setContentsMargins(0, 0, 0, 0);
    modLay->setSpacing(6);
    modulusInput_ = new NumberInput(modWrap);
    modulusInput_->setRange(1, 1024);
    modulusInput_->setValue(4);
    remainderInput_ = new NumberInput(modWrap);
    remainderInput_->setRange(0, 1023);
    remainderInput_->setValue(0);
    modLay->addWidget(new QLabel(QStringLiteral("MOD"), modWrap));
    modLay->addWidget(modulusInput_, 1);
    modLay->addWidget(new QLabel(QStringLiteral("REM"), modWrap));
    modLay->addWidget(remainderInput_, 1);
    modulusRow_ = formRow(trText(QStringLiteral("哈希取模")), modWrap, singleForm_);
    sfLay->addWidget(modulusRow_);

    targetNameInput_ = new TextInput(singleForm_);
    targetNameRow_ = formRow(trText(QStringLiteral("目标 / 新分区")), targetNameInput_, singleForm_);
    sfLay->addWidget(targetNameRow_);

    storageInput_ = new TextInput(singleForm_);
    storageRow_ = formRow(trText(QStringLiteral("表空间 / 介质")), storageInput_, singleForm_);
    sfLay->addWidget(storageRow_);

    commentInput_ = new TextInput(singleForm_);
    commentRow_ = formRow(trText(QStringLiteral("注释")), commentInput_, singleForm_);
    sfLay->addWidget(commentRow_);

    rawClauseInput_ = new TextInput(singleForm_);
    rawClauseRow_ = formRow(trText(QStringLiteral("自定义子句")), rawClauseInput_, singleForm_);
    sfLay->addWidget(rawClauseRow_);

    leftLay->addWidget(singleForm_);

    batchWidget_ = new QWidget(leftPane);
    auto* bfLay = new QVBoxLayout(batchWidget_);
    bfLay->setContentsMargins(0, 0, 0, 0);
    bfLay->setSpacing(5);
    batchPrefixInput_ = new TextInput(batchWidget_);
    batchPrefixInput_->setText(QStringLiteral("p_"));
    bfLay->addWidget(formRow(trText(QStringLiteral("分名前缀")), batchPrefixInput_, batchWidget_));
    batchGranularitySelect_ = new Select(batchWidget_);
    batchGranularitySelect_->addItem(trText(QStringLiteral("按日")), int(TimePartitionGranularity::Daily));
    batchGranularitySelect_->addItem(trText(QStringLiteral("按月")), int(TimePartitionGranularity::Monthly));
    batchGranularitySelect_->addItem(trText(QStringLiteral("按年")), int(TimePartitionGranularity::Yearly));
    batchGranularitySelect_->setCurrentIndex(1);
    bfLay->addWidget(formRow(trText(QStringLiteral("时间粒度")), batchGranularitySelect_, batchWidget_));
    batchDateFormatSelect_ = new Select(batchWidget_);
    batchDateFormatSelect_->addItem(QStringLiteral("YYYY-MM-DD"), QStringLiteral("YYYY-MM-DD"));
    batchDateFormatSelect_->addItem(QStringLiteral("DATE 'YYYY-MM-DD'"), QStringLiteral("DATE"));
    batchDateFormatSelect_->addItem(QStringLiteral("TIMESTAMP"), QStringLiteral("TIMESTAMP"));
    batchDateFormatSelect_->addItem(QStringLiteral("TO_DATE(...)"), QStringLiteral("TO_DATE"));
    batchDateFormatSelect_->addItem(QStringLiteral("INT YYYYMMDD"), QStringLiteral("INT_YYYYMMDD"));
    batchDateFormatSelect_->addItem(QStringLiteral("INT YYYYMM"), QStringLiteral("INT_YYYYMM"));
    bfLay->addWidget(formRow(trText(QStringLiteral("字面量格式")), batchDateFormatSelect_, batchWidget_));
    batchStartDateEdit_ = new QDateEdit(QDate::currentDate(), batchWidget_);
    batchStartDateEdit_->setCalendarPopup(true);
    batchStartDateEdit_->setDisplayFormat(QStringLiteral("yyyy-MM-dd"));
    bfLay->addWidget(formRow(trText(QStringLiteral("起始日期")), batchStartDateEdit_, batchWidget_));
    batchCountInput_ = new NumberInput(batchWidget_);
    batchCountInput_->setRange(1, 240);
    batchCountInput_->setValue(6);
    bfLay->addWidget(formRow(trText(QStringLiteral("生成数量")), batchCountInput_, batchWidget_));
    batchCatchAllCheck_ = new CheckBox(
        caps_.usesChildTablePartitions ? trText(QStringLiteral("附带 DEFAULT 默认分区"))
                                       : trText(QStringLiteral("附带 MAXVALUE 兜底分区")),
        batchWidget_);
    bfLay->addWidget(batchCatchAllCheck_);
    leftLay->addWidget(batchWidget_);

    updateGlobalCheck_ = new CheckBox(trText(QStringLiteral("更新全局索引")), leftPane);
    updateGlobalCheck_->setChecked(true);
    leftLay->addWidget(updateGlobalCheck_);
    detachConcurrentCheck_ = new CheckBox(trText(QStringLiteral("并发卸载")), leftPane);
    leftLay->addWidget(detachConcurrentCheck_);
    withoutValidationCheck_ = new CheckBox(trText(QStringLiteral("跳过数据校验")), leftPane);
    leftLay->addWidget(withoutValidationCheck_);
    leftLay->addStretch(1);

    leftScroll->setWidget(leftPane);
    bSplit->addWidget(leftScroll);

    auto* rightPane = new QWidget(bSplit);
    auto* rightLay = new QVBoxLayout(rightPane);
    rightLay->setContentsMargins(8, 4, 0, 0);
    rightLay->setSpacing(6);
    rightLay->addWidget(new QLabel(trText(QStringLiteral("待执行 SQL 预览")), rightPane));
    sqlPreview_ = new ::SqlReadOnlyView(rightPane);
    sqlPreview_->setDatabaseKind(profile_.driver);
    rightLay->addWidget(sqlPreview_->withActions(true), 1);

    auto* footLay = new QHBoxLayout;
    footLay->setSpacing(8);
    feedbackLabel_ = new QLabel(rightPane);
    feedbackLabel_->setWordWrap(true);
    openSqlBtn_ = new Button(trText(QStringLiteral("在查询页打开 SQL")), QStringLiteral("partitionOpsOpenSql"), QuickActionIcon::Query, rightPane);
    execBtn_ = new Button(trText(QStringLiteral("执行操作")), QStringLiteral("partitionOpsExecute"), QuickActionIcon::Run, rightPane);
    execBtn_->setProperty("primary", true);
    footLay->addWidget(feedbackLabel_, 1);
    footLay->addWidget(openSqlBtn_);
    footLay->addWidget(execBtn_);
    rightLay->addLayout(footLay);

    bSplit->addWidget(rightPane);
    bSplit->setStretchFactor(0, 1);
    bSplit->setStretchFactor(1, 1);
    vSplit->addWidget(bSplit);
    vSplit->setStretchFactor(0, 2);
    vSplit->setStretchFactor(1, 2);
    root->addWidget(vSplit, 1);

    // Signals
    connect(refreshBtn_, &QToolButton::clicked, this, &PartitionOpsPane::loadPartitionsAsync);
    connect(openTableBtn_, &QToolButton::clicked, this, [this] {
        emit openPartitionDataRequested(profileId, tableNode_);
    });
    connect(filterInput_, &QLineEdit::textChanged, this, &PartitionOpsPane::filterPartitionRows);
    connect(viewDataBtn_, &QToolButton::clicked, this, &PartitionOpsPane::triggerViewSelectedData);
    connect(newQueryBtn_, &QToolButton::clicked, this, &PartitionOpsPane::triggerNewSelectedQuery);
    connect(mergeCheckedBtn_, &QToolButton::clicked, this, [this] {
        const auto names = checkedPartitionNames();
        if (int(names.size()) >= 2) {
            selectOperation(PartitionOpKind::Merge, names.first());
            secondPartInput_->setText(names.last());
            targetNameInput_->setText(names.last() + QStringLiteral("_merged"));
            refreshSqlPreview();
        }
    });
    connect(truncateCheckedBtn_, &QToolButton::clicked, this, [this] {
        selectOperation(PartitionOpKind::Truncate);
        refreshSqlPreview();
    });
    connect(dropCheckedBtn_, &QToolButton::clicked, this, [this] {
        selectOperation(PartitionOpKind::Drop);
        refreshSqlPreview();
    });
    connect(tableModel_, &QStandardItemModel::itemChanged, this, [this](QStandardItem* item) {
        if (!updatingModel_ && item && item->column() == kColCheck) {
            updateMultiSelectionButtons();
            refreshSqlPreview();
        }
    });
    connect(tableView_, &QTableView::doubleClicked, this, [this](const QModelIndex& idx) {
        if (idx.isValid() && idx.column() != kColCheck)
            triggerViewSelectedData();
    });
    connect(tableView_->selectionModel(), &QItemSelectionModel::currentRowChanged, this,
            [this](const QModelIndex& cur, const QModelIndex&) {
                if (!cur.isValid()) return;
                const QString name = tableModel_->item(cur.row(), kColName)
                    ? tableModel_->item(cur.row(), kColName)->text()
                    : QString{};
                if (!name.isEmpty() && currentOp() != PartitionOpKind::Add && currentOp() != PartitionOpKind::BatchAddByTime) {
                    partNameInput_->setText(name);
                    refreshSqlPreview();
                }
            });
    connect(opSelect_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this] {
        updateFormVisibility();
        refreshSqlPreview();
    });
    connect(boundKindSelect_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this] {
        updateFormVisibility();
        refreshSqlPreview();
    });
    for (QLineEdit* ed : {partNameInput_, secondPartInput_, lowerBoundInput_, upperBoundInput_,
                          listValuesInput_, targetNameInput_, storageInput_, commentInput_,
                          rawClauseInput_, batchPrefixInput_}) {
        connect(ed, &QLineEdit::textChanged, this, &PartitionOpsPane::refreshSqlPreview);
    }
    for (auto* spin : {hashCountInput_, modulusInput_, remainderInput_, batchCountInput_}) {
        connect(spin, qOverload<int>(&QSpinBox::valueChanged), this, &PartitionOpsPane::refreshSqlPreview);
    }
    for (auto* sel : {batchGranularitySelect_, batchDateFormatSelect_}) {
        connect(sel, qOverload<int>(&QComboBox::currentIndexChanged), this, &PartitionOpsPane::refreshSqlPreview);
    }
    connect(batchStartDateEdit_, &QDateEdit::dateChanged, this, &PartitionOpsPane::refreshSqlPreview);
    for (auto* chk : {batchCatchAllCheck_, updateGlobalCheck_, detachConcurrentCheck_, withoutValidationCheck_}) {
        connect(chk, &QCheckBox::toggled, this, &PartitionOpsPane::refreshSqlPreview);
    }
    connect(openSqlBtn_, &QToolButton::clicked, this, [this] {
        const QString sql = currentSqlPreview();
        if (!sql.trimmed().isEmpty())
            emit openPartitionQueryRequested(profileId, tableNode_.database, tableNode_.schema, sql);
    });
    connect(execBtn_, &QToolButton::clicked, this, &PartitionOpsPane::executeCurrentOperation);
}

void PartitionOpsPane::applyThemeColors() {
    const auto& c = activeThemeSpec().colors;
    headerCard_->setStyleSheet(QStringLiteral("QFrame#partitionOpsHeader{background:%1;border:1px solid %2;border-radius:4px;}").arg(c.bgSubtle, c.borderSubtle));
    strategyBadge_->setStyleSheet(QStringLiteral("background:%1;color:%2;border:1px solid %3;border-radius:4px;padding:2px 8px;").arg(c.accentSoft, c.accent, c.accentBorder));
    prodBanner_->setStyleSheet(QStringLiteral("QFrame#partitionOpsProdBanner{background:%1;border:1px solid %2;border-radius:4px;}").arg(c.badgeProdBg, c.danger));
    prodLabel_->setStyleSheet(QStringLiteral("color:%1;").arg(c.badgeProdFg));
    const QString cardQss = QStringLiteral("QFrame{background:%1;border:1px solid %2;border-radius:4px;}").arg(c.bgSubtle, c.borderSubtle);
    cardTotal_->setStyleSheet(cardQss);
    cardRows_->setStyleSheet(cardQss);
    cardSize_->setStyleSheet(cardQss);
    cardSkew_->setStyleSheet(cardQss);
    smartHintLabel_->setStyleSheet(QStringLiteral("background:%1;color:%2;border:1px solid %3;border-radius:4px;padding:4px 8px;").arg(c.accentSoft, c.textPrimary, c.accentBorder));
    warningLabel_->setStyleSheet(QStringLiteral("background:%1;color:%2;border:1px solid %3;border-radius:4px;padding:4px 8px;").arg(c.badgeProdBg, c.badgeProdFg, c.danger));
}

void PartitionOpsPane::populateOperations() {
    const QSignalBlocker blocker(opSelect_);
    opSelect_->clear();
    for (const auto op : caps_.supportedOps) {
        opSelect_->addItem(partitionOpLabel(op), int(op));
    }
}

void PartitionOpsPane::selectOperation(PartitionOpKind op, const QString& partitionName) {
    if (!partitionName.isEmpty())
        partNameInput_->setText(partitionName);
    const int idx = opSelect_->findData(int(op));
    if (idx >= 0)
        opSelect_->setCurrentIndex(idx);
    updateFormVisibility();
    refreshSqlPreview();
}

PartitionOpKind PartitionOpsPane::currentOp() const {
    return static_cast<PartitionOpKind>(opSelect_->currentData().toInt());
}

QString PartitionOpsPane::selectedPartitionName() const {
    const auto idx = tableView_->currentIndex();
    if (idx.isValid() && tableModel_->item(idx.row(), kColName))
        return tableModel_->item(idx.row(), kColName)->text();
    const auto checked = checkedPartitionNames();
    return checked.isEmpty() ? partNameInput_->text().trimmed() : checked.first();
}

QStringList PartitionOpsPane::checkedPartitionNames() const {
    QStringList names;
    for (int i = 0; i < tableModel_->rowCount(); ++i) {
        if (auto* chk = tableModel_->item(i, kColCheck); chk && chk->checkState() == Qt::Checked) {
            if (auto* nameItem = tableModel_->item(i, kColName))
                names.push_back(nameItem->text());
        }
    }
    return names;
}

void PartitionOpsPane::setPartitionChecked(int row, bool checked) {
    if (row >= 0 && row < tableModel_->rowCount()) {
        if (auto* chk = tableModel_->item(row, kColCheck))
            chk->setCheckState(checked ? Qt::Checked : Qt::Unchecked);
    }
}

int PartitionOpsPane::partitionRowCount() const {
    return tableModel_->rowCount();
}

QString PartitionOpsPane::skewSummaryText() const {
    return valSkew_ ? valSkew_->text() : QString{};
}

QString PartitionOpsPane::currentSqlPreview() const {
    return sqlPreview_ ? sqlPreview_->toPlainText() : QString{};
}

void PartitionOpsPane::applyPartitionSpecForTest(const quesail::TablePartitionSpec& spec) {
    spec_ = spec;
    populateTable(spec_);
    updateSummaryCards();
    updateMultiSelectionButtons();
    updateFormVisibility();
    refreshSqlPreview();
}

void PartitionOpsPane::populateTable(const TablePartitionSpec& spec) {
    updatingModel_ = true;
    tableModel_->removeRows(0, tableModel_->rowCount());
    qint64 totalRows = 0;
    for (const auto& p : spec.partitions)
        if (p.estimatedRows > 0) totalRows += p.estimatedRows;

    const QLocale loc;
    for (int i = 0; i < int(spec.partitions.size()); ++i) {
        const auto& p = spec.partitions[i];
        auto* chk = new QStandardItem;
        chk->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsUserCheckable);
        chk->setCheckState(Qt::Unchecked);
        auto* nameItem = new QStandardItem(p.name);
        auto* ordItem = new QStandardItem(p.ordinalPosition > 0 ? QString::number(p.ordinalPosition) : QStringLiteral("-"));
        auto* boundItem = new QStandardItem(formatPartitionBoundDisplay(p));
        auto* subItem = new QStandardItem(p.isSubpartitioned ? QString::number(int(p.subpartitions.size())) : QStringLiteral("-"));
        auto* tsItem = new QStandardItem(p.tablespace.isEmpty() ? QStringLiteral("-") : p.tablespace);
        auto* rowsItem = new QStandardItem(p.estimatedRows >= 0 ? loc.toString(p.estimatedRows) : QStringLiteral("-"));
        auto* dataItem = new QStandardItem(formatBytesReadablePane(p.dataBytes));
        auto* idxItem = new QStandardItem(formatBytesReadablePane(p.indexBytes));
        const QString share = (totalRows > 0 && p.estimatedRows >= 0)
            ? QStringLiteral("%1%").arg(double(p.estimatedRows) * 100.0 / double(totalRows), 0, 'f', 1)
            : QStringLiteral("-");
        auto* shareItem = new QStandardItem(share);
        auto* cmtItem = new QStandardItem(p.comment);
        tableModel_->appendRow(QList<QStandardItem*>{
            chk, nameItem, ordItem, boundItem, subItem, tsItem, rowsItem, dataItem, idxItem, shareItem, cmtItem
        });
    }
    updatingModel_ = false;
}

void PartitionOpsPane::updateSummaryCards() {
    const QLocale loc;
    const int count = int(spec_.partitions.size());
    qint64 totalRows = 0;
    qint64 maxRows = 0;
    qint64 totalBytes = 0;
    int emptyCount = 0;
    for (const auto& p : spec_.partitions) {
        if (p.estimatedRows >= 0) {
            totalRows += p.estimatedRows;
            maxRows = qMax(maxRows, p.estimatedRows);
            if (p.estimatedRows == 0) ++emptyCount;
        }
        if (p.dataBytes > 0) totalBytes += p.dataBytes;
    }
    valTotal_->setText(loc.toString(count));
    valRows_->setText(loc.toString(totalRows));
    valSize_->setText(formatBytesReadablePane(totalBytes));
    const double maxShare = totalRows > 0 ? (double(maxRows) * 100.0 / double(totalRows)) : 0.0;
    valSkew_->setText(trText(QStringLiteral("%1% / %2 空")).arg(QString::number(maxShare, 'f', 1)).arg(emptyCount));
    if (spec_.enabled)
        strategyBadge_->setText(partitionStrategyLabel(spec_.strategy) + (spec_.keyExpression.isEmpty() ? QString{} : QStringLiteral(" · %1").arg(spec_.keyExpression)));
}

void PartitionOpsPane::updateMultiSelectionButtons() {
    const int cnt = int(checkedPartitionNames().size());
    const bool writable = !opBusy_ && !profile_.readOnly;
    mergeCheckedBtn_->setEnabled(writable && cnt >= 2 && caps_.supportedOps.contains(PartitionOpKind::Merge));
    truncateCheckedBtn_->setEnabled(writable && cnt >= 1 && caps_.supportedOps.contains(PartitionOpKind::Truncate));
    dropCheckedBtn_->setEnabled(writable && cnt >= 1 && caps_.supportedOps.contains(PartitionOpKind::Drop));
}

void PartitionOpsPane::filterPartitionRows(const QString& term) {
    const QString needle = term.trimmed();
    for (int i = 0; i < tableModel_->rowCount(); ++i) {
        if (needle.isEmpty()) {
            tableView_->setRowHidden(i, false);
            continue;
        }
        const QString name = tableModel_->item(i, kColName) ? tableModel_->item(i, kColName)->text() : QString{};
        const QString bound = tableModel_->item(i, kColBound) ? tableModel_->item(i, kColBound)->text() : QString{};
        const bool match = name.contains(needle, Qt::CaseInsensitive) || bound.contains(needle, Qt::CaseInsensitive);
        tableView_->setRowHidden(i, !match);
    }
}

bool PartitionOpsPane::findMaxValueCatchAll(TablePartitionItem* out) const {
    for (const auto& p : spec_.partitions) {
        if (p.boundKind == PartitionBoundKind::Default ||
            p.upperBound.trimmed().compare(QStringLiteral("MAXVALUE"), Qt::CaseInsensitive) == 0) {
            if (out) *out = p;
            return true;
        }
    }
    return false;
}

void PartitionOpsPane::updateFormVisibility() {
    const auto op = currentOp();
    const bool isBatch = (op == PartitionOpKind::BatchAddByTime);
    singleForm_->setVisible(!isBatch);
    batchWidget_->setVisible(isBatch);

    const auto bk = static_cast<PartitionBoundKind>(boundKindSelect_->currentData().toInt());
    partNameRow_->setVisible(!isBatch && op != PartitionOpKind::Coalesce &&
                             op != PartitionOpKind::RemovePartitioning &&
                             !(op == PartitionOpKind::Repair && caps_.isOlapPartitionEngine) &&
                             !(op == PartitionOpKind::Add && bk == PartitionBoundKind::AutoHash));
    secondPartRow_->setVisible(op == PartitionOpKind::Split || op == PartitionOpKind::Merge);
    boundKindRow_->setVisible(op == PartitionOpKind::Add || op == PartitionOpKind::Attach);
    lowerRow_->setVisible((op == PartitionOpKind::Add || op == PartitionOpKind::Attach) && bk == PartitionBoundKind::RangeFromTo);
    upperRow_->setVisible(((op == PartitionOpKind::Add || op == PartitionOpKind::Attach) &&
                           (bk == PartitionBoundKind::LessThan || bk == PartitionBoundKind::RangeFromTo)) ||
                          op == PartitionOpKind::Split ||
                          (profile_.driver == DatabaseKind::SQLServer && op == PartitionOpKind::Merge));
    listRow_->setVisible((op == PartitionOpKind::Add || op == PartitionOpKind::Attach) && bk == PartitionBoundKind::ListValues);
    hashRow_->setVisible(op == PartitionOpKind::Coalesce || (op == PartitionOpKind::Add && bk == PartitionBoundKind::AutoHash));
    modulusRow_->setVisible((op == PartitionOpKind::Add || op == PartitionOpKind::Attach) && bk == PartitionBoundKind::HashModulus);
    targetNameRow_->setVisible(op == PartitionOpKind::Exchange || op == PartitionOpKind::Split ||
                               op == PartitionOpKind::Merge || op == PartitionOpKind::Attach ||
                               (op == PartitionOpKind::Detach && profile_.driver == DatabaseKind::Db2));
    storageRow_->setVisible(op == PartitionOpKind::Add || op == PartitionOpKind::MoveTablespace ||
                            op == PartitionOpKind::ModifyStorage || op == PartitionOpKind::BatchAddByTime);
    commentRow_->setVisible(caps_.supportsPartitionComments && op == PartitionOpKind::Add && bk != PartitionBoundKind::AutoHash);
    rawClauseRow_->setVisible(op == PartitionOpKind::Reorganize || op == PartitionOpKind::Merge || op == PartitionOpKind::Split);

    updateGlobalCheck_->setVisible(caps_.supportsUpdateGlobalIndexes &&
                                   (op == PartitionOpKind::Drop || op == PartitionOpKind::Truncate ||
                                    op == PartitionOpKind::Split || op == PartitionOpKind::Merge));
    detachConcurrentCheck_->setVisible(caps_.supportsDetachConcurrently && op == PartitionOpKind::Detach);
    withoutValidationCheck_->setVisible(op == PartitionOpKind::Exchange && profile_.driver != DatabaseKind::SQLServer);

    TablePartitionItem maxPart;
    const bool hasMax = !caps_.usesChildTablePartitions && !caps_.isOlapPartitionEngine &&
                        findMaxValueCatchAll(&maxPart);
    if (hasMax && (op == PartitionOpKind::Add || op == PartitionOpKind::BatchAddByTime)) {
        smartHintLabel_->setText(trText(QStringLiteral("检测到表末存在 MAXVALUE 兜底分区 %1，已自动改写为 REORGANIZE 拆分插入 SQL（避免 Error 1481）。")).arg(maxPart.name));
        smartHintLabel_->setVisible(true);
    } else {
        smartHintLabel_->setVisible(false);
    }

    if (isDestructiveOp(op)) {
        warningLabel_->setText(trText(QStringLiteral("高危操作：该操作可能导致分区数据永久丢失或表结构不可逆变更，执行前请仔细核对 SQL。")));
        warningLabel_->setVisible(true);
    } else {
        warningLabel_->setVisible(false);
    }
}

QStringList PartitionOpsPane::buildCurrentSqlStatements(QString* errorOut) const {
    const auto op = currentOp();
    const QString schema = tableNode_.schema.isEmpty() ? tableNode_.database : tableNode_.schema;
    const QStringList checked = checkedPartitionNames();

    if (op == PartitionOpKind::BatchAddByTime) {
        TimePartitionBatchSpec batch;
        batch.prefix = batchPrefixInput_->text();
        batch.granularity = static_cast<TimePartitionGranularity>(batchGranularitySelect_->currentData().toInt());
        batch.dateFormat = batchDateFormatSelect_->currentData().toString();
        batch.startDate = batchStartDateEdit_->date();
        batch.count = batchCountInput_->value();
        batch.includeCatchAll = batchCatchAllCheck_->isChecked();
        batch.tablespace = storageInput_->text();
        const auto items = generateTimePartitionItems(profile_.driver, batch);

        TablePartitionItem maxPart;
        if (!caps_.usesChildTablePartitions && !caps_.isOlapPartitionEngine &&
            isMySqlFamily(profile_.driver) && findMaxValueCatchAll(&maxPart)) {
            return buildSmartMySqlAddBeforeMaxValueSql(profile_.driver, schema, tableNode_.object, maxPart, items, errorOut);
        }
        QStringList stmts;
        for (const auto& item : items) {
            PartitionOpRequest r;
            r.op = PartitionOpKind::Add;
            r.schema = schema;
            r.tableName = tableNode_.object;
            r.partitionName = item.name;
            r.boundKind = item.boundKind;
            r.lowerBound = item.lowerBound;
            r.upperBound = item.upperBound;
            r.tablespace = item.tablespace;
            r.sqlServerFunctionName = spec_.sqlServerFunctionName;
            r.sqlServerSchemeName = spec_.sqlServerSchemeName;
            QString err;
            const auto partSql = buildPartitionOpSql(profile_.driver, r, &err);
            if (!err.isEmpty()) { if (errorOut) *errorOut = err; return {}; }
            stmts.append(partSql);
        }
        return stmts;
    }

    PartitionOpRequest req;
    req.op = op;
    req.schema = schema;
    req.tableName = tableNode_.object;
    req.partitionName = partNameInput_->text().trimmed();
    req.partitionNames = checked;
    req.secondPartitionName = secondPartInput_->text().trimmed();
    req.targetTableName = targetNameInput_->text().trimmed();
    req.boundKind = static_cast<PartitionBoundKind>(boundKindSelect_->currentData().toInt());
    req.lowerBound = lowerBoundInput_->text().trimmed();
    req.upperBound = upperBoundInput_->text().trimmed();
    req.listValues = listValuesInput_->text().trimmed();
    req.modulus = modulusInput_->value();
    req.remainder = remainderInput_->value();
    req.hashCount = hashCountInput_->value();
    req.tablespace = storageInput_->text().trimmed();
    req.storageTarget = storageInput_->text().trimmed();
    req.comment = commentInput_->text().trimmed();
    req.rawClause = rawClauseInput_->text().trimmed();
    req.sqlServerFunctionName = spec_.sqlServerFunctionName;
    req.sqlServerSchemeName = spec_.sqlServerSchemeName;
    req.serverVersion = profile_.serverVersion;
    req.currentPartitions = spec_.partitions;
    req.updateGlobalIndexes = updateGlobalCheck_->isChecked();
    req.detachConcurrently = detachConcurrentCheck_->isChecked();
    req.withoutValidation = withoutValidationCheck_->isChecked();

    if (op == PartitionOpKind::Add && !caps_.usesChildTablePartitions && !caps_.isOlapPartitionEngine &&
        isMySqlFamily(profile_.driver) && req.boundKind == PartitionBoundKind::LessThan) {
        TablePartitionItem maxPart;
        if (findMaxValueCatchAll(&maxPart) &&
            req.upperBound.compare(QStringLiteral("MAXVALUE"), Qt::CaseInsensitive) != 0 &&
            !req.partitionName.isEmpty() && !req.upperBound.isEmpty()) {
            TablePartitionItem item;
            item.name = req.partitionName;
            item.boundKind = req.boundKind;
            item.upperBound = req.upperBound;
            return buildSmartMySqlAddBeforeMaxValueSql(profile_.driver, schema, tableNode_.object, maxPart, {item}, errorOut);
        }
    }

    if (int(checked.size()) > 1 &&
        (op == PartitionOpKind::Drop || op == PartitionOpKind::Truncate ||
         op == PartitionOpKind::Check || op == PartitionOpKind::Repair ||
         op == PartitionOpKind::Analyze || op == PartitionOpKind::Optimize)) {
        return buildBatchPartitionOpSql(profile_.driver, req, errorOut);
    }

    return buildPartitionOpSql(profile_.driver, req, errorOut);
}

void PartitionOpsPane::refreshSqlPreview() {
    QString err;
    const QStringList stmts = buildCurrentSqlStatements(&err);
    if (!err.isEmpty()) {
        sqlPreview_->setSourceSql(QStringLiteral("-- %1").arg(err));
        setFeedback(err, false);
    } else {
        sqlPreview_->setSourceSql(stmts.join(QStringLiteral("\n")));
        setFeedback(QString{});
    }
}

CatalogNode PartitionOpsPane::buildSelectedPartitionNode(const QString& partName) const {
    CatalogNode pNode = tableNode_;
    pNode.kind = QStringLiteral("partition");
    pNode.name = partName;
    pNode.tableProperties.insert(QStringLiteral("parentTable"), tableNode_.object);
    pNode.tableProperties.insert(QStringLiteral("partitionName"), partName);
    pNode.tableProperties.insert(QStringLiteral("partitionSchema"), tableNode_.schema);
    if (!spec_.sqlServerFunctionName.isEmpty())
        pNode.tableProperties.insert(QStringLiteral("sqlServerPartitionFunction"), spec_.sqlServerFunctionName);
    if (!spec_.keyColumns.isEmpty())
        pNode.tableProperties.insert(QStringLiteral("sqlServerPartitionKey"), spec_.keyColumns.first());
    for (const auto& p : spec_.partitions) {
        if (p.name == partName) {
            if (!p.schema.isEmpty())
                pNode.tableProperties.insert(QStringLiteral("partitionSchema"), p.schema);
            if (p.ordinalPosition > 0)
                pNode.tableProperties.insert(QStringLiteral("partitionNumber"), p.ordinalPosition);
            break;
        }
    }
    return buildPartitionPreviewTableNode(profile_.driver, pNode);
}

void PartitionOpsPane::triggerViewSelectedData() {
    const QString name = selectedPartitionName();
    if (name.isEmpty()) {
        setFeedback(trText(QStringLiteral("请先选择要查看的分区。")), false);
        return;
    }
    emit openPartitionDataRequested(profileId, buildSelectedPartitionNode(name));
}

void PartitionOpsPane::triggerNewSelectedQuery() {
    const QString name = selectedPartitionName();
    if (name.isEmpty()) {
        setFeedback(trText(QStringLiteral("请先选择要查询的分区。")), false);
        return;
    }
    int partNum = 0;
    QString partSchema = tableNode_.schema;
    for (const auto& p : spec_.partitions) {
        if (p.name == name) {
            partNum = p.ordinalPosition;
            if (!p.schema.isEmpty()) partSchema = p.schema;
            break;
        }
    }
    const QString sql = buildPartitionDataPreviewSql(
        profile_.driver, tableNode_, name, partSchema,
        spec_.sqlServerFunctionName, spec_.keyColumns.isEmpty() ? QString{} : spec_.keyColumns.first(),
        partNum, 200, false, checkedPartitionNames());
    if (!sql.isEmpty())
        emit openPartitionQueryRequested(profileId, tableNode_.database, tableNode_.schema, sql);
}

void PartitionOpsPane::loadPartitionsAsync() {
    if (opBusy_ || closing_)
        return;
    const auto resolved = resolveProfile_ ? resolveProfile_() : std::optional<ConnectionProfile>{profile_};
    if (!resolved)
        return;
    const ConnectionProfile prof = *resolved;
    const CatalogNode tbl = tableNode_;
    auto cancel = cancel_;
    setBusy(true);
    setFeedback(trText(QStringLiteral("正在读取分区元数据")));
    QPointer<PartitionOpsPane> guard(this);
    auto* th = QThread::create([prof, tbl, cancel, guard] {
        TablePartitionSpec spec;
        QString err;
        try {
            const auto scoped = quesail::scopeDatabase(prof, tbl);
            auto db = connectDatabase(scoped);
            spec = readTablePartitionSpec(*db, scoped, tbl, cancel);
        } catch (const std::exception& ex) {
            err = QString::fromUtf8(ex.what());
        } catch (...) {
            err = trText(QStringLiteral("后台任务遇到未知错误"));
        }
        if (guard && !cancel->load()) {
            QMetaObject::invokeMethod(guard.data(), [guard, spec, err] {
                if (!guard || guard->closing_) return;
                guard->setBusy(false);
                if (!err.isEmpty()) {
                    guard->setFeedback(trText(QStringLiteral("读取分区失败：%1")).arg(err), true);
                    return;
                }
                guard->spec_ = spec;
                guard->populateTable(spec);
                guard->updateSummaryCards();
                guard->updateMultiSelectionButtons();
                guard->updateFormVisibility();
                guard->refreshSqlPreview();
            }, Qt::QueuedConnection);
        }
    });
    connect(th, &QThread::finished, th, &QObject::deleteLater);
    th->start();
}

void PartitionOpsPane::executeCurrentOperation() {
    if (opBusy_ || profile_.readOnly)
        return;
    QString err;
    const QStringList stmts = buildCurrentSqlStatements(&err);
    if (!err.isEmpty() || stmts.isEmpty()) {
        setFeedback(err.isEmpty() ? trText(QStringLiteral("当前操作无可执行的 SQL。")) : err, true);
        return;
    }
    const auto op = currentOp();
    if (isDestructiveOp(op)) {
        const auto ans = MessageDialog::question(
            this, trText(QStringLiteral("确认执行高危分区操作")),
            trText(QStringLiteral("即将执行以下 %1 条 SQL，可能导致数据永久丢失，是否继续？")).arg(int(stmts.size())),
            QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel);
        if (ans != QMessageBox::Yes)
            return;
    }
    const auto resolved = resolveProfile_ ? resolveProfile_() : std::optional<ConnectionProfile>{profile_};
    if (!resolved)
        return;
    const ConnectionProfile prof = *resolved;
    const CatalogNode tbl = tableNode_;
    auto cancel = cancel_;
    setBusy(true);
    setFeedback(trText(QStringLiteral("正在执行分区操作")));
    QPointer<PartitionOpsPane> guard(this);
    auto* th = QThread::create([prof, tbl, stmts, cancel, guard] {
        QString execErr;
        try {
            const auto scoped = quesail::scopeDatabase(prof, tbl);
            auto db = connectDatabase(scoped);
            QueryLimits lim;
            lim.maxRows = 100;
            for (const QString& sql : stmts) {
                if (sql.trimmed().isEmpty() || sql.trimmed().startsWith(QStringLiteral("--")))
                    continue;
                const auto r = db->execute(sql, lim, cancel);
                if (!r.error.isEmpty()) {
                    execErr = r.error;
                    break;
                }
            }
        } catch (const std::exception& ex) {
            execErr = QString::fromUtf8(ex.what());
        } catch (...) {
            execErr = trText(QStringLiteral("后台任务遇到未知错误"));
        }
        if (guard && !cancel->load()) {
            QMetaObject::invokeMethod(guard.data(), [guard, execErr] {
                if (!guard || guard->closing_) return;
                guard->setBusy(false);
                if (!execErr.isEmpty()) {
                    guard->setFeedback(trText(QStringLiteral("执行失败：%1")).arg(execErr), true);
                    return;
                }
                guard->setFeedback(trText(QStringLiteral("分区操作执行成功")));
                emit guard->partitionsChanged(guard->profileId, guard->tableNode_);
                guard->loadPartitionsAsync();
            }, Qt::QueuedConnection);
        }
    });
    connect(th, &QThread::finished, th, &QObject::deleteLater);
    th->start();
}

void PartitionOpsPane::setFeedback(const QString& text, bool isError) {
    if (!feedbackLabel_)
        return;
    const auto& c = activeThemeSpec().colors;
    feedbackLabel_->setStyleSheet(QStringLiteral("color:%1;").arg(isError ? c.danger : c.textSecondary));
    feedbackLabel_->setText(text);
}

} // namespace quesail::ui
