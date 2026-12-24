// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/cancellation.hpp"
#include "quesail/types.hpp"
#include <QString>
#include <QVector>

namespace quesail {

struct OracleCdbInfo {
    bool isCdb = false;
    QString name;
    QString openMode;
};

struct OraclePdbEntry {
    int conId = 0;
    QString name;
    QString openMode;
    QString restricted;
    qint64 totalSizeMb = 0;
    QString recoveryStatus;
};

enum class OraclePdbAction {
    OpenReadWrite,
    OpenReadOnly,
    CloseImmediate,
    SaveState,
    DiscardState
};

struct OracleDbLinkEntry {
    QString owner;
    QString name;
    QString username;
    QString host;
    QString created;
};

struct OracleDirectoryEntry {
    QString owner;
    QString name;
    QString path;
};

struct OracleMviewLogEntry {
    QString logOwner;
    QString master;
    QString logTable;
    QString rowIds;
    QString primaryKey;
    QString filterColumns;
};

struct OracleRecycleBinEntry {
    QString objectName;
    QString originalName;
    QString type;
    QString operation;
    QString dropTime;
    QString canUndrop;
    qint64 spaceBlocks = 0;
};

struct OracleTopSqlEntry {
    QString sqlId;
    int childNumber = 0;
    qint64 executions = 0;
    double elapsedMs = 0.0;
    double cpuMs = 0.0;
    qint64 bufferGets = 0;
    qint64 diskReads = 0;
    QString parsingSchema;
    QString sqlText;
};

struct OracleDataPumpOptions {
    bool isImport = false;
    QString directory;
    QString dumpFile;
    QString logFile;
    QString schemas;
    QString tables;
    QString remapSchema;
    QString tableExistsAction;
    int parallel = 2;
    bool compressionAll = true;
    QString connectIdentifier;
    QString username;
};

// 1. CDB / PDB Multitenant Management
QString buildOracleCdbCheckSql();
QString buildOraclePdbsSql();
OracleCdbInfo parseOracleCdbCheck(const QueryResult &result);
QVector<OraclePdbEntry> parseOraclePdbs(const QueryResult &result);
QString buildOracleSetContainerSql(const QString &pdbName);
QString buildOraclePdbActionSql(const QString &pdbName, OraclePdbAction action);

// 2. Enterprise Catalog Objects (DB Links, Directories, Materialized View Logs)
QString buildOracleDbLinksSql(const QString &ownerSchema = {});
QVector<OracleDbLinkEntry> parseOracleDbLinks(const QueryResult &result);
QString buildOracleCreateDbLinkSql(const QString &name,
                                   const QString &username,
                                   const QString &connectString,
                                   bool isPublic = false);
QString buildOracleDropDbLinkSql(const QString &name, bool isPublic = false);

QString buildOracleDirectoriesSql(const QString &ownerSchema = {});
QVector<OracleDirectoryEntry> parseOracleDirectories(const QueryResult &result);
QString buildOracleCreateDirectorySql(const QString &name, const QString &osPath);
QString buildOracleDropDirectorySql(const QString &name);

QString buildOracleMviewLogsSql(const QString &ownerSchema = {});
QVector<OracleMviewLogEntry> parseOracleMviewLogs(const QueryResult &result);

// 3. Recycle Bin Flashback Management
QString buildOracleRecycleBinSql();
QVector<OracleRecycleBinEntry> parseOracleRecycleBin(const QueryResult &result);
QString buildOracleFlashbackDropSql(const QString &objectName, const QString &renameTo = {});
QString buildOraclePurgeObjectSql(const QString &objectName,
                                  const QString &objectType = QStringLiteral("TABLE"));
QString buildOraclePurgeRecycleBinSql(bool dbaRecycleBin = false);

// 4. Top SQL Diagnostics & Data Pump (expdp / impdp)
QString buildOracleTopSqlQuery(int limit = 50, const QString &sortBy = QStringLiteral("elapsed"));
QVector<OracleTopSqlEntry> parseOracleTopSql(const QueryResult &result);
QString buildOracleDisplayCursorSql(const QString &sqlId,
                                    int childNumber = 0,
                                    const QString &format = QStringLiteral("ALLSTATS LAST"));
QString buildOracleDataPumpParFile(const OracleDataPumpOptions &opt);
QString buildOracleDataPumpCommand(const OracleDataPumpOptions &opt, const QString &parFilePath);

// 5. Bounded Live Fetch Helpers
OracleCdbInfo fetchOracleCdbInfo(const ConnectionProfile &profile, const Cancellation &cancel = {});
QVector<OraclePdbEntry> fetchOraclePdbs(const ConnectionProfile &profile,
                                        const Cancellation &cancel = {});
QVector<OracleDbLinkEntry> fetchOracleDbLinks(const ConnectionProfile &profile,
                                              const QString &ownerSchema = {},
                                              const Cancellation &cancel = {});
QVector<OracleDirectoryEntry> fetchOracleDirectories(const ConnectionProfile &profile,
                                                     const QString &ownerSchema = {},
                                                     const Cancellation &cancel = {});
QVector<OracleMviewLogEntry> fetchOracleMviewLogs(const ConnectionProfile &profile,
                                                  const QString &ownerSchema = {},
                                                  const Cancellation &cancel = {});
QVector<OracleRecycleBinEntry> fetchOracleRecycleBin(const ConnectionProfile &profile,
                                                     const Cancellation &cancel = {});
QVector<OracleTopSqlEntry> fetchOracleTopSql(const ConnectionProfile &profile,
                                             int limit = 50,
                                             const QString &sortBy = QStringLiteral("elapsed"),
                                             const Cancellation &cancel = {});
QString fetchOracleDisplayCursor(const ConnectionProfile &profile,
                                 const QString &sqlId,
                                 int childNumber = 0,
                                 const QString &format = QStringLiteral("ALLSTATS LAST"),
                                 const Cancellation &cancel = {});
QueryResult executeOracleDbaSql(const ConnectionProfile &profile,
                                const QString &sql,
                                const Cancellation &cancel = {});

} // namespace quesail
