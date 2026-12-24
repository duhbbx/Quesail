// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "chrome_buttons.hpp"
#include "quesail/cancellation.hpp"
#include "quesail/mongodb_dba.hpp"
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

class MongoDbToolsDialog final : public Dialog {
public:
    explicit MongoDbToolsDialog(const ConnectionProfile &profile, QWidget *parent = nullptr);
    ~MongoDbToolsDialog() override;

    void switchToPage(int index);
    int currentPageIndex() const;
    QString consoleText() const;
    void refreshThemeStyles();

    void setProfilerFormValues(const QString &dbName, int level, int slowMs, double sampleRate = 1.0);
    void setKillOpId(qint64 opId);
    void setIndexStatsCollection(const QString &dbName, const QString &collection);
    void setBackupFormValues(const QString &database,
                             const QString &collection,
                             const QString &targetPath,
                             bool gzip = true,
                             bool oplog = false,
                             int parallel = 4);

    void previewProfilerStatusCommand();
    void previewSetProfilerCommand();
    void previewSlowOpsCommand();
    void previewCurrentOpCommand();
    void previewKillOpCommand();
    void previewReplSetStatusCommand();
    void previewOplogBoundsCommand();
    void previewListShardsCommand();
    void previewBalancerStatusCommand();
    void previewChunkDistributionCommand();
    void previewIndexStatsCommand();
    void previewCollStatsCommand();
    void previewDumpCli();
    void previewRestoreCli();

private:
    void buildUi();
    QWidget *buildHeaderCard();
    QWidget *buildProfilerPage();
    QWidget *buildReplicaSetPage();
    QWidget *buildShardingPage();
    QWidget *buildIndexAndBackupPage();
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
                     std::function<void(const Cancellation &, QPointer<MongoDbToolsDialog>)> task);
    void finishWorkerWithError(const QString &error);
    void runFetchCommand(const QString &taskLabel,
                         const QString &database,
                         const QString &title,
                         const QString &commandJson,
                         int maxRows,
                         std::function<void(const QueryResult &)> onSuccess);
    void previewCommandText(const QString &title,
                            const QString &commandJson,
                            const QString &statusMsg);

    QString effectiveDatabase(TextInput *input, const QString &fallback) const;
    MongoDbaBackupCliOptions currentBackupOptions() const;

    void onRefreshStatus();
    void onLoadProfilerStatus();
    void onApplyProfiler();
    void onLoadSlowOps();
    void onLoadCurrentOps();
    void onExecuteKillOp();

    void onLoadReplSetStatus();
    void onLoadOplogWindow();
    void onCalculateManualOplogWindow();

    void onLoadShards();
    void onLoadBalancerStatus();
    void onStartBalancer();
    void onStopBalancer();
    void onLoadChunkDistribution();

    void onLoadIndexStats();
    void onLoadCollStats();

    void populateSlowOpsTable(const QVector<MongoDbaSlowOpEntry> &items);
    void populateCurrentOpsTable(const QVector<MongoDbaCurrentOpEntry> &items);
    void populateReplicaMembersTable(const MongoDbaReplicaSetStatus &status);
    void displayOplogWindow(const MongoDbaOplogWindowInfo &info);
    void populateShardsTable(const QVector<MongoDbaShardInfo> &items);
    void displayBalancerStatus(const MongoDbaBalancerStatus &status);
    void populateChunksTable(const QVector<MongoDbaChunkDistribution> &items);
    void populateIndexStatsTable(const QVector<MongoDbaIndexStatEntry> &items);
    void displayCollStats(const MongoDbaCollStatsInfo &info);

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

    // Page 0: Profiler & Operations
    TextInput *profilerDbInput_ = nullptr;
    Select *profilerLevelSelect_ = nullptr;
    NumberInput *profilerSlowMsSpin_ = nullptr;
    DecimalInput *profilerSampleRateSpin_ = nullptr;
    QLabel *profilerSummaryLabel_ = nullptr;
    PushButton *profilerLoadBtn_ = nullptr;
    PushButton *profilerApplyBtn_ = nullptr;

    NumberInput *slowLimitSpin_ = nullptr;
    NumberInput *slowMinMsSpin_ = nullptr;
    QTableWidget *slowOpsTable_ = nullptr;
    PushButton *slowOpsLoadBtn_ = nullptr;

    CheckBox *currentOpActiveCheck_ = nullptr;
    NumberInput *currentOpMinSecsSpin_ = nullptr;
    QTableWidget *currentOpsTable_ = nullptr;
    QVector<MongoDbaCurrentOpEntry> currentOpEntries_;
    PushButton *currentOpsLoadBtn_ = nullptr;
    TextInput *killOpIdInput_ = nullptr;
    PushButton *killOpExecBtn_ = nullptr;

    // Page 1: Replica Set & Oplog Lag
    QLabel *replSetSummaryLabel_ = nullptr;
    QTableWidget *replMembersTable_ = nullptr;
    PushButton *replSetLoadBtn_ = nullptr;

    QLabel *oplogSummaryLabel_ = nullptr;
    PushButton *oplogLoadBtn_ = nullptr;
    TextInput *oplogFirstEpochInput_ = nullptr;
    TextInput *oplogLastEpochInput_ = nullptr;
    TextInput *oplogSizeMbInput_ = nullptr;
    TextInput *oplogMaxMbInput_ = nullptr;

    // Page 2: Sharding & Chunk Balancing
    QTableWidget *shardsTable_ = nullptr;
    PushButton *shardsLoadBtn_ = nullptr;

    QLabel *balancerSummaryLabel_ = nullptr;
    NumberInput *balancerMaxMsSpin_ = nullptr;
    PushButton *balancerLoadBtn_ = nullptr;
    PushButton *balancerStartBtn_ = nullptr;
    PushButton *balancerStopBtn_ = nullptr;

    TextInput *chunkNsInput_ = nullptr;
    NumberInput *chunkLimitSpin_ = nullptr;
    QTableWidget *chunksTable_ = nullptr;
    PushButton *chunksLoadBtn_ = nullptr;

    // Page 3: Index Stats & Redacted Backup CLI Wizard
    TextInput *statsDbInput_ = nullptr;
    TextInput *statsCollInput_ = nullptr;
    QTableWidget *indexStatsTable_ = nullptr;
    QLabel *collStatsSummaryLabel_ = nullptr;
    PushButton *indexStatsLoadBtn_ = nullptr;
    PushButton *collStatsLoadBtn_ = nullptr;

    TextInput *backupHostInput_ = nullptr;
    NumberInput *backupPortSpin_ = nullptr;
    TextInput *backupUserInput_ = nullptr;
    TextInput *backupAuthDbInput_ = nullptr;
    TextInput *backupDbInput_ = nullptr;
    TextInput *backupCollInput_ = nullptr;
    TextInput *backupNsIncludeInput_ = nullptr;
    TextInput *backupPathInput_ = nullptr;
    NumberInput *backupParallelSpin_ = nullptr;
    CheckBox *backupArchiveCheck_ = nullptr;
    CheckBox *backupGzipCheck_ = nullptr;
    CheckBox *backupOplogCheck_ = nullptr;
    CheckBox *backupDropCheck_ = nullptr;
    CheckBox *backupTlsCheck_ = nullptr;

    // Console & Footer
    MultiLineInput *consoleOutput_ = nullptr;
    SingleLineStatusLabel *footerStatus_ = nullptr;
    PushButton *cancelBtn_ = nullptr;
    PushButton *closeBtn_ = nullptr;
};

} // namespace quesail::ui
