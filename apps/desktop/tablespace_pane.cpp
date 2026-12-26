// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "tablespace_pane.hpp"

#include "components.hpp"
#include "quesail/i18n.hpp"
#include "quesail/ui_theme.hpp"
#include "search_highlights.hpp"
#include "tablespace_create_dialog.hpp"

#include <QAbstractButton>
#include <QAction>
#include <QApplication>
#include <QClipboard>
#include <QColor>
#include <QComboBox>
#include <QEvent>
#include <QFontDatabase>
#include <QFormLayout>
#include <QFrame>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QItemSelectionModel>
#include <QLabel>
#include <QListWidget>
#include <QMenu>
#include <QMetaObject>
#include <QPlainTextEdit>
#include <QPointer>
#include <QScopeGuard>
#include <QScrollArea>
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
using Family = quesail::TablespaceFamily;
using Icon = quesail::ui::QuickActionIcon;
using StatusKind = quesail::ui::TablespaceStatusKind;

enum TableColumn {
    ColName = 0,
    ColType,
    ColTotal,
    ColUsed,
    ColUsage,
    ColStatus,
    ColAutoExtend,
    ColPath,
    ColCount
};

Icon iconForAction(Action action) {
    if (action == Action::Drop || action == Action::DropWithContents || action == Action::DropFile)
        return Icon::Remove;
    if (action == Action::Create || action == Action::AddFile)
        return Icon::Add;
    if (action == Action::ConfigureFileGrowth || action == Action::ResizeFile ||
        action == Action::SetLogging || action == Action::SetForceLogging ||
        action == Action::ConfigureDb2Growth || action == Action::SetDb2Prefetch ||
        action == Action::SetAutoExtendSize || action == Action::SetFileLimit)
        return Icon::Settings;
    if (action == Action::Encrypt || action == Action::Decrypt)
        return Icon::Protection;
    return Icon::Edit;
}

bool isDestructiveAction(Action action) {
    return action == Action::Drop || action == Action::DropWithContents || action == Action::DropFile;
}

bool isSpaceScopedAction(Action action) {
    return action != Action::Create &&
           action != Action::SetDatabaseDefault &&
           action != Action::SetDatabaseTemporaryDefault &&
           action != Action::MoveIndex;
}

QFont monoPreviewFont() {
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    QFont f = QFontDatabase::systemFont(QFontDatabase::FixedFont);
#else
    QFontDatabase db;
    QFont f = db.systemFont(QFontDatabase::FixedFont);
#endif
    f.setPixelSize(std::max(11, f.pixelSize() > 0 ? f.pixelSize() : 12));
    return f;
}

QString formatMiB(qint64 bytes) {
    if (bytes <= 0)
        return QStringLiteral("-");
    return QString::number(double(bytes) / 1048576.0, 'f', bytes % 1048576 == 0 ? 0 : 1);
}

class TablespaceFilterProxyModel final : public QSortFilterProxyModel {
public:
    explicit TablespaceFilterProxyModel(QObject *parent = nullptr) : QSortFilterProxyModel(parent) {
        setSortRole(quesail::ui::kTablespaceSortRole);
        setDynamicSortFilter(true);
    }

    void setCriteria(const QString &query, int statusMode, double minUsage,
                     const QString &typeFilter, bool alertOnly) {
        query_ = query.trimmed();
        statusMode_ = statusMode;
        minUsage_ = minUsage;
        typeFilter_ = typeFilter;
        alertOnly_ = alertOnly;
        invalidateFilter();
    }

protected:
    bool filterAcceptsRow(int sourceRow, const QModelIndex &sourceParent) const override {
        const auto *m = sourceModel();
        if (!m)
            return true;
        const QModelIndex nameIdx = m->index(sourceRow, ColName, sourceParent);
        const QModelIndex typeIdx = m->index(sourceRow, ColType, sourceParent);
        const QModelIndex usageIdx = m->index(sourceRow, ColUsage, sourceParent);
        const QModelIndex statusIdx = m->index(sourceRow, ColStatus, sourceParent);
        const QModelIndex pathIdx = m->index(sourceRow, ColPath, sourceParent);

        const auto st = static_cast<StatusKind>(statusIdx.data(quesail::ui::kTablespaceStatusRole).toInt());
        const double usage = usageIdx.data(quesail::ui::kTablespaceUsageRole).isValid()
            ? usageIdx.data(quesail::ui::kTablespaceUsageRole).toDouble()
            : -1.0;

        if (alertOnly_) {
            const bool isAlert = (st == StatusKind::Offline || st == StatusKind::Alert || usage >= 85.0);
            if (!isAlert)
                return false;
        }
        if (statusMode_ == 1 && st != StatusKind::Online)
            return false;
        if (statusMode_ == 2 && st != StatusKind::Offline)
            return false;
        if (statusMode_ == 3 && st != StatusKind::ReadOnly)
            return false;
        if (statusMode_ == 4 && st != StatusKind::Alert && st != StatusKind::Offline && usage < 85.0)
            return false;

        if (minUsage_ > 0.0 && usage < minUsage_)
            return false;

        if (!typeFilter_.isEmpty() && typeIdx.data(Qt::DisplayRole).toString() != typeFilter_)
            return false;

        if (!query_.isEmpty()) {
            const QString name = nameIdx.data(Qt::DisplayRole).toString();
            const QString path = pathIdx.data(Qt::DisplayRole).toString();
            const QString type = typeIdx.data(Qt::DisplayRole).toString();
            if (!name.contains(query_, Qt::CaseInsensitive) &&
                !path.contains(query_, Qt::CaseInsensitive) &&
                !type.contains(query_, Qt::CaseInsensitive))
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
    QString query_;
    int statusMode_ = 0;
    double minUsage_ = -1.0;
    QString typeFilter_;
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
    folderNode_.database = !initialNode.database.isEmpty() ? initialNode.database : profile_.database;
    folderNode_.schema = initialNode.schema;
    if (initialNode.kind == meta_.itemKind)
        spaces_.append(initialNode);

    buildUi();
    applyThemeStyles();
    quesail::ui::bindThemeRefresh(this, [this] { applyThemeStyles(); });
    focusNode(initialNode, initialAction);
}

TablespacePane::~TablespacePane() {
    if (cancel_)
        cancel_->store(true);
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
    root->setContentsMargins(14, 12, 14, 12);
    root->setSpacing(10);

    // Header bar
    auto *header = new QHBoxLayout;
    header->setSpacing(8);
    iconLabel_ = new QLabel(this);
    iconLabel_->setPixmap(quesail::ui::databaseIcon(profile_.driver).pixmap(20, 20));
    titleLabel_ = new QLabel(this);
    quesail::ui::applyRelativeFont(titleLabel_, 2, true);

    refreshBtn_ = new quesail::ui::PushButton(quesail::trText(QStringLiteral("刷新")), this);
    refreshBtn_->setObjectName(QStringLiteral("tablespacePaneRefreshBtn"));
    refreshBtn_->setIcon(quesail::ui::quickActionIcon(Icon::Refresh, false));

    newSpaceBtn_ = new quesail::ui::PushButton(
        meta_.newActionLabel.isEmpty() ? quesail::trText(QStringLiteral("新建表空间")) : meta_.newActionLabel, this);
    newSpaceBtn_->setObjectName(QStringLiteral("tablespacePaneNewBtn"));
    newSpaceBtn_->setProperty("primary", true);
    newSpaceBtn_->setIcon(quesail::ui::quickActionIcon(
        Icon::Add, false, QColor(quesail::activeThemeSpec().colors.accentText)));
    newSpaceBtn_->setVisible(!meta_.readOnlySurface && !meta_.newActionLabel.isEmpty());

    header->addWidget(iconLabel_);
    header->addWidget(titleLabel_);
    header->addStretch(1);
    header->addWidget(refreshBtn_);
    header->addWidget(newSpaceBtn_);
    root->addLayout(header);

    // 4 KPI Cards
    auto *kpiRow = new QHBoxLayout;
    kpiRow->setSpacing(10);
    kpiTotal_ = new quesail::ui::TablespaceKpiCard(quesail::trText(QStringLiteral("表空间总数")), this);
    kpiTotal_->setObjectName(QStringLiteral("tablespaceKpiTotal"));
    kpiCapacity_ = new quesail::ui::TablespaceKpiCard(quesail::trText(QStringLiteral("总容量")), this);
    kpiCapacity_->setObjectName(QStringLiteral("tablespaceKpiCapacity"));
    kpiUsage_ = new quesail::ui::TablespaceKpiCard(quesail::trText(QStringLiteral("平均使用率")), this);
    kpiUsage_->setObjectName(QStringLiteral("tablespaceKpiUsage"));
    kpiAlert_ = new quesail::ui::TablespaceKpiCard(quesail::trText(QStringLiteral("异常 / 告警")), this);
    kpiAlert_->setObjectName(QStringLiteral("tablespaceKpiAlert"));
    kpiAlert_->setClickable(true);
    kpiRow->addWidget(kpiTotal_, 1);
    kpiRow->addWidget(kpiCapacity_, 1);
    kpiRow->addWidget(kpiUsage_, 1);
    kpiRow->addWidget(kpiAlert_, 1);
    root->addLayout(kpiRow);

    // Filter bar
    auto *filterRow = new QHBoxLayout;
    filterRow->setSpacing(8);
    searchInput_ = new quesail::ui::TextInput(this);
    searchInput_->setObjectName(QStringLiteral("tablespaceSearchInput"));
    searchInput_->setPlaceholderText(quesail::trText(QStringLiteral("搜索表空间名称或路径")));
    searchInput_->setClearButtonEnabled(true);
    searchInput_->addAction(quesail::ui::quickActionIcon(Icon::Search, false), QLineEdit::LeadingPosition);
    searchInput_->setMinimumWidth(220);

    statusFilter_ = new quesail::ui::Select(this);
    statusFilter_->setObjectName(QStringLiteral("tablespaceStatusFilter"));
    statusFilter_->addItems(QStringList{
        quesail::trText(QStringLiteral("全部状态")),
        quesail::trText(QStringLiteral("在线")),
        quesail::trText(QStringLiteral("离线")),
        quesail::trText(QStringLiteral("只读")),
        quesail::trText(QStringLiteral("异常"))
    });
    statusFilter_->setMinimumWidth(110);

    usageFilter_ = new quesail::ui::Select(this);
    usageFilter_->setObjectName(QStringLiteral("tablespaceUsageFilter"));
    usageFilter_->addItems(QStringList{
        quesail::trText(QStringLiteral("全部使用率")),
        QStringLiteral("> 70%"),
        QStringLiteral("> 85%"),
        QStringLiteral("> 95%")
    });
    usageFilter_->setMinimumWidth(110);

    typeFilter_ = new quesail::ui::Select(this);
    typeFilter_->setObjectName(QStringLiteral("tablespaceTypeFilter"));
    typeFilter_->addItem(quesail::trText(QStringLiteral("全部类型")), QString{});
    typeFilter_->setMinimumWidth(110);

    resetFilterBtn_ = new quesail::ui::PushButton(quesail::trText(QStringLiteral("重置")), this);
    resetFilterBtn_->setObjectName(QStringLiteral("tablespaceResetFilterBtn"));

    filterRow->addWidget(searchInput_, 1);
    filterRow->addWidget(statusFilter_);
    filterRow->addWidget(usageFilter_);
    filterRow->addWidget(typeFilter_);
    filterRow->addWidget(resetFilterBtn_);
    root->addLayout(filterRow);

    // Main vertical splitter (54% list / 46% detail)
    auto *vSplit = new QSplitter(Qt::Vertical, this);
    vSplit->setChildrenCollapsible(false);
    vSplit->addWidget(buildListCard(vSplit));
    vSplit->addWidget(buildDetailCard(vSplit));
    vSplit->setStretchFactor(0, 54);
    vSplit->setStretchFactor(1, 46);
    vSplit->setSizes(QList<int>{320, 280});
    root->addWidget(vSplit, 1);

    quesail::ui::bindViewSearchHighlight(listView_, searchInput_);

    // Wire signals
    connect(refreshBtn_, &QPushButton::clicked, this, &TablespacePane::refresh);
    connect(retryListBtn_, &QPushButton::clicked, this, &TablespacePane::loadSpacesAsync);
    connect(newSpaceBtn_, &QPushButton::clicked, this, &TablespacePane::openCreateWizard);
    connect(emptyCreateBtn_, &QPushButton::clicked, this, &TablespacePane::openCreateWizard);
    connect(kpiAlert_, &quesail::ui::TablespaceKpiCard::clicked, this, [this] {
        alertFilterOnly_ = !alertFilterOnly_;
        kpiAlert_->setActive(alertFilterOnly_);
        applyFilters();
    });
    connect(searchInput_, &QLineEdit::textChanged, this, [this] { applyFilters(); });
    connect(statusFilter_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this] { applyFilters(); });
    connect(usageFilter_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this] { applyFilters(); });
    connect(typeFilter_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this] { applyFilters(); });
    connect(resetFilterBtn_, &QPushButton::clicked, this, [this] {
        alertFilterOnly_ = false;
        kpiAlert_->setActive(false);
        const QSignalBlocker b1(searchInput_);
        const QSignalBlocker b2(statusFilter_);
        const QSignalBlocker b3(usageFilter_);
        const QSignalBlocker b4(typeFilter_);
        searchInput_->clear();
        statusFilter_->setCurrentIndex(0);
        usageFilter_->setCurrentIndex(0);
        typeFilter_->setCurrentIndex(0);
        quesail::ui::setViewSearchHighlight(listView_, QString{});
        applyFilters();
    });
}

QWidget *TablespacePane::buildListCard(QWidget *parent) {
    auto *card = new QFrame(parent);
    card->setObjectName(QStringLiteral("tablespaceListCard"));
    auto *layout = new QVBoxLayout(card);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);

    // Inline error banner
    listErrorBanner_ = new QFrame(card);
    listErrorBanner_->setObjectName(QStringLiteral("tablespaceListErrorBanner"));
    auto *errLayout = new QHBoxLayout(listErrorBanner_);
    errLayout->setContentsMargins(12, 7, 12, 7);
    errLayout->setSpacing(8);
    listErrorLabel_ = new QLabel(listErrorBanner_);
    listErrorLabel_->setWordWrap(true);
    listErrorLabel_->setProperty("i18nSkip", true);
    retryListBtn_ = new quesail::ui::PushButton(quesail::trText(QStringLiteral("重试")), listErrorBanner_);
    errLayout->addWidget(listErrorLabel_, 1);
    errLayout->addWidget(retryListBtn_);
    listErrorBanner_->setVisible(false);
    layout->addWidget(listErrorBanner_);

    listStack_ = new QStackedWidget(card);

    tableModel_ = new QStandardItemModel(0, ColCount, this);
    tableModel_->setHorizontalHeaderLabels(QStringList{
        quesail::trText(QStringLiteral("表空间名称")),
        quesail::trText(QStringLiteral("类型")),
        quesail::trText(QStringLiteral("总容量")),
        quesail::trText(QStringLiteral("已用容量")),
        quesail::trText(QStringLiteral("使用率")),
        quesail::trText(QStringLiteral("状态")),
        quesail::trText(QStringLiteral("自动扩展")),
        quesail::trText(QStringLiteral("数据文件 / 路径"))
    });
    filterProxy_ = new TablespaceFilterProxyModel(this);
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
    listView_->setItemDelegate(new quesail::ui::TablespaceUsageDelegate(ColUsage, ColStatus, listView_));
    listView_->setProperty("i18nSkip", true);
    listView_->header()->setStretchLastSection(true);
    listView_->setColumnWidth(ColName, 170);
    listView_->setColumnWidth(ColType, 92);
    listView_->setColumnWidth(ColTotal, 96);
    listView_->setColumnWidth(ColUsed, 96);
    listView_->setColumnWidth(ColUsage, 140);
    listView_->setColumnWidth(ColStatus, 86);
    listView_->setColumnWidth(ColAutoExtend, 108);
    listView_->sortByColumn(ColName, Qt::AscendingOrder);

    connect(listView_->selectionModel(), &QItemSelectionModel::currentRowChanged, this,
            [this](const QModelIndex &current, const QModelIndex &) {
                if (!current.isValid())
                    return;
                const QModelIndex nameIdx = filterProxy_->index(current.row(), ColName);
                const QString objName = nameIdx.data(quesail::ui::kTablespaceObjectNameRole).toString();
                if (!objName.isEmpty() && objName != activeNode_.object) {
                    const int idx = findSpaceIndex(objName);
                    if (idx >= 0) {
                        activeNode_ = spaces_.at(idx);
                        userInteracted_ = false;
                        updateHeaderTitle();
                        syncSelectedHeaderAndQuickActions();
                        populateActionList(std::nullopt);
                        if (detailsCache_.contains(activeNode_.object)) {
                            details_ = detailsCache_.value(activeNode_.object);
                            populateDetailsViews(details_);
                            rebuildPreview();
                        } else {
                            details_ = {};
                            populateDetailsViews(details_);
                            rebuildPreview();
                        }
                        loadDetailsAsync();
                    }
                }
            });
    connect(listView_, &QTreeView::customContextMenuRequested, this, &TablespacePane::showListContextMenu);

    // Empty state page
    auto *emptyPage = new QWidget(listStack_);
    auto *emptyLayout = new QVBoxLayout(emptyPage);
    emptyLayout->setAlignment(Qt::AlignCenter);
    emptyLayout->setSpacing(10);
    emptyTitleLabel_ = new QLabel(quesail::trText(QStringLiteral("暂无表空间")), emptyPage);
    quesail::ui::applyRelativeFont(emptyTitleLabel_, 1, true);
    emptyCreateBtn_ = new quesail::ui::PushButton(
        meta_.newActionLabel.isEmpty() ? quesail::trText(QStringLiteral("新建表空间")) : meta_.newActionLabel,
        emptyPage);
    emptyCreateBtn_->setProperty("primary", true);
    emptyCreateBtn_->setIcon(quesail::ui::quickActionIcon(
        Icon::Add, false, QColor(quesail::activeThemeSpec().colors.accentText)));
    emptyCreateBtn_->setVisible(!meta_.readOnlySurface && !meta_.newActionLabel.isEmpty());
    emptyLayout->addWidget(emptyTitleLabel_, 0, Qt::AlignCenter);
    emptyLayout->addWidget(emptyCreateBtn_, 0, Qt::AlignCenter);

    listStack_->addWidget(listView_);
    listStack_->addWidget(emptyPage);
    layout->addWidget(listStack_, 1);
    return card;
}

QWidget *TablespacePane::buildDetailCard(QWidget *parent) {
    auto *card = new QFrame(parent);
    card->setObjectName(QStringLiteral("tablespaceDetailCard"));
    auto *layout = new QVBoxLayout(card);
    layout->setContentsMargins(10, 8, 10, 8);
    layout->setSpacing(6);

    // Selected space header + quick actions
    auto *selBar = new QHBoxLayout;
    selBar->setSpacing(8);
    selectedNameLabel_ = new QLabel(quesail::trText(QStringLiteral("未选择表空间")), card);
    selectedNameLabel_->setProperty("i18nSkip", true);
    quesail::ui::applyRelativeFont(selectedNameLabel_, 1, true);
    selectedStatusPill_ = new QLabel(card);
    selectedStatusPill_->setProperty("i18nSkip", true);
    selectedStatusPill_->setVisible(false);

    quickResizeBtn_ = new quesail::ui::PushButton(quesail::trText(QStringLiteral("扩容")), card);
    quickResizeBtn_->setIcon(quesail::ui::quickActionIcon(Icon::Settings, false));
    quickAddFileBtn_ = new quesail::ui::PushButton(quesail::trText(QStringLiteral("添加文件")), card);
    quickAddFileBtn_->setIcon(quesail::ui::quickActionIcon(Icon::Add, false));
    quickDropBtn_ = new quesail::ui::PushButton(quesail::trText(QStringLiteral("删除")), card);
    quickDropBtn_->setIcon(quesail::ui::quickActionIcon(Icon::Remove, false));
    quickResizeBtn_->setVisible(false);
    quickAddFileBtn_->setVisible(false);
    quickDropBtn_->setVisible(false);

    selBar->addWidget(selectedNameLabel_);
    selBar->addWidget(selectedStatusPill_);
    selBar->addStretch(1);
    selBar->addWidget(quickResizeBtn_);
    selBar->addWidget(quickAddFileBtn_);
    selBar->addWidget(quickDropBtn_);
    layout->addLayout(selBar);

    connect(quickResizeBtn_, &QPushButton::clicked, this, [this] { jumpToAction(Action::ResizeFile); });
    connect(quickAddFileBtn_, &QPushButton::clicked, this, [this] { jumpToAction(Action::AddFile); });
    connect(quickDropBtn_, &QPushButton::clicked, this, [this] {
        const auto actions = quesail::tablespaceActions(profile_, activeNode_);
        jumpToAction(actions.contains(Action::DropWithContents) ? Action::DropWithContents : Action::Drop);
    });

    detailTabs_ = new QTabWidget(card);
    detailTabs_->setObjectName(QStringLiteral("tablespaceDetailTabs"));

    // Tab 0: Properties
    propsTree_ = new QTreeWidget(detailTabs_);
    propsTree_->setObjectName(QStringLiteral("tablespacePropsTree"));
    propsTree_->setHeaderLabels(QStringList{
        quesail::trText(QStringLiteral("属性")),
        quesail::trText(QStringLiteral("值"))
    });
    propsTree_->setRootIsDecorated(false);
    propsTree_->setAlternatingRowColors(true);
    propsTree_->header()->setStretchLastSection(true);
    propsTree_->setColumnWidth(0, 170);
    propsTree_->setProperty("i18nSkip", true);
    detailTabs_->addTab(propsTree_, quesail::trText(QStringLiteral("概览与属性")));

    // Tab 1: Datafiles
    auto *filesPage = new QWidget(detailTabs_);
    auto *filesLayout = new QVBoxLayout(filesPage);
    filesLayout->setContentsMargins(0, 6, 0, 0);
    filesLayout->setSpacing(6);
    auto *fileBar = new QHBoxLayout;
    fileBar->setSpacing(6);
    fileAddBtn_ = new quesail::ui::PushButton(quesail::trText(QStringLiteral("添加文件")), filesPage);
    fileAddBtn_->setIcon(quesail::ui::quickActionIcon(Icon::Add, false));
    fileResizeBtn_ = new quesail::ui::PushButton(quesail::trText(QStringLiteral("调整大小")), filesPage);
    fileResizeBtn_->setIcon(quesail::ui::quickActionIcon(Icon::Settings, false));
    fileGrowthBtn_ = new quesail::ui::PushButton(quesail::trText(QStringLiteral("自动扩展")), filesPage);
    fileGrowthBtn_->setIcon(quesail::ui::quickActionIcon(Icon::Edit, false));
    fileAddBtn_->setVisible(false);
    fileResizeBtn_->setVisible(false);
    fileGrowthBtn_->setVisible(false);
    fileBar->addWidget(fileAddBtn_);
    fileBar->addWidget(fileResizeBtn_);
    fileBar->addWidget(fileGrowthBtn_);
    fileBar->addStretch(1);
    filesLayout->addLayout(fileBar);

    connect(fileAddBtn_, &QPushButton::clicked, this, [this] { jumpToAction(Action::AddFile); });
    connect(fileResizeBtn_, &QPushButton::clicked, this, [this] { jumpToAction(Action::ResizeFile); });
    connect(fileGrowthBtn_, &QPushButton::clicked, this, [this] { jumpToAction(Action::ConfigureFileGrowth); });

    filesTree_ = new QTreeWidget(filesPage);
    filesTree_->setObjectName(QStringLiteral("tablespaceFilesTree"));
    filesTree_->setHeaderLabels(QStringList{
        meta_.readOnlySurface ? quesail::trText(QStringLiteral("磁盘 / 路径")) : quesail::trText(QStringLiteral("文件路径")),
        quesail::trText(QStringLiteral("大小 (MiB)")),
        meta_.readOnlySurface ? quesail::trText(QStringLiteral("状态与容量")) : quesail::trText(QStringLiteral("自动扩展")),
        quesail::trText(QStringLiteral("步长")),
        quesail::trText(QStringLiteral("上限 (MiB)"))
    });
    filesTree_->setRootIsDecorated(false);
    filesTree_->setAlternatingRowColors(true);
    filesTree_->header()->setStretchLastSection(true);
    filesTree_->setColumnWidth(0, 280);
    filesTree_->setProperty("i18nSkip", true);
    filesLayout->addWidget(filesTree_, 1);
    detailTabs_->addTab(filesPage, meta_.filesSectionTitle);

    // Tab 2: Management actions
    detailTabs_->addTab(buildActionTab(detailTabs_), quesail::trText(QStringLiteral("管理操作")));
    layout->addWidget(detailTabs_, 1);
    return card;
}

void TablespacePane::applyThemeStyles() {
    if (applyingTheme_)
        return;
    applyingTheme_ = true;
    const auto guard = qScopeGuard([this] { applyingTheme_ = false; });

    const auto &spec = quesail::activeThemeSpec();
    const auto &c = spec.colors;
    const auto &e = spec.editor;

    for (const char *name : {"tablespaceListCard", "tablespaceDetailCard"}) {
        if (auto *card = findChild<QFrame *>(QLatin1String(name))) {
            card->setStyleSheet(QStringLiteral(
                "QFrame#%1 { background-color: %2; border: 1px solid %3; border-radius: 8px; }")
                .arg(QLatin1String(name), c.bgSurface, c.borderSubtle));
        }
    }
    if (listErrorBanner_) {
        QColor dangerBg(c.danger);
        dangerBg.setAlphaF(0.12);
        QColor dangerBorder(c.danger);
        dangerBorder.setAlphaF(0.42);
        listErrorBanner_->setStyleSheet(QStringLiteral(
            "QFrame#tablespaceListErrorBanner { background-color: %1; border-bottom: 1px solid %2; }")
            .arg(dangerBg.name(QColor::HexArgb), dangerBorder.name(QColor::HexArgb)));
        listErrorLabel_->setStyleSheet(QStringLiteral("QLabel { color: %1; background: transparent; }").arg(c.danger));
    }
    if (emptyTitleLabel_)
        emptyTitleLabel_->setStyleSheet(QStringLiteral("QLabel { color: %1; }").arg(c.textMuted));
    if (actionHint_)
        actionHint_->setStyleSheet(QStringLiteral("QLabel { color: %1; }").arg(c.textMuted));
    if (statusLabel_)
        statusLabel_->setStyleSheet(QStringLiteral("QLabel { color: %1; }").arg(c.textMuted));
    if (sqlPreview_) {
        sqlPreview_->setStyleSheet(QStringLiteral(
            "QPlainTextEdit { background-color: %1; color: %2; border: 1px solid %3; border-radius: 6px; padding: 6px; }")
            .arg(e.background, e.foreground, c.borderSubtle));
    }
    if (newSpaceBtn_)
        newSpaceBtn_->setIcon(quesail::ui::quickActionIcon(Icon::Add, false, QColor(c.accentText)));
    if (emptyCreateBtn_)
        emptyCreateBtn_->setIcon(quesail::ui::quickActionIcon(Icon::Add, false, QColor(c.accentText)));

    syncSelectedHeaderAndQuickActions();
    if (listView_ && listView_->viewport())
        listView_->viewport()->update();
}

void TablespacePane::updateHeaderTitle() {
    const QString dbSuffix = (meta_.databaseScoped && !folderNode_.database.isEmpty())
        ? QStringLiteral(" / ") + folderNode_.database : QString{};
    titleLabel_->setText(QStringLiteral("%1 · %2%3").arg(meta_.paneTitlePrefix, profile_.name, dbSuffix));
}

void TablespacePane::focusNode(const quesail::CatalogNode &node, std::optional<Action> initialAction) {
    if (!node.database.isEmpty()) {
        folderNode_.database = node.database;
        database = node.database;
    }
    if (!node.schema.isEmpty())
        folderNode_.schema = node.schema;

    const bool wantCreate = !meta_.readOnlySurface && initialAction && *initialAction == Action::Create;
    if (node.kind == meta_.itemKind && !node.object.isEmpty()) {
        activeNode_ = node;
        if (findSpaceIndex(node.object) < 0)
            spaces_.prepend(node);
        pendingSelectName_ = node.object;
    } else if (activeNode_.kind != meta_.itemKind && !spaces_.isEmpty()) {
        activeNode_ = spaces_.first();
    } else {
        activeNode_ = folderNode_;
    }

    updateHeaderTitle();
    rebuildTableModel();
    syncSelectedHeaderAndQuickActions();
    populateActionList(wantCreate ? std::nullopt : initialAction);
    loadSpacesAsync();
    if (activeNode_.kind == meta_.itemKind && !activeNode_.object.isEmpty()) {
        if (detailsCache_.contains(activeNode_.object)) {
            details_ = detailsCache_.value(activeNode_.object);
            populateDetailsViews(details_);
        }
        loadDetailsAsync();
    }
    if (wantCreate) {
        QPointer<TablespacePane> self(this);
        QTimer::singleShot(0, this, [self] {
            if (self)
                self->openCreateWizard();
        });
    }
}

void TablespacePane::refresh() {
    clearListError();
    loadSpacesAsync();
    if (activeNode_.kind == meta_.itemKind && !activeNode_.object.isEmpty())
        loadDetailsAsync();
}

void TablespacePane::openCreateWizard() {
    if (meta_.readOnlySurface)
        return;
    auto *dlg = new quesail::ui::TablespaceCreateDialog(
        profile_, folderNode_, existingSpaceNames(), profileResolver_, this);
    dlg->setAttribute(Qt::WA_DeleteOnClose);
    connect(dlg, &quesail::ui::TablespaceCreateDialog::created, this, [this](const QString &name) {
        pendingSelectName_ = name;
        setStatus(quesail::trText(QStringLiteral("表空间 %1 创建成功")).arg(name), false, true);
        if (onMutated_)
            onMutated_(folderNode_, Action::Create);
        refresh();
    });
    dlg->open();
}

void TablespacePane::setTablespacesForTest(const QVector<quesail::CatalogNode> &spaces) {
    spaces_ = spaces;
    clearListError();
    rebuildTableModel();
    if (!spaces_.isEmpty() && activeNode_.kind != meta_.itemKind)
        selectSpaceByName(spaces_.first().object, false);
    else
        syncSelectedHeaderAndQuickActions();
}

void TablespacePane::setDetailsForTest(const QString &spaceName, const quesail::CatalogObjectDetails &details) {
    detailsCache_.insert(spaceName, details);
    const int idx = findSpaceIndex(spaceName);
    if (idx >= 0) {
        updateRowInModel(idx, spaces_.at(idx));
        updateKpiCards();
        applyFilters();
    }
    if (activeNode_.object == spaceName) {
        details_ = details;
        populateDetailsViews(details_);
        syncSelectedHeaderAndQuickActions();
        rebuildPreview();
    }
}

int TablespacePane::visibleTablespaceCount() const {
    return filterProxy_ ? filterProxy_->rowCount() : 0;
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
    names.reserve(int(spaces_.size()));
    for (const auto &s : spaces_)
        names.append(s.object);
    return names;
}

std::optional<quesail::CatalogNode> TablespacePane::currentSelectedNode() const {
    const int idx = findSpaceIndex(activeNode_.object);
    if (idx >= 0)
        return spaces_.at(idx);
    if (activeNode_.kind == meta_.itemKind && !activeNode_.object.isEmpty())
        return activeNode_;
    return std::nullopt;
}

void TablespacePane::rebuildTableModel() {
    tableModel_->removeRows(0, tableModel_->rowCount());
    tableModel_->insertRows(0, int(spaces_.size()));
    for (int i = 0; i < int(spaces_.size()); ++i)
        updateRowInModel(i, spaces_.at(i));

    refreshTypeFilterOptions();
    updateKpiCards();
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

    auto *nameItem = setCell(ColName, node.object, Qt::AlignLeft | Qt::AlignVCenter, node.object);
    nameItem->setData(node.object, quesail::ui::kTablespaceObjectNameRole);
    setCell(ColType, m.typeLabel.isEmpty() ? QStringLiteral("-") : m.typeLabel,
            Qt::AlignLeft | Qt::AlignVCenter, m.typeLabel);
    setCell(ColTotal, quesail::ui::formatStorageBytes(m.totalBytes),
            Qt::AlignRight | Qt::AlignVCenter, QVariant::fromValue(m.totalBytes));
    setCell(ColUsed, quesail::ui::formatStorageBytes(m.usedBytes),
            Qt::AlignRight | Qt::AlignVCenter, QVariant::fromValue(m.usedBytes));
    auto *usageItem = setCell(ColUsage, m.usagePercent >= 0.0
                                            ? QStringLiteral("%1%").arg(QString::number(m.usagePercent, 'f', 1))
                                            : QStringLiteral("-"),
                              Qt::AlignCenter, m.usagePercent);
    usageItem->setData(m.usagePercent, quesail::ui::kTablespaceUsageRole);

    auto *statusItem = setCell(ColStatus, m.statusText, Qt::AlignCenter, static_cast<int>(m.status));
    statusItem->setData(static_cast<int>(m.status), quesail::ui::kTablespaceStatusRole);
    statusItem->setData(m.statusText, quesail::ui::kTablespaceStatusLabelRole);

    setCell(ColAutoExtend, m.autoExtendText, Qt::AlignLeft | Qt::AlignVCenter, m.autoExtendState);
    const QString pathText = !m.primaryPath.isEmpty()
        ? (m.fileCount > 1
               ? quesail::trText(QStringLiteral("%1 个文件 · %2")).arg(m.fileCount).arg(m.primaryPath)
               : m.primaryPath)
        : (m.fileCount > 0
               ? quesail::trText(QStringLiteral("%1 个文件")).arg(m.fileCount)
               : QStringLiteral("-"));
    setCell(ColPath, pathText, Qt::AlignLeft | Qt::AlignVCenter, pathText);
}

void TablespacePane::refreshTypeFilterOptions() {
    const QString prev = typeFilter_->currentData().toString();
    QSet<QString> types;
    for (int i = 0; i < tableModel_->rowCount(); ++i) {
        const QString t = tableModel_->index(i, ColType).data(Qt::DisplayRole).toString();
        if (!t.isEmpty() && t != QLatin1String("-"))
            types.insert(t);
    }
    const QSignalBlocker blocker(typeFilter_);
    typeFilter_->clear();
    typeFilter_->addItem(quesail::trText(QStringLiteral("全部类型")), QString{});
    QStringList sorted = types.values();
    sorted.sort(Qt::CaseInsensitive);
    for (const QString &t : sorted)
        typeFilter_->addItem(t, t);
    const int restore = typeFilter_->findData(prev);
    typeFilter_->setCurrentIndex(restore >= 0 ? restore : 0);
}

void TablespacePane::applyFilters() {
    auto *proxy = static_cast<TablespaceFilterProxyModel *>(filterProxy_);
    double minUsage = -1.0;
    if (usageFilter_->currentIndex() == 1)
        minUsage = 70.0;
    else if (usageFilter_->currentIndex() == 2)
        minUsage = 85.0;
    else if (usageFilter_->currentIndex() == 3)
        minUsage = 95.0;

    proxy->setCriteria(searchInput_->text(),
                       statusFilter_->currentIndex(),
                       minUsage,
                       typeFilter_->currentData().toString(),
                       alertFilterOnly_);
    updateKpiCards();
    updateEmptyState();
}

void TablespacePane::updateKpiCards() {
    const int totalCount = int(spaces_.size());
    qint64 totalBytes = 0;
    qint64 usedBytes = 0;
    bool hasAnyTotal = false;
    bool hasAnyUsed = false;
    double usageSum = 0.0;
    int usageCount = 0;
    int alertCount = 0;

    for (const auto &node : spaces_) {
        const auto it = detailsCache_.constFind(node.object);
        const quesail::CatalogObjectDetails *detPtr = (it != detailsCache_.constEnd()) ? &(*it) : nullptr;
        const auto m = quesail::ui::extractTablespaceRowMetrics(node, detPtr, family_);
        if (m.totalBytes >= 0) {
            totalBytes += m.totalBytes;
            hasAnyTotal = true;
        }
        if (m.usedBytes >= 0) {
            usedBytes += m.usedBytes;
            hasAnyUsed = true;
        }
        if (m.usagePercent >= 0.0) {
            usageSum += m.usagePercent;
            ++usageCount;
        }
        if (m.isAlert())
            ++alertCount;
    }

    const int visibleCount = filterProxy_ ? filterProxy_->rowCount() : totalCount;
    kpiTotal_->setValue(QString::number(totalCount));
    kpiTotal_->setSubtitle(visibleCount != totalCount
                               ? quesail::trText(QStringLiteral("当前筛选 %1 项")).arg(visibleCount)
                               : meta_.entityLabel);

    kpiCapacity_->setValue(hasAnyTotal ? quesail::ui::formatStorageBytes(totalBytes) : QStringLiteral("-"));
    kpiCapacity_->setSubtitle(hasAnyUsed
                                  ? quesail::trText(QStringLiteral("已用 %1")).arg(quesail::ui::formatStorageBytes(usedBytes))
                                  : quesail::trText(QStringLiteral("按需读取详情统计")));

    if (usageCount > 0) {
        const double avg = usageSum / double(usageCount);
        kpiUsage_->setValue(QStringLiteral("%1%").arg(QString::number(avg, 'f', 1)));
        kpiUsage_->setSubtitle(quesail::trText(QStringLiteral("统计 %1 个表空间")).arg(usageCount));
        kpiUsage_->setTone(avg >= 85.0 ? quesail::ui::TablespaceKpiCard::Tone::Danger
                                       : (avg >= 70.0 ? quesail::ui::TablespaceKpiCard::Tone::Warning
                                                      : quesail::ui::TablespaceKpiCard::Tone::Success));
    } else {
        kpiUsage_->setValue(QStringLiteral("-"));
        kpiUsage_->setSubtitle(quesail::trText(QStringLiteral("暂无使用率数据")));
        kpiUsage_->setTone(quesail::ui::TablespaceKpiCard::Tone::Neutral);
    }

    kpiAlert_->setValue(QString::number(alertCount));
    kpiAlert_->setTone(alertCount > 0 ? quesail::ui::TablespaceKpiCard::Tone::Danger
                                      : quesail::ui::TablespaceKpiCard::Tone::Success);
    kpiAlert_->setSubtitle(alertCount > 0
                               ? (alertFilterOnly_ ? quesail::trText(QStringLiteral("点击显示全部"))
                                                   : quesail::trText(QStringLiteral("点击仅看异常项")))
                               : quesail::trText(QStringLiteral("全部正常")));
}

void TablespacePane::updateEmptyState() {
    listStack_->setCurrentIndex(spaces_.isEmpty() ? 1 : 0);
}

void TablespacePane::selectSpaceByName(const QString &name, bool loadDetails) {
    const int srcIdx = findSpaceIndex(name);
    if (srcIdx < 0)
        return;
    activeNode_ = spaces_.at(srcIdx);
    const QModelIndex srcIndex = tableModel_->index(srcIdx, ColName);
    const QModelIndex proxyIndex = filterProxy_->mapFromSource(srcIndex);
    if (proxyIndex.isValid()) {
        const QSignalBlocker blocker(listView_->selectionModel());
        listView_->selectionModel()->setCurrentIndex(
            proxyIndex, QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
        listView_->scrollTo(proxyIndex);
    }
    syncSelectedHeaderAndQuickActions();
    populateActionList(std::nullopt);
    if (detailsCache_.contains(name)) {
        details_ = detailsCache_.value(name);
        populateDetailsViews(details_);
    }
    if (loadDetails)
        loadDetailsAsync();
}

void TablespacePane::syncSelectedHeaderAndQuickActions() {
    const auto &c = quesail::activeThemeSpec().colors;
    const auto selected = currentSelectedNode();
    if (!selected) {
        selectedNameLabel_->setText(quesail::trText(QStringLiteral("未选择表空间")));
        selectedStatusPill_->setVisible(false);
        quickResizeBtn_->setVisible(false);
        quickAddFileBtn_->setVisible(false);
        quickDropBtn_->setVisible(false);
        fileAddBtn_->setVisible(false);
        fileResizeBtn_->setVisible(false);
        fileGrowthBtn_->setVisible(false);
        return;
    }

    const auto it = detailsCache_.constFind(selected->object);
    const quesail::CatalogObjectDetails *detPtr = (it != detailsCache_.constEnd()) ? &(*it) : nullptr;
    const auto m = quesail::ui::extractTablespaceRowMetrics(*selected, detPtr, family_);
    selectedNameLabel_->setText(selected->object);

    QString dotHex = c.textMuted;
    if (m.status == StatusKind::Online)
        dotHex = c.success;
    else if (m.status == StatusKind::ReadOnly)
        dotHex = c.accent;
    else if (m.status == StatusKind::Alert)
        dotHex = c.danger;
    QColor bg(dotHex);
    bg.setAlphaF(0.14);
    QColor bd(dotHex);
    bd.setAlphaF(0.38);
    selectedStatusPill_->setText(m.statusText);
    selectedStatusPill_->setStyleSheet(QStringLiteral(
        "QLabel { background-color: %1; color: %2; border: 1px solid %3; border-radius: 10px; padding: 1px 9px; font-size: 11px; }")
        .arg(bg.name(QColor::HexArgb), dotHex, bd.name(QColor::HexArgb)));
    selectedStatusPill_->setVisible(true);

    if (meta_.readOnlySurface) {
        quickResizeBtn_->setVisible(false);
        quickAddFileBtn_->setVisible(false);
        quickDropBtn_->setVisible(false);
        fileAddBtn_->setVisible(false);
        fileResizeBtn_->setVisible(false);
        fileGrowthBtn_->setVisible(false);
        return;
    }

    const auto actions = quesail::tablespaceActions(profile_, *selected);
    const bool canResize = actions.contains(Action::ResizeFile);
    const bool canAddFile = actions.contains(Action::AddFile);
    const bool canGrowth = actions.contains(Action::ConfigureFileGrowth);
    const bool canDrop = actions.contains(Action::Drop) || actions.contains(Action::DropWithContents);
    quickResizeBtn_->setVisible(canResize);
    quickAddFileBtn_->setVisible(canAddFile);
    quickDropBtn_->setVisible(canDrop);
    fileAddBtn_->setVisible(canAddFile);
    fileResizeBtn_->setVisible(canResize);
    fileGrowthBtn_->setVisible(canGrowth);
}

void TablespacePane::jumpToAction(Action action) {
    detailTabs_->setCurrentIndex(2);
    for (int i = 0; i < actionList_->count(); ++i) {
        auto *item = actionList_->item(i);
        if (item && static_cast<Action>(item->data(Qt::UserRole).toInt()) == action) {
            actionList_->setCurrentRow(i);
            selectAction(action);
            return;
        }
    }
}

void TablespacePane::showListContextMenu(const QPoint &pos) {
    const QModelIndex idx = listView_->indexAt(pos);
    if (!idx.isValid())
        return;
    const QString objName = filterProxy_->index(idx.row(), ColName).data(quesail::ui::kTablespaceObjectNameRole).toString();
    const int spaceIdx = findSpaceIndex(objName);
    if (spaceIdx < 0)
        return;
    selectSpaceByName(objName, true);
    if (meta_.readOnlySurface)
        return;

    const auto actions = quesail::tablespaceActions(profile_, spaces_.at(spaceIdx));
    QMenu menu(this);
    for (const Action a : actions) {
        if (!isSpaceScopedAction(a) && !(family_ == Family::SqlServer && a == Action::SetDatabaseDefault))
            continue;
        auto *act = menu.addAction(quesail::ui::quickActionIcon(iconForAction(a), false),
                                   quesail::tablespaceActionName(a));
        connect(act, &QAction::triggered, this, [this, a] { jumpToAction(a); });
    }
    if (!menu.isEmpty())
        menu.exec(listView_->viewport()->mapToGlobal(pos));
}

void TablespacePane::setStatus(const QString &message, bool isError, bool isSuccess) {
    const auto &c = quesail::activeThemeSpec().colors;
    const QString color = isError ? c.danger : isSuccess ? c.success : c.textMuted;
    statusLabel_->setStyleSheet(QStringLiteral("QLabel { color: %1; }").arg(color));
    statusLabel_->setText(message);
}

void TablespacePane::setWorking(bool working, const QString &message) {
    working_.store(working);
    newSpaceBtn_->setEnabled(!working);
    refreshBtn_->setEnabled(!working);
    actionList_->setEnabled(!working);
    stopBtn_->setEnabled(working);
    executeBtn_->setEnabled(!working && sqlValid_ && !profile_.readOnly);
    if (!message.isEmpty())
        setStatus(message);
}

void TablespacePane::showListError(const QString &message) {
    listErrorLabel_->setText(message);
    listErrorBanner_->setVisible(!message.isEmpty());
}

void TablespacePane::clearListError() {
    listErrorLabel_->clear();
    listErrorBanner_->setVisible(false);
}

void TablespacePane::populateDetailsViews(const quesail::CatalogObjectDetails &details) {
    propsTree_->clear();
    for (const auto &prop : details.properties)
        new QTreeWidgetItem(propsTree_, QStringList{prop.first, prop.second});
    if (propsTree_->topLevelItemCount() == 0 && !activeNode_.object.isEmpty()) {
        new QTreeWidgetItem(propsTree_, QStringList{quesail::trText(QStringLiteral("名称")), activeNode_.object});
        if (!activeNode_.detail.isEmpty())
            new QTreeWidgetItem(propsTree_, QStringList{quesail::trText(QStringLiteral("类型")), activeNode_.detail});
    }

    filesTree_->clear();
    const QSignalBlocker blocker(fileSelect_);
    const QString prevId = currentFileIdentity();
    fileSelect_->clear();
    const auto files = details.settings.value(QStringLiteral("files")).toList();
    int restoreIdx = 0;
    for (int i = 0; i < int(files.size()); ++i) {
        const auto info = files.at(i).toMap();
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
            formatMiB(sizeBytes),
            !statusText.isEmpty() ? statusText
                                  : (ae ? quesail::trText(QStringLiteral("是")) : quesail::trText(QStringLiteral("否"))),
            ae && stepKiB > 0 ? QStringLiteral("%1 KiB").arg(stepKiB) : QStringLiteral("-"),
            ae ? (limitBytes > 0 ? formatMiB(limitBytes) : quesail::trText(QStringLiteral("不限"))) : QStringLiteral("-")
        });
        row->setData(0, Qt::UserRole, id);
        fileSelect_->addItem(displayPath, info);
        if (!prevId.isEmpty() && prevId == id)
            restoreIdx = i;
    }
    if (fileSelect_->count() > 0)
        fileSelect_->setCurrentIndex(restoreIdx);
    fileSelect_->setEnabled(fileSelect_->count() > 0);
}

void TablespacePane::loadSpacesAsync() {
    if (profile_.http.enabled)
        return;
    const auto resolved = profileResolver_
        ? profileResolver_(folderNode_)
        : std::optional<quesail::ConnectionProfile>(profile_);
    if (!resolved)
        return;
    const auto cancel = quesail::cancellation();
    QPointer<TablespacePane> self(this);
    auto *th = QThread::create([self, prof = *resolved, cancel] {
        QVector<quesail::CatalogNode> list;
        QString err;
        try {
            auto db = quesail::connectDatabase(prof);
            const auto res = quesail::loadTablespaces(*db, prof, cancel);
            list = res.nodes;
            err = res.error;
        } catch (const std::exception &ex) {
            err = QString::fromUtf8(ex.what());
        } catch (...) {
            err = quesail::trText(QStringLiteral("读取表空间列表失败"));
        }
        if (!self)
            return;
        QMetaObject::invokeMethod(self.data(), [self, list = std::move(list), err] {
            if (!self)
                return;
            if (!err.isEmpty()) {
                self->showListError(err);
                return;
            }
            self->clearListError();
            self->spaces_ = list;
            self->rebuildTableModel();
            if (!self->spaces_.isEmpty() && self->findSpaceIndex(self->activeNode_.object) < 0)
                self->selectSpaceByName(self->spaces_.first().object, true);
        }, Qt::QueuedConnection);
    });
    connect(th, &QThread::finished, th, &QObject::deleteLater);
    th->start();
}

void TablespacePane::loadDetailsAsync() {
    if (profile_.http.enabled || activeNode_.object.isEmpty())
        return;
    const auto resolved = profileResolver_
        ? profileResolver_(activeNode_)
        : std::optional<quesail::ConnectionProfile>(profile_);
    if (!resolved)
        return;
    const quesail::CatalogNode nodeCopy = activeNode_;
    const quint64 seq = ++detailRequestSeq_;
    const auto cancel = quesail::cancellation();
    QPointer<TablespacePane> self(this);
    auto *th = QThread::create([self, prof = *resolved, nodeCopy, seq, cancel] {
        quesail::CatalogObjectDetails details;
        QString err;
        try {
            auto db = quesail::connectDatabase(prof);
            details = quesail::readTablespaceDetails(*db, prof, nodeCopy, cancel);
            err = details.error;
        } catch (const std::exception &ex) {
            err = QString::fromUtf8(ex.what());
        } catch (...) {
            err = quesail::trText(QStringLiteral("读取表空间详情失败"));
        }
        if (!self)
            return;
        QMetaObject::invokeMethod(self.data(), [self, nodeCopy, seq, details = std::move(details), err] {
            if (!self || seq != self->detailRequestSeq_)
                return;
            self->detailsCache_.insert(nodeCopy.object, details);
            const int srcIdx = self->findSpaceIndex(nodeCopy.object);
            if (srcIdx >= 0) {
                self->updateRowInModel(srcIdx, self->spaces_.at(srcIdx));
                self->updateKpiCards();
            }
            if (self->activeNode_.object != nodeCopy.object)
                return;
            self->details_ = details;
            self->populateDetailsViews(details);
            self->syncSelectedHeaderAndQuickActions();
            self->rebuildPreview();
            if (!err.isEmpty())
                self->setStatus(err, true);
        }, Qt::QueuedConnection);
    });
    connect(th, &QThread::finished, th, &QObject::deleteLater);
    th->start();
}

