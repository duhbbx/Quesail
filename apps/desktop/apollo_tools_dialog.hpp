// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "chrome_buttons.hpp"
#include "quesail/apollo_dba.hpp"
#include "quesail/cancellation.hpp"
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

class ApolloToolsDialog final : public Dialog {
public:
    explicit ApolloToolsDialog(const ConnectionProfile &profile,
                               QWidget *parent = nullptr,
                               int initialTab = 0,
                               const QString &initialAppId = {},
                               const QString &initialNamespace = {});
    ~ApolloToolsDialog() override;

    void switchToPage(int index);
    int currentPageIndex() const;
    QString consoleText() const;
    void refreshThemeStyles();

    void setScopeInputs(const QString &appId,
                        const QString &env,
                        const QString &cluster,
                        const QString &namespaceName,
                        const QString &operatorName = {});
    void setDiffInputs(const QString &draftJson, const QString &publishedJson);
    void setSyncInputs(const QString &sourceJson,
                       const QString &targetJson,
                       const QString &targetEnv = QStringLiteral("PRO"),
                       bool includeDeletes = false);
    void setFormatInputs(const QString &content,
                         ApolloConfigFormat from,
                         ApolloConfigFormat to);
    void setReleaseInputs(const QString &title,
                          const QString &comment,
                          bool emergency = false,
                          const QString &releaseId = {},
                          const QString &grayAppId = {},
                          const QString &grayIps = {},
                          const QString &grayLabels = {});
    void setInstancesJson(const QString &instancesJson, const QString &latestReleaseKey);

    void previewNamespaceItemsCommand();
    void previewDraftDiff();
    void previewSyncCommands();
    void previewSyncScript();
    void previewFormatValidation();
    void previewFormatConversion();
    void previewPublishCommand();
    void previewPublishScript();
    void previewRollbackCommand();
    void previewRollbackScript();
    void previewGrayBranchScript();
    void previewInstancesAnalysis();
    void previewInspectScript();

private:
    void buildUi(int initialTab);
    QWidget *buildHeaderCard();
    QWidget *buildDraftDiffPage();
    QWidget *buildSyncFormatPage();
    QWidget *buildReleaseGrayPage();
    QWidget *buildInstancesOpsPage();
    QWidget *buildConsoleCard();
    QWidget *buildFooterBar();
    QWidget *wrapInScrollPage(QWidget *content);
    QFrame *makeCard(QWidget *parent);
    QTableWidget *makeStyledTable(const QStringList &headers,
                                  const QVector<int> &widths,
                                  const QString &objectName,
                                  QWidget *parent);

    ApolloScope currentScope() const;
    ApolloScope currentTargetScope() const;
    QVector<ApolloGrayRule> currentGrayRules() const;
    ApolloConfigFormat selectedFormat(Select *combo) const;

    void appendConsole(const QString &text);
    void setStatusMessage(const QString &text, const QString &tone = {});
    void setHeaderBadge(const QString &text, const QString &kind);
    void setBusy(bool busy, const QString &message = {});
    void cancelActiveTask();
    void startWorker(const QString &taskLabel,
                     std::function<void(const Cancellation &, QPointer<ApolloToolsDialog>)> task);
    void finishWorkerWithError(const QString &error);
    void runApolloCommand(const QString &taskLabel,
                          const QString &title,
                          const QJsonObject &command,
                          std::function<void(const QueryResult &)> onSuccess);
    void populateDiffTable(QTableWidget *table, const ApolloDiffSummary &summary);
    void populateInstancesAnalysis(const ApolloInstanceAnalysis &analysis);

    void onRefreshStatus();
    void onLoadNamespaceItems();
    void onLoadLatestRelease();
    void onLoadAllReleases();
    void onExecutePublish();
    void onExecuteRollback();
    void onLoadInstances();

    ConnectionProfile profile_;
    QString initialAppId_;
    QString initialNamespace_;
    Cancellation activeCancel_;
    QPointer<QThread> activeThread_;
    bool busy_ = false;

    QVector<QFrame *> cards_;

    // Header
    QLabel *engineBadge_ = nullptr;
    QLabel *statusBadge_ = nullptr;
    PushButton *refreshStatusBtn_ = nullptr;

    // Navigation
    CategoryList *sidebar_ = nullptr;
    QStackedWidget *pages_ = nullptr;

    // Page 0: Namespace & Draft Diff
    TextInput *appIdInput_ = nullptr;
    Select *envSelect_ = nullptr;
    TextInput *clusterInput_ = nullptr;
    TextInput *namespaceInput_ = nullptr;
    TextInput *operatorInput_ = nullptr;
    PushButton *loadItemsBtn_ = nullptr;
    PushButton *loadLatestRelBtn_ = nullptr;
    PushButton *loadAllRelBtn_ = nullptr;
    MultiLineInput *draftJsonInput_ = nullptr;
    MultiLineInput *publishedJsonInput_ = nullptr;
    QLabel *diffSummaryLabel_ = nullptr;
    QTableWidget *diffTable_ = nullptr;

    // Page 1: Cross-Env Sync & Format Validator
    Select *targetEnvSelect_ = nullptr;
    TextInput *targetClusterInput_ = nullptr;
    TextInput *targetNamespaceInput_ = nullptr;
    CheckBox *syncDeleteCheck_ = nullptr;
    MultiLineInput *syncSourceInput_ = nullptr;
    MultiLineInput *syncTargetInput_ = nullptr;
    QLabel *syncSummaryLabel_ = nullptr;
    QTableWidget *syncDiffTable_ = nullptr;
    Select *formatFromSelect_ = nullptr;
    Select *formatToSelect_ = nullptr;
    MultiLineInput *formatInput_ = nullptr;
    MultiLineInput *formatOutput_ = nullptr;
    QLabel *formatStatusLabel_ = nullptr;

    // Page 2: Release, Gray Branch & Rollback
    TextInput *releaseTitleInput_ = nullptr;
    TextInput *releaseCommentInput_ = nullptr;
    CheckBox *emergencyPublishCheck_ = nullptr;
    PushButton *publishExecBtn_ = nullptr;
    TextInput *grayBranchInput_ = nullptr;
    TextInput *grayClientAppInput_ = nullptr;
    TextInput *grayIpsInput_ = nullptr;
    TextInput *grayLabelsInput_ = nullptr;
    TextInput *rollbackIdInput_ = nullptr;
    PushButton *rollbackExecBtn_ = nullptr;

    // Page 3: Client Instances & Ops
    TextInput *latestReleaseKeyInput_ = nullptr;
    MultiLineInput *instancesJsonInput_ = nullptr;
    PushButton *loadInstancesBtn_ = nullptr;
    QLabel *instanceHealthBadge_ = nullptr;
    QLabel *instanceSummaryLabel_ = nullptr;
    QTableWidget *versionDistTable_ = nullptr;
    QTableWidget *outdatedInstTable_ = nullptr;

    // Console & Footer
    MultiLineInput *consoleOutput_ = nullptr;
    SingleLineStatusLabel *footerStatus_ = nullptr;
    PushButton *cancelBtn_ = nullptr;
    PushButton *closeBtn_ = nullptr;
};

} // namespace quesail::ui
