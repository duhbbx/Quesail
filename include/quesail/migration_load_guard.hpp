// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "database.hpp"
#include "migration_scale.hpp"

#include <QMutex>
#include <QString>
#include <QtGlobal>

namespace quesail {

struct SourceHealthSnapshot {
    bool sampled = false;
    qint64 replicaLagSeconds = -1;
    int activeConnections = -1;
    int cpuPct = -1;
    qint64 observedQueryLatencyMs = 0;
    QString source; // "mysql_replica_status" / "pg_stat_replication" / "query_latency"
};

/**
 * AIMD (Additive Increase, Multiplicative Decrease) adaptive source load guard.
 * Halves concurrency and adds pacing delay when lag, CPU, or latency exceeds
 * configured thresholds; recovers slowly when the source is healthy.
 */
class SourceLoadGuard {
public:
    explicit SourceLoadGuard(const SourceLoadGuardOptions &opts, int maxConcurrency);

    SourceHealthSnapshot sampleSourceHealth(Database &srcDb, DatabaseKind kind,
                                            qint64 recentQueryLatencyMs,
                                            const Cancellation &cancel = cancellation());

    void recordSample(const SourceHealthSnapshot &snap);

    int allowedConcurrency() const;
    int recommendedBackoffMs() const;
    bool isThrottled() const;
    SourceHealthSnapshot lastSnapshot() const;

private:
    SourceLoadGuardOptions opts_;
    const int maxConcurrency_;
    mutable QMutex mutex_;
    int currentConcurrency_ = 1;
    int backoffMs_ = 0;
    double emaLatencyMs_ = 0.0;
    SourceHealthSnapshot lastSnapshot_;
};

} // namespace quesail
