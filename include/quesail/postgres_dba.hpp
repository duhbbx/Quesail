// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/cancellation.hpp"
#include "quesail/types.hpp"

#include <QString>
#include <QVector>

namespace quesail {

// ---------------------------------------------------------------------------
// 1. Slow SQL & pg_stat_statements / EXPLAIN
// ---------------------------------------------------------------------------

struct PostgresStatStatementsStatus {
    bool installed = false;
    QString extensionVersion;
    QString serverVersion;
    int serverVersionNum = 0;
    bool usesExecTimeColumns = true; // PG >= 13 uses total_exec_time / mean_exec_time
    QString note;
};

struct PostgresSlowSqlEntry {
    QString queryId;
    QString query;
    qint64 calls = 0;
    double totalExecTimeMs = 0.0;
    double meanExecTimeMs = 0.0;
    qint64 rows = 0;
    qint64 sharedBlksHit = 0;
    qint64 sharedBlksRead = 0;
    double cacheHitRatio = 0.0;
};

QString quotePostgresIdent(const QString &identifier, const QString &label = {});
QString buildPostgresVersionCheckSql();
PostgresStatStatementsStatus parsePostgresStatStatementsStatus(const QueryResult &result);

QString buildPostgresStatStatementsSql(int limit = 50,
                                       const QString &sortBy = QStringLiteral("total"),
                                       bool legacyColumns = false);
QVector<PostgresSlowSqlEntry> parsePostgresSlowSqlRows(const QueryResult &result);

QString buildPostgresExplainSql(const QString &querySql,
                                bool analyze = true,
                                bool buffers = true,
                                bool costs = true,
                                bool timing = true,
                                bool jsonFormat = false);

// ---------------------------------------------------------------------------
// 2. Maintenance & Table Bloat Diagnostics
// ---------------------------------------------------------------------------

enum class PostgresMaintenanceAction {
    Vacuum,
    VacuumAnalyze,
    VacuumFull,
    Analyze,
    ReindexTable
};

struct PostgresTableBloatEntry {
    QString schemaName;
    QString tableName;
    qint64 liveTuples = 0;
    qint64 deadTuples = 0;
    double deadTuplePercent = 0.0;
    qint64 totalSizeBytes = 0;
    QString lastVacuum;
    QString lastAutovacuum;
    QString lastAnalyze;
    QString recommendedAction;
};

QString buildPostgresTableBloatSql(qint64 minDeadTuples = 0,
                                   int limit = 100,
                                   const QString &schemaFilter = {});
QVector<PostgresTableBloatEntry> parsePostgresTableBloatRows(const QueryResult &result);

QString buildPostgresMaintenanceSql(const QString &schemaName,
                                    const QString &tableName,
                                    PostgresMaintenanceAction action);

// ---------------------------------------------------------------------------
// 3. Lock Waits & Session Control
// ---------------------------------------------------------------------------

struct PostgresLockWaitEntry {
    qint64 blockedPid = 0;
    QString blockedUser;
    qint64 blockingPid = 0;
    QString blockingUser;
    QString waitEventType;
    QString waitEvent;
    QString state;
    double durationMs = 0.0;
    QString blockedQuery;
    QString blockingQuery;
};

struct PostgresIdleTxEntry {
    qint64 pid = 0;
    QString userName;
    QString applicationName;
    QString clientAddr;
    QString state;
    double durationMs = 0.0;
    QString query;
};

QString buildPostgresLockWaitsSql(int limit = 100);
QVector<PostgresLockWaitEntry> parsePostgresLockWaits(const QueryResult &result);

QString buildPostgresIdleInTxSql(int limit = 100);
QVector<PostgresIdleTxEntry> parsePostgresIdleInTx(const QueryResult &result);

QString buildPostgresCancelBackendSql(qint64 pid);
QString buildPostgresTerminateBackendSql(qint64 pid);

// ---------------------------------------------------------------------------
// 4. Replication, Extensions & Redacted Backup CLI
// ---------------------------------------------------------------------------

struct PostgresReplicationEntry {
    qint64 pid = 0;
    QString applicationName;
    QString userName;
    QString clientAddr;
    QString state;
    QString syncState;
    QString writeLag;
    QString flushLag;
    QString replayLag;
};

struct PostgresPubSubEntry {
    QString kind;
    QString name;
    QString owner;
    bool enabled = false;
    QString details;
};

struct PostgresReplicationSlotEntry {
    QString slotName;
    QString slotType;
    QString database;
    bool active = false;
    qint64 activePid = 0;
    QString restartLsn;
};

struct PostgresExtensionEntry {
    QString name;
    QString version;
    QString schemaName;
    QString description;
};

QString buildPostgresReplicationSql(int limit = 100);
QVector<PostgresReplicationEntry> parsePostgresReplication(const QueryResult &result);

QString buildPostgresPublicationsSql(int limit = 100);
QString buildPostgresSubscriptionsSql(int limit = 100);
QVector<PostgresPubSubEntry> parsePostgresPubSub(const QueryResult &result,
                                                 const QString &kind);

QString buildPostgresReplicationSlotsSql(int limit = 100);
QVector<PostgresReplicationSlotEntry> parsePostgresReplicationSlots(const QueryResult &result);

QString buildPostgresExtensionsSql(int limit = 200);
QVector<PostgresExtensionEntry> parsePostgresExtensions(const QueryResult &result);

QString buildPostgresCreateExtensionSql(const QString &name,
                                        const QString &schemaName = {},
                                        bool ifNotExists = true);
QString buildPostgresDropExtensionSql(const QString &name,
                                      bool ifExists = true,
                                      bool cascade = false);

enum class PostgresBackupFormat {
    Custom,
    Plain,
    Directory
};

struct PostgresDumpOptions {
    QString host;
    int port = 5432;
    QString username;
    QString database;
    QString outputPath;
    PostgresBackupFormat format = PostgresBackupFormat::Custom;
    bool schemaOnly = false;
    bool dataOnly = false;
    int jobs = 1;
    QString schemaFilter;
    QString tableFilter;
    bool interactivePasswordPrompt = false;
};

struct PostgresRestoreOptions {
    QString host;
    int port = 5432;
    QString username;
    QString database;
    QString inputPath;
    PostgresBackupFormat format = PostgresBackupFormat::Custom;
    bool schemaOnly = false;
    bool dataOnly = false;
    bool clean = false;
    bool noOwner = true;
    int jobs = 1;
    bool interactivePasswordPrompt = false;
};

QString buildPostgresDumpCommand(const PostgresDumpOptions &opt);
QString buildPostgresRestoreCommand(const PostgresRestoreOptions &opt);

// ---------------------------------------------------------------------------
// 5. Bounded live query helpers (run off GUI thread)
// ---------------------------------------------------------------------------

PostgresStatStatementsStatus fetchPostgresStatStatementsStatus(
    const ConnectionProfile &profile,
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

QVector<PostgresSlowSqlEntry> fetchPostgresSlowSql(
    const ConnectionProfile &profile,
    int limit = 50,
    const QString &sortBy = QStringLiteral("total"),
    bool legacyColumns = false,
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

QVector<PostgresTableBloatEntry> fetchPostgresTableBloat(
    const ConnectionProfile &profile,
    qint64 minDeadTuples = 0,
    int limit = 100,
    const QString &schemaFilter = {},
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

QVector<PostgresLockWaitEntry> fetchPostgresLockWaits(
    const ConnectionProfile &profile,
    int limit = 100,
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

QVector<PostgresIdleTxEntry> fetchPostgresIdleInTx(
    const ConnectionProfile &profile,
    int limit = 100,
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

QVector<PostgresReplicationEntry> fetchPostgresReplication(
    const ConnectionProfile &profile,
    int limit = 100,
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

QVector<PostgresPubSubEntry> fetchPostgresPublications(
    const ConnectionProfile &profile,
    int limit = 100,
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

QVector<PostgresPubSubEntry> fetchPostgresSubscriptions(
    const ConnectionProfile &profile,
    int limit = 100,
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

QVector<PostgresReplicationSlotEntry> fetchPostgresReplicationSlots(
    const ConnectionProfile &profile,
    int limit = 100,
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

QVector<PostgresExtensionEntry> fetchPostgresExtensions(
    const ConnectionProfile &profile,
    int limit = 200,
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

QueryResult executePostgresDbaSql(
    const ConnectionProfile &profile,
    const QString &sql,
    const Cancellation &cancel = {},
    QueryLimits limits = QueryLimits{200, 4 * 1024 * 1024, 32768});

} // namespace quesail
