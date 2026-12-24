// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/cancellation.hpp"
#include "quesail/types.hpp"

#include <QString>
#include <QVector>

namespace quesail {

// ---------------------------------------------------------------------------
// Identifier & Literal Validation / Quoting
// ---------------------------------------------------------------------------

QString quoteClickHouseIdentifier(const QString &identifier, const QString &label = {});
QString quoteClickHouseLiteral(const QString &value, const QString &label = {});
QString quoteClickHousePartitionId(const QString &partitionId);
QString quoteClickHouseMutationId(const QString &mutationId);
QString quoteClickHouseQueryId(const QString &queryId);

// ---------------------------------------------------------------------------
// 1. Partitions & Parts Health (system.parts)
// ---------------------------------------------------------------------------

struct ClickHousePartSummary {
    QString database;
    QString table;
    QString partition;
    qint64 parts = 0;
    qint64 rows = 0;
    qint64 bytesOnDisk = 0;
    qint64 uncompressedBytes = 0;
    double compressionRatio = 0.0;
    QString minTime;
    QString maxTime;
};

QString buildClickHousePartsSummarySql(const QString &database = {},
                                       const QString &table = {},
                                       int limit = 200);
QVector<ClickHousePartSummary> parseClickHousePartsSummary(const QueryResult &result);

QString buildClickHouseOptimizePartitionSql(const QString &database,
                                            const QString &table,
                                            const QString &partitionId = {},
                                            bool final = true);
QString buildClickHouseDetachPartitionSql(const QString &database,
                                          const QString &table,
                                          const QString &partitionId);
QString buildClickHouseAttachPartitionSql(const QString &database,
                                          const QString &table,
                                          const QString &partitionId);
QString buildClickHouseDropPartitionSql(const QString &database,
                                        const QString &table,
                                        const QString &partitionId);

// ---------------------------------------------------------------------------
// 2. Merges & Mutations (system.merges / system.mutations)
// ---------------------------------------------------------------------------

struct ClickHouseMergeInfo {
    QString database;
    QString table;
    QString resultPartName;
    double elapsed = 0.0;
    double progress = 0.0;
    qint64 numParts = 0;
    qint64 rowsRead = 0;
    qint64 rowsWritten = 0;
    qint64 bytesReadUncompressed = 0;
    qint64 memoryUsage = 0;
    bool isMutation = false;
};

struct ClickHouseMutationInfo {
    QString database;
    QString table;
    QString mutationId;
    QString command;
    QString createTime;
    qint64 partsToDo = 0;
    bool isDone = false;
    QString latestFailedPart;
    QString latestFailTime;
    QString latestFailReason;
};

QString buildClickHouseMergesSql(const QString &database = {}, int limit = 100);
QVector<ClickHouseMergeInfo> parseClickHouseDbaMerges(const QueryResult &result);

QString buildClickHouseMutationsSql(const QString &database = {},
                                    bool onlyIncomplete = false,
                                    int limit = 100);
QVector<ClickHouseMutationInfo> parseClickHouseDbaMutations(const QueryResult &result);

QString buildClickHouseKillMutationSql(const QString &database,
                                       const QString &table,
                                       const QString &mutationId);

// ---------------------------------------------------------------------------
// 3. Replicas, Replication Queue, Clusters & Disks
// ---------------------------------------------------------------------------

struct ClickHouseReplicaInfo {
    QString database;
    QString table;
    QString engine;
    bool isLeader = false;
    bool isReadonly = false;
    bool isSessionExpired = false;
    qint64 queueSize = 0;
    qint64 absoluteDelay = 0;
    qint64 activeReplicas = 0;
    qint64 totalReplicas = 0;
    qint64 logPointer = 0;
    qint64 totalParts = 0;
};

struct ClickHouseReplicationQueueEntry {
    QString database;
    QString table;
    QString replicaName;
    qint64 position = 0;
    QString nodeName;
    QString type;
    QString newPartName;
    qint64 numTries = 0;
    QString exception;
    QString lastPostponeReason;
};

struct ClickHouseClusterNode {
    QString cluster;
    int shardNum = 0;
    int replicaNum = 0;
    QString hostName;
    QString hostAddress;
    int port = 0;
    bool isLocal = false;
    qint64 errorsCount = 0;
};

struct ClickHouseDiskInfo {
    QString name;
    QString path;
    qint64 freeSpace = 0;
    qint64 totalSpace = 0;
    qint64 unreservedSpace = 0;
    QString type;
    bool isReadOnly = false;
};

QString buildClickHouseDbaReplicasSql(const QString &database = {}, int limit = 200);
QVector<ClickHouseReplicaInfo> parseClickHouseDbaReplicas(const QueryResult &result);

QString buildClickHouseReplicationQueueSql(const QString &database = {},
                                           const QString &table = {},
                                           int limit = 100);
QVector<ClickHouseReplicationQueueEntry> parseClickHouseReplicationQueue(const QueryResult &result);

QString buildClickHouseClustersSql(const QString &clusterFilter = {}, int limit = 200);
QVector<ClickHouseClusterNode> parseClickHouseClusters(const QueryResult &result);

QString buildClickHouseDisksSql(int limit = 100);
QVector<ClickHouseDiskInfo> parseClickHouseDisks(const QueryResult &result);

// ---------------------------------------------------------------------------
// 4. Slow Queries & Process Kill (system.query_log / system.processes)
// ---------------------------------------------------------------------------

struct ClickHouseQueryLogEntry {
    QString queryStartTime;
    QString queryId;
    QString user;
    qint64 queryDurationMs = 0;
    qint64 readRows = 0;
    qint64 readBytes = 0;
    qint64 resultRows = 0;
    qint64 memoryUsage = 0;
    QString type;
    QString query;
};

struct ClickHouseProcessInfo {
    QString queryId;
    QString user;
    QString address;
    double elapsed = 0.0;
    qint64 readRows = 0;
    qint64 readBytes = 0;
    qint64 memoryUsage = 0;
    qint64 peakMemoryUsage = 0;
    bool isCancelled = false;
    QString query;
};

QString buildClickHouseQueryLogSql(const QString &sortBy = QStringLiteral("duration"),
                                   double minDurationMs = 0.0,
                                   int limit = 50);
QVector<ClickHouseQueryLogEntry> parseClickHouseQueryLog(const QueryResult &result);

QString buildClickHouseProcessesSql(int limit = 100);
QVector<ClickHouseProcessInfo> parseClickHouseProcesses(const QueryResult &result);

QString buildClickHouseDbaKillQuerySql(const QString &queryId, bool sync = false);

// ---------------------------------------------------------------------------
// 5. Bounded Live Query Helpers
// ---------------------------------------------------------------------------

QueryResult executeClickHouseDbaSql(
    const ConnectionProfile &profile,
    const QString &sql,
    const Cancellation &cancel = {},
    QueryLimits limits = QueryLimits{200, 4 * 1024 * 1024, 32768});

QVector<ClickHousePartSummary> fetchClickHousePartsSummary(
    const ConnectionProfile &profile,
    const QString &database = {},
    const QString &table = {},
    int limit = 200,
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

QVector<ClickHouseMergeInfo> fetchClickHouseMerges(
    const ConnectionProfile &profile,
    const QString &database = {},
    int limit = 100,
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

QVector<ClickHouseMutationInfo> fetchClickHouseMutations(
    const ConnectionProfile &profile,
    const QString &database = {},
    bool onlyIncomplete = false,
    int limit = 100,
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

QVector<ClickHouseReplicaInfo> fetchClickHouseReplicas(
    const ConnectionProfile &profile,
    const QString &database = {},
    int limit = 200,
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

QVector<ClickHouseReplicationQueueEntry> fetchClickHouseReplicationQueue(
    const ConnectionProfile &profile,
    const QString &database = {},
    const QString &table = {},
    int limit = 100,
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

QVector<ClickHouseClusterNode> fetchClickHouseClusters(
    const ConnectionProfile &profile,
    const QString &clusterFilter = {},
    int limit = 200,
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

QVector<ClickHouseDiskInfo> fetchClickHouseDisks(
    const ConnectionProfile &profile,
    int limit = 100,
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

QVector<ClickHouseQueryLogEntry> fetchClickHouseQueryLog(
    const ConnectionProfile &profile,
    const QString &sortBy = QStringLiteral("duration"),
    double minDurationMs = 0.0,
    int limit = 50,
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

QVector<ClickHouseProcessInfo> fetchClickHouseProcesses(
    const ConnectionProfile &profile,
    int limit = 100,
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

} // namespace quesail
