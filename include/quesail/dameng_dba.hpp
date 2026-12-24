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

enum class DamengSecurityRole {
    Unknown,
    SysDba,
    SysSso,
    SysAuditor,
    NormalUser
};

struct DamengUserSecurityEntry {
    QString username;
    QString accountStatus;
    QString defaultTablespace;
    QString profileName;
    QString rolesSummary;
    int failedLoginAttempts = 0;
    int passwordLifeTime = 0;
};

struct DamengProfilePolicy {
    QString name;
    int failedLoginAttempts = 5;
    int passwordLifeTime = 90;
    int passwordReuseTime = 30;
    int passwordLockTime = 1;
    int sessionPerUser = 0;
};

struct DamengDbLinkEntry {
    QString owner;
    QString name;
    QString username;
    QString host;
    QString created;
};

struct DamengDirectoryEntry {
    QString owner;
    QString name;
    QString path;
};

struct DamengExternalTableEntry {
    QString owner;
    QString tableName;
    QString typeName;
    QString location;
    QString defaultDirectory;
};

struct DamengBackupOptions {
    QString backupSetDir;
    bool full = true;
    QString baseBackupSetDir;
    int compressLevel = 1;
    int parallel = 2;
    bool withArchiveLog = true;
    bool verifyCheck = true;
};

struct DamengLogicalExportOptions {
    QString host;
    int port = 5236;
    QString user;
    QString directory;
    QString dumpFile;
    QString logFile;
    QString schemas;
    QString tables;
    bool withData = true;
    bool parallel = false;
    int parallelThreads = 2;
};

struct DamengClusterNodeStatus {
    QString instanceName;
    QString status;
    QString mode;
    QString hostName;
    QString archStatus;
    QString rlogLsn;
};

struct DamengTrxWaitEntry {
    QString waitingTrxId;
    QString blockingTrxId;
    QString waitingSession;
    QString blockingSession;
    qint64 waitTimeMs = 0;
    QString sqlText;
};

struct DamengSlowSqlEntry {
    QString sessionId;
    QString sqlText;
    qint64 execTimeMs = 0;
    qint64 logicalReads = 0;
    QString startTime;
};

struct DamengServerStatus {
    DamengSecurityRole role = DamengSecurityRole::Unknown;
    QString archiveMode;
    QString databaseStatus;
    QStringList sessionRoles;
};

// 1. Three-Way Privilege Separation & Security Policies
QString damengSecurityRoleLabel(DamengSecurityRole role);
DamengSecurityRole classifyDamengSecurityRole(const QString &username, const QStringList &grantedRoles);
QString buildDamengSessionRolesSql();
QString buildDamengUsersSecuritySql();
QVector<DamengUserSecurityEntry> parseDamengUsersSecurity(const QueryResult &result);
QString buildDamengProfilesSql();
QString buildDamengCreateProfileSql(const DamengProfilePolicy &policy);
QString buildDamengAlterUserLimitSql(const QString &username, const DamengProfilePolicy &policy);

// 2. DM8 Enterprise Objects (DB Links, Directories, External Tables)
QString buildDamengDbLinksSql(const QString &ownerSchema = {});
QVector<DamengDbLinkEntry> parseDamengDbLinks(const QueryResult &result);
QString buildDamengCreateDbLinkSql(const QString &name,
                                   const QString &username,
                                   const QString &host,
                                   bool isPublic = false);
QString buildDamengDropDbLinkSql(const QString &name, bool isPublic = false);
QString buildDamengDirectoriesSql();
QVector<DamengDirectoryEntry> parseDamengDirectories(const QueryResult &result);
QString buildDamengCreateDirectorySql(const QString &name, const QString &osPath);
QString buildDamengDropDirectorySql(const QString &name);
QString buildDamengExternalTablesSql(const QString &ownerSchema = {});
QVector<DamengExternalTableEntry> parseDamengExternalTables(const QueryResult &result);

// 3. Online Hot Backup & dexp/dimp Command Wizard
QString buildDamengArchiveModeSql();
QString buildDamengHotBackupSql(const DamengBackupOptions &opt);
QString buildDamengDexpCommand(const DamengLogicalExportOptions &opt);
QString buildDamengDimpCommand(const DamengLogicalExportOptions &opt);

// 4. DMDataWatch Cluster, V$TRXWAIT Lock Chain & V$SQL_HISTORY
QString buildDamengClusterStatusSql();
QVector<DamengClusterNodeStatus> parseDamengClusterStatus(const QueryResult &result);
QString buildDamengTrxWaitSql();
QVector<DamengTrxWaitEntry> parseDamengTrxWait(const QueryResult &result);
QString buildDamengSqlHistorySql(int limit = 50, qint64 minTimeMs = 100);
QVector<DamengSlowSqlEntry> parseDamengSqlHistory(const QueryResult &result);

// 5. Bounded live fetch & execution helpers
DamengServerStatus fetchDamengServerStatus(const ConnectionProfile &profile,
                                           const Cancellation &cancel = {});
QVector<DamengUserSecurityEntry> fetchDamengUsersSecurity(const ConnectionProfile &profile,
                                                          const Cancellation &cancel = {});
QVector<DamengDbLinkEntry> fetchDamengDbLinks(const ConnectionProfile &profile,
                                              const QString &ownerSchema = {},
                                              const Cancellation &cancel = {});
QVector<DamengDirectoryEntry> fetchDamengDirectories(const ConnectionProfile &profile,
                                                     const Cancellation &cancel = {});
QVector<DamengExternalTableEntry> fetchDamengExternalTables(const ConnectionProfile &profile,
                                                            const QString &ownerSchema = {},
                                                            const Cancellation &cancel = {});
QVector<DamengClusterNodeStatus> fetchDamengClusterStatus(const ConnectionProfile &profile,
                                                          const Cancellation &cancel = {});
QVector<DamengTrxWaitEntry> fetchDamengTrxWaits(const ConnectionProfile &profile,
                                                const Cancellation &cancel = {});
QVector<DamengSlowSqlEntry> fetchDamengSqlHistory(const ConnectionProfile &profile,
                                                  int limit = 50,
                                                  qint64 minTimeMs = 100,
                                                  const Cancellation &cancel = {});
QueryResult executeDamengDbaSql(const ConnectionProfile &profile,
                                const QString &sql,
                                const Cancellation &cancel = {});

} // namespace quesail
