// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "data_pane.hpp"
#include "main_window.hpp"
#include "partition_ops_pane.hpp"
#include "quesail/i18n.hpp"

#include <QTabWidget>
#include <algorithm>

void MainWindow::openPartitionOpsPane(const QString& profileId,
                                      const quesail::CatalogNode& node,
                                      quesail::PartitionOpKind initialOp,
                                      const QString& initialPartition) {
    auto it = std::find_if(profiles_.cbegin(), profiles_.cend(),
                           [&](const auto& p) { return p.id == profileId; });
    if (it == profiles_.cend())
        return;

    for (int i = 0; i < tabs_->count(); ++i) {
        if (auto* existing = qobject_cast<quesail::ui::PartitionOpsPane*>(tabs_->widget(i));
            existing && existing->matchesTable(profileId, node)) {
            existing->selectOperation(initialOp, initialPartition);
            tabs_->setCurrentIndex(i);
            return;
        }
    }

    auto* pane = new quesail::ui::PartitionOpsPane(
        *it, node, initialOp, initialPartition,
        [this, profileId] {
            auto f = std::find_if(profiles_.cbegin(), profiles_.cend(),
                                  [&](const auto& e) { return e.id == profileId; });
            return f == profiles_.cend() ? std::optional<quesail::ConnectionProfile>{}
                                         : std::optional<quesail::ConnectionProfile>{*f};
        },
        tabs_);
    const int idx = addWorkspaceTab(pane, pane->tabTitle());
    tabs_->setCurrentIndex(idx);

    connect(pane, &quesail::ui::PartitionOpsPane::partitionsChanged, this,
            [this](const QString& pid, const quesail::CatalogNode& tbl) {
                handleTableStructureSaved(pid, tbl);
                for (int i = 0; i < tabs_->count(); ++i) {
                    if (auto* dp = dynamic_cast<DataPane*>(tabs_->widget(i)); dp && dp->matchesTable(pid, tbl))
                        dp->requestRefresh();
                }
            });
    connect(pane, &quesail::ui::PartitionOpsPane::openPartitionDataRequested, this,
            [this](const QString& pid, const quesail::CatalogNode& partTableNode) {
                auto f = std::find_if(profiles_.cbegin(), profiles_.cend(),
                                      [&](const auto& e) { return e.id == pid; });
                if (f != profiles_.cend())
                    createDataPane(*f, partTableNode)->requestRefresh();
            });
    connect(pane, &quesail::ui::PartitionOpsPane::openPartitionQueryRequested, this,
            [this](const QString& pid, const QString& db, const QString& sc, const QString& sql) {
                newQuery(sql, pid, db, quesail::WorkspaceTabKind::Query, sc, true, false);
            });
    pane->loadPartitionsAsync();
}
