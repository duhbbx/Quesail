// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/cancellation.hpp"
#include "quesail/tablespaces.hpp"
#include "tablespace_pane_widgets.hpp"
#include "workspace_pane.hpp"

#include <QHash>
#include <QStringList>
#include <QVector>
#include <atomic>
#include <functional>
#include <optional>

class QEvent;
class QFrame;
class QLabel;
class QMenu;
class QSortFilterProxyModel;
class QSplitter;
class QStackedWidget;
class QStandardItemModel;
class QTabWidget;
class QTreeView;
class QTreeWidget;
class QWidget;

namespace quesail::ui {
class Button;
class PushButton;
class TextInput;
}

class TablespacePane final : public WorkspacePane {
    Q_OBJECT

public:
    using ProfileResolver = std::function<std::optional<quesail::ConnectionProfile>(const quesail::CatalogNode &)>;
    using MutatedCallback = std::function<void(const quesail::CatalogNode &, quesail::TablespaceAction)>;

    enum class ColumnId {
        Name,
        Type,
        Owner,
        Capacity,
        Usage,
        Status,
        AutoExtend,
        MaxSize,
        Encryption,
        Path,
        Comment
    };

    explicit TablespacePane(quesail::ConnectionProfile profile,
                            const quesail::CatalogNode &initialNode,
                            std::optional<quesail::TablespaceAction> initialAction,
                            ProfileResolver profileResolver,
                            MutatedCallback onMutated,
                            QWidget *parent = nullptr);
    ~TablespacePane() override;

    void focusNode(const quesail::CatalogNode &node,
                   std::optional<quesail::TablespaceAction> initialAction = std::nullopt);
    void refresh();
    void openActionDialog(quesail::TablespaceAction action, const QString &initialFileIdentity = {});
    QJsonObject sessionState() const override;

    // Helpers exposed for desktop tests
    void setTablespacesForTest(const QVector<quesail::CatalogNode> &spaces);
    void setDetailsForTest(const QString &spaceName, const quesail::CatalogObjectDetails &details);
    int visibleTablespaceCount() const;
    int columnCountForTest() const;
    QStringList columnHeadersForTest() const;
    bool isDetailVisible() const;
    void setDetailVisible(bool visible);

protected:
    void changeEvent(QEvent *event) override;

private:
    void computeColumns();
    void buildUi();
    QWidget *buildListCard(QWidget *parent);
    QWidget *buildDetailCard(QWidget *parent);
    void applyThemeStyles();
    void updateHeaderTitle();
    void rebuildTableModel();
    void updateRowInModel(int sourceRow, const quesail::CatalogNode &node);
    void applyFilters();
    void updateSummaryBar();
    void updateEmptyState();
    void selectSpaceByName(const QString &name, bool loadDetails = true);
    void syncToolbarAndSelectionHeader();
    void syncFileToolbar();
    void populateDetailsViews(const quesail::CatalogObjectDetails &details);
    void showListContextMenu(const QPoint &pos);
    void showListError(const QString &message);
    void clearListError();
    void loadSpacesAsync();
    void loadDetailsAsync();
    void setWorking(bool working);
    int findSpaceIndex(const QString &name) const;
    QStringList existingSpaceNames() const;
    QString selectedFileIdentity() const;
    std::optional<quesail::CatalogNode> currentSelectedNode() const;
    QVector<quesail::TablespaceAction> spaceScopedActions(const quesail::CatalogNode &node) const;

    quesail::ConnectionProfile profile_;
    quesail::CatalogNode activeNode_;
    quesail::CatalogNode folderNode_;
    ProfileResolver profileResolver_;
    MutatedCallback onMutated_;
    quesail::TablespaceFamily family_ = quesail::TablespaceFamily::Unsupported;
    quesail::TablespaceSurfaceMeta meta_;
    QVector<ColumnId> columns_;
    int usageCol_ = -1;
    int statusCol_ = -1;
    int nameCol_ = 0;

    QVector<quesail::CatalogNode> spaces_;
    QHash<QString, quesail::CatalogObjectDetails> detailsCache_;
    quesail::CatalogObjectDetails details_;
    quesail::Cancellation cancel_;
    std::atomic<bool> working_{false};
    quint64 detailRequestSeq_ = 0;
    bool alertFilterOnly_ = false;
    bool detailExpanded_ = true;
    bool applyingTheme_ = false;
    QString pendingSelectName_;
    std::optional<quesail::TablespaceAction> primaryAction1_;
    std::optional<quesail::TablespaceAction> primaryAction2_;
    std::optional<quesail::TablespaceAction> dropAction_;

    // Header
    QLabel *iconLabel_ = nullptr;
    QLabel *titleLabel_ = nullptr;

    // Single-row toolbar
    quesail::ui::PushButton *newSpaceBtn_ = nullptr;
    quesail::ui::PushButton *primaryBtn1_ = nullptr;
    quesail::ui::PushButton *primaryBtn2_ = nullptr;
    quesail::ui::Button *statusMenuBtn_ = nullptr;
    QMenu *statusMenu_ = nullptr;
    quesail::ui::Button *moreMenuBtn_ = nullptr;
    QMenu *moreMenu_ = nullptr;
    quesail::ui::PushButton *dropBtn_ = nullptr;
    quesail::ui::TextInput *searchInput_ = nullptr;
    quesail::ui::PushButton *detailToggleBtn_ = nullptr;
    quesail::ui::PushButton *refreshBtn_ = nullptr;

    // List card & summary bar
    QSplitter *mainSplit_ = nullptr;
    QFrame *listCard_ = nullptr;
    QFrame *listErrorBanner_ = nullptr;
    QLabel *listErrorLabel_ = nullptr;
    quesail::ui::PushButton *retryListBtn_ = nullptr;
    QStackedWidget *listStack_ = nullptr;
    QStandardItemModel *tableModel_ = nullptr;
    QSortFilterProxyModel *filterProxy_ = nullptr;
    quesail::ui::TablespaceUsageDelegate *usageDelegate_ = nullptr;
    QTreeView *listView_ = nullptr;
    QLabel *emptyTitleLabel_ = nullptr;
    quesail::ui::PushButton *emptyCreateBtn_ = nullptr;
    QFrame *summaryBar_ = nullptr;
    QLabel *summaryLabel_ = nullptr;
    quesail::ui::PushButton *alertFilterBtn_ = nullptr;

    // Collapsible bottom detail drawer
    QFrame *detailCard_ = nullptr;
    QLabel *selectedNameLabel_ = nullptr;
    QLabel *selectedStatusPill_ = nullptr;
    quesail::ui::PushButton *collapseDetailBtn_ = nullptr;
    QTabWidget *detailTabs_ = nullptr;
    QTreeWidget *propsTree_ = nullptr;
    QTreeWidget *filesTree_ = nullptr;
    quesail::ui::PushButton *fileAddBtn_ = nullptr;
    quesail::ui::PushButton *fileResizeBtn_ = nullptr;
    quesail::ui::PushButton *fileGrowthBtn_ = nullptr;
    quesail::ui::PushButton *fileRenameBtn_ = nullptr;
    quesail::ui::PushButton *fileDropBtn_ = nullptr;
};
