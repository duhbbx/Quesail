// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "drag_copy_tables_dialog.hpp"

#include "components.hpp"
#include "quesail/database_clone.hpp"
#include "quesail/i18n.hpp"
#include "quesail/ui_theme.hpp"
#include "single_line_status_label.hpp"
#include "table_auto_fit.hpp"

#include <QAbstractItemView>
#include <QFrame>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QSignalBlocker>
#include <QTableWidget>
#include <QVBoxLayout>
#include <algorithm>

namespace quesail::ui {
namespace {

constexpr int kRoleSourceName = Qt::UserRole;
constexpr int kRoleCascadeParent = Qt::UserRole + 1;
constexpr int kRoleSchemaOnly = Qt::UserRole + 2;

QString formatRowCount(qint64 count) {
    if (count < 0)
        return QStringLiteral("-");
    return QLocale().toString(count);
}

QString qssColorPair(const QString &bg, const QString &fg, const QString &border) {
    if (border.isEmpty())
        return QStringLiteral("background:%1;color:%2;border-radius:4px;padding:4px 8px;").arg(bg, fg);
    return QStringLiteral("background:%1;color:%2;border:1px solid %3;border-radius:4px;padding:6px 10px;").arg(bg, fg, border);
}

} // namespace

DragCopyTablesDialog::DragCopyTablesDialog(const ConnectionProfile &source,
                                           const QString &sourceDatabase,
                                           const QString &sourceSchema,
                                           const QStringList &initialTables,
                                           const ConnectionProfile &target,
                                           const QString &targetDatabase,
                                           const QString &targetSchema,
                                           QWidget *parent)
    : QDialog(parent),
      source_(source),
      sourceDatabase_(sourceDatabase),
      sourceSchema_(sourceSchema),
      initialTables_(initialTables),
      target_(target),
      targetDatabase_(targetDatabase),
      targetSchema_(targetSchema),
      sameScope_(!source.id.isEmpty() && source.id == target.id &&
                 sourceDatabase.trimmed().compare(targetDatabase.trimmed(), Qt::CaseInsensitive) == 0 &&
                 sourceSchema.trimmed().compare(targetSchema.trimmed(), Qt::CaseInsensitive) == 0),
      sameEngineFamily_(areSameCloneEngineFamily(source.driver, target.driver)) {
    setObjectName(QStringLiteral("dragCopyTablesDialog"));
    setWindowTitle(int(initialTables.size()) == 1
                       ? trText("复制表 · %1").arg(initialTables.first())
                       : trText("复制 %1 张表").arg(int(initialTables.size())));
    resize(780, 560);

    buildUi();
    populateInitialRows();
    refreshConflictStatesAndValidation();
    applyThemeColors();
    bindThemeRefresh(this, [this] { applyThemeColors(); });
}

QString DragCopyTablesDialog::formatScopePath(const ConnectionProfile &p,
                                              const QString &db,
                                              const QString &schema) const {
    QStringList parts;
    if (!p.name.trimmed().isEmpty())
        parts.push_back(p.name.trimmed());
    if (!db.trimmed().isEmpty())
        parts.push_back(db.trimmed());
    if (!schema.trimmed().isEmpty() && schema.trimmed().compare(db.trimmed(), Qt::CaseInsensitive) != 0)
        parts.push_back(schema.trimmed());
    return parts.join(QStringLiteral(" / "));
}

void DragCopyTablesDialog::buildUi() {
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(16, 14, 16, 14);
    root->setSpacing(10);

    // Route header card
    routeCard_ = new QFrame(this);
    routeCard_->setObjectName(QStringLiteral("dragCopyRouteCard"));
    auto *routeLay = new QHBoxLayout(routeCard_);
    routeLay->setContentsMargins(12, 10, 12, 10);
    routeLay->setSpacing(8);

    auto *srcIcon = new QLabel(routeCard_);
    srcIcon->setPixmap(databaseIcon(source_.driver).pixmap(18, 18));
    auto *srcLabel = new QLabel(formatScopePath(source_, sourceDatabase_, sourceSchema_), routeCard_);
    srcLabel->setProperty("i18nSkip", true);
    auto *arrow = new QLabel(QStringLiteral("→"), routeCard_);
    auto *dstIcon = new QLabel(routeCard_);
    dstIcon->setPixmap(databaseIcon(target_.driver).pixmap(18, 18));
    auto *dstLabel = new QLabel(formatScopePath(target_, targetDatabase_, targetSchema_), routeCard_);
    dstLabel->setProperty("i18nSkip", true);

    strategyBadge_ = new QLabel(sameEngineFamily_ ? trText("同引擎快速复制") : trText("异构方言转换"), routeCard_);
    strategyBadge_->setObjectName(QStringLiteral("dragCopyStrategyBadge"));

    routeLay->addWidget(srcIcon);
    routeLay->addWidget(srcLabel, 1);
    routeLay->addWidget(arrow);
    routeLay->addWidget(dstIcon);
    routeLay->addWidget(dstLabel, 1);
    routeLay->addWidget(strategyBadge_);
    root->addWidget(routeCard_);

    // Production warning banner
    prodBanner_ = new QFrame(this);
    prodBanner_->setObjectName(QStringLiteral("dragCopyProdBanner"));
    auto *prodLay = new QHBoxLayout(prodBanner_);
    prodLay->setContentsMargins(10, 6, 10, 6);
    prodLabel_ = new QLabel(trText("目标连接标记为生产环境，请仔细核对目标表名与重名处理策略。"), prodBanner_);
    prodLabel_->setWordWrap(true);
    prodLay->addWidget(prodLabel_);
    root->addWidget(prodBanner_);
    prodBanner_->setVisible(target_.environment == ConnectionEnvironment::Production);

    // Options row
    auto *optsLay = new QHBoxLayout;
    optsLay->setSpacing(10);

    optsLay->addWidget(new QLabel(trText("复制模式"), this));
    modeSelect_ = new Select(this);
    modeSelect_->setObjectName(QStringLiteral("dragCopyModeSelect"));
    modeSelect_->addItem(trText("结构和数据"), int(TableCopyMode::SchemaAndData));
    modeSelect_->addItem(trText("仅结构"), int(TableCopyMode::SchemaOnly));
    modeSelect_->addItem(trText("仅数据"), int(TableCopyMode::DataOnly));
    optsLay->addWidget(modeSelect_);

    optsLay->addWidget(new QLabel(trText("重名处理"), this));
    conflictSelect_ = new Select(this);
    conflictSelect_->setObjectName(QStringLiteral("dragCopyConflictSelect"));
    conflictSelect_->addItem(trText("自动重命名"), int(TableCopyConflictPolicy::AutoRename));
    conflictSelect_->addItem(trText("跳过已存在"), int(TableCopyConflictPolicy::SkipExisting));
    conflictSelect_->addItem(trText("覆盖重建"), int(TableCopyConflictPolicy::DropAndRecreate));
    conflictSelect_->addItem(trText("清空并覆写数据"), int(TableCopyConflictPolicy::TruncateAndOverwrite));
    const int defaultConflictIdx = conflictSelect_->findData(
        int(sameScope_ ? TableCopyConflictPolicy::AutoRename : TableCopyConflictPolicy::SkipExisting));
    if (defaultConflictIdx >= 0)
        conflictSelect_->setCurrentIndex(defaultConflictIdx);
    optsLay->addWidget(conflictSelect_);

    includeTriggersCheck_ = new CheckBox(trText("包含表触发器"), this);
    includeTriggersCheck_->setObjectName(QStringLiteral("dragCopyIncludeTriggers"));
    includeTriggersCheck_->setChecked(false);
    optsLay->addWidget(includeTriggersCheck_);
    optsLay->addStretch(1);
    root->addLayout(optsLay);

    // Missing external parent warning panel (hidden until analysis reports missing parents)
    missingBanner_ = new QFrame(this);
    missingBanner_->setObjectName(QStringLiteral("dragCopyMissingParentsBanner"));
    auto *missLay = new QVBoxLayout(missingBanner_);
    missLay->setContentsMargins(10, 8, 10, 8);
    missLay->setSpacing(6);

    auto *missTop = new QHBoxLayout;
    missTop->setSpacing(8);
    missingTitle_ = new QLabel(missingBanner_);
    missingTitle_->setWordWrap(true);
    missTop->addWidget(missingTitle_, 1);
    missTop->addWidget(new QLabel(trText("外键策略"), missingBanner_));
    externalFkSelect_ = new Select(missingBanner_);
    externalFkSelect_->setObjectName(QStringLiteral("dragCopyExternalFkSelect"));
    externalFkSelect_->addItem(trText("剥离外部外键（默认）"), int(TableCopyExternalFkPolicy::StripExternalForeignKeys));
    externalFkSelect_->addItem(trText("级联带入已勾选父表（结构和数据）"), int(TableCopyExternalFkPolicy::IncludeMissingParentsSchemaAndData));
    externalFkSelect_->addItem(trText("级联带入已勾选父表（仅结构）"), int(TableCopyExternalFkPolicy::IncludeMissingParentsSchemaOnly));
    externalFkSelect_->addItem(trText("保留原外键定义"), int(TableCopyExternalFkPolicy::KeepExternalForeignKeys));
    missTop->addWidget(externalFkSelect_);
    missLay->addLayout(missTop);

    missingParentsTable_ = new QTableWidget(0, 4, missingBanner_);
    missingParentsTable_->setObjectName(QStringLiteral("dragCopyMissingParentsTable"));
    missingParentsTable_->setHorizontalHeaderLabels(QStringList{
        trText("带入"), trText("外部父表"), trText("被哪些表引用"), trText("依赖层级")});
    missingParentsTable_->verticalHeader()->setVisible(false);
    missingParentsTable_->setSelectionMode(QAbstractItemView::NoSelection);
    missingParentsTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    missingParentsTable_->setMaximumHeight(120);
    attachTableAutoFit(missingParentsTable_);
    missLay->addWidget(missingParentsTable_);
    root->addWidget(missingBanner_);
    missingBanner_->setVisible(false);

    // Circular FK banner
    cycleBanner_ = new QFrame(this);
    cycleBanner_->setObjectName(QStringLiteral("dragCopyCycleBanner"));
    auto *cycleLay = new QHBoxLayout(cycleBanner_);
    cycleLay->setContentsMargins(10, 6, 10, 6);
    cycleLabel_ = new QLabel(cycleBanner_);
    cycleLabel_->setWordWrap(true);
    cycleLay->addWidget(cycleLabel_);
    root->addWidget(cycleBanner_);
    cycleBanner_->setVisible(false);

    // Target tables mapping grid (no widget per cell!)
    tablesTable_ = new QTableWidget(0, 6, this);
    tablesTable_->setObjectName(QStringLiteral("dragCopyTablesTable"));
    tablesTable_->setHorizontalHeaderLabels(QStringList{
        trText("复制"), trText("源表"), trText("目标表名"), trText("来源"), trText("外键依赖"), trText("目标状态")});
    tablesTable_->verticalHeader()->setVisible(false);
    tablesTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    tablesTable_->setAlternatingRowColors(true);
    attachTableAutoFit(tablesTable_);
    root->addWidget(tablesTable_, 1);

    // Status line
    statusLabel_ = new SingleLineStatusLabel(this);
    statusLabel_->setObjectName(QStringLiteral("dragCopyStatusLabel"));
    statusLabel_->setText(trText("正在分析外键依赖与目标冲突"));
    root->addWidget(statusLabel_);

    // Footer buttons (no ellipsis!)
    auto *footer = new QHBoxLayout;
    footer->setSpacing(8);
    openMigrationBtn_ = new Button(trText("在迁移工作台打开"), QStringLiteral("dragCopyOpenMigration"), QuickActionIcon::Export, this);
    openMigrationBtn_->setVisible(!sameEngineFamily_);
    footer->addWidget(openMigrationBtn_);
    footer->addStretch(1);
    cancelBtn_ = new Button(trText("取消"), QStringLiteral("dragCopyCancel"), this);
    startBtn_ = new Button(trText("开始复制"), QStringLiteral("dragCopyStart"), this);
    startBtn_->setProperty("primary", true);
    footer->addWidget(cancelBtn_);
    footer->addWidget(startBtn_);
    root->addLayout(footer);

    connect(conflictSelect_, qOverload<int>(&Select::currentIndexChanged), this, [this] {
        refreshConflictStatesAndValidation();
    });
    connect(modeSelect_, qOverload<int>(&Select::currentIndexChanged), this, [this] {
        refreshConflictStatesAndValidation();
    });
    connect(externalFkSelect_, qOverload<int>(&Select::currentIndexChanged), this,
            &DragCopyTablesDialog::onExternalFkPolicyChanged);
    connect(missingParentsTable_, &QTableWidget::itemChanged, this,
            &DragCopyTablesDialog::onMissingParentItemChanged);
    connect(tablesTable_, &QTableWidget::itemChanged, this,
            &DragCopyTablesDialog::onTableItemChanged);
    connect(openMigrationBtn_, &QToolButton::clicked, this, [this] {
        openInMigration_ = true;
        reject();
    });
    connect(cancelBtn_, &QToolButton::clicked, this, &QDialog::reject);
    connect(startBtn_, &QToolButton::clicked, this, &QDialog::accept);
}

void DragCopyTablesDialog::applyThemeColors() {
    const auto &c = activeThemeSpec().colors;
    routeCard_->setStyleSheet(QStringLiteral("QFrame#dragCopyRouteCard{background:%1;border:1px solid %2;border-radius:4px;}").arg(c.bgSubtle, c.borderSubtle));
    strategyBadge_->setStyleSheet(qssColorPair(sameEngineFamily_ ? c.accentSoft : c.bgSurface,
                                               sameEngineFamily_ ? c.accent : c.textSecondary,
                                               sameEngineFamily_ ? c.accentBorder : c.border));
    prodBanner_->setStyleSheet(QStringLiteral("QFrame#dragCopyProdBanner{background:%1;border:1px solid %2;border-radius:4px;}").arg(c.badgeProdBg, c.danger));
    prodLabel_->setStyleSheet(QStringLiteral("color:%1;").arg(c.badgeProdFg));
    missingBanner_->setStyleSheet(QStringLiteral("QFrame#dragCopyMissingParentsBanner{background:%1;border:1px solid %2;border-radius:4px;}").arg(c.bgSubtle, c.warning));
    missingTitle_->setStyleSheet(QStringLiteral("color:%1;").arg(c.textPrimary));
    cycleBanner_->setStyleSheet(QStringLiteral("QFrame#dragCopyCycleBanner{background:%1;border:1px solid %2;border-radius:4px;}").arg(c.accentSoft, c.accentBorder));
    cycleLabel_->setStyleSheet(QStringLiteral("color:%1;").arg(c.textPrimary));
}

void DragCopyTablesDialog::populateInitialRows() {
    updating_ = true;
    tablesTable_->setRowCount(int(initialTables_.size()));
    for (int i = 0; i < int(initialTables_.size()); ++i) {
        const QString &src = initialTables_[i];
        auto *chk = new QTableWidgetItem;
        chk->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsUserCheckable);
        chk->setCheckState(Qt::Checked);
        chk->setData(kRoleSourceName, src);
        chk->setData(kRoleCascadeParent, false);
        chk->setData(kRoleSchemaOnly, false);

        auto *srcItem = new QTableWidgetItem(src);
        srcItem->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
        auto *dstItem = new QTableWidgetItem(src);
        dstItem->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsEditable);
        auto *kindItem = new QTableWidgetItem(trText("选中表"));
        kindItem->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
        auto *depItem = new QTableWidgetItem(QStringLiteral("-"));
        depItem->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
        auto *stItem = new QTableWidgetItem(trText("待分析"));
        stItem->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);

        tablesTable_->setItem(i, 0, chk);
        tablesTable_->setItem(i, 1, srcItem);
        tablesTable_->setItem(i, 2, dstItem);
        tablesTable_->setItem(i, 3, kindItem);
        tablesTable_->setItem(i, 4, depItem);
        tablesTable_->setItem(i, 5, stItem);
    }
    updating_ = false;
}

void DragCopyTablesDialog::setAnalysisReport(const TableCopyDependencyReport &report) {
    report_ = report;
    targetExistingLower_.clear();
    for (const QString &t : report.targetExistingTables)
        targetExistingLower_.insert(t.trimmed().toLower());

    if (!report.strategyLabel.isEmpty())
        strategyBadge_->setText(report.strategyLabel);

    rebuildMissingParentsPanel();
    if (!report.circularForeignKeyCycles.isEmpty()) {
        QStringList desc;
        for (const auto &cycle : report.circularForeignKeyCycles)
            desc.push_back(cycle.join(QStringLiteral(" → ")));
        cycleLabel_->setText(trText("检测到循环外键依赖：%1。复制时将自动延后挂载外键约束。").arg(desc.join(QStringLiteral("；"))));
        cycleBanner_->setVisible(true);
    } else {
        cycleBanner_->setVisible(false);
    }

    rebuildTablesFromReport();
    refreshConflictStatesAndValidation();
    if (!report.error.isEmpty())
        setStatusLabelText(statusLabel_, report.error, StatusTone::Error);
    else if (!report.missingExternalParents.isEmpty())
        statusLabel_->setText(trText("分析完成：检测到 %1 张缺失外部父表").arg(int(report.missingExternalParents.size())));
    else
        statusLabel_->setText(trText("依赖分析完成，共 %1 张表").arg(int(report.entries.size())));
}

void DragCopyTablesDialog::setAnalysisError(const QString &error) {
    setStatusLabelText(statusLabel_, trText("依赖分析失败：%1（仍可尝试直接复制）").arg(error), StatusTone::Error);
}

void DragCopyTablesDialog::rebuildMissingParentsPanel() {
    if (report_.missingExternalParents.isEmpty()) {
        missingBanner_->setVisible(false);
        return;
    }
    updating_ = true;
    missingTitle_->setText(trText("检测到 %1 张关联父表未在本次选择中且目标库不存在。默认剥离对应外部外键，也可勾选级联带入。")
                               .arg(int(report_.missingExternalParents.size())));
    missingParentsTable_->setRowCount(int(report_.missingExternalParents.size()));
    for (int i = 0; i < int(report_.missingExternalParents.size()); ++i) {
        const auto &mp = report_.missingExternalParents[i];
        const QString keyLower = mp.tableName.trimmed().toLower();
        auto *chk = new QTableWidgetItem;
        chk->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsUserCheckable);
        chk->setCheckState(checkedMissingParentsLower_.contains(keyLower) ? Qt::Checked : Qt::Unchecked);
        chk->setData(kRoleSourceName, mp.tableName);

        auto *nameItem = new QTableWidgetItem(mp.tableName);
        auto *refByItem = new QTableWidgetItem(mp.referencedByTables.join(QStringLiteral(", ")));
        auto *depthItem = new QTableWidgetItem(mp.depth <= 1 ? trText("直接父表") : trText("间接祖先 (L%1)").arg(mp.depth));
        missingParentsTable_->setItem(i, 0, chk);
        missingParentsTable_->setItem(i, 1, nameItem);
        missingParentsTable_->setItem(i, 2, refByItem);
        missingParentsTable_->setItem(i, 3, depthItem);
    }
    updating_ = false;
    missingBanner_->setVisible(true);
}

void DragCopyTablesDialog::rebuildTablesFromReport() {
    updating_ = true;
    const auto fkPolicy = selectedExternalFkPolicy();
    const bool includeCheckedParents =
        (fkPolicy == TableCopyExternalFkPolicy::IncludeMissingParentsSchemaAndData ||
         fkPolicy == TableCopyExternalFkPolicy::IncludeMissingParentsSchemaOnly);
    const bool parentsSchemaOnly = (fkPolicy == TableCopyExternalFkPolicy::IncludeMissingParentsSchemaOnly);

    QVector<TableCopyTableEntry> rows;
    if (includeCheckedParents) {
        for (const auto &mp : report_.missingExternalParents) {
            if (!checkedMissingParentsLower_.contains(mp.tableName.trimmed().toLower()))
                continue;
            TableCopyTableEntry parentEntry;
            parentEntry.sourceTable = mp.tableName;
            parentEntry.targetTable = mp.tableName;
            parentEntry.include = true;
            parentEntry.cascadeParent = true;
            parentEntry.schemaOnlyOverride = parentsSchemaOnly;
            parentEntry.targetExists = targetExistingLower_.contains(mp.tableName.trimmed().toLower());
            parentEntry.estimatedRows = mp.estimatedRows;
            rows.push_back(parentEntry);
        }
    }
    for (const auto &e : report_.entries)
        rows.push_back(e);

    tablesTable_->setRowCount(int(rows.size()));
    for (int i = 0; i < int(rows.size()); ++i) {
        const auto &e = rows[i];
        const QString srcLower = e.sourceTable.trimmed().toLower();
        auto *chk = new QTableWidgetItem;
        chk->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsUserCheckable);
        chk->setCheckState(userUncheckedSources_.value(srcLower, false) ? Qt::Unchecked : Qt::Checked);
        chk->setData(kRoleSourceName, e.sourceTable);
        chk->setData(kRoleCascadeParent, e.cascadeParent);
        chk->setData(kRoleSchemaOnly, e.schemaOnlyOverride);

        auto *srcItem = new QTableWidgetItem(e.sourceTable);
        srcItem->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
        const QString dstName = userEditedTargetNames_.contains(srcLower)
            ? userEditedTargetNames_.value(srcLower)
            : e.targetTable;
        auto *dstItem = new QTableWidgetItem(dstName);
        dstItem->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsEditable);

        const QString originText = e.cascadeParent
            ? (e.schemaOnlyOverride ? trText("级联父表（仅结构）") : trText("级联父表"))
            : trText("选中表");
        auto *originItem = new QTableWidgetItem(originText);
        originItem->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);

        QStringList depParts;
        if (!e.dependsOnTables.isEmpty())
            depParts.push_back(trText("依赖：%1").arg(e.dependsOnTables.join(QStringLiteral(", "))));
        if (!e.missingExternalParents.isEmpty())
            depParts.push_back(trText("缺失父表：%1").arg(e.missingExternalParents.join(QStringLiteral(", "))));
        auto *depItem = new QTableWidgetItem(depParts.isEmpty() ? QStringLiteral("-") : depParts.join(QStringLiteral("；")));
        depItem->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);

        auto *stItem = new QTableWidgetItem;
        stItem->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);

        tablesTable_->setItem(i, 0, chk);
        tablesTable_->setItem(i, 1, srcItem);
        tablesTable_->setItem(i, 2, dstItem);
        tablesTable_->setItem(i, 3, originItem);
        tablesTable_->setItem(i, 4, depItem);
        tablesTable_->setItem(i, 5, stItem);
    }
    updating_ = false;
}

void DragCopyTablesDialog::syncCascadeParentsIntoTable() {
    rebuildTablesFromReport();
    refreshConflictStatesAndValidation();
}

void DragCopyTablesDialog::onExternalFkPolicyChanged() {
    if (updating_)
        return;
    const auto policy = selectedExternalFkPolicy();
    updating_ = true;
    if (policy == TableCopyExternalFkPolicy::IncludeMissingParentsSchemaAndData ||
        policy == TableCopyExternalFkPolicy::IncludeMissingParentsSchemaOnly) {
        if (checkedMissingParentsLower_.isEmpty()) {
            for (const auto &mp : report_.missingExternalParents)
                checkedMissingParentsLower_.insert(mp.tableName.trimmed().toLower());
        }
    } else if (policy == TableCopyExternalFkPolicy::StripExternalForeignKeys ||
               policy == TableCopyExternalFkPolicy::KeepExternalForeignKeys) {
        checkedMissingParentsLower_.clear();
    }
    if (missingParentsTable_) {
        for (int i = 0; i < missingParentsTable_->rowCount(); ++i) {
            if (auto *chk = missingParentsTable_->item(i, 0)) {
                const QString key = chk->data(kRoleSourceName).toString().trimmed().toLower();
                chk->setCheckState(checkedMissingParentsLower_.contains(key) ? Qt::Checked : Qt::Unchecked);
            }
        }
    }
    updating_ = false;
    syncCascadeParentsIntoTable();
}

void DragCopyTablesDialog::onMissingParentItemChanged(QTableWidgetItem *item) {
    if (updating_ || !item || item->column() != 0)
        return;
    const QString key = item->data(kRoleSourceName).toString().trimmed().toLower();
    if (item->checkState() == Qt::Checked) {
        checkedMissingParentsLower_.insert(key);
        const auto cur = selectedExternalFkPolicy();
        if (cur != TableCopyExternalFkPolicy::IncludeMissingParentsSchemaAndData &&
            cur != TableCopyExternalFkPolicy::IncludeMissingParentsSchemaOnly) {
            const QSignalBlocker blocker(externalFkSelect_);
            const int idx = externalFkSelect_->findData(int(TableCopyExternalFkPolicy::IncludeMissingParentsSchemaAndData));
            if (idx >= 0)
                externalFkSelect_->setCurrentIndex(idx);
        }
    } else {
        checkedMissingParentsLower_.remove(key);
        if (checkedMissingParentsLower_.isEmpty()) {
            const QSignalBlocker blocker(externalFkSelect_);
            const int idx = externalFkSelect_->findData(int(TableCopyExternalFkPolicy::StripExternalForeignKeys));
            if (idx >= 0)
                externalFkSelect_->setCurrentIndex(idx);
        }
    }
    syncCascadeParentsIntoTable();
}

void DragCopyTablesDialog::onTableItemChanged(QTableWidgetItem *item) {
    if (updating_ || !item)
        return;
    auto *chk = tablesTable_->item(item->row(), 0);
    if (!chk)
        return;
    const QString srcLower = chk->data(kRoleSourceName).toString().trimmed().toLower();
    if (item->column() == 0) {
        userUncheckedSources_.insert(srcLower, item->checkState() != Qt::Checked);
    } else if (item->column() == 2) {
        userEditedTargetNames_.insert(srcLower, item->text().trimmed());
    }
    refreshConflictStatesAndValidation();
}

void DragCopyTablesDialog::refreshConflictStatesAndValidation() {
    const auto conflict = selectedConflictPolicy();
    QSet<QString> seenTargets;
    bool hasDuplicate = false;
    bool hasEmpty = false;
    int checkedCount = 0;

    updating_ = true;
    for (int i = 0; i < tablesTable_->rowCount(); ++i) {
        auto *chk = tablesTable_->item(i, 0);
        auto *dstItem = tablesTable_->item(i, 2);
        auto *stItem = tablesTable_->item(i, 5);
        if (!chk || !dstItem || !stItem)
            continue;
        if (chk->checkState() != Qt::Checked) {
            stItem->setText(trText("已取消"));
            continue;
        }
        ++checkedCount;
        const QString src = chk->data(kRoleSourceName).toString();
        QString dst = dstItem->text().trimmed();
        if (dst.isEmpty()) {
            stItem->setText(trText("表名不能为空"));
            hasEmpty = true;
            continue;
        }
        const QString dstLower = dst.toLower();
        if (seenTargets.contains(dstLower)) {
            stItem->setText(trText("目标表名重复"));
            hasDuplicate = true;
            continue;
        }
        const bool exists = targetExistingLower_.contains(dstLower);
        if (!exists && (!sameScope_ || dst.compare(src, Qt::CaseInsensitive) != 0)) {
            stItem->setText(trText("新建"));
            seenTargets.insert(dstLower);
        } else if (exists || sameScope_) {
            switch (conflict) {
            case TableCopyConflictPolicy::AutoRename: {
                QSet<QString> occupied = targetExistingLower_;
                occupied.unite(seenTargets);
                const QString suggested = suggestCopiedTableName(src, occupied);
                if (!userEditedTargetNames_.contains(src.trimmed().toLower()))
                    dstItem->setText(suggested);
                stItem->setText(trText("已存在 · 将重命名"));
                seenTargets.insert(dstItem->text().trimmed().toLower());
                break;
            }
            case TableCopyConflictPolicy::SkipExisting:
                stItem->setText(trText("已存在 · 将跳过"));
                seenTargets.insert(dstLower);
                break;
            case TableCopyConflictPolicy::DropAndRecreate:
                stItem->setText(trText("已存在 · 将覆盖"));
                seenTargets.insert(dstLower);
                break;
            case TableCopyConflictPolicy::TruncateAndOverwrite:
                stItem->setText(trText("已存在 · 将清空覆写"));
                seenTargets.insert(dstLower);
                break;
            }
        }
    }
    updating_ = false;

    const bool valid = checkedCount > 0 && !hasDuplicate && !hasEmpty;
    startBtn_->setEnabled(valid);
    if (hasDuplicate)
        statusLabel_->setText(trText("存在重复的目标表名，请修改后再开始复制。"));
    else if (hasEmpty)
        statusLabel_->setText(trText("存在空白的目标表名，请补全后再开始复制。"));
    else if (checkedCount == 0)
        statusLabel_->setText(trText("请至少勾选一张需要复制的数据表。"));
}

bool DragCopyTablesDialog::missingParentsBannerVisible() const {
    return missingBanner_ && missingBanner_->isVisible();
}

bool DragCopyTablesDialog::circularFkBannerVisible() const {
    return cycleBanner_ && cycleBanner_->isVisible();
}

TableCopyExternalFkPolicy DragCopyTablesDialog::selectedExternalFkPolicy() const {
    if (!externalFkSelect_)
        return TableCopyExternalFkPolicy::StripExternalForeignKeys;
    return static_cast<TableCopyExternalFkPolicy>(externalFkSelect_->currentData().toInt());
}

TableCopyConflictPolicy DragCopyTablesDialog::selectedConflictPolicy() const {
    if (!conflictSelect_)
        return TableCopyConflictPolicy::SkipExisting;
    return static_cast<TableCopyConflictPolicy>(conflictSelect_->currentData().toInt());
}

TableCopyRequest DragCopyTablesDialog::buildRequest() const {
    TableCopyRequest req;
    req.source = source_;
    req.target = target_;
    req.sourceDatabase = sourceDatabase_;
    req.sourceSchema = sourceSchema_;
    req.targetDatabase = targetDatabase_;
    req.targetSchema = targetSchema_;
    req.mode = static_cast<TableCopyMode>(modeSelect_->currentData().toInt());
    req.conflictPolicy = selectedConflictPolicy();
    req.externalFkPolicy = selectedExternalFkPolicy();
    req.includeTriggers = includeTriggersCheck_ && includeTriggersCheck_->isChecked();
    req.continueOnError = true;
    for (int i = 0; i < tablesTable_->rowCount(); ++i) {
        auto *chk = tablesTable_->item(i, 0);
        auto *dstItem = tablesTable_->item(i, 2);
        if (!chk || !dstItem)
            continue;
        TableCopyTableEntry e;
        e.sourceTable = chk->data(kRoleSourceName).toString();
        e.targetTable = dstItem->text().trimmed();
        e.include = (chk->checkState() == Qt::Checked);
        e.cascadeParent = chk->data(kRoleCascadeParent).toBool();
        e.schemaOnlyOverride = chk->data(kRoleSchemaOnly).toBool();
        req.tables.push_back(e);
    }
    return req;
}

} // namespace quesail::ui
