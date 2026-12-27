// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "chrome_buttons.hpp"
#include "quesail/cancellation.hpp"
#include "quesail/cloud_dw_dba.hpp"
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

class DistributedPlanViewerWidget;
class LakehouseDdlDecompilerWidget;
class Select;

class CloudDwToolsDialog final : public Dialog {
public:
    explicit CloudDwToolsDialog(const ConnectionProfile &profile, QWidget *parent = nullptr);
    ~CloudDwToolsDialog() override;

    void switchToPage(int index);
    int currentPageIndex() const;
    QString consoleText() const;
    void refreshThemeStyles();

    CloudDwDbaEngine engine() const { return engine_; }

    void setRegion(const QString &region);
    void setCancelSessionId(const QString &pidOrJobId);
    void setMaintenanceTarget(const QString &schema, const QString &table);
    void setExportFormValues(const QString &schema,
                             const QString &table,
                             const QString &targetUri,
                             const QString &format = QStringLiteral("PARQUET"));
    void setTableGroupFormValues(const QString &action,
                                 const QString &groupName,
                                 int shardCount = 40,
                                 const QString &schema = {},
                                 const QString &table = {});

    void previewJobCostSql();
    void previewTableStorageSql();
    void previewLocksSql();
    void previewCancelSessionSql();
    void previewVacuumSql();
    void previewAnalyzeSql();
    void previewExportSql();
    void previewMaterializedViewSql();
    void previewTableGroupSql();

private:
    void buildUi();
    QWidget *buildHeaderCard();
    QWidget *buildJobCostPage();
    QWidget *buildStoragePage();
    QWidget *buildLocksAndSessionsPage();
    QWidget *buildMaintenancePage();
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
                     std::function<void(const Cancellation &, QPointer<CloudDwToolsDialog>)> task);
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

    void onRefreshStatus();
    void onLoadJobCost();
    void onLoadTableStorage();
    void onLoadLocksAndSessions();
    void onFillCancelFromSelected();
    void onExecuteCancelSession();
    void onExecuteVacuum();
    void onExecuteAnalyze();
    void onExecuteRefreshMv();

    void populateJobCostTable(const QVector<CloudDwDbaJobCostInfo> &items);
    void populateStorageTable(const QVector<CloudDwDbaTableStorageInfo> &items);
    void populateLocksTable(const QVector<CloudDwDbaLockSessionInfo> &items);

    ConnectionProfile profile_;
    CloudDwDbaEngine engine_ = CloudDwDbaEngine::BigQuery;
    Cancellation activeCancel_;
    QPointer<QThread> activeThread_;
    bool busy_ = false;

    QVector<QFrame *> cards_;

    // Header
    QLabel *engineBadge_ = nullptr;
    QLabel *statusBadge_ = nullptr;
    PushButton *refreshStatusBtn_ = nullptr;

    // Navigation & pages
    CategoryList *sidebar_ = nullptr;
    QStackedWidget *pages_ = nullptr;

    // Page 0: Jobs, Slot & Scan Cost
    TextInput *jobRegionInput_ = nullptr;
    NumberInput *jobHoursSpin_ = nullptr;
    DecimalInput *jobMinDurSpin_ = nullptr;
    NumberInput *jobLimitSpin_ = nullptr;
    QTableWidget *jobCostTable_ = nullptr;
    PushButton *jobLoadBtn_ = nullptr;

    // Page 1: Storage, Shards & Bloat
    TextInput *storageRegionInput_ = nullptr;
    TextInput *storageSchemaInput_ = nullptr;
    TextInput *storageTableInput_ = nullptr;
    NumberInput *storageLimitSpin_ = nullptr;
    QTableWidget *storageTable_ = nullptr;
    PushButton *storageLoadBtn_ = nullptr;

    // Page 2: Locks, Waits & Active Sessions
    TextInput *lockRegionInput_ = nullptr;
    NumberInput *lockLimitSpin_ = nullptr;
    QTableWidget *locksTable_ = nullptr;
    QVector<CloudDwDbaLockSessionInfo> lockEntries_;
    PushButton *locksLoadBtn_ = nullptr;
    TextInput *cancelSessionInput_ = nullptr;
    PushButton *cancelSessionExecBtn_ = nullptr;

    // Page 3: Maintenance, Materialized Views & Export Wizard
    TextInput *maintSchemaInput_ = nullptr;
    TextInput *maintTableInput_ = nullptr;
    Select *vacuumModeSelect_ = nullptr;
    PushButton *vacuumExecBtn_ = nullptr;
    PushButton *analyzeExecBtn_ = nullptr;
    TextInput *mvSchemaInput_ = nullptr;
    TextInput *mvNameInput_ = nullptr;
    PushButton *mvExecBtn_ = nullptr;
    TextInput *exportSchemaInput_ = nullptr;
    TextInput *exportTableInput_ = nullptr;
    TextInput *exportUriInput_ = nullptr;
    Select *exportFormatSelect_ = nullptr;
    Select *tgActionSelect_ = nullptr;
    TextInput *tgNameInput_ = nullptr;
    NumberInput *tgShardSpin_ = nullptr;
    TextInput *tgSchemaInput_ = nullptr;
    TextInput *tgTableInput_ = nullptr;

    // Console & Footer
    MultiLineInput *consoleOutput_ = nullptr;
    SingleLineStatusLabel *footerStatus_ = nullptr;
    PushButton *cancelBtn_ = nullptr;
    PushButton *closeBtn_ = nullptr;
    DistributedPlanViewerWidget *distPlanViewer_ = nullptr;
    LakehouseDdlDecompilerWidget *ddlDecompiler_ = nullptr;
};

} // namespace quesail::ui
