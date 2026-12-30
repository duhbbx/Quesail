// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "table_partition_editor.hpp"
#include "quesail/i18n.hpp"
#include "quesail/ui_theme.hpp"
#include "result_grid.hpp"

#include <QDateEdit>
#include <QEvent>
#include <QFormLayout>
#include <QFrame>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QMenu>
#include <QSignalBlocker>
#include <QVBoxLayout>

namespace quesail::ui {
namespace {

constexpr int kColName = 0;
constexpr int kColLower = 1;
constexpr int kColUpper = 2;
constexpr int kColTablespace = 3;
constexpr int kColComment = 4;
constexpr int kColStatus = 5;

constexpr int kRoleOrigName = Qt::UserRole + 1;
constexpr int kRoleSchema = Qt::UserRole + 2;
constexpr int kRoleBoundKind = Qt::UserRole + 3;
constexpr int kRoleModulus = Qt::UserRole + 4;
constexpr int kRoleRemainder = Qt::UserRole + 5;
constexpr int kRoleEstRows = Qt::UserRole + 6;
constexpr int kRoleRawBound = Qt::UserRole + 8;

} // namespace

TablePartitionEditor::TablePartitionEditor(const quesail::ConnectionProfile& profile,
                                           QWidget* parent)
    : QWidget(parent),
      profile_(profile),
      caps_(quesail::partitionCapabilitiesFor(profile.driver)) {
    setObjectName(QStringLiteral("tablePartitionEditor"));
    buildUi();
    applyThemePalette();
    updateControlStates();
    revalidate();
}

void TablePartitionEditor::changeEvent(QEvent* event) {
    QWidget::changeEvent(event);
    if (event && event->type() == QEvent::PaletteChange)
        applyThemePalette();
}

void TablePartitionEditor::buildUi() {
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(10, 8, 10, 8);
    root->setSpacing(8);

    // Top row: enable checkbox + lock hint + ops manager link
    auto* topRow = new QHBoxLayout;
    topRow->setSpacing(10);
    enabledCheck_ = new CheckBox(quesail::trText(QStringLiteral("启用表分区")), this);
    enabledCheck_->setObjectName(QStringLiteral("tablePartitionEnabledCheck"));
    connect(enabledCheck_, &QCheckBox::toggled, this, [this](bool on) {
        if (loading_)
            return;
        spec_.enabled = on;
        if (on && spec_.strategy == quesail::PartitionStrategy::None && !caps_.supportedStrategies.isEmpty()) {
            spec_.strategy = caps_.supportedStrategies.first();
            const QSignalBlocker blocker(strategySelect_);
            strategySelect_->setCurrentIndex(0);
        }
        updateControlStates();
        revalidate();
        emit specChanged();
    });
    topRow->addWidget(enabledCheck_);

    lockHintLabel_ = new QLabel(this);
    lockHintLabel_->setWordWrap(true);
    topRow->addWidget(lockHintLabel_, 1);

    manageOpsBtn_ = new PushButton(quesail::trText(QStringLiteral("分区运维管理")), this);
    manageOpsBtn_->setObjectName(QStringLiteral("tablePartitionManageOpsBtn"));
    manageOpsBtn_->setIcon(quickActionIcon(QuickActionIcon::Settings));
    manageOpsBtn_->setVisible(false);
    connect(manageOpsBtn_, &QPushButton::clicked, this, &TablePartitionEditor::managePartitionsRequested);
    topRow->addWidget(manageOpsBtn_);
    root->addLayout(topRow);

    bodyWidget_ = new QWidget(this);
    auto* bodyLayout = new QVBoxLayout(bodyWidget_);
    bodyLayout->setContentsMargins(0, 0, 0, 0);
    bodyLayout->setSpacing(8);

    // Strategy bar
    auto* stratRow = new QHBoxLayout;
    stratRow->setSpacing(8);
    stratRow->addWidget(new QLabel(quesail::trText(QStringLiteral("分区策略")), bodyWidget_));
    strategySelect_ = new Select(bodyWidget_);
    strategySelect_->setObjectName(QStringLiteral("tablePartitionStrategySelect"));
    strategySelect_->setMinimumWidth(140);
    for (const auto st : caps_.supportedStrategies)
        strategySelect_->addItem(quesail::partitionStrategyLabel(st), int(st));
    connect(strategySelect_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this] {
        if (loading_)
            return;
        spec_.strategy = currentStrategy();
        updateControlStates();
        revalidate();
        emit specChanged();
    });
    stratRow->addWidget(strategySelect_);

    stratRow->addWidget(new QLabel(quesail::trText(QStringLiteral("分区键 / 表达式")), bodyWidget_));
    keyExprInput_ = new TextInput(bodyWidget_);
    keyExprInput_->setObjectName(QStringLiteral("tablePartitionKeyInput"));
    keyExprInput_->setPlaceholderText(quesail::trText(QStringLiteral("例如 created_at 或 YEAR(created_at)")));
    connect(keyExprInput_, &QLineEdit::textChanged, this, [this](const QString& txt) {
        if (loading_)
            return;
        spec_.keyExpression = txt.trimmed();
        spec_.keyColumns.clear();
        revalidate();
        emit specChanged();
    });
    stratRow->addWidget(keyExprInput_, 1);

    pickColsBtn_ = new PushButton(quesail::trText(QStringLiteral("选择字段")), bodyWidget_);
    pickColsBtn_->setObjectName(QStringLiteral("tablePartitionPickColsBtn"));
    pickColsBtn_->setIcon(quickActionIcon(QuickActionIcon::Columns));
    connect(pickColsBtn_, &QPushButton::clicked, this, &TablePartitionEditor::showColumnPicker);
    stratRow->addWidget(pickColsBtn_);

    hashCountWrap_ = new QWidget(bodyWidget_);
    auto* hcLayout = new QHBoxLayout(hashCountWrap_);
    hcLayout->setContentsMargins(0, 0, 0, 0);
    hcLayout->setSpacing(6);
    hcLayout->addWidget(new QLabel(quesail::trText(QStringLiteral("分区数")), hashCountWrap_));
    hashCountInput_ = new NumberInput(hashCountWrap_);
    hashCountInput_->setRange(1, 1024);
    hashCountInput_->setValue(4);
    connect(hashCountInput_, qOverload<int>(&QSpinBox::valueChanged), this, [this](int val) {
        if (loading_)
            return;
        spec_.hashPartitionCount = val;
        revalidate();
        emit specChanged();
    });
    hcLayout->addWidget(hashCountInput_);
    stratRow->addWidget(hashCountWrap_);

    intervalWrap_ = new QWidget(bodyWidget_);
    auto* ivLayout = new QHBoxLayout(intervalWrap_);
    ivLayout->setContentsMargins(0, 0, 0, 0);
    ivLayout->setSpacing(6);
    ivLayout->addWidget(new QLabel(QStringLiteral("INTERVAL"), intervalWrap_));
    intervalInput_ = new TextInput(intervalWrap_);
    intervalInput_->setPlaceholderText(QStringLiteral("NUMTOYMINTERVAL(1,'MONTH')"));
    intervalInput_->setMinimumWidth(190);
    connect(intervalInput_, &QLineEdit::textChanged, this, [this](const QString& txt) {
        if (loading_)
            return;
        spec_.intervalExpression = txt.trimmed();
        emit specChanged();
    });
    ivLayout->addWidget(intervalInput_);
    stratRow->addWidget(intervalWrap_);

    bodyLayout->addLayout(stratRow);

    // SQL Server PF / PS row
    sqlServerWrap_ = new QWidget(bodyWidget_);
    auto* ssLayout = new QHBoxLayout(sqlServerWrap_);
    ssLayout->setContentsMargins(0, 0, 0, 0);
    ssLayout->setSpacing(8);
    ssFunctionInput_ = new TextInput(sqlServerWrap_);
    ssFunctionInput_->setPlaceholderText(quesail::trText(QStringLiteral("分区函数名")));
    ssSchemeInput_ = new TextInput(sqlServerWrap_);
    ssSchemeInput_->setPlaceholderText(quesail::trText(QStringLiteral("分区方案名")));
    ssRangeSideSelect_ = new Select(sqlServerWrap_);
    ssRangeSideSelect_->addItem(QStringLiteral("RANGE RIGHT"), int(quesail::SqlServerRangeSide::Right));
    ssRangeSideSelect_->addItem(QStringLiteral("RANGE LEFT"), int(quesail::SqlServerRangeSide::Left));
    ssBoundaryTypeInput_ = new TextInput(sqlServerWrap_);
    ssBoundaryTypeInput_->setPlaceholderText(QStringLiteral("DATE / INT"));
    ssBoundaryTypeInput_->setMaximumWidth(120);
    ssFilegroupsInput_ = new TextInput(sqlServerWrap_);
    ssFilegroupsInput_->setPlaceholderText(QStringLiteral("PRIMARY, FG1"));
    ssLayout->addWidget(new QLabel(quesail::trText(QStringLiteral("分区函数")), sqlServerWrap_));
    ssLayout->addWidget(ssFunctionInput_, 1);
    ssLayout->addWidget(new QLabel(quesail::trText(QStringLiteral("分区方案")), sqlServerWrap_));
    ssLayout->addWidget(ssSchemeInput_, 1);
    ssLayout->addWidget(ssRangeSideSelect_);
    ssLayout->addWidget(ssBoundaryTypeInput_);
    ssLayout->addWidget(new QLabel(quesail::trText(QStringLiteral("文件组")), sqlServerWrap_));
    ssLayout->addWidget(ssFilegroupsInput_, 1);
    connect(ssFunctionInput_, &QLineEdit::textChanged, this, [this](const QString& t) { if (!loading_) { spec_.sqlServerFunctionName = t.trimmed(); revalidate(); emit specChanged(); } });
    connect(ssSchemeInput_, &QLineEdit::textChanged, this, [this](const QString& t) { if (!loading_) { spec_.sqlServerSchemeName = t.trimmed(); revalidate(); emit specChanged(); } });
    connect(ssRangeSideSelect_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this] { if (!loading_) { spec_.sqlServerRangeSide = static_cast<quesail::SqlServerRangeSide>(ssRangeSideSelect_->currentData().toInt()); emit specChanged(); } });
    connect(ssBoundaryTypeInput_, &QLineEdit::textChanged, this, [this](const QString& t) { if (!loading_) { spec_.sqlServerBoundaryType = t.trimmed(); emit specChanged(); } });
    connect(ssFilegroupsInput_, &QLineEdit::textChanged, this, [this](const QString& t) {
        if (loading_)
            return;
        spec_.sqlServerFilegroups.clear();
        for (const QString& fg : t.split(QLatin1Char(','), Qt::SkipEmptyParts))
            spec_.sqlServerFilegroups.append(fg.trimmed());
        emit specChanged();
    });
    bodyLayout->addWidget(sqlServerWrap_);

    // Collapsible subpartition bar
    subToggleBtn_ = new PushButton(quesail::trText(QStringLiteral("二级子分区配置")), bodyWidget_);
    subToggleBtn_->setCheckable(true);
    subToggleBtn_->setVisible(caps_.supportsSubpartitions);
    subWrap_ = new QWidget(bodyWidget_);
    auto* subLayout = new QHBoxLayout(subWrap_);
    subLayout->setContentsMargins(0, 0, 0, 0);
    subLayout->setSpacing(8);
    subStrategySelect_ = new Select(subWrap_);
    subStrategySelect_->addItem(quesail::trText(QStringLiteral("无")), int(quesail::PartitionStrategy::None));
    subStrategySelect_->addItem(QStringLiteral("HASH"), int(quesail::PartitionStrategy::Hash));
    subStrategySelect_->addItem(QStringLiteral("KEY"), int(quesail::PartitionStrategy::Key));
    subStrategySelect_->addItem(QStringLiteral("RANGE"), int(quesail::PartitionStrategy::Range));
    subStrategySelect_->addItem(QStringLiteral("LIST"), int(quesail::PartitionStrategy::List));
    subKeyInput_ = new TextInput(subWrap_);
    subKeyInput_->setPlaceholderText(quesail::trText(QStringLiteral("子分区键 / 表达式")));
    subCountInput_ = new NumberInput(subWrap_);
    subCountInput_->setRange(0, 256);
    subCountInput_->setValue(2);
    subLayout->addWidget(new QLabel(quesail::trText(QStringLiteral("子分区策略")), subWrap_));
    subLayout->addWidget(subStrategySelect_);
    subLayout->addWidget(new QLabel(quesail::trText(QStringLiteral("子分区键")), subWrap_));
    subLayout->addWidget(subKeyInput_, 1);
    subLayout->addWidget(new QLabel(quesail::trText(QStringLiteral("子分区数")), subWrap_));
    subLayout->addWidget(subCountInput_);
    subWrap_->setVisible(false);
    connect(subToggleBtn_, &QPushButton::toggled, this, [this](bool checked) { subWrap_->setVisible(checked && caps_.supportsSubpartitions); });
    connect(subStrategySelect_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this] { if (!loading_) { spec_.subpartitionStrategy = static_cast<quesail::PartitionStrategy>(subStrategySelect_->currentData().toInt()); emit specChanged(); } });
    connect(subKeyInput_, &QLineEdit::textChanged, this, [this](const QString& t) { if (!loading_) { spec_.subpartitionExpression = t.trimmed(); emit specChanged(); } });
    connect(subCountInput_, qOverload<int>(&QSpinBox::valueChanged), this, [this](int v) { if (!loading_) { spec_.subpartitionCount = v; emit specChanged(); } });
    if (caps_.supportsSubpartitions) {
        auto* toggleRow = new QHBoxLayout;
        toggleRow->addWidget(subToggleBtn_);
        toggleRow->addStretch(1);
        bodyLayout->addLayout(toggleRow);
    } else {
        subToggleBtn_->setVisible(false);
    }
    bodyLayout->addWidget(subWrap_);

    // Action toolbar
    auto* bar = new QHBoxLayout;
    bar->setSpacing(6);
    addRowBtn_ = new PushButton(quesail::trText(QStringLiteral("添加分区")), bodyWidget_);
    addRowBtn_->setObjectName(QStringLiteral("tablePartitionAddRowBtn"));
    addRowBtn_->setIcon(quickActionIcon(QuickActionIcon::Add));
    batchTimeBtn_ = new PushButton(quesail::trText(QStringLiteral("按时间批量生成")), bodyWidget_);
    batchTimeBtn_->setObjectName(QStringLiteral("tablePartitionBatchBtn"));
    batchTimeBtn_->setIcon(quickActionIcon(QuickActionIcon::Automation));
    addCatchAllBtn_ = new PushButton(
        caps_.usesChildTablePartitions ? quesail::trText(QStringLiteral("添加 DEFAULT 分区"))
                                       : quesail::trText(QStringLiteral("添加 MAXVALUE 分区")),
        bodyWidget_);
    addCatchAllBtn_->setIcon(quickActionIcon(QuickActionIcon::Add));
    moveUpBtn_ = new PushButton(quesail::trText(QStringLiteral("上移")), bodyWidget_);
    moveUpBtn_->setIcon(quickActionIcon(QuickActionIcon::Up));
    moveDownBtn_ = new PushButton(quesail::trText(QStringLiteral("下移")), bodyWidget_);
    moveDownBtn_->setIcon(quickActionIcon(QuickActionIcon::Down));
    removeRowBtn_ = new PushButton(quesail::trText(QStringLiteral("移除")), bodyWidget_);
    removeRowBtn_->setIcon(quickActionIcon(QuickActionIcon::Remove));
    bar->addWidget(addRowBtn_);
    bar->addWidget(batchTimeBtn_);
    bar->addWidget(addCatchAllBtn_);
    bar->addSpacing(8);
    bar->addWidget(moveUpBtn_);
    bar->addWidget(moveDownBtn_);
    bar->addWidget(removeRowBtn_);
    bar->addStretch(1);
    bodyLayout->addLayout(bar);

    connect(addRowBtn_, &QPushButton::clicked, this, &TablePartitionEditor::addDefaultRow);
    connect(batchTimeBtn_, &QPushButton::clicked, this, &TablePartitionEditor::showBatchTimeDialog);
    connect(addCatchAllBtn_, &QPushButton::clicked, this, &TablePartitionEditor::addCatchAllRow);
    connect(moveUpBtn_, &QPushButton::clicked, this, [this] { moveSelectedRow(-1); });
    connect(moveDownBtn_, &QPushButton::clicked, this, [this] { moveSelectedRow(1); });
    connect(removeRowBtn_, &QPushButton::clicked, this, &TablePartitionEditor::removeSelectedRow);

    // Editable partition table
    tableModel_ = new QStandardItemModel(0, 6, this);
    tableModel_->setHorizontalHeaderLabels(QStringList{
        quesail::trText(QStringLiteral("分区名")),
        quesail::trText(QStringLiteral("下界 (FROM)")),
        quesail::trText(QStringLiteral("上界 / 边界")),
        quesail::trText(QStringLiteral("表空间")),
        quesail::trText(QStringLiteral("注释")),
        quesail::trText(QStringLiteral("状态 / 行数"))
    });
    tableView_ = new QTableView(bodyWidget_);
    tableView_->setObjectName(QStringLiteral("tablePartitionsGrid"));
    tableView_->setModel(tableModel_);
    tableView_->setSelectionBehavior(QAbstractItemView::SelectRows);
    tableView_->setSelectionMode(QAbstractItemView::SingleSelection);
    tableView_->setAlternatingRowColors(true);
    tableView_->verticalHeader()->setVisible(false);
    tableView_->horizontalHeader()->setStretchLastSection(true);
    tableView_->setColumnHidden(kColLower, !caps_.usesChildTablePartitions);
    tableView_->setColumnHidden(kColComment, !caps_.supportsPartitionComments);
    connect(tableModel_, &QStandardItemModel::itemChanged, this, [this] {
        if (loading_)
            return;
        syncTableToItems();
        revalidate();
        emit specChanged();
    });
    bodyLayout->addWidget(tableView_, 1);

    root->addWidget(bodyWidget_, 1);

    // Validation banner
    validationBar_ = new QWidget(this);
    validationBar_->setObjectName(QStringLiteral("tablePartitionValidationBar"));
    auto* valLayout = new QHBoxLayout(validationBar_);
    valLayout->setContentsMargins(10, 6, 10, 6);
    valLayout->setSpacing(10);
    validationLabel_ = new QLabel(validationBar_);
    validationLabel_->setObjectName(QStringLiteral("tablePartitionValidationLabel"));
    validationLabel_->setWordWrap(true);
    valLayout->addWidget(validationLabel_, 1);
    fixPkBtn_ = new PushButton(quesail::trText(QStringLiteral("将分区键加入主键")), validationBar_);
    fixPkBtn_->setObjectName(QStringLiteral("tablePartitionFixPkBtn"));
    fixPkBtn_->setVisible(false);
    connect(fixPkBtn_, &QPushButton::clicked, this, [this] {
        if (!missingPkCols_.isEmpty())
            emit addColumnsToPrimaryKeyRequested(missingPkCols_);
    });
    valLayout->addWidget(fixPkBtn_);
    root->addWidget(validationBar_);
}

void TablePartitionEditor::applyThemePalette() {
    const auto& c = quesail::activeThemeSpec().colors;
    lockHintLabel_->setStyleSheet(QStringLiteral("color: %1;").arg(c.textMuted));
}

quesail::PartitionStrategy TablePartitionEditor::currentStrategy() const {
    if (!strategySelect_ || strategySelect_->currentIndex() < 0)
        return quesail::PartitionStrategy::None;
    return static_cast<quesail::PartitionStrategy>(strategySelect_->currentData().toInt());
}

quesail::PartitionBoundKind TablePartitionEditor::defaultBoundKindForCurrentStrategy() const {
    const auto st = currentStrategy();
    if (st == quesail::PartitionStrategy::List || st == quesail::PartitionStrategy::ListColumns)
        return quesail::PartitionBoundKind::ListValues;
    if (st == quesail::PartitionStrategy::Hash || st == quesail::PartitionStrategy::LinearHash ||
        st == quesail::PartitionStrategy::Key || st == quesail::PartitionStrategy::LinearKey) {
        return caps_.usesChildTablePartitions ? quesail::PartitionBoundKind::HashModulus : quesail::PartitionBoundKind::AutoHash;
    }
    return caps_.usesChildTablePartitions ? quesail::PartitionBoundKind::RangeFromTo : quesail::PartitionBoundKind::LessThan;
}

void TablePartitionEditor::updateControlStates() {
    const bool on = spec_.enabled;
    bodyWidget_->setEnabled(on && !readOnly_);
    enabledCheck_->setEnabled(!readOnly_ && caps_.supportsPartitions);
    manageOpsBtn_->setVisible(tableExists_ && caps_.supportsPartitions);

    const bool strategyLocked = tableExists_ &&
        !(isMySqlFamily(profile_.driver) || profile_.driver == quesail::DatabaseKind::GreatSql ||
          profile_.driver == quesail::DatabaseKind::GoldenDb || profile_.driver == quesail::DatabaseKind::TdSql ||
          profile_.driver == quesail::DatabaseKind::PolarDbMySql || profile_.driver == quesail::DatabaseKind::PolarDbX);
    strategySelect_->setEnabled(!strategyLocked);
    keyExprInput_->setEnabled(!strategyLocked);
    pickColsBtn_->setEnabled(!strategyLocked);
    if (tableExists_ && on && strategyLocked) {
        lockHintLabel_->setText(quesail::trText(QStringLiteral("已有表的分区策略与分区键不可在线修改，但可增删分区或使用分区运维管理。")));
    } else if (tableExists_ && !on && strategyLocked) {
        enabledCheck_->setEnabled(false);
        lockHintLabel_->setText(quesail::trText(QStringLiteral("已有普通表不支持在此在线转为分区表，请通过数据迁移或重建表完成。")));
    } else {
        lockHintLabel_->clear();
    }

    const auto st = currentStrategy();
    const bool isHash = (st == quesail::PartitionStrategy::Hash || st == quesail::PartitionStrategy::LinearHash ||
                         st == quesail::PartitionStrategy::Key || st == quesail::PartitionStrategy::LinearKey);
    hashCountWrap_->setVisible(isHash && !caps_.usesChildTablePartitions);
    intervalWrap_->setVisible(caps_.supportsInterval &&
                              (st == quesail::PartitionStrategy::Range || st == quesail::PartitionStrategy::Interval));
    sqlServerWrap_->setVisible(profile_.driver == quesail::DatabaseKind::SQLServer);
    tableView_->setColumnHidden(kColLower, !caps_.usesChildTablePartitions);
    tableView_->setColumnHidden(kColComment, !caps_.supportsPartitionComments);
}

void TablePartitionEditor::loadSpec(const quesail::TablePartitionSpec& spec, bool tableExists, bool readOnly,
                                    const QVector<quesail::TablePartitionInfo>& legacyPartitions) {
    loading_ = true;
    spec_ = spec;
    if (!spec_.enabled && !legacyPartitions.isEmpty()) {
        spec_.enabled = true;
        spec_.strategy = quesail::partitionStrategyFromKey(legacyPartitions.first().partitioningType);
        if (spec_.strategy == quesail::PartitionStrategy::None)
            spec_.strategy = quesail::PartitionStrategy::Range;
        spec_.partitions.clear();
        for (int i = 0; i < int(legacyPartitions.size()); ++i) {
            const auto& part = legacyPartitions.at(i);
            quesail::TablePartitionItem item;
            item.originalName = part.name;
            item.name = part.name;
            item.tablespace = part.tablespace;
            item.estimatedRows = part.numRows;
            item.ordinalPosition = part.position;
            if (spec_.strategy == quesail::PartitionStrategy::List ||
                spec_.strategy == quesail::PartitionStrategy::ListColumns) {
                item.boundKind = quesail::PartitionBoundKind::ListValues;
                item.listValues = part.highValue;
            } else if (spec_.strategy == quesail::PartitionStrategy::Hash ||
                       spec_.strategy == quesail::PartitionStrategy::LinearHash ||
                       spec_.strategy == quesail::PartitionStrategy::Key ||
                       spec_.strategy == quesail::PartitionStrategy::LinearKey) {
                item.boundKind = quesail::PartitionBoundKind::AutoHash;
            } else {
                item.boundKind = quesail::PartitionBoundKind::LessThan;
                item.upperBound = part.highValue;
            }
            spec_.partitions.append(item);
        }
    }
    tableExists_ = tableExists;
    readOnly_ = readOnly;
    enabledCheck_->setChecked(spec_.enabled);

    for (int i = 0; i < strategySelect_->count(); ++i) {
        if (strategySelect_->itemData(i).toInt() == int(spec_.strategy)) {
            strategySelect_->setCurrentIndex(i);
            break;
        }
    }
    const QString keyTxt = spec_.keyExpression.isEmpty() ? spec_.keyColumns.join(QStringLiteral(", ")) : spec_.keyExpression;
    keyExprInput_->setText(keyTxt);
    if (spec_.hashPartitionCount > 0)
        hashCountInput_->setValue(spec_.hashPartitionCount);
    intervalInput_->setText(spec_.intervalExpression);
    ssFunctionInput_->setText(spec_.sqlServerFunctionName);
    ssSchemeInput_->setText(spec_.sqlServerSchemeName);
    ssRangeSideSelect_->setCurrentIndex(spec_.sqlServerRangeSide == quesail::SqlServerRangeSide::Left ? 1 : 0);
    ssBoundaryTypeInput_->setText(spec_.sqlServerBoundaryType);
    ssFilegroupsInput_->setText(spec_.sqlServerFilegroups.join(QStringLiteral(", ")));
    if (spec_.subpartitionStrategy != quesail::PartitionStrategy::None) {
        subToggleBtn_->setChecked(true);
        subWrap_->setVisible(caps_.supportsSubpartitions);
        for (int i = 0; i < subStrategySelect_->count(); ++i) {
            if (subStrategySelect_->itemData(i).toInt() == int(spec_.subpartitionStrategy)) {
                subStrategySelect_->setCurrentIndex(i);
                break;
            }
        }
        subKeyInput_->setText(spec_.subpartitionExpression.isEmpty()
                                  ? spec_.subpartitionColumns.join(QStringLiteral(", "))
                                  : spec_.subpartitionExpression);
        subCountInput_->setValue(spec_.subpartitionCount);
    } else {
        subToggleBtn_->setChecked(false);
        subWrap_->setVisible(false);
    }
    populateTableFromSpec();
    loading_ = false;
    updateControlStates();
    revalidate();
}

void TablePartitionEditor::setTableContext(const quesail::CatalogNode& tableNode,
                                           const QVector<quesail::TableColumn>& columns,
                                           const QVector<quesail::TableObject>& objects) {
    tableNode_ = tableNode;
    columns_ = columns;
    objects_ = objects;
    revalidate();
}

void TablePartitionEditor::populateTableFromSpec() {
    loading_ = true;
    tableModel_->removeRows(0, tableModel_->rowCount());
    for (int i = 0; i < int(spec_.partitions.size()); ++i) {
        const auto& p = spec_.partitions.at(i);
        auto* nameItem = new QStandardItem(p.name);
        nameItem->setData(p.originalName, kRoleOrigName);
        nameItem->setData(p.schema, kRoleSchema);
        nameItem->setData(int(p.boundKind), kRoleBoundKind);
        nameItem->setData(p.modulus, kRoleModulus);
        nameItem->setData(p.remainder, kRoleRemainder);
        nameItem->setData(p.estimatedRows, kRoleEstRows);
        nameItem->setData(p.rawBoundExpr, kRoleRawBound);

        auto* lowerItem = new QStandardItem(p.lowerBound);
        QString upperDisp;
        if (p.boundKind == quesail::PartitionBoundKind::Default)
            upperDisp = QStringLiteral("DEFAULT");
        else if (p.boundKind == quesail::PartitionBoundKind::ListValues)
            upperDisp = p.listValues;
        else if (p.boundKind == quesail::PartitionBoundKind::HashModulus)
            upperDisp = QStringLiteral("MOD(%1)=%2").arg(p.modulus).arg(p.remainder);
        else
            upperDisp = p.upperBound;
        auto* upperItem = new QStandardItem(upperDisp);
        auto* tsItem = new QStandardItem(p.tablespace);
        auto* commentItem = new QStandardItem(p.comment);
        QString status = p.originalName.isEmpty()
            ? quesail::trText(QStringLiteral("新增"))
            : (p.estimatedRows >= 0 ? quesail::trText(QStringLiteral("%1 行")).arg(p.estimatedRows) : quesail::trText(QStringLiteral("已存在")));
        auto* statusItem = new QStandardItem(status);
        statusItem->setEditable(false);
        tableModel_->appendRow(QList<QStandardItem*>{nameItem, lowerItem, upperItem, tsItem, commentItem, statusItem});
    }
    quesail::ui::autoFitGridColumns(tableView_, 280);
    loading_ = false;
}

void TablePartitionEditor::syncTableToItems() {
    spec_.partitions.clear();
    const auto defKind = defaultBoundKindForCurrentStrategy();
    for (int r = 0; r < tableModel_->rowCount(); ++r) {
        auto* nIt = tableModel_->item(r, kColName);
        if (!nIt)
            continue;
        quesail::TablePartitionItem item;
        item.name = nIt->text().trimmed();
        item.originalName = nIt->data(kRoleOrigName).toString();
        item.schema = nIt->data(kRoleSchema).toString();
        item.modulus = nIt->data(kRoleModulus).toInt();
        item.remainder = nIt->data(kRoleRemainder).toInt();
        item.estimatedRows = nIt->data(kRoleEstRows).toLongLong();
        item.comment = tableModel_->item(r, kColComment) ? tableModel_->item(r, kColComment)->text().trimmed() : QString{};
        item.ordinalPosition = r + 1;

        const QString lower = tableModel_->item(r, kColLower) ? tableModel_->item(r, kColLower)->text().trimmed() : QString{};
        const QString upper = tableModel_->item(r, kColUpper) ? tableModel_->item(r, kColUpper)->text().trimmed() : QString{};
        item.tablespace = tableModel_->item(r, kColTablespace) ? tableModel_->item(r, kColTablespace)->text().trimmed() : QString{};

        const auto storedKind = static_cast<quesail::PartitionBoundKind>(nIt->data(kRoleBoundKind).toInt());
        if (upper.compare(QStringLiteral("DEFAULT"), Qt::CaseInsensitive) == 0) {
            item.boundKind = quesail::PartitionBoundKind::Default;
        } else if (storedKind == quesail::PartitionBoundKind::ListValues || defKind == quesail::PartitionBoundKind::ListValues) {
            item.boundKind = quesail::PartitionBoundKind::ListValues;
            item.listValues = upper;
        } else if (storedKind == quesail::PartitionBoundKind::HashModulus) {
            item.boundKind = quesail::PartitionBoundKind::HashModulus;
        } else if (storedKind == quesail::PartitionBoundKind::RangeFromTo || caps_.usesChildTablePartitions) {
            item.boundKind = quesail::PartitionBoundKind::RangeFromTo;
            item.lowerBound = lower;
            item.upperBound = upper;
        } else if (defKind == quesail::PartitionBoundKind::AutoHash && upper.isEmpty()) {
            item.boundKind = quesail::PartitionBoundKind::AutoHash;
        } else {
            item.boundKind = quesail::PartitionBoundKind::LessThan;
            item.upperBound = upper;
        }
        spec_.partitions.append(item);
    }
}

quesail::TablePartitionSpec TablePartitionEditor::spec() const {
    return spec_;
}

int TablePartitionEditor::partitionCount() const {
    return spec_.enabled ? int(spec_.partitions.size()) : 0;
}

void TablePartitionEditor::revalidate() {
    missingPkCols_.clear();
    if (!spec_.enabled) {
        validationBar_->setVisible(false);
        fixPkBtn_->setVisible(false);
        return;
    }
    quesail::TableDefinition draft;
    draft.node = tableNode_;
    draft.columns = columns_;
    draft.objects = objects_;
    draft.partitionSpec = spec_;

    const auto issues = quesail::validateTablePartitionDesign(profile_.driver, draft);
    const auto& c = quesail::activeThemeSpec().colors;
    validationBar_->setVisible(true);
    if (issues.isEmpty()) {
        validationLabel_->setText(quesail::trText(QStringLiteral("分区定义校验通过")));
        validationLabel_->setStyleSheet(QStringLiteral("color: %1;").arg(c.success));
        validationBar_->setStyleSheet(QStringLiteral("background-color: %1; border-radius: 3px;").arg(c.bgSubtle));
        fixPkBtn_->setVisible(false);
        return;
    }
    QStringList msgs;
    bool hasError = false;
    for (const auto& is : issues) {
        msgs.append(is.message);
        if (is.severity == quesail::PartitionValidationSeverity::Error)
            hasError = true;
        if (!is.missingPartitionKeyColumns.isEmpty()) {
            for (const QString& col : is.missingPartitionKeyColumns) {
                if (!missingPkCols_.contains(col))
                    missingPkCols_.append(col);
            }
        }
    }
    validationLabel_->setText(msgs.join(QStringLiteral("\n")));
    validationLabel_->setStyleSheet(QStringLiteral("color: %1;").arg(hasError ? c.danger : c.warning));
    validationBar_->setStyleSheet(QStringLiteral("background-color: %1; border: 1px solid %2; border-radius: 3px;")
                                      .arg(c.bgSubtle, hasError ? c.danger : c.warning));
    fixPkBtn_->setVisible(!missingPkCols_.isEmpty());
}

void TablePartitionEditor::showColumnPicker() {
    if (columns_.isEmpty())
        return;
    QMenu menu(this);
    const QStringList currentCols = quesail::extractPartitionKeyColumns(profile_.driver, spec_);
    QSet<QString> selected;
    for (const QString& s : currentCols)
        selected.insert(s.toCaseFolded());
    for (const auto& col : columns_) {
        if (col.name.trimmed().isEmpty())
            continue;
        auto* act = menu.addAction(col.name);
        act->setCheckable(true);
        act->setChecked(selected.contains(col.name.toCaseFolded()));
    }
    if (!menu.exec(pickColsBtn_->mapToGlobal(QPoint(0, pickColsBtn_->height()))))
        return;
    QStringList chosen;
    for (auto* act : menu.actions()) {
        if (act->isChecked())
            chosen.append(act->text());
    }
    spec_.keyColumns = chosen;
    spec_.keyExpression.clear();
    {
        const QSignalBlocker blocker(keyExprInput_);
        keyExprInput_->setText(chosen.join(QStringLiteral(", ")));
    }
    revalidate();
    emit specChanged();
}

void TablePartitionEditor::addDefaultRow() {
    auto isCatchAll = [](const quesail::TablePartitionItem& it) {
        return it.boundKind == quesail::PartitionBoundKind::Default ||
               it.upperBound.trimmed().compare(QLatin1String("MAXVALUE"), Qt::CaseInsensitive) == 0;
    };
    QSet<QString> usedNames;
    for (const auto& existing : spec_.partitions)
        usedNames.insert(existing.name.trimmed().toCaseFolded());
    int seq = int(spec_.partitions.size()) + 1;
    QString nextName;
    do {
        nextName = QStringLiteral("p%1").arg(seq++);
    } while (usedNames.contains(nextName.toCaseFolded()));

    // Detect single plain column type to choose sensible integer vs date default bounds.
    bool preferInteger = (spec_.strategy == quesail::PartitionStrategy::Range &&
                          (quesail::isMySqlFamily(profile_.driver) ||
                           profile_.driver == quesail::DatabaseKind::MariaDB ||
                           profile_.driver == quesail::DatabaseKind::TiDB ||
                           profile_.driver == quesail::DatabaseKind::OceanBase)) ||
                         (spec_.strategy == quesail::PartitionStrategy::List &&
                          quesail::isMySqlFamily(profile_.driver));
    const QStringList keyCols = quesail::extractPartitionKeyColumns(profile_.driver, spec_);
    if (int(keyCols.size()) == 1) {
        const QString kc = keyCols.at(0);
        for (const auto& col : columns_) {
            if (col.name.compare(kc, Qt::CaseInsensitive) == 0) {
                const QString tu = col.type.trimmed().toUpper();
                if (tu.contains(QLatin1String("INT")) || tu.contains(QLatin1String("SERIAL")) ||
                    tu.contains(QLatin1String("NUMBER")) || tu.contains(QLatin1String("NUMERIC")) ||
                    tu.contains(QLatin1String("DECIMAL"))) {
                    preferInteger = true;
                } else if (tu.contains(QLatin1String("DATE")) || tu.contains(QLatin1String("TIME"))) {
                    preferInteger = false;
                }
                break;
            }
        }
    }

    quesail::TablePartitionItem item;
    item.name = nextName;
    item.boundKind = defaultBoundKindForCurrentStrategy();

    int insertPos = int(spec_.partitions.size());
    if (item.boundKind == quesail::PartitionBoundKind::RangeFromTo ||
        item.boundKind == quesail::PartitionBoundKind::LessThan) {
        while (insertPos > 0 && isCatchAll(spec_.partitions.at(insertPos - 1)))
            --insertPos;
        int prevIdx = insertPos - 1;
        bool filled = false;
        static const QRegularExpression kIsoDateRe(QStringLiteral(R"((\d{4}-\d{2}-\d{2}))"));
        if (prevIdx >= 0) {
            const QString prevUpper = spec_.partitions.at(prevIdx).upperBound.trimmed();
            bool okNum = false;
            const qlonglong prevNum = prevUpper.toLongLong(&okNum);
            if (okNum) {
                qlonglong step = 100;
                if (prevIdx >= 1) {
                    bool okPrev2 = false;
                    const qlonglong prev2 = spec_.partitions.at(prevIdx - 1).upperBound.trimmed().toLongLong(&okPrev2);
                    if (okPrev2 && prevNum > prev2)
                        step = prevNum - prev2;
                }
                if (item.boundKind == quesail::PartitionBoundKind::RangeFromTo)
                    item.lowerBound = QString::number(prevNum);
                item.upperBound = QString::number(prevNum + step);
                filled = true;
            } else {
                const auto mDate = kIsoDateRe.match(prevUpper);
                if (mDate.hasMatch()) {
                    const QDate d = QDate::fromString(mDate.captured(1), Qt::ISODate);
                    if (d.isValid()) {
                        const QDate nextD = d.addMonths(1);
                        if (item.boundKind == quesail::PartitionBoundKind::RangeFromTo)
                            item.lowerBound = QStringLiteral("'%1'").arg(d.toString(Qt::ISODate));
                        item.upperBound = QStringLiteral("'%1'").arg(nextD.toString(Qt::ISODate));
                        filled = true;
                    }
                }
            }
        }
        if (!filled) {
            if (preferInteger) {
                if (item.boundKind == quesail::PartitionBoundKind::RangeFromTo)
                    item.lowerBound = QStringLiteral("0");
                item.upperBound = QStringLiteral("100");
            } else {
                const QDate base = QDate::currentDate();
                const QDate monthStart(base.year(), base.month(), 1);
                const QDate nextMonth = monthStart.addMonths(1);
                if (item.boundKind == quesail::PartitionBoundKind::RangeFromTo)
                    item.lowerBound = QStringLiteral("'%1'").arg(monthStart.toString(Qt::ISODate));
                item.upperBound = QStringLiteral("'%1'").arg(nextMonth.toString(Qt::ISODate));
            }
        }
        spec_.partitions.insert(insertPos, item);
        populateTableFromSpec();
        tableView_->selectRow(insertPos);
        revalidate();
        emit specChanged();
        return;
    }

    if (item.boundKind == quesail::PartitionBoundKind::ListValues) {
        int valSeq = int(spec_.partitions.size()) + 1;
        QSet<QString> usedVals;
        for (const auto& existing : spec_.partitions) {
            for (const QString& v : existing.listValues.split(QLatin1Char(','), Qt::SkipEmptyParts))
                usedVals.insert(v.trimmed().toCaseFolded());
        }
        QString candidate;
        do {
            candidate = preferInteger
                ? QString::number(valSeq++)
                : QStringLiteral("'v%1'").arg(valSeq++);
        } while (usedVals.contains(candidate.toCaseFolded()));
        item.listValues = candidate;
    } else if (item.boundKind == quesail::PartitionBoundKind::HashModulus) {
        const int newCount = int(spec_.partitions.size()) + 1;
        item.modulus = newCount;
        item.remainder = newCount - 1;
    }
    spec_.partitions.append(item);
    populateTableFromSpec();
    tableView_->selectRow(int(spec_.partitions.size()) - 1);
    revalidate();
    emit specChanged();
}

void TablePartitionEditor::addCatchAllRow() {
    quesail::TablePartitionItem item;
    if (caps_.usesChildTablePartitions) {
        item.name = QStringLiteral("p_default");
        item.boundKind = quesail::PartitionBoundKind::Default;
    } else {
        item.name = QStringLiteral("p_max");
        item.boundKind = quesail::PartitionBoundKind::LessThan;
        item.upperBound = QStringLiteral("MAXVALUE");
    }
    spec_.partitions.append(item);
    populateTableFromSpec();
    revalidate();
    emit specChanged();
}

void TablePartitionEditor::moveSelectedRow(int delta) {
    const auto idx = tableView_->currentIndex();
    if (!idx.isValid())
        return;
    const int row = idx.row();
    const int dest = row + delta;
    if (dest < 0 || dest >= int(spec_.partitions.size()))
        return;
    spec_.partitions.swapItemsAt(row, dest);
    populateTableFromSpec();
    tableView_->selectRow(dest);
    revalidate();
    emit specChanged();
}

void TablePartitionEditor::removeSelectedRow() {
    const auto idx = tableView_->currentIndex();
    if (!idx.isValid() || idx.row() >= int(spec_.partitions.size()))
        return;
    spec_.partitions.removeAt(idx.row());
    populateTableFromSpec();
    revalidate();
    emit specChanged();
}

void TablePartitionEditor::showBatchTimeDialog() {
    Dialog dlg(this);
    dlg.setWindowTitle(quesail::trText(QStringLiteral("按时间批量生成分区")));
    dlg.resize(420, 260);
    auto* form = new QFormLayout(&dlg);
    auto* prefix = new TextInput(&dlg);
    prefix->setText(QStringLiteral("p_"));
    auto* gran = new Select(&dlg);
    gran->addItem(quesail::trText(QStringLiteral("按日")), int(quesail::TimePartitionGranularity::Daily));
    gran->addItem(quesail::trText(QStringLiteral("按月")), int(quesail::TimePartitionGranularity::Monthly));
    gran->addItem(quesail::trText(QStringLiteral("按年")), int(quesail::TimePartitionGranularity::Yearly));
    gran->setCurrentIndex(1);
    auto* fmt = new Select(&dlg);
    fmt->addItem(QStringLiteral("YYYY-MM-DD"), QStringLiteral("YYYY-MM-DD"));
    fmt->addItem(QStringLiteral("DATE"), QStringLiteral("DATE"));
    fmt->addItem(QStringLiteral("INT YYYYMMDD"), QStringLiteral("INT_YYYYMMDD"));
    auto* start = new QDateEdit(QDate::currentDate(), &dlg);
    start->setCalendarPopup(true);
    start->setDisplayFormat(QStringLiteral("yyyy-MM-dd"));
    auto* count = new NumberInput(&dlg);
    count->setRange(1, 120);
    count->setValue(12);
    auto* catchAll = new CheckBox(
        caps_.usesChildTablePartitions ? quesail::trText(QStringLiteral("附带 DEFAULT 默认分区"))
                                       : quesail::trText(QStringLiteral("附带 MAXVALUE 兜底分区")),
        &dlg);

    form->addRow(quesail::trText(QStringLiteral("分名前缀")), prefix);
    form->addRow(quesail::trText(QStringLiteral("时间粒度")), gran);
    form->addRow(quesail::trText(QStringLiteral("字面量格式")), fmt);
    form->addRow(quesail::trText(QStringLiteral("起始日期")), start);
    form->addRow(quesail::trText(QStringLiteral("生成数量")), count);
    form->addRow(QString{}, catchAll);

    auto* btns = new QHBoxLayout;
    auto* cancel = new PushButton(quesail::trText(QStringLiteral("取消")), &dlg);
    auto* ok = new PushButton(quesail::trText(QStringLiteral("生成")), &dlg);
    ok->setDefault(true);
    btns->addStretch(1);
    btns->addWidget(cancel);
    btns->addWidget(ok);
    form->addRow(btns);
    connect(cancel, &QPushButton::clicked, &dlg, &QDialog::reject);
    connect(ok, &QPushButton::clicked, &dlg, &QDialog::accept);
    if (dlg.exec() != QDialog::Accepted)
        return;

    quesail::TimePartitionBatchSpec batch;
    batch.prefix = prefix->text();
    batch.granularity = static_cast<quesail::TimePartitionGranularity>(gran->currentData().toInt());
    batch.dateFormat = fmt->currentData().toString();
    batch.startDate = start->date();
    batch.count = count->value();
    batch.includeCatchAll = catchAll->isChecked();
    applyBatchTimeForTest(batch);
}

void TablePartitionEditor::setEnabledForTest(bool enabled) {
    enabledCheck_->setChecked(enabled);
}

void TablePartitionEditor::setStrategyForTest(quesail::PartitionStrategy strategy) {
    for (int i = 0; i < strategySelect_->count(); ++i) {
        if (strategySelect_->itemData(i).toInt() == int(strategy)) {
            strategySelect_->setCurrentIndex(i);
            break;
        }
    }
}

void TablePartitionEditor::setKeyExpressionForTest(const QString& expr) {
    keyExprInput_->setText(expr);
}

void TablePartitionEditor::addPartitionRowForTest(const quesail::TablePartitionItem& item) {
    spec_.partitions.append(item);
    populateTableFromSpec();
    revalidate();
    emit specChanged();
}

void TablePartitionEditor::applyBatchTimeForTest(const quesail::TimePartitionBatchSpec& batch) {
    const auto items = quesail::generateTimePartitionItems(profile_.driver, batch);
    spec_.partitions.append(items);
    populateTableFromSpec();
    revalidate();
    emit specChanged();
}

QString TablePartitionEditor::validationSummaryText() const {
    return validationLabel_ ? validationLabel_->text() : QString{};
}

bool TablePartitionEditor::hasFixPrimaryKeyButton() const {
    return fixPkBtn_ && !fixPkBtn_->isHidden();
}

void TablePartitionEditor::triggerFixPrimaryKeyForTest() {
    if (fixPkBtn_)
        emit fixPkBtn_->clicked();
}

} // namespace quesail::ui
