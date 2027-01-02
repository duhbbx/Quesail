// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "database.hpp"
#include "migration_engine.hpp"
#include "table_design.hpp"

#include <QString>
#include <QStringList>
#include <QVariant>
#include <QVector>
#include <optional>

namespace quesail {

enum class MigrationShardKind {
    SingleStream = 0,
    Partition = 1,
    PrimaryKeyRange = 2,
    PhysicalAddressRange = 3,
    UserSplit = 4,
};

struct MigrationShard {
    QString chunkId;
    QString tableKey;
    int shardIndex = 0;
    MigrationShardKind kind = MigrationShardKind::SingleStream;
    QString splitColumn;
    QString rangeLo;
    QString rangeHi;
    bool loInclusive = true;
    bool hiInclusive = false;
    QString predicateSql;
    QString partitionName;
    qint64 estimatedRows = 0;
};

struct TableShardPlan {
    QString tableKey;
    qint64 estimatedTotalRows = 0;
    bool rowCountEstimated = true;
    MigrationShardKind strategy = MigrationShardKind::SingleStream;
    QString strategyReason;
    QVector<MigrationShard> shards;
};

struct EstimatedRowCount {
    qint64 rows = -1;
    bool exact = false;
    QString source; // "catalog_stats" / "rowid_max" / "exact_count" / "unavailable"
};

/**
 * Estimates table row count using system catalog statistics to avoid full-table
 * SELECT COUNT(*) scans on billion-row tables. Falls back gracefully to -1 when
 * statistics are unavailable.
 */
EstimatedRowCount estimateTableRowCountFast(Database &db,
                                            const ConnectionProfile &profile,
                                            const CatalogNode &tableNode,
                                            const QString &whereFilter,
                                            const Cancellation &cancel = cancellation());

/**
 * Plans parallel intra-table read shards across 4 tiers:
 * 1) Explicit user split range or native table partitions;
 * 2) Numeric/Date/String primary-key or unique-key range chunks;
 * 3) Physical address range chunks (PG ctid, SQLite _rowid_, Oracle ROWID, ClickHouse parts);
 * 4) Single-shard streaming fallback (never deep OFFSET).
 */
TableShardPlan planTableMigrationShards(Database &srcDb,
                                        const ConnectionProfile &source,
                                        const MigrationObjectPlan &obj,
                                        const TableDefinition &def,
                                        const ScaleMigrationOptions &scaleOpts,
                                        const Cancellation &cancel = cancellation());

/**
 * Deterministically splits a numeric/date/rowid shard into two child shards on
 * skew or timeout. Returns std::nullopt if the shard cannot be split further.
 */
std::optional<QPair<MigrationShard, MigrationShard>> splitMigrationShardInHalf(
    const MigrationShard &shard,
    DatabaseKind sourceKind);

} // namespace quesail
