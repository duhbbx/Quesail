// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "database.hpp"
#include "driver_traits.hpp"
#include "migration_sharding.hpp"

#include <QString>
#include <QStringList>
#include <QVariant>
#include <QVector>
#include <cstdint>

namespace quesail {

enum class ChunkDiffKind {
    MissingInTarget = 0,
    ExtraInTarget = 1,
    ValueMismatch = 2,
};

struct ChunkDiffEntry {
    ChunkDiffKind kind = ChunkDiffKind::ValueMismatch;
    QVariantList pkValues;
    QString pkSummary;
    QVector<QVariant> sourceRow;
    QVector<QVariant> targetRow;
    QString repairSql;
};

struct ChunkVerifyResult {
    QString chunkId;
    QString tableKey;
    bool matched = false;
    bool pushdownUsed = false;
    QString engineLabel;
    qint64 sourceRows = 0;
    qint64 targetRows = 0;
    std::uint64_t sourceDigest = 0;
    std::uint64_t targetDigest = 0;
    QString error;
};

/** Computes a deterministic 64-bit FNV-1a row digest used by both edge verification and SQLite traits. */
std::uint64_t computeCanonicalRowHash64(const QVector<QVariant> &row);

/**
 * Verifies a single migration shard using IChunkDigest server pushdown when
 * available, falling back seamlessly to IStreamReader / paged edge hashing so
 * every database combination is supported.
 */
ChunkVerifyResult verifyChunkFingerprint(Database &srcDb,
                                         const ConnectionProfile &source,
                                         const CatalogNode &srcTableNode,
                                         Database &dstDb,
                                         const ConnectionProfile &target,
                                         const CatalogNode &dstTableNode,
                                         const MigrationShard &shard,
                                         const QStringList &srcQuotedCols,
                                         const QStringList &dstQuotedCols,
                                         const Cancellation &cancel = cancellation());

/**
 * Recursively bisects a mismatched PK-range shard down to leafThreshold rows
 * (default 256), identifies exact missing/extra/mismatched PKs, and generates
 * deterministic repair SQL statements.
 */
QVector<ChunkDiffEntry> bisectMismatchedChunk(Database &srcDb,
                                              const ConnectionProfile &source,
                                              const CatalogNode &srcTableNode,
                                              Database &dstDb,
                                              const ConnectionProfile &target,
                                              const CatalogNode &dstTableNode,
                                              const MigrationShard &shard,
                                              const QStringList &srcQuotedCols,
                                              const QStringList &dstQuotedCols,
                                              const QVector<int> &pkColIndices,
                                              int leafThreshold = 256,
                                              int maxDepth = 12,
                                              int maxDiffs = 500,
                                              const Cancellation &cancel = cancellation());

/** Generates idempotent repair SQL statements for a list of detected diffs. */
QStringList generateChunkRepairSql(const ConnectionProfile &target,
                                   const CatalogNode &dstTableNode,
                                   const QStringList &dstQuotedCols,
                                   const QVector<int> &pkColIndices,
                                   const QVector<ChunkDiffEntry> &diffs);

} // namespace quesail
