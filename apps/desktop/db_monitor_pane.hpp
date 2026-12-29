#pragma once

#include "quesail/db_monitor.hpp"
#include "workspace_pane.hpp"

#include <QHash>
#include <QPointer>
#include <QVector>
#include <functional>
#include <optional>

class QFrame;
class QLabel;
class QPlainTextEdit;
class QSplitter;
class QTabWidget;
class QTableView;
class QThread;
class QTimer;
class QTreeWidget;

namespace quesail::ui {
class Button;
class CheckBox;
class Select;
class TextInput;
} // namespace quesail::ui

class DbMonitorPane final : public WorkspacePane {
    Q_OBJECT

public:
    DbMonitorPane(const QVector<quesail::ConnectionProfile> *profiles,
                  std::function<std::optional<quesail::ConnectionProfile>(const QString &)> authenticate,
                  QWidget *parent = nullptr);
    ~DbMonitorPane() override;

    QJsonObject sessionState() const override { return {}; }
    void setBusy(bool busy) override;

    void refreshConnections();
    void selectConnection(const QString &profileId);

signals:
    void openPlanOptimizeRequested(const quesail::ConnectionProfile &profile,
                                   const QString &sql,
                                   const QString &sourceLabel);

private:
    class SessionTableModel;
    class SlowQueryTableModel;
    class SparklineStrip;

    void populateConnections(const QString &preferredId = {});
    void onConnectionChanged();
    void onIntervalChanged();
    void onAutoRefreshTick();
    void startRefresh(bool fromTimer = false);
    void stopMonitoring();
    void applySnapshot(const quesail::DbMonitorSnapshot &snapshot);
    void populateBlockingTree(const QVector<quesail::DbBlockingNode> &nodes);
    void updateSessionSqlPreview();
    void updateSlowQuerySqlPreview();
    void updateLockTreeSqlPreview();
    void requestTerminateSession(bool queryOnly);
    void updateActionStates();
    void updateKpiCards(const quesail::DbMetricSnapshot &metrics, int lockCount);
    void resetDisplayedData();
    void openSelectedSqlInPlanOptimizer(bool fromSlowQueries);

    QString selectedProfileId() const;
    std::optional<quesail::ConnectionProfile> findProfile(const QString &profileId) const;
    std::optional<quesail::ConnectionProfile> resolveProfile(const QString &profileId);

    const QVector<quesail::ConnectionProfile> *profiles_ = nullptr;
    std::function<std::optional<quesail::ConnectionProfile>(const QString &)> authenticate_;
    QHash<QString, quesail::ConnectionProfile> cachedAuthProfiles_;

    quesail::Cancellation cancel_;
    QPointer<QThread> activeThread_;
    QTimer *autoTimer_ = nullptr;
    bool refreshInFlight_ = false;
    bool terminateInFlight_ = false;
    bool externalBusy_ = false;
    int consecutiveErrors_ = 0;
    bool autoPausedByErrors_ = false;

    quesail::DbMonitorSnapshot currentSnapshot_;
    quesail::DatabaseKind activeDriver_ = quesail::DatabaseKind::Unknown;

    // Top bar
    quesail::ui::Select *connSelect_ = nullptr;
    quesail::ui::Select *intervalSelect_ = nullptr;
    quesail::ui::Button *refreshBtn_ = nullptr;
    quesail::ui::Button *stopBtn_ = nullptr;
    QLabel *statusLabel_ = nullptr;

    // KPI cards & sparkline
    QFrame *kpiConnectionsCard_ = nullptr;
    QFrame *kpiQueriesCard_ = nullptr;
    QFrame *kpiBlockedCard_ = nullptr;
    QFrame *kpiCacheHitCard_ = nullptr;
    QLabel *kpiConnectionsVal_ = nullptr;
    QLabel *kpiConnectionsSub_ = nullptr;
    QLabel *kpiQueriesVal_ = nullptr;
    QLabel *kpiQueriesSub_ = nullptr;
    QLabel *kpiBlockedVal_ = nullptr;
    QLabel *kpiBlockedSub_ = nullptr;
    QLabel *kpiCacheHitVal_ = nullptr;
    QLabel *kpiCacheHitSub_ = nullptr;
    QFrame *sparklineCard_ = nullptr;
    SparklineStrip *sparkline_ = nullptr;

    // Warnings bar
    QFrame *warningBar_ = nullptr;
    QLabel *warningLabel_ = nullptr;

    // Workspace tabs
    QTabWidget *tabs_ = nullptr;

    // Tab 1: Active Sessions
    quesail::ui::TextInput *sessionFilterEdit_ = nullptr;
    quesail::ui::CheckBox *onlyRunningCheck_ = nullptr;
    quesail::ui::Button *cancelQueryBtn_ = nullptr;
    quesail::ui::Button *killSessionBtn_ = nullptr;
    quesail::ui::Button *sessionAnalyzePlanBtn_ = nullptr;
    QTableView *sessionTable_ = nullptr;
    SessionTableModel *sessionModel_ = nullptr;
    QPlainTextEdit *sessionSqlPreview_ = nullptr;

    // Tab 2: Lock Wait Tree
    QTreeWidget *lockTree_ = nullptr;
    QPlainTextEdit *lockSqlPreview_ = nullptr;

    // Tab 3: Slow Queries
    quesail::ui::Button *slowAnalyzePlanBtn_ = nullptr;
    QTableView *slowQueryTable_ = nullptr;
    SlowQueryTableModel *slowQueryModel_ = nullptr;
    QPlainTextEdit *slowQuerySqlPreview_ = nullptr;
};
