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
// Identifier, Literal & CLI Validation Helpers
// ---------------------------------------------------------------------------

QString quoteTdengineDbaIdentifier(const QString &identifier, const QString &label = {});
QString quoteTdengineDbaLiteral(const QString &value, const QString &label = {}, bool allowNewlines = false);
bool validateTdengineDbaDurationSpec(const QString &spec, bool allowTiers, QString *normalizedOut = nullptr);
QString redactTdengineDbaCliSecrets(const QString &command);

// ---------------------------------------------------------------------------
// 1. Cluster Nodes & Vnodes (SHOW DNODES / MNODES / VGROUPS / QNODES)
// ---------------------------------------------------------------------------

struct TdengineDbaDnodeInfo {
    qint64 id = 0;
    QString endpoint;
    qint64 vnodes = 0;
    qint64 supportVnodes = 0;
    QString status;
    QString createTime;
    QString rebootTime;
    QString note;
};

struct TdengineDbaMnodeInfo {
    qint64 id = 0;
    QString endpoint;
    QString role;
    QString status;
    QString createTime;
    QString roleTime;
    QString note;
};

struct TdengineDbaVgroupInfo {
    qint64 vgroupId = 0;
    QString dbName;
    qint64 tables = 0;
    qint64 v1Dnode = 0;
    QString v1Status;
    qint64 v2Dnode = 0;
    QString v2Status;
    qint64 v3Dnode = 0;
    QString v3Status;
    qint64 cacheSize = 0;
    QString vgroupNote;
};

struct TdengineDbaQnodeInfo {
    qint64 id = 0;
    QString endpoint;
    QString status;
    QString createTime;
    QString note;
};

QString buildTdengineDbaShowDnodesSql();
QVector<TdengineDbaDnodeInfo> parseTdengineDbaDnodes(const QueryResult &result);

QString buildTdengineDbaShowMnodesSql();
QVector<TdengineDbaMnodeInfo> parseTdengineDbaMnodes(const QueryResult &result);

QString buildTdengineDbaShowVgroupsSql(const QString &database = {});
QVector<TdengineDbaVgroupInfo> parseTdengineDbaVgroups(const QueryResult &result);

QString buildTdengineDbaShowQnodesSql();
QVector<TdengineDbaQnodeInfo> parseTdengineDbaQnodes(const QueryResult &result);

// ---------------------------------------------------------------------------
// 2. Supertables, Subtables & Database Statistics
// ---------------------------------------------------------------------------

struct TdengineDbaStableInfo {
    QString dbName;
    QString stableName;
    QString createTime;
    qint64 columns = 0;
    qint64 tags = 0;
    qint64 tables = 0;
    QString comment;
};

struct TdengineDbaSubtableInfo {
    QString dbName;
    QString tableName;
    QString stableName;
    QString type;
    qint64 vgroupId = 0;
    qint64 ttl = 0;
    QString createTime;
    QString comment;
};

struct TdengineDbaDatabaseInfo {
    QString name;
    QString createTime;
    qint64 ntables = 0;
    qint64 vgroups = 0;
    qint64 replica = 0;
    QString strict;
    QString duration;
    QString keep;
    qint64 buffer = 0;
    qint64 pagesize = 0;
    qint64 pages = 0;
    qint64 comp = 0;
    QString precision;
    QString status;
    QString cachemodel;
    qint64 cachesize = 0;
    QString walLevel;
    QString singleStable;
};

QString buildTdengineDbaShowStablesSql(const QString &database = {});
QString buildTdengineDbaInsStablesSql(const QString &dbFilter = {},
                                      const QString &nameFilter = {},
                                      int limit = 200);
QVector<TdengineDbaStableInfo> parseTdengineDbaStables(const QueryResult &result);

QString buildTdengineDbaInsTablesSql(const QString &dbFilter = {},
                                     const QString &stableFilter = {},
                                     const QString &nameFilter = {},
                                     int limit = 200);
QVector<TdengineDbaSubtableInfo> parseTdengineDbaTables(const QueryResult &result);

QString buildTdengineDbaInsDatabasesSql(const QString &nameFilter = {},
                                        int limit = 200);
QVector<TdengineDbaDatabaseInfo> parseTdengineDbaDatabases(const QueryResult &result);

// ---------------------------------------------------------------------------
// 3. TTL, Retention Policy & Compression
// ---------------------------------------------------------------------------

struct TdengineDbaAlterDatabaseOptions {
    QString database;
    QString keep;       // e.g. "365", "365d", "30d,90d,365d"
    QString duration;   // e.g. "10d", "12h", "30m"
    int comp = -1;      // -1 = omit; valid values: 0, 1, 2
    int buffer = -1;    // -1 = omit; positive MB when set
    int replica = -1;   // -1 = omit; valid values: 1 or 3
    QString cacheModel; // optional: "", "none", "last_row", "last_value", "both"
};

QString buildTdengineDbaShowDatabasesSql();
QString buildTdengineDbaAlterDatabaseSql(const TdengineDbaAlterDatabaseOptions &options);
QString buildTdengineDbaFlushDatabaseSql(const QString &database);

// ---------------------------------------------------------------------------
// 4. Live Queries, Subscriptions, Streams & taosdump CLI
// ---------------------------------------------------------------------------

struct TdengineDbaQueryInfo {
    QString queryId;
    QString client;
    QString user;
    QString sql;
    QString startTime;
    QString timeCost;
    QString status;
    qint64 nodeId = 0;
};

struct TdengineDbaTopicInfo {
    QString topicName;
    QString dbName;
    QString sql;
    QString createTime;
    qint64 vgroups = 0;
};

struct TdengineDbaStreamInfo {
    QString streamName;
    QString dbName;
    QString targetDb;
    QString targetTable;
    QString sql;
    QString status;
    QString createTime;
};

struct TdengineDbaDumpCliOptions {
    QString host;
    int port = 6030;
    QString user;
    bool includePasswordPlaceholder = true;
    QString configDir;
    QString targetDir; // output dir (export) or input dir (import)
    QString database;
    QStringList tables;
    bool allDatabases = false;
    bool schemaOnly = false;
    bool importMode = false;
    bool useRest = false;
    int restPort = 6041;
    QString startTime;
    QString endTime;
    int threads = 4;
    int batchRows = 0;
};

QString buildTdengineDbaShowQueriesSql();
QVector<TdengineDbaQueryInfo> parseTdengineDbaQueries(const QueryResult &result);
QString buildTdengineDbaKillQuerySql(const QString &queryId);

QString buildTdengineDbaShowTopicsSql();
QVector<TdengineDbaTopicInfo> parseTdengineDbaTopics(const QueryResult &result);

QString buildTdengineDbaShowStreamsSql();
QVector<TdengineDbaStreamInfo> parseTdengineDbaStreams(const QueryResult &result);

QString buildTdengineDbaTaosdumpCli(const TdengineDbaDumpCliOptions &options);

// ---------------------------------------------------------------------------
// 5. Bounded Live Query Execution
// ---------------------------------------------------------------------------

QueryResult executeTdengineDbaSql(
    const ConnectionProfile &profile,
    const QString &sql,
    const Cancellation &cancel = {},
    QueryLimits limits = QueryLimits{200, 4 * 1024 * 1024, 32768});

} // namespace quesail
