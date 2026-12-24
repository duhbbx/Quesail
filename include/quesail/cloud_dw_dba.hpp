// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/cancellation.hpp"
#include "quesail/database_types.hpp"
#include "quesail/types.hpp"

#include <QString>
#include <QVector>

namespace quesail {

// ---------------------------------------------------------------------------
// Engine Detection, Identifier Quoting & Safety Validation
// ---------------------------------------------------------------------------

enum class CloudDwDbaEngine {
    BigQuery,
    Redshift,
    Hologres
};

CloudDwDbaEngine detectCloudDwDbaEngine(DatabaseKind kind);
QString cloudDwDbaEngineDisplayName(CloudDwDbaEngine engine);
QString cloudDwDbaEngineShortKey(CloudDwDbaEngine engine);

QString validateCloudDwDbaRegion(const QString &region);
void validateCloudDwDbaNoCredentials(const QString &input, const QString &label = {});
QString quoteCloudDwDbaIdentifier(CloudDwDbaEngine engine,
                                  const QString &identifier,
                                  const QString &label = {});
QString quoteCloudDwDbaQualifiedTable(CloudDwDbaEngine engine,
                                      const QString &schema,
                                      const QString &table);

// ---------------------------------------------------------------------------
// 1. Jobs, Slot & Scan Cost (BigQuery JOBS_BY_PROJECT / Redshift SVL_QLOG / Hologres hg_query_log)
// ---------------------------------------------------------------------------

struct CloudDwDbaJobCostInfo {
    QString jobOrQueryId;
    QString user;
    QString state;
    QString jobType;
    QString startTime;
    QString endTime;
    double durationMs = 0.0;
    qint64 totalBytesProcessed = 0;
    qint64 totalBytesBilled = 0;
    qint64 slotMsOrCpuMs = 0;
    qint64 memoryBytes = 0;
    bool cacheHitOrAborted = false;
    QString query;
};

QString buildCloudDwDbaJobCostSql(CloudDwDbaEngine engine,
                                  const QString &region = QStringLiteral("region-us"),
                                  int lookbackHours = 24,
                                  double minDurationSec = 0.0,
                                  int limit = 100);
QVector<CloudDwDbaJobCostInfo> parseCloudDwDbaJobCost(CloudDwDbaEngine engine,
                                                      const QueryResult &result);

// ---------------------------------------------------------------------------
// 2. Storage, Shards & Table Bloat (TABLE_STORAGE / SVV_TABLE_INFO / hg_table_storage_status)
// ---------------------------------------------------------------------------

struct CloudDwDbaTableStorageInfo {
    QString schemaName;
    QString tableName;
    qint64 rowCount = 0;
    qint64 totalBytes = 0;
    qint64 activeOrHotBytes = 0;
    qint64 longTermOrColdBytes = 0;
    qint64 timeTravelOrUnsortedMetric = 0; // BQ: time travel bytes; RS: size MB
    double bloatOrUnsortedPct = 0.0;       // RS: unsorted %; BQ/HG: 0 or ratio
    double statsOffOrSkew = 0.0;           // RS: stats_off / skew_rows
    qint64 shardCount = 0;                 // Hologres shard_count
    QString distOrOrientation;             // RS: diststyle/sortkey; HG: orientation
    QString extraDetail;
};

QString buildCloudDwDbaTableStorageSql(CloudDwDbaEngine engine,
                                       const QString &schemaFilter = {},
                                       const QString &tableFilter = {},
                                       const QString &region = QStringLiteral("region-us"),
                                       int limit = 100);
QVector<CloudDwDbaTableStorageInfo> parseCloudDwDbaTableStorage(CloudDwDbaEngine engine,
                                                                const QueryResult &result);

// ---------------------------------------------------------------------------
// 3. Locks, Waits & Active Sessions (STV_LOCKS / pg_locks / BigQuery Running Jobs)
// ---------------------------------------------------------------------------

struct CloudDwDbaLockSessionInfo {
    QString pidOrJobId;
    QString user;
    QString database;
    QString objectName;
    QString lockModeOrType;
    QString statusOrState;
    bool granted = true;
    QString waitDetail;
    QString startedAt;
    QString query;
};

QString buildCloudDwDbaLocksAndSessionsSql(CloudDwDbaEngine engine,
                                           const QString &region = QStringLiteral("region-us"),
                                           int limit = 100);
QVector<CloudDwDbaLockSessionInfo> parseCloudDwDbaLocksAndSessions(CloudDwDbaEngine engine,
                                                                   const QueryResult &result);
QString buildCloudDwDbaCancelSessionSql(CloudDwDbaEngine engine,
                                        const QString &pidOrJobId);

// ---------------------------------------------------------------------------
// 4. Maintenance, Materialized Views & Redacted Export Wizards
// ---------------------------------------------------------------------------

QString buildCloudDwDbaVacuumSql(CloudDwDbaEngine engine,
                                 const QString &schema,
                                 const QString &table,
                                 const QString &mode = {});
QString buildCloudDwDbaAnalyzeSql(CloudDwDbaEngine engine,
                                  const QString &schema,
                                  const QString &table);
QString buildCloudDwDbaExportSql(CloudDwDbaEngine engine,
                                 const QString &schema,
                                 const QString &table,
                                 const QString &targetUri,
                                 const QString &format = QStringLiteral("PARQUET"),
                                 const QString &iamRolePlaceholder = QStringLiteral("<IAM_ROLE>"));
QString buildCloudDwDbaMaterializedViewSql(CloudDwDbaEngine engine,
                                           const QString &schema,
                                           const QString &viewName);
QString buildCloudDwDbaHologresTableGroupSql(const QString &action,
                                             const QString &tableGroupName,
                                             int shardCount = 40,
                                             const QString &schema = {},
                                             const QString &table = {});

// ---------------------------------------------------------------------------
// 5. Bounded Live Query Helpers
// ---------------------------------------------------------------------------

QueryResult executeCloudDwDbaSql(
    const ConnectionProfile &profile,
    const QString &sql,
    const Cancellation &cancel = {},
    QueryLimits limits = QueryLimits{200, 4 * 1024 * 1024, 32768});

QVector<CloudDwDbaJobCostInfo> fetchCloudDwDbaJobCost(
    const ConnectionProfile &profile,
    const QString &region = QStringLiteral("region-us"),
    int lookbackHours = 24,
    double minDurationSec = 0.0,
    int limit = 100,
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

QVector<CloudDwDbaTableStorageInfo> fetchCloudDwDbaTableStorage(
    const ConnectionProfile &profile,
    const QString &schemaFilter = {},
    const QString &tableFilter = {},
    const QString &region = QStringLiteral("region-us"),
    int limit = 100,
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

QVector<CloudDwDbaLockSessionInfo> fetchCloudDwDbaLocksAndSessions(
    const ConnectionProfile &profile,
    const QString &region = QStringLiteral("region-us"),
    int limit = 100,
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

} // namespace quesail
