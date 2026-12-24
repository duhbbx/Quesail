// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/cancellation.hpp"
#include "quesail/database_types.hpp"
#include "quesail/types.hpp"

#include <QString>
#include <QStringList>
#include <QVector>

namespace quesail {

// ---------------------------------------------------------------------------
// Engine Classification & Domain Records
// ---------------------------------------------------------------------------

enum class GbaseDbaEngine {
    Unknown,
    GBase8a,
    GBase8s,
    GBase8c
};

struct GbaseDbaNodeInfo {
    QString nodeId;
    QString nodeName;
    QString role;
    QString status;
    QString host;
    QString port;
    QString detail;
};

struct GbaseDbaClusterTableInfo {
    QString schema;
    QString tableName;
    QString nodeGroup;
    QString distribution;
    QString hashColumn;
    QString sizePretty;
    QString detail;
};

struct GbaseDbaStorageInfo {
    QString name;
    QString kind;
    QString owner;
    QString pathOrTarget;
    qint64 sizeBytes = 0;
    qint64 freeBytes = 0;
    QString sizePretty;
    QString status;
    QString detail;
};

struct GbaseDbaSkewInfo {
    QString schema;
    QString tableName;
    QString nodeName;
    qint64 rowCount = 0;
    qint64 sizeBytes = 0;
    QString skewRatio;
    QString distributionKey;
    QString status;
};

struct GbaseDbaSessionInfo {
    QString sessionId;
    QString user;
    QString database;
    QString clientAddr;
    QString state;
    QString waitEvent;
    QString elapsed;
    QString sqlText;
};

struct GbaseDbaLockWaitInfo {
    QString blockedId;
    QString blockedUser;
    QString blockedSql;
    QString blockingId;
    QString blockingUser;
    QString blockingSql;
    QString lockObject;
    QString lockMode;
    QString waitInfo;
};

struct GbaseDbaSlowSqlInfo {
    QString queryId;
    QString user;
    QString database;
    qint64 calls = 0;
    double totalTimeMs = 0.0;
    double avgTimeMs = 0.0;
    qint64 rows = 0;
    QString sqlText;
};

struct GbaseDbaBackupOptions {
    DatabaseKind kind = DatabaseKind::GBase8a;
    QString host;
    int port = 0;
    QString user;
    QString database;
    QString outputPath;
    QString schema;
    QString table;
    QString backupSet;
    QString tool;
    int level = 0;
    bool schemaOnly = false;
    bool dataOnly = false;
    bool compress = true;
    int parallel = 1;
};

// ---------------------------------------------------------------------------
// Engine Helpers
// ---------------------------------------------------------------------------

GbaseDbaEngine GbaseDbaEngineForKind(DatabaseKind kind);
bool GbaseDbaIsSupportedKind(DatabaseKind kind);
QString GbaseDbaEngineDisplayName(DatabaseKind kind);
int GbaseDbaDefaultPort(DatabaseKind kind);
QString GbaseDbaDefaultUser(DatabaseKind kind);

// ---------------------------------------------------------------------------
// Validation, Quoting & Secret Redaction
// ---------------------------------------------------------------------------

QString GbaseDbaValidateSingleLine(const QString &value,
                                   const QString &label,
                                   bool required = true);
int GbaseDbaValidatePort(int port);
QString GbaseDbaQuoteIdentifier(const QString &identifier,
                                  DatabaseKind kind,
                                  const QString &label = {});
QString GbaseDbaQuoteQualifiedTable(const QString &schema,
                                      const QString &table,
                                      DatabaseKind kind);
QString GbaseDbaQuoteSqlLiteral(const QString &value,
                                  const QString &label = {});
QString GbaseDbaValidateSessionId(const QString &sessionId);
QString GbaseDbaRedactSecrets(const QString &text);

// ---------------------------------------------------------------------------
// Page 0: Cluster Nodes, Shards & Coordinator Topology
// ---------------------------------------------------------------------------

QString GbaseDbaBuildClusterNodesSql(DatabaseKind kind);
QString GbaseDbaBuildClusterStatusSql(DatabaseKind kind);
QString GbaseDbaBuildClusterTopologySql(DatabaseKind kind, int limit = 100);
QString GbaseDbaBuildClusterCliPreview(DatabaseKind kind,
                                       const ConnectionProfile &profile);

QVector<GbaseDbaNodeInfo> GbaseDbaParseClusterNodes(DatabaseKind kind,
                                                    const QueryResult &result);
QVector<GbaseDbaClusterTableInfo> GbaseDbaParseClusterTables(
    DatabaseKind kind,
    const QueryResult &result);

// ---------------------------------------------------------------------------
// Page 1: Storage Spaces, Chunks & Distribution Key Diagnostics
// ---------------------------------------------------------------------------

QString GbaseDbaBuildStorageSql(DatabaseKind kind, int limit = 200);
QString GbaseDbaBuildChunkOrTablespaceSql(DatabaseKind kind, int limit = 200);
QString GbaseDbaBuildSkewCheckSql(DatabaseKind kind,
                                  const QString &schema = {},
                                  const QString &table = {},
                                  int limit = 100);
QString GbaseDbaBuildOnspacesPreview(const ConnectionProfile &profile,
                                     const QString &dbspaceName,
                                     const QString &chunkPath,
                                     int sizeMb = 1024,
                                     int offsetKb = 0);

QVector<GbaseDbaStorageInfo> GbaseDbaParseStorage(DatabaseKind kind,
                                                  const QueryResult &result);
QVector<GbaseDbaSkewInfo> GbaseDbaParseSkew(DatabaseKind kind,
                                            const QueryResult &result);

// ---------------------------------------------------------------------------
// Page 2: Sessions, Lock Waits, Slow SQL & Termination
// ---------------------------------------------------------------------------

QString GbaseDbaBuildSessionsSql(DatabaseKind kind, int limit = 100);
QString GbaseDbaBuildLockWaitsSql(DatabaseKind kind, int limit = 100);
QString GbaseDbaBuildSlowSql(DatabaseKind kind, int limit = 50, int minSeconds = 1);
QString GbaseDbaBuildTerminateSessionSql(DatabaseKind kind,
                                         const QString &sessionId,
                                         bool cancelOnly = false);

QVector<GbaseDbaSessionInfo> GbaseDbaParseSessions(DatabaseKind kind,
                                                   const QueryResult &result);
QVector<GbaseDbaLockWaitInfo> GbaseDbaParseLockWaits(DatabaseKind kind,
                                                     const QueryResult &result);
QVector<GbaseDbaSlowSqlInfo> GbaseDbaParseSlowSql(DatabaseKind kind,
                                                  const QueryResult &result);

// ---------------------------------------------------------------------------
// Page 3: Maintenance & Redacted Backup Wizard
// ---------------------------------------------------------------------------

QString GbaseDbaBuildMaintenanceSql(DatabaseKind kind,
                                    const QString &schema,
                                    const QString &table,
                                    const QString &action);
QString GbaseDbaBuildMaintenanceCliPreview(DatabaseKind kind,
                                           const ConnectionProfile &profile,
                                           const QString &action);
QString GbaseDbaBuildBackupCommand(const GbaseDbaBackupOptions &options);

// ---------------------------------------------------------------------------
// Bounded Live Query Execution
// ---------------------------------------------------------------------------

QueryResult GbaseDbaExecuteSql(
    const ConnectionProfile &profile,
    const QString &sql,
    const Cancellation &cancel = {},
    QueryLimits limits = QueryLimits{200, 4 * 1024 * 1024, 32768});

} // namespace quesail
