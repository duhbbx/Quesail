// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/cancellation.hpp"
#include "quesail/types.hpp"

#include <QString>
#include <QVector>

namespace quesail {

// ---------------------------------------------------------------------------
// Engine Selection & Validation Helpers
// ---------------------------------------------------------------------------

enum class NewSqlEngine {
    CockroachDb,
    YugabyteDb
};

NewSqlEngine resolveNewSqlEngine(DatabaseKind kind);
bool isYugabyteEngine(DatabaseKind kind);
QString newSqlEngineLabel(NewSqlEngine engine);

QString quoteNewSqlIdentifier(const QString &identifier, const QString &label = {});
QString quoteNewSqlQualifiedTable(const QString &schema, const QString &table);
QString redactNewSqlSecrets(const QString &text);

// ---------------------------------------------------------------------------
// 1. Cluster Nodes & Leases
// ---------------------------------------------------------------------------

struct CrdbNodeStatus {
    qint64 nodeId = 0;
    QString address;
    QString locality;
    QString buildTag;
    bool isLive = false;
    qint64 ranges = 0;
    qint64 leases = 0;
    qint64 capacityBytes = 0;
    qint64 usedBytes = 0;
    qint64 availableBytes = 0;
    QString startedAt;
};

struct YbServerInfo {
    QString host;
    qint64 port = 0;
    qint64 numConnections = 0;
    QString nodeType;
    QString cloud;
    QString region;
    QString zone;
    QString publicIp;
    QString uuid;
};

struct YbNodeConnectionSummary {
    QString applicationName;
    QString databaseName;
    QString userName;
    QString state;
    qint64 connectionCount = 0;
};

QString buildCrdbNodeStatusSql(int limit = 200);
QVector<CrdbNodeStatus> parseCrdbNodeStatus(const QueryResult &result);

QString buildYbServersSql(int limit = 200);
QVector<YbServerInfo> parseYbServers(const QueryResult &result);

QString buildYbActiveNodeConnectionsSql(int limit = 200);
QVector<YbNodeConnectionSummary> parseYbActiveNodeConnections(const QueryResult &result);

// ---------------------------------------------------------------------------
// 2. Range / Tablet & Hotspots
// ---------------------------------------------------------------------------

struct CrdbRangeInfo {
    qint64 rangeId = 0;
    QString databaseName;
    QString schemaName;
    QString tableName;
    QString startKey;
    QString endKey;
    qint64 leaseHolder = 0;
    QString replicas;
    qint64 rangeSizeBytes = 0;
};

struct CrdbHotRangeInfo {
    qint64 nodeId = 0;
    qint64 storeId = 0;
    qint64 rangeId = 0;
    QString databaseName;
    QString tableName;
    QString indexName;
    double qps = 0.0;
    double writtenBytesPerSec = 0.0;
    double readBytesPerSec = 0.0;
};

struct YbTableTabletInfo {
    QString schemaName;
    QString tableName;
    qint64 seqScan = 0;
    qint64 idxScan = 0;
    qint64 nTupIns = 0;
    qint64 nTupUpd = 0;
    qint64 nTupDel = 0;
    qint64 nLiveTup = 0;
    qint64 numTablets = 0;
    QString colocationInfo;
};

QString buildCrdbShowRangesSql(const QString &schema, const QString &table);
QString buildCrdbRangesNoLeasesSql(const QString &dbName = {},
                                   const QString &tableName = {},
                                   int limit = 100);
QVector<CrdbRangeInfo> parseCrdbRanges(const QueryResult &result);

QString buildCrdbHotRangesSql(int limit = 100);
QVector<CrdbHotRangeInfo> parseCrdbHotRanges(const QueryResult &result);

QString buildYbTableStatsAndPropertiesSql(const QString &schemaFilter = {},
                                          int limit = 100);
QVector<YbTableTabletInfo> parseYbTableTabletStats(const QueryResult &result);

QString buildYbSplitTabletsSql(const QString &schema,
                               const QString &table,
                               int tabletCount,
                               const QString &primaryKeyDef = {});

// ---------------------------------------------------------------------------
// 3. Slow SQL & Transaction Contention
// ---------------------------------------------------------------------------

struct CrdbStatementStat {
    QString key;
    QString query;
    QString appName;
    qint64 execCount = 0;
    double avgLatencyMs = 0.0;
    double maxLatencyMs = 0.0;
    qint64 rowsCount = 0;
    double contentionMs = 0.0;
    qint64 maxMemBytes = 0;
};

struct CrdbClusterQuery {
    QString queryId;
    qint64 nodeId = 0;
    QString userName;
    QString applicationName;
    QString startTime;
    QString query;
    QString phase;
};

struct YbStatementStat {
    QString queryId;
    QString query;
    qint64 calls = 0;
    double totalExecTimeMs = 0.0;
    double meanExecTimeMs = 0.0;
    double maxExecTimeMs = 0.0;
    qint64 rows = 0;
};

struct YbLockWaitInfo {
    qint64 blockedPid = 0;
    QString blockedUser;
    QString blockedQuery;
    qint64 blockingPid = 0;
    QString blockingUser;
    QString blockingQuery;
    QString lockType;
    QString mode;
};

QString buildCrdbNodeStatementStatsSql(const QString &appFilter = {}, int limit = 50);
QVector<CrdbStatementStat> parseCrdbStatementStats(const QueryResult &result);

QString buildCrdbShowClusterQueriesSql();
QVector<CrdbClusterQuery> parseCrdbClusterQueries(const QueryResult &result);

QString buildCrdbCancelQuerySql(const QString &queryId);

QString buildYbStatStatementsSql(int limit = 50);
QVector<YbStatementStat> parseYbStatStatements(const QueryResult &result);

QString buildYbLockWaitChainSql(int limit = 100);
QVector<YbLockWaitInfo> parseYbLockWaitChain(const QueryResult &result);

QString buildYbTerminateBackendSql(qint64 pid);

// ---------------------------------------------------------------------------
// 4. Cluster Settings & Backup Wizard
// ---------------------------------------------------------------------------

struct NewSqlSettingItem {
    QString variable;
    QString value;
    QString settingType;
    QString description;
};

QString buildCrdbClusterSettingsSql(const QString &filter = {});
QString buildYbKeySettingsSql(const QString &filter = {}, int limit = 200);
QVector<NewSqlSettingItem> parseNewSqlSettings(const QueryResult &result);

QString buildCrdbBackupSql(const QString &database,
                           const QString &destinationUri,
                           bool withRevisionHistory = false);
QString buildCrdbRestoreSql(const QString &database,
                            const QString &sourceUri);

QString buildYbDumpCommand(const ConnectionProfile &profile,
                           const QString &database,
                           const QString &outputFile);
QString buildYbAdminBackupCommand(const QString &masterAddresses,
                                  const QString &ybNamespace,
                                  const QString &backupDir);

// ---------------------------------------------------------------------------
// 5. Bounded Live Query Helpers
// ---------------------------------------------------------------------------

QueryResult executeNewSqlDbaSql(
    const ConnectionProfile &profile,
    const QString &sql,
    const Cancellation &cancel = {},
    QueryLimits limits = QueryLimits{200, 4 * 1024 * 1024, 32768});

QVector<CrdbNodeStatus> fetchCrdbNodeStatus(
    const ConnectionProfile &profile,
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

QVector<YbServerInfo> fetchYbServers(
    const ConnectionProfile &profile,
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

QVector<YbNodeConnectionSummary> fetchYbActiveNodeConnections(
    const ConnectionProfile &profile,
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

QVector<CrdbRangeInfo> fetchCrdbRangesNoLeases(
    const ConnectionProfile &profile,
    const QString &dbName = {},
    const QString &tableName = {},
    int limit = 100,
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

QVector<CrdbHotRangeInfo> fetchCrdbHotRanges(
    const ConnectionProfile &profile,
    int limit = 100,
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

QVector<YbTableTabletInfo> fetchYbTableTabletStats(
    const ConnectionProfile &profile,
    const QString &schemaFilter = {},
    int limit = 100,
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

QVector<CrdbStatementStat> fetchCrdbStatementStats(
    const ConnectionProfile &profile,
    const QString &appFilter = {},
    int limit = 50,
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

QVector<CrdbClusterQuery> fetchCrdbClusterQueries(
    const ConnectionProfile &profile,
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

QVector<YbStatementStat> fetchYbStatStatements(
    const ConnectionProfile &profile,
    int limit = 50,
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

QVector<YbLockWaitInfo> fetchYbLockWaitChain(
    const ConnectionProfile &profile,
    int limit = 100,
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

QVector<NewSqlSettingItem> fetchNewSqlSettings(
    const ConnectionProfile &profile,
    const QString &filter = {},
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

} // namespace quesail
