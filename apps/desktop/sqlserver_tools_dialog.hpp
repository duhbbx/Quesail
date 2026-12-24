// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "chrome_buttons.hpp"
#include "quesail/cancellation.hpp"
#include "quesail/sqlserver_dba.hpp"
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
class SqlServerOpsPage;

class SqlServerToolsDialog final : public Dialog {
public:
    explicit SqlServerToolsDialog(const ConnectionProfile &profile, QWidget *parent = nullptr);
    ~SqlServerToolsDialog() override;

    void switchToPage(int index);
    int currentPageIndex() const;
    QString consoleText() const;
    void previewBackupSql();
    void analyzeDeadlockXml(const QString &xmlText = {});
    void refreshThemeStyles();

    int deadlockProcessRowCount() const;
    int deadlockResourceRowCount() const;
    QString deadlockVictimText() const;

private:
    void buildUi();
    QWidget *buildHeaderCard();
    QWidget *buildBackupRestorePage();
    QWidget *buildQueryStorePage();
    QWidget *buildLinkedServersAndPropsPage();
    QWidget *buildDeadlockAndIndexPage();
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
                     std::function<void(const Cancellation &, QPointer<SqlServerToolsDialog>)> task);
    void runSqlAction(const QString &taskLabel,
                      const QString &sql,
                      const QString &okBadge);
    void finishWorkerWithError(const QString &error);

    SqlServerBackupOptions collectBackupOptions() const;
    SqlServerRestoreOptions collectRestoreOptions() const;
    void applyTargetDirToMoves();

    void onRefreshStatus();
    void onExecuteBackup();
    void onLoadBackupFiles();
    void onPreviewRestoreSql();
    void onExecuteRestore();

    void onLoadQueryStore();
    void onCheckQueryStoreStatus();
    void onForceSelectedPlan(bool force);
    void onPreviewForcePlanSql(bool force);

    void onRefreshLinkedServers();
    void onTestSelectedLinkedServer();
    void onPreviewCreateLinkedServer();
    void onPreviewDropLinkedServer();

    void onLoadExtendedProperties();
    void onSaveExtendedProperty();
    void onDropExtendedProperty();

    void onLoadDeadlockSample();
    void onScanIndexFrag();
    void onMaintainSelectedIndex(bool rebuild);
    void onUpdateSelectedStatistics();

    void populateBackupFilesTable(const QVector<SqlServerBackupFileInfo> &files);
    void populateQueryStoreTable(const QVector<SqlServerQueryStoreEntry> &entries);
    void populateLinkedServersTable(const QVector<SqlServerLinkedServerInfo> &servers);
    void populateExtendedPropsTable(const QVector<SqlServerExtendedProperty> &props);
    void populateDeadlockReport(const SqlServerDeadlockReport &report);
    void populateIndexFragTable(const QVector<SqlServerIndexFragEntry> &entries);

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

    // Page 0: Backup & Restore
    Select *backupTypeSelect_ = nullptr;
    TextInput *backupDbInput_ = nullptr;
    TextInput *backupPathInput_ = nullptr;
    CheckBox *backupCopyOnly_ = nullptr;
    CheckBox *backupCompression_ = nullptr;
    CheckBox *backupChecksum_ = nullptr;
    CheckBox *backupInit_ = nullptr;
    NumberInput *backupStatsSpin_ = nullptr;
    TextInput *backupDescInput_ = nullptr;
    PushButton *backupExecBtn_ = nullptr;

    TextInput *restoreDbInput_ = nullptr;
    TextInput *restorePathInput_ = nullptr;
    TextInput *restoreTargetDirInput_ = nullptr;
    CheckBox *restoreReplace_ = nullptr;
    CheckBox *restoreRecovery_ = nullptr;
    CheckBox *restoreSingleUser_ = nullptr;
    NumberInput *restoreStatsSpin_ = nullptr;
    QTableWidget *restoreFilesTable_ = nullptr;
    QVector<SqlServerBackupFileInfo> backupFiles_;
    QVector<SqlServerRestoreMove> restoreMoves_;
    PushButton *restoreLoadFilesBtn_ = nullptr;
    PushButton *restoreExecBtn_ = nullptr;

    // Page 1: Query Store
    Select *qsSortSelect_ = nullptr;
    NumberInput *qsLimitSpin_ = nullptr;
    QTableWidget *qsTable_ = nullptr;
    QVector<SqlServerQueryStoreEntry> qsEntries_;
    PushButton *qsLoadBtn_ = nullptr;
    PushButton *qsForceBtn_ = nullptr;
    PushButton *qsUnforceBtn_ = nullptr;

    // Page 2: Linked Servers & Extended Properties
    QTableWidget *linkedTable_ = nullptr;
    QVector<SqlServerLinkedServerInfo> linkedServers_;
    TextInput *linkedNameInput_ = nullptr;
    TextInput *linkedProductInput_ = nullptr;
    TextInput *linkedProviderInput_ = nullptr;
    TextInput *linkedDataSourceInput_ = nullptr;
    PushButton *linkedRefreshBtn_ = nullptr;
    PushButton *linkedTestBtn_ = nullptr;

    TextInput *propSchemaInput_ = nullptr;
    TextInput *propTableInput_ = nullptr;
    TextInput *propColumnInput_ = nullptr;
    TextInput *propNameInput_ = nullptr;
    TextInput *propValueInput_ = nullptr;
    QTableWidget *propTable_ = nullptr;
    QVector<SqlServerExtendedProperty> extendedProps_;
    PushButton *propLoadBtn_ = nullptr;
    PushButton *propSaveBtn_ = nullptr;
    PushButton *propDropBtn_ = nullptr;

    // Page 3: Deadlock & Index Maintenance
    MultiLineInput *deadlockXmlInput_ = nullptr;
    QLabel *deadlockVictimLabel_ = nullptr;
    QTableWidget *deadlockProcTable_ = nullptr;
    QTableWidget *deadlockResTable_ = nullptr;

    DecimalInput *fragMinPctSpin_ = nullptr;
    NumberInput *fragMinPagesSpin_ = nullptr;
    CheckBox *fragOnlineCheck_ = nullptr;
    CheckBox *fragFullScanCheck_ = nullptr;
    QTableWidget *fragTable_ = nullptr;
    QVector<SqlServerIndexFragEntry> fragEntries_;
    PushButton *fragScanBtn_ = nullptr;
    PushButton *fragReorgBtn_ = nullptr;
    PushButton *fragRebuildBtn_ = nullptr;
    PushButton *fragStatsBtn_ = nullptr;
    SqlServerOpsPage *opsPage_ = nullptr;

    // Console & Footer
    MultiLineInput *consoleOutput_ = nullptr;
    SingleLineStatusLabel *footerStatus_ = nullptr;
    PushButton *cancelBtn_ = nullptr;
    PushButton *closeBtn_ = nullptr;
};

} // namespace quesail::ui
