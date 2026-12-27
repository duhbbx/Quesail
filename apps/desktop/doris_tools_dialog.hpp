// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "chrome_buttons.hpp"
#include "quesail/cancellation.hpp"
#include "quesail/doris_dba.hpp"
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

class DorisGovernancePage;
class DorisIngestPage;
class DorisLayoutPage;
class DorisMvPage;
class DorisProfilePage;
class DorisStoragePage;
class DorisStreamLoadPage;
class OlapLoadJobMonitorWidget;
class OlapPartitionSkewWidget;
class Select;

class DorisToolsDialog final : public Dialog {
public:
    explicit DorisToolsDialog(const ConnectionProfile &profile, QWidget *parent = nullptr);
    ~DorisToolsDialog() override;

    void switchToPage(int index);
    int currentPageIndex() const;
    QString consoleText() const;
    void refreshThemeStyles();

    bool isStarRocksMode() const;
    QString engineBadgeText() const;

    void setLoadCancelValues(const QString &dbName, const QString &label);
    void setRoutineLoadFormValues(const QString &dbName, const QString &jobName);
    void setReplicaRepairFormValues(const QString &dbName,
                                    const QString &tableName,
                                    const QString &partitions = {});
    void setReplicaStatusFormValues(qint64 tabletId, qint64 backendId, const QString &status);
    void setKillConnectionId(qint64 connectionId, bool queryOnly = false);

    void previewFrontendsSql();
    void previewBackendsSql();
    void previewComputeNodesSql();
    void previewCancelLoadSql();
    void previewRoutineLoadActionSql(DorisRoutineLoadAction action);
    void previewRepairTableSql();
    void previewSetReplicaStatusSql();
    void previewKillSql();
    DorisStreamLoadPage *streamLoadPage() const { return streamLoadPage_; }
    DorisLayoutPage *layoutPage() const { return layoutPage_; }
    DorisMvPage *mvPage() const { return mvPage_; }
    DorisStoragePage *storagePage() const { return storagePage_; }
    DorisProfilePage *profilePage() const { return profilePage_; }
    DorisIngestPage *ingestPage() const { return ingestPage_; }
    DorisGovernancePage *governancePage() const { return governancePage_; }
    void previewStreamLoadCurl();

private:
    void buildUi();
    QWidget *buildHeaderCard();
    QWidget *buildClusterNodesPage();
    QWidget *buildLoadJobsPage();
    QWidget *buildReplicaHealthPage();
    QWidget *buildCompactionAndKillPage();
    QWidget *buildStreamLoadPage();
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
                     std::function<void(const Cancellation &, QPointer<DorisToolsDialog>)> task);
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
    void onRefreshFrontends();
    void onRefreshBackends();
    void onRefreshComputeNodes();
    void onRefreshBrokers();

    void onPreviewLoadSql();
    void onLoadJobs();
    void onCancelLoad();
    void onPreviewRoutineLoadSql();
    void onLoadRoutineJobs();
    void onExecuteRoutineLoadAction(DorisRoutineLoadAction action);

    void onPreviewReplicaStatusSql();
    void onLoadReplicaStatus();
    void onPreviewShowDataSql();
    void onLoadDataSizes();
    void onExecuteRepairTable();
    void onExecuteSetReplicaStatus();

    void onPreviewCompactionsProcSql();
    void onLoadCompactionsProc();
    void onPreviewTabletsSql();
    void onLoadTablets();
    void onLoadProcesslist();
    void onExecuteKill();
    void onPreviewResourceGroupsSql();
    void onLoadResourceGroups();

    void populateFrontendsTable(const QVector<DorisFrontendInfo> &items);
    void populateBackendsTable(const QVector<DorisBackendInfo> &items);
    void populateComputeNodesTable(const QVector<DorisComputeNodeInfo> &items);
    void populateBrokersTable(const QVector<DorisBrokerInfo> &items);
    void populateLoadJobsTable(const QVector<DorisLoadJobInfo> &items);
    void populateRoutineLoadsTable(const QVector<DorisRoutineLoadInfo> &items);
    void populateReplicaStatusTable(const QVector<DorisReplicaStatusInfo> &items);
    void populateDataSizeTable(const QVector<DorisDataSizeInfo> &items);
    void populateCompactionsTable(const QVector<DorisCompactionInfo> &items);
    void populateProcesslistTable(const QVector<DorisProcessInfo> &items);
    void populateResourceGroupsTable(const QVector<DorisResourceGroupInfo> &items);

    ConnectionProfile profile_;
    Cancellation activeCancel_;
    QPointer<QThread> activeThread_;
    bool busy_ = false;
    bool starRocksMode_ = false;

    QVector<QFrame *> cards_;

    // Header
    QLabel *engineBadge_ = nullptr;
    QLabel *statusBadge_ = nullptr;
    PushButton *refreshStatusBtn_ = nullptr;

    // Navigation & pages
    CategoryList *sidebar_ = nullptr;
    QStackedWidget *pages_ = nullptr;

    // Page 0: Cluster Nodes & Disks
    QTableWidget *frontendTable_ = nullptr;
    QTableWidget *backendTable_ = nullptr;
    QFrame *computeCard_ = nullptr;
    QTableWidget *computeTable_ = nullptr;
    QTableWidget *brokerTable_ = nullptr;
    PushButton *feRefreshBtn_ = nullptr;
    PushButton *beRefreshBtn_ = nullptr;
    PushButton *cnRefreshBtn_ = nullptr;
    PushButton *brokerRefreshBtn_ = nullptr;

    // Page 1: Load Job Monitoring
    TextInput *loadDbInput_ = nullptr;
    Select *loadStateSelect_ = nullptr;
    TextInput *loadLabelFilterInput_ = nullptr;
    NumberInput *loadLimitSpin_ = nullptr;
    QTableWidget *loadTable_ = nullptr;
    QVector<DorisLoadJobInfo> loadEntries_;
    TextInput *cancelLoadDbInput_ = nullptr;
    TextInput *cancelLoadLabelInput_ = nullptr;
    PushButton *loadRefreshBtn_ = nullptr;
    PushButton *cancelLoadBtn_ = nullptr;

    TextInput *rlDbInput_ = nullptr;
    TextInput *rlJobInput_ = nullptr;
    CheckBox *rlIncludeAllCheck_ = nullptr;
    QTableWidget *rlTable_ = nullptr;
    QVector<DorisRoutineLoadInfo> routineEntries_;
    TextInput *rlActionDbInput_ = nullptr;
    TextInput *rlActionJobInput_ = nullptr;
    PushButton *rlRefreshBtn_ = nullptr;
    PushButton *rlPauseBtn_ = nullptr;
    PushButton *rlResumeBtn_ = nullptr;
    PushButton *rlStopBtn_ = nullptr;

    // Page 2: Replica & Bucket Health
    TextInput *replicaDbInput_ = nullptr;
    TextInput *replicaTableInput_ = nullptr;
    TextInput *replicaPartitionInput_ = nullptr;
    CheckBox *replicaUnhealthyCheck_ = nullptr;
    QTableWidget *replicaTable_ = nullptr;
    QVector<DorisReplicaStatusInfo> replicaEntries_;
    PushButton *replicaLoadBtn_ = nullptr;

    TextInput *dataDbInput_ = nullptr;
    TextInput *dataTableInput_ = nullptr;
    QTableWidget *dataTable_ = nullptr;
    QLabel *dataSummaryLabel_ = nullptr;
    PushButton *dataLoadBtn_ = nullptr;

    TextInput *repairDbInput_ = nullptr;
    TextInput *repairTableInput_ = nullptr;
    TextInput *repairPartitionsInput_ = nullptr;
    PushButton *repairExecBtn_ = nullptr;

    TextInput *setReplicaTabletInput_ = nullptr;
    TextInput *setReplicaBackendInput_ = nullptr;
    Select *setReplicaStatusSelect_ = nullptr;
    PushButton *setReplicaExecBtn_ = nullptr;

    // Page 3: Compaction & Query Kill
    TextInput *tabletDbInput_ = nullptr;
    TextInput *tabletTableInput_ = nullptr;
    NumberInput *tabletLimitSpin_ = nullptr;
    QTableWidget *compactionTable_ = nullptr;
    PushButton *compactionProcBtn_ = nullptr;
    PushButton *tabletsLoadBtn_ = nullptr;

    QTableWidget *processTable_ = nullptr;
    QVector<DorisProcessInfo> processEntries_;
    TextInput *killIdInput_ = nullptr;
    CheckBox *killQueryOnlyCheck_ = nullptr;
    PushButton *procLoadBtn_ = nullptr;
    PushButton *killExecBtn_ = nullptr;

    CheckBox *rgAllCheck_ = nullptr;
    QTableWidget *rgTable_ = nullptr;
    PushButton *rgLoadBtn_ = nullptr;
    DorisStreamLoadPage *streamLoadPage_ = nullptr;
    DorisLayoutPage *layoutPage_ = nullptr;
    DorisMvPage *mvPage_ = nullptr;
    DorisStoragePage *storagePage_ = nullptr;
    DorisProfilePage *profilePage_ = nullptr;
    DorisIngestPage *ingestPage_ = nullptr;
    DorisGovernancePage *governancePage_ = nullptr;
    OlapLoadJobMonitorWidget *jobMonitor_ = nullptr;
    OlapPartitionSkewWidget *skewWidget_ = nullptr;

    // Console & Footer
    MultiLineInput *consoleOutput_ = nullptr;
    SingleLineStatusLabel *footerStatus_ = nullptr;
    PushButton *cancelBtn_ = nullptr;
    PushButton *closeBtn_ = nullptr;
};

} // namespace quesail::ui
