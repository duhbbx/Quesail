#include "data_transfer_pane.hpp"
#include "components.hpp"
#include "message_dialog.hpp"

#include <QAbstractTableModel>
#include <QApplication>
#include <QClipboard>
#include <QColor>
#include <QFontDatabase>
#include <QFrame>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QItemSelectionModel>
#include <QLabel>
#include <QMetaObject>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QSignalBlocker>
#include <QSplitter>
#include <QTabWidget>
#include <QTableView>
#include <QThread>
#include <QVBoxLayout>
#include <memory>
#include <stdexcept>
#include <utility>

namespace {

constexpr int kMaxTooltipChars = 1024;
constexpr int kMaxDdlPreviewChars = 256 * 1024;

QString truncateTooltip(const QString &text) {
    if (text.size() <= kMaxTooltipChars)
        return text;
    return text.left(kMaxTooltipChars) + QStringLiteral("…");
}

QString modeDisplayName(quesail::DataTransferMode mode) {
    switch (mode) {
    case quesail::DataTransferMode::SchemaAndData:
        return QStringLiteral("结构与数据");
    case quesail::DataTransferMode::SchemaOnly:
        return QStringLiteral("仅结构");
    case quesail::DataTransferMode::DataOnly:
        return QStringLiteral("仅数据");
    }
    return {};
}

QString conflictDisplayName(quesail::DataTransferConflict conflict) {
    switch (conflict) {
    case quesail::DataTransferConflict::Fail:
        return QStringLiteral("存在则失败");
    case quesail::DataTransferConflict::DropAndRecreate:
        return QStringLiteral("删除并重建");
    case quesail::DataTransferConflict::Truncate:
        return QStringLiteral("清空后写入");
    case quesail::DataTransferConflict::Append:
        return QStringLiteral("追加写入");
    }
    return {};
}

} // namespace

class DataTransferPane::TablePlanModel final : public QAbstractTableModel {
public:
    explicit TablePlanModel(QObject *parent = nullptr) : QAbstractTableModel(parent) {}

    void setPlan(quesail::DataTransferPlan *plan) {
        beginResetModel();
        plan_ = plan;
        endResetModel();
    }

    void setAllChecked(bool checked) {
        if (!plan_ || plan_->tables.isEmpty())
            return;
        for (auto &tbl : plan_->tables)
            tbl.selected = checked;
        emit dataChanged(index(0, 0), index(plan_->tables.size() - 1, 0), {Qt::CheckStateRole});
    }

    int selectedCount() const {
        if (!plan_)
            return 0;
        int count = 0;
        for (const auto &tbl : plan_->tables) {
            if (tbl.selected)
                ++count;
        }
        return count;
    }

    quesail::DataTransferTablePlan *tableAt(int row) {
        if (!plan_ || row < 0 || row >= plan_->tables.size())
            return nullptr;
        return &plan_->tables[row];
    }

    const quesail::DataTransferTablePlan *tableAt(int row) const {
        if (!plan_ || row < 0 || row >= plan_->tables.size())
            return nullptr;
        return &plan_->tables[row];
    }

    int rowCount(const QModelIndex &parent = QModelIndex()) const override {
        return (parent.isValid() || !plan_) ? 0 : plan_->tables.size();
    }

    int columnCount(const QModelIndex &parent = QModelIndex()) const override {
        return parent.isValid() ? 0 : 4;
    }

    QVariant headerData(int section, Qt::Orientation orientation, int role = Qt::DisplayRole) const override {
        if (orientation != Qt::Horizontal || role != Qt::DisplayRole)
            return {};
        switch (section) {
        case 0:
            return QStringLiteral("迁移");
        case 1:
            return QStringLiteral("源表");
        case 2:
            return QStringLiteral("目标表");
        case 3:
            return QStringLiteral("外键依赖");
        default:
            return {};
        }
    }

    Qt::ItemFlags flags(const QModelIndex &index) const override {
        if (!index.isValid())
            return Qt::NoItemFlags;
        auto base = Qt::ItemIsEnabled | Qt::ItemIsSelectable;
        if (index.column() == 0)
            base |= Qt::ItemIsUserCheckable;
        return base;
    }

    QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const override {
        const auto *tbl = tableAt(index.row());
        if (!tbl)
            return {};

        if (index.column() == 0) {
            if (role == Qt::CheckStateRole)
                return tbl->selected ? Qt::Checked : Qt::Unchecked;
            return {};
        }

        if (role == Qt::DecorationRole && index.column() == 1)
            return quesail::ui::objectIcon(QStringLiteral("table"));

        if (role == Qt::DisplayRole) {
            switch (index.column()) {
            case 1:
                return tbl->sourceTable.object;
            case 2:
                return tbl->targetTable.object;
            case 3:
                return tbl->foreignKeyTargets.isEmpty()
                           ? QStringLiteral("无")
                           : tbl->foreignKeyTargets.join(QStringLiteral(", "));
            default:
                return {};
            }
        }

        if (role == Qt::ForegroundRole && index.column() == 3 && tbl->foreignKeyTargets.isEmpty()) {
            const auto p = quesail::ui::themePalette(quesail::ui::currentThemeMode());
            return QColor(p.textMuted);
        }

        if (role == Qt::ToolTipRole) {
            const QString fk = tbl->foreignKeyTargets.isEmpty()
                                   ? QStringLiteral("无外键依赖")
                                   : QStringLiteral("依赖父表：") + tbl->foreignKeyTargets.join(QStringLiteral(", "));
            return truncateTooltip(QStringLiteral("%1 → %2 · %3 列 · %4")
                                       .arg(tbl->sourceTable.object, tbl->targetTable.object)
                                       .arg(tbl->columnMappings.size())
                                       .arg(fk));
        }

        return {};
    }

    bool setData(const QModelIndex &index, const QVariant &value, int role = Qt::EditRole) override {
        auto *tbl = tableAt(index.row());
        if (!tbl || index.column() != 0 || role != Qt::CheckStateRole)
            return false;
        const bool checked = (value.toInt() == Qt::Checked);
        if (tbl->selected == checked)
            return false;
        tbl->selected = checked;
        emit dataChanged(index, index, {Qt::CheckStateRole});
        return true;
    }

private:
    quesail::DataTransferPlan *plan_ = nullptr;
};

class DataTransferPane::ColumnMappingModel final : public QAbstractTableModel {
public:
    explicit ColumnMappingModel(QObject *parent = nullptr) : QAbstractTableModel(parent) {}

    void setTablePlan(quesail::DataTransferTablePlan *tablePlan, const quesail::ConnectionProfile *targetProfile) {
        beginResetModel();
        tablePlan_ = tablePlan;
        targetProfile_ = targetProfile;
        endResetModel();
    }

    int rowCount(const QModelIndex &parent = QModelIndex()) const override {
        return (parent.isValid() || !tablePlan_) ? 0 : tablePlan_->columnMappings.size();
    }

    int columnCount(const QModelIndex &parent = QModelIndex()) const override {
        return parent.isValid() ? 0 : 5;
    }

    QVariant headerData(int section, Qt::Orientation orientation, int role = Qt::DisplayRole) const override {
        if (orientation != Qt::Horizontal || role != Qt::DisplayRole)
            return {};
        switch (section) {
        case 0:
            return QStringLiteral("字段名");
        case 1:
            return QStringLiteral("源类型");
        case 2:
            return QStringLiteral("目标类型");
        case 3:
            return QStringLiteral("可空");
        case 4:
            return QStringLiteral("主键");
        default:
            return {};
        }
    }

    Qt::ItemFlags flags(const QModelIndex &index) const override {
        if (!index.isValid())
            return Qt::NoItemFlags;
        auto base = Qt::ItemIsEnabled | Qt::ItemIsSelectable;
        if (index.column() == 2 && tablePlan_)
            base |= Qt::ItemIsEditable;
        return base;
    }

    QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const override {
        if (!index.isValid() || !tablePlan_ || index.row() < 0 || index.row() >= tablePlan_->columnMappings.size())
            return {};
        const auto &col = tablePlan_->columnMappings[index.row()];

        if (role == Qt::DisplayRole || role == Qt::EditRole) {
            switch (index.column()) {
            case 0:
                return col.columnName;
            case 1:
                return col.sourceType;
            case 2:
                return col.targetType;
            case 3:
                return col.nullable ? QStringLiteral("NULL") : QStringLiteral("NOT NULL");
            case 4:
                return col.primaryKey > 0 ? QStringLiteral("PK(%1)").arg(col.primaryKey) : QStringLiteral("-");
            default:
                return {};
            }
        }

        if (role == Qt::ForegroundRole) {
            const auto p = quesail::ui::themePalette(quesail::ui::currentThemeMode());
            if (index.column() == 2 && col.sourceType.compare(col.targetType, Qt::CaseInsensitive) != 0)
                return QColor(p.accent);
            if (index.column() == 4 && col.primaryKey == 0)
                return QColor(p.textMuted);
        }

        if (role == Qt::ToolTipRole) {
            return truncateTooltip(QStringLiteral("%1: %2 → %3")
                                       .arg(col.columnName, col.sourceType, col.targetType));
        }
        return {};
    }

    bool setData(const QModelIndex &index, const QVariant &value, int role = Qt::EditRole) override {
        if (!tablePlan_ || index.column() != 2 || role != Qt::EditRole)
            return false;
        if (index.row() < 0 || index.row() >= tablePlan_->columnMappings.size())
            return false;

        const QString updated = value.toString().trimmed();
        if (updated.isEmpty() || tablePlan_->columnMappings[index.row()].targetType == updated)
            return false;

        tablePlan_->columnMappings[index.row()].targetType = updated;
        if (index.row() < tablePlan_->targetDefinition.columns.size())
            tablePlan_->targetDefinition.columns[index.row()].type = updated;

        if (targetProfile_) {
            try {
                tablePlan_->createTableDdl = quesail::createTableSql(*targetProfile_, tablePlan_->targetDefinition);
            } catch (const std::exception &) {
            }
        }
        emit dataChanged(index, index, {Qt::DisplayRole, Qt::EditRole});
        return true;
    }

private:
    quesail::DataTransferTablePlan *tablePlan_ = nullptr;
    const quesail::ConnectionProfile *targetProfile_ = nullptr;
};

class DataTransferPane::TransferReportModel final : public QAbstractTableModel {
public:
    explicit TransferReportModel(QObject *parent = nullptr) : QAbstractTableModel(parent) {}

    void setReport(const quesail::DataTransferReport &report) {
        beginResetModel();
        rows_ = report.tables;
        endResetModel();
    }

    void clear() {
        beginResetModel();
        rows_.clear();
        endResetModel();
    }

    int rowCount(const QModelIndex &parent = QModelIndex()) const override {
        return parent.isValid() ? 0 : rows_.size();
    }

    int columnCount(const QModelIndex &parent = QModelIndex()) const override {
        return parent.isValid() ? 0 : 7;
    }

    QVariant headerData(int section, Qt::Orientation orientation, int role = Qt::DisplayRole) const override {
        if (orientation != Qt::Horizontal || role != Qt::DisplayRole)
            return {};
        switch (section) {
        case 0:
            return QStringLiteral("表名");
        case 1:
            return QStringLiteral("源行数");
        case 2:
            return QStringLiteral("已迁移行数");
        case 3:
            return QStringLiteral("目标行数");
        case 4:
            return QStringLiteral("建表");
        case 5:
            return QStringLiteral("校验结果");
        case 6:
            return QStringLiteral("错误信息");
        default:
            return {};
        }
    }

    QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const override {
        if (!index.isValid() || index.row() < 0 || index.row() >= rows_.size())
            return {};
        const auto &item = rows_[index.row()];

        if (role == Qt::DisplayRole) {
            switch (index.column()) {
            case 0:
                return item.tableName;
            case 1:
                return item.sourceRows;
            case 2:
                return item.transferredRows;
            case 3:
                return item.targetRows;
            case 4:
                return item.schemaApplied ? QStringLiteral("已创建") : QStringLiteral("-");
            case 5:
                if (!item.error.isEmpty())
                    return QStringLiteral("失败");
                return item.verified ? QStringLiteral("校验通过") : QStringLiteral("未通过");
            case 6:
                return item.error;
            default:
                return {};
            }
        }

        if (role == Qt::ForegroundRole && index.column() == 5) {
            const auto p = quesail::ui::themePalette(quesail::ui::currentThemeMode());
            if (!item.error.isEmpty() || !item.verified)
                return QColor(p.danger);
            return QColor(p.success);
        }

        if (role == Qt::ToolTipRole) {
            return truncateTooltip(QStringLiteral("%1 · 源 %2 / 写入 %3 / 目标 %4%5")
                                       .arg(item.tableName)
                                       .arg(item.sourceRows)
                                       .arg(item.transferredRows)
                                       .arg(item.targetRows)
                                       .arg(item.error.isEmpty() ? QString() : QStringLiteral(" · ") + item.error));
        }

        return {};
    }

private:
    QVector<quesail::DataTransferTableReport> rows_;
};

DataTransferPane::DataTransferPane(
    const QVector<quesail::ConnectionProfile> *profiles,
    std::function<std::optional<quesail::ConnectionProfile>(const QString &)> authenticate,
    QWidget *parent)
    : WorkspacePane(parent), profiles_(profiles), authenticate_(std::move(authenticate)) {
    kind = quesail::WorkspaceTabKind::Definition;
    setObjectName(QStringLiteral("dataTransferPane"));

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(12, 10, 12, 10);
    root->setSpacing(8);

    // 1. Top source/target & migration policy card.
    topCard_ = new QFrame(this);
    topCard_->setObjectName(QStringLiteral("dataTransferTopCard"));
    quesail::ui::styleCardPanel(topCard_);
    auto *cardLayout = new QVBoxLayout(topCard_);
    cardLayout->setContentsMargins(12, 10, 12, 10);
    cardLayout->setSpacing(8);

    auto *endpointRow = new QHBoxLayout;
    endpointRow->setSpacing(8);

    auto *srcLabel = new QLabel(QStringLiteral("源端"), topCard_);
    srcLabel->setStyleSheet(QStringLiteral("font-weight:600;"));
    sourceConnSelect_ = new quesail::ui::Select(topCard_);
    sourceConnSelect_->setObjectName(QStringLiteral("transferSourceConnection"));
    sourceConnSelect_->setProperty("elideCurrentText", true);
    sourceConnSelect_->setMinimumWidth(170);
    sourceConnSelect_->enableTextFilter();

    sourceSchemaInput_ = new quesail::ui::TextInput(topCard_);
    sourceSchemaInput_->setObjectName(QStringLiteral("transferSourceSchema"));
    sourceSchemaInput_->setPlaceholderText(QStringLiteral("源 Schema / 数据库"));
    sourceSchemaInput_->setMinimumWidth(130);
    sourceSchemaInput_->setMaximumWidth(210);

    swapButton_ = new quesail::ui::Button(QStringLiteral("交换"), QStringLiteral("swapTransferEndpoints"),
                                          quesail::ui::QuickActionIcon::Compare, topCard_);

    auto *dstLabel = new QLabel(QStringLiteral("目标"), topCard_);
    dstLabel->setStyleSheet(QStringLiteral("font-weight:600;"));
    targetConnSelect_ = new quesail::ui::Select(topCard_);
    targetConnSelect_->setObjectName(QStringLiteral("transferTargetConnection"));
    targetConnSelect_->setProperty("elideCurrentText", true);
    targetConnSelect_->setMinimumWidth(170);
    targetConnSelect_->enableTextFilter();

    targetSchemaInput_ = new quesail::ui::TextInput(topCard_);
    targetSchemaInput_->setObjectName(QStringLiteral("transferTargetSchema"));
    targetSchemaInput_->setPlaceholderText(QStringLiteral("目标 Schema / 数据库"));
    targetSchemaInput_->setMinimumWidth(130);
    targetSchemaInput_->setMaximumWidth(210);

    endpointRow->addWidget(srcLabel);
    endpointRow->addWidget(sourceConnSelect_, 1);
    endpointRow->addWidget(sourceSchemaInput_);
    endpointRow->addWidget(swapButton_);
    endpointRow->addWidget(dstLabel);
    endpointRow->addWidget(targetConnSelect_, 1);
    endpointRow->addWidget(targetSchemaInput_);
    cardLayout->addLayout(endpointRow);

    auto *optionRow = new QHBoxLayout;
    optionRow->setSpacing(10);

    auto *modeLabel = new QLabel(QStringLiteral("传输模式"), topCard_);
    modeSelect_ = new quesail::ui::Select(topCard_);
    modeSelect_->setObjectName(QStringLiteral("transferModeSelect"));
    modeSelect_->addItem(QStringLiteral("结构与数据"), static_cast<int>(quesail::DataTransferMode::SchemaAndData));
    modeSelect_->addItem(QStringLiteral("仅结构"), static_cast<int>(quesail::DataTransferMode::SchemaOnly));
    modeSelect_->addItem(QStringLiteral("仅数据"), static_cast<int>(quesail::DataTransferMode::DataOnly));

    auto *conflictLabel = new QLabel(QStringLiteral("冲突策略"), topCard_);
    conflictSelect_ = new quesail::ui::Select(topCard_);
    conflictSelect_->setObjectName(QStringLiteral("transferConflictSelect"));
    conflictSelect_->addItem(QStringLiteral("存在则失败"), static_cast<int>(quesail::DataTransferConflict::Fail));
    conflictSelect_->addItem(QStringLiteral("删除并重建"), static_cast<int>(quesail::DataTransferConflict::DropAndRecreate));
    conflictSelect_->addItem(QStringLiteral("清空后写入"), static_cast<int>(quesail::DataTransferConflict::Truncate));
    conflictSelect_->addItem(QStringLiteral("追加写入"), static_cast<int>(quesail::DataTransferConflict::Append));

    auto *batchLabel = new QLabel(QStringLiteral("批大小"), topCard_);
    batchSizeInput_ = new quesail::ui::NumberInput(topCard_);
    batchSizeInput_->setObjectName(QStringLiteral("transferBatchSize"));
    batchSizeInput_->setRange(1, 2000);
    batchSizeInput_->setSingleStep(100);
    batchSizeInput_->setValue(500);
    batchSizeInput_->setMinimumWidth(84);

    planButton_ = new quesail::ui::PushButton(QStringLiteral("生成迁移计划"), topCard_);
    planButton_->setObjectName(QStringLiteral("generateTransferPlan"));
    planButton_->setProperty("primary", true);

    runButton_ = new quesail::ui::PushButton(QStringLiteral("开始迁移"), topCard_);
    runButton_->setObjectName(QStringLiteral("startDataTransfer"));
    runButton_->setProperty("destructive", true);

    stopButton_ = new quesail::ui::Button(QStringLiteral("停止"), QStringLiteral("stopDataTransfer"),
                                          quesail::ui::QuickActionIcon::Stop, topCard_);

    optionRow->addWidget(modeLabel);
    optionRow->addWidget(modeSelect_);
    optionRow->addSpacing(4);
    optionRow->addWidget(conflictLabel);
    optionRow->addWidget(conflictSelect_);
    optionRow->addSpacing(4);
    optionRow->addWidget(batchLabel);
    optionRow->addWidget(batchSizeInput_);
    optionRow->addStretch();
    optionRow->addWidget(planButton_);
    optionRow->addWidget(runButton_);
    optionRow->addWidget(stopButton_);
    cardLayout->addLayout(optionRow);

    root->addWidget(topCard_);

    // 2. Summary & table selection toolbar.
    auto *summaryBar = new QHBoxLayout;
    summaryBar->setSpacing(8);

    tableCountBadge_ = quesail::ui::makeBadgeLabel(QStringLiteral("共 0 张表"), QStringLiteral("neutral"), this);
    selectedCountBadge_ = quesail::ui::makeBadgeLabel(QStringLiteral("已选 0 张"), QStringLiteral("dev"), this);
    dialectBadge_ = quesail::ui::makeBadgeLabel(QStringLiteral("待选择方言"), QStringLiteral("neutral"), this);

    selectAllButton_ = new quesail::ui::Button(QStringLiteral("全选"), QStringLiteral("selectAllTransferTables"), this);
    deselectAllButton_ = new quesail::ui::Button(QStringLiteral("取消全选"), QStringLiteral("deselectAllTransferTables"), this);

    summaryBar->addWidget(tableCountBadge_);
    summaryBar->addWidget(selectedCountBadge_);
    summaryBar->addWidget(dialectBadge_);
    summaryBar->addStretch();
    summaryBar->addWidget(selectAllButton_);
    summaryBar->addWidget(deselectAllButton_);
    root->addLayout(summaryBar);

    // 3. Main split workspace: checkable table list on left, mapping/DDL/report tabs on right.
    mainSplitter_ = new QSplitter(Qt::Horizontal, this);
    mainSplitter_->setChildrenCollapsible(false);

    tableModel_ = new TablePlanModel(this);
    tableModel_->setPlan(&currentPlan_);
    tableListView_ = new quesail::ui::ObjectGrid(mainSplitter_);
    tableListView_->setObjectName(QStringLiteral("transferTableList"));
    tableListView_->setModel(tableModel_);
    tableListView_->setSelectionBehavior(QAbstractItemView::SelectRows);
    tableListView_->setSelectionMode(QAbstractItemView::SingleSelection);
    tableListView_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    tableListView_->setAlternatingRowColors(true);
    tableListView_->verticalHeader()->hide();
    tableListView_->horizontalHeader()->resizeSection(0, 46);
    tableListView_->horizontalHeader()->resizeSection(1, 160);
    tableListView_->horizontalHeader()->resizeSection(2, 160);
    tableListView_->horizontalHeader()->setStretchLastSection(true);

    rightTabs_ = new QTabWidget(mainSplitter_);
    rightTabs_->setObjectName(QStringLiteral("transferDetailTabs"));

    // Tab 1: Column type mappings.
    mappingModel_ = new ColumnMappingModel(this);
    mappingTableView_ = new quesail::ui::ObjectGrid(rightTabs_);
    mappingTableView_->setObjectName(QStringLiteral("transferColumnMappings"));
    mappingTableView_->setModel(mappingModel_);
    mappingTableView_->setSelectionBehavior(QAbstractItemView::SelectRows);
    mappingTableView_->setSelectionMode(QAbstractItemView::SingleSelection);
    mappingTableView_->setAlternatingRowColors(true);
    mappingTableView_->verticalHeader()->hide();
    mappingTableView_->horizontalHeader()->resizeSection(0, 150);
    mappingTableView_->horizontalHeader()->resizeSection(1, 140);
    mappingTableView_->horizontalHeader()->resizeSection(2, 150);
    mappingTableView_->horizontalHeader()->resizeSection(3, 80);
    mappingTableView_->horizontalHeader()->setStretchLastSection(true);
    rightTabs_->addTab(mappingTableView_, QStringLiteral("字段类型映射"));

    // Tab 2: Target DDL preview.
    auto *ddlPage = new QWidget(rightTabs_);
    auto *ddlLayout = new QVBoxLayout(ddlPage);
    ddlLayout->setContentsMargins(6, 6, 6, 6);
    ddlLayout->setSpacing(6);

    auto *ddlToolbar = new QHBoxLayout;
    ddlToolbar->setSpacing(8);
    showAllDdlCheck_ = new quesail::ui::CheckBox(QStringLiteral("显示全部已选表 DDL"), ddlPage);
    showAllDdlCheck_->setObjectName(QStringLiteral("showAllTransferDdl"));
    copyDdlButton_ = new quesail::ui::Button(QStringLiteral("复制 DDL"), QStringLiteral("copyTransferDdl"),
                                             quesail::ui::QuickActionIcon::Copy, ddlPage);
    ddlToolbar->addWidget(showAllDdlCheck_);
    ddlToolbar->addStretch();
    ddlToolbar->addWidget(copyDdlButton_);
    ddlLayout->addLayout(ddlToolbar);

    ddlPreview_ = new QPlainTextEdit(ddlPage);
    ddlPreview_->setObjectName(QStringLiteral("transferDdlPreview"));
    ddlPreview_->setReadOnly(true);
    ddlPreview_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    ddlPreview_->setPlaceholderText(QStringLiteral("生成迁移计划后，可在此预览目标库建表 DDL"));
    ddlLayout->addWidget(ddlPreview_, 1);
    rightTabs_->addTab(ddlPage, QStringLiteral("目标 DDL 预览"));

    // Tab 3: Verification report.
    reportModel_ = new TransferReportModel(this);
    reportTableView_ = new quesail::ui::ObjectGrid(rightTabs_);
    reportTableView_->setObjectName(QStringLiteral("transferReportTable"));
    reportTableView_->setModel(reportModel_);
    reportTableView_->setSelectionBehavior(QAbstractItemView::SelectRows);
    reportTableView_->setSelectionMode(QAbstractItemView::SingleSelection);
    reportTableView_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    reportTableView_->setAlternatingRowColors(true);
    reportTableView_->verticalHeader()->hide();
    reportTableView_->horizontalHeader()->resizeSection(0, 150);
    reportTableView_->horizontalHeader()->resizeSection(1, 76);
    reportTableView_->horizontalHeader()->resizeSection(2, 86);
    reportTableView_->horizontalHeader()->resizeSection(3, 76);
    reportTableView_->horizontalHeader()->resizeSection(4, 68);
    reportTableView_->horizontalHeader()->resizeSection(5, 86);
    reportTableView_->horizontalHeader()->setStretchLastSection(true);
    rightTabs_->addTab(reportTableView_, QStringLiteral("迁移校验报告"));

    mainSplitter_->addWidget(tableListView_);
    mainSplitter_->addWidget(rightTabs_);
    mainSplitter_->setStretchFactor(0, 4);
    mainSplitter_->setStretchFactor(1, 6);
    root->addWidget(mainSplitter_, 1);

    // 4. Bottom progress bar & status label.
    progressCard_ = new QFrame(this);
    progressCard_->setObjectName(QStringLiteral("dataTransferProgressCard"));
    quesail::ui::styleCardPanel(progressCard_);
    auto *progressLayout = new QHBoxLayout(progressCard_);
    progressLayout->setContentsMargins(10, 7, 10, 7);
    progressLayout->setSpacing(10);

    progressBar_ = new QProgressBar(progressCard_);
    progressBar_->setObjectName(QStringLiteral("dataTransferProgressBar"));
    progressBar_->setMinimum(0);
    progressBar_->setMaximum(1);
    progressBar_->setValue(0);
    progressBar_->setTextVisible(true);
    progressBar_->setFixedWidth(180);

    progressLabel_ = new QLabel(QStringLiteral("请选择源端与目标端连接后点击“生成迁移计划”"), progressCard_);
    progressLabel_->setObjectName(QStringLiteral("dataTransferProgressLabel"));
    progressLabel_->setTextFormat(Qt::PlainText);
    progressLabel_->setTextInteractionFlags(Qt::TextSelectableByMouse);

    progressLayout->addWidget(progressBar_);
    progressLayout->addWidget(progressLabel_, 1);
    root->addWidget(progressCard_);

    // Wire signals.
    populateConnections();

    connect(sourceConnSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
            [this](int) { onConnectionChanged(Side::Source); });
    connect(targetConnSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
            [this](int) { onConnectionChanged(Side::Target); });
    connect(swapButton_, &QToolButton::clicked, this, &DataTransferPane::swapSides);

    connect(modeSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) {
        currentPlan_.mode = currentMode();
        updateActionStates();
    });
    connect(conflictSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) {
        currentPlan_.conflict = currentConflict();
        updateActionStates();
    });

    connect(planButton_, &QPushButton::clicked, this, &DataTransferPane::startPlan);
    connect(runButton_, &QPushButton::clicked, this, &DataTransferPane::startTransfer);
    connect(stopButton_, &QToolButton::clicked, this, &DataTransferPane::stopOperation);

    connect(selectAllButton_, &QToolButton::clicked, this, [this] { selectAllTables(true); });
    connect(deselectAllButton_, &QToolButton::clicked, this, [this] { selectAllTables(false); });

    connect(tableListView_->selectionModel(), &QItemSelectionModel::currentRowChanged, this,
            [this](const QModelIndex &, const QModelIndex &) { onTableSelectionChanged(); });
    connect(tableModel_, &QAbstractItemModel::dataChanged, this, [this] {
        updateSummaryBadges();
        if (showAllDdlCheck_->isChecked())
            refreshDdlPreview();
        updateActionStates();
    });
    connect(mappingModel_, &QAbstractItemModel::dataChanged, this, [this] {
        refreshDdlPreview();
    });
    connect(showAllDdlCheck_, &QCheckBox::toggled, this, [this](bool) {
        refreshDdlPreview();
    });
    connect(copyDdlButton_, &QToolButton::clicked, this, &DataTransferPane::copyDdl);

    updateSummaryBadges();
    updateActionStates();
}

DataTransferPane::~DataTransferPane() {
    if (activeCancel_)
        activeCancel_->store(true);
    if (activeThread_) {
        activeThread_->disconnect(this);
        activeThread_->wait();
    }
}

void DataTransferPane::setBusy(bool busy) {
    externalBusy_ = busy;
    updateActionStates();
}

void DataTransferPane::refreshConnections() {
    populateConnections();
    updateSummaryBadges();
    updateActionStates();
}

void DataTransferPane::setSourceSelection(const QString &profileId, const QString &schema) {
    const int idx = sourceConnSelect_->findData(profileId);
    if (idx >= 0)
        sourceConnSelect_->setCurrentIndex(idx);
    if (!schema.isEmpty())
        sourceSchemaInput_->setText(schema);
    updateSummaryBadges();
    updateActionStates();
}

void DataTransferPane::setTargetSelection(const QString &profileId, const QString &schema) {
    const int idx = targetConnSelect_->findData(profileId);
    if (idx >= 0)
        targetConnSelect_->setCurrentIndex(idx);
    if (!schema.isEmpty())
        targetSchemaInput_->setText(schema);
    updateSummaryBadges();
    updateActionStates();
}

void DataTransferPane::populateConnections() {
    const QString prevSrc = currentProfileId(Side::Source);
    const QString prevDst = currentProfileId(Side::Target);

    QSignalBlocker srcBlock(sourceConnSelect_);
    QSignalBlocker dstBlock(targetConnSelect_);
    sourceConnSelect_->clear();
    targetConnSelect_->clear();

    if (profiles_) {
        for (const auto &profile : *profiles_) {
            if (quesail::isCommandDatabase(profile.driver) || profile.driver == quesail::DatabaseKind::Ssh)
                continue;
            const QIcon icon = quesail::ui::connectionListIcon(profile.driver);
            const QString label = profile.name.isEmpty() ? profile.database : profile.name;
            sourceConnSelect_->addItem(icon, label, profile.id);
            targetConnSelect_->addItem(icon, label, profile.id);
        }
    }

    if (!prevSrc.isEmpty()) {
        const int idx = sourceConnSelect_->findData(prevSrc);
        if (idx >= 0)
            sourceConnSelect_->setCurrentIndex(idx);
    }
    if (!prevDst.isEmpty()) {
        const int idx = targetConnSelect_->findData(prevDst);
        if (idx >= 0)
            targetConnSelect_->setCurrentIndex(idx);
    } else if (targetConnSelect_->count() > 1 && sourceConnSelect_->currentIndex() == 0) {
        targetConnSelect_->setCurrentIndex(1);
    }

    onConnectionChanged(Side::Source);
    onConnectionChanged(Side::Target);
}

void DataTransferPane::onConnectionChanged(Side side) {
    const auto profileOpt = findProfile(currentProfileId(side));
    auto *input = (side == Side::Source) ? sourceSchemaInput_ : targetSchemaInput_;
    QString &lastAuto = (side == Side::Source) ? lastAutoSourceSchema_ : lastAutoTargetSchema_;

    if (!profileOpt) {
        if (input->text() == lastAuto)
            input->clear();
        lastAuto.clear();
        updateSummaryBadges();
        updateActionStates();
        return;
    }

    const QString suggested = defaultSchemaForProfile(*profileOpt);
    if (input->text().trimmed().isEmpty() || input->text() == lastAuto)
        input->setText(suggested);
    lastAuto = suggested;
    updateSummaryBadges();
    updateActionStates();
}

void DataTransferPane::swapSides() {
    if (busy_ || externalBusy_)
        return;
    const QString srcId = currentProfileId(Side::Source);
    const QString dstId = currentProfileId(Side::Target);
    const QString srcSchema = sourceSchemaInput_->text();
    const QString dstSchema = targetSchemaInput_->text();

    {
        QSignalBlocker b1(sourceConnSelect_);
        QSignalBlocker b2(targetConnSelect_);
        const int sIdx = sourceConnSelect_->findData(dstId);
        const int tIdx = targetConnSelect_->findData(srcId);
        if (sIdx >= 0)
            sourceConnSelect_->setCurrentIndex(sIdx);
        if (tIdx >= 0)
            targetConnSelect_->setCurrentIndex(tIdx);
    }
    sourceSchemaInput_->setText(dstSchema);
    targetSchemaInput_->setText(srcSchema);
    std::swap(lastAutoSourceSchema_, lastAutoTargetSchema_);
    updateSummaryBadges();
    updateActionStates();
}

std::optional<quesail::ConnectionProfile> DataTransferPane::findProfile(const QString &profileId) const {
    if (!profiles_ || profileId.isEmpty())
        return std::nullopt;
    for (const auto &p : *profiles_) {
        if (p.id == profileId)
            return p;
    }
    return std::nullopt;
}

std::optional<quesail::ConnectionProfile> DataTransferPane::authenticateProfile(const QString &profileId) {
    if (authenticate_) {
        if (auto auth = authenticate_(profileId))
            return auth;
        return std::nullopt;
    }
    return findProfile(profileId);
}

QString DataTransferPane::currentProfileId(Side side) const {
    auto *combo = (side == Side::Source) ? sourceConnSelect_ : targetConnSelect_;
    return combo->currentData().toString();
}

QString DataTransferPane::defaultSchemaForProfile(const quesail::ConnectionProfile &profile) const {
    if (profile.driver == quesail::DatabaseKind::SQLite)
        return QStringLiteral("main");
    if (quesail::isMySqlFamily(profile.driver))
        return profile.database;
    return {};
}

quesail::DataTransferMode DataTransferPane::currentMode() const {
    return static_cast<quesail::DataTransferMode>(modeSelect_->currentData().toInt());
}

quesail::DataTransferConflict DataTransferPane::currentConflict() const {
    return static_cast<quesail::DataTransferConflict>(conflictSelect_->currentData().toInt());
}

void DataTransferPane::startPlan() {
    if (busy_ || externalBusy_)
        return;

    const QString srcId = currentProfileId(Side::Source);
    const QString dstId = currentProfileId(Side::Target);
    if (srcId.isEmpty() || dstId.isEmpty()) {
        quesail::ui::MessageDialog::warning(this, QStringLiteral("生成迁移计划"),
                                            QStringLiteral("请先选择源端与目标端连接。"));
        return;
    }

    const auto srcProfile = authenticateProfile(srcId);
    if (!srcProfile) {
        progressLabel_->setText(QStringLiteral("已取消源端连接认证"));
        return;
    }
    const auto dstProfile = authenticateProfile(dstId);
    if (!dstProfile) {
        progressLabel_->setText(QStringLiteral("已取消目标端连接认证"));
        return;
    }

    const QString srcSchema = sourceSchemaInput_->text().trimmed();
    const QString dstSchema = targetSchemaInput_->text().trimmed();
    const auto mode = currentMode();
    const auto conflict = currentConflict();

    busy_ = true;
    activeCancel_ = quesail::cancellation();
    const auto cancel = activeCancel_;
    mappingModel_->setTablePlan(nullptr, nullptr);
    ddlPreview_->clear();
    reportModel_->clear();
    lastReport_ = {};
    progressBar_->setRange(0, 0);
    progressLabel_->setText(QStringLiteral("正在读取源库结构并生成字段类型映射"));
    updateActionStates();

    struct PlanOutcome {
        quesail::DataTransferPlan plan;
        QString error;
    };
    auto outcome = std::make_shared<PlanOutcome>();

    auto *thread = QThread::create([src = *srcProfile, srcSchema, dst = *dstProfile, dstSchema, mode, conflict, cancel, outcome] {
        try {
            outcome->plan = quesail::planDataTransfer(src, srcSchema, dst, dstSchema, {}, mode, conflict, cancel);
        } catch (const std::exception &e) {
            outcome->error = QString::fromUtf8(e.what());
        }
    });
    activeThread_ = thread;

    connect(thread, &QThread::finished, this,
            [this, outcome, srcProfile = *srcProfile, dstProfile = *dstProfile] {
        busy_ = false;
        activeCancel_.reset();
        activeThread_.clear();
        progressBar_->setRange(0, 1);
        progressBar_->setValue(0);

        if (!outcome->error.isEmpty()) {
            progressLabel_->setText(QStringLiteral("生成计划失败：%1").arg(outcome->error));
            updateActionStates();
            quesail::ui::MessageDialog::warning(this, QStringLiteral("生成迁移计划失败"), outcome->error);
            return;
        }
        if (outcome->plan.cancelled) {
            progressLabel_->setText(QStringLiteral("生成迁移计划已停止"));
            updateActionStates();
            return;
        }

        currentPlan_ = std::move(outcome->plan);
        lastSourceProfile_ = srcProfile;
        lastTargetProfile_ = dstProfile;
        tableModel_->setPlan(&currentPlan_);

        updateSummaryBadges();
        if (tableModel_->rowCount() > 0) {
            tableListView_->selectRow(0);
            onTableSelectionChanged();
        } else {
            mappingModel_->setTablePlan(nullptr, nullptr);
            refreshDdlPreview();
        }
        rightTabs_->setCurrentIndex(0);

        QString summary = QStringLiteral("计划已就绪：共 %1 张表（已按外键拓扑排序）")
                              .arg(currentPlan_.tables.size());
        if (!currentPlan_.warnings.isEmpty())
            summary += QStringLiteral(" · 提示：%1").arg(currentPlan_.warnings.first());
        progressLabel_->setText(summary);
        updateActionStates();
    });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->start();
}

void DataTransferPane::startTransfer() {
    if (busy_ || externalBusy_ || !lastSourceProfile_ || !lastTargetProfile_)
        return;

    const int selectedCount = tableModel_->selectedCount();
    if (selectedCount <= 0) {
        quesail::ui::MessageDialog::information(this, QStringLiteral("开始迁移"),
                                                QStringLiteral("请先勾选至少一张需要迁移的表。"));
        return;
    }

    const auto srcProfile = authenticateProfile(lastSourceProfile_->id);
    if (!srcProfile) {
        progressLabel_->setText(QStringLiteral("已取消源端连接认证"));
        return;
    }
    const auto dstProfile = authenticateProfile(lastTargetProfile_->id);
    if (!dstProfile) {
        progressLabel_->setText(QStringLiteral("已取消目标端连接认证"));
        return;
    }

    if (dstProfile->readOnly) {
        quesail::ui::MessageDialog::warning(this, QStringLiteral("开始迁移"),
                                            QStringLiteral("目标连接为只读模式，无法执行数据迁移。"));
        return;
    }

    currentPlan_.mode = currentMode();
    currentPlan_.conflict = currentConflict();
    const int batchSize = batchSizeInput_->value();

    const QString dstName = (dstProfile->name.isEmpty() ? dstProfile->database : dstProfile->name) +
                            (currentPlan_.targetSchema.isEmpty() ? QString()
                                                                 : QStringLiteral(" · %1").arg(currentPlan_.targetSchema));
    QString confirmText = QStringLiteral("即将向目标库「%1」迁移 %2 张表。\n传输模式：%3\n冲突策略：%4\n批大小：%5")
                              .arg(dstName)
                              .arg(selectedCount)
                              .arg(modeDisplayName(currentPlan_.mode))
                              .arg(conflictDisplayName(currentPlan_.conflict))
                              .arg(batchSize);
    if (currentPlan_.conflict == quesail::DataTransferConflict::DropAndRecreate) {
        confirmText += QStringLiteral("\n\n注意：当前冲突策略为「删除并重建」，目标库中同名表及其原有数据将被删除。");
    } else if (currentPlan_.conflict == quesail::DataTransferConflict::Truncate) {
        confirmText += QStringLiteral("\n\n注意：当前冲突策略为「清空后写入」，目标库中同名表的原有数据将被清空。");
    }
    confirmText += QStringLiteral("\n\n确认开始迁移吗？");

    const auto answer = quesail::ui::MessageDialog::question(
        this, QStringLiteral("确认开始迁移"), confirmText,
        QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
    if (answer != QMessageBox::Yes)
        return;

    busy_ = true;
    activeCancel_ = quesail::cancellation();
    const auto cancel = activeCancel_;
    const quesail::DataTransferPlan planCopy = currentPlan_;
    reportModel_->clear();
    progressBar_->setRange(0, selectedCount);
    progressBar_->setValue(0);
    progressLabel_->setText(QStringLiteral("正在执行跨库迁移，共 %1 张表").arg(selectedCount));
    updateActionStates();

    auto out = std::make_shared<quesail::DataTransferReport>();
    auto *thread = QThread::create([this, src = *srcProfile, dst = *dstProfile, planCopy, batchSize, cancel, out] {
        *out = quesail::runDataTransfer(
            src, dst, planCopy, batchSize, cancel,
            [this](int current, int total, const QString &tableName) {
                QMetaObject::invokeMethod(
                    this,
                    [this, current, total, tableName] {
                        progressBar_->setRange(0, qMax(1, total));
                        progressBar_->setValue(qBound(0, current, total));
                        progressLabel_->setText(
                            QStringLiteral("正在迁移 (%1/%2)：%3").arg(current).arg(total).arg(tableName));
                    },
                    Qt::QueuedConnection);
            });
    });
    activeThread_ = thread;

    connect(thread, &QThread::finished, this, [this, out, selectedCount] {
        busy_ = false;
        activeCancel_.reset();
        activeThread_.clear();

        lastReport_ = std::move(*out);
        reportModel_->setReport(lastReport_);
        rightTabs_->setCurrentIndex(2);

        int verifiedCount = 0;
        for (const auto &t : lastReport_.tables) {
            if (t.verified)
                ++verifiedCount;
        }
        progressBar_->setRange(0, qMax(1, selectedCount));
        progressBar_->setValue(lastReport_.cancelled ? progressBar_->value() : selectedCount);
        updateActionStates();

        if (lastReport_.cancelled) {
            progressLabel_->setText(QStringLiteral("迁移已停止：已传输 %1 行").arg(lastReport_.totalTransferredRows));
            return;
        }
        if (!lastReport_.error.isEmpty()) {
            progressLabel_->setText(QStringLiteral("迁移失败：%1").arg(lastReport_.error));
            quesail::ui::MessageDialog::warning(this, QStringLiteral("迁移失败"), lastReport_.error);
            return;
        }

        const QString summary = QStringLiteral("迁移完成：%1/%2 张表校验通过，共传输 %3 行")
                                    .arg(verifiedCount)
                                    .arg(lastReport_.tables.size())
                                    .arg(lastReport_.totalTransferredRows);
        progressLabel_->setText(summary);
        quesail::ui::MessageDialog::information(this, QStringLiteral("迁移完成"), summary);
    });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->start();
}

void DataTransferPane::stopOperation() {
    if (activeCancel_) {
        activeCancel_->store(true);
        progressLabel_->setText(QStringLiteral("正在停止当前操作"));
    }
}

void DataTransferPane::selectAllTables(bool checked) {
    tableModel_->setAllChecked(checked);
    updateSummaryBadges();
    if (showAllDdlCheck_->isChecked())
        refreshDdlPreview();
    updateActionStates();
}

void DataTransferPane::onTableSelectionChanged() {
    const QModelIndex current = tableListView_->currentIndex();
    auto *tp = current.isValid() ? tableModel_->tableAt(current.row()) : nullptr;
    const auto *targetPtr = lastTargetProfile_ ? &(*lastTargetProfile_) : nullptr;
    mappingModel_->setTablePlan(tp, targetPtr);
    refreshDdlPreview();
}

void DataTransferPane::refreshDdlPreview() {
    QString text;
    if (showAllDdlCheck_->isChecked()) {
        for (const auto &tp : currentPlan_.tables) {
            if (!tp.selected || tp.createTableDdl.trimmed().isEmpty())
                continue;
            text += tp.createTableDdl + QStringLiteral(";\n\n");
            if (text.size() > kMaxDdlPreviewChars) {
                text.truncate(kMaxDdlPreviewChars);
                text += QStringLiteral("\n-- DDL 预览已截断\n");
                break;
            }
        }
    } else {
        const QModelIndex current = tableListView_->currentIndex();
        const auto *tp = current.isValid() ? tableModel_->tableAt(current.row()) : nullptr;
        if (tp && !tp->createTableDdl.trimmed().isEmpty())
            text = tp->createTableDdl + QStringLiteral(";");
    }
    ddlPreview_->setPlainText(text);
}

void DataTransferPane::copyDdl() {
    const QString text = ddlPreview_->toPlainText().trimmed();
    if (text.isEmpty())
        return;
    QApplication::clipboard()->setText(text);
    progressLabel_->setText(QStringLiteral("已复制目标 DDL 到剪贴板"));
}

void DataTransferPane::updateSummaryBadges() {
    const int total = currentPlan_.tables.size();
    const int selected = tableModel_->selectedCount();
    tableCountBadge_->setText(QStringLiteral("共 %1 张表").arg(total));
    selectedCountBadge_->setText(QStringLiteral("已选 %1 张").arg(selected));

    const auto srcOpt = findProfile(currentProfileId(Side::Source));
    const auto dstOpt = findProfile(currentProfileId(Side::Target));
    if (srcOpt && dstOpt) {
        dialectBadge_->setText(QStringLiteral("%1 → %2")
                                   .arg(quesail::databaseKindName(srcOpt->driver),
                                        quesail::databaseKindName(dstOpt->driver)));
    } else {
        dialectBadge_->setText(QStringLiteral("待选择方言"));
    }
}

void DataTransferPane::updateActionStates() {
    const bool locked = busy_ || externalBusy_;
    const bool hasEndpoints = !currentProfileId(Side::Source).isEmpty() && !currentProfileId(Side::Target).isEmpty();
    const bool hasTables = !currentPlan_.tables.isEmpty();
    const bool hasSelected = tableModel_->selectedCount() > 0;

    sourceConnSelect_->setEnabled(!locked);
    sourceSchemaInput_->setEnabled(!locked);
    swapButton_->setEnabled(!locked && hasEndpoints);
    targetConnSelect_->setEnabled(!locked);
    targetSchemaInput_->setEnabled(!locked);
    modeSelect_->setEnabled(!locked);
    conflictSelect_->setEnabled(!locked);
    batchSizeInput_->setEnabled(!locked);

    planButton_->setEnabled(!locked && hasEndpoints);
    runButton_->setEnabled(!locked && hasSelected && lastSourceProfile_.has_value() && lastTargetProfile_.has_value());
    stopButton_->setEnabled(busy_);

    selectAllButton_->setEnabled(!locked && hasTables);
    deselectAllButton_->setEnabled(!locked && hasTables);
    copyDdlButton_->setEnabled(!ddlPreview_->toPlainText().trimmed().isEmpty() || hasTables);
}
