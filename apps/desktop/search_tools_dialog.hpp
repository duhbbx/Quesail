// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "chrome_buttons.hpp"
#include "quesail/cancellation.hpp"
#include "quesail/search_dba.hpp"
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

class SearchToolsDialog final : public Dialog {
public:
    explicit SearchToolsDialog(const ConnectionProfile &profile, QWidget *parent = nullptr);
    ~SearchToolsDialog() override;

    void switchToPage(int index);
    int currentPageIndex() const;
    QString consoleText() const;
    void refreshThemeStyles();

    SearchDbaEngine engine() const { return engine_; }

    // Test & programmatic helpers
    void setExplainFormValues(const QString &indexName, int shardId, bool primary);
    void setRerouteFormValues(const QString &commandType,
                              const QString &indexName,
                              int shardId,
                              const QString &nodeName,
                              bool allowPrimary);
    void setWatermarkFormValues(const QString &low,
                                const QString &high,
                                const QString &floodStage,
                                bool persistent = true);
    void setLifecycleFormValues(const QString &policyName,
                                int rolloverDays,
                                int rolloverSizeGb,
                                int deleteDays);
    void setSegmentFormValues(const QString &indexName,
                              int maxNumSegments,
                              bool onlyExpungeDeletes = false);
    void setSlowlogFormValues(const QString &indexName,
                              const QString &queryWarn,
                              const QString &queryInfo,
                              const QString &fetchWarn,
                              const QString &indexWarn,
                              const QString &indexInfo);
    void setSnapshotFormValues(const QString &repoName,
                               const QString &repoType,
                               const QString &location,
                               const QString &snapshotName,
                               const QString &indices = {});

private:
    void buildUi();
    QWidget *buildHeaderCard();
    QWidget *buildHealthAndShardsPage();
    QWidget *buildNodesAndJvmPage();
    QWidget *buildLifecycleAndSegmentPage();
    QWidget *buildSnapshotPage();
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
                     std::function<void(const Cancellation &, QPointer<SearchToolsDialog>)> task);
    void finishWorkerWithError(const QString &error);
    void previewRequest(const SearchDbaRequestSpec &req);
    void executeLiveRequest(const QString &taskLabel,
                            const SearchDbaRequestSpec &req,
                            std::function<void(const SearchDbaLiveResponse &)> onSuccess);
    void handleBuildError(const std::exception &e);

    // Form builders
    SearchDbaWatermarkConfig readWatermarkConfig() const;
    SearchDbaSlowlogConfig readSlowlogConfig() const;
    SearchDbaSnapshotConfig readSnapshotConfig() const;

    // Actions - Header & Page 0
    void onRefreshStatus();
    void onPreviewHealth();
    void onLoadHealth();
    void onPreviewShards();
    void onLoadShards();
    void onPreviewExplain();
    void onLoadExplain();
    void onPreviewReroute();

    // Actions - Page 1
    void onPreviewNodes();
    void onLoadNodes();
    void onPreviewJvmBreakers();
    void onLoadJvmBreakers();
    void onPreviewWatermarkSettings();

    // Actions - Page 2
    void onPreviewLifecycleList();
    void onLoadLifecyclePolicies();
    void onPreviewLifecyclePut();
    void onPreviewForceMerge();
    void onPreviewRefresh();
    void onPreviewSlowlogSettings();

    // Actions - Page 3
    void onPreviewSnapshotRepos();
    void onLoadSnapshotRepos();
    void onPreviewRegisterRepo();
    void onPreviewSnapshots();
    void onLoadSnapshots();
    void onPreviewCreateSnapshot();
    void onPreviewRestoreSnapshot();

    // Table populators
    void populateHealthSummary(const SearchDbaClusterHealth &health);
    void populateShardsTable(const QVector<SearchDbaShardInfo> &shards);
    void populateNodesTable(const QVector<SearchDbaNodeInfo> &nodes);
    void populateJvmBreakerTable(const QVector<SearchDbaNodeJvmBreaker> &items);
    void populateLifecycleTable(const QVector<SearchDbaLifecyclePolicy> &policies);
    void populateSnapshotRepoTable(const QVector<SearchDbaSnapshotRepo> &repos);
    void populateSnapshotTable(const QVector<SearchDbaSnapshotInfo> &snapshots);

    ConnectionProfile profile_;
    SearchDbaEngine engine_ = SearchDbaEngine::Elasticsearch;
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

    // Page 0: Cluster Health & Unassigned Shards
    QLabel *healthClusterVal_ = nullptr;
    QLabel *healthNodesVal_ = nullptr;
    QLabel *healthActiveShardsVal_ = nullptr;
    QLabel *healthUnassignedVal_ = nullptr;
    QLabel *healthPendingVal_ = nullptr;
    QLabel *healthActivePctVal_ = nullptr;
    PushButton *healthLoadBtn_ = nullptr;

    TextInput *shardIndexInput_ = nullptr;
    CheckBox *shardUnassignedOnlyCheck_ = nullptr;
    QTableWidget *shardsTable_ = nullptr;
    QVector<SearchDbaShardInfo> shardEntries_;
    PushButton *shardsLoadBtn_ = nullptr;

    TextInput *explainIndexInput_ = nullptr;
    NumberInput *explainShardSpin_ = nullptr;
    CheckBox *explainPrimaryCheck_ = nullptr;
    Select *rerouteCmdSelect_ = nullptr;
    TextInput *rerouteNodeInput_ = nullptr;
    CheckBox *rerouteAllowPrimaryCheck_ = nullptr;
    PushButton *explainLoadBtn_ = nullptr;

    // Page 1: Node Watermarks & JVM Circuit Breakers
    QTableWidget *nodesTable_ = nullptr;
    PushButton *nodesLoadBtn_ = nullptr;
    QTableWidget *jvmBreakerTable_ = nullptr;
    PushButton *jvmLoadBtn_ = nullptr;

    TextInput *watermarkLowInput_ = nullptr;
    TextInput *watermarkHighInput_ = nullptr;
    TextInput *watermarkFloodInput_ = nullptr;
    CheckBox *watermarkPersistentCheck_ = nullptr;
    Select *watermarkRebalanceSelect_ = nullptr;

    // Page 2: Index Lifecycle & Segment Maintenance
    QTableWidget *lifecycleTable_ = nullptr;
    PushButton *lifecycleLoadBtn_ = nullptr;
    TextInput *policyNameInput_ = nullptr;
    NumberInput *policyRolloverDaysSpin_ = nullptr;
    NumberInput *policyRolloverSizeSpin_ = nullptr;
    NumberInput *policyDeleteDaysSpin_ = nullptr;

    TextInput *segmentIndexInput_ = nullptr;
    NumberInput *segmentMaxSpin_ = nullptr;
    CheckBox *segmentExpungeCheck_ = nullptr;

    TextInput *slowlogIndexInput_ = nullptr;
    TextInput *slowlogQueryWarnInput_ = nullptr;
    TextInput *slowlogQueryInfoInput_ = nullptr;
    TextInput *slowlogFetchWarnInput_ = nullptr;
    TextInput *slowlogIndexWarnInput_ = nullptr;
    TextInput *slowlogIndexInfoInput_ = nullptr;

    // Page 3: Snapshot Repository Wizard
    QTableWidget *snapshotRepoTable_ = nullptr;
    PushButton *repoLoadBtn_ = nullptr;
    TextInput *snapRepoNameInput_ = nullptr;
    Select *snapRepoTypeSelect_ = nullptr;
    TextInput *snapRepoLocationInput_ = nullptr;
    CheckBox *snapRepoCompressCheck_ = nullptr;

    QTableWidget *snapshotTable_ = nullptr;
    PushButton *snapshotLoadBtn_ = nullptr;
    TextInput *snapNameInput_ = nullptr;
    TextInput *snapIndicesInput_ = nullptr;
    CheckBox *snapIgnoreUnavailCheck_ = nullptr;
    CheckBox *snapGlobalStateCheck_ = nullptr;
    CheckBox *snapWaitCheck_ = nullptr;
    TextInput *snapRenamePatInput_ = nullptr;
    TextInput *snapRenameRepInput_ = nullptr;
    TextInput *snapRestoreRateInput_ = nullptr;

    // Console & Footer
    MultiLineInput *consoleOutput_ = nullptr;
    SingleLineStatusLabel *footerStatus_ = nullptr;
    PushButton *cancelBtn_ = nullptr;
    PushButton *closeBtn_ = nullptr;
};

} // namespace quesail::ui
