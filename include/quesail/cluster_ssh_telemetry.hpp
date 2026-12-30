// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/cancellation.hpp"
#include "quesail/types.hpp"

#include <QString>
#include <QStringList>
#include <QVector>

namespace quesail {

struct ClusterHostOsTelemetry {
    QString host;
    bool succeeded = false;
    double cpuPercent = -1.0;
    double memUsedPct = -1.0;
    QString memSummary;
    QString diskSummary;
    QString loadSummary;
    QString error;
};

QVector<ClusterHostOsTelemetry> fetchClusterHostsSshTelemetry(
    const ConnectionProfile &baseProfile,
    const QStringList &hosts,
    const Cancellation &cancel = cancellation(),
    int maxConcurrency = 4);

} // namespace quesail
