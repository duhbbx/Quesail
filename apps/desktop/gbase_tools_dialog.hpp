// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "chrome_buttons.hpp"
#include "quesail/cancellation.hpp"
#include "quesail/gbase_dba.hpp"
#include "quesail/types.hpp"
#include "select.hpp"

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

class GbaseToolsDialog final : public Dialog {
public:
    explicit GbaseToolsDialog(const ConnectionProfile &profile, QWidget *parent = nullptr);
    ~GbaseToolsDialog() override;

    void switchToPage(int index);
    int currentPageIndex() const;
    QString consoleText() const;
    void refreshThemeStyles();

    void setSkewFormValues(const QString &schema, const QString &table);
    void setOnspacesFormValues(const QString &dbspace, const QString &chunkPath, int sizeMb = 1024);
    void setTerminateSessionId(const QString &sessionId);
    void setMaintenanceFormValues(const QString &schema, const QString &table);
    void setBackupFormValues(const QString &outputPath,
                             const QString &database = {},
                             const QString &tool = {},
                             int level = 0);

    void previewClusterNodesSql();
    void previewClusterCli();
    void previewStorageSql();
    void previewSkewSql();
    void previewOnspacesCli();
    void previewSessionsSql();
    void previewLockWaitsSql();
    void previewSlowSql();
    void previewTerminateSessionSql(bool cancelOnly);
    void previewMaintenanceSql(const QString &action);
    void previewBackupCommand();

private:
    void buildUi();
    QWidget *buildHeaderCard();
    QWidget *buildClusterPage();
    QWidget *buildStoragePage();
    QWidget *buildSessionsPage();
    QWidget *buildMaintenancePage();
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
                     std::function<void(const Cancellation &, QPointer<GbaseToolsDialog>)> task);
    void finishWorkerWithError(const QString &error);
    void runSqlAction(const QString &taskLabel,
                      const QString &sql,
                      const QString &okBadge);
    void runFetchSql(const QString &taskLabel,
                     const QString &sqlComment,
                     const QString &sql,
                     int maxRows,
                     std::function<void(const QueryResult &)> onSuccess);
    void previewText(const QString &comment,
                     const QString &text,
                     const QString &statusMsg);

    void onRefreshStatus();
    void onLoadClusterNodes();
    void onLoadClusterTopology();
    void onLoadStorage();
    void onLoadSkew();
    void onLoadSessions();
    void onLoadLockWaits();
    void onLoadSlowSql();
    void onExecuteTerminate(bool cancelOnly);
    void onExecuteMaintenance(const QString &action);

    void populateNodesTable(const QVector<GbaseDbaNodeInfo> &nodes);
    void populateClusterTablesTable(const QVector<GbaseDbaClusterTableInfo> &tables);
    void populateStorageTable(const QVector<GbaseDbaStorageInfo> &items);
    void populateSkewTable(const QVector<GbaseDbaSkewInfo> &items);
    void populateSessionsTable(const QVector<GbaseDbaSessionInfo> &sessions);
    void populateLockWaitsTable(const QVector<GbaseDbaLockWaitInfo> &locks);
    void populateSlowSqlTable(const QVector<GbaseDbaSlowSqlInfo> &queries);

    ConnectionProfile profile_;
    Cancellation activeCancel_;
    QPointer<QThread> activeThread_;
    bool busy_ = false;

    QVector<QFrame *> cards_;
    QVector<PushButton *> busyButtons_;

    // Header
    QLabel *engineBadge_ = nullptr;
    QLabel *statusBadge_ = nullptr;
    PushButton *refreshStatusBtn_ = nullptr;

    // Navigation & pages
    CategoryList *sidebar_ = nullptr;
    QStackedWidget *pages_ = nullptr;

    // Page 0: Cluster & Topology
    QTableWidget *nodesTable_ = nullptr;
    QTableWidget *clusterTablesTable_ = nullptr;

    // Page 1: Storage & Skew
    QTableWidget *storageTable_ = nullptr;
    TextInput *skewSchemaInput_ = nullptr;
    TextInput *skewTableInput_ = nullptr;
    QTableWidget *skewTable_ = nullptr;
    TextInput *onspaceNameInput_ = nullptr;
    TextInput *onspacePathInput_ = nullptr;
    NumberInput *onspaceSizeSpin_ = nullptr;
    NumberInput *onspaceOffsetSpin_ = nullptr;

    // Page 2: Sessions, Locks & Slow SQL
    NumberInput *sessionLimitSpin_ = nullptr;
    QTableWidget *sessionsTable_ = nullptr;
    QTableWidget *locksTable_ = nullptr;
    NumberInput *slowMinSecSpin_ = nullptr;
    QTableWidget *slowSqlTable_ = nullptr;
    TextInput *terminateIdInput_ = nullptr;

    // Page 3: Maintenance & Backup Wizard
    TextInput *maintSchemaInput_ = nullptr;
    TextInput *maintTableInput_ = nullptr;
    Select *backupToolSelect_ = nullptr;
    Select *backupLevelSelect_ = nullptr;
    TextInput *backupDbInput_ = nullptr;
    TextInput *backupSchemaInput_ = nullptr;
    TextInput *backupTableInput_ = nullptr;
    TextInput *backupOutInput_ = nullptr;
    TextInput *backupSetInput_ = nullptr;
    NumberInput *backupJobsSpin_ = nullptr;
    CheckBox *backupCompressCheck_ = nullptr;
    CheckBox *backupSchemaOnlyCheck_ = nullptr;
    CheckBox *backupDataOnlyCheck_ = nullptr;

    // Console & Footer
    MultiLineInput *consoleOutput_ = nullptr;
    SingleLineStatusLabel *footerStatus_ = nullptr;
    PushButton *cancelBtn_ = nullptr;
    PushButton *closeBtn_ = nullptr;
};

} // namespace quesail::ui
