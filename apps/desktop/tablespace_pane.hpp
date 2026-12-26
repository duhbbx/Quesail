// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/cancellation.hpp"
#include "quesail/tablespaces.hpp"
#include "tablespace_pane_widgets.hpp"
#include "workspace_pane.hpp"

#include <QHash>
#include <QVector>
#include <atomic>
#include <functional>
#include <optional>

class QEvent;
class QFormLayout;
class QFrame;
class QLabel;
class QListWidget;
class QPlainTextEdit;
class QSortFilterProxyModel;
class QStackedWidget;
class QStandardItemModel;
class QTabWidget;
class QTreeView;
class QTreeWidget;
class QWidget;

namespace quesail::ui {
class CheckBox;
class MultiLineInput;
class NumberInput;
class PushButton;
class Select;
class TextInput;
class TablespaceCreateDialog;
}

class TablespacePane final : public WorkspacePane {
    Q_OBJECT

public:
    using ProfileResolver = std::function<std::optional<quesail::ConnectionProfile>(const quesail::CatalogNode &)>;
    using MutatedCallback = std::function<void(const quesail::CatalogNode &, quesail::TablespaceAction)>;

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
    void openCreateWizard();
    QJsonObject sessionState() const override;

    // Helpers exposed for desktop tests
    void setTablespacesForTest(const QVector<quesail::CatalogNode> &spaces);
    void setDetailsForTest(const QString &spaceName, const quesail::CatalogObjectDetails &details);
    int visibleTablespaceCount() const;

protected:
    void changeEvent(QEvent *event) override;

private:
    void buildUi();
    QWidget *buildListCard(QWidget *parent);
    QWidget *buildDetailCard(QWidget *parent);
    QWidget *buildActionTab(QWidget *parent);
    void applyThemeStyles();
    void updateHeaderTitle();
    void rebuildTableModel();
    void updateRowInModel(int sourceRow, const quesail::CatalogNode &node);
    void refreshTypeFilterOptions();
    void applyFilters();
    void updateKpiCards();
    void updateEmptyState();
    void selectSpaceByName(const QString &name, bool loadDetails = true);
    void syncSelectedHeaderAndQuickActions();
    void populateActionList(std::optional<quesail::TablespaceAction> preferredAction);
    void selectAction(quesail::TablespaceAction action);
    void jumpToAction(quesail::TablespaceAction action);
    void configureFormForAction();
    void setRowVisible(QWidget *fieldWidget, bool visible);
    quesail::TablespaceRequest buildRequest(bool *growthChangedOut = nullptr) const;
    void rebuildPreview();
    void setStatus(const QString &message, bool isError = false, bool isSuccess = false);
    void setWorking(bool working, const QString &message = {});
    void loadSpacesAsync();
    void loadDetailsAsync();
    void executeCurrentAction();
    void populateDetailsViews(const quesail::CatalogObjectDetails &details);
    void showListContextMenu(const QPoint &pos);
    void showListError(const QString &message);
    void clearListError();
    QString currentFileIdentity() const;
    QStringList existingSpaceNames() const;
    int findSpaceIndex(const QString &name) const;
    std::optional<quesail::CatalogNode> currentSelectedNode() const;

    quesail::ConnectionProfile profile_;
    quesail::CatalogNode activeNode_;
    quesail::CatalogNode folderNode_;
    ProfileResolver profileResolver_;
    MutatedCallback onMutated_;
    quesail::TablespaceFamily family_ = quesail::TablespaceFamily::Unsupported;
    quesail::TablespaceSurfaceMeta meta_;
    quesail::TablespaceAction activeAction_ = quesail::TablespaceAction::Create;
    QVector<quesail::CatalogNode> spaces_;
    QHash<QString, quesail::CatalogObjectDetails> detailsCache_;
    quesail::CatalogObjectDetails details_;
    quesail::Cancellation cancel_;
    std::atomic<bool> working_{false};
    quint64 detailRequestSeq_ = 0;
    bool sqlValid_ = false;
    bool oldLogging_ = false;
    bool alertFilterOnly_ = false;
    bool userInteracted_ = false;
    bool applyingTheme_ = false;
    QString lastGeneratedSql_;
    QString pendingSelectName_;

    // Header
    QLabel *iconLabel_ = nullptr;
    QLabel *titleLabel_ = nullptr;
    quesail::ui::PushButton *newSpaceBtn_ = nullptr;
    quesail::ui::PushButton *refreshBtn_ = nullptr;

    // KPI Cards
    quesail::ui::TablespaceKpiCard *kpiTotal_ = nullptr;
    quesail::ui::TablespaceKpiCard *kpiCapacity_ = nullptr;
    quesail::ui::TablespaceKpiCard *kpiUsage_ = nullptr;
    quesail::ui::TablespaceKpiCard *kpiAlert_ = nullptr;

    // Filter bar
    quesail::ui::TextInput *searchInput_ = nullptr;
    quesail::ui::Select *statusFilter_ = nullptr;
    quesail::ui::Select *usageFilter_ = nullptr;
    quesail::ui::Select *typeFilter_ = nullptr;
    quesail::ui::PushButton *resetFilterBtn_ = nullptr;

    // Upper list card
    QFrame *listErrorBanner_ = nullptr;
    QLabel *listErrorLabel_ = nullptr;
    quesail::ui::PushButton *retryListBtn_ = nullptr;
    QStackedWidget *listStack_ = nullptr;
    QStandardItemModel *tableModel_ = nullptr;
    QSortFilterProxyModel *filterProxy_ = nullptr;
    QTreeView *listView_ = nullptr;
    QLabel *emptyTitleLabel_ = nullptr;
    quesail::ui::PushButton *emptyCreateBtn_ = nullptr;

    // Lower detail card
    QLabel *selectedNameLabel_ = nullptr;
    QLabel *selectedStatusPill_ = nullptr;
    quesail::ui::PushButton *quickResizeBtn_ = nullptr;
    quesail::ui::PushButton *quickAddFileBtn_ = nullptr;
    quesail::ui::PushButton *quickDropBtn_ = nullptr;
    QTabWidget *detailTabs_ = nullptr;
    QTreeWidget *propsTree_ = nullptr;
    QTreeWidget *filesTree_ = nullptr;
    quesail::ui::PushButton *fileAddBtn_ = nullptr;
    quesail::ui::PushButton *fileResizeBtn_ = nullptr;
    quesail::ui::PushButton *fileGrowthBtn_ = nullptr;

    // Action workbench tab
    QListWidget *actionList_ = nullptr;
    QLabel *actionTitle_ = nullptr;
    QLabel *actionHint_ = nullptr;
    QFormLayout *form_ = nullptr;

    quesail::ui::TextInput *nameInput_ = nullptr;
    quesail::ui::TextInput *ownerInput_ = nullptr;
    quesail::ui::Select *typeSelect_ = nullptr;
    quesail::ui::CheckBox *bigfileCheck_ = nullptr;
    quesail::ui::TextInput *locationInput_ = nullptr;
    quesail::ui::TextInput *logicalFileNameInput_ = nullptr;
    quesail::ui::TextInput *newFilePathInput_ = nullptr;
    quesail::ui::MultiLineInput *segmentLocationsInput_ = nullptr;
    quesail::ui::Select *encryptionSelect_ = nullptr;
    quesail::ui::CheckBox *relativeCheck_ = nullptr;
    quesail::ui::Select *fileSelect_ = nullptr;
    quesail::ui::NumberInput *sizeSpin_ = nullptr;
    quesail::ui::NumberInput *fileLimitSpin_ = nullptr;
    quesail::ui::CheckBox *autoExtendCheck_ = nullptr;
    quesail::ui::NumberInput *growthStepSpin_ = nullptr;
    quesail::ui::CheckBox *growthUnlimitedCheck_ = nullptr;
    quesail::ui::NumberInput *growthLimitSpin_ = nullptr;
    quesail::ui::Select *damengCacheSelect_ = nullptr;
    quesail::ui::CheckBox *loggingCheck_ = nullptr;
    quesail::ui::MultiLineInput *commentInput_ = nullptr;
    quesail::ui::TextInput *maxSizeInput_ = nullptr;
    quesail::ui::Select *db2ResizeSelect_ = nullptr;
    quesail::ui::TextInput *db2IncreaseInput_ = nullptr;
    quesail::ui::Select *plannerOptionSelect_ = nullptr;
    quesail::ui::TextInput *plannerValueInput_ = nullptr;
    quesail::ui::MultiLineInput *replicaInput_ = nullptr;
    quesail::ui::MultiLineInput *readReplicaInput_ = nullptr;
    quesail::ui::TextInput *confirmInput_ = nullptr;

    QPlainTextEdit *sqlPreview_ = nullptr;
    QLabel *statusLabel_ = nullptr;
    quesail::ui::PushButton *copySqlBtn_ = nullptr;
    quesail::ui::PushButton *stopBtn_ = nullptr;
    quesail::ui::PushButton *executeBtn_ = nullptr;
};
