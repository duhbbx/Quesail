// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "chrome_buttons.hpp"
#include "quesail/cancellation.hpp"
#include "quesail/newsql_dba.hpp"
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

class NewSqlToolsDialog final : public Dialog {
public:
    explicit NewSqlToolsDialog(const ConnectionProfile &profile, QWidget *parent = nullptr);
    ~NewSqlToolsDialog() override;

    NewSqlEngine engine() const { return engine_; }
    void switchToPage(int index);
    int currentPageIndex() const;
    QString consoleText() const;
    void refreshThemeStyles();

    void previewNodesSql();
    void previewBackupAction();
    void setBackupFormValues(const QString &database,
                             const QString &uriOrOutput,
                             bool withRevisionHistory = false);
    void setSplitTabletFormValues(const QString &schema,
                                  const QString &table,
                                  int tabletCount,
                                  const QString &primaryKeyDef = {});
    void setCancelTarget(const QString &value);

private:
    void buildUi();
    QWidget *buildHeaderCard();
    QWidget *buildNodesPage();
    QWidget *buildRangeTabletPage();
    QWidget *buildSlowSqlPage();
    QWidget *buildSettingsAndBackupPage();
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
                     std::function<void(const Cancellation &, QPointer<NewSqlToolsDialog>)> task);
    void finishWorkerWithError(const QString &error);
    void runSqlAction(const QString &taskLabel,
                      const QString &sql,
                      const QString &okBadge);
    void runFetchSql(const QString &taskLabel,
                     const QString &sqlComment,
                     const QString &sql,
                     int maxRows,
                     std::function<void(const QueryResult &)> onSuccess);
    void previewText(const QString &comment,
                     const QString &content,
                     const QString &statusMsg);

    // Page 0 handlers
    void onRefreshStatus();
    void onLoadNodes();
    void onLoadYbConnections();

    // Page 1 handlers
    void onPreviewRangesOrTablesSql();
    void onLoadCrdbShowRanges();
    void onLoadCrdbRangesNoLeases();
    void onPreviewHotRangesSql();
    void onLoadCrdbHotRanges();
    void onLoadYbTableStats();
    void onPreviewYbSplitTabletsSql();

    // Page 2 handlers
    void onPreviewSlowStatsSql();
    void onLoadSlowStats();
    void onPreviewActiveOrLocksSql();
    void onLoadActiveOrLocks();
    void onFillCancelTargetFromSelected();
    void onPreviewCancelActionSql();
    void onExecuteCancelAction();

    // Page 3 handlers
    void onPreviewSettingsSql();
    void onLoadSettings();
    void onPreviewPrimaryBackup();
    void onPreviewSecondaryBackup();

    // Table populators
    void populateCrdbNodesTable(const QVector<CrdbNodeStatus> &nodes);
    void populateYbServersTable(const QVector<YbServerInfo> &servers);
    void populateYbConnsTable(const QVector<YbNodeConnectionSummary> &conns);
    void populateCrdbRangesTable(const QVector<CrdbRangeInfo> &ranges);
    void populateCrdbHotRangesTable(const QVector<CrdbHotRangeInfo> &hotRanges);
    void populateYbTableStatsTable(const QVector<YbTableTabletInfo> &tables);
    void populateCrdbStatsTable(const QVector<CrdbStatementStat> &stats);
    void populateCrdbQueriesTable(const QVector<CrdbClusterQuery> &queries);
    void populateYbStatsTable(const QVector<YbStatementStat> &stats);
    void populateYbLocksTable(const QVector<YbLockWaitInfo> &locks);
    void populateSettingsTable(const QVector<NewSqlSettingItem> &items);

    ConnectionProfile profile_;
    NewSqlEngine engine_ = NewSqlEngine::CockroachDb;
    Cancellation activeCancel_;
    QPointer<QThread> activeThread_;
    bool busy_ = false;

    QVector<QFrame *> cards_;
    QVector<PushButton *> actionButtons_;

    // Header
    QLabel *engineBadge_ = nullptr;
    QLabel *statusBadge_ = nullptr;
    PushButton *refreshStatusBtn_ = nullptr;

    // Navigation & pages
    CategoryList *sidebar_ = nullptr;
    QStackedWidget *pages_ = nullptr;

    // Page 0: Nodes & Leases
    QTableWidget *primaryNodeTable_ = nullptr;
    QTableWidget *secondaryNodeTable_ = nullptr;
    PushButton *loadNodesBtn_ = nullptr;
    PushButton *loadYbConnsBtn_ = nullptr;

    // Page 1: Range / Tablet & Hotspots
    TextInput *rangeDbOrSchemaInput_ = nullptr;
    TextInput *rangeTableInput_ = nullptr;
    NumberInput *rangeLimitSpin_ = nullptr;
    QTableWidget *rangeTable_ = nullptr;
    PushButton *loadRangeBtn_ = nullptr;
    PushButton *loadShowRangeBtn_ = nullptr;

    NumberInput *hotLimitSpin_ = nullptr;
    QTableWidget *hotRangeTable_ = nullptr;
    PushButton *loadHotBtn_ = nullptr;

    TextInput *splitSchemaInput_ = nullptr;
    TextInput *splitTableInput_ = nullptr;
    NumberInput *splitCountSpin_ = nullptr;
    TextInput *splitPkInput_ = nullptr;

    // Page 2: Slow SQL & Contention
    TextInput *crdbAppFilterInput_ = nullptr;
    NumberInput *slowLimitSpin_ = nullptr;
    QTableWidget *slowStatsTable_ = nullptr;
    PushButton *loadSlowBtn_ = nullptr;

    NumberInput *lockLimitSpin_ = nullptr;
    QTableWidget *activeOrLocksTable_ = nullptr;
    QVector<CrdbClusterQuery> crdbQueryEntries_;
    QVector<YbLockWaitInfo> ybLockEntries_;
    TextInput *cancelTargetInput_ = nullptr;
    PushButton *loadActiveBtn_ = nullptr;
    PushButton *executeCancelBtn_ = nullptr;

    // Page 3: Settings & Backup Wizard
    TextInput *settingFilterInput_ = nullptr;
    QTableWidget *settingsTable_ = nullptr;
    PushButton *loadSettingsBtn_ = nullptr;

    TextInput *backupDbInput_ = nullptr;
    TextInput *backupTargetInput_ = nullptr;
    CheckBox *backupRevisionCheck_ = nullptr;
    TextInput *ybMasterInput_ = nullptr;
    TextInput *ybBackupDirInput_ = nullptr;

    // Console & Footer
    MultiLineInput *consoleOutput_ = nullptr;
    SingleLineStatusLabel *footerStatus_ = nullptr;
    PushButton *cancelBtn_ = nullptr;
    PushButton *closeBtn_ = nullptr;
};

} // namespace quesail::ui
