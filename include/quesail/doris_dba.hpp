// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/cancellation.hpp"
#include "quesail/types.hpp"

#include <QString>
#include <QStringList>
#include <QVector>

namespace quesail {

// ---------------------------------------------------------------------------
// Engine Helpers & Identifier Validation / Quoting
// ---------------------------------------------------------------------------

bool isStarRocksDatabase(DatabaseKind kind);
QString dorisEngineDisplayName(DatabaseKind kind);
QString quoteDorisIdentifier(const QString &identifier, const QString &label = {});
QString formatDorisQualifiedName(const QString &dbName,
                                 const QString &objectName,
                                 const QString &objectLabel = {});

// ---------------------------------------------------------------------------
// 1. Cluster Nodes & Disks (FE / BE / Compute Nodes / Broker)
// ---------------------------------------------------------------------------

struct DorisFrontendInfo {
    QString name;
    QString host;
    int editLogPort = 0;
    int httpPort = 0;
    int queryPort = 0;
    int rpcPort = 0;
    QString role;
    bool isMaster = false;
    bool alive = false;
    QString lastStartTime;
    QString lastHeartbeat;
    QString version;
    QString errMsg;
};

struct DorisBackendInfo {
    qint64 backendId = 0;
    QString host;
    int heartbeatPort = 0;
    int bePort = 0;
    int httpPort = 0;
    int brpcPort = 0;
    bool alive = false;
    bool systemDecommissioned = false;
    qint64 tabletNum = 0;
    QString dataUsedCapacity;
    QString availCapacity;
    QString totalCapacity;
    double usedPct = 0.0;
    double maxDiskUsedPct = 0.0;
    QString tag;
    QString version;
    QString lastHeartbeat;
    QString errMsg;
};

struct DorisComputeNodeInfo {
    qint64 computeNodeId = 0;
    QString host;
    int heartbeatPort = 0;
    int bePort = 0;
    int httpPort = 0;
    int brpcPort = 0;
    bool alive = false;
    QString lastStartTime;
    QString lastHeartbeat;
    QString version;
    QString tag;
    QString errMsg;
};

struct DorisBrokerInfo {
    QString name;
    QString host;
    int port = 0;
    bool alive = false;
    QString lastStartTime;
    QString lastHeartbeat;
    QString errMsg;
};

QString buildDorisShowFrontendsSql();
QVector<DorisFrontendInfo> parseDorisFrontends(const QueryResult &result);

QString buildDorisDbaShowBackendsSql();
QVector<DorisBackendInfo> parseDorisDbaBackends(const QueryResult &result);

QString buildDorisShowComputeNodesSql();
QVector<DorisComputeNodeInfo> parseDorisComputeNodes(const QueryResult &result);

QString buildDorisShowBrokerSql();
QVector<DorisBrokerInfo> parseDorisBrokers(const QueryResult &result);

// ---------------------------------------------------------------------------
// 2. Load Job Monitoring (SHOW LOAD / SHOW ROUTINE LOAD / Actions)
// ---------------------------------------------------------------------------

enum class DorisRoutineLoadAction { Pause, Resume, Stop };

struct DorisLoadJobInfo {
    QString jobId;
    QString label;
    QString state;
    QString progress;
    QString type;
    QString etlInfo;
    QString taskInfo;
    QString errorMsg;
    QString createTime;
    QString loadFinishTime;
};

struct DorisRoutineLoadInfo {
    QString id;
    QString name;
    QString dbName;
    QString tableName;
    QString state;
    QString dataSourceType;
    int currentTaskNum = 0;
    QString progress;
    QString reasonOfStateChanged;
    QString createTime;
    QString pauseTime;
};

QString buildDorisShowLoadSql(const QString &dbName = {},
                              const QString &stateFilter = {},
                              const QString &labelContains = {},
                              int limit = 100);
QVector<DorisLoadJobInfo> parseDorisLoadJobs(const QueryResult &result);

QString buildDorisCancelLoadSql(const QString &dbName, const QString &label);

QString buildDorisShowRoutineLoadSql(const QString &dbName = {},
                                     const QString &jobName = {},
                                     bool includeAll = false);
QVector<DorisRoutineLoadInfo> parseDorisRoutineLoads(const QueryResult &result);

QString buildDorisPauseRoutineLoadSql(const QString &dbName, const QString &jobName);
QString buildDorisResumeRoutineLoadSql(const QString &dbName, const QString &jobName);
QString buildDorisStopRoutineLoadSql(const QString &dbName, const QString &jobName);
QString buildDorisRoutineLoadActionSql(DorisRoutineLoadAction action,
                                       const QString &dbName,
                                       const QString &jobName);

// ---------------------------------------------------------------------------
// 3. Replica & Bucket Health (ADMIN SHOW REPLICA STATUS / SHOW DATA / Repair)
// ---------------------------------------------------------------------------

struct DorisReplicaStatusInfo {
    qint64 tabletId = 0;
    qint64 replicaId = 0;
    qint64 backendId = 0;
    qint64 version = 0;
    qint64 lastFailedVersion = -1;
    qint64 lastSuccessVersion = -1;
    qint64 versionCount = 0;
    qint64 dataSize = 0;
    qint64 rowCount = 0;
    QString state;
    bool isBad = false;
    bool isSetBadForce = false;
    QString status;
};

struct DorisDataSizeInfo {
    QString tableName;
    QString indexName;
    QString size;
    QString replicaCount;
    QString remoteSize;
    qint64 rowCount = 0;
};

QString buildDorisShowReplicaStatusSql(const QString &dbName,
                                       const QString &tableName,
                                       const QString &partitionName = {},
                                       bool unhealthyOnly = false);
QVector<DorisReplicaStatusInfo> parseDorisReplicaStatus(const QueryResult &result);

QString buildDorisShowDataSql(const QString &dbName = {}, const QString &tableName = {});
QVector<DorisDataSizeInfo> parseDorisDataSizes(const QueryResult &result);

QString buildDorisAdminRepairTableSql(const QString &dbName,
                                      const QString &tableName,
                                      const QStringList &partitions = {});
QString buildDorisAdminSetReplicaStatusSql(qint64 tabletId,
                                           qint64 backendId,
                                           const QString &status);

// ---------------------------------------------------------------------------
// 4. Compaction, Processlist, Kill & Resource Groups
// ---------------------------------------------------------------------------

struct DorisCompactionInfo {
    qint64 tabletId = 0;
    qint64 backendId = 0;
    qint64 versionCount = 0;
    QString compactionStatus;
    QString dataSize;
    qint64 rowCount = 0;
    QString state;
    QString detailUrl;
};

struct DorisProcessInfo {
    qint64 id = 0;
    QString user;
    QString host;
    QString db;
    QString command;
    qint64 timeSec = 0;
    QString state;
    QString info;
    bool isPending = false;
};

struct DorisResourceGroupInfo {
    QString name;
    QString id;
    QString cpuWeight;
    QString memLimit;
    QString concurrencyLimit;
    QString bigQueryLimit;
    QString classifiers;
    QString properties;
};

QString buildDorisCompactionsProcSql();
QString buildDorisShowTabletsSql(const QString &dbName,
                                 const QString &tableName,
                                 int limit = 100);
QVector<DorisCompactionInfo> parseDorisCompactions(const QueryResult &result);

QString buildDorisShowProcesslistSql();
QVector<DorisProcessInfo> parseDorisProcesslist(const QueryResult &result);

QString buildDorisKillSql(qint64 connectionId, bool queryOnly = false);

QString buildDorisShowResourceGroupsSql(bool includeAll = false);
QVector<DorisResourceGroupInfo> parseDorisResourceGroups(const QueryResult &result);

// ---------------------------------------------------------------------------
// 5. Bounded Live Query Execution
// ---------------------------------------------------------------------------

QueryResult executeDorisDbaSql(
    const ConnectionProfile &profile,
    const QString &sql,
    const Cancellation &cancel = {},
    QueryLimits limits = QueryLimits{200, 4 * 1024 * 1024, 32768});

} // namespace quesail
