// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "chrome_buttons.hpp"
#include "quesail/cancellation.hpp"
#include "quesail/trino_dba.hpp"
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

class TrinoToolsDialog final : public Dialog {
public:
    explicit TrinoToolsDialog(const ConnectionProfile &profile, QWidget *parent = nullptr);
    ~TrinoToolsDialog() override;

    void switchToPage(int index);
    int currentPageIndex() const;
    QString consoleText() const;
    void refreshThemeStyles();

    void setKillQueryFormValues(const QString &queryId, const QString &reason = {});
    void setSessionFormValues(const QString &key, const QString &value);
    void setExplainFormValues(const QString &sql,
                              const QString &explainType = QStringLiteral("DISTRIBUTED"),
                              const QString &format = {});
    void setAnalyzeTableValue(const QString &tableRef);
    void setRefreshReflectionTableValue(const QString &tableRef);

    void previewNodesSql();
    void previewTasksSql();
    void previewQueriesSql();
    void previewKillQuerySql();
    void previewShowCatalogsSql();
    void previewCatalogMetadataSql();
    void previewShowSessionSql();
    void previewSetSessionSql();
    void previewExplainSql();
    void previewAnalyzeTableSql();
    void previewReflectionsSql();
    void previewRefreshReflectionsSql();

private:
    void buildUi();
    QWidget *buildHeaderCard();
    QWidget *buildNodesPage();
    QWidget *buildQueriesPage();
    QWidget *buildCatalogsAndSessionPage();
    QWidget *buildExplainAndStatsPage();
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
                     std::function<void(const Cancellation &, QPointer<TrinoToolsDialog>)> task);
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

    void onRefreshStatus();
    void onLoadNodes();
    void onLoadTasks();

    void onLoadQueries();
    void onKillQuery();

    void onLoadShowCatalogs();
    void onLoadCatalogMetadata();
    void onLoadSessionProps();
    void onApplySessionProp();

    void onRunExplain();
    void onRunAnalyzeTable();
    void onLoadReflections();
    void onRefreshReflections();

    void populateNodesTable(const QVector<TrinoDbaNodeInfo> &nodes);
    void populateTasksTable(const QVector<TrinoDbaTaskInfo> &tasks);
    void populateQueriesTable(const QVector<TrinoDbaQueryInfo> &queries);
    void populateCatalogsTable(const QVector<TrinoDbaCatalogInfo> &catalogs);
    void populateSessionTable(const QVector<TrinoDbaSessionPropInfo> &props);
    void populateReflectionsTable(const QVector<TrinoDbaReflectionInfo> &reflections);

    ConnectionProfile profile_;
    TrinoDbaEngine engine_ = TrinoDbaEngine::Trino;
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

    // Page 0: Worker Nodes & Memory Pool / Tasks
    NumberInput *nodesLimitSpin_ = nullptr;
    QTableWidget *nodesTable_ = nullptr;
    PushButton *nodesLoadBtn_ = nullptr;

    Select *taskStateSelect_ = nullptr;
    NumberInput *tasksLimitSpin_ = nullptr;
    QTableWidget *tasksTable_ = nullptr;
    PushButton *tasksLoadBtn_ = nullptr;

    // Page 1: Active Queries & Kill
    Select *queryStateSelect_ = nullptr;
    TextInput *queryUserInput_ = nullptr;
    NumberInput *queryLimitSpin_ = nullptr;
    QTableWidget *queriesTable_ = nullptr;
    QVector<TrinoDbaQueryInfo> queryEntries_;
    PushButton *queriesLoadBtn_ = nullptr;

    TextInput *killQueryIdInput_ = nullptr;
    TextInput *killReasonInput_ = nullptr;
    PushButton *killQueryExecBtn_ = nullptr;

    // Page 2: Catalogs, Connectors & Session Properties
    QTableWidget *catalogsTable_ = nullptr;
    PushButton *showCatalogsLoadBtn_ = nullptr;
    PushButton *catalogMetaLoadBtn_ = nullptr;

    TextInput *sessionFilterInput_ = nullptr;
    QTableWidget *sessionTable_ = nullptr;
    QVector<TrinoDbaSessionPropInfo> sessionEntries_;
    PushButton *sessionLoadBtn_ = nullptr;

    TextInput *sessionKeyInput_ = nullptr;
    TextInput *sessionValueInput_ = nullptr;
    PushButton *sessionApplyBtn_ = nullptr;

    // Page 3: Execution Plan, Statistics & Dremio Reflections
    Select *explainTypeSelect_ = nullptr;
    Select *explainFormatSelect_ = nullptr;
    MultiLineInput *explainSqlInput_ = nullptr;
    PushButton *explainRunBtn_ = nullptr;

    TextInput *analyzeTableInput_ = nullptr;
    PushButton *analyzeRunBtn_ = nullptr;

    TextInput *reflectionFilterInput_ = nullptr;
    NumberInput *reflectionLimitSpin_ = nullptr;
    QTableWidget *reflectionsTable_ = nullptr;
    QVector<TrinoDbaReflectionInfo> reflectionEntries_;
    TextInput *refreshReflectionTableInput_ = nullptr;
    PushButton *reflectionsLoadBtn_ = nullptr;
    PushButton *refreshReflectionsBtn_ = nullptr;

    // Console & Footer
    MultiLineInput *consoleOutput_ = nullptr;
    SingleLineStatusLabel *footerStatus_ = nullptr;
    PushButton *cancelBtn_ = nullptr;
    PushButton *closeBtn_ = nullptr;
};

} // namespace quesail::ui
