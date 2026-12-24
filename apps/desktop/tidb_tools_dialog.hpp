// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "chrome_buttons.hpp"
#include "quesail/cancellation.hpp"
#include "quesail/tidb_dba.hpp"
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

class TidbToolsDialog final : public Dialog {
public:
    explicit TidbToolsDialog(const ConnectionProfile &profile, QWidget *parent = nullptr);
    ~TidbToolsDialog() override;

    void switchToPage(int index);
    int currentPageIndex() const;
    QString consoleText() const;
    void refreshThemeStyles();

    void previewClusterSql();
    void previewTiFlashReplicaSql();
    void previewCancelDdlJobSql();
    void setTiFlashFormValues(const QString &schema,
                              const QString &table,
                              int replicas,
                              const QString &labels = {});
    void setCancelDdlJobId(qint64 jobId);

private:
    void buildUi();
    QWidget *buildHeaderCard();
    QWidget *buildTopologyPage();
    QWidget *buildRegionPage();
    QWidget *buildSlowSqlPage();
    QWidget *buildTiFlashAndDdlPage();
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
                     std::function<void(const Cancellation &, QPointer<TidbToolsDialog>)> task);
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
    void onRefreshClusterInfo();
    void onRefreshStoreStatus();

    void onPreviewRegionSql();
    void onLoadRegions();
    void onPreviewHotRegionSql();
    void onLoadHotRegions();

    void onPreviewSummarySql();
    void onLoadSummary();
    void onPreviewSlowQuerySql();
    void onLoadSlowQueries();
    void onFillExplainFromSelected();
    void onPreviewExplainSql();
    void onRunExplainAnalyze();

    void onPreviewTiFlashQuerySql();
    void onLoadTiFlashReplicas();
    void onApplyTiFlashReplica();
    void onPreviewDdlJobsSql();
    void onLoadDdlJobs();
    void onCancelDdlJob();

    void populateClusterTable(const QVector<TidbClusterNodeInfo> &nodes);
    void populateStoreTable(const QVector<TidbStoreStatus> &stores);
    void populateRegionTable(const QVector<TidbRegionStatus> &regions);
    void populateHotRegionTable(const QVector<TidbHotRegionInfo> &hotRegions);
    void populateSummaryTable(const QVector<TidbStatementSummary> &summaries);
    void populateSlowTable(const QVector<TidbSlowQueryInfo> &slowQueries);
    void populateTiFlashTable(const QVector<TidbTiFlashReplicaInfo> &replicas);
    void populateDdlTable(const QVector<TidbDdlJobInfo> &jobs);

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

    // Page 0: Cluster Topology & Stores
    QTableWidget *clusterTable_ = nullptr;
    QTableWidget *storeTable_ = nullptr;
    PushButton *clusterRefreshBtn_ = nullptr;
    PushButton *storeRefreshBtn_ = nullptr;

    // Page 1: Region & Hotspots
    TextInput *regionDbInput_ = nullptr;
    TextInput *regionTableInput_ = nullptr;
    NumberInput *regionLimitSpin_ = nullptr;
    QTableWidget *regionTable_ = nullptr;
    PushButton *regionLoadBtn_ = nullptr;

    Select *hotTypeSelect_ = nullptr;
    NumberInput *hotLimitSpin_ = nullptr;
    QTableWidget *hotRegionTable_ = nullptr;
    PushButton *hotLoadBtn_ = nullptr;

    // Page 2: Slow SQL & EXPLAIN ANALYZE
    TextInput *summarySchemaInput_ = nullptr;
    Select *summarySortSelect_ = nullptr;
    NumberInput *summaryLimitSpin_ = nullptr;
    QTableWidget *summaryTable_ = nullptr;
    QVector<TidbStatementSummary> summaryEntries_;
    PushButton *summaryLoadBtn_ = nullptr;

    DecimalInput *slowMinTimeSpin_ = nullptr;
    NumberInput *slowLimitSpin_ = nullptr;
    QTableWidget *slowTable_ = nullptr;
    QVector<TidbSlowQueryInfo> slowEntries_;
    PushButton *slowLoadBtn_ = nullptr;

    MultiLineInput *explainInput_ = nullptr;
    PushButton *explainRunBtn_ = nullptr;

    // Page 3: TiFlash Replicas & DDL Jobs
    TextInput *tiFlashFilterSchemaInput_ = nullptr;
    QTableWidget *tiFlashTable_ = nullptr;
    QVector<TidbTiFlashReplicaInfo> tiFlashEntries_;
    TextInput *tiFlashSchemaInput_ = nullptr;
    TextInput *tiFlashTableInput_ = nullptr;
    NumberInput *tiFlashReplicaSpin_ = nullptr;
    TextInput *tiFlashLabelsInput_ = nullptr;
    PushButton *tiFlashLoadBtn_ = nullptr;
    PushButton *tiFlashApplyBtn_ = nullptr;

    NumberInput *ddlLimitSpin_ = nullptr;
    QTableWidget *ddlTable_ = nullptr;
    QVector<TidbDdlJobInfo> ddlEntries_;
    TextInput *ddlCancelIdInput_ = nullptr;
    PushButton *ddlLoadBtn_ = nullptr;
    PushButton *ddlCancelBtn_ = nullptr;

    // Console & Footer
    MultiLineInput *consoleOutput_ = nullptr;
    SingleLineStatusLabel *footerStatus_ = nullptr;
    PushButton *cancelBtn_ = nullptr;
    PushButton *closeBtn_ = nullptr;
};

} // namespace quesail::ui
