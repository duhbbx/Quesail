// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/cancellation.hpp"
#include "quesail/types.hpp"

#include <QJsonValue>
#include <QString>
#include <QVector>

namespace quesail {

// ---------------------------------------------------------------------------
// Validation & Encoding Helpers
// ---------------------------------------------------------------------------

QString MongoDbaValidateDatabaseName(const QString &dbName);
QString MongoDbaValidateCollectionName(const QString &collectionName);
QString MongoDbaValidateHost(const QString &host);
QString MongoDbaEscapeJsonString(const QString &value);
QString MongoDbaShellQuoteArg(const QString &value);

// ---------------------------------------------------------------------------
// 1. Slow Log Profiler & Operations
// ---------------------------------------------------------------------------

struct MongoDbaProfilerStatus {
    int level = 0;       // 0 = off, 1 = slow ops, 2 = all ops
    int slowMs = 100;
    double sampleRate = 1.0;
    bool ok = false;
};

struct MongoDbaSlowOpEntry {
    QString timestamp;
    QString op;
    QString ns;
    QString commandSummary;
    QString planSummary;
    qint64 millis = 0;
    qint64 docsExamined = 0;
    qint64 keysExamined = 0;
    qint64 nReturned = 0;
    QString user;
};

struct MongoDbaCurrentOpEntry {
    qint64 opId = 0;
    bool active = false;
    qint64 secsRunning = 0;
    qint64 microsecsRunning = 0;
    QString op;
    QString ns;
    QString client;
    QString desc;
    bool waitingForLock = false;
    QString commandSummary;
};

QString MongoDbaBuildProfilerStatusCommand();
MongoDbaProfilerStatus MongoDbaParseProfilerStatus(const QueryResult &result);
QString MongoDbaBuildSetProfilerCommand(int level, int slowMs = 100, double sampleRate = 1.0);

QString MongoDbaBuildSlowOpsCommand(int limit = 50, qint64 minMillis = 0);
QVector<MongoDbaSlowOpEntry> MongoDbaParseSlowOps(const QueryResult &result);

QString MongoDbaBuildCurrentOpCommand(bool activeOnly = true, int minSecsRunning = 0);
QVector<MongoDbaCurrentOpEntry> MongoDbaParseCurrentOps(const QueryResult &result);

QString MongoDbaBuildKillOpCommand(qint64 opId);

// ---------------------------------------------------------------------------
// 2. Replica Set & Oplog Lag
// ---------------------------------------------------------------------------

struct MongoDbaReplicaMemberStatus {
    int id = 0;
    QString name;
    int health = 0;
    int state = 0;
    QString stateStr;
    qint64 uptimeSec = 0;
    QString optimeDate;
    qint64 optimeEpochSec = 0;
    double lagSeconds = 0.0;
    double pingMs = 0.0;
    bool self = false;
    QString syncSourceHost;
};

struct MongoDbaReplicaSetStatus {
    QString setName;
    QString date;
    bool ok = false;
    QString primaryName;
    double maxLagSeconds = 0.0;
    QVector<MongoDbaReplicaMemberStatus> members;
};

struct MongoDbaOplogWindowInfo {
    qint64 firstEpochSec = 0;
    qint64 lastEpochSec = 0;
    qint64 windowSeconds = 0;
    double windowHours = 0.0;
    qint64 oplogSizeBytes = 0;
    qint64 oplogMaxSizeBytes = 0;
    qint64 usedBytes = 0;
    double usedPercent = 0.0;
    QString formattedWindow;
    bool valid = false;
};

QString MongoDbaBuildReplSetGetStatusCommand();
MongoDbaReplicaSetStatus MongoDbaParseReplSetStatus(const QueryResult &result);

QString MongoDbaBuildOplogBoundsCommand(bool oldest);
qint64 MongoDbaParseOplogTimestampEpoch(const QJsonValue &tsOrWall);
MongoDbaOplogWindowInfo MongoDbaCalculateOplogWindow(qint64 firstEpochSec,
                                                    qint64 lastEpochSec,
                                                    qint64 oplogSizeBytes = 0,
                                                    qint64 oplogMaxSizeBytes = 0,
                                                    qint64 usedBytes = 0);
MongoDbaOplogWindowInfo MongoDbaParseOplogWindowFromResults(const QueryResult &oldestResult,
                                                            const QueryResult &newestResult,
                                                            const QueryResult &statsResult = {});

// ---------------------------------------------------------------------------
// 3. Sharding & Chunk Balancing
// ---------------------------------------------------------------------------

struct MongoDbaShardInfo {
    QString id;
    QString host;
    int state = 0;
    bool draining = false;
    QString tags;
};

struct MongoDbaBalancerStatus {
    QString mode;
    bool inBalancerRound = false;
    qint64 numBalancerRounds = 0;
    bool ok = false;
};

struct MongoDbaChunkDistribution {
    QString ns;
    QString shard;
    qint64 chunkCount = 0;
    double sharePercent = 0.0;
};

QString MongoDbaBuildListShardsCommand();
QVector<MongoDbaShardInfo> MongoDbaParseShards(const QueryResult &result);

QString MongoDbaBuildBalancerStatusCommand();
MongoDbaBalancerStatus MongoDbaParseBalancerStatus(const QueryResult &result);

QString MongoDbaBuildBalancerStartCommand(int maxTimeMs = 60000);
QString MongoDbaBuildBalancerStopCommand(int maxTimeMs = 60000);

QString MongoDbaBuildChunkDistributionCommand(const QString &nsFilter = {}, int limit = 200);
QVector<MongoDbaChunkDistribution> MongoDbaParseChunkDistribution(const QueryResult &result);

// ---------------------------------------------------------------------------
// 4. Index Hit Stats, Collection Stats & Redacted Backup CLI Wizard
// ---------------------------------------------------------------------------

struct MongoDbaIndexStatEntry {
    QString name;
    QString keyJson;
    QString host;
    qint64 accessesOps = 0;
    QString since;
    bool isUnused = false;
};

struct MongoDbaCollStatsInfo {
    QString ns;
    qint64 count = 0;
    qint64 sizeBytes = 0;
    qint64 storageSizeBytes = 0;
    qint64 totalIndexSizeBytes = 0;
    int nIndexes = 0;
    qint64 avgObjSizeBytes = 0;
    bool capped = false;
    bool ok = false;
};

struct MongoDbaBackupCliOptions {
    QString host;
    int port = 27017;
    QString username;
    QString authDatabase;
    QString database;
    QString collection;
    QString targetPath;          // --out / --dir / --archive path
    bool useArchive = false;
    bool gzip = true;
    bool oplog = false;          // --oplog (dump) / --oplogReplay (restore)
    bool dropBeforeRestore = false;
    bool tls = false;
    int numParallelCollections = 4;
    QString nsInclude;           // restore only
};

QString MongoDbaBuildIndexStatsCommand(const QString &collectionName);
QVector<MongoDbaIndexStatEntry> MongoDbaParseIndexStats(const QueryResult &result);

QString MongoDbaBuildCollStatsCommand(const QString &collectionName, int scale = 1);
MongoDbaCollStatsInfo MongoDbaParseCollStats(const QueryResult &result);

QString MongoDbaBuildDumpCliCommand(const MongoDbaBackupCliOptions &options);
QString MongoDbaBuildRestoreCliCommand(const MongoDbaBackupCliOptions &options);

// ---------------------------------------------------------------------------
// 5. Bounded Live Command Execution
// ---------------------------------------------------------------------------

QueryResult MongoDbaExecuteCommand(
    const ConnectionProfile &profile,
    const QString &database,
    const QString &commandJson,
    const Cancellation &cancel = {},
    QueryLimits limits = QueryLimits{200, 4 * 1024 * 1024, 32768});

} // namespace quesail
