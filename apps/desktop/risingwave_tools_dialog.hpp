// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "chrome_buttons.hpp"
#include "quesail/cancellation.hpp"
#include "quesail/risingwave_dba.hpp"
#include "quesail/types.hpp"

#include <QPointer>
#include <QVector>
#include <functional>

class QFrame;
class QLabel;
class QStackedWidget;
class QTableWidget;
class QThread;
class QWidget;

namespace quesail::ui {

class Select;

class RisingWaveToolsDialog final : public Dialog {
public:
    explicit RisingWaveToolsDialog(const ConnectionProfile &profile,
                                   QWidget *parent = nullptr,
                                   int initialTab = 0,
                                   const QString &initialObject = {});
    ~RisingWaveToolsDialog() override;

    void switchToPage(int index);
    int currentPageIndex() const;
    QString consoleText() const;
    void refreshThemeStyles();

    // Form helpers / test hooks
    void setSourceFormValues(const QString &schema,
                             const QString &name,
                             const QString &connector,
                             const QString &format,
                             const QString &encode,
                             const QString &endpoint,
                             const QString &topicOrTable,
                             const QString &watermarkColumn = {},
                             const QString &watermarkDelay = {});
    void setSinkFormValues(const QString &schema,
                           const QString &name,
                           const QString &fromObject,
                           const QString &connector,
                           const QString &sinkType,
                           const QString &primaryKey = {},
                           const QString &endpoint = {},
                           const QString &target = {});
    void setMvFormValues(const QString &schema,
                         const QString &name,
                         const QString &sourceObject,
                         const QString &timeColumn,
                         RisingWaveWindowKind windowKind,
                         const QString &windowSize,
                         const QString &slideInterval = {},
                         const QString &groupByColumns = {},
                         const QString &aggregations = {});
    void setParallelismFormValues(const QString &objectKind,
                                  const QString &schema,
                                  const QString &objectName,
                                  const QString &mode,
                                  int fixedValue = 4);

    // SQL preview actions
    void previewCatalogSql();
    void previewLineageSql();
    void previewSourceSql();
    void previewSinkSql();
    void previewMvSql();
    void previewJobsSql();
    void previewCancelJobSql();
    void previewFragmentsSql();
    void previewParallelismSql();
    void previewWorkersSql();
    void previewInternalTablesSql();
    void previewParametersSql();
    void previewAlterParamSql();
    void previewSessionsSql();

private:
    void buildUi();
    QWidget *buildHeaderCard();
    QWidget *buildCatalogAndLineagePage();
    QWidget *buildWizardsPage();
    QWidget *buildParallelismAndJobsPage();
    QWidget *buildClusterAndParamsPage();
    QWidget *buildConsoleCard();
    QWidget *buildFooterBar();
    QWidget *wrapInScrollPage(QWidget *content);
    QFrame *makeCard(QWidget *parent);
    QTableWidget *makeStyledTable(const QStringList &headers,
                                  const QVector<int> &widths,
                                  const QString &objectName,
                                  QWidget *parent);

    void appendConsole(const QString &text);
    void setStatusMessage(const QString &text, const QString &tone = {});
    void setHeaderBadge(const QString &text, const QString &kind);
    void setBusy(bool busy, const QString &message = {});
    void cancelActiveTask();
    void startWorker(const QString &taskLabel,
                     std::function<void(const Cancellation &, QPointer<RisingWaveToolsDialog>)> task);
    void finishWorkerWithError(const QString &error);
    void runFetchSql(const QString &taskLabel,
                     const QString &title,
                     const QString &sql,
                     int maxRows,
                     std::function<void(const QueryResult &)> onSuccess);
    void previewSqlText(const QString &title, const QString &sql, const QString &statusMsg);

    RisingWaveSourceOptions currentSourceOptions() const;
    RisingWaveSinkOptions currentSinkOptions() const;
    RisingWaveMvOptions currentMvOptions() const;

    // Live actions
    void onRefreshCatalog();
    void onLoadLineage();
    void onLoadSourceStatuses();
    void onExecuteWizardSql(const QString &title, const QString &sql);
    void onLoadJobs();
    void onCancelJob();
    void onLoadFragments();
    void onLoadActors();
    void onApplyParallelism();
    void onLoadWorkersOrClusters();
    void onLoadInternalTables();
    void onLoadParameters();
    void onApplyParameter();
    void onRunClusterAction(const QString &title, const QString &sql);
    void onLoadSessions();

    void populateCatalogTable(const QVector<RisingWaveCatalogEntry> &items);
    void populateLineageView(const RisingWaveLineageGraph &graph);
    void populateJobsTable(const QVector<RisingWaveDdlJobEntry> &items);
    void populateFragmentsTable(const QVector<RisingWaveFragmentEntry> &items);
    void populateActorsTable(const QVector<RisingWaveActorEntry> &items);
    void populateWorkersTable(const QVector<RisingWaveWorkerNodeEntry> &items);
    void populateMzClustersTable(const QVector<MaterializeClusterEntry> &items);
    void populateMzReplicasTable(const QVector<MaterializeReplicaEntry> &items);
    void populateMzSourceStatusesTable(const QVector<MaterializeSourceStatusEntry> &items);
    void populateInternalTablesTable(const QVector<RisingWaveInternalTableEntry> &items);
    void populateParametersTable(const QVector<RisingWaveParameterEntry> &items);
    void populateSessionsTable(const QVector<RisingWaveSessionEntry> &items);

    ConnectionProfile profile_;
    bool isMaterialize_ = false;
    QString initialObject_;
    Cancellation activeCancel_;
    QPointer<QThread> activeThread_;
    bool busy_ = false;
    QVector<QFrame *> cards_;
    QVector<PushButton *> busyButtons_;

    // Header
    QLabel *engineBadge_ = nullptr;
    QLabel *statusBadge_ = nullptr;
    PushButton *refreshHeaderBtn_ = nullptr;

    // Nav & pages
    CategoryList *sidebar_ = nullptr;
    QStackedWidget *pages_ = nullptr;

    // Page 0: Catalog & Lineage
    Select *catalogKindSelect_ = nullptr;
    TextInput *catalogSchemaInput_ = nullptr;
    QTableWidget *catalogTable_ = nullptr;
    TextInput *lineageFocusInput_ = nullptr;
    QLabel *lineageSummaryLabel_ = nullptr;
    QTableWidget *lineageTable_ = nullptr;
    MultiLineInput *mermaidOutput_ = nullptr;
    QTableWidget *mzSourceStatusTable_ = nullptr;

    // Page 1: Wizards
    TextInput *srcSchemaInput_ = nullptr;
    TextInput *srcNameInput_ = nullptr;
    Select *srcConnectorSelect_ = nullptr;
    Select *srcFormatSelect_ = nullptr;
    Select *srcEncodeSelect_ = nullptr;
    TextInput *srcEndpointInput_ = nullptr;
    TextInput *srcTopicInput_ = nullptr;
    TextInput *srcDbInput_ = nullptr;
    TextInput *srcUserInput_ = nullptr;
    TextInput *srcRegionInput_ = nullptr;
    TextInput *srcColumnsInput_ = nullptr;
    TextInput *srcWatermarkColInput_ = nullptr;
    TextInput *srcWatermarkDelayInput_ = nullptr;

    TextInput *sinkSchemaInput_ = nullptr;
    TextInput *sinkNameInput_ = nullptr;
    TextInput *sinkFromInput_ = nullptr;
    Select *sinkConnectorSelect_ = nullptr;
    Select *sinkTypeSelect_ = nullptr;
    TextInput *sinkPkInput_ = nullptr;
    TextInput *sinkEndpointInput_ = nullptr;
    TextInput *sinkTargetInput_ = nullptr;
    TextInput *sinkDbInput_ = nullptr;
    TextInput *sinkUserInput_ = nullptr;

    TextInput *mvSchemaInput_ = nullptr;
    TextInput *mvNameInput_ = nullptr;
    TextInput *mvSourceInput_ = nullptr;
    TextInput *mvTimeColInput_ = nullptr;
    Select *mvWindowSelect_ = nullptr;
    TextInput *mvWindowSizeInput_ = nullptr;
    TextInput *mvSlideInput_ = nullptr;
    TextInput *mvGroupByInput_ = nullptr;
    TextInput *mvAggInput_ = nullptr;

    // Page 2: Parallelism & Jobs
    QTableWidget *jobsTable_ = nullptr;
    TextInput *cancelJobIdInput_ = nullptr;
    TextInput *fragmentFilterInput_ = nullptr;
    QTableWidget *fragmentsTable_ = nullptr;
    NumberInput *actorFragmentIdSpin_ = nullptr;
    QTableWidget *actorsTable_ = nullptr;
    Select *parKindSelect_ = nullptr;
    TextInput *parSchemaInput_ = nullptr;
    TextInput *parNameInput_ = nullptr;
    Select *parModeSelect_ = nullptr;
    NumberInput *parFixedSpin_ = nullptr;

    // Page 3: Cluster, State & Params
    QTableWidget *workersTable_ = nullptr;
    QTableWidget *mzClustersTable_ = nullptr;
    QTableWidget *mzReplicasTable_ = nullptr;
    TextInput *internalFilterInput_ = nullptr;
    QTableWidget *internalTablesTable_ = nullptr;
    QTableWidget *paramsTable_ = nullptr;
    TextInput *paramKeyInput_ = nullptr;
    TextInput *paramValueInput_ = nullptr;
    CheckBox *sessionsActiveCheck_ = nullptr;
    QTableWidget *sessionsTable_ = nullptr;

    // Console & Footer
    MultiLineInput *consoleOutput_ = nullptr;
    SingleLineStatusLabel *footerStatus_ = nullptr;
    PushButton *cancelBtn_ = nullptr;
    PushButton *closeBtn_ = nullptr;
};

} // namespace quesail::ui
