// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "chrome_buttons.hpp"
#include "quesail/cancellation.hpp"
#include "quesail/cn_pg_dba.hpp"
#include "quesail/types.hpp"
#include "workspace_pane.hpp"

#include <QJsonObject>
#include <QPointer>
#include <QVector>
#include <functional>

class MainWindow;
class QFrame;
class QLabel;
class QStackedWidget;
class QTableWidget;
class QThread;
class QWidget;

namespace quesail::ui {

class Select;
class OpenGaussClusterMonitorPage;
class ClusterSqlBroadcastPage;

class CnPgToolsPane final : public WorkspacePane {
    Q_OBJECT

public:
    explicit CnPgToolsPane(const ConnectionProfile &profile,
                           bool embeddedInTab = true,
                           QWidget *parent = nullptr);
    ~CnPgToolsPane() override;

    DatabaseKind driver() const { return profile_.driver; }
    QString connectionKey() const;
    QJsonObject sessionState() const override;

    void switchToPage(int index);
    int currentPageIndex() const;
    QString consoleText() const;
    QString headerTitleText() const;
    QString headerEngineBadgeText() const;
    void previewCompatibilitySql();
    void previewDumpCommand();
    void previewRestoreCommand();
    void refreshThemeStyles();

signals:
    void closeRequested();

private:
    void buildUi();
    QWidget *buildHeaderCard();
    QWidget *buildCompatibilityAndParamsPage();
    QWidget *buildWdrAndSlowSqlPage();
    QWidget *buildReplicationAndLocksPage();
    QWidget *buildTablespaceAndBackupPage();
    QWidget *buildConsoleCard();
    QWidget *buildFooterBar();
    QWidget *wrapInScrollPage(QWidget *content);
    QFrame *makeCard(QWidget *parent);
    QTableWidget *makeStyledTable(const QStringList &headers,
                                  const QVector<int> &widths,
                                  QWidget *parent);

    void appendConsole(const QString &text);
    void setStatusMessage(const QString &text, const QString &tone = {});
    void setHeaderBadge(const QString &text, const QString &kind);
    void setBusy(bool busy, const QString &message = {});
    void cancelActiveTask();
    void startWorker(const QString &taskLabel,
                     std::function<void(const Cancellation &, QPointer<CnPgToolsPane>)> task);
    void runSqlAction(const QString &taskLabel,
                      const QString &sql,
                      const QString &okBadge,
                      std::function<QString(const QString &)> formatError = {});
    void finishWorkerWithError(const QString &error);

    CnPgDumpOptions collectDumpOptions() const;
    CnPgRestoreOptions collectRestoreOptions() const;

    void onRefreshStatus();
    void onLoadCompatibility();
    void onLoadKeyParams();

    void onLoadWdrSnapshots();
    void onCreateWdrSnapshot();
    void onPreviewWdrSql();
    void onLoadTopSql();
    void onPreviewTopSql();

    void onLoadReplication();
    void onPreviewReplicationSql();
    void onLoadLockWaits();
    void onPreviewLockWaitSql();
    void onControlBackend(bool terminate);
    void onPreviewControlBackend(bool terminate);

    void onLoadTablespaces();
    void onPreviewTablespacesSql();
    void onCopyLastCommand();

    void populateCompatibilityInfo(const CnPgCompatibilityInfo &info);
    void populateParamsTable(const QVector<CnPgParamEntry> &entries);
    void populateWdrTable(const QVector<CnPgWdrSnapshot> &snapshots);
    void populateTopSqlTable(const QVector<CnPgTopSqlEntry> &entries);
    void populateReplicationTable(const QVector<CnPgReplicationEntry> &entries);
    void populateLockWaitsTable(const QVector<CnPgLockWaitEntry> &entries);
    void populateTablespacesTable(const QVector<CnPgTablespaceInfo> &entries);

    ConnectionProfile profile_;
    bool embeddedInTab_ = true;
    Cancellation activeCancel_;
    QPointer<QThread> activeThread_;
    bool busy_ = false;
    QString lastGeneratedCommand_;

    QVector<QFrame *> cards_;

    // Header
    QLabel *headerTitleLabel_ = nullptr;
    QLabel *engineBadge_ = nullptr;
    QLabel *roleBadge_ = nullptr;
    QLabel *statusBadge_ = nullptr;
    PushButton *refreshStatusBtn_ = nullptr;
    OpenGaussClusterMonitorPage *clusterMonitorPage_ = nullptr;
    ClusterSqlBroadcastPage *clusterBroadcastPage_ = nullptr;

    // Navigation & pages
    CategoryList *sidebar_ = nullptr;
    QStackedWidget *pages_ = nullptr;

    // Page 0: Compatibility & Params
    QLabel *compatVersionVal_ = nullptr;
    QLabel *compatDbVal_ = nullptr;
    QLabel *compatModeVal_ = nullptr;
    QLabel *compatEncodingVal_ = nullptr;
    QLabel *compatSourceVal_ = nullptr;
    PushButton *compatLoadBtn_ = nullptr;
    PushButton *paramsLoadBtn_ = nullptr;
    QTableWidget *paramsTable_ = nullptr;

    // Page 1: WDR & Top SQL
    QLabel *wdrNoteLabel_ = nullptr;
    QFrame *wdrPermBanner_ = nullptr;
    NumberInput *wdrLimitSpin_ = nullptr;
    PushButton *wdrRefreshBtn_ = nullptr;
    PushButton *wdrCreateBtn_ = nullptr;
    QTableWidget *wdrTable_ = nullptr;

    Select *topSqlSortSelect_ = nullptr;
    NumberInput *topSqlLimitSpin_ = nullptr;
    PushButton *topSqlLoadBtn_ = nullptr;
    QTableWidget *topSqlTable_ = nullptr;

    // Page 2: Replication & Locks
    PushButton *replLoadBtn_ = nullptr;
    QTableWidget *replTable_ = nullptr;

    PushButton *lockLoadBtn_ = nullptr;
    QTableWidget *lockTable_ = nullptr;
    QVector<CnPgLockWaitEntry> lockEntries_;
    NumberInput *targetPidSpin_ = nullptr;
    PushButton *cancelBackendBtn_ = nullptr;
    PushButton *terminateBackendBtn_ = nullptr;

    // Page 3: Tablespaces & Backup CLI
    PushButton *tsLoadBtn_ = nullptr;
    QTableWidget *tsTable_ = nullptr;

    TextInput *cliHostInput_ = nullptr;
    NumberInput *cliPortSpin_ = nullptr;
    TextInput *cliUserInput_ = nullptr;
    TextInput *cliDbInput_ = nullptr;
    TextInput *cliSchemaInput_ = nullptr;
    Select *cliFormatSelect_ = nullptr;
    TextInput *cliPathInput_ = nullptr;
    NumberInput *cliJobsSpin_ = nullptr;
    CheckBox *cliSchemaOnlyCheck_ = nullptr;
    CheckBox *cliDataOnlyCheck_ = nullptr;
    CheckBox *cliCleanCheck_ = nullptr;
    CheckBox *cliCreateDbCheck_ = nullptr;
    PushButton *cliGenDumpBtn_ = nullptr;
    PushButton *cliGenRestoreBtn_ = nullptr;
    PushButton *cliCopyBtn_ = nullptr;

    // Console & Footer
    MultiLineInput *consoleOutput_ = nullptr;
    SingleLineStatusLabel *footerStatus_ = nullptr;
    PushButton *cancelBtn_ = nullptr;
    PushButton *closeBtn_ = nullptr;
};

void openCnPgToolsPane(MainWindow *window,
                       const ConnectionProfile &profile,
                       int initialPage = 0);

} // namespace quesail::ui
