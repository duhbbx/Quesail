// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/cancellation.hpp"
#include "quesail/types.hpp"

#include <QString>
#include <QVector>

namespace quesail {

// ---------------------------------------------------------------------------
// Engine Family Helpers
// ---------------------------------------------------------------------------

enum class TrinoDbaEngine {
    Trino,
    PrestoSql,
    Dremio
};

TrinoDbaEngine resolveTrinoDbaEngine(DatabaseKind kind);
QString formatTrinoDbaEngineLabel(TrinoDbaEngine engine);

// ---------------------------------------------------------------------------
// Identifier, Literal & Parameter Validation / Quoting
// ---------------------------------------------------------------------------

QString quoteTrinoDbaIdentifier(const QString &identifier, const QString &label = {});
QString quoteTrinoDbaTableRef(const QString &tableRef);
QString quoteTrinoDbaLiteral(const QString &value,
                             const QString &label = {},
                             bool allowNewlines = false);
QString validateTrinoDbaQueryId(const QString &queryId);
QString validateTrinoDbaSessionKey(const QString &key);
QString formatTrinoDbaSessionValue(const QString &rawValue);

// ---------------------------------------------------------------------------
// 1. Worker Nodes, Tasks & Memory Pools
// ---------------------------------------------------------------------------

struct TrinoDbaNodeInfo {
    QString nodeId;
    QString httpUri;
    QString nodeVersion;
    bool coordinator = false;
    QString state;
    QString role;
    qint64 maxDirectMemory = 0;
    int availableCores = 0;
};

struct TrinoDbaTaskInfo {
    QString nodeId;
    QString taskId;
    QString stageId;
    QString state;
    qint64 splits = 0;
    qint64 queuedDrivers = 0;
    qint64 runningDrivers = 0;
    qint64 completedDrivers = 0;
    qint64 rawInputRows = 0;
    qint64 rawInputBytes = 0;
    qint64 outputRows = 0;
    qint64 outputBytes = 0;
    QString memorySummary;
};

QString buildTrinoDbaNodesSql(TrinoDbaEngine engine = TrinoDbaEngine::Trino,
                              int limit = 200);
QVector<TrinoDbaNodeInfo> parseTrinoDbaNodes(const QueryResult &result);

QString buildTrinoDbaTasksSql(TrinoDbaEngine engine = TrinoDbaEngine::Trino,
                              const QString &stateFilter = {},
                              int limit = 100);
QVector<TrinoDbaTaskInfo> parseTrinoDbaTasks(const QueryResult &result);

// ---------------------------------------------------------------------------
// 2. Active Queries & Cancellation / Kill
// ---------------------------------------------------------------------------

struct TrinoDbaQueryInfo {
    QString queryId;
    QString state;
    QString user;
    QString source;
    QString resourceGroupId;
    qint64 queuedTimeMs = 0;
    qint64 analysisTimeMs = 0;
    qint64 planningTimeMs = 0;
    QString created;
    QString started;
    QString lastHeartbeat;
    QString endTime;
    QString errorType;
    QString errorCode;
    qint64 memoryAllocated = 0;
    QString query;
};

QString buildTrinoDbaQueriesSql(TrinoDbaEngine engine = TrinoDbaEngine::Trino,
                                const QString &stateFilter = {},
                                const QString &userFilter = {},
                                int limit = 100);
QVector<TrinoDbaQueryInfo> parseTrinoDbaQueries(const QueryResult &result);

QString buildTrinoDbaKillQuerySql(const QString &queryId,
                                  const QString &reason = {},
                                  TrinoDbaEngine engine = TrinoDbaEngine::Trino);

// ---------------------------------------------------------------------------
// 3. Catalogs, Connectors & Session Properties
// ---------------------------------------------------------------------------

struct TrinoDbaCatalogInfo {
    QString catalogName;
    QString connectorId;
    QString connectorName;
    QString schemaName;
    QString schemaOwner;
};

struct TrinoDbaSessionPropInfo {
    QString name;
    QString value;
    QString defaultValue;
    QString type;
    QString description;
};

QString buildTrinoDbaShowCatalogsSql(TrinoDbaEngine engine = TrinoDbaEngine::Trino);
QString buildTrinoDbaCatalogMetadataSql(TrinoDbaEngine engine = TrinoDbaEngine::Trino,
                                        int limit = 200);
QVector<TrinoDbaCatalogInfo> parseTrinoDbaCatalogs(const QueryResult &result);

QString buildTrinoDbaShowSessionSql(const QString &patternFilter = {});
QVector<TrinoDbaSessionPropInfo> parseTrinoDbaSessionProps(const QueryResult &result);

QString buildTrinoDbaSetSessionSql(const QString &key, const QString &rawValue);

// ---------------------------------------------------------------------------
// 4. Execution Plans, Statistics & Dremio Reflections
// ---------------------------------------------------------------------------

struct TrinoDbaReflectionInfo {
    QString reflectionId;
    QString name;
    QString datasetName;
    QString type;
    QString status;
    qint64 numFailures = 0;
    qint64 totalSizeBytes = 0;
    QString lastRefreshFromPds;
    QString lastSuccessfulRefresh;
};

QString buildTrinoDbaExplainSql(const QString &sql,
                                const QString &explainType = QStringLiteral("DISTRIBUTED"),
                                const QString &format = {});
QString buildTrinoDbaAnalyzeTableSql(const QString &tableRef);
QString buildTrinoDbaReflectionsSql(const QString &datasetFilter = {},
                                    int limit = 200);
QVector<TrinoDbaReflectionInfo> parseTrinoDbaReflections(const QueryResult &result);
QString buildTrinoDbaRefreshReflectionsSql(const QString &tableRef);

// ---------------------------------------------------------------------------
// 5. Bounded Live Query Helpers
// ---------------------------------------------------------------------------

QueryResult executeTrinoDbaSql(
    const ConnectionProfile &profile,
    const QString &sql,
    const Cancellation &cancel = {},
    QueryLimits limits = QueryLimits{200, 4 * 1024 * 1024, 32768});

QVector<TrinoDbaNodeInfo> fetchTrinoDbaNodes(
    const ConnectionProfile &profile,
    int limit = 200,
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

QVector<TrinoDbaTaskInfo> fetchTrinoDbaTasks(
    const ConnectionProfile &profile,
    const QString &stateFilter = {},
    int limit = 100,
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

QVector<TrinoDbaQueryInfo> fetchTrinoDbaQueries(
    const ConnectionProfile &profile,
    const QString &stateFilter = {},
    const QString &userFilter = {},
    int limit = 100,
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

QVector<TrinoDbaCatalogInfo> fetchTrinoDbaCatalogs(
    const ConnectionProfile &profile,
    int limit = 200,
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

QVector<TrinoDbaSessionPropInfo> fetchTrinoDbaSessionProps(
    const ConnectionProfile &profile,
    const QString &patternFilter = {},
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

QVector<TrinoDbaReflectionInfo> fetchTrinoDbaReflections(
    const ConnectionProfile &profile,
    const QString &datasetFilter = {},
    int limit = 200,
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

} // namespace quesail
