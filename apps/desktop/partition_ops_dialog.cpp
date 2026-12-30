// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "partition_ops_dialog.hpp"
#include "editor.hpp"
#include "message_dialog.hpp"
#include "result_grid.hpp"
#include "quesail/database.hpp"
#include "quesail/database_scope.hpp"
#include "quesail/i18n.hpp"
#include "quesail/ui_theme.hpp"

#include <QCloseEvent>
#include <QEvent>
#include <QFormLayout>
#include <QFrame>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QMetaObject>
#include <QPointer>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QSplitter>
#include <QToolButton>
#include <QVBoxLayout>
#include <thread>

namespace quesail::ui {
namespace {

QString formatBytesReadable(qint64 bytes) {
    if (bytes < 0)
        return QStringLiteral("—");
    if (bytes < 1024)
        return QStringLiteral("%1 B").arg(bytes);
    if (bytes < 1024LL * 1024)
        return QStringLiteral("%1 KB").arg(double(bytes) / 1024.0, 0, 'f', 1);
    if (bytes < 1024LL * 1024 * 1024)
        return QStringLiteral("%1 MB").arg(double(bytes) / (1024.0 * 1024.0), 0, 'f', 1);
    return QStringLiteral("%1 GB").arg(double(bytes) / (1024.0 * 1024.0 * 1024.0), 0, 'f', 2);
}

QWidget* wrapFormRow(const QString& labelText, QWidget* field, QWidget* parent) {
    auto* row = new QWidget(parent);
    auto* layout = new QHBoxLayout(row);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(10);
    auto* lbl = new QLabel(labelText, row);
    lbl->setFixedWidth(104);
    lbl->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    layout->addWidget(lbl);
    layout->addWidget(field, 1);
    return row;
}

} // namespace

PartitionOpsDialog::PartitionOpsDialog(const quesail::ConnectionProfile& profile,
                                       const quesail::CatalogNode& targetNode,
                                       quesail::PartitionOpKind initialOp,
                                       const QString& initialPartition,
                                       ProfileResolver resolveProfile,
                                       QWidget* parent)
    : Dialog(parent),
      profile_(profile),
      tableNode_(targetNode),
      caps_(quesail::partitionCapabilitiesFor(profile.driver)),
      initialOp_(initialOp),
      initialPartition_(initialPartition),
      resolveProfile_(std::move(resolveProfile)),
      cancel_(std::make_shared<std::atomic_bool>(false)) {
    if (tableNode_.kind == QLatin1String("partition") || tableNode_.kind == QLatin1String("subpartition")) {
        if (initialPartition_.isEmpty())
            initialPartition_ = tableNode_.tableProperties.value(QStringLiteral("partitionName"), tableNode_.name).toString();
        tableNode_.object = tableNode_.tableProperties.value(QStringLiteral("parentTable"), tableNode_.object).toString();
        tableNode_.name = tableNode_.object;
        tableNode_.kind = QStringLiteral("table");
    } else if (tableNode_.kind == QLatin1String("subpartitions")) {
        tableNode_.object = tableNode_.tableProperties.value(QStringLiteral("parentTable"), tableNode_.object).toString();
        tableNode_.name = tableNode_.object;
        tableNode_.kind = QStringLiteral("table");
    }
    spec_.sqlServerFunctionName = targetNode.tableProperties.value(QStringLiteral("sqlServerPartitionFunction")).toString();
    spec_.sqlServerSchemeName = targetNode.tableProperties.value(QStringLiteral("sqlServerPartitionScheme")).toString();

    setObjectName(QStringLiteral("partitionOpsDialog"));
    setWindowTitle(quesail::trText(QStringLiteral("分区管理")));
    resize(980, 680);
    setMinimumSize(780, 520);

    buildUi();
    populateOperations();
    if (!initialPartition_.isEmpty())
        partNameInput_->setText(initialPartition_);
    selectOperation(initialOp_);
    applyThemePalette();
    refreshSqlPreview();

    if (!tableNode_.object.isEmpty())
        loadPartitionsAsync();
}

PartitionOpsDialog::~PartitionOpsDialog() {
    closing_ = true;
    if (cancel_)
        cancel_->store(true);
}

void PartitionOpsDialog::closeEvent(QCloseEvent* event) {
    closing_ = true;
    if (cancel_)
        cancel_->store(true);
    Dialog::closeEvent(event);
}

void PartitionOpsDialog::changeEvent(QEvent* event) {
    Dialog::changeEvent(event);
    if (event && event->type() == QEvent::PaletteChange)
        applyThemePalette();
}

void PartitionOpsDialog::buildUi() {
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(16, 14, 16, 14);
    root->setSpacing(10);

    auto* header = new QHBoxLayout;
    header->setSpacing(10);
    titleLabel_ = new QLabel(
        quesail::trText(QStringLiteral("表分区管理 · %1")).arg(
            tableNode_.object.isEmpty() ? profile_.name : tableNode_.object),
        this);
    quesail::ui::applyRelativeFont(titleLabel_, 2, true);
    strategyBadge_ = new QLabel(quesail::databaseKindName(profile_.driver), this);
    strategyBadge_->setObjectName(QStringLiteral("partitionStrategyBadge"));
    strategyBadge_->setContentsMargins(8, 2, 8, 2);
    refreshBtn_ = new PushButton(quesail::trText(QStringLiteral("刷新")), this);
    refreshBtn_->setObjectName(QStringLiteral("partitionRefreshBtn"));
    refreshBtn_->setIcon(quickActionIcon(QuickActionIcon::Refresh));
    connect(refreshBtn_, &QPushButton::clicked, this, [this] { loadPartitionsAsync(); });

    header->addWidget(titleLabel_);
    header->addWidget(strategyBadge_);
    header->addStretch(1);
    header->addWidget(refreshBtn_);
    root->addLayout(header);

    summaryLabel_ = new QLabel(quesail::trText(QStringLiteral("正在读取分区信息")), this);
    summaryLabel_->setObjectName(QStringLiteral("partitionSummaryLabel"));
    root->addWidget(summaryLabel_);

    auto* splitter = new QSplitter(Qt::Vertical, this);
    splitter->setChildrenCollapsible(false);

    // Top: live partition table
    tableModel_ = new QStandardItemModel(this);
    tableModel_->setHorizontalHeaderLabels(QStringList{
        quesail::trText(QStringLiteral("分区名")),
        quesail::trText(QStringLiteral("序号")),
        quesail::trText(QStringLiteral("边界 / 范围")),
        quesail::trText(QStringLiteral("子分区")),
        quesail::trText(QStringLiteral("表空间")),
        quesail::trText(QStringLiteral("估算行数")),
        quesail::trText(QStringLiteral("数据大小")),
        quesail::trText(QStringLiteral("索引大小")),
        quesail::trText(QStringLiteral("注释"))
    });
    tableView_ = new QTableView(splitter);
    tableView_->setObjectName(QStringLiteral("partitionListTable"));
    tableView_->setModel(tableModel_);
    tableView_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    tableView_->setSelectionBehavior(QAbstractItemView::SelectRows);
    tableView_->setSelectionMode(QAbstractItemView::SingleSelection);
    tableView_->setAlternatingRowColors(true);
    tableView_->verticalHeader()->setVisible(false);
    tableView_->horizontalHeader()->setStretchLastSection(true);
    tableView_->setMinimumHeight(180);
    tableView_->setColumnHidden(8, !caps_.supportsPartitionComments);
    connect(tableView_->selectionModel(), &QItemSelectionModel::currentRowChanged, this,
            [this](const QModelIndex& current, const QModelIndex&) {
                if (!current.isValid())
                    return;
                const QString name = tableModel_->item(current.row(), 0)
                    ? tableModel_->item(current.row(), 0)->text()
                    : QString{};
                if (!name.isEmpty()) {
                    const auto op = currentOp();
                    if (op != quesail::PartitionOpKind::Add && op != quesail::PartitionOpKind::BatchAddByTime)
                        partNameInput_->setText(name);
                    if (op == quesail::PartitionOpKind::MoveTablespace && tableModel_->item(current.row(), 4))
                        tablespaceInput_->setText(tableModel_->item(current.row(), 4)->text());
                }
            });
    splitter->addWidget(tableView_);

    // Bottom: operation form + live SQL preview
    auto* bottomSplit = new QSplitter(Qt::Horizontal, splitter);
    bottomSplit->setChildrenCollapsible(false);

    auto* leftScroll = new QScrollArea(bottomSplit);
    leftScroll->setWidgetResizable(true);
    leftScroll->setFrameShape(QFrame::NoFrame);
    auto* leftPane = new QWidget(leftScroll);
    auto* leftLayout = new QVBoxLayout(leftPane);
    leftLayout->setContentsMargins(0, 6, 8, 0);
    leftLayout->setSpacing(8);

    opSelect_ = new Select(leftPane);
    opSelect_->setObjectName(QStringLiteral("partitionOpSelect"));
    connect(opSelect_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this] {
        updateFormVisibility();
        refreshSqlPreview();
    });
    leftLayout->addWidget(wrapFormRow(quesail::trText(QStringLiteral("执行操作")), opSelect_, leftPane));

    warningLabel_ = new QLabel(leftPane);
    warningLabel_->setObjectName(QStringLiteral("partitionWarningLabel"));
    warningLabel_->setWordWrap(true);
    warningLabel_->hide();
    leftLayout->addWidget(warningLabel_);

    // Single op form
    singleFormWidget_ = new QWidget(leftPane);
    auto* sfLayout = new QVBoxLayout(singleFormWidget_);
    sfLayout->setContentsMargins(0, 0, 0, 0);
    sfLayout->setSpacing(6);

    partNameInput_ = new TextInput(singleFormWidget_);
    partNameInput_->setObjectName(QStringLiteral("partitionNameInput"));
    partNameInput_->setPlaceholderText(quesail::trText(QStringLiteral("例如 p202601")));
    partNameRow_ = wrapFormRow(quesail::trText(QStringLiteral("分区名")), partNameInput_, singleFormWidget_);
    sfLayout->addWidget(partNameRow_);

    secondPartInput_ = new TextInput(singleFormWidget_);
    secondPartInput_->setObjectName(QStringLiteral("partitionSecondNameInput"));
    secondPartInput_->setPlaceholderText(quesail::trText(QStringLiteral("第二分区名")));
    secondPartRow_ = wrapFormRow(quesail::trText(QStringLiteral("关联分区")), secondPartInput_, singleFormWidget_);
    sfLayout->addWidget(secondPartRow_);

    boundKindSelect_ = new Select(singleFormWidget_);
    boundKindSelect_->setObjectName(QStringLiteral("partitionBoundKindSelect"));
    if (caps_.usesChildTablePartitions) {
        boundKindSelect_->addItem(QStringLiteral("FROM ... TO ..."), int(quesail::PartitionBoundKind::RangeFromTo));
        boundKindSelect_->addItem(QStringLiteral("VALUES IN (...)"), int(quesail::PartitionBoundKind::ListValues));
        boundKindSelect_->addItem(QStringLiteral("HASH MODULUS"), int(quesail::PartitionBoundKind::HashModulus));
        boundKindSelect_->addItem(QStringLiteral("DEFAULT"), int(quesail::PartitionBoundKind::Default));
    } else {
        boundKindSelect_->addItem(QStringLiteral("VALUES LESS THAN"), int(quesail::PartitionBoundKind::LessThan));
        boundKindSelect_->addItem(QStringLiteral("VALUES IN (...)"), int(quesail::PartitionBoundKind::ListValues));
        if (caps_.supportsDefaultPartition)
            boundKindSelect_->addItem(QStringLiteral("DEFAULT"), int(quesail::PartitionBoundKind::Default));
        boundKindSelect_->addItem(QStringLiteral("HASH PARTITIONS"), int(quesail::PartitionBoundKind::AutoHash));
    }
    boundKindRow_ = wrapFormRow(quesail::trText(QStringLiteral("边界类型")), boundKindSelect_, singleFormWidget_);
    sfLayout->addWidget(boundKindRow_);
    connect(boundKindSelect_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this] {
        updateFormVisibility();
        refreshSqlPreview();
    });

    lowerBoundInput_ = new TextInput(singleFormWidget_);
    lowerBoundInput_->setObjectName(QStringLiteral("partitionLowerBoundInput"));
    lowerBoundInput_->setPlaceholderText(QStringLiteral("'2026-01-01'"));
    lowerRow_ = wrapFormRow(quesail::trText(QStringLiteral("下界 FROM")), lowerBoundInput_, singleFormWidget_);
    sfLayout->addWidget(lowerRow_);

    upperBoundInput_ = new TextInput(singleFormWidget_);
    upperBoundInput_->setObjectName(QStringLiteral("partitionUpperBoundInput"));
    upperBoundInput_->setPlaceholderText(QStringLiteral("'2026-02-01' / MAXVALUE"));
    upperRow_ = wrapFormRow(quesail::trText(QStringLiteral("上界 / 边界")), upperBoundInput_, singleFormWidget_);
    sfLayout->addWidget(upperRow_);

    listValuesInput_ = new TextInput(singleFormWidget_);
    listValuesInput_->setObjectName(QStringLiteral("partitionListValuesInput"));
    listValuesInput_->setPlaceholderText(QStringLiteral("'CN', 'US'"));
    listRow_ = wrapFormRow(quesail::trText(QStringLiteral("枚举值列表")), listValuesInput_, singleFormWidget_);
    sfLayout->addWidget(listRow_);

    hashCountInput_ = new NumberInput(singleFormWidget_);
    hashCountInput_->setRange(1, 1024);
    hashCountInput_->setValue(1);
    hashRow_ = wrapFormRow(quesail::trText(QStringLiteral("分区数量")), hashCountInput_, singleFormWidget_);
    sfLayout->addWidget(hashRow_);

    auto* modWrap = new QWidget(singleFormWidget_);
    auto* modLayout = new QHBoxLayout(modWrap);
    modLayout->setContentsMargins(0, 0, 0, 0);
    modLayout->setSpacing(6);
    modulusInput_ = new NumberInput(modWrap);
    modulusInput_->setRange(1, 1024);
    modulusInput_->setValue(4);
    remainderInput_ = new NumberInput(modWrap);
    remainderInput_->setRange(0, 1023);
    remainderInput_->setValue(0);
    modLayout->addWidget(new QLabel(QStringLiteral("MOD"), modWrap));
    modLayout->addWidget(modulusInput_, 1);
    modLayout->addWidget(new QLabel(QStringLiteral("REM"), modWrap));
    modLayout->addWidget(remainderInput_, 1);
    modulusRow_ = wrapFormRow(quesail::trText(QStringLiteral("哈希取模")), modWrap, singleFormWidget_);
    sfLayout->addWidget(modulusRow_);

    targetTableInput_ = new TextInput(singleFormWidget_);
    targetTableInput_->setObjectName(QStringLiteral("partitionTargetTableInput"));
    targetTableRow_ = wrapFormRow(quesail::trText(QStringLiteral("目标 / 新分区")), targetTableInput_, singleFormWidget_);
    sfLayout->addWidget(targetTableRow_);

    tablespaceInput_ = new TextInput(singleFormWidget_);
    tablespaceInput_->setObjectName(QStringLiteral("partitionTablespaceInput"));
    tablespaceInput_->setPlaceholderText(quesail::trText(QStringLiteral("留空使用默认表空间 / 文件组")));
    tablespaceRow_ = wrapFormRow(quesail::trText(QStringLiteral("表空间")), tablespaceInput_, singleFormWidget_);
    sfLayout->addWidget(tablespaceRow_);

    commentInput_ = new TextInput(singleFormWidget_);
    commentInput_->setObjectName(QStringLiteral("partitionCommentInput"));
    commentInput_->setPlaceholderText(quesail::trText(QStringLiteral("可选")));
    commentRow_ = wrapFormRow(quesail::trText(QStringLiteral("注释")), commentInput_, singleFormWidget_);
    sfLayout->addWidget(commentRow_);

    rawClauseInput_ = new TextInput(singleFormWidget_);
    rawClauseInput_->setObjectName(QStringLiteral("partitionRawClauseInput"));
    rawClauseInput_->setPlaceholderText(QStringLiteral("PARTITION p1 VALUES LESS THAN (...), PARTITION p2 ..."));
    rawClauseRow_ = wrapFormRow(quesail::trText(QStringLiteral("目标定义")), rawClauseInput_, singleFormWidget_);
    sfLayout->addWidget(rawClauseRow_);

    leftLayout->addWidget(singleFormWidget_);

    // Batch time form
    batchWidget_ = new QWidget(leftPane);
    auto* bfLayout = new QVBoxLayout(batchWidget_);
    bfLayout->setContentsMargins(0, 0, 0, 0);
    bfLayout->setSpacing(6);
    batchPrefixInput_ = new TextInput(batchWidget_);
    batchPrefixInput_->setObjectName(QStringLiteral("partitionBatchPrefixInput"));
    batchPrefixInput_->setText(QStringLiteral("p_"));
    bfLayout->addWidget(wrapFormRow(quesail::trText(QStringLiteral("分名前缀")), batchPrefixInput_, batchWidget_));

    batchGranularitySelect_ = new Select(batchWidget_);
    batchGranularitySelect_->setObjectName(QStringLiteral("partitionBatchGranularitySelect"));
    batchGranularitySelect_->addItem(quesail::trText(QStringLiteral("按日")), int(quesail::TimePartitionGranularity::Daily));
    batchGranularitySelect_->addItem(quesail::trText(QStringLiteral("按月")), int(quesail::TimePartitionGranularity::Monthly));
    batchGranularitySelect_->addItem(quesail::trText(QStringLiteral("按年")), int(quesail::TimePartitionGranularity::Yearly));
    batchGranularitySelect_->setCurrentIndex(1);
    bfLayout->addWidget(wrapFormRow(quesail::trText(QStringLiteral("时间粒度")), batchGranularitySelect_, batchWidget_));

    batchDateFormatSelect_ = new Select(batchWidget_);
    batchDateFormatSelect_->addItem(QStringLiteral("YYYY-MM-DD"), QStringLiteral("YYYY-MM-DD"));
    batchDateFormatSelect_->addItem(QStringLiteral("DATE 'YYYY-MM-DD'"), QStringLiteral("DATE"));
    batchDateFormatSelect_->addItem(QStringLiteral("TIMESTAMP"), QStringLiteral("TIMESTAMP"));
    batchDateFormatSelect_->addItem(QStringLiteral("TO_DATE(...)"), QStringLiteral("TO_DATE"));
    batchDateFormatSelect_->addItem(QStringLiteral("INT YYYYMMDD"), QStringLiteral("INT_YYYYMMDD"));
    batchDateFormatSelect_->addItem(QStringLiteral("INT YYYYMM"), QStringLiteral("INT_YYYYMM"));
    bfLayout->addWidget(wrapFormRow(quesail::trText(QStringLiteral("字面量格式")), batchDateFormatSelect_, batchWidget_));

    batchStartDateEdit_ = new QDateEdit(QDate::currentDate(), batchWidget_);
    batchStartDateEdit_->setObjectName(QStringLiteral("partitionBatchStartDate"));
    batchStartDateEdit_->setCalendarPopup(true);
    batchStartDateEdit_->setDisplayFormat(QStringLiteral("yyyy-MM-dd"));
    bfLayout->addWidget(wrapFormRow(quesail::trText(QStringLiteral("起始日期")), batchStartDateEdit_, batchWidget_));

    batchCountInput_ = new NumberInput(batchWidget_);
    batchCountInput_->setObjectName(QStringLiteral("partitionBatchCount"));
    batchCountInput_->setRange(1, 240);
    batchCountInput_->setValue(12);
    bfLayout->addWidget(wrapFormRow(quesail::trText(QStringLiteral("生成数量")), batchCountInput_, batchWidget_));

    batchCatchAllCheck_ = new CheckBox(
        caps_.usesChildTablePartitions ? quesail::trText(QStringLiteral("附带 DEFAULT 默认分区"))
                                       : quesail::trText(QStringLiteral("附带 MAXVALUE 兜底分区")),
        batchWidget_);
    bfLayout->addWidget(batchCatchAllCheck_);
    leftLayout->addWidget(batchWidget_);

    updateGlobalCheck_ = new CheckBox(quesail::trText(QStringLiteral("更新全局索引 (UPDATE GLOBAL INDEXES)")), leftPane);
    updateGlobalCheck_->setObjectName(QStringLiteral("partitionUpdateGlobalCheck"));
    updateGlobalCheck_->setChecked(true);
    leftLayout->addWidget(updateGlobalCheck_);

    detachConcurrentCheck_ = new CheckBox(quesail::trText(QStringLiteral("并发卸载 (CONCURRENTLY)")), leftPane);
    leftLayout->addWidget(detachConcurrentCheck_);

    withoutValidationCheck_ = new CheckBox(quesail::trText(QStringLiteral("跳过校验 (WITHOUT VALIDATION)")), leftPane);
    leftLayout->addWidget(withoutValidationCheck_);

    boundHintLabel_ = new QLabel(leftPane);
    boundHintLabel_->setWordWrap(true);
    leftLayout->addWidget(boundHintLabel_);
    leftLayout->addStretch(1);

    leftScroll->setWidget(leftPane);
    bottomSplit->addWidget(leftScroll);

    // Right: SQL preview
    auto* rightPane = new QWidget(bottomSplit);
    auto* rightLayout = new QVBoxLayout(rightPane);
    rightLayout->setContentsMargins(8, 6, 0, 0);
    rightLayout->setSpacing(6);
    auto* sqlHeader = new QLabel(quesail::trText(QStringLiteral("待执行 SQL 预览")), rightPane);
    rightLayout->addWidget(sqlHeader);
    sqlPreview_ = new ::SqlReadOnlyView(rightPane);
    sqlPreview_->setObjectName(QStringLiteral("partitionSqlPreview"));
    sqlPreview_->setDatabaseKind(profile_.driver);
    QWidget* previewPanel = sqlPreview_->withActions(true);
    if (auto* copyBtn = previewPanel->findChild<QToolButton*>(QStringLiteral("copySqlPreview"))) {
        connect(copyBtn, &QToolButton::clicked, this, [this] {
            setFeedback(quesail::trText(QStringLiteral("已复制 SQL 到剪贴板")));
        });
    }
    rightLayout->addWidget(previewPanel, 1);
    bottomSplit->addWidget(rightPane);
    bottomSplit->setStretchFactor(0, 1);
    bottomSplit->setStretchFactor(1, 1);

    splitter->addWidget(bottomSplit);
    splitter->setStretchFactor(0, 2);
    splitter->setStretchFactor(1, 3);
    root->addWidget(splitter, 1);

    feedbackLabel_ = new QLabel(this);
    feedbackLabel_->setWordWrap(true);
    feedbackLabel_->setObjectName(QStringLiteral("partitionFeedbackLabel"));
    root->addWidget(feedbackLabel_);

    auto* footer = new QHBoxLayout;
    footer->setSpacing(8);
    executeBtn_ = new PushButton(quesail::trText(QStringLiteral("执行操作")), this);
    executeBtn_->setObjectName(QStringLiteral("partitionExecuteBtn"));
    executeBtn_->setDefault(true);
    executeBtn_->setEnabled(!profile_.readOnly);
    connect(executeBtn_, &QPushButton::clicked, this, [this] { executeCurrentSql(); });
    closeBtn_ = new PushButton(quesail::trText(QStringLiteral("关闭")), this);
    connect(closeBtn_, &QPushButton::clicked, this, &QDialog::reject);

    footer->addStretch(1);
    footer->addWidget(closeBtn_);
    footer->addWidget(executeBtn_);
    root->addLayout(footer);

    const auto connectPreview = [this](QLineEdit* edit) {
        connect(edit, &QLineEdit::textChanged, this, [this] { refreshSqlPreview(); });
    };
    connectPreview(partNameInput_);
    connectPreview(secondPartInput_);
    connectPreview(lowerBoundInput_);
    connectPreview(upperBoundInput_);
    connectPreview(listValuesInput_);
    connectPreview(targetTableInput_);
    connectPreview(tablespaceInput_);
    connectPreview(commentInput_);
    connectPreview(rawClauseInput_);
    connectPreview(batchPrefixInput_);
    connect(hashCountInput_, qOverload<int>(&QSpinBox::valueChanged), this, [this] { refreshSqlPreview(); });
    connect(modulusInput_, qOverload<int>(&QSpinBox::valueChanged), this, [this] { refreshSqlPreview(); });
    connect(remainderInput_, qOverload<int>(&QSpinBox::valueChanged), this, [this] { refreshSqlPreview(); });
    connect(batchGranularitySelect_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this] { refreshSqlPreview(); });
    connect(batchDateFormatSelect_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this] { refreshSqlPreview(); });
    connect(batchStartDateEdit_, &QDateEdit::dateChanged, this, [this] { refreshSqlPreview(); });
    connect(batchCountInput_, qOverload<int>(&QSpinBox::valueChanged), this, [this] { refreshSqlPreview(); });
    connect(batchCatchAllCheck_, &QCheckBox::toggled, this, [this] { refreshSqlPreview(); });
    connect(updateGlobalCheck_, &QCheckBox::toggled, this, [this] { refreshSqlPreview(); });
    connect(detachConcurrentCheck_, &QCheckBox::toggled, this, [this] { refreshSqlPreview(); });
    connect(withoutValidationCheck_, &QCheckBox::toggled, this, [this] { refreshSqlPreview(); });
}

void PartitionOpsDialog::applyThemePalette() {
    const auto& spec = quesail::activeThemeSpec();
    strategyBadge_->setStyleSheet(
        QStringLiteral("background-color: %1; color: %2; border-radius: 4px; padding: 2px 8px;")
            .arg(spec.colors.accentSoft, spec.colors.accent));
    summaryLabel_->setStyleSheet(QStringLiteral("color: %1;").arg(spec.colors.textMuted));
    if (boundHintLabel_)
        boundHintLabel_->setStyleSheet(QStringLiteral("color: %1;").arg(spec.colors.textMuted));
    if (warningLabel_)
        warningLabel_->setStyleSheet(
            QStringLiteral("color: %1; background-color: %2; border: 1px solid %3; border-radius: 3px; padding: 6px 10px;")
                .arg(spec.colors.warning, spec.colors.bgSubtle, spec.colors.warning));
    if (sqlPreview_)
        sqlPreview_->refreshTheme();
}

void PartitionOpsDialog::populateOperations() {
    const QSignalBlocker blocker(opSelect_);
    opSelect_->clear();
    for (const auto op : caps_.supportedOps)
        opSelect_->addItem(quesail::partitionOpLabel(op), int(op));
}

void PartitionOpsDialog::selectOperation(quesail::PartitionOpKind op) {
    for (int i = 0; i < opSelect_->count(); ++i) {
        if (opSelect_->itemData(i).toInt() == int(op)) {
            opSelect_->setCurrentIndex(i);
            break;
        }
    }
    updateFormVisibility();
    refreshSqlPreview();
}

quesail::PartitionOpKind PartitionOpsDialog::currentOp() const {
    return static_cast<quesail::PartitionOpKind>(opSelect_->currentData().toInt());
}

void PartitionOpsDialog::updateFormVisibility() {
    const auto op = currentOp();
    const bool isBatch = (op == quesail::PartitionOpKind::BatchAddByTime);
    singleFormWidget_->setVisible(!isBatch);
    batchWidget_->setVisible(isBatch);

    const auto boundKind = static_cast<quesail::PartitionBoundKind>(boundKindSelect_->currentData().toInt());
    partNameRow_->setVisible(!isBatch && op != quesail::PartitionOpKind::Coalesce &&
                             !(op == quesail::PartitionOpKind::Add && boundKind == quesail::PartitionBoundKind::AutoHash));
    secondPartRow_->setVisible(op == quesail::PartitionOpKind::Split || op == quesail::PartitionOpKind::Merge);
    boundKindRow_->setVisible(op == quesail::PartitionOpKind::Add || op == quesail::PartitionOpKind::Attach);
    lowerRow_->setVisible((op == quesail::PartitionOpKind::Add || op == quesail::PartitionOpKind::Attach) &&
                          boundKind == quesail::PartitionBoundKind::RangeFromTo);
    upperRow_->setVisible(((op == quesail::PartitionOpKind::Add || op == quesail::PartitionOpKind::Attach) &&
                           (boundKind == quesail::PartitionBoundKind::LessThan || boundKind == quesail::PartitionBoundKind::RangeFromTo)) ||
                          op == quesail::PartitionOpKind::Split ||
                          (profile_.driver == quesail::DatabaseKind::SQLServer && op == quesail::PartitionOpKind::Merge));
    listRow_->setVisible((op == quesail::PartitionOpKind::Add || op == quesail::PartitionOpKind::Attach) &&
                         boundKind == quesail::PartitionBoundKind::ListValues);
    hashRow_->setVisible(op == quesail::PartitionOpKind::Coalesce ||
                         (op == quesail::PartitionOpKind::Add && boundKind == quesail::PartitionBoundKind::AutoHash));
    modulusRow_->setVisible((op == quesail::PartitionOpKind::Add || op == quesail::PartitionOpKind::Attach) &&
                            boundKind == quesail::PartitionBoundKind::HashModulus);
    targetTableRow_->setVisible(op == quesail::PartitionOpKind::Exchange || op == quesail::PartitionOpKind::Split ||
                                op == quesail::PartitionOpKind::Merge || op == quesail::PartitionOpKind::Attach ||
                                (op == quesail::PartitionOpKind::Detach && profile_.driver == quesail::DatabaseKind::Db2));
    tablespaceRow_->setVisible(op == quesail::PartitionOpKind::Add || op == quesail::PartitionOpKind::MoveTablespace ||
                               op == quesail::PartitionOpKind::BatchAddByTime);
    commentRow_->setVisible(caps_.supportsPartitionComments &&
                            op == quesail::PartitionOpKind::Add &&
                            boundKind != quesail::PartitionBoundKind::AutoHash);
    rawClauseRow_->setVisible(op == quesail::PartitionOpKind::Reorganize);

    updateGlobalCheck_->setVisible(caps_.supportsUpdateGlobalIndexes &&
                                   (op == quesail::PartitionOpKind::Drop || op == quesail::PartitionOpKind::Truncate ||
                                    op == quesail::PartitionOpKind::Split || op == quesail::PartitionOpKind::Merge ||
                                    op == quesail::PartitionOpKind::Exchange || op == quesail::PartitionOpKind::Rebuild ||
                                    op == quesail::PartitionOpKind::MoveTablespace));
    detachConcurrentCheck_->setVisible(caps_.supportsDetachConcurrently && op == quesail::PartitionOpKind::Detach);
    withoutValidationCheck_->setVisible(op == quesail::PartitionOpKind::Exchange &&
                                        profile_.driver != quesail::DatabaseKind::SQLServer);

    if (op == quesail::PartitionOpKind::Drop) {
        warningLabel_->setText(quesail::trText(QStringLiteral("高危操作：删除分区将永久移除该分区中的数据，执行前请确认已备份。")));
        warningLabel_->setVisible(true);
    } else if (op == quesail::PartitionOpKind::Truncate) {
        warningLabel_->setText(quesail::trText(QStringLiteral("高危操作：清空分区将永久删除该分区内的全部数据行。")));
        warningLabel_->setVisible(true);
    } else {
        warningLabel_->setVisible(false);
    }

    if (op == quesail::PartitionOpKind::Split && profile_.driver != quesail::DatabaseKind::SQLServer)
        boundHintLabel_->setText(quesail::trText(QStringLiteral("提示：在“关联分区”填写第二新分区名，在“目标 / 新分区”填写第一新分区名。")));
    else if (op == quesail::PartitionOpKind::Merge && profile_.driver != quesail::DatabaseKind::SQLServer)
        boundHintLabel_->setText(quesail::trText(QStringLiteral("提示：将“分区名”和“关联分区”合并为“目标 / 新分区”。")));
    else
        boundHintLabel_->clear();
}

QStringList PartitionOpsDialog::buildCurrentSqlStatements(QString* errorOut) const {
    const auto op = currentOp();
    if (op == quesail::PartitionOpKind::BatchAddByTime) {
        quesail::TimePartitionBatchSpec batch;
        batch.prefix = batchPrefixInput_->text();
        batch.granularity = static_cast<quesail::TimePartitionGranularity>(batchGranularitySelect_->currentData().toInt());
        batch.dateFormat = batchDateFormatSelect_->currentData().toString();
        batch.startDate = batchStartDateEdit_->date();
        batch.count = batchCountInput_->value();
        batch.includeCatchAll = batchCatchAllCheck_->isChecked();
        batch.tablespace = tablespaceInput_->text();

        const auto items = quesail::generateTimePartitionItems(profile_.driver, batch);
        QStringList stmts;
        for (const auto& item : items) {
            quesail::PartitionOpRequest req;
            req.op = quesail::PartitionOpKind::Add;
            req.schema = tableNode_.schema.isEmpty() ? tableNode_.database : tableNode_.schema;
            req.tableName = tableNode_.object;
            req.partitionName = item.name;
            req.boundKind = item.boundKind;
            req.lowerBound = item.lowerBound;
            req.upperBound = item.upperBound;
            req.tablespace = item.tablespace;
            req.sqlServerFunctionName = spec_.sqlServerFunctionName;
            req.sqlServerSchemeName = spec_.sqlServerSchemeName;
            QString itemErr;
            const auto partSql = quesail::buildPartitionOpSql(profile_.driver, req, &itemErr);
            if (!itemErr.isEmpty()) {
                if (errorOut)
                    *errorOut = itemErr;
                return {};
            }
            stmts.append(partSql);
        }
        return stmts;
    }

    quesail::PartitionOpRequest req;
    req.op = op;
    req.schema = tableNode_.schema.isEmpty() ? tableNode_.database : tableNode_.schema;
    req.tableName = tableNode_.object;
    req.partitionName = partNameInput_->text().trimmed();
    req.secondPartitionName = secondPartInput_->text().trimmed();
    req.targetTableName = targetTableInput_->text().trimmed();
    req.boundKind = static_cast<quesail::PartitionBoundKind>(boundKindSelect_->currentData().toInt());
    req.lowerBound = lowerBoundInput_->text().trimmed();
    req.upperBound = upperBoundInput_->text().trimmed();
    req.listValues = listValuesInput_->text().trimmed();
    req.modulus = modulusInput_->value();
    req.remainder = remainderInput_->value();
    req.hashCount = hashCountInput_->value();
    req.tablespace = tablespaceInput_->text().trimmed();
    req.comment = commentInput_->text().trimmed();
    req.rawClause = rawClauseInput_->text().trimmed();
    req.sqlServerFunctionName = spec_.sqlServerFunctionName;
    req.sqlServerSchemeName = spec_.sqlServerSchemeName;
    req.updateGlobalIndexes = updateGlobalCheck_->isChecked();
    req.detachConcurrently = detachConcurrentCheck_->isChecked();
    req.withoutValidation = withoutValidationCheck_->isChecked();
    return quesail::buildPartitionOpSql(profile_.driver, req, errorOut);
}

void PartitionOpsDialog::refreshSqlPreview() {
    QString err;
    const QStringList stmts = buildCurrentSqlStatements(&err);
    if (!err.isEmpty()) {
        sqlPreview_->setSourceSql(QStringLiteral("-- ") + err);
    } else if (stmts.isEmpty()) {
        sqlPreview_->setSourceSql(QStringLiteral("-- ") + quesail::trText(QStringLiteral("暂无可执行 SQL")));
    } else {
        sqlPreview_->setSourceSql(stmts.join(QStringLiteral("\n")));
    }
}

void PartitionOpsDialog::populatePartitionTable() {
    tableModel_->removeRows(0, tableModel_->rowCount());
    for (int i = 0; i < int(spec_.partitions.size()); ++i) {
        const auto& p = spec_.partitions.at(i);
        const QString subText = p.isSubpartitioned
            ? quesail::trText(QStringLiteral("是 (%1)")).arg(int(p.subpartitions.size()))
            : QStringLiteral("—");
        tableModel_->appendRow(QList<QStandardItem*>{
            new QStandardItem(p.name),
            new QStandardItem(p.ordinalPosition > 0 ? QString::number(p.ordinalPosition) : QStringLiteral("—")),
            new QStandardItem(quesail::formatPartitionBoundDisplay(p)),
            new QStandardItem(subText),
            new QStandardItem(p.tablespace.isEmpty() ? QStringLiteral("—") : p.tablespace),
            new QStandardItem(p.estimatedRows >= 0 ? QString::number(p.estimatedRows) : QStringLiteral("—")),
            new QStandardItem(formatBytesReadable(p.dataBytes)),
            new QStandardItem(formatBytesReadable(p.indexBytes)),
            new QStandardItem(p.comment.isEmpty() ? QStringLiteral("—") : p.comment)
        });
    }
    quesail::ui::autoFitGridColumns(tableView_, 360);
    if (spec_.enabled) {
        QString keyText = spec_.keyExpression.isEmpty() ? spec_.keyColumns.join(QStringLiteral(", ")) : spec_.keyExpression;
        summaryLabel_->setText(
            quesail::trText(QStringLiteral("策略：%1 · 分区键：%2 · 共 %3 个分区"))
                .arg(quesail::partitionStrategyLabel(spec_.strategy),
                     keyText.isEmpty() ? QStringLiteral("—") : keyText)
                .arg(int(spec_.partitions.size())));
    } else {
        summaryLabel_->setText(quesail::trText(QStringLiteral("当前表未启用分区，或无法读取分区元数据。")));
    }
}

void PartitionOpsDialog::setFeedback(const QString& text, bool isError, bool isWarning) {
    const auto& c = quesail::activeThemeSpec().colors;
    const QString color = isError ? c.danger : (isWarning ? c.warning : c.textMuted);
    feedbackLabel_->setStyleSheet(QStringLiteral("color: %1;").arg(color));
    feedbackLabel_->setText(text);
}

void PartitionOpsDialog::loadPartitionsAsync() {
    if (busy_ || closing_)
        return;
    busy_ = true;
    refreshBtn_->setEnabled(false);
    executeBtn_->setEnabled(false);
    setFeedback(quesail::trText(QStringLiteral("正在读取分区元数据")));
    const auto profile = resolveProfile_ ? resolveProfile_().value_or(profile_) : profile_;
    const auto targetNode = tableNode_;
    const auto cancel = cancel_;
    QPointer<PartitionOpsDialog> guard(this);
    std::thread([guard, profile, targetNode, cancel] {
        quesail::TablePartitionSpec loaded;
        QString err;
        try {
            auto scoped = quesail::scopeDatabase(profile, targetNode);
            auto db = quesail::connectDatabase(scoped);
            loaded = quesail::readTablePartitionSpec(*db, scoped, targetNode, cancel);
        } catch (const std::exception& ex) {
            err = QString::fromUtf8(ex.what());
        }
        if (!guard)
            return;
        QMetaObject::invokeMethod(guard, [guard, loaded, err] {
            if (!guard || guard->closing_)
                return;
            guard->busy_ = false;
            guard->refreshBtn_->setEnabled(true);
            guard->executeBtn_->setEnabled(!guard->profile_.readOnly);
            if (!err.isEmpty()) {
                guard->setFeedback(err, true);
                return;
            }
            guard->spec_ = loaded;
            guard->populatePartitionTable();
            guard->refreshSqlPreview();
            guard->setFeedback(quesail::trText(QStringLiteral("分区信息已更新")));
        }, Qt::QueuedConnection);
    }).detach();
}

void PartitionOpsDialog::executeCurrentSql() {
    if (busy_ || closing_)
        return;
    if (profile_.readOnly) {
        setFeedback(quesail::trText(QStringLiteral("只读连接不允许执行分区变更操作。")), false, true);
        return;
    }
    QString err;
    const QStringList stmts = buildCurrentSqlStatements(&err);
    if (!err.isEmpty() || stmts.isEmpty()) {
        setFeedback(err.isEmpty() ? quesail::trText(QStringLiteral("没有可执行的 SQL 语句。")) : err, true);
        return;
    }
    const auto op = currentOp();
    if (op == quesail::PartitionOpKind::Drop || op == quesail::PartitionOpKind::Truncate) {
        const auto confirm = MessageDialog::question(
            this,
            quesail::trText(QStringLiteral("确认高危分区操作")),
            quesail::trText(QStringLiteral("即将执行以下不可逆操作，是否继续？\n\n%1")).arg(stmts.join(QLatin1Char('\n'))),
            QMessageBox::Yes | QMessageBox::Cancel,
            QMessageBox::Cancel);
        if (confirm != QMessageBox::Yes)
            return;
    }

    busy_ = true;
    refreshBtn_->setEnabled(false);
    executeBtn_->setEnabled(false);
    setFeedback(quesail::trText(QStringLiteral("正在执行 %1 条分区 SQL")).arg(int(stmts.size())));

    const auto profile = resolveProfile_ ? resolveProfile_().value_or(profile_) : profile_;
    const auto targetNode = tableNode_;
    const auto cancel = cancel_;
    QPointer<PartitionOpsDialog> guard(this);
    std::thread([guard, profile, targetNode, stmts, cancel] {
        QString runErr;
        try {
            auto scoped = quesail::scopeDatabase(profile, targetNode);
            auto db = quesail::connectDatabase(scoped);
            for (const QString& rawSql : stmts) {
                if (cancel && cancel->load())
                    break;
                QString sql = rawSql.trimmed();
                if (sql.endsWith(QLatin1Char(';')) && profile.driver != quesail::DatabaseKind::Oracle &&
                    profile.driver != quesail::DatabaseKind::OceanBaseOracle) {
                    sql.chop(1);
                }
                const auto res = db->execute(sql, {100, 1024 * 1024, 65536}, cancel);
                if (res.cancelled) {
                    runErr = quesail::trText(QStringLiteral("操作已取消"));
                    break;
                }
                if (!res.error.isEmpty()) {
                    runErr = res.error;
                    break;
                }
            }
        } catch (const std::exception& ex) {
            runErr = QString::fromUtf8(ex.what());
        }
        if (!guard)
            return;
        QMetaObject::invokeMethod(guard, [guard, runErr] {
            if (!guard || guard->closing_)
                return;
            guard->busy_ = false;
            guard->refreshBtn_->setEnabled(true);
            guard->executeBtn_->setEnabled(!guard->profile_.readOnly);
            if (!runErr.isEmpty()) {
                guard->setFeedback(runErr, true);
                return;
            }
            guard->setFeedback(quesail::trText(QStringLiteral("分区操作执行成功")));
            emit guard->partitionsChanged(guard->profile_.id, guard->tableNode_);
            guard->loadPartitionsAsync();
        }, Qt::QueuedConnection);
    }).detach();
}

void PartitionOpsDialog::setPartitionSpecForTest(const quesail::TablePartitionSpec& spec) {
    spec_ = spec;
    populatePartitionTable();
    refreshSqlPreview();
}

QString PartitionOpsDialog::sqlPreviewText() const {
    return sqlPreview_ ? sqlPreview_->toPlainText() : QString{};
}

void PartitionOpsDialog::setBoundInputsForTest(const QString& partName, const QString& lower, const QString& upper) {
    partNameInput_->setText(partName);
    lowerBoundInput_->setText(lower);
    upperBoundInput_->setText(upper);
    refreshSqlPreview();
}

void PartitionOpsDialog::setBatchTimeInputsForTest(const QString& prefix,
                                                   quesail::TimePartitionGranularity gran,
                                                   const QDate& start,
                                                   int count,
                                                   bool includeCatchAll) {
    batchPrefixInput_->setText(prefix);
    for (int i = 0; i < batchGranularitySelect_->count(); ++i) {
        if (batchGranularitySelect_->itemData(i).toInt() == int(gran)) {
            batchGranularitySelect_->setCurrentIndex(i);
            break;
        }
    }
    batchStartDateEdit_->setDate(start);
    batchCountInput_->setValue(count);
    batchCatchAllCheck_->setChecked(includeCatchAll);
    refreshSqlPreview();
}

bool PartitionOpsDialog::isUpdateGlobalIndexesChecked() const {
    return updateGlobalCheck_ && updateGlobalCheck_->isChecked();
}

} // namespace quesail::ui
