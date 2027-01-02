// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "database.hpp"
#include "driver_traits.hpp"
#include "migration_checkpoint_store.hpp"
#include "migration_engine.hpp"
#include "migration_sharding.hpp"

#include <QByteArray>
#include <QMutex>
#include <QString>
#include <QStringList>
#include <QVariant>
#include <QVector>
#include <QWaitCondition>
#include <atomic>
#include <cstdint>
#include <deque>
#include <functional>

namespace quesail {

enum class MigrationWriteTierUsed {
    BulkIngest = 1,
    PreparedBatch = 2,
    MultiRowInsert = 3,
    RowFallback = 4,
};

struct ChunkWriteStats {
    MigrationWriteTierUsed tier = MigrationWriteTierUsed::RowFallback;
    QString engineLabel;
    qint64 rowsWritten = 0;
    qint64 bytesWritten = 0;
    bool cancelled = false;
    QString error;
};

/**
 * Memory-bounded thread-safe producer/consumer queue for decoupling streaming
 * reads from bulk writes without unbounded RAM growth on billion-row tables.
 */
template <typename T>
class BoundedChunkChannel {
public:
    BoundedChunkChannel(int maxItems, qint64 maxBytes)
        : maxItems_(maxItems > 0 ? maxItems : 4),
          maxBytes_(maxBytes > 0 ? maxBytes : qint64(16 * 1024 * 1024)) {}

    bool push(T item, qint64 itemBytes, const Cancellation &cancel = {}) {
        QMutexLocker lock(&mutex_);
        while (!closed_ && !failed_ &&
               (int(queue_.size()) >= maxItems_ ||
                (!queue_.empty() && bufferedBytes_ + itemBytes > maxBytes_))) {
            if (cancel && cancel->load()) {
                closed_ = true;
                notEmpty_.wakeAll();
                notFull_.wakeAll();
                return false;
            }
            notFull_.wait(&mutex_, 50);
        }
        if (closed_ || failed_ || (cancel && cancel->load()))
            return false;
        bufferedBytes_ += (itemBytes > 0 ? itemBytes : 0);
        queue_.push_back(Entry{std::move(item), itemBytes > 0 ? itemBytes : 0});
        notEmpty_.wakeOne();
        return true;
    }

    bool pop(T &out, const Cancellation &cancel = {}) {
        QMutexLocker lock(&mutex_);
        while (queue_.empty() && !closed_ && !failed_) {
            if (cancel && cancel->load()) {
                closed_ = true;
                notEmpty_.wakeAll();
                notFull_.wakeAll();
                return false;
            }
            notEmpty_.wait(&mutex_, 50);
        }
        if (queue_.empty())
            return false;
        Entry entry = std::move(queue_.front());
        queue_.pop_front();
        bufferedBytes_ -= entry.bytes;
        if (bufferedBytes_ < 0)
            bufferedBytes_ = 0;
        out = std::move(entry.value);
        notFull_.wakeOne();
        return true;
    }

    void close() {
        QMutexLocker lock(&mutex_);
        closed_ = true;
        notEmpty_.wakeAll();
        notFull_.wakeAll();
    }

    void fail(const QString &error) {
        QMutexLocker lock(&mutex_);
        failed_ = true;
        if (error_.isEmpty())
            error_ = error;
        closed_ = true;
        notEmpty_.wakeAll();
        notFull_.wakeAll();
    }

    bool failed() const {
        QMutexLocker lock(&mutex_);
        return failed_;
    }

    QString error() const {
        QMutexLocker lock(&mutex_);
        return error_;
    }

private:
    struct Entry {
        T value;
        qint64 bytes = 0;
    };

    const int maxItems_;
    const qint64 maxBytes_;
    mutable QMutex mutex_;
    QWaitCondition notEmpty_;
    QWaitCondition notFull_;
    std::deque<Entry> queue_;
    qint64 bufferedBytes_ = 0;
    bool closed_ = false;
    bool failed_ = false;
    QString error_;
};

/** Encodes normalized row batches into RFC 4180 CSV bytes for IBulkIngest streaming. */
QByteArray encodeRowsToCsvChunk(const QVector<QVector<QVariant>> &rows,
                               const QVector<TableColumn> &targetCols,
                               DatabaseKind targetKind,
                               const QString &nullMarker = QStringLiteral("\\N"));

/**
 * Four-tier accelerated target writer:
 * 1) IBulkIngest native stream (COPY FROM STDIN / LOAD DATA LOCAL INFILE / SQLite Tight Loop / JDBC CopyIn);
 * 2) Database::executePreparedBatch (Oracle OCI array bind, all JDBC targets);
 * 3) Optimized multi-row VALUES (bound SQL only, zero eager literalSql formatting);
 * 4) Per-row / Upsert fallback.
 */
ChunkWriteStats executeChunkWriteTiered(Database &dstDb,
                                        const ConnectionProfile &target,
                                        const TableDefinition &targetDef,
                                        const QVector<TableColumn> &transferCols,
                                        const QStringList &dstQuotedCols,
                                        const QVector<int> &pkColIndices,
                                        DataConflictPolicy dataConflict,
                                        MigrationWriteTierPolicy tierPolicy,
                                        const BulkRowProducer &rowProducer,
                                        qint64 expectedRows,
                                        bool transactionPerChunk,
                                        const Cancellation &cancel = cancellation());

struct ScaleTableTask {
    int slot = -1;
    QString tableKey;
    MigrationObjectPlan *obj = nullptr;
    TableDefinition targetDef;
    QString effectiveTargetName;
    QVector<TableColumn> transferCols;
    QStringList srcQuotedCols;
    QStringList dstQuotedCols;
    QVector<int> pkColIndices;
    QStringList srcPkQuoted;
};

struct ScaleStageResult {
    bool handled = false;
    bool cancelled = false;
    bool paused = false;
    bool aborted = false;
    qint64 totalMigratedRows = 0;
    qint64 totalMigratedBytes = 0;
    qint64 totalFailedRows = 0;
    QHash<int, qint64> rowsBySlot;
    QHash<int, qint64> sourceRowsBySlot;
    QHash<int, QString> errorBySlot;
    QHash<int, MigrationWriteTierUsed> tierBySlot;
    QHash<int, int> shardCountBySlot;
    QString error;
};

/**
 * Executes a full multi-table, multi-shard data migration stage using bounded
 * double-buffered streaming, 4-tier accelerated writes, optional snapshot
 * attachment, and SQLite WAL chunk-level checkpointing.
 */
ScaleStageResult executeScaleTableDataStage(
    const QString &taskId,
    const ConnectionProfile &source,
    const ConnectionProfile &target,
    const QString &effTargetSchema,
    const MigrationTaskPlan &plan,
    const MigrationExecutionOptions &options,
    const QVector<ScaleTableTask> &tasks,
    const Cancellation &cancel,
    const std::atomic_bool *pauseFlag,
    const std::function<void(int slot, qint64 migratedRows, qint64 totalRows, const QString &message)> &onProgress = {});

struct ScaleStageExecContext {
    QString taskId;
    const ConnectionProfile &source;
    const ConnectionProfile &target;
    const QString &effTargetSchema;
    const ConnectionProfile &scopedDst;
    MigrationTaskPlan &plan;
    const MigrationExecutionOptions &options;
    const QVector<int> &s5Slots;
    const QVector<int> &slotPlanIndices;
    const QVector<QString> &slotEffectiveTargetNames;
    QVector<MigrationObjectResult> &objectResults;
    QVector<MigrationObjectResult> &dataResults;
    MigrationCheckpoint *checkpoint;
    MigrationTaskReport &report;
    const Cancellation &cancel;
    const std::atomic_bool *pauseFlag;
    std::function<Database &(const QString &)> getSourceDb;
    std::function<TableDefinition(Database &, const ConnectionProfile &, const CatalogNode &, const Cancellation &, bool)> readTableDef;
    std::function<void(int, const QString &)> onSlotProgress;
    std::function<void(int, bool, bool)> onSlotFinished;
};

/**
 * Checks scale-pipeline eligibility, builds ScaleTableTask entries, runs
 * executeScaleTableDataStage, and writes results/checkpoint state back.
 * Returns true if the Stage 5 table data stage was handled.
 */
bool dispatchScaleStageIfEligible(ScaleStageExecContext &ctx, bool &abortedFatalOut);

} // namespace quesail
