// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/cancellation.hpp"
#include "quesail/types.hpp"

#include <QString>
#include <QVector>

namespace quesail {

// ---------------------------------------------------------------------------
// 1. .bak Backup & Restore
// ---------------------------------------------------------------------------

enum class SqlServerBackupType {
    Full,
    Differential,
    TransactionLog
};

struct SqlServerBackupOptions {
    QString database;
    QString backupPath;
    SqlServerBackupType type = SqlServerBackupType::Full;
    bool copyOnly = false;
    bool compression = true;
    bool checksum = true;
    bool init = false;
    int statsPercent = 10;
    QString description;
};

struct SqlServerBackupFileInfo {
    QString logicalName;
    QString physicalName;
    QString type;
    QString fileGroupName;
    qint64 sizeBytes = 0;
    qint64 maxSizeBytes = 0;
};

struct SqlServerRestoreMove {
    QString logicalName;
    QString targetPhysicalPath;
};

struct SqlServerRestoreOptions {
    QString database;
    QString backupPath;
    QVector<SqlServerRestoreMove> moves;
    bool replace = false;
    bool recovery = true;
    bool singleUser = false;
    int statsPercent = 10;
};

QString buildSqlServerBackupSql(const SqlServerBackupOptions &opt);
QString buildSqlServerRestoreHeaderOnlySql(const QString &backupPath);
QString buildSqlServerRestoreFileListOnlySql(const QString &backupPath);
QVector<SqlServerBackupFileInfo> parseSqlServerBackupFileList(const QueryResult &result);
QString buildSqlServerRestoreSql(const SqlServerRestoreOptions &opt);

// ---------------------------------------------------------------------------
// 2. Query Store Diagnostics
// ---------------------------------------------------------------------------

struct SqlServerQueryStoreEntry {
    qint64 queryId = 0;
    qint64 planId = 0;
    QString sqlText;
    qint64 countExecutions = 0;
    double avgDurationMs = 0.0;
    double avgCpuMs = 0.0;
    double avgLogicalReads = 0.0;
    bool isForcedPlan = false;
    bool hasRegression = false;
};

QString buildSqlServerQueryStoreStatusSql();
QString buildSqlServerQueryStoreTopSql(int limit = 50,
                                       const QString &sortBy = QStringLiteral("duration"));
QVector<SqlServerQueryStoreEntry> parseSqlServerQueryStoreRows(const QueryResult &result);
QString buildSqlServerForcePlanSql(qint64 queryId, qint64 planId, bool force);

// ---------------------------------------------------------------------------
// 3. Linked Servers & Extended Properties
// ---------------------------------------------------------------------------

struct SqlServerLinkedServerInfo {
    int serverId = 0;
    QString name;
    QString product;
    QString provider;
    QString dataSource;
    bool isLinked = false;
    bool isRpcOutEnabled = false;
    bool isDataAccessEnabled = false;
};

struct SqlServerExtendedProperty {
    QString schemaName;
    QString objectName;
    QString columnName;
    QString propertyName;
    QString value;
};

QString buildSqlServerLinkedServersSql();
QVector<SqlServerLinkedServerInfo> parseSqlServerLinkedServers(const QueryResult &result);
QString buildSqlServerCreateLinkedServerSql(const QString &name,
                                            const QString &product,
                                            const QString &provider,
                                            const QString &dataSource);
QString buildSqlServerDropLinkedServerSql(const QString &name, bool dropLogins = true);
QString buildSqlServerTestLinkedServerSql(const QString &name);

QString buildSqlServerExtendedPropertiesSql(const QString &schemaName,
                                            const QString &objectName = {});
QVector<SqlServerExtendedProperty> parseSqlServerExtendedProperties(const QueryResult &result);
QString buildSqlServerUpsertExtendedPropertySql(const QString &schemaName,
                                                const QString &tableName,
                                                const QString &columnName,
                                                const QString &propertyName,
                                                const QString &value,
                                                bool exists);
QString buildSqlServerDropExtendedPropertySql(const QString &schemaName,
                                              const QString &tableName,
                                              const QString &columnName,
                                              const QString &propertyName);

// ---------------------------------------------------------------------------
// 4. XML Deadlock Graph & Index Fragmentation
// ---------------------------------------------------------------------------

struct SqlServerDeadlockProcess {
    QString id;
    QString spid;
    QString loginName;
    QString hostName;
    QString waitResource;
    QString status;
    QString inputBuf;
    bool isVictim = false;
};

struct SqlServerDeadlockResource {
    QString kind;
    QString objectName;
    QString indexName;
    QString mode;
    QString ownerIds;
    QString waiterIds;
};

struct SqlServerDeadlockReport {
    QString victimId;
    QVector<SqlServerDeadlockProcess> processes;
    QVector<SqlServerDeadlockResource> resources;
    bool valid = false;
    QString error;
};

SqlServerDeadlockReport parseSqlServerDeadlockXml(const QString &xmlText);

struct SqlServerIndexFragEntry {
    QString schemaName;
    QString tableName;
    QString indexName;
    QString indexType;
    double avgFragmentationPercent = 0.0;
    qint64 pageCount = 0;
    QString recommendedAction;
};

QString buildSqlServerIndexFragSql(double minFragPercent = 10.0, qint64 minPages = 100);
QVector<SqlServerIndexFragEntry> parseSqlServerIndexFragRows(const QueryResult &result);
QString buildSqlServerIndexMaintainSql(const QString &schemaName,
                                       const QString &tableName,
                                       const QString &indexName,
                                       bool rebuild,
                                       bool online = false);
QString buildSqlServerUpdateStatisticsSql(const QString &schemaName,
                                          const QString &tableName,
                                          bool fullScan = false);

// ---------------------------------------------------------------------------
// 5. Bounded live query helpers
// ---------------------------------------------------------------------------

QVector<SqlServerBackupFileInfo> fetchSqlServerBackupFiles(
    const ConnectionProfile &profile,
    const QString &backupPath,
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

QVector<SqlServerQueryStoreEntry> fetchSqlServerQueryStore(
    const ConnectionProfile &profile,
    int limit = 50,
    const QString &sortBy = QStringLiteral("duration"),
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

QVector<SqlServerLinkedServerInfo> fetchSqlServerLinkedServers(
    const ConnectionProfile &profile,
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

QVector<SqlServerExtendedProperty> fetchSqlServerExtendedProperties(
    const ConnectionProfile &profile,
    const QString &schemaName,
    const QString &objectName = {},
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

QVector<SqlServerIndexFragEntry> fetchSqlServerIndexFragmentation(
    const ConnectionProfile &profile,
    double minFragPercent = 10.0,
    qint64 minPages = 100,
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

QueryResult executeSqlServerDbaSql(
    const ConnectionProfile &profile,
    const QString &sql,
    const Cancellation &cancel = {},
    QueryLimits limits = QueryLimits{200, 4 * 1024 * 1024, 32768});

} // namespace quesail
