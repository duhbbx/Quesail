// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "chrome_buttons.hpp"
#include "quesail/cancellation.hpp"
#include "quesail/types.hpp"
#include "quesail/yashan_dba.hpp"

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

class YashanToolsDialog final : public Dialog {
public:
    explicit YashanToolsDialog(const ConnectionProfile &profile, QWidget *parent = nullptr);
    ~YashanToolsDialog() override;

    void switchToPage(int index);
    int currentPageIndex() const;
    QString consoleText() const;
    void refreshThemeStyles();

    // Preview helpers (also invoked by UI buttons and unit tests)
    void previewInstanceStatusSql();
    void previewSwitchoverSql(bool toPrimary, bool verifyOnly);
    void previewCreateTablespaceSql();
    void previewAddDatafileSql();
    void previewResizeDatafileSql();
    void previewPurgeArchivelogSql();
    void previewKillSessionSql();
    void previewYasrmanCommand();
    void refreshRpoChecklist();

    // Form setters for unit tests
    void setCreateTablespaceFormValues(const QString &name,
                                       const QString &datafilePath,
                                       const QString &sizeSpec,
                                       bool autoExtend = true,
                                       const QString &nextSize = QStringLiteral("64M"),
                                       const QString &maxSize = QStringLiteral("UNLIMITED"),
                                       bool temporary = false);
    void setKillSessionFormValues(qint64 sid, qint64 serial, bool immediate = true);
    void setYasrmanFormValues(YashanDbaYasrmanAction action,
                              const QString &backupPath,
                              const QString &catalogPath = {},
                              const QString &tag = {},
                              int parallel = 4,
                              const QString &compression = {},
                              int retentionDays = 7,
                              const QString &untilTime = {},
                              bool includePasswordPlaceholder = true);

private:
    void buildUi();
    QWidget *buildHeaderCard();
    QWidget *buildClusterPage();
    QWidget *buildStoragePage();
    QWidget *buildSessionsPage();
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
                     std::function<void(const Cancellation &, QPointer<YashanToolsDialog>)> task);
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

    // Page 0 handlers: Instance, Primary/Standby & YAC Cluster
    void onRefreshStatus();
    void onLoadInstance();
    void onLoadDatabase();
    void onLoadArchiveDests();
    void onLoadYacNodes(bool useYacView);

    // Page 1 handlers: Tablespaces, Datafiles & Archive Logs
    void onLoadTablespaces();
    void onLoadDatafiles();
    void onLoadArchivedLogs();
    void onApplyCreateTablespace();
    void onApplyAddDatafile();
    void onApplyResizeDatafile();
    void onSwitchLogfile();
    void onCheckpoint();

    // Page 2 handlers: Sessions, Locks, Slow SQL & Kill
    void onLoadSessions();
    void onLoadLockWaits();
    void onLoadSlowSql();
    void onPreviewSqlDetail();
    void onKillSession();

    // Table populators
    void populateInstanceTable(const QVector<YashanDbaInstanceInfo> &rows);
    void populateDatabaseTable(const QVector<YashanDbaDatabaseInfo> &rows);
    void populateArchiveDestTable(const QVector<YashanDbaArchiveDestInfo> &rows);
    void populateYacNodeTable(const QVector<YashanDbaYacNodeInfo> &rows);
    void populateTablespaceTable(const QVector<YashanDbaTablespaceInfo> &rows);
    void populateDatafileTable(const QVector<YashanDbaDatafileInfo> &rows);
    void populateArchivedLogTable(const QVector<YashanDbaArchivedLogInfo> &rows);
    void populateSessionTable(const QVector<YashanDbaSessionInfo> &rows);
    void populateLockWaitTable(const QVector<YashanDbaLockWaitInfo> &rows);
    void populateSlowSqlTable(const QVector<YashanDbaSlowSqlInfo> &rows);
    void populateRpoChecklistTable(const QVector<YashanDbaRpoCheckItem> &items);

    ConnectionProfile profile_;
    Cancellation activeCancel_;
    QPointer<QThread> activeThread_;
    bool busy_ = false;
    QVector<QFrame *> cards_;

    // Cached snapshots for RPO checklist
    YashanDbaDatabaseInfo lastDbInfo_;
    QVector<YashanDbaArchiveDestInfo> lastArchiveDests_;
    QVector<YashanDbaArchivedLogInfo> lastArchivedLogs_;

    // Header
    QLabel *engineBadge_ = nullptr;
    QLabel *statusBadge_ = nullptr;
    PushButton *refreshStatusBtn_ = nullptr;

    // Navigation & pages
    CategoryList *sidebar_ = nullptr;
    QStackedWidget *pages_ = nullptr;

    // Page 0: Instance, Primary/Standby & YAC Cluster
    QTableWidget *instanceTable_ = nullptr;
    QTableWidget *databaseTable_ = nullptr;
    QTableWidget *archiveDestTable_ = nullptr;
    QTableWidget *yacNodeTable_ = nullptr;
    PushButton *instanceLoadBtn_ = nullptr;
    PushButton *databaseLoadBtn_ = nullptr;
    PushButton *archiveDestLoadBtn_ = nullptr;
    PushButton *yacGvLoadBtn_ = nullptr;
    PushButton *yacMemberLoadBtn_ = nullptr;
    Select *switchoverTargetSelect_ = nullptr;
    CheckBox *switchoverVerifyCheck_ = nullptr;

    // Page 1: Tablespaces, Datafiles & Archive Logs
    QTableWidget *tablespaceTable_ = nullptr;
    PushButton *tablespaceLoadBtn_ = nullptr;
    TextInput *datafileFilterInput_ = nullptr;
    QTableWidget *datafileTable_ = nullptr;
    QVector<YashanDbaDatafileInfo> datafileEntries_;
    PushButton *datafileLoadBtn_ = nullptr;
    NumberInput *archLogLimitSpin_ = nullptr;
    QTableWidget *archivedLogTable_ = nullptr;
    PushButton *archivedLogLoadBtn_ = nullptr;

    TextInput *tsNameInput_ = nullptr;
    TextInput *tsPathInput_ = nullptr;
    TextInput *tsSizeInput_ = nullptr;
    TextInput *tsNextInput_ = nullptr;
    TextInput *tsMaxInput_ = nullptr;
    CheckBox *tsAutoExtendCheck_ = nullptr;
    CheckBox *tsTempCheck_ = nullptr;
    PushButton *tsCreateApplyBtn_ = nullptr;

    TextInput *dfTsNameInput_ = nullptr;
    TextInput *dfPathInput_ = nullptr;
    TextInput *dfSizeInput_ = nullptr;
    PushButton *dfAddApplyBtn_ = nullptr;
    PushButton *dfResizeApplyBtn_ = nullptr;
    TextInput *archPurgeTimeInput_ = nullptr;
    PushButton *switchLogBtn_ = nullptr;
    PushButton *checkpointBtn_ = nullptr;

    // Page 2: Sessions, Lock Waits, Slow SQL & Kill
    CheckBox *activeOnlyCheck_ = nullptr;
    NumberInput *sessionLimitSpin_ = nullptr;
    QTableWidget *sessionTable_ = nullptr;
    QVector<YashanDbaSessionInfo> sessionEntries_;
    PushButton *sessionLoadBtn_ = nullptr;

    QTableWidget *lockWaitTable_ = nullptr;
    PushButton *lockLoadBtn_ = nullptr;

    NumberInput *slowSqlMinMsSpin_ = nullptr;
    NumberInput *slowSqlLimitSpin_ = nullptr;
    QTableWidget *slowSqlTable_ = nullptr;
    QVector<YashanDbaSlowSqlInfo> slowSqlEntries_;
    PushButton *slowSqlLoadBtn_ = nullptr;
    TextInput *sqlDetailIdInput_ = nullptr;

    NumberInput *killSidSpin_ = nullptr;
    NumberInput *killSerialSpin_ = nullptr;
    CheckBox *killImmediateCheck_ = nullptr;
    PushButton *killApplyBtn_ = nullptr;

    // Page 3: Hot Backup, Recovery & yasrman Wizard
    Select *yasrmanActionSelect_ = nullptr;
    TextInput *yasrmanBackupPathInput_ = nullptr;
    TextInput *yasrmanCatalogInput_ = nullptr;
    TextInput *yasrmanTagInput_ = nullptr;
    NumberInput *yasrmanParallelSpin_ = nullptr;
    Select *yasrmanCompSelect_ = nullptr;
    NumberInput *yasrmanIncrLevelSpin_ = nullptr;
    NumberInput *yasrmanRetentionSpin_ = nullptr;
    TextInput *yasrmanUntilTimeInput_ = nullptr;
    CheckBox *yasrmanDeleteInputCheck_ = nullptr;
    CheckBox *yasrmanIncludePwdCheck_ = nullptr;
    QTableWidget *rpoChecklistTable_ = nullptr;

    // Console & Footer
    MultiLineInput *consoleOutput_ = nullptr;
    SingleLineStatusLabel *footerStatus_ = nullptr;
    PushButton *cancelBtn_ = nullptr;
    PushButton *closeBtn_ = nullptr;
};

} // namespace quesail::ui
