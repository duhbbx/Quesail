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
// Identifier & Literal Validation / Quoting
// ---------------------------------------------------------------------------

QString quoteDb2Identifier(const QString &identifier, const QString &label = {});
QString quoteDb2StringLiteral(const QString &value, const QString &label = {});
QString redactDb2PasswordArgs(const QString &command);

// ---------------------------------------------------------------------------
// 1. Tablespaces & Bufferpools
// ---------------------------------------------------------------------------

struct Db2TablespaceInfo {
    QString tbspName;
    qint64 tbspId = 0;
    QString tbspType;
    QString tbspContentType;
    QString tbspState;
    qint64 pageSize = 0;
    qint64 totalPages = 0;
    qint64 usedPages = 0;
    qint64 freePages = 0;
    double utilizationPct = 0.0;
    qint64 totalSizeKb = 0;
    qint64 usedSizeKb = 0;
    bool autoResizeEnabled = false;
    bool reclaimableSpaceEnabled = false;
};

struct Db2BufferpoolInfo {
    QString bpName;
    qint64 dataLogicalReads = 0;
    qint64 dataPhysicalReads = 0;
    qint64 indexLogicalReads = 0;
    qint64 indexPhysicalReads = 0;
    qint64 tempDataLogicalReads = 0;
    qint64 tempDataPhysicalReads = 0;
    double dataHitRatioPct = 0.0;
    double indexHitRatioPct = 0.0;
    double overallHitRatioPct = 0.0;
};

enum class Db2TablespaceResizeAction {
    Extend,
    Resize,
    Reduce
};

struct Db2TablespaceResizeOptions {
    QString tbspName;
    Db2TablespaceResizeAction action = Db2TablespaceResizeAction::Extend;
    qint64 sizeValue = 128;
    QString sizeUnit = QStringLiteral("M"); // K, M, G, PAGES
    bool allContainers = true;
    int stripeSet = -1;
};

QString buildDb2TablespaceUtilizationSql(const QString &tbspFilter = {}, int limit = 200);
QString buildDb2MonGetTablespaceSql(const QString &tbspFilter = {}, int limit = 200);
QVector<Db2TablespaceInfo> parseDb2Tablespaces(const QueryResult &result);

QString buildDb2BufferpoolSql(const QString &bpFilter = {}, int limit = 100);
QVector<Db2BufferpoolInfo> parseDb2Bufferpools(const QueryResult &result);

QString buildDb2AlterTablespaceSql(const Db2TablespaceResizeOptions &options);

// ---------------------------------------------------------------------------
// 2. Lock Waits & Sessions
// ---------------------------------------------------------------------------

struct Db2LockWaitInfo {
    qint64 agentId = 0;
    qint64 agentIdHoldingLk = 0;
    QString lockMode;
    QString lockModeRequested;
    QString lockObjectType;
    QString lockName;
    qint64 lockWaitElapsedMs = 0;
    QString tabSchema;
    QString tabName;
    QString reqAuthId;
    QString holdAuthId;
    QString reqStmtText;
};

struct Db2ConnectionInfo {
    qint64 applicationHandle = 0;
    QString applicationName;
    QString applicationId;
    QString sessionAuthId;
    QString clientHost;
    qint64 clientPid = 0;
    QString connectionStartTime;
    QString clientApplName;
    qint64 rowsRead = 0;
    qint64 rowsReturned = 0;
    qint64 totalCpuTime = 0;
};

QString buildDb2LockWaitsSql(int limit = 100);
QString buildDb2MonGetLockWaitSql(int limit = 100);
QVector<Db2LockWaitInfo> parseDb2LockWaits(const QueryResult &result);

QString buildDb2ConnectionsSql(const QString &authIdFilter = {}, int limit = 200);
QVector<Db2ConnectionInfo> parseDb2Connections(const QueryResult &result);

QString buildDb2ForceApplicationSql(qint64 applicationHandle);
QString buildDb2ForceApplicationCli(qint64 applicationHandle);

// ---------------------------------------------------------------------------
// 3. Statistics & Reorg Maintenance
// ---------------------------------------------------------------------------

struct Db2TableMaintenanceInfo {
    QString tabSchema;
    QString tabName;
    qint64 card = 0;
    qint64 npages = 0;
    qint64 fpages = 0;
    qint64 overflow = 0;
    QString statsTime;
    double overflowRatioPct = 0.0;
    bool needsRunstats = false;
    bool needsReorg = false;
};

struct Db2RunstatsOptions {
    QString tabSchema;
    QString tabName;
    bool withDistribution = true;
    bool detailedIndexesAll = true;
    bool sampledDetailed = false;
    bool allowWriteAccess = true;
};

struct Db2ReorgOptions {
    QString tabSchema;
    QString tabName;
    bool inplace = true;
    bool allowWriteAccess = true;
    QString useTempTbsp;
    bool indexesOnly = false;
    bool cleanupOnly = false;
};

QString buildDb2TableMaintenanceScanSql(const QString &schemaFilter = {},
                                        int staleDays = 7,
                                        double minOverflowPct = 5.0,
                                        int limit = 200);
QVector<Db2TableMaintenanceInfo> parseDb2TableMaintenance(const QueryResult &result,
                                                          int staleDays = 7,
                                                          double minOverflowPct = 5.0);

QString buildDb2RunstatsSql(const Db2RunstatsOptions &options);
QString buildDb2ReorgTableSql(const Db2ReorgOptions &options);

// ---------------------------------------------------------------------------
// 4. Backup History & Import / Export Wizard
// ---------------------------------------------------------------------------

struct Db2BackupHistoryEntry {
    QString startTime;
    QString endTime;
    QString operation;
    QString operationType;
    QString objType;
    QString location;
    QString devType;
    QString tbspNames;
    int sqlCode = 0;
    QString sqlWarn;
    QString comment;
};

struct Db2BackupCommandOptions {
    QString database;
    QString user;
    QString targetDir;
    bool online = true;
    bool compress = true;
    bool includeLogs = true;
    bool incremental = false;
    bool delta = false;
};

struct Db2RestoreCommandOptions {
    QString database;
    QString user;
    QString sourceDir;
    QString takenAt;
    QString targetDatabase;
    bool withoutRollingForward = false;
    bool replaceExisting = true;
    bool redirect = false;
};

struct Db2MoveCommandOptions {
    QString database;
    QString user;
    QString action = QStringLiteral("export"); // export, import, load
    QStringList schemas;
    QStringList tables;
    QString mode = QStringLiteral("REPLACE"); // REPLACE, INSERT, CREATE
};

struct Db2DataTransferOptions {
    QString mode = QStringLiteral("EXPORT"); // EXPORT, LOAD
    QString tabSchema;
    QString tabName;
    QString filePath;
    QString fileFormat = QStringLiteral("DEL"); // DEL, IXF, ASC, CURSOR (LOAD only)
    QString modifiedBy;
    QString messageFile;
    QString loadAction = QStringLiteral("INSERT"); // INSERT, REPLACE, TERMINATE
    bool nonRecoverable = false;
    QString cursorName;
    QString cursorSelectSql;
};

QString buildDb2BackupHistorySql(int limit = 50);
QVector<Db2BackupHistoryEntry> parseDb2BackupHistory(const QueryResult &result);

QString buildDb2BackupCli(const Db2BackupCommandOptions &options);
QString buildDb2RestoreCli(const Db2RestoreCommandOptions &options);
QString buildDb2MoveCli(const Db2MoveCommandOptions &options);
QString buildDb2ExportLoadCli(const Db2DataTransferOptions &options);
QString buildDb2LoadFromCursorAdminCmdSql(const Db2DataTransferOptions &options);

// ---------------------------------------------------------------------------
// 5. Bounded Live Query Helpers
// ---------------------------------------------------------------------------

QueryResult executeDb2DbaSql(
    const ConnectionProfile &profile,
    const QString &sql,
    const Cancellation &cancel = {},
    QueryLimits limits = QueryLimits{200, 4 * 1024 * 1024, 32768});

QVector<Db2TablespaceInfo> fetchDb2Tablespaces(
    const ConnectionProfile &profile,
    const QString &tbspFilter = {},
    bool useMonGet = false,
    int limit = 200,
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

QVector<Db2BufferpoolInfo> fetchDb2Bufferpools(
    const ConnectionProfile &profile,
    const QString &bpFilter = {},
    int limit = 100,
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

QVector<Db2LockWaitInfo> fetchDb2LockWaits(
    const ConnectionProfile &profile,
    bool useMonGet = false,
    int limit = 100,
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

QVector<Db2ConnectionInfo> fetchDb2Connections(
    const ConnectionProfile &profile,
    const QString &authIdFilter = {},
    int limit = 200,
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

QVector<Db2TableMaintenanceInfo> fetchDb2TableMaintenance(
    const ConnectionProfile &profile,
    const QString &schemaFilter = {},
    int staleDays = 7,
    double minOverflowPct = 5.0,
    int limit = 200,
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

QVector<Db2BackupHistoryEntry> fetchDb2BackupHistory(
    const ConnectionProfile &profile,
    int limit = 50,
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

} // namespace quesail
