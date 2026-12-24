// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "chrome_buttons.hpp"
#include "quesail/cancellation.hpp"
#include "quesail/snowflake_dba.hpp"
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

class SnowflakeToolsDialog final : public Dialog {
public:
    explicit SnowflakeToolsDialog(const ConnectionProfile &profile, QWidget *parent = nullptr);
    ~SnowflakeToolsDialog() override;

    void switchToPage(int index);
    int currentPageIndex() const;
    QString consoleText() const;
    void refreshThemeStyles();

    void setAlterWarehouseFormValues(const QString &warehouseName,
                                     const QString &size,
                                     bool ifExists = false);
    void setCancelQueryId(const QString &queryId);
    void setTimeTravelFormValues(const QString &database,
                                 const QString &schema,
                                 const QString &tableName,
                                 const QString &mode,
                                 const QString &value);
    void setUndropFormValues(const QString &objectType,
                             const QString &database,
                             const QString &schema,
                             const QString &objectName);
    void setCloneFormValues(const QString &objectType,
                            const QString &targetDb,
                            const QString &targetSchema,
                            const QString &targetName,
                            const QString &sourceDb,
                            const QString &sourceSchema,
                            const QString &sourceName,
                            const QString &ttMode = {},
                            const QString &ttValue = {});
    void setAlterTaskFormValues(const QString &database,
                                const QString &schema,
                                const QString &taskName);

    void previewWarehousesSql();
    void previewMeteringSql();
    void previewAlterWarehouseSql(const QString &action);
    void previewQueryHistorySql();
    void previewCancelQuerySql();
    void previewTimeTravelSelectSql();
    void previewUndropSql();
    void previewCloneSql();
    void previewStagesSql();
    void previewPipesSql();
    void previewTasksSql();
    void previewAlterTaskSql(const QString &action);

private:
    void buildUi();
    QWidget *buildHeaderCard();
    QWidget *buildWarehousePage();
    QWidget *buildQueryHistoryPage();
    QWidget *buildTimeTravelPage();
    QWidget *buildPipelinePage();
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
                     std::function<void(const Cancellation &, QPointer<SnowflakeToolsDialog>)> task);
    void finishWorkerWithError(const QString &error);
    void runSqlAction(const QString &taskLabel,
                      const QString &sql,
                      const QString &okBadge);
    void runFetchSql(const QString &taskLabel,
                     const QString &sqlComment,
                     const QString &sql,
                     int maxRows,
                     std::function<void(const QueryResult &)> onSuccess);
    void previewSqlText(const QString &comment,
                        const QString &sql,
                        const QString &statusMsg);
    void runPreviewAction(const QString &comment,
                          const QString &statusMsg,
                          const std::function<QString()> &builder);
    void runBuilderAction(const QString &taskLabel,
                          const QString &okBadge,
                          const std::function<QString()> &builder);
    void runBuilderFetch(const QString &taskLabel,
                         const QString &sqlComment,
                         int maxRows,
                         const std::function<QString()> &builder,
                         std::function<void(const QueryResult &)> onSuccess);

    void onRefreshStatus();
    void onLoadWarehouses();
    void onLoadMetering();
    void onExecuteAlterWarehouse(const QString &action);

    void onLoadQueryHistory();
    void onExecuteCancelQuery();

    void onExecuteTimeTravelSelect();
    void onExecuteUndrop();
    void onExecuteClone();

    void onLoadStages();
    void onLoadPipes();
    void onLoadTasks();
    void onExecuteAlterTask(const QString &action);

    void populateWarehousesTable(const QVector<SnowflakeDbaWarehouseInfo> &items);
    void populateMeteringTable(const QVector<SnowflakeDbaMeteringEntry> &items);
    void populateQueryHistoryTable(const QVector<SnowflakeDbaQueryHistoryEntry> &items);
    void populateStagesTable(const QVector<SnowflakeDbaStageInfo> &items);
    void populatePipesTable(const QVector<SnowflakeDbaPipeInfo> &items);
    void populateTasksTable(const QVector<SnowflakeDbaTaskInfo> &items);

    ConnectionProfile profile_;
    Cancellation activeCancel_;
    QPointer<QThread> activeThread_;
    bool busy_ = false;

    QVector<QFrame *> cards_;

    // Header
    QLabel *statusBadge_ = nullptr;
    PushButton *refreshStatusBtn_ = nullptr;

    // Navigation & pages
    CategoryList *sidebar_ = nullptr;
    QStackedWidget *pages_ = nullptr;

    // Page 0: Warehouses & Compute Metering
    TextInput *whLikeInput_ = nullptr;
    QTableWidget *whTable_ = nullptr;
    QVector<SnowflakeDbaWarehouseInfo> whEntries_;
    PushButton *whLoadBtn_ = nullptr;

    TextInput *alterWhNameInput_ = nullptr;
    Select *alterWhSizeSelect_ = nullptr;
    CheckBox *alterWhIfExistsCheck_ = nullptr;
    PushButton *alterWhSuspendBtn_ = nullptr;
    PushButton *alterWhResumeBtn_ = nullptr;
    PushButton *alterWhResizeBtn_ = nullptr;

    TextInput *meterWhInput_ = nullptr;
    NumberInput *meterDaysSpin_ = nullptr;
    NumberInput *meterLimitSpin_ = nullptr;
    QTableWidget *meterTable_ = nullptr;
    PushButton *meterLoadBtn_ = nullptr;

    // Page 1: Query History & Slow SQL
    TextInput *qhWhInput_ = nullptr;
    TextInput *qhUserInput_ = nullptr;
    DecimalInput *qhMinElapsedSpin_ = nullptr;
    NumberInput *qhHoursSpin_ = nullptr;
    NumberInput *qhLimitSpin_ = nullptr;
    QTableWidget *qhTable_ = nullptr;
    QVector<SnowflakeDbaQueryHistoryEntry> qhEntries_;
    PushButton *qhLoadBtn_ = nullptr;

    TextInput *cancelQueryIdInput_ = nullptr;
    PushButton *cancelQueryExecBtn_ = nullptr;

    // Page 2: Time Travel, Undrop & Clone
    TextInput *ttDbInput_ = nullptr;
    TextInput *ttSchemaInput_ = nullptr;
    TextInput *ttTableInput_ = nullptr;
    Select *ttModeSelect_ = nullptr;
    TextInput *ttValueInput_ = nullptr;
    NumberInput *ttLimitSpin_ = nullptr;
    PushButton *ttRunBtn_ = nullptr;

    Select *undropTypeSelect_ = nullptr;
    TextInput *undropDbInput_ = nullptr;
    TextInput *undropSchemaInput_ = nullptr;
    TextInput *undropNameInput_ = nullptr;
    PushButton *undropExecBtn_ = nullptr;

    Select *cloneTypeSelect_ = nullptr;
    TextInput *cloneTargetDbInput_ = nullptr;
    TextInput *cloneTargetSchemaInput_ = nullptr;
    TextInput *cloneTargetNameInput_ = nullptr;
    TextInput *cloneSourceDbInput_ = nullptr;
    TextInput *cloneSourceSchemaInput_ = nullptr;
    TextInput *cloneSourceNameInput_ = nullptr;
    Select *cloneTtModeSelect_ = nullptr;
    TextInput *cloneTtValueInput_ = nullptr;
    PushButton *cloneExecBtn_ = nullptr;

    // Page 3: Stage / Snowpipe / Task
    TextInput *pipeDbInput_ = nullptr;
    TextInput *pipeSchemaInput_ = nullptr;
    QTableWidget *stagesTable_ = nullptr;
    PushButton *stagesLoadBtn_ = nullptr;
    QTableWidget *pipesTable_ = nullptr;
    PushButton *pipesLoadBtn_ = nullptr;

    QTableWidget *tasksTable_ = nullptr;
    QVector<SnowflakeDbaTaskInfo> taskEntries_;
    PushButton *tasksLoadBtn_ = nullptr;
    TextInput *taskDbInput_ = nullptr;
    TextInput *taskSchemaInput_ = nullptr;
    TextInput *taskNameInput_ = nullptr;
    PushButton *taskResumeBtn_ = nullptr;
    PushButton *taskSuspendBtn_ = nullptr;

    // Console & Footer
    MultiLineInput *consoleOutput_ = nullptr;
    SingleLineStatusLabel *footerStatus_ = nullptr;
    PushButton *cancelBtn_ = nullptr;
    PushButton *closeBtn_ = nullptr;
};

} // namespace quesail::ui
