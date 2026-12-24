// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "chrome_buttons.hpp"
#include "quesail/cancellation.hpp"
#include "quesail/consul_dba.hpp"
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

class ConsulToolsDialog final : public Dialog {
public:
    explicit ConsulToolsDialog(const ConnectionProfile &profile,
                               QWidget *parent = nullptr,
                               int initialTab = 0,
                               const QString &initialPrefix = {});
    ~ConsulToolsDialog() override;

    void switchToPage(int index);
    int currentPageIndex() const;
    QString consoleText() const;
    void refreshThemeStyles();

    void setSnapshotInputs(const QString &prefix,
                           const QString &dc = {},
                           const QString &baselineJson = {},
                           const QString &targetJson = {});
    void setTxnInputs(const QString &verb,
                      const QString &key,
                      const QString &value = {},
                      quint64 flags = 0,
                      quint64 index = 0);
    void setSessionInputs(const QString &sessionId,
                          const QString &lockKey = {},
                          const QString &lockValue = {},
                          const QString &name = {},
                          const QString &node = {},
                          const QString &ttl = QStringLiteral("30s"),
                          const QString &behavior = QStringLiteral("release"),
                          int lockDelaySec = 15);
    void setSnapshotCliInputs(const QString &snapshotPath,
                              const QString &dc = {},
                              bool stale = false,
                              bool verifyTls = true);

    void previewKvKeysCommand();
    void previewKvListCommand();
    void previewSnapshotJsonExport();
    void previewSnapshotYamlExport();
    void previewSnapshotDiff();
    void previewTxnCommand();
    void previewHealthChecksScript();
    void previewCatalogServicesScript();
    void previewSessionListScript();
    void previewSessionCreateScript();
    void previewSessionDestroyScript();
    void previewLockAcquireScript();
    void previewLockReleaseScript();
    void previewIntentionsAuditScript();
    void previewAclAuditScript();
    void previewClusterHealthScript();
    void previewSnapshotSaveScript();
    void previewSnapshotRestoreScript();
    void previewSnapshotInspectScript();

private:
    void buildUi(const QString &initialPrefix);
    QWidget *buildHeaderCard();
    QWidget *buildKvSnapshotPage(const QString &initialPrefix);
    QWidget *buildHealthPage();
    QWidget *buildSessionLockPage();
    QWidget *buildAclClusterPage();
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
                     std::function<void(const Cancellation &, QPointer<ConsulToolsDialog>)> task);
    void finishWorkerWithError(const QString &error);
    void runLiveCommand(const QString &taskLabel,
                        const QString &title,
                        const QJsonObject &command,
                        int maxRows,
                        std::function<void(const QueryResult &)> onSuccess);
    void previewBlock(const QString &title, const QString &body, const QString &statusMsg);

    ConsulSnapshotCliOptions currentSnapshotCliOptions() const;
    QVector<ConsulTxnKvOp> currentTxnOps() const;

    void onScanKvKeys();
    void onLoadKvSnapshot();
    void onLoadBaselineFromTable();
    void onLoadTargetFromTable();
    void onAnalyzeHealthJson();
    void onParseSessionsJson();
    void onLoadAclSelf();
    void onLoadAclPolicies();

    void populateKvTable(const ConsulKvSnapshot &snapshot);
    void populateDiffTable(const ConsulKvDiffReport &report);
    void populateHealthTables(const ConsulClusterHealthReport &report);
    void populateSessionsTable(const QVector<ConsulSessionInfo> &sessions);
    void recolorSemanticTables();

    ConnectionProfile profile_;
    Cancellation activeCancel_;
    QPointer<QThread> activeThread_;
    bool busy_ = false;
    ConsulKvSnapshot lastKvSnapshot_;
    ConsulKvDiffReport lastDiffReport_;
    ConsulClusterHealthReport lastHealthReport_;

    QVector<QFrame *> cards_;

    // Header
    QLabel *engineBadge_ = nullptr;
    QLabel *statusBadge_ = nullptr;
    PushButton *refreshStatusBtn_ = nullptr;

    // Navigation & pages
    CategoryList *sidebar_ = nullptr;
    QStackedWidget *pages_ = nullptr;

    // Page 0: KV Snapshot & Diff + /v1/txn
    TextInput *kvPrefixInput_ = nullptr;
    TextInput *kvDcInput_ = nullptr;
    TextInput *kvNsInput_ = nullptr;
    TextInput *kvPartitionInput_ = nullptr;
    QTableWidget *kvTable_ = nullptr;
    PushButton *kvScanKeysBtn_ = nullptr;
    PushButton *kvLoadListBtn_ = nullptr;

    MultiLineInput *diffBaselineInput_ = nullptr;
    MultiLineInput *diffTargetInput_ = nullptr;
    QLabel *diffSummaryLabel_ = nullptr;
    QTableWidget *diffTable_ = nullptr;

    Select *txnVerbSelect_ = nullptr;
    TextInput *txnKeyInput_ = nullptr;
    TextInput *txnValueInput_ = nullptr;
    TextInput *txnFlagsInput_ = nullptr;
    TextInput *txnIndexInput_ = nullptr;

    // Page 1: Service & Health Checks
    TextInput *healthServiceFilter_ = nullptr;
    Select *healthStateFilter_ = nullptr;
    MultiLineInput *healthJsonInput_ = nullptr;
    QLabel *healthSummaryLabel_ = nullptr;
    QTableWidget *healthServicesTable_ = nullptr;
    QTableWidget *healthChecksTable_ = nullptr;

    // Page 2: Session & Distributed Lock
    MultiLineInput *sessionJsonInput_ = nullptr;
    QTableWidget *sessionsTable_ = nullptr;
    TextInput *sessionIdInput_ = nullptr;
    TextInput *sessionNameInput_ = nullptr;
    TextInput *sessionNodeInput_ = nullptr;
    TextInput *sessionTtlInput_ = nullptr;
    Select *sessionBehaviorSelect_ = nullptr;
    NumberInput *sessionLockDelaySpin_ = nullptr;
    TextInput *lockKeyInput_ = nullptr;
    TextInput *lockValueInput_ = nullptr;

    // Page 3: ACL, Cluster & Snapshot CLI
    QLabel *aclSelfSummaryLabel_ = nullptr;
    PushButton *aclSelfBtn_ = nullptr;
    PushButton *aclPoliciesBtn_ = nullptr;
    TextInput *snapshotPathInput_ = nullptr;
    TextInput *snapshotDcInput_ = nullptr;
    TextInput *snapshotCaFileInput_ = nullptr;
    CheckBox *snapshotStaleCheck_ = nullptr;
    CheckBox *snapshotVerifyTlsCheck_ = nullptr;

    // Console & Footer
    MultiLineInput *consoleOutput_ = nullptr;
    SingleLineStatusLabel *footerStatus_ = nullptr;
    PushButton *cancelBtn_ = nullptr;
    PushButton *closeBtn_ = nullptr;
};

} // namespace quesail::ui
