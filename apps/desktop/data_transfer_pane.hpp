#pragma once

#include "workspace_pane.hpp"
#include "quesail/ai_completion.hpp"
#include "quesail/background_tasks.hpp"
#include "quesail/data_transfer.hpp"
#include "quesail/migration_agent.hpp"
#include "quesail/migration_assessment.hpp"
#include "quesail/migration_engine.hpp"
#include "quesail/migration_memory.hpp"
#include "quesail/migration_task.hpp"
#include <QPointer>
#include <QSet>
#include <atomic>
#include <functional>
#include <memory>
#include <optional>

class QButtonGroup;
class QFrame;
class QHBoxLayout;
class QLabel;
class QMenu;
class QPlainTextEdit;
class QProgressBar;
class QSplitter;
class QStackedWidget;
class QTabWidget;
class MigrationCopilotPanel;
class MigrationReportDashboard;
class QTableView;
class QThread;
class QToolButton;
class QTreeWidget;
class QTreeWidgetItem;
class QVBoxLayout;
class SqlEditor;

namespace quesail::ui {
class Button;
class CheckBox;
class ContextSelect;
class DecimalInput;
class NumberInput;
class PushButton;
class Select;
class TextInput;
} // namespace quesail::ui

namespace quesail::desktop { class DataTransferScalePanel; }
class DataTransferPane final : public WorkspacePane {
    Q_OBJECT

public:
    DataTransferPane(const QVector<quesail::ConnectionProfile> *profiles,
                     std::function<std::optional<quesail::ConnectionProfile>(const QString &)> authenticate,
                     QString dataDirectory = {},
                     QWidget *parent = nullptr);
    ~DataTransferPane() override;

    QJsonObject sessionState() const override { return {}; }
    void setBusy(bool busy) override;
    void refreshConnections();
    void setSourceSelection(const QString &profileId, const QString &schema = {}, const QString &database = {});
    void setTargetSelection(const QString &profileId, const QString &schema = {}, const QString &database = {});
    void setPreferredTransferMode(quesail::DataTransferMode mode) { preferredTransferMode_ = mode; }
    quesail::DataTransferMode preferredTransferMode() const { return preferredTransferMode_; }
    quesail::TaskSpec buildBackgroundTaskSpec(const QString &title, const QString &scope) const;
    bool restoreFromTaskSnapshot(const QJsonObject &snapshot);

    int currentPageIndex() const;
    void setCurrentPageIndex(int index);

    // Task List & Task Detail Management
    void showTaskList();
    void openTaskDetailById(const QString &taskId);
    bool isShowingTaskList() const;
    QString createTaskWithTitle(const QString &title,
                                const QString &sourceProfileId = {},
                                const QString &targetProfileId = {},
                                QString *errorOut = nullptr,
                                bool enableAiAssist = false);
    bool renameTaskTitle(const QString &taskId, const QString &newTitle, QString *errorOut = nullptr);
    bool deleteTaskById(const QString &taskId, QString *errorOut = nullptr);
    int deleteTasksByIds(const QStringList &taskIds, QString *errorOut = nullptr);

protected:
    void changeEvent(QEvent *event) override;

private:
    class MigrationTaskListModel;
    class PortraitDetailModel;
    class PreCheckModel;
    class ObjectPlanModel;
    class ColumnMappingModel;
    class AiChangesModel;
    class ErrorQueueModel;
    class VerificationTableModel;
    class ReportObjectModel;

    enum class Side { Source, Target };
    enum PageIndex {
        PageConnectAssess = 0,
        PageObjectsPolicy = 1,
        PageSqlPreviewAi = 2,
        PageExecutionMonitor = 3,
        PageResultPending = 4
    };

    void setupUi();
    void buildTaskListView();
    void buildTaskDetailView();
    void buildTopTaskBar(QVBoxLayout *root);
    void buildStepperBar(QVBoxLayout *root);
    void buildPageConnectAssess();
    void buildPageObjectsPolicy();
    void buildPageSqlPreviewAi();
    void buildPageExecutionMonitor();
    void buildPageResultPending();

    void populateConnections();
    enum class SchemaDiscoveryScope { Both, SourceOnly, TargetOnly };
    QFrame *buildTransferEndpointCard(QWidget *parent);
    bool sideUsesDatabaseSelector(Side side) const;
    QString selectedDatabase(Side side) const;
    quesail::ConnectionProfile applySelectedDatabase(const quesail::ConnectionProfile &profile, Side side) const;
    std::optional<quesail::ConnectionProfile> authenticateEndpointProfile(Side side);
    void syncEndpointDatabaseControls(Side side, const QString &preferredDatabase = {});
    void fetchEndpointDatabasesAsync(Side side, const QString &preferredDatabase = {}, bool reloadSchemasAfter = false);
    void onDatabaseChanged(Side side);
    void onConnectionChanged(Side side);
    void loadSourceSchemas(bool autoAssess = false);
    void loadTargetSchemas(const QString &preferredSchema = {});
    void scheduleAutoLoadSchemasIfReady(SchemaDiscoveryScope scope = SchemaDiscoveryScope::Both);
    void startBackgroundSchemaDiscovery(SchemaDiscoveryScope scope);
    void cancelBackgroundSchemaDiscovery();
    void refreshTargetInspection();
    void promptCustomTargetSchema();
    void rebuildMultiSchemaMenu();
    void syncMultiSchemaButtonLabel();
    QStringList selectedSourceSchemas() const;
    QString selectedTargetSchema() const;
    void swapSides();

    // Page 1 actions (Portrait, Strategy, Pre-Check, Checkpoint Resume, PDF)
    void collectPortraitAndStrategy(bool advanceToPage2);
    void collectTargetPortraitAsync();
    void onIndexOverheadChanged();
    void runPreChecksAsync(bool advanceToPage2 = false);
    void forceOverrideSelectedPreCheck();
    bool hasSourcePortrait() const;
    bool hasPreChecks() const;
    int unresolvedPreCheckBlockerCount() const;
    bool isAssessmentGateSatisfied() const;
    QString assessmentGateBlockReason() const;
    void invalidateAssessmentResults();
    void handleAssessNextClicked();
    void focusFirstPreCheckBlockerWithWarning();
    void refreshPortraitView();
    void refreshTargetPortraitView();
    void exportAssessmentPdf();
    void exportAssessmentDocx();
    void runAiAssessmentAnalysisAsync();
    void applyLastAiStrategyPatch();
    void refreshCheckpointSelector();
    void resumeSelectedCheckpoint();
    void deleteSelectedCheckpoint();

    // Page 2 actions (Object Tree, Selection Mode, Conflicts, Recordset Slicing, Length Policy)
    void rebuildObjectTree();
    void applyObjectFilters();
    void onObjectTreeClicked(QTreeWidgetItem *item);
    void onSelectionModeChanged();
    void onConflictPolicyChanged();
    void applyLengthPolicyToPlan();
    void selectAllVisibleObjects(bool checked);
    void planObjectsAsync(bool advanceToPreview = false);
    void onSelectedObjectChanged();
    void applySelectedTableFilterConfig();
    void updatePage2SummaryBadges();

    // Page 3 actions (Dual SqlEditor DDL Diff, Online Edit, SQL Preview, Column Mapping, AI)
    void refreshPreviewObjectList();
    void selectPreviewObjectByKey(const QString &objectKey);
    void refreshSqlAndDiffPreview();
    void applyDiffHighlightsToEditors(const QVector<quesail::DdlDiffLine> &diff);
    void onTargetDdlEdited();
    void saveManualDdlEdit();
    void applyDegradedPlan();
    void revertDdlEdit();
    void copyTargetDdl();
    void copyPreviewDiagnosticBundle();
    void exportAllObjectsSql();
    void requestAiSuggestion(bool iterativeAutoRetry = false,
                             const QString &compileError = {},
                             const QString &previousAttemptDdl = {},
                             int remainingAutoRounds = 0);
    void finishAiSuggestion(const QString &objectKey,
                            const quesail::AiConversionSuggestion &suggestion,
                            bool iterativeAutoRetry,
                            int remainingAutoRounds);
    void runAdversarialRefineForActiveObjectAsync();
    void runAiPreConvertManualObjectsAsync();
    void syncAiPanelForActiveObject();
    void clearAiSuggestions();
    void applyAcceptedAiChanges();
    void copyAiSuggestionSql();
    void exportAiSuggestionSql();
    void testExecuteTargetObjectDdl();

    // Page 4 actions (Execution, Pause/Resume, Stop, Throttling, Progress, Single-Table, Logs, Webhook)
    void startMigration(bool fromCheckpoint = false);
    void pauseMigration();
    void resumeMigration();
    void stopOperation();
    void appendExecLog(const QString &line);
    void appendTaskLog(const QString &stepId, const QString &level,
                       const QString &objectName, const QString &message);
    void refreshFilteredLogs();
    void applyLiveObjectFilters();
    void updateLiveProgressTabTitle(int totalHint = -1);
    void refreshRemigrateTableSelector();
    void remigrateSelectedTable();
    void resetExecutionMonitorUi(const quesail::MigrationTaskReport &report);
    void applyProgressUpdateToUi(const quesail::MigrationProgressUpdate &u);
    void triggerWebhookNotificationIfNeeded(const quesail::MigrationTaskReport &report);

    // Page 5 actions (Pending Queue, Post-Verification, Report Filtering, PDF/CSV)
    void populateResultViews(const quesail::MigrationTaskReport &report, bool selectOverviewTab = true);
    void rebuildSummaryStrips(const quesail::MigrationTaskReport &report);
    void applyPendingFilters();
    void onPendingErrorSelected();
    void savePendingDdlRewrite();
    void triggerAiFixForPendingError();
    void retrySinglePendingError();
    void batchRetryPendingErrors();
    void exportFailedPendingSql();
    void installRollbackMigrationButton(QHBoxLayout *row, QWidget *parent);
    void rollbackMigrationResults();
    void exportSingleFailedPendingSql();
    void exportSingleReportObjectError();
    void markSelectedPendingResolved();
    void runVerificationAsync();
    void runAiVerificationAttributionAsync();
    void populateVerificationTables(const quesail::PostMigrationVerification &ver);
    void onSampleDiffSelected();
    void copySelectedSampleDiff();
    void exportSampleDiffReportFile(bool onlySelected);
    void jumpToPendingFixForObject(const QString &schema, const QString &name);
    void jumpToSelectedReportObjectError(bool onlyIfFailed = false);
    void onReportObjectSelected();
    void copyReportDiagnosticBundle();
    void copyPendingDiagnosticBundle();
    void resolveSelectedReportWarning();
    void applyReportFilters();
    void exportMigrationHtmlReport();
    void exportMigrationPdfReport();
    void exportMigrationDocxReport();
    void exportMigrationCsvReport();
    void generateAiReportSummaryAsync();
    void ensureOfflineAiSummaryOnReport();

    // Task Center & Persistence
    QString workspaceDataDirectory() const;
    QString taskDirectory() const;
    void refreshTaskListTable();
    QString selectedListTaskId() const;
    QStringList selectedListTaskIds() const;
    void setAllVisibleTasksChecked(bool checked);
    void promptCreateTaskDialog();
    void promptEditSelectedTaskDialog();
    void deleteSelectedTaskFromList();
    void openSelectedTaskFromList();
    void promptRenameCurrentTask();
    void createNewTask();
    void refreshTaskSelector();
    void onTaskSelected(int index);
    void loadTaskRecordIntoUi(const quesail::MigrationTaskRecord &record);
    void syncCurrentTaskSnapshot();
    void persistCurrentTask();
    void loadOrInitTaskMemory();
    void saveCurrentTaskMemory();
    void syncCopilotSummary();
    void askCopilotQuestionAsync(const QString &question);
    void runAiBatchAutoHealAsync(bool automaticAfterMigration);
    void confirmCurrentTask();
    void archiveCurrentTask();
    void updateTaskStatusBadge();
    bool isTaskArchived() const;
    bool isAiAssistEnabled() const;
    void applyAiAssistEnabledToUi(bool enabled);
    quesail::ColumnLengthPolicy currentLengthPolicyFromUi() const;
    quesail::IdentifierCasePolicy currentIdentifierCasePolicyFromUi() const;
    bool currentCaseSensitiveMatchingFromUi() const;
    bool currentEmulateSequencesFromUi() const;
    quesail::MigrationExecutionOptions buildExecutionOptionsFromUi() const;

    void setTaskBusy(bool busy);
    void updateActionStates();
    std::optional<quesail::ConnectionProfile> findProfile(const QString &profileId) const;
    std::optional<quesail::ConnectionProfile> authenticateProfile(const QString &profileId);
    QString currentProfileId(Side side) const;
    QString buildDiagnosticCopyBundle(const QString &objectKey,
                                      const quesail::MigrationObjectResult *res = nullptr,
                                      const quesail::MigrationErrorRecord *err = nullptr) const;
    QString checkpointDirectory() const;
    quesail::MigrationTaskPlan buildTaskSnapshotFromUi() const;
    quesail::FailedObjectExportContext buildFailedExportContext() const;
    void writeFailedDiagnosticSqlFile(const QSet<QString> &keys,
                                      const QString &dialogTitle,
                                      const QString &defaultBaseName);

    const QVector<quesail::ConnectionProfile> *profiles_ = nullptr;
    std::function<std::optional<quesail::ConnectionProfile>(const QString &)> authenticate_;
    QString dataDirectory_;

    // Root Task List / Task Detail Stack
    QStackedWidget *rootStack_ = nullptr;
    QWidget *taskListPage_ = nullptr;
    QWidget *taskDetailPage_ = nullptr;
    quesail::ui::TextInput *taskListSearchInput_ = nullptr;
    quesail::ui::Select *taskListStatusFilter_ = nullptr;
    quesail::ui::PushButton *createTaskListButton_ = nullptr;
    quesail::ui::Button *openTaskListButton_ = nullptr;
    quesail::ui::Button *editTaskListButton_ = nullptr;
    quesail::ui::Button *deleteTaskListButton_ = nullptr;
    quesail::ui::Button *selectAllTasksButton_ = nullptr;
    quesail::ui::Button *clearTaskSelectionButton_ = nullptr;
    quesail::ui::Button *refreshTaskListButton_ = nullptr;
    QTableView *taskListTableView_ = nullptr;
    MigrationTaskListModel *taskListModel_ = nullptr;

    // Top Task Bar (inside Task Detail View)
    QFrame *topTaskCard_ = nullptr;
    quesail::ui::Button *backToTaskListButton_ = nullptr;
    QLabel *taskTitleLabel_ = nullptr;
    quesail::ui::Button *renameTaskButton_ = nullptr;
    quesail::ui::Select *taskSelect_ = nullptr;
    quesail::ui::Button *newTaskButton_ = nullptr;
    QLabel *taskStatusBadge_ = nullptr;
    quesail::ui::Button *confirmTaskButton_ = nullptr;
    quesail::ui::Button *archiveTaskButton_ = nullptr;
    quesail::ui::CheckBox *enableAiAssistCheck_ = nullptr;
    quesail::ui::Button *toggleCopilotButton_ = nullptr;

    // Header stepper & stacked pages
    QFrame *stepperCard_ = nullptr;
    QButtonGroup *stepButtonGroup_ = nullptr;
    QVector<QToolButton *> stepButtons_;
    QSplitter *detailContentSplitter_ = nullptr;
    QStackedWidget *pageStack_ = nullptr;
    MigrationCopilotPanel *copilotPanel_ = nullptr;

    // Page 1: Connect & Assess
    quesail::ui::Select *sourceConnSelect_ = nullptr;
    quesail::ui::CheckBox *crossProjectCheck_ = nullptr;
    QLabel *sourceDbLabel_ = nullptr;
    quesail::ui::ContextSelect *sourceDbSelect_ = nullptr;
    QLabel *sourceSchemaLabel_ = nullptr;
    quesail::ui::ContextSelect *sourceSchemaSelect_ = nullptr;
    quesail::ui::Button *multiSchemaButton_ = nullptr;
    QMenu *multiSchemaMenu_ = nullptr;
    QSet<QString> checkedSourceSchemas_;
    quesail::ui::Button *swapButton_ = nullptr;
    quesail::ui::Select *targetConnSelect_ = nullptr;
    QLabel *targetDbLabel_ = nullptr;
    quesail::ui::ContextSelect *targetDbSelect_ = nullptr;
    QLabel *targetSchemaLabel_ = nullptr;
    quesail::ui::ContextSelect *targetSchemaSelect_ = nullptr;
    quesail::ui::Button *newTargetSchemaButton_ = nullptr;
    QLabel *targetStatusBadge_ = nullptr;
    QStringList discoveredSourceDatabases_;
    QStringList discoveredTargetDatabases_;
    quint64 sourceDbFetchSeq_ = 0;
    quint64 targetDbFetchSeq_ = 0;
    QStringList discoveredSourceSchemas_;
    QVector<quesail::MigrationSchemaSummary> sourceSchemaSummaries_;
    QStringList discoveredTargetSchemas_;
    QString customTargetSchema_;
    std::optional<quesail::TargetSchemaInspection> lastTargetInspection_;

    QFrame *checkpointCard_ = nullptr;
    quesail::ui::Select *checkpointSelect_ = nullptr;
    quesail::ui::Button *resumeCheckpointButton_ = nullptr;
    quesail::ui::Button *deleteCheckpointButton_ = nullptr;
    QVector<quesail::MigrationCheckpoint> savedCheckpoints_;

    QLabel *portraitEngineBadge_ = nullptr;
    QLabel *portraitCharsetBadge_ = nullptr;
    QLabel *portraitInstanceBadge_ = nullptr;
    QLabel *portraitSizeBadge_ = nullptr;
    QLabel *preCheckStatusBadge_ = nullptr;
    quesail::ui::Select *portraitFilterSelect_ = nullptr;
    QTabWidget *assessTabs_ = nullptr;
    QTableView *portraitTableView_ = nullptr;
    PortraitDetailModel *portraitTableModel_ = nullptr;
    QWidget *targetPortraitTab_ = nullptr;
    quesail::ui::DecimalInput *indexOverheadSpin_ = nullptr;
    QLabel *targetSpaceBadge_ = nullptr;
    quesail::ui::Button *collectTargetPortraitButton_ = nullptr;
    QPlainTextEdit *targetPortraitSummaryText_ = nullptr;
    QPlainTextEdit *strategyText_ = nullptr;
    QWidget *preCheckTab_ = nullptr;
    QTableView *preCheckTableView_ = nullptr;
    PreCheckModel *preCheckModel_ = nullptr;
    QPlainTextEdit *preCheckDetailText_ = nullptr;
    quesail::ui::Button *overridePreCheckButton_ = nullptr;
    quesail::ui::Button *collectPortraitButton_ = nullptr;
    quesail::ui::Button *preCheckButton_ = nullptr;
    quesail::ui::Button *exportAssessmentButton_ = nullptr;
    quesail::ui::Button *aiAssessButton_ = nullptr;
    quesail::ui::Button *applyAiStrategyButton_ = nullptr;
    std::optional<quesail::MigrationAssessmentAiAdvice> lastAiAssessAdvice_;
    quesail::ui::PushButton *assessNextButton_ = nullptr;

    // Page 2: Objects & Policy
    quesail::ui::Select *selectionModeSelect_ = nullptr;
    quesail::ui::TextInput *objectSearchInput_ = nullptr;
    QTreeWidget *objectTree_ = nullptr;
    quesail::ui::Button *planObjectsButton_ = nullptr;
    quesail::ui::Button *selectAllButton_ = nullptr;
    quesail::ui::Button *deselectAllButton_ = nullptr;
    QTableView *objectTableView_ = nullptr;
    ObjectPlanModel *objectModel_ = nullptr;
    QString activeTreeKindFilter_;
    QString activeTreeSchemaFilter_;
    int activeTreeStageFilter_ = 0;

    quesail::ui::TextInput *tableWhereInput_ = nullptr;
    quesail::ui::TextInput *splitColumnInput_ = nullptr;
    quesail::ui::TextInput *splitStartInput_ = nullptr;
    quesail::ui::TextInput *splitEndInput_ = nullptr;
    quesail::ui::NumberInput *splitChunksInput_ = nullptr;
    quesail::ui::Button *applyTableFilterButton_ = nullptr;

    quesail::ui::Select *objectConflictSelect_ = nullptr;
    quesail::ui::Select *dataConflictSelect_ = nullptr;
    quesail::ui::Select *lengthMultiplierSelect_ = nullptr;
    quesail::ui::CheckBox *promoteOverLimitCheck_ = nullptr;
    quesail::ui::CheckBox *widenCharToVarcharCheck_ = nullptr;
    quesail::ui::Select *identifierCaseSelect_ = nullptr;
    quesail::ui::CheckBox *caseSensitiveCheck_ = nullptr;
    quesail::ui::Button *applyLengthPolicyButton_ = nullptr;
    quesail::ui::CheckBox *splitConstraintsCheck_ = nullptr;
    quesail::ui::CheckBox *disableTriggersCheck_ = nullptr;
    quesail::ui::CheckBox *emulateSequencesCheck_ = nullptr;
    QLabel *page2SelectedBadge_ = nullptr;
    QLabel *page2SizeBadge_ = nullptr;
    QLabel *page2EstimateBadge_ = nullptr;
    quesail::ui::PushButton *toPreviewButton_ = nullptr;

    // Page 3: SQL Preview & AI
    quesail::ui::Select *previewFilterSelect_ = nullptr;
    QTableView *previewObjectListView_ = nullptr;
    ObjectPlanModel *previewObjectModel_ = nullptr;
    QString activePreviewObjectKey_;
    QLabel *previewDialectBadge_ = nullptr;
    QLabel *previewStatusBadge_ = nullptr;
    quesail::ui::Button *saveDdlEditButton_ = nullptr;
    quesail::ui::Button *applyDegradedButton_ = nullptr;
    quesail::ui::Button *revertDdlButton_ = nullptr;
    quesail::ui::Button *copyDdlButton_ = nullptr;
    quesail::ui::Button *copyPreviewDiagnosticButton_ = nullptr;
    quesail::ui::Button *aiSuggestButton_ = nullptr;
    quesail::ui::Button *adversarialRefineButton_ = nullptr;
    quesail::ui::Button *aiPreConvertButton_ = nullptr;
    quesail::ui::Button *testCompileButton_ = nullptr;
    QTabWidget *previewRightTabs_ = nullptr;
    SqlEditor *sourceDdlEditor_ = nullptr;
    SqlEditor *targetDdlEditor_ = nullptr;
    SqlEditor *splitDdlEditor_ = nullptr;
    QPlainTextEdit *previewNotesView_ = nullptr;
    bool updatingDdlProgrammatically_ = false;
    SqlEditor *previewSelectEditor_ = nullptr;
    SqlEditor *previewInsertEditor_ = nullptr;
    QTableView *mappingTableView_ = nullptr;
    ColumnMappingModel *mappingModel_ = nullptr;

    QFrame *aiPanel_ = nullptr;
    quesail::ui::Button *previewAiToolsButton_ = nullptr;
    quesail::ui::Button *previewMoreToolsButton_ = nullptr;
    quesail::ui::Button *toggleAiPanelButton_ = nullptr;
    QLabel *aiConfidenceBadge_ = nullptr;
    QLabel *aiRisksLabel_ = nullptr;
    quesail::ui::CheckBox *aiAutoRetryCheck_ = nullptr;
    quesail::ui::NumberInput *aiMaxRoundsInput_ = nullptr;
    QTableView *aiChangesTableView_ = nullptr;
    AiChangesModel *aiChangesModel_ = nullptr;
    quesail::ui::Button *applyAiChangesButton_ = nullptr;
    quesail::ui::Button *copyAiSqlButton_ = nullptr;
    quesail::ui::Button *exportAiSqlButton_ = nullptr;
    QPointer<quesail::AiCompletion> activeAiCompletion_;
    quesail::AiConversionSuggestion currentAiSuggestion_;
    QHash<QString, quesail::AiConversionSuggestion> aiSuggestionsByKey_;
    QString currentAiSuggestionKey_;

    quesail::ui::Button *exportAllSqlButton_ = nullptr;
    quesail::ui::PushButton *toExecuteButton_ = nullptr;

    // Page 4: Execution Monitor
    quesail::ui::NumberInput *batchSizeInput_ = nullptr;
    quesail::ui::NumberInput *workerThreadsInput_ = nullptr;
    quesail::ui::CheckBox *chunkTxCheck_ = nullptr;
    quesail::ui::CheckBox *continueOnErrorCheck_ = nullptr;
    quesail::ui::NumberInput *rateRowsInput_ = nullptr;
    quesail::ui::NumberInput *rateMbInput_ = nullptr;
    quesail::ui::NumberInput *sampleVerifyRowsInput_ = nullptr;
    quesail::ui::TextInput *webhookUrlInput_ = nullptr;
    quesail::ui::CheckBox *notifyCompleteCheck_ = nullptr;
    quesail::ui::CheckBox *notifyFailureCheck_ = nullptr;
    quesail::ui::CheckBox *notifyPauseCheck_ = nullptr;
    quesail::desktop::DataTransferScalePanel *scalePanel_ = nullptr;
    QLabel *currentStepLabel_ = nullptr;
    QLabel *kpiActiveThreadsLabel_ = nullptr;
    QLabel *kpiElapsedEtaLabel_ = nullptr;
    QProgressBar *totalProgressBar_ = nullptr;
    QProgressBar *s4ProgressBar_ = nullptr;
    QProgressBar *s5ProgressBar_ = nullptr;
    QProgressBar *s6ProgressBar_ = nullptr;
    QProgressBar *tableProgressBar_ = nullptr;
    QProgressBar *viewProgressBar_ = nullptr;
    QProgressBar *routineProgressBar_ = nullptr;
    QProgressBar *otherProgressBar_ = nullptr;
    QLabel *kpiRowsLabel_ = nullptr;
    QLabel *kpiCurrentObjLabel_ = nullptr;
    QLabel *kpiSpeedLabel_ = nullptr;
    quesail::ui::Button *liveErrorJumpButton_ = nullptr;
    quesail::ui::Select *remigrateTableSelect_ = nullptr;
    quesail::ui::Button *remigrateTableButton_ = nullptr;
    quesail::ui::PushButton *runMigrationButton_ = nullptr;
    quesail::ui::Button *pauseMigrationButton_ = nullptr;
    quesail::ui::Button *resumeMigrationButton_ = nullptr;
    quesail::ui::Button *stopButton_ = nullptr;
    quesail::ui::Button *toggleLogButton_ = nullptr;
    QTabWidget *execBottomTabs_ = nullptr;
    quesail::ui::Select *liveStatusFilter_ = nullptr;
    quesail::ui::TextInput *liveSearchInput_ = nullptr;
    QTableView *liveObjectTableView_ = nullptr;
    ReportObjectModel *liveObjectModel_ = nullptr;
    quesail::ui::Select *logStepFilter_ = nullptr;
    quesail::ui::Select *logLevelFilter_ = nullptr;
    quesail::ui::TextInput *logSearchInput_ = nullptr;
    QPlainTextEdit *execLogView_ = nullptr;

    // Page 5: Results, Pending Queue, Post-Verification & Reports
    QLabel *sumSuccessBadge_ = nullptr;
    QLabel *sumFailedBadge_ = nullptr;
    QLabel *sumWarningBadge_ = nullptr;
    QLabel *sumSkippedBadge_ = nullptr;
    QLabel *sumRowsBadge_ = nullptr;
    QLabel *sumElapsedBadge_ = nullptr;
    QLabel *sumStorageBadge_ = nullptr;
    quesail::ui::Button *openSummaryReportButton_ = nullptr;
    QWidget *stepElapsedStrip_ = nullptr;
    QHBoxLayout *stepElapsedLayout_ = nullptr;
    QWidget *errorCategoryStrip_ = nullptr;
    QHBoxLayout *errorCategoryLayout_ = nullptr;
    QList<QLabel *> dynamicSummaryBadges_;
    QTabWidget *resultSubTabs_ = nullptr;

    quesail::ui::Select *pendingCategoryFilter_ = nullptr;
    quesail::ui::Select *pendingKindFilter_ = nullptr;
    quesail::ui::TextInput *pendingSearchInput_ = nullptr;
    QTableView *pendingErrorTableView_ = nullptr;
    ErrorQueueModel *pendingErrorModel_ = nullptr;
    quesail::ui::Button *exportFailedSqlButton_ = nullptr;
    quesail::ui::Button *rollbackMigrationButton_ = nullptr;
    quesail::ui::Button *batchRetryButton_ = nullptr;
    quesail::ui::Button *markResolvedButton_ = nullptr;
    QPlainTextEdit *pendingRawErrorView_ = nullptr;
    QTabWidget *pendingReferenceSqlTabs_ = nullptr;
    SqlEditor *pendingFailedSqlView_ = nullptr;
    SqlEditor *pendingSourceDdlView_ = nullptr;
    SqlEditor *pendingFixDdlEditor_ = nullptr;
    quesail::ui::Button *copyPendingSqlButton_ = nullptr;
    quesail::ui::Button *copyPendingDiagnosticButton_ = nullptr;
    quesail::ui::Button *exportSingleFailedSqlButton_ = nullptr;
    quesail::ui::Button *savePendingFixButton_ = nullptr;
    quesail::ui::Button *aiFixPendingButton_ = nullptr;
    quesail::ui::Button *retrySingleButton_ = nullptr;

    quesail::ui::Button *runVerifyButton_ = nullptr;
    quesail::ui::Button *aiVerifyAttributionButton_ = nullptr;
    QTabWidget *verifySubTabs_ = nullptr;
    QTableView *verifyObjectCountTable_ = nullptr;
    QTableView *verifyRowCountTable_ = nullptr;
    QTableView *verifyRoutineTable_ = nullptr;
    QTableView *verifySampleTable_ = nullptr;
    QPlainTextEdit *verifySampleDetailView_ = nullptr;
    quesail::ui::Button *copySampleDiffButton_ = nullptr;
    quesail::ui::Button *exportSingleSampleDiffButton_ = nullptr;
    quesail::ui::Button *exportAllSampleDiffButton_ = nullptr;
    QTableView *verifyFkTable_ = nullptr;
    VerificationTableModel *verifyObjectCountModel_ = nullptr;
    VerificationTableModel *verifyRowCountModel_ = nullptr;
    VerificationTableModel *verifyRoutineModel_ = nullptr;
    VerificationTableModel *verifySampleModel_ = nullptr;
    VerificationTableModel *verifyFkModel_ = nullptr;
    quesail::ui::Button *jumpInvalidFixButton_ = nullptr;

    quesail::ui::Select *reportKindFilter_ = nullptr;
    quesail::ui::Select *reportStatusFilter_ = nullptr;
    quesail::ui::TextInput *reportSearchInput_ = nullptr;
    QTableView *reportTableView_ = nullptr;
    QPlainTextEdit *reportObjectDetailView_ = nullptr;
    ReportObjectModel *reportModel_ = nullptr;
    quesail::ui::Button *reportJumpErrorButton_ = nullptr;
    quesail::ui::Button *reportResolveWarningButton_ = nullptr;
    quesail::ui::Button *copyReportDiagnosticButton_ = nullptr;
    quesail::ui::Button *exportReportSingleErrorButton_ = nullptr;
    quesail::ui::Button *generateAiReportButton_ = nullptr;
    quesail::ui::Button *exportReportButton_ = nullptr;
    MigrationReportDashboard *reportDashboard_ = nullptr;

    // Runtime & State
    quesail::DataTransferMode preferredTransferMode_ = quesail::DataTransferMode::SchemaAndData;
    bool busy_ = false;
    bool externalBusy_ = false;
    quesail::Cancellation activeCancel_;
    std::shared_ptr<std::atomic_bool> activePause_;
    QPointer<QThread> activeThread_;
    quesail::Cancellation schemaDiscoveryCancel_;
    QPointer<QThread> schemaDiscoveryThread_;
    quint64 schemaDiscoveryGeneration_ = 0;
    bool schemaAutoLoadScheduled_ = false;
    SchemaDiscoveryScope pendingAutoLoadScope_ = SchemaDiscoveryScope::Both;
    QPointer<QThread> webhookThread_;

    quesail::SourceDatabasePortrait currentPortrait_;
    quesail::TargetDatabasePortrait currentTargetPortrait_;
    quesail::MigrationStrategy currentStrategy_;
    QVector<quesail::PreCheckItem> currentPreChecks_;
    quesail::MigrationTaskPlan currentPlan_;
    quesail::MigrationCheckpoint currentCheckpoint_;
    quesail::MigrationTaskReport lastReport_;
    quesail::MigrationTaskRecord currentTask_;
    quesail::MigrationTaskMemory currentMemory_;
    quesail::MigrationDialectKnowledgeBase knowledgeBase_;
    QVector<quesail::MigrationTaskRecord> savedTasks_;
    QVector<quesail::MigrationTaskLogEntry> currentTaskLogs_;
    std::optional<quesail::ConnectionProfile> lastSourceProfile_;
    std::optional<quesail::ConnectionProfile> lastTargetProfile_;
};
