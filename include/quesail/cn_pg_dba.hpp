// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/cancellation.hpp"
#include "quesail/database_types.hpp"
#include "quesail/types.hpp"

#include <QString>
#include <QVector>

namespace quesail {

// ---------------------------------------------------------------------------
// 0. Engine Classification Helpers
// ---------------------------------------------------------------------------

bool isCnPgEngine(DatabaseKind kind);
bool isKingbaseEngine(DatabaseKind kind);
bool isGaussFamilyEngine(DatabaseKind kind);
QString cnPgEngineDisplayName(DatabaseKind kind);
QString cnPgCatalogPrefix(DatabaseKind kind);
QString cnPgDumpBinaryName(DatabaseKind kind);
QString cnPgRestoreBinaryName(DatabaseKind kind);
QString cnPgCliClientBinaryName(DatabaseKind kind);

// ---------------------------------------------------------------------------
// 1. Compatibility Mode & GUC Parameter Health Check
// ---------------------------------------------------------------------------

struct CnPgCompatibilityInfo {
    QString version;
    QString currentDatabase;
    QString compatibilityMode;
    QString encoding;
    QString modeSource;
};

struct CnPgParamEntry {
    QString name;
    QString setting;
    QString unit;
    QString category;
    QString source;
    QString shortDesc;
    QString healthLevel; // "ok", "warning", "info"
    QString healthHint;
};

QString buildCnPgShowCompatibilitySql(DatabaseKind kind);
QString buildCnPgVersionAndModeSql(DatabaseKind kind);
QString buildCnPgKeyParamsSql(DatabaseKind kind);

CnPgCompatibilityInfo parseCnPgCompatibility(const QueryResult &result);
QVector<CnPgParamEntry> parseCnPgParams(const QueryResult &result, DatabaseKind kind);

// ---------------------------------------------------------------------------
// 2. WDR Snapshots & Slow / Top SQL Diagnostics
// ---------------------------------------------------------------------------

struct CnPgWdrSnapshot {
    qint64 snapshotId = 0;
    QString startTime;
    QString endTime;
    QString status;
};

struct CnPgTopSqlEntry {
    QString uniqueSqlId;
    qint64 calls = 0;
    double totalTimeMs = 0.0;
    double avgTimeMs = 0.0;
    qint64 rows = 0;
    QString userName;
    QString dbName;
    QString queryText;
};

QString cnPgTopSqlFallbackNote(DatabaseKind kind);
bool isCnPgWdrPermissionError(const QString &error);
QString buildCnPgWdrGrantGuidanceSql(const QString &username);
QString formatCnPgWdrErrorMessage(const QString &rawError);
QString buildCnPgWdrSnapshotListSql(DatabaseKind kind, int limit = 30);
QString buildCnPgCreateWdrSnapshotSql(DatabaseKind kind);
QString buildCnPgTopSql(DatabaseKind kind,
                        int limit = 50,
                        const QString &sortBy = QStringLiteral("total_time"));

QVector<CnPgWdrSnapshot> parseCnPgWdrSnapshots(const QueryResult &result);
QVector<CnPgTopSqlEntry> parseCnPgTopSqlRows(const QueryResult &result);

// ---------------------------------------------------------------------------
// 3. Streaming Replication & Lock Wait Chain / Session Control
// ---------------------------------------------------------------------------

struct CnPgReplicationEntry {
    qint64 pid = 0;
    QString applicationName;
    QString clientAddr;
    QString state;
    QString syncState;
    QString replayLag;
    QString writeLag;
    QString flushLag;
    QString sentLsn;
    QString replayLsn;
};

struct CnPgLockWaitEntry {
    qint64 blockedPid = 0;
    QString blockedUser;
    QString blockedQuery;
    qint64 blockingPid = 0;
    QString blockingUser;
    QString blockingQuery;
    QString waitEvent;
    QString lockMode;
    QString relationName;
};

QString buildCnPgReplicationStatusSql(DatabaseKind kind);
QString buildCnPgLockWaitChainSql(DatabaseKind kind);
QString buildCnPgCancelBackendSql(DatabaseKind kind, qint64 pid);
QString buildCnPgTerminateBackendSql(DatabaseKind kind, qint64 pid);

QVector<CnPgReplicationEntry> parseCnPgReplicationRows(const QueryResult &result);
QVector<CnPgLockWaitEntry> parseCnPgLockWaitRows(const QueryResult &result);

// ---------------------------------------------------------------------------
// 4. Tablespace Usage & Redacted Logical Backup CLI Wizard
// ---------------------------------------------------------------------------

struct CnPgTablespaceInfo {
    QString name;
    QString owner;
    QString location;
    qint64 sizeBytes = 0;
    QString sizePretty;
};

enum class CnPgDumpFormat {
    Custom,
    Plain,
    Directory
};

struct CnPgDumpOptions {
    DatabaseKind kind = DatabaseKind::OpenGauss;
    QString host;
    int port = 5432;
    QString user;
    QString database;
    QString outputPath;
    QString schema;
    CnPgDumpFormat format = CnPgDumpFormat::Custom;
    bool schemaOnly = false;
    bool dataOnly = false;
    bool clean = false;
    int jobs = 1;
};

struct CnPgRestoreOptions {
    DatabaseKind kind = DatabaseKind::OpenGauss;
    QString host;
    int port = 5432;
    QString user;
    QString database;
    QString inputPath;
    QString schema;
    CnPgDumpFormat format = CnPgDumpFormat::Custom;
    bool clean = false;
    bool createDb = false;
    int jobs = 1;
};

QString buildCnPgTablespacesSql(DatabaseKind kind);
QVector<CnPgTablespaceInfo> parseCnPgTablespaces(const QueryResult &result);

QString buildCnPgDumpCommand(const CnPgDumpOptions &opt);
QString buildCnPgRestoreCommand(const CnPgRestoreOptions &opt);

// ---------------------------------------------------------------------------
// 5. Bounded Live Query Helpers
// ---------------------------------------------------------------------------

CnPgCompatibilityInfo fetchCnPgCompatibility(
    const ConnectionProfile &profile,
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

QVector<CnPgParamEntry> fetchCnPgKeyParams(
    const ConnectionProfile &profile,
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

QVector<CnPgWdrSnapshot> fetchCnPgWdrSnapshots(
    const ConnectionProfile &profile,
    int limit = 30,
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

QVector<CnPgTopSqlEntry> fetchCnPgTopSql(
    const ConnectionProfile &profile,
    int limit = 50,
    const QString &sortBy = QStringLiteral("total_time"),
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

QVector<CnPgReplicationEntry> fetchCnPgReplication(
    const ConnectionProfile &profile,
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

QVector<CnPgLockWaitEntry> fetchCnPgLockWaits(
    const ConnectionProfile &profile,
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

QVector<CnPgTablespaceInfo> fetchCnPgTablespaces(
    const ConnectionProfile &profile,
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

QueryResult executeCnPgDbaSql(
    const ConnectionProfile &profile,
    const QString &sql,
    const Cancellation &cancel = {},
    QueryLimits limits = QueryLimits{200, 4 * 1024 * 1024, 32768});

} // namespace quesail
