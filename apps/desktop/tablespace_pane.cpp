// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "tablespace_pane.hpp"

#include "components.hpp"
#include "quesail/i18n.hpp"
#include "quesail/ui_theme.hpp"
#include "search_highlights.hpp"
#include "tablespace_action_dialog.hpp"
#include "toolbar_menu.hpp"

#include <QAbstractItemView>
#include <QAction>
#include <QColor>
#include <QEvent>
#include <QFrame>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QItemSelectionModel>
#include <QLabel>
#include <QMenu>
#include <QMetaObject>
#include <QPointer>
#include <QSet>
#include <QSignalBlocker>
#include <QSortFilterProxyModel>
#include <QSplitter>
#include <QStackedWidget>
#include <QStandardItem>
#include <QStandardItemModel>
#include <QTabWidget>
#include <QThread>
#include <QTimer>
#include <QTreeView>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <algorithm>
#include <exception>

namespace {

using Action = quesail::TablespaceAction;
using Archetype = quesail::TablespaceStorageArchetype;
using Family = quesail::TablespaceFamily;
using Icon = quesail::ui::QuickActionIcon;
using StatusKind = quesail::ui::TablespaceStatusKind;

constexpr int kSearchBlobRole = Qt::UserRole + 30;
constexpr int kRowAlertRole = Qt::UserRole + 31;

bool isStatusMenuAction(Action action) {
    return action == Action::Online || action == Action::Offline ||
           action == Action::ReadOnly || action == Action::ReadWrite ||
           action == Action::SetDatabaseDefault || action == Action::SetDatabaseTemporaryDefault;
}

bool isDropAction(Action action) {
    return action == Action::Drop || action == Action::DropWithContents;
}

bool isSpaceScopedAction(Action action, Family family) {
    if (action == Action::Create || action == Action::MoveIndex)
        return false;
    if (family != Family::SqlServer && family != Family::Oracle &&
        (action == Action::SetDatabaseDefault || action == Action::SetDatabaseTemporaryDefault))
        return false;
    return true;
}

Icon iconForAction(Action action) {
    if (isDropAction(action) || action == Action::DropFile)
        return Icon::Remove;
    if (action == Action::Create || action == Action::AddFile)
        return Icon::Add;
    if (action == Action::Encrypt || action == Action::Decrypt)
        return Icon::Protection;
    if (action == Action::ResizeFile || action == Action::ConfigureFileGrowth ||
        action == Action::SetAutoExtendSize || action == Action::ResizeMaxSize ||
        action == Action::ConfigureDb2Growth || action == Action::SetDb2Prefetch ||
        action == Action::SetFileLimit || action == Action::SetLogging ||
        action == Action::SetForceLogging || action == Action::SetPlannerCost ||
        action == Action::Shrink)
        return Icon::Settings;
    return Icon::Edit;
}

QColor withAlpha(const QString &hex, qreal alpha) {
    QColor c(hex);
    if (c.isValid())
        c.setAlphaF(std::clamp(alpha, qreal(0.0), qreal(1.0)));
    return c;
}

QString headerForColumn(TablespacePane::ColumnId col, const quesail::TablespaceSurfaceMeta &meta) {
    switch (col) {
    case TablespacePane::ColumnId::Name:
        return meta.entityLabel;
    case TablespacePane::ColumnId::Type:
        return quesail::trText(QStringLiteral("类型"));
    case TablespacePane::ColumnId::Owner:
        return quesail::trText(QStringLiteral("所有者"));
    case TablespacePane::ColumnId::Capacity:
        return meta.hasUsagePercent
                   ? quesail::trText(QStringLiteral("已用 / 总容量"))
                   : quesail::trText(QStringLiteral("文件大小"));
    case TablespacePane::ColumnId::Usage:
        return quesail::trText(QStringLiteral("使用率"));
    case TablespacePane::ColumnId::Status:
        return quesail::trText(QStringLiteral("状态"));
    case TablespacePane::ColumnId::AutoExtend:
        return quesail::trText(QStringLiteral("自动扩展"));
    case TablespacePane::ColumnId::MaxSize:
        return quesail::trText(QStringLiteral("配额上限"));
    case TablespacePane::ColumnId::Encryption:
        return quesail::trText(QStringLiteral("加密"));
    case TablespacePane::ColumnId::Path:
        return meta.archetype == Archetype::DirectoryBacked
                   ? quesail::trText(QStringLiteral("存储目录"))
                   : meta.archetype == Archetype::PolicyBacked
                         ? quesail::trText(QStringLiteral("策略 / 磁盘"))
                         : quesail::trText(QStringLiteral("文件 / 路径"));
    case TablespacePane::ColumnId::Comment:
        return quesail::trText(QStringLiteral("注释"));
    }
    return {};
}

class TablespaceListProxy final : public QSortFilterProxyModel {
public:
    explicit TablespaceListProxy(int nameCol, QObject *parent = nullptr)
        : QSortFilterProxyModel(parent), nameCol_(nameCol) {
        setSortRole(quesail::ui::kTablespaceSortRole);
        setDynamicSortFilter(true);
    }

    void setCriteria(const QString &query, bool alertOnly) {
        query_ = query.trimmed();
        alertOnly_ = alertOnly;
        invalidateFilter();
    }

protected:
    bool filterAcceptsRow(int sourceRow, const QModelIndex &sourceParent) const override {
        const auto *m = sourceModel();
        if (!m)
            return true;
        const QModelIndex keyIdx = m->index(sourceRow, nameCol_, sourceParent);
        if (alertOnly_ && !keyIdx.data(kRowAlertRole).toBool())
            return false;
        if (!query_.isEmpty()) {
            const QString blob = keyIdx.data(kSearchBlobRole).toString();
            if (!blob.contains(query_, Qt::CaseInsensitive))
                return false;
        }
        return true;
    }

    bool lessThan(const QModelIndex &left, const QModelIndex &right) const override {
        const QVariant lv = left.data(quesail::ui::kTablespaceSortRole);
        const QVariant rv = right.data(quesail::ui::kTablespaceSortRole);
        if (lv.isValid() && rv.isValid() && lv.userType() == rv.userType()) {
            if (lv.userType() == QMetaType::LongLong)
                return lv.toLongLong() < rv.toLongLong();
            if (lv.userType() == QMetaType::Double)
                return lv.toDouble() < rv.toDouble();
            if (lv.userType() == QMetaType::Int)
                return lv.toInt() < rv.toInt();
        }
        return QSortFilterProxyModel::lessThan(left, right);
    }

private:
    int nameCol_ = 0;
    QString query_;
    bool alertOnly_ = false;
};

} // namespace

TablespacePane::TablespacePane(quesail::ConnectionProfile profile,
                               const quesail::CatalogNode &initialNode,
                               std::optional<Action> initialAction,
                               ProfileResolver profileResolver,
                               MutatedCallback onMutated,
                               QWidget *parent)
    : WorkspacePane(parent),
      profile_(std::move(profile)),
      activeNode_(initialNode),
      profileResolver_(std::move(profileResolver)),
      onMutated_(std::move(onMutated)),
      family_(quesail::tablespaceFamily(profile_.driver)),
      meta_(quesail::tablespaceSurfaceMeta(profile_.driver)) {
    kind = quesail::WorkspaceTabKind::Definition;
    profileId = profile_.id;
    database = !initialNode.database.isEmpty() ? initialNode.database : profile_.database;
    setObjectName(QStringLiteral("tablespacePane"));

    folderNode_.kind = meta_.folderKind;
    folderNode_.database = meta_.databaseScoped ? (!initialNode.database.isEmpty() ? initialNode.database : profile_.database) : QString{};
    folderNode_.schema = meta_.databaseScoped ? initialNode.schema : QString{};
    if (initialNode.kind == meta_.itemKind)
        spaces_.append(initialNode);

    computeColumns();
    buildUi();
    applyThemeStyles();
    quesail::ui::bindThemeRefresh(this, [this] { applyThemeStyles(); });
    focusNode(initialNode, initialAction);
}

TablespacePane::~TablespacePane() {
    if (cancel_)
        cancel_->store(true);
}

void TablespacePane::computeColumns() {
    columns_.clear();
    columns_.append(ColumnId::Name);

    switch (meta_.archetype) {
    case Archetype::FileBacked:
        columns_.append(ColumnId::Type);
        columns_.append(ColumnId::Capacity);
        columns_.append(ColumnId::Usage);
        columns_.append(ColumnId::Status);
        if (meta_.hasAutoExtendColumn)
            columns_.append(ColumnId::AutoExtend);
        columns_.append(ColumnId::Path);
        break;
    case Archetype::DirectoryBacked:
        if (meta_.hasOwnerColumn)
            columns_.append(ColumnId::Owner);
        columns_.append(ColumnId::Path);
        if (quesail::hasGaussDatabaseNode(profile_.driver) ||
            quesail::usesGaussWireCatalog(profile_.driver) ||
            family_ == Family::GBase8a ||
            profile_.driver == quesail::DatabaseKind::Kingbase) {
            columns_.append(ColumnId::MaxSize);
        }
        if (meta_.hasStatusColumn)
            columns_.append(ColumnId::Status);
        columns_.append(ColumnId::Comment);
        break;
    case Archetype::Managed:
        columns_.append(ColumnId::Type);
        if (meta_.hasCapacityMetrics)
            columns_.append(ColumnId::Capacity);
        if (meta_.hasUsagePercent)
            columns_.append(ColumnId::Usage);
        if (meta_.hasStatusColumn)
            columns_.append(ColumnId::Status);
        if (meta_.hasAutoExtendColumn)
            columns_.append(ColumnId::AutoExtend);
        if (family_ == Family::MySql || family_ == Family::OceanBaseMySql || family_ == Family::OceanBaseOracle)
            columns_.append(ColumnId::Encryption);
        columns_.append(ColumnId::Path);
        break;
    case Archetype::PolicyBacked:
        if (meta_.hasOwnerColumn)
            columns_.append(ColumnId::Owner);
        if (meta_.hasCapacityMetrics)
            columns_.append(ColumnId::Capacity);
        if (meta_.hasStatusColumn)
            columns_.append(ColumnId::Status);
        columns_.append(ColumnId::Path);
        columns_.append(ColumnId::Comment);
        break;
    }

    nameCol_ = 0;
    usageCol_ = columns_.indexOf(ColumnId::Usage);
    statusCol_ = columns_.indexOf(ColumnId::Status);
}

QJsonObject TablespacePane::sessionState() const {
    return QJsonObject{
        {QStringLiteral("kind"), QStringLiteral("tablespacePane")},
        {QStringLiteral("profileId"), profileId},
        {QStringLiteral("database"), database},
        {QStringLiteral("tablespace"), activeNode_.object}
    };
}

void TablespacePane::changeEvent(QEvent *event) {
    WorkspacePane::changeEvent(event);
    if (event->type() == QEvent::PaletteChange || event->type() == QEvent::ApplicationPaletteChange)
        applyThemeStyles();
}

void TablespacePane::buildUi() {
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(14, 10, 14, 10);
    root->setSpacing(8);

    // Compact header title
    auto *header = new QHBoxLayout;
    header->setSpacing(8);
    iconLabel_ = new QLabel(this);
    iconLabel_->setPixmap(quesail::ui::databaseIcon(profile_.driver).pixmap(18, 18));
    titleLabel_ = new QLabel(this);
    quesail::ui::applyRelativeFont(titleLabel_, 1, true);
    header->addWidget(iconLabel_);
    header->addWidget(titleLabel_);
    header->addStretch(1);
    root->addLayout(header);

    // Single-row adaptive action toolbar
    auto *toolbar = new QHBoxLayout;
    toolbar->setSpacing(6);

    newSpaceBtn_ = new quesail::ui::PushButton(
        meta_.newActionLabel.isEmpty() ? quesail::trText(QStringLiteral("新建表空间")) : meta_.newActionLabel, this);
    newSpaceBtn_->setObjectName(QStringLiteral("tablespacePaneNewBtn"));
    newSpaceBtn_->setProperty("primary", true);
    newSpaceBtn_->setIcon(quesail::ui::quickActionIcon(Icon::Add, false, Qt::white));
    newSpaceBtn_->setVisible(!meta_.readOnlySurface && !meta_.newActionLabel.isEmpty());

    primaryBtn1_ = new quesail::ui::PushButton(QString{}, this);
    primaryBtn1_->setObjectName(QStringLiteral("tablespacePanePrimaryBtn1"));
    primaryBtn1_->setVisible(false);

    primaryBtn2_ = new quesail::ui::PushButton(QString{}, this);
    primaryBtn2_->setObjectName(QStringLiteral("tablespacePanePrimaryBtn2"));
    primaryBtn2_->setVisible(false);

    statusMenuBtn_ = new quesail::ui::Button(quesail::trText(QStringLiteral("状态")),
                                             QStringLiteral("tablespacePaneStatusBtn"), this);
    statusMenu_ = quesail::ui::attachToolbarMenu(statusMenuBtn_, Qt::AlignLeft);
    statusMenuBtn_->setVisible(false);

    moreMenuBtn_ = new quesail::ui::Button(quesail::trText(QStringLiteral("更多")),
                                           QStringLiteral("tablespacePaneMoreBtn"), this);
    moreMenu_ = quesail::ui::attachToolbarMenu(moreMenuBtn_, Qt::AlignLeft);
    moreMenuBtn_->setVisible(false);

    dropBtn_ = new quesail::ui::PushButton(quesail::trText(QStringLiteral("删除")), this);
    dropBtn_->setObjectName(QStringLiteral("tablespacePaneDropBtn"));
    dropBtn_->setIcon(quesail::ui::quickActionIcon(Icon::Remove, false));
    dropBtn_->setVisible(!meta_.readOnlySurface);
    dropBtn_->setEnabled(false);

    searchInput_ = new quesail::ui::TextInput(this);
    searchInput_->setObjectName(QStringLiteral("tablespaceSearchInput"));
    searchInput_->setPlaceholderText(quesail::trText(QStringLiteral("搜索名称、路径或所有者")));
    searchInput_->setClearButtonEnabled(true);
    searchInput_->addAction(quesail::ui::quickActionIcon(Icon::Search, false), QLineEdit::LeadingPosition);
    searchInput_->setMinimumWidth(190);
    searchInput_->setMaximumWidth(280);

    detailToggleBtn_ = new quesail::ui::PushButton(quesail::trText(QStringLiteral("详情")), this);
    detailToggleBtn_->setObjectName(QStringLiteral("tablespaceToggleDetailBtn"));
    detailToggleBtn_->setIcon(quesail::ui::quickActionIcon(Icon::LayoutBelow, false));
    detailToggleBtn_->setCheckable(true);
    detailToggleBtn_->setChecked(true);

    refreshBtn_ = new quesail::ui::PushButton(quesail::trText(QStringLiteral("刷新")), this);
    refreshBtn_->setObjectName(QStringLiteral("tablespacePaneRefreshBtn"));
    refreshBtn_->setIcon(quesail::ui::quickActionIcon(Icon::Refresh, false));

    toolbar->addWidget(newSpaceBtn_);
    toolbar->addWidget(primaryBtn1_);
    toolbar->addWidget(primaryBtn2_);
    toolbar->addWidget(statusMenuBtn_);
    toolbar->addWidget(moreMenuBtn_);
    toolbar->addWidget(dropBtn_);
    toolbar->addStretch(1);
    toolbar->addWidget(searchInput_);
    toolbar->addWidget(detailToggleBtn_);
    toolbar->addWidget(refreshBtn_);
    root->addLayout(toolbar);

    // Main vertical splitter: upper list + summary bar / lower collapsible detail drawer
    mainSplit_ = new QSplitter(Qt::Vertical, this);
    mainSplit_->setChildrenCollapsible(false);
    mainSplit_->addWidget(buildListCard(mainSplit_));
    mainSplit_->addWidget(buildDetailCard(mainSplit_));
    mainSplit_->setStretchFactor(0, 65);
    mainSplit_->setStretchFactor(1, 35);
    mainSplit_->setSizes(QList<int>{420, 220});
    root->addWidget(mainSplit_, 1);

    quesail::ui::bindViewSearchHighlight(listView_, searchInput_);

    // Wire toolbar signals
    connect(refreshBtn_, &QPushButton::clicked, this, &TablespacePane::refresh);
    connect(retryListBtn_, &QPushButton::clicked, this, &TablespacePane::loadSpacesAsync);
    connect(newSpaceBtn_, &QPushButton::clicked, this, [this] { openActionDialog(Action::Create); });
    connect(emptyCreateBtn_, &QPushButton::clicked, this, [this] { openActionDialog(Action::Create); });
    connect(primaryBtn1_, &QPushButton::clicked, this, [this] {
        if (primaryAction1_)
            openActionDialog(*primaryAction1_);
    });
    connect(primaryBtn2_, &QPushButton::clicked, this, [this] {
        if (primaryAction2_)
            openActionDialog(*primaryAction2_);
    });
    connect(dropBtn_, &QPushButton::clicked, this, [this] {
        if (dropAction_)
            openActionDialog(*dropAction_);
    });
    connect(searchInput_, &QLineEdit::textChanged, this, [this] { applyFilters(); });
    connect(detailToggleBtn_, &QPushButton::toggled, this, &TablespacePane::setDetailVisible);
    connect(alertFilterBtn_, &QPushButton::clicked, this, [this] {
        alertFilterOnly_ = alertFilterBtn_->isChecked();
        applyFilters();
    });
}

QWidget *TablespacePane::buildListCard(QWidget *parent) {
    listCard_ = new QFrame(parent);
    listCard_->setObjectName(QStringLiteral("tablespaceListCard"));
    auto *layout = new QVBoxLayout(listCard_);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);

    // Inline error banner
    listErrorBanner_ = new QFrame(listCard_);
    listErrorBanner_->setObjectName(QStringLiteral("tablespaceListErrorBanner"));
    auto *errLayout = new QHBoxLayout(listErrorBanner_);
    errLayout->setContentsMargins(12, 6, 12, 6);
    errLayout->setSpacing(8);
    listErrorLabel_ = new QLabel(listErrorBanner_);
    listErrorLabel_->setWordWrap(true);
    listErrorLabel_->setProperty("i18nSkip", true);
    retryListBtn_ = new quesail::ui::PushButton(quesail::trText(QStringLiteral("重试")), listErrorBanner_);
    errLayout->addWidget(listErrorLabel_, 1);
    errLayout->addWidget(retryListBtn_);
    listErrorBanner_->setVisible(false);
    layout->addWidget(listErrorBanner_);

    listStack_ = new QStackedWidget(listCard_);

    QStringList headers;
    headers.reserve(columns_.size());
    for (ColumnId col : columns_)
        headers.append(headerForColumn(col, meta_));

    tableModel_ = new QStandardItemModel(0, int(columns_.size()), this);
    tableModel_->setHorizontalHeaderLabels(headers);
    filterProxy_ = new TablespaceListProxy(nameCol_, this);
    filterProxy_->setSourceModel(tableModel_);

    listView_ = new QTreeView(listStack_);
    listView_->setObjectName(QStringLiteral("tablespaceListView"));
    listView_->setModel(filterProxy_);
    listView_->setRootIsDecorated(false);
    listView_->setAlternatingRowColors(true);
    listView_->setSortingEnabled(true);
    listView_->setSelectionBehavior(QAbstractItemView::SelectRows);
    listView_->setSelectionMode(QAbstractItemView::SingleSelection);
    listView_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    listView_->setUniformRowHeights(true);
    listView_->setContextMenuPolicy(Qt::CustomContextMenu);
    usageDelegate_ = new quesail::ui::TablespaceUsageDelegate(usageCol_, statusCol_, listView_);
    listView_->setItemDelegate(usageDelegate_);
    listView_->setProperty("i18nSkip", true);
    listView_->header()->setStretchLastSection(true);

    for (int i = 0; i < int(columns_.size()); ++i) {
        int w = 140;
        switch (columns_.at(i)) {
        case ColumnId::Name: w = 185; break;
        case ColumnId::Type: w = 98; break;
        case ColumnId::Owner: w = 130; break;
        case ColumnId::Capacity: w = 150; break;
        case ColumnId::Usage: w = 135; break;
        case ColumnId::Status: w = 92; break;
        case ColumnId::AutoExtend: w = 110; break;
        case ColumnId::MaxSize: w = 110; break;
        case ColumnId::Encryption: w = 96; break;
        case ColumnId::Path: w = 240; break;
        case ColumnId::Comment: w = 200; break;
        }
        listView_->setColumnWidth(i, w);
    }
    listView_->sortByColumn(nameCol_, Qt::AscendingOrder);

    connect(listView_->selectionModel(), &QItemSelectionModel::currentRowChanged, this,
            [this](const QModelIndex &current, const QModelIndex &) {
                if (!current.isValid()) {
                    syncToolbarAndSelectionHeader();
                    return;
                }
                const QString objName = filterProxy_->index(current.row(), nameCol_)
                                            .data(quesail::ui::kTablespaceObjectNameRole)
                                            .toString();
                if (!objName.isEmpty() && objName != activeNode_.object) {
                    const int idx = findSpaceIndex(objName);
                    if (idx >= 0) {
                        activeNode_ = spaces_.at(idx);
                        updateHeaderTitle();
                        syncToolbarAndSelectionHeader();
                        if (detailsCache_.contains(activeNode_.object))
                            details_ = detailsCache_.value(activeNode_.object);
                        else
                            details_ = {};
                        populateDetailsViews(details_);
                        loadDetailsAsync();
                    }
                } else {
                    syncToolbarAndSelectionHeader();
                }
            });
    connect(listView_, &QTreeView::doubleClicked, this, [this](const QModelIndex &idx) {
        if (!idx.isValid())
            return;
        setDetailVisible(true);
    });
    connect(listView_, &QTreeView::customContextMenuRequested, this, &TablespacePane::showListContextMenu);

    // Empty state page
    auto *emptyPage = new QWidget(listStack_);
    auto *emptyLayout = new QVBoxLayout(emptyPage);
    emptyLayout->setAlignment(Qt::AlignCenter);
    emptyLayout->setSpacing(10);
    emptyTitleLabel_ = new QLabel(quesail::trText(QStringLiteral("暂无记录")), emptyPage);
    quesail::ui::applyRelativeFont(emptyTitleLabel_, 1, true);
    emptyCreateBtn_ = new quesail::ui::PushButton(
        meta_.newActionLabel.isEmpty() ? quesail::trText(QStringLiteral("新建表空间")) : meta_.newActionLabel,
        emptyPage);
    emptyCreateBtn_->setProperty("primary", true);
    emptyCreateBtn_->setIcon(quesail::ui::quickActionIcon(Icon::Add, false, Qt::white));
    emptyCreateBtn_->setVisible(!meta_.readOnlySurface && !meta_.newActionLabel.isEmpty());
    emptyLayout->addWidget(emptyTitleLabel_, 0, Qt::AlignCenter);
    emptyLayout->addWidget(emptyCreateBtn_, 0, Qt::AlignCenter);

    listStack_->addWidget(listView_);
    listStack_->addWidget(emptyPage);
    layout->addWidget(listStack_, 1);

    // Single-line summary bar
    summaryBar_ = new QFrame(listCard_);
    summaryBar_->setObjectName(QStringLiteral("tablespaceSummaryBar"));
    auto *sumLayout = new QHBoxLayout(summaryBar_);
    sumLayout->setContentsMargins(10, 5, 10, 5);
    sumLayout->setSpacing(8);
    summaryLabel_ = new QLabel(summaryBar_);
    summaryLabel_->setObjectName(QStringLiteral("tablespaceSummaryLabel"));
    summaryLabel_->setProperty("i18nSkip", true);
    alertFilterBtn_ = new quesail::ui::PushButton(QString{}, summaryBar_);
    alertFilterBtn_->setObjectName(QStringLiteral("tablespaceAlertFilterBtn"));
    alertFilterBtn_->setCheckable(true);
    alertFilterBtn_->setVisible(false);
    sumLayout->addWidget(summaryLabel_);
    sumLayout->addWidget(alertFilterBtn_);
    sumLayout->addStretch(1);
    layout->addWidget(summaryBar_);

    return listCard_;
}

QWidget *TablespacePane::buildDetailCard(QWidget *parent) {
    detailCard_ = new QFrame(parent);
    detailCard_->setObjectName(QStringLiteral("tablespaceDetailCard"));
    auto *layout = new QVBoxLayout(detailCard_);
    layout->setContentsMargins(10, 7, 10, 8);
    layout->setSpacing(6);

    auto *selBar = new QHBoxLayout;
    selBar->setSpacing(8);
    selectedNameLabel_ = new QLabel(quesail::trText(QStringLiteral("未选择对象")), detailCard_);
    selectedNameLabel_->setProperty("i18nSkip", true);
    quesail::ui::applyRelativeFont(selectedNameLabel_, 0, true);
    selectedStatusPill_ = new QLabel(detailCard_);
    selectedStatusPill_->setProperty("i18nSkip", true);
    selectedStatusPill_->setVisible(false);
    collapseDetailBtn_ = new quesail::ui::PushButton(quesail::trText(QStringLiteral("收起")), detailCard_);
    collapseDetailBtn_->setObjectName(QStringLiteral("tablespaceCollapseDetailBtn"));
    collapseDetailBtn_->setIcon(quesail::ui::quickActionIcon(Icon::Down, false));
    collapseDetailBtn_->setFlat(true);

    selBar->addWidget(selectedNameLabel_);
    selBar->addWidget(selectedStatusPill_);
    selBar->addStretch(1);
    selBar->addWidget(collapseDetailBtn_);
    layout->addLayout(selBar);

    connect(collapseDetailBtn_, &QPushButton::clicked, this, [this] { setDetailVisible(false); });

    // Properties tree (shared across all archetypes)
    propsTree_ = new QTreeWidget(detailCard_);
    propsTree_->setObjectName(QStringLiteral("tablespacePropsTree"));
    propsTree_->setHeaderLabels(QStringList{
        quesail::trText(QStringLiteral("属性")),
        quesail::trText(QStringLiteral("值"))
    });
    propsTree_->setRootIsDecorated(false);
    propsTree_->setAlternatingRowColors(true);
    propsTree_->header()->setStretchLastSection(true);
    propsTree_->setColumnWidth(0, 170);
    propsTree_->setItemDelegate(new quesail::ui::TablespacePropertyValueDelegate(propsTree_));
    propsTree_->setProperty("i18nSkip", true);

    if (meta_.hasDataFiles) {
        detailTabs_ = new QTabWidget(detailCard_);
        detailTabs_->setObjectName(QStringLiteral("tablespaceDetailTabs"));
        detailTabs_->addTab(propsTree_, quesail::trText(QStringLiteral("概览与属性")));

        auto *filesPage = new QWidget(detailTabs_);
        auto *filesLayout = new QVBoxLayout(filesPage);
        filesLayout->setContentsMargins(0, 6, 0, 0);
        filesLayout->setSpacing(6);

        if (!meta_.readOnlySurface) {
            auto *fileBar = new QHBoxLayout;
            fileBar->setSpacing(6);
            fileAddBtn_ = new quesail::ui::PushButton(quesail::trText(QStringLiteral("添加文件")), filesPage);
            fileAddBtn_->setIcon(quesail::ui::quickActionIcon(Icon::Add, false));
            fileResizeBtn_ = new quesail::ui::PushButton(quesail::trText(QStringLiteral("调整大小")), filesPage);
            fileGrowthBtn_ = new quesail::ui::PushButton(quesail::trText(QStringLiteral("自动扩展")), filesPage);
            fileRenameBtn_ = new quesail::ui::PushButton(quesail::trText(QStringLiteral("重命名文件")), filesPage);
            fileDropBtn_ = new quesail::ui::PushButton(quesail::trText(QStringLiteral("删除空文件")), filesPage);
            fileDropBtn_->setIcon(quesail::ui::quickActionIcon(Icon::Remove, false));
            fileBar->addWidget(fileAddBtn_);
            fileBar->addWidget(fileResizeBtn_);
            fileBar->addWidget(fileGrowthBtn_);
            fileBar->addWidget(fileRenameBtn_);
            fileBar->addWidget(fileDropBtn_);
            fileBar->addStretch(1);
            filesLayout->addLayout(fileBar);

            connect(fileAddBtn_, &QPushButton::clicked, this, [this] { openActionDialog(Action::AddFile); });
            connect(fileResizeBtn_, &QPushButton::clicked, this, [this] {
                openActionDialog(Action::ResizeFile, selectedFileIdentity());
            });
            connect(fileGrowthBtn_, &QPushButton::clicked, this, [this] {
                openActionDialog(Action::ConfigureFileGrowth, selectedFileIdentity());
            });
            connect(fileRenameBtn_, &QPushButton::clicked, this, [this] {
                openActionDialog(Action::RenameFile, selectedFileIdentity());
            });
            connect(fileDropBtn_, &QPushButton::clicked, this, [this] {
                openActionDialog(Action::DropFile, selectedFileIdentity());
            });
        }

        filesTree_ = new QTreeWidget(filesPage);
        filesTree_->setObjectName(QStringLiteral("tablespaceFilesTree"));
        filesTree_->setHeaderLabels(QStringList{
            quesail::trText(QStringLiteral("路径 / 名称")),
            quesail::trText(QStringLiteral("当前大小")),
            quesail::trText(QStringLiteral("自动扩展")),
            quesail::trText(QStringLiteral("扩展步长")),
            quesail::trText(QStringLiteral("最大限制"))
        });
        filesTree_->setRootIsDecorated(false);
        filesTree_->setAlternatingRowColors(true);
        filesTree_->header()->setStretchLastSection(true);
        filesTree_->setColumnWidth(0, 290);
        filesTree_->setColumnWidth(1, 96);
        filesTree_->setColumnWidth(2, 92);
        filesTree_->setColumnWidth(3, 96);
        filesTree_->setProperty("i18nSkip", true);
        filesLayout->addWidget(filesTree_, 1);

        connect(filesTree_, &QTreeWidget::currentItemChanged, this, [this](QTreeWidgetItem *, QTreeWidgetItem *) {
            syncFileToolbar();
        });
        connect(filesTree_, &QTreeWidget::itemDoubleClicked, this, [this](QTreeWidgetItem *item, int) {
            if (!item || meta_.readOnlySurface)
                return;
            const auto selected = currentSelectedNode();
            if (selected && spaceScopedActions(*selected).contains(Action::ResizeFile))
                openActionDialog(Action::ResizeFile, item->data(0, Qt::UserRole).toString());
        });

        detailTabs_->addTab(filesPage, meta_.filesSectionTitle);
        layout->addWidget(detailTabs_, 1);
    } else {
        layout->addWidget(propsTree_, 1);
    }

    return detailCard_;
}

bool TablespacePane::isDetailVisible() const {
    return detailExpanded_ && detailCard_ && !detailCard_->isHidden();
}

void TablespacePane::setDetailVisible(bool visible) {
    detailExpanded_ = visible;
    if (detailCard_)
        detailCard_->setVisible(visible);
    if (detailToggleBtn_) {
        const QSignalBlocker blocker(detailToggleBtn_);
        detailToggleBtn_->setChecked(visible);
    }
    if (visible && mainSplit_) {
        const QList<int> sizes = mainSplit_->sizes();
        const int total = sizes.value(0) + sizes.value(1);
        if (total > 0 && sizes.value(1) < 120)
            mainSplit_->setSizes(QList<int>{int(total * 0.65), int(total * 0.35)});
    }
}

void TablespacePane::applyThemeStyles() {
    if (applyingTheme_)
        return;
    applyingTheme_ = true;
    const auto &c = quesail::activeThemeSpec().colors;
    const QString cardCss = QStringLiteral("background: %1; border: 1px solid %2; border-radius: 6px;")
                                .arg(c.bgSurface, c.borderSubtle);
    if (listCard_)
        listCard_->setStyleSheet(QStringLiteral("QFrame#tablespaceListCard { %1 }").arg(cardCss));
    if (detailCard_)
        detailCard_->setStyleSheet(QStringLiteral("QFrame#tablespaceDetailCard { %1 }").arg(cardCss));
    if (summaryBar_) {
        summaryBar_->setStyleSheet(QStringLiteral(
            "QFrame#tablespaceSummaryBar { background: %1; border-top: 1px solid %2; }")
            .arg(c.bgSubtle, c.borderSubtle));
    }
    if (summaryLabel_)
        summaryLabel_->setStyleSheet(QStringLiteral("color: %1;").arg(c.textSecondary));
    if (alertFilterBtn_) {
        alertFilterBtn_->setStyleSheet(QStringLiteral(
            "QPushButton { color: %1; background: %2; border: 1px solid %3; border-radius: 10px; padding: 1px 8px; }"
            "QPushButton:checked { background: %4; color: %5; border-color: %1; }")
            .arg(c.danger, withAlpha(c.danger, 0.10).name(QColor::HexArgb),
                 withAlpha(c.danger, 0.35).name(QColor::HexArgb), c.danger, c.accentText));
    }
    if (listErrorBanner_) {
        listErrorBanner_->setStyleSheet(QStringLiteral(
            "QFrame#tablespaceListErrorBanner { background: %1; border-bottom: 1px solid %2; }")
            .arg(withAlpha(c.danger, 0.10).name(QColor::HexArgb), withAlpha(c.danger, 0.35).name(QColor::HexArgb)));
    }
    if (listErrorLabel_)
        listErrorLabel_->setStyleSheet(QStringLiteral("color: %1;").arg(c.danger));
    if (titleLabel_)
        titleLabel_->setStyleSheet(QStringLiteral("color: %1;").arg(c.textPrimary));
    if (selectedNameLabel_)
        selectedNameLabel_->setStyleSheet(QStringLiteral("color: %1;").arg(c.textPrimary));
    if (emptyTitleLabel_)
        emptyTitleLabel_->setStyleSheet(QStringLiteral("color: %1;").arg(c.textSecondary));
    if (newSpaceBtn_)
        newSpaceBtn_->setIcon(quesail::ui::quickActionIcon(Icon::Add, false, Qt::white));
    if (emptyCreateBtn_)
        emptyCreateBtn_->setIcon(quesail::ui::quickActionIcon(Icon::Add, false, Qt::white));
    if (detailToggleBtn_)
        detailToggleBtn_->setIcon(quesail::ui::quickActionIcon(Icon::LayoutBelow, false));
    if (collapseDetailBtn_)
        collapseDetailBtn_->setIcon(quesail::ui::quickActionIcon(Icon::Down, false));
    syncToolbarAndSelectionHeader();
    if (listView_)
        listView_->viewport()->update();
    if (propsTree_)
        propsTree_->viewport()->update();
    applyingTheme_ = false;
}

void TablespacePane::updateHeaderTitle() {
    QString title = QStringLiteral("%1 · %2").arg(meta_.paneTitlePrefix, profile_.name);
    if (meta_.databaseScoped && !database.isEmpty())
        title = QStringLiteral("%1 (%2)").arg(title, database);
    titleLabel_->setText(title);
}

void TablespacePane::focusNode(const quesail::CatalogNode &node, std::optional<Action> initialAction) {
    if (!node.database.isEmpty())
        database = node.database;
    if (meta_.databaseScoped) {
        if (!node.database.isEmpty())
            folderNode_.database = node.database;
        if (!node.schema.isEmpty())
            folderNode_.schema = node.schema;
    } else {
        folderNode_.database.clear();
        folderNode_.schema.clear();
    }

    activeNode_ = node;
    if (node.kind == meta_.itemKind && !node.object.isEmpty()) {
        pendingSelectName_ = node.object;
        if (findSpaceIndex(node.object) < 0)
            spaces_.append(node);
    }
    updateHeaderTitle();
    rebuildTableModel();
    syncToolbarAndSelectionHeader();
    loadSpacesAsync();
    if (node.kind == meta_.itemKind && !node.object.isEmpty())
        loadDetailsAsync();

    if (initialAction) {
        const Action act = *initialAction;
        QPointer<TablespacePane> self(this);
        QTimer::singleShot(0, this, [self, act] {
            if (!self)
                return;
            if (act == Action::Create)
                self->openActionDialog(Action::Create);
            else if (self->currentSelectedNode())
                self->openActionDialog(act);
        });
    }
}

void TablespacePane::refresh() {
    loadSpacesAsync();
    if (currentSelectedNode())
        loadDetailsAsync();
}

void TablespacePane::openActionDialog(Action action, const QString &initialFileIdentity) {
    if (meta_.readOnlySurface)
        return;
    quesail::CatalogNode target = folderNode_;
    if (action != Action::Create) {
        const auto selected = currentSelectedNode();
        if (!selected)
            return;
        target = *selected;
    }
    const QVariantList files = details_.settings.value(QStringLiteral("files")).toList();
    auto *dlg = new quesail::ui::TablespaceActionDialog(
        profile_, target, action, existingSpaceNames(), files, initialFileIdentity, profileResolver_, this);
    dlg->setAttribute(Qt::WA_DeleteOnClose);
    connect(dlg, &quesail::ui::TablespaceActionDialog::applied, this,
            [this, target](const QString &name, Action act) {
                detailsCache_.remove(target.object);
                if (onMutated_) {
                    quesail::CatalogNode notifyNode = target;
                    if (!meta_.databaseScoped) {
                        notifyNode.database.clear();
                        notifyNode.schema.clear();
                    } else if (notifyNode.database.isEmpty()) {
                        notifyNode.database = folderNode_.database;
                    }
                    onMutated_(notifyNode, act);
                }
                if (act == Action::Drop || act == Action::DropWithContents) {
                    activeNode_ = folderNode_;
                    details_ = {};
                    populateDetailsViews(details_);
                } else if ((act == Action::Create || act == Action::Rename) && !name.isEmpty()) {
                    pendingSelectName_ = name;
                    activeNode_.object = name;
                    activeNode_.name = name;
                }
                refresh();
            });
    dlg->open();
}

void TablespacePane::setTablespacesForTest(const QVector<quesail::CatalogNode> &spaces) {
    spaces_ = spaces;
    clearListError();
    rebuildTableModel();
    if (!spaces_.isEmpty() && !currentSelectedNode())
        selectSpaceByName(spaces_.first().object, false);
    syncToolbarAndSelectionHeader();
}

void TablespacePane::setDetailsForTest(const QString &spaceName, const quesail::CatalogObjectDetails &details) {
    detailsCache_.insert(spaceName, details);
    const int idx = findSpaceIndex(spaceName);
    if (idx >= 0) {
        updateRowInModel(idx, spaces_.at(idx));
        updateSummaryBar();
        applyFilters();
    }
    if (activeNode_.object == spaceName) {
        details_ = details;
        populateDetailsViews(details_);
        syncToolbarAndSelectionHeader();
    }
}

int TablespacePane::visibleTablespaceCount() const {
    return filterProxy_ ? filterProxy_->rowCount() : 0;
}

int TablespacePane::columnCountForTest() const {
    return int(columns_.size());
}

QStringList TablespacePane::columnHeadersForTest() const {
    QStringList out;
    out.reserve(columns_.size());
    for (ColumnId col : columns_)
        out.append(headerForColumn(col, meta_));
    return out;
}

int TablespacePane::findSpaceIndex(const QString &name) const {
    for (int i = 0; i < int(spaces_.size()); ++i) {
        if (spaces_.at(i).object == name)
            return i;
    }
    return -1;
}

QStringList TablespacePane::existingSpaceNames() const {
    QStringList names;
    names.reserve(spaces_.size());
    for (const auto &n : spaces_)
        names.append(n.object);
    return names;
}

QString TablespacePane::selectedFileIdentity() const {
    if (!filesTree_)
        return {};
    auto *item = filesTree_->currentItem();
    return item ? item->data(0, Qt::UserRole).toString() : QString{};
}

std::optional<quesail::CatalogNode> TablespacePane::currentSelectedNode() const {
    if (activeNode_.kind == meta_.itemKind && !activeNode_.object.isEmpty()) {
        const int idx = findSpaceIndex(activeNode_.object);
        if (idx >= 0)
            return spaces_.at(idx);
        return activeNode_;
    }
    return std::nullopt;
}

QVector<Action> TablespacePane::spaceScopedActions(const quesail::CatalogNode &node) const {
    if (meta_.readOnlySurface)
        return {};
    QVector<Action> out;
    for (const Action a : quesail::tablespaceActions(profile_, node)) {
        if (isSpaceScopedAction(a, family_))
            out.append(a);
    }
    return out;
}

void TablespacePane::rebuildTableModel() {
    tableModel_->removeRows(0, tableModel_->rowCount());
    tableModel_->insertRows(0, int(spaces_.size()));
    for (int i = 0; i < int(spaces_.size()); ++i)
        updateRowInModel(i, spaces_.at(i));

    updateSummaryBar();
    applyFilters();
    updateEmptyState();

    const QString target = !pendingSelectName_.isEmpty() ? pendingSelectName_ : activeNode_.object;
    if (!target.isEmpty() && findSpaceIndex(target) >= 0) {
        pendingSelectName_.clear();
        selectSpaceByName(target, false);
    }
}

void TablespacePane::updateRowInModel(int sourceRow, const quesail::CatalogNode &node) {
    if (sourceRow < 0 || sourceRow >= tableModel_->rowCount())
        return;
    const auto it = detailsCache_.constFind(node.object);
    const quesail::CatalogObjectDetails *detPtr = (it != detailsCache_.constEnd()) ? &(*it) : nullptr;
    const auto m = quesail::ui::extractTablespaceRowMetrics(node, detPtr, family_);

    auto setCell = [&](int col, const QString &text, Qt::Alignment align, const QVariant &sortVal) {
        auto *item = tableModel_->item(sourceRow, col);
        if (!item) {
            item = new QStandardItem;
            tableModel_->setItem(sourceRow, col, item);
        }
        item->setText(text);
        item->setTextAlignment(align);
        item->setData(sortVal, quesail::ui::kTablespaceSortRole);
        item->setEditable(false);
        return item;
    };

    const QString pathText = !m.primaryPath.isEmpty()
        ? (m.fileCount > 1
               ? quesail::trText(QStringLiteral("%1 个文件 · %2")).arg(m.fileCount).arg(m.primaryPath)
               : m.primaryPath)
        : (m.fileCount > 0
               ? quesail::trText(QStringLiteral("%1 个文件")).arg(m.fileCount)
               : QStringLiteral("-"));

    const QString capacityText = (m.usedBytes >= 0 && m.totalBytes >= 0)
        ? QStringLiteral("%1 / %2").arg(quesail::ui::formatStorageBytes(m.usedBytes),
                                        quesail::ui::formatStorageBytes(m.totalBytes))
        : (m.totalBytes >= 0 ? quesail::ui::formatStorageBytes(m.totalBytes) : QStringLiteral("-"));

    for (int colIdx = 0; colIdx < int(columns_.size()); ++colIdx) {
        switch (columns_.at(colIdx)) {
        case ColumnId::Name: {
            QString display = node.object;
            if (m.isDefault)
                display += QStringLiteral("  [%1]").arg(quesail::trText(QStringLiteral("默认")));
            else if (m.isSystem)
                display += QStringLiteral("  [%1]").arg(quesail::trText(QStringLiteral("系统")));
            auto *item = setCell(colIdx, display, Qt::AlignLeft | Qt::AlignVCenter, node.object);
            item->setData(node.object, quesail::ui::kTablespaceObjectNameRole);
            const QString blob = QStringList{node.object, m.typeLabel, m.owner, pathText, m.comment}.join(QLatin1Char(' '));
            item->setData(blob, kSearchBlobRole);
            item->setData(m.isAlert(), kRowAlertRole);
            break;
        }
        case ColumnId::Type:
            setCell(colIdx, m.typeLabel.isEmpty() ? QStringLiteral("-") : m.typeLabel,
                    Qt::AlignLeft | Qt::AlignVCenter, m.typeLabel);
            break;
        case ColumnId::Owner:
            setCell(colIdx, m.owner.isEmpty() ? QStringLiteral("-") : m.owner,
                    Qt::AlignLeft | Qt::AlignVCenter, m.owner);
            break;
        case ColumnId::Capacity:
            setCell(colIdx, capacityText, Qt::AlignRight | Qt::AlignVCenter, QVariant::fromValue(m.totalBytes));
            break;
        case ColumnId::Usage: {
            auto *item = setCell(colIdx, m.usagePercent >= 0.0
                                             ? QStringLiteral("%1%").arg(QString::number(m.usagePercent, 'f', 1))
                                             : QStringLiteral("-"),
                                 Qt::AlignCenter, m.usagePercent);
            item->setData(m.usagePercent, quesail::ui::kTablespaceUsageRole);
            break;
        }
        case ColumnId::Status: {
            auto *item = setCell(colIdx, m.statusText, Qt::AlignCenter, static_cast<int>(m.status));
            item->setData(static_cast<int>(m.status), quesail::ui::kTablespaceStatusRole);
            item->setData(m.statusText, quesail::ui::kTablespaceStatusLabelRole);
            break;
        }
        case ColumnId::AutoExtend:
            setCell(colIdx, m.autoExtendText, Qt::AlignLeft | Qt::AlignVCenter, m.autoExtendState);
            break;
        case ColumnId::MaxSize:
            setCell(colIdx, m.maxSizeText.isEmpty() ? QStringLiteral("-") : m.maxSizeText,
                    Qt::AlignRight | Qt::AlignVCenter, m.maxSizeText);
            break;
        case ColumnId::Encryption:
            setCell(colIdx, m.encryptionText.isEmpty() ? QStringLiteral("-") : m.encryptionText,
                    Qt::AlignLeft | Qt::AlignVCenter, m.encryptionText);
            break;
        case ColumnId::Path:
            setCell(colIdx, pathText, Qt::AlignLeft | Qt::AlignVCenter, pathText);
            break;
        case ColumnId::Comment:
            setCell(colIdx, m.comment.isEmpty() ? QStringLiteral("-") : m.comment,
                    Qt::AlignLeft | Qt::AlignVCenter, m.comment);
            break;
        }
    }
}

void TablespacePane::applyFilters() {
    auto *proxy = static_cast<TablespaceListProxy *>(filterProxy_);
    proxy->setCriteria(searchInput_->text(), alertFilterOnly_);
}

void TablespacePane::updateSummaryBar() {
    const int totalCount = int(spaces_.size());
    qint64 sumTotal = 0;
    qint64 sumUsed = 0;
    bool hasTotal = false;
    bool hasUsed = false;
    int alertCount = 0;

    for (const auto &node : spaces_) {
        const auto it = detailsCache_.constFind(node.object);
        const quesail::CatalogObjectDetails *detPtr = (it != detailsCache_.constEnd()) ? &(*it) : nullptr;
        const auto m = quesail::ui::extractTablespaceRowMetrics(node, detPtr, family_);
        if (m.totalBytes >= 0) {
            sumTotal += m.totalBytes;
            hasTotal = true;
        }
        if (m.usedBytes >= 0) {
            sumUsed += m.usedBytes;
            hasUsed = true;
        }
        if (m.isAlert())
            ++alertCount;
    }

    QString summary = quesail::trText(QStringLiteral("共 %1 个%2")).arg(totalCount).arg(meta_.entityLabel);
    if (hasTotal && hasUsed) {
        summary += QStringLiteral(" · %1").arg(
            quesail::trText(QStringLiteral("已用 %1 / %2"))
                .arg(quesail::ui::formatStorageBytes(sumUsed), quesail::ui::formatStorageBytes(sumTotal)));
    } else if (hasTotal) {
        summary += QStringLiteral(" · %1").arg(
            quesail::trText(QStringLiteral("总容量 %1")).arg(quesail::ui::formatStorageBytes(sumTotal)));
    }
    summaryLabel_->setText(summary);

    alertFilterBtn_->setVisible(alertCount > 0 || alertFilterOnly_);
    alertFilterBtn_->setText(quesail::trText(QStringLiteral("%1 项告警")).arg(alertCount));
}

void TablespacePane::updateEmptyState() {
    listStack_->setCurrentIndex(spaces_.isEmpty() ? 1 : 0);
}

void TablespacePane::selectSpaceByName(const QString &name, bool loadDetails) {
    for (int r = 0; r < filterProxy_->rowCount(); ++r) {
        const QModelIndex idx = filterProxy_->index(r, nameCol_);
        if (idx.data(quesail::ui::kTablespaceObjectNameRole).toString() == name) {
            listView_->selectionModel()->setCurrentIndex(idx, QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
            listView_->scrollTo(idx);
            if (loadDetails)
                loadDetailsAsync();
            return;
        }
    }
}

void TablespacePane::syncToolbarAndSelectionHeader() {
    const auto selected = currentSelectedNode();
    primaryAction1_.reset();
    primaryAction2_.reset();
    dropAction_.reset();
    statusMenu_->clear();
    moreMenu_->clear();

    if (!selected) {
        selectedNameLabel_->setText(quesail::trText(QStringLiteral("未选择对象")));
        selectedStatusPill_->setVisible(false);
        primaryBtn1_->setVisible(false);
        primaryBtn2_->setVisible(false);
        statusMenuBtn_->setVisible(false);
        moreMenuBtn_->setVisible(false);
        dropBtn_->setEnabled(false);
        syncFileToolbar();
        return;
    }

    const auto it = detailsCache_.constFind(selected->object);
    const quesail::CatalogObjectDetails *detPtr = (it != detailsCache_.constEnd()) ? &(*it) : nullptr;
    const auto m = quesail::ui::extractTablespaceRowMetrics(*selected, detPtr, family_);
    selectedNameLabel_->setText(selected->object);

    if (meta_.hasStatusColumn || m.status != StatusKind::Unknown) {
        const auto &c = quesail::activeThemeSpec().colors;
        const QString tone = (m.status == StatusKind::Online) ? c.success
                           : (m.status == StatusKind::Alert) ? c.danger
                           : (m.status == StatusKind::ReadOnly) ? c.accent
                           : c.textMuted;
        selectedStatusPill_->setText(m.statusText);
        selectedStatusPill_->setStyleSheet(QStringLiteral(
            "color: %1; background: %2; border: 1px solid %3; border-radius: 9px; padding: 1px 8px;")
            .arg(tone, withAlpha(tone, 0.12).name(QColor::HexArgb), withAlpha(tone, 0.35).name(QColor::HexArgb)));
        selectedStatusPill_->setVisible(true);
    } else {
        selectedStatusPill_->setVisible(false);
    }

    if (meta_.readOnlySurface) {
        primaryBtn1_->setVisible(false);
        primaryBtn2_->setVisible(false);
        statusMenuBtn_->setVisible(false);
        moreMenuBtn_->setVisible(false);
        dropBtn_->setVisible(false);
        syncFileToolbar();
        return;
    }

    const QVector<Action> available = spaceScopedActions(*selected);
    const QSet<int> availSet = [&] {
        QSet<int> s;
        for (Action a : available)
            s.insert(static_cast<int>(a));
        return s;
    }();

    // Preferred 2 direct toolbar buttons per storage archetype
    QVector<Action> directCandidates;
    switch (meta_.archetype) {
    case Archetype::FileBacked:
        directCandidates = {Action::AddFile, Action::ResizeFile, Action::Rename};
        break;
    case Archetype::DirectoryBacked:
        directCandidates = {Action::Rename, Action::SetOwner, Action::SetComment};
        break;
    case Archetype::Managed:
        directCandidates = {Action::Rename, Action::Encrypt, Action::SetAutoExtendSize, Action::ConfigureDb2Growth};
        break;
    case Archetype::PolicyBacked:
        directCandidates = {Action::SetReplicaPlacement, Action::Rename, Action::SetOwner};
        break;
    }

    QVector<Action> chosenDirect;
    for (Action cand : directCandidates) {
        if (availSet.contains(static_cast<int>(cand)) && !chosenDirect.contains(cand)) {
            chosenDirect.append(cand);
            if (chosenDirect.size() == 2)
                break;
        }
    }

    if (!chosenDirect.isEmpty()) {
        primaryAction1_ = chosenDirect.at(0);
        primaryBtn1_->setText(quesail::tablespaceActionName(*primaryAction1_, profile_.driver));
        primaryBtn1_->setIcon(quesail::ui::quickActionIcon(iconForAction(*primaryAction1_), false));
        primaryBtn1_->setVisible(true);
        primaryBtn1_->setEnabled(!working_.load());
    } else {
        primaryBtn1_->setVisible(false);
    }

    if (chosenDirect.size() >= 2) {
        primaryAction2_ = chosenDirect.at(1);
        primaryBtn2_->setText(quesail::tablespaceActionName(*primaryAction2_, profile_.driver));
        primaryBtn2_->setIcon(quesail::ui::quickActionIcon(iconForAction(*primaryAction2_), false));
        primaryBtn2_->setVisible(true);
        primaryBtn2_->setEnabled(!working_.load());
    } else {
        primaryBtn2_->setVisible(false);
    }

    if (availSet.contains(static_cast<int>(Action::DropWithContents)))
        dropAction_ = Action::DropWithContents;
    else if (availSet.contains(static_cast<int>(Action::Drop)))
        dropAction_ = Action::Drop;

    dropBtn_->setVisible(true);
    dropBtn_->setEnabled(dropAction_.has_value() && !working_.load());
    if (dropAction_)
        dropBtn_->setToolTip(quesail::tablespaceActionName(*dropAction_, profile_.driver));
    else
        dropBtn_->setToolTip(quesail::trText(QStringLiteral("系统对象或当前状态不可删除")));

    for (Action a : available) {
        if (chosenDirect.contains(a) || isDropAction(a))
            continue;
        if (isStatusMenuAction(a)) {
            QAction *act = statusMenu_->addAction(quesail::ui::quickActionIcon(iconForAction(a), false),
                                                  quesail::tablespaceActionName(a, profile_.driver));
            connect(act, &QAction::triggered, this, [this, a] { openActionDialog(a); });
        } else {
            QAction *act = moreMenu_->addAction(quesail::ui::quickActionIcon(iconForAction(a), false),
                                                quesail::tablespaceActionName(a, profile_.driver));
            connect(act, &QAction::triggered, this, [this, a] { openActionDialog(a); });
        }
    }
    statusMenuBtn_->setVisible(!statusMenu_->isEmpty());
    statusMenuBtn_->setEnabled(!statusMenu_->isEmpty() && !working_.load());
    moreMenuBtn_->setVisible(!moreMenu_->isEmpty());
    moreMenuBtn_->setEnabled(!moreMenu_->isEmpty() && !working_.load());

    syncFileToolbar();
}

void TablespacePane::syncFileToolbar() {
    if (!fileAddBtn_)
        return;
    const auto selected = currentSelectedNode();
    const bool hasFile = filesTree_ && filesTree_->currentItem() != nullptr;
    QVector<Action> available;
    if (selected)
        available = spaceScopedActions(*selected);

    fileAddBtn_->setEnabled(available.contains(Action::AddFile) && !working_.load());
    fileResizeBtn_->setEnabled(hasFile && available.contains(Action::ResizeFile) && !working_.load());
    fileGrowthBtn_->setEnabled(hasFile && available.contains(Action::ConfigureFileGrowth) && !working_.load());
    fileRenameBtn_->setEnabled(hasFile && available.contains(Action::RenameFile) && !working_.load());
    fileDropBtn_->setEnabled(hasFile && available.contains(Action::DropFile) && !working_.load());

    fileRenameBtn_->setVisible(family_ == Family::Oracle || family_ == Family::Dameng ||
                               (selected && available.contains(Action::RenameFile)));
}

void TablespacePane::populateDetailsViews(const quesail::CatalogObjectDetails &details) {
    propsTree_->clear();
    for (const auto &prop : details.properties) {
        const QString displayVal = quesail::ui::formatTablespacePropertyDisplay(prop.first, prop.second);
        auto *row = new QTreeWidgetItem(propsTree_, QStringList{prop.first, displayVal});
        const QString hint = quesail::ui::formatPropertySizeHint(prop.first, prop.second);
        if (!hint.isEmpty()) {
            row->setData(1, quesail::ui::kTablespaceValueHintRole, hint);
            row->setToolTip(1, QStringLiteral("%1 (%2)").arg(displayVal, hint));
        }
    }
    if (propsTree_->topLevelItemCount() == 0 && !activeNode_.object.isEmpty()) {
        new QTreeWidgetItem(propsTree_, QStringList{quesail::trText(QStringLiteral("名称")), activeNode_.object});
        if (!activeNode_.detail.isEmpty())
            new QTreeWidgetItem(propsTree_, QStringList{quesail::trText(QStringLiteral("类型")), activeNode_.detail});
    }

    if (!filesTree_)
        return;
    filesTree_->clear();
    const QVariantList files = details.settings.value(QStringLiteral("files")).toList();
    for (int i = 0; i < int(files.size()); ++i) {
        const QVariantMap info = files.at(i).toMap();
        const QString path = info.value(QStringLiteral("path")).toString();
        const QString logical = info.value(QStringLiteral("logicalName")).toString();
        const QString displayPath = logical.isEmpty() ? path : logical + QStringLiteral(" — ") + path;
        const QString id = info.value(QStringLiteral("identity")).toString();
        const bool ae = info.value(QStringLiteral("autoExtend")).toBool();
        const qint64 sizeBytes = info.value(QStringLiteral("sizeBytes")).toLongLong();
        const int stepKiB = info.value(QStringLiteral("stepKiB")).toInt();
        const qint64 limitBytes = info.value(QStringLiteral("limitBytes")).toLongLong();
        const QString statusText = info.value(QStringLiteral("statusText")).toString();
        auto *row = new QTreeWidgetItem(filesTree_, QStringList{
            displayPath,
            quesail::ui::formatStorageBytes(sizeBytes),
            !statusText.isEmpty() ? statusText
                                  : (ae ? quesail::trText(QStringLiteral("是")) : quesail::trText(QStringLiteral("否"))),
            ae && stepKiB > 0 ? QStringLiteral("%1 KiB").arg(stepKiB) : QStringLiteral("-"),
            ae ? (limitBytes > 0 ? quesail::ui::formatStorageBytes(limitBytes) : quesail::trText(QStringLiteral("不限")))
               : QStringLiteral("-")
        });
        row->setData(0, Qt::UserRole, id);
    }
    if (filesTree_->topLevelItemCount() > 0)
        filesTree_->setCurrentItem(filesTree_->topLevelItem(0));
    syncFileToolbar();
}

void TablespacePane::showListContextMenu(const QPoint &pos) {
    const QModelIndex idx = listView_->indexAt(pos);
    if (!idx.isValid())
        return;
    const QString objName = filterProxy_->index(idx.row(), nameCol_)
                                .data(quesail::ui::kTablespaceObjectNameRole)
                                .toString();
    if (!objName.isEmpty())
        selectSpaceByName(objName, true);

    const auto selected = currentSelectedNode();
    QMenu menu(this);
    QAction *inspectAct = menu.addAction(quesail::ui::quickActionIcon(Icon::Search, false),
                                         quesail::trText(QStringLiteral("查看详情")));
    connect(inspectAct, &QAction::triggered, this, [this] { setDetailVisible(true); });

    if (selected && !meta_.readOnlySurface) {
        const auto actions = spaceScopedActions(*selected);
        if (!actions.isEmpty()) {
            menu.addSeparator();
            for (Action a : actions) {
                if (isDropAction(a))
                    continue;
                QAction *act = menu.addAction(quesail::ui::quickActionIcon(iconForAction(a), false),
                                              quesail::tablespaceActionName(a, profile_.driver));
                connect(act, &QAction::triggered, this, [this, a] { openActionDialog(a); });
            }
            for (Action a : actions) {
                if (!isDropAction(a))
                    continue;
                menu.addSeparator();
                QAction *act = menu.addAction(quesail::ui::quickActionIcon(Icon::Remove, false),
                                              quesail::tablespaceActionName(a, profile_.driver));
                connect(act, &QAction::triggered, this, [this, a] { openActionDialog(a); });
            }
        }
    }

    menu.addSeparator();
    QAction *refreshAct = menu.addAction(quesail::ui::quickActionIcon(Icon::Refresh, false),
                                         quesail::trText(QStringLiteral("刷新")));
    connect(refreshAct, &QAction::triggered, this, &TablespacePane::refresh);
    menu.exec(listView_->viewport()->mapToGlobal(pos));
}

void TablespacePane::setWorking(bool working) {
    working_.store(working);
    refreshBtn_->setEnabled(!working);
    if (newSpaceBtn_)
        newSpaceBtn_->setEnabled(!working);
    syncToolbarAndSelectionHeader();
}

void TablespacePane::showListError(const QString &message) {
    listErrorLabel_->setText(message);
    listErrorBanner_->setVisible(!message.isEmpty());
}

void TablespacePane::clearListError() {
    listErrorLabel_->clear();
    listErrorBanner_->setVisible(false);
}

void TablespacePane::loadSpacesAsync() {
    if (profile_.http.enabled)
        return;
    const auto resolved = profileResolver_
        ? profileResolver_(folderNode_)
        : std::optional<quesail::ConnectionProfile>(profile_);
    if (!resolved)
        return;

    clearListError();
    cancel_ = quesail::cancellation();
    const auto taskCancel = cancel_;
    setWorking(true);

    QPointer<TablespacePane> self(this);
    auto *th = QThread::create([self, prof = *resolved, taskCancel] {
        quesail::CatalogResult result;
        try {
            auto db = quesail::connectDatabase(prof);
            result = quesail::loadTablespaces(*db, prof, taskCancel);
        } catch (const std::exception &ex) {
            result.error = QString::fromUtf8(ex.what());
        } catch (...) {
            result.error = quesail::trText(QStringLiteral("发生未知错误"));
        }
        if (!self)
            return;
        QMetaObject::invokeMethod(self.data(), [self, result] {
            if (!self)
                return;
            self->setWorking(false);
            if (result.cancelled)
                return;
            if (!result.error.isEmpty()) {
                self->showListError(result.error);
                return;
            }
            self->spaces_ = result.nodes;
            self->rebuildTableModel();
            if (!self->spaces_.isEmpty() && !self->currentSelectedNode())
                self->selectSpaceByName(self->spaces_.first().object, true);
            self->syncToolbarAndSelectionHeader();
        }, Qt::QueuedConnection);
    });
    connect(th, &QThread::finished, th, &QObject::deleteLater);
    th->start();
}

void TablespacePane::loadDetailsAsync() {
    if (profile_.http.enabled)
        return;
    const auto selected = currentSelectedNode();
    if (!selected)
        return;
    const auto resolved = profileResolver_
        ? profileResolver_(*selected)
        : std::optional<quesail::ConnectionProfile>(profile_);
    if (!resolved)
        return;

    const quint64 seq = ++detailRequestSeq_;
    const auto taskCancel = quesail::cancellation();
    QPointer<TablespacePane> self(this);
    auto *th = QThread::create([self, prof = *resolved, node = *selected, seq, taskCancel] {
        quesail::CatalogObjectDetails det;
        try {
            auto db = quesail::connectDatabase(prof);
            det = quesail::readTablespaceDetails(*db, prof, node, taskCancel);
        } catch (const std::exception &ex) {
            det.error = QString::fromUtf8(ex.what());
        } catch (...) {
            det.error = quesail::trText(QStringLiteral("发生未知错误"));
        }
        if (!self)
            return;
        QMetaObject::invokeMethod(self.data(), [self, node, det, seq] {
            if (!self || seq != self->detailRequestSeq_ || det.cancelled || !det.error.isEmpty())
                return;
            self->detailsCache_.insert(node.object, det);
            const int idx = self->findSpaceIndex(node.object);
            if (idx >= 0) {
                self->updateRowInModel(idx, self->spaces_.at(idx));
                self->updateSummaryBar();
            }
            if (self->activeNode_.object == node.object) {
                self->details_ = det;
                self->populateDetailsViews(det);
                self->syncToolbarAndSelectionHeader();
            }
        }, Qt::QueuedConnection);
    });
    connect(th, &QThread::finished, th, &QObject::deleteLater);
    th->start();
}
