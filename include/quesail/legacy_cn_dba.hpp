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
// Engine Family & Identifier Validation / Quoting / Redaction
// ---------------------------------------------------------------------------

enum class LegacyCnDbaEngineFamily {
    Unknown,
    Oscar,
    SunDb,
    XuguDb,
    Informix,
    Inceptor,
    ArgoDb
};

LegacyCnDbaEngineFamily legacyCnDbaEngineFamily(DatabaseKind kind);
bool isLegacyCnDbaKind(DatabaseKind kind);
bool isLegacyCnDbaTranswarp(DatabaseKind kind);
QString legacyCnDbaEngineLabel(DatabaseKind kind);

QString quoteLegacyCnDbaIdentifier(const QString &identifier,
                                   DatabaseKind kind = DatabaseKind::Oscar,
                                   const QString &label = {});
QString quoteLegacyCnDbaQualifiedTable(const QString &tablePath,
                                       DatabaseKind kind = DatabaseKind::Oscar);
QString quoteLegacyCnDbaStringLiteral(const QString &value, const QString &label = {});
QString redactLegacyCnDbaSecrets(const QString &text);
bool isLegacyCnDbaSensitiveKey(const QString &key);

// ---------------------------------------------------------------------------
// 1. Instance, Nodes & High-Availability Topology
// ---------------------------------------------------------------------------

struct LegacyCnDbaInstanceInfo {
    QString name;
    QString host;
    QString status;
    QString version;
    QString role;
    QString extra;
};

struct LegacyCnDbaTopologyEntry {
    QString category;
    QString name;
    QString status;
    QString detail;
};

QString buildLegacyCnDbaInstanceInfoSql(DatabaseKind kind);
QString buildLegacyCnDbaDatabaseListSql(DatabaseKind kind);
QString buildLegacyCnDbaClusterTopologySql(DatabaseKind kind, const QString &schema = {});
QString buildLegacyCnDbaStorageEngineCheckSql(DatabaseKind kind, const QString &tablePath = {});
QString buildLegacyCnDbaRuntimeParamSql(DatabaseKind kind, const QString &filterKey = {});
QString buildLegacyCnDbaTopologyCliPreview(DatabaseKind kind,
                                           const QString &host = {},
                                           int port = 0,
                                           const QString &user = {},
                                           const QString &database = {});

QVector<LegacyCnDbaInstanceInfo> parseLegacyCnDbaInstanceInfo(const QueryResult &result);
QVector<LegacyCnDbaTopologyEntry> parseLegacyCnDbaTopology(const QueryResult &result,
                                                           const QString &categoryTag = {});

// ---------------------------------------------------------------------------
// 2. Tablespaces, Partitions, Storage & Compaction
// ---------------------------------------------------------------------------

struct LegacyCnDbaStorageUsageEntry {
    QString name;
    QString kind;
    qint64 totalUnits = 0;
    qint64 freeUnits = 0;
    double usagePct = 0.0;
    QString status;
    QString extra;
};

struct LegacyCnDbaPartitionEntry {
    QString name;
    QString detail;
};

struct LegacyCnDbaCompactionEntry {
    QString compactionId;
    QString database;
    QString table;
    QString partition;
    QString type;
    QString state;
    QString worker;
    QString startTime;
    QString duration;
};

struct LegacyCnDbaDatafileOptions {
    QString tablespace;
    QString datafilePath;
    qint64 sizeMb = 512;
    bool autoExtend = true;
    qint64 nextMb = 128;
    qint64 maxSizeMb = 0;
    bool resizeExisting = false;
};

QString buildLegacyCnDbaStorageUsageSql(DatabaseKind kind,
                                        const QString &filter = {},
                                        int limit = 200);
QString buildLegacyCnDbaPartitionsSql(DatabaseKind kind, const QString &tablePath = {});
QString buildLegacyCnDbaTablespaceDdlPreview(DatabaseKind kind,
                                             const LegacyCnDbaDatafileOptions &options);
QString buildLegacyCnDbaUpdateStatsPreview(DatabaseKind kind,
                                           const QString &tablePath,
                                           bool highPrecision = false);
QString buildLegacyCnDbaCompactionPreview(DatabaseKind kind,
                                          const QString &tablePath,
                                          const QString &partitionSpec = {},
                                          bool major = true);
QString buildLegacyCnDbaPartitionCleanupPreview(DatabaseKind kind,
                                                const QString &tablePath,
                                                const QString &partitionSpec);

QVector<LegacyCnDbaStorageUsageEntry> parseLegacyCnDbaStorageUsage(const QueryResult &result);
QVector<LegacyCnDbaPartitionEntry> parseLegacyCnDbaPartitions(const QueryResult &result);
QVector<LegacyCnDbaCompactionEntry> parseLegacyCnDbaCompactions(const QueryResult &result);

// ---------------------------------------------------------------------------
// 3. Sessions, Lock Waits, Slow Queries & Termination
// ---------------------------------------------------------------------------

struct LegacyCnDbaSessionEntry {
    QString sid;
    QString serialOrPid;
    QString user;
    QString host;
    QString state;
    QString database;
    QString waitEvent;
    QString sqlText;
};

struct LegacyCnDbaLockEntry {
    QString sessionId;
    QString lockType;
    QString lockMode;
    QString objectName;
    QString status;
    QString blocker;
    QString waitInfo;
};

QString buildLegacyCnDbaSessionsSql(DatabaseKind kind,
                                    const QString &userFilter = {},
                                    int limit = 200);
QString buildLegacyCnDbaLockWaitsSql(DatabaseKind kind, int limit = 200);
QString buildLegacyCnDbaKillSessionPreview(DatabaseKind kind,
                                           const QString &sessionId,
                                           const QString &serialOrPid = {});

QVector<LegacyCnDbaSessionEntry> parseLegacyCnDbaSessions(const QueryResult &result);
QVector<LegacyCnDbaLockEntry> parseLegacyCnDbaLocks(const QueryResult &result);

// ---------------------------------------------------------------------------
// 4. Maintenance, Archiving & Redacted Backup Wizard
// ---------------------------------------------------------------------------

struct LegacyCnDbaBackupOptions {
    QString database;
    QString host;
    int port = 0;
    QString user;
    QString schema;
    QString table;
    QString targetPath;
    QString extraArgs;
    bool compress = true;
    bool online = true;
    bool schemaOnly = false;
};

QString buildLegacyCnDbaBackupCliPreview(DatabaseKind kind,
                                         const LegacyCnDbaBackupOptions &options);
QString buildLegacyCnDbaRestoreCliPreview(DatabaseKind kind,
                                          const LegacyCnDbaBackupOptions &options);
QString buildLegacyCnDbaMaintenanceSql(DatabaseKind kind,
                                       const QString &action,
                                       const QString &target = {});

// ---------------------------------------------------------------------------
// 5. Bounded Live Query Helpers
// ---------------------------------------------------------------------------

QueryResult executeLegacyCnDbaSql(
    const ConnectionProfile &profile,
    const QString &sql,
    const Cancellation &cancel = {},
    QueryLimits limits = QueryLimits{200, 4 * 1024 * 1024, 32768});

QVector<LegacyCnDbaInstanceInfo> fetchLegacyCnDbaInstanceInfo(
    const ConnectionProfile &profile,
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

QVector<LegacyCnDbaTopologyEntry> fetchLegacyCnDbaTopology(
    const ConnectionProfile &profile,
    const QString &sql,
    const QString &categoryTag = {},
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

QVector<LegacyCnDbaStorageUsageEntry> fetchLegacyCnDbaStorageUsage(
    const ConnectionProfile &profile,
    const QString &filter = {},
    int limit = 200,
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

QVector<LegacyCnDbaPartitionEntry> fetchLegacyCnDbaPartitions(
    const ConnectionProfile &profile,
    const QString &tablePath = {},
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

QVector<LegacyCnDbaCompactionEntry> fetchLegacyCnDbaCompactions(
    const ConnectionProfile &profile,
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

QVector<LegacyCnDbaSessionEntry> fetchLegacyCnDbaSessions(
    const ConnectionProfile &profile,
    const QString &userFilter = {},
    int limit = 200,
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

QVector<LegacyCnDbaLockEntry> fetchLegacyCnDbaLocks(
    const ConnectionProfile &profile,
    int limit = 200,
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

} // namespace quesail
