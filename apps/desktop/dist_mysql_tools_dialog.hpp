// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "chrome_buttons.hpp"
#include "quesail/cancellation.hpp"
#include "quesail/dist_mysql_dba.hpp"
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

class DistMysqlToolsDialog final : public Dialog {
public:
    explicit DistMysqlToolsDialog(const ConnectionProfile &profile, QWidget *parent = nullptr);
    ~DistMysqlToolsDialog() override;

    DistMysqlDbaEngine engine() const { return engine_; }
    void switchToPage(int index);
    int currentPageIndex() const;
    QString consoleText() const;
    void refreshThemeStyles();

    void previewClusterSql();
    void previewTopologySql();
    void previewSkewCheckSql();
    void previewKillSessionSql();
    void previewRebalanceSql();
    void previewBackupCommand();
    void setBackupFormValues(DistMysqlDbaBackupTool tool,
                             const QString &database,
                             const QString &outputPath,
                             int threads,
                             bool passwordless);
    void setSessionActionId(qint64 sessionId);

private:
    void buildUi();
    QWidget *buildHeaderCard();
    QWidget *buildTopologyPage();
    QWidget *buildShardingPage();
    QWidget *buildSessionAndSlowPage();
    QWidget *buildDdlAndBackupPage();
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
                     std::function<void(const Cancellation &, QPointer<DistMysqlToolsDialog>)> task);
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
    DistMysqlDbaBackupOptions currentBackupOptions() const;

    void onRefreshStatus();
    void onLoadClusterNodes();
    void onLoadTopology();
    void onLoadReplication();
    void onLoadExtraTopology();

    void onLoadShards();
    void onLoadTableGroups();
    void onLoadPartitions();
    void onLoadTableStatus();
    void onCheckTable();

    void onLoadSessions();
    void onKillSession(bool queryOnly);
    void onLoadTransactions();
    void onLoadLockWaits();
    void onLoadSlowSql(bool physical);
    void onLoadDdlJobs();
    void onCancelDdlJob();

    void onApplyRebalance();
    void onPreviewMoveDb();
    void onPreviewSplitPartition();
    void onLoadGtidCheck();
    void onLoadParameters();
    void onPreviewSetParameter();

    void populateNodesTable(const QVector<DistMysqlDbaNodeEntry> &nodes);
    void populateTopologyTable(const QVector<DistMysqlDbaTopologyEntry> &entries);
    void populateReplTable(const QVector<DistMysqlDbaReplStatusEntry> &entries);
    void populateShardTable(const QVector<DistMysqlDbaShardEntry> &shards);
    void populateTableStatusTable(const QVector<DistMysqlDbaTableStatusEntry> &tables);
    void populateSessionTable(const QVector<DistMysqlDbaSessionEntry> &sessions);
    void populateTransTable(const QVector<DistMysqlDbaTransEntry> &entries);
    void populateSlowTable(const QVector<DistMysqlDbaSlowSqlEntry> &entries);
    void populateParamTable(const QVector<DistMysqlDbaParamEntry> &params);

    ConnectionProfile profile_;
    DistMysqlDbaEngine engine_ = DistMysqlDbaEngine::PolarDbX;
    Cancellation activeCancel_;
    QPointer<QThread> activeThread_;
    bool busy_ = false;

    QVector<QFrame *> cards_;
    QVector<PushButton *> actionButtons_;

    // Header
    QLabel *engineBadge_ = nullptr;
    QLabel *statusBadge_ = nullptr;
    PushButton *refreshStatusBtn_ = nullptr;

    // Navigation & pages
    CategoryList *sidebar_ = nullptr;
    QStackedWidget *pages_ = nullptr;

    // Page 0: Topology & Replication
    QTableWidget *nodesTable_ = nullptr;
    TextInput *topoTableInput_ = nullptr;
    QTableWidget *topoTable_ = nullptr;
    QTableWidget *replTable_ = nullptr;

    // Page 1: Sharding & Skew
    TextInput *shardTableInput_ = nullptr;
    TextInput *shardSchemaInput_ = nullptr;
    QLabel *skewBadge_ = nullptr;
    QLabel *skewSummaryLabel_ = nullptr;
    QTableWidget *shardTable_ = nullptr;
    TextInput *tablePatternInput_ = nullptr;
    NumberInput *tableLimitSpin_ = nullptr;
    QTableWidget *tableStatusTable_ = nullptr;

    // Page 2: Sessions, Locks & Slow SQL
    CheckBox *fullProcessCheck_ = nullptr;
    QTableWidget *sessionTable_ = nullptr;
    TextInput *killSessionIdInput_ = nullptr;
    NumberInput *trxLimitSpin_ = nullptr;
    QTableWidget *transTable_ = nullptr;
    NumberInput *slowLimitSpin_ = nullptr;
    QTableWidget *slowTable_ = nullptr;
    TextInput *cancelDdlIdInput_ = nullptr;

    // Page 3: DDL Governance, Parameters & Backup Wizard
    TextInput *rebalanceTargetInput_ = nullptr;
    CheckBox *rebalanceIsTableCheck_ = nullptr;
    TextInput *moveDbInput_ = nullptr;
    TextInput *moveStorageInput_ = nullptr;
    TextInput *splitTableInput_ = nullptr;
    TextInput *splitPartInput_ = nullptr;
    TextInput *splitSpecInput_ = nullptr;

    TextInput *paramPatternInput_ = nullptr;
    QTableWidget *paramTable_ = nullptr;
    TextInput *setParamNameInput_ = nullptr;
    TextInput *setParamValueInput_ = nullptr;
    CheckBox *setParamGlobalCheck_ = nullptr;

    Select *backupToolSelect_ = nullptr;
    TextInput *backupDbInput_ = nullptr;
    TextInput *backupOutputInput_ = nullptr;
    NumberInput *backupThreadsSpin_ = nullptr;
    CheckBox *backupSingleTrxCheck_ = nullptr;
    CheckBox *backupGtidOffCheck_ = nullptr;
    CheckBox *backupCompressCheck_ = nullptr;
    CheckBox *backupPasswordlessCheck_ = nullptr;

    // Console & Footer
    MultiLineInput *consoleOutput_ = nullptr;
    SingleLineStatusLabel *footerStatus_ = nullptr;
    PushButton *cancelBtn_ = nullptr;
    PushButton *closeBtn_ = nullptr;
};

} // namespace quesail::ui
