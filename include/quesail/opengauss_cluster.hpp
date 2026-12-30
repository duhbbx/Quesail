// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/cancellation.hpp"
#include "quesail/database.hpp"
#include "quesail/database_types.hpp"
#include "quesail/types.hpp"

#include <QString>
#include <QStringList>
#include <QVector>

namespace quesail {

// ---------------------------------------------------------------------------
// 1. Node Role & Cluster Topology
// ---------------------------------------------------------------------------

struct OpenGaussNodeRoleInfo {
    QString role;             // "Primary", "Standby", "Cascade Standby", "Coordinator", "DataNode", "Standalone", "Unknown"
    QString dbState;
    bool inRecovery = false;
    QString sqlCompatibility;
    QString serverAddr;
    int serverPort = 0;
    QString database;
    QString nodeName;
    bool isDistributed = false;
    QString detail;
};

struct OpenGaussClusterMember {
    QString nodeName;
    QString role;
    QString dbState;
    QString syncState;
    QString localAddr;
    QString peerAddr;
    QString senderLsn;
    QString replayLsn;
    qint64 replayLagBytes = -1;
    QString detail;
};

// ---------------------------------------------------------------------------
// 2. Host OS Metrics, File I/O, Storage & Partition Summaries
// ---------------------------------------------------------------------------

struct OpenGaussOsMetric {
    QString name;
    QString value;
    QString unit;
    QString category;
    QString comments;
};

struct OpenGaussOsSummary {
    int cpuCount = 0;
    double cpuBusyPct = -1.0;
    double ioWaitPct = -1.0;
    double loadAvg = -1.0;
    double physicalMemGb = -1.0;
    QVector<OpenGaussOsMetric> metrics;
};

struct OpenGaussFileIoStat {
    QString fileName;
    qint64 phyrds = 0;
    qint64 phywrts = 0;
    double readTimeMs = 0.0;
    double writeTimeMs = 0.0;
    double avgReadMs = 0.0;
    double avgWriteMs = 0.0;
    qint64 readBytes = 0;
    qint64 writeBytes = 0;
};

struct OpenGaussStorageEntry {
    QString name;
    QString kind; // "Database" or "Tablespace"
    QString location;
    qint64 sizeBytes = 0;
    QString sizePretty;
};

struct OpenGaussPartitionTableSummary {
    QString schema;
    QString tableName;
    QString strategy;
    int partitionCount = 0;
    QString distributionType;
    QString distributionColumns;
    QString sizePretty;
};

// ---------------------------------------------------------------------------
// 3. Multi-Node Cluster SQL Broadcast Runner
// ---------------------------------------------------------------------------

struct ClusterSqlTarget {
    QString label;
    QString host;
    int port = 5432;
    QString role;
    ConnectionProfile profile;
};

struct ClusterSqlNodeOutcome {
    QString targetLabel;
    QString endpoint;
    QString role;
    bool succeeded = false;
    qint64 durationMs = 0;
    qint64 affectedRows = 0;
    QStringList columns;
    QVector<QVector<QVariant>> rows;
    bool truncated = false;
    QString error;
};

struct ClusterSqlBroadcastResult {
    QString sql;
    QVector<ClusterSqlNodeOutcome> outcomes;
    int succeededCount = 0;
    int failedCount = 0;
    bool cancelled = false;
    qint64 totalDurationMs = 0;
};

// SQL builders (pure, testable).
QString buildOpenGaussNodeRoleSql();
QString buildOpenGaussClusterTopologySql();
QString buildOpenGaussClusterReplicationFallbackSql();
QString buildOpenGaussPgxcNodesSql();
QString buildOpenGaussOsRuntimeSql();
QString buildOpenGaussOsRuntimeFallbackSql();
QString buildOpenGaussFileIoStatSql(int limit = 100);
QString buildOpenGaussFileIoFallbackSql(int limit = 100);
QString buildOpenGaussStorageUsageSql();
QString buildOpenGaussPartitionSummarySql(int limit = 200);

// Result parsers (pure, testable).
OpenGaussNodeRoleInfo parseOpenGaussNodeRole(const QueryResult &result);
QVector<OpenGaussClusterMember> parseOpenGaussClusterMembers(const QueryResult &result);
OpenGaussOsSummary parseOpenGaussOsRuntime(const QueryResult &result);
QVector<OpenGaussFileIoStat> parseOpenGaussFileIoStats(const QueryResult &result);
QVector<OpenGaussStorageEntry> parseOpenGaussStorageUsage(const QueryResult &result);
QVector<OpenGaussPartitionTableSummary> parseOpenGaussPartitionSummary(const QueryResult &result);

// Live fetchers (call off GUI thread).
OpenGaussNodeRoleInfo fetchOpenGaussNodeRole(const ConnectionProfile &profile,
                                             const Cancellation &cancel = cancellation(),
                                             QString *errorOut = nullptr);
QVector<OpenGaussClusterMember> fetchOpenGaussClusterMembers(const ConnectionProfile &profile,
                                                             const Cancellation &cancel = cancellation(),
                                                             QString *errorOut = nullptr);
OpenGaussOsSummary fetchOpenGaussOsSummary(const ConnectionProfile &profile,
                                           const Cancellation &cancel = cancellation(),
                                           QString *errorOut = nullptr);
QVector<OpenGaussFileIoStat> fetchOpenGaussFileIoStats(const ConnectionProfile &profile,
                                                       int limit = 100,
                                                       const Cancellation &cancel = cancellation(),
                                                       QString *errorOut = nullptr);
QVector<OpenGaussStorageEntry> fetchOpenGaussStorageUsage(const ConnectionProfile &profile,
                                                          const Cancellation &cancel = cancellation(),
                                                          QString *errorOut = nullptr);
QVector<OpenGaussPartitionTableSummary> fetchOpenGaussPartitionSummary(
    const ConnectionProfile &profile,
    int limit = 200,
    const Cancellation &cancel = cancellation(),
    QString *errorOut = nullptr);

// Broadcast helpers & executor.
QVector<ClusterSqlTarget> resolveClusterTargetsFromProfile(
    const ConnectionProfile &profile,
    const QVector<OpenGaussClusterMember> &discovered = {});

ClusterSqlBroadcastResult executeClusterSqlBroadcast(
    const QVector<ClusterSqlTarget> &targets,
    const QString &sql,
    const Cancellation &cancel = cancellation(),
    int maxConcurrency = 4,
    QueryLimits perNodeLimits = {200, 512 * 1024, 4096});

QString formatClusterBroadcastCsv(const ClusterSqlBroadcastResult &result);
QString formatClusterBroadcastJson(const ClusterSqlBroadcastResult &result);

} // namespace quesail
