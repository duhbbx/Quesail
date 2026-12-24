// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "chrome_buttons.hpp"
#include "quesail/cancellation.hpp"
#include "quesail/tdengine_dba.hpp"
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

class TdengineToolsDialog final : public Dialog {
public:
    explicit TdengineToolsDialog(const ConnectionProfile &profile, QWidget *parent = nullptr);
    ~TdengineToolsDialog() override;

    void switchToPage(int index);
    int currentPageIndex() const;
    QString consoleText() const;
    void refreshThemeStyles();

    void previewDnodesSql();
    void previewAlterDatabaseSql();
    void previewFlushDatabaseSql();
    void previewKillQuerySql();
    void previewTaosdumpCli();

    void setAlterDatabaseFormValues(const QString &database,
                                    const QString &keep,
                                    const QString &duration,
                                    int comp,
                                    int buffer = -1,
                                    int replica = -1,
                                    const QString &cacheModel = {});
    void setKillQueryId(const QString &queryId);
    void setTaosdumpFormValues(const QString &database,
                               const QString &targetDir,
                               bool allDatabases = false,
                               bool schemaOnly = false,
                               bool importMode = false,
                               bool useRest = false);

private:
    void buildUi();
    QWidget *buildHeaderCard();
    QWidget *buildClusterNodesPage();
    QWidget *buildSchemaStatsPage();
    QWidget *buildRetentionPage();
    QWidget *buildQueriesAndToolsPage();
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
                     std::function<void(const Cancellation &, QPointer<TdengineToolsDialog>)> task);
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

    // Page 0 handlers
    void onRefreshStatus();
    void onLoadDnodes();
    void onLoadMnodes();
    void onLoadVgroups();
    void onLoadQnodes();

    // Page 1 handlers
    void onPreviewInsStablesSql();
    void onLoadShowStables();
    void onLoadInsStables();
    void onPreviewInsTablesSql();
    void onLoadInsTables();
    void onPreviewInsDatabasesSql();
    void onLoadInsDatabases();

    // Page 2 handlers
    void onLoadDatabases();
    void onApplyAlterDatabase();
    void onApplyFlushDatabase();

    // Page 3 handlers
    void onLoadQueries();
    void onKillQuery();
    void onLoadTopics();
    void onLoadStreams();

    // Table populators
    void populateDnodeTable(const QVector<TdengineDbaDnodeInfo> &rows);
    void populateMnodeTable(const QVector<TdengineDbaMnodeInfo> &rows);
    void populateVgroupTable(const QVector<TdengineDbaVgroupInfo> &rows);
    void populateQnodeTable(const QVector<TdengineDbaQnodeInfo> &rows);
    void populateStableTable(const QVector<TdengineDbaStableInfo> &rows);
    void populateSubtableTable(const QVector<TdengineDbaSubtableInfo> &rows);
    void populateDbStatTable(const QVector<TdengineDbaDatabaseInfo> &rows);
    void populateDbRetentionTable(const QVector<TdengineDbaDatabaseInfo> &rows);
    void populateQueryTable(const QVector<TdengineDbaQueryInfo> &rows);
    void populateTopicTable(const QVector<TdengineDbaTopicInfo> &rows);
    void populateStreamTable(const QVector<TdengineDbaStreamInfo> &rows);

    ConnectionProfile profile_;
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

    // Page 0: Cluster Nodes & Vnodes
    QTableWidget *dnodeTable_ = nullptr;
    QTableWidget *mnodeTable_ = nullptr;
    TextInput *vgroupDbInput_ = nullptr;
    QTableWidget *vgroupTable_ = nullptr;
    QTableWidget *qnodeTable_ = nullptr;
    PushButton *dnodeLoadBtn_ = nullptr;
    PushButton *mnodeLoadBtn_ = nullptr;
    PushButton *vgroupLoadBtn_ = nullptr;
    PushButton *qnodeLoadBtn_ = nullptr;

    // Page 1: Supertables, Subtables & Database Stats
    TextInput *stableDbInput_ = nullptr;
    TextInput *stableNameInput_ = nullptr;
    NumberInput *stableLimitSpin_ = nullptr;
    QTableWidget *stableTable_ = nullptr;
    PushButton *showStablesBtn_ = nullptr;
    PushButton *insStablesBtn_ = nullptr;

    TextInput *subtableDbInput_ = nullptr;
    TextInput *subtableStableInput_ = nullptr;
    TextInput *subtableNameInput_ = nullptr;
    NumberInput *subtableLimitSpin_ = nullptr;
    QTableWidget *subtableTable_ = nullptr;
    PushButton *insTablesBtn_ = nullptr;

    TextInput *dbStatFilterInput_ = nullptr;
    NumberInput *dbStatLimitSpin_ = nullptr;
    QTableWidget *dbStatTable_ = nullptr;
    PushButton *insDatabasesBtn_ = nullptr;

    // Page 2: TTL, Retention Policy & Compression
    QTableWidget *dbRetentionTable_ = nullptr;
    QVector<TdengineDbaDatabaseInfo> dbRetentionEntries_;
    PushButton *dbRefreshBtn_ = nullptr;
    TextInput *alterDbNameInput_ = nullptr;
    TextInput *alterKeepInput_ = nullptr;
    TextInput *alterDurationInput_ = nullptr;
    Select *alterCompSelect_ = nullptr;
    NumberInput *alterBufferSpin_ = nullptr;
    Select *alterReplicaSelect_ = nullptr;
    Select *alterCacheModelSelect_ = nullptr;
    PushButton *alterPreviewBtn_ = nullptr;
    PushButton *alterApplyBtn_ = nullptr;
    PushButton *flushPreviewBtn_ = nullptr;
    PushButton *flushApplyBtn_ = nullptr;

    // Page 3: Live Queries, Topics, Streams & taosdump CLI
    QTableWidget *queryTable_ = nullptr;
    QVector<TdengineDbaQueryInfo> queryEntries_;
    PushButton *queryLoadBtn_ = nullptr;
    TextInput *killQueryIdInput_ = nullptr;
    PushButton *killQueryPreviewBtn_ = nullptr;
    PushButton *killQueryBtn_ = nullptr;

    QTableWidget *topicTable_ = nullptr;
    PushButton *topicLoadBtn_ = nullptr;
    QTableWidget *streamTable_ = nullptr;
    PushButton *streamLoadBtn_ = nullptr;

    TextInput *dumpDbInput_ = nullptr;
    TextInput *dumpTablesInput_ = nullptr;
    TextInput *dumpDirInput_ = nullptr;
    TextInput *dumpConfigDirInput_ = nullptr;
    TextInput *dumpStartInput_ = nullptr;
    TextInput *dumpEndInput_ = nullptr;
    NumberInput *dumpThreadsSpin_ = nullptr;
    CheckBox *dumpAllDbCheck_ = nullptr;
    CheckBox *dumpSchemaOnlyCheck_ = nullptr;
    CheckBox *dumpImportCheck_ = nullptr;
    CheckBox *dumpRestCheck_ = nullptr;
    CheckBox *dumpIncludePwdCheck_ = nullptr;
    PushButton *dumpPreviewBtn_ = nullptr;
    PushButton *dumpCopyBtn_ = nullptr;

    // Console & Footer
    MultiLineInput *consoleOutput_ = nullptr;
    SingleLineStatusLabel *footerStatus_ = nullptr;
    PushButton *cancelBtn_ = nullptr;
    PushButton *closeBtn_ = nullptr;
};

} // namespace quesail::ui
