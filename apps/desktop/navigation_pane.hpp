#pragma once

#include "application_settings.hpp"
#include "quesail/catalog.hpp"
#include "quesail/query_snippets.hpp"
#include "quesail/table_drag_copy.hpp"
#include <QHash>
#include <QJsonObject>
#include <QList>
#include <QPersistentModelIndex>
#include <QSet>
#include <QTimer>
#include <QWidget>
#include <functional>
#include <optional>
#include <utility>

class QAction;
class QEvent;
class QFrame;
class QMenu;
class QLabel;
class QTreeWidgetItem;
namespace quesail {
struct CachedObjectName;
struct ConnectionGroup;
struct ConnectionProfile;
class ProfileStore;
class QueryService;
enum class NodeAction;
namespace ui {
class ObjectTree;
class TextInput;
class Button;
} // namespace ui
} // namespace quesail

class NavigationPane final : public QWidget {
    Q_OBJECT

  public:
    using CredentialPrompt = std::function<bool(quesail::ConnectionProfile &)>;
    using NodePredicate = std::function<bool(const quesail::CatalogNode &)>;
    using SaveTableSettings = std::function<bool(const QJsonObject &)>;

    NavigationPane(quesail::QueryService &service,
                   QVector<quesail::ConnectionProfile> &profiles,
                   const quesail::ProfileStore &profileStore,
                   QString metadataPath,
                   QJsonObject &tableSettings,
                   SaveTableSettings saveTableSettings, CredentialPrompt prompt,
                   QWidget *parent = nullptr);

    void setObjectNavigationSettings(const ObjectNavigationSettings &);
    void setCatalogObjectLimit(int limit);
    int catalogObjectLimit() const { return catalogObjectLimit_; }
    struct SearchScope {
        QString profileId, database, schema;
        bool active() const { return !profileId.isEmpty(); }
    };
    static bool matchesSearchScope(const QString &profileId,
                                   const quesail::CachedObjectName &match,
                                   const SearchScope &scope);
    enum class SearchMatchMode {
        Contains,
        Exact,
        Fuzzy,
        Regex,
        Wildcard
    };
    enum class SearchObjectType : unsigned int {
        None = 0,
        Connection = 1u << 0,
        DatabaseSchema = 1u << 1,
        Table = 1u << 2,
        View = 1u << 3,
        Routine = 1u << 4,
        Trigger = 1u << 5,
        Query = 1u << 6
    };
    struct SearchOptions {
        SearchMatchMode matchMode = SearchMatchMode::Contains;
        bool currentScopeOnly = false;
        bool caseSensitive = false;
        unsigned int objectTypeMask = 0;
        bool hasTypeFilter() const { return objectTypeMask != 0; }
        bool includesType(SearchObjectType type) const {
            return objectTypeMask == 0 || (objectTypeMask & static_cast<unsigned int>(type)) != 0;
        }
    };
    static bool matchesObjectTypeFilter(const QString &kind, const SearchOptions &options);
    struct SearchMatchResult {
        bool matched = false;
        int score = 0;
        QVector<QPoint> ranges;
    };
    static SearchMatchResult matchObjectName(const QString &candidateName,
                                             const QString &term,
                                             const SearchOptions &options,
                                             QString *regexError = nullptr);
    static bool matchesExactObjectName(const QString &candidateName, const QString &term);
    static bool matchesObjectFilterPattern(const QString &candidateName,
                                           const QString &expression,
                                           bool wholeWord = false);
    QTreeWidgetItem *currentItem() const;
    QTreeWidgetItem *connectionItem(const QString &id) const;
    QTreeWidgetItem *catalogItem(const QString &id,
                                 const quesail::CatalogNode &node) const;
    QTreeWidgetItem *findCatalogItem(const QString &id,
                                     const NodePredicate &matches) const;
    QVector<quesail::CatalogNode> namespaces(const QString &id) const;
    void selectItem(QTreeWidgetItem *, bool reveal = false);
    void locateObject(const QString &profileId, const quesail::CachedObjectName &target);
    void focusTree();
    QPersistentModelIndex indexFor(QTreeWidgetItem *) const;
    QTreeWidgetItem *itemFor(const QPersistentModelIndex &) const;

    const QVector<quesail::ConnectionGroup> &connectionGroups() const;
    void setConnectionGroups(QVector<quesail::ConnectionGroup> groups);
    static bool isConnectionGroup(const QTreeWidgetItem *);
    static bool isTranslatableNode(const quesail::CatalogNode &node);
    QString selectedConnectionGroup() const;
    QString selectedObjectCategory() const;
    void addConnectionGroup();
    void renameSelection();
    void appendGroupAction(QMenu &, quesail::NodeAction, QTreeWidgetItem *);
    static QString tableSettingsKey(const QString &,
                                    const quesail::CatalogNode &);
    void updateTableSettingsForObjectChange(const QString &id,
                                            const quesail::CatalogNode &,
                                            const QString &newName = {});
    void removeTableSettings(const QString &, const QVector<quesail::CatalogNode> &);
    bool isFavoriteTable(const QString &id, const quesail::CatalogNode &node) const;
    void toggleFavoriteTable(const QString &id, const quesail::CatalogNode &node);
    void rebuild();
    void setSnippetLibrary(quesail::QuerySnippetLibrary);
    void refreshQueryLibraryTree();
    int refreshConnectionStates(const QString &disconnectingProfile);
    void updateConnectionTooltip(const quesail::ConnectionProfile &profile);
    void clearConnectionCatalog(QTreeWidgetItem *);
    void collapseConnectionKeepingCache(QTreeWidgetItem *);
    void setManuallyDisconnectedChecker(std::function<bool(const QString &)> fn) { isManuallyDisconnected_ = std::move(fn); }
    bool namespaceOpen(QTreeWidgetItem *) const;
    void clearNamespace(QTreeWidgetItem *);

    void openConnection(QTreeWidgetItem *);
    void setSshConnected(const QString &id, bool connected);
    bool connectionOpen(const QString &id) const;
    QStringList openConnectionIdsInGroup(const QString &groupId) const;
    QStringList openConnectionIds() const;
    QString connectionGroupName(const QString &groupId) const;
    int refreshGroupConnectionCounts();
    void openDatabase(QTreeWidgetItem *, bool openQuery = true);
    void requestLoad(QTreeWidgetItem *);
    void expandCatalog(QTreeWidgetItem *, bool refresh = false,
                       bool isolated = false);
    void queueRefresh(const QString &profileId);
    void scheduleRefresh();
    void invalidateTable(const QString &id, const quesail::CatalogNode &table, bool refreshExpanded = false);
    void refreshFolder(const QString &id, const quesail::CatalogNode &context,
                       const QString &kind, bool onlyExpanded = false);

    void navigateFolder(const QString &kind);
    void cancelFolderNavigation();
    void showContextMenu(QTreeWidgetItem *, const QPoint &global);
    bool dialogOpen() const { return dialogOpen_; }
    void setDialogOpen(bool open);
    int treeItemCount() const;
    void setSilentCredentialLoader(CredentialPrompt loader);
    void startStartupAutoConnect(const QStringList &profileIds);
    bool startupAutoConnectActive() const;
    int startupAutoConnectFailureCount() const;
    QJsonObject captureNavigationState() const;
    void restoreNavigationState(const QJsonObject &state, const QString &mode);
    void cancelNavigationRestore();
    bool navigationRestoreActive() const;

  signals:
    void collapsePanelRequested();
    void selectionChanged();
    void sshRequested(const QString &id);
    void infraNodeRequested(const QString &profileId, const quesail::CatalogNode &node);
    void snippetRequested(const QString &id);
    void queryLibraryRefreshRequested();
    void queryLibraryFileRequested(const QString& profile, const QString& database,
                                   const QString& schema, const QString& file);
    void queryLibraryRequested(const QString &profile, const QString &database,
                               const QString &schema, const QString &group);
    void treeRebuilt();
    void connectionLayoutSaved();
    void connectionRenamed(const QString &id, const QString &name);
    void objectsRequested(QTreeWidgetItem *item);
    void serverAccountsRequested(const QString& profileId);
    void scheduledJobsRequested(const QString& profileId);
    void tablespaceRequested(const QString& profileId, const quesail::CatalogNode& node);
    void eventRequested(const QString& profileId, const quesail::CatalogNode& node);
    void previewRequested(QTreeWidgetItem *item);
    void tableChildRequested(QTreeWidgetItem *item);
    void sourceRequested(QTreeWidgetItem *item);
    void populateContextMenu(QMenu *menu, QTreeWidgetItem *item);
    void populateBatchContextMenu(QMenu *menu, const QString &profileId, const QVector<quesail::CatalogNode>&);
    void catalogActivityChanged();
    void serverInfoReceived(const QString &id, const QString &version,
                            quesail::DatabaseVersion detected);
    void catalogLoaded(const QString &id, const quesail::CatalogNode &node,
                       const quesail::CatalogResult &result);
    void databaseOpened(const QString &id, const quesail::CatalogNode &node);
    void sqlFilesDropped(const QString &profileId, const quesail::CatalogNode &node, const QStringList &files);
    void tablesDropped(const quesail::TableCopySeed &seed);
    void copyTablesRequested(const QString &profileId, const quesail::CatalogNode &scope, const QStringList &tables);
    void pasteTablesRequested(QTreeWidgetItem *targetItem);
    void statusChanged(const QString &message);
    void newLocalDatabaseRequested();
    void closeGroupConnectionsRequested(const QString &groupId);
    void closeAllConnectionsRequested();
    void connectionExpanded(const QString &profileId);
    void passwordExpiredDetected(const QString &profileId, const QString &errorMessage);
    void errorOccurred(const QString &title, const QString &detail);
    void missingDriverDetected(const QString &profileId, quesail::DatabaseKind driver,
                               bool managedDownload, const QString &message);

  private:
    quesail::QueryService &service_;
    QVector<quesail::ConnectionProfile> &profiles_;
    const quesail::ProfileStore &profileStore_;
    QVector<quesail::ConnectionGroup> groups_;
    CredentialPrompt prompt_;
    CredentialPrompt silentCredentialLoader_;
    std::function<bool(const QString &)> isManuallyDisconnected_;
    quesail::ui::ObjectTree *tree_;
    QFrame *searchBar_ = nullptr;
    quesail::ui::TextInput *search_;
    quesail::ui::Button *searchOptionsBtn_ = nullptr;
    QAction *optCurrentScope_ = nullptr;
    QAction *optCaseSensitive_ = nullptr;
    QAction *optModeExact_ = nullptr;
    QAction *optModeFuzzy_ = nullptr;
    QAction *optModeRegex_ = nullptr;
    QAction *optModeWildcard_ = nullptr;
    QAction *optTypeConnection_ = nullptr;
    QAction *optTypeDatabaseSchema_ = nullptr;
    QAction *optTypeTable_ = nullptr;
    QAction *optTypeView_ = nullptr;
    QAction *optTypeRoutine_ = nullptr;
    QAction *optTypeTrigger_ = nullptr;
    QAction *optTypeQuery_ = nullptr;
    QAction *optClearAll_ = nullptr;
    SearchScope currentSearchScope() const;
    SearchOptions currentSearchOptions() const;
    void updateSearchOptionsUi();
    bool eventFilter(QObject *watched, QEvent *event) override;
    const QString metadataPath_;
    QWidget *cachedResults_;
    QLabel *cachedResultsTitle_;
    quesail::ui::ObjectTree *cachedTree_;
    QTimer cachedSearchDelay_;
    quint64 cachedSearchRevision_ = 0;
    bool cachedSearchRunning_ = false;
    ObjectNavigationSettings objectNavigation_;
    QJsonObject &tableSettings_;
    SaveTableSettings saveTableSettings_;
    QSet<QString> openedDatabases_, openedSsh_;
    QString catalogRequest_, refreshRequest_, pendingOpenQueryKey_;
    QList<QPersistentModelIndex> pendingLoads_, refreshItems_, countParents_;
    struct CountPrefetch {
        QPersistentModelIndex parent;
        QVector<QPersistentModelIndex> folders;
        QString request;
        quesail::Cancellation stop;
    };
    std::optional<CountPrefetch> countPrefetch_;
    struct FolderNavigation {
        QPersistentModelIndex parent;
        QString kind;
    };
    std::optional<FolderNavigation> pendingFolder_;
    struct CachedLocation {
        QString profileId;
        QVector<quesail::CatalogNode> path;
        QPersistentModelIndex waiting;
        QSet<QPersistentModelIndex> checked;
    };
    std::optional<CachedLocation> cachedLocation_;
    struct NavigationRestorePath {
        QString profileId;
        QVector<quesail::CatalogNode> steps;
    };
    struct NavigationRestoreState {
        QList<NavigationRestorePath> queue;
        QPersistentModelIndex waiting;
        QSet<QPersistentModelIndex> attempted;
        QSet<QString> failedProfiles;
        QString selectedGroupId;
        std::optional<NavigationRestorePath> selectedCatalog;
        int scrollY = 0;
        bool scheduled = false;
    };
    std::optional<NavigationRestoreState> navigationRestore_;
    struct StartupAutoConnectState {
        QStringList queue;
        QString waitingProfileId;
        QStringList failedNames;
        bool scheduled = false;
    };
    std::optional<StartupAutoConnectState> startupAutoConnect_;
    int lastStartupAutoConnectFailureCount_ = 0;
    bool refreshScheduled_ = false;
    bool menuOpen_ = false;
    bool dialogOpen_ = false;
    int catalogObjectLimit_ = 1000;
    QHash<QString, int> folderCatalogLimits_;
    QList<std::pair<QString, quesail::CatalogResult>> deferredResults_;

    quesail::QuerySnippetLibrary snippets_;
    bool snippetRefreshPending_ = false;
    void refreshSnippetNodes();
    void renderSnippetChildren(QTreeWidgetItem *, const QString &groupId = {});
    enum class TableGroupAction { Create, Assign, Remove, Rename, Delete };
    void renameConnection(const QString &id);
    void renameConnectionGroup(const QString &id);
    void deleteConnectionGroup(const QString &id);
    void moveConnection(const QString &id, const QString &groupId);
    void reorderNavigation(QTreeWidgetItem *source, QTreeWidgetItem *parent,
                           const QTreeWidgetItem *anchor, bool after);
    void reparentConnection(QTreeWidgetItem *source, QTreeWidgetItem *oldParent,
                            QTreeWidgetItem *parent);
    bool saveConnectionLayout(QVector<quesail::ConnectionProfile> profiles,
                              QVector<quesail::ConnectionGroup> groups);
    bool persistConnectionLayout(QVector<quesail::ConnectionProfile> profiles,
                                 QVector<quesail::ConnectionGroup> groups);
    QString askName(const QString &title, const QString &label,
                    const QString &current = {});
    void manageTableGroup(const QString &id, const quesail::CatalogNode &,
                          TableGroupAction, QString name = {});
    void regroupTables(const QString &id, const quesail::CatalogNode &);
    void activate(QTreeWidgetItem *);
    void updateTreePresentation(QTreeWidgetItem *subtreeRoot = nullptr);
    void locateCachedItem(QTreeWidgetItem *);
    void advanceCachedLocation();
    void scheduleNavigationRestore(int delayMs = 0);
    void advanceNavigationRestore();
    bool expandCatalogForRestore(QTreeWidgetItem *item);
    void onNavigationRestoreCatalogLoaded(QTreeWidgetItem *item);
    void handleNavigationRestoreFailure(QTreeWidgetItem *item);
    void onNavigationItemCollapsedDuringRestore(QTreeWidgetItem *item);
    void onNavigationConnectionClearedDuringRestore(const QString &profileId);
    void scheduleStartupAutoConnect(int delayMs = 250);
    void advanceStartupAutoConnect();
    bool isStartupAutoConnectWaiting(const QTreeWidgetItem *item) const;
    void onStartupAutoConnectLoaded(QTreeWidgetItem *item);
    void handleStartupAutoConnectFailure(QTreeWidgetItem *item, const QString &errorDetail);
    void recordStartupAutoConnectFailure(QTreeWidgetItem *item, const QString &profileName, const QString &reason);
    void cancelStartupAutoConnectForProfile(const QString &profileId);
    void scheduleCachedSearch();
    void searchCachedObjects();
    void refreshNextItem();
    void queueCatalogRefresh(const QString &profileId, bool includeSqliteRoot);
    bool prefetchCountsEnabled() const;
    void queueCountPrefetch(QTreeWidgetItem *);
    void prefetchNextCounts();
    void applyPrefetchedCounts(const QString &, const QVector<quesail::CatalogChildCount> &);
    void invalidatePrefetchedCounts(const QString &profileId = {});
    void applyCatalogResult(const QString &request, const quesail::CatalogResult &);
    bool openNavigationFolder(QTreeWidgetItem *parent, const QString &kind);
    QTreeWidgetItem *firstConnectionInSubtree(QTreeWidgetItem *item) const;
    QTreeWidgetItem *firstPreferredNamespaceChild(QTreeWidgetItem *parent) const;
    void advanceFolderNavigation(QTreeWidgetItem *item, const QString &kind);
    QTreeWidgetItem *addCatalogItem(QTreeWidgetItem *, const QString &,
                                    const quesail::CatalogNode &, int insertRow = -1);
    void reconcileCatalogChildren(QTreeWidgetItem *,
                                  const QVector<quesail::CatalogNode> &,
                                  bool truncated);
    void renderTableFolder(QTreeWidgetItem *,
                           const QVector<quesail::CatalogNode> &,
                           bool truncated = false);
    QString databaseKey(QTreeWidgetItem *) const;
    int effectiveCatalogLimit(const QString &profileId,
                              const quesail::CatalogNode &node) const;
    friend void attachNavigationCatalogFilter(const NavigationPane &, const QString &, quesail::CatalogNode &);
    friend void appendNavigationObjectFilterMenu(NavigationPane &, QMenu &, QTreeWidgetItem *);
    friend void applyNavigationFilterAnnotations(const NavigationPane &, QTreeWidgetItem *, QString &, QString &);
    friend void appendNavigationFilteredEmptyNote(const NavigationPane &, QTreeWidgetItem *, const quesail::CatalogResult &);
    friend struct NavigationFilterAccess;
    friend struct NavigationCatalogCacheAccess;
    friend struct NavigationProjectAccess;
};
