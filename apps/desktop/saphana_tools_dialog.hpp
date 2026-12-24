// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "chrome_buttons.hpp"
#include "quesail/cancellation.hpp"
#include "quesail/saphana_dba.hpp"
#include "quesail/types.hpp"

#include <QPointer>
#include <QVector>
#include <functional>

class QCheckBox;
class QFrame;
class QLabel;
class QStackedWidget;
class QTableWidget;
class QThread;
class QWidget;

namespace quesail::ui {

class Select;

class SapHanaToolsDialog final : public Dialog {
public:
    explicit SapHanaToolsDialog(const ConnectionProfile &profile, QWidget *parent = nullptr);
    ~SapHanaToolsDialog() override;

    void switchToPage(int index);
    int currentPageIndex() const;
    QString consoleText() const;
    void refreshThemeStyles();

    void previewServiceMemorySql();
    void previewMergeDeltaSql();
    void previewUnloadTableSql();
    void previewLoadTableSql();
    void previewCancelSessionSql();
    void previewDisconnectSessionSql();
    void previewBackupFullSql();
    void previewBackupIncrementalSql();
    void previewSavepointSql();

    void setCsActionTarget(const QString &schema,
                           const QString &table,
                           bool memoryMerge = false,
                           bool forceMerge = false);
    void setSessionTargetId(qint64 connectionId);
    void setBackupWizardValues(const QString &prefix,
                               const QString &comment = {},
                               bool asynchronous = false);

private:
    void buildUi();
    QWidget *buildHeaderCard();
    QWidget *buildMemoryPage();
    QWidget *buildColumnStorePage();
    QWidget *buildLocksAndSqlPage();
    QWidget *buildBackupPage();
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
                     std::function<void(const Cancellation &, QPointer<SapHanaToolsDialog>)> task);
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

    // Page 0 actions
    void onRefreshStatus();
    void onLoadServiceMemory();
    void onLoadHostResources();
    void onLoadDatabases();

    // Page 1 actions
    void onPreviewCsTablesSql();
    void onLoadCsTables();
    void onFillActionTargetFromSelected();
    void onExecuteMergeDelta();
    void onExecuteUnloadTable();
    void onExecuteLoadTable();
    void onPreviewDeltaMergeStatsSql();
    void onLoadDeltaMergeStats();

    // Page 2 actions
    void onPreviewBlockedTxSql();
    void onLoadBlockedTransactions();
    void onFillOwnerConnFromBlocked();
    void onPreviewExpensiveSql();
    void onLoadExpensiveStatements();
    void onFillConnFromExpensive();
    void onExecuteCancelSession();
    void onExecuteDisconnectSession();

    // Page 3 actions
    void onPreviewBackupCatalogSql();
    void onLoadBackupCatalog();
    void onExecuteBackupFull();
    void onExecuteBackupIncremental();
    void onExecuteSavepoint();

    // Table populators
    void populateServiceMemoryTable(const QVector<SapHanaServiceMemoryInfo> &rows);
    void populateHostResourceTable(const QVector<SapHanaHostResourceInfo> &rows);
    void populateDatabaseTable(const QVector<SapHanaDatabaseInfo> &rows);
    void populateCsTablesTable(const QVector<SapHanaCsTableInfo> &rows);
    void populateDeltaMergeTable(const QVector<SapHanaDeltaMergeStatInfo> &rows);
    void populateBlockedTxTable(const QVector<SapHanaBlockedTxInfo> &rows);
    void populateExpensiveSqlTable(const QVector<SapHanaExpensiveSqlInfo> &rows);
    void populateBackupCatalogTable(const QVector<SapHanaBackupCatalogInfo> &rows);

    bool parseTargetConnectionId(qint64 &outId);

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

    // Page 0: Memory & Service Watermarks
    NumberInput *serviceMemLimitSpin_ = nullptr;
    QTableWidget *serviceMemTable_ = nullptr;
    PushButton *serviceMemLoadBtn_ = nullptr;

    NumberInput *hostUtilLimitSpin_ = nullptr;
    QTableWidget *hostUtilTable_ = nullptr;
    PushButton *hostUtilLoadBtn_ = nullptr;

    QTableWidget *databaseTable_ = nullptr;
    PushButton *databaseLoadBtn_ = nullptr;

    // Page 1: Column Store Tables & Delta Merge
    TextInput *csSchemaFilterInput_ = nullptr;
    TextInput *csTableFilterInput_ = nullptr;
    NumberInput *csLimitSpin_ = nullptr;
    QTableWidget *csTablesTable_ = nullptr;
    QVector<SapHanaCsTableInfo> csTableEntries_;
    PushButton *csLoadBtn_ = nullptr;

    TextInput *csActionSchemaInput_ = nullptr;
    TextInput *csActionTableInput_ = nullptr;
    QCheckBox *csMemoryMergeCheck_ = nullptr;
    QCheckBox *csForceMergeCheck_ = nullptr;
    PushButton *csMergeExecBtn_ = nullptr;
    PushButton *csUnloadExecBtn_ = nullptr;
    PushButton *csLoadExecBtn_ = nullptr;

    QCheckBox *mergeOnlyFailuresCheck_ = nullptr;
    NumberInput *mergeLimitSpin_ = nullptr;
    QTableWidget *deltaMergeTable_ = nullptr;
    PushButton *mergeStatsLoadBtn_ = nullptr;

    // Page 2: Blocked Transactions & Expensive SQL
    NumberInput *blockedLimitSpin_ = nullptr;
    QTableWidget *blockedTxTable_ = nullptr;
    QVector<SapHanaBlockedTxInfo> blockedTxEntries_;
    PushButton *blockedLoadBtn_ = nullptr;

    TextInput *expSchemaFilterInput_ = nullptr;
    DecimalInput *expMinMsSpin_ = nullptr;
    NumberInput *expLimitSpin_ = nullptr;
    QTableWidget *expensiveSqlTable_ = nullptr;
    QVector<SapHanaExpensiveSqlInfo> expensiveEntries_;
    PushButton *expLoadBtn_ = nullptr;

    TextInput *sessionConnIdInput_ = nullptr;
    PushButton *cancelSessionExecBtn_ = nullptr;
    PushButton *disconnectSessionExecBtn_ = nullptr;

    // Page 3: Backup Catalog & Script Wizard
    Select *backupTypeFilterSelect_ = nullptr;
    NumberInput *backupLimitSpin_ = nullptr;
    QTableWidget *backupCatalogTable_ = nullptr;
    PushButton *backupCatalogLoadBtn_ = nullptr;

    TextInput *backupPrefixInput_ = nullptr;
    TextInput *backupCommentInput_ = nullptr;
    QCheckBox *backupAsyncCheck_ = nullptr;
    PushButton *backupFullExecBtn_ = nullptr;
    PushButton *backupIncrExecBtn_ = nullptr;
    PushButton *savepointExecBtn_ = nullptr;

    // Console & Footer
    MultiLineInput *consoleOutput_ = nullptr;
    SingleLineStatusLabel *footerStatus_ = nullptr;
    PushButton *cancelBtn_ = nullptr;
    PushButton *closeBtn_ = nullptr;
};

} // namespace quesail::ui
