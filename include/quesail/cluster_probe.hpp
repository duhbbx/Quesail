// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/cancellation.hpp"
#include "quesail/database.hpp"
#include "quesail/database_types.hpp"
#include "quesail/types.hpp"

#include <QString>
#include <QVector>

namespace quesail {

struct ClusterSeedProbeOutcome {
    QString label;
    QString endpoint;
    bool online = false;
    qint64 latencyMs = 0;
    QString role;
    QString version;
    QString error;
};

struct ClusterSeedProbeSummary {
    QVector<ClusterSeedProbeOutcome> nodes;
    int onlineCount = 0;
    int offlineCount = 0;
    qint64 totalDurationMs = 0;
    bool cancelled = false;
};

QString buildQuickRoleProbeSql(DatabaseKind kind);
QString parseQuickRoleProbeResult(DatabaseKind kind, const QueryResult &res);

ClusterSeedProbeSummary probeClusterSeeds(const ConnectionProfile &profile,
                                          const Cancellation &cancel = cancellation(),
                                          int maxConcurrency = 4);

QString formatClusterProbeReport(const ClusterSeedProbeSummary &summary);

} // namespace quesail
