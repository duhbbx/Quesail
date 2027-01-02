#pragma once
#include "application_settings.hpp"
#include "workspace_tabs.hpp"
#include "quesail/profile_store.hpp"
#include "quesail/keymap_presets.hpp"
#include "quesail/query_service.hpp"
#include "quesail/statement_templates.hpp"
#include "quesail/i18n.hpp"
#include <QHash>
#include <QJsonObject>
#include <QMainWindow>
#include <QIcon>
#include <QPointer>
#include <QVector>
#include <functional>
#include <memory>
#include <optional>
#include <utility>

namespace quesail::ui { class TaskCenter; class MainWindowUpdatesController; class AppLockController; class CommandRegistry; }
namespace quesail {
enum class Db2MqtAction;
enum class CqlTableAction;
enum class PartitionOpKind;
enum class DriverPackage;
struct PiiMaskingConfig;
struct TableCopySeed;
}
class ApplicationHelp;
class AiAssistant;
class QSplitter;
class AgentMcpRuntime;
class ConnectionController;
class EditorSqlTools;
class MetadataController;
class QuerySessionController;
class NavigationPane;
class ScriptRepoDock;
class NamespaceDropDialog;
class QuerySnippetController;
class QTreeWidgetItem;
class QComboBox;
class QToolButton;
class QLabel;
class QAction;
class QDialog;
class QMenu;
class QCloseEvent;
class QPaintEvent;
class QueryPane;
enum class SshViewMode : int;
class SshPane;
enum class QueryContextPart;
class TablePane;
class TableDdlPane;
class BatchCompilePane;
class MultiQueryPane;
class DataPane;
class WorkspacePane;
class RedisBrowserPane;
class RedisConsolePane;
class SearchWorkbenchPane;
class MongoWorkbenchPane;
class MqWorkbenchPane;
class GraphWorkbenchPane;
class OlapTsWorkbenchPane;
class KvBrowserPane;
class DataGeneratorPane;
class SourcePane;
struct WorkspaceSqlDocument;
class PackageSplitPane;
class SqlEditor;
class ObjectsPane;
class StartupTiming;
class ErPane;
class FileAnalyticsPane;
class QDragEnterEvent;
class QDropEvent;
class QThread;
class QElapsedTimer;
class QTimer;
namespace quesail::ui {
struct DatabaseErrorJumpTarget;
class QuickEntryBar;
}
class MySqlAccountsPane;
class ServerAccountsPane;
class EventEditorPane;
class ScheduledJobsPane;
class TablespacePane;
class ObjectDesignPane;
class SequencePane;
class SqlServerIndexedViewPane;
class CqlIndexPane;
class CqlViewPane;
class MemoryMonitorDialog;
struct WorkspaceMemorySnapshot;
class QEvent;
namespace quesail::desktop { class SqlWorkspaceCoordinator; }
class MainWindow;
namespace quesail { struct CachedObjectName; enum class NodeAction; }
namespace quesail::ui {
void openFullTextDataSearchDialog(MainWindow *, const QString &, const QString &, const QString &);
void openWireProxyPane(MainWindow *);
void openLocalKvBrowserPane(MainWindow *);
void openReferentialSubsetPane(MainWindow *);
void openStorageWastePane(MainWindow *);
void openDatabaseStoragePane(MainWindow *, const QString &, const QString &, const QString &);
void openCnPgToolsPane(MainWindow *, const quesail::ConnectionProfile &, int);
void openDbaToolsHostPane(MainWindow *, const quesail::ConnectionProfile &, const QString &, const QString &, const std::function<QDialog *(QWidget *)> &, const QString &);
void openDbaLiveMonitorPane(MainWindow *, const quesail::ConnectionProfile &);
void openDbaHealthReportPane(MainWindow *, const quesail::ConnectionProfile &);
void openAndLocateObjectInNavigation(MainWindow *, const QString &, const quesail::CachedObjectName &);
void navigateFromSqlEditor(MainWindow *, const QString &, const QString &, const QString &, const QString &, const QString &, bool, const QString &);
void installDatabaseStorageMonitor(MainWindow *);
void openPiiCompliancePane(MainWindow *);
struct MainWindowAppLockBridge;
}
class MainWindow final : public QMainWindow {
    Q_OBJECT
    friend void quesail::ui::openFullTextDataSearchDialog(MainWindow *, const QString &, const QString &, const QString &);
    friend void quesail::ui::openWireProxyPane(MainWindow *);
    friend void quesail::ui::openLocalKvBrowserPane(MainWindow *);
    friend void quesail::ui::openReferentialSubsetPane(MainWindow *);
    friend void quesail::ui::openStorageWastePane(MainWindow *);
    friend void quesail::ui::openDatabaseStoragePane(MainWindow *, const QString &, const QString &, const QString &);
    friend void quesail::ui::openCnPgToolsPane(MainWindow *, const quesail::ConnectionProfile &, int);
    friend void quesail::ui::openDbaToolsHostPane(MainWindow *, const quesail::ConnectionProfile &, const QString &, const QString &, const std::function<QDialog *(QWidget *)> &, const QString &);
    friend void quesail::ui::openDbaLiveMonitorPane(MainWindow *, const quesail::ConnectionProfile &);
    friend void quesail::ui::openDbaHealthReportPane(MainWindow *, const quesail::ConnectionProfile &);
    friend void quesail::ui::openAndLocateObjectInNavigation(MainWindow *, const QString &, const quesail::CachedObjectName &);
    friend void quesail::ui::navigateFromSqlEditor(MainWindow *, const QString &, const QString &, const QString &, const QString &, const QString &, bool, const QString &);
    friend void quesail::ui::installDatabaseStorageMonitor(MainWindow *);
    friend void quesail::ui::openPiiCompliancePane(MainWindow *);
    friend struct quesail::ui::MainWindowAppLockBridge;
    friend class UiTest;
    friend class ClusterSupportTest;
    friend class DesktopTrack1SecurityTest;
    friend class ThemeSystemTest;
    friend class FileOpenTest;
    friend class QuerySurfaceSpecTest;
    friend class NoSqlWorkbenchEnhancementsTest;
  public:
    explicit MainWindow(const QString &dataDirectory, QWidget *parent = nullptr,
                        StartupTiming *startup = nullptr, bool autoConnectOnStartup = true,
                        bool primaryInstance = true,
                        std::optional<ApplicationSettings> preloadedSettings = std::nullopt,
                        const QString &preloadedSettingsWarning = {});
    ~MainWindow() override;
    void runCurrent();
    void prepareDocumentationScreenshot();
    bool openAgentTarget(const QJsonObject &request);
    bool openExternalFiles(const QStringList &paths);
    QJsonObject runAgentConnectionAction(const QString &name, const QJsonObject &arguments);
    void analyzeCurrent();
    void scheduleUpdateCheck();
    bool restoredSession() const { return restoredSession_; }
    quesail::ui::CommandRegistry *commandRegistry() const { return commandRegistry_; }
  signals:
    void queryFinished();

  private:
    ApplicationSettings preferences_;
    quesail::ProfileStore store_;
    QVector<quesail::ConnectionProfile> profiles_;
    quesail::QueryService service_;
    quesail::BackgroundTasks* tasks_;
    quesail::ui::TaskCenter* taskCenter_;
    quesail::ui::CommandRegistry *commandRegistry_ = nullptr;
    std::unique_ptr<MetadataController> metadata_;
    AiAssistant *aiAssistant_ = nullptr;
    quesail::ui::AppLockController *appLock_ = nullptr;
    QSplitter *aiWorkspaceSplitter_ = nullptr;
    QList<int> aiWorkspaceSizes_;
    AgentMcpRuntime *mcpRuntime_ = nullptr;
    QHash<QString, quesail::AiProfileSecrets> aiSessionSecrets_;
    std::unique_ptr<quesail::PiiMaskingConfig> piiMaskingConfig_;
    quesail::KeymapProfile keymapProfile_ = quesail::builtinKeymapProfile(quesail::KeymapPreset::Default);
    QHash<QString, QJsonObject> lastDataPaneViews_;
    std::unique_ptr<ApplicationSettingsEditor> settingsEditor_;
    void openAiAssistant();
    void toggleAiAssistant();
    void setupRightScriptRepoAndUtilityBar(QSplitter *workspaceSplit);
    ScriptRepoDock *ensureScriptRepoDock();
    void setScriptRepoDockVisible(bool visible);
    void toggleScriptRepoDock();
    void syncTopUtilityBarState();
    QStringList activeScriptSearchRoots() const;
    void bindQueryPaneScriptIncludes(QueryPane *pane);
    std::unique_ptr<EditorSqlTools> editorSqlTools_;
    std::unique_ptr<quesail::ui::MainWindowUpdatesController> updatesController_;
    quesail::desktop::SqlWorkspaceCoordinator *workspaceCoordinator_ = nullptr;
    ConnectionController *connectionController_;
    QuerySessionController *querySessions_;
    NavigationPane *navigation_;
    ScriptRepoDock *scriptRepoDock_ = nullptr;
    QuerySnippetController *snippets_;
    quesail::ui::WorkspaceTabs *tabs_;
    QComboBox *connection_;
    QLabel *status_, *connectionCount_;
    QPointer<SourcePane> sourcePane_;
    QPointer<MemoryMonitorDialog> memoryMonitor_;
    QString closingConnectionStatusId_;
    void handleQueryCatalog(const QString &, const quesail::CatalogResult &);
    void handleNavigationCatalog(const QString &, const quesail::CatalogNode &,
                                 const quesail::CatalogResult &);
    struct NamespaceDeletion {
        quesail::ConnectionProfile profile;
        quesail::NamespaceKind kind;
        QString name, request;
        bool started = false;
        bool cascade = false, allowDropBoundUser = false;
        QString expectedIdentity;
        QPointer<NamespaceDropDialog> dialog;
    };
    std::optional<NamespaceDeletion> namespaceDeletion_;
    void dropNamespaceDialog(QTreeWidgetItem *, bool cascade = false);
    void startPendingNamespaceDrop();
    std::optional<quesail::ConnectionProfile>
    databaseToolProfile(const QString &, const quesail::CatalogNode &);
    void editDatabaseProperties(const QString &, const quesail::CatalogNode &);
    void chooseMySqlDebugCopy(SourcePane *);
    void openDatabaseConsole(const QString &, const quesail::CatalogNode &);
    void openMilvusRecordEditor(const QString&,const quesail::CatalogNode&,bool remove,
                                const std::function<void()>& refreshed);
    void openVectorRecordEditor(const QString&,const quesail::CatalogNode&,const QString& operation,
                                const std::function<void()>& refreshed);
    void openDocumentEditor(const QString&,const quesail::CatalogNode&,const QString&);
    void openEtcdKeyEditor(const QString&, const quesail::CatalogNode&, const QString&,
                          const std::function<void()>& refreshed);
    void openNacosEditor(const QString&, const quesail::CatalogNode&, const QString&,
                         const std::function<void()>& refreshed = {});
    void openConsulAclEditor(const QString&, const quesail::CatalogNode&, const QString&);
    void openZooKeeperEditor(const QString&, const quesail::CatalogNode&, const QString&,
                             const std::function<void()>& refreshed);
    void openDynamoActions(const QString &, const quesail::CatalogNode &, const QString &operation);
    void applyDatabaseConsoleSettings();
    bool databaseConsoleHasTransaction(QWidget *) const;
    void openDriverManager(quesail::DatabaseKind selected = quesail::DatabaseKind::Unknown,
                           std::function<void(QString)> resume = {}, int savedSection = -1,
                           bool autoDownload = false);
    bool returnFromDriverManager(WorkspacePane*);
    int disconnectProfilesUsingDriverPackage(quesail::DriverPackage package);
    void openDatabaseSearch(const QString &, const quesail::CatalogNode &);
    void openDatabaseSearch(const QString &, const quesail::CatalogNode &, const QJsonObject& restoredState);
    void runDatabaseSqlFile(const QString &, const quesail::CatalogNode &);
    void runDatabaseSqlFileWithSnapshot(const QString &, const quesail::CatalogNode &, const void *snapshot);
    void dumpDatabaseSql(const QString &, const quesail::CatalogNode &,
                         bool withData);
    void openDumpConfigDialog(const QString &profileId = {},
                              const QVector<quesail::CatalogNode> &preselected = {},
                              bool defaultWithData = true);
    void openDatabaseCopyDialog(const QString &profileId, const quesail::CatalogNode &node);
    void openRenameNamespaceDialog(const QString &profileId, const quesail::CatalogNode &node);
    void registerTaskOriginRestorers();
    void presentTaskCenterPane(WorkspacePane *pane);
    bool restoreDumpTaskDialog(const quesail::TaskInfo &task);
    bool restoreDatabaseCloneDialog(const quesail::TaskInfo &task);
    bool restoreNamespaceRenameDialog(const quesail::TaskInfo &task);
    void installNamespaceRenameShortcut();
    bool restoreSqlFileTaskDialog(const quesail::TaskInfo &task);
    bool restoreTableTaskDialog(const quesail::TaskInfo &task);
    bool restoreImportWizardDialog(const quesail::TaskInfo &task);
    bool restoreDataGeneratorPane(const quesail::TaskInfo &task);
    bool restoreDataTransferPane(const quesail::TaskInfo &task);
    bool restoreSchemaComparePane(const quesail::TaskInfo &task);
    bool restoreDataComparePane(const quesail::TaskInfo &task);
    void showDatabaseDictionary(const QString &, const quesail::CatalogNode &);
    struct QueryCatalogRequest {
        QPointer<QueryPane> pane;
        QString profileId, database;
        bool schema = false;
    };
    QHash<QString, QueryCatalogRequest> queryCatalogRequests_;
    QHash<QString, QStringList> queryDatabases_, querySchemas_;
    bool showNamespaceChoice(quesail::DatabaseKind, const quesail::CatalogNode &) const;
    void configureQueryContext(QueryPane *, bool preserveInput = false);
    void requestQueryCatalog(QueryPane *, bool schema);
    bool changeQueryContext(QueryPane *, QueryContextPart part);
    void cacheQueryCatalog(const QString &, const quesail::CatalogNode &,
                           const quesail::CatalogResult &, const QueryPane *requestingPane = nullptr);
    quesail::ui::QuickEntryBar *quickEntries_;
    QToolButton *removeConnectionButton_;
    QAction *newConnectionAction_ = nullptr, *newLocalDbAction_ = nullptr, *renameAction_ = nullptr,
            *removeAction_ = nullptr, *editConnectionAction_ = nullptr;
    QAction *connectAction_ = nullptr, *disconnectAction_ = nullptr, *disconnectAllAction_ = nullptr,
            *refreshAction_ = nullptr;
    QAction *newTableAction_ = nullptr, *alterTableAction_ = nullptr,
            *runAction_ = nullptr, *formatAction_ = nullptr,
            *exportAction_ = nullptr;
    QMenu *themeMenu_ = nullptr;
    QMenu *languageMenu_ = nullptr;
    QAction *followSystemThemeAction_ = nullptr;
    QVector<QAction *> themeChoiceActions_;
    QHash<quesail::UiLanguage, QAction *> languageChoiceActions_;
    QString dataDirectory_;
    StartupTiming *startupTiming_ = nullptr;
    ApplicationHelp *applicationHelp_ = nullptr;
    QJsonObject tableSettings_;
    bool tableSettingsWritable_ = true;
    bool saveTableSettings(const QJsonObject &);
    void saveTableView(QTreeWidgetItem *);
    void openTableView(QTreeWidgetItem *, const QJsonObject &);
    bool restoredSession_ = false;
    bool autoConnectOnStartup_ = true;
    bool primaryInstance_ = true;
    QByteArray lastConnectionsDigest_;
    void restoreSession();
    bool restoreSessionEntry(QJsonObject entry);
    WorkspacePane *materializeLazyTab(int index);
    void setupMenus();
    void launchNewInstance();
    void openMemoryMonitor();
    WorkspaceMemorySnapshot collectWorkspaceMemorySnapshot() const;
    int runningInstanceCount() const;
    void reloadSharedConnectionsIfChanged();
    quesail::CatalogNode quickEntryContext(QString &profileId) const;
    void openQueryLibraryFile(const QString& id, const QString& database, const QString& schema, const QString& file);
    void openQueryLibrary(const QString &id = {}, const QString &database = {},
                          const QString &schema = {}, const QString &group = {});
    void saveQueryInLibrary(QueryPane *);
    void browseServerObjects(bool events);
    void openMysqlEventList(const QString &id, const quesail::CatalogNode &context, bool readNow);
    ServerAccountsPane *openServerAccounts(const QString &id, const QString &database = {}, bool readNow = true);
    MySqlAccountsPane *openMySqlAccounts(const QString &id, bool readNow = true);
    ScheduledJobsPane *openScheduledJobs(const QString &, const quesail::CatalogNode &, bool readNow);
    TablespacePane *openTablespacePane(const QString &id, const quesail::CatalogNode &node,
                                       std::optional<quesail::TablespaceAction> initialAction = std::nullopt);
    void openScheduledJobEditor(const QString &, const quesail::CatalogNode &, const quesail::ScheduledJob &,
                                ScheduledJobsPane *, const QJsonObject &state = {});
    void openMysqlEventEditor(const QString &, const quesail::CatalogNode &, const quesail::MysqlEventDefinition &,
                              QueryPane *, const QString &listSql, const QJsonObject &state = {});
    bool restoreEventWorkspace(const QJsonObject &);
    void attachEventEditor(EventEditorPane *, const QString &, WorkspacePane *, std::function<void()>);

    void showQuickBi();
    void showQuickBackup();
    void showQuickAutomation();
    void loadQuickAutomation();
    void runScheduledBackup(bool now = false);
    void startSqliteBackup(const QString &source, const QString &destination,
                           bool scheduled = false);
    void startBackupOperation(std::function<QString(const quesail::TaskContext&)> operation,
                              const QString& title, const QString& destination, bool scheduled,
                              const QString& resource, bool fileOutput = true);
    QString quickBackup_;
    QTimer *quickBackupTimer_ = nullptr;
    QJsonObject quickBackupSchedule_;
    bool saveQuickBackupSchedule(const QJsonObject &);
    void editFocused(int operation);
    void updateNodeActions();
    void updateWorkspaceActions();
    SqlEditor *snippetActionEditor() const;
    void updateServerInfo(const QString &, const QString &,
                          quesail::DatabaseVersion);
    void closeDatabase(QTreeWidgetItem *);
    void populateNavigationMenu(QMenu *, QTreeWidgetItem *);
    void appendKylinActions(QMenu&,const QString&,const quesail::CatalogNode&,bool,
                            const std::function<void()>& refreshSearch);
    void startKylinInternalBulk(const QString&,const quesail::CatalogNode&,bool drop);
    void populateCatalogMenu(QMenu *, QTreeWidgetItem *, const std::function<void()> &refreshSearch);
    ObjectsPane *createObjectsPane(const quesail::ConnectionProfile &,
                                   const quesail::CatalogNode &);
    void openObjects(QTreeWidgetItem *, bool activate = true);
    void refreshObjectBrowser(ObjectsPane*, bool load);
    void changeObjectBrowserContext(ObjectsPane*, const QString &id, const quesail::CatalogNode &scope);
    void refreshObjectsPanes();
    void generateStatement(QTreeWidgetItem *, quesail::StatementTemplate);
    void openSqlFile();
    void openLocalDatabaseOrDataFile();
    void openQuickJump();
    void saveCurrentDocument(bool saveAs = false);
    ErPane *createErPane();
    void newErProject();
    void openErProject();
    void importErProject(QTreeWidgetItem *context = nullptr);
    void importErProject(const QString &profileId, const quesail::CatalogNode &);
    bool saveWorkspace();
    void openObject(QTreeWidgetItem *, bool definition);
    void
    newQuery(const QString &sql = {}, const QString &profileId = {},
             const QString &database = {},
             quesail::WorkspaceTabKind kind = quesail::WorkspaceTabKind::Query,
             const QString &schema = {}, bool forceSqlEditor = false,
             bool useSelectedConnection = true);
    void openTableDesigner(QTreeWidgetItem *, bool existing);
    void openTableDesigner(const QString &id, quesail::CatalogNode, bool existing);
    TablePane *createTablePane(const quesail::ConnectionProfile &,
                               const quesail::CatalogNode &, bool existing);
    TableDdlPane *findTableDdlPane(const QString &profileId,
                                   const quesail::CatalogNode &node) const;
    TableDdlPane *createTableDdlPane(const quesail::ConnectionProfile &,
                                     const quesail::CatalogNode &);
    void openTableDdl(const QString &profileId, const quesail::CatalogNode &node);
    void loadTableDdl(TableDdlPane *pane);
    void openExtendedObjectEditor(const QString &profileId, const quesail::CatalogNode &node,
                                  const QString &initialSql = {});
    void editTableChild(QTreeWidgetItem *, int operation = 0);
    bool hasTableDataDraft(const QString &, const quesail::CatalogNode &) const;
    void handleTableStructureSaved(const QString &, const quesail::CatalogNode &);
    void handleTableDesignRenamed(const QString &, const quesail::CatalogNode &, const QString &);
    DataPane *createDataPane(const quesail::ConnectionProfile &,
                             const quesail::CatalogNode &);
    static QString dataPaneViewKey(const QString &profileId, const quesail::CatalogNode &node);
    SourcePane *createSourcePane(const quesail::ConnectionProfile &,
                                 const quesail::CatalogNode &, bool existing, bool asTab = true);
    void addSourceTab(SourcePane *);
    void focusSourceEditor(SourcePane *);
    SourcePane *findSourceEditor(const QString &, const quesail::CatalogNode &, bool includeDraft = false) const;
    PackageSplitPane *addPackageSplitTab(SourcePane *, SourcePane *, bool restored = false);
    void openPackageSplit(const QString &, const quesail::CatalogNode &, std::function<void(PackageSplitPane *)> = {});
    void openNewPackageSplit(const QString &, const quesail::CatalogNode &);
    void restoreSourceTab(const quesail::ConnectionProfile &, const QJsonObject &);
    void withPackageBody(const QString &, const quesail::CatalogNode &,
                         std::function<void(quesail::CatalogNode, bool)>);
    SequencePane *openSequencePane(const QString &, quesail::CatalogNode, bool existing,
                                   const QJsonObject &restore = {});
    bool restoreObjectDesignWorkspace(const QJsonObject &);
    void openSource(QTreeWidgetItem *, bool existing);
    void openSource(const QString &profileId, quesail::CatalogNode, bool existing);
    void openPackageBody(const QString&, const quesail::CatalogNode&);
    void recoverPackageBodyDrafts(SourcePane*,const QVector<quesail::SourceDefinition>&);
    void loadSource(SourcePane *);
    void saveSource(SourcePane *);
    void populateBatchObjectMenu(QMenu *, const QString &, const QVector<quesail::CatalogNode> &);
    void appendFolderBatchSqlMenu(QMenu &, const QString &, const quesail::CatalogNode &);
    void appendCatalogDdlActions(QMenu &, const QString &, const quesail::CatalogNode &, quesail::DatabaseKind);
    QTimer *startMaterializedViewRefreshProgress(const QString &name, const std::shared_ptr<QElapsedTimer> &timer);
    void submitBatchObjectSql(const QString &, const QVector<quesail::CatalogNode> &,
                              quesail::ObjectBatchSqlKind, bool saveFile);
    void submitBatchObjectDdl(const QString &, const QVector<quesail::CatalogNode> &,
                              quesail::CatalogDdl, bool saveFile);
    void submitFolderBatchSql(const QString &, const quesail::CatalogNode &, const QString &,
                               quesail::ObjectBatchSqlKind, bool saveFile);
    void submitFolderBatchDdl(const QString &, const quesail::CatalogNode &, const QString &,
                              quesail::CatalogDdl, bool saveFile);
    void compileSelectedObjects(const QString &, const QVector<quesail::CatalogNode> &,
                                const std::function<void()> &onDone = {});
    void renameSelectedObjects(const QString &, const QVector<quesail::CatalogNode> &);
    void submitCatalogDdl(const QString &, const quesail::CatalogNode &, quesail::CatalogDdl);
    void deleteSelectedObjects(const QString &, const QVector<quesail::CatalogNode> &, bool cascade);
    void materializedViewSettingsDialog(const QString&, const quesail::CatalogNode&);
    void showObjectProperties(const QString &profileId, const quesail::CatalogNode &,
                              const QString &initialSection = {});
    void changeObject(const QString &profileId, const quesail::CatalogNode &, quesail::CatalogObjectChange);
    void openTriggerFunction(const QString&,const quesail::CatalogNode&);
    void dropSource(QTreeWidgetItem *);
    void callSource(SourcePane *, bool trace = false);
    void showError(const QString &, const QString &);
    void showErrorWithJumps(const QString &title, const QString &detail,
                            const QVector<quesail::ui::DatabaseErrorJumpTarget> &targets);
    bool promptPassword(quesail::ConnectionProfile &);
    void syncConnections();
    void closeConnection(QTreeWidgetItem *);
    void installNavigationConnectionCloseWiring();
    void attachCloseAllConnectionsMenuAction(QMenu *connectionsMenu);
    void updateCloseAllConnectionsMenuAction();
    int closeConnections(const QStringList &profileIds, const QString &scopeLabel, bool confirm = true);
    void closeGroupConnections(const QString &groupId);
    void closeAllConnections();
    void handleExpiredPasswordError(const QString &profileId,
                                    const QString &errorMessage,
                                    bool retryOpenConnection);
    void openSshWorkspace(const QString &id);
    void openInfraNode(const QString &id, const quesail::CatalogNode &node);
    void openSchemaCompare();
    void openDataCompare();
    BatchCompilePane *openBatchCompile(const QString &profileId = {}, const quesail::CatalogNode &context = {});
    DataGeneratorPane *openDataGenerator(const QString &profileId = {}, const quesail::CatalogNode &node = {}, bool inferContext = true);
    void openObjectDefinitionFromError(const QString &profileId,
                                       const quesail::CatalogNode &targetNode,
                                       const quesail::CatalogNode &contextTableNode);
    void openQueryHistory();
    void openImportWizard();
    void openImportWizardFor(const QString &profileId, const quesail::CatalogNode &node);
    void openDataTransfer();
    void openDbMonitor();
    void openDbMonitorForConnection(const QString &profileId);
    void openServerDashboard(const QString &profileId);
    void openFileAnalytics();
    void openLineagePlan();
    void openFederatedQuery();
    MultiQueryPane *openMultiQuery();
    void openVisualQueryBuilder();
    void openBiDashboard();
    void openAutomationPane();
    void openPiiMaskingDialog();
    void openTeamSyncDialog();
    void openGitWorkspace();
    void openKeymapDialog();
    void openCloudSecretDialog();
    void handleOlapCatalogAction(QTreeWidgetItem *, quesail::NodeAction);
    void openOlapTableDesignPane(const quesail::ConnectionProfile &profile,
                                 const quesail::CatalogNode &node,
                                 bool existing = false);
    void openPluginManager();
    void openMqSshTools();
    void openHealthRecoveryPane();
    void openModernDbWorkbench();
    void openSshNetworkProfiles();
    void openCustomJdbcRegistry();
    void openInAppUpdater();
    void openUpdateCenter(int initialTab = 0);
    int dirtyWorkspaceTabCount() const;
    RedisBrowserPane *openRedisBrowser(const QString &id, const QString &database = {}, bool scan = true);
    void openRedisKey(const QString&, const quesail::CatalogNode&);
    RedisConsolePane *openRedisConsole(const QString &id, const QString &database, const QString &draft = {});
    SearchWorkbenchPane *openSearchWorkbench(const QString &id, const QString &section = {}, const QString &selectedIndex = {});
    MongoWorkbenchPane *openMongoWorkbench(const QString &id,
                                           const QString &section = {},
                                           const QString &database = {},
                                           const QString &collection = {});
    MqWorkbenchPane *openMqWorkbench(const QString &id,
                                     const QString &section = {},
                                     const QString &target = {});
    GraphWorkbenchPane *openGraphWorkbench(const QString &id,
                                           const QString &database = {},
                                           const QString &initialQuery = {});
    OlapTsWorkbenchPane *openOlapTsWorkbench(const QString &id,
                                             const QString &section = {},
                                             const QString &database = {},
                                             const QString &table = {});
    KvBrowserPane *openKvBrowser(const QString &id, const QString &initialPrefix = {});
    bool tryOpenDedicatedWorkbenchOnNewQuery(const QString &id, const QString &database);
    SshPane *createSshPane(const QString &id, bool split, bool connectNow = true,
                             SshViewMode viewMode = static_cast<SshViewMode>(0));
    QList<SshPane*> sshPanes() const;
    QString chooseSshConnection(const QString &current = {});
    void refreshConnectionStates();
    bool hasConnectionDrafts(const QString &) const;
    void addConnection();
    void addLocalDatabase();
    void editConnection();
    void handleConnectionSaved(const QString &id, bool edited, bool endpointChanged);
    void namespaceDialog(QTreeWidgetItem *, quesail::NamespaceKind);
    void openQueryForCreatedNamespace(const quesail::ConnectionProfile &target,
                                      const quesail::CatalogNode &sourceNode,
                                      quesail::NamespaceKind kind,
                                      const QString &createdName,
                                      const QString &createdProfileId = {});
    void openQueryForOpenedNamespace(const QString &profileId,
                                     const quesail::CatalogNode &node);
    void cqlTableDialog(const QString&, const quesail::CatalogNode&, quesail::CqlTableAction);
    CqlViewPane *openCqlViewPane(const QString &, const quesail::CatalogNode &, bool edit,
                                 const QJsonObject &restore = {});
    CqlIndexPane *openCqlIndexPane(const QString &, const quesail::CatalogNode &,
                                   const QJsonObject &restore = {});
    void cqlIndexDialog(const QString &, const quesail::CatalogNode &, bool drop);
    void innoDbTablespaceTransportDialog(const QString &id, const quesail::CatalogNode &);
    void tablespaceDialog(const QString &id, const quesail::CatalogNode &, quesail::TablespaceAction);
    void db2TableMoveDialog(const QString &id, const quesail::CatalogNode &);
    void db2MqtDialog(const QString &id, const quesail::CatalogNode &, quesail::Db2MqtAction);
    void openPartitionOpsPane(const QString &profileId, const quesail::CatalogNode &node, quesail::PartitionOpKind initialOp, const QString &initialPartition = {});
    SqlServerIndexedViewPane *openSqlServerIndexedViewPane(const QString &id, const quesail::CatalogNode &,
                                                           bool existing, const QJsonObject &restore = {});
    bool bulkTableBusy_ = false;
    void bulkTableDialog(const QString &, const quesail::CatalogNode &, bool drop, bool preferTruncate = false);
    void tableTaskDialog(QTreeWidgetItem *, quesail::TableAction,
                         const QString &option = {}, bool withData = true, bool cascade = false);
    void tableTaskDialog(const QString &id, quesail::CatalogNode, quesail::TableAction,
                         const QString &option = {}, bool withData = true, bool cascade = false);
    void pasteTable(QTreeWidgetItem *);
    void installTableCopyWiring();
    void openTableCopyDialog(const quesail::TableCopySeed &seed);
    int addWorkspaceTab(WorkspacePane *, const QString &, const QIcon &icon = {});
    int addTranslatedWorkspaceTab(WorkspacePane *, const QString &, const QIcon &icon = {});
    QVector<QPointer<WorkspacePane>> pendingCloseTabs_;
    QString pendingCloseEdit_, pendingEditAfterClose_;
    bool workspaceCloseFlow_ = false;
    void requestCloseWorkspaceTab(WorkspacePane *);
    bool prepareWorkspaceClose(WorkspacePane *, bool transactionConfirmed);
    void closeWorkspacePanes(const QVector<QPointer<WorkspacePane>> &,
                             const QString &editAfter = {},
                             bool transactionConfirmed = false);
    void finishPendingWorkspaceClose();
    void resumeConnectionEdit();
    bool confirmConnectionTabClosure(const QString &);
    void disposeWorkspacePane(WorkspacePane *);
    void removeConnection();
    void eraseConnection(const QString &id);
    void formatCurrent();
    void formatWorkspaceEditor(SourcePane *);
    QVector<WorkspaceSqlDocument> collectWorkspaceSqlDocuments() const;
    void openWorkspaceUsagesDialog(const QString &objectName, const QString &columnName = {});
    void showSettings(int category = 0, const QString &mcpConnection = {}, const QString &mcpDatabase = {});
    void rebuildThemeMenu();
    quint64 themeGeneration_ = 0;
    void refreshPaneTheme(QWidget *pane);
    void syncActiveTabAppearance(QWidget *pane);
    void applyActiveTheme(const QString &themeSetting, bool persist = true);
    void applyActiveUiFont(const QString &family, int sizePx);
    void applyActiveLanguage(quesail::UiLanguage lang, bool persist = true);
    void retranslateUi();
    void refreshDynamicLanguageLabels();
    void updateWindowTitle();
    void applyEditorSettings();
    void applyGridPreferences(QueryPane *pane);
    void applyGridPreferences(DataPane *pane);
    FileAnalyticsPane *openFileAnalyticsPane();
    void appendLocalFileOpenActions(QMenu &fileMenu);
    void exportCurrent();
    QueryPane *currentPane() const;
    void refreshWorkspaceActivity();
    bool event(QEvent *) override;
    void dragEnterEvent(QDragEnterEvent *event) override;
    void dropEvent(QDropEvent *event) override;
    void changeEvent(QEvent *event) override;
    void closeEvent(QCloseEvent *) override;
    void paintEvent(QPaintEvent *) override;
};
