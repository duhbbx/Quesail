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
// Engine Detection, Validation & SQL Quoting Helpers
// ---------------------------------------------------------------------------

bool risingWaveDbaIsMaterialize(DatabaseKind kind);
bool risingWaveDbaIsMaterialize(const ConnectionProfile &profile);

QString risingWaveDbaValidateIdentifier(const QString &name, const QString &label = {});
QString risingWaveDbaQuoteIdent(const QString &name);
QString risingWaveDbaQuoteLiteral(const QString &value);
QString risingWaveDbaQualifyName(const QString &schema, const QString &name);
QString risingWaveDbaValidateParallelism(const QString &mode, int value);

// ---------------------------------------------------------------------------
// 1. Streaming Catalog Browser (RisingWave rw_catalog & Materialize mz_catalog)
// ---------------------------------------------------------------------------

enum class RisingWaveCatalogKind {
    Relations,
    Sources,
    MaterializedViews,
    Sinks
};

struct RisingWaveCatalogEntry {
    qint64 id = 0;
    QString schema;
    QString name;
    QString relationType;
    QString owner;
    QString connector;
    QString format;
    QString definition;
};

QString risingWaveDbaBuildCatalogQuery(RisingWaveCatalogKind kind,
                                       bool isMaterialize = false,
                                       const QString &schemaFilter = {});
QVector<RisingWaveCatalogEntry> risingWaveDbaParseCatalogEntries(const QueryResult &result);

// ---------------------------------------------------------------------------
// 2. Streaming Lineage DAG (rw_catalog.rw_depend + Mermaid flowchart LR)
// ---------------------------------------------------------------------------

struct RisingWaveLineageEdge {
    qint64 upstreamId = 0;
    QString upstreamSchema;
    QString upstreamName;
    QString upstreamType;
    qint64 downstreamId = 0;
    QString downstreamSchema;
    QString downstreamName;
    QString downstreamType;
};

struct RisingWaveLineageNode {
    qint64 id = 0;
    QString qualifiedName;
    QString relationType;
    int inDegree = 0;
    int outDegree = 0;
    bool isRoot = false;
    bool isLeaf = false;
};

struct RisingWaveLineageGraph {
    QVector<RisingWaveLineageNode> nodes;
    QVector<RisingWaveLineageEdge> edges;
    QStringList roots;
    QStringList leaves;
    QStringList upstreamOfFocus;
    QStringList downstreamOfFocus;
    QString focusObject;
    bool hasCycle = false;
    QString summary;
};

QString risingWaveDbaBuildLineageQuery(const QString &schemaFilter = {});
RisingWaveLineageGraph parseRisingWaveLineage(const QueryResult &result,
                                              const QString &focusObject = {});
QString buildRisingWaveLineageMermaid(const RisingWaveLineageGraph &graph,
                                      const QString &focusObject = {});

// ---------------------------------------------------------------------------
// 3. Source, Sink & Materialized View SQL Wizards
// ---------------------------------------------------------------------------

struct RisingWaveSourceOptions {
    QString schema;
    QString name;
    QString connector;         // kafka | postgres-cdc | mysql-cdc | s3 | kinesis | pulsar
    QString format;            // PLAIN | UPSERT | DEBEZIUM | MAXWELL | CANAL
    QString encode;            // JSON | AVRO | PROTOBUF | CSV | BYTES
    QString endpoint;          // brokers / hostname:port / service_url / s3 bucket
    QString topicOrTable;      // topic / table.name / stream / s3 path prefix
    QString databaseName;      // CDC database
    QString user;              // CDC user
    QString region;            // AWS region for s3 / kinesis
    QString groupOrSlot;       // consumer group / pg slot.name
    QString schemaRegistryUrl; // optional schema.registry
    QString columnsSpec;       // e.g. "id INT, user_id INT, ts TIMESTAMP"
    QString watermarkColumn;   // optional watermark column
    QString watermarkDelay;    // optional e.g. "5 seconds"
    bool ifNotExists = true;
    bool includeSecretPlaceholder = true;
    QString extraWithOptions;  // optional newline/comma key='value' pairs
};

struct RisingWaveSinkOptions {
    QString schema;
    QString name;
    QString fromObject;        // source MV/table/source name
    QString selectSql;         // optional custom SELECT body
    QString connector;         // kafka | jdbc | iceberg | clickhouse | elasticsearch | starrocks | blackhole
    QString endpoint;          // brokers / jdbc url / warehouse / host:port
    QString target;            // topic / table / index / catalog.db.table
    QString sinkType;          // append-only | upsert
    QString primaryKey;        // comma-separated PK columns for upsert
    QString user;
    QString databaseName;
    bool ifNotExists = true;
    bool includeSecretPlaceholder = true;
    QString extraWithOptions;
};

enum class RisingWaveWindowKind {
    None,
    Tumble,
    Hop
};

struct RisingWaveMvOptions {
    QString schema;
    QString name;
    QString sourceObject;
    QString timeColumn;
    RisingWaveWindowKind windowKind = RisingWaveWindowKind::Tumble;
    QString windowSize;        // e.g. "1 minute"
    QString slideInterval;     // HOP only, e.g. "10 seconds"
    QString groupByColumns;    // optional extra group by columns
    QString aggregations;      // e.g. "COUNT(*) AS cnt, SUM(amount) AS total_amount"
    QString whereClause;       // optional filter predicate
    bool ifNotExists = true;
};

QStringList risingWaveDbaSupportedSourceConnectors();
QString risingWaveDbaBuildCreateSourceSql(const RisingWaveSourceOptions &options);

QStringList risingWaveDbaSupportedSinkConnectors();
QString risingWaveDbaBuildCreateSinkSql(const RisingWaveSinkOptions &options);

QString risingWaveDbaBuildCreateMvSql(const RisingWaveMvOptions &options);

// ---------------------------------------------------------------------------
// 4. DBA: DDL/Backfill Jobs Monitor & Cancel
// ---------------------------------------------------------------------------

struct RisingWaveDdlJobEntry {
    qint64 ddlId = 0;
    QString ddlStatement;
    QString progress;
    QString initializedAt;
    bool isCancelled = false;
};

QString risingWaveDbaBuildShowJobsSql();
QString risingWaveDbaBuildDdlProgressQuery();
QString risingWaveDbaBuildCancelJobsSql(qint64 jobId);
QVector<RisingWaveDdlJobEntry> risingWaveDbaParseDdlJobs(const QueryResult &result);

// ---------------------------------------------------------------------------
// 5. DBA: Fragment & Actor Parallelism + Online Scaling
// ---------------------------------------------------------------------------

struct RisingWaveFragmentEntry {
    qint64 fragmentId = 0;
    qint64 tableId = 0;
    QString relationName;
    QString distributionType;
    QString stateTableIds;
    int parallelism = 0;
    int actorCount = 0;
    QString flags;
};

struct RisingWaveActorEntry {
    qint64 actorId = 0;
    qint64 fragmentId = 0;
    qint64 workerId = 0;
    QString state;
    QString vnodeBitmap;
};

QString risingWaveDbaBuildFragmentsQuery(const QString &relationFilter = {});
QString risingWaveDbaBuildActorsQuery(qint64 fragmentId = 0, int limit = 200);
QString risingWaveDbaBuildSetParallelismSql(const QString &objectKind,
                                             const QString &schema,
                                             const QString &objectName,
                                             const QString &mode,
                                             int fixedValue = 0);
QVector<RisingWaveFragmentEntry> risingWaveDbaParseFragments(const QueryResult &result);
QVector<RisingWaveActorEntry> risingWaveDbaParseActors(const QueryResult &result);

// ---------------------------------------------------------------------------
// 6. DBA: Cluster Workers, Internal State Tables, Parameters & Sessions
// ---------------------------------------------------------------------------

struct RisingWaveWorkerNodeEntry {
    qint64 id = 0;
    QString host;
    int port = 0;
    QString type;
    QString state;
    int parallelism = 0;
    bool isStreaming = false;
    bool isServing = false;
    bool isUnschedulable = false;
};

struct RisingWaveInternalTableEntry {
    qint64 id = 0;
    QString schema;
    QString name;
    qint64 jobId = 0;
    QString jobName;
    QString distributionKey;
    QString pkIndices;
};

struct RisingWaveParameterEntry {
    QString name;
    QString value;
    bool isMutable = false;
};

struct RisingWaveSessionEntry {
    qint64 pid = 0;
    QString user;
    QString database;
    QString clientAddr;
    QString state;
    QString waitEvent;
    QString query;
};

QString risingWaveDbaBuildWorkerNodesQuery();
QString risingWaveDbaBuildInternalTablesQuery(const QString &nameFilter = {});
QString risingWaveDbaBuildShowParametersSql();
QString risingWaveDbaBuildAlterSystemSetSql(const QString &key, const QString &value);
QString risingWaveDbaBuildFlushSql();
QString risingWaveDbaBuildRecoverSql();
QString risingWaveDbaBuildSessionsQuery(bool activeOnly = false, int limit = 100);

QVector<RisingWaveWorkerNodeEntry> risingWaveDbaParseWorkerNodes(const QueryResult &result);
QVector<RisingWaveInternalTableEntry> risingWaveDbaParseInternalTables(const QueryResult &result);
QVector<RisingWaveParameterEntry> risingWaveDbaParseParameters(const QueryResult &result);
QVector<RisingWaveSessionEntry> risingWaveDbaParseSessions(const QueryResult &result);

// ---------------------------------------------------------------------------
// 7. Materialize Catalog & Introspection (mz_catalog / mz_introspection)
// ---------------------------------------------------------------------------

struct MaterializeClusterEntry {
    QString id;
    QString name;
    QString managed;
    QString owner;
};

struct MaterializeReplicaEntry {
    QString clusterName;
    QString replicaName;
    QString size;
    QString state;
    bool isInternal = false;
};

struct MaterializeSourceStatusEntry {
    QString sourceId;
    QString name;
    QString type;
    QString status;
    QString error;
};

QString materializeDbaBuildClustersQuery();
QString materializeDbaBuildClusterReplicasQuery();
QString materializeDbaBuildSourcesQuery();
QString materializeDbaBuildSinksQuery();
QString materializeDbaBuildMaterializedViewsQuery();
QString materializeDbaBuildSourceStatusesQuery();

QVector<MaterializeClusterEntry> materializeDbaParseClusters(const QueryResult &result);
QVector<MaterializeReplicaEntry> materializeDbaParseClusterReplicas(const QueryResult &result);
QVector<MaterializeSourceStatusEntry> materializeDbaParseSourceStatuses(const QueryResult &result);

// ---------------------------------------------------------------------------
// 8. Bounded Live Query Execution
// ---------------------------------------------------------------------------

QueryResult risingWaveDbaExecuteQuery(
    const ConnectionProfile &profile,
    const QString &sql,
    const Cancellation &cancel = {},
    QueryLimits limits = QueryLimits{500, 8 * 1024 * 1024, 65536});

} // namespace quesail
