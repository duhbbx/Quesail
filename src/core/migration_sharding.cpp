// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/migration_sharding.hpp"

#include "migration_engine_internal.hpp"
#include "quesail/i18n.hpp"
#include "quesail/json_integer.hpp"
#include "quesail/migration_partition.hpp"

#include <QDate>
#include <QJsonObject>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>

namespace quesail {

QJsonObject scaleMigrationOptionsToJson(const ScaleMigrationOptions &opts) {
    QJsonObject root;
    root.insert(QStringLiteral("enableScalePipeline"), opts.enableScalePipeline);
    root.insert(QStringLiteral("availabilityMode"), migrationAvailabilityModeKey(opts.availabilityMode));
    root.insert(QStringLiteral("executionTopology"), migrationTopologyKey(opts.executionTopology));
    root.insert(QStringLiteral("rowCountStrategy"), migrationRowCountStrategyKey(opts.rowCountStrategy));
    root.insert(QStringLiteral("writeTierPolicy"), migrationWriteTierPolicyKey(opts.writeTierPolicy));
    root.insert(QStringLiteral("verificationMode"), migrationVerificationModeKey(opts.verificationMode));
    root.insert(QStringLiteral("chunkTargetRows"), static_cast<double>(opts.chunkTargetRows));
    root.insert(QStringLiteral("maxConcurrentChunks"), opts.maxConcurrentChunks);
    root.insert(QStringLiteral("maxShardsPerTable"), opts.maxShardsPerTable);
    root.insert(QStringLiteral("pipelineQueueBuffers"), opts.pipelineQueueBuffers);
    root.insert(QStringLiteral("pipelineBufferBytes"), opts.pipelineBufferBytes);
    root.insert(QStringLiteral("preferTruncateOverDelete"), opts.preferTruncateOverDelete);
    root.insert(QStringLiteral("useSqliteWalCheckpoints"), opts.useSqliteWalCheckpoints);
    root.insert(QStringLiteral("autoSplitSkewedChunks"), opts.autoSplitSkewedChunks);
    root.insert(QStringLiteral("remoteCoordinatorUrl"), opts.remoteCoordinatorUrl);
    root.insert(QStringLiteral("edgeZoneId"), opts.edgeZoneId);
    root.insert(QStringLiteral("coordinatorTokenEnv"), opts.coordinatorTokenEnv);

    QJsonObject guard;
    guard.insert(QStringLiteral("maxSourceLagSeconds"), opts.sourceGuard.maxSourceLagSeconds);
    guard.insert(QStringLiteral("maxSourceCpuPct"), opts.sourceGuard.maxSourceCpuPct);
    guard.insert(QStringLiteral("adaptiveBackoff"), opts.sourceGuard.adaptiveBackoff);
    guard.insert(QStringLiteral("minConcurrentChunks"), opts.sourceGuard.minConcurrentChunks);
    guard.insert(QStringLiteral("maxQueryLatencyMs"), static_cast<double>(opts.sourceGuard.maxQueryLatencyMs));
    root.insert(QStringLiteral("sourceGuard"), guard);

    QJsonObject stage;
    stage.insert(QStringLiteral("endpoint"), opts.objectStage.endpoint);
    stage.insert(QStringLiteral("bucket"), opts.objectStage.bucket);
    stage.insert(QStringLiteral("prefix"), opts.objectStage.prefix);
    stage.insert(QStringLiteral("format"), opts.objectStage.format);
    stage.insert(QStringLiteral("localStagingDir"), opts.objectStage.localStagingDir);
    stage.insert(QStringLiteral("accessKeyEnv"), opts.objectStage.accessKeyEnv);
    stage.insert(QStringLiteral("secretKeyEnv"), opts.objectStage.secretKeyEnv);
    stage.insert(QStringLiteral("cleanupAfterLoad"), opts.objectStage.cleanupAfterLoad);
    root.insert(QStringLiteral("objectStage"), stage);

    QJsonObject cdc;
    cdc.insert(QStringLiteral("cdcEngine"), opts.onlineCdc.cdcEngine);
    cdc.insert(QStringLiteral("watermarkColumn"), opts.onlineCdc.watermarkColumn);
    cdc.insert(QStringLiteral("pollIntervalMs"), opts.onlineCdc.pollIntervalMs);
    cdc.insert(QStringLiteral("replayParallelism"), opts.onlineCdc.replayParallelism);
    cdc.insert(QStringLiteral("replayBatchSize"), opts.onlineCdc.replayBatchSize);
    cdc.insert(QStringLiteral("autoAdvanceSequences"), opts.onlineCdc.autoAdvanceSequences);
    cdc.insert(QStringLiteral("enableReverseSync"), opts.onlineCdc.enableReverseSync);
    cdc.insert(QStringLiteral("walDir"), opts.onlineCdc.walDir);
    cdc.insert(QStringLiteral("externalStreamFile"), opts.onlineCdc.externalStreamFile);
    root.insert(QStringLiteral("onlineCdc"), cdc);
    return root;
}

ScaleMigrationOptions scaleMigrationOptionsFromJson(const QJsonObject &obj) {
    ScaleMigrationOptions opts;
    if (obj.isEmpty())
        return opts;
    if (obj.contains(QLatin1String("enableScalePipeline")))
        opts.enableScalePipeline = obj.value(QLatin1String("enableScalePipeline")).toBool(true);
    opts.availabilityMode = migrationAvailabilityModeFromKey(obj.value(QLatin1String("availabilityMode")).toString());
    opts.executionTopology = migrationTopologyFromKey(obj.value(QLatin1String("executionTopology")).toString());
    opts.rowCountStrategy = migrationRowCountStrategyFromKey(obj.value(QLatin1String("rowCountStrategy")).toString());
    opts.writeTierPolicy = migrationWriteTierPolicyFromKey(obj.value(QLatin1String("writeTierPolicy")).toString());
    opts.verificationMode = migrationVerificationModeFromKey(obj.value(QLatin1String("verificationMode")).toString());
    opts.chunkTargetRows = qMax<qint64>(1000, jsonInteger(obj.value(QLatin1String("chunkTargetRows")), 500000));
    opts.maxConcurrentChunks = qBound(1, int(jsonInteger(obj.value(QLatin1String("maxConcurrentChunks")), 8)), 128);
    opts.maxShardsPerTable = qBound(1, int(jsonInteger(obj.value(QLatin1String("maxShardsPerTable")), 4096)), 65536);
    opts.pipelineQueueBuffers = qBound(2, int(jsonInteger(obj.value(QLatin1String("pipelineQueueBuffers")), 4)), 32);
    opts.pipelineBufferBytes = qBound(64 * 1024, int(jsonInteger(obj.value(QLatin1String("pipelineBufferBytes")), 4 * 1024 * 1024)), 64 * 1024 * 1024);
    opts.preferTruncateOverDelete = obj.value(QLatin1String("preferTruncateOverDelete")).toBool(true);
    opts.useSqliteWalCheckpoints = obj.value(QLatin1String("useSqliteWalCheckpoints")).toBool(true);
    opts.autoSplitSkewedChunks = obj.value(QLatin1String("autoSplitSkewedChunks")).toBool(true);
    opts.remoteCoordinatorUrl = obj.value(QLatin1String("remoteCoordinatorUrl")).toString().trimmed();
    opts.edgeZoneId = obj.value(QLatin1String("edgeZoneId")).toString().trimmed();
    opts.coordinatorTokenEnv = obj.value(QLatin1String("coordinatorTokenEnv")).toString().trimmed();

    const QJsonObject guard = obj.value(QLatin1String("sourceGuard")).toObject();
    if (!guard.isEmpty()) {
        opts.sourceGuard.maxSourceLagSeconds = qMax(1, int(jsonInteger(guard.value(QLatin1String("maxSourceLagSeconds")), 30)));
        opts.sourceGuard.maxSourceCpuPct = qBound(10, int(jsonInteger(guard.value(QLatin1String("maxSourceCpuPct")), 85)), 100);
        opts.sourceGuard.adaptiveBackoff = guard.value(QLatin1String("adaptiveBackoff")).toBool(true);
        opts.sourceGuard.minConcurrentChunks = qMax(1, int(jsonInteger(guard.value(QLatin1String("minConcurrentChunks")), 1)));
        opts.sourceGuard.maxQueryLatencyMs = qMax<qint64>(100, jsonInteger(guard.value(QLatin1String("maxQueryLatencyMs")), 5000));
    }

    const QJsonObject stage = obj.value(QLatin1String("objectStage")).toObject();
    if (!stage.isEmpty()) {
        opts.objectStage.endpoint = stage.value(QLatin1String("endpoint")).toString().trimmed();
        opts.objectStage.bucket = stage.value(QLatin1String("bucket")).toString().trimmed();
        opts.objectStage.prefix = stage.value(QLatin1String("prefix")).toString().trimmed();
        const QString fmt = stage.value(QLatin1String("format")).toString().trimmed().toLower();
        if (!fmt.isEmpty())
            opts.objectStage.format = fmt;
        opts.objectStage.localStagingDir = stage.value(QLatin1String("localStagingDir")).toString().trimmed();
        opts.objectStage.accessKeyEnv = stage.value(QLatin1String("accessKeyEnv")).toString().trimmed();
        opts.objectStage.secretKeyEnv = stage.value(QLatin1String("secretKeyEnv")).toString().trimmed();
        opts.objectStage.cleanupAfterLoad = stage.value(QLatin1String("cleanupAfterLoad")).toBool(true);
    }

    const QJsonObject cdc = obj.value(QLatin1String("onlineCdc")).toObject();
    if (!cdc.isEmpty()) {
        const QString eng = cdc.value(QLatin1String("cdcEngine")).toString().trimmed().toLower();
        if (!eng.isEmpty())
            opts.onlineCdc.cdcEngine = eng;
        opts.onlineCdc.watermarkColumn = cdc.value(QLatin1String("watermarkColumn")).toString().trimmed();
        opts.onlineCdc.pollIntervalMs = qBound(50, int(jsonInteger(cdc.value(QLatin1String("pollIntervalMs")), 500)), 60000);
        opts.onlineCdc.replayParallelism = qBound(1, int(jsonInteger(cdc.value(QLatin1String("replayParallelism")), 4)), 64);
        opts.onlineCdc.replayBatchSize = qBound(10, int(jsonInteger(cdc.value(QLatin1String("replayBatchSize")), 1000)), 50000);
        opts.onlineCdc.autoAdvanceSequences = cdc.value(QLatin1String("autoAdvanceSequences")).toBool(true);
        opts.onlineCdc.enableReverseSync = cdc.value(QLatin1String("enableReverseSync")).toBool(false);
        opts.onlineCdc.walDir = cdc.value(QLatin1String("walDir")).toString().trimmed();
        opts.onlineCdc.externalStreamFile = cdc.value(QLatin1String("externalStreamFile")).toString().trimmed();
    }
    return opts;
}

namespace {

bool isIntegerSqlType(const QString &rawType) {
    const QString u = rawType.trimmed().toUpper();
    return u.contains(QLatin1String("INT")) || u.contains(QLatin1String("SERIAL")) ||
           (u.startsWith(QLatin1String("NUMBER")) && !u.contains(QLatin1Char(',')));
}

bool isDateOrTimestampType(const QString &rawType) {
    const QString u = rawType.trimmed().toUpper();
    return u.contains(QLatin1String("DATE")) || u.contains(QLatin1String("TIME"));
}

QString makeChunkId(const QString &tableKey, int index, const QString &suffix = {}) {
    QString clean = tableKey;
    for (int i = 0; i < int(clean.size()); ++i) {
        const QChar c = clean.at(i);
        if (!c.isLetterOrNumber() && c != QLatin1Char('_') && c != QLatin1Char('-'))
            clean[i] = QLatin1Char('_');
    }
    if (clean.isEmpty())
        clean = QStringLiteral("tbl");
    const QString base = QStringLiteral("%1#s%2").arg(clean).arg(index, 5, 10, QLatin1Char('0'));
    return suffix.isEmpty() ? base : (base + suffix);
}

QString buildRangePredicate(const QString &quotedCol,
                            const QString &lo,
                            const QString &hi,
                            bool loInc,
                            bool hiInc,
                            bool isNumeric) {
    const QString loLit = isNumeric ? lo : (QLatin1Char('\'') + QString(lo).replace(QLatin1Char('\''), QStringLiteral("''")) + QLatin1Char('\''));
    const QString hiLit = isNumeric ? hi : (QLatin1Char('\'') + QString(hi).replace(QLatin1Char('\''), QStringLiteral("''")) + QLatin1Char('\''));
    return QStringLiteral("%1 %2 %3 AND %1 %4 %5")
        .arg(quotedCol,
             loInc ? QStringLiteral(">=") : QStringLiteral(">"),
             loLit,
             hiInc ? QStringLiteral("<=") : QStringLiteral("<"),
             hiLit);
}

qint64 runScalarLong(Database &db, const QString &sql, const Cancellation &cancel, bool *okOut = nullptr) {
    if (okOut) *okOut = false;
    try {
        const QueryResult res = db.execute(sql, {1, 4096, 1024}, cancel);
        if (!res.error.isEmpty() || res.cancelled || res.rows.isEmpty() || res.rows.front().isEmpty())
            return -1;
        const QVariant v = res.rows.front().front();
        if (!v.isValid() || v.isNull())
            return -1;
        bool ok = false;
        const qint64 n = v.toLongLong(&ok);
        if (!ok) {
            const double d = v.toDouble(&ok);
            if (!ok || !std::isfinite(d) || d < 0.0)
                return -1;
            if (okOut) *okOut = true;
            return static_cast<qint64>(std::llround(d));
        }
        if (okOut) *okOut = true;
        return n;
    } catch (const std::exception &) {
        return -1;
    }
}

QVector<MigrationShard> buildIntegerRangeShards(const QString &tableKey,
                                                const QString &splitCol,
                                                const QString &quotedCol,
                                                MigrationShardKind kind,
                                                qint64 minVal,
                                                qint64 maxVal,
                                                qint64 estimatedTotal,
                                                int shardCount) {
    QVector<MigrationShard> out;
    if (minVal > maxVal)
        std::swap(minVal, maxVal);
    if (minVal == maxVal || shardCount <= 1) {
        MigrationShard s;
        s.chunkId = makeChunkId(tableKey, 0);
        s.tableKey = tableKey;
        s.shardIndex = 0;
        s.kind = kind;
        s.splitColumn = splitCol;
        s.rangeLo = QString::number(minVal);
        s.rangeHi = QString::number(maxVal);
        s.loInclusive = true;
        s.hiInclusive = true;
        s.predicateSql = buildRangePredicate(quotedCol, s.rangeLo, s.rangeHi, true, true, true);
        s.estimatedRows = qMax<qint64>(0, estimatedTotal);
        out.push_back(std::move(s));
        return out;
    }
    const qint64 span = maxVal - minVal;
    const int actual = int(qMin<qint64>(shardCount, span + 1));
    const qint64 step = span / actual;
    const qint64 rem = span % actual;
    qint64 cur = minVal;
    out.reserve(actual);
    for (int i = 0; i < actual; ++i) {
        const bool isLast = (i == actual - 1);
        const qint64 next = isLast ? maxVal : (cur + step + (i < rem ? 1 : 0));
        MigrationShard s;
        s.chunkId = makeChunkId(tableKey, i);
        s.tableKey = tableKey;
        s.shardIndex = i;
        s.kind = kind;
        s.splitColumn = splitCol;
        s.rangeLo = QString::number(cur);
        s.rangeHi = QString::number(next);
        s.loInclusive = true;
        s.hiInclusive = isLast;
        s.predicateSql = buildRangePredicate(quotedCol, s.rangeLo, s.rangeHi, true, isLast, true);
        s.estimatedRows = estimatedTotal > 0 ? qMax<qint64>(1, estimatedTotal / actual) : 0;
        out.push_back(std::move(s));
        cur = next;
    }
    return out;
}

} // namespace

EstimatedRowCount estimateTableRowCountFast(Database &db,
                                            const ConnectionProfile &profile,
                                            const CatalogNode &tableNode,
                                            const QString &whereFilter,
                                            const Cancellation &cancel) {
    EstimatedRowCount out;
    out.source = QStringLiteral("unavailable");
    if (!whereFilter.trimmed().isEmpty())
        return out;

    const DatabaseKind k = profile.driver;
    const QString effSchema = migration_detail::effectiveSchemaName(profile, tableNode.schema);
    const QString tblLit = migration_detail::sqlStringLiteral(tableNode.object, k);
    const QString schLit = migration_detail::sqlStringLiteral(effSchema, k);
    bool ok = false;

    if (migration_detail::isPostgresFamily(k)) {
        const QString sql = QStringLiteral(
            "SELECT GREATEST(0, COALESCE(c.reltuples, -1))::bigint "
            "FROM pg_catalog.pg_class c "
            "JOIN pg_catalog.pg_namespace n ON n.oid = c.relnamespace "
            "WHERE n.nspname = %1 AND c.relname = %2 AND c.relkind IN ('r','p','m','f')")
                                .arg(schLit, tblLit);
        const qint64 n = runScalarLong(db, sql, cancel, &ok);
        if (ok && n >= 0) {
            out.rows = n;
            out.exact = false;
            out.source = QStringLiteral("catalog_stats");
            return out;
        }
    } else if (isMySqlFamily(k) || isAnalyticalMySql(k)) {
        const QString dbName = tableNode.database.trimmed().isEmpty() ? effSchema : tableNode.database;
        const QString sql = QStringLiteral(
            "SELECT COALESCE(table_rows, -1) FROM information_schema.tables "
            "WHERE table_schema = %1 AND table_name = %2")
                                .arg(migration_detail::sqlStringLiteral(dbName, k), tblLit);
        const qint64 n = runScalarLong(db, sql, cancel, &ok);
        if (ok && n >= 0) {
            out.rows = n;
            out.exact = false;
            out.source = QStringLiteral("catalog_stats");
            return out;
        }
    } else if (migration_detail::isOracleFamily(k) || k == DatabaseKind::Dameng) {
        const QString sql = QStringLiteral(
            "SELECT COALESCE(num_rows, -1) FROM all_tables "
            "WHERE UPPER(owner) = UPPER(%1) AND UPPER(table_name) = UPPER(%2)")
                                .arg(schLit, tblLit);
        const qint64 n = runScalarLong(db, sql, cancel, &ok);
        if (ok && n >= 0) {
            out.rows = n;
            out.exact = false;
            out.source = QStringLiteral("catalog_stats");
            return out;
        }
    } else if (k == DatabaseKind::SQLServer) {
        const QString sql = QStringLiteral(
            "SELECT COALESCE(SUM(ps.row_count), -1) "
            "FROM sys.dm_db_partition_stats ps "
            "JOIN sys.tables t ON t.object_id = ps.object_id "
            "JOIN sys.schemas s ON s.schema_id = t.schema_id "
            "WHERE ps.index_id IN (0, 1) AND s.name = %1 AND t.name = %2")
                                .arg(schLit, tblLit);
        const qint64 n = runScalarLong(db, sql, cancel, &ok);
        if (ok && n >= 0) {
            out.rows = n;
            out.exact = false;
            out.source = QStringLiteral("catalog_stats");
            return out;
        }
    } else if (migration_detail::isSqliteFamily(k)) {
        const QString statSql = QStringLiteral(
            "SELECT CAST(substr(stat, 1, instr(stat || ' ', ' ') - 1) AS INTEGER) "
            "FROM sqlite_stat1 WHERE tbl = %1 LIMIT 1").arg(tblLit);
        const qint64 statN = runScalarLong(db, statSql, cancel, &ok);
        if (ok && statN >= 0) {
            out.rows = statN;
            out.exact = false;
            out.source = QStringLiteral("catalog_stats");
            return out;
        }
        const QString qTbl = tableQualifiedName(profile, tableNode);
        const qint64 maxRowid = runScalarLong(db, QStringLiteral("SELECT COALESCE(MAX(_rowid_), 0) FROM ") + qTbl, cancel, &ok);
        if (ok && maxRowid >= 0) {
            out.rows = maxRowid;
            out.exact = false;
            out.source = QStringLiteral("rowid_max");
            return out;
        }
    } else if (k == DatabaseKind::ClickHouse) {
        const QString sql = QStringLiteral(
            "SELECT COALESCE(SUM(rows), 0) FROM system.parts "
            "WHERE active = 1 AND database = %1 AND table = %2")
                                .arg(schLit, tblLit);
        const qint64 n = runScalarLong(db, sql, cancel, &ok);
        if (ok && n >= 0) {
            out.rows = n;
            out.exact = false;
            out.source = QStringLiteral("catalog_stats");
            return out;
        }
    }

    return out;
}

TableShardPlan planTableMigrationShards(Database &srcDb,
                                        const ConnectionProfile &source,
                                        const MigrationObjectPlan &obj,
                                        const TableDefinition &def,
                                        const ScaleMigrationOptions &scaleOpts,
                                        const Cancellation &cancel) {
    TableShardPlan plan;
    plan.tableKey = obj.objectKey;
    const DatabaseKind k = source.driver;
    const qint64 targetRows = qMax<qint64>(1000, scaleOpts.chunkTargetRows);
    const int maxShards = qBound(1, scaleOpts.maxShardsPerTable, 65536);

    CatalogNode srcNode = obj.tablePlan.sourceTable;
    if (srcNode.object.isEmpty()) {
        srcNode.kind = QStringLiteral("table");
        srcNode.object = srcNode.name = obj.name;
        srcNode.schema = migration_detail::effectiveSchemaName(source, obj.schema);
        srcNode.database = source.database;
    }
    const QString qualified = tableQualifiedName(source, srcNode);

    if (scaleOpts.rowCountStrategy == MigrationRowCountStrategy::EstimatedFast) {
        const EstimatedRowCount est = estimateTableRowCountFast(srcDb, source, srcNode, obj.whereFilter, cancel);
        if (est.rows >= 0) {
            plan.estimatedTotalRows = est.rows;
            plan.rowCountEstimated = !est.exact;
        } else {
            plan.estimatedTotalRows = obj.rowCount;
            plan.rowCountEstimated = true;
        }
    } else {
        try {
            plan.estimatedTotalRows = migration_detail::queryTableRowCountSafe(srcDb, source, srcNode, obj.whereFilter, cancel);
            plan.rowCountEstimated = false;
        } catch (const std::exception &) {
            plan.estimatedTotalRows = obj.rowCount;
            plan.rowCountEstimated = true;
        }
    }

    const int desiredShards = plan.estimatedTotalRows > targetRows
                                  ? qBound(1, int((plan.estimatedTotalRows + targetRows - 1) / targetRows), maxShards)
                                  : 1;

    // Tier 1a: Explicit user split predicates.
    const QStringList userPreds = buildRecordsetChunkPredicates(obj, k);
    if (userPreds.size() > 1) {
        plan.strategy = MigrationShardKind::UserSplit;
        plan.strategyReason = QStringLiteral("用户自定义分片区间");
        for (int i = 0; i < int(userPreds.size()); ++i) {
            MigrationShard s;
            s.chunkId = makeChunkId(obj.objectKey, i);
            s.tableKey = obj.objectKey;
            s.shardIndex = i;
            s.kind = MigrationShardKind::UserSplit;
            s.splitColumn = obj.splitColumn;
            s.predicateSql = userPreds.at(i);
            s.estimatedRows = plan.estimatedTotalRows > 0 ? plan.estimatedTotalRows / int(userPreds.size()) : 0;
            plan.shards.push_back(std::move(s));
        }
        return plan;
    }

    // Tier 1b: Native partition splits.
    if (def.partitionSpec.enabled && desiredShards >= 1) {
        const auto partSplits = planPartitionedReadSplits(k, qualified, QStringLiteral("*"), def.partitionSpec, maxShards);
        if (partSplits.size() > 1) {
            plan.strategy = MigrationShardKind::Partition;
            plan.strategyReason = QStringLiteral("原生表分区并行切分");
            for (int i = 0; i < int(partSplits.size()); ++i) {
                MigrationShard s;
                s.chunkId = makeChunkId(obj.objectKey, i);
                s.tableKey = obj.objectKey;
                s.shardIndex = i;
                s.kind = MigrationShardKind::Partition;
                s.partitionName = partSplits.at(i).partitionName;
                s.estimatedRows = plan.estimatedTotalRows > 0 ? plan.estimatedTotalRows / int(partSplits.size()) : 0;
                plan.shards.push_back(std::move(s));
            }
            return plan;
        }
    }

    // Tier 2: Integer primary key / unique key range sharding.
    if (desiredShards > 1 || (plan.estimatedTotalRows <= 0 && scaleOpts.maxConcurrentChunks > 1)) {
        const TableColumn *pkCol = nullptr;
        for (const auto &col : def.columns) {
            if (col.primaryKey == 1 && isIntegerSqlType(col.type)) {
                pkCol = &col;
                break;
            }
        }
        if (pkCol) {
            const QString qPk = quoteIdentifier(pkCol->name, k);
            const QString boundSql = QStringLiteral("SELECT MIN(%1), MAX(%1) FROM %2").arg(qPk, qualified);
            try {
                const QueryResult qr = srcDb.execute(boundSql, {1, 4096, 1024}, cancel);
                if (qr.error.isEmpty() && !qr.cancelled && !qr.rows.isEmpty() && qr.rows.front().size() >= 2) {
                    bool okMin = false, okMax = false;
                    const qint64 minV = qr.rows.front().at(0).toLongLong(&okMin);
                    const qint64 maxV = qr.rows.front().at(1).toLongLong(&okMax);
                    if (okMin && okMax && maxV > minV) {
                        const int sc = qBound(2, desiredShards > 1 ? desiredShards : scaleOpts.maxConcurrentChunks, maxShards);
                        plan.strategy = MigrationShardKind::PrimaryKeyRange;
                        plan.strategyReason = quesail::trText(QStringLiteral("按整型主键 %1 自动区间切分")).arg(pkCol->name);
                        plan.shards = buildIntegerRangeShards(obj.objectKey, pkCol->name, qPk,
                                                              MigrationShardKind::PrimaryKeyRange,
                                                              minV, maxV, plan.estimatedTotalRows, sc);
                        return plan;
                    }
                }
            } catch (const std::exception &) {
            }
        }

        // Tier 2b: Date/timestamp primary key splitting (day-level).
        for (const auto &col : def.columns) {
            if (col.primaryKey == 1 && isDateOrTimestampType(col.type)) {
                const QString qCol = quoteIdentifier(col.name, k);
                const QString boundSql = QStringLiteral("SELECT MIN(%1), MAX(%1) FROM %2").arg(qCol, qualified);
                try {
                    const QueryResult qr = srcDb.execute(boundSql, {1, 4096, 1024}, cancel);
                    if (qr.error.isEmpty() && !qr.cancelled && !qr.rows.isEmpty() && qr.rows.front().size() >= 2) {
                        const QDate dMin = QDate::fromString(qr.rows.front().at(0).toString().left(10), Qt::ISODate);
                        const QDate dMax = QDate::fromString(qr.rows.front().at(1).toString().left(10), Qt::ISODate);
                        if (dMin.isValid() && dMax.isValid() && dMax > dMin) {
                            const qint64 days = dMin.daysTo(dMax);
                            const int sc = int(qMin<qint64>(qMax(2, desiredShards), days + 1));
                            const qint64 step = qMax<qint64>(1, (days + 1) / sc);
                            plan.strategy = MigrationShardKind::PrimaryKeyRange;
                            plan.strategyReason = quesail::trText(QStringLiteral("按时间主键 %1 自动区间切分")).arg(col.name);
                            int idx = 0;
                            for (QDate cur = dMin; cur <= dMax && idx < maxShards; cur = cur.addDays(step), ++idx) {
                                const QDate next = cur.addDays(step);
                                const bool last = next > dMax;
                                MigrationShard s;
                                s.chunkId = makeChunkId(obj.objectKey, idx);
                                s.tableKey = obj.objectKey;
                                s.shardIndex = idx;
                                s.kind = MigrationShardKind::PrimaryKeyRange;
                                s.splitColumn = col.name;
                                s.rangeLo = cur.toString(Qt::ISODate);
                                s.rangeHi = last ? dMax.toString(Qt::ISODate) : next.toString(Qt::ISODate);
                                s.loInclusive = true;
                                s.hiInclusive = last;
                                s.predicateSql = buildRangePredicate(qCol, s.rangeLo, s.rangeHi, true, last, false);
                                s.estimatedRows = plan.estimatedTotalRows > 0 ? plan.estimatedTotalRows / sc : 0;
                                plan.shards.push_back(std::move(s));
                                if (last) break;
                            }
                            if (!plan.shards.isEmpty())
                                return plan;
                        }
                    }
                } catch (const std::exception &) {
                }
                break;
            }
        }
    }

    // Tier 3: Physical address range splits for keyless tables.
    if (desiredShards > 1) {
        if (migration_detail::isSqliteFamily(k) && !def.withoutRowid) {
            bool okMin = false, okMax = false;
            const qint64 minR = runScalarLong(srcDb, QStringLiteral("SELECT MIN(_rowid_) FROM ") + qualified, cancel, &okMin);
            const qint64 maxR = runScalarLong(srcDb, QStringLiteral("SELECT MAX(_rowid_) FROM ") + qualified, cancel, &okMax);
            if (okMin && okMax && maxR > minR) {
                plan.strategy = MigrationShardKind::PhysicalAddressRange;
                plan.strategyReason = QStringLiteral("无主键表按 SQLite _rowid_ 物理区间切分");
                plan.shards = buildIntegerRangeShards(obj.objectKey, QStringLiteral("_rowid_"),
                                                      QStringLiteral("_rowid_"),
                                                      MigrationShardKind::PhysicalAddressRange,
                                                      minR, maxR, plan.estimatedTotalRows, desiredShards);
                return plan;
            }
        } else if (migration_detail::isPostgresFamily(k)) {
            const QString relSql = QStringLiteral(
                "SELECT GREATEST(0, c.relpages)::bigint FROM pg_catalog.pg_class c "
                "JOIN pg_catalog.pg_namespace n ON n.oid = c.relnamespace "
                "WHERE n.nspname = %1 AND c.relname = %2")
                                       .arg(migration_detail::sqlStringLiteral(srcNode.schema, k),
                                            migration_detail::sqlStringLiteral(srcNode.object, k));
            bool okPages = false;
            const qint64 pages = runScalarLong(srcDb, relSql, cancel, &okPages);
            if (okPages && pages > 1) {
                const int sc = int(qMin<qint64>(desiredShards, pages));
                const qint64 step = (pages + sc - 1) / sc;
                plan.strategy = MigrationShardKind::PhysicalAddressRange;
                plan.strategyReason = QStringLiteral("无主键表按 PostgreSQL ctid 页区间切分");
                for (int i = 0; i < sc; ++i) {
                    const qint64 pLo = qint64(i) * step;
                    const qint64 pHi = qMin<qint64>(pages + 1, qint64(i + 1) * step);
                    MigrationShard s;
                    s.chunkId = makeChunkId(obj.objectKey, i);
                    s.tableKey = obj.objectKey;
                    s.shardIndex = i;
                    s.kind = MigrationShardKind::PhysicalAddressRange;
                    s.splitColumn = QStringLiteral("ctid");
                    s.rangeLo = QStringLiteral("(%1,0)").arg(pLo);
                    s.rangeHi = QStringLiteral("(%1,0)").arg(pHi);
                    s.loInclusive = true;
                    s.hiInclusive = false;
                    s.predicateSql = QStringLiteral("ctid >= '%1'::tid AND ctid < '%2'::tid").arg(s.rangeLo, s.rangeHi);
                    s.estimatedRows = plan.estimatedTotalRows > 0 ? plan.estimatedTotalRows / sc : 0;
                    plan.shards.push_back(std::move(s));
                }
                return plan;
            }
        }
    }

    // Tier 4: Single-shard streaming fallback (no deep OFFSET).
    MigrationShard single;
    single.chunkId = makeChunkId(obj.objectKey, 0);
    single.tableKey = obj.objectKey;
    single.shardIndex = 0;
    single.kind = MigrationShardKind::SingleStream;
    single.estimatedRows = qMax<qint64>(0, plan.estimatedTotalRows);
    plan.shards.push_back(std::move(single));
    plan.strategy = MigrationShardKind::SingleStream;
    plan.strategyReason = QStringLiteral("单分片流式读取（避免深 OFFSET 分页）");
    return plan;
}

std::optional<QPair<MigrationShard, MigrationShard>> splitMigrationShardInHalf(
    const MigrationShard &shard,
    DatabaseKind sourceKind) {
    if (shard.kind != MigrationShardKind::PrimaryKeyRange &&
        shard.kind != MigrationShardKind::PhysicalAddressRange) {
        return std::nullopt;
    }
    if (shard.splitColumn.trimmed().isEmpty() || shard.rangeLo.isEmpty() || shard.rangeHi.isEmpty())
        return std::nullopt;

    bool okLo = false, okHi = false;
    const qint64 lo = shard.rangeLo.toLongLong(&okLo);
    const qint64 hi = shard.rangeHi.toLongLong(&okHi);
    if (okLo && okHi && hi - lo >= 2) {
        const qint64 mid = lo + (hi - lo) / 2;
        const QString qCol = shard.splitColumn == QLatin1String("_rowid_")
                                 ? QStringLiteral("_rowid_")
                                 : quoteIdentifier(shard.splitColumn, sourceKind);
        MigrationShard left = shard;
        left.chunkId = shard.chunkId + QStringLiteral("L");
        left.rangeHi = QString::number(mid);
        left.hiInclusive = false;
        left.predicateSql = buildRangePredicate(qCol, left.rangeLo, left.rangeHi, left.loInclusive, false, true);
        left.estimatedRows = qMax<qint64>(1, shard.estimatedRows / 2);

        MigrationShard right = shard;
        right.chunkId = shard.chunkId + QStringLiteral("R");
        right.rangeLo = QString::number(mid);
        right.loInclusive = true;
        right.predicateSql = buildRangePredicate(qCol, right.rangeLo, right.rangeHi, true, right.hiInclusive, true);
        right.estimatedRows = qMax<qint64>(1, shard.estimatedRows - left.estimatedRows);
        return qMakePair(left, right);
    }

    const QDate dLo = QDate::fromString(shard.rangeLo.left(10), Qt::ISODate);
    const QDate dHi = QDate::fromString(shard.rangeHi.left(10), Qt::ISODate);
    if (dLo.isValid() && dHi.isValid() && dLo.daysTo(dHi) >= 2) {
        const QDate dMid = dLo.addDays(dLo.daysTo(dHi) / 2);
        const QString qCol = quoteIdentifier(shard.splitColumn, sourceKind);
        MigrationShard left = shard;
        left.chunkId = shard.chunkId + QStringLiteral("L");
        left.rangeHi = dMid.toString(Qt::ISODate);
        left.hiInclusive = false;
        left.predicateSql = buildRangePredicate(qCol, left.rangeLo, left.rangeHi, left.loInclusive, false, false);
        left.estimatedRows = qMax<qint64>(1, shard.estimatedRows / 2);

        MigrationShard right = shard;
        right.chunkId = shard.chunkId + QStringLiteral("R");
        right.rangeLo = dMid.toString(Qt::ISODate);
        right.loInclusive = true;
        right.predicateSql = buildRangePredicate(qCol, right.rangeLo, right.rangeHi, true, right.hiInclusive, false);
        right.estimatedRows = qMax<qint64>(1, shard.estimatedRows - left.estimatedRows);
        return qMakePair(left, right);
    }
    return std::nullopt;
}

} // namespace quesail
