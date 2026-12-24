// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "chrome_buttons.hpp"
#include "quesail/cancellation.hpp"
#include "quesail/db2_dba.hpp"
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

class Db2ToolsDialog final : public Dialog {
public:
    explicit Db2ToolsDialog(const ConnectionProfile &profile, QWidget *parent = nullptr);
    ~Db2ToolsDialog() override;

    void switchToPage(int index);
    int currentPageIndex() const;
    QString consoleText() const;
    void refreshThemeStyles();

    // Test & programmatic helpers
    void setAlterTablespaceValues(const QString &tbspName,
                                  Db2TablespaceResizeAction action,
                                  qint64 sizeValue,
                                  const QString &unit);
    void setForceHandleValue(qint64 handle);
    void setMaintenanceTargetValues(const QString &schema, const QString &table);
    void setBackupWizardValues(const QString &dir, const QString &takenAt = {});
    void setTransferWizardValues(const QString &tool,
                                 const QString &schema,
                                 const QString &table,
                                 const QString &filePath);

    void previewAlterTablespaceSql();
    void previewForceApplicationSql();
    void previewRunstatsSql();
    void previewReorgSql();
    void previewBackupCli();
    void previewRestoreCli();
    void previewTransferCli();

private:
    void buildUi();
    QWidget *buildHeaderCard();
    QWidget *buildTablespacePage();
    QWidget *buildLocksAndSessionsPage();
    QWidget *buildMaintenancePage();
    QWidget *buildBackupAndTransferPage();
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
                     std::function<void(const Cancellation &, QPointer<Db2ToolsDialog>)> task);
    void finishWorkerWithError(const QString &error);
    void runSqlAction(const QString &taskLabel,
                      const QString &sql,
                      const QString &okBadge);
    void runFetchSql(const QString &taskLabel,
                     const QString &sqlComment,
                     const QString &sql,
                     int maxRows,
                     std::function<void(const QueryResult &)> onSuccess);
    void previewTextBlock(const QString &comment,
                          const QString &body,
                          const QString &statusMsg);

    Db2TablespaceResizeOptions collectAlterTbspOptions() const;
    Db2RunstatsOptions collectRunstatsOptions() const;
    Db2ReorgOptions collectReorgOptions() const;
    Db2BackupCommandOptions collectBackupCliOptions() const;
    Db2RestoreCommandOptions collectRestoreCliOptions() const;

    void onRefreshStatus();
    void onPreviewTablespacesSql();
    void onLoadTablespaces();
    void onExecuteAlterTablespace();
    void onPreviewBufferpoolsSql();
    void onLoadBufferpools();

    void onPreviewLockWaitsSql();
    void onLoadLockWaits();
    void onPreviewConnectionsSql();
    void onLoadConnections();
    void onFillSelectedHandle();
    void onPreviewForceCli();
    void onExecuteForceApplication();

    void onPreviewMaintScanSql();
    void onScanMaintenanceTables();
    void onExecuteRunstats();
    void onExecuteReorg();

    void onPreviewBackupHistorySql();
    void onLoadBackupHistory();

    void populateTablespacesTable(const QVector<Db2TablespaceInfo> &items);
    void populateBufferpoolsTable(const QVector<Db2BufferpoolInfo> &items);
    void populateLockWaitsTable(const QVector<Db2LockWaitInfo> &items);
    void populateConnectionsTable(const QVector<Db2ConnectionInfo> &items);
    void populateMaintTable(const QVector<Db2TableMaintenanceInfo> &items);
    void populateBackupHistoryTable(const QVector<Db2BackupHistoryEntry> &items);

    ConnectionProfile profile_;
    Cancellation activeCancel_;
    QPointer<QThread> activeThread_;
    bool busy_ = false;

    QVector<QFrame *> cards_;

    // Header
    QLabel *statusBadge_ = nullptr;
    PushButton *refreshStatusBtn_ = nullptr;

    // Navigation
    CategoryList *sidebar_ = nullptr;
    QStackedWidget *pages_ = nullptr;

    // Page 0: Tablespaces & Bufferpools
    Select *tbspSourceSelect_ = nullptr;
    TextInput *tbspFilterInput_ = nullptr;
    QTableWidget *tbspTable_ = nullptr;
    QVector<Db2TablespaceInfo> tbspEntries_;
    PushButton *tbspLoadBtn_ = nullptr;

    TextInput *alterTbspNameInput_ = nullptr;
    Select *alterTbspActionSelect_ = nullptr;
    NumberInput *alterTbspSizeSpin_ = nullptr;
    Select *alterTbspUnitSelect_ = nullptr;
    CheckBox *alterTbspAllCheck_ = nullptr;
    PushButton *alterTbspExecBtn_ = nullptr;

    TextInput *bpFilterInput_ = nullptr;
    QTableWidget *bpTable_ = nullptr;
    PushButton *bpLoadBtn_ = nullptr;

    // Page 1: Lock Waits & Sessions
    Select *lockSourceSelect_ = nullptr;
    QTableWidget *lockTable_ = nullptr;
    QVector<Db2LockWaitInfo> lockEntries_;
    PushButton *lockLoadBtn_ = nullptr;

    TextInput *connAuthFilterInput_ = nullptr;
    QTableWidget *connTable_ = nullptr;
    QVector<Db2ConnectionInfo> connEntries_;
    PushButton *connLoadBtn_ = nullptr;

    TextInput *forceHandleInput_ = nullptr;
    PushButton *forceExecBtn_ = nullptr;

    // Page 2: Stats & Reorg Maintenance
    TextInput *maintSchemaFilterInput_ = nullptr;
    NumberInput *maintStaleDaysSpin_ = nullptr;
    DecimalInput *maintMinOverflowSpin_ = nullptr;
    QTableWidget *maintTable_ = nullptr;
    QVector<Db2TableMaintenanceInfo> maintEntries_;
    PushButton *maintScanBtn_ = nullptr;

    TextInput *maintTargetSchemaInput_ = nullptr;
    TextInput *maintTargetTableInput_ = nullptr;
    CheckBox *runstatsDistCheck_ = nullptr;
    CheckBox *runstatsIdxCheck_ = nullptr;
    CheckBox *runstatsSampledCheck_ = nullptr;
    CheckBox *runstatsAllowWriteCheck_ = nullptr;
    CheckBox *reorgInplaceCheck_ = nullptr;
    CheckBox *reorgIndexesOnlyCheck_ = nullptr;
    TextInput *reorgTempTbspInput_ = nullptr;
    PushButton *runstatsExecBtn_ = nullptr;
    PushButton *reorgExecBtn_ = nullptr;

    // Page 3: Backup History & Import/Export Wizard
    NumberInput *historyLimitSpin_ = nullptr;
    QTableWidget *historyTable_ = nullptr;
    PushButton *historyLoadBtn_ = nullptr;

    TextInput *backupDirInput_ = nullptr;
    TextInput *backupTakenAtInput_ = nullptr;
    TextInput *backupTargetDbInput_ = nullptr;
    CheckBox *backupOnlineCheck_ = nullptr;
    CheckBox *backupCompressCheck_ = nullptr;
    CheckBox *backupLogsCheck_ = nullptr;
    CheckBox *backupIncrCheck_ = nullptr;
    CheckBox *restoreReplaceCheck_ = nullptr;
    CheckBox *restoreNoRollfwdCheck_ = nullptr;

    Select *transferToolSelect_ = nullptr;
    Select *transferActionSelect_ = nullptr;
    TextInput *transferSchemaInput_ = nullptr;
    TextInput *transferTableInput_ = nullptr;
    TextInput *transferFileInput_ = nullptr;
    Select *transferFormatSelect_ = nullptr;
    CheckBox *transferNonRecovCheck_ = nullptr;

    // Console & Footer
    MultiLineInput *consoleOutput_ = nullptr;
    SingleLineStatusLabel *footerStatus_ = nullptr;
    PushButton *cancelBtn_ = nullptr;
    PushButton *closeBtn_ = nullptr;
};

} // namespace quesail::ui
