// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "migration_sharding.hpp"

#include <QMutex>
#include <QString>
#include <QVariantList>
#include <QVector>
#include <cstdint>
#include <optional>
#include <sqlite3.h>

namespace quesail {

struct MigrationCheckpointTaskRow {
    QString taskId;
    QString sourceProfileId;
    QString targetProfileId;
    QString snapshotToken;
    QString cdcCursor;
    QString availabilityMode;
    QString status; // "running" / "paused" / "completed" / "failed"
    QString updatedAt;
};

struct MigrationCheckpointChunkRow {
    QString taskId;
    QString chunkId;
    QString tableKey;
    int shardIndex = 0;
    QString predicateSql;
    QString splitColumn;
    QString rangeLo;
    QString rangeHi;
    QString cursorPkJson;
    QString state; // "pending" / "claimed" / "completed" / "failed" / "split"
    qint64 migratedRows = 0;
    bool hasSrcDigest = false;
    std::uint64_t srcDigest = 0;
    qint64 srcDigestRows = 0;
    bool hasDstDigest = false;
    std::uint64_t dstDigest = 0;
    qint64 dstDigestRows = 0;
    QString workerId;
    qint64 leaseUntilMs = 0;
    int retries = 0;
    QString errorMsg;
    QString updatedAt;
};

/**
 * Thread-safe SQLite WAL chunk-level checkpoint store supporting crash-safe
 * resume, multi-worker lease claiming, expired lease recovery, and atomic
 * adaptive shard half-splitting.
 */
class MigrationCheckpointStore {
public:
    MigrationCheckpointStore();
    ~MigrationCheckpointStore();
    MigrationCheckpointStore(const MigrationCheckpointStore &) = delete;
    MigrationCheckpointStore &operator=(const MigrationCheckpointStore &) = delete;

    bool open(const QString &dbPath, QString *errorOut = nullptr);
    void close();
    bool isOpen() const;
    QString path() const { return dbPath_; }

    bool upsertTask(const MigrationCheckpointTaskRow &task, QString *errorOut = nullptr);
    std::optional<MigrationCheckpointTaskRow> loadTask(const QString &taskId) const;
    bool updateTaskCursor(const QString &taskId, const QString &snapshotToken,
                          const QString &cdcCursor, const QString &status,
                          QString *errorOut = nullptr);

    bool saveShards(const QString &taskId, const QVector<MigrationShard> &shards,
                    bool skipExisting = true, QString *errorOut = nullptr);

    std::optional<MigrationCheckpointChunkRow> claimNextPendingChunk(
        const QString &taskId, const QString &workerId, qint64 leaseMs,
        qint64 nowMs = 0, QString *errorOut = nullptr);

    bool renewLease(const QString &taskId, const QString &chunkId,
                    const QString &workerId, qint64 leaseMs,
                    qint64 nowMs = 0, QString *errorOut = nullptr);

    bool updateChunkProgress(const QString &taskId, const QString &chunkId,
                             qint64 migratedRows, const QString &cursorPkJson,
                             QString *errorOut = nullptr);

    bool markChunkCompleted(const QString &taskId, const QString &chunkId,
                            qint64 migratedRows, QString *errorOut = nullptr);

    bool markChunkFailed(const QString &taskId, const QString &chunkId,
                         const QString &errorMsg, bool requeue = false,
                         QString *errorOut = nullptr);

    bool recordChunkDigests(const QString &taskId, const QString &chunkId,
                            qint64 srcRows, std::uint64_t srcDigest,
                            qint64 dstRows, std::uint64_t dstDigest,
                            QString *errorOut = nullptr);

    bool splitChunkIntoTwo(const QString &taskId, const QString &parentChunkId,
                           const MigrationShard &leftChild, const MigrationShard &rightChild,
                           QString *errorOut = nullptr);

    int reclaimExpiredLeases(const QString &taskId, qint64 nowMs = 0,
                             QString *errorOut = nullptr);

    QVector<MigrationCheckpointChunkRow> listChunks(const QString &taskId,
                                                    const QString &tableKey = {}) const;

private:
    bool ensureSchema(QString *errorOut);
    bool execSimpleLocked(const char *sql, QString *errorOut) const;

    mutable QMutex mutex_;
    sqlite3 *db_ = nullptr;
    QString dbPath_;
};

} // namespace quesail
