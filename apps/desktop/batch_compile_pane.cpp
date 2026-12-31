#include "batch_compile_pane.hpp"

#include "background_job.hpp"
#include "batch_compile_controls.hpp"
#include "compile_error_locator.hpp"
#include "components.hpp"
#include "object_list_filter.hpp"
#include "search_highlights.hpp"
#include "quesail/catalog.hpp"
#include "quesail/i18n.hpp"
#include "quesail/object_management.hpp"
#include "quesail/ui_theme.hpp"
#include "quick_action_icons.hpp"

#include <QAbstractTableModel>
#include <QApplication>
#include <QClipboard>
#include <QFontDatabase>
#include <QFrame>
#include <QHeaderView>
#include <QHBoxLayout>
#include <QItemSelectionModel>
#include <QLabel>
#include <QMetaObject>
#include <QPlainTextEdit>
#include <QSignalBlocker>
#include <QSplitter>
#include <QTableView>
#include <QVBoxLayout>
#include <algorithm>

namespace {
using CompileRow = quesail::ui::BatchCompileRow;
inline QString statusDisplayText(const CompileRow &row) {
    return quesail::ui::batchCompileStatusDisplayText(row);
}
inline QString firstLineSummary(const CompileRow &row) {
    return quesail::ui::batchCompileFirstLineSummary(row);
}
using NamespaceCaps = quesail::ui::BatchCompileNamespaceCaps;
inline NamespaceCaps namespaceCapsForDriver(quesail::DatabaseKind driver) {
    return quesail::ui::batchCompileNamespaceCapsForDriver(driver);
}
} // namespace

class BatchCompilePane::ObjectModel final : public QAbstractTableModel {
public:
    explicit ObjectModel(QObject *parent = nullptr) : QAbstractTableModel(parent) {}

    int rowCount(const QModelIndex &parent = QModelIndex()) const override {
        return parent.isValid() ? 0 : visible_.size();
    }

    int columnCount(const QModelIndex &parent = QModelIndex()) const override {
        return parent.isValid() ? 0 : 7;
    }

    QVariant headerData(int section, Qt::Orientation orientation, int role) const override {
        if (orientation != Qt::Horizontal || role != Qt::DisplayRole)
            return {};
        switch (section) {
        case 0: return quesail::trText(QStringLiteral("对象名称"));
        case 1: return quesail::trText(QStringLiteral("类型"));
        case 2: return quesail::trText(QStringLiteral("数据库"));
        case 3: return quesail::trText(QStringLiteral("Schema"));
        case 4: return quesail::trText(QStringLiteral("状态"));
        case 5: return quesail::trText(QStringLiteral("耗时"));
        case 6: return quesail::trText(QStringLiteral("结果 / 摘要"));
        default: return {};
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

    QVariant data(const QModelIndex &index, int role) const override {
        if (!index.isValid() || index.row() < 0 || index.row() >= visible_.size())
            return {};
        const CompileRow &row = rows_.at(visible_.at(index.row()));
        const auto themeSpec = quesail::activeThemeSpec();

        if (role == Qt::CheckStateRole && index.column() == 0)
            return row.checked ? Qt::Checked : Qt::Unchecked;

        if (role == Qt::DecorationRole && index.column() == 0) {
            const QIcon base = quesail::ui::objectIcon(row.node.kind);
            return row.health == quesail::CatalogObjectHealth::Normal
                ? base
                : quesail::ui::decorateIconWithHealthBadge(base, row.health, themeSpec);
        }

        if (role == Qt::ForegroundRole && index.column() == 4) {
            if (row.compiling)
                return QColor(themeSpec.colors.accentText);
            if (row.attempted && !row.succeeded)
                return QColor(themeSpec.colors.danger);
            if (row.attempted && row.succeeded)
                return QColor(themeSpec.colors.success);
            if (row.health == quesail::CatalogObjectHealth::Invalid)
                return QColor(themeSpec.colors.danger);
            if (row.health == quesail::CatalogObjectHealth::Warning)
                return QColor(themeSpec.colors.warning);
            return QColor(themeSpec.colors.success);
        }

        if (role == Qt::TextAlignmentRole && index.column() == 5)
            return QVariant::fromValue(Qt::AlignRight | Qt::AlignVCenter);

        if (role == Qt::DisplayRole) {
            switch (index.column()) {
            case 0: return row.node.name;
            case 1: return quesail::trText(quesail::catalogObjectTypeName(row.node.kind));
            case 2: return row.node.database;
            case 3: return row.node.schema;
            case 4: return statusDisplayText(row);
            case 5: return row.elapsedMs >= 0 ? quesail::trText(QStringLiteral("%1 ms")).arg(row.elapsedMs) : QString();
            case 6: return firstLineSummary(row);
            default: return {};
            }
        }

        if (role == quesail::ui::searchMatchMutedRole) return index.row() >= matchedCount_;
        if (role == Qt::ToolTipRole) {
            const QString tip = !row.error.isEmpty() ? row.error : row.diagnostics;
            return tip.isEmpty() ? row.node.detail : tip;
        }
        return {};
    }

    bool setData(const QModelIndex &index, const QVariant &value, int role) override {
        if (!index.isValid() || index.column() != 0 || role != Qt::CheckStateRole ||
            index.row() < 0 || index.row() >= visible_.size())
            return false;
        const int srcIdx = visible_.at(index.row());
        const bool next = (value.toInt() == Qt::Checked);
        if (rows_[srcIdx].checked == next)
            return false;
        rows_[srcIdx].checked = next;
        emit dataChanged(index, index, {Qt::CheckStateRole});
        return true;
    }

    void setEntries(const QVector<quesail::CompilableObjectEntry> &entries) {
        beginResetModel();
        rows_.clear();
        rows_.reserve(entries.size());
        for (const auto &entry : entries) {
            CompileRow row;
            row.node = entry.node;
            row.objectType = entry.objectType;
            row.status = entry.status;
            row.health = quesail::catalogObjectHealth(entry.node);
            row.checked = (row.health != quesail::CatalogObjectHealth::Normal);
            rows_.push_back(std::move(row));
        }
        rebuildVisible();
        endResetModel();
    }

    void applyFilter(StatusFilter statusFilter, const QString &kindFilter, const QString &keyword, bool onlyShowMatches = true) {
        beginResetModel(); statusFilter_ = statusFilter; kindFilter_ = kindFilter; keyword_ = keyword.trimmed(); onlyShowMatches_ = onlyShowMatches; rebuildVisible(); endResetModel();
    }

    void setVisibleChecked(bool checked) {
        if (visible_.isEmpty())
            return;
        for (int idx : visible_)
            rows_[idx].checked = checked;
        emit dataChanged(index(0, 0), index(visible_.size() - 1, 0), {Qt::CheckStateRole});
    }

    void setRowsCheckedByNodes(const QVector<quesail::CatalogNode> &targets, bool checked) {
        for (int v = 0; v < visible_.size(); ++v) {
            CompileRow &r = rows_[visible_.at(v)];
            const bool match = std::any_of(targets.cbegin(), targets.cend(), [&](const auto &t) {
                return r.node.kind == t.kind && r.node.schema == t.schema &&
                       r.node.object == t.object && r.node.key == t.key;
            });
            if (match && r.checked != checked) {
                r.checked = checked;
                const QModelIndex idx = index(v, 0);
                emit dataChanged(idx, idx, {Qt::CheckStateRole});
            }
        }
    }

    void selectOnlyInvalid() {
        if (rows_.isEmpty())
            return;
        for (auto &row : rows_)
            row.checked = (row.health != quesail::CatalogObjectHealth::Normal) || (row.attempted && !row.succeeded);
        if (!visible_.isEmpty())
            emit dataChanged(index(0, 0), index(visible_.size() - 1, 0), {Qt::CheckStateRole});
    }

    void markCompiling(const QVector<quesail::CatalogNode> &targets) {
        for (int i = 0; i < rows_.size(); ++i) {
            auto &r = rows_[i];
            const bool target = std::any_of(targets.cbegin(), targets.cend(), [&](const auto &n) {
                return n.kind == r.node.kind && n.schema == r.node.schema &&
                       n.object == r.node.object && n.key == r.node.key;
            });
            r.compiling = target;
            if (target) {
                r.attempted = false;
                r.succeeded = false;
                r.error.clear();
                r.diagnostics.clear();
                r.elapsedMs = -1;
            }
        }
        if (!visible_.isEmpty())
            emit dataChanged(index(0, 0), index(visible_.size() - 1, columnCount() - 1));
    }

    void clearCompilingFlags() {
        for (auto &r : rows_)
            r.compiling = false;
        if (!visible_.isEmpty())
            emit dataChanged(index(0, 3), index(visible_.size() - 1, 3));
    }

    void applyItemResult(const quesail::BatchCompileItemResult &res) {
        for (int i = 0; i < rows_.size(); ++i) {
            CompileRow &r = rows_[i];
            if (r.node.kind == res.node.kind && r.node.schema == res.node.schema &&
                r.node.object == res.node.object && r.node.key == res.node.key) {
                r.compiling = false;
                r.attempted = res.attempted;
                r.succeeded = res.succeeded;
                r.sql = res.sql;
                r.error = res.error;
                r.diagnostics = res.diagnostics;
                r.elapsedMs = res.elapsedMs;
                if (!res.statusAfter.isEmpty()) {
                    r.status = res.statusAfter;
                    r.node.tableProperties[QStringLiteral("objectStatus")] = res.statusAfter;
                    r.node.detail = quesail::formatOracleObjectStatusDetail(r.objectType, res.statusAfter);
                    r.health = quesail::catalogObjectHealth(r.node);
                }
                const int vis = visible_.indexOf(i);
                if (vis >= 0)
                    emit dataChanged(index(vis, 0), index(vis, columnCount() - 1));
                break;
            }
        }
    }

    void refreshThemeIcons() {
        if (!visible_.isEmpty())
            emit dataChanged(index(0, 0), index(visible_.size() - 1, columnCount() - 1),
                             {Qt::DecorationRole, Qt::ForegroundRole});
    }

    const CompileRow *rowAtVisible(int visRow) const {
        if (visRow < 0 || visRow >= visible_.size())
            return nullptr;
        return &rows_.at(visible_.at(visRow));
    }

    QVector<quesail::CatalogNode> checkedNodes() const {
        QVector<quesail::CatalogNode> out;
        for (const auto &row : rows_)
            if (row.checked)
                out.push_back(row.node);
        return out;
    }

    QVector<quesail::CatalogNode> invalidNodes() const {
        QVector<quesail::CatalogNode> out;
        for (const auto &row : rows_)
            if (row.health != quesail::CatalogObjectHealth::Normal || (row.attempted && !row.succeeded))
                out.push_back(row.node);
        return out;
    }

    int totalCount() const { return rows_.size(); }
    int visibleCount() const { return visible_.size(); }
    int invalidCount() const {
        return int(std::count_if(rows_.cbegin(), rows_.cend(), [](const CompileRow &r) { return r.health != quesail::CatalogObjectHealth::Normal; }));
    }
    int checkedCount() const {
        return int(std::count_if(rows_.cbegin(), rows_.cend(), [](const CompileRow &r) { return r.checked; }));
    }
    void sort(int column, Qt::SortOrder order = Qt::AscendingOrder) override {
        sortColumn_ = column;
        sortOrder_ = order;
        emit layoutAboutToBeChanged();
        sortVisibleRows();
        emit layoutChanged();
    }

private:
    void sortVisibleRows() {
        quesail::ui::sortBatchCompileVisibleIndices(rows_, visible_, matchedCount_, sortColumn_, sortOrder_);
    }
    void rebuildVisible() {
        const auto part = quesail::ui::partitionMatchedIndices(
            int(rows_.size()), !keyword_.isEmpty(), onlyShowMatches_,
            [&](int i) {
                const CompileRow &r = rows_.at(i);
                if (!kindFilter_.isEmpty() && r.node.kind != kindFilter_) return false;
                if (statusFilter_ == StatusFilter::InvalidOrWarning && r.health == quesail::CatalogObjectHealth::Normal) return false;
                if (statusFilter_ == StatusFilter::ValidOnly && r.health != quesail::CatalogObjectHealth::Normal) return false;
                if (statusFilter_ == StatusFilter::CompileFailed && !(r.attempted && !r.succeeded)) return false;
                return true;
            },
            [&](int i) {
                const CompileRow &r = rows_.at(i);
                return r.node.name.contains(keyword_, Qt::CaseInsensitive) || r.node.schema.contains(keyword_, Qt::CaseInsensitive) || r.error.contains(keyword_, Qt::CaseInsensitive);
            });
        visible_ = part.ordered;
        matchedCount_ = part.matchedCount;
        sortVisibleRows();
    }

    QVector<CompileRow> rows_;
    QVector<int> visible_;
    StatusFilter statusFilter_ = StatusFilter::All;
    QString kindFilter_, keyword_;
    bool onlyShowMatches_ = true;
    int matchedCount_ = 0;
    int sortColumn_ = -1;
    Qt::SortOrder sortOrder_ = Qt::AscendingOrder;
};

BatchCompilePane::BatchCompilePane(
    const QVector<quesail::ConnectionProfile> *profiles,
    AuthenticateFn authenticate,
    ContextMenuFn showContextMenu,
    OpenObjectFn openObject,
    OpenSqlFn openSql,
    ObjectsCompiledFn onObjectsCompiled,
    CachedNamespacesFn cachedNamespaces,
    QWidget *parent)
    : WorkspacePane(parent),
      profiles_(profiles),
      authenticate_(std::move(authenticate)),
      showContextMenu_(std::move(showContextMenu)),
      openObject_(std::move(openObject)),
      openSql_(std::move(openSql)),
      onObjectsCompiled_(std::move(onObjectsCompiled)),
      cachedNamespaces_(std::move(cachedNamespaces)) {
    kind = quesail::WorkspaceTabKind::Definition;
    setObjectName(QStringLiteral("batchCompilePane"));

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);

    topCard_ = new QFrame(this);
    topCard_->setObjectName(QStringLiteral("batchCompileTopCard"));
    quesail::ui::styleToolbarStrip(topCard_);
    auto *cardLayout = new QVBoxLayout(topCard_);
    cardLayout->setContentsMargins(12, 10, 12, 10);
    cardLayout->setSpacing(8);

    auto *scopeRow = new QHBoxLayout;
    scopeRow->setSpacing(8);

    auto *connLabel = new QLabel(QStringLiteral("连接"), topCard_);
    connLabel->setStyleSheet(QStringLiteral("font-weight:600;"));
    connectionSelect_ = new quesail::ui::Select(topCard_);
    connectionSelect_->setObjectName(QStringLiteral("batchCompileConnection"));
    connectionSelect_->setProperty("elideCurrentText", true);
    connectionSelect_->setMinimumWidth(160);
    connectionSelect_->enableTextFilter();
    connectionSelect_->setSearchMode(quesail::ui::Select::SearchMode::Always);

    dbLabel_ = new QLabel(QStringLiteral("数据库"), topCard_);
    dbLabel_->setStyleSheet(QStringLiteral("font-weight:600;"));
    databaseSelect_ = new quesail::ui::Select(topCard_);
    databaseSelect_->setObjectName(QStringLiteral("batchCompileDatabase"));
    databaseSelect_->setProperty("elideCurrentText", true);
    databaseSelect_->setMinimumWidth(140);
    databaseSelect_->enableTextFilter();
    databaseSelect_->setSearchMode(quesail::ui::Select::SearchMode::Always);
    clearDatabaseButton_ = new quesail::ui::Button(
        QStringLiteral("清空数据库"), QStringLiteral("batchCompileClearDatabase"),
        quesail::ui::QuickActionIcon::Close, topCard_);
    clearDatabaseButton_->setToolButtonStyle(Qt::ToolButtonIconOnly);
    clearDatabaseButton_->setProperty("iconOnly", true);
    clearDatabaseButton_->setToolTip(quesail::trText(QStringLiteral("清空数据库")));

    schemaLabel_ = new QLabel(QStringLiteral("Schema"), topCard_);
    schemaLabel_->setStyleSheet(QStringLiteral("font-weight:600;"));
    schemaSelect_ = new quesail::ui::MultiSelectComboBox(topCard_);
    schemaSelect_->setObjectName(QStringLiteral("batchCompileSchema"));
    schemaSelect_->setPlaceholderLabel(quesail::trText(QStringLiteral("全部 Schema")));
    schemaSelect_->setMinimumWidth(150);

    includeSystemCheck_ = new quesail::ui::CheckBox(QStringLiteral("包含系统对象"), topCard_);
    includeSystemCheck_->setObjectName(QStringLiteral("batchCompileIncludeSystem"));

    refreshScopeButton_ = new quesail::ui::Button(QStringLiteral("刷新范围"), QStringLiteral("batchCompileRefreshScope"),
                                                  quesail::ui::QuickActionIcon::Refresh, topCard_);
    refreshScopeButton_->setToolTip(QStringLiteral("从服务器重新加载数据库与 Schema 列表"));

    loadButton_ = new quesail::ui::Button(QStringLiteral("加载对象"), QStringLiteral("batchCompileLoadObjects"),
                                          quesail::ui::QuickActionIcon::Search, topCard_);

    scopeRow->addWidget(connLabel);
    scopeRow->addWidget(connectionSelect_, 2);
    scopeRow->addWidget(dbLabel_);
    scopeRow->addWidget(databaseSelect_, 1);
    scopeRow->addWidget(clearDatabaseButton_);
    scopeRow->addWidget(schemaLabel_);
    scopeRow->addWidget(schemaSelect_, 1);
    scopeRow->addWidget(includeSystemCheck_);
    scopeRow->addWidget(refreshScopeButton_);
    scopeRow->addWidget(loadButton_);
    cardLayout->addLayout(scopeRow);

    auto *actionRow = new QHBoxLayout;
    actionRow->setSpacing(8);

    statusFilterSelect_ = new quesail::ui::Select(topCard_);
    statusFilterSelect_->setObjectName(QStringLiteral("batchCompileStatusFilter"));
    statusFilterSelect_->addItem(QStringLiteral("全部状态"), static_cast<int>(StatusFilter::All));
    statusFilterSelect_->addItem(QStringLiteral("仅无效或告警"), static_cast<int>(StatusFilter::InvalidOrWarning));
    statusFilterSelect_->addItem(QStringLiteral("仅有效"), static_cast<int>(StatusFilter::ValidOnly));
    statusFilterSelect_->addItem(QStringLiteral("仅编译失败"), static_cast<int>(StatusFilter::CompileFailed));

    typeFilterSelect_ = new quesail::ui::Select(topCard_);
    typeFilterSelect_->setObjectName(QStringLiteral("batchCompileTypeFilter"));

    auto *searchBox = new quesail::ui::ObjectFilterBox(topCard_, QStringLiteral("batchCompileSearch"));
    searchBox->setPlaceholderText(QStringLiteral("筛选对象名称")); searchBox->setMinimumWidth(160);
    searchInput_ = searchBox->input();

    selectVisibleButton_ = new quesail::ui::Button(
        QStringLiteral("全选可见"), QStringLiteral("batchCompileSelectVisible"), topCard_);
    selectInvalidButton_ = new quesail::ui::Button(
        QStringLiteral("仅选无效"), QStringLiteral("batchCompileSelectInvalid"), topCard_);
    clearSelectionButton_ = new quesail::ui::Button(
        QStringLiteral("取消全选"), QStringLiteral("batchCompileClearSelection"), topCard_);

    compileCheckedButton_ = new quesail::ui::PushButton(QStringLiteral("编译勾选对象"), topCard_);
    compileCheckedButton_->setObjectName(QStringLiteral("batchCompileRunChecked"));
    compileCheckedButton_->setProperty("primary", true);

    compileAllInvalidButton_ = new quesail::ui::Button(
        QStringLiteral("编译全部无效"), QStringLiteral("batchCompileRunInvalid"),
        quesail::ui::QuickActionIcon::Compile, topCard_);

    stopButton_ = new quesail::ui::Button(
        QStringLiteral("停止"), QStringLiteral("batchCompileStop"),
        quesail::ui::QuickActionIcon::Stop, topCard_);

    actionRow->addWidget(statusFilterSelect_);
    actionRow->addWidget(typeFilterSelect_);
    actionRow->addWidget(searchBox, 1);
    actionRow->addWidget(selectVisibleButton_);
    actionRow->addWidget(selectInvalidButton_);
    actionRow->addWidget(clearSelectionButton_);
    actionRow->addWidget(compileCheckedButton_);
    actionRow->addWidget(compileAllInvalidButton_);
    actionRow->addWidget(stopButton_);
    cardLayout->addLayout(actionRow);

    root->addWidget(topCard_);

    mainSplitter_ = new QSplitter(Qt::Vertical, this);
    mainSplitter_->setChildrenCollapsible(false);

    objectModel_ = new ObjectModel(this);
    objectTable_ = new QTableView(this);
    objectTable_->setObjectName(QStringLiteral("batchCompileTable"));
    objectTable_->setModel(objectModel_);
    objectTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    objectTable_->setSelectionMode(QAbstractItemView::ExtendedSelection);
    objectTable_->setAlternatingRowColors(true);
    objectTable_->setContextMenuPolicy(Qt::CustomContextMenu);
    objectTable_->verticalHeader()->setVisible(false);
    objectTable_->verticalHeader()->setDefaultSectionSize(26);
    objectTable_->horizontalHeader()->setHighlightSections(false);
    objectTable_->horizontalHeader()->setStretchLastSection(true);
    objectTable_->setSortingEnabled(true);
    objectTable_->horizontalHeader()->setSortIndicatorShown(true);
    objectTable_->horizontalHeader()->setSortIndicator(-1, Qt::AscendingOrder);
    objectTable_->setColumnWidth(0, 220);
    objectTable_->setColumnWidth(1, 100);
    objectTable_->setColumnWidth(2, 120);
    objectTable_->setColumnWidth(3, 120);
    objectTable_->setColumnWidth(4, 120);
    objectTable_->setColumnWidth(5, 80);

    diagCard_ = new QFrame(this);
    diagCard_->setObjectName(QStringLiteral("batchCompileDiagCard"));
    quesail::ui::styleFlatPanel(diagCard_);
    auto *diagLayout = new QVBoxLayout(diagCard_);
    diagLayout->setContentsMargins(10, 8, 10, 8);
    diagLayout->setSpacing(6);

    auto *diagToolbar = new QHBoxLayout;
    diagToolbar->setSpacing(8);
    diagHeaderLabel_ = new QLabel(QStringLiteral("编译详情"), diagCard_);
    diagHeaderLabel_->setStyleSheet(QStringLiteral("font-weight:600;"));
    diagObjectLabel_ = new QLabel(diagCard_);
    diagObjectLabel_->setObjectName(QStringLiteral("batchCompileDiagObject"));
    diagObjectLabel_->setProperty("i18nSkip", true);
    diagObjectLabel_->setTextFormat(Qt::PlainText);

    showSummaryButton_ = new quesail::ui::Button(quesail::trText(QStringLiteral("整体汇总")), QStringLiteral("batchCompileShowSummary"), quesail::ui::QuickActionIcon::Info, diagCard_);
    showSummaryButton_->setCheckable(true);
    showSummaryButton_->setEnabled(false);
    openErrorButton_ = new quesail::ui::Button(quesail::trText(QStringLiteral("打开并定位错误")), QStringLiteral("batchCompileLocateError"), quesail::ui::QuickActionIcon::Edit, diagCard_);
    copyDiagButton_ = new quesail::ui::Button(QStringLiteral("复制诊断信息"), QStringLiteral("batchCompileCopyDiag"), quesail::ui::QuickActionIcon::Copy, diagCard_);
    openSqlButton_ = new quesail::ui::Button(QStringLiteral("在查询中打开 SQL"), QStringLiteral("batchCompileOpenSql"), quesail::ui::QuickActionIcon::Query, diagCard_);
    diagToolbar->addWidget(diagHeaderLabel_);
    diagToolbar->addWidget(diagObjectLabel_, 1);
    diagToolbar->addWidget(showSummaryButton_);
    diagToolbar->addWidget(openErrorButton_);
    diagToolbar->addWidget(copyDiagButton_);
    diagToolbar->addWidget(openSqlButton_);
    diagLayout->addLayout(diagToolbar);

    diagText_ = new QPlainTextEdit(diagCard_);
    diagText_->setObjectName(QStringLiteral("batchCompileDiagnostics"));
    diagText_->setReadOnly(true);
    diagText_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    diagText_->setPlaceholderText(QStringLiteral("选择对象后可查看编译 SQL、错误信息或编译器诊断详情"));
    diagText_->setMinimumHeight(80);
    diagLayout->addWidget(diagText_, 1);

    statusLabel_ = new QLabel(QStringLiteral("请选择连接与范围后加载可编译对象"), diagCard_);
    statusLabel_->setObjectName(QStringLiteral("batchCompileStatus"));
    statusLabel_->setTextFormat(Qt::PlainText);
    statusLabel_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    diagLayout->addWidget(statusLabel_);

    mainSplitter_->addWidget(objectTable_);
    mainSplitter_->addWidget(diagCard_);
    mainSplitter_->setStretchFactor(0, 3);
    mainSplitter_->setStretchFactor(1, 1);
    root->addWidget(mainSplitter_, 1);

    updateTypeFilterOptions();
    populateConnections();

    connect(connectionSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
            [this](int) { onConnectionChanged(); });
    connect(databaseSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
            [this](int) { onDatabaseChanged(); });
    connect(clearDatabaseButton_, &QToolButton::clicked, this, [this] {
        if (databaseSelect_ && databaseSelect_->currentIndex() != 0)
            databaseSelect_->setCurrentIndex(0);
    });
    connect(schemaSelect_, &quesail::ui::MultiSelectComboBox::selectionChanged, this,
            [this](const QStringList &) { updateSummaryAndActions(); });
    connect(refreshScopeButton_, &QToolButton::clicked, this, [this] {
        const auto p = findProfile(currentProfileId());
        if (!p)
            return;
        const auto caps = namespaceCapsForDriver(p->driver);
        if (!caps.hasDatabase && !caps.hasSchema)
            return;
        autoLoadAfterScope_ = false;
        loadScopeCatalog(caps.hasDatabase ? ScopeStage::Databases : ScopeStage::Schemas, true);
    });
    connect(loadButton_, &QToolButton::clicked, this, &BatchCompilePane::startLoadObjects);
    connect(includeSystemCheck_, &QCheckBox::toggled, this, [this](bool) {
        if (!loadedProfileId_.isEmpty() && !busy_)
            startLoadObjects();
    });
    connect(statusFilterSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
            [this](int) { applyFilters(); });
    connect(typeFilterSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
            [this](int) { applyFilters(); });
    quesail::ui::bindViewSearchHighlight(objectTable_, searchInput_, false);
    connect(searchBox, &quesail::ui::ObjectFilterBox::filterChanged, this, [this] { applyFilters(); });
    connect(selectVisibleButton_, &QToolButton::clicked, this, [this] { selectVisible(true); });
    connect(selectInvalidButton_, &QToolButton::clicked, this, &BatchCompilePane::selectOnlyInvalid);
    connect(clearSelectionButton_, &QToolButton::clicked, this, [this] { selectVisible(false); });
    connect(compileCheckedButton_, &QPushButton::clicked, this, [this] { startCompile(false); });
    connect(compileAllInvalidButton_, &QToolButton::clicked, this, [this] { startCompile(true); });
    connect(stopButton_, &QToolButton::clicked, this, &BatchCompilePane::stopOperation);
    connect(openErrorButton_, &QToolButton::clicked, this, [this] {
        const QModelIndex current = objectTable_->currentIndex();
        const CompileRow *row = current.isValid() ? objectModel_->rowAtVisible(current.row()) : nullptr;
        if (!row)
            return;
        const QString errText = !row->error.isEmpty() ? row->error : row->diagnostics;
        const auto locs = quesail::ui::parseCompileErrorLocations(errText);
        if (!locs.isEmpty())
            openCurrentRowAtLocation(locs.first().line, locs.first().column);
        else
            openCurrentRowAtLocation(0, 0);
    });
    connect(showSummaryButton_, &QToolButton::clicked, this, [this](bool checked) {
        showingBatchSummary_ = checked && !lastBatchSummary_.isEmpty();
        renderDiagnosticsPane();
    });
    connect(copyDiagButton_, &QToolButton::clicked, this, &BatchCompilePane::copyDiagnostics);
    connect(openSqlButton_, &QToolButton::clicked, this, &BatchCompilePane::openSelectedCompileSql);
    quesail::ui::installClickableCompileErrorLinks(diagText_, [this](int line, int col) { openCurrentRowAtLocation(line, col); });
    connect(objectTable_->selectionModel(), &QItemSelectionModel::selectionChanged, this, [this](const QItemSelection &, const QItemSelection &) { onRowSelectionChanged(); });
    connect(objectTable_, &QTableView::clicked, this, [this](const QModelIndex &idx) { if (idx.isValid()) { showingBatchSummary_ = false; renderDiagnosticsPane(); } });
    connect(objectModel_, &QAbstractItemModel::layoutChanged, this, [this] { if (!showingBatchSummary_) renderDiagnosticsPane(); });
    connect(objectModel_, &QAbstractItemModel::dataChanged, this, [this] { updateSummaryAndActions(); });
    connect(objectTable_, &QWidget::customContextMenuRequested, this, &BatchCompilePane::onTableContextMenu);
    connect(objectTable_, &QTableView::doubleClicked, this, &BatchCompilePane::onTableDoubleClicked);

    quesail::ui::bindThemeRefresh(this, [this] { applyThemeStyling(); });
    updateSummaryAndActions();
}

BatchCompilePane::~BatchCompilePane() {
    if (activeCancel_)
        activeCancel_->store(true);
    if (activeThread_) {
        activeThread_->disconnect(this);
        activeThread_->wait();
    }
}

void BatchCompilePane::applyThemeStyling() {
    const auto spec = quesail::activeThemeSpec();
    if (topCard_)
        quesail::ui::styleToolbarStrip(topCard_);
    if (diagCard_)
        quesail::ui::styleFlatPanel(diagCard_);
    if (statusLabel_)
        statusLabel_->setPalette(QApplication::palette());
    if (diagObjectLabel_) {
        QPalette pal = diagObjectLabel_->palette();
        pal.setColor(QPalette::WindowText, QColor(spec.colors.textMuted));
        diagObjectLabel_->setPalette(pal);
    }
    if (objectModel_)
        objectModel_->refreshThemeIcons();
    if (objectTable_ && objectTable_->viewport())
        objectTable_->viewport()->update();
    if (showingBatchSummary_ && !lastBatchSummary_.isEmpty())
        renderDiagnosticsPane();
    else
        quesail::ui::refreshClickableCompileErrorLinks(diagText_);
}

void BatchCompilePane::setBusy(bool busy) {
    externalBusy_ = busy;
    updateSummaryAndActions();
}

void BatchCompilePane::refreshConnections() {
    populateConnections();
}

void BatchCompilePane::configureScope(const QString &profileId, const quesail::CatalogNode &scope, bool autoLoad) {
    pendingWholeConnection_ = (scope.kind == QLatin1String("connection"));
    pendingDatabase_ = pendingWholeConnection_ ? QString{} : scope.database.trimmed();
    pendingSchema_ = pendingWholeConnection_ ? QString{}
        : (!scope.schema.trimmed().isEmpty() ? scope.schema.trimmed()
           : (scope.kind == QLatin1String("schema") ? scope.name.trimmed() : QString{}));
    if (pendingWholeConnection_) {
        QSignalBlocker b1(includeSystemCheck_), b2(statusFilterSelect_), b3(typeFilterSelect_);
        if (includeSystemCheck_) includeSystemCheck_->setChecked(false);
        if (statusFilterSelect_) statusFilterSelect_->setCurrentIndex(0);
        if (typeFilterSelect_) typeFilterSelect_->setCurrentIndex(0);
    }

    if (scope.kind == QLatin1String("views") || scope.kind == QLatin1String("view"))
        pendingTypeFilter_ = QStringLiteral("view");
    else if (scope.kind == QLatin1String("materializedViews") || scope.kind == QLatin1String("materializedView"))
        pendingTypeFilter_ = QStringLiteral("materializedView");
    else if (scope.kind == QLatin1String("functions") || scope.kind == QLatin1String("function"))
        pendingTypeFilter_ = QStringLiteral("function");
    else if (scope.kind == QLatin1String("procedures") || scope.kind == QLatin1String("procedure"))
        pendingTypeFilter_ = QStringLiteral("procedure");
    else if (scope.kind == QLatin1String("triggers") || scope.kind == QLatin1String("trigger"))
        pendingTypeFilter_ = QStringLiteral("trigger");
    else if (scope.kind == QLatin1String("packages") || scope.kind == QLatin1String("package"))
        pendingTypeFilter_ = QStringLiteral("package");
    else if (scope.kind == QLatin1String("packageBody")) pendingTypeFilter_ = QStringLiteral("packageBody");
    else pendingTypeFilter_.clear();
    if (typeFilterSelect_) {
        const int typeIdx = typeFilterSelect_->findData(pendingTypeFilter_);
        if (typeIdx >= 0) { QSignalBlocker b(typeFilterSelect_); typeFilterSelect_->setCurrentIndex(typeIdx); }
    }

    autoLoadAfterScope_ = autoLoad;
    if (!profileId.isEmpty()) {
        const int idx = connectionSelect_->findData(profileId);
        if (idx >= 0) {
            if (connectionSelect_->currentIndex() != idx) {
                connectionSelect_->setCurrentIndex(idx);
                return;
            }
        }
    }
    onConnectionChanged();
}

void BatchCompilePane::reloadObjects() {
    if (!busy_)
        startLoadObjects();
}

void BatchCompilePane::setLoadedObjects(const QString &profileId,
                                        const QVector<quesail::CompilableObjectEntry> &entries) {
    loadedProfileId_ = profileId;
    loadedDatabase_ = currentDatabaseName();
    loadedSchemas_ = currentSchemaNames();
    this->profileId = profileId; this->database = loadedDatabase_;
    lastBatchSummary_.clear(); lastBatchFailedEntries_.clear(); lastBatchSummaryDoc_ = {}; showingBatchSummary_ = false;
    objectModel_->setEntries(entries); applyFilters(); applyNamespaceVisibility(findProfile(profileId)); renderDiagnosticsPane(); updateSummaryAndActions();
}

void BatchCompilePane::updateTypeFilterOptions() {
    if (!typeFilterSelect_)
        return;
    const QString prev = typeFilterSelect_->currentData().toString();
    QSignalBlocker b(typeFilterSelect_);
    typeFilterSelect_->clear();
    typeFilterSelect_->addItem(QStringLiteral("全部类型"), QString{});
    const auto p = findProfile(currentProfileId());
    const auto addIf = [&](const char *kind, const QString &label) {
        if (!p || quesail::supportsObjectCompile(p->driver, QString::fromLatin1(kind)))
            typeFilterSelect_->addItem(label, QString::fromLatin1(kind));
    };
    addIf("view", QStringLiteral("视图"));
    addIf("materializedView", QStringLiteral("物化视图"));
    addIf("function", QStringLiteral("函数"));
    addIf("procedure", QStringLiteral("存储过程"));
    addIf("trigger", QStringLiteral("触发器"));
    addIf("package", QStringLiteral("包"));
    addIf("packageBody", QStringLiteral("包体"));
    const int idx = typeFilterSelect_->findData(prev);
    typeFilterSelect_->setCurrentIndex(idx >= 0 ? idx : 0);
}

void BatchCompilePane::populateConnections() {
    const QString prev = currentProfileId();
    QSignalBlocker blocker(connectionSelect_);
    connectionSelect_->clear();

    if (profiles_) {
        for (const auto &profile : *profiles_) {
            if (quesail::isNonDatabaseConnection(profile.driver) ||
                !quesail::supportsBatchCompile(profile.driver))
                continue;
            const QIcon icon = quesail::ui::connectionListIcon(profile.driver);
            const QString label = profile.name.isEmpty() ? profile.database : profile.name;
            connectionSelect_->addItem(icon, label, profile.id);
        }
    }

    if (!prev.isEmpty()) {
        const int idx = connectionSelect_->findData(prev);
        if (idx >= 0)
            connectionSelect_->setCurrentIndex(idx);
    }
    onConnectionChanged();
}

void BatchCompilePane::onConnectionChanged() {
    const bool wholeConn = pendingWholeConnection_;
    pendingWholeConnection_ = false;
    updateTypeFilterOptions();
    if (!pendingTypeFilter_.isEmpty()) {
        const int idx = typeFilterSelect_->findData(pendingTypeFilter_);
        if (idx >= 0) {
            QSignalBlocker b(typeFilterSelect_);
            typeFilterSelect_->setCurrentIndex(idx);
        }
    }

    const auto profileOpt = findProfile(currentProfileId());
    const NamespaceCaps caps = profileOpt ? namespaceCapsForDriver(profileOpt->driver) : NamespaceCaps{true, true};
    applyNamespaceVisibility(profileOpt);
    {
        QSignalBlocker dbBlock(databaseSelect_);
        databaseSelect_->clear();
        databaseSelect_->addItem(quesail::trText(QStringLiteral("全部数据库")), QString{});
        schemaSelect_->setOptions({}, false);
    }

    if (!profileOpt) {
        databaseSelect_->setEnabled(false);
        schemaSelect_->setEnabled(false);
        updateSummaryAndActions();
        return;
    }

    const QVector<quesail::CatalogNode> cached =
        cachedNamespaces_ ? cachedNamespaces_(profileOpt->id) : QVector<quesail::CatalogNode>{};
    QStringList cachedDbs;
    for (const auto &ns : cached) {
        if (caps.hasDatabase && ns.kind == QLatin1String("database") && !ns.name.isEmpty() && !cachedDbs.contains(ns.name))
            cachedDbs << ns.name;
    }

    if (caps.hasDatabase) {
        QSignalBlocker dbBlock(databaseSelect_);
        databaseSelect_->clear();
        databaseSelect_->addItem(quesail::trText(QStringLiteral("全部数据库")), QString{});
        for (const QString &dbName : cachedDbs)
            databaseSelect_->addItem(dbName, dbName);
        if (!pendingDatabase_.isEmpty() && databaseSelect_->findData(pendingDatabase_) < 0)
            databaseSelect_->addItem(pendingDatabase_, pendingDatabase_);
        if (cachedDbs.isEmpty() && !profileOpt->database.isEmpty() &&
            databaseSelect_->findData(profileOpt->database) < 0)
            databaseSelect_->addItem(profileOpt->database, profileOpt->database);
        const QString preferredDb = wholeConn ? QString{} : (!pendingDatabase_.isEmpty() ? pendingDatabase_ : profileOpt->database);
        const int dbIdx = preferredDb.isEmpty() ? 0 : databaseSelect_->findData(preferredDb);
        databaseSelect_->setCurrentIndex(dbIdx >= 0 ? dbIdx : 0);
        pendingDatabase_.clear();
    } else {
        pendingDatabase_.clear();
    }

    if (caps.hasSchema) {
        const QString activeDb = currentDatabaseName();
        QStringList cachedSchemas = collectCachedSchemas(profileOpt->id, activeDb, caps.hasDatabase);
        if (!pendingSchema_.isEmpty() && !cachedSchemas.contains(pendingSchema_))
            cachedSchemas.prepend(pendingSchema_);
        if (cachedSchemas.isEmpty() && !caps.hasDatabase && !profileOpt->user.isEmpty())
            cachedSchemas << profileOpt->user;
        schemaSelect_->setOptions(cachedSchemas, false);
        const QString preferredSch = !pendingSchema_.isEmpty() ? pendingSchema_
            : !caps.hasDatabase                                ? profileOpt->user
                                                               : QStringLiteral("public");
        QStringList initialSel;
        if (!wholeConn) {
            for (const QString &opt : cachedSchemas) {
                if (!preferredSch.isEmpty() && opt.compare(preferredSch, Qt::CaseInsensitive) == 0) { initialSel << opt; break; }
            }
        }
        schemaSelect_->setSelectedValues(initialSel);
        pendingSchema_.clear();
    } else {
        pendingSchema_.clear();
    }

    updateSummaryAndActions();
    if (autoLoadAfterScope_) {
        const bool needDb = caps.hasDatabase && databaseSelect_->count() <= 1;
        const bool needSchema = caps.hasSchema && schemaSelect_->options().isEmpty();
        if (!wholeConn && cached.isEmpty() && (needDb || needSchema)) {
            loadScopeCatalog(caps.hasDatabase ? ScopeStage::Databases : ScopeStage::Schemas, false);
        } else { autoLoadAfterScope_ = false; startLoadObjects(); }
    }
}

void BatchCompilePane::onDatabaseChanged() {
    const auto profileOpt = findProfile(currentProfileId());
    if (!profileOpt)
        return;
    const auto caps = namespaceCapsForDriver(profileOpt->driver);
    if (!caps.hasDatabase)
        return;
    if (!caps.hasSchema) {
        updateSummaryAndActions();
        return;
    }
    const QString activeDb = currentDatabaseName();
    const QStringList schemas = collectCachedSchemas(profileOpt->id, activeDb, true);
    schemaSelect_->setOptions(schemas, true);
    updateSummaryAndActions();
    if (schemas.isEmpty() && !activeDb.isEmpty() && cachedNamespaces_)
        loadScopeCatalog(ScopeStage::Schemas, true);
    else if (!cachedNamespaces_ && !activeDb.isEmpty())
        loadScopeCatalog(ScopeStage::Schemas, true);
}

void BatchCompilePane::loadScopeCatalog(ScopeStage stage, bool preserveSelection) {
    if (busy_ || externalBusy_)
        return;
    const auto id = currentProfileId();
    const auto authed = authenticateProfile(id);
    if (!authed)
        return;

    busy_ = true;
    activeCancel_ = quesail::cancellation();
    const auto cancel = activeCancel_;
    const QString dbName = currentDatabaseName();
    const QStringList prevSchemas = currentSchemaNames();
    const auto driver = authed->driver;
    const NamespaceCaps caps = namespaceCapsForDriver(driver);
    if (!caps.hasDatabase && !caps.hasSchema)
        return;
    const bool hasDbLevel = caps.hasDatabase;
    statusLabel_->setText(stage == ScopeStage::Databases
                              ? quesail::trText(QStringLiteral("正在读取数据库列表"))
                              : quesail::trText(QStringLiteral("正在读取 Schema 列表")));
    updateSummaryAndActions();

    struct ScopeResult {
        QStringList databases;
        QStringList schemas;
        QString error;
        bool cancelled = false;
    };

    const QPointer<BatchCompilePane> guarded(this);
    auto sharedResult = std::make_shared<ScopeResult>();
    activeThread_ = quesail::ui::createGuardedThread(
        "batch-compile-scope",
        [authed = *authed, stage, dbName, hasDbLevel, cancel, sharedResult]() mutable {
            if (hasDbLevel && stage == ScopeStage::Schemas && !dbName.isEmpty())
                authed.database = dbName;
            auto db = quesail::connectDatabase(authed);
            quesail::CatalogNode parent;
            parent.kind = (hasDbLevel && stage == ScopeStage::Schemas)
                ? QStringLiteral("database")
                : QStringLiteral("connection");
            parent.name = (hasDbLevel && stage == ScopeStage::Schemas) ? dbName : authed.name;
            parent.database = (hasDbLevel && stage == ScopeStage::Schemas) ? dbName : QString{};
            parent.expandable = true;
            const auto cat = quesail::loadCatalog(*db, authed, parent, cancel);
            sharedResult->cancelled = cat.cancelled || (cancel && cancel->load());
            sharedResult->error = cat.error;
            if (!sharedResult->cancelled && sharedResult->error.isEmpty()) {
                for (const auto &n : cat.nodes) {
                    if (n.kind == QLatin1String("database") && !n.name.isEmpty())
                        sharedResult->databases << n.name;
                    else if (n.kind == QLatin1String("schema") && !n.name.isEmpty())
                        sharedResult->schemas << n.name;
                }
            }
        },
        [sharedResult](const QString &err) { sharedResult->error = err; });

    connect(activeThread_, &QThread::finished, this,
            [guarded, id, authed = *authed, caps, stage, dbName, prevSchemas, preserveSelection, sharedResult]() {
                if (!guarded)
                    return;
                guarded->busy_ = false;
                guarded->activeCancel_.reset();
                guarded->activeThread_ = nullptr;
                if (guarded->currentProfileId() != id) {
                    guarded->updateSummaryAndActions();
                    return;
                }
                if (sharedResult->cancelled) {
                    guarded->statusLabel_->setText(quesail::trText(QStringLiteral("已停止加载范围列表")));
                    guarded->updateSummaryAndActions();
                    return;
                }
                if (!sharedResult->error.isEmpty()) {
                    guarded->statusLabel_->setText(sharedResult->error);
                    guarded->autoLoadAfterScope_ = false;
                    guarded->updateSummaryAndActions();
                    return;
                }

                if (stage == ScopeStage::Databases) {
                    QSignalBlocker dbBlock(guarded->databaseSelect_);
                    guarded->databaseSelect_->clear();
                    guarded->databaseSelect_->addItem(quesail::trText(QStringLiteral("全部数据库")), QString{});
                    for (const QString &dbItem : sharedResult->databases)
                        guarded->databaseSelect_->addItem(dbItem, dbItem);
                    if (sharedResult->databases.isEmpty() && !authed.database.isEmpty() &&
                        guarded->databaseSelect_->findData(authed.database) < 0)
                        guarded->databaseSelect_->addItem(authed.database, authed.database);
                    if (preserveSelection) {
                        if (dbName.isEmpty()) {
                            guarded->databaseSelect_->setCurrentIndex(0);
                        } else {
                            int sel = guarded->databaseSelect_->findData(dbName);
                            if (sel < 0)
                                sel = 0;
                            guarded->databaseSelect_->setCurrentIndex(sel);
                        }
                    } else {
                        const QString preferredDb = !guarded->pendingDatabase_.isEmpty()
                            ? guarded->pendingDatabase_
                            : authed.database;
                        guarded->pendingDatabase_.clear();
                        int sel = preferredDb.isEmpty() ? 0 : guarded->databaseSelect_->findData(preferredDb);
                        if (sel < 0)
                            sel = 0;
                        guarded->databaseSelect_->setCurrentIndex(sel);
                    }
                    guarded->updateSummaryAndActions();
                    if (caps.hasSchema && (!preserveSelection || !guarded->currentDatabaseName().isEmpty())) {
                        guarded->loadScopeCatalog(ScopeStage::Schemas, preserveSelection);
                        return;
                    }
                    guarded->statusLabel_->setText(quesail::trText(QStringLiteral("范围已就绪，点击“加载对象”检索可编译对象")));
                    guarded->updateSummaryAndActions();
                    if (guarded->autoLoadAfterScope_) {
                        guarded->autoLoadAfterScope_ = false;
                        guarded->startLoadObjects();
                        return;
                    }
                } else {
                    if (preserveSelection) {
                        guarded->schemaSelect_->setOptions(sharedResult->schemas, false);
                        if (!prevSchemas.isEmpty()) {
                            QStringList keep;
                            for (const QString &prev : prevSchemas) {
                                for (const QString &opt : sharedResult->schemas) {
                                    if (opt.compare(prev, Qt::CaseInsensitive) == 0 && !keep.contains(opt)) {
                                        keep << opt;
                                        break;
                                    }
                                }
                            }
                            guarded->schemaSelect_->setSelectedValues(keep);
                        }
                    } else {
                        guarded->schemaSelect_->setOptions(sharedResult->schemas, false);
                        const QString preferred = !guarded->pendingSchema_.isEmpty() ? guarded->pendingSchema_
                            : !caps.hasDatabase                                      ? authed.user
                                                                                     : QStringLiteral("public");
                        guarded->pendingSchema_.clear();
                        QStringList initialSel;
                        for (const QString &opt : sharedResult->schemas) {
                            if (!preferred.isEmpty() && opt.compare(preferred, Qt::CaseInsensitive) == 0) {
                                initialSel << opt;
                                break;
                            }
                        }
                        guarded->schemaSelect_->setSelectedValues(initialSel);
                    }
                    guarded->statusLabel_->setText(quesail::trText(QStringLiteral("范围已就绪，点击“加载对象”检索可编译对象")));
                    guarded->updateSummaryAndActions();
                    if (guarded->autoLoadAfterScope_) {
                        guarded->autoLoadAfterScope_ = false;
                        guarded->startLoadObjects();
                        return;
                    }
                }
            });
    connect(activeThread_, &QThread::finished, activeThread_, &QObject::deleteLater);
    activeThread_->start();
}

void BatchCompilePane::startLoadObjects() {
    if (busy_ || externalBusy_)
        return;
    const QString id = currentProfileId();
    const auto authed = authenticateProfile(id);
    if (!authed)
        return;

    const QString dbName = currentDatabaseName();
    const QStringList schemas = currentSchemaNames();
    const bool includeSystem = includeSystemCheck_->isChecked();

    busy_ = true;
    activeCancel_ = quesail::cancellation();
    const auto cancel = activeCancel_;
    statusLabel_->setText(quesail::trText(QStringLiteral("正在检索可编译对象")));
    updateSummaryAndActions();

    auto resultPtr = std::make_shared<quesail::CompilableObjectListResult>();
    const QPointer<BatchCompilePane> guarded(this);
    activeThread_ = quesail::ui::createGuardedThread(
        "batch-compile-load",
        [profile = *authed, dbName, schemas, includeSystem, cancel, resultPtr]() mutable {
            *resultPtr = quesail::loadCompilableObjectsInScope(
                profile, dbName, schemas, QString{}, false, includeSystem, cancel);
        },
        [resultPtr](const QString &err) { resultPtr->error = err; });

    connect(activeThread_, &QThread::finished, this, [guarded, id, dbName, schemas, resultPtr]() {
        if (!guarded)
            return;
        guarded->busy_ = false;
        guarded->activeCancel_.reset();
        guarded->activeThread_ = nullptr;
        if (resultPtr->cancelled) {
            guarded->statusLabel_->setText(quesail::trText(QStringLiteral("已停止加载对象")));
            guarded->updateSummaryAndActions();
            return;
        }
        if (!resultPtr->error.isEmpty()) {
            guarded->statusLabel_->setText(resultPtr->error);
            guarded->diagText_->setPlainText(resultPtr->error);
            guarded->updateSummaryAndActions();
            return;
        }
        guarded->loadedProfileId_ = id;
        guarded->loadedDatabase_ = dbName;
        guarded->loadedSchemas_ = schemas;
        guarded->profileId = id;
        guarded->database = dbName;
        guarded->lastBatchSummary_.clear(); guarded->lastBatchFailedEntries_.clear(); guarded->lastBatchSummaryDoc_ = {}; guarded->showingBatchSummary_ = false;
        guarded->objectModel_->setEntries(resultPtr->objects); guarded->applyFilters(); guarded->renderDiagnosticsPane(); guarded->updateSummaryAndActions();
    });
    connect(activeThread_, &QThread::finished, activeThread_, &QObject::deleteLater);
    activeThread_->start();
}

void BatchCompilePane::startCompile(bool onlyInvalid) {
    if (busy_ || externalBusy_)
        return;
    const QVector<quesail::CatalogNode> targets = onlyInvalid
        ? objectModel_->invalidNodes()
        : objectModel_->checkedNodes();
    if (targets.isEmpty()) {
        statusLabel_->setText(onlyInvalid
                                  ? quesail::trText(QStringLiteral("当前没有需要编译的无效或告警对象"))
                                  : quesail::trText(QStringLiteral("请先勾选需要编译的对象")));
        return;
    }

    const QString id = loadedProfileId_.isEmpty() ? currentProfileId() : loadedProfileId_;
    const auto authed = authenticateProfile(id);
    if (!authed)
        return;
    if (authed->readOnly || authed->http.enabled) {
        statusLabel_->setText(quesail::trText(QStringLiteral("当前连接为只读或 HTTP 模式，无法执行编译")));
        return;
    }

    busy_ = true;
    activeCancel_ = quesail::cancellation();
    const auto cancel = activeCancel_;
    objectModel_->markCompiling(targets);
    statusLabel_->setText(quesail::trText(QStringLiteral("正在编译 0 / %1 个对象")).arg(targets.size()));
    updateSummaryAndActions();

    auto outcome = std::make_shared<quesail::BatchCompileObjectsResult>();
    const QPointer<BatchCompilePane> guarded(this);
    const QString scopeDb = loadedDatabase_;
    const QStringList scopeSchemas = loadedSchemas_;

    activeThread_ = quesail::ui::createGuardedThread(
        "batch-compile-exec",
        [profile = *authed, scopeDb, targets, cancel, guarded, outcome]() mutable {
            if (!scopeDb.isEmpty() && !quesail::usesSchemaAtConnection(profile.driver))
                profile.database = scopeDb;
            *outcome = quesail::compileCatalogObjects(
                profile, targets, cancel,
                [guarded](int done, int total, const quesail::BatchCompileItemResult &item) {
                    if (!guarded)
                        return;
                    QMetaObject::invokeMethod(
                        guarded,
                        [guarded, done, total, item]() {
                            if (!guarded)
                                return;
                            guarded->objectModel_->applyItemResult(item);
                            guarded->statusLabel_->setText(
                                quesail::trText(QStringLiteral("正在编译 %1 / %2 个对象"))
                                    .arg(done).arg(total));
                            guarded->onRowSelectionChanged();
                        },
                        Qt::QueuedConnection);
                });
        },
        [outcome](const QString &err) {
            quesail::BatchCompileItemResult synthetic;
            synthetic.error = err;
            synthetic.attempted = true;
            synthetic.succeeded = false;
            outcome->items.push_back(synthetic);
            ++outcome->failed;
        });

    connect(activeThread_, &QThread::finished, this, [guarded, id, scopeDb, scopeSchemas, outcome]() {
        if (!guarded)
            return;
        guarded->busy_ = false;
        guarded->activeCancel_.reset();
        guarded->activeThread_ = nullptr;
        guarded->objectModel_->clearCompilingFlags();

        QVector<quesail::ui::BatchCompileSummaryEntry> failedEntries;
        for (const auto &item : outcome->items) {
            if (!item.attempted || item.succeeded) continue;
            quesail::ui::BatchCompileSummaryEntry entry;
            entry.node = item.node;
            entry.displayName = item.node.schema.isEmpty() ? item.node.name : item.node.schema + QLatin1Char('.') + item.node.name;
            entry.errorText = !item.error.isEmpty() ? item.error : item.diagnostics;
            failedEntries.push_back(std::move(entry));
        }
        guarded->lastBatchFailedEntries_ = std::move(failedEntries);
        guarded->lastBatchSummaryDoc_ = quesail::ui::buildBatchCompileSummaryDocument(outcome->attempted, outcome->succeeded, outcome->failed, outcome->cancelled, guarded->lastBatchFailedEntries_);
        guarded->lastBatchSummary_ = guarded->lastBatchSummaryDoc_.text;
        guarded->showingBatchSummary_ = true;
        guarded->renderDiagnosticsPane(); guarded->updateSummaryAndActions();
        guarded->statusLabel_->setText(
            outcome->cancelled
                ? quesail::trText(QStringLiteral("批量编译已停止：成功 %1 个，失败 %2 个"))
                      .arg(outcome->succeeded).arg(outcome->failed)
                : quesail::trText(QStringLiteral("批量编译完成：成功 %1 个，失败 %2 个"))
                      .arg(outcome->succeeded).arg(outcome->failed));

        if (guarded->onObjectsCompiled_) {
            QSet<QString> refreshed;
            for (const auto &item : outcome->items) {
                const QString k = item.node.database + QLatin1Char('|') + item.node.schema;
                if (refreshed.contains(k))
                    continue;
                refreshed.insert(k);
                quesail::CatalogNode scope;
                scope.kind = QStringLiteral("schema");
                scope.database = item.node.database.isEmpty() ? scopeDb : item.node.database;
                scope.schema = item.node.schema;
                guarded->onObjectsCompiled_(id, scope);
            }
            if (refreshed.isEmpty() && !scopeSchemas.isEmpty()) {
                for (const QString &sch : scopeSchemas) {
                    quesail::CatalogNode scope;
                    scope.kind = QStringLiteral("schema");
                    scope.database = scopeDb;
                    scope.schema = sch;
                    guarded->onObjectsCompiled_(id, scope);
                }
            }
        }
    });
    connect(activeThread_, &QThread::finished, activeThread_, &QObject::deleteLater);
    activeThread_->start();
}

void BatchCompilePane::stopOperation() {
    if (activeCancel_)
        activeCancel_->store(true);
    statusLabel_->setText(quesail::trText(QStringLiteral("正在停止当前操作")));
}

void BatchCompilePane::applyFilters() {
    const auto st = static_cast<StatusFilter>(statusFilterSelect_->currentData().toInt());
    const QString kindFilter = typeFilterSelect_->currentData().toString();
    const QString keyword = searchInput_->text();
    objectModel_->applyFilter(st, kindFilter, keyword, quesail::ui::onlyShowMatchesFor(searchInput_));
    updateSummaryAndActions();
}

void BatchCompilePane::selectVisible(bool checked) {
    objectModel_->setVisibleChecked(checked);
    updateSummaryAndActions();
}

void BatchCompilePane::selectOnlyInvalid() {
    objectModel_->selectOnlyInvalid();
    updateSummaryAndActions();
}

void BatchCompilePane::onRowSelectionChanged() {
    if (objectTable_ && objectTable_->currentIndex().isValid()) showingBatchSummary_ = false;
    renderDiagnosticsPane();
}

void BatchCompilePane::renderDiagnosticsPane() {
    const QModelIndex current = objectTable_->currentIndex();
    const CompileRow *row = current.isValid() ? objectModel_->rowAtVisible(current.row()) : nullptr;
    const bool hasSummary = !lastBatchSummary_.isEmpty();
    if (showSummaryButton_) showSummaryButton_->setEnabled(hasSummary);
    if ((showingBatchSummary_ || !row) && hasSummary) {
        if (diagHeaderLabel_) diagHeaderLabel_->setText(quesail::trText(QStringLiteral("整体编译汇总")));
        diagObjectLabel_->setText(lastBatchFailedEntries_.isEmpty() ? QString{} : quesail::trText(QStringLiteral("点击报错行可打开对应对象源码并定位")));
        if (showSummaryButton_) { QSignalBlocker b(showSummaryButton_); showSummaryButton_->setChecked(true); }
        diagText_->setPlainText(lastBatchSummaryDoc_.text);
        QHash<int, QPair<int, int>> blockLocs;
        for (auto it = lastBatchSummaryDoc_.blockTargets.cbegin(); it != lastBatchSummaryDoc_.blockTargets.cend(); ++it)
            blockLocs.insert(it.key(), qMakePair(it.value().line, it.value().column));
        quesail::ui::setCustomCompileErrorBlockLinks(diagText_, blockLocs, [this](int blockNum, int line, int col) { openSummaryEntryAtBlock(blockNum, line, col); });
        if (openErrorButton_) openErrorButton_->setEnabled(false);
        openSqlButton_->setEnabled(false);
        copyDiagButton_->setEnabled(true);
        return;
    }
    if (diagHeaderLabel_) diagHeaderLabel_->setText(quesail::trText(QStringLiteral("编译详情")));
    if (showSummaryButton_) { QSignalBlocker b(showSummaryButton_); showSummaryButton_->setChecked(false); }
    quesail::ui::clearCustomCompileErrorBlockLinks(diagText_);
    if (!row) {
        diagObjectLabel_->clear(); diagText_->clear(); quesail::ui::refreshClickableCompileErrorLinks(diagText_);
        if (openErrorButton_) openErrorButton_->setEnabled(false);
        openSqlButton_->setEnabled(false); copyDiagButton_->setEnabled(false); return;
    }
    diagObjectLabel_->setText(row->node.schema.isEmpty() ? row->node.name : row->node.schema + QLatin1Char('.') + row->node.name);
    diagText_->setPlainText(quesail::ui::formatBatchCompileDiagnosticsBody(row->node, statusDisplayText(*row), row->sql, row->error, row->diagnostics));
    quesail::ui::refreshClickableCompileErrorLinks(diagText_);
    if (openErrorButton_) openErrorButton_->setEnabled(!externalBusy_);
    openSqlButton_->setEnabled(!row->sql.isEmpty() && !externalBusy_);
    copyDiagButton_->setEnabled(!diagText_->toPlainText().trimmed().isEmpty());
}

void BatchCompilePane::openSummaryEntryAtBlock(int blockNumber, int line, int column) {
    const auto it = lastBatchSummaryDoc_.blockTargets.constFind(blockNumber);
    if (it == lastBatchSummaryDoc_.blockTargets.cend()) return;
    const int idx = it.value().entryIndex;
    if (idx < 0 || idx >= int(lastBatchFailedEntries_.size())) return;
    const QString id = loadedProfileId_.isEmpty() ? currentProfileId() : loadedProfileId_;
    if (id.isEmpty()) return;
    const auto &entry = lastBatchFailedEntries_.at(idx);
    if (openObjectAtLocation_) openObjectAtLocation_(id, entry.node, line, column, entry.errorText);
    else if (openObject_) openObject_(id, entry.node);
}

void BatchCompilePane::openCurrentRowAtLocation(int line, int column) {
    const QModelIndex current = objectTable_->currentIndex();
    const CompileRow *row = current.isValid() ? objectModel_->rowAtVisible(current.row()) : nullptr;
    if (!row)
        return;
    const QString id = loadedProfileId_.isEmpty() ? currentProfileId() : loadedProfileId_;
    if (id.isEmpty())
        return;
    if (openObjectAtLocation_)
        openObjectAtLocation_(id, row->node, line, column, !row->error.isEmpty() ? row->error : row->diagnostics);
    else if (openObject_)
        openObject_(id, row->node);
}

void BatchCompilePane::onTableDoubleClicked(const QModelIndex &index) {
    if (!index.isValid() || (!openObject_ && !openObjectAtLocation_))
        return;
    const CompileRow *row = objectModel_->rowAtVisible(index.row());
    if (!row)
        return;
    const QString id = loadedProfileId_.isEmpty() ? currentProfileId() : loadedProfileId_;
    if (id.isEmpty())
        return;
    const QString errText = !row->error.isEmpty() ? row->error : row->diagnostics;
    const auto locs = quesail::ui::parseCompileErrorLocations(errText);
    if (openObjectAtLocation_)
        openObjectAtLocation_(id, row->node, locs.isEmpty() ? 0 : locs.first().line,
                              locs.isEmpty() ? 0 : locs.first().column, errText);
    else if (openObject_)
        openObject_(id, row->node);
}

void BatchCompilePane::onTableContextMenu(const QPoint &pos) {
    if (!showContextMenu_)
        return;
    const QVector<quesail::CatalogNode> nodes = selectedTableNodes();
    if (nodes.isEmpty())
        return;
    const QString id = loadedProfileId_.isEmpty() ? currentProfileId() : loadedProfileId_;
    if (id.isEmpty())
        return;
    const QPoint globalPos = objectTable_->viewport()->mapToGlobal(pos);
    const QPointer<BatchCompilePane> guarded(this);
    showContextMenu_(id, nodes, globalPos, [guarded] {
        if (guarded)
            guarded->reloadObjects();
    });
}

void BatchCompilePane::copyDiagnostics() {
    const QString text = diagText_->toPlainText();
    if (!text.trimmed().isEmpty())
        QApplication::clipboard()->setText(text);
}

void BatchCompilePane::openSelectedCompileSql() {
    if (!openSql_)
        return;
    const QModelIndex current = objectTable_->currentIndex();
    const CompileRow *row = current.isValid() ? objectModel_->rowAtVisible(current.row()) : nullptr;
    if (!row || row->sql.isEmpty())
        return;
    const QString id = loadedProfileId_.isEmpty() ? currentProfileId() : loadedProfileId_;
    openSql_(id, row->sql, loadedDatabase_, row->node.schema);
}

void BatchCompilePane::applyNamespaceVisibility(const std::optional<quesail::ConnectionProfile> &profileOpt) {
    const NamespaceCaps caps = profileOpt ? namespaceCapsForDriver(profileOpt->driver) : NamespaceCaps{true, true};
    if (dbLabel_) dbLabel_->setVisible(caps.hasDatabase);
    if (databaseSelect_) databaseSelect_->setVisible(caps.hasDatabase);
    if (clearDatabaseButton_) clearDatabaseButton_->setVisible(caps.hasDatabase);
    if (schemaLabel_) schemaLabel_->setVisible(caps.hasSchema);
    if (schemaSelect_) schemaSelect_->setVisible(caps.hasSchema);
    if (refreshScopeButton_) refreshScopeButton_->setVisible(caps.hasDatabase || caps.hasSchema);
    if (objectTable_) {
        objectTable_->setColumnHidden(2, !caps.hasDatabase);
        objectTable_->setColumnHidden(3, !caps.hasSchema);
    }
}

void BatchCompilePane::updateSummaryAndActions() {
    const bool anyConn = connectionSelect_->count() > 0;
    const bool interactive = !busy_ && !externalBusy_;
    const auto profileOpt = findProfile(currentProfileId());
    const NamespaceCaps caps = profileOpt ? namespaceCapsForDriver(profileOpt->driver) : NamespaceCaps{false, false};
    applyNamespaceVisibility(profileOpt);
    const bool writable = profileOpt && !profileOpt->readOnly && !profileOpt->http.enabled;
    const int total = objectModel_->totalCount();
    const int visible = objectModel_->visibleCount();
    const int invalid = objectModel_->invalidCount();
    const int checked = objectModel_->checkedCount();

    connectionSelect_->setEnabled(interactive && anyConn);
    databaseSelect_->setEnabled(interactive && anyConn && caps.hasDatabase && databaseSelect_->count() > 0);
    if (clearDatabaseButton_)
        clearDatabaseButton_->setEnabled(interactive && anyConn && caps.hasDatabase && !currentDatabaseName().isEmpty());
    schemaSelect_->setEnabled(interactive && anyConn && caps.hasSchema);
    includeSystemCheck_->setEnabled(interactive && anyConn);
    refreshScopeButton_->setEnabled(interactive && anyConn && (caps.hasDatabase || caps.hasSchema));
    loadButton_->setEnabled(interactive && anyConn);

    statusFilterSelect_->setEnabled(interactive && total > 0);
    typeFilterSelect_->setEnabled(interactive && total > 0);
    searchInput_->setEnabled(interactive);
    selectVisibleButton_->setEnabled(interactive && visible > 0);
    selectInvalidButton_->setEnabled(interactive && invalid > 0);
    clearSelectionButton_->setEnabled(interactive && checked > 0);
    compileCheckedButton_->setEnabled(interactive && writable && checked > 0);
    compileAllInvalidButton_->setEnabled(interactive && writable && invalid > 0);
    stopButton_->setEnabled(busy_);

    if (!busy_ && total > 0) {
        statusLabel_->setText(
            quesail::trText(QStringLiteral("共 %1 个对象 · 当前显示 %2 个 · 无效/告警 %3 个 · 已勾选 %4 个"))
                .arg(total).arg(visible).arg(invalid).arg(checked));
    }
    copyDiagButton_->setEnabled(!diagText_->toPlainText().trimmed().isEmpty());
}

std::optional<quesail::ConnectionProfile> BatchCompilePane::findProfile(const QString &profileId) const {
    if (!profiles_ || profileId.isEmpty())
        return std::nullopt;
    const auto it = std::find_if(profiles_->cbegin(), profiles_->cend(),
                                 [&](const auto &p) { return p.id == profileId; });
    if (it == profiles_->cend())
        return std::nullopt;
    return *it;
}

std::optional<quesail::ConnectionProfile> BatchCompilePane::authenticateProfile(const QString &profileId) {
    if (profileId.isEmpty())
        return std::nullopt;
    if (authenticate_) {
        if (auto p = authenticate_(profileId))
            return p;
    }
    return findProfile(profileId);
}

QString BatchCompilePane::currentProfileId() const {
    return connectionSelect_ ? connectionSelect_->currentData().toString() : QString{};
}

QString BatchCompilePane::currentDatabaseName() const {
    const auto p = findProfile(currentProfileId());
    if (p && !namespaceCapsForDriver(p->driver).hasDatabase)
        return {};
    return databaseSelect_ ? databaseSelect_->currentData().toString().trimmed() : QString{};
}

QStringList BatchCompilePane::currentSchemaNames() const {
    const auto p = findProfile(currentProfileId());
    if (p && !namespaceCapsForDriver(p->driver).hasSchema)
        return {};
    return schemaSelect_ ? schemaSelect_->selectedValues() : QStringList{};
}

QStringList BatchCompilePane::collectCachedSchemas(const QString &profileId,
                                                   const QString &activeDb,
                                                   bool hasDatabase) const {
    QStringList out;
    if (!cachedNamespaces_ || profileId.isEmpty())
        return out;
    const auto cached = cachedNamespaces_(profileId);
    for (const auto &ns : cached) {
        if (ns.kind != QLatin1String("schema") || ns.schema.isEmpty())
            continue;
        if (hasDatabase && !activeDb.isEmpty() && ns.database != activeDb)
            continue;
        if (!out.contains(ns.schema))
            out << ns.schema;
    }
    return out;
}

QVector<quesail::CatalogNode> BatchCompilePane::selectedTableNodes() const {
    QVector<quesail::CatalogNode> out;
    if (!objectTable_ || !objectTable_->selectionModel())
        return out;
    auto rows = objectTable_->selectionModel()->selectedRows(0);
    std::sort(rows.begin(), rows.end(), [](const QModelIndex &a, const QModelIndex &b) {
        return a.row() < b.row();
    });
    for (const QModelIndex &idx : rows) {
        if (const CompileRow *row = objectModel_->rowAtVisible(idx.row()))
            out.push_back(row->node);
    }
    if (out.isEmpty() && objectTable_->currentIndex().isValid()) {
        if (const CompileRow *row = objectModel_->rowAtVisible(objectTable_->currentIndex().row()))
            out.push_back(row->node);
    }
    return out;
}
