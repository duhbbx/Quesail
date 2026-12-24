// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "chrome_buttons.hpp"
#include "quesail/analytics_dw_dba.hpp"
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

class AnalyticsDwToolsDialog final : public Dialog {
public:
    explicit AnalyticsDwToolsDialog(const ConnectionProfile &profile, QWidget *parent = nullptr);
    ~AnalyticsDwToolsDialog() override;

    void switchToPage(int index);
    int currentPageIndex() const;
    QString consoleText() const;
    void refreshThemeStyles();

    AnalyticsDwDbaEngine engine() const { return engine_; }

    void setStorageFormValues(const QString &schemaName,
                              const QString &tableName,
                              bool deepOption = false);
    void setKillSessionId(const QString &sessionOrQueryId);
    void setExportFormValues(const QString &schemaName,
                             const QString &tableName,
                             const QString &targetPath,
                             const QString &format = QStringLiteral("parquet"),
                             bool remoteTarget = false);

    void previewNodesSql();
    void previewResourcesSql();
    void previewStorageSql();
    void previewOptimizeSql();
    void previewSessionsSql();
    void previewKillSessionSql();
    void previewAnalyzeStatsSql();
    void previewExportSqlTemplate();
    void previewExportCliTemplate();

private:
    void buildUi();
    QWidget *buildHeaderCard();
    QWidget *buildNodesAndResourcesPage();
    QWidget *buildStorageAndProjectionPage();
    QWidget *buildSlowQueriesAndSessionsPage();
    QWidget *buildStatsAndExportPage();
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
                     std::function<void(const Cancellation &, QPointer<AnalyticsDwToolsDialog>)> task);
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

    AnalyticsDwDbaExportSpec currentExportSpec() const;

    void onRefreshStatus();
    void onLoadNodes();
    void onLoadResources();
    void onLoadStorage();
    void onExecuteOptimize();
    void onLoadSessions();
    void onExecuteKillSession();
    void onExecuteAnalyzeStats();

    void populateNodesTable(const QVector<AnalyticsDwDbaNodeInfo> &items);
    void populateResourcesTable(const QVector<AnalyticsDwDbaResourceInfo> &items);
    void populateStorageTable(const QVector<AnalyticsDwDbaStorageInfo> &items);
    void populateSessionsTable(const QVector<AnalyticsDwDbaSessionInfo> &items);

    ConnectionProfile profile_;
    AnalyticsDwDbaEngine engine_ = AnalyticsDwDbaEngine::Databend;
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

    // Page 0: Cluster Nodes & Resources
    NumberInput *nodesLimitSpin_ = nullptr;
    QTableWidget *nodesTable_ = nullptr;
    PushButton *nodesLoadBtn_ = nullptr;

    TextInput *resourceFilterInput_ = nullptr;
    NumberInput *resourceLimitSpin_ = nullptr;
    QTableWidget *resourcesTable_ = nullptr;
    PushButton *resourcesLoadBtn_ = nullptr;

    // Page 1: Storage, Compaction & Projection
    TextInput *storageSchemaInput_ = nullptr;
    TextInput *storageTableInput_ = nullptr;
    NumberInput *storageLimitSpin_ = nullptr;
    CheckBox *optimizeDeepCheck_ = nullptr;
    QTableWidget *storageTable_ = nullptr;
    QVector<AnalyticsDwDbaStorageInfo> storageEntries_;
    PushButton *storageLoadBtn_ = nullptr;
    PushButton *optimizeExecBtn_ = nullptr;

    // Page 2: Slow Queries & Session Kill
    DecimalInput *sessionMinThresholdSpin_ = nullptr;
    NumberInput *sessionLimitSpin_ = nullptr;
    QTableWidget *sessionsTable_ = nullptr;
    QVector<AnalyticsDwDbaSessionInfo> sessionEntries_;
    PushButton *sessionsLoadBtn_ = nullptr;

    TextInput *killSessionIdInput_ = nullptr;
    PushButton *killSessionExecBtn_ = nullptr;

    // Page 3: Statistics Maintenance & Redacted Export Wizard
    TextInput *statsSchemaInput_ = nullptr;
    TextInput *statsTableInput_ = nullptr;
    TextInput *statsColumnsInput_ = nullptr;
    PushButton *statsExecBtn_ = nullptr;

    TextInput *exportSchemaInput_ = nullptr;
    TextInput *exportTableInput_ = nullptr;
    TextInput *exportPathInput_ = nullptr;
    Select *exportFormatSelect_ = nullptr;
    CheckBox *exportRemoteCheck_ = nullptr;

    // Console & Footer
    MultiLineInput *consoleOutput_ = nullptr;
    SingleLineStatusLabel *footerStatus_ = nullptr;
    PushButton *cancelBtn_ = nullptr;
    PushButton *closeBtn_ = nullptr;
};

} // namespace quesail::ui
