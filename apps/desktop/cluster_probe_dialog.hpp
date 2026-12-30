// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "chrome_buttons.hpp"
#include "quesail/cancellation.hpp"
#include "quesail/cluster_probe.hpp"
#include "quesail/database_types.hpp"
#include "quesail/types.hpp"

#include <QString>

class QLabel;
class QTableWidget;
class QWidget;

namespace quesail::ui {

QString clusterHostPlaceholderFor(DatabaseKind kind);
void openClusterSeedProbeDialog(const ConnectionProfile &profile, QWidget *parent = nullptr);

class ClusterProbeDialog final : public Dialog {
public:
    explicit ClusterProbeDialog(const ConnectionProfile &profile, QWidget *parent = nullptr);
    ~ClusterProbeDialog() override;

    void startProbe();

private:
    void populateSummary(const ClusterSeedProbeSummary &summary);

    ConnectionProfile profile_;
    ClusterSeedProbeSummary lastSummary_;
    Cancellation cancel_;
    bool busy_ = false;
    QTableWidget *table_ = nullptr;
    QLabel *summaryLabel_ = nullptr;
    PushButton *reprobeBtn_ = nullptr;
    PushButton *copyBtn_ = nullptr;
};

} // namespace quesail::ui
