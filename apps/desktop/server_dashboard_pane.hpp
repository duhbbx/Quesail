#pragma once

#include "quesail/server_dashboard.hpp"
#include "workspace_pane.hpp"

#include <QPointer>
#include <QVector>
#include <functional>
#include <optional>

class QFrame;
class QGridLayout;
class QHideEvent;
class QLabel;
class QScrollArea;
class QShowEvent;
class QTableView;
class QThread;
class QTimer;

namespace quesail::ui {
class Button;
class Select;
class TextInput;
} // namespace quesail::ui

class ServerDashboardPane final : public WorkspacePane {
    Q_OBJECT

public:
    using AuthProvider = std::function<std::optional<quesail::ConnectionProfile>(const QString &)>;

    ServerDashboardPane(quesail::ConnectionProfile profile,
                        AuthProvider authenticate = {},
                        QWidget *parent = nullptr);
    ~ServerDashboardPane() override;

    QJsonObject sessionState() const override { return {}; }
    void applySnapshot(const quesail::ServerDashboardSnapshot &snapshot);
    void startRefresh();
    int refreshIntervalMs() const;
    bool isRefreshTimerActive() const;
    int kpiCardCount() const;
    int chartCount() const;

signals:
    void openSessionMonitorRequested(const QString &profileId);

protected:
    void hideEvent(QHideEvent *event) override;
    void showEvent(QShowEvent *event) override;

private:
    class StatusVariableModel;
    class DashboardLineChart;

    void onIntervalChanged();
    void stopActiveWorker();
    void rebuildKpiCards(const QVector<quesail::DashboardKpiCard> &cards);
    void updateCharts(const QVector<quesail::DashboardChartSpec> &charts, qint64 utcMs);
    void applyThemeStyles();
    void copySelectedStatusRows();
    void setWarningBanner(const QString &text, bool isError);
    void updateIntervalTimerState();

    quesail::ConnectionProfile profile_;
    AuthProvider authenticate_;
    quesail::ServerDashboardCounters lastCounters_;
    quesail::Cancellation cancel_;
    QPointer<QThread> activeThread_;
    QTimer *refreshTimer_ = nullptr;
    int consecutiveErrors_ = 0;
    bool autoPausedByErrors_ = false;
    bool pausedByVisibility_ = false;
    bool initialRefreshDone_ = false;

    QLabel *connNameLabel_ = nullptr;
    QLabel *versionBadge_ = nullptr;
    quesail::ui::Button *openMonitorBtn_ = nullptr;
    quesail::ui::Select *intervalSelect_ = nullptr;
    quesail::ui::Button *refreshBtn_ = nullptr;
    QFrame *warningBanner_ = nullptr;
    QLabel *warningText_ = nullptr;
    QWidget *kpiContainer_ = nullptr;
    QGridLayout *kpiGrid_ = nullptr;
    QWidget *chartContainer_ = nullptr;
    QGridLayout *chartGrid_ = nullptr;
    QVector<DashboardLineChart *> charts_;
    QVector<QLabel *> kpiValues_;
    QVector<QLabel *> kpiSubtitles_;
    QStringList kpiIds_;

    quesail::ui::Button *statusToggleBtn_ = nullptr;
    QLabel *statusCountBadge_ = nullptr;
    QWidget *statusPanel_ = nullptr;
    quesail::ui::TextInput *statusFilter_ = nullptr;
    QTableView *statusTable_ = nullptr;
    StatusVariableModel *statusModel_ = nullptr;
    QString statusSectionTitle_;
};
