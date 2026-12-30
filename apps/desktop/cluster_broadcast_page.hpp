// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "chrome_buttons.hpp"
#include "quesail/cancellation.hpp"
#include "quesail/cluster_broadcast.hpp"
#include "quesail/cluster_drift.hpp"
#include "quesail/opengauss_cluster.hpp"
#include "quesail/types.hpp"

#include <QVector>
#include <QWidget>
#include <functional>

class QFrame;
class QLabel;
class QTabWidget;
class QTableWidget;
class SqlEditor;

namespace quesail::ui {

class CheckBox;
class Select;

class ClusterSqlBroadcastPage final : public QWidget {
public:
    explicit ClusterSqlBroadcastPage(const ConnectionProfile &profile,
                                     std::function<void(const QString &)> logCallback,
                                     QWidget *parent = nullptr);
    ~ClusterSqlBroadcastPage() override;

    void mergeDiscoveredEndpoints(const QVector<ClusterMemberEndpoint> &endpoints);
    void mergeDiscoveredMembers(const QVector<OpenGaussClusterMember> &members);
    void addOrSelectEndpoint(const QString &host, int port, const QString &role = {}, const QString &label = {});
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
    void onExportJson();
    void onExportDriftMarkdown();
    void populateResults(const ClusterSqlBroadcastResult &result);
    void rebuildDriftView();
    void showNodeDetail(int row);

    ConnectionProfile profile_;
    std::function<void(const QString &)> log_;
    QVector<ClusterSqlTarget> targets_;
    ClusterSqlBroadcastResult lastResult_;
    ClusterDriftReport lastDrift_;
    Cancellation cancel_;
    bool busy_ = false;

    QVector<QFrame *> cards_;
    QTableWidget *targetsTable_ = nullptr;
    SqlEditor *sqlEditor_ = nullptr;
    PushButton *runBtn_ = nullptr;
    PushButton *stopBtn_ = nullptr;
    PushButton *exportBtn_ = nullptr;
    PushButton *exportJsonBtn_ = nullptr;
    QLabel *summaryLabel_ = nullptr;

    QTabWidget *resultTabs_ = nullptr;
    QTableWidget *outcomeTable_ = nullptr;
    QTableWidget *detailTable_ = nullptr;
    QTableWidget *mergedTable_ = nullptr;
    QTableWidget *driftTable_ = nullptr;
    CheckBox *driftOnlyCheck_ = nullptr;
    Select *driftKeySelect_ = nullptr;
    QLabel *driftSummaryLabel_ = nullptr;
};

} // namespace quesail::ui
