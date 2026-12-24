// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/cancellation.hpp"
#include "quesail/database_types.hpp"
#include "quesail/types.hpp"

#include <QString>
#include <QStringList>
#include <QVector>

namespace quesail {

// ---------------------------------------------------------------------------
// Engine Family & Identifier Validation / Quoting
// ---------------------------------------------------------------------------

enum class LakehouseDbaEngineFamily {
    Unknown,
    Databricks,
    Spark,
    Hive,
    Kyuubi,
    Impala
};

LakehouseDbaEngineFamily lakehouseDbaEngineFamily(DatabaseKind kind);
bool isLakehouseDbaKind(DatabaseKind kind);
QString lakehouseDbaEngineLabel(DatabaseKind kind);

QString quoteLakehouseDbaIdentifier(const QString &identifier,
                                    DatabaseKind kind = DatabaseKind::SparkSql,
                                    const QString &label = {});
QString quoteLakehouseDbaQualifiedTable(const QString &tablePath,
                                        DatabaseKind kind = DatabaseKind::SparkSql);
QString quoteLakehouseDbaQualifiedTable(const QString &catalog,
                                        const QString &schema,
                                        const QString &table,
                                        DatabaseKind kind = DatabaseKind::SparkSql);
QString quoteLakehouseDbaStringLiteral(const QString &value, const QString &label = {});
QString redactLakehouseDbaSecrets(const QString &text);
bool isLakehouseDbaSensitiveKey(const QString &key);

// ---------------------------------------------------------------------------
// 1. Catalog & External Tables
// ---------------------------------------------------------------------------

struct LakehouseDbaCatalogEntry {
    QString kind;
    QString namespaceName;
    QString name;
    bool isTemporary = false;
    QString extra;
};

struct LakehouseDbaTableDescribeRow {
    QString colName;
    QString dataType;
    QString comment;
};

struct LakehouseDbaPartitionEntry {
    QString partition;
    QString detail;
};

QString buildLakehouseDbaShowCatalogsSql(DatabaseKind kind);
QString buildLakehouseDbaShowSchemasSql(DatabaseKind kind, const QString &catalog = {});
QString buildLakehouseDbaShowTablesSql(DatabaseKind kind,
                                       const QString &schema = {},
                                       const QString &catalog = {});
QString buildLakehouseDbaDescribeExtendedSql(DatabaseKind kind, const QString &tablePath);
QString buildLakehouseDbaShowPartitionsSql(DatabaseKind kind, const QString &tablePath);

QVector<LakehouseDbaCatalogEntry> parseLakehouseDbaCatalogList(const QueryResult &result,
                                                               const QString &kindTag = {});
QVector<LakehouseDbaTableDescribeRow> parseLakehouseDbaDescribeExtended(const QueryResult &result);
QVector<LakehouseDbaPartitionEntry> parseLakehouseDbaPartitions(const QueryResult &result);

// ---------------------------------------------------------------------------
// 2. Delta / Iceberg Snapshots & Optimization
// ---------------------------------------------------------------------------

struct LakehouseDbaDeltaHistoryEntry {
    qint64 version = -1;
    QString timestamp;
    QString userName;
    QString operation;
    QString operationParameters;
    QString readVersion;
    QString isolationLevel;
    QString isBlindAppend;
};

struct LakehouseDbaIcebergSnapshot {
    QString committedAt;
    QString snapshotId;
    QString parentId;
    QString operation;
    QString manifestList;
    QString summary;
};

QString buildLakehouseDbaDeltaHistorySql(DatabaseKind kind,
                                         const QString &tablePath,
                                         int limit = 50);
QString buildLakehouseDbaOptimizeSql(DatabaseKind kind,
                                     const QString &tablePath,
                                     const QStringList &zorderColumns = {});
QString buildLakehouseDbaVacuumSql(DatabaseKind kind,
                                   const QString &tablePath,
                                   int retainHours = 168);
QString buildLakehouseDbaIcebergSnapshotsSql(DatabaseKind kind,
                                             const QString &tablePath,
                                             int limit = 50);
QString buildLakehouseDbaIcebergExpireSnapshotsSql(DatabaseKind kind,
                                                   const QString &tablePath,
                                                   const QString &olderThanTimestamp,
                                                   int retainLast = 5);

QVector<LakehouseDbaDeltaHistoryEntry> parseLakehouseDbaDeltaHistory(const QueryResult &result);
QVector<LakehouseDbaIcebergSnapshot> parseLakehouseDbaIcebergSnapshots(const QueryResult &result);

// ---------------------------------------------------------------------------
// 3. Partition Repair, Statistics & Impala Metadata Sync
// ---------------------------------------------------------------------------

QString buildLakehouseDbaMsckRepairSql(DatabaseKind kind,
                                       const QString &tablePath,
                                       bool syncPartitions = false);
QString buildLakehouseDbaAnalyzeTableSql(DatabaseKind kind,
                                         const QString &tablePath,
                                         bool forAllColumns = true);
QString buildLakehouseDbaImpalaInvalidateMetadataSql(const QString &tablePath = {});
QString buildLakehouseDbaImpalaRefreshTableSql(const QString &tablePath);

// ---------------------------------------------------------------------------
// 4. Session Configuration, Compactions, Locks & Query Cancel Preview
// ---------------------------------------------------------------------------

struct LakehouseDbaConfEntry {
    QString key;
    QString value;
    QString meaning;
    bool redacted = false;
};

struct LakehouseDbaCompactionEntry {
    QString compactionId;
    QString dbname;
    QString tabname;
    QString partname;
    QString type;
    QString state;
    QString workerId;
    QString startTime;
    QString duration;
};

struct LakehouseDbaLockEntry {
    QString lockId;
    QString database;
    QString table;
    QString partition;
    QString lockState;
    QString lockType;
    QString transactionId;
    QString user;
    QString host;
};

QString buildLakehouseDbaShowConfSql(DatabaseKind kind, const QString &filterKey = {});
QString buildLakehouseDbaShowCompactionsSql(DatabaseKind kind, const QString &dbName = {});
QString buildLakehouseDbaShowLocksSql(DatabaseKind kind,
                                      const QString &tablePath = {},
                                      bool extended = false);
QString buildLakehouseDbaCancelQueryPreview(DatabaseKind kind,
                                            const QString &queryId);

QVector<LakehouseDbaConfEntry> parseLakehouseDbaConf(const QueryResult &result);
QVector<LakehouseDbaCompactionEntry> parseLakehouseDbaCompactions(const QueryResult &result);
QVector<LakehouseDbaLockEntry> parseLakehouseDbaLocks(const QueryResult &result);

// ---------------------------------------------------------------------------
// 5. Bounded Live Query Helpers
// ---------------------------------------------------------------------------

QueryResult executeLakehouseDbaSql(
    const ConnectionProfile &profile,
    const QString &sql,
    const Cancellation &cancel = {},
    QueryLimits limits = QueryLimits{200, 4 * 1024 * 1024, 32768});

QVector<LakehouseDbaCatalogEntry> fetchLakehouseDbaCatalogList(
    const ConnectionProfile &profile,
    const QString &sql,
    const QString &kindTag = {},
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

QVector<LakehouseDbaTableDescribeRow> fetchLakehouseDbaDescribeExtended(
    const ConnectionProfile &profile,
    const QString &tablePath,
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

QVector<LakehouseDbaPartitionEntry> fetchLakehouseDbaPartitions(
    const ConnectionProfile &profile,
    const QString &tablePath,
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

QVector<LakehouseDbaDeltaHistoryEntry> fetchLakehouseDbaDeltaHistory(
    const ConnectionProfile &profile,
    const QString &tablePath,
    int limit = 50,
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

QVector<LakehouseDbaIcebergSnapshot> fetchLakehouseDbaIcebergSnapshots(
    const ConnectionProfile &profile,
    const QString &tablePath,
    int limit = 50,
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

QVector<LakehouseDbaConfEntry> fetchLakehouseDbaConf(
    const ConnectionProfile &profile,
    const QString &filterKey = {},
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

QVector<LakehouseDbaCompactionEntry> fetchLakehouseDbaCompactions(
    const ConnectionProfile &profile,
    const QString &dbName = {},
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

QVector<LakehouseDbaLockEntry> fetchLakehouseDbaLocks(
    const ConnectionProfile &profile,
    const QString &tablePath = {},
    bool extended = false,
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

} // namespace quesail
