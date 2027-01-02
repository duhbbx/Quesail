// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "database_copy_dialog.hpp"

#include "catalog_node_context.hpp"
#include "catalog_surface_spec.hpp"
#include "message_dialog.hpp"
#include "quesail/credentials.hpp"
#include "quesail/i18n.hpp"
#include "scope_catalog_service.hpp"

#include <QButtonGroup>
#include <QEvent>
#include <QFormLayout>
#include <QFrame>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QMetaObject>
#include <QSet>
#include <QTableWidget>
#include <QThreadPool>
#include <QToolButton>
#include <QVBoxLayout>
#include <algorithm>
#include <memory>

namespace quesail::ui {
namespace {

bool isEligibleTargetProfile(const ConnectionProfile &p) {
    return p.driver != DatabaseKind::Unknown &&
           !isNonDatabaseConnection(p.driver) &&
           !isCommandDatabase(p.driver);
}

QString defaultCopyName(const QString &srcScope, DatabaseKind kind) {
    if (srcScope.isEmpty())
        return QStringLiteral("copy_db");
    if (kind == DatabaseKind::SQLite && srcScope.contains(QLatin1Char('.'))) {
        const int dot = srcScope.lastIndexOf(QLatin1Char('.'));
        return srcScope.left(dot) + QStringLiteral("_copy") + srcScope.mid(dot);
    }
    return srcScope + QStringLiteral("_copy");
}

} // namespace

DatabaseCopyDialog::DatabaseCopyDialog(const QVector<ConnectionProfile> &profiles,
                                       const QString &sourceProfileId,
                                       const CatalogNode &sourceNode,
                                       QWidget *parent)
    : QDialog(parent),
      profiles_(profiles),
      sourceProfileId_(sourceProfileId),
      sourceNode_(sourceNode),
      isSchemaScope_(sourceNode.kind == QLatin1String("schema")),
      isCqlKeyspace_(isSchemaScope_ && [&] {
          for (const auto &p : profiles) {
              if (p.id == sourceProfileId) return isCqlFamily(p.driver);
          }
          return false;
      }()),
      sourceScopeName_(isSchemaScope_
          ? (sourceNode.schema.trimmed().isEmpty() ? sourceNode.database.trimmed() : sourceNode.schema.trimmed())
          : (sourceNode.database.trimmed().isEmpty() ? sourceNode.schema.trimmed() : sourceNode.database.trimmed())) {
    setObjectName(QStringLiteral("databaseCopyDialog"));
    setWindowTitle(isCqlKeyspace_ ? trText("拷贝键空间") : (isSchemaScope_ ? trText("拷贝 Schema") : trText("拷贝数据库")));
    resize(620, 560);

    existDebounce_.setSingleShot(true);
    existDebounce_.setInterval(250);
    connect(&existDebounce_, &QTimer::timeout, this, &DatabaseCopyDialog::runTargetExistenceCheck);

    buildUi();
    populateTargetConnections();
    syncTargetDatabaseControl(true);
    updatePlanBanner();
    applyThemeColors();
    bindThemeRefresh(this, [this] { applyThemeColors(); });
}

DatabaseCopyDialog::~DatabaseCopyDialog() {
    if (existCancel_)
        existCancel_->store(true);
    if (tablesCancel_)
        tablesCancel_->store(true);
}

const ConnectionProfile *DatabaseCopyDialog::findProfile(const QString &id) const {
    for (const auto &p : profiles_) {
        if (p.id == id)
            return &p;
    }
    return nullptr;
}

DatabaseCloneMode DatabaseCopyDialog::selectedMode() const {
    if (!modeGroup_)
        return DatabaseCloneMode::SchemaAndData;
    const int id = modeGroup_->checkedId();
    if (id == int(DatabaseCloneMode::SchemaOnly))
        return DatabaseCloneMode::SchemaOnly;
    if (id == int(DatabaseCloneMode::DataOnly))
        return DatabaseCloneMode::DataOnly;
    return DatabaseCloneMode::SchemaAndData;
}

QString DatabaseCopyDialog::selectedTargetProfileId() const {
    return targetConnSelect_ ? targetConnSelect_->currentData().toString() : QString{};
}

QString DatabaseCopyDialog::selectedTargetName() const {
    return targetNameInput_ ? targetNameInput_->text().trimmed() : QString{};
}

void DatabaseCopyDialog::setTableEntries(const QStringList &tables) {
    populateTableMapping(tables);
    updatePlanBanner();
}

void DatabaseCopyDialog::buildUi() {
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(18, 16, 18, 16);
    root->setSpacing(12);

    auto *form = new QFormLayout;
    form->setObjectName(QStringLiteral("copyMainForm"));
    form->setFormAlignment(Qt::AlignLeft | Qt::AlignTop);
    form->setLabelAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    form->setHorizontalSpacing(14);
    form->setVerticalSpacing(10);

    const auto *srcProfile = findProfile(sourceProfileId_);
    const QString srcName = srcProfile ? srcProfile->name : sourceProfileId_;
    auto *srcRowWidget = new QWidget(this);
    auto *srcRowLayout = new QHBoxLayout(srcRowWidget);
    srcRowLayout->setContentsMargins(0, 0, 0, 0);
    srcRowLayout->setSpacing(6);
    auto *srcIcon = new QLabel(srcRowWidget);
    if (srcProfile)
        srcIcon->setPixmap(connectionListIcon(srcProfile->driver).pixmap(16, 16));
    const QString srcDisplay = (isSchemaScope_ && !sourceNode_.database.trimmed().isEmpty())
                                   ? QStringLiteral("%1 · %2.%3").arg(srcName, sourceNode_.database.trimmed(), sourceScopeName_)
                                   : QStringLiteral("%1 · %2").arg(srcName, sourceScopeName_);
    sourceLabel_ = new QLabel(srcDisplay, srcRowWidget);
    sourceLabel_->setProperty("i18nSkip", true);
    applyRelativeFont(sourceLabel_, 0, true);
    srcRowLayout->addWidget(srcIcon);
    srcRowLayout->addWidget(sourceLabel_, 1);
    form->addRow(isCqlKeyspace_ ? trText("源键空间") : (isSchemaScope_ ? trText("源 Schema") : trText("源数据库")), srcRowWidget);

    targetConnSelect_ = new Select(this);
    targetConnSelect_->setObjectName(QStringLiteral("copyTargetConnection"));
    targetConnSelect_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    connect(targetConnSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this] {
        syncTargetDatabaseControl(true);
        updatePlanBanner();
        scheduleTargetExistenceCheck();
    });
    form->addRow(trText("目标连接"), targetConnSelect_);

    targetDbLabel_ = new QLabel(trText("目标数据库"), this);
    targetDbSelect_ = new Select(this);
    targetDbSelect_->setObjectName(QStringLiteral("copyTargetDatabaseSelect"));
    targetDbSelect_->setEditable(true);
    targetDbSelect_->enableTextFilter();
    targetDbSelect_->setSearchMode(Select::SearchMode::Always);
    targetDbSelect_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    connect(targetDbSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this] {
        updatePlanBanner();
        scheduleTargetExistenceCheck();
    });
    if (auto *dbEdit = targetDbSelect_->lineEdit()) {
        connect(dbEdit, &QLineEdit::textChanged, this, [this] {
            updatePlanBanner();
            scheduleTargetExistenceCheck();
        });
    }
    form->addRow(targetDbLabel_, targetDbSelect_);
    targetDbLabel_->hide();
    targetDbSelect_->hide();

    auto *nameWrap = new QWidget(this);
    nameWrap->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    auto *nameLayout = new QVBoxLayout(nameWrap);
    nameLayout->setContentsMargins(0, 0, 0, 0);
    nameLayout->setSpacing(4);
    targetNameInput_ = new TextInput(nameWrap);
    targetNameInput_->setObjectName(QStringLiteral("copyTargetDatabase"));
    targetNameInput_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    const DatabaseKind srcKind = srcProfile ? srcProfile->driver : DatabaseKind::Unknown;
    targetNameInput_->setText(defaultCopyName(sourceScopeName_, srcKind));
    connect(targetNameInput_, &QLineEdit::textChanged, this, [this] {
        updatePlanBanner();
        scheduleTargetExistenceCheck();
    });
    targetStatusLabel_ = new QLabel(nameWrap);
    targetStatusLabel_->setMinimumHeight(18);
    applyRelativeFont(targetStatusLabel_, -1, false);
    nameLayout->addWidget(targetNameInput_);
    nameLayout->addWidget(targetStatusLabel_);
    form->addRow(isCqlKeyspace_ ? trText("目标键空间") : (isSchemaScope_ ? trText("目标 Schema") : trText("目标数据库")), nameWrap);

    // Keep conflict policy row always visible so toggling modes never causes layout height jumps.
    conflictRow_ = new QWidget(this);
    conflictRow_->setObjectName(QStringLiteral("copyConflictRow"));
    conflictRow_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    auto *conflictLayout = new QHBoxLayout(conflictRow_);
    conflictLayout->setContentsMargins(0, 0, 0, 0);
    conflictLayout->setSpacing(8);
    conflictPolicySelect_ = new Select(conflictRow_);
    conflictPolicySelect_->setObjectName(QStringLiteral("copyConflictPolicy"));
    conflictPolicySelect_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    conflictPolicySelect_->addItem(trText("中止（防误覆盖）"), int(DatabaseCloneConflictPolicy::Abort));
    conflictPolicySelect_->addItem(trText("合并写入（跳过已有表）"), int(DatabaseCloneConflictPolicy::Merge));
    conflictPolicySelect_->addItem(trText("清空目标后重建"), int(DatabaseCloneConflictPolicy::DropAndRecreate));
    connect(conflictPolicySelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this] {
        updatePlanBanner();
    });
    conflictLayout->addWidget(conflictPolicySelect_, 1);
    form->addRow(trText("目标已存在时"), conflictRow_);

    // Mode segmented buttons (default: 结构与数据, persistent accent checked state)
    modeWrap_ = new QWidget(this);
    modeWrap_->setObjectName(QStringLiteral("copyModeGroup"));
    modeWrap_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    auto *modeLayout = new QHBoxLayout(modeWrap_);
    modeLayout->setContentsMargins(0, 0, 0, 0);
    modeLayout->setSpacing(6);
    modeGroup_ = new QButtonGroup(this);
    modeGroup_->setExclusive(true);

    modeSchemaDataBtn_ = new PushButton(trText("结构与数据"), modeWrap_);
    modeSchemaDataBtn_->setObjectName(QStringLiteral("copyModeSchemaAndData"));
    modeSchemaDataBtn_->setCheckable(true);
    modeSchemaDataBtn_->setChecked(true);
    modeSchemaDataBtn_->setMinimumHeight(30);
    modeSchemaOnlyBtn_ = new PushButton(trText("仅结构"), modeWrap_);
    modeSchemaOnlyBtn_->setObjectName(QStringLiteral("copyModeSchemaOnly"));
    modeSchemaOnlyBtn_->setCheckable(true);
    modeSchemaOnlyBtn_->setMinimumHeight(30);
    modeDataOnlyBtn_ = new PushButton(trText("仅数据"), modeWrap_);
    modeDataOnlyBtn_->setObjectName(QStringLiteral("copyModeDataOnly"));
    modeDataOnlyBtn_->setCheckable(true);
    modeDataOnlyBtn_->setMinimumHeight(30);

    modeGroup_->addButton(modeSchemaDataBtn_, int(DatabaseCloneMode::SchemaAndData));
    modeGroup_->addButton(modeSchemaOnlyBtn_, int(DatabaseCloneMode::SchemaOnly));
    modeGroup_->addButton(modeDataOnlyBtn_, int(DatabaseCloneMode::DataOnly));
    modeLayout->addWidget(modeSchemaDataBtn_, 1);
    modeLayout->addWidget(modeSchemaOnlyBtn_, 1);
    modeLayout->addWidget(modeDataOnlyBtn_, 1);
    connect(modeGroup_, QOverload<int>::of(&QButtonGroup::idClicked), this, [this] {
        updateConflictRowState();
        updatePlanBanner();
    });
    form->addRow(trText("拷贝模式"), modeWrap_);
    root->addLayout(form);

    // Strategy banner card
    strategyCard_ = new QFrame(this);
    strategyCard_->setObjectName(QStringLiteral("copyStrategyCard"));
    auto *scLayout = new QVBoxLayout(strategyCard_);
    scLayout->setContentsMargins(12, 10, 12, 10);
    scLayout->setSpacing(4);
    strategyTitleLabel_ = new QLabel(strategyCard_);
    applyRelativeFont(strategyTitleLabel_, 0, true);
    strategyDetailLabel_ = new QLabel(strategyCard_);
    strategyDetailLabel_->setWordWrap(true);
    applyRelativeFont(strategyDetailLabel_, -1, false);
    scLayout->addWidget(strategyTitleLabel_);
    scLayout->addWidget(strategyDetailLabel_);
    root->addWidget(strategyCard_);

    // Production warning banner
    prodWarningCard_ = new QFrame(this);
    auto *pwLayout = new QHBoxLayout(prodWarningCard_);
    pwLayout->setContentsMargins(12, 8, 12, 8);
    prodWarningLabel_ = new QLabel(trText("提示：目标连接标记为生产环境，执行前将再次确认。"), prodWarningCard_);
    prodWarningLabel_->setWordWrap(true);
    pwLayout->addWidget(prodWarningLabel_, 1);
    root->addWidget(prodWarningCard_);
    prodWarningCard_->hide();

    // Collapsible Scope section with side-by-side source -> target table rename mapping
    scopeToggleBtn_ = new QToolButton(this);
    scopeToggleBtn_->setObjectName(QStringLiteral("copyScopeToggle"));
    scopeToggleBtn_->setText(trText("对象范围与表名映射（默认全部对象）"));
    scopeToggleBtn_->setCheckable(true);
    scopeToggleBtn_->setChecked(false);
    scopeToggleBtn_->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    scopeToggleBtn_->setArrowType(Qt::RightArrow);
    scopeToggleBtn_->setAutoRaise(true);
    connect(scopeToggleBtn_, &QToolButton::toggled, this, &DatabaseCopyDialog::toggleScopeSection);
    root->addWidget(scopeToggleBtn_);

    scopePanel_ = new QWidget(this);
    auto *scopeLayout = new QVBoxLayout(scopePanel_);
    scopeLayout->setContentsMargins(12, 6, 4, 6);
    scopeLayout->setSpacing(6);
    auto *checksRow = new QHBoxLayout;
    chkTables_ = new CheckBox(trText("表"), scopePanel_);
    chkTables_->setChecked(true);
    chkViews_ = new CheckBox(isCqlKeyspace_ ? trText("物化视图") : trText("视图"), scopePanel_);
    chkViews_->setChecked(true);
    chkRoutines_ = new CheckBox(isCqlKeyspace_ ? trText("函数 / 聚合") : trText("函数/过程"), scopePanel_);
    chkRoutines_->setChecked(true);
    chkTriggers_ = new CheckBox(trText("触发器"), scopePanel_);
    chkTriggers_->setChecked(true);
    chkEvents_ = new CheckBox(trText("事件"), scopePanel_);
    chkEvents_->setChecked(true);
    chkSequences_ = new CheckBox(isCqlKeyspace_ ? trText("自定义类型") : trText("序列/类型"), scopePanel_);
    chkSequences_->setChecked(true);
    checksRow->addWidget(chkTables_);
    checksRow->addWidget(chkViews_);
    checksRow->addWidget(chkRoutines_);
    checksRow->addWidget(chkTriggers_);
    checksRow->addWidget(chkEvents_);
    checksRow->addWidget(chkSequences_);
    checksRow->addStretch();
    if (isCqlKeyspace_)
        chkEvents_->setVisible(false);
    scopeLayout->addLayout(checksRow);

    for (auto *cb : {chkTables_, chkViews_, chkRoutines_, chkTriggers_, chkEvents_, chkSequences_}) {
        connect(cb, &QCheckBox::toggled, this, [this] { updatePlanBanner(); });
    }

    auto *filterBar = new QHBoxLayout;
    tableSearchInput_ = new TextInput(scopePanel_);
    tableSearchInput_->setPlaceholderText(trText("筛选源表或目标表"));
    connect(tableSearchInput_, &QLineEdit::textChanged, this, &DatabaseCopyDialog::filterTableList);
    selectAllTablesBtn_ = new Button(trText("全选"), QString{}, scopePanel_);
    clearAllTablesBtn_ = new Button(trText("全不选"), QString{}, scopePanel_);
    resetTableNamesBtn_ = new Button(trText("重置表名"), QStringLiteral("copyResetTableNames"), scopePanel_);
    connect(selectAllTablesBtn_, &QAbstractButton::clicked, this, [this] {
        updatingTableItems_ = true;
        for (int i = 0; i < tableMappingWidget_->rowCount(); ++i) {
            if (tableMappingWidget_->isRowHidden(i))
                continue;
            if (auto *item = tableMappingWidget_->item(i, 0))
                item->setCheckState(Qt::Checked);
        }
        updatingTableItems_ = false;
        refreshTableMappingStyles();
        updatePlanBanner();
    });
    connect(clearAllTablesBtn_, &QAbstractButton::clicked, this, [this] {
        updatingTableItems_ = true;
        for (int i = 0; i < tableMappingWidget_->rowCount(); ++i) {
            if (tableMappingWidget_->isRowHidden(i))
                continue;
            if (auto *item = tableMappingWidget_->item(i, 0))
                item->setCheckState(Qt::Unchecked);
        }
        updatingTableItems_ = false;
        refreshTableMappingStyles();
        updatePlanBanner();
    });
    connect(resetTableNamesBtn_, &QAbstractButton::clicked, this, &DatabaseCopyDialog::resetTargetTableNames);
    filterBar->addWidget(tableSearchInput_, 1);
    filterBar->addWidget(selectAllTablesBtn_);
    filterBar->addWidget(clearAllTablesBtn_);
    filterBar->addWidget(resetTableNamesBtn_);
    scopeLayout->addLayout(filterBar);

    tableStatusLabel_ = new QLabel(scopePanel_);
    applyRelativeFont(tableStatusLabel_, -1, false);
    scopeLayout->addWidget(tableStatusLabel_);

    tableMappingWidget_ = new QTableWidget(0, 2, scopePanel_);
    tableMappingWidget_->setObjectName(QStringLiteral("copyTableMapping"));
    tableMappingWidget_->setHorizontalHeaderLabels(QStringList{trText("源表名"), trText("目标表名（双击编辑）")});
    tableMappingWidget_->verticalHeader()->hide();
    tableMappingWidget_->horizontalHeader()->setSectionResizeMode(QHeaderView::Interactive);
    tableMappingWidget_->horizontalHeader()->setStretchLastSection(true);
    tableMappingWidget_->setSelectionBehavior(QAbstractItemView::SelectItems);
    tableMappingWidget_->setEditTriggers(QAbstractItemView::DoubleClicked |
                                           QAbstractItemView::EditKeyPressed |
                                           QAbstractItemView::SelectedClicked);
    tableMappingWidget_->setMinimumHeight(140);
    tableMappingWidget_->setMaximumHeight(220);
    connect(tableMappingWidget_, &QTableWidget::itemChanged, this, [this] {
        if (updatingTableItems_)
            return;
        refreshTableMappingStyles();
        updatePlanBanner();
    });
    scopeLayout->addWidget(tableMappingWidget_);
    root->addWidget(scopePanel_);
    scopePanel_->hide();

    // Collapsible Advanced section
    advToggleBtn_ = new QToolButton(this);
    advToggleBtn_->setText(trText("高级选项"));
    advToggleBtn_->setCheckable(true);
    advToggleBtn_->setChecked(false);
    advToggleBtn_->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    advToggleBtn_->setArrowType(Qt::RightArrow);
    advToggleBtn_->setAutoRaise(true);
    connect(advToggleBtn_, &QToolButton::toggled, this, &DatabaseCopyDialog::toggleAdvancedSection);
    root->addWidget(advToggleBtn_);

    advPanel_ = new QWidget(this);
    auto *advLayout = new QVBoxLayout(advPanel_);
    advLayout->setContentsMargins(12, 6, 4, 6);
    advLayout->setSpacing(6);
    chkStripDefiner_ = new CheckBox(trText("去除 DEFINER（避免跨账号权限报错）"), advPanel_);
    chkStripDefiner_->setChecked(true);
    chkSyncSequences_ = new CheckBox(trText("同步自增与序列水位"), advPanel_);
    chkSyncSequences_->setChecked(true);
    chkContinueOnError_ = new CheckBox(trText("遇错继续执行并记录失败明细"), advPanel_);
    chkContinueOnError_->setChecked(false);
    chkTryPgTemplate_ = new CheckBox(trText("PostgreSQL 优先尝试 WITH TEMPLATE 物理克隆"), advPanel_);
    chkTryPgTemplate_->setObjectName(QStringLiteral("copyTryPgTemplate"));
    chkTryPgTemplate_->setChecked(true);
    connect(chkTryPgTemplate_, &QCheckBox::toggled, this, [this] { updatePlanBanner(); });

    auto *concRow = new QHBoxLayout;
    concurrencyLabel_ = new QLabel(trText("跨连接流式并发度"), advPanel_);
    concurrencySpin_ = new NumberInput(advPanel_);
    concurrencySpin_->setRange(1, 4);
    concurrencySpin_->setValue(2);
    concRow->addWidget(concurrencyLabel_);
    concRow->addWidget(concurrencySpin_);
    concRow->addStretch();

    advLayout->addWidget(chkStripDefiner_);
    advLayout->addWidget(chkSyncSequences_);
    advLayout->addWidget(chkContinueOnError_);
    advLayout->addWidget(chkTryPgTemplate_);
    advLayout->addLayout(concRow);
    root->addWidget(advPanel_);
    advPanel_->hide();

    root->addStretch(1);

    // Footer
    auto *footer = new QHBoxLayout;
    handoffButton_ = new Button(trText("转入跨库迁移"), QStringLiteral("copyHandoffMigration"), this);
    connect(handoffButton_, &QAbstractButton::clicked, this, &DatabaseCopyDialog::onHandoffClicked);

    cancelButton_ = new Button(trText("取消"), QString{}, this);
    connect(cancelButton_, &QAbstractButton::clicked, this, &QDialog::reject);

    primaryButton_ = new PushButton(trText("立即拷贝"), this);
    primaryButton_->setObjectName(QStringLiteral("copyPrimaryAction"));
    primaryButton_->setProperty("primary", true);
    primaryButton_->setDefault(true);
    connect(primaryButton_, &QPushButton::clicked, this, &DatabaseCopyDialog::onAcceptClicked);

    footer->addWidget(handoffButton_);
    footer->addStretch();
    footer->addWidget(cancelButton_);
    footer->addWidget(primaryButton_);
    root->addLayout(footer);
}

void DatabaseCopyDialog::populateTargetConnections() {
    QSignalBlocker blocker(targetConnSelect_);
    targetConnSelect_->clear();
    const auto *src = findProfile(sourceProfileId_);
    const DatabaseKind srcKind = src ? src->driver : DatabaseKind::Unknown;

    QVector<ConnectionProfile> sameEngine;
    QVector<ConnectionProfile> otherEngine;
    for (const auto &p : profiles_) {
        if (!isEligibleTargetProfile(p))
            continue;
        if (areSameCloneEngineFamily(srcKind, p.driver)) {
            if (p.id == sourceProfileId_)
                sameEngine.prepend(p);
            else
                sameEngine.push_back(p);
        } else {
            otherEngine.push_back(p);
        }
    }

    for (const auto &p : sameEngine) {
        QString label = p.name;
        if (p.id == sourceProfileId_)
            label += trText("（当前连接）");
        if (p.readOnly)
            label += trText("（只读）");
        targetConnSelect_->addItem(connectionListIcon(p.driver), label, p.id);
    }
    for (const auto &p : otherEngine) {
        QString label = p.name + trText("（异构 · 跨库迁移）");
        if (p.readOnly)
            label += trText("（只读）");
        targetConnSelect_->addItem(connectionListIcon(p.driver), label, p.id);
    }

    if (const int idx = targetConnSelect_->findData(sourceProfileId_); idx >= 0)
        targetConnSelect_->setCurrentIndex(idx);
}

bool DatabaseCopyDialog::targetUsesDatabaseSelector() const {
    if (!isSchemaScope_)
        return false;
    const auto *dst = findProfile(selectedTargetProfileId());
    if (!dst)
        return false;
    const auto spec = quesail::scopeNamespaceSpec(*dst);
    return spec.hasDatabase && spec.hasSchema;
}

QString DatabaseCopyDialog::selectedTargetDatabase() const {
    if (targetUsesDatabaseSelector() && targetDbSelect_) {
        const QString typed = targetDbSelect_->currentText().trimmed();
        if (!typed.isEmpty())
            return typed;
        if (const auto *dst = findProfile(selectedTargetProfileId())) {
            if (!dst->database.trimmed().isEmpty())
                return dst->database.trimmed();
        }
        return sourceNode_.database.trimmed();
    }
    return isSchemaScope_ ? sourceNode_.database.trimmed() : selectedTargetName();
}

void DatabaseCopyDialog::syncTargetDatabaseControl(bool resetToDefault) {
    if (!targetDbLabel_ || !targetDbSelect_)
        return;
    const bool show = targetUsesDatabaseSelector();
    targetDbLabel_->setVisible(show);
    targetDbSelect_->setVisible(show);
    if (!show) {
        QSignalBlocker blocker(targetDbSelect_);
        targetDbSelect_->clear();
        targetDbSelect_->setCurrentText({});
        return;
    }

    const auto *dst = findProfile(selectedTargetProfileId());
    const bool sameConn = dst && (dst->id == sourceProfileId_);
    QString defaultDb;
    if (resetToDefault) {
        defaultDb = sameConn
                        ? (!sourceNode_.database.trimmed().isEmpty() ? sourceNode_.database.trimmed()
                                                                     : (dst ? dst->database.trimmed() : QString{}))
                        : ((dst && !dst->database.trimmed().isEmpty()) ? dst->database.trimmed()
                                                                       : sourceNode_.database.trimmed());
    } else {
        defaultDb = selectedTargetDatabase();
    }

    {
        QSignalBlocker blocker(targetDbSelect_);
        if (resetToDefault)
            targetDbSelect_->clear();
        const QIcon dbIcon = quesail::ui::objectIcon(QStringLiteral("database"));
        if (!defaultDb.isEmpty() && findComboDataCaseInsensitive(targetDbSelect_, defaultDb) < 0)
            targetDbSelect_->addItem(dbIcon, defaultDb, defaultDb);
        if (dst && !dst->database.trimmed().isEmpty() &&
            findComboDataCaseInsensitive(targetDbSelect_, dst->database.trimmed()) < 0) {
            targetDbSelect_->addItem(dbIcon, dst->database.trimmed(), dst->database.trimmed());
        }
        if (!defaultDb.isEmpty()) {
            const int idx = findComboDataCaseInsensitive(targetDbSelect_, defaultDb);
            if (idx >= 0)
                targetDbSelect_->setCurrentIndex(idx);
            else
                targetDbSelect_->setCurrentText(defaultDb);
        }
    }
    fetchTargetDatabasesAsync();
}

void DatabaseCopyDialog::fetchTargetDatabasesAsync() {
    if (!existCheckEnabled_ || !targetUsesDatabaseSelector())
        return;
    const auto *dst = findProfile(selectedTargetProfileId());
    if (!dst)
        return;
    ConnectionProfile probe = *dst;
    if (!quesail::tryPrepareSilentCredentials(probe))
        return;
    const quint64 gen = ++targetDbFetchGen_;
    const QString profileId = probe.id;
    QPointer<DatabaseCopyDialog> guard(this);
    ScopeCatalogService::instance().fetchDatabases(
        probe, true, this,
        [guard, gen, profileId](const ScopeListResult &res) {
            if (!guard || gen != guard->targetDbFetchGen_ ||
                guard->selectedTargetProfileId() != profileId || !guard->targetDbSelect_) {
                return;
            }
            if (!res.error.isEmpty() || res.items.isEmpty())
                return;
            const QString keepText = guard->targetDbSelect_->currentText().trimmed();
            const QSignalBlocker blocker(guard->targetDbSelect_);
            guard->targetDbSelect_->clear();
            const QIcon dbIcon = quesail::ui::objectIcon(QStringLiteral("database"));
            for (int i = 0; i < int(res.items.size()); ++i)
                guard->targetDbSelect_->addItem(dbIcon, res.items.at(i), res.items.at(i));
            if (!keepText.isEmpty()) {
                const int idx = findComboDataCaseInsensitive(guard->targetDbSelect_, keepText);
                if (idx >= 0)
                    guard->targetDbSelect_->setCurrentIndex(idx);
                else
                    guard->targetDbSelect_->setCurrentText(keepText);
            }
        });
}

void DatabaseCopyDialog::applyThemeColors() {
    const auto spec = quesail::activeThemeSpec();
    const auto &c = spec.colors;
    styleCardPanel(strategyCard_, currentThemeMode());
    styleCardPanel(prodWarningCard_, currentThemeMode());
    if (modeWrap_) {
        modeWrap_->setStyleSheet(
            QStringLiteral(
                "QPushButton { background:%1; color:%2; border:1px solid %3; border-radius:3px; padding:4px 12px; min-height:22px; }"
                "QPushButton:hover { background:%4; }"
                "QPushButton:checked { background:%5; color:%6; border:1px solid %7; font-weight:600; }"
                "QPushButton:focus { border-color:%8; }")
                .arg(c.bgSurface, c.textPrimary, c.border, c.bgHover,
                     c.accentSoft, c.accentText, c.accentBorder, c.borderFocus));
    }
    if (strategyTitleLabel_) {
        QPalette pal = strategyTitleLabel_->palette();
        pal.setColor(QPalette::WindowText, QColor(c.accent));
        strategyTitleLabel_->setPalette(pal);
    }
    if (strategyDetailLabel_) {
        QPalette pal = strategyDetailLabel_->palette();
        pal.setColor(QPalette::WindowText, QColor(c.textSecondary));
        strategyDetailLabel_->setPalette(pal);
    }
    if (prodWarningLabel_) {
        QPalette pal = prodWarningLabel_->palette();
        pal.setColor(QPalette::WindowText, QColor(c.danger));
        prodWarningLabel_->setPalette(pal);
    }
    if (targetStatusLabel_) {
        QPalette pal = targetStatusLabel_->palette();
        if (!targetExistsKnown_)
            pal.setColor(QPalette::WindowText, QColor(c.textMuted));
        else if (targetExists_)
            pal.setColor(QPalette::WindowText, QColor(c.warning));
        else
            pal.setColor(QPalette::WindowText, QColor(c.success));
        targetStatusLabel_->setPalette(pal);
    }
    refreshTableMappingStyles();
}

DatabaseCloneRequest DatabaseCopyDialog::buildCurrentRequest() const {
    DatabaseCloneRequest req;
    if (const auto *src = findProfile(sourceProfileId_))
        req.source = *src;
    if (const auto *dst = findProfile(selectedTargetProfileId()))
        req.target = *dst;
    req.sourceDatabase = sourceNode_.database;
    req.sourceSchema = sourceNode_.schema;
    req.isSchemaScope = isSchemaScope_;
    const QString dstName = selectedTargetName();
    if (isSchemaScope_) {
        req.targetDatabase = selectedTargetDatabase();
        req.targetSchema = dstName;
    } else {
        req.targetDatabase = dstName;
    }
    req.mode = selectedMode();
    req.conflictPolicy = conflictPolicySelect_
        ? static_cast<DatabaseCloneConflictPolicy>(conflictPolicySelect_->currentData().toInt())
        : DatabaseCloneConflictPolicy::Abort;

    req.scope.includeTables = chkTables_ ? chkTables_->isChecked() : true;
    req.scope.includeViews = chkViews_ ? chkViews_->isChecked() : true;
    req.scope.includeRoutines = chkRoutines_ ? chkRoutines_->isChecked() : true;
    req.scope.includeTriggers = chkTriggers_ ? chkTriggers_->isChecked() : true;
    req.scope.includeEvents = chkEvents_ ? chkEvents_->isChecked() : true;
    req.scope.includeSequences = chkSequences_ ? chkSequences_->isChecked() : true;
    req.scope.includeTypes = req.scope.includeSequences;

    if (tablesLoaded_ && tableMappingWidget_ && tableMappingWidget_->rowCount() > 0) {
        QStringList selected;
        for (int i = 0; i < tableMappingWidget_->rowCount(); ++i) {
            const auto *srcItem = tableMappingWidget_->item(i, 0);
            const auto *dstItem = tableMappingWidget_->item(i, 1);
            if (!srcItem || srcItem->checkState() != Qt::Checked)
                continue;
            const QString srcName = srcItem->text().trimmed();
            const QString dstTbl = dstItem ? dstItem->text().trimmed() : srcName;
            selected.push_back(srcName);
            if (dstTbl.isEmpty() || dstTbl.compare(srcName, Qt::CaseInsensitive) != 0)
                req.scope.tableRenames.insert(srcName, dstTbl);
        }
        if (int(selected.size()) < tableMappingWidget_->rowCount() || !req.scope.tableRenames.isEmpty())
            req.scope.tableFilter = selected;
    }

    req.options.stripDefiner = chkStripDefiner_ ? chkStripDefiner_->isChecked() : true;
    req.options.syncSequences = chkSyncSequences_ ? chkSyncSequences_->isChecked() : true;
    req.options.continueOnError = chkContinueOnError_ ? chkContinueOnError_->isChecked() : false;
    req.options.tryPgTemplateFirst = chkTryPgTemplate_ ? chkTryPgTemplate_->isChecked() : true;
    req.options.concurrency = concurrencySpin_ ? concurrencySpin_->value() : 2;
    return req;
}

void DatabaseCopyDialog::updateConflictRowState() {
    if (!conflictPolicySelect_)
        return;
    const bool dataOnly = (selectedMode() == DatabaseCloneMode::DataOnly);
    if (dataOnly) {
        const auto curPolicy = static_cast<DatabaseCloneConflictPolicy>(conflictPolicySelect_->currentData().toInt());
        if (curPolicy == DatabaseCloneConflictPolicy::DropAndRecreate) {
            const int mergeIdx = conflictPolicySelect_->findData(int(DatabaseCloneConflictPolicy::Merge));
            if (mergeIdx >= 0)
                conflictPolicySelect_->setCurrentIndex(mergeIdx);
        }
    }
}

void DatabaseCopyDialog::updatePlanBanner() {
    const auto req = buildCurrentRequest();
    currentPlan_ = planDatabaseClone(req);
    const auto spec = quesail::activeThemeSpec();

    if (!currentPlan_.valid) {
        strategyTitleLabel_->setText(trText("配置待修正"));
        strategyDetailLabel_->setText(currentPlan_.error);
        QPalette pal = strategyTitleLabel_->palette();
        pal.setColor(QPalette::WindowText, QColor(spec.colors.danger));
        strategyTitleLabel_->setPalette(pal);
        primaryButton_->setEnabled(false);
        primaryButton_->setText(trText("立即拷贝"));
    } else if (!currentPlan_.canRunDirectClone) {
        strategyTitleLabel_->setText(currentPlan_.strategyLabel);
        strategyDetailLabel_->setText(currentPlan_.strategyDetail);
        QPalette pal = strategyTitleLabel_->palette();
        pal.setColor(QPalette::WindowText, QColor(spec.colors.warning));
        strategyTitleLabel_->setPalette(pal);
        primaryButton_->setEnabled(true);
        primaryButton_->setText(trText("前往跨库迁移"));
    } else {
        strategyTitleLabel_->setText(currentPlan_.strategyLabel);
        strategyDetailLabel_->setText(currentPlan_.strategyDetail);
        QPalette pal = strategyTitleLabel_->palette();
        pal.setColor(QPalette::WindowText, QColor(spec.colors.accent));
        strategyTitleLabel_->setPalette(pal);
        primaryButton_->setEnabled(true);
        primaryButton_->setText(trText("立即拷贝"));
    }

    const bool isProd = (req.target.environment == ConnectionEnvironment::Production);
    prodWarningCard_->setVisible(isProd && currentPlan_.canRunDirectClone);

    const bool supportsPgTpl = supportsPostgresTemplateClone(req.source.driver);
    if (chkStripDefiner_)
        chkStripDefiner_->setVisible(!isCqlKeyspace_);
    if (chkSyncSequences_)
        chkSyncSequences_->setVisible(!isCqlKeyspace_);
    if (chkTryPgTemplate_)
        chkTryPgTemplate_->setVisible(supportsPgTpl && !isSchemaScope_ && currentPlan_.sameConnection);
    if (concurrencyLabel_ && concurrencySpin_) {
        const bool showConc = !isCqlKeyspace_ && !currentPlan_.sameConnection && currentPlan_.canRunDirectClone;
        concurrencyLabel_->setVisible(showConc);
        concurrencySpin_->setVisible(showConc);
    }
    updateConflictRowState();
}

void DatabaseCopyDialog::scheduleTargetExistenceCheck() {
    targetExistsKnown_ = false;
    targetExists_ = false;
    if (!existCheckEnabled_) {
        targetStatusLabel_->clear();
        return;
    }
    const QString name = selectedTargetName();
    if (name.isEmpty()) {
        targetStatusLabel_->setText(trText("请填写目标名称"));
        applyThemeColors();
        return;
    }
    targetStatusLabel_->setText(trText("正在检查目标是否存在"));
    applyThemeColors();
    existDebounce_.start();
}

void DatabaseCopyDialog::runTargetExistenceCheck() {
    if (!existCheckEnabled_)
        return;
    const auto *dst = findProfile(selectedTargetProfileId());
    if (!dst || !isEligibleTargetProfile(*dst))
        return;
    const QString name = selectedTargetName();
    if (name.isEmpty())
        return;
    if (existCancel_)
        existCancel_->store(true);
    existCancel_ = std::make_shared<std::atomic_bool>(false);
    const auto token = existCancel_;
    const quint64 gen = ++existGen_;
    const ConnectionProfile profile = *dst;
    const QString dbName = isSchemaScope_ ? selectedTargetDatabase() : name;
    const QString schName = isSchemaScope_ ? name : QString{};
    const bool isSchema = isSchemaScope_;

    QPointer<DatabaseCopyDialog> guard(this);
    QThreadPool::globalInstance()->start([guard, profile, dbName, schName, isSchema, token, gen] {
        QString err;
        const bool exists = checkTargetScopeExists(profile, dbName, schName, isSchema, token, &err);
        if (token->load() || !guard)
            return;
        QMetaObject::invokeMethod(guard, [guard, gen, exists, err] {
            if (!guard || gen != guard->existGen_)
                return;
            if (!err.isEmpty()) {
                guard->targetExistsKnown_ = false;
                guard->targetExists_ = false;
                guard->targetStatusLabel_->setText(trText("未能在线校验目标（将在执行时校验）"));
            } else {
                guard->targetExistsKnown_ = true;
                guard->targetExists_ = exists;
                guard->targetStatusLabel_->setText(
                    exists ? trText("目标已存在，请选择下方冲突策略")
                           : trText("目标不存在，将自动创建"));
            }
            guard->applyThemeColors();
        }, Qt::QueuedConnection);
    });
}

void DatabaseCopyDialog::toggleScopeSection(bool expanded) {
    scopeToggleBtn_->setArrowType(expanded ? Qt::DownArrow : Qt::RightArrow);
    scopePanel_->setVisible(expanded);
    if (expanded)
        loadSourceTablesIfNeeded();
}

void DatabaseCopyDialog::toggleAdvancedSection(bool expanded) {
    advToggleBtn_->setArrowType(expanded ? Qt::DownArrow : Qt::RightArrow);
    advPanel_->setVisible(expanded);
}

void DatabaseCopyDialog::populateTableMapping(const QStringList &tables) {
    if (!tableMappingWidget_)
        return;
    updatingTableItems_ = true;
    tablesLoaded_ = true;
    loadedTables_ = tables;
    tableMappingWidget_->setRowCount(int(tables.size()));
    for (int i = 0; i < int(tables.size()); ++i) {
        const QString &t = tables[i];
        auto *srcItem = new QTableWidgetItem(t);
        srcItem->setFlags(Qt::ItemIsUserCheckable | Qt::ItemIsEnabled | Qt::ItemIsSelectable);
        srcItem->setCheckState(Qt::Checked);
        auto *dstItem = new QTableWidgetItem(t);
        dstItem->setFlags(Qt::ItemIsEditable | Qt::ItemIsEnabled | Qt::ItemIsSelectable);
        tableMappingWidget_->setItem(i, 0, srcItem);
        tableMappingWidget_->setItem(i, 1, dstItem);
    }
    updatingTableItems_ = false;
    tableStatusLabel_->setText(trText("共 %1 张表，默认全选，双击右侧可修改目标表名").arg(int(tables.size())));
    refreshTableMappingStyles();
}

void DatabaseCopyDialog::refreshTableMappingStyles() {
    if (!tableMappingWidget_)
        return;
    const auto &c = quesail::activeThemeSpec().colors;
    QHash<QString, int> targetCounts;
    for (int i = 0; i < tableMappingWidget_->rowCount(); ++i) {
        const auto *srcItem = tableMappingWidget_->item(i, 0);
        const auto *dstItem = tableMappingWidget_->item(i, 1);
        if (!srcItem || srcItem->checkState() != Qt::Checked || !dstItem)
            continue;
        const QString key = dstItem->text().trimmed().toLower();
        if (!key.isEmpty())
            targetCounts[key] += 1;
    }

    updatingTableItems_ = true;
    for (int i = 0; i < tableMappingWidget_->rowCount(); ++i) {
        auto *srcItem = tableMappingWidget_->item(i, 0);
        auto *dstItem = tableMappingWidget_->item(i, 1);
        if (!srcItem || !dstItem)
            continue;
        const bool checked = (srcItem->checkState() == Qt::Checked);
        const QString srcName = srcItem->text().trimmed();
        const QString dstName = dstItem->text().trimmed();
        const bool conflict = checked && (dstName.isEmpty() || targetCounts.value(dstName.toLower(), 0) > 1);
        const bool renamed = checked && !dstName.isEmpty() && dstName.compare(srcName, Qt::CaseInsensitive) != 0;

        QFont f = dstItem->font();
        f.setBold(renamed || conflict);
        dstItem->setFont(f);
        if (!checked)
            dstItem->setForeground(QColor(c.textMuted));
        else if (conflict)
            dstItem->setForeground(QColor(c.danger));
        else if (renamed)
            dstItem->setForeground(QColor(c.accentText));
        else
            dstItem->setForeground(QColor(c.textPrimary));
    }
    updatingTableItems_ = false;
}

void DatabaseCopyDialog::resetTargetTableNames() {
    if (!tableMappingWidget_)
        return;
    updatingTableItems_ = true;
    for (int i = 0; i < tableMappingWidget_->rowCount(); ++i) {
        const auto *srcItem = tableMappingWidget_->item(i, 0);
        auto *dstItem = tableMappingWidget_->item(i, 1);
        if (srcItem && dstItem)
            dstItem->setText(srcItem->text());
    }
    updatingTableItems_ = false;
    refreshTableMappingStyles();
    updatePlanBanner();
}

void DatabaseCopyDialog::loadSourceTablesIfNeeded() {
    if (tablesLoaded_ || tablesLoading_ || !existCheckEnabled_)
        return;
    const auto *src = findProfile(sourceProfileId_);
    if (!src)
        return;
    tablesLoading_ = true;
    tableStatusLabel_->setText(trText("正在加载源表清单"));
    if (tablesCancel_)
        tablesCancel_->store(true);
    tablesCancel_ = std::make_shared<std::atomic_bool>(false);
    const auto token = tablesCancel_;
    const ConnectionProfile profile = *src;
    const QString dbName = sourceNode_.database;
    const QString schName = sourceNode_.schema;
    const bool isSchema = isSchemaScope_;

    QPointer<DatabaseCopyDialog> guard(this);
    QThreadPool::globalInstance()->start([guard, profile, dbName, schName, isSchema, token] {
        QString err;
        const QStringList tables = listCloneableSourceTables(profile, dbName, schName, isSchema, token, &err);
        if (token->load() || !guard)
            return;
        QMetaObject::invokeMethod(guard, [guard, tables, err] {
            if (!guard)
                return;
            guard->tablesLoading_ = false;
            if (!err.isEmpty()) {
                guard->tableStatusLabel_->setText(trText("加载表清单失败：%1").arg(err));
                return;
            }
            guard->populateTableMapping(tables);
        }, Qt::QueuedConnection);
    });
}

void DatabaseCopyDialog::filterTableList(const QString &keyword) {
    if (!tableMappingWidget_)
        return;
    const QString kw = keyword.trimmed();
    for (int i = 0; i < tableMappingWidget_->rowCount(); ++i) {
        const auto *srcItem = tableMappingWidget_->item(i, 0);
        const auto *dstItem = tableMappingWidget_->item(i, 1);
        const bool match = kw.isEmpty() ||
                           (srcItem && srcItem->text().contains(kw, Qt::CaseInsensitive)) ||
                           (dstItem && dstItem->text().contains(kw, Qt::CaseInsensitive));
        tableMappingWidget_->setRowHidden(i, !match);
    }
}

void DatabaseCopyDialog::onHandoffClicked() {
    request_ = buildCurrentRequest();
    resultAction_ = ResultAction::OpenCrossDialectMigration;
    accept();
}

void DatabaseCopyDialog::onAcceptClicked() {
    const auto req = buildCurrentRequest();
    const auto plan = planDatabaseClone(req);
    if (!plan.valid) {
        MessageDialog::warning(this, trText("无法拷贝"), plan.error);
        return;
    }
    if (!plan.canRunDirectClone) {
        request_ = req;
        resultAction_ = ResultAction::OpenCrossDialectMigration;
        accept();
        return;
    }
    if (req.conflictPolicy == DatabaseCloneConflictPolicy::DropAndRecreate) {
        bool ok = false;
        const QString dstName = req.targetScopeName();
        const QString typed = QInputDialog::getText(
            this, trText("确认清空并重建目标"),
            trText("此操作会删除目标 %1 中的现有数据并重建。\n请输入目标名称「%1」以确认：").arg(dstName),
            QLineEdit::Normal, QString{}, &ok);
        if (!ok || typed.trimmed() != dstName) {
            if (ok) {
                MessageDialog::warning(this, trText("名称不匹配"),
                                       trText("输入的目标名称与「%1」不一致，已取消执行。").arg(dstName));
            }
            return;
        }
    }
    if (req.target.environment == ConnectionEnvironment::Production) {
        const auto btn = MessageDialog::warning(
            this, trText("生产环境确认"),
            trText("目标连接「%1」标记为生产环境，确认向目标「%2」执行拷贝？")
                .arg(req.target.name, req.targetScopeName()),
            QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
        if (btn != QMessageBox::Yes)
            return;
    }

    request_ = req;
    currentPlan_ = plan;
    resultAction_ = ResultAction::DirectClone;
    accept();
}

void DatabaseCopyDialog::changeEvent(QEvent *event) {
    QDialog::changeEvent(event);
    if (event && event->type() == QEvent::PaletteChange)
        applyThemeColors();
}

} // namespace quesail::ui
