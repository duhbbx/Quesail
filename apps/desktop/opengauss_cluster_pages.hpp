// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "chrome_buttons.hpp"
#include "quesail/cancellation.hpp"
#include "quesail/opengauss_cluster.hpp"
#include "quesail/types.hpp"

#include <QPointer>
#include <QVector>
#include <QWidget>
#include <functional>

class QFrame;
class QLabel;
class QTabWidget;
class QTableWidget;
class QTimer;
class SqlEditor;

namespace quesail::ui {

class Select;

class OpenGaussClusterMonitorPage final : public QWidget {
public:
    explicit OpenGaussClusterMonitorPage(const ConnectionProfile &profile,
                                         std::function<void(const QString &)> logCallback,
                                         std::function<void(const OpenGaussNodeRoleInfo &)> onRoleUpdated,
                                         std::function<void(const QVector<OpenGaussClusterMember> &)> onMembersUpdated,
                                         QWidget *parent = nullptr);
    ~OpenGaussClusterMonitorPage() override;

    void refreshAll();
    void refreshThemeStyles();

private:
    struct KpiRefs {
        QFrame *card = nullptr;
        QLabel *title = nullptr;
        QLabel *value = nullptr;
        QLabel *sub = nullptr;
    };

    void buildUi();
    KpiRefs makeKpiCard(const QString &titleText, QWidget *parent);
    QTableWidget *makeTable(const QStringList &headers, const QVector<int> &widths, QWidget *parent);
    void populateTopology(const QVector<OpenGaussClusterMember> &members);
    void populateOsMetrics(const OpenGaussOsSummary &summary);
    void populateFileIo(const QVector<OpenGaussFileIoStat> &stats);
    void populateStorage(const QVector<OpenGaussStorageEntry> &entries);
    void populatePartitions(const QVector<OpenGaussPartitionTableSummary> &parts);
    void onAutoIntervalChanged(int index);

    ConnectionProfile profile_;
    std::function<void(const QString &)> log_;
    std::function<void(const OpenGaussNodeRoleInfo &)> onRoleUpdated_;
    std::function<void(const QVector<OpenGaussClusterMember> &)> onMembersUpdated_;

    QTimer *autoTimer_ = nullptr;
    Cancellation cancel_;
    bool busy_ = false;
    int consecutiveErrors_ = 0;

    QVector<QFrame *> cards_;
    KpiRefs kpiRole_, kpiCpu_, kpiMem_, kpiStorage_, kpiRepl_;

    PushButton *refreshBtn_ = nullptr;
    Select *intervalSelect_ = nullptr;
    QLabel *statusLabel_ = nullptr;

    QTableWidget *topologyTable_ = nullptr;
    QTabWidget *detailTabs_ = nullptr;
    QTableWidget *osTable_ = nullptr;
    QTableWidget *ioTable_ = nullptr;
    QTableWidget *storageTable_ = nullptr;
    QTableWidget *partTable_ = nullptr;
};

class ClusterSqlBroadcastPage final : public QWidget {
public:
    explicit ClusterSqlBroadcastPage(const ConnectionProfile &profile,
                                     std::function<void(const QString &)> logCallback,
                                     QWidget *parent = nullptr);
    ~ClusterSqlBroadcastPage() override;

    void mergeDiscoveredMembers(const QVector<OpenGaussClusterMember> &members);
    void refreshThemeStyles();
    int targetCount() const;

private:
    void buildUi();
    QTableWidget *makeTable(const QStringList &headers, const QVector<int> &widths, QWidget *parent);
    void reloadTargetsTable();
    void onAddTarget();
    void onRemoveSelectedTarget();
    void onToggleAllTargets(bool checked);
    void onExecuteBroadcast();
    void onStopBroadcast();
    void onExportCsv();
    void populateResults(const ClusterSqlBroadcastResult &result);
    void showNodeDetail(int row);

    ConnectionProfile profile_;
    std::function<void(const QString &)> log_;
    QVector<ClusterSqlTarget> targets_;
    ClusterSqlBroadcastResult lastResult_;
    Cancellation cancel_;
    bool busy_ = false;

    QVector<QFrame *> cards_;
    QTableWidget *targetsTable_ = nullptr;
    SqlEditor *sqlEditor_ = nullptr;
    PushButton *runBtn_ = nullptr;
    PushButton *stopBtn_ = nullptr;
    PushButton *exportBtn_ = nullptr;
    QLabel *summaryLabel_ = nullptr;

    QTabWidget *resultTabs_ = nullptr;
    QTableWidget *outcomeTable_ = nullptr;
    QTableWidget *detailTable_ = nullptr;
    QTableWidget *mergedTable_ = nullptr;
};

} // namespace quesail::ui
