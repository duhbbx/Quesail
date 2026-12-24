// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "chrome_buttons.hpp"
#include "quesail/cancellation.hpp"
#include "quesail/types.hpp"
#include "quesail/zookeeper_dba.hpp"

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

class ZooKeeperToolsDialog final : public Dialog {
public:
    explicit ZooKeeperToolsDialog(const ConnectionProfile &profile,
                                  QWidget *parent = nullptr,
                                  int initialTab = 0,
                                  const QString &initialPath = {});
    ~ZooKeeperToolsDialog() override;

    void switchToPage(int index);
    int currentPageIndex() const;
    QString consoleText() const;
    void refreshThemeStyles();

    // Public test hooks
    void setSnapshotInputs(const QString &rootPath,
                           const QString &leftJson,
                           const QString &rightJson);
    void setAclInputs(const QString &path,
                      const QString &scheme,
                      const QString &id,
                      int perms,
                      bool recursive = false);
    void setMntrText(const QString &mntrText,
                     const QString &word = QStringLiteral("mntr"));

    QString previewSnapshotCommand();
    QString previewSnapshotDiff();
    QString previewLockScanCommand();
    QString previewSetAclScript();
    QString previewSetAclCommandJson();
    QString previewFourLetterProbeScript();
    QString previewZkCliScript();
    QString previewCleanupScript();
    QString previewMntrDiagnosis();

private:
    void buildUi(int initialTab);
    QWidget *buildHeaderCard();
    QWidget *buildSnapshotPage();
    QWidget *buildLockInspectorPage();
    QWidget *buildAclMatrixPage();
    QWidget *buildFourLetterPage();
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
                     std::function<void(const Cancellation &, QPointer<ZooKeeperToolsDialog>)> task);
    void finishWorkerWithError(const QString &error);

    QString effectivePath(TextInput *input) const;
    void onRefreshStatus();
    void onExportLiveSnapshot();
    void onExportSnapshotToFile();
    void onImportJsonInto(MultiLineInput *target, const QString &title);
    void onCompareSnapshots();

    void onScanLiveLocks();
    void onAnalyzeLocksFromSnapshot();
    void populateLockReport(const ZkEphemeralLockReport &report);

    void onReadLiveAcl();
    void onAddAclEntry();
    void onRemoveSelectedAclEntry();
    void refreshAclTable();

    void onParseFourLetter();

    ConnectionProfile profile_;
    QString initialPath_;
    Cancellation activeCancel_;
    QPointer<QThread> activeThread_;
    bool busy_ = false;

    QVector<QFrame *> cards_;
    QVector<ZkAclEntry> aclEntries_;
    ZkSubtreeSnapshot lastLiveSnapshot_;

    // Header
    QLabel *engineBadge_ = nullptr;
    QLabel *statusBadge_ = nullptr;
    PushButton *refreshStatusBtn_ = nullptr;

    // Navigation & pages
    CategoryList *sidebar_ = nullptr;
    QStackedWidget *pages_ = nullptr;

    // Page 0: ZNode Snapshot & Diff
    TextInput *snapRootInput_ = nullptr;
    NumberInput *snapMaxNodesSpin_ = nullptr;
    NumberInput *snapMaxDepthSpin_ = nullptr;
    PushButton *snapExportLiveBtn_ = nullptr;
    MultiLineInput *snapLeftEdit_ = nullptr;
    MultiLineInput *snapRightEdit_ = nullptr;
    QLabel *diffSummaryLabel_ = nullptr;
    QTableWidget *diffTable_ = nullptr;

    // Page 1: Ephemeral Nodes & Distributed Locks
    TextInput *lockRootInput_ = nullptr;
    NumberInput *lockMaxNodesSpin_ = nullptr;
    PushButton *lockScanLiveBtn_ = nullptr;
    QLabel *lockSummaryLabel_ = nullptr;
    QTableWidget *lockQueuesTable_ = nullptr;
    QTableWidget *ephemeralTable_ = nullptr;

    // Page 2: ACL Permission Matrix
    TextInput *aclPathInput_ = nullptr;
    NumberInput *aclVersionSpin_ = nullptr;
    CheckBox *aclRecursiveCheck_ = nullptr;
    PushButton *aclLoadLiveBtn_ = nullptr;
    Select *aclSchemeSelect_ = nullptr;
    TextInput *aclIdInput_ = nullptr;
    CheckBox *aclCreateCheck_ = nullptr;
    CheckBox *aclDeleteCheck_ = nullptr;
    CheckBox *aclReadCheck_ = nullptr;
    CheckBox *aclWriteCheck_ = nullptr;
    CheckBox *aclAdminCheck_ = nullptr;
    QTableWidget *aclTable_ = nullptr;

    // Page 3: 4LW & Cluster Ops
    Select *flwWordSelect_ = nullptr;
    MultiLineInput *flwInputEdit_ = nullptr;
    QLabel *healthSummaryLabel_ = nullptr;
    QLabel *healthBadge_ = nullptr;
    QTableWidget *healthAlertsTable_ = nullptr;
    TextInput *opsHostInput_ = nullptr;
    NumberInput *opsPortSpin_ = nullptr;
    TextInput *opsChrootInput_ = nullptr;
    CheckBox *opsDigestAuthCheck_ = nullptr;
    TextInput *cleanupDataDirInput_ = nullptr;
    TextInput *cleanupLogDirInput_ = nullptr;
    NumberInput *cleanupRetainSpin_ = nullptr;

    // Console & Footer
    MultiLineInput *consoleOutput_ = nullptr;
    SingleLineStatusLabel *footerStatus_ = nullptr;
    PushButton *cancelBtn_ = nullptr;
    PushButton *closeBtn_ = nullptr;
};

} // namespace quesail::ui
