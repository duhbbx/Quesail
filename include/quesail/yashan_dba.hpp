// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/cancellation.hpp"
#include "quesail/types.hpp"

#include <QString>
#include <QStringList>
#include <QVector>
#include <QtGlobal>

namespace quesail {

// ---------------------------------------------------------------------------
// Capability, Identifier, Literal & CLI Redaction Helpers
// ---------------------------------------------------------------------------

bool YashanDbaSupports(DatabaseKind kind);
QString YashanDbaQuoteIdentifier(const QString &identifier, const QString &label = {});
QString YashanDbaQuoteLiteral(const QString &value, const QString &label = {}, bool allowNewlines = false);
bool YashanDbaValidateSizeSpec(const QString &spec, QString *normalizedOut = nullptr);
QString YashanDbaRedactCliSecrets(const QString &command);

// ---------------------------------------------------------------------------
// 1. Instance, Primary/Standby & YAC Cluster
// ---------------------------------------------------------------------------

struct YashanDbaInstanceInfo {
    QString instanceName;
    QString hostName;
    QString version;
    QString startupTime;
    QString status;
    QString databaseStatus;
    QString instanceRole;
    QString archiver;
};

struct YashanDbaDatabaseInfo {
    QString name;
    QString dbid;
    QString openMode;
    QString databaseRole;
    QString protectionMode;
    QString protectionLevel;
    QString switchoverStatus;
    QString logMode;
    QString created;
};

struct YashanDbaArchiveDestInfo {
    qint64 destId = 0;
    QString destName;
    QString status;
    QString target;
    QString destination;
    qint64 appliedSeq = 0;
    QString syncStatus;
    QString error;
};

struct YashanDbaYacNodeInfo {
    qint64 instId = 0;
    QString instanceName;
    QString hostName;
    QString nodeRole;
    QString status;
    QString votingStatus;
    QString joinTime;
};

QString YashanDbaBuildInstanceStatusSql();
QString YashanDbaBuildDatabaseStatusSql();
QString YashanDbaBuildArchiveDestSql();
QString YashanDbaBuildYacMembersSql();
QString YashanDbaBuildYacClusterViewSql();
QString YashanDbaBuildRoleCheckSql();
QString YashanDbaBuildSwitchoverPreviewSql(bool toPrimary, bool verifyOnly = false);

QVector<YashanDbaInstanceInfo> YashanDbaParseInstanceInfo(const QueryResult &result);
QVector<YashanDbaDatabaseInfo> YashanDbaParseDatabaseInfo(const QueryResult &result);
QVector<YashanDbaArchiveDestInfo> YashanDbaParseArchiveDests(const QueryResult &result);
QVector<YashanDbaYacNodeInfo> YashanDbaParseYacNodes(const QueryResult &result);

// ---------------------------------------------------------------------------
// 2. Tablespaces, Datafiles & Archive Log Management
// ---------------------------------------------------------------------------

struct YashanDbaTablespaceInfo {
    QString name;
    QString contents;
    QString status;
    qint64 blockSize = 0;
    qint64 totalBytes = 0;
    qint64 usedBytes = 0;
    qint64 freeBytes = 0;
    QString autoExtend;
    QString extentManagement;
};

struct YashanDbaDatafileInfo {
    qint64 fileId = 0;
    QString tablespaceName;
    QString fileName;
    QString status;
    qint64 bytes = 0;
    qint64 maxBytes = 0;
    QString autoExtensible;
    qint64 incrementBy = 0;
};

struct YashanDbaArchivedLogInfo {
    qint64 sequence = 0;
    qint64 threadId = 0;
    qint64 destId = 0;
    QString name;
    QString firstTime;
    QString nextTime;
    QString applied;
    QString deleted;
    qint64 blocks = 0;
    qint64 blockSize = 0;
};

struct YashanDbaCreateTablespaceOptions {
    QString name;
    QString datafilePath;
    QString sizeSpec = QStringLiteral("256M");
    bool autoExtend = true;
    QString nextSizeSpec = QStringLiteral("64M");
    QString maxSizeSpec = QStringLiteral("UNLIMITED");
    bool temporary = false;
    QString extentManagement = QStringLiteral("LOCAL");
    QString uniformSizeSpec;
};

struct YashanDbaAddDatafileOptions {
    QString tablespaceName;
    QString datafilePath;
    QString sizeSpec = QStringLiteral("256M");
    bool autoExtend = true;
    QString nextSizeSpec = QStringLiteral("64M");
    QString maxSizeSpec = QStringLiteral("UNLIMITED");
};

struct YashanDbaResizeDatafileOptions {
    QString datafilePath;
    QString newSizeSpec;
};

QString YashanDbaBuildTablespacesSql();
QString YashanDbaBuildDatafilesSql(const QString &tablespace = {});
QString YashanDbaBuildArchivedLogsSql(int limit = 200);
QString YashanDbaBuildCreateTablespaceSql(const YashanDbaCreateTablespaceOptions &options);
QString YashanDbaBuildAddDatafileSql(const YashanDbaAddDatafileOptions &options);
QString YashanDbaBuildResizeDatafileSql(const YashanDbaResizeDatafileOptions &options);
QString YashanDbaBuildSwitchLogfileSql();
QString YashanDbaBuildCheckpointSql();
QString YashanDbaBuildPurgeArchivelogSql(const QString &beforeTime);

QVector<YashanDbaTablespaceInfo> YashanDbaParseTablespaces(const QueryResult &result);
QVector<YashanDbaDatafileInfo> YashanDbaParseDatafiles(const QueryResult &result);
QVector<YashanDbaArchivedLogInfo> YashanDbaParseArchivedLogs(const QueryResult &result);

// ---------------------------------------------------------------------------
// 3. Session Lock Waits, Slow SQL & Safe Kill
// ---------------------------------------------------------------------------

struct YashanDbaSessionInfo {
    qint64 sid = 0;
    qint64 serial = 0;
    QString username;
    QString status;
    QString machine;
    QString program;
    QString sqlId;
    QString event;
    qint64 blockingSession = 0;
    qint64 secondsInWait = 0;
    QString logonTime;
};

struct YashanDbaLockWaitInfo {
    qint64 waitingSid = 0;
    qint64 waitingSerial = 0;
    QString waitingUser;
    qint64 blockingSid = 0;
    qint64 blockingSerial = 0;
    QString blockingUser;
    QString lockType;
    QString lockMode;
    QString requestMode;
    QString objectName;
    qint64 waitSeconds = 0;
    QString sqlText;
};

struct YashanDbaSlowSqlInfo {
    QString sqlId;
    QString parsingSchema;
    qint64 executions = 0;
    qint64 elapsedMs = 0;
    qint64 cpuMs = 0;
    qint64 bufferGets = 0;
    qint64 diskReads = 0;
    qint64 rowsProcessed = 0;
    QString lastActiveTime;
    QString sqlText;
};

QString YashanDbaBuildSessionsSql(bool activeOnly = true, int limit = 200);
QString YashanDbaBuildLockWaitsSql(int limit = 200);
QString YashanDbaBuildSlowSqlAreaSql(qint64 minElapsedMs = 500, int limit = 100);
QString YashanDbaBuildSqlDetailSql(const QString &sqlId);
QString YashanDbaBuildKillSessionSql(qint64 sid, qint64 serial, bool immediate = true);

QVector<YashanDbaSessionInfo> YashanDbaParseSessions(const QueryResult &result);
QVector<YashanDbaLockWaitInfo> YashanDbaParseLockWaits(const QueryResult &result);
QVector<YashanDbaSlowSqlInfo> YashanDbaParseSlowSql(const QueryResult &result);

// ---------------------------------------------------------------------------
// 4. Hot Backup, Recovery & yasrman Wizard
// ---------------------------------------------------------------------------

enum class YashanDbaYasrmanAction {
    FullBackup,
    IncrementalBackup,
    ArchivelogBackup,
    ValidateBackup,
    RestoreDatabase,
    RecoverDatabase,
    PurgeArchivelog
};

struct YashanDbaYasrmanOptions {
    YashanDbaYasrmanAction action = YashanDbaYasrmanAction::FullBackup;
    QString host;
    int port = 1688;
    QString user;
    QString catalogPath;
    QString backupPath;
    QString tag;
    int incrementalLevel = 1; // 0 or 1
    int parallel = 4;
    QString compression; // "", "LZ4", "ZSTD", "GZIP"
    int retentionDays = 7;
    QString untilTime; // optional PITR timestamp (YYYY-MM-DD HH:MM:SS)
    bool includePasswordPlaceholder = true;
    bool deleteInputArchivelog = false;
};

struct YashanDbaRpoCheckItem {
    QString category;
    QString checkName;
    QString status; // "PASS", "WARN", "FAIL"
    QString detail;
};

QString YashanDbaYasrmanActionLabel(YashanDbaYasrmanAction action);
QString YashanDbaBuildYasrmanCommand(const YashanDbaYasrmanOptions &options);
QVector<YashanDbaRpoCheckItem> YashanDbaEvaluateRpoChecklist(
    const YashanDbaDatabaseInfo &dbInfo,
    const QVector<YashanDbaArchiveDestInfo> &dests,
    const QVector<YashanDbaArchivedLogInfo> &logs,
    int retentionDays = 7);

// ---------------------------------------------------------------------------
// 5. Bounded Live Query Execution
// ---------------------------------------------------------------------------

QueryResult YashanDbaExecuteSql(
    const ConnectionProfile &profile,
    const QString &sql,
    const Cancellation &cancel = {},
    QueryLimits limits = QueryLimits{200, 4 * 1024 * 1024, 32768});

} // namespace quesail
