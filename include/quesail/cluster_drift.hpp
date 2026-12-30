// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/cluster_broadcast.hpp"

#include <QString>
#include <QStringList>
#include <QVector>

namespace quesail {

struct ClusterDriftRow {
    QString key;
    bool hasDrift = false;
    QStringList nodeValues; // Aligned with ClusterDriftReport::nodeLabels
};

struct ClusterDriftReport {
    QString keyColumn;
    QStringList nodeLabels;
    QVector<ClusterDriftRow> rows;
    int totalKeys = 0;
    int driftedKeys = 0;
    int consistentKeys = 0;
};

// Aligns broadcast results across succeeded nodes by keyColumnIndex (or row index if < 0 / single column)
// and highlights keys whose values differ or are missing on any node.
ClusterDriftReport computeClusterBroadcastDrift(const ClusterSqlBroadcastResult &result,
                                                int keyColumnIndex = 0,
                                                int valueColumnIndex = -1);

QString formatClusterDriftMarkdown(const ClusterDriftReport &report, bool onlyDrifted = false);
QString formatClusterDriftCsv(const ClusterDriftReport &report, bool onlyDrifted = false);

} // namespace quesail
