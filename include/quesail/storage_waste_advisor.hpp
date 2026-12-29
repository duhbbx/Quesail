// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/cancellation.hpp"
#include "quesail/database_types.hpp"
#include "quesail/types.hpp"

#include <QString>
#include <QStringList>
#include <QVector>

#include <functional>
#include <optional>

namespace quesail {

class Database;

/**
 * Category of a detected storage or index waste finding.
 */
enum class StorageWasteCategory {
    UnusedIndex,
    RedundantIndex,
    TableBloat,
    OverSizedColumn,
    ColdPartition
};

/**
 * Severity level of a storage or index waste finding.
 */
enum class StorageWasteSeverity {
    Info,
    Warn,
    High
};

/**
 * Normalized index metadata used by redundant/duplicate index analysis.
 */
struct IndexLayoutInfo {
    QString schema;
    QString table;
    QString indexName;
    QStringList columns;
    bool isUnique = false;
    bool isPrimary = false;
    QString accessMethod = QStringLiteral("btree");
    QString filterPredicate;
    qint64 sizeBytes = 0;
    qint64 scanCount = 0;
};

/**
 * A single actionable storage/index waste finding with reviewable SQL remediation.
 */
struct StorageWasteFinding {
    StorageWasteCategory category = StorageWasteCategory::UnusedIndex;
    StorageWasteSeverity severity = StorageWasteSeverity::Info;
    QString schema;
    QString table;
    QString objectName;
    qint64 estimatedReclaimBytes = 0;
    QString metricSummary;
    QString detail;
    QString remediationSql;
    QString lowLockNote;
};

/**
 * Bounded scan configuration for storage and index waste analysis.
 */
struct StorageWasteScanOptions {
    bool checkUnusedIndexes = true;
    bool checkRedundantIndexes = true;
    bool checkTableBloat = true;
    bool checkOversizedColumns = true;
    bool checkColdPartitions = true;
    int maxTablesToSample = 40;
    int sampleRowsPerTable = 2000;
    int coldPartitionDays = 180;
};

/**
 * Aggregated result of a storage and index waste scan.
 */
struct StorageWasteReport {
    QString engineName;
    QString connectionLabel;
    QString generatedAtIso;
    qint64 totalReclaimableBytes = 0;
    QVector<StorageWasteFinding> findings;
    int unusedIndexCount = 0;
    int redundantIndexCount = 0;
    int bloatCount = 0;
    int oversizedColumnCount = 0;
    int coldPartitionCount = 0;
    QStringList warnings;
    QString error;
    bool cancelled = false;
};

QString storageWasteCategoryKey(StorageWasteCategory category);
QString storageWasteCategoryLabel(StorageWasteCategory category);
QString storageWasteSeverityKey(StorageWasteSeverity severity);
QString storageWasteSeverityLabel(StorageWasteSeverity severity);
QString formatStorageBytes(qint64 bytes);
QString sanitizeStorageConnectionLabel(const ConnectionProfile &profile);

/**
 * Sorts findings by severity/reclaimable size and recomputes summary counters.
 */
void finalizeStorageWasteReport(StorageWasteReport &report);

/**
 * Detects exact duplicate and B-tree left-prefix redundant indexes.
 * Never recommends dropping a PRIMARY KEY or UNIQUE index in favor of a non-unique wider index.
 * Non-B-tree indexes (e.g. GIN/GiST/HASH/BRIN) are only flagged on exact column+method+predicate duplicates.
 */
QVector<StorageWasteFinding> analyzeRedundantIndexes(const QVector<IndexLayoutInfo> &indexes,
                                                     DatabaseKind kind);

/**
 * Evaluates whether a sampled column is significantly oversized:
 * - VARCHAR/CHAR/NVARCHAR(>=128) where actualMaxLen * 4 <= declaredMaxLen (with rowEstimate > 0)
 * - BIGINT/INT8 where sampled min/max fits safely inside SMALLINT or INT with headroom
 */
std::optional<StorageWasteFinding> evaluateOversizedColumn(const QString &schema,
                                                           const QString &table,
                                                           const QString &columnName,
                                                           const QString &declaredType,
                                                           qint64 declaredMaxLen,
                                                           qint64 actualMaxLen,
                                                           bool hasIntStats,
                                                           qint64 minIntValue,
                                                           qint64 maxIntValue,
                                                           qint64 rowEstimate,
                                                           DatabaseKind kind);

/**
 * Builds engine-appropriate low-lock DROP INDEX DDL (never executed automatically).
 */
QString buildStorageWasteLowLockDropIndexSql(const QString &schema,
                                             const QString &table,
                                             const QString &indexName,
                                             DatabaseKind kind,
                                             QString *lowLockNoteOut = nullptr);

/**
 * Builds engine-appropriate table bloat / fragmentation remediation SQL.
 */
QString buildStorageWasteBloatRemediationSql(const QString &schema,
                                             const QString &table,
                                             DatabaseKind kind,
                                             QString *lowLockNoteOut = nullptr);

/**
 * Builds engine-appropriate cold partition archive/drop remediation SQL.
 */
QString buildColdPartitionRemediationSql(const QString &schema,
                                         const QString &table,
                                         const QString &partitionName,
                                         DatabaseKind kind,
                                         QString *lowLockNoteOut = nullptr);

/**
 * Runs a bounded read-only storage & index waste analysis on the caller's (worker) thread.
 * Permission or missing-view errors are captured in report.warnings rather than aborting other checks.
 */
StorageWasteReport runStorageWasteAnalysis(
    Database &db,
    const ConnectionProfile &profile,
    const QString &schemaFilter,
    const StorageWasteScanOptions &options,
    const Cancellation &cancel,
    std::function<void(int step, int totalSteps, const QString &message)> progress = {});

/**
 * Renders the report as UTF-8 Markdown with summary metrics, findings table, and SQL blocks.
 */
QString renderStorageWasteMarkdown(const StorageWasteReport &report);

/**
 * Renders all findings' remediation SQL as an annotated, review-only SQL script.
 */
QString renderStorageWasteSql(const StorageWasteReport &report);

} // namespace quesail
