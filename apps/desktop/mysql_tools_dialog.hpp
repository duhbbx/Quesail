// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "chrome_buttons.hpp"
#include "quesail/cancellation.hpp"
#include "quesail/mysql_dba.hpp"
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

class MysqlToolsDialog final : public Dialog {
public:
    explicit MysqlToolsDialog(const ConnectionProfile &profile, QWidget *parent = nullptr);
    ~MysqlToolsDialog() override;

    void switchToPage(int index);
    int currentPageIndex() const;
    QString consoleText() const;
    void refreshThemeStyles();

    void loadSampleInnoDbStatus();
    void analyzeInnoDbStatus(const QString &rawStatus = {});
    QString innoDbHitRateText() const;
    QString innoDbDeadlockText() const;
    QString previewBackupCliCommand();

private:
    void buildUi();
    QWidget *buildHeaderCard();
    QWidget *buildSlowDigestPage();
    QWidget *buildInnoDbPage();
    QWidget *buildReplicationPage();
    QWidget *buildFragBackupPage();
    QWidget *buildConsoleCard();
    QWidget *buildFooterBar();
    QWidget *wrapInScrollPage(QWidget *content);
    QFrame *makeCard(QWidget *parent);
    QTableWidget *makeStyledTable(const QStringList &headers,
                                  const QVector<int> &widths,
                                  QWidget *parent);

    void appendConsole(const QString &text);
    void setStatusMessage(const QString &text, const QString &tone = {});
    void setHeaderBadge(const QString &text, const QString &kind);
    void setBusy(bool busy, const QString &message = {});
    void cancelActiveTask();
    void startWorker(const QString &taskLabel,
                     std::function<void(const Cancellation &, QPointer<MysqlToolsDialog>)> task);
    void runSqlAction(const QString &taskLabel,
                      const QString &sql,
                      const QString &okBadge);
    void finishWorkerWithError(const QString &error);

    bool isMariaDbProfile() const;
    MysqlBackupCliOptions collectBackupCliOptions() const;

    void onRefreshStatus();
    void onLoadDigests();
    void onPreviewDigestsSql();
    void onLoadProcesslist();
    void onKillSelectedProcess(bool queryOnly);

    void onLoadLockWaits();
    void onFetchInnoDbStatus();
    void applyInnoDbSummary(const MysqlInnoDbStatusSummary &summary);

    void onLoadReplicaStatus();
    void onLoadGtidStatus();
    void onLoadGroupMembers();
    void onLoadWsrepStatus();
    void onLoadBinaryLogs();

    void onScanTableFrag();
    void onMaintainSelectedTable(bool optimize);

    void populateDigestsTable(const QVector<MysqlDigestEntry> &entries);
    void populateProcessTable(const QVector<MysqlProcessEntry> &entries);
    void populateLockWaitsTable(const QVector<MysqlLockWaitEntry> &entries);
    void populateReplicaTable(const QVector<MysqlReplicaStatusEntry> &entries);
    void populateClusterTableForGroup(const QVector<MysqlGroupMemberEntry> &entries);
    void populateClusterTableForWsrep(const QVector<MysqlWsrepStatusEntry> &entries);
    void populateBinlogsTable(const QVector<MysqlBinlogEntry> &entries);
    void populateFragTable(const QVector<MysqlTableFragEntry> &entries);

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

    // Page 0: Slow SQL & Processlist
    TextInput *digestSchemaInput_ = nullptr;
    Select *digestSortSelect_ = nullptr;
    NumberInput *digestLimitSpin_ = nullptr;
    PushButton *digestLoadBtn_ = nullptr;
    QTableWidget *digestTable_ = nullptr;
    QVector<MysqlDigestEntry> digests_;

    PushButton *procLoadBtn_ = nullptr;
    PushButton *killQueryBtn_ = nullptr;
    PushButton *killConnBtn_ = nullptr;
    QTableWidget *procTable_ = nullptr;
    QVector<MysqlProcessEntry> processes_;

    // Page 1: InnoDB Locks & Status
    PushButton *lockLoadBtn_ = nullptr;
    QTableWidget *lockTable_ = nullptr;
    QVector<MysqlLockWaitEntry> lockWaits_;

    PushButton *innoDbFetchBtn_ = nullptr;
    PushButton *innoDbSampleBtn_ = nullptr;
    PushButton *innoDbParseBtn_ = nullptr;
    QLabel *bpHitBadge_ = nullptr;
    QLabel *bpPagesBadge_ = nullptr;
    QLabel *historyLenBadge_ = nullptr;
    QLabel *activeTrxBadge_ = nullptr;
    MultiLineInput *innoDbRawInput_ = nullptr;
    MultiLineInput *innoDbDeadlockOutput_ = nullptr;

    // Page 2: Replication & Binlog
    Select *replicaSyntaxSelect_ = nullptr;
    TextInput *replicaChannelInput_ = nullptr;
    PushButton *replicaLoadBtn_ = nullptr;
    PushButton *gtidLoadBtn_ = nullptr;
    QLabel *gtidSummaryLabel_ = nullptr;
    QTableWidget *replicaTable_ = nullptr;
    QVector<MysqlReplicaStatusEntry> replicas_;

    PushButton *groupLoadBtn_ = nullptr;
    PushButton *wsrepLoadBtn_ = nullptr;
    QTableWidget *clusterTable_ = nullptr;

    PushButton *binlogLoadBtn_ = nullptr;
    QTableWidget *binlogTable_ = nullptr;

    // Page 3: Table Fragmentation & Backup CLI Wizard
    TextInput *fragSchemaInput_ = nullptr;
    DecimalInput *fragMinPctSpin_ = nullptr;
    NumberInput *fragMinMbSpin_ = nullptr;
    PushButton *fragScanBtn_ = nullptr;
    PushButton *optimizeBtn_ = nullptr;
    PushButton *analyzeBtn_ = nullptr;
    QTableWidget *fragTable_ = nullptr;
    QVector<MysqlTableFragEntry> fragEntries_;

    Select *cliToolSelect_ = nullptr;
    TextInput *cliHostInput_ = nullptr;
    NumberInput *cliPortSpin_ = nullptr;
    TextInput *cliUserInput_ = nullptr;
    TextInput *cliDbInput_ = nullptr;
    TextInput *cliTablesInput_ = nullptr;
    TextInput *cliOutputInput_ = nullptr;
    NumberInput *cliThreadsSpin_ = nullptr;
    Select *cliGtidSelect_ = nullptr;
    CheckBox *cliSingleTxCheck_ = nullptr;
    CheckBox *cliRoutinesCheck_ = nullptr;
    CheckBox *cliTriggersCheck_ = nullptr;
    CheckBox *cliEventsCheck_ = nullptr;
    CheckBox *cliCompressCheck_ = nullptr;
    CheckBox *cliDefaultsCheck_ = nullptr;
    TextInput *cliDefaultsPathInput_ = nullptr;
    PushButton *cliPreviewBtn_ = nullptr;

    // Console & Footer
    MultiLineInput *consoleOutput_ = nullptr;
    SingleLineStatusLabel *footerStatus_ = nullptr;
    PushButton *cancelBtn_ = nullptr;
    PushButton *closeBtn_ = nullptr;
};

} // namespace quesail::ui
