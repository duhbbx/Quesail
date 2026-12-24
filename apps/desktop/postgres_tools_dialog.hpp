// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "chrome_buttons.hpp"
#include "quesail/cancellation.hpp"
#include "quesail/postgres_dba.hpp"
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

class PostgresToolsDialog final : public Dialog {
public:
    explicit PostgresToolsDialog(const ConnectionProfile &profile, QWidget *parent = nullptr);
    ~PostgresToolsDialog() override;

    void switchToPage(int index);
    int currentPageIndex() const;
    QString consoleText() const;
    void refreshThemeStyles();

    void previewSlowSql();
    void previewExplainSql();
    void previewMaintenanceSql(PostgresMaintenanceAction action);
    void previewCreateExtensionSql();
    void previewDropExtensionSql();
    void previewDumpCli();
    void previewRestoreCli();

private:
    void buildUi();
    QWidget *buildHeaderCard();
    QWidget *buildSlowSqlPage();
    QWidget *buildMaintenancePage();
    QWidget *buildLocksAndSessionsPage();
    QWidget *buildReplicationAndBackupPage();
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
                     std::function<void(const Cancellation &, QPointer<PostgresToolsDialog>)> task);
    void runSqlAction(const QString &taskLabel,
                      const QString &sql,
                      const QString &okBadge);
    void finishWorkerWithError(const QString &error);

    PostgresDumpOptions collectDumpOptions() const;
    PostgresRestoreOptions collectRestoreOptions() const;

    void onRefreshStatus();
    void onCheckStatStatements();
    void onLoadSlowSql();
    void onRunExplain();

    void onScanBloat();
    void onRunMaintenance(PostgresMaintenanceAction action);

    void onLoadLockWaits();
    void onLoadIdleInTx();
    void onCancelSelectedPid(bool fromLockTable, bool blockingPid);
    void onTerminateSelectedPid(bool fromLockTable, bool blockingPid);

    void onRefreshReplication();
    void onRefreshPubSub();
    void onRefreshSlots();
    void onRefreshExtensions();
    void onCreateExtension();
    void onDropExtension();

    void populateSlowSqlTable(const QVector<PostgresSlowSqlEntry> &entries);
    void populateBloatTable(const QVector<PostgresTableBloatEntry> &entries);
    void populateLockWaitsTable(const QVector<PostgresLockWaitEntry> &entries);
    void populateIdleTxTable(const QVector<PostgresIdleTxEntry> &entries);
    void populateReplicationTable(const QVector<PostgresReplicationEntry> &entries);
    void populatePubSubTable(const QVector<PostgresPubSubEntry> &entries);
    void populateSlotsTable(const QVector<PostgresReplicationSlotEntry> &entries);
    void populateExtensionsTable(const QVector<PostgresExtensionEntry> &entries);

    ConnectionProfile profile_;
    Cancellation activeCancel_;
    QPointer<QThread> activeThread_;
    bool busy_ = false;
    bool useLegacyStatCols_ = false;

    QVector<QFrame *> cards_;

    // Header
    QLabel *statusBadge_ = nullptr;
    PushButton *refreshStatusBtn_ = nullptr;

    // Navigation & pages
    CategoryList *sidebar_ = nullptr;
    QStackedWidget *pages_ = nullptr;

    // Page 0: Slow SQL & Statistics
    QLabel *statStatusLabel_ = nullptr;
    CheckBox *statLegacyCheck_ = nullptr;
    Select *slowSortSelect_ = nullptr;
    NumberInput *slowLimitSpin_ = nullptr;
    QTableWidget *slowTable_ = nullptr;
    QVector<PostgresSlowSqlEntry> slowEntries_;
    PushButton *statCheckBtn_ = nullptr;
    PushButton *slowLoadBtn_ = nullptr;

    MultiLineInput *explainSqlInput_ = nullptr;
    CheckBox *explainAnalyzeCheck_ = nullptr;
    CheckBox *explainBuffersCheck_ = nullptr;
    CheckBox *explainCostsCheck_ = nullptr;
    CheckBox *explainTimingCheck_ = nullptr;
    CheckBox *explainJsonCheck_ = nullptr;
    PushButton *explainRunBtn_ = nullptr;

    // Page 1: Maintenance & Bloat
    TextInput *bloatSchemaInput_ = nullptr;
    NumberInput *bloatMinDeadSpin_ = nullptr;
    NumberInput *bloatLimitSpin_ = nullptr;
    QTableWidget *bloatTable_ = nullptr;
    QVector<PostgresTableBloatEntry> bloatEntries_;
    PushButton *bloatScanBtn_ = nullptr;
    PushButton *maintVacuumBtn_ = nullptr;
    PushButton *maintVacuumAnalyzeBtn_ = nullptr;
    PushButton *maintVacuumFullBtn_ = nullptr;
    PushButton *maintAnalyzeBtn_ = nullptr;
    PushButton *maintReindexBtn_ = nullptr;

    // Page 2: Lock Waits & Sessions
    QTableWidget *lockTable_ = nullptr;
    QVector<PostgresLockWaitEntry> lockEntries_;
    PushButton *lockLoadBtn_ = nullptr;
    PushButton *lockCancelBlockingBtn_ = nullptr;
    PushButton *lockTermBlockingBtn_ = nullptr;
    PushButton *lockCancelBlockedBtn_ = nullptr;

    QTableWidget *idleTxTable_ = nullptr;
    QVector<PostgresIdleTxEntry> idleTxEntries_;
    PushButton *idleLoadBtn_ = nullptr;
    PushButton *idleCancelBtn_ = nullptr;
    PushButton *idleTermBtn_ = nullptr;

    // Page 3: Replication, Extensions & Backup CLI
    QTableWidget *replTable_ = nullptr;
    PushButton *replLoadBtn_ = nullptr;
    QTableWidget *pubSubTable_ = nullptr;
    PushButton *pubSubLoadBtn_ = nullptr;
    QTableWidget *slotsTable_ = nullptr;
    PushButton *slotsLoadBtn_ = nullptr;

    QTableWidget *extTable_ = nullptr;
    QVector<PostgresExtensionEntry> extEntries_;
    TextInput *extNameInput_ = nullptr;
    TextInput *extSchemaInput_ = nullptr;
    CheckBox *extIfNotExistsCheck_ = nullptr;
    CheckBox *extCascadeCheck_ = nullptr;
    PushButton *extLoadBtn_ = nullptr;
    PushButton *extCreateBtn_ = nullptr;
    PushButton *extDropBtn_ = nullptr;

    Select *backupFormatSelect_ = nullptr;
    TextInput *backupDbInput_ = nullptr;
    TextInput *backupUserInput_ = nullptr;
    TextInput *backupPathInput_ = nullptr;
    TextInput *backupSchemaInput_ = nullptr;
    TextInput *backupTableInput_ = nullptr;
    NumberInput *backupJobsSpin_ = nullptr;
    CheckBox *backupSchemaOnlyCheck_ = nullptr;
    CheckBox *backupDataOnlyCheck_ = nullptr;
    CheckBox *backupCleanCheck_ = nullptr;
    CheckBox *backupNoOwnerCheck_ = nullptr;
    CheckBox *backupPromptPwdCheck_ = nullptr;

    // Console & Footer
    MultiLineInput *consoleOutput_ = nullptr;
    SingleLineStatusLabel *footerStatus_ = nullptr;
    PushButton *cancelBtn_ = nullptr;
    PushButton *closeBtn_ = nullptr;
};

} // namespace quesail::ui
