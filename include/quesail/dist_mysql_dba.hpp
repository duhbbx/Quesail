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
// Engine Selection & Dialect Helpers
// ---------------------------------------------------------------------------

enum class DistMysqlDbaEngine {
    PolarDbX,
    PolarDbXStandard,
    GoldenDb,
    TdSql
};

bool DistMysqlDbaIsSupported(DatabaseKind kind);
DistMysqlDbaEngine DistMysqlDbaEngineFor(DatabaseKind kind);
QString DistMysqlDbaEngineKey(DistMysqlDbaEngine engine);
QString DistMysqlDbaEngineDisplayName(DistMysqlDbaEngine engine);

// ---------------------------------------------------------------------------
// Identifier Validation, Escaping & CLI Redaction
// ---------------------------------------------------------------------------

QString DistMysqlDbaQuoteIdentifier(const QString &identifier, const QString &label = {});
QString DistMysqlDbaQuoteLiteral(const QString &value, const QString &label = {}, bool allowNewlines = false);
QString DistMysqlDbaRedactCli(const QString &command);

// ---------------------------------------------------------------------------
// 1. Cluster Nodes, Sharding & Replication Topology
// ---------------------------------------------------------------------------

struct DistMysqlDbaNodeEntry {
    QString id;
    QString role;
    QString host;
    int port = 0;
    QString status;
    QString health;
    QString detail;
};

struct DistMysqlDbaTopologyEntry {
    QString groupName;
    QString tableName;
    QString partitionName;
    QString subpartitionName;
    QString endpoint;
    QString role;
    QString status;
};

struct DistMysqlDbaReplStatusEntry {
    QString sourceHost;
    int sourcePort = 0;
    QString ioRunning;
    QString sqlRunning;
    qint64 secondsBehind = -1;
    QString executedGtidSet;
    QString lastError;
    QString extraName;
    QString extraValue;
};

QString DistMysqlDbaBuildClusterNodesSql(DistMysqlDbaEngine engine);
QString DistMysqlDbaBuildTopologySql(DistMysqlDbaEngine engine, const QString &tableName = {});
QString DistMysqlDbaBuildPolarDbXMppSql();
QString DistMysqlDbaBuildShowTopologySql(const QString &tableName);
QString DistMysqlDbaBuildReplicationStatusSql(DistMysqlDbaEngine engine);
QString DistMysqlDbaBuildTdSqlStrongSyncSql();

QVector<DistMysqlDbaNodeEntry> DistMysqlDbaParseClusterNodes(const QueryResult &result,
                                                             DistMysqlDbaEngine engine);
QVector<DistMysqlDbaTopologyEntry> DistMysqlDbaParseTopology(const QueryResult &result);
QVector<DistMysqlDbaReplStatusEntry> DistMysqlDbaParseReplicationStatus(const QueryResult &result);

// ---------------------------------------------------------------------------
// 2. Distributed Tables, Table Groups, Partitions & Skew Diagnosis
// ---------------------------------------------------------------------------

struct DistMysqlDbaShardEntry {
    QString tableName;
    QString groupOrPartition;
    QString shardKey;
    QString ruleOrMethod;
    qint64 rowCount = 0;
    qint64 dataBytes = 0;
    QString detail;
};

struct DistMysqlDbaTableStatusEntry {
    QString schemaName;
    QString tableName;
    QString engine;
    qint64 rowCount = 0;
    qint64 dataBytes = 0;
    qint64 indexBytes = 0;
    QString comment;
};

struct DistMysqlDbaSkewReport {
    int shardCount = 0;
    qint64 totalRows = 0;
    qint64 totalDataBytes = 0;
    qint64 minRows = 0;
    qint64 maxRows = 0;
    double avgRows = 0.0;
    double skewRatio = 0.0;
    QString hottestShard;
    QString severity; // "ok", "warning", "critical"
    QString summary;
};

QString DistMysqlDbaBuildTableRulesSql(DistMysqlDbaEngine engine, const QString &tableName = {});
QString DistMysqlDbaBuildTableGroupSql(DistMysqlDbaEngine engine);
QString DistMysqlDbaBuildPartitionsSql(DistMysqlDbaEngine engine,
                                       const QString &tableName,
                                       const QString &schemaName = {});
QString DistMysqlDbaBuildGlobalIndexSql(const QString &tableName);
QString DistMysqlDbaBuildCheckTableSql(const QString &tableName);
QString DistMysqlDbaBuildTableStatusSql(const QString &tablePattern = {}, int limit = 100);

QVector<DistMysqlDbaShardEntry> DistMysqlDbaParseShards(const QueryResult &result);
QVector<DistMysqlDbaTableStatusEntry> DistMysqlDbaParseTableStatus(const QueryResult &result);
DistMysqlDbaSkewReport DistMysqlDbaAnalyzeSkew(const QVector<DistMysqlDbaShardEntry> &shards,
                                               double warnRatioThreshold = 1.5,
                                               double criticalRatioThreshold = 3.0);

// ---------------------------------------------------------------------------
// 3. Distributed Transactions, Session Locks & Slow SQL
// ---------------------------------------------------------------------------

struct DistMysqlDbaSessionEntry {
    qint64 id = 0;
    QString user;
    QString host;
    QString db;
    QString command;
    qint64 timeSec = 0;
    QString state;
    QString info;
};

struct DistMysqlDbaTransEntry {
    QString trxId;
    QString state;
    QString started;
    QString waitingOn;
    qint64 threadId = 0;
    qint64 rowsLocked = 0;
    qint64 rowsModified = 0;
    QString query;
};

struct DistMysqlDbaSlowSqlEntry {
    QString id;
    QString user;
    QString db;
    double elapsedMs = 0.0;
    qint64 rowsOrAffected = 0;
    QString startTime;
    QString sqlText;
};

QString DistMysqlDbaBuildSessionsSql(DistMysqlDbaEngine engine, bool full = true);
QString DistMysqlDbaBuildTransactionsSql(DistMysqlDbaEngine engine, int limit = 100);
QString DistMysqlDbaBuildLockWaitsSql(DistMysqlDbaEngine engine, int limit = 100);
QString DistMysqlDbaBuildSlowSqlSql(DistMysqlDbaEngine engine, bool physical = false, int limit = 100);
QString DistMysqlDbaBuildDdlJobsSql(DistMysqlDbaEngine engine, int limit = 50);
QString DistMysqlDbaBuildKillSessionSql(qint64 sessionId, bool queryOnly = true);
QString DistMysqlDbaBuildCancelDdlSql(DistMysqlDbaEngine engine, qint64 jobId);

QVector<DistMysqlDbaSessionEntry> DistMysqlDbaParseSessions(const QueryResult &result);
QVector<DistMysqlDbaTransEntry> DistMysqlDbaParseTransactions(const QueryResult &result);
QVector<DistMysqlDbaSlowSqlEntry> DistMysqlDbaParseSlowSql(const QueryResult &result);

// ---------------------------------------------------------------------------
// 4. DDL Governance, Parameters & Redacted Backup Wizard
// ---------------------------------------------------------------------------

struct DistMysqlDbaParamEntry {
    QString name;
    QString value;
};

enum class DistMysqlDbaBackupTool {
    Mysqldump,
    Mydumper,
    Xtrabackup
};

struct DistMysqlDbaBackupOptions {
    DistMysqlDbaBackupTool tool = DistMysqlDbaBackupTool::Mysqldump;
    QString host;
    int port = 3306;
    QString user;
    QString database;
    QString outputPath;
    int threads = 4;
    bool singleTransaction = true;
    bool gtidPurgedOff = false;
    bool compress = false;
    bool passwordless = false;
};

QString DistMysqlDbaBuildRebalanceSql(DistMysqlDbaEngine engine,
                                      const QString &target,
                                      bool isTable = true);
QString DistMysqlDbaBuildMoveDatabaseSql(const QString &dbName,
                                         const QString &storageInstId);
QString DistMysqlDbaBuildSplitPartitionSql(const QString &tableName,
                                           const QString &partitionName,
                                           const QString &splitSpec);
QString DistMysqlDbaBuildGtidCheckSql(DistMysqlDbaEngine engine);
QString DistMysqlDbaBuildParametersSql(DistMysqlDbaEngine engine, const QString &pattern = {});
QString DistMysqlDbaBuildSetParameterSql(const QString &paramName,
                                         const QString &paramValue,
                                         bool isGlobal = true);
QString DistMysqlDbaBuildBackupCommand(const DistMysqlDbaBackupOptions &options);

QVector<DistMysqlDbaParamEntry> DistMysqlDbaParseParameters(const QueryResult &result);

// ---------------------------------------------------------------------------
// 5. Bounded Live Query Helpers
// ---------------------------------------------------------------------------

QueryResult DistMysqlDbaExecuteSql(
    const ConnectionProfile &profile,
    const QString &sql,
    const Cancellation &cancel = {},
    QueryLimits limits = QueryLimits{200, 4 * 1024 * 1024, 32768});

QVector<DistMysqlDbaNodeEntry> DistMysqlDbaFetchClusterNodes(
    const ConnectionProfile &profile,
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

QVector<DistMysqlDbaTopologyEntry> DistMysqlDbaFetchTopology(
    const ConnectionProfile &profile,
    const QString &tableName = {},
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

QVector<DistMysqlDbaReplStatusEntry> DistMysqlDbaFetchReplicationStatus(
    const ConnectionProfile &profile,
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

QVector<DistMysqlDbaShardEntry> DistMysqlDbaFetchShards(
    const ConnectionProfile &profile,
    const QString &tableName = {},
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

QVector<DistMysqlDbaTableStatusEntry> DistMysqlDbaFetchTableStatus(
    const ConnectionProfile &profile,
    const QString &pattern = {},
    int limit = 100,
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

QVector<DistMysqlDbaSessionEntry> DistMysqlDbaFetchSessions(
    const ConnectionProfile &profile,
    bool full = true,
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

QVector<DistMysqlDbaTransEntry> DistMysqlDbaFetchTransactions(
    const ConnectionProfile &profile,
    int limit = 100,
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

QVector<DistMysqlDbaSlowSqlEntry> DistMysqlDbaFetchSlowSql(
    const ConnectionProfile &profile,
    bool physical = false,
    int limit = 100,
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

QVector<DistMysqlDbaParamEntry> DistMysqlDbaFetchParameters(
    const ConnectionProfile &profile,
    const QString &pattern = {},
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

} // namespace quesail
