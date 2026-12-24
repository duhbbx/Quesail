// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "chrome_buttons.hpp"
#include "quesail/cancellation.hpp"
#include "quesail/nacos_dba.hpp"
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

class NacosToolsDialog final : public Dialog {
public:
    explicit NacosToolsDialog(const ConnectionProfile &profile,
                              QWidget *parent = nullptr,
                              int initialTab = 0,
                              const QString &initialNamespace = {},
                              const QString &initialDataId = {});
    ~NacosToolsDialog() override;

    void switchToPage(int index);
    int currentPageIndex() const;
    QString consoleText() const;
    void refreshThemeStyles();

    void setDiffInputs(const QString &sourceNamespace,
                       const QString &targetNamespace,
                       const QString &groupName,
                       const QString &dataId,
                       const QString &sourceContent,
                       const QString &targetContent);
    void setFormatInputs(const QString &namespaceId,
                         const QString &groupName,
                         const QString &dataId,
                         const QString &content,
                         const QString &sourceFormat,
                         const QString &targetFormat,
                         const QString &historyId = {});
    void setServiceInputs(const QString &namespaceId,
                          const QString &groupName,
                          const QString &serviceName,
                          const QString &rawInstancesJson);

    void previewSyncCommands();
    void previewSyncScript();
    void previewValidateAndConvert();
    void previewHistoryCommand();
    void previewHistoryScript();
    void previewRollbackScript();
    void previewListenerScript();
    void previewInstanceListScript();
    void previewInstanceUpdateScript();
    void previewClusterHealthScript();
    void previewNamespaceScript();
    void previewRbacScript();

private:
    void buildUi();
    QWidget *buildHeaderCard();
    QWidget *buildDiffSyncPage();
    QWidget *buildFormatHistoryPage();
    QWidget *buildServiceHealthPage();
    QWidget *buildClusterRbacPage();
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
                     std::function<void(const Cancellation &, QPointer<NacosToolsDialog>)> task);
    void finishWorkerWithError(const QString &error);
    void previewText(const QString &title, const QString &body, const QString &statusMsg);

    NacosConfigDiffReport buildCurrentDiffReport() const;
    NacosHistoryQueryOptions currentHistoryOptions() const;
    NacosInstanceUpdateOptions currentInstanceUpdateOptions() const;
    NacosRbacScriptOptions currentRbacOptions() const;

    void onRefreshServerState();
    void onCompareConfigs();
    void onLoadLiveDiffConfigs();
    void onValidateConfig();
    void onConvertConfig();
    void onLoadLiveHistory();
    void onCheckListeners();
    void onInspectServiceHealth();
    void onLoadLiveServices();
    void onParseClusterNodes();

    void populateDiffTable(const NacosConfigDiffReport &report);
    void populateListenersTable(const NacosListenerConsistencyReport &report);
    void populateInstancesTable(const NacosServiceHealthReport &report);
    void populateClusterNodesTable(const QVector<NacosClusterNodeInfo> &nodes);

    ConnectionProfile profile_;
    QString initialNamespace_;
    QString initialDataId_;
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

    // Page 0: Cross-Namespace / Cross-Group Diff & Sync
    TextInput *diffSourceNsInput_ = nullptr;
    TextInput *diffTargetNsInput_ = nullptr;
    TextInput *diffGroupInput_ = nullptr;
    TextInput *diffDataIdInput_ = nullptr;
    TextInput *diffTargetIdInput_ = nullptr;
    TextInput *diffTargetModifiedInput_ = nullptr;
    Select *diffTypeSelect_ = nullptr;
    CheckBox *diffIncludeDeletesCheck_ = nullptr;
    MultiLineInput *diffSourceContent_ = nullptr;
    MultiLineInput *diffTargetContent_ = nullptr;
    QLabel *diffSummaryLabel_ = nullptr;
    QTableWidget *diffTable_ = nullptr;
    PushButton *diffLoadLiveBtn_ = nullptr;

    // Page 1: Format Validator, Converter, History/Rollback & Listener MD5
    TextInput *fmtNsInput_ = nullptr;
    TextInput *fmtGroupInput_ = nullptr;
    TextInput *fmtDataIdInput_ = nullptr;
    TextInput *fmtHistoryIdInput_ = nullptr;
    Select *fmtSourceSelect_ = nullptr;
    Select *fmtTargetSelect_ = nullptr;
    MultiLineInput *fmtContentInput_ = nullptr;
    QLabel *fmtResultLabel_ = nullptr;
    MultiLineInput *listenerInput_ = nullptr;
    QLabel *listenerSummaryLabel_ = nullptr;
    QTableWidget *listenerTable_ = nullptr;
    PushButton *historyLoadLiveBtn_ = nullptr;

    // Page 2: Service Registry & Instance Health
    TextInput *svcNsInput_ = nullptr;
    TextInput *svcGroupInput_ = nullptr;
    TextInput *svcNameInput_ = nullptr;
    CheckBox *svcHealthyOnlyCheck_ = nullptr;
    MultiLineInput *svcInstancesJsonInput_ = nullptr;
    QLabel *svcHealthSummaryLabel_ = nullptr;
    QTableWidget *svcInstancesTable_ = nullptr;
    PushButton *svcLoadLiveBtn_ = nullptr;

    TextInput *instIpInput_ = nullptr;
    NumberInput *instPortSpin_ = nullptr;
    TextInput *instClusterInput_ = nullptr;
    DecimalInput *instWeightSpin_ = nullptr;
    CheckBox *instEnabledCheck_ = nullptr;
    CheckBox *instEphemeralCheck_ = nullptr;

    // Page 3: Cluster Nodes / Raft Health & RBAC Maintenance
    CheckBox *clusterIncludeV2Check_ = nullptr;
    MultiLineInput *clusterNodesJsonInput_ = nullptr;
    QLabel *clusterSummaryLabel_ = nullptr;
    QTableWidget *clusterNodesTable_ = nullptr;

    TextInput *rbacNsIdInput_ = nullptr;
    TextInput *rbacNsNameInput_ = nullptr;
    TextInput *rbacNsDescInput_ = nullptr;
    TextInput *rbacUserInput_ = nullptr;
    TextInput *rbacRoleInput_ = nullptr;
    TextInput *rbacResourceInput_ = nullptr;
    Select *rbacActionSelect_ = nullptr;

    // Console & Footer
    MultiLineInput *consoleOutput_ = nullptr;
    SingleLineStatusLabel *footerStatus_ = nullptr;
    PushButton *cancelBtn_ = nullptr;
    PushButton *closeBtn_ = nullptr;
};

} // namespace quesail::ui
