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
// Engine Classification & Endpoint Metadata
// ---------------------------------------------------------------------------

enum class TimeSeriesDbaEngine {
    Unknown,
    IoTDb,
    InfluxDb,
    InfluxDb3,
    QuestDb,
    CnosDb,
    VictoriaMetrics
};

struct TimeSeriesDbaEndpointInfo {
    QString label;
    QString method;
    QString path;
    QString purpose;
};

struct TimeSeriesDbaNodeInfo {
    QString nodeId;
    QString role;
    QString status;
    QString address;
    QString version;
    QString detail;
};

struct TimeSeriesDbaTableInfo {
    QString name;
    QString storageEngine;
    QString partitionBy;
    bool walEnabled = false;
    QString designatedTimestamp;
    QString ttlOrRetention;
    QString detail;
};

struct TimeSeriesDbaTtlPolicy {
    QString scope;
    QString target;
    QString policy;
    QString durationExpr;
    QString status;
};

struct TimeSeriesDbaWalOrCompactionInfo {
    QString target;
    QString state;
    qint64 sequencerTxn = 0;
    qint64 writerTxn = 0;
    QString errorTag;
    QString errorMessage;
};

struct TimeSeriesDbaActiveQueryInfo {
    QString queryId;
    QString user;
    QString state;
    QString elapsed;
    QString sqlOrQuery;
    QString clientAddress;
};

// ---------------------------------------------------------------------------
// Engine Helpers
// ---------------------------------------------------------------------------

TimeSeriesDbaEngine TimeSeriesDbaEngineForKind(DatabaseKind kind);
bool TimeSeriesDbaIsSupportedKind(DatabaseKind kind);
bool TimeSeriesDbaSupportsLiveSql(DatabaseKind kind);
QString TimeSeriesDbaEngineDisplayName(DatabaseKind kind);
int TimeSeriesDbaDefaultPort(DatabaseKind kind);
QString TimeSeriesDbaDefaultHttpScheme(const ConnectionProfile &profile);
QString TimeSeriesDbaBaseUrl(const ConnectionProfile &profile);

// ---------------------------------------------------------------------------
// Validation, Quoting & Secret Redaction
// ---------------------------------------------------------------------------

QString TimeSeriesDbaValidateSingleLine(const QString &value,
                                        const QString &label,
                                        bool required = true);
QString TimeSeriesDbaQuoteSqlIdentifier(const QString &identifier,
                                        DatabaseKind kind,
                                        const QString &label = {});
QString TimeSeriesDbaQuoteIotdbPath(const QString &path,
                                    const QString &label = {});
QString TimeSeriesDbaQuoteSqlLiteral(const QString &value,
                                     const QString &label = {});
QString TimeSeriesDbaValidateDurationExpr(const QString &duration,
                                          const QString &label = {});
QString TimeSeriesDbaValidatePartitionList(const QString &partitionList);
QString TimeSeriesDbaValidateQueryId(const QString &queryId);
QString TimeSeriesDbaRedactSecrets(const QString &text);

// ---------------------------------------------------------------------------
// Page 0: Cluster Nodes & Storage Engine
// ---------------------------------------------------------------------------

QString TimeSeriesDbaBuildClusterOverviewSql(DatabaseKind kind);
QString TimeSeriesDbaBuildRegionsOrStorageSql(DatabaseKind kind);
QString TimeSeriesDbaBuildWalTablesSql(DatabaseKind kind);
QVector<TimeSeriesDbaEndpointInfo> TimeSeriesDbaEndpointsForKind(
    DatabaseKind kind,
    const QString &orgOrDb = {});

QVector<TimeSeriesDbaNodeInfo> TimeSeriesDbaParseClusterNodes(
    DatabaseKind kind,
    const QueryResult &result);
QVector<TimeSeriesDbaTableInfo> TimeSeriesDbaParseStorageTables(
    DatabaseKind kind,
    const QueryResult &result);

// ---------------------------------------------------------------------------
// Page 1: Retention Policy & High Cardinality Diagnostics
// ---------------------------------------------------------------------------

QString TimeSeriesDbaBuildShowTtlSql(DatabaseKind kind,
                                      const QString &target = {});
QString TimeSeriesDbaBuildSetTtlSql(DatabaseKind kind,
                                     const QString &target,
                                     const QString &ttlExpr);
QString TimeSeriesDbaBuildDropPartitionSql(DatabaseKind kind,
                                            const QString &tableName,
                                            const QString &partitionList);
QString TimeSeriesDbaBuildCardinalityHints(DatabaseKind kind,
                                           const QString &bucketOrDb = {},
                                           const QString &measurement = {});

QVector<TimeSeriesDbaTtlPolicy> TimeSeriesDbaParseTtlPolicies(
    DatabaseKind kind,
    const QueryResult &result);

// ---------------------------------------------------------------------------
// Page 2: Flush, Merge, WAL & Compaction Maintenance
// ---------------------------------------------------------------------------

QString TimeSeriesDbaBuildFlushSql(DatabaseKind kind,
                                   const QString &target = {});
QString TimeSeriesDbaBuildMergeSql(DatabaseKind kind,
                                   bool fullMerge = false);
QString TimeSeriesDbaBuildResumeWalSql(DatabaseKind kind,
                                       const QString &tableName,
                                       const QString &fromSeqTxn = {});
QString TimeSeriesDbaBuildCompactionPreviewSql(DatabaseKind kind,
                                               const QString &target = {});

QVector<TimeSeriesDbaWalOrCompactionInfo> TimeSeriesDbaParseWalStatus(
    DatabaseKind kind,
    const QueryResult &result);

// ---------------------------------------------------------------------------
// Page 3: Query Diagnostics & Redacted Export Wizard
// ---------------------------------------------------------------------------

QString TimeSeriesDbaBuildActiveQueriesSql(DatabaseKind kind,
                                           int limit = 100);
QString TimeSeriesDbaBuildCancelQuerySql(DatabaseKind kind,
                                         const QString &queryId);
QVector<TimeSeriesDbaActiveQueryInfo> TimeSeriesDbaParseActiveQueries(
    DatabaseKind kind,
    const QueryResult &result);

QString TimeSeriesDbaBuildExportCliTemplate(const ConnectionProfile &profile,
                                            const QString &target = {},
                                            const QString &query = {});
QString TimeSeriesDbaBuildCurlDiagnosticsTemplate(const ConnectionProfile &profile,
                                                  const QString &endpointPath = {},
                                                  const QString &query = {});

// ---------------------------------------------------------------------------
// Bounded Live Query Execution
// ---------------------------------------------------------------------------

QueryResult TimeSeriesDbaExecuteSql(
    const ConnectionProfile &profile,
    const QString &sql,
    const Cancellation &cancel = {},
    QueryLimits limits = QueryLimits{200, 4 * 1024 * 1024, 32768});

} // namespace quesail
