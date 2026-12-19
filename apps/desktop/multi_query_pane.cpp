#include "multi_query_pane.hpp"

#include "components.hpp"
#include "editor.hpp"
#include "message_dialog.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/i18n.hpp"
#include "quesail/sql/compiler/worker_stack.hpp"
#include "quesail/ui_theme.hpp"
#include "quick_action_icons.hpp"
#include "result_grid.hpp"
#include "result_model.hpp"

#include <QAbstractItemView>
#include <QCheckBox>
#include <QFrame>
#include <QHeaderView>
#include <QHBoxLayout>
#include <QItemSelectionModel>
#include <QLabel>
#include <QMetaObject>
#include <QSet>
#include <QSignalBlocker>
#include <QSplitter>
#include <QStyledItemDelegate>
#include <QTabWidget>
#include <QTableView>
#include <QThread>
#include <QUuid>
#include <QVBoxLayout>
#include <algorithm>
#include <atomic>
#include <exception>

using namespace quesail;

namespace {

class TargetNamespaceDelegate final : public QStyledItemDelegate {
public:
    TargetNamespaceDelegate(const MultiQueryTargetModel *model,
                            MultiQueryPane::CachedNamespacesFn cachedNamespaces,
                            QObject *parent = nullptr)
        : QStyledItemDelegate(parent),
          model_(model),
          cachedNamespaces_(std::move(cachedNamespaces)) {}

    QWidget *createEditor(QWidget *parent, const QStyleOptionViewItem &, const QModelIndex &index) const override {
        auto *select = new quesail::ui::Select(parent);
        select->setEditable(true);
        select->setInsertPolicy(QComboBox::NoInsert);

        const int srcRow = model_->sourceRowForVisible(index.row());
        if (srcRow >= 0 && srcRow < model_->rows().size() && cachedNamespaces_) {
            const auto &spec = model_->rows().at(srcRow).spec;
            const auto nodes = cachedNamespaces_(spec.profileId);
            QStringList items;
            const bool wantSchema = (index.column() == MultiQueryTargetModel::ColSchema);
            for (const auto &node : nodes) {
                if (wantSchema && node.kind == QLatin1String("schema") && !node.schema.isEmpty()) {
                    if (!items.contains(node.schema))
                        items << node.schema;
                } else if (!wantSchema && node.kind == QLatin1String("database") && !node.database.isEmpty()) {
                    if (!items.contains(node.database))
                        items << node.database;
                }
            }
            if (!items.isEmpty())
                select->addItems(items);
        }
        return select;
    }

    void setEditorData(QWidget *editor, const QModelIndex &index) const override {
        if (auto *select = qobject_cast<QComboBox *>(editor))
            select->setEditText(index.data(Qt::EditRole).toString());
        else
            QStyledItemDelegate::setEditorData(editor, index);
    }

    void setModelData(QWidget *editor, QAbstractItemModel *model, const QModelIndex &index) const override {
        if (auto *select = qobject_cast<QComboBox *>(editor))
            model->setData(index, select->currentText().trimmed(), Qt::EditRole);
        else
            QStyledItemDelegate::setModelData(editor, model, index);
    }

private:
    const MultiQueryTargetModel *model_;
    MultiQueryPane::CachedNamespacesFn cachedNamespaces_;
};

QVector<DatabaseKind> commonSourceDialects() {
    return {
        DatabaseKind::MySQL,
        DatabaseKind::PostgreSQL,
        DatabaseKind::Oracle,
        DatabaseKind::Dameng,
        DatabaseKind::OceanBase,
        DatabaseKind::OceanBaseOracle,
        DatabaseKind::SQLServer,
        DatabaseKind::SQLite,
        DatabaseKind::MariaDB,
        DatabaseKind::TiDB,
        DatabaseKind::ClickHouse,
        DatabaseKind::Db2,
    };
}

} // namespace

MultiQueryPane::MultiQueryPane(const QVector<ConnectionProfile> *profiles,
                               AuthenticateFn authenticate,
                               OpenSqlFn openSql,
                               CachedNamespacesFn cachedNamespaces,
                               QString presetsFilePath,
                               QWidget *parent)
    : WorkspacePane(parent),
      profiles_(profiles),
      authenticate_(std::move(authenticate)),
      openSql_(std::move(openSql)),
      cachedNamespaces_(std::move(cachedNamespaces)),
      presetsFilePath_(std::move(presetsFilePath)) {
    kind = WorkspaceTabKind::Query;
    setObjectName(QStringLiteral("multiQueryPane"));
    buildUi();
    loadPresets();
    refreshConnections();
    quesail::ui::bindThemeRefresh(this, [this] { applyThemeStyling(); });
    applyThemeStyling();
    updateActionStates();
}

MultiQueryPane::~MultiQueryPane() {
    if (activeCancel_)
        activeCancel_->store(true);
    for (auto &row : targetModel_->mutableRows()) {
        if (row.targetCancel)
            row.targetCancel->store(true);
    }
    if (activeThread_ && activeThread_->isRunning())
        activeThread_->wait(1500);
}

void MultiQueryPane::setBusy(bool busy) {
    externalBusy_ = busy;
    updateActionStates();
}

void MultiQueryPane::buildUi() {
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(8, 8, 8, 8);
    root->setSpacing(6);

    // Top primary toolbar
    auto *toolbarCard = new QFrame(this);
    quesail::ui::styleCardPanel(toolbarCard);
    auto *toolbarVBox = new QVBoxLayout(toolbarCard);
    toolbarVBox->setContentsMargins(6, 4, 6, 4);
    toolbarVBox->setSpacing(4);

    auto *primaryRow = new QHBoxLayout;
    quesail::ui::compactToolbarRow(primaryRow, 2, 2, 2);
    primaryRow->setSpacing(6);

    runButton_ = new quesail::ui::Button(QStringLiteral("执行"), QStringLiteral("multiQueryRun"),
                                         quesail::ui::QuickActionIcon::Run, toolbarCard);
    runButton_->setProperty("primary", true);
    stopButton_ = new quesail::ui::Button(QStringLiteral("停止"), QStringLiteral("multiQueryStop"),
                                          quesail::ui::QuickActionIcon::Stop, toolbarCard);
    retryFailedButton_ = new quesail::ui::Button(QStringLiteral("仅重试失败"), QStringLiteral("multiQueryRetryFailed"),
                                                 quesail::ui::QuickActionIcon::Refresh, toolbarCard);
    previewButton_ = new quesail::ui::Button(QStringLiteral("预览转换"), QStringLiteral("multiQueryPreview"),
                                             quesail::ui::QuickActionIcon::Check, toolbarCard);
    exportButton_ = new quesail::ui::Button(QStringLiteral("导出结果"), QStringLiteral("multiQueryExport"),
                                            quesail::ui::QuickActionIcon::Export, toolbarCard);

    primaryRow->addWidget(runButton_);
    primaryRow->addWidget(stopButton_);
    primaryRow->addWidget(retryFailedButton_);
    primaryRow->addWidget(previewButton_);
    primaryRow->addWidget(exportButton_);
    primaryRow->addSpacing(8);

    auto *dialectLabel = new QLabel(quesail::trText(QStringLiteral("源方言")), toolbarCard);
    sourceDialectSelect_ = new quesail::ui::Select(toolbarCard);
    sourceDialectSelect_->setObjectName(QStringLiteral("multiQuerySourceDialect"));
    populateSourceDialects();
    primaryRow->addWidget(dialectLabel);
    primaryRow->addWidget(sourceDialectSelect_);
    primaryRow->addStretch(1);

    auto *presetLabel = new QLabel(quesail::trText(QStringLiteral("方案")), toolbarCard);
    presetSelect_ = new quesail::ui::Select(toolbarCard);
    presetSelect_->setObjectName(QStringLiteral("multiQueryPresetSelect"));
    presetSelect_->setMinimumWidth(150);
    savePresetButton_ = new quesail::ui::Button(QStringLiteral("保存方案"), QStringLiteral("multiQuerySavePreset"),
                                                quesail::ui::QuickActionIcon::Save, toolbarCard);
    deletePresetButton_ = new quesail::ui::Button(QStringLiteral("删除方案"), QStringLiteral("multiQueryDeletePreset"),
                                                  quesail::ui::QuickActionIcon::Remove, toolbarCard);
    primaryRow->addWidget(presetLabel);
    primaryRow->addWidget(presetSelect_);
    primaryRow->addWidget(savePresetButton_);
    primaryRow->addWidget(deletePresetButton_);
    toolbarVBox->addLayout(primaryRow);

    // Secondary options bar
    auto *optionsRow = new QHBoxLayout;
    quesail::ui::compactToolbarRow(optionsRow, 2, 2, 2);
    optionsRow->setSpacing(10);

    readOnlyGuardCheck_ = new quesail::ui::CheckBox(quesail::trText(QStringLiteral("只读保护")), toolbarCard);
    readOnlyGuardCheck_->setObjectName(QStringLiteral("multiQueryReadOnlyGuard"));
    readOnlyGuardCheck_->setChecked(true);
    readOnlyGuardCheck_->setToolTip(quesail::trText(QStringLiteral("默认开启。仅允许只读查询，需手动取消勾选才可执行写入或 DDL")));

    autoConvertCheck_ = new quesail::ui::CheckBox(quesail::trText(QStringLiteral("自动转换异构方言")), toolbarCard);
    autoConvertCheck_->setObjectName(QStringLiteral("multiQueryAutoConvert"));
    autoConvertCheck_->setChecked(true);

    allowDegradedCheck_ = new quesail::ui::CheckBox(quesail::trText(QStringLiteral("允许近似降级执行")), toolbarCard);
    allowDegradedCheck_->setObjectName(QStringLiteral("multiQueryAllowDegraded"));
    allowDegradedCheck_->setChecked(false);

    perTargetTxCheck_ = new quesail::ui::CheckBox(quesail::trText(QStringLiteral("单目标事务")), toolbarCard);
    perTargetTxCheck_->setObjectName(QStringLiteral("multiQueryPerTargetTx"));
    perTargetTxCheck_->setChecked(false);
    perTargetTxCheck_->setToolTip(quesail::trText(QStringLiteral("仅保证单个目标库内部事务（DDL 可能触发隐式提交，不跨库回滚）")));

    failFastCheck_ = new quesail::ui::CheckBox(quesail::trText(QStringLiteral("遇错即停")), toolbarCard);
    failFastCheck_->setObjectName(QStringLiteral("multiQueryFailFast"));
    failFastCheck_->setChecked(false);

    auto *concurrencyLabel = new QLabel(quesail::trText(QStringLiteral("并发")), toolbarCard);
    concurrencySpin_ = new quesail::ui::NumberInput(toolbarCard);
    concurrencySpin_->setObjectName(QStringLiteral("multiQueryConcurrency"));
    concurrencySpin_->setRange(1, 16);
    concurrencySpin_->setValue(4);
    auto *perConnLabel = new QLabel(quesail::trText(QStringLiteral("每连接并发")), toolbarCard);
    perConnConcurrencySpin_ = new quesail::ui::NumberInput(toolbarCard);
    perConnConcurrencySpin_->setObjectName(QStringLiteral("multiQueryPerConnConcurrency"));
    perConnConcurrencySpin_->setRange(1, 16);
    perConnConcurrencySpin_->setValue(2);
    reuseSessionCheck_ = new quesail::ui::CheckBox(quesail::trText(QStringLiteral("复用同连接会话")), toolbarCard);
    reuseSessionCheck_->setObjectName(QStringLiteral("multiQueryReuseSession"));
    reuseSessionCheck_->setChecked(true);
    reuseSessionCheck_->setToolTip(quesail::trText(QStringLiteral("同一连接展开多个库/Schema 时复用连接会话（PostgreSQL 跨库自动建连）")));

    auto *limitLabel = new QLabel(quesail::trText(QStringLiteral("单库行数上限")), toolbarCard);
    rowLimitSpin_ = new quesail::ui::NumberInput(toolbarCard);
    rowLimitSpin_->setObjectName(QStringLiteral("multiQueryRowLimit"));
    rowLimitSpin_->setRange(10, 50000);
    rowLimitSpin_->setSingleStep(100);
    rowLimitSpin_->setValue(1000);

    optionsRow->addWidget(readOnlyGuardCheck_);
    optionsRow->addWidget(autoConvertCheck_);
    optionsRow->addWidget(allowDegradedCheck_);
    optionsRow->addWidget(perTargetTxCheck_);
    optionsRow->addWidget(failFastCheck_);
    optionsRow->addSpacing(6);
    optionsRow->addWidget(concurrencyLabel);
    optionsRow->addWidget(concurrencySpin_);
    optionsRow->addWidget(perConnLabel);
    optionsRow->addWidget(perConnConcurrencySpin_);
    optionsRow->addWidget(reuseSessionCheck_);
    optionsRow->addWidget(limitLabel);
    optionsRow->addWidget(rowLimitSpin_);
    optionsRow->addStretch(1);
    toolbarVBox->addLayout(optionsRow);
    root->addWidget(toolbarCard);

    // Main horizontal splitter: Left Target List | Right SQL + Results
    auto *horizontalSplitter = new QSplitter(Qt::Horizontal, this);
    horizontalSplitter->setChildrenCollapsible(false);

    // Left Target Panel
    auto *targetCard = new QFrame(horizontalSplitter);
    quesail::ui::styleCardPanel(targetCard);
    auto *targetLayout = new QVBoxLayout(targetCard);
    targetLayout->setContentsMargins(8, 8, 8, 8);
    targetLayout->setSpacing(6);

    auto *targetHeader = new QHBoxLayout;
    auto *targetTitle = new QLabel(quesail::trText(QStringLiteral("目标连接列表")), targetCard);
    targetTitle->setObjectName(QStringLiteral("sectionTitle"));
    expandScopesButton_ = new quesail::ui::Button(QStringLiteral("展开库/Schema"), QStringLiteral("multiQueryExpandScopes"), targetCard);
    selectNonProdButton_ = new quesail::ui::Button(QStringLiteral("全选非生产"), QStringLiteral("multiQuerySelectNonProd"), targetCard);
    clearSelectionButton_ = new quesail::ui::Button(QStringLiteral("清空"), QStringLiteral("multiQueryClearSelection"), targetCard);
    targetHeader->addWidget(targetTitle);
    targetHeader->addStretch(1);
    targetHeader->addWidget(expandScopesButton_);
    targetHeader->addWidget(selectNonProdButton_);
    targetHeader->addWidget(clearSelectionButton_);
    targetLayout->addLayout(targetHeader);

    auto *filterRow = new QHBoxLayout;
    targetFilterInput_ = new quesail::ui::TextInput(targetCard);
    targetFilterInput_->setObjectName(QStringLiteral("multiQueryTargetFilter"));
    targetFilterInput_->setPlaceholderText(quesail::trText(QStringLiteral("筛选连接名、类型或库名")));
    envFilterSelect_ = new quesail::ui::Select(targetCard);
    envFilterSelect_->setObjectName(QStringLiteral("multiQueryEnvFilter"));
    envFilterSelect_->addItem(quesail::trText(QStringLiteral("全部环境")), -1);
    envFilterSelect_->addItem(quesail::trText(QStringLiteral("开发")), static_cast<int>(ConnectionEnvironment::Development));
    envFilterSelect_->addItem(quesail::trText(QStringLiteral("测试")), static_cast<int>(ConnectionEnvironment::Testing));
    envFilterSelect_->addItem(quesail::trText(QStringLiteral("预发")), static_cast<int>(ConnectionEnvironment::Staging));
    envFilterSelect_->addItem(quesail::trText(QStringLiteral("生产")), static_cast<int>(ConnectionEnvironment::Production));
    filterRow->addWidget(targetFilterInput_, 1);
    filterRow->addWidget(envFilterSelect_);
    targetLayout->addLayout(filterRow);

    targetModel_ = new MultiQueryTargetModel(this);
    targetsTable_ = new QTableView(targetCard);
    targetsTable_->setObjectName(QStringLiteral("multiQueryTargetsTable"));
    targetsTable_->setModel(targetModel_);
    targetsTable_->setAlternatingRowColors(true);
    targetsTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    targetsTable_->setSelectionMode(QAbstractItemView::SingleSelection);
    targetsTable_->setContextMenuPolicy(Qt::CustomContextMenu);
    targetsTable_->verticalHeader()->setVisible(false);
    targetsTable_->verticalHeader()->setDefaultSectionSize(28);
    targetsTable_->setItemDelegateForColumn(
        MultiQueryTargetModel::ColDatabase,
        new TargetNamespaceDelegate(targetModel_, cachedNamespaces_, targetsTable_));
    targetsTable_->setItemDelegateForColumn(
        MultiQueryTargetModel::ColSchema,
        new TargetNamespaceDelegate(targetModel_, cachedNamespaces_, targetsTable_));
    auto *th = targetsTable_->horizontalHeader();
    th->setStretchLastSection(true);
    targetsTable_->setColumnWidth(MultiQueryTargetModel::ColCheck, 44);
    targetsTable_->setColumnWidth(MultiQueryTargetModel::ColConnection, 175);
    targetsTable_->setColumnWidth(MultiQueryTargetModel::ColDriver, 110);
    targetsTable_->setColumnWidth(MultiQueryTargetModel::ColDatabase, 95);
    targetsTable_->setColumnWidth(MultiQueryTargetModel::ColSchema, 95);
    targetsTable_->setColumnWidth(MultiQueryTargetModel::ColSqlStatus, 110);
    targetLayout->addWidget(targetsTable_, 1);
    horizontalSplitter->addWidget(targetCard);

    // Right Vertical Splitter: Editors | Output Tabs
    auto *rightSplitter = new QSplitter(Qt::Vertical, horizontalSplitter);
    rightSplitter->setChildrenCollapsible(false);

    // Top-right SQL Editor tabs
    auto *editorFrame = new QFrame(rightSplitter);
    quesail::ui::styleCardPanel(editorFrame);
    auto *editorFrameLayout = new QVBoxLayout(editorFrame);
    editorFrameLayout->setContentsMargins(4, 4, 4, 4);
    editorFrameLayout->setSpacing(4);

    editorTabs_ = new QTabWidget(editorFrame);
    editorTabs_->setObjectName(QStringLiteral("multiQueryEditorTabs"));

    auto *masterPage = new QWidget(editorTabs_);
    auto *masterLayout = new QVBoxLayout(masterPage);
    masterLayout->setContentsMargins(0, 0, 0, 0);
    masterEditor_ = new SqlEditor(masterPage);
    masterEditor_->setObjectName(QStringLiteral("multiQueryMasterEditor"));
    masterEditor_->setPlainText(QStringLiteral("SELECT 1 AS ping;"));
    masterEditor_->setDiagnosticContext(DatabaseKind::MySQL);
    masterLayout->addWidget(masterEditor_, 1);
    editorTabs_->addTab(masterPage, quesail::trText(QStringLiteral("公共 SQL")));

    auto *overridePage = new QWidget(editorTabs_);
    auto *overrideLayout = new QVBoxLayout(overridePage);
    overrideLayout->setContentsMargins(4, 4, 4, 4);
    overrideLayout->setSpacing(4);

    auto *overrideHeader = new QHBoxLayout;
    overrideTargetLabel_ = new QLabel(quesail::trText(QStringLiteral("未选择目标连接")), overridePage);
    overrideStatusLabel_ = new QLabel(overridePage);
    overrideStatusLabel_->setObjectName(QStringLiteral("muted"));
    saveOverrideButton_ = new quesail::ui::Button(QStringLiteral("保存目标覆写"), QStringLiteral("multiQuerySaveOverride"), overridePage);
    clearOverrideButton_ = new quesail::ui::Button(QStringLiteral("清除覆写"), QStringLiteral("multiQueryClearOverride"), overridePage);
    applySameDialectButton_ = new quesail::ui::Button(QStringLiteral("应用到同方言目标"), QStringLiteral("multiQueryApplySameDialect"), overridePage);
    overrideHeader->addWidget(overrideTargetLabel_);
    overrideHeader->addWidget(overrideStatusLabel_, 1);
    overrideHeader->addWidget(saveOverrideButton_);
    overrideHeader->addWidget(clearOverrideButton_);
    overrideHeader->addWidget(applySameDialectButton_);
    overrideLayout->addLayout(overrideHeader);

    overrideEditor_ = new SqlEditor(overridePage);
    overrideEditor_->setObjectName(QStringLiteral("multiQueryOverrideEditor"));
    overrideLayout->addWidget(overrideEditor_, 1);
    editorTabs_->addTab(overridePage, quesail::trText(QStringLiteral("目标 SQL 预览与覆写")));

    editorFrameLayout->addWidget(editorTabs_, 1);
    rightSplitter->addWidget(editorFrame);

    // Bottom-right Output tabs
    outputTabs_ = new QTabWidget(rightSplitter);
    outputTabs_->setObjectName(QStringLiteral("multiQueryOutputTabs"));

    // Tab 1: Summary
    summaryModel_ = new MultiQuerySummaryModel(this);
    summaryTable_ = new QTableView(outputTabs_);
    summaryTable_->setObjectName(QStringLiteral("multiQuerySummaryTable"));
    summaryTable_->setModel(summaryModel_);
    summaryTable_->setAlternatingRowColors(true);
    summaryTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    summaryTable_->setSelectionMode(QAbstractItemView::SingleSelection);
    summaryTable_->setContextMenuPolicy(Qt::CustomContextMenu);
    summaryTable_->verticalHeader()->setVisible(false);
    summaryTable_->verticalHeader()->setDefaultSectionSize(26);
    summaryTable_->horizontalHeader()->setStretchLastSection(true);
    summaryTable_->setColumnWidth(MultiQuerySummaryModel::ColConnection, 160);
    summaryTable_->setColumnWidth(MultiQuerySummaryModel::ColDriver, 120);
    summaryTable_->setColumnWidth(MultiQuerySummaryModel::ColNamespace, 120);
    summaryTable_->setColumnWidth(MultiQuerySummaryModel::ColState, 80);
    summaryTable_->setColumnWidth(MultiQuerySummaryModel::ColElapsed, 80);
    summaryTable_->setColumnWidth(MultiQuerySummaryModel::ColRows, 90);
    summaryTable_->setColumnWidth(MultiQuerySummaryModel::ColAffected, 80);
    outputTabs_->addTab(summaryTable_, quesail::trText(QStringLiteral("执行总览")));

    // Tab 2: Per-target ResultGrid
    auto *perTargetPage = new QWidget(outputTabs_);
    auto *perTargetLayout = new QVBoxLayout(perTargetPage);
    perTargetLayout->setContentsMargins(4, 4, 4, 4);
    perTargetLayout->setSpacing(4);
    auto *perTargetBar = new QHBoxLayout;
    perTargetSelect_ = new quesail::ui::Select(perTargetPage);
    perTargetSelect_->setObjectName(QStringLiteral("multiQueryPerTargetSelect"));
    perTargetSelect_->setMinimumWidth(200);
    perTargetResultSetSelect_ = new quesail::ui::Select(perTargetPage);
    perTargetResultSetSelect_->setObjectName(QStringLiteral("multiQueryResultSetSelect"));
    perTargetMessageLabel_ = new QLabel(perTargetPage);
    perTargetMessageLabel_->setObjectName(QStringLiteral("muted"));
    perTargetBar->addWidget(new QLabel(quesail::trText(QStringLiteral("目标连接")), perTargetPage));
    perTargetBar->addWidget(perTargetSelect_);
    perTargetBar->addWidget(new QLabel(quesail::trText(QStringLiteral("结果集")), perTargetPage));
    perTargetBar->addWidget(perTargetResultSetSelect_);
    perTargetBar->addWidget(perTargetMessageLabel_, 1);
    perTargetLayout->addLayout(perTargetBar);

    perTargetGrid_ = new quesail::ui::ObjectGrid(perTargetPage);
    perTargetGrid_->setObjectName(QStringLiteral("multiQueryPerTargetGrid"));
    quesail::ui::installResultHeader(perTargetGrid_);
    perTargetResultModel_ = new ResultModel(perTargetGrid_);
    perTargetGrid_->setModel(perTargetResultModel_);
    quesail::ui::configureResultGrid(perTargetGrid_);
    perTargetLayout->addWidget(perTargetGrid_, 1);
    outputTabs_->addTab(perTargetPage, quesail::trText(QStringLiteral("单目标结果")));

    // Tab 3: Unified Stacked View
    auto *unifiedPage = new QWidget(outputTabs_);
    auto *unifiedLayout = new QVBoxLayout(unifiedPage);
    unifiedLayout->setContentsMargins(4, 4, 4, 4);
    unifiedLayout->setSpacing(4);
    auto *unifiedBar = new QHBoxLayout;
    caseInsensitiveMergeCheck_ = new quesail::ui::CheckBox(quesail::trText(QStringLiteral("列名忽略大小写合并")), unifiedPage);
    caseInsensitiveMergeCheck_->setObjectName(QStringLiteral("multiQueryCaseInsensitiveMerge"));
    caseInsensitiveMergeCheck_->setChecked(true);
    unifiedStatusLabel_ = new QLabel(unifiedPage);
    unifiedStatusLabel_->setObjectName(QStringLiteral("muted"));
    unifiedBar->addWidget(caseInsensitiveMergeCheck_);
    unifiedBar->addWidget(unifiedStatusLabel_, 1);
    unifiedLayout->addLayout(unifiedBar);

    unifiedGrid_ = new quesail::ui::ObjectGrid(unifiedPage);
    unifiedGrid_->setObjectName(QStringLiteral("multiQueryUnifiedGrid"));
    quesail::ui::installResultHeader(unifiedGrid_);
    unifiedResultModel_ = new ResultModel(unifiedGrid_);
    unifiedGrid_->setModel(unifiedResultModel_);
    quesail::ui::configureResultGrid(unifiedGrid_);
    unifiedLayout->addWidget(unifiedGrid_, 1);
    outputTabs_->addTab(unifiedPage, quesail::trText(QStringLiteral("聚合结果")));

    // Tab 4: Diff View
    auto *diffPage = new QWidget(outputTabs_);
    auto *diffLayout = new QVBoxLayout(diffPage);
    diffLayout->setContentsMargins(4, 4, 4, 4);
    diffLayout->setSpacing(4);
    auto *diffBar = new QHBoxLayout;
    diffBaselineSelect_ = new quesail::ui::Select(diffPage);
    diffBaselineSelect_->setObjectName(QStringLiteral("multiQueryDiffBaselineSelect"));
    diffBaselineSelect_->setMinimumWidth(200);
    diffSummaryLabel_ = new QLabel(diffPage);
    diffSummaryLabel_->setObjectName(QStringLiteral("muted"));
    diffBar->addWidget(new QLabel(quesail::trText(QStringLiteral("对比基准目标")), diffPage));
    diffBar->addWidget(diffBaselineSelect_);
    diffBar->addWidget(diffSummaryLabel_, 1);
    diffLayout->addLayout(diffBar);

    auto *diffSplitter = new QSplitter(Qt::Vertical, diffPage);
    diffSummaryModel_ = new MultiQueryDiffSummaryModel(this);
    diffSummaryTable_ = new QTableView(diffSplitter);
    diffSummaryTable_->setObjectName(QStringLiteral("multiQueryDiffSummaryTable"));
    diffSummaryTable_->setModel(diffSummaryModel_);
    diffSummaryTable_->setAlternatingRowColors(true);
    diffSummaryTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    diffSummaryTable_->setSelectionMode(QAbstractItemView::SingleSelection);
    diffSummaryTable_->verticalHeader()->setVisible(false);
    diffSummaryTable_->horizontalHeader()->setStretchLastSection(true);
    diffSplitter->addWidget(diffSummaryTable_);

    diffDetailModel_ = new MultiQueryDiffDetailModel(this);
    diffDetailTable_ = new QTableView(diffSplitter);
    diffDetailTable_->setObjectName(QStringLiteral("multiQueryDiffDetailTable"));
    diffDetailTable_->setModel(diffDetailModel_);
    diffDetailTable_->setAlternatingRowColors(true);
    diffDetailTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    diffDetailTable_->verticalHeader()->setVisible(false);
    diffDetailTable_->horizontalHeader()->setStretchLastSection(true);
    diffSplitter->addWidget(diffDetailTable_);
    diffLayout->addWidget(diffSplitter, 1);
    outputTabs_->addTab(diffPage, quesail::trText(QStringLiteral("结果对比")));

    rightSplitter->addWidget(outputTabs_);
    rightSplitter->setStretchFactor(0, 2);
    rightSplitter->setStretchFactor(1, 3);

    horizontalSplitter->addWidget(rightSplitter);
    horizontalSplitter->setStretchFactor(0, 2);
    horizontalSplitter->setStretchFactor(1, 3);
    root->addWidget(horizontalSplitter, 1);

    // Bottom status line
    statusLabel_ = new QLabel(quesail::trText(QStringLiteral("就绪：勾选目标连接，编辑 SQL 后执行")), this);
    statusLabel_->setObjectName(QStringLiteral("muted"));
    root->addWidget(statusLabel_);

    // Wire signals
    connect(previewButton_, &QToolButton::clicked, this, &MultiQueryPane::previewConversion);
    connect(runButton_, &QToolButton::clicked, this, &MultiQueryPane::executeAll);
    connect(stopButton_, &QToolButton::clicked, this, &MultiQueryPane::stopExecution);
    connect(retryFailedButton_, &QToolButton::clicked, this, &MultiQueryPane::retryFailed);
    connect(exportButton_, &QToolButton::clicked, this, &MultiQueryPane::exportResults);
    connect(savePresetButton_, &QToolButton::clicked, this, &MultiQueryPane::saveCurrentPreset);
    connect(deletePresetButton_, &QToolButton::clicked, this, &MultiQueryPane::deleteSelectedPreset);
    connect(presetSelect_, QOverload<int>::of(&QComboBox::activated), this, [this] { applySelectedPreset(); });

    connect(expandScopesButton_, &QToolButton::clicked, this, [this] { openScopeExpansionDialog(); });
    connect(selectNonProdButton_, &QToolButton::clicked, this, &MultiQueryPane::selectTargetsNonProduction);
    connect(clearSelectionButton_, &QToolButton::clicked, this, [this] { selectAllTargets(false); });
    connect(targetFilterInput_, &QLineEdit::textChanged, this, &MultiQueryPane::onTargetFilterChanged);
    connect(envFilterSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, &MultiQueryPane::onTargetFilterChanged);
    connect(sourceDialectSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, &MultiQueryPane::onSourceDialectChanged);

    connect(targetsTable_->selectionModel(), &QItemSelectionModel::currentRowChanged, this,
            [this](const QModelIndex &current, const QModelIndex &) { onTargetRowSelected(current); });
    connect(targetsTable_, &QWidget::customContextMenuRequested, this, &MultiQueryPane::onTargetContextMenu);
    connect(targetModel_, &MultiQueryTargetModel::targetsEdited, this, [this] { updateActionStates(); });

    connect(saveOverrideButton_, &QToolButton::clicked, this, &MultiQueryPane::saveTargetOverride);
    connect(clearOverrideButton_, &QToolButton::clicked, this, &MultiQueryPane::clearTargetOverride);
    connect(applySameDialectButton_, &QToolButton::clicked, this, &MultiQueryPane::applyOverrideToSameDialect);

    connect(summaryTable_->selectionModel(), &QItemSelectionModel::currentRowChanged, this,
            [this](const QModelIndex &current, const QModelIndex &) { onSummaryRowSelected(current); });
    connect(summaryTable_, &QWidget::customContextMenuRequested, this, &MultiQueryPane::onSummaryContextMenu);

    connect(perTargetSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, &MultiQueryPane::refreshPerTargetOutput);
    connect(perTargetResultSetSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, &MultiQueryPane::refreshPerTargetOutput);
    connect(caseInsensitiveMergeCheck_, &QCheckBox::toggled, this, &MultiQueryPane::refreshUnifiedOutput);
    connect(caseInsensitiveMergeCheck_, &QCheckBox::toggled, this, &MultiQueryPane::refreshDiffOutput);
    connect(diffBaselineSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, &MultiQueryPane::refreshDiffOutput);
    connect(diffSummaryTable_->selectionModel(), &QItemSelectionModel::currentRowChanged, this,
            [this](const QModelIndex &current, const QModelIndex &) {
                const auto &s = diffSummaryModel_->summary();
                if (current.isValid() && current.row() >= 0 && current.row() < s.targets.size())
                    diffDetailModel_->setEntries(s.targets.at(current.row()).samples);
                else
                    diffDetailModel_->setEntries({});
            });
}

void MultiQueryPane::populateSourceDialects() {
    QSignalBlocker blocker(sourceDialectSelect_);
    sourceDialectSelect_->clear();
    for (const auto kind : commonSourceDialects()) {
        sourceDialectSelect_->addItem(quesail::ui::connectionListIcon(kind),
                                      databaseKindName(kind),
                                      static_cast<int>(kind));
    }
    sourceDialectSelect_->setCurrentIndex(0);
}

void MultiQueryPane::refreshConnections() {
    if (!profiles_)
        return;

    QHash<QString, QVector<MultiQueryTargetRow>> existingByProfile;
    for (const auto &row : targetModel_->rows()) {
        const QString pid = row.spec.profileId.isEmpty() ? row.spec.targetId : row.spec.profileId;
        existingByProfile[pid].push_back(row);
    }
    QVector<MultiQueryTargetRow> updated;
    for (const auto &profile : *profiles_) {
        if (!supportsMultiQuerySql(profile.driver))
            continue;
        auto rowsForProfile = existingByProfile.value(profile.id);
        if (rowsForProfile.isEmpty()) {
            MultiQueryTargetRow row;
            row.spec.targetId = profile.id;
            row.spec.enabled = false;
            row.spec.database = profile.database;
            const auto caps = multiQueryScopeCapabilities(profile.driver);
            if (caps.supportsSchema)
                row.spec.schema = usesOracleSql(profile.driver) || profile.driver == DatabaseKind::Dameng
                    ? profile.user.toUpper() : QString();
            row.spec.sqlMode = MultiQuerySqlMode::AutoConvert;
            rowsForProfile.push_back(std::move(row));
        }
        for (auto &row : rowsForProfile) {
            row.spec.profileId = profile.id;
            row.spec.profileName = profile.name;
            row.spec.driver = profile.driver;
            row.spec.environment = profile.environment;
            row.spec.readOnly = profile.readOnly;
            if (!profile.readOnly)
                row.spec.allowReadOnlyWriteOverride = false;
            updated.push_back(std::move(row));
        }
    }
    targetModel_->setRows(std::move(updated));
    updateActionStates();
}

MultiQueryOptions MultiQueryPane::currentOptions() const {
    MultiQueryOptions opts;
    const int dInt = sourceDialectSelect_->currentData().toInt();
    opts.sourceDialect = static_cast<DatabaseKind>(dInt);
    opts.readOnlyGuard = readOnlyGuardCheck_->isChecked();
    opts.autoConvertHeterogeneous = autoConvertCheck_->isChecked();
    opts.allowDegradedConversion = allowDegradedCheck_->isChecked();
    opts.perTargetTransaction = perTargetTxCheck_->isChecked();
    opts.failurePolicy = failFastCheck_->isChecked()
        ? MultiQueryFailurePolicy::FailFast
        : MultiQueryFailurePolicy::ContinueOnError;
    opts.maxConcurrency = concurrencySpin_->value();
    opts.maxConcurrencyPerConnection = perConnConcurrencySpin_->value();
    opts.reuseSessionPerConnection = reuseSessionCheck_->isChecked();
    opts.maxRowsPerTarget = rowLimitSpin_->value();
    opts.caseInsensitiveColumnMerge = caseInsensitiveMergeCheck_->isChecked();
    return opts;
}

std::optional<ConnectionProfile> MultiQueryPane::findProfile(const QString &profileId) const {
    if (!profiles_)
        return std::nullopt;
    for (const auto &p : *profiles_) {
        if (p.id == profileId)
            return p;
    }
    return std::nullopt;
}

QString MultiQueryPane::selectedTargetId() const {
    const auto current = targetsTable_->currentIndex();
    if (!current.isValid())
        return lastSelectedTargetId_;
    const int srcRow = targetModel_->sourceRowForVisible(current.row());
    if (srcRow < 0 || srcRow >= targetModel_->rows().size())
        return lastSelectedTargetId_;
    return targetModel_->rows().at(srcRow).spec.targetId;
}

int MultiQueryPane::targetRowIndexById(const QString &targetId) const {
    const auto &rows = targetModel_->rows();
    for (int i = 0; i < rows.size(); ++i) {
        if (rows.at(i).spec.targetId == targetId)
            return i;
    }
    return -1;
}

void MultiQueryPane::selectTargetsNonProduction() {
    auto &rows = targetModel_->mutableRows();
    for (int v = 0; v < targetModel_->visibleCount(); ++v) {
        const int srcRow = targetModel_->sourceRowForVisible(v);
        if (srcRow >= 0 && srcRow < rows.size())
            rows[srcRow].spec.enabled = (rows.at(srcRow).spec.environment != ConnectionEnvironment::Production);
    }
    targetModel_->notifyAllChanged();
    updateActionStates();
}

void MultiQueryPane::selectAllTargets(bool checked) {
    auto &rows = targetModel_->mutableRows();
    for (auto &row : rows)
        row.spec.enabled = checked;
    targetModel_->notifyAllChanged();
    updateActionStates();
}

void MultiQueryPane::onTargetFilterChanged() {
    const int envInt = envFilterSelect_->currentData().toInt();
    std::optional<ConnectionEnvironment> envFilter;
    if (envInt >= 0)
        envFilter = static_cast<ConnectionEnvironment>(envInt);
    targetModel_->setFilter(targetFilterInput_->text(), envFilter);
}

void MultiQueryPane::onSourceDialectChanged() {
    const auto dialect = static_cast<DatabaseKind>(sourceDialectSelect_->currentData().toInt());
    masterEditor_->setDiagnosticContext(dialect);
    syncOverrideEditorFromSelection();
}

void MultiQueryPane::onTargetRowSelected(const QModelIndex &current) {
    const int srcRow = targetModel_->sourceRowForVisible(current.row());
    if (srcRow >= 0 && srcRow < targetModel_->rows().size())
        lastSelectedTargetId_ = targetModel_->rows().at(srcRow).spec.targetId;
    syncOverrideEditorFromSelection();
}

void MultiQueryPane::syncOverrideEditorFromSelection() {
    const int idx = targetRowIndexById(selectedTargetId());
    if (idx < 0) {
        overrideTargetLabel_->setText(quesail::trText(QStringLiteral("未选择目标连接")));
        overrideStatusLabel_->clear();
        overrideEditor_->clear();
        saveOverrideButton_->setEnabled(false);
        clearOverrideButton_->setEnabled(false);
        applySameDialectButton_->setEnabled(false);
        return;
    }

    const auto &row = targetModel_->rows().at(idx);
    overrideTargetLabel_->setText(
        QStringLiteral("%1 (%2)").arg(
            multiQueryTargetDisplayName(row.spec.profileName, row.spec.database, row.spec.schema),
            databaseKindName(row.spec.driver)));
    overrideEditor_->setDiagnosticContext(row.spec.driver, row.spec.database, row.spec.schema);

    if (row.spec.sqlMode == MultiQuerySqlMode::CustomOverride && !row.spec.customSql.trimmed().isEmpty()) {
        overrideStatusLabel_->setText(quesail::trText(QStringLiteral("状态：已启用独立覆写 SQL")));
        overrideEditor_->setPlainText(row.spec.customSql);
    } else if (row.hasPrepared) {
        QString msg = quesail::trText(QStringLiteral("状态：%1 — %2"))
                          .arg(multiQueryConversionStatusLabel(row.prepared.conversionStatus),
                               row.prepared.conversionSummary);
        if (row.prepared.blocked && !row.prepared.blockedReason.isEmpty())
            msg = row.prepared.blockedReason;
        overrideStatusLabel_->setText(msg);
        overrideEditor_->setPlainText(row.prepared.resolvedSql);
    } else {
        overrideStatusLabel_->setText(quesail::trText(QStringLiteral("点击「预览转换」查看该目标的实际转换 SQL")));
        overrideEditor_->setPlainText(masterEditor_->textSnapshot());
    }

    const bool editable = !running_ && !externalBusy_;
    saveOverrideButton_->setEnabled(editable);
    clearOverrideButton_->setEnabled(editable && row.spec.sqlMode == MultiQuerySqlMode::CustomOverride);
    applySameDialectButton_->setEnabled(editable);
}

void MultiQueryPane::saveTargetOverride() {
    const int idx = targetRowIndexById(selectedTargetId());
    if (idx < 0)
        return;
    auto &row = targetModel_->mutableRows()[idx];
    row.spec.sqlMode = MultiQuerySqlMode::CustomOverride;
    row.spec.customSql = overrideEditor_->textSnapshot();
    row.hasPrepared = false;
    targetModel_->notifyTargetChanged(idx);
    previewConversion();
}

void MultiQueryPane::clearTargetOverride() {
    const int idx = targetRowIndexById(selectedTargetId());
    if (idx < 0)
        return;
    auto &row = targetModel_->mutableRows()[idx];
    row.spec.sqlMode = MultiQuerySqlMode::AutoConvert;
    row.spec.customSql.clear();
    row.hasPrepared = false;
    targetModel_->notifyTargetChanged(idx);
    previewConversion();
}

void MultiQueryPane::applyOverrideToSameDialect() {
    const int idx = targetRowIndexById(selectedTargetId());
    if (idx < 0)
        return;
    const DatabaseKind targetKind = targetModel_->rows().at(idx).spec.driver;
    const QString customText = overrideEditor_->textSnapshot();
    auto &rows = targetModel_->mutableRows();
    int applied = 0;
    for (int i = 0; i < rows.size(); ++i) {
        if (rows.at(i).spec.driver == targetKind) {
            rows[i].spec.sqlMode = MultiQuerySqlMode::CustomOverride;
            rows[i].spec.customSql = customText;
            rows[i].hasPrepared = false;
            ++applied;
        }
    }
    targetModel_->notifyAllChanged();
    previewConversion();
    statusLabel_->setText(quesail::trText(QStringLiteral("已将该覆写 SQL 应用到 %1 个同方言目标"))
                              .arg(applied));
}

void MultiQueryPane::previewConversion() {
    const QString masterSql = masterEditor_->selectedSqlOrAll().trimmed().isEmpty()
        ? masterEditor_->textSnapshot()
        : masterEditor_->selectedSqlOrAll();
    const MultiQueryOptions opts = currentOptions();
    QVector<MultiQueryTargetSpec> specs;
    for (const auto &r : targetModel_->rows()) {
        if (r.spec.enabled)
            specs.push_back(r.spec);
    }

    const MultiQueryPlan plan = prepareMultiQueryPlan(masterSql, specs, opts);
    auto &rows = targetModel_->mutableRows();
    for (auto &row : rows)
        row.hasPrepared = false;
    for (const auto &pt : plan.targets) {
        const int idx = targetRowIndexById(pt.targetId);
        if (idx >= 0) {
            rows[idx].prepared = pt;
            rows[idx].hasPrepared = true;
        }
    }
    targetModel_->notifyAllChanged();
    syncOverrideEditorFromSelection();

    statusLabel_->setText(quesail::trText(QStringLiteral("转换预览完成：可执行 %1 个，拦截 %2 个（需人工复核 %3 个）"))
                              .arg(plan.runnableCount)
                              .arg(plan.blockedCount)
                              .arg(plan.conversionReviewCount));
}

void MultiQueryPane::executeAll() {
    launchBatch({});
}

void MultiQueryPane::retryFailed() {
    QSet<QString> failedIds;
    for (const auto &row : targetModel_->rows()) {
        if (row.spec.enabled && row.hasOutcome &&
            (row.outcome.state == MultiQueryTargetState::Failed ||
             row.outcome.state == MultiQueryTargetState::Cancelled)) {
            failedIds.insert(row.spec.targetId);
        }
    }
    if (failedIds.isEmpty()) {
        statusLabel_->setText(quesail::trText(QStringLiteral("当前没有需要重试的失败目标。")));
        return;
    }
    launchBatch(failedIds);
}

void MultiQueryPane::retrySingleTarget(const QString &targetId) {
    if (targetId.isEmpty())
        return;
    launchBatch({targetId});
}

void MultiQueryPane::cancelSingleTarget(const QString &targetId) {
    const int idx = targetRowIndexById(targetId);
    if (idx < 0)
        return;
    const auto &row = targetModel_->rows().at(idx);
    if (row.targetCancel) {
        row.targetCancel->store(true);
        statusLabel_->setText(quesail::trText(QStringLiteral("已请求取消目标：%1")).arg(row.spec.profileName));
    }
}

void MultiQueryPane::launchBatch(const QSet<QString> &onlyTargetIds) {
    if (running_ || externalBusy_)
        return;

    const QString rawSql = masterEditor_->selectedSqlOrAll().trimmed().isEmpty()
        ? masterEditor_->textSnapshot()
        : masterEditor_->selectedSqlOrAll();
    const MultiQueryOptions opts = currentOptions();

    QVector<MultiQueryTargetSpec> specs;
    for (const auto &row : targetModel_->rows()) {
        if (!row.spec.enabled && !onlyTargetIds.contains(row.spec.targetId))
            continue;
        if (!onlyTargetIds.isEmpty() && !onlyTargetIds.contains(row.spec.targetId))
            continue;
        specs.push_back(row.spec);
    }

    if (specs.isEmpty()) {
        statusLabel_->setText(quesail::trText(QStringLiteral("请先在左侧列表勾选至少一个目标连接。")));
        return;
    }

    MultiQueryPlan plan = prepareMultiQueryPlan(rawSql, specs, opts);
    auto &rows = targetModel_->mutableRows();
    for (const auto &pt : plan.targets) {
        const int idx = targetRowIndexById(pt.targetId);
        if (idx >= 0) {
            rows[idx].prepared = pt;
            rows[idx].hasPrepared = true;
        }
    }
    targetModel_->notifyAllChanged();
    syncOverrideEditorFromSelection();

    if (plan.runnableCount == 0) {
        QStringList reasons;
        for (const auto &pt : plan.targets) {
            if (pt.blocked && !pt.blockedReason.isEmpty())
                reasons << QStringLiteral("• %1: %2").arg(
                    multiQueryTargetDisplayName(pt.profileName, pt.database, pt.schema), pt.blockedReason);
        }
        quesail::ui::MessageDialog::warning(
            this, quesail::trText(QStringLiteral("无法执行多连接 SQL")),
            quesail::trText(QStringLiteral("所有选中的目标均被拦截或需人工调整。")),
            QMessageBox::Ok);
        statusLabel_->setText(reasons.isEmpty() ? quesail::trText(QStringLiteral("无可执行目标")) : reasons.front());
        return;
    }

    // Confirm production writes or manual read-only-override writes explicitly.
    QStringList riskyTargets;
    QSet<QString> riskyProfiles;
    for (const auto &pt : plan.targets) {
        if (pt.blocked)
            continue;
        if (pt.requiresProductionConfirmation || (pt.readOnly && pt.hasWriteOrDdl)) {
            const QString tag = pt.environment == ConnectionEnvironment::Production
                ? quesail::trText(QStringLiteral("生产环境"))
                : quesail::trText(QStringLiteral("只读连接写入"));
            riskyProfiles.insert(pt.profileId);
            riskyTargets << QStringLiteral("• %1 [%2] (%3)").arg(
                multiQueryTargetDisplayName(pt.profileName, pt.database, pt.schema),
                tag, databaseKindName(pt.driver));
        }
    }
    if (!riskyTargets.isEmpty()) {
        quesail::ui::MessageDialog confirm(
            QMessageBox::Warning,
            quesail::trText(QStringLiteral("高风险多连接写入确认")),
            quesail::trText(QStringLiteral("即将在 %1 个连接（共 %2 个库/Schema 目标）上执行高风险写入或 DDL 语句，是否继续？"))
                .arg(riskyProfiles.size()).arg(riskyTargets.size()),
            QMessageBox::Yes | QMessageBox::No, this);
        confirm.setInformativeText(riskyTargets.join(QLatin1Char('\n')));
        confirm.setDefaultButton(QMessageBox::No);
        if (confirm.exec() != QMessageBox::Yes) {
            statusLabel_->setText(quesail::trText(QStringLiteral("已取消高风险执行。")));
            return;
        }
    }

    // Serial pre-flight authentication on the GUI thread so workers never prompt.
    QVector<ConnectionProfile> authProfiles;
    QHash<QString, ConnectionProfile> authCache;
    for (int i = 0; i < plan.targets.size(); ++i) {
        auto &pt = plan.targets[i];
        if (pt.blocked)
            continue;
        if (!authCache.contains(pt.profileId)) {
            std::optional<ConnectionProfile> prof;
            if (authenticate_)
                prof = authenticate_(pt.profileId);
            else
                prof = findProfile(pt.profileId);

            if (prof.has_value()) {
                authCache.insert(pt.profileId, *prof);
            } else {
                pt.blocked = true;
                pt.blockedReason = quesail::trText(QStringLiteral("未完成连接认证，已跳过。"));
                --plan.runnableCount;
                ++plan.blockedCount;
                continue;
            }
        }
        authProfiles.push_back(authCache.value(pt.profileId));
    }

    if (plan.runnableCount == 0) {
        statusLabel_->setText(quesail::trText(QStringLiteral("目标连接均未通过认证，已取消执行。")));
        return;
    }

    // Initialize live outcomes and per-target cancellation tokens.
    QVector<Cancellation> targetCancels;
    targetCancels.reserve(plan.targets.size());
    if (onlyTargetIds.isEmpty())
        latestOutcomes_.clear();

    for (const auto &pt : plan.targets) {
        const Cancellation tc = std::make_shared<std::atomic_bool>(false);
        targetCancels.push_back(tc);

        const int rowIdx = targetRowIndexById(pt.targetId);
        if (rowIdx >= 0) {
            rows[rowIdx].targetCancel = tc;
            rows[rowIdx].liveState = pt.blocked ? MultiQueryTargetState::Skipped : MultiQueryTargetState::Pending;
        }

        MultiQueryTargetOutcome initial;
        initial.targetId = pt.targetId;
        initial.profileId = pt.profileId;
        initial.profileName = pt.profileName;
        initial.driver = pt.driver;
        initial.database = pt.database;
        initial.schema = pt.schema;
        initial.executedSql = pt.resolvedSql;
        initial.state = pt.blocked ? MultiQueryTargetState::Skipped : MultiQueryTargetState::Pending;
        initial.error = pt.blockedReason;
        latestOutcomes_.insert(pt.targetId, initial);
    }

    QVector<MultiQueryTargetOutcome> summaryList;
    for (const auto &r : targetModel_->rows()) {
        if (latestOutcomes_.contains(r.spec.targetId))
            summaryList.push_back(latestOutcomes_.value(r.spec.targetId));
    }
    summaryModel_->setOutcomes(summaryList);

    activeCancel_ = std::make_shared<std::atomic_bool>(false);
    running_ = true;
    updateActionStates();
    statusLabel_->setText(quesail::trText(QStringLiteral("正在向 %1 个目标并发执行 SQL..."))
                              .arg(plan.runnableCount));

    QPointer<MultiQueryPane> guard(this);
    const auto globalCancel = activeCancel_;
    QThread *worker = QThread::create([guard, authProfiles, plan, opts, globalCancel, targetCancels]() mutable {
        try {
            const auto onState = [guard](const QString &targetId, MultiQueryTargetState state) {
                if (!guard)
                    return;
                QMetaObject::invokeMethod(guard.data(), [guard, targetId, state] {
                    if (!guard)
                        return;
                    if (guard->latestOutcomes_.contains(targetId))
                        guard->latestOutcomes_[targetId].state = state;
                    const int idx = guard->targetRowIndexById(targetId);
                    if (idx >= 0)
                        guard->targetModel_->mutableRows()[idx].liveState = state;
                    QVector<MultiQueryTargetOutcome> updated;
                    for (const auto &r : guard->targetModel_->rows()) {
                        if (guard->latestOutcomes_.contains(r.spec.targetId))
                            updated.push_back(guard->latestOutcomes_.value(r.spec.targetId));
                    }
                    guard->summaryModel_->setOutcomes(updated);
                }, Qt::QueuedConnection);
            };

            const auto onComplete = [guard](const MultiQueryTargetOutcome &outcome) {
                if (!guard)
                    return;
                QMetaObject::invokeMethod(guard.data(), [guard, outcome] {
                    if (!guard)
                        return;
                    guard->latestOutcomes_.insert(outcome.targetId, outcome);
                    const int idx = guard->targetRowIndexById(outcome.targetId);
                    if (idx >= 0) {
                        auto &row = guard->targetModel_->mutableRows()[idx];
                        row.outcome = outcome;
                        row.hasOutcome = true;
                        row.liveState = outcome.state;
                    }
                    QVector<MultiQueryTargetOutcome> updated;
                    for (const auto &r : guard->targetModel_->rows()) {
                        if (guard->latestOutcomes_.contains(r.spec.targetId))
                            updated.push_back(guard->latestOutcomes_.value(r.spec.targetId));
                    }
                    guard->summaryModel_->setOutcomes(updated);
                }, Qt::QueuedConnection);
            };

            const auto allOutcomes = executeMultiQueryBatch(
                authProfiles, plan, opts, globalCancel, onState, onComplete, targetCancels);

            if (!guard)
                return;
            QMetaObject::invokeMethod(guard.data(), [guard, allOutcomes] {
                if (!guard)
                    return;
                guard->running_ = false;
                for (const auto &o : allOutcomes)
                    guard->latestOutcomes_.insert(o.targetId, o);

                int okCount = 0;
                int failCount = 0;
                QVector<MultiQueryTargetOutcome> ordered;
                for (const auto &r : guard->targetModel_->rows()) {
                    if (guard->latestOutcomes_.contains(r.spec.targetId)) {
                        const auto &o = guard->latestOutcomes_.value(r.spec.targetId);
                        ordered.push_back(o);
                        if (o.state == MultiQueryTargetState::Succeeded)
                            ++okCount;
                        else if (o.state == MultiQueryTargetState::Failed)
                            ++failCount;
                    }
                }
                guard->summaryModel_->setOutcomes(ordered);

                {
                    QSignalBlocker b1(guard->perTargetSelect_);
                    QSignalBlocker b2(guard->diffBaselineSelect_);
                    const QString prevPerTarget = guard->perTargetSelect_->currentData().toString();
                    const QString prevBaseline = guard->diffBaselineSelect_->currentData().toString();
                    guard->perTargetSelect_->clear();
                    guard->diffBaselineSelect_->clear();
                    for (const auto &o : ordered) {
                        const QString display = multiQueryTargetDisplayName(o.profileName, o.database, o.schema);
                        guard->perTargetSelect_->addItem(quesail::ui::connectionListIcon(o.driver), display, o.targetId);
                        if (o.state == MultiQueryTargetState::Succeeded)
                            guard->diffBaselineSelect_->addItem(quesail::ui::connectionListIcon(o.driver), display, o.targetId);
                    }
                    const int pIdx = guard->perTargetSelect_->findData(prevPerTarget);
                    if (pIdx >= 0)
                        guard->perTargetSelect_->setCurrentIndex(pIdx);
                    const int dIdx = guard->diffBaselineSelect_->findData(prevBaseline);
                    if (dIdx >= 0)
                        guard->diffBaselineSelect_->setCurrentIndex(dIdx);
                }

                guard->refreshPerTargetOutput();
                guard->refreshUnifiedOutput();
                guard->refreshDiffOutput();
                guard->updateActionStates();
                guard->statusLabel_->setText(
                    quesail::trText(QStringLiteral("执行完成：成功 %1 个，失败 %2 个，共 %3 个目标"))
                        .arg(okCount)
                        .arg(failCount)
                        .arg(ordered.size()));
            }, Qt::QueuedConnection);
        } catch (const std::exception &ex) {
            if (!guard)
                return;
            const QString msg = QString::fromUtf8(ex.what());
            QMetaObject::invokeMethod(guard.data(), [guard, msg] {
                if (!guard)
                    return;
                guard->running_ = false;
                guard->updateActionStates();
                guard->statusLabel_->setText(quesail::trText(QStringLiteral("执行出错：%1")).arg(msg));
            }, Qt::QueuedConnection);
        } catch (...) {
            if (!guard)
                return;
            QMetaObject::invokeMethod(guard.data(), [guard] {
                if (!guard)
                    return;
                guard->running_ = false;
                guard->updateActionStates();
                guard->statusLabel_->setText(quesail::trText(QStringLiteral("执行过程中发生未知异常。")));
            }, Qt::QueuedConnection);
        }
    });
    worker->setStackSize(quesail::sql::compiler::workerStackBytes);
    connect(worker, &QThread::finished, worker, &QObject::deleteLater);
    activeThread_ = worker;
    worker->start();
}

void MultiQueryPane::stopExecution() {
    if (activeCancel_)
        activeCancel_->store(true);
    for (auto &row : targetModel_->mutableRows()) {
        if (row.targetCancel)
            row.targetCancel->store(true);
    }
    statusLabel_->setText(quesail::trText(QStringLiteral("正在取消尚未完成的目标查询...")));
}

void MultiQueryPane::onSummaryRowSelected(const QModelIndex &current) {
    const auto &outcomes = summaryModel_->outcomes();
    if (!current.isValid() || current.row() < 0 || current.row() >= outcomes.size())
        return;
    const QString tid = outcomes.at(current.row()).targetId;
    const int pIdx = perTargetSelect_->findData(tid);
    if (pIdx >= 0)
        perTargetSelect_->setCurrentIndex(pIdx);
    const int visibleRow = targetModel_->visibleRowForTargetId(tid);
    if (visibleRow >= 0)
        targetsTable_->selectRow(visibleRow);
}

void MultiQueryPane::onSummaryContextMenu(const QPoint &pos) {
    const QModelIndex index = summaryTable_->indexAt(pos);
    const auto &outcomes = summaryModel_->outcomes();
    if (!index.isValid() || index.row() < 0 || index.row() >= outcomes.size())
        return;
    const auto outcome = outcomes.at(index.row());

    quesail::ui::ContextMenu menu(this);
    quesail::ui::addIconAction(menu, quesail::ui::QuickActionIcon::Refresh, QStringLiteral("重试此目标"), this,
                               [this, tid = outcome.targetId] { retrySingleTarget(tid); })
        ->setEnabled(!running_ && !externalBusy_);
    quesail::ui::addIconAction(menu, quesail::ui::QuickActionIcon::Stop, QStringLiteral("取消此目标"), this,
                               [this, tid = outcome.targetId] { cancelSingleTarget(tid); })
        ->setEnabled(running_ && (outcome.state == MultiQueryTargetState::Running ||
                                  outcome.state == MultiQueryTargetState::Pending));
    if (openSql_) {
        menu.addSeparator();
        quesail::ui::addIconAction(menu, quesail::ui::QuickActionIcon::NewQuery, QStringLiteral("在独立查询页打开"), this,
                                   [this, outcome] {
                                       openSql_(outcome.profileId, outcome.executedSql, outcome.database, outcome.schema);
                                   });
    }
    menu.execAt(summaryTable_->viewport()->mapToGlobal(pos), this);
}

void MultiQueryPane::refreshPerTargetOutput() {
    const QString tid = perTargetSelect_->currentData().toString();
    if (tid.isEmpty() || !latestOutcomes_.contains(tid)) {
        perTargetResultModel_->setResult({});
        perTargetMessageLabel_->clear();
        QSignalBlocker b(perTargetResultSetSelect_);
        perTargetResultSetSelect_->clear();
        return;
    }

    const auto &o = latestOutcomes_.value(tid);
    {
        QSignalBlocker b(perTargetResultSetSelect_);
        const int prevSet = perTargetResultSetSelect_->currentIndex();
        perTargetResultSetSelect_->clear();
        for (int i = 0; i < o.results.size(); ++i)
            perTargetResultSetSelect_->addItem(quesail::trText(QStringLiteral("结果集 #%1")).arg(i + 1), i);
        if (prevSet >= 0 && prevSet < o.results.size())
            perTargetResultSetSelect_->setCurrentIndex(prevSet);
    }

    const int rsIdx = perTargetResultSetSelect_->currentIndex();
    if (rsIdx >= 0 && rsIdx < o.results.size()) {
        perTargetResultModel_->setResult(o.results.at(rsIdx));
        quesail::ui::autoFitGridColumns(perTargetGrid_);
    } else {
        perTargetResultModel_->setResult({});
    }

    QStringList msgs;
    if (!o.error.isEmpty())
        msgs << o.error;
    msgs << o.warnings;
    if (msgs.isEmpty())
        msgs << quesail::trText(QStringLiteral("%1 · %2 行 · %3 ms"))
                    .arg(multiQueryTargetStateLabel(o.state))
                    .arg(o.totalRows)
                    .arg(o.elapsedMs);
    perTargetMessageLabel_->setText(msgs.join(QStringLiteral(" | ")));
}

void MultiQueryPane::refreshUnifiedOutput() {
    QVector<MultiQueryTargetOutcome> ordered;
    for (const auto &r : targetModel_->rows()) {
        if (latestOutcomes_.contains(r.spec.targetId))
            ordered.push_back(latestOutcomes_.value(r.spec.targetId));
    }
    latestUnified_ = buildUnifiedMultiQueryResult(ordered, caseInsensitiveMergeCheck_->isChecked(), 50000);
    unifiedResultModel_->setResult(latestUnified_);
    quesail::ui::autoFitGridColumns(unifiedGrid_);
    unifiedStatusLabel_->setText(quesail::trText(QStringLiteral("共聚合 %1 行，%2 列%3"))
                                     .arg(latestUnified_.rows.size())
                                     .arg(latestUnified_.columns.size())
                                     .arg(latestUnified_.truncated
                                              ? quesail::trText(QStringLiteral("（已达行数上限截断）"))
                                              : QString()));
}

void MultiQueryPane::refreshDiffOutput() {
    QVector<MultiQueryTargetOutcome> ordered;
    for (const auto &r : targetModel_->rows()) {
        if (latestOutcomes_.contains(r.spec.targetId))
            ordered.push_back(latestOutcomes_.value(r.spec.targetId));
    }
    const QString baseId = diffBaselineSelect_->currentData().toString();
    latestDiff_ = buildMultiQueryDiff(ordered, baseId, caseInsensitiveMergeCheck_->isChecked(), 200);
    diffSummaryModel_->setSummary(latestDiff_);
    if (!latestDiff_.valid) {
        diffSummaryLabel_->setText(quesail::trText(QStringLiteral("至少需要 1 个成功返回表格数据的目标作为基准。")));
        diffDetailModel_->setEntries({});
        return;
    }
    diffSummaryLabel_->setText(quesail::trText(QStringLiteral("基准：%1 · 参与对比 %2 个 · 一致 %3 个 · 差异 %4 个"))
                                   .arg(latestDiff_.baselineName)
                                   .arg(latestDiff_.comparedTargets)
                                   .arg(latestDiff_.matchingTargets)
                                   .arg(latestDiff_.differingTargets));
    diffSummaryTable_->resizeColumnsToContents();
    if (!latestDiff_.targets.isEmpty()) {
        diffSummaryTable_->selectRow(0);
        diffDetailModel_->setEntries(latestDiff_.targets.front().samples);
    }
}

void MultiQueryPane::loadPresets() {
    if (presetsFilePath_.isEmpty())
        return;
    presets_ = loadMultiQueryPresetsFile(presetsFilePath_);
    refreshPresetCombo();
}

void MultiQueryPane::refreshPresetCombo() {
    QSignalBlocker b(presetSelect_);
    presetSelect_->clear();
    presetSelect_->addItem(quesail::trText(QStringLiteral("选择已保存方案")), QString());
    for (const auto &p : presets_)
        presetSelect_->addItem(p.name, p.id);
}

void MultiQueryPane::saveCurrentPreset() {
    quesail::ui::Dialog dialog(this);
    dialog.setWindowTitle(quesail::trText(QStringLiteral("保存多连接 SQL 方案")));
    auto *layout = new QVBoxLayout(&dialog);
    layout->addWidget(new QLabel(quesail::trText(QStringLiteral("方案名称（仅保存连接与 SQL 模板，绝不保存密码）")), &dialog));
    auto *nameInput = new quesail::ui::TextInput(&dialog);
    nameInput->setPlaceholderText(quesail::trText(QStringLiteral("例如：核心业务库日常巡检")));
    layout->addWidget(nameInput);
    auto *buttons = new quesail::ui::FormButtons(&dialog);
    layout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    if (dialog.exec() != QDialog::Accepted)
        return;

    const QString presetName = nameInput->text().trimmed();
    if (presetName.isEmpty())
        return;

    MultiQueryPreset preset;
    preset.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    preset.name = presetName;
    preset.masterSql = masterEditor_->textSnapshot();
    preset.options = currentOptions();
    for (const auto &r : targetModel_->rows()) {
        if (r.spec.enabled || r.spec.sqlMode == MultiQuerySqlMode::CustomOverride)
            preset.targets.push_back(r.spec);
    }

    presets_.push_back(preset);
    if (!presetsFilePath_.isEmpty())
        saveMultiQueryPresetsFile(presetsFilePath_, presets_);
    refreshPresetCombo();
    const int idx = presetSelect_->findData(preset.id);
    if (idx >= 0)
        presetSelect_->setCurrentIndex(idx);
    statusLabel_->setText(quesail::trText(QStringLiteral("已保存方案：%1")).arg(presetName));
}

void MultiQueryPane::applySelectedPreset() {
    const QString id = presetSelect_->currentData().toString();
    if (id.isEmpty())
        return;
    for (const auto &p : presets_) {
        if (p.id != id)
            continue;
        {
            QSignalBlocker b1(sourceDialectSelect_);
            const int dIdx = sourceDialectSelect_->findData(static_cast<int>(p.options.sourceDialect));
            if (dIdx >= 0)
                sourceDialectSelect_->setCurrentIndex(dIdx);
        }
        readOnlyGuardCheck_->setChecked(p.options.readOnlyGuard);
        autoConvertCheck_->setChecked(p.options.autoConvertHeterogeneous);
        allowDegradedCheck_->setChecked(p.options.allowDegradedConversion);
        perTargetTxCheck_->setChecked(p.options.perTargetTransaction);
        failFastCheck_->setChecked(p.options.failurePolicy == MultiQueryFailurePolicy::FailFast);
        concurrencySpin_->setValue(p.options.maxConcurrency);
        perConnConcurrencySpin_->setValue(p.options.maxConcurrencyPerConnection);
        reuseSessionCheck_->setChecked(p.options.reuseSessionPerConnection);
        rowLimitSpin_->setValue(p.options.maxRowsPerTarget);
        caseInsensitiveMergeCheck_->setChecked(p.options.caseInsensitiveColumnMerge);
        masterEditor_->setPlainText(p.masterSql);

        QHash<QString, QVector<MultiQueryTargetSpec>> byProfile;
        for (const auto &t : p.targets)
            byProfile[t.profileId].push_back(t);

        QVector<MultiQueryTargetRow> restored;
        QSet<QString> usedIds;
        if (profiles_) {
            for (const auto &profile : *profiles_) {
                if (!supportsMultiQuerySql(profile.driver))
                    continue;
                const auto savedList = byProfile.value(profile.id);
                if (savedList.isEmpty()) {
                    MultiQueryTargetRow base;
                    base.spec.targetId = profile.id;
                    base.spec.profileId = profile.id;
                    base.spec.profileName = profile.name;
                    base.spec.driver = profile.driver;
                    base.spec.environment = profile.environment;
                    base.spec.readOnly = profile.readOnly;
                    base.spec.database = profile.database;
                    const auto caps = multiQueryScopeCapabilities(profile.driver);
                    if (caps.supportsSchema)
                        base.spec.schema = usesOracleSql(profile.driver) || profile.driver == DatabaseKind::Dameng
                            ? profile.user.toUpper() : QString();
                    base.spec.enabled = false;
                    base.spec.sqlMode = MultiQuerySqlMode::AutoConvert;
                    restored.push_back(std::move(base));
                    usedIds.insert(profile.id);
                    continue;
                }
                for (const auto &saved : savedList) {
                    MultiQueryTargetRow row;
                    QString tid = saved.targetId.isEmpty()
                        ? makeMultiQueryTargetId(profile.id, saved.database, saved.schema) : saved.targetId;
                    if (usedIds.contains(tid))
                        tid = tid + QStringLiteral("#") + QUuid::createUuid().toString(QUuid::WithoutBraces).left(8);
                    usedIds.insert(tid);
                    row.spec = saved;
                    row.spec.targetId = tid;
                    row.spec.profileId = profile.id;
                    row.spec.profileName = profile.name;
                    row.spec.driver = profile.driver;
                    row.spec.environment = profile.environment;
                    row.spec.readOnly = profile.readOnly;
                    row.spec.allowReadOnlyWriteOverride = profile.readOnly && saved.allowReadOnlyWriteOverride;
                    row.hasPrepared = false;
                    restored.push_back(std::move(row));
                }
            }
        }
        targetModel_->setRows(std::move(restored));
        onSourceDialectChanged();
        updateActionStates();
        statusLabel_->setText(quesail::trText(QStringLiteral("已应用方案：%1")).arg(p.name));
        break;
    }
}

void MultiQueryPane::deleteSelectedPreset() {
    const QString id = presetSelect_->currentData().toString();
    if (id.isEmpty())
        return;
    for (int i = 0; i < presets_.size(); ++i) {
        if (presets_.at(i).id == id) {
            presets_.removeAt(i);
            break;
        }
    }
    if (!presetsFilePath_.isEmpty())
        saveMultiQueryPresetsFile(presetsFilePath_, presets_);
    refreshPresetCombo();
    updateActionStates();
}

void MultiQueryPane::updateActionStates() {
    const bool idle = !running_ && !externalBusy_;
    int enabledCount = 0;
    bool hasRetryable = false;
    for (const auto &r : targetModel_->rows()) {
        if (r.spec.enabled)
            ++enabledCount;
        if (r.spec.enabled && r.hasOutcome &&
            (r.outcome.state == MultiQueryTargetState::Failed ||
             r.outcome.state == MultiQueryTargetState::Cancelled)) {
            hasRetryable = true;
        }
    }

    const int selIdx = targetRowIndexById(selectedTargetId());
    bool canExpand = false;
    if (selIdx >= 0) {
        const auto caps = multiQueryScopeCapabilities(targetModel_->rows().at(selIdx).spec.driver);
        canExpand = caps.supportsDatabase || caps.supportsSchema;
    }
    expandScopesButton_->setEnabled(idle && canExpand);
    perConnConcurrencySpin_->setEnabled(idle);
    reuseSessionCheck_->setEnabled(idle);
    runButton_->setEnabled(idle && enabledCount > 0);
    stopButton_->setEnabled(running_);
    retryFailedButton_->setEnabled(idle && hasRetryable);
    previewButton_->setEnabled(idle && enabledCount > 0);
    exportButton_->setEnabled(idle && !summaryModel_->outcomes().isEmpty());
    savePresetButton_->setEnabled(idle);
    deletePresetButton_->setEnabled(idle && !presetSelect_->currentData().toString().isEmpty());
    targetsTable_->setEnabled(idle);
    masterEditor_->setReadOnly(!idle);
    syncOverrideEditorFromSelection();
}

void MultiQueryPane::applyThemeStyling() {
    quesail::ui::applyTheme(this, quesail::activeThemeSpec());
    if (masterEditor_)
        masterEditor_->refreshTheme();
    if (overrideEditor_)
        overrideEditor_->refreshTheme();
    if (targetsTable_)
        targetsTable_->viewport()->update();
    if (summaryTable_)
        summaryTable_->viewport()->update();
    if (diffSummaryTable_)
        diffSummaryTable_->viewport()->update();
    if (diffDetailTable_)
        diffDetailTable_->viewport()->update();
}
