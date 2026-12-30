// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "chrome_buttons.hpp"
#include "quesail/cancellation.hpp"
#include "quesail/cluster_monitors.hpp"
#include "quesail/cluster_ssh_telemetry.hpp"
#include "quesail/types.hpp"

#include <QVector>
#include <QWidget>
#include <functional>

class QFrame;
class QLabel;
class QTabWidget;
class QTableWidget;
class QTimer;

namespace quesail::ui {

class Select;

class GenericClusterMonitorPage final : public QWidget {
public:
    explicit GenericClusterMonitorPage(
        const ConnectionProfile &profile,
        ClusterMonitorFamily family,
        std::function<void(const QString &)> logCallback,
        std::function<void(const QString &role, const QString &badgeKind)> onRoleUpdated = {},
        std::function<void(const QVector<ClusterMemberEndpoint> &)> onEndpointsDiscovered = {},
        QWidget *parent = nullptr);
    ~GenericClusterMonitorPage() override;

    void refreshAll();
    void refreshThemeStyles();
    void setBroadcastCallbacks(
        std::function<void(const ClusterMemberEndpoint &, bool jumpToTab)> onSendToBroadcast);

private:
    struct KpiRefs {
        QFrame *card = nullptr;
        QLabel *title = nullptr;
        QLabel *value = nullptr;
        QLabel *sub = nullptr;
    };

    void buildUi();
    KpiRefs makeKpiCard(const QString &titleText, QWidget *parent);
    QTableWidget *makeTable(const QStringList &headers, QWidget *parent);
    void applySnapshot(const ClusterMonitorSnapshot &snap);
    void onAutoIntervalChanged(int index);
    void onFetchSshTelemetry();
    void onTopologyContextMenu(const QPoint &pos);
    void populateSshTelemetryTab(const QVector<ClusterHostOsTelemetry> &rows);

    ConnectionProfile profile_;
    ClusterMonitorFamily family_;
    std::function<void(const QString &)> log_;
    std::function<void(const QString &, const QString &)> onRoleUpdated_;
    std::function<void(const QVector<ClusterMemberEndpoint> &)> onEndpointsDiscovered_;
    std::function<void(const ClusterMemberEndpoint &, bool)> onSendToBroadcast_;
    QVector<ClusterMemberEndpoint> lastEndpoints_;

    QTimer *autoTimer_ = nullptr;
    Cancellation cancel_;
    bool busy_ = false;
    bool sshBusy_ = false;
    int consecutiveErrors_ = 0;

    QVector<QFrame *> cards_;
    QVector<KpiRefs> kpis_;
    PushButton *refreshBtn_ = nullptr;
    PushButton *sshOsBtn_ = nullptr;
    Select *intervalSelect_ = nullptr;
    QLabel *statusLabel_ = nullptr;
    QTableWidget *topologyTable_ = nullptr;
    QTabWidget *detailTabs_ = nullptr;
    QTableWidget *sshOsTable_ = nullptr;
};

} // namespace quesail::ui
