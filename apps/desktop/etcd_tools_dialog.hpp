// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "chrome_buttons.hpp"
#include "quesail/cancellation.hpp"
#include "quesail/etcd_dba.hpp"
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

class EtcdToolsDialog final : public Dialog {
public:
    explicit EtcdToolsDialog(const ConnectionProfile &profile,
                             QWidget *parent = nullptr,
                             int initialTab = 0,
                             const QString &initialPrefix = {});
    ~EtcdToolsDialog() override;

    void switchToPage(int index);
    int currentPageIndex() const;
    QString consoleText() const;
    void refreshThemeStyles();

    void setSnapshotInputs(const QString &prefix, bool keysOnly = false, qint64 revision = 0);
    void setLeaseInputs(qint64 leaseId,
                        qint64 ttlSeconds,
                        const QString &key = {},
                        const QString &value = {});
    void setClusterInputs(const QString &endpointStatusJson,
                          const QString &alarmsJson = {});
    void setDiffInputs(const QString &baselineJson, const QString &targetJson);

    void previewScanCommand();
    void previewScanCli();
    void previewHistoryScript();
    void previewRollbackScript();
    void previewRollbackCommand();
    void previewWatchCommand();
    void previewWatchScript();
    void previewLeaseListScript();
    void previewLeaseCreateScript();
    void previewLeaseKeepAliveScript();
    void previewLeaseRevokeScript();
    void previewLeaseTtlScript();
    void previewLeasePutScript();
    void previewMemberListScript();
    void previewEndpointStatusScript();
    void previewCompactScript();
    void previewDefragScript();
    void previewAlarmListScript();
    void previewAlarmDisarmScript();
    void previewSnapshotSaveScript();
    void previewSnapshotStatusScript();
    void previewSnapshotRestoreScript();
    void previewRbacUserScript();
    void previewRbacRoleScript();
    void previewMaintenanceRunbook();

    void runSnapshotDiffNow();
    void analyzeClusterHealthNow();

private:
    void buildUi(int initialTab);
    QWidget *buildHeaderCard();
    QWidget *buildSnapshotDiffPage();
    QWidget *buildLeaseWatchPage();
    QWidget *buildClusterPage();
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
    void previewText(const QString &title, const QString &body, const QString &statusMsg);
    void setStatusMessage(const QString &text, const QString &tone = {});
    void setHeaderBadge(const QString &text, const QString &kind);
    void setHealthBadge(const QString &text, const QString &kind);
    void setBusy(bool busy, const QString &message = {});
    void cancelActiveTask();
    void startWorker(const QString &taskLabel,
                     std::function<void(const Cancellation &, QPointer<EtcdToolsDialog>)> task);
    void finishWorkerWithError(const QString &error);
    void runFetchCommand(const QString &taskLabel,
                         const QString &title,
                         const QString &commandJson,
                         int maxRows,
                         std::function<void(const QueryResult &)> onSuccess);

    qint64 parsedLeaseId() const;
    EtcdBackupOptions currentBackupOptions() const;
    EtcdRbacOptions currentRbacOptions() const;

    void onRunScan();
    void onExportJsonSnapshot();
    void onExportYamlSnapshot();
    void onLoadCurrentAsBaseline();
    void onLoadCurrentAsTarget();
    void onLoadRevisionValue();
    void onRefreshStatus();
    void onLoadMemberStatus();
    void onLoadHealthProbe();

    void populateScanTable(const QVector<EtcdKvEntry> &entries);
    void populateDiffTable(const EtcdSnapshotDiff &diff);
    void populateMembersTable(const QVector<EtcdMemberHealth> &members);

    ConnectionProfile profile_;
    QString initialPrefix_;
    QVector<EtcdKvEntry> lastScanEntries_;
    Cancellation activeCancel_;
    QPointer<QThread> activeThread_;
    bool busy_ = false;

    QVector<QFrame *> cards_;

    // Header
    QLabel *engineBadge_ = nullptr;
    QLabel *statusBadge_ = nullptr;
    QLabel *v2NoticeLabel_ = nullptr;
    PushButton *refreshStatusBtn_ = nullptr;

    // Navigation & pages
    CategoryList *sidebar_ = nullptr;
    QStackedWidget *pages_ = nullptr;

    // Page 0: Snapshot & Diff
    TextInput *scanPrefixInput_ = nullptr;
    CheckBox *scanKeysOnlyCheck_ = nullptr;
    NumberInput *scanRevisionSpin_ = nullptr;
    PushButton *scanRunBtn_ = nullptr;
    QTableWidget *scanTable_ = nullptr;

    TextInput *historyKeyInput_ = nullptr;
    NumberInput *historyStartRevSpin_ = nullptr;
    NumberInput *historyEndRevSpin_ = nullptr;
    TextInput *rollbackValueInput_ = nullptr;
    NumberInput *rollbackCurrentRevSpin_ = nullptr;
    PushButton *historyLoadBtn_ = nullptr;

    MultiLineInput *diffBaselineEdit_ = nullptr;
    MultiLineInput *diffTargetEdit_ = nullptr;
    QLabel *diffSummaryLabel_ = nullptr;
    QTableWidget *diffTable_ = nullptr;

    // Page 1: Lease & Watch
    TextInput *leaseIdInput_ = nullptr;
    NumberInput *leaseTtlSpin_ = nullptr;
    TextInput *leaseKeyInput_ = nullptr;
    TextInput *leaseValueInput_ = nullptr;
    CheckBox *leaseOnceCheck_ = nullptr;
    CheckBox *leaseListKeysCheck_ = nullptr;

    TextInput *watchTargetInput_ = nullptr;
    CheckBox *watchPrefixCheck_ = nullptr;
    NumberInput *watchRevSpin_ = nullptr;
    CheckBox *watchPrevKvCheck_ = nullptr;
    CheckBox *watchProgressCheck_ = nullptr;

    // Page 2: Cluster & Raft Diagnostics
    QLabel *clusterLiveSummary_ = nullptr;
    PushButton *memberStatusBtn_ = nullptr;
    PushButton *healthProbeBtn_ = nullptr;
    MultiLineInput *endpointStatusJsonEdit_ = nullptr;
    MultiLineInput *alarmsJsonEdit_ = nullptr;
    NumberInput *defaultQuotaMbSpin_ = nullptr;
    QLabel *healthBadge_ = nullptr;
    QLabel *healthSummaryLabel_ = nullptr;
    QTableWidget *membersTable_ = nullptr;
    MultiLineInput *healthAdviceEdit_ = nullptr;

    // Page 3: Compact, Alarms, Backup & RBAC
    NumberInput *compactRevSpin_ = nullptr;
    CheckBox *compactPhysicalCheck_ = nullptr;
    CheckBox *defragClusterCheck_ = nullptr;

    TextInput *backupSnapshotPathInput_ = nullptr;
    TextInput *backupDataDirInput_ = nullptr;
    TextInput *backupMemberNameInput_ = nullptr;
    TextInput *backupInitialClusterInput_ = nullptr;
    TextInput *backupClusterTokenInput_ = nullptr;
    TextInput *backupPeerUrlsInput_ = nullptr;
    CheckBox *backupSkipHashCheck_ = nullptr;

    TextInput *rbacUserInput_ = nullptr;
    TextInput *rbacRoleInput_ = nullptr;
    TextInput *rbacKeyInput_ = nullptr;
    CheckBox *rbacPrefixCheck_ = nullptr;
    Select *rbacPermSelect_ = nullptr;
    CheckBox *rbacGrantCheck_ = nullptr;

    // Console & Footer
    MultiLineInput *consoleOutput_ = nullptr;
    SingleLineStatusLabel *footerStatus_ = nullptr;
    PushButton *cancelBtn_ = nullptr;
    PushButton *closeBtn_ = nullptr;
};

} // namespace quesail::ui
