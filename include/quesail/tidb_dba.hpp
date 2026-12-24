// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/cancellation.hpp"
#include "quesail/types.hpp"

#include <QString>
#include <QVector>

namespace quesail {

// ---------------------------------------------------------------------------
// Identifier Validation & Quoting
// ---------------------------------------------------------------------------

QString quoteTidbIdentifier(const QString &identifier, const QString &label = {});

// ---------------------------------------------------------------------------
// 1. Cluster Topology & Nodes
// ---------------------------------------------------------------------------

struct TidbClusterNodeInfo {
    QString type;
    QString instance;
    QString statusAddress;
    QString version;
    QString gitHash;
    QString startTime;
    QString uptime;
};

struct TidbStoreStatus {
    qint64 storeId = 0;
    QString address;
    QString storeStateName;
    QString capacity;
    QString available;
    qint64 leaderCount = 0;
    qint64 leaderSize = 0;
    qint64 regionCount = 0;
    qint64 regionSize = 0;
    QString label;
};

QString buildTidbClusterInfoSql();
QVector<TidbClusterNodeInfo> parseTidbClusterInfo(const QueryResult &result);

QString buildTidbStoreStatusSql();
QVector<TidbStoreStatus> parseTidbStoreStatus(const QueryResult &result);

// ---------------------------------------------------------------------------
// 2. Region & Hotspot Analysis
// ---------------------------------------------------------------------------

struct TidbRegionStatus {
    qint64 regionId = 0;
    QString dbName;
    QString tableName;
    QString indexName;
    qint64 approximateSize = 0;
    qint64 approximateKeys = 0;
    qint64 writtenBytes = 0;
    qint64 readBytes = 0;
};

struct TidbHotRegionInfo {
    QString type;
    QString tableName;
    QString indexName;
    qint64 regionId = 0;
    qint64 storeId = 0;
    bool isLeader = false;
    qint64 flowBytes = 0;
    qint64 flowKeys = 0;
    qint64 hotDegree = 0;
};

QString buildTidbRegionStatusSql(const QString &dbName = {},
                                 const QString &tableName = {},
                                 int limit = 100);
QVector<TidbRegionStatus> parseTidbRegionStatus(const QueryResult &result);

QString buildTidbHotRegionsSql(const QString &typeFilter = {}, int limit = 100);
QVector<TidbHotRegionInfo> parseTidbHotRegions(const QueryResult &result);

// ---------------------------------------------------------------------------
// 3. Slow SQL & Execution Analysis
// ---------------------------------------------------------------------------

struct TidbStatementSummary {
    QString digest;
    QString digestText;
    qint64 execCount = 0;
    double avgLatencyMs = 0.0;
    double maxLatencyMs = 0.0;
    qint64 avgMem = 0;
    double avgCopTasks = 0.0;
    double avgTotalKeys = 0.0;
    double avgProcessedKeys = 0.0;
    QString schemaName;
};

struct TidbSlowQueryInfo {
    double queryTime = 0.0;
    double processTime = 0.0;
    double waitTime = 0.0;
    qint64 memMax = 0;
    QString query;
};

QString buildTidbStatementsSummarySql(const QString &schemaFilter = {},
                                      const QString &sortBy = QStringLiteral("avg_latency"),
                                      int limit = 50);
QVector<TidbStatementSummary> parseTidbStatementsSummary(const QueryResult &result);

QString buildTidbSlowQuerySql(double minQueryTimeSec = 0.0, int limit = 50);
QVector<TidbSlowQueryInfo> parseTidbSlowQuery(const QueryResult &result);

QString buildTidbExplainAnalyzeSql(const QString &sql);

// ---------------------------------------------------------------------------
// 4. TiFlash Replicas & DDL Jobs
// ---------------------------------------------------------------------------

struct TidbTiFlashReplicaInfo {
    QString tableSchema;
    QString tableName;
    int replicaCount = 0;
    QString locationLabels;
    bool available = false;
    double progress = 0.0;
};

struct TidbDdlJobInfo {
    qint64 jobId = 0;
    QString dbName;
    QString tableName;
    QString jobType;
    QString schemaState;
    qint64 schemaId = 0;
    qint64 tableId = 0;
    qint64 rowCount = 0;
    QString startTime;
    QString endTime;
    QString state;
};

QString buildTidbTiFlashReplicaSql(const QString &schemaFilter = {});
QVector<TidbTiFlashReplicaInfo> parseTidbTiFlashReplicas(const QueryResult &result);

QString buildTidbSetTiFlashReplicaSql(const QString &schemaName,
                                      const QString &tableName,
                                      int replicaCount,
                                      const QString &locationLabels = {});

QString buildTidbShowDdlJobsSql(int limit = 20);
QVector<TidbDdlJobInfo> parseTidbDdlJobs(const QueryResult &result);

QString buildTidbCancelDdlJobSql(qint64 jobId);

// ---------------------------------------------------------------------------
// 5. Bounded Live Query Helpers
// ---------------------------------------------------------------------------

QueryResult executeTidbDbaSql(
    const ConnectionProfile &profile,
    const QString &sql,
    const Cancellation &cancel = {},
    QueryLimits limits = QueryLimits{200, 4 * 1024 * 1024, 32768});

QVector<TidbClusterNodeInfo> fetchTidbClusterInfo(
    const ConnectionProfile &profile,
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

QVector<TidbStoreStatus> fetchTidbStoreStatus(
    const ConnectionProfile &profile,
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

QVector<TidbRegionStatus> fetchTidbRegionStatus(
    const ConnectionProfile &profile,
    const QString &dbName = {},
    const QString &tableName = {},
    int limit = 100,
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

QVector<TidbHotRegionInfo> fetchTidbHotRegions(
    const ConnectionProfile &profile,
    const QString &typeFilter = {},
    int limit = 100,
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

QVector<TidbStatementSummary> fetchTidbStatementsSummary(
    const ConnectionProfile &profile,
    const QString &schemaFilter = {},
    const QString &sortBy = QStringLiteral("avg_latency"),
    int limit = 50,
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

QVector<TidbSlowQueryInfo> fetchTidbSlowQuery(
    const ConnectionProfile &profile,
    double minQueryTimeSec = 0.0,
    int limit = 50,
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

QVector<TidbTiFlashReplicaInfo> fetchTidbTiFlashReplicas(
    const ConnectionProfile &profile,
    const QString &schemaFilter = {},
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

QVector<TidbDdlJobInfo> fetchTidbDdlJobs(
    const ConnectionProfile &profile,
    int limit = 20,
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

} // namespace quesail
