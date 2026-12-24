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
// 0. Engine Classification, Capabilities, Quoting & Redaction Helpers
// ---------------------------------------------------------------------------

struct CnPgExtDbaEngineCaps {
    bool hasTopologyView = false;
    bool hasReplicationSlots = true;
    bool hasCompatMode = false;
    bool hasDistributionSkew = false;
    bool hasDoltVersionControl = false;
    bool hasPreparedXacts = true;
    bool hasWalSendersFunc = false;
    bool isOpenGaussBased = false;
};

bool isCnPgExtDbaEngine(DatabaseKind kind);
QString CnPgExtDbaEngineDisplayName(DatabaseKind kind);
QString CnPgExtDbaEngineFamily(DatabaseKind kind);
QString CnPgExtDbaDumpBinaryName(DatabaseKind kind);
QString CnPgExtDbaBaseBackupBinaryName(DatabaseKind kind);
QString CnPgExtDbaRestoreBinaryName(DatabaseKind kind);
QString CnPgExtDbaCliClientBinaryName(DatabaseKind kind);
CnPgExtDbaEngineCaps CnPgExtDbaCapabilities(DatabaseKind kind);

QString CnPgExtDbaQuoteIdent(const QString &identifier, const QString &label = {});
QString CnPgExtDbaQuoteLiteral(const QString &value);
QString CnPgExtDbaShellQuote(const QString &raw);
QString CnPgExtDbaRedactText(const QString &text);

// ---------------------------------------------------------------------------
// 1. Cluster Nodes, Replication & Compatibility Mode
// ---------------------------------------------------------------------------

struct CnPgExtDbaOverviewInfo {
    QString engineName;
    QString version;
    QString currentDatabase;
    QString encoding;
    QString compatibilityMode;
    QString modeSource;
    QString haRole;
    QString extensionSummary;
    QString note;
};

struct CnPgExtDbaClusterNode {
    QString nodeId;
    QString role;
    QString content;
    QString status;
    QString preferredRole;
    QString mode;
    QString hostname;
    int port = 0;
    QString address;
    QString details;
};

struct CnPgExtDbaReplicationEntry {
    qint64 pid = 0;
    QString applicationName;
    QString clientAddr;
    QString state;
    QString syncState;
    QString writeLag;
    QString flushLag;
    QString replayLag;
    QString sentLsn;
    QString replayLsn;
    QString sourceView;
};

struct CnPgExtDbaReplicationSlot {
    QString slotName;
    QString slotType;
    QString database;
    bool active = false;
    qint64 activePid = 0;
    QString restartLsn;
    QString confirmedFlushLsn;
};

struct CnPgExtDbaDoltLogEntry {
    QString commitHash;
    QString committer;
    QString email;
    QString date;
    QString message;
};

QString CnPgExtDbaCompatFallbackNote(DatabaseKind kind);
QString CnPgExtDbaBuildOverviewSql(DatabaseKind kind);
QString CnPgExtDbaBuildCompatModeSql(DatabaseKind kind);
QString CnPgExtDbaBuildClusterNodesSql(DatabaseKind kind, int limit = 200);
QString CnPgExtDbaBuildReplicationSql(DatabaseKind kind, int limit = 100);
QString CnPgExtDbaBuildReplicationSlotsSql(DatabaseKind kind, int limit = 100);
QString CnPgExtDbaBuildExtensionsSql(DatabaseKind kind, int limit = 100);
QString CnPgExtDbaBuildDoltStatusSql(int limit = 100);
QString CnPgExtDbaBuildDoltLogSql(int limit = 50);

CnPgExtDbaOverviewInfo CnPgExtDbaParseOverview(const QueryResult &result, DatabaseKind kind);
QVector<CnPgExtDbaClusterNode> CnPgExtDbaParseClusterNodes(const QueryResult &result,
                                                           DatabaseKind kind);
QVector<CnPgExtDbaReplicationEntry> CnPgExtDbaParseReplication(const QueryResult &result);
QVector<CnPgExtDbaReplicationSlot> CnPgExtDbaParseReplicationSlots(const QueryResult &result);
QVector<CnPgExtDbaDoltLogEntry> CnPgExtDbaParseDoltLog(const QueryResult &result);

// ---------------------------------------------------------------------------
// 2. Tablespaces, Distribution Skew, Bloat & Doltgres Branches
// ---------------------------------------------------------------------------

struct CnPgExtDbaTablespaceInfo {
    QString name;
    QString owner;
    QString location;
    qint64 sizeBytes = 0;
    QString sizePretty;
};

struct CnPgExtDbaDatabaseSizeInfo {
    QString name;
    QString owner;
    QString encoding;
    qint64 sizeBytes = 0;
    QString sizePretty;
};

struct CnPgExtDbaSkewInfo {
    QString schemaName;
    QString tableName;
    int nodeCount = 0;
    qint64 maxRows = 0;
    qint64 minRows = 0;
    double avgRows = 0.0;
    double skewRatio = 0.0;
    QString recommendation;
};

struct CnPgExtDbaBloatEntry {
    QString schemaName;
    QString tableName;
    qint64 liveTuples = 0;
    qint64 deadTuples = 0;
    double deadRatioPercent = 0.0;
    qint64 totalSizeBytes = 0;
    QString lastVacuum;
    QString lastAnalyze;
    QString recommendedAction;
};

enum class CnPgExtDbaDoltAction {
    BranchCreate,
    BranchCheckout,
    BranchMerge,
    BranchDelete,
    DiffSummary,
    CommitAll
};

QString CnPgExtDbaBuildTablespacesSql(DatabaseKind kind, int limit = 100);
QString CnPgExtDbaBuildDatabaseSizesSql(DatabaseKind kind, int limit = 100);
QString CnPgExtDbaBuildDistributionSkewSql(DatabaseKind kind,
                                           const QString &schemaName = {},
                                           const QString &tableName = {},
                                           int limit = 100);
QString CnPgExtDbaBuildBloatCheckSql(DatabaseKind kind,
                                     qint64 minDeadTuples = 0,
                                     const QString &schemaFilter = {},
                                     int limit = 100);
QString CnPgExtDbaBuildDoltBranchSql(CnPgExtDbaDoltAction action,
                                     const QString &branchName = {},
                                     const QString &fromRef = {},
                                     const QString &message = {});

QVector<CnPgExtDbaTablespaceInfo> CnPgExtDbaParseTablespaces(const QueryResult &result);
QVector<CnPgExtDbaDatabaseSizeInfo> CnPgExtDbaParseDatabaseSizes(const QueryResult &result);
QVector<CnPgExtDbaSkewInfo> CnPgExtDbaParseSkewRows(const QueryResult &result);
QVector<CnPgExtDbaBloatEntry> CnPgExtDbaParseBloatRows(const QueryResult &result);

// ---------------------------------------------------------------------------
// 3. Sessions, Lock Waits, Prepared Transactions & Safe Backend Control
// ---------------------------------------------------------------------------

struct CnPgExtDbaSessionEntry {
    qint64 pid = 0;
    QString userName;
    QString database;
    QString applicationName;
    QString clientAddr;
    QString state;
    QString waitEventType;
    QString waitEvent;
    double durationMs = 0.0;
    QString query;
};

struct CnPgExtDbaLockWaitEntry {
    qint64 blockedPid = 0;
    QString blockedUser;
    QString blockingPids;
    QString waitEventType;
    QString waitEvent;
    double durationMs = 0.0;
    QString blockedQuery;
    QString blockingQuery;
};

struct CnPgExtDbaPreparedXactEntry {
    QString transactionId;
    QString gid;
    QString preparedAt;
    QString owner;
    QString database;
};

QString CnPgExtDbaBuildSessionsSql(DatabaseKind kind, bool activeOnly = false, int limit = 100);
QString CnPgExtDbaBuildLockWaitsSql(DatabaseKind kind, int limit = 100);
QString CnPgExtDbaBuildPreparedXactsSql(DatabaseKind kind, int limit = 100);
QString CnPgExtDbaBuildCancelBackendSql(qint64 pid);
QString CnPgExtDbaBuildTerminateBackendSql(qint64 pid);

QVector<CnPgExtDbaSessionEntry> CnPgExtDbaParseSessions(const QueryResult &result);
QVector<CnPgExtDbaLockWaitEntry> CnPgExtDbaParseLockWaits(const QueryResult &result);
QVector<CnPgExtDbaPreparedXactEntry> CnPgExtDbaParsePreparedXacts(const QueryResult &result);

// ---------------------------------------------------------------------------
// 4. Maintenance, Parameters & Redacted Backup CLI Wizard
// ---------------------------------------------------------------------------

enum class CnPgExtDbaMaintenanceAction {
    VacuumAnalyzeVerbose,
    VacuumFull,
    Analyze,
    ReindexTable,
    ReindexDatabase,
    Checkpoint,
    ResetStatStatements,
    DoltCommit
};

struct CnPgExtDbaParamEntry {
    QString name;
    QString setting;
    QString unit;
    QString source;
    QString category;
    QString healthLevel; // "ok", "warning", "info"
    QString healthHint;
};

enum class CnPgExtDbaBackupTool {
    Auto,
    PgDump,
    PgBaseBackup,
    GsDump,
    GpBackup
};

enum class CnPgExtDbaDumpFormat {
    Custom,
    Plain,
    Directory,
    Tar
};

struct CnPgExtDbaBackupOptions {
    DatabaseKind kind = DatabaseKind::HighGo;
    CnPgExtDbaBackupTool tool = CnPgExtDbaBackupTool::Auto;
    QString host;
    int port = 5432;
    QString user;
    QString database;
    QString schema;
    QString outputPath;
    CnPgExtDbaDumpFormat format = CnPgExtDbaDumpFormat::Custom;
    int jobs = 1;
    bool schemaOnly = false;
    bool dataOnly = false;
    bool clean = false;
    int compressLevel = 0;
    QString walMethod = QStringLiteral("stream");
};

QString CnPgExtDbaBuildMaintenanceSql(DatabaseKind kind,
                                      CnPgExtDbaMaintenanceAction action,
                                      const QString &schemaName = {},
                                      const QString &tableName = {},
                                      const QString &commitMessage = {});
QString CnPgExtDbaBuildKeyParamsSql(DatabaseKind kind, int limit = 100);
QVector<CnPgExtDbaParamEntry> CnPgExtDbaParseParams(const QueryResult &result, DatabaseKind kind);

QString CnPgExtDbaBuildBackupCommand(const CnPgExtDbaBackupOptions &opt);

// ---------------------------------------------------------------------------
// 5. Bounded Live Query Helpers (Run Off GUI Thread)
// ---------------------------------------------------------------------------

CnPgExtDbaOverviewInfo CnPgExtDbaFetchOverview(
    const ConnectionProfile &profile,
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

QVector<CnPgExtDbaClusterNode> CnPgExtDbaFetchClusterNodes(
    const ConnectionProfile &profile,
    int limit = 200,
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

QVector<CnPgExtDbaReplicationEntry> CnPgExtDbaFetchReplication(
    const ConnectionProfile &profile,
    int limit = 100,
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

QVector<CnPgExtDbaReplicationSlot> CnPgExtDbaFetchReplicationSlots(
    const ConnectionProfile &profile,
    int limit = 100,
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

QVector<CnPgExtDbaDoltLogEntry> CnPgExtDbaFetchDoltLog(
    const ConnectionProfile &profile,
    int limit = 50,
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

QVector<CnPgExtDbaTablespaceInfo> CnPgExtDbaFetchTablespaces(
    const ConnectionProfile &profile,
    int limit = 100,
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

QVector<CnPgExtDbaDatabaseSizeInfo> CnPgExtDbaFetchDatabaseSizes(
    const ConnectionProfile &profile,
    int limit = 100,
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

QVector<CnPgExtDbaSkewInfo> CnPgExtDbaFetchSkew(
    const ConnectionProfile &profile,
    const QString &schemaName = {},
    const QString &tableName = {},
    int limit = 100,
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

QVector<CnPgExtDbaBloatEntry> CnPgExtDbaFetchBloat(
    const ConnectionProfile &profile,
    qint64 minDeadTuples = 0,
    const QString &schemaFilter = {},
    int limit = 100,
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

QVector<CnPgExtDbaSessionEntry> CnPgExtDbaFetchSessions(
    const ConnectionProfile &profile,
    bool activeOnly = false,
    int limit = 100,
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

QVector<CnPgExtDbaLockWaitEntry> CnPgExtDbaFetchLockWaits(
    const ConnectionProfile &profile,
    int limit = 100,
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

QVector<CnPgExtDbaPreparedXactEntry> CnPgExtDbaFetchPreparedXacts(
    const ConnectionProfile &profile,
    int limit = 100,
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

QVector<CnPgExtDbaParamEntry> CnPgExtDbaFetchKeyParams(
    const ConnectionProfile &profile,
    int limit = 100,
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

QueryResult CnPgExtDbaExecuteSql(
    const ConnectionProfile &profile,
    const QString &sql,
    const Cancellation &cancel = {},
    QueryLimits limits = QueryLimits{200, 4 * 1024 * 1024, 32768});

} // namespace quesail
