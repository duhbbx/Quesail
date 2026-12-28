#pragma once

#include "workspace_pane.hpp"
#include "quesail/types.hpp"

#include <QJsonArray>
#include <QJsonObject>
#include <QQueue>
#include <QStringList>
#include <QVector>
#include <functional>
#include <optional>

class QCompleter;
class QFrame;
class QLabel;
class QMenu;
class QStringListModel;
class QTabWidget;
class QTableWidget;
class SqlEditor;
namespace quesail {
class QueryService;
struct QueryOutcome;
}
namespace quesail::ui {
class Button;
class CheckBox;
class Select;
class TextInput;
}

/**
 * Dedicated multi-tab Elasticsearch / OpenSearch workbench pane covering cluster overview,
 * index lifecycle management, document search/CRUD/bulk, alias management, templates, and REST Dev Tools.
 */
class SearchWorkbenchPane final : public WorkspacePane {
    Q_OBJECT

public:
    using ResolveProfile = std::function<std::optional<quesail::ConnectionProfile>()>;

    SearchWorkbenchPane(const quesail::ConnectionProfile &profile,
                        quesail::QueryService &service,
                        ResolveProfile resolveProfile,
                        std::function<void(const QString &)> openQueryDraft,
                        std::function<void()> onCatalogMutated,
                        QWidget *parent = nullptr);

    QJsonObject sessionState() const override;
    void restoreView(const QJsonObject &state);
    void openSection(const QString &section, const QString &indexName = {});
    void openRestRequest(const QString &method, const QString &path, const QString &bodyText);
    void refreshIndices();
    void disconnect();

signals:
    void generateDataRequested(const QString &indexName);

private:
    enum class TaskKind {
        ClusterHealth,
        Nodes,
        Shards,
        Indices,
        IndexMappingInspector,
        IndexSettingsInspector,
        IndexStatsInspector,
        IndexMutation,
        IndexLifecycle,
        Reindex,
        DocumentMappingFields,
        SearchDocuments,
        DocumentWrite,
        DocumentBulk,
        Aliases,
        AliasMutation,
        Templates,
        TemplateMutation,
        RestRequest
    };

    struct QueuedTask {
        TaskKind kind = TaskKind::ClusterHealth;
        QJsonObject command;
        QString targetName;
        QString followUpSection;
        bool writes = false;
        bool refreshesCatalog = false;
    };

    struct IndexEntry {
        QString index, uuid, health, status, pri, rep, docsCount, docsDeleted, storeSize, priStoreSize;
        QJsonObject raw;
    };

    struct AliasEntry {
        QString alias, index, filter, routingIndex, routingSearch;
        bool isWriteIndex = false;
        QJsonObject raw;
    };

    struct TemplateEntry {
        QString name, patterns;
        int priority = 0;
        QJsonObject definition;
    };

    struct DocumentHit {
        QString id, index, type;
        double score = 0.0;
        QJsonObject hit;
        QJsonObject source;
    };

    struct RestHistoryEntry {
        QString method, path, body;
    };

    void setupUi();
    QWidget *buildOverviewTab();
    QWidget *buildIndicesTab();
    QWidget *buildDocumentsTab();
    QWidget *buildAliasesTab();
    QWidget *buildTemplatesTab();
    QWidget *buildRestConsoleTab();

    void enqueueTask(TaskKind kind, const QJsonObject &command, const QString &targetName = {},
                     bool writes = false, bool refreshesCatalog = false);
    void pumpQueue();
    void handleOutcome(const quesail::QueryOutcome &outcome);
    void refreshThemeStyles();
    void updateControls();
    void updateClusterBadge(const QString &status, int nodes = -1, int activeShards = -1, int unassigned = -1);

    void loadOverview();
    void loadIndices();
    void renderIndicesTable();
    void inspectSelectedIndex();
    void createIndex();
    void editSelectedIndexSettings();
    void editSelectedIndexMapping();
    void runIndexLifecycle(const QString &operation, const QJsonObject &extra = {});
    void clearSelectedIndex();
    void deleteSelectedIndex();
    void runReindex();
    void showIndicesContextMenu(const QPoint &pos);
    std::optional<IndexEntry> selectedIndexEntry() const;

    void selectDocumentsIndex(const QString &indexName);
    void loadDocumentFieldSchema(const QString &indexName);
    void runDocumentSearch(int pageOffset = 0);
    void renderDocumentsTable();
    void showSelectedDocumentDetails();
    void createDocument();
    void editSelectedDocument();
    void saveInlineDocument(bool partialUpdate);
    void deleteSelectedDocument();
    void importBulkDocuments();
    void exportVisibleHitsJson();
    void insertDocumentDslPreset(const QString &preset);
    void showDocumentsContextMenu(const QPoint &pos);

    void loadAliases();
    void renderAliasesTable();
    void addOrSwitchAlias(const QString &initialIndex = {}, const QString &initialAlias = {});
    void removeAliasEntry(const AliasEntry &entry);

    void loadTemplates();
    void renderTemplatesTable();
    void showSelectedTemplateDetails();
    void createOrEditTemplate(bool editExisting);
    void deleteSelectedTemplate();

    void executeRestRequest();
    void insertRestPreset(const QString &method, const QString &path, const QJsonObject &body = {});
    void syncSearchEditorCompletionContexts();

    quesail::QueryService &service_;
    ResolveProfile resolveProfile_;
    std::function<void(const QString &)> openQueryDraft_;
    std::function<void()> onCatalogMutated_;
    const QString sessionId_;
    bool readOnly_ = false;
    QString connectionName_;

    QQueue<QueuedTask> queue_;
    std::optional<QueuedTask> activeTask_;
    int tabLoadedMask_ = 0;

    // Header
    QLabel *titleLabel_ = nullptr;
    QLabel *clusterBadge_ = nullptr;
    QLabel *readOnlyBadge_ = nullptr;
    QLabel *statusLabel_ = nullptr;
    quesail::ui::Button *openQueryBtn_ = nullptr;
    quesail::ui::Button *refreshTabBtn_ = nullptr;
    QTabWidget *tabs_ = nullptr;

    // Overview tab
    QString clusterStatusValue_ = QStringLiteral("unknown");
    QLabel *cardClusterValue_ = nullptr;
    QLabel *cardNodesValue_ = nullptr;
    QLabel *cardShardsValue_ = nullptr;
    QLabel *cardUnassignedValue_ = nullptr;
    QTableWidget *nodesTable_ = nullptr;
    QTableWidget *shardsTable_ = nullptr;
    quesail::ui::TextInput *shardIndexFilter_ = nullptr;
    quesail::ui::Select *shardStateFilter_ = nullptr;
    QJsonArray cachedShards_;

    // Indices tab
    quesail::ui::TextInput *indicesFilterInput_ = nullptr;
    quesail::ui::CheckBox *showSystemIndicesCheck_ = nullptr;
    quesail::ui::Button *createIndexBtn_ = nullptr;
    quesail::ui::Button *reindexBtn_ = nullptr;
    quesail::ui::Button *browseDocsBtn_ = nullptr;
    quesail::ui::Button *generateIndexDataBtn_ = nullptr;
    quesail::ui::Button *openIndexBtn_ = nullptr;
    quesail::ui::Button *closeIndexBtn_ = nullptr;
    quesail::ui::Button *refreshIndexBtn_ = nullptr;
    quesail::ui::Button *flushIndexBtn_ = nullptr;
    quesail::ui::Button *forcemergeIndexBtn_ = nullptr;
    quesail::ui::Button *editSettingsBtn_ = nullptr;
    quesail::ui::Button *editMappingBtn_ = nullptr;
    quesail::ui::Button *clearIndexBtn_ = nullptr;
    quesail::ui::Button *deleteIndexBtn_ = nullptr;
    QTableWidget *indicesTable_ = nullptr;
    QTabWidget *indexInspectorTabs_ = nullptr;
    SqlEditor *indexMappingView_ = nullptr;
    SqlEditor *indexSettingsView_ = nullptr;
    SqlEditor *indexStatsView_ = nullptr;
    QVector<IndexEntry> indices_;
    QVector<int> visibleIndexRows_;

    // Documents tab
    quesail::ui::Select *docsIndexSelect_ = nullptr;
    quesail::ui::CheckBox *docsDslModeCheck_ = nullptr;
    quesail::ui::Select *docsPageSizeSelect_ = nullptr;
    quesail::ui::Button *docsPrevBtn_ = nullptr;
    quesail::ui::Button *docsNextBtn_ = nullptr;
    QLabel *docsPageLabel_ = nullptr;
    QWidget *docsQuickBar_ = nullptr;
    quesail::ui::Select *docsFieldSelect_ = nullptr;
    quesail::ui::Select *docsOpSelect_ = nullptr;
    quesail::ui::TextInput *docsValueInput_ = nullptr;
    quesail::ui::Select *docsSortFieldSelect_ = nullptr;
    quesail::ui::Select *docsSortDirSelect_ = nullptr;
    QWidget *docsDslBar_ = nullptr;
    SqlEditor *docsDslEditor_ = nullptr;
    quesail::ui::Button *docsPresetBtn_ = nullptr;
    QMenu *docsPresetMenu_ = nullptr;
    quesail::ui::Button *docsNewBtn_ = nullptr;
    quesail::ui::Button *docsEditBtn_ = nullptr;
    quesail::ui::Button *docsDeleteBtn_ = nullptr;
    quesail::ui::Button *docsBulkBtn_ = nullptr;
    quesail::ui::Button *docsGenerateDataBtn_ = nullptr;
    QTableWidget *docsTable_ = nullptr;
    QLabel *docMetaLabel_ = nullptr;
    SqlEditor *docJsonEditor_ = nullptr;
    quesail::ui::Button *docSaveOverwriteBtn_ = nullptr;
    quesail::ui::Button *docSavePartialBtn_ = nullptr;
    QWidget *docsAggsBox_ = nullptr;
    SqlEditor *docsAggsEditor_ = nullptr;
    QVector<DocumentHit> documentHits_;
    QStringList currentDocColumns_;
    int docsOffset_ = 0;
    bool docsHasMore_ = false;

    // Aliases tab
    quesail::ui::TextInput *aliasesFilterInput_ = nullptr;
    quesail::ui::Button *addAliasBtn_ = nullptr;
    QTableWidget *aliasesTable_ = nullptr;
    QVector<AliasEntry> aliases_;
    QVector<AliasEntry> visibleAliases_;

    // Templates tab
    quesail::ui::TextInput *templatesFilterInput_ = nullptr;
    quesail::ui::Button *newTemplateBtn_ = nullptr;
    quesail::ui::Button *editTemplateBtn_ = nullptr;
    quesail::ui::Button *deleteTemplateBtn_ = nullptr;
    QTableWidget *templatesTable_ = nullptr;
    SqlEditor *templateDetailEditor_ = nullptr;
    QVector<TemplateEntry> templates_;
    QVector<int> visibleTemplateRows_;

    // REST Console tab
    quesail::ui::Select *restMethodSelect_ = nullptr;
    quesail::ui::TextInput *restPathInput_ = nullptr;
    QCompleter *restPathCompleter_ = nullptr;
    QStringListModel *restPathModel_ = nullptr;
    QStringList cachedFields_;
    quesail::ui::Button *restSendBtn_ = nullptr;
    quesail::ui::Button *restPresetBtn_ = nullptr;
    QMenu *restPresetMenu_ = nullptr;
    quesail::ui::Select *restHistorySelect_ = nullptr;
    SqlEditor *restRequestEditor_ = nullptr;
    QLabel *restStatusBadge_ = nullptr;
    QLabel *restMetricsLabel_ = nullptr;
    int lastRestHttpStatus_ = 0;
    SqlEditor *restResponseEditor_ = nullptr;
    QVector<RestHistoryEntry> restHistory_;
};
