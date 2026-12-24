// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "chrome_buttons.hpp"
#include "quesail/cancellation.hpp"
#include "quesail/timeseries_dba.hpp"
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

class TimeSeriesToolsDialog final : public Dialog {
public:
    explicit TimeSeriesToolsDialog(const ConnectionProfile &profile, QWidget *parent = nullptr);
    ~TimeSeriesToolsDialog() override;

    void switchToPage(int index);
    int currentPageIndex() const;
    QString consoleText() const;
    void refreshThemeStyles();

    void setTtlFormValues(const QString &target, const QString &ttlExpr);
    void setDropPartitionFormValues(const QString &tableName, const QString &partitionList);
    void setResumeWalFormValues(const QString &tableName, const QString &fromSeqTxn = {});
    void setCancelQueryId(const QString &queryId);
    void setExportFormValues(const QString &target,
                             const QString &query = {},
                             const QString &endpointPath = {});

    void previewClusterOverviewSql();
    void previewSetTtlSql();
    void previewDropPartitionSql();
    void previewResumeWalSql();
    void previewCompactionSql();
    void previewCancelQuerySql();
    void previewExportCli();
    void previewCurlTemplate();

private:
    void buildUi();
    QWidget *buildHeaderCard();
    QWidget *buildClusterPage();
    QWidget *buildRetentionPage();
    QWidget *buildMaintenancePage();
    QWidget *buildDiagnosticsPage();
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
                     std::function<void(const Cancellation &, QPointer<TimeSeriesToolsDialog>)> task);
    void finishWorkerWithError(const QString &error);
    void runSqlAction(const QString &taskLabel,
                      const QString &sql,
                      const QString &okBadge);
    void runFetchSql(const QString &taskLabel,
                     const QString &sqlComment,
                     const QString &sql,
                     int maxRows,
                     std::function<void(const QueryResult &)> onSuccess);
    void previewText(const QString &comment,
                     const QString &text,
                     const QString &statusMsg);

    void onRefreshStatus();
    void onLoadClusterOverview();
    void onLoadStorageTables();
    void populateEndpointsTable();

    void onPreviewShowTtl();
    void onLoadTtlPolicies();
    void onExecuteSetTtl();
    void onExecuteDropPartition();
    void onShowCardinalityHints();

    void onPreviewFlushSql();
    void onExecuteFlush();
    void onPreviewMergeSql(bool fullMerge);
    void onExecuteMerge(bool fullMerge);
    void onLoadWalStatus();
    void onExecuteResumeWal();

    void onPreviewActiveQueries();
    void onLoadActiveQueries();
    void onExecuteCancelQuery();

    void populateClusterTable(const QVector<TimeSeriesDbaNodeInfo> &nodes);
    void populateStorageTable(const QVector<TimeSeriesDbaTableInfo> &tables);
    void populateTtlTable(const QVector<TimeSeriesDbaTtlPolicy> &policies);
    void populateWalTable(const QVector<TimeSeriesDbaWalOrCompactionInfo> &items);
    void populateActiveQueriesTable(const QVector<TimeSeriesDbaActiveQueryInfo> &queries);

    ConnectionProfile profile_;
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

    // Page 0: Cluster & Storage
    QTableWidget *clusterTable_ = nullptr;
    QTableWidget *storageTable_ = nullptr;
    QTableWidget *endpointsTable_ = nullptr;
    PushButton *clusterLoadBtn_ = nullptr;
    PushButton *storageLoadBtn_ = nullptr;

    // Page 1: Retention & High Cardinality
    TextInput *ttlFilterInput_ = nullptr;
    QTableWidget *ttlTable_ = nullptr;
    PushButton *ttlLoadBtn_ = nullptr;
    TextInput *ttlTargetInput_ = nullptr;
    TextInput *ttlExprInput_ = nullptr;
    PushButton *ttlApplyBtn_ = nullptr;

    TextInput *dropPartTableInput_ = nullptr;
    TextInput *dropPartListInput_ = nullptr;
    PushButton *dropPartExecBtn_ = nullptr;

    TextInput *cardBucketInput_ = nullptr;
    TextInput *cardMeasInput_ = nullptr;

    // Page 2: Flush, Merge, WAL & Compaction
    TextInput *flushTargetInput_ = nullptr;
    PushButton *flushExecBtn_ = nullptr;
    PushButton *mergeExecBtn_ = nullptr;
    PushButton *fullMergeExecBtn_ = nullptr;

    QTableWidget *walTable_ = nullptr;
    QVector<TimeSeriesDbaWalOrCompactionInfo> walEntries_;
    PushButton *walLoadBtn_ = nullptr;
    TextInput *resumeWalTableInput_ = nullptr;
    TextInput *resumeWalTxnInput_ = nullptr;
    PushButton *resumeWalExecBtn_ = nullptr;

    TextInput *compactTargetInput_ = nullptr;

    // Page 3: Active Queries & Export Wizard
    NumberInput *activeLimitSpin_ = nullptr;
    QTableWidget *activeQueriesTable_ = nullptr;
    QVector<TimeSeriesDbaActiveQueryInfo> activeQueryEntries_;
    PushButton *activeLoadBtn_ = nullptr;
    TextInput *cancelQueryIdInput_ = nullptr;
    PushButton *cancelQueryExecBtn_ = nullptr;

    TextInput *exportTargetInput_ = nullptr;
    TextInput *exportEndpointInput_ = nullptr;
    MultiLineInput *exportQueryInput_ = nullptr;

    // Console & Footer
    MultiLineInput *consoleOutput_ = nullptr;
    SingleLineStatusLabel *footerStatus_ = nullptr;
    PushButton *cancelBtn_ = nullptr;
    PushButton *closeBtn_ = nullptr;
};

} // namespace quesail::ui
