// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/cancellation.hpp"
#include "quesail/types.hpp"

#include <QString>
#include <QVector>

namespace quesail {

// ---------------------------------------------------------------------------
// Identifier Validation, Quoting & Safety Guards
// ---------------------------------------------------------------------------

QString quoteSapHanaIdentifier(const QString &identifier, const QString &label = {});
bool containsSapHanaCredentialKeyword(const QString &text);
void ensureSapHanaNoCredentials(const QString &text, const QString &label);

// ---------------------------------------------------------------------------
// 1. Memory & Service Watermarks (M_SERVICE_MEMORY / M_HOST_RESOURCE_UTILIZATION / M_DATABASE)
// ---------------------------------------------------------------------------

struct SapHanaServiceMemoryInfo {
    QString host;
    int port = 0;
    QString serviceName;
    qint64 effectiveAllocationLimit = 0;
    qint64 allocationLimit = 0;
    qint64 totalMemoryUsedSize = 0;
    qint64 heapMemoryUsedSize = 0;
    qint64 sharedMemoryUsedSize = 0;
    qint64 codeSize = 0;
    qint64 stackSize = 0;
    qint64 totalMemoryUsedPeakSize = 0;
    double effectivePct = 0.0;
};

struct SapHanaHostResourceInfo {
    QString host;
    QString snapshotTime;
    qint64 usedPhysicalMemory = 0;
    qint64 freePhysicalMemory = 0;
    qint64 allocationLimit = 0;
    qint64 instanceTotalMemoryUsedSize = 0;
    double cpuPct = 0.0;
    double memPct = 0.0;
    qint64 totalDiskSize = 0;
    qint64 usedDiskSize = 0;
    double diskPct = 0.0;
    qint64 openFileCount = 0;
};

struct SapHanaDatabaseInfo {
    QString databaseName;
    QString description;
    QString activeStatus;
    QString activeStatusDetails;
    QString osUser;
    QString osGroup;
    QString restartMode;
    bool fallible = false;
};

QString buildSapHanaServiceMemorySql(int limit = 100);
QVector<SapHanaServiceMemoryInfo> parseSapHanaServiceMemory(const QueryResult &result);

QString buildSapHanaHostResourceSql(int limit = 100);
QVector<SapHanaHostResourceInfo> parseSapHanaHostResource(const QueryResult &result);

QString buildSapHanaDatabaseOverviewSql();
QVector<SapHanaDatabaseInfo> parseSapHanaDatabaseOverview(const QueryResult &result);

// ---------------------------------------------------------------------------
// 2. Column Store Tables & Delta Merge (M_CS_TABLES / M_DELTA_MERGE_STATISTICS)
// ---------------------------------------------------------------------------

struct SapHanaCsTableInfo {
    QString schemaName;
    QString tableName;
    QString host;
    int port = 0;
    int partId = 0;
    qint64 memorySizeInTotal = 0;
    qint64 memorySizeInMain = 0;
    qint64 memorySizeInDelta = 0;
    qint64 recordCount = 0;
    qint64 rawRecordCountInMain = 0;
    qint64 rawRecordCountInDelta = 0;
    double deltaRatioPct = 0.0;
    QString loaded;
    QString lastMergeTime;
};

struct SapHanaDeltaMergeStatInfo {
    QString schemaName;
    QString tableName;
    int partId = 0;
    QString type;
    QString motivation;
    QString startTime;
    qint64 executionTimeMs = 0;
    bool success = false;
    qint64 mergedDeltaRecords = 0;
    bool memoryMerge = false;
    QString errorDescription;
};

QString buildSapHanaCsTablesSql(const QString &schemaFilter = {},
                                const QString &tableFilter = {},
                                int limit = 100);
QVector<SapHanaCsTableInfo> parseSapHanaCsTables(const QueryResult &result);

QString buildSapHanaDeltaMergeStatsSql(const QString &schemaFilter = {},
                                       const QString &tableFilter = {},
                                       bool onlyFailures = false,
                                       int limit = 100);
QVector<SapHanaDeltaMergeStatInfo> parseSapHanaDeltaMergeStats(const QueryResult &result);

QString buildSapHanaMergeDeltaSql(const QString &schemaName,
                                  const QString &tableName,
                                  bool memoryMerge = false,
                                  bool forceMerge = false);
QString buildSapHanaUnloadTableSql(const QString &schemaName, const QString &tableName);
QString buildSapHanaLoadTableSql(const QString &schemaName, const QString &tableName);

// ---------------------------------------------------------------------------
// 3. Blocked Transactions & Expensive SQL (M_BLOCKED_TRANSACTIONS / M_EXPENSIVE_STATEMENTS)
// ---------------------------------------------------------------------------

struct SapHanaBlockedTxInfo {
    qint64 blockedConnectionId = 0;
    qint64 blockedTransactionId = 0;
    qint64 blockedUpdateTransactionId = 0;
    QString blockedHost;
    int blockedPort = 0;
    qint64 lockOwnerConnectionId = 0;
    qint64 lockOwnerTransactionId = 0;
    qint64 lockOwnerUpdateTransactionId = 0;
    QString lockType;
    QString lockMode;
    QString waitingSchemaName;
    QString waitingObjectName;
    QString waitingRecordId;
    QString blockedTime;
    double waitSeconds = 0.0;
};

struct SapHanaExpensiveSqlInfo {
    QString statementHash;
    qint64 connectionId = 0;
    qint64 transactionId = 0;
    QString userName;
    QString schemaName;
    QString operation;
    qint64 durationMicrosec = 0;
    double durationMs = 0.0;
    qint64 memorySize = 0;
    qint64 records = 0;
    qint64 cpuTimeMicrosec = 0;
    QString startTime;
    QString statementString;
    int errorCode = 0;
};

QString buildSapHanaBlockedTransactionsSql(int limit = 100);
QVector<SapHanaBlockedTxInfo> parseSapHanaBlockedTransactions(const QueryResult &result);

QString buildSapHanaExpensiveStatementsSql(const QString &schemaFilter = {},
                                          double minDurationMs = 0.0,
                                          int limit = 50);
QVector<SapHanaExpensiveSqlInfo> parseSapHanaExpensiveStatements(const QueryResult &result);

QString buildSapHanaCancelSessionSql(qint64 connectionId);
QString buildSapHanaDisconnectSessionSql(qint64 connectionId);

// ---------------------------------------------------------------------------
// 4. Backup Catalog & Script Wizard (M_BACKUP_CATALOG)
// ---------------------------------------------------------------------------

struct SapHanaBackupCatalogInfo {
    qint64 backupId = 0;
    QString entryTypeName;
    QString backupDestinationType;
    QString stateName;
    QString sysStartTime;
    QString sysEndTime;
    qint64 sizeBytes = 0;
    QString comment;
    QString message;
};

QString buildSapHanaBackupCatalogSql(const QString &entryTypeFilter = {}, int limit = 100);
QVector<SapHanaBackupCatalogInfo> parseSapHanaBackupCatalog(const QueryResult &result);

QString buildSapHanaBackupDataSql(const QString &filePrefix,
                                  const QString &comment = {},
                                  bool asynchronous = false);
QString buildSapHanaBackupIncrementalSql(const QString &filePrefix,
                                         const QString &comment = {},
                                         bool asynchronous = false);
QString buildSapHanaSavepointSql();

// ---------------------------------------------------------------------------
// 5. Bounded Live Query Helpers
// ---------------------------------------------------------------------------

QueryResult executeSapHanaDbaSql(
    const ConnectionProfile &profile,
    const QString &sql,
    const Cancellation &cancel = {},
    QueryLimits limits = QueryLimits{200, 4 * 1024 * 1024, 32768});

QVector<SapHanaServiceMemoryInfo> fetchSapHanaServiceMemory(
    const ConnectionProfile &profile,
    int limit = 100,
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

QVector<SapHanaHostResourceInfo> fetchSapHanaHostResource(
    const ConnectionProfile &profile,
    int limit = 100,
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

QVector<SapHanaDatabaseInfo> fetchSapHanaDatabaseOverview(
    const ConnectionProfile &profile,
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

QVector<SapHanaCsTableInfo> fetchSapHanaCsTables(
    const ConnectionProfile &profile,
    const QString &schemaFilter = {},
    const QString &tableFilter = {},
    int limit = 100,
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

QVector<SapHanaDeltaMergeStatInfo> fetchSapHanaDeltaMergeStats(
    const ConnectionProfile &profile,
    const QString &schemaFilter = {},
    const QString &tableFilter = {},
    bool onlyFailures = false,
    int limit = 100,
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

QVector<SapHanaBlockedTxInfo> fetchSapHanaBlockedTransactions(
    const ConnectionProfile &profile,
    int limit = 100,
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

QVector<SapHanaExpensiveSqlInfo> fetchSapHanaExpensiveStatements(
    const ConnectionProfile &profile,
    const QString &schemaFilter = {},
    double minDurationMs = 0.0,
    int limit = 50,
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

QVector<SapHanaBackupCatalogInfo> fetchSapHanaBackupCatalog(
    const ConnectionProfile &profile,
    const QString &entryTypeFilter = {},
    int limit = 100,
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

} // namespace quesail
