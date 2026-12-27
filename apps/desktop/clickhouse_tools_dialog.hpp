// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "chrome_buttons.hpp"
#include "quesail/cancellation.hpp"
#include "quesail/clickhouse_dba.hpp"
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

class OlapLoadJobMonitorWidget;
class OlapPartitionSkewWidget;
class Select;

class ClickHouseToolsDialog final : public Dialog {
public:
    explicit ClickHouseToolsDialog(const ConnectionProfile &profile, QWidget *parent = nullptr);
    ~ClickHouseToolsDialog() override;

    void switchToPage(int index);
    int currentPageIndex() const;
    QString consoleText() const;
    void refreshThemeStyles();

    void setPartitionFormValues(const QString &database,
                                const QString &table,
                                const QString &partitionId,
                                bool final = true);
    void setKillMutationFormValues(const QString &database,
                                   const QString &table,
                                   const QString &mutationId);
    void setKillQueryFormValues(const QString &queryId, bool sync = false);

    void previewPartsSummarySql();
    void previewPartitionActionSql(const QString &action);
    void previewKillMutationSql();
    void previewReplicasSql();
    void previewQueryLogSql();
    void previewKillQuerySql();

private:
    void buildUi();
    QWidget *buildHeaderCard();
    QWidget *buildPartsPage();
    QWidget *buildMergesAndMutationsPage();
    QWidget *buildReplicasAndStoragePage();
    QWidget *buildQueriesAndProcessesPage();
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
                     std::function<void(const Cancellation &, QPointer<ClickHouseToolsDialog>)> task);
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

    QString buildSelectedPartitionActionSql(const QString &action) const;

    void onRefreshStatus();
    void onLoadPartsSummary();
    void onExecutePartitionAction(const QString &action);

    void onLoadMerges();
    void onLoadMutations();
    void onExecuteKillMutation();

    void onLoadReplicas();
    void onLoadReplicationQueue();
    void onLoadClusters();
    void onLoadDisks();

    void onLoadQueryLog();
    void onLoadProcesses();
    void onExecuteKillQuery();

    void populatePartsTable(const QVector<ClickHousePartSummary> &items);
    void populateMergesTable(const QVector<ClickHouseMergeInfo> &items);
    void populateMutationsTable(const QVector<ClickHouseMutationInfo> &items);
    void populateReplicasTable(const QVector<ClickHouseReplicaInfo> &items);
    void populateReplQueueTable(const QVector<ClickHouseReplicationQueueEntry> &items);
    void populateClustersTable(const QVector<ClickHouseClusterNode> &items);
    void populateDisksTable(const QVector<ClickHouseDiskInfo> &items);
    void populateQueryLogTable(const QVector<ClickHouseQueryLogEntry> &items);
    void populateProcessesTable(const QVector<ClickHouseProcessInfo> &items);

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

    // Page 0: Partitions & Parts Health
    TextInput *partsDbInput_ = nullptr;
    TextInput *partsTableInput_ = nullptr;
    NumberInput *partsLimitSpin_ = nullptr;
    QTableWidget *partsTable_ = nullptr;
    QVector<ClickHousePartSummary> partsEntries_;
    PushButton *partsLoadBtn_ = nullptr;

    TextInput *partOpDbInput_ = nullptr;
    TextInput *partOpTableInput_ = nullptr;
    TextInput *partOpIdInput_ = nullptr;
    CheckBox *partOptimizeFinalCheck_ = nullptr;
    PushButton *partOptimizeBtn_ = nullptr;
    PushButton *partDetachBtn_ = nullptr;
    PushButton *partAttachBtn_ = nullptr;
    PushButton *partDropBtn_ = nullptr;

    // Page 1: Merges & Mutations
    TextInput *mergeDbInput_ = nullptr;
    NumberInput *mergeLimitSpin_ = nullptr;
    QTableWidget *mergesTable_ = nullptr;
    PushButton *mergesLoadBtn_ = nullptr;

    TextInput *mutDbInput_ = nullptr;
    CheckBox *mutIncompleteOnlyCheck_ = nullptr;
    NumberInput *mutLimitSpin_ = nullptr;
    QTableWidget *mutationsTable_ = nullptr;
    QVector<ClickHouseMutationInfo> mutationEntries_;
    PushButton *mutationsLoadBtn_ = nullptr;

    TextInput *killMutDbInput_ = nullptr;
    TextInput *killMutTableInput_ = nullptr;
    TextInput *killMutIdInput_ = nullptr;
    PushButton *killMutExecBtn_ = nullptr;

    // Page 2: Replicas, Replication Queue, Clusters & Disks
    TextInput *replicaDbInput_ = nullptr;
    QTableWidget *replicasTable_ = nullptr;
    PushButton *replicasLoadBtn_ = nullptr;

    TextInput *replQueueDbInput_ = nullptr;
    TextInput *replQueueTableInput_ = nullptr;
    QTableWidget *replQueueTable_ = nullptr;
    PushButton *replQueueLoadBtn_ = nullptr;

    TextInput *clusterFilterInput_ = nullptr;
    QTableWidget *clustersTable_ = nullptr;
    PushButton *clustersLoadBtn_ = nullptr;

    QTableWidget *disksTable_ = nullptr;
    PushButton *disksLoadBtn_ = nullptr;

    // Page 3: Slow Queries & Process Kill
    Select *queryLogSortSelect_ = nullptr;
    DecimalInput *queryLogMinDurSpin_ = nullptr;
    NumberInput *queryLogLimitSpin_ = nullptr;
    QTableWidget *queryLogTable_ = nullptr;
    PushButton *queryLogLoadBtn_ = nullptr;

    NumberInput *procLimitSpin_ = nullptr;
    QTableWidget *processesTable_ = nullptr;
    QVector<ClickHouseProcessInfo> processEntries_;
    PushButton *processesLoadBtn_ = nullptr;

    TextInput *killQueryIdInput_ = nullptr;
    CheckBox *killQuerySyncCheck_ = nullptr;
    PushButton *killQueryExecBtn_ = nullptr;

    // Console & Footer
    MultiLineInput *consoleOutput_ = nullptr;
    SingleLineStatusLabel *footerStatus_ = nullptr;
    PushButton *cancelBtn_ = nullptr;
    PushButton *closeBtn_ = nullptr;
    OlapPartitionSkewWidget *skewWidget_ = nullptr;
    OlapLoadJobMonitorWidget *jobMonitor_ = nullptr;
};

} // namespace quesail::ui
