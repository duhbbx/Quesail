#include "schema_compare_pane.hpp"
#include "background_job.hpp"
#include "task_tracker.hpp"
#include "quesail/i18n.hpp"
#include "quesail/sql_policy_guard.hpp"
#include "components.hpp"
#include "export_paths.hpp"
#include "message_dialog.hpp"
#include "quesail/sql/compiler/worker_stack.hpp"

#include <QAbstractTableModel>
#include <QApplication>
#include <QButtonGroup>
#include <QClipboard>
#include <QColor>
#include <QDateTime>
#include <QFileInfo>
#include <QFontDatabase>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QItemSelectionModel>
#include <QLabel>
#include <QPlainTextEdit>
#include <QSaveFile>
#include <QSet>
#include <QSignalBlocker>
#include <QSplitter>
#include <QTabWidget>
#include <QTableView>
#include <QThread>
#include <QVBoxLayout>
#include <algorithm>
#include <memory>
#include <stdexcept>

namespace {

constexpr int kMaxPreviewStatements = 4000;
constexpr int kMaxTooltipChars = 1024;

QString truncateTooltip(const QString &text) {
    if (text.size() <= kMaxTooltipChars)
        return text;
    return text.left(kMaxTooltipChars) + QStringLiteral("…");
}

QString diffKindText(quesail::SchemaDiffKind kind) {
    switch (kind) {
    case quesail::SchemaDiffKind::Identical:
        return QStringLiteral("一致");
    case quesail::SchemaDiffKind::OnlyInSource:
        return QStringLiteral("仅源端");
    case quesail::SchemaDiffKind::OnlyInTarget:
        return QStringLiteral("仅目标");
    case quesail::SchemaDiffKind::Modified:
        return QStringLiteral("有差异");
    }
    return {};
}

QString summarizeObjectDiff(const quesail::SchemaObjectDiff &diff) {
    switch (diff.kind) {
    case quesail::SchemaDiffKind::Identical:
        return QStringLiteral("结构完全一致");
    case quesail::SchemaDiffKind::OnlyInSource: {
        const int cols = diff.sourceTable ? diff.sourceTable->columns.size() : 0;
        return cols > 0 ? quesail::trText(QStringLiteral("源端独有（%1 个字段）")).arg(cols) : QStringLiteral("源端独有");
    }
    case quesail::SchemaDiffKind::OnlyInTarget: {
        const int cols = diff.targetTable ? diff.targetTable->columns.size() : 0;
        return cols > 0 ? quesail::trText(QStringLiteral("目标独有（%1 个字段）")).arg(cols) : QStringLiteral("目标独有");
    }
    case quesail::SchemaDiffKind::Modified: {
        const QString prefix = diff.sourceMatchedName.isEmpty()
                                   ? QString()
                                   : quesail::trText(QStringLiteral("重命名自 %1；")).arg(diff.sourceMatchedName);
        return prefix + quesail::trText(QStringLiteral("%1 项差异")).arg(diff.properties.size());
    }
    }
    return {};
}

QString filterButtonStyle() {
    const auto p = quesail::ui::themePalette(quesail::ui::currentThemeMode());
    const auto &c = quesail::activeThemeSpec().colors;
    return QStringLiteral(
               "QToolButton[filterPill=\"true\"] { background:%1; border:1px solid %2; border-radius:12px; "
               "padding:3px 10px; color:%3; font-weight:500; }"
               "QToolButton[filterPill=\"true\"]:hover { background:%4; }"
               "QToolButton[filterPill=\"true\"]:checked { background:%5; border-color:%6; color:%7; }")
        .arg(p.bgSubtle, p.border, p.textSecondary, p.bgHover, c.accentSoft, c.accentBorder, c.accentText);
}

QString effectiveSchemaForCompareDest(const quesail::ConnectionProfile &dest, const QString &schemaRaw) {
    const QString trimmed = schemaRaw.trimmed();
    if (dest.driver == quesail::DatabaseKind::SQLite)
        return trimmed.isEmpty() ? QStringLiteral("main") : trimmed;
    if (quesail::isMySqlFamily(dest.driver))
        return trimmed.isEmpty() ? dest.database.trimmed() : trimmed;
    return trimmed;
}

void alignTableNodeForDest(quesail::TableDefinition &def,
                           const quesail::ConnectionProfile &dest,
                           const QString &destSchema,
                           const QString &objectKind) {
    def.node.kind = objectKind;
    def.node.database = dest.database;
    if (quesail::isMySqlFamily(dest.driver)) {
        if (!destSchema.isEmpty())
            def.node.database = destSchema;
        def.node.schema.clear();
    } else if (dest.driver == quesail::DatabaseKind::SQLite) {
        def.node.schema = destSchema.isEmpty() ? QStringLiteral("main") : destSchema;
    } else {
        def.node.schema = destSchema;
    }
}

QString joinSqlStatementsWithSemicolon(const QStringList &stmts, int maxCount = -1) {
    if (stmts.isEmpty())
        return {};
    const int limit = (maxCount > 0) ? qMin(stmts.size(), maxCount) : stmts.size();
    QString out;
    for (int i = 0; i < limit; ++i) {
        QString s = stmts.at(i).trimmed();
        if (s.isEmpty())
            continue;
        if (!s.endsWith(QLatin1Char(';')))
            s.append(QLatin1Char(';'));
        out += s + QStringLiteral("\n\n");
    }
    if (maxCount > 0 && stmts.size() > maxCount) {
        out += quesail::trText(QStringLiteral("-- 预览已截断，仅显示前 %1 条，共 %2 条语句。\n"))
                   .arg(maxCount)
                   .arg(stmts.size());
    }
    return out.trimmed();
}

void appendUniqueWarning(QStringList &warnings, const QString &item) {
    const QString trimmed = item.trimmed();
    if (!trimmed.isEmpty() && !warnings.contains(trimmed))
        warnings.append(trimmed);
}

} // namespace

class SchemaComparePane::ObjectDiffModel final : public QAbstractTableModel {
public:
    explicit ObjectDiffModel(QObject *parent = nullptr) : QAbstractTableModel(parent) {}

    void setResult(const quesail::SchemaCompareResult *result) {
        beginResetModel();
        result_ = result;
        checked_.clear();
        visibleRows_.clear();
        if (result_) {
            checked_.resize(result_->diffs.size());
            for (int i = 0; i < result_->diffs.size(); ++i)
                checked_[i] = SchemaComparePane::defaultCheckedForDiff(result_->diffs[i].kind);
        }
        rebuildVisibleRows();
        endResetModel();
    }

    void setFilter(DiffFilter filter) {
        if (filter_ == filter)
            return;
        beginResetModel();
        filter_ = filter;
        rebuildVisibleRows();
        endResetModel();
    }

    void setVisibleChecked(bool checked) {
        if (!result_ || visibleRows_.isEmpty())
            return;
        for (int idx : visibleRows_) {
            if (result_->diffs[idx].kind != quesail::SchemaDiffKind::Identical)
                checked_[idx] = checked;
        }
        if (rowCount() > 0)
            emit dataChanged(index(0, 0), index(rowCount() - 1, 0), {Qt::CheckStateRole});
    }

    int checkedCount() const {
        if (!result_)
            return 0;
        int count = 0;
        for (int i = 0; i < result_->diffs.size(); ++i) {
            if (i < checked_.size() && checked_[i] && result_->diffs[i].kind != quesail::SchemaDiffKind::Identical)
                ++count;
        }
        return count;
    }

    QStringList selectedObjectNames() const {
        QStringList names;
        if (!result_)
            return names;
        for (int i = 0; i < result_->diffs.size(); ++i) {
            if (i < checked_.size() && checked_[i] && result_->diffs[i].kind != quesail::SchemaDiffKind::Identical)
                names.append(result_->diffs[i].objectName);
        }
        return names;
    }

    const quesail::SchemaObjectDiff *diffAtVisibleRow(int row) const {
        if (!result_ || row < 0 || row >= visibleRows_.size())
            return nullptr;
        const int idx = visibleRows_[row];
        if (idx < 0 || idx >= result_->diffs.size())
            return nullptr;
        return &result_->diffs[idx];
    }

    int rowCount(const QModelIndex &parent = QModelIndex()) const override {
        return parent.isValid() ? 0 : visibleRows_.size();
    }

    int columnCount(const QModelIndex &parent = QModelIndex()) const override {
        return parent.isValid() ? 0 : 4;
    }

    QVariant headerData(int section, Qt::Orientation orientation, int role = Qt::DisplayRole) const override {
        if (orientation != Qt::Horizontal || role != Qt::DisplayRole)
            return {};
        switch (section) {
        case 0:
            return quesail::trText(QStringLiteral("同步"));
        case 1:
            return quesail::trText(QStringLiteral("对象名称"));
        case 2:
            return quesail::trText(QStringLiteral("差异状态"));
        case 3:
            return quesail::trText(QStringLiteral("摘要"));
        default:
            return {};
        }
    }

    Qt::ItemFlags flags(const QModelIndex &index) const override {
        if (!index.isValid())
            return Qt::NoItemFlags;
        auto base = Qt::ItemIsEnabled | Qt::ItemIsSelectable;
        if (index.column() == 0) {
            if (const auto *diff = diffAtVisibleRow(index.row())) {
                if (diff->kind != quesail::SchemaDiffKind::Identical)
                    base |= Qt::ItemIsUserCheckable;
            }
        }
        return base;
    }

    QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const override {
        if (!index.isValid())
            return {};
        const auto *diff = diffAtVisibleRow(index.row());
        if (!diff)
            return {};
        const int diffIdx = visibleRows_[index.row()];

        if (index.column() == 0) {
            if (role == Qt::CheckStateRole && diff->kind != quesail::SchemaDiffKind::Identical)
                return (diffIdx < checked_.size() && checked_[diffIdx]) ? Qt::Checked : Qt::Unchecked;
            return {};
        }

        if (role == Qt::DecorationRole && index.column() == 1)
            return quesail::ui::objectIcon(diff->objectKind);

        if (role == Qt::DisplayRole) {
            switch (index.column()) {
            case 1:
                return diff->sourceMatchedName.isEmpty()
                           ? diff->objectName
                           : QStringLiteral("%1 → %2").arg(diff->sourceMatchedName, diff->objectName);
            case 2:
                return diffKindText(diff->kind);
            case 3:
                return summarizeObjectDiff(*diff);
            default:
                return {};
            }
        }

        if (role == Qt::ToolTipRole) {
            const QString tip = truncateTooltip(QStringLiteral("%1 (%2) · %3")
                                                    .arg(diff->objectName, diff->objectKind, summarizeObjectDiff(*diff)));
            return diff->kind == quesail::SchemaDiffKind::OnlyInTarget
                ? quesail::trText(QStringLiteral("%1（默认不勾选：同步将删除目标对象，请谨慎手动勾选）")).arg(tip)
                : tip;
        }

        if (role == Qt::ForegroundRole && index.column() == 2) {
            const auto p = quesail::ui::themePalette(quesail::ui::currentThemeMode());
            switch (diff->kind) {
            case quesail::SchemaDiffKind::OnlyInSource:
                return QColor(p.success);
            case quesail::SchemaDiffKind::OnlyInTarget:
                return QColor(p.danger);
            case quesail::SchemaDiffKind::Modified:
                return QColor(p.warning);
            case quesail::SchemaDiffKind::Identical:
                return QColor(p.textMuted);
            }
        }

        return {};
    }

    bool setData(const QModelIndex &index, const QVariant &value, int role = Qt::EditRole) override {
        if (!index.isValid() || index.column() != 0 || role != Qt::CheckStateRole)
            return false;
        const auto *diff = diffAtVisibleRow(index.row());
        if (!diff || diff->kind == quesail::SchemaDiffKind::Identical)
            return false;
        const int diffIdx = visibleRows_[index.row()];
        if (diffIdx < 0 || diffIdx >= checked_.size())
            return false;
        checked_[diffIdx] = (static_cast<Qt::CheckState>(value.toInt()) == Qt::Checked);
        emit dataChanged(index, index, {Qt::CheckStateRole});
        return true;
    }

private:
    void rebuildVisibleRows() {
        visibleRows_.clear();
        if (!result_)
            return;
        for (int i = 0; i < result_->diffs.size(); ++i) {
            const auto kind = result_->diffs[i].kind;
            bool match = false;
            switch (filter_) {
            case DiffFilter::All:
                match = true;
                break;
            case DiffFilter::OnlyInSource:
                match = (kind == quesail::SchemaDiffKind::OnlyInSource);
                break;
            case DiffFilter::OnlyInTarget:
                match = (kind == quesail::SchemaDiffKind::OnlyInTarget);
                break;
            case DiffFilter::Modified:
                match = (kind == quesail::SchemaDiffKind::Modified);
                break;
            case DiffFilter::Identical:
                match = (kind == quesail::SchemaDiffKind::Identical);
                break;
            }
            if (match)
                visibleRows_.push_back(i);
        }
    }

    const quesail::SchemaCompareResult *result_ = nullptr;
    QVector<bool> checked_;
    QVector<int> visibleRows_;
    DiffFilter filter_ = DiffFilter::All;
};

class SchemaComparePane::PropertyDiffModel final : public QAbstractTableModel {
public:
    explicit PropertyDiffModel(QObject *parent = nullptr) : QAbstractTableModel(parent) {}

    void setProperties(QVector<quesail::SchemaPropertyDiff> properties) {
        beginResetModel();
        properties_ = std::move(properties);
        endResetModel();
    }

    int rowCount(const QModelIndex &parent = QModelIndex()) const override {
        return parent.isValid() ? 0 : properties_.size();
    }

    int columnCount(const QModelIndex &parent = QModelIndex()) const override {
        return parent.isValid() ? 0 : 3;
    }

    QVariant headerData(int section, Qt::Orientation orientation, int role = Qt::DisplayRole) const override {
        if (orientation != Qt::Horizontal || role != Qt::DisplayRole)
            return {};
        switch (section) {
        case 0:
            return quesail::trText(QStringLiteral("属性"));
        case 1:
            return quesail::trText(QStringLiteral("源端值"));
        case 2:
            return quesail::trText(QStringLiteral("目标值"));
        default:
            return {};
        }
    }

    QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const override {
        if (!index.isValid() || index.row() < 0 || index.row() >= properties_.size())
            return {};
        const auto &prop = properties_[index.row()];
        if (role == Qt::DisplayRole) {
            switch (index.column()) {
            case 0:
                return prop.property;
            case 1:
                return prop.sourceValue;
            case 2:
                return prop.targetValue;
            default:
                return {};
            }
        }
        if (role == Qt::ToolTipRole) {
            switch (index.column()) {
            case 0:
                return truncateTooltip(prop.property);
            case 1:
                return truncateTooltip(prop.sourceValue);
            case 2:
                return truncateTooltip(prop.targetValue);
            default:
                return {};
            }
        }
        if (role == Qt::ForegroundRole && index.column() > 0) {
            const auto p = quesail::ui::themePalette(quesail::ui::currentThemeMode());
            const QString &val = (index.column() == 1) ? prop.sourceValue : prop.targetValue;
            if (val == QStringLiteral("(不存在)"))
                return QColor(p.textMuted);
            if (prop.sourceValue != prop.targetValue)
                return QColor(index.column() == 1 ? p.success : p.warning);
        }
        return {};
    }

private:
    QVector<quesail::SchemaPropertyDiff> properties_;
};

SchemaComparePane::SchemaComparePane(
    const QVector<quesail::ConnectionProfile> *profiles,
    std::function<std::optional<quesail::ConnectionProfile>(const QString &)> authenticate,
    QWidget *parent)
    : WorkspacePane(parent), profiles_(profiles), authenticate_(std::move(authenticate)) {
    kind = quesail::WorkspaceTabKind::Definition;
    setObjectName(QStringLiteral("schemaComparePane"));

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(12, 10, 12, 10);
    root->setSpacing(8);

    // 1. Top configuration card.
    topCard_ = new QFrame(this);
    topCard_->setObjectName(QStringLiteral("schemaCompareTopCard"));
    quesail::ui::styleCardPanel(topCard_);
    auto *cardLayout = new QVBoxLayout(topCard_);
    cardLayout->setContentsMargins(12, 10, 12, 10);
    cardLayout->setSpacing(8);

    auto *endpointRow = new QHBoxLayout;
    endpointRow->setSpacing(8);

    auto *srcLabel = new QLabel(QStringLiteral("源端"), topCard_);
    srcLabel->setStyleSheet(QStringLiteral("font-weight:600;"));
    sourceConnSelect_ = new quesail::ui::Select(topCard_);
    sourceConnSelect_->setObjectName(QStringLiteral("schemaSourceConnection"));
    sourceConnSelect_->setProperty("elideCurrentText", true);
    sourceConnSelect_->setMinimumWidth(170);
    sourceConnSelect_->enableTextFilter();
    sourceConnSelect_->setSearchMode(quesail::ui::Select::SearchMode::Always);

    sourceSchemaInput_ = new quesail::ui::TextInput(topCard_);
    sourceSchemaInput_->setObjectName(QStringLiteral("schemaSourceInput"));
    sourceSchemaInput_->setPlaceholderText(QStringLiteral("源 Schema / 数据库"));
    sourceSchemaInput_->setMinimumWidth(130);
    sourceSchemaInput_->setMaximumWidth(210);

    swapButton_ = new quesail::ui::Button(QStringLiteral("交换"), QStringLiteral("swapSchemaSides"),
                                          quesail::ui::QuickActionIcon::Compare, topCard_);

    auto *dstLabel = new QLabel(QStringLiteral("目标"), topCard_);
    dstLabel->setStyleSheet(QStringLiteral("font-weight:600;"));
    targetConnSelect_ = new quesail::ui::Select(topCard_);
    targetConnSelect_->setObjectName(QStringLiteral("schemaTargetConnection"));
    targetConnSelect_->setProperty("elideCurrentText", true);
    targetConnSelect_->setMinimumWidth(170);
    targetConnSelect_->enableTextFilter();
    targetConnSelect_->setSearchMode(quesail::ui::Select::SearchMode::Always);

    targetSchemaInput_ = new quesail::ui::TextInput(topCard_);
    targetSchemaInput_->setObjectName(QStringLiteral("schemaTargetInput"));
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
    optionRow->setSpacing(12);

    ignoreCommentsCheck_ = new quesail::ui::CheckBox(QStringLiteral("忽略注释"), topCard_);
    ignoreCommentsCheck_->setObjectName(QStringLiteral("schemaIgnoreComments"));
    ignoreTableOptionsCheck_ = new quesail::ui::CheckBox(QStringLiteral("忽略表选项"), topCard_);
    ignoreTableOptionsCheck_->setObjectName(QStringLiteral("schemaIgnoreTableOptions"));
    ignoreTableOptionsCheck_->setChecked(true);
    caseInsensitiveCheck_ = new quesail::ui::CheckBox(QStringLiteral("不区分大小写"), topCard_);
    caseInsensitiveCheck_->setObjectName(QStringLiteral("schemaCaseInsensitive"));
    caseInsensitiveCheck_->setChecked(true);
    detectRenamesCheck_ = new quesail::ui::CheckBox(QStringLiteral("识别重命名"), topCard_);
    detectRenamesCheck_->setObjectName(QStringLiteral("schemaDetectRenames"));
    detectRenamesCheck_->setChecked(true);

    compareButton_ = new quesail::ui::PushButton(QStringLiteral("开始比对"), topCard_);
    compareButton_->setObjectName(QStringLiteral("startSchemaCompare"));
    compareButton_->setProperty("primary", true);

    stopButton_ = new quesail::ui::Button(QStringLiteral("停止"), QStringLiteral("stopSchemaCompare"),
                                          quesail::ui::QuickActionIcon::Stop, topCard_);

    optionRow->addWidget(ignoreCommentsCheck_);
    optionRow->addWidget(ignoreTableOptionsCheck_);
    optionRow->addWidget(caseInsensitiveCheck_);
    optionRow->addWidget(detectRenamesCheck_);
    optionRow->addStretch();
    optionRow->addWidget(compareButton_);
    optionRow->addWidget(stopButton_);
    cardLayout->addLayout(optionRow);

    root->addWidget(topCard_);

    // 2. Status filter pills & summary badges bar.
    auto *filterBar = new QHBoxLayout;
    filterBar->setSpacing(6);

    filterGroup_ = new QButtonGroup(this);
    filterGroup_->setExclusive(true);

    auto makePill = [&](const QString &text, const QString &name, DiffFilter filter) {
        auto *btn = new quesail::ui::Button(text, name, this);
        btn->setCheckable(true);
        btn->setProperty("filterPill", true);
        btn->setStyleSheet(filterButtonStyle());
        filterGroup_->addButton(btn, static_cast<int>(filter));
        filterBar->addWidget(btn);
        return btn;
    };

    filterAllButton_ = makePill(QStringLiteral("全部 (0)"), QStringLiteral("filterSchemaAll"), DiffFilter::All);
    filterAllButton_->setChecked(true);
    filterOnlySourceButton_ = makePill(QStringLiteral("仅源端 (0)"), QStringLiteral("filterSchemaOnlySource"), DiffFilter::OnlyInSource);
    filterOnlyTargetButton_ = makePill(QStringLiteral("仅目标 (0)"), QStringLiteral("filterSchemaOnlyTarget"), DiffFilter::OnlyInTarget);
    filterModifiedButton_ = makePill(QStringLiteral("有差异 (0)"), QStringLiteral("filterSchemaModified"), DiffFilter::Modified);
    filterIdenticalButton_ = makePill(QStringLiteral("一致 (0)"), QStringLiteral("filterSchemaIdentical"), DiffFilter::Identical);

    onlySourceBadge_ = quesail::ui::makeBadgeLabel(QStringLiteral("新增 0"), QStringLiteral("success"), this);
    onlyTargetBadge_ = quesail::ui::makeBadgeLabel(QStringLiteral("删除 0"), QStringLiteral("danger"), this);
    modifiedBadge_ = quesail::ui::makeBadgeLabel(QStringLiteral("修改 0"), QStringLiteral("warning"), this);
    identicalBadge_ = quesail::ui::makeBadgeLabel(QStringLiteral("一致 0"), QStringLiteral("neutral"), this);

    filterBar->addSpacing(8);
    filterBar->addWidget(onlySourceBadge_);
    filterBar->addWidget(onlyTargetBadge_);
    filterBar->addWidget(modifiedBadge_);
    filterBar->addWidget(identicalBadge_);
    filterBar->addStretch();

    selectAllButton_ = new quesail::ui::Button(QStringLiteral("全选差异"), QStringLiteral("selectAllSchemaDiffs"), this);
    deselectAllButton_ = new quesail::ui::Button(QStringLiteral("取消全选"), QStringLiteral("deselectAllSchemaDiffs"), this);
    filterBar->addWidget(selectAllButton_);
    filterBar->addWidget(deselectAllButton_);

    root->addLayout(filterBar);

    // 3. Main vertical splitter (diff tables on top, collapsible SQL preview on bottom).
    mainSplitter_ = new QSplitter(Qt::Vertical, this);
    mainSplitter_->setChildrenCollapsible(false);

    diffSplitter_ = new QSplitter(Qt::Horizontal, mainSplitter_);
    diffSplitter_->setChildrenCollapsible(false);

    objectModel_ = new ObjectDiffModel(this);
    objectTable_ = new quesail::ui::ObjectGrid(diffSplitter_);
    objectTable_->setObjectName(QStringLiteral("schemaObjectDiffTable"));
    objectTable_->setModel(objectModel_);
    objectTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    objectTable_->setSelectionMode(QAbstractItemView::SingleSelection);
    objectTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    objectTable_->setAlternatingRowColors(true);
    objectTable_->verticalHeader()->hide();
    objectTable_->horizontalHeader()->resizeSection(0, 46);
    objectTable_->horizontalHeader()->resizeSection(1, 210);
    objectTable_->horizontalHeader()->resizeSection(2, 86);
    objectTable_->horizontalHeader()->setStretchLastSection(true);

    propertyModel_ = new PropertyDiffModel(this);
    propertyTable_ = new quesail::ui::ObjectGrid(diffSplitter_);
    propertyTable_->setObjectName(QStringLiteral("schemaPropertyDiffTable"));
    propertyTable_->setModel(propertyModel_);
    propertyTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    propertyTable_->setSelectionMode(QAbstractItemView::SingleSelection);
    propertyTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    propertyTable_->setAlternatingRowColors(true);
    propertyTable_->verticalHeader()->hide();
    propertyTable_->horizontalHeader()->resizeSection(0, 170);
    propertyTable_->horizontalHeader()->resizeSection(1, 210);
    propertyTable_->horizontalHeader()->setStretchLastSection(true);

    diffSplitter_->addWidget(objectTable_);
    diffSplitter_->addWidget(propertyTable_);
    diffSplitter_->setStretchFactor(0, 5);
    diffSplitter_->setStretchFactor(1, 6);

    // 4. Bottom collapsible/resizable SQL preview panel.
    previewCard_ = new QFrame(mainSplitter_);
    previewCard_->setObjectName(QStringLiteral("schemaSyncPreviewCard"));
    quesail::ui::styleCardPanel(previewCard_);
    auto *previewLayout = new QVBoxLayout(previewCard_);
    previewLayout->setContentsMargins(10, 8, 10, 8);
    previewLayout->setSpacing(6);

    auto *sqlToolbar = new QHBoxLayout;
    sqlToolbar->setSpacing(6);

    previewTitle_ = new QLabel(QStringLiteral("同步 SQL 预览"), previewCard_);
    previewTitle_->setStyleSheet(QStringLiteral("font-weight:600;"));
    reverseDirectionCheck_ = new quesail::ui::CheckBox(QStringLiteral("反向同步 (目标 → 源)"), previewCard_);
    reverseDirectionCheck_->setObjectName(QStringLiteral("reverseSchemaSync"));
    continueOnErrorCheck_ = new quesail::ui::CheckBox(QStringLiteral("出错时跳过继续执行"), previewCard_);
    continueOnErrorCheck_->setObjectName(QStringLiteral("schemaCompareContinueOnError"));
    continueOnErrorCheck_->setToolTip(QStringLiteral("单条 DDL 报错时不回滚整批，记录错误并继续执行后续同步语句"));

    generateSqlButton_ = new quesail::ui::Button(QStringLiteral("生成同步 SQL"), QStringLiteral("generateSchemaSyncSql"), previewCard_);
    copySqlButton_ = new quesail::ui::Button(QStringLiteral("复制 SQL"), QStringLiteral("copySchemaSyncSql"), previewCard_);
    exportSqlButton_ = new quesail::ui::Button(QStringLiteral("导出 SQL"), QStringLiteral("exportSchemaSyncSql"), previewCard_);
    applySyncButton_ = new quesail::ui::PushButton(QStringLiteral("执行同步"), previewCard_);
    applySyncButton_->setObjectName(QStringLiteral("applySchemaSyncSql"));
    applySyncButton_->setProperty("destructive", true);
    togglePreviewButton_ = new quesail::ui::Button(QStringLiteral("收起预览"), QStringLiteral("toggleSchemaSqlPreview"), previewCard_);

    sqlToolbar->addWidget(previewTitle_);
    sqlToolbar->addSpacing(8);
    sqlToolbar->addWidget(reverseDirectionCheck_);
    sqlToolbar->addWidget(continueOnErrorCheck_);
    sqlToolbar->addStretch();
    sqlToolbar->addWidget(generateSqlButton_);
    sqlToolbar->addWidget(copySqlButton_);
    sqlToolbar->addWidget(exportSqlButton_);
    sqlToolbar->addWidget(applySyncButton_);
    sqlToolbar->addWidget(togglePreviewButton_);
    previewLayout->addLayout(sqlToolbar);

    auto *rollbackToolbar = new QHBoxLayout;
    rollbackToolbar->setSpacing(6);
    copyRollbackButton_ = new quesail::ui::Button(QStringLiteral("复制回滚 SQL"), QStringLiteral("copySchemaRollbackSql"), previewCard_);
    exportRollbackButton_ = new quesail::ui::Button(QStringLiteral("导出回滚 SQL"), QStringLiteral("exportSchemaRollbackSql"), previewCard_);
    exportReportButton_ = new quesail::ui::Button(QStringLiteral("导出审查报告"), QStringLiteral("exportSchemaChangeReport"), previewCard_);
    rollbackToolbar->addStretch();
    rollbackToolbar->addWidget(copyRollbackButton_);
    rollbackToolbar->addWidget(exportRollbackButton_);
    rollbackToolbar->addWidget(exportReportButton_);
    previewLayout->addLayout(rollbackToolbar);

    previewTabs_ = new QTabWidget(previewCard_);
    previewTabs_->setObjectName(QStringLiteral("schemaComparePreviewTabs"));

    sqlPreview_ = new QPlainTextEdit(previewTabs_);
    sqlPreview_->setObjectName(QStringLiteral("schemaSyncSqlPreview"));
    sqlPreview_->setReadOnly(true);
    sqlPreview_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    sqlPreview_->setPlaceholderText(QStringLiteral("比对完成后勾选需要同步的对象，点击“生成同步 SQL”查看脚本"));
    sqlPreview_->setMinimumHeight(90);

    rollbackPreview_ = new QPlainTextEdit(previewTabs_);
    rollbackPreview_->setObjectName(QStringLiteral("schemaRollbackSqlPreview"));
    rollbackPreview_->setReadOnly(true);
    rollbackPreview_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    rollbackPreview_->setPlaceholderText(QStringLiteral("生成同步 SQL 时将同步生成变更前快照备份与逆向回滚脚本"));
    rollbackPreview_->setMinimumHeight(90);

    previewTabs_->addTab(sqlPreview_, QStringLiteral("正向同步 SQL"));
    previewTabs_->addTab(rollbackPreview_, QStringLiteral("逆向回滚 SQL"));
    previewLayout->addWidget(previewTabs_, 1);

    statusLabel_ = new QLabel(QStringLiteral("请选择源端与目标端连接后开始结构比对"), previewCard_);
    statusLabel_->setObjectName(QStringLiteral("schemaCompareStatus"));
    statusLabel_->setTextFormat(Qt::PlainText);
    statusLabel_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    previewLayout->addWidget(statusLabel_);

    mainSplitter_->addWidget(diffSplitter_);
    mainSplitter_->addWidget(previewCard_);
    mainSplitter_->setStretchFactor(0, 3);
    mainSplitter_->setStretchFactor(1, 2);

    root->addWidget(mainSplitter_, 1);

    // Wire signals.
    populateConnections();

    connect(sourceConnSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
            [this](int) { onConnectionChanged(Side::Source); });
    connect(targetConnSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
            [this](int) { onConnectionChanged(Side::Target); });
    connect(swapButton_, &QToolButton::clicked, this, &SchemaComparePane::swapSides);
    connect(compareButton_, &QPushButton::clicked, this, &SchemaComparePane::startCompare);
    connect(stopButton_, &QToolButton::clicked, this, &SchemaComparePane::stopOperation);

    connect(filterGroup_, &QButtonGroup::idClicked, this, [this](int id) {
        applyFilter(static_cast<DiffFilter>(id));
    });
    connect(selectAllButton_, &QToolButton::clicked, this, [this] { selectVisibleDiffs(true); });
    connect(deselectAllButton_, &QToolButton::clicked, this, [this] { selectVisibleDiffs(false); });

    connect(objectTable_->selectionModel(), &QItemSelectionModel::currentRowChanged, this,
            [this](const QModelIndex &, const QModelIndex &) { onObjectSelectionChanged(); });
    connect(objectModel_, &QAbstractItemModel::dataChanged, this, [this] {
        generatedStatements_.clear();
        generatedRollback_ = {};
        sqlPreview_->clear();
        rollbackPreview_->clear();
        updateActionStates();
    });
    connect(reverseDirectionCheck_, &QCheckBox::toggled, this, [this](bool) {
        generatedStatements_.clear();
        generatedRollback_ = {};
        sqlPreview_->clear();
        rollbackPreview_->clear();
        updateActionStates();
    });

    connect(generateSqlButton_, &QToolButton::clicked, this, &SchemaComparePane::generateSyncSql);
    connect(copySqlButton_, &QToolButton::clicked, this, &SchemaComparePane::copySql);
    connect(exportSqlButton_, &QToolButton::clicked, this, &SchemaComparePane::exportSql);
    connect(copyRollbackButton_, &QToolButton::clicked, this, &SchemaComparePane::copyRollbackSql);
    connect(exportRollbackButton_, &QToolButton::clicked, this, &SchemaComparePane::exportRollbackSql);
    connect(exportReportButton_, &QToolButton::clicked, this, &SchemaComparePane::exportChangeReport);
    connect(applySyncButton_, &QPushButton::clicked, this, &SchemaComparePane::executeSyncSql);
    connect(togglePreviewButton_, &QToolButton::clicked, this, &SchemaComparePane::togglePreviewCollapsed);

    quesail::ui::bindThemeRefresh(this, [this] { applyThemeStyles(); });
    updateFilterControls();
    updateActionStates();
}

SchemaComparePane::~SchemaComparePane() {
    if (activeCancel_)
        activeCancel_->store(true);
    if (activeThread_) {
        activeThread_->disconnect(this);
        activeThread_->wait();
    }
}

void SchemaComparePane::setBusy(bool busy) {
    externalBusy_ = busy;
    updateActionStates();
}

void SchemaComparePane::refreshConnections() {
    populateConnections();
    updateActionStates();
}

void SchemaComparePane::setSourceSelection(const QString &profileId, const QString &schema) {
    const int idx = sourceConnSelect_->findData(profileId);
    if (idx >= 0)
        sourceConnSelect_->setCurrentIndex(idx);
    if (!schema.isEmpty())
        sourceSchemaInput_->setText(schema);
    updateActionStates();
}

void SchemaComparePane::setTargetSelection(const QString &profileId, const QString &schema) {
    const int idx = targetConnSelect_->findData(profileId);
    if (idx >= 0)
        targetConnSelect_->setCurrentIndex(idx);
    if (!schema.isEmpty())
        targetSchemaInput_->setText(schema);
    updateActionStates();
}

void SchemaComparePane::populateConnections() {
    const QString prevSrc = currentProfileId(Side::Source);
    const QString prevDst = currentProfileId(Side::Target);

    QSignalBlocker srcBlock(sourceConnSelect_);
    QSignalBlocker dstBlock(targetConnSelect_);
    sourceConnSelect_->clear();
    targetConnSelect_->clear();

    if (profiles_) {
        for (const auto &profile : *profiles_) {
            if (quesail::isCommandDatabase(profile.driver) || quesail::isNonDatabaseConnection(profile.driver))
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

void SchemaComparePane::onConnectionChanged(Side side) {
    const auto profileOpt = findProfile(currentProfileId(side));
    auto *input = (side == Side::Source) ? sourceSchemaInput_ : targetSchemaInput_;
    QString &lastAuto = (side == Side::Source) ? lastAutoSourceSchema_ : lastAutoTargetSchema_;

    if (!profileOpt) {
        if (input->text() == lastAuto)
            input->clear();
        lastAuto.clear();
        updateActionStates();
        return;
    }

    const QString suggested = defaultSchemaForProfile(*profileOpt);
    if (input->text().trimmed().isEmpty() || input->text() == lastAuto) {
        input->setText(suggested);
    }
    lastAuto = suggested;
    updateActionStates();
}

void SchemaComparePane::swapSides() {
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
    updateActionStates();
}

std::optional<quesail::ConnectionProfile> SchemaComparePane::findProfile(const QString &profileId) const {
    if (!profiles_ || profileId.isEmpty())
        return std::nullopt;
    for (const auto &p : *profiles_) {
        if (p.id == profileId)
            return p;
    }
    return std::nullopt;
}

std::optional<quesail::ConnectionProfile> SchemaComparePane::authenticateProfile(const QString &profileId) {
    if (authenticate_) {
        if (auto auth = authenticate_(profileId))
            return auth;
        return std::nullopt;
    }
    return findProfile(profileId);
}

QString SchemaComparePane::currentProfileId(Side side) const {
    auto *combo = (side == Side::Source) ? sourceConnSelect_ : targetConnSelect_;
    return combo->currentData().toString();
}

QString SchemaComparePane::defaultSchemaForProfile(const quesail::ConnectionProfile &profile) const {
    if (profile.driver == quesail::DatabaseKind::SQLite)
        return QStringLiteral("main");
    if (quesail::isMySqlFamily(profile.driver))
        return profile.database;
    return {};
}

quesail::SchemaCompareOptions SchemaComparePane::currentOptions() const {
    quesail::SchemaCompareOptions opts;
    opts.ignoreComments = ignoreCommentsCheck_->isChecked();
    opts.ignoreTableOptions = ignoreTableOptionsCheck_->isChecked();
    opts.caseInsensitiveNames = caseInsensitiveCheck_->isChecked();
    opts.detectRenames = detectRenamesCheck_->isChecked();
    return opts;
}

void SchemaComparePane::startCompare() {
    if (busy_ || externalBusy_)
        return;

    const QString srcId = currentProfileId(Side::Source);
    const QString dstId = currentProfileId(Side::Target);
    if (srcId.isEmpty() || dstId.isEmpty()) {
        quesail::ui::MessageDialog::warning(this, QStringLiteral("开始比对"),
                                            QStringLiteral("请先选择源端与目标端连接。"));
        return;
    }

    const auto srcProfile = authenticateProfile(srcId);
    if (!srcProfile) {
        statusLabel_->setText(QStringLiteral("已取消源端连接认证"));
        return;
    }
    const auto dstProfile = authenticateProfile(dstId);
    if (!dstProfile) {
        statusLabel_->setText(QStringLiteral("已取消目标端连接认证"));
        return;
    }

    const QString srcSchema = sourceSchemaInput_->text().trimmed();
    const QString dstSchema = targetSchemaInput_->text().trimmed();
    const auto options = currentOptions();

    busy_ = true;
    activeCancel_ = quesail::cancellation();
    const auto cancel = activeCancel_;
    generatedStatements_.clear();
    generatedRollback_ = {};
    sqlPreview_->clear();
    rollbackPreview_->clear();
    propertyModel_->setProperties({});
    statusLabel_->setText(QStringLiteral("正在读取并比对数据库结构"));
    updateActionStates();

    struct CompareOutcome {
        quesail::SchemaCompareResult result;
        QString error;
    };
    auto outcome = std::make_shared<CompareOutcome>();
    const auto tracked = quesail::ui::trackBackgroundTask(this, buildBackgroundTaskSpec(QStringLiteral("结构比对"), srcSchema + QStringLiteral(" ↔ ") + dstSchema), cancel);
    auto *thread = QThread::create([src = *srcProfile, srcSchema, dst = *dstProfile, dstSchema, options, cancel, outcome] {
        try { outcome->result = quesail::compareSchemas(src, srcSchema, dst, dstSchema, options, cancel); }
        catch (const std::exception &e) { outcome->error = QString::fromUtf8(e.what()); }
        catch (...) { outcome->error = quesail::trText(QStringLiteral("未知内部异常")); }
    });
    activeThread_ = thread;
    connect(thread, &QThread::finished, this, [this, outcome, tracked, srcProfile = *srcProfile, dstProfile = *dstProfile, srcSchema, dstSchema] {
        busy_ = false; activeCancel_.reset(); activeThread_.clear();
        if (!outcome->error.isEmpty()) {
            tracked->finish({{}, outcome->error, {}, {}, false, {}});
            statusLabel_->setText(quesail::trText(QStringLiteral("比对失败：%1")).arg(outcome->error)); updateActionStates();
            quesail::ui::MessageDialog::warning(this, QStringLiteral("结构比对失败"), outcome->error); return;
        }
        if (outcome->result.cancelled) {
            tracked->finish({QStringLiteral("结构比对已停止"), {}, {}, {}, true, {}});
            statusLabel_->setText(QStringLiteral("结构比对已停止")); updateActionStates(); return;
        }
        compareResult_ = std::move(outcome->result);
        lastSourceProfile_ = srcProfile; lastTargetProfile_ = dstProfile;
        lastSourceSchema_ = srcSchema; lastTargetSchema_ = dstSchema;
        objectModel_->setResult(&compareResult_);
        updateFilterControls();
        if (objectModel_->rowCount() > 0) objectTable_->selectRow(0);
        else propertyModel_->setProperties({});
        QString summary = quesail::trText(QStringLiteral("比对完成：共 %1 个对象（新增 %2，删除 %3，有差异 %4，一致 %5）"))
                              .arg(compareResult_.diffs.size()).arg(compareResult_.onlyInSourceCount)
                              .arg(compareResult_.onlyInTargetCount).arg(compareResult_.modifiedCount).arg(compareResult_.identicalCount);
        if (!compareResult_.warnings.isEmpty()) summary += quesail::trText(QStringLiteral(" · 提示：%1")).arg(compareResult_.warnings.first());
        tracked->finish({summary, {}, {}, {}, false, {}});
        statusLabel_->setText(summary); updateActionStates();
    });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->setStackSize(quesail::sql::compiler::workerStackBytes);
    thread->start();
}

void SchemaComparePane::stopOperation() {
    if (activeCancel_) {
        activeCancel_->store(true);
        statusLabel_->setText(QStringLiteral("正在停止当前操作"));
    }
}

void SchemaComparePane::applyFilter(DiffFilter filter) {
    currentFilter_ = filter;
    objectModel_->setFilter(filter);
    if (objectModel_->rowCount() > 0)
        objectTable_->selectRow(0);
    else
        propertyModel_->setProperties({});
    updateActionStates();
}

void SchemaComparePane::onObjectSelectionChanged() {
    const QModelIndex current = objectTable_->currentIndex();
    if (!current.isValid()) {
        propertyModel_->setProperties({});
        return;
    }
    const auto *diff = objectModel_->diffAtVisibleRow(current.row());
    propertyModel_->setProperties(diff ? diff->properties : QVector<quesail::SchemaPropertyDiff>{});
}

void SchemaComparePane::selectVisibleDiffs(bool checked) {
    objectModel_->setVisibleChecked(checked);
    generatedStatements_.clear();
    generatedRollback_ = {};
    sqlPreview_->clear();
    rollbackPreview_->clear();
    updateActionStates();
}

void SchemaComparePane::generateSyncSql() {
    if (!lastTargetProfile_ || !lastSourceProfile_)
        return;

    const QStringList selected = objectModel_->selectedObjectNames();
    if (selected.isEmpty()) {
        quesail::ui::MessageDialog::information(this, QStringLiteral("生成同步 SQL"),
                                                QStringLiteral("请先勾选至少一个需要同步的差异对象。"));
        return;
    }

    const bool reverse = reverseDirectionCheck_->isChecked();
    const auto &destProfile = reverse ? *lastSourceProfile_ : *lastTargetProfile_;
    const QString &destSchema = reverse ? lastSourceSchema_ : lastTargetSchema_;

    try {
        generatedStatements_ = quesail::generateSchemaSyncSql(destProfile, compareResult_, selected, reverse);
        generatedRollback_ = buildRollbackPlan(destProfile, compareResult_, selected,
                                               generatedStatements_, reverse, destSchema);
    } catch (const std::exception &e) {
        quesail::ui::MessageDialog::warning(this, QStringLiteral("生成同步 SQL 失败"),
                                            QString::fromUtf8(e.what()));
        return;
    }

    if (generatedStatements_.isEmpty()) {
        generatedRollback_ = {};
        sqlPreview_->clear();
        rollbackPreview_->clear();
        statusLabel_->setText(QStringLiteral("所选对象没有需要生成的同步 DDL 语句"));
        updateActionStates();
        return;
    }

    QString preview;
    const int limit = qMin(generatedStatements_.size(), kMaxPreviewStatements);
    for (int i = 0; i < limit; ++i)
        preview += generatedStatements_[i] + QStringLiteral(";\n\n");
    if (generatedStatements_.size() > kMaxPreviewStatements) {
        preview += quesail::trText(QStringLiteral("-- 预览已截断，仅显示前 %1 条，共 %2 条语句。\n"))
                       .arg(kMaxPreviewStatements)
                       .arg(generatedStatements_.size());
    }
    sqlPreview_->setPlainText(preview);
    rollbackPreview_->setPlainText(generatedRollback_.rollbackScript);
    if (previewCollapsed_)
        togglePreviewCollapsed();
    statusLabel_->setText(quesail::trText(QStringLiteral("已生成 %1 条同步 SQL 语句与 %2 条逆向回滚语句"))
                              .arg(generatedStatements_.size())
                              .arg(generatedRollback_.rollbackStatements.size()));
    updateActionStates();
}

void SchemaComparePane::copySql() {
    if (generatedStatements_.isEmpty())
        return;
    QString fullSql;
    for (const QString &stmt : generatedStatements_)
        fullSql += stmt + QStringLiteral(";\n\n");
    QApplication::clipboard()->setText(fullSql);
    statusLabel_->setText(quesail::trText(QStringLiteral("已复制 %1 条同步 SQL 到剪贴板")).arg(generatedStatements_.size()));
}

void SchemaComparePane::exportSql() {
    if (generatedStatements_.isEmpty() || !lastTargetProfile_ || !lastSourceProfile_)
        return;

    const bool reverse = reverseDirectionCheck_->isChecked();
    const auto &destProfile = reverse ? *lastSourceProfile_ : *lastTargetProfile_;
    const QString &destSchema = reverse ? lastSourceSchema_ : lastTargetSchema_;
    const auto context = quesail::ui::exportContext(destProfile, destProfile.database, destSchema);

    const QString path = quesail::ui::chooseExportFile(
        this, QStringLiteral("导出同步 SQL"), context,
        QStringLiteral("结构同步"), QStringLiteral("SQL 脚本 (*.sql);;所有文件 (*)"));
    if (path.isEmpty())
        return;

    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        quesail::ui::MessageDialog::warning(this, QStringLiteral("导出同步 SQL 失败"),
                                            quesail::trText(QStringLiteral("无法写入文件：%1")).arg(file.errorString()));
        return;
    }

    for (const QString &stmt : generatedStatements_) {
        const QByteArray bytes = (stmt + QStringLiteral(";\n\n")).toUtf8();
        if (file.write(bytes) != bytes.size()) {
            file.cancelWriting();
            quesail::ui::MessageDialog::warning(this, QStringLiteral("导出同步 SQL 失败"),
                                                quesail::trText(QStringLiteral("写入文件失败：%1")).arg(file.errorString()));
            return;
        }
    }
    if (!file.commit()) {
        quesail::ui::MessageDialog::warning(this, QStringLiteral("导出同步 SQL 失败"),
                                            quesail::trText(QStringLiteral("保存文件失败：%1")).arg(file.errorString()));
        return;
    }

    statusLabel_->setText(quesail::trText(QStringLiteral("已导出同步 SQL 到：%1")).arg(QFileInfo(path).fileName()));
}

void SchemaComparePane::copyRollbackSql() {
    if (generatedRollback_.rollbackScript.trimmed().isEmpty())
        return;
    QApplication::clipboard()->setText(generatedRollback_.rollbackScript);
    statusLabel_->setText(quesail::trText(QStringLiteral("已复制逆向回滚脚本（%1 条回滚语句）到剪贴板"))
                              .arg(generatedRollback_.rollbackStatements.size()));
}

void SchemaComparePane::exportRollbackSql() {
    if (generatedRollback_.rollbackScript.trimmed().isEmpty() || !lastTargetProfile_ || !lastSourceProfile_)
        return;

    const bool reverse = reverseDirectionCheck_->isChecked();
    const auto &destProfile = reverse ? *lastSourceProfile_ : *lastTargetProfile_;
    const QString &destSchema = reverse ? lastSourceSchema_ : lastTargetSchema_;
    const auto context = quesail::ui::exportContext(destProfile, destProfile.database, destSchema);

    const QString path = quesail::ui::chooseExportFile(
        this, QStringLiteral("导出逆向回滚 SQL"), context,
        QStringLiteral("结构同步回滚"), QStringLiteral("SQL 脚本 (*.sql);;所有文件 (*)"));
    if (path.isEmpty())
        return;

    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        quesail::ui::MessageDialog::warning(this, QStringLiteral("导出逆向回滚 SQL 失败"),
                                            quesail::trText(QStringLiteral("无法写入文件：%1")).arg(file.errorString()));
        return;
    }
    const QByteArray bytes = generatedRollback_.rollbackScript.toUtf8();
    if (file.write(bytes) != bytes.size() || !file.commit()) {
        file.cancelWriting();
        quesail::ui::MessageDialog::warning(this, QStringLiteral("导出逆向回滚 SQL 失败"),
                                            quesail::trText(QStringLiteral("写入文件失败：%1")).arg(file.errorString()));
        return;
    }
    statusLabel_->setText(quesail::trText(QStringLiteral("已导出逆向回滚 SQL 到：%1")).arg(QFileInfo(path).fileName()));
}

void SchemaComparePane::exportChangeReport() {
    if (generatedStatements_.isEmpty() || !lastTargetProfile_ || !lastSourceProfile_)
        return;

    const bool reverse = reverseDirectionCheck_->isChecked();
    const auto &destProfile = reverse ? *lastSourceProfile_ : *lastTargetProfile_;
    const QString &destSchema = reverse ? lastSourceSchema_ : lastTargetSchema_;
    const auto context = quesail::ui::exportContext(destProfile, destProfile.database, destSchema);

    QString selectedFilter;
    const QString path = quesail::ui::chooseExportFile(
        this, QStringLiteral("导出结构变更审查报告"), context,
        QStringLiteral("结构变更审查报告"),
        QStringLiteral("HTML 变更审查报告 (*.html);;Markdown 变更审查报告 (*.md)"),
        &selectedFilter);
    if (path.isEmpty())
        return;

    ChangeReviewReportInput reportInput;
    reportInput.sourceLabel = lastSourceProfile_->name.isEmpty() ? lastSourceProfile_->database : lastSourceProfile_->name;
    reportInput.targetLabel = lastTargetProfile_->name.isEmpty() ? lastTargetProfile_->database : lastTargetProfile_->name;
    reportInput.sourceSchema = lastSourceSchema_;
    reportInput.targetSchema = lastTargetSchema_;
    reportInput.sourceDriver = lastSourceProfile_->driver;
    reportInput.targetDriver = lastTargetProfile_->driver;
    reportInput.targetEnvironment = destProfile.environment;
    reportInput.reverseDirection = reverse;
    reportInput.totalObjects = compareResult_.diffs.size();
    reportInput.onlyInSourceCount = compareResult_.onlyInSourceCount;
    reportInput.onlyInTargetCount = compareResult_.onlyInTargetCount;
    reportInput.modifiedCount = compareResult_.modifiedCount;
    reportInput.identicalCount = compareResult_.identicalCount;
    reportInput.selectedCount = objectModel_->checkedCount();
    reportInput.forwardStatements = generatedStatements_;
    reportInput.rollbackPlan = generatedRollback_;
    reportInput.generatedAtIso = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);

    const bool isMarkdown = path.endsWith(QStringLiteral(".md"), Qt::CaseInsensitive) ||
                            selectedFilter.contains(QStringLiteral("Markdown"), Qt::CaseInsensitive);
    const QString content = isMarkdown
                                ? formatChangeReviewMarkdown(reportInput)
                                : formatChangeReviewHtml(reportInput);

    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        quesail::ui::MessageDialog::warning(this, QStringLiteral("导出变更审查报告失败"),
                                            quesail::trText(QStringLiteral("无法写入文件：%1")).arg(file.errorString()));
        return;
    }
    const QByteArray bytes = content.toUtf8();
    if (file.write(bytes) != bytes.size() || !file.commit()) {
        file.cancelWriting();
        quesail::ui::MessageDialog::warning(this, QStringLiteral("导出变更审查报告失败"),
                                            quesail::trText(QStringLiteral("写入文件失败：%1")).arg(file.errorString()));
        return;
    }
    statusLabel_->setText(quesail::trText(QStringLiteral("已导出变更审查报告到：%1")).arg(QFileInfo(path).fileName()));
}

void SchemaComparePane::executeSyncSql() {
    if (busy_ || externalBusy_ || !lastTargetProfile_ || !lastSourceProfile_)
        return;

    if (generatedStatements_.isEmpty())
        generateSyncSql();
    if (generatedStatements_.isEmpty())
        return;

    const bool reverse = reverseDirectionCheck_->isChecked();
    const QString destId = reverse ? lastSourceProfile_->id : lastTargetProfile_->id;
    const QString destSchema = reverse ? lastSourceSchema_ : lastTargetSchema_;

    const auto destProfile = authenticateProfile(destId);
    if (!destProfile) {
        statusLabel_->setText(QStringLiteral("已取消目标连接认证"));
        return;
    }
    if (destProfile->readOnly) {
        quesail::ui::MessageDialog::warning(this, QStringLiteral("执行同步"),
                                            QStringLiteral("目标连接为只读模式，无法执行结构同步。"));
        return;
    }

    bool hasDrops = false;
    for (const QString &stmt : generatedStatements_) {
        const QString trimmed = stmt.trimmed();
        if (trimmed.startsWith(QStringLiteral("DROP "), Qt::CaseInsensitive)) {
            hasDrops = true;
            break;
        }
    }

    const QString destName = (destProfile->name.isEmpty() ? destProfile->database : destProfile->name) +
                             (destSchema.isEmpty() ? QString() : QStringLiteral(" · %1").arg(destSchema));
    QString confirmText = quesail::trText(QStringLiteral("即将在目标库「%1」上执行 %2 条 DDL 同步语句。"))
                              .arg(destName)
                              .arg(generatedStatements_.size());
    if (hasDrops)
        confirmText += QStringLiteral("\n注意：脚本包含 DROP 语句，可能导致表或视图及其数据被永久删除。");
    confirmText += QStringLiteral("\n\n确认继续执行同步吗？");

    const auto answer = quesail::ui::MessageDialog::question(
        this, QStringLiteral("确认执行同步"), confirmText,
        QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
    if (answer != QMessageBox::Yes)
        return;

    busy_ = true;
    activeCancel_ = quesail::cancellation();
    const auto cancel = activeCancel_;
    const QStringList statements = generatedStatements_;
    const bool continueOnError = continueOnErrorCheck_ && continueOnErrorCheck_->isChecked();
    statusLabel_->setText(QStringLiteral("正在执行结构同步"));
    updateActionStates();

    auto out = std::make_shared<quesail::SchemaSyncApplyResult>();
    auto *thread = quesail::ui::createGuardedThread(
        "schema-compare",
        [profile = *destProfile, statements, cancel, continueOnError, out] {
            *out = quesail::applySchemaSyncSql(profile, statements, cancel, continueOnError);
        },
        [out](const QString &err) { out->error = err; });
    activeThread_ = thread;

    connect(thread, &QThread::finished, this, [this, out, continueOnError] {
        busy_ = false;
        activeCancel_.reset();
        activeThread_.clear();
        updateActionStates();

        if (out->cancelled) {
            statusLabel_->setText(quesail::trText(QStringLiteral("同步已取消（已执行 %1 条%2）"))
                                      .arg(out->appliedStatements)
                                      .arg(out->rolledBack ? QStringLiteral("，事务已回滚") : QString()));
            return;
        }
        if (continueOnError && out->failedStatements > 0) {
            statusLabel_->setText(quesail::trText(QStringLiteral("同步完成（成功 %1 条，跳过失败 %2 条）"))
                                      .arg(out->appliedStatements)
                                      .arg(out->failedStatements));
            QStringList details;
            const int previewLimit = qMin<int>(8, out->statementErrors.size());
            for (int i = 0; i < previewLimit; ++i) {
                const auto &err = out->statementErrors.at(i);
                details << QStringLiteral("#%1: %2").arg(err.index + 1).arg(err.error);
            }
            if (out->statementErrors.size() > previewLimit) {
                details << quesail::trText(QStringLiteral("另有 %1 条报错未展开")).arg(out->statementErrors.size() - previewLimit);
            }
            quesail::ui::MessageDialog::warning(
                this, QStringLiteral("执行同步完成（含跳过报错）"),
                QStringLiteral("%1\n\n%2").arg(out->error, details.join(QLatin1Char('\n'))));
            return;
        }
        if (!out->error.isEmpty()) {
            statusLabel_->setText(quesail::trText(QStringLiteral("同步失败（已执行 %1 条）")).arg(out->appliedStatements));
            quesail::ui::MessageDialog::warning(
                this, QStringLiteral("执行同步失败"),
                quesail::trText(QStringLiteral("%1\n已执行语句：%2 条；事务状态：%3"))
                    .arg(out->error)
                    .arg(out->appliedStatements)
                    .arg(out->rolledBack ? QStringLiteral("已回滚") : QStringLiteral("未回滚")));
            return;
        }

        statusLabel_->setText(quesail::trText(QStringLiteral("同步完成：已成功执行 %1 条 DDL 语句")).arg(out->appliedStatements));
        quesail::ui::MessageDialog::information(
            this, QStringLiteral("同步完成"),
            quesail::trText(QStringLiteral("已成功执行 %1 条同步语句。可点击“开始比对”刷新结构差异。")).arg(out->appliedStatements));
    });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->setStackSize(quesail::sql::compiler::workerStackBytes);
    thread->start();
}

void SchemaComparePane::togglePreviewCollapsed() {
    previewCollapsed_ = !previewCollapsed_;
    previewTabs_->setVisible(!previewCollapsed_);
    togglePreviewButton_->setText(previewCollapsed_ ? QStringLiteral("展开预览") : QStringLiteral("收起预览"));
    if (previewCollapsed_) {
        previewCard_->setMaximumHeight(previewCard_->sizeHint().height());
    } else {
        previewCard_->setMaximumHeight(QWIDGETSIZE_MAX);
        mainSplitter_->setSizes({420, 220});
    }
}

void SchemaComparePane::applyThemeStyles() {
    const QString pillCss = filterButtonStyle();
    for (auto *btn : {filterAllButton_, filterOnlySourceButton_, filterOnlyTargetButton_,
                      filterModifiedButton_, filterIdenticalButton_}) {
        if (btn)
            btn->setStyleSheet(pillCss);
    }
}

void SchemaComparePane::updateFilterControls() {
    const int total = compareResult_.diffs.size();
    filterAllButton_->setText(quesail::trText(QStringLiteral("全部 (%1)")).arg(total));
    filterOnlySourceButton_->setText(quesail::trText(QStringLiteral("仅源端 (%1)")).arg(compareResult_.onlyInSourceCount));
    filterOnlyTargetButton_->setText(quesail::trText(QStringLiteral("仅目标 (%1)")).arg(compareResult_.onlyInTargetCount));
    filterModifiedButton_->setText(quesail::trText(QStringLiteral("有差异 (%1)")).arg(compareResult_.modifiedCount));
    filterIdenticalButton_->setText(quesail::trText(QStringLiteral("一致 (%1)")).arg(compareResult_.identicalCount));

    onlySourceBadge_->setText(quesail::trText(QStringLiteral("新增 %1")).arg(compareResult_.onlyInSourceCount));
    onlyTargetBadge_->setText(quesail::trText(QStringLiteral("删除 %1")).arg(compareResult_.onlyInTargetCount));
    modifiedBadge_->setText(quesail::trText(QStringLiteral("修改 %1")).arg(compareResult_.modifiedCount));
    identicalBadge_->setText(quesail::trText(QStringLiteral("一致 %1")).arg(compareResult_.identicalCount));
}

void SchemaComparePane::updateActionStates() {
    const bool locked = busy_ || externalBusy_;
    const bool hasEndpoints = !currentProfileId(Side::Source).isEmpty() && !currentProfileId(Side::Target).isEmpty();
    const bool hasChecked = objectModel_->checkedCount() > 0;
    const bool hasSql = !generatedStatements_.isEmpty();
    const bool hasRollback = !generatedRollback_.rollbackScript.trimmed().isEmpty();
    const bool hasVisibleDiffs = objectModel_->rowCount() > 0 && currentFilter_ != DiffFilter::Identical;

    sourceConnSelect_->setEnabled(!locked);
    sourceSchemaInput_->setEnabled(!locked);
    swapButton_->setEnabled(!locked && hasEndpoints);
    targetConnSelect_->setEnabled(!locked);
    targetSchemaInput_->setEnabled(!locked);
    ignoreCommentsCheck_->setEnabled(!locked);
    ignoreTableOptionsCheck_->setEnabled(!locked);
    caseInsensitiveCheck_->setEnabled(!locked);
    detectRenamesCheck_->setEnabled(!locked);

    compareButton_->setEnabled(!locked && hasEndpoints);
    stopButton_->setEnabled(busy_);

    selectAllButton_->setEnabled(!locked && hasVisibleDiffs);
    deselectAllButton_->setEnabled(!locked && hasVisibleDiffs);
    reverseDirectionCheck_->setEnabled(!locked);
    generateSqlButton_->setEnabled(!locked && hasChecked);
    copySqlButton_->setEnabled(!locked && hasSql);
    exportSqlButton_->setEnabled(!locked && hasSql);
    copyRollbackButton_->setEnabled(!locked && hasRollback);
    exportRollbackButton_->setEnabled(!locked && hasRollback);
    exportReportButton_->setEnabled(!locked && hasSql);
    applySyncButton_->setEnabled(!locked && (hasSql || hasChecked));
}

bool SchemaComparePane::defaultCheckedForDiff(quesail::SchemaDiffKind kind) {
    return kind == quesail::SchemaDiffKind::OnlyInSource ||
           kind == quesail::SchemaDiffKind::Modified;
}

SchemaComparePane::SyncRollbackPlan SchemaComparePane::buildRollbackPlan(
    const quesail::ConnectionProfile &destProfile,
    const quesail::SchemaCompareResult &result,
    const QStringList &selectedObjects,
    const QStringList &forwardStatements,
    bool reverseDirection,
    const QString &destSchemaOverride) {
    SyncRollbackPlan plan;
    if (selectedObjects.isEmpty() && forwardStatements.isEmpty())
        return plan;

    const QString rawSchema = !destSchemaOverride.trimmed().isEmpty()
                                  ? destSchemaOverride.trimmed()
                                  : (reverseDirection ? result.sourceSchema : result.targetSchema);
    const QString destSchema = effectiveSchemaForCompareDest(destProfile, rawSchema);

    if (!forwardStatements.isEmpty()) {
        const QString fullForward = joinSqlStatementsWithSemicolon(forwardStatements);
        const auto policyEval = quesail::evaluateSqlPolicy(
            destProfile.driver, destProfile.environment, fullForward,
            quesail::defaultEnterpriseSqlPolicyRuleSet());
        if (!policyEval.violations.isEmpty()) {
            appendUniqueWarning(plan.riskWarnings, policyEval.summary);
            const int maxPolicyNotes = qMin(policyEval.violations.size(), 10);
            for (int i = 0; i < maxPolicyNotes; ++i) {
                const auto &v = policyEval.violations.at(i);
                appendUniqueWarning(plan.riskWarnings,
                                    quesail::trText(QStringLiteral("策略预检 [%1]: %2"))
                                        .arg(v.ruleId, v.reason));
            }
        }

        const int stmtLimit = qMin(forwardStatements.size(), 500);
        for (int i = 0; i < stmtLimit; ++i) {
            const QString &stmt = forwardStatements.at(i);
            const auto prePlan = quesail::buildPreChangeRollbackPlan(destProfile.driver, destSchema, stmt);
            if (prePlan.supported) {
                if (!prePlan.snapshotBackupSql.trimmed().isEmpty() &&
                    !plan.preChangeBackupStatements.contains(prePlan.snapshotBackupSql.trimmed())) {
                    plan.preChangeBackupStatements.append(prePlan.snapshotBackupSql.trimmed());
                }
                if (!prePlan.reversible)
                    plan.hasIrreversibleDrops = true;
                if (prePlan.operation == QLatin1String("DROP TABLE") &&
                    !prePlan.rollbackSql.trimmed().isEmpty() &&
                    !plan.dataRestoreStatements.contains(prePlan.rollbackSql.trimmed())) {
                    plan.dataRestoreStatements.append(prePlan.rollbackSql.trimmed());
                }
                for (const QString &w : prePlan.warnings)
                    appendUniqueWarning(plan.riskWarnings, w);
            }
            const QString upperStmt = stmt.trimmed().toUpper();
            if (upperStmt.contains(QStringLiteral("DROP COLUMN"))) {
                plan.hasIrreversibleDrops = true;
                appendUniqueWarning(plan.riskWarnings,
                                    quesail::trText(QStringLiteral("正向脚本包含 DROP COLUMN 操作，回滚可恢复列定义但无法自动找回已删除列的历史数据，请提前备份。")));
            }
        }
    }

    QSet<QString> selectedSet;
    for (const QString &s : selectedObjects)
        selectedSet.insert(s);

    quesail::SchemaCompareResult inverseResult;
    inverseResult.sourceSchema = destSchema;
    inverseResult.targetSchema = destSchema;
    inverseResult.options = result.options;
    QStringList inverseSelected;

    for (const auto &diff : result.diffs) {
        if (diff.kind == quesail::SchemaDiffKind::Identical)
            continue;
        const bool isSelected = selectedSet.contains(diff.objectName) ||
                                (!diff.sourceMatchedName.isEmpty() && selectedSet.contains(diff.sourceMatchedName));
        if (!isSelected)
            continue;

        quesail::SchemaDiffKind forwardKind = diff.kind;
        if (reverseDirection) {
            if (diff.kind == quesail::SchemaDiffKind::OnlyInSource)
                forwardKind = quesail::SchemaDiffKind::OnlyInTarget;
            else if (diff.kind == quesail::SchemaDiffKind::OnlyInTarget)
                forwardKind = quesail::SchemaDiffKind::OnlyInSource;
        }

        const auto origBefore = reverseDirection ? diff.sourceTable : diff.targetTable;
        const auto origDesired = reverseDirection ? diff.targetTable : diff.sourceTable;

        quesail::SchemaObjectDiff inv = diff;
        inv.sourceSchema = destSchema;
        inv.targetSchema = destSchema;
        inv.sourceTable.reset();
        inv.targetTable.reset();
        if (origBefore) {
            quesail::TableDefinition aligned = *origBefore;
            alignTableNodeForDest(aligned, destProfile, destSchema, diff.objectKind);
            inv.sourceTable = std::move(aligned);
        }
        if (origDesired) {
            quesail::TableDefinition aligned = *origDesired;
            alignTableNodeForDest(aligned, destProfile, destSchema, diff.objectKind);
            inv.targetTable = std::move(aligned);
        }

        if (forwardKind == quesail::SchemaDiffKind::OnlyInSource) {
            inv.kind = quesail::SchemaDiffKind::OnlyInTarget;
            if (inv.targetTable)
                inv.objectName = inv.targetTable->node.object;
            inv.sourceMatchedName.clear();
        } else if (forwardKind == quesail::SchemaDiffKind::OnlyInTarget) {
            inv.kind = quesail::SchemaDiffKind::OnlyInSource;
            if (inv.sourceTable)
                inv.objectName = inv.sourceTable->node.object;
            inv.sourceMatchedName.clear();
        } else {
            inv.kind = quesail::SchemaDiffKind::Modified;
            if (!diff.sourceMatchedName.isEmpty() && inv.sourceTable && inv.targetTable) {
                inv.objectName = inv.sourceTable->node.object;
                inv.sourceMatchedName = inv.targetTable->node.object;
            }
        }

        inverseSelected.append(inv.objectName);
        inverseResult.diffs.append(std::move(inv));
    }

    if (!inverseResult.diffs.isEmpty() && !inverseSelected.isEmpty()) {
        try {
            plan.rollbackStatements = quesail::generateSchemaSyncSql(
                destProfile, inverseResult, inverseSelected, false);
        } catch (const std::exception &e) {
            appendUniqueWarning(plan.riskWarnings,
                                quesail::trText(QStringLiteral("生成部分逆向回滚 DDL 时出现警告：%1"))
                                    .arg(QString::fromUtf8(e.what())));
        }
    }

    QStringList scriptParts;
    scriptParts << QStringLiteral("-- ======================================================================");
    scriptParts << QStringLiteral("-- Quesail 结构同步逆向回滚脚本");
    scriptParts << quesail::trText(QStringLiteral("-- 目标库: %1 | 逆向回滚语句: %2 条 | 变更前快照语句: %3 条"))
                       .arg(quesail::databaseKindName(destProfile.driver))
                       .arg(plan.rollbackStatements.size())
                       .arg(plan.preChangeBackupStatements.size());
    scriptParts << QStringLiteral("-- ======================================================================");

    if (!plan.riskWarnings.isEmpty()) {
        scriptParts << QStringLiteral("");
        scriptParts << QStringLiteral("-- [风险提示]");
        for (const QString &w : plan.riskWarnings)
            scriptParts << QStringLiteral("--   * %1").arg(w);
    }

    if (!plan.preChangeBackupStatements.isEmpty()) {
        scriptParts << QStringLiteral("");
        scriptParts << QStringLiteral("-- [阶段 1: 变更前快照备份 SQL（请在执行正向 DROP / 高危操作前单独执行）]");
        for (const QString &bk : plan.preChangeBackupStatements)
            scriptParts << bk;
    }

    if (!plan.rollbackStatements.isEmpty()) {
        scriptParts << QStringLiteral("");
        scriptParts << QStringLiteral("-- [阶段 2: 逆向结构回滚 DDL]");
        for (const QString &stmt : plan.rollbackStatements) {
            QString s = stmt.trimmed();
            if (!s.isEmpty()) {
                if (!s.endsWith(QLatin1Char(';')))
                    s.append(QLatin1Char(';'));
                scriptParts << s;
            }
        }
    } else {
        scriptParts << QStringLiteral("");
        scriptParts << QStringLiteral("-- (未生成可执行的逆向 DDL 语句)");
    }

    if (!plan.dataRestoreStatements.isEmpty()) {
        scriptParts << QStringLiteral("");
        scriptParts << QStringLiteral("-- [阶段 3: 被删除表数据快照回填 SQL（基于阶段 1 快照恢复行数据）]");
        for (const QString &rs : plan.dataRestoreStatements)
            scriptParts << rs;
    }

    plan.rollbackScript = scriptParts.join(QLatin1Char('\n'));
    return plan;
}

QString SchemaComparePane::formatChangeReviewMarkdown(const ChangeReviewReportInput &input) {
    const QString ts = input.generatedAtIso.trimmed().isEmpty()
                           ? QDateTime::currentDateTimeUtc().toString(Qt::ISODate)
                           : input.generatedAtIso.trimmed();
    const QString directionText = input.reverseDirection
                                      ? quesail::trText(QStringLiteral("反向同步（目标 → 源端）"))
                                      : quesail::trText(QStringLiteral("正向同步（源端 → 目标）"));
    const QString srcDesc = QStringLiteral("%1 (%2 / %3)")
                                .arg(input.sourceLabel.isEmpty() ? QStringLiteral("-") : input.sourceLabel,
                                     quesail::databaseKindName(input.sourceDriver),
                                     input.sourceSchema.isEmpty() ? QStringLiteral("-") : input.sourceSchema);
    const QString dstDesc = QStringLiteral("%1 (%2 / %3 · %4)")
                                .arg(input.targetLabel.isEmpty() ? QStringLiteral("-") : input.targetLabel,
                                     quesail::databaseKindName(input.targetDriver),
                                     input.targetSchema.isEmpty() ? QStringLiteral("-") : input.targetSchema,
                                     quesail::connectionEnvironmentLabel(input.targetEnvironment));

    QStringList md;
    md << QStringLiteral("# %1").arg(quesail::trText(QStringLiteral("结构变更审查报告")));
    md << QStringLiteral("");
    md << quesail::trText(QStringLiteral("- **生成时间 (UTC)**: %1")).arg(ts);
    md << quesail::trText(QStringLiteral("- **同步方向**: %1")).arg(directionText);
    md << quesail::trText(QStringLiteral("- **源端**: %1")).arg(srcDesc);
    md << quesail::trText(QStringLiteral("- **目标端**: %1")).arg(dstDesc);
    md << QStringLiteral("");
    md << QStringLiteral("## %1").arg(quesail::trText(QStringLiteral("差异统计")));
    md << QStringLiteral("");
    md << quesail::trText(QStringLiteral("| 指标 | 数量 |"));
    md << QStringLiteral("| --- | ---: |");
    md << quesail::trText(QStringLiteral("| 比对对象总数 | %1 |")).arg(input.totalObjects);
    md << quesail::trText(QStringLiteral("| 仅源端（新增） | %1 |")).arg(input.onlyInSourceCount);
    md << quesail::trText(QStringLiteral("| 仅目标（删除） | %1 |")).arg(input.onlyInTargetCount);
    md << quesail::trText(QStringLiteral("| 有差异（修改） | %1 |")).arg(input.modifiedCount);
    md << quesail::trText(QStringLiteral("| 完全一致 | %1 |")).arg(input.identicalCount);
    md << quesail::trText(QStringLiteral("| 本次勾选同步对象 | %1 |")).arg(input.selectedCount);
    md << QStringLiteral("");

    md << QStringLiteral("## %1").arg(quesail::trText(QStringLiteral("风险告警与策略预检")));
    md << QStringLiteral("");
    if (input.rollbackPlan.riskWarnings.isEmpty()) {
        md << quesail::trText(QStringLiteral("- 未检测到高危策略告警。"));
    } else {
        for (const QString &w : input.rollbackPlan.riskWarnings)
            md << QStringLiteral("- %1").arg(w);
    }
    md << QStringLiteral("");

    if (!input.rollbackPlan.preChangeBackupStatements.isEmpty()) {
        md << QStringLiteral("## %1").arg(quesail::trText(QStringLiteral("变更前快照备份 SQL")));
        md << QStringLiteral("");
        md << QStringLiteral("```sql");
        md << input.rollbackPlan.preChangeBackupStatements.join(QStringLiteral("\n"));
        md << QStringLiteral("```");
        md << QStringLiteral("");
    }

    md << QStringLiteral("## %1").arg(quesail::trText(QStringLiteral("正向同步 SQL（%1 条）")).arg(input.forwardStatements.size()));
    md << QStringLiteral("");
    md << QStringLiteral("```sql");
    const QString fwdSql = joinSqlStatementsWithSemicolon(input.forwardStatements, kMaxPreviewStatements);
    md << (fwdSql.isEmpty() ? quesail::trText(QStringLiteral("-- 无正向同步语句")) : fwdSql);
    md << QStringLiteral("```");
    md << QStringLiteral("");

    md << QStringLiteral("## %1").arg(quesail::trText(QStringLiteral("逆向回滚 SQL（%1 条）")).arg(input.rollbackPlan.rollbackStatements.size()));
    md << QStringLiteral("");
    md << QStringLiteral("```sql");
    md << (input.rollbackPlan.rollbackScript.trimmed().isEmpty()
               ? quesail::trText(QStringLiteral("-- 无逆向回滚语句"))
               : input.rollbackPlan.rollbackScript.trimmed());
    md << QStringLiteral("```");
    return md.join(QLatin1Char('\n')) + QLatin1Char('\n');
}

QString SchemaComparePane::formatChangeReviewHtml(const ChangeReviewReportInput &input) {
    const auto theme = quesail::activeThemeSpec();
    const auto &c = theme.colors;
    const auto &e = theme.editor;
    const QString ts = input.generatedAtIso.trimmed().isEmpty()
                           ? QDateTime::currentDateTimeUtc().toString(Qt::ISODate)
                           : input.generatedAtIso.trimmed();
    const QString directionText = input.reverseDirection
                                      ? quesail::trText(QStringLiteral("反向同步（目标 → 源端）"))
                                      : quesail::trText(QStringLiteral("正向同步（源端 → 目标）"));
    const QString srcDesc = QStringLiteral("%1 (%2 / %3)")
                                .arg(input.sourceLabel.isEmpty() ? QStringLiteral("-") : input.sourceLabel,
                                     quesail::databaseKindName(input.sourceDriver),
                                     input.sourceSchema.isEmpty() ? QStringLiteral("-") : input.sourceSchema);
    const QString dstDesc = QStringLiteral("%1 (%2 / %3 · %4)")
                                .arg(input.targetLabel.isEmpty() ? QStringLiteral("-") : input.targetLabel,
                                     quesail::databaseKindName(input.targetDriver),
                                     input.targetSchema.isEmpty() ? QStringLiteral("-") : input.targetSchema,
                                     quesail::connectionEnvironmentLabel(input.targetEnvironment));

    QString warningsHtml;
    if (input.rollbackPlan.riskWarnings.isEmpty()) {
        warningsHtml = QStringLiteral("<li class=\"ok\">%1</li>")
                           .arg(quesail::trText(QStringLiteral("未检测到高危策略告警。")).toHtmlEscaped());
    } else {
        for (const QString &w : input.rollbackPlan.riskWarnings)
            warningsHtml += QStringLiteral("<li class=\"warn\">%1</li>").arg(w.toHtmlEscaped());
    }

    const QString fwdSql = joinSqlStatementsWithSemicolon(input.forwardStatements, kMaxPreviewStatements);
    const QString rbSql = input.rollbackPlan.rollbackScript.trimmed();

    QString styleCss = QStringLiteral(
        "body{font-family:-apple-system,BlinkMacSystemFont,'Segoe UI',sans-serif;margin:24px;background:%1;color:%2;line-height:1.5;}"
        "h1,h2{color:%2;margin-top:20px;}section{background:%3;border:1px solid %4;border-radius:8px;padding:14px 16px;margin-bottom:14px;}"
        ".meta{color:%5;font-size:13px;}table{border-collapse:collapse;width:100%%;margin-top:8px;}")
        .arg(c.bgCanvas, c.textPrimary, c.bgSurface, c.border, c.textSecondary);
    styleCss += QStringLiteral(
        "th,td{border:1px solid %1;padding:6px 10px;text-align:left;font-size:13px;}th{background:%2;}"
        "pre{background:%3;color:%4;border:1px solid %1;border-radius:6px;padding:12px;overflow-x:auto;font-size:12px;}"
        ".warn{color:%5;}.ok{color:%6;}")
        .arg(c.border, c.bgSubtle, e.background, e.foreground, c.warning, c.success);

    auto statRow = [](const QString &label, int value) {
        return QStringLiteral("<tr><td>%1</td><td>%2</td></tr>")
            .arg(label.toHtmlEscaped(), QString::number(value));
    };

    QStringList html;
    html << QStringLiteral("<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>%1</title><style>%2</style></head><body>")
                .arg(quesail::trText(QStringLiteral("结构变更审查报告")).toHtmlEscaped(), styleCss);
    html << QStringLiteral("<h1>%1</h1>")
                .arg(quesail::trText(QStringLiteral("结构变更审查报告")).toHtmlEscaped());
    html << QStringLiteral("<section><p class=\"meta\">%1: %2<br>%3: %4<br>%5: %6<br>%7: %8</p></section>")
                .arg(quesail::trText(QStringLiteral("生成时间 (UTC)")).toHtmlEscaped(), ts.toHtmlEscaped(),
                     quesail::trText(QStringLiteral("同步方向")).toHtmlEscaped(), directionText.toHtmlEscaped(),
                     quesail::trText(QStringLiteral("源端")).toHtmlEscaped(), srcDesc.toHtmlEscaped(),
                     quesail::trText(QStringLiteral("目标端")).toHtmlEscaped(), dstDesc.toHtmlEscaped());
    html << QStringLiteral("<section><h2>%1</h2><table><tr><th>%2</th><th>%3</th></tr>%4%5%6%7%8%9</table></section>")
                .arg(quesail::trText(QStringLiteral("差异统计")).toHtmlEscaped(),
                     quesail::trText(QStringLiteral("指标")).toHtmlEscaped(),
                     quesail::trText(QStringLiteral("数量")).toHtmlEscaped(),
                     statRow(quesail::trText(QStringLiteral("比对对象总数")), input.totalObjects),
                     statRow(quesail::trText(QStringLiteral("仅源端（新增）")), input.onlyInSourceCount),
                     statRow(quesail::trText(QStringLiteral("仅目标（删除）")), input.onlyInTargetCount),
                     statRow(quesail::trText(QStringLiteral("有差异（修改）")), input.modifiedCount),
                     statRow(quesail::trText(QStringLiteral("完全一致")), input.identicalCount),
                     statRow(quesail::trText(QStringLiteral("本次勾选同步对象")), input.selectedCount));
    html << QStringLiteral("<section><h2>%1</h2><ul>%2</ul></section>")
                .arg(quesail::trText(QStringLiteral("风险告警与策略预检")).toHtmlEscaped(), warningsHtml);
    if (!input.rollbackPlan.preChangeBackupStatements.isEmpty()) {
        html << QStringLiteral("<section><h2>%1</h2><pre>%2</pre></section>")
                    .arg(quesail::trText(QStringLiteral("变更前快照备份 SQL")).toHtmlEscaped(),
                         input.rollbackPlan.preChangeBackupStatements.join(QStringLiteral("\n")).toHtmlEscaped());
    }
    html << QStringLiteral("<section><h2>%1</h2><pre>%2</pre></section>")
                .arg(quesail::trText(QStringLiteral("正向同步 SQL（%1 条）")).arg(input.forwardStatements.size()).toHtmlEscaped(),
                     (fwdSql.isEmpty() ? quesail::trText(QStringLiteral("-- 无正向同步语句")) : fwdSql).toHtmlEscaped());
    html << QStringLiteral("<section><h2>%1</h2><pre>%2</pre></section>")
                .arg(quesail::trText(QStringLiteral("逆向回滚 SQL（%1 条）")).arg(input.rollbackPlan.rollbackStatements.size()).toHtmlEscaped(),
                     (rbSql.isEmpty() ? quesail::trText(QStringLiteral("-- 无逆向回滚语句")) : rbSql).toHtmlEscaped());
    html << QStringLiteral("</body></html>");
    return html.join(QLatin1Char('\n'));
}
