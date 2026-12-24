// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "chrome_buttons.hpp"
#include "quesail/cancellation.hpp"
#include "quesail/legacy_cn_dba.hpp"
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

class LegacyCnToolsDialog final : public Dialog {
public:
    explicit LegacyCnToolsDialog(const ConnectionProfile &profile, QWidget *parent = nullptr);
    ~LegacyCnToolsDialog() override;

    void switchToPage(int index);
    int currentPageIndex() const;
    QString consoleText() const;
    void refreshThemeStyles();

    // Form helpers used by tests and external callers
    void setTopologyFormValues(const QString &schema,
                               const QString &tablePath,
                               const QString &paramFilter);
    void setStorageFormValues(const QString &tablespaceOrDbspace,
                              const QString &datafilePath,
                              int sizeMb,
                              const QString &tablePath,
                              const QString &partitionSpec);
    void setSessionFormValues(const QString &userFilter,
                              const QString &sessionOrQueryId,
                              const QString &serialOrPid);
    void setBackupFormValues(const QString &targetPath,
                             const QString &schemaOrTable,
                             const QString &extraArgs,
                             bool schemaOnly = false);

private:
    void buildUi();
    QWidget *buildHeaderCard();
    QWidget *buildTopologyPage();
    QWidget *buildStoragePage();
    QWidget *buildSessionPage();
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
                     std::function<void(const Cancellation &, QPointer<LegacyCnToolsDialog>)> task);
    void finishWorkerWithError(const QString &error);
    void runFetchSql(const QString &taskLabel,
                     const QString &sqlComment,
                     const QString &sql,
                     int maxRows,
                     std::function<void(const QueryResult &)> onSuccess);
    void previewText(const QString &comment, const QString &body, const QString &statusMsg);
    LegacyCnDbaDatafileOptions collectDatafileOptions() const;
    LegacyCnDbaBackupOptions collectBackupOptions() const;

    // Header
    void onRefreshStatus();

    // Page 0: Instance, Nodes & HA Topology
    void onPreviewInstanceSql();
    void onRunInstanceSql();
    void onPreviewTopologySql();
    void onRunTopologySql();
    void onPreviewEngineCheckSql();
    void onRunEngineCheckSql();
    void onPreviewRuntimeParamSql();
    void onRunRuntimeParamSql();
    void onPreviewTopologyCli();

    // Page 1: Tablespaces, Partitions, Storage & Compaction
    void onPreviewStorageSql();
    void onRunStorageSql();
    void onPreviewTablespaceDdl();
    void onPreviewPartitionsSql();
    void onRunPartitionsSql();
    void onPreviewCompaction();
    void onPreviewUpdateStats();
    void onPreviewPartitionCleanup();

    // Page 2: Sessions, Lock Waits & Termination
    void onPreviewSessionsSql();
    void onRunSessionsSql();
    void onPreviewLocksSql();
    void onRunLocksSql();
    void onPreviewKillSession();

    // Page 3: Maintenance, Archiving & Redacted Backup Wizard
    void onPreviewBackupCli();
    void onPreviewRestoreCli();
    void onPreviewMaintenanceSql();
    void onRunMaintenanceSql();

    // Table populators
    void populateInstanceTable(const QVector<LegacyCnDbaInstanceInfo> &rows);
    void populateTopologyTable(const QVector<LegacyCnDbaTopologyEntry> &rows);
    void populateStorageTable(const QVector<LegacyCnDbaStorageUsageEntry> &rows);
    void populatePartitionsTable(const QVector<LegacyCnDbaPartitionEntry> &rows);
    void populateCompactionsTable(const QVector<LegacyCnDbaCompactionEntry> &rows);
    void populateSessionsTable(const QVector<LegacyCnDbaSessionEntry> &rows);
    void populateLocksTable(const QVector<LegacyCnDbaLockEntry> &rows);

    ConnectionProfile profile_;
    Cancellation activeCancel_;
    QPointer<QThread> activeThread_;
    bool busy_ = false;

    QVector<QFrame *> cards_;
    QVector<PushButton *> runButtons_;

    // Header
    QLabel *engineBadge_ = nullptr;
    QLabel *statusBadge_ = nullptr;
    PushButton *refreshStatusBtn_ = nullptr;

    // Navigation & pages
    CategoryList *sidebar_ = nullptr;
    QStackedWidget *pages_ = nullptr;

    // Page 0: Topology
    TextInput *topoSchemaInput_ = nullptr;
    TextInput *topoTableInput_ = nullptr;
    TextInput *paramFilterInput_ = nullptr;
    QTableWidget *instanceTable_ = nullptr;
    QTableWidget *topologyTable_ = nullptr;

    // Page 1: Storage & Compaction
    TextInput *storageFilterInput_ = nullptr;
    TextInput *datafileTsInput_ = nullptr;
    TextInput *datafilePathInput_ = nullptr;
    NumberInput *datafileSizeSpin_ = nullptr;
    CheckBox *datafileAutoExtendCheck_ = nullptr;
    CheckBox *datafileResizeCheck_ = nullptr;
    TextInput *partTableInput_ = nullptr;
    TextInput *partSpecInput_ = nullptr;
    CheckBox *compactMajorCheck_ = nullptr;
    CheckBox *statsHighCheck_ = nullptr;
    QTableWidget *storageTable_ = nullptr;
    QTableWidget *partitionsTable_ = nullptr;
    QTableWidget *compactionsTable_ = nullptr;

    // Page 2: Sessions & Locks
    TextInput *sessionUserFilterInput_ = nullptr;
    TextInput *killSessionIdInput_ = nullptr;
    TextInput *killSerialInput_ = nullptr;
    QTableWidget *sessionsTable_ = nullptr;
    QTableWidget *locksTable_ = nullptr;

    // Page 3: Maintenance & Backup
    TextInput *backupTargetInput_ = nullptr;
    TextInput *backupObjectInput_ = nullptr;
    TextInput *backupExtraArgsInput_ = nullptr;
    CheckBox *backupCompressCheck_ = nullptr;
    CheckBox *backupOnlineCheck_ = nullptr;
    CheckBox *backupSchemaOnlyCheck_ = nullptr;
    Select *maintActionSelect_ = nullptr;
    QTableWidget *maintResultTable_ = nullptr;

    // Console & Footer
    MultiLineInput *consoleOutput_ = nullptr;
    SingleLineStatusLabel *footerStatus_ = nullptr;
    PushButton *cancelBtn_ = nullptr;
    PushButton *closeBtn_ = nullptr;
};

} // namespace quesail::ui
