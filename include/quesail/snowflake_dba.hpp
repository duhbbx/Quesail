// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/cancellation.hpp"
#include "quesail/types.hpp"

#include <QString>
#include <QVector>

namespace quesail {

// ---------------------------------------------------------------------------
// Identifier, Literal & Parameter Validation / Quoting
// ---------------------------------------------------------------------------

QString quoteSnowflakeDbaIdentifier(const QString &identifier, const QString &label = {});
QString quoteSnowflakeDbaQualifiedName(const QString &database,
                                       const QString &schema,
                                       const QString &objectName,
                                       const QString &objectLabel = {});
QString quoteSnowflakeDbaLiteral(const QString &value,
                                 const QString &label = {},
                                 bool allowNewlines = false);
QString quoteSnowflakeDbaQueryId(const QString &queryId);
QString quoteSnowflakeDbaWarehouseSize(const QString &size);

// ---------------------------------------------------------------------------
// 1. Warehouse & Compute Metering
// ---------------------------------------------------------------------------

struct SnowflakeDbaWarehouseInfo {
    QString name;
    QString state;
    QString type;
    QString size;
    int minClusterCount = 0;
    int maxClusterCount = 0;
    int startedClusters = 0;
    int running = 0;
    int queued = 0;
    bool isDefault = false;
    bool isCurrent = false;
    qint64 autoSuspend = 0;
    bool autoResume = false;
    double available = 0.0;
    double provisioning = 0.0;
    double quiescing = 0.0;
    QString owner;
    QString comment;
};

struct SnowflakeDbaMeteringEntry {
    QString startTime;
    QString endTime;
    QString warehouseName;
    double creditsUsed = 0.0;
    double creditsUsedCompute = 0.0;
    double creditsUsedCloudServices = 0.0;
};

QString buildSnowflakeDbaShowWarehousesSql(const QString &likePattern = {});
QVector<SnowflakeDbaWarehouseInfo> parseSnowflakeDbaWarehouses(const QueryResult &result);

QString buildSnowflakeDbaMeteringHistorySql(const QString &warehouseName = {},
                                            int days = 7,
                                            int limit = 200);
QVector<SnowflakeDbaMeteringEntry> parseSnowflakeDbaMeteringHistory(const QueryResult &result);

QString buildSnowflakeDbaAlterWarehouseSql(const QString &warehouseName,
                                           const QString &action,
                                           const QString &warehouseSize = {},
                                           bool ifExists = false);

// ---------------------------------------------------------------------------
// 2. Query History & Slow SQL
// ---------------------------------------------------------------------------

struct SnowflakeDbaQueryHistoryEntry {
    QString queryId;
    QString queryText;
    QString databaseName;
    QString schemaName;
    QString warehouseName;
    QString warehouseSize;
    QString userName;
    QString roleName;
    QString executionStatus;
    QString errorCode;
    QString errorMessage;
    QString startTime;
    QString endTime;
    qint64 totalElapsedMs = 0;
    qint64 bytesScanned = 0;
    qint64 rowsProduced = 0;
    double creditsUsedCloudServices = 0.0;
};

QString buildSnowflakeDbaQueryHistorySql(const QString &warehouseName = {},
                                         const QString &userName = {},
                                         double minElapsedMs = 0.0,
                                         int hoursBack = 24,
                                         int limit = 100);
QVector<SnowflakeDbaQueryHistoryEntry> parseSnowflakeDbaQueryHistory(const QueryResult &result);

QString buildSnowflakeDbaCancelQuerySql(const QString &queryId);

// ---------------------------------------------------------------------------
// 3. Time Travel, Undrop & Zero-Copy Clone
// ---------------------------------------------------------------------------

QString buildSnowflakeDbaTimeTravelClause(const QString &mode, const QString &value);

QString buildSnowflakeDbaTimeTravelSelectSql(const QString &database,
                                             const QString &schema,
                                             const QString &tableName,
                                             const QString &mode,
                                             const QString &value,
                                             int limit = 100);

QString buildSnowflakeDbaUndropSql(const QString &objectType,
                                   const QString &database,
                                   const QString &schema,
                                   const QString &objectName);

QString buildSnowflakeDbaCloneSql(const QString &objectType,
                                  const QString &targetDatabase,
                                  const QString &targetSchema,
                                  const QString &targetName,
                                  const QString &sourceDatabase,
                                  const QString &sourceSchema,
                                  const QString &sourceName,
                                  const QString &timeTravelMode = {},
                                  const QString &timeTravelValue = {});

// ---------------------------------------------------------------------------
// 4. Stage / Snowpipe / Task
// ---------------------------------------------------------------------------

struct SnowflakeDbaStageInfo {
    QString name;
    QString databaseName;
    QString schemaName;
    QString url;
    QString owner;
    QString type;
    QString cloud;
    QString region;
    QString storageIntegration;
    QString comment;
};

struct SnowflakeDbaPipeInfo {
    QString name;
    QString databaseName;
    QString schemaName;
    QString owner;
    QString definition;
    QString notificationChannel;
    QString comment;
    QString createdOn;
};

struct SnowflakeDbaTaskInfo {
    QString name;
    QString databaseName;
    QString schemaName;
    QString owner;
    QString warehouse;
    QString schedule;
    QString state;
    QString predecessors;
    QString definition;
    QString comment;
    QString createdOn;
};

QString buildSnowflakeDbaShowStagesSql(const QString &database = {},
                                       const QString &schema = {});
QVector<SnowflakeDbaStageInfo> parseSnowflakeDbaStages(const QueryResult &result);

QString buildSnowflakeDbaShowPipesSql(const QString &database = {},
                                      const QString &schema = {});
QVector<SnowflakeDbaPipeInfo> parseSnowflakeDbaPipes(const QueryResult &result);

QString buildSnowflakeDbaShowTasksSql(const QString &database = {},
                                      const QString &schema = {});
QVector<SnowflakeDbaTaskInfo> parseSnowflakeDbaTasks(const QueryResult &result);

QString buildSnowflakeDbaAlterTaskSql(const QString &database,
                                      const QString &schema,
                                      const QString &taskName,
                                      const QString &action);

// ---------------------------------------------------------------------------
// 5. Bounded Live Query Helpers
// ---------------------------------------------------------------------------

QueryResult executeSnowflakeDbaSql(
    const ConnectionProfile &profile,
    const QString &sql,
    const Cancellation &cancel = {},
    QueryLimits limits = QueryLimits{200, 4 * 1024 * 1024, 32768});

QVector<SnowflakeDbaWarehouseInfo> fetchSnowflakeDbaWarehouses(
    const ConnectionProfile &profile,
    const QString &likePattern = {},
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

QVector<SnowflakeDbaMeteringEntry> fetchSnowflakeDbaMeteringHistory(
    const ConnectionProfile &profile,
    const QString &warehouseName = {},
    int days = 7,
    int limit = 200,
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

QVector<SnowflakeDbaQueryHistoryEntry> fetchSnowflakeDbaQueryHistory(
    const ConnectionProfile &profile,
    const QString &warehouseName = {},
    const QString &userName = {},
    double minElapsedMs = 0.0,
    int hoursBack = 24,
    int limit = 100,
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

QVector<SnowflakeDbaStageInfo> fetchSnowflakeDbaStages(
    const ConnectionProfile &profile,
    const QString &database = {},
    const QString &schema = {},
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

QVector<SnowflakeDbaPipeInfo> fetchSnowflakeDbaPipes(
    const ConnectionProfile &profile,
    const QString &database = {},
    const QString &schema = {},
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

QVector<SnowflakeDbaTaskInfo> fetchSnowflakeDbaTasks(
    const ConnectionProfile &profile,
    const QString &database = {},
    const QString &schema = {},
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

} // namespace quesail
