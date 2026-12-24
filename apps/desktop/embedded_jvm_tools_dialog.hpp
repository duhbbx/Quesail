// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "chrome_buttons.hpp"
#include "quesail/cancellation.hpp"
#include "quesail/embedded_jvm_dba.hpp"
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

class EmbeddedJvmToolsDialog final : public Dialog {
public:
    explicit EmbeddedJvmToolsDialog(const ConnectionProfile &profile, QWidget *parent = nullptr);
    ~EmbeddedJvmToolsDialog() override;

    void switchToPage(int index);
    int currentPageIndex() const;
    QString consoleText() const;
    void refreshThemeStyles();

    void setCompactFormValues(const QString &action,
                              const QString &schema = {},
                              const QString &table = {},
                              bool purge = true);
    void setBackupPath(const QString &path, bool blocking = true);
    void setExportFormValues(const QString &path,
                             bool includeData = true,
                             bool gzip = false,
                             const QString &schema = {},
                             const QString &table = {});
    void setImportPath(const QString &path, bool gzip = false);
    void setAnalyzeFormValues(const QString &schema, const QString &table, int sampleSize = 0);
    void setTraceFormValues(const QString &target, int level);
    void setCliScriptPath(const QString &path);

    void previewSettingsSql();
    void previewCompactSql();
    void previewSessionsSql();
    void previewLocksSql();
    void previewTransactionsSql();
    void previewBackupSql();
    void previewExportScriptSql();
    void previewRunScriptSql();
    void previewAnalyzeSql();
    void previewTraceLevelSql();
    void previewCliTemplate();

private:
    void buildUi();
    QWidget *buildHeaderCard();
    QWidget *buildStoragePage();
    QWidget *buildDiagnosticsPage();
    QWidget *buildBackupPage();
    QWidget *buildStatsAndLogsPage();
    QWidget *buildConsoleCard();
    QWidget *buildFooterBar();
    QWidget *wrapInScrollPage(QWidget *content);
    QFrame *makeCard(QWidget *parent);
    QTableWidget *makeStyledTable(const QStringList &headers,
                                  const QVector<int> &widths,
                                  const QString &objectName,
                                  QWidget *parent);

    void populateActionCombos();
    void appendConsole(const QString &text);
    void setStatusMessage(const QString &text, const QString &tone = {});
    void setHeaderBadge(const QString &text, const QString &kind);
    void setBusy(bool busy, const QString &message = {});
    void cancelActiveTask();
    void startWorker(const QString &taskLabel,
                     std::function<void(const Cancellation &, QPointer<EmbeddedJvmToolsDialog>)> task);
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
    void onLoadSettings();
    void onExecuteCompact();
    void onLoadSessions();
    void onLoadLocks();
    void onLoadTransactions();
    void onExecuteBackup();
    void onExecuteExportScript();
    void onExecuteRunScript();
    void onExecuteAnalyze();
    void onApplyTraceLevel();

    void populateSettingsTable(const QVector<EmbeddedJvmDbaSettingEntry> &entries);
    void populateSessionsTable(const QVector<EmbeddedJvmDbaSessionEntry> &entries);
    void populateLocksTable(const QVector<EmbeddedJvmDbaLockEntry> &entries);
    void populateTransactionsTable(const QVector<EmbeddedJvmDbaTransactionEntry> &entries);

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

    // Page 0: Storage Engine & Compaction
    NumberInput *settingsLimitSpin_ = nullptr;
    QTableWidget *settingsTable_ = nullptr;
    PushButton *settingsLoadBtn_ = nullptr;

    Select *compactActionSelect_ = nullptr;
    TextInput *compactSchemaInput_ = nullptr;
    TextInput *compactTableInput_ = nullptr;
    CheckBox *compactPurgeCheck_ = nullptr;
    PushButton *compactExecBtn_ = nullptr;

    // Page 1: Sessions, Locks & Transactions
    NumberInput *diagLimitSpin_ = nullptr;
    QTableWidget *sessionsTable_ = nullptr;
    PushButton *sessionsLoadBtn_ = nullptr;
    QTableWidget *locksTable_ = nullptr;
    PushButton *locksLoadBtn_ = nullptr;
    QTableWidget *txTable_ = nullptr;
    PushButton *txLoadBtn_ = nullptr;

    // Page 2: Online Backup & Script Import/Export
    TextInput *backupPathInput_ = nullptr;
    CheckBox *backupBlockingCheck_ = nullptr;
    PushButton *backupExecBtn_ = nullptr;

    TextInput *exportPathInput_ = nullptr;
    CheckBox *exportDataCheck_ = nullptr;
    CheckBox *exportGzipCheck_ = nullptr;
    TextInput *exportSchemaInput_ = nullptr;
    TextInput *exportTableInput_ = nullptr;
    PushButton *exportExecBtn_ = nullptr;

    TextInput *importPathInput_ = nullptr;
    CheckBox *importGzipCheck_ = nullptr;
    PushButton *importExecBtn_ = nullptr;

    // Page 3: Statistics, Trace Logs & CLI
    TextInput *analyzeSchemaInput_ = nullptr;
    TextInput *analyzeTableInput_ = nullptr;
    NumberInput *analyzeSampleSpin_ = nullptr;
    PushButton *analyzeExecBtn_ = nullptr;

    Select *traceTargetSelect_ = nullptr;
    NumberInput *traceLevelSpin_ = nullptr;
    PushButton *traceApplyBtn_ = nullptr;

    TextInput *cliScriptInput_ = nullptr;
    PushButton *cliPreviewBtn_ = nullptr;

    // Console & Footer
    MultiLineInput *consoleOutput_ = nullptr;
    SingleLineStatusLabel *footerStatus_ = nullptr;
    PushButton *cancelBtn_ = nullptr;
    PushButton *closeBtn_ = nullptr;
};

} // namespace quesail::ui
