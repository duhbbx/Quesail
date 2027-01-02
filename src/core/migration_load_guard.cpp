// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/migration_load_guard.hpp"

#include "quesail/database_types.hpp"

#include <QMutexLocker>
#include <algorithm>

namespace quesail {

SourceLoadGuard::SourceLoadGuard(const SourceLoadGuardOptions &opts, int maxConcurrency)
    : opts_(opts),
      maxConcurrency_(qMax(1, maxConcurrency)),
      currentConcurrency_(qMax(1, maxConcurrency)) {}

SourceHealthSnapshot SourceLoadGuard::sampleSourceHealth(Database &srcDb,
                                                         DatabaseKind kind,
                                                         qint64 recentQueryLatencyMs,
                                                         const Cancellation &cancel) {
    SourceHealthSnapshot snap;
    snap.sampled = true;
    snap.observedQueryLatencyMs = qMax<qint64>(0, recentQueryLatencyMs);
    snap.source = QStringLiteral("query_latency");

    try {
        if (isMySqlFamily(kind)) {
            const QueryResult qr = srcDb.execute(
                QStringLiteral("SHOW GLOBAL STATUS WHERE Variable_name = 'Threads_running'"),
                {4, 4096, 128}, cancel);
            if (qr.error.isEmpty() && !qr.rows.isEmpty() && qr.rows.front().size() >= 2) {
                snap.activeConnections = qr.rows.front().at(1).toInt();
                snap.source = QStringLiteral("mysql_status");
            }
        } else if (usesPostgresCompatibleSql(kind) || isDistributedPostgres(kind)) {
            const QueryResult qr = srcDb.execute(
                QStringLiteral("SELECT COALESCE(EXTRACT(EPOCH FROM MAX(replay_lag))::bigint, 0) FROM pg_stat_replication"),
                {1, 4096, 128}, cancel);
            if (qr.error.isEmpty() && !qr.rows.isEmpty() && !qr.rows.front().isEmpty()) {
                snap.replicaLagSeconds = qr.rows.front().at(0).toLongLong();
                snap.source = QStringLiteral("pg_stat_replication");
            }
        }
    } catch (const std::exception &) {
        // Universal fallback uses query latency EMA.
    }
    return snap;
}

void SourceLoadGuard::recordSample(const SourceHealthSnapshot &snap) {
    QMutexLocker lock(&mutex_);
    lastSnapshot_ = snap;
    if (!opts_.adaptiveBackoff)
        return;

    const double lat = static_cast<double>(qMax<qint64>(0, snap.observedQueryLatencyMs));
    if (emaLatencyMs_ <= 0.0)
        emaLatencyMs_ = lat;
    else
        emaLatencyMs_ = emaLatencyMs_ * 0.7 + lat * 0.3;

    bool overloaded = false;
    if (snap.replicaLagSeconds >= 0 && snap.replicaLagSeconds > opts_.maxSourceLagSeconds)
        overloaded = true;
    if (snap.cpuPct >= 0 && snap.cpuPct > opts_.maxSourceCpuPct)
        overloaded = true;
    if (opts_.maxQueryLatencyMs > 0 && emaLatencyMs_ > static_cast<double>(opts_.maxQueryLatencyMs))
        overloaded = true;

    const int minC = qBound(1, opts_.minConcurrentChunks, maxConcurrency_);
    if (overloaded) {
        currentConcurrency_ = qMax(minC, currentConcurrency_ / 2);
        backoffMs_ = qMin(2000, backoffMs_ == 0 ? 100 : backoffMs_ * 2);
    } else {
        if (currentConcurrency_ < maxConcurrency_)
            ++currentConcurrency_;
        backoffMs_ = qMax(0, backoffMs_ - 50);
    }
}

int SourceLoadGuard::allowedConcurrency() const {
    QMutexLocker lock(&mutex_);
    return currentConcurrency_;
}

int SourceLoadGuard::recommendedBackoffMs() const {
    QMutexLocker lock(&mutex_);
    return backoffMs_;
}

bool SourceLoadGuard::isThrottled() const {
    QMutexLocker lock(&mutex_);
    return backoffMs_ > 0 || currentConcurrency_ < maxConcurrency_;
}

SourceHealthSnapshot SourceLoadGuard::lastSnapshot() const {
    QMutexLocker lock(&mutex_);
    return lastSnapshot_;
}

} // namespace quesail
