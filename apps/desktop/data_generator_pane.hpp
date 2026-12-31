#pragma once

#include "workspace_pane.hpp"
#include "quesail/background_tasks.hpp"
#include "quesail/database_types.hpp"
#include "quesail/document_data_generation.hpp"
#include "quesail/table_actions.hpp"
#include "quesail/types.hpp"

#include <QHash>
#include <QJsonArray>
#include <QVector>
#include <functional>
#include <optional>

class QFrame;
class QLabel;
class QProgressBar;
class QStackedWidget;
class QTableWidget;
class QThread;
class QTimer;
class SqlEditor;
class DataGeneratorTurboBar;

namespace quesail {
class QueryService;
}

namespace quesail::ui {
class Button;
class CheckBox;
class Select;
class SingleLineStatusLabel;
class TextInput;
}

class DataGeneratorPane final : public WorkspacePane {
    Q_OBJECT
    friend class ClusterSupportTest;

public:
    using AuthenticateFn = std::function<std::optional<quesail::ConnectionProfile>(const QString &)>;
    using OpenQueryFn = std::function<void(const QString &profileId, const QString &database, const QString &sql)>;
    using OpenRestFn = std::function<void(const QString &profileId, const QString &method, const QString &path, const QString &body)>;
    using OnMutatedFn = std::function<void(const QString &profileId)>;
    using OpenObjectDefinitionFn = std::function<void(const QString &profileId,
                                                      const quesail::CatalogNode &targetNode,
                                                      const quesail::CatalogNode &contextTableNode)>;

    DataGeneratorPane(const QVector<quesail::ConnectionProfile> *profiles,
                      AuthenticateFn authenticate,
                      quesail::QueryService &service,
                      QString dataDirectory,
                      OpenQueryFn openQueryDraft,
                      OpenRestFn openRestConsole,
                      OnMutatedFn onMutated,
                      QWidget *parent = nullptr);
    ~DataGeneratorPane() override;

    void refreshConnections();
    void configureTarget(const QString &profileId, const quesail::CatalogNode &node = {}, bool authenticateIfNeeded = true);
    void setOpenObjectDefinitionHandler(OpenObjectDefinitionFn handler);
    QJsonObject sessionState() const override;
    void restoreView(const QJsonObject &state);
    quesail::TaskSpec buildBackgroundTaskSpec(const QString &title, const QString &scope) const;

signals:
    void tabTitleChanged(const QString &title);

private:
    enum class OutputActionKind { None, OpenSql, OpenMongo, OpenEsRest };

    void buildUi();
    void applyThemeStyles();
    void onConnectionChanged();
    void onScopeChanged();
    void onSchemaFilterChanged();
    void onTargetObjectChanged();
    void onTargetObjectSelected(int index);
    void updateEngineUi();
    void loadScopesAsync(const QString &desiredScope = {});
    void loadSchemasAsync(const QString &desiredSchema = {});
    void loadObjectsAsync(const QString &desiredObject = {});
    void loadTargetSchemaAsync(bool authenticateIfNeeded = true);
    void emitTabTitle();
    void updateFieldsHeaderTitle(const quesail::TableDefinition *def = nullptr);
    void saveActiveMultiTableRules();
    void onMultiTableRowSelectionChanged();
    void displayMultiTableRowFields(const quesail::CatalogNode &node);
    void populateDefaultStarterFields();
    void populateRelationalTableFields(const quesail::TableDefinition &def, const QJsonObject &overrideRules = {});
    void populateDocumentFields(const QVector<quesail::DocumentFieldSpec> &fields);
    void addCustomFieldRow(const quesail::DocumentFieldSpec &spec = {});
    void applyFieldsColumnWidths(bool relationalMode);
    void scheduleLocalPreviewRefresh();
    void removeSelectedFieldRows();
    quesail::DocumentGenerationSpec buildDocumentSpec(bool forceScriptOnly = false) const;
    quesail::CatalogNode resolveSelectedObjectNode() const;
    quesail::TableTask buildRelationalTask(bool preview) const;
    void startGeneration(bool preview);
    void stopGeneration();
    void updateActionStates();
    void refreshLocalPreviewSnippet();
    void copyPreview();
    void exportGeneratedScript();
    void openGeneratedInWorkbench();
    void importGenerationConfig();
    void exportGenerationConfig();
    void refreshPresetList(const QString &selectName = {});
    QJsonObject buildPresetJson(const QString &name) const;
    void applyPresetJson(const QJsonObject &preset);
    void saveCurrentPreset();
    void loadSelectedPreset();
    void deleteSelectedPreset();
    bool isMultiTableMode() const;
    void updateRelationalModeUi();
    qint64 defaultMultiTableRowCount() const;
    void syncMultiTableListFromAvailable();
    void applyDefaultRowCountToMultiTables(bool onlyNonCustom);
    int checkedMultiTableCount() const;
    void sortMultiTablesByForeignKeysAsync(bool authenticateIfNeeded = true);
    void applyMultiTableSortResult(const QVector<quesail::TableDefinition> &defs, const QString &error);
    QString refreshMultiTableDependencyHint();
    void startMultiTableGeneration(bool preview);
    void showGenerationErrorDialog(const QString &title,
                                   const QString &errorText,
                                   const QString &targetProfileId,
                                   const quesail::CatalogNode &targetNode = {},
                                   const std::optional<quesail::TableDefinition> &tableDef = std::nullopt);
    std::optional<quesail::ConnectionProfile> resolveSelectedProfile(bool authenticateIfNeeded);
    quesail::DatabaseKind currentDriver() const;
    quesail::DataGenerationTargetKind currentTargetKind() const;
    QString currentProfileId() const;

    const QVector<quesail::ConnectionProfile> *profiles_ = nullptr;
    AuthenticateFn authenticate_;
    quesail::QueryService &service_;
    QString dataDirectory_;
    OpenQueryFn openQueryDraft_;
    OpenRestFn openRestConsole_;
    OnMutatedFn onMutated_;
    OpenObjectDefinitionFn openObjectDefinition_;

    quesail::ui::Select *connectionSelect_ = nullptr;
    QLabel *engineBadge_ = nullptr;
    QLabel *scopeLabel_ = nullptr;
    quesail::ui::Select *scopeSelect_ = nullptr;
    QLabel *schemaLabel_ = nullptr;
    quesail::ui::Select *schemaSelect_ = nullptr;
    QLabel *objectLabel_ = nullptr;
    quesail::ui::Select *objectSelect_ = nullptr;
    quesail::ui::Select *presetSelect_ = nullptr;
    quesail::ui::Button *savePresetBtn_ = nullptr;
    quesail::ui::Button *loadPresetBtn_ = nullptr;
    quesail::ui::Button *deletePresetBtn_ = nullptr;

    QStackedWidget *configStack_ = nullptr;

    // Relational config controls (stack page 0)
    quesail::ui::Select *relGenMode_ = nullptr;
    quesail::ui::Select *relSizeMode_ = nullptr;
    quesail::ui::TextInput *relSizeInput_ = nullptr;
    quesail::ui::TextInput *relSeedInput_ = nullptr;
    quesail::ui::Select *relOutputMode_ = nullptr;
    quesail::ui::Select *relConflictPolicy_ = nullptr;
    quesail::ui::Select *relCommitMode_ = nullptr;
    DataGeneratorTurboBar *turboBar_ = nullptr;
    QWidget *relMultiTablePanel_ = nullptr;
    quesail::ui::Button *multiSelectAllBtn_ = nullptr;
    quesail::ui::Button *multiSelectNoneBtn_ = nullptr;
    quesail::ui::Button *multiSelectRelatedBtn_ = nullptr;
    quesail::ui::Button *multiApplyRowsBtn_ = nullptr;
    quesail::ui::Button *sortByFkBtn_ = nullptr;
    QTableWidget *relMultiTableList_ = nullptr;
    QLabel *relMultiOrderHint_ = nullptr;

    // Elasticsearch config controls (stack page 1)
    quesail::ui::TextInput *esCountInput_ = nullptr;
    quesail::ui::TextInput *esSeedInput_ = nullptr;
    quesail::ui::TextInput *esBatchInput_ = nullptr;
    quesail::ui::Select *esIdStrategy_ = nullptr;
    quesail::ui::TextInput *esIdPrefix_ = nullptr;
    quesail::ui::Select *esRefreshPolicy_ = nullptr;
    quesail::ui::TextInput *esRoutingField_ = nullptr;
    quesail::ui::Select *esOutputMode_ = nullptr;

    // MongoDB config controls (stack page 2)
    quesail::ui::TextInput *mongoCountInput_ = nullptr;
    quesail::ui::TextInput *mongoSeedInput_ = nullptr;
    quesail::ui::TextInput *mongoBatchInput_ = nullptr;
    quesail::ui::Select *mongoIdStrategy_ = nullptr;
    quesail::ui::TextInput *mongoIdPrefix_ = nullptr;
    quesail::ui::CheckBox *mongoOrderedCheck_ = nullptr;
    quesail::ui::Select *mongoOutputMode_ = nullptr;

    // Field rules grid + preview
    QLabel *fieldsTitleLabel_ = nullptr;
    quesail::ui::Button *addFieldBtn_ = nullptr;
    quesail::ui::Button *removeFieldBtn_ = nullptr;
    quesail::ui::Button *resetFieldsBtn_ = nullptr;
    quesail::ui::Button *importConfigBtn_ = nullptr;
    quesail::ui::Button *exportConfigBtn_ = nullptr;
    QTableWidget *fieldsTable_ = nullptr;

    QLabel *previewTitle_ = nullptr;
    quesail::ui::Button *copyPreviewBtn_ = nullptr;
    quesail::ui::Button *exportScriptBtn_ = nullptr;
    quesail::ui::Button *openTargetBtn_ = nullptr;
    SqlEditor *previewEditor_ = nullptr;

    QProgressBar *progressBar_ = nullptr;
    quesail::ui::SingleLineStatusLabel *statusLabel_ = nullptr;
    quesail::ui::Button *previewBtn_ = nullptr;
    quesail::ui::Button *runBtn_ = nullptr;
    quesail::ui::Button *stopBtn_ = nullptr;

    QFrame *topCard_ = nullptr;
    QFrame *configCard_ = nullptr;
    QFrame *rulesCard_ = nullptr;
    QFrame *previewCard_ = nullptr;

    bool loadingSchema_ = false;
    bool sortingMultiTables_ = false;
    bool running_ = false;
    bool applyingPreset_ = false;
    bool relTableLoaded_ = false;
    quesail::CatalogNode activeNode_;
    std::optional<quesail::TableDefinition> relTableDef_;
    QVector<quesail::CatalogNode> relAvailableTables_;
    QHash<QString, quesail::TableDefinition> relCachedTableDefs_;
    QHash<QString, QJsonObject> multiTableRuleOverrides_;
    QString editingMultiTableKey_;
    bool switchingMultiTableRow_ = false;
    bool lastMultiTableHasCycles_ = false;
    bool multiTableSelectionTouched_ = false;
    QStringList lastMultiTableCycleTables_;
    QString fullGeneratedScript_;
    QString pendingDesiredScope_;
    QString pendingDesiredSchema_;
    QString pendingDesiredObject_;
    QString activeSchemaRequestKey_;
    QJsonArray pendingMultiTablePreset_;
    quesail::Cancellation cancel_;
    QTimer *previewRefreshTimer_ = nullptr;
    QVector<QThread *> activeWorkers_;
    quint64 connectionRequestSeq_ = 0;
    quint64 schemaListRequestSeq_ = 0;
    quint64 objectRequestSeq_ = 0;
    quint64 schemaRequestSeq_ = 0;
    quint64 multiTableRequestSeq_ = 0;
};
