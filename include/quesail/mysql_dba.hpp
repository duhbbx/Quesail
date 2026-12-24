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
// Identifier & literal helpers
// ---------------------------------------------------------------------------

QString quoteMysqlIdentifier(const QString &name);
QString quoteMysqlQualifiedTable(const QString &schemaName, const QString &tableName);
QString quoteMysqlStringLiteral(const QString &value);

// ---------------------------------------------------------------------------
// 1. Slow SQL Digests & Processlist
// ---------------------------------------------------------------------------

struct MysqlDigestEntry {
    QString schemaName;
    QString digestText;
    qint64 countStar = 0;
    double avgTimerWaitMs = 0.0;
    double maxTimerWaitMs = 0.0;
    qint64 sumRowsExamined = 0;
    qint64 sumRowsSent = 0;
    qint64 sumNoIndexUsed = 0;
};

struct MysqlProcessEntry {
    qint64 id = 0;
    QString user;
    QString host;
    QString db;
    QString command;
    qint64 timeSec = 0;
    QString state;
    QString info;
};

QString buildMysqlTopDigestsSql(const QString &schemaFilter = {},
                                int limit = 50,
                                const QString &sortBy = QStringLiteral("avg_time"));
QVector<MysqlDigestEntry> parseMysqlTopDigests(const QueryResult &result);

QString buildMysqlProcesslistSql();
QVector<MysqlProcessEntry> parseMysqlProcesslist(const QueryResult &result);
QString buildMysqlKillSql(qint64 processId, bool killQueryOnly = true);

// ---------------------------------------------------------------------------
// 2. InnoDB Lock Waits & Engine Status
// ---------------------------------------------------------------------------

struct MysqlLockWaitEntry {
    QString waitingTrxId;
    QString waitingThreadId;
    QString waitingQuery;
    QString blockingTrxId;
    QString blockingThreadId;
    QString blockingQuery;
    QString objectSchema;
    QString objectName;
    QString lockType;
    QString lockMode;
    double waitSeconds = 0.0;
};

struct MysqlInnoDbStatusSummary {
    bool valid = false;
    QString error;
    double bufferPoolHitRatePct = -1.0;
    qint64 bufferPoolTotalPages = 0;
    qint64 bufferPoolFreePages = 0;
    qint64 historyListLength = 0;
    int activeTransactionCount = 0;
    int totalTransactionCount = 0;
    QString deadlockSnippet;
};

QString buildMysqlLockWaitsSql();
QVector<MysqlLockWaitEntry> parseMysqlLockWaits(const QueryResult &result);
QString buildMysqlInnoDbStatusSql();
MysqlInnoDbStatusSummary parseInnoDbStatus(const QString &rawStatus);

// ---------------------------------------------------------------------------
// 3. Replication, Group Replication, Galera & Binlog
// ---------------------------------------------------------------------------

struct MysqlReplicaStatusEntry {
    QString channelName;
    QString ioRunning;
    QString sqlRunning;
    QString sourceHost;
    QString sourceLogFile;
    QString readSourceLogPos;
    qint64 secondsBehind = -1;
    QString lastError;
};

struct MysqlGroupMemberEntry {
    QString channelName;
    QString memberId;
    QString memberHost;
    int memberPort = 0;
    QString memberState;
    QString memberRole;
    QString memberVersion;
};

struct MysqlWsrepStatusEntry {
    QString name;
    QString value;
};

struct MysqlBinlogEntry {
    QString logName;
    qint64 fileSize = 0;
    QString encrypted;
};

struct MysqlGtidInfo {
    QString gtidMode;
    QString gtidExecuted;
    QString gtidCurrentPos;
};

QString buildMysqlReplicaStatusSql(bool useReplicaSyntax = true,
                                   const QString &channelName = {});
QVector<MysqlReplicaStatusEntry> parseMysqlReplicaStatus(const QueryResult &result);

QString buildMysqlGroupMembersSql();
QVector<MysqlGroupMemberEntry> parseMysqlGroupMembers(const QueryResult &result);

QString buildMysqlWsrepStatusSql();
QVector<MysqlWsrepStatusEntry> parseMysqlWsrepStatus(const QueryResult &result);

QString buildMysqlBinaryLogsSql();
QVector<MysqlBinlogEntry> parseMysqlBinaryLogs(const QueryResult &result);

QString buildMysqlGtidStatusSql(bool isMariaDb = false);
MysqlGtidInfo parseMysqlGtidStatus(const QueryResult &result, bool isMariaDb = false);

// ---------------------------------------------------------------------------
// 4. Table Fragmentation & Redacted Backup CLI Wizard
// ---------------------------------------------------------------------------

struct MysqlTableFragEntry {
    QString tableSchema;
    QString tableName;
    QString engine;
    qint64 tableRows = 0;
    qint64 dataLength = 0;
    qint64 indexLength = 0;
    qint64 dataFree = 0;
    double fragPercent = 0.0;
};

struct MysqlBackupCliOptions {
    bool useMydumper = false;
    QString host;
    int port = 3306;
    QString user;
    QString database;
    QStringList tables;
    QString outputPath;
    bool singleTransaction = true;
    bool routines = true;
    bool triggers = true;
    bool events = false;
    QString setGtidPurged = QStringLiteral("OFF"); // OFF | AUTO | ON | COMMENTED
    int threads = 4;
    bool compress = false;
    bool useDefaultsExtraFile = false;
    QString defaultsExtraFilePath;
};

QString buildMysqlTableFragSql(const QString &schemaFilter = {},
                               double minFragPercent = 10.0,
                               qint64 minDataFreeBytes = 1048576,
                               int limit = 200);
QVector<MysqlTableFragEntry> parseMysqlTableFrag(const QueryResult &result);
QString buildMysqlOptimizeTableSql(const QString &schemaName, const QString &tableName);
QString buildMysqlAnalyzeTableSql(const QString &schemaName, const QString &tableName);

QString buildMysqlBackupCliCommand(const MysqlBackupCliOptions &opt);

// ---------------------------------------------------------------------------
// 5. Bounded Live Fetch Helpers
// ---------------------------------------------------------------------------

QueryResult executeMysqlDbaSql(const ConnectionProfile &profile,
                               const QString &sql,
                               const Cancellation &cancel = {});

QVector<MysqlDigestEntry> fetchMysqlTopDigests(const ConnectionProfile &profile,
                                               const QString &schemaFilter = {},
                                               int limit = 50,
                                               const QString &sortBy = QStringLiteral("avg_time"),
                                               const Cancellation &cancel = {});

QVector<MysqlProcessEntry> fetchMysqlProcesslist(const ConnectionProfile &profile,
                                                 const Cancellation &cancel = {});

QVector<MysqlLockWaitEntry> fetchMysqlLockWaits(const ConnectionProfile &profile,
                                                const Cancellation &cancel = {});

MysqlInnoDbStatusSummary fetchMysqlInnoDbStatus(const ConnectionProfile &profile,
                                                QString *rawOut = nullptr,
                                                const Cancellation &cancel = {});

QVector<MysqlReplicaStatusEntry> fetchMysqlReplicaStatus(const ConnectionProfile &profile,
                                                         bool useReplicaSyntax = true,
                                                         const QString &channelName = {},
                                                         const Cancellation &cancel = {});

QVector<MysqlGroupMemberEntry> fetchMysqlGroupMembers(const ConnectionProfile &profile,
                                                      const Cancellation &cancel = {});

QVector<MysqlWsrepStatusEntry> fetchMysqlWsrepStatus(const ConnectionProfile &profile,
                                                     const Cancellation &cancel = {});

QVector<MysqlBinlogEntry> fetchMysqlBinaryLogs(const ConnectionProfile &profile,
                                               const Cancellation &cancel = {});

MysqlGtidInfo fetchMysqlGtidStatus(const ConnectionProfile &profile,
                                   bool isMariaDb = false,
                                   const Cancellation &cancel = {});

QVector<MysqlTableFragEntry> fetchMysqlTableFrag(const ConnectionProfile &profile,
                                                 const QString &schemaFilter = {},
                                                 double minFragPercent = 10.0,
                                                 qint64 minDataFreeBytes = 1048576,
                                                 int limit = 200,
                                                 const Cancellation &cancel = {});

} // namespace quesail
