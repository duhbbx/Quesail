#pragma once

#include "workspace_pane.hpp"
#include "quesail/types.hpp"

#include <QJsonArray>
#include <QJsonObject>
#include <QPointer>
#include <QQueue>
#include <QSet>
#include <QStringList>
#include <QVector>
#include <functional>
#include <optional>

class QFrame;
class QLabel;
class QListWidget;
class QListWidgetItem;
class QStackedWidget;
class QTabWidget;
class QTableWidget;
class QTreeWidget;
class QTreeWidgetItem;
class SqlEditor;
namespace quesail {
class QueryService;
struct QueryOutcome;
struct QueryResult;
}
namespace quesail::ui {
class Button;
class CheckBox;
class NumberInput;
class Select;
class TextInput;
}

/**
 * Dedicated multi-tab MongoDB workbench pane covering database overview & collections,
 * document browser (table / tree / JSON views + CRUD + bulk import/export),
 * interactive aggregation pipeline builder, and index / explain plan inspector.
 */
class MongoWorkbenchPane final : public WorkspacePane {
    Q_OBJECT

public:
    using ResolveProfile = std::function<std::optional<quesail::ConnectionProfile>()>;

    MongoWorkbenchPane(const quesail::ConnectionProfile &profile,
                       quesail::QueryService &service,
                       ResolveProfile resolveProfile,
                       std::function<void(const QString &, const QString &)> openQueryDraft,
                       std::function<void()> onCatalogMutated,
                       QWidget *parent = nullptr);
    ~MongoWorkbenchPane() override;

    QJsonObject sessionState() const override;
    void restoreView(const QJsonObject &state);
    void openSection(const QString &section,
                     const QString &databaseName = {},
                     const QString &collectionName = {});
    void disconnect();

    QString currentDatabase() const;
    QString currentCollection() const;
    QJsonArray buildAggregationPipeline(bool enabledOnly = true, QString *error = nullptr) const;
    void addAggregationStagePreset(const QString &stageOp);

signals:
    void generateDataRequested(const QString &database, const QString &collection);

private:
    enum class TaskKind {
        ListDatabases,
        DbStats,
        ListCollections,
        CollStats,
        CollectionMutation,
        FindDocuments,
        DocumentMutation,
        RunAggregation,
        ExplainAggregation,
        ListIndexes,
        IndexMutation,
        ExplainFilter
    };

    struct QueuedTask {
        TaskKind kind = TaskKind::ListDatabases;
        QString database;
        QJsonObject command;
        QString targetCollection;
        bool writes = false;
        bool refreshesCatalog = false;
        quint64 generation = 0;
    };

    struct CollectionEntry {
        QString name;
        QString type;
        QString optionsSummary;
        qint64 count = -1;
        qint64 size = -1;
        qint64 storageSize = -1;
        int nindexes = -1;
        qint64 totalIndexSize = -1;
        bool statsLoaded = false;
    };

    struct StageEntry {
        QString op;
        QString jsonText;
        bool enabled = true;
    };

    struct IndexEntry {
        QString name;
        QString keysText;
        bool unique = false;
        bool sparse = false;
        qint64 expireAfterSeconds = -1;
        QString partialFilter;
        QJsonObject raw;
    };

    void setupUi();
    QWidget *buildCollectionsTab();
    QWidget *buildDocumentsTab();
    QWidget *buildAggregationTab();
    QWidget *buildIndexesTab();

    void enqueueTask(TaskKind kind,
                     const QString &databaseName,
                     const QJsonObject &command,
                     const QString &targetCollection = {},
                     bool writes = false,
                     bool refreshesCatalog = false);
    void pumpQueue();
    void handleOutcome(const quesail::QueryOutcome &outcome);
    void refreshThemeStyles();
    void updateControls();

    void switchDatabase(const QString &databaseName, bool reloadCurrent);
    void loadDatabases();
    void loadOverviewAndCollections();
    void renderCollectionsTable();
    std::optional<CollectionEntry> selectedCollectionEntry() const;
    void syncCollectionSelectors(const QString &preferredCollection = {});
    void selectActiveCollection(const QString &collectionName);

    void createCollection();
    void renameSelectedCollection();
    void clearSelectedCollection();
    void dropSelectedCollection();
    void showCollectionsContextMenu(const QPoint &pos);

    void runFindDocuments(int skipOverride = -1);
    void renderDocumentsViews(const quesail::QueryResult &rawResult);
    void setDocumentViewMode(int mode);
    int selectedDocumentRow() const;
    void createDocument();
    void editSelectedDocument();
    void deleteSelectedDocument();
    void importBulkDocuments();
    void exportVisibleDocumentsJson();
    void showDocumentsContextMenu(const QPoint &pos);

    void renderAggregationStageList(int selectRow = -1);
    void updateAggregationPreview();
    void moveAggregationStage(int delta);
    void deleteAggregationStage();
    void runAggregationPipeline(bool explain);
    void openAggregationInQueryTab();

    void loadIndexes();
    void renderIndexesTable();
    std::optional<IndexEntry> selectedIndexEntry() const;
    void createIndex();
    void dropSelectedIndex();
    void explainCurrentFilter();
    void showIndexesContextMenu(const QPoint &pos);

    QPointer<quesail::QueryService> service_;
    ResolveProfile resolveProfile_;
    std::function<void(const QString &, const QString &)> openQueryDraft_;
    std::function<void()> onCatalogMutated_;
    const QString sessionId_;
    bool readOnly_ = false;
    QString connectionName_;
    QString activeDatabase_;
    QString pendingCollection_;
    QSet<QString> openedDatabases_;
    quint64 requestGeneration_ = 1;
    int pumpRetryCount_ = 0;

    QQueue<QueuedTask> queue_;
    std::optional<QueuedTask> activeTask_;
    int tabLoadedMask_ = 0;

    // Header
    QLabel *titleLabel_ = nullptr;
    quesail::ui::Select *dbSelect_ = nullptr;
    QLabel *dbStatsBadge_ = nullptr;
    QLabel *readOnlyBadge_ = nullptr;
    quesail::ui::Button *openQueryBtn_ = nullptr;
    quesail::ui::Button *refreshTabBtn_ = nullptr;
    QTabWidget *tabs_ = nullptr;
    QLabel *statusLabel_ = nullptr;

    // Tab 1: Overview & Collections
    QLabel *cardCollectionsValue_ = nullptr;
    QLabel *cardObjectsValue_ = nullptr;
    QLabel *cardDataSizeValue_ = nullptr;
    QLabel *cardIndexSizeValue_ = nullptr;
    quesail::ui::TextInput *collectionsFilterInput_ = nullptr;
    quesail::ui::Button *createCollectionBtn_ = nullptr;
    quesail::ui::Button *renameCollectionBtn_ = nullptr;
    quesail::ui::Button *clearCollectionBtn_ = nullptr;
    quesail::ui::Button *dropCollectionBtn_ = nullptr;
    quesail::ui::Button *refreshCollectionsBtn_ = nullptr;
    QTableWidget *collectionsTable_ = nullptr;
    QVector<CollectionEntry> collections_;
    QVector<int> visibleCollectionRows_;

    // Tab 2: Document Browser
    quesail::ui::Select *docsCollectionSelect_ = nullptr;
    quesail::ui::TextInput *docsFilterInput_ = nullptr;
    quesail::ui::TextInput *docsProjectionInput_ = nullptr;
    quesail::ui::TextInput *docsSortInput_ = nullptr;
    quesail::ui::Select *docsLimitSelect_ = nullptr;
    quesail::ui::NumberInput *docsSkipInput_ = nullptr;
    quesail::ui::Button *docsQueryBtn_ = nullptr;
    quesail::ui::Button *docsPrevBtn_ = nullptr;
    quesail::ui::Button *docsNextBtn_ = nullptr;
    QLabel *docsPageLabel_ = nullptr;
    quesail::ui::Button *docsViewTableBtn_ = nullptr;
    quesail::ui::Button *docsViewTreeBtn_ = nullptr;
    quesail::ui::Button *docsViewJsonBtn_ = nullptr;
    quesail::ui::Button *docsNewBtn_ = nullptr;
    quesail::ui::Button *docsEditBtn_ = nullptr;
    quesail::ui::Button *docsDeleteBtn_ = nullptr;
    quesail::ui::Button *docsImportBtn_ = nullptr;
    quesail::ui::Button *docsExportBtn_ = nullptr;
    quesail::ui::Button *docsGenerateDataBtn_ = nullptr;
    QStackedWidget *docsViewStack_ = nullptr;
    QTableWidget *docsTable_ = nullptr;
    QTreeWidget *docsTree_ = nullptr;
    SqlEditor *docsJsonEditor_ = nullptr;
    QVector<QJsonObject> currentDocs_;
    bool docsHasMore_ = false;
    bool syncingCollectionCombos_ = false;

    // Tab 3: Aggregation Pipeline
    quesail::ui::Select *aggCollectionSelect_ = nullptr;
    quesail::ui::Select *aggTemplateSelect_ = nullptr;
    quesail::ui::Button *aggAddStageBtn_ = nullptr;
    quesail::ui::Button *aggMoveUpBtn_ = nullptr;
    quesail::ui::Button *aggMoveDownBtn_ = nullptr;
    quesail::ui::Button *aggDeleteStageBtn_ = nullptr;
    quesail::ui::Button *aggRunBtn_ = nullptr;
    quesail::ui::Button *aggExplainBtn_ = nullptr;
    quesail::ui::Button *aggOpenQueryBtn_ = nullptr;
    QListWidget *aggStageList_ = nullptr;
    SqlEditor *aggStageEditor_ = nullptr;
    SqlEditor *aggPipelinePreview_ = nullptr;
    QLabel *aggPipelineStatusLabel_ = nullptr;
    QTabWidget *aggResultTabs_ = nullptr;
    QTableWidget *aggResultTable_ = nullptr;
    SqlEditor *aggResultJson_ = nullptr;
    QLabel *aggExplainSummaryLabel_ = nullptr;
    SqlEditor *aggExplainView_ = nullptr;
    QVector<StageEntry> aggStages_;
    bool updatingAggEditor_ = false;

    // Tab 4: Indexes & Explain Plan
    quesail::ui::Select *idxCollectionSelect_ = nullptr;
    quesail::ui::Button *idxRefreshBtn_ = nullptr;
    quesail::ui::Button *idxCreateBtn_ = nullptr;
    quesail::ui::Button *idxDropBtn_ = nullptr;
    quesail::ui::TextInput *idxExplainFilterInput_ = nullptr;
    quesail::ui::Button *idxExplainFilterBtn_ = nullptr;
    QTableWidget *indexesTable_ = nullptr;
    QLabel *idxExplainSummaryLabel_ = nullptr;
    SqlEditor *idxExplainView_ = nullptr;
    QVector<IndexEntry> indexes_;
};
