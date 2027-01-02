// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/migration_pipeline.hpp"

#include "migration_engine_internal.hpp"
#include "quesail/i18n.hpp"
#include "quesail/migration_load_guard.hpp"

#include <QDate>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QMutex>
#include <QMutexLocker>
#include <QSet>
#include <QThread>
#include <QTime>
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <memory>
#include <thread>

namespace quesail {
namespace {

qint64 estimateBatchBytes(const QVector<QVector<QVariant>> &rows) {
    qint64 total = 0;
    for (int r = 0; r < int(rows.size()); ++r) {
        const auto &row = rows.at(r);
        for (int c = 0; c < int(row.size()); ++c) {
            const QVariant &v = row.at(c);
            if (!v.isValid() || v.isNull())
                total += 4;
            else if (v.userType() == QMetaType::QByteArray)
                total += qint64(v.toByteArray().size());
            else if (v.userType() == QMetaType::QString)
                total += qint64(v.toString().size()) * 2;
            else
                total += 8;
        }
    }
    return total;
}

void appendCsvField(QByteArray &out, const QByteArray &raw) {
    bool needsQuote = false;
    for (int i = 0; i < int(raw.size()); ++i) {
        const char ch = raw.at(i);
        if (ch == ',' || ch == '"' || ch == '\n' || ch == '\r') {
            needsQuote = true;
            break;
        }
    }
    if (!needsQuote) {
        out.append(raw);
        return;
    }
    out.append('"');
    for (int i = 0; i < int(raw.size()); ++i) {
        const char ch = raw.at(i);
        if (ch == '"')
            out.append("\"\"", 2);
        else
            out.append(ch);
    }
    out.append('"');
}

QByteArray variantToCsvBytes(const QVariant &norm, const QByteArray &nullBytes) {
    if (!norm.isValid() || norm.isNull())
        return nullBytes;
    const int t = norm.userType();
    if (t == QMetaType::Bool)
        return norm.toBool() ? QByteArrayLiteral("1") : QByteArrayLiteral("0");
    if (t == QMetaType::QByteArray)
        return norm.toByteArray().toHex();
    if (t == QMetaType::QDateTime)
        return norm.toDateTime().toString(QStringLiteral("yyyy-MM-dd HH:mm:ss")).toUtf8();
    if (t == QMetaType::QDate)
        return norm.toDate().toString(Qt::ISODate).toUtf8();
    if (t == QMetaType::QTime)
        return norm.toTime().toString(QStringLiteral("HH:mm:ss")).toUtf8();
    return norm.toString().toUtf8();
}

QString buildPreparedInsertSql(const QString &qualified,
                               const QStringList &dstQuotedCols,
                               const QVector<TableColumn> &transferCols,
                               DatabaseKind targetKind) {
    QStringList placeholders;
    placeholders.reserve(int(transferCols.size()));
    for (int c = 0; c < int(transferCols.size()); ++c) {
        if (migration_detail::isPostgresFamily(targetKind))
            placeholders.append(QStringLiteral("$%1").arg(c + 1));
        else if (migration_detail::isOracleFamily(targetKind))
            placeholders.append(QStringLiteral(":%1").arg(c + 1));
        else
            placeholders.append(QStringLiteral("?"));
    }
    return QStringLiteral("INSERT INTO %1 (%2) VALUES (%3)")
        .arg(qualified,
             dstQuotedCols.join(QStringLiteral(", ")),
             placeholders.join(QStringLiteral(", ")));
}

} // namespace

QByteArray encodeRowsToCsvChunk(const QVector<QVector<QVariant>> &rows,
                               const QVector<TableColumn> &targetCols,
                               DatabaseKind targetKind,
                               const QString &nullMarker) {
    if (rows.isEmpty())
        return {};
    const QByteArray nullBytes = nullMarker.toUtf8();
    QByteArray out;
    out.reserve(int(rows.size()) * qMax(1, int(targetCols.size())) * 16);
    for (int r = 0; r < int(rows.size()); ++r) {
        const auto &row = rows.at(r);
        for (int c = 0; c < int(targetCols.size()); ++c) {
            if (c > 0) out.append(',');
            const QVariant raw = c < int(row.size()) ? row.at(c) : QVariant{};
            const QVariant norm = migration_detail::normalizeValueForTarget(raw, targetCols.at(c), targetKind);
            if (!norm.isValid() || norm.isNull())
                out.append(nullBytes);
            else
                appendCsvField(out, variantToCsvBytes(norm, nullBytes));
        }
        out.append('\n');
    }
    return out;
}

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
                                        const Cancellation &cancel) {
    ChunkWriteStats stats;
    const DatabaseKind k = target.driver;
    const QString qualified = tableQualifiedName(target, targetDef.node);
    const bool allowBulk = (dataConflict != DataConflictPolicy::UpsertByPrimaryKey) &&
                           (tierPolicy == MigrationWriteTierPolicy::AutoFastest ||
                            tierPolicy == MigrationWriteTierPolicy::BulkOnly);

    // Tier 1: IBulkIngest native stream fast path (COPY / LOAD DATA / SQLite Tight Loop / DuckDB / JDBC CopyIn).
    if (allowBulk && dstDb.hasTrait(DriverTraitId::BulkIngest)) {
        auto *bulk = dstDb.asTrait<IBulkIngest>();
        BulkIngestRequest req;
        req.qualifiedTable = qualified;
        req.schema = targetDef.node.schema;
        req.table = targetDef.node.object;
        for (int c = 0; c < int(transferCols.size()); ++c)
            req.columns.append(transferCols.at(c).name);
        req.quotedColumns = dstQuotedCols;
        req.format = bulk->preferredBulkIngestFormat();
        req.expectedRows = expectedRows;
        req.tableColumnCount = int(targetDef.columns.size());
        req.fastLoadSession = true;

        qint64 producedRows = 0;
        qint64 producedBytes = 0;
        BulkIngestResult bres;
        if (req.format == BulkIngestFormat::TypedRows) {
            bres = bulk->ingestRowBatches(
                req,
                [&](QVector<QVector<QVariant>> &outRows, int maxBatch) -> bool {
                    QVector<QVector<QVariant>> rawBatch;
                    if (!rowProducer(rawBatch, maxBatch) || rawBatch.isEmpty())
                        return false;
                    outRows.reserve(int(rawBatch.size()));
                    for (int r = 0; r < int(rawBatch.size()); ++r) {
                        const auto &srcRow = rawBatch.at(r);
                        QVector<QVariant> normRow;
                        normRow.reserve(int(transferCols.size()));
                        for (int c = 0; c < int(transferCols.size()); ++c) {
                            const QVariant rv = c < int(srcRow.size()) ? srcRow.at(c) : QVariant{};
                            normRow.push_back(migration_detail::normalizeValueForTarget(rv, transferCols.at(c), k));
                        }
                        outRows.push_back(std::move(normRow));
                    }
                    producedRows += int(outRows.size());
                    producedBytes += estimateBatchBytes(outRows);
                    return true;
                },
                cancel);
        } else {
            bres = bulk->ingestCsvStream(
                req,
                [&]() -> QByteArray {
                    QVector<QVector<QVariant>> rawBatch;
                    if (!rowProducer(rawBatch, 4096) || rawBatch.isEmpty())
                        return {};
                    producedRows += int(rawBatch.size());
                    QByteArray chunk = encodeRowsToCsvChunk(rawBatch, transferCols, k, req.nullMarker);
                    producedBytes += qint64(chunk.size());
                    return chunk;
                },
                cancel);
        }
        if (bres.supported) {
            stats.tier = MigrationWriteTierUsed::BulkIngest;
            stats.engineLabel = bres.engineLabel;
            stats.rowsWritten = bres.rowsInserted > 0 ? bres.rowsInserted : producedRows;
            stats.bytesWritten = producedBytes;
            stats.cancelled = bres.cancelled;
            stats.error = bres.error;
            return stats;
        }
        if (tierPolicy == MigrationWriteTierPolicy::BulkOnly) {
            stats.tier = MigrationWriteTierUsed::BulkIngest;
            stats.error = quesail::trText(QStringLiteral("目标驱动不支持原生 Bulk 写入。"));
            return stats;
        }
    }

    // Pull batches for Tier 2 / Tier 3 / Tier 4.
    const bool tryPreparedBatch = (dataConflict != DataConflictPolicy::UpsertByPrimaryKey) &&
                                  (tierPolicy == MigrationWriteTierPolicy::AutoFastest ||
                                   tierPolicy == MigrationWriteTierPolicy::PreparedBatch);
    const QString preparedSql = buildPreparedInsertSql(qualified, dstQuotedCols, transferCols, k);
    bool preparedBatchSupported = tryPreparedBatch;
    bool usingMultiRow = false;

    while (true) {
        if (cancel && cancel->load()) {
            stats.cancelled = true;
            return stats;
        }
        QVector<QVector<QVariant>> batch;
        if (!rowProducer(batch, 2000) || batch.isEmpty())
            break;

        stats.bytesWritten += estimateBatchBytes(batch);

        // Tier 2: Database::executePreparedBatch (Oracle OCI, ALL JDBC drivers via Bridge.java).
        if (preparedBatchSupported) {
            QVector<QVector<QVariant>> paramRows;
            paramRows.reserve(int(batch.size()));
            for (int r = 0; r < int(batch.size()); ++r) {
                const auto &srcRow = batch.at(r);
                QVector<QVariant> normRow;
                normRow.reserve(int(transferCols.size()));
                for (int c = 0; c < int(transferCols.size()); ++c) {
                    const QVariant rv = c < int(srcRow.size()) ? srcRow.at(c) : QVariant{};
                    normRow.push_back(migration_detail::normalizeValueForTarget(rv, transferCols.at(c), k));
                }
                paramRows.push_back(std::move(normRow));
            }
            const BatchExecutionResult bRes = dstDb.executePreparedBatch(preparedSql, paramRows, cancel);
            if (bRes.cancelled || (cancel && cancel->load())) {
                stats.cancelled = true;
                return stats;
            }
            if (bRes.supported) {
                if (!bRes.error.isEmpty()) {
                    stats.tier = MigrationWriteTierUsed::PreparedBatch;
                    stats.error = bRes.error;
                    return stats;
                }
                stats.tier = MigrationWriteTierUsed::PreparedBatch;
                stats.engineLabel = QStringLiteral("executePreparedBatch");
                stats.rowsWritten += int(batch.size());
                continue;
            }
            preparedBatchSupported = false;
            if (tierPolicy == MigrationWriteTierPolicy::PreparedBatch) {
                stats.error = quesail::trText(QStringLiteral("目标驱动不支持批量预编译写入。"));
                return stats;
            }
        }

        // Tier 3: Optimized multi-row VALUES (bound SQL only, no eager literalSql formatting).
        const bool canMultiRow = (dataConflict != DataConflictPolicy::UpsertByPrimaryKey) &&
                                 migration_detail::supportsMultiRowInsert(k);
        if (canMultiRow) {
            const int colsPerRow = qMax(1, int(transferCols.size()));
            const int maxRowsPerStmt = qBound(1, 1000 / colsPerRow, 250);
            const QString colList = dstQuotedCols.join(QStringLiteral(", "));
            bool multiOk = true;
            for (int start = 0; start < int(batch.size()); start += maxRowsPerStmt) {
                if (cancel && cancel->load()) {
                    stats.cancelled = true;
                    return stats;
                }
                const int end = qMin(int(batch.size()), start + maxRowsPerStmt);
                QVector<QVariant> args;
                args.reserve((end - start) * colsPerRow);
                QStringList tuples;
                tuples.reserve(end - start);
                for (int r = start; r < end; ++r) {
                    const auto &srcRow = batch.at(r);
                    QStringList ph;
                    ph.reserve(colsPerRow);
                    for (int c = 0; c < colsPerRow; ++c) {
                        const QVariant rv = c < int(srcRow.size()) ? srcRow.at(c) : QVariant{};
                        const QVariant norm = migration_detail::normalizeValueForTarget(rv, transferCols.at(c), k);
                        ph.append(bindDataColumn(args, norm, k, transferCols.at(c)));
                    }
                    tuples.append(QLatin1Char('(') + ph.join(QStringLiteral(", ")) + QLatin1Char(')'));
                }
                const QString boundSql = QStringLiteral("INSERT INTO %1 (%2) VALUES %3")
                                             .arg(qualified, colList, tuples.join(QStringLiteral(", ")));
                try {
                    const QueryResult qRes = dstDb.executeBound(boundSql, args, {1, 65536, 4096}, cancel);
                    if (qRes.cancelled || (cancel && cancel->load())) {
                        stats.cancelled = true;
                        return stats;
                    }
                    if (!qRes.error.isEmpty()) {
                        stats.tier = MigrationWriteTierUsed::MultiRowInsert;
                        stats.error = qRes.error;
                        return stats;
                    }
                } catch (const std::exception &ex) {
                    const QString msg = QString::fromUtf8(ex.what());
                    if (msg.contains(QStringLiteral("未实现参数绑定"))) {
                        multiOk = false;
                        break;
                    }
                    stats.tier = MigrationWriteTierUsed::MultiRowInsert;
                    stats.error = msg;
                    return stats;
                }
            }
            if (multiOk) {
                usingMultiRow = true;
                stats.tier = MigrationWriteTierUsed::MultiRowInsert;
                stats.engineLabel = QStringLiteral("MultiRow VALUES (Bound)");
                stats.rowsWritten += int(batch.size());
                continue;
            }
        }

        // Tier 4: Safe fallback (UpsertByPrimaryKey or engines without bind/batch support).
        try {
            QString lastSql;
            migration_detail::writeBatchRowsWithPolicy(dstDb, target, targetDef, transferCols, dstQuotedCols,
                                                       pkColIndices, batch, dataConflict,
                                                       transactionPerChunk, lastSql, cancel);
            if (!usingMultiRow) {
                stats.tier = MigrationWriteTierUsed::RowFallback;
                stats.engineLabel = QStringLiteral("SQL Fallback");
            }
            stats.rowsWritten += int(batch.size());
        } catch (const std::exception &ex) {
            if (cancel && cancel->load()) {
                stats.cancelled = true;
                return stats;
            }
            stats.error = QString::fromUtf8(ex.what());
            return stats;
        }
    }
    return stats;
}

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
    const std::function<void(int slot, qint64 migratedRows, qint64 totalRows, const QString &message)> &onProgress) {
    ScaleStageResult out;
    out.handled = true;
    if (tasks.isEmpty())
        return out;

    const auto &scaleOpts = options.scale;
    const ConnectionProfile scopedDst = migration_detail::scopedProfileForSchema(target, effTargetSchema);

    MigrationCheckpointStore ckptStore;
    if (scaleOpts.useSqliteWalCheckpoints && !options.checkpointDir.trimmed().isEmpty()) {
        const QString dbPath = QDir(options.checkpointDir).filePath(taskId + QStringLiteral(".scale.sqlite"));
        if (ckptStore.open(dbPath)) {
            MigrationCheckpointTaskRow tr;
            tr.taskId = taskId;
            tr.sourceProfileId = source.id;
            tr.targetProfileId = target.id;
            tr.availabilityMode = migrationAvailabilityModeKey(scaleOpts.availabilityMode);
            tr.status = QStringLiteral("running");
            ckptStore.upsertTask(tr);
            ckptStore.reclaimExpiredLeases(taskId);
        }
    }

    // Optional consistent snapshot coordination.
    std::unique_ptr<Database> snapshotHolder;
    SnapshotToken snapToken;
    if (scaleOpts.availabilityMode == MigrationAvailabilityMode::ConsistentSnapshot ||
        scaleOpts.availabilityMode == MigrationAvailabilityMode::OnlineCdcCutover) {
        try {
            snapshotHolder = connectDatabase(source);
            if (snapshotHolder && snapshotHolder->hasTrait(DriverTraitId::SnapshotCoordinator))
                snapToken = snapshotHolder->asTrait<ISnapshotCoordinator>()->acquireSnapshot(cancel);
        } catch (const std::exception &) {
            snapToken.valid = false;
        }
    }
    struct SnapshotGuard {
        Database *holder = nullptr;
        SnapshotToken token;
        ~SnapshotGuard() {
            if (holder && token.valid && holder->hasTrait(DriverTraitId::SnapshotCoordinator))
                holder->asTrait<ISnapshotCoordinator>()->releaseSnapshot(token);
        }
    } snapGuard{snapshotHolder.get(), snapToken};

    // Build table shards and truncate targets when TruncateAndInsert is requested.
    struct WorkItem {
        int taskIdx = 0;
        MigrationShard shard;
    };
    QVector<WorkItem> allWork;
    QHash<int, qint64> slotSourceRows;
    {
        auto dstAdmin = connectDatabase(scopedDst);
        for (int ti = 0; ti < int(tasks.size()); ++ti) {
            if (cancel && cancel->load()) {
                out.cancelled = true;
                return out;
            }
            const auto &task = tasks.at(ti);
            if (!task.obj || task.transferCols.isEmpty())
                continue;
            const ConnectionProfile scopedSrc = migration_detail::scopedProfileForSchema(
                source, migration_detail::effectiveSchemaName(source, task.obj->schema));
            auto srcPlanDb = connectDatabase(scopedSrc);
            const TableShardPlan sp = planTableMigrationShards(
                *srcPlanDb, scopedSrc, *task.obj, task.targetDef, scaleOpts, cancel);
            slotSourceRows.insert(task.slot, qMax<qint64>(0, sp.estimatedTotalRows));
            out.sourceRowsBySlot.insert(task.slot, qMax<qint64>(0, sp.estimatedTotalRows));
            out.shardCountBySlot.insert(task.slot, int(sp.shards.size()));

            if (ckptStore.isOpen())
                ckptStore.saveShards(taskId, sp.shards, true);

            // Check if any shard is already completed from a previous run.
            bool anyCompleted = false;
            QSet<QString> completedIds;
            if (ckptStore.isOpen()) {
                const auto existing = ckptStore.listChunks(taskId, task.tableKey);
                for (int i = 0; i < int(existing.size()); ++i) {
                    if (existing.at(i).state == QLatin1String("completed")) {
                        completedIds.insert(existing.at(i).chunkId);
                        anyCompleted = true;
                    }
                }
            }

            if (!anyCompleted && plan.dataConflict == DataConflictPolicy::TruncateAndInsert) {
                const QString qTarget = tableQualifiedName(scopedDst, task.targetDef.node);
                bool cleared = false;
                if (scaleOpts.preferTruncateOverDelete && !migration_detail::isSqliteFamily(target.driver)) {
                    try {
                        const QueryResult trRes = dstAdmin->execute(QStringLiteral("TRUNCATE TABLE ") + qTarget, {}, cancel);
                        if (trRes.error.isEmpty() && !trRes.cancelled)
                            cleared = true;
                    } catch (const std::exception &) {
                        cleared = false;
                    }
                }
                if (!cleared) {
                    const QueryResult delRes = dstAdmin->execute(QStringLiteral("DELETE FROM ") + qTarget, {}, cancel);
                    if (!delRes.error.isEmpty()) {
                        out.errorBySlot.insert(task.slot, delRes.error);
                        if (!options.continueOnError) {
                            out.aborted = true;
                            out.error = delRes.error;
                            return out;
                        }
                        continue;
                    }
                }
            }

            for (int si = 0; si < int(sp.shards.size()); ++si) {
                if (completedIds.contains(sp.shards.at(si).chunkId))
                    continue;
                allWork.push_back(WorkItem{ti, sp.shards.at(si)});
            }
        }
    }

    if (allWork.isEmpty())
        return out;

    const bool serializeTarget = migration_detail::isSqliteFamily(target.driver) ||
                                 target.driver == DatabaseKind::DuckDb;
    const int workerCount = serializeTarget
                                ? 1
                                : qBound(1, qMin(scaleOpts.maxConcurrentChunks, int(allWork.size())), 32);
    SourceLoadGuard loadGuard(scaleOpts.sourceGuard, workerCount);

    std::atomic<int> nextIdx{0};
    std::atomic_bool stopFlag{false};
    QMutex stateMutex;

    auto workerFn = [&](int workerNum) {
        std::unique_ptr<Database> dstDb;
        try {
            dstDb = connectDatabase(scopedDst);
        } catch (const std::exception &ex) {
            QMutexLocker lock(&stateMutex);
            out.error = QString::fromUtf8(ex.what());
            stopFlag.store(true);
            return;
        }
        QHash<QString, std::shared_ptr<Database>> srcPool;
        auto getSrcDb = [&](const QString &schema) -> Database & {
            const QString eff = migration_detail::effectiveSchemaName(source, schema);
            auto it = srcPool.find(eff);
            if (it != srcPool.end())
                return *it.value();
            std::shared_ptr<Database> conn(
                connectDatabase(migration_detail::scopedProfileForSchema(source, eff)).release());
            if (snapToken.valid && conn->hasTrait(DriverTraitId::SnapshotCoordinator))
                conn->asTrait<ISnapshotCoordinator>()->attachSnapshot(snapToken, cancel);
            auto *ptr = conn.get();
            srcPool.insert(eff, std::move(conn));
            return *ptr;
        };

        while (!stopFlag.load()) {
            if (cancel && cancel->load()) {
                out.cancelled = true;
                stopFlag.store(true);
                break;
            }
            if (pauseFlag && pauseFlag->load()) {
                out.paused = true;
                stopFlag.store(true);
                break;
            }
            const int wi = nextIdx.fetch_add(1);
            if (wi >= int(allWork.size()))
                break;

            const WorkItem &item = allWork.at(wi);
            const ScaleTableTask &task = tasks.at(item.taskIdx);
            const MigrationShard &shard = item.shard;

            const int backoff = loadGuard.recommendedBackoffMs();
            if (backoff > 0)
                QThread::msleep(static_cast<unsigned long>(qMin(backoff, 500)));

            const ConnectionProfile scopedSrc = migration_detail::scopedProfileForSchema(
                source, migration_detail::effectiveSchemaName(source, task.obj->schema));
            Database &srcDb = getSrcDb(task.obj->schema);

            CatalogNode srcNode = task.obj->tablePlan.sourceTable;
            if (srcNode.object.isEmpty()) {
                srcNode.kind = QStringLiteral("table");
                srcNode.object = srcNode.name = task.obj->name;
                srcNode.schema = migration_detail::effectiveSchemaName(source, task.obj->schema);
                srcNode.database = scopedSrc.database;
            }

            QString selectSql = QStringLiteral("SELECT %1 FROM %2")
                                    .arg(task.srcQuotedCols.join(QStringLiteral(", ")),
                                         tableQualifiedName(scopedSrc, srcNode));
            if (!shard.partitionName.isEmpty() && isMySqlFamily(source.driver))
                selectSql += QStringLiteral(" PARTITION (%1)").arg(quoteIdentifier(shard.partitionName, source.driver));
            QStringList whereParts;
            if (!task.obj->whereFilter.trimmed().isEmpty())
                whereParts.append(QStringLiteral("(") + task.obj->whereFilter.trimmed() + QStringLiteral(")"));
            if (!shard.predicateSql.trimmed().isEmpty())
                whereParts.append(QStringLiteral("(") + shard.predicateSql.trimmed() + QStringLiteral(")"));
            if (!whereParts.isEmpty())
                selectSql += QStringLiteral(" WHERE ") + whereParts.join(QStringLiteral(" AND "));

            // Bounded double-buffered producer/consumer pipeline.
            BoundedChunkChannel<QVector<QVector<QVariant>>> channel(
                scaleOpts.pipelineQueueBuffers,
                qint64(scaleOpts.pipelineQueueBuffers) * qint64(scaleOpts.pipelineBufferBytes));
            QElapsedTimer readTimer;
            readTimer.start();

            std::thread readerThread([&]() {
                try {
                    if (srcDb.hasTrait(DriverTraitId::StreamReader)) {
                        const StreamReadResult sr = srcDb.asTrait<IStreamReader>()->streamQuery(
                            selectSql,
                            qBound(100, options.batchSize, 10000),
                            [&](const QVector<QVector<QVariant>> &rows) -> bool {
                                return channel.push(rows, estimateBatchBytes(rows), cancel);
                            },
                            cancel);
                        if (!sr.supported) {
                            // Fall back to paged read below.
                            qint64 offset = 0;
                            const int pgSize = qBound(100, options.batchSize, 5000);
                            const QStringList orderCols = !task.srcPkQuoted.isEmpty()
                                                              ? task.srcPkQuoted
                                                              : migration_detail::buildOrderByColumns(task.targetDef, source.driver);
                            while (!(cancel && cancel->load())) {
                                const QString pSql = migration_detail::buildFilteredPagedSelectSql(
                                    scopedSrc, srcNode, task.srcQuotedCols, orderCols, whereParts, offset, pgSize);
                                const QueryResult qr = srcDb.execute(pSql, {pgSize + 1, 32 * 1024 * 1024, 1048576}, cancel);
                                if (!qr.error.isEmpty()) { channel.fail(qr.error); return; }
                                if (qr.rows.isEmpty()) break;
                                if (!channel.push(qr.rows, estimateBatchBytes(qr.rows), cancel)) break;
                                offset += int(qr.rows.size());
                                if (int(qr.rows.size()) < pgSize) break;
                            }
                        } else if (!sr.error.isEmpty() && !sr.cancelled) {
                            channel.fail(sr.error);
                        }
                    } else {
                        qint64 offset = 0;
                        const int pgSize = qBound(100, options.batchSize, 5000);
                        const QStringList orderCols = !task.srcPkQuoted.isEmpty()
                                                          ? task.srcPkQuoted
                                                          : migration_detail::buildOrderByColumns(task.targetDef, source.driver);
                        while (!(cancel && cancel->load())) {
                            const QString pSql = migration_detail::buildFilteredPagedSelectSql(
                                scopedSrc, srcNode, task.srcQuotedCols, orderCols, whereParts, offset, pgSize);
                            const QueryResult qr = srcDb.execute(pSql, {pgSize + 1, 32 * 1024 * 1024, 1048576}, cancel);
                            if (!qr.error.isEmpty()) { channel.fail(qr.error); return; }
                            if (qr.rows.isEmpty()) break;
                            if (!channel.push(qr.rows, estimateBatchBytes(qr.rows), cancel)) break;
                            offset += int(qr.rows.size());
                            if (int(qr.rows.size()) < pgSize) break;
                        }
                    }
                } catch (const std::exception &ex) {
                    channel.fail(QString::fromUtf8(ex.what()));
                }
                channel.close();
            });

            ChunkWriteStats wStats = executeChunkWriteTiered(
                *dstDb, scopedDst, task.targetDef, task.transferCols, task.dstQuotedCols,
                task.pkColIndices, plan.dataConflict, scaleOpts.writeTierPolicy,
                [&](QVector<QVector<QVariant>> &outRows, int /*maxBatch*/) -> bool {
                    return channel.pop(outRows, cancel);
                },
                shard.estimatedRows,
                options.transactionPerChunk,
                cancel);

            readerThread.join();
            loadGuard.recordSample(loadGuard.sampleSourceHealth(srcDb, source.driver, readTimer.elapsed(), cancel));

            if (wStats.cancelled || (cancel && cancel->load())) {
                out.cancelled = true;
                stopFlag.store(true);
                break;
            }
            const QString err = !wStats.error.isEmpty() ? wStats.error : channel.error();
            if (!err.isEmpty()) {
                if (ckptStore.isOpen())
                    ckptStore.markChunkFailed(taskId, shard.chunkId, err, false);
                QMutexLocker lock(&stateMutex);
                out.errorBySlot.insert(task.slot, err);
                out.totalFailedRows += qMax<qint64>(0, shard.estimatedRows);
                if (!options.continueOnError) {
                    out.aborted = true;
                    out.error = err;
                    stopFlag.store(true);
                }
                continue;
            }

            if (ckptStore.isOpen())
                ckptStore.markChunkCompleted(taskId, shard.chunkId, wStats.rowsWritten);

            qint64 curSlotRows = 0;
            qint64 estSlotTotal = 0;
            {
                QMutexLocker lock(&stateMutex);
                out.totalMigratedRows += wStats.rowsWritten;
                out.totalMigratedBytes += wStats.bytesWritten;
                curSlotRows = out.rowsBySlot.value(task.slot, 0) + wStats.rowsWritten;
                out.rowsBySlot.insert(task.slot, curSlotRows);
                out.tierBySlot.insert(task.slot, wStats.tier);
                estSlotTotal = slotSourceRows.value(task.slot, 0);
            }
            if (onProgress) {
                onProgress(task.slot, curSlotRows, estSlotTotal,
                           quesail::trText(QStringLiteral("[并发分片 #%1 · %2] 表 %3 已迁移 %4 行"))
                               .arg(workerNum + 1)
                               .arg(wStats.engineLabel)
                               .arg(task.obj->name)
                               .arg(curSlotRows));
            }
        }
    };

    if (workerCount == 1) {
        workerFn(0);
    } else {
        std::vector<std::thread> threads;
        threads.reserve(std::size_t(workerCount));
        for (int i = 0; i < workerCount; ++i)
            threads.emplace_back(workerFn, i);
        for (auto &t : threads)
            t.join();
    }

    if (ckptStore.isOpen()) {
        ckptStore.updateTaskCursor(taskId,
                                   snapToken.token,
                                   snapToken.cdcPosition,
                                   out.cancelled ? QStringLiteral("cancelled")
                                                 : (out.paused ? QStringLiteral("paused")
                                                               : (out.aborted ? QStringLiteral("failed")
                                                                              : QStringLiteral("completed"))));
    }
    return out;
}

bool dispatchScaleStageIfEligible(ScaleStageExecContext &ctx, bool &abortedFatalOut) {
    if (ctx.report.cancelled || ctx.report.paused || abortedFatalOut || ctx.s5Slots.isEmpty())
        return false;
    if (!ctx.options.scale.enableScalePipeline || ctx.options.maxRowsPerSecond != 0 || ctx.options.maxBytesPerSecond != 0)
        return false;
    if (ctx.checkpoint) {
        for (int i = 0; i < int(ctx.s5Slots.size()); ++i) {
            const int slot = ctx.s5Slots.at(i);
            const auto &o = ctx.plan.objects.at(ctx.slotPlanIndices.at(slot));
            if (ctx.checkpoint->tables.contains(o.objectKey)) {
                const QString st = ctx.checkpoint->tables.value(o.objectKey).status;
                if (st == QLatin1String("in_progress") || st == QLatin1String("paused"))
                    return false;
            }
        }
    }
    QVector<ScaleTableTask> stasks;
    stasks.reserve(int(ctx.s5Slots.size()));
    for (int i = 0; i < int(ctx.s5Slots.size()); ++i) {
        const int slot = ctx.s5Slots.at(i);
        MigrationObjectPlan &obj = ctx.plan.objects[ctx.slotPlanIndices.at(slot)];
        const QString effSrcSchema = migration_detail::effectiveSchemaName(ctx.source, obj.schema);
        const ConnectionProfile scopedSrc = migration_detail::scopedProfileForSchema(ctx.source, effSrcSchema);
        TableDefinition tdef = obj.tablePlan.targetDefinition;
        if (tdef.columns.isEmpty() && ctx.readTableDef && ctx.getSourceDb) {
            CatalogNode sn;
            sn.kind = QStringLiteral("table");
            sn.object = sn.name = obj.name;
            sn.schema = effSrcSchema;
            sn.database = scopedSrc.database;
            tdef = ctx.readTableDef(ctx.getSourceDb(obj.schema), scopedSrc, sn, ctx.cancel, true);
        }
        tdef.node.kind = QStringLiteral("table");
        tdef.node.object = tdef.node.name = ctx.slotEffectiveTargetNames.at(slot);
        if (isMySqlFamily(ctx.target.driver) || isAnalyticalMySql(ctx.target.driver)) {
            tdef.node.database = ctx.effTargetSchema;
            tdef.node.schema.clear();
        } else {
            tdef.node.database = ctx.scopedDst.database;
            tdef.node.schema = ctx.effTargetSchema;
        }
        obj.tablePlan.targetTable = tdef.node;
        obj.tablePlan.targetDefinition.node = tdef.node;
        const auto rc = migration_detail::resolveTransferColumns(
            obj, tdef, ctx.source.driver, ctx.target.driver, ctx.plan.caseSensitiveMatching);
        stasks.push_back(ScaleTableTask{slot, obj.objectKey, &obj, tdef, ctx.slotEffectiveTargetNames.at(slot),
                                        rc.transferCols, rc.srcQuotedCols, rc.dstQuotedCols,
                                        rc.pkColIndices, rc.srcPkQuoted});
    }
    const ScaleStageResult sr = executeScaleTableDataStage(
        ctx.taskId, ctx.source, ctx.target, ctx.effTargetSchema, ctx.plan, ctx.options, stasks,
        ctx.cancel, ctx.pauseFlag,
        [&](int slot, qint64 migrated, qint64 total, const QString &msg) {
            if (slot >= 0 && slot < int(ctx.dataResults.size())) {
                ctx.dataResults[slot].migratedRows = migrated;
                ctx.dataResults[slot].sourceRows = qMax(ctx.dataResults[slot].sourceRows, total);
                if (ctx.onSlotProgress) ctx.onSlotProgress(slot, msg);
            }
        });
    if (!sr.handled)
        return false;
    ctx.report.totalMigratedRows += sr.totalMigratedRows;
    ctx.report.totalFailedRows += sr.totalFailedRows;
    ctx.report.cancelled = ctx.report.cancelled || sr.cancelled;
    ctx.report.paused = ctx.report.paused || sr.paused;
    if (sr.aborted)
        abortedFatalOut = true;
    for (int i = 0; i < int(ctx.s5Slots.size()); ++i) {
        const int slot = ctx.s5Slots.at(i);
        auto &dr = ctx.dataResults[slot];
        auto &tr = ctx.objectResults[slot];
        dr.migratedRows = tr.migratedRows = sr.rowsBySlot.value(slot, dr.migratedRows);
        dr.sourceRows = tr.sourceRows = qMax(dr.sourceRows, sr.sourceRowsBySlot.value(slot, 0));
        bool succeeded = false;
        if (sr.errorBySlot.contains(slot)) {
            dr.status = QStringLiteral("failed");
            dr.errorSummary = sr.errorBySlot.value(slot);
        } else if (!sr.cancelled && !sr.paused) {
            dr.status = QStringLiteral("success");
            dr.schemaApplied = true;
            succeeded = true;
            if (ctx.checkpoint)
                ctx.checkpoint->dataCompletedTables.insert(ctx.plan.objects.at(ctx.slotPlanIndices.at(slot)).objectKey);
        }
        if (ctx.onSlotFinished) ctx.onSlotFinished(slot, succeeded, sr.errorBySlot.contains(slot));
    }
    if (!sr.error.isEmpty()) {
        MigrationErrorRecord err;
        err.stepId = QStringLiteral("S5");
        err.objectKey = QStringLiteral("scale:stage");
        err.objectName = ctx.report.targetName;
        err.phase = MigrationPhase::DataInsert;
        err.rawMessage = sr.error;
        err.occurredAt = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
        ctx.report.errors.push_back(std::move(err));
    }
    return true;
}

} // namespace quesail
