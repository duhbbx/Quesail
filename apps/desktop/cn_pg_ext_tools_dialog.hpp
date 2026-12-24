// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "chrome_buttons.hpp"
#include "quesail/cancellation.hpp"
#include "quesail/cn_pg_ext_dba.hpp"
#include "quesail/types.hpp"

#include <QMetaObject>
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

class CnPgExtToolsDialog final : public Dialog {
public:
    explicit CnPgExtToolsDialog(const ConnectionProfile &profile, QWidget *parent = nullptr);
    ~CnPgExtToolsDialog() override;

    void switchToPage(int index);
    int currentPageIndex() const;
    QString consoleText() const;
    QString headerTitleText() const;
    QString headerEngineBadgeText() const;
    void previewOverviewSql();
    void previewClusterNodesSql();
    void previewBackupCommand();
    void refreshThemeStyles();

private:
    void buildUi();
    QWidget *buildHeaderCard();
    QWidget *buildClusterAndReplicationPage();
    QWidget *buildStorageSkewAndBranchPage();
    QWidget *buildSessionsAndLocksPage();
    QWidget *buildMaintenanceAndBackupPage();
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
                     std::function<void(const Cancellation &, QPointer<CnPgExtToolsDialog>)> task);
    template <typename FetchFn, typename ApplyFn>
    void runFetchTask(const QString &taskLabel,
                      const QString &sqlPreview,
                      FetchFn fetchFn,
                      ApplyFn applyFn) {
        if (!sqlPreview.isEmpty()) appendConsole(sqlPreview);
        startWorker(taskLabel, [fetchFn, applyFn](const Cancellation &cancel, QPointer<CnPgExtToolsDialog> self) {
            QString err;
            auto data = fetchFn(cancel, &err);
            if (self.isNull()) return;
            QMetaObject::invokeMethod(self.data(), [self, data, err, applyFn] {
                if (self.isNull()) return;
                if (!err.isEmpty()) { self->finishWorkerWithError(err); return; }
                applyFn(data);
                self->setBusy(false);
            }, Qt::QueuedConnection);
        });
    }
    void runSqlAction(const QString &taskLabel,
                      const QString &sql,
                      const QString &okBadge);
    void finishWorkerWithError(const QString &error);

    CnPgExtDbaBackupOptions collectBackupOptions() const;

    void onRefreshStatus();
    void onLoadOverview();
    void onLoadClusterNodes();
    void onLoadReplication();
    void onLoadReplicationSlots();

    void onLoadTablespaces();
    void onLoadDatabaseSizes();
    void onLoadSkew();
    void onPreviewSkewSql();
    void onLoadBloat();
    void onPreviewDoltBranchSql(CnPgExtDbaDoltAction action);
    void onLoadDoltLog();

    void onLoadSessions();
    void onLoadLockWaits();
    void onLoadPreparedXacts();
    void onControlBackend(bool terminate);
    void onPreviewControlBackend(bool terminate);

    void onLoadKeyParams();
    void onPreviewMaintenanceSql();
    void onExecuteMaintenanceSql();
    void onCopyLastCommand();

    void populateOverview(const CnPgExtDbaOverviewInfo &info);
    void populateClusterNodesTable(const QVector<CnPgExtDbaClusterNode> &nodes);
    void populateReplicationTable(const QVector<CnPgExtDbaReplicationEntry> &items);
    void populateSlotsTable(const QVector<CnPgExtDbaReplicationSlot> &items);
    void populateTablespacesTable(const QVector<CnPgExtDbaTablespaceInfo> &items);
    void populateDbSizesTable(const QVector<CnPgExtDbaDatabaseSizeInfo> &items);
    void populateSkewTable(const QVector<CnPgExtDbaSkewInfo> &items);
    void populateBloatTable(const QVector<CnPgExtDbaBloatEntry> &items);
    void populateDoltLogTable(const QVector<CnPgExtDbaDoltLogEntry> &items);
    void populateSessionsTable(const QVector<CnPgExtDbaSessionEntry> &items);
    void populateLockWaitsTable(const QVector<CnPgExtDbaLockWaitEntry> &items);
    void populatePreparedXactsTable(const QVector<CnPgExtDbaPreparedXactEntry> &items);
    void populateParamsTable(const QVector<CnPgExtDbaParamEntry> &items);

    ConnectionProfile profile_;
    CnPgExtDbaEngineCaps caps_;
    Cancellation activeCancel_;
    QPointer<QThread> activeThread_;
    bool busy_ = false;
    QString lastGeneratedCommand_;

    QVector<QFrame *> cards_;

    // Header
    QLabel *headerTitleLabel_ = nullptr;
    QLabel *engineBadge_ = nullptr;
    QLabel *statusBadge_ = nullptr;
    PushButton *refreshStatusBtn_ = nullptr;

    // Navigation & pages
    CategoryList *sidebar_ = nullptr;
    QStackedWidget *pages_ = nullptr;

    // Page 0: Cluster, Replication & Compat
    QLabel *ovVersionVal_ = nullptr;
    QLabel *ovDbVal_ = nullptr;
    QLabel *ovCompatVal_ = nullptr;
    QLabel *ovHaRoleVal_ = nullptr;
    QLabel *ovExtVal_ = nullptr;
    QLabel *ovNoteLabel_ = nullptr;
    PushButton *ovLoadBtn_ = nullptr;
    PushButton *nodesLoadBtn_ = nullptr;
    QTableWidget *nodesTable_ = nullptr;
    PushButton *replLoadBtn_ = nullptr;
    QTableWidget *replTable_ = nullptr;
    PushButton *slotsLoadBtn_ = nullptr;
    QTableWidget *slotsTable_ = nullptr;

    // Page 1: Tablespaces, Skew, Bloat & Doltgres Branches
    PushButton *tsLoadBtn_ = nullptr;
    QTableWidget *tsTable_ = nullptr;
    PushButton *dbSizeLoadBtn_ = nullptr;
    QTableWidget *dbSizeTable_ = nullptr;

    TextInput *skewSchemaInput_ = nullptr;
    TextInput *skewTableInput_ = nullptr;
    PushButton *skewLoadBtn_ = nullptr;
    QTableWidget *skewTable_ = nullptr;

    NumberInput *bloatMinDeadSpin_ = nullptr;
    TextInput *bloatSchemaInput_ = nullptr;
    PushButton *bloatLoadBtn_ = nullptr;
    QTableWidget *bloatTable_ = nullptr;

    TextInput *doltBranchInput_ = nullptr;
    TextInput *doltFromRefInput_ = nullptr;
    TextInput *doltCommitMsgInput_ = nullptr;
    PushButton *doltLogLoadBtn_ = nullptr;
    QTableWidget *doltLogTable_ = nullptr;

    // Page 2: Sessions, Locks & Prepared Xacts
    CheckBox *sessionsActiveOnlyCheck_ = nullptr;
    PushButton *sessionsLoadBtn_ = nullptr;
    QTableWidget *sessionsTable_ = nullptr;
    QVector<CnPgExtDbaSessionEntry> sessionEntries_;

    PushButton *locksLoadBtn_ = nullptr;
    QTableWidget *locksTable_ = nullptr;
    QVector<CnPgExtDbaLockWaitEntry> lockEntries_;

    PushButton *xactsLoadBtn_ = nullptr;
    QTableWidget *xactsTable_ = nullptr;

    NumberInput *targetPidSpin_ = nullptr;
    PushButton *cancelBackendBtn_ = nullptr;
    PushButton *terminateBackendBtn_ = nullptr;

    // Page 3: Maintenance, Params & Backup Wizard
    PushButton *paramsLoadBtn_ = nullptr;
    QTableWidget *paramsTable_ = nullptr;

    Select *maintActionSelect_ = nullptr;
    TextInput *maintSchemaInput_ = nullptr;
    TextInput *maintTableInput_ = nullptr;
    TextInput *maintMsgInput_ = nullptr;
    PushButton *maintExecBtn_ = nullptr;

    Select *backupToolSelect_ = nullptr;
    TextInput *backupHostInput_ = nullptr;
    NumberInput *backupPortSpin_ = nullptr;
    TextInput *backupUserInput_ = nullptr;
    TextInput *backupDbInput_ = nullptr;
    TextInput *backupSchemaInput_ = nullptr;
    Select *backupFormatSelect_ = nullptr;
    TextInput *backupPathInput_ = nullptr;
    NumberInput *backupJobsSpin_ = nullptr;
    CheckBox *backupSchemaOnlyCheck_ = nullptr;
    CheckBox *backupDataOnlyCheck_ = nullptr;
    CheckBox *backupCleanCheck_ = nullptr;
    PushButton *backupGenBtn_ = nullptr;
    PushButton *backupCopyBtn_ = nullptr;

    // Console & Footer
    MultiLineInput *consoleOutput_ = nullptr;
    SingleLineStatusLabel *footerStatus_ = nullptr;
    PushButton *cancelBtn_ = nullptr;
    PushButton *closeBtn_ = nullptr;
};

} // namespace quesail::ui
