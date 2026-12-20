// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/database_types.hpp"
#include "quesail/types.hpp"

#include <QString>
#include <QStringList>
#include <QVector>

namespace quesail {

enum class OlapTsWorkbenchMode {
    OlapAnalytics,
    TimeSeries
};

bool supportsOlapTsWorkbench(DatabaseKind kind);
OlapTsWorkbenchMode olapTsWorkbenchMode(DatabaseKind kind);
QString olapTsWorkbenchModeKey(OlapTsWorkbenchMode mode);

double computeCompressionRatio(qint64 uncompressedBytes, qint64 compressedBytes);
QString formatByteSize(qint64 bytes);
QString formatCompressionRatio(double ratio);

struct OlapPartitionEntry {
    QString database;
    QString table;
    QString partition;
    qint64 partsCount = 0;
    qint64 rows = 0;
    qint64 uncompressedBytes = 0;
    qint64 compressedBytes = 0;
    double compressionRatio = 0.0;
    bool active = true;
    QString state;
    QString lastModified;
    QString buckets;
    QString storageMedium;
};

struct OlapSlowQueryEntry {
    QString eventTime;
    QString queryId;
    QString user;
    QString database;
    qint64 durationMs = 0;
    qint64 memoryBytes = 0;
    qint64 readRows = 0;
    qint64 readBytes = 0;
    qint64 resultRows = 0;
    QString type;
    QString exceptionCode;
    QString query;
};

struct OlapBackgroundJobEntry {
    QString jobKind; // MERGE, MUTATION, ALTER, LOAD
    QString jobId;
    QString database;
    QString table;
    double progressPercent = 0.0;
    double elapsedSeconds = 0.0;
    qint64 partsRemaining = 0;
    QString state;
    QString createTime;
    QString commandOrDetail;
    QString errorMessage;
};

struct OlapReplicaOrBackendEntry {
    QString kind; // REPLICA, BACKEND
    QString database;
    QString table;
    QString nodeNameOrHost;
    QString status;
    bool healthy = true;
    qint64 activeReplicas = 0;
    qint64 totalReplicas = 0;
    qint64 queueSize = 0;
    qint64 delaySeconds = 0;
    QString capacityInfo;
    QString errorMessage;
};

struct OlapTopologyEntry {
    QString database;
    QString name;
    QString engine;
    QString kind;
    qint64 rows = 0;
    qint64 bytes = 0;
    QString dependencies;
    QString definition;
};

struct TimeSeriesQueryOptions {
    DatabaseKind kind = DatabaseKind::Tdengine;
    bool iotdbTable = false;
    QString database;
    QString tableOrDevice;
    QString timestampColumn;
    QStringList valueColumns;
    QString aggregation = QStringLiteral("AVG");
    QString timeRange = QStringLiteral("1h");
    QString interval = QStringLiteral("1m");
    int limit = 2000;
};

struct TimeSeriesPoint {
    qint64 timestampMs = 0;
    QString label;
    double value = 0.0;
};

struct TimeSeriesSeries {
    QString name;
    QVector<TimeSeriesPoint> points;
    double minValue = 0.0;
    double maxValue = 0.0;
    double avgValue = 0.0;
    double lastValue = 0.0;
};

struct TimeSeriesPlotData {
    QString timeColumnName;
    QVector<TimeSeriesSeries> series;
    double globalMinValue = 0.0;
    double globalMaxValue = 0.0;
    qint64 minTimestampMs = 0;
    qint64 maxTimestampMs = 0;
    int totalRows = 0;
    int sampledRows = 0;
    bool truncated = false;
    QString note;
};

// OLAP SQL builders
QString buildOlapDatabasesSql(DatabaseKind kind);
QString buildOlapTablesSql(DatabaseKind kind, const QString &database = QString());

QString buildClickHousePartitionsSql(const QString &database = QString(),
                                     const QString &table = QString(),
                                     bool activeOnly = true);
QString buildClickHouseSlowQueriesSql(int timeWindowMinutes = 60,
                                      qint64 minDurationMs = 100,
                                      int limit = 200);
QString buildClickHouseMergesSql(int limit = 200);
QString buildClickHouseMutationsSql(bool onlyUnfinished = false, int limit = 200);
QString buildClickHouseReplicasSql(const QString &database = QString(), int limit = 500);
QString buildClickHouseTopologySql(const QString &database = QString(), int limit = 500);

QString buildDorisShowDataSql(DatabaseKind kind, const QString &database = QString());
QString buildDorisShowPartitionsSql(DatabaseKind kind, const QString &database, const QString &table);
QString buildDorisShowAlterColumnSql(DatabaseKind kind, const QString &database = QString());
QString buildDorisShowLoadSql(DatabaseKind kind, const QString &database = QString(), int limit = 200);
QString buildDorisShowBackendsSql();

QString buildOlapSlowQueriesSql(DatabaseKind kind,
                                int timeWindowMinutes = 60,
                                qint64 minDurationMs = 100,
                                int limit = 200);
QString buildOlapTopologySql(DatabaseKind kind, const QString &database = QString());

// OLAP result parsers
QVector<OlapPartitionEntry> parseClickHousePartitions(const QueryResult &result);
QVector<OlapPartitionEntry> parseDorisPartitions(const QueryResult &result,
                                                 const QString &database = QString(),
                                                 const QString &table = QString());
QVector<OlapPartitionEntry> parseDorisShowData(const QueryResult &result,
                                               const QString &database = QString());
QVector<OlapSlowQueryEntry> parseOlapSlowQueries(DatabaseKind kind, const QueryResult &result);
QVector<OlapBackgroundJobEntry> parseClickHouseMerges(const QueryResult &result);
QVector<OlapBackgroundJobEntry> parseClickHouseMutations(const QueryResult &result);
QVector<OlapBackgroundJobEntry> parseDorisAlterJobs(const QueryResult &result,
                                                    const QString &database = QString());
QVector<OlapBackgroundJobEntry> parseDorisLoadJobs(const QueryResult &result,
                                                   const QString &database = QString());
QVector<OlapReplicaOrBackendEntry> parseClickHouseReplicas(const QueryResult &result);
QVector<OlapReplicaOrBackendEntry> parseDorisBackends(const QueryResult &result);
QVector<OlapTopologyEntry> parseOlapTopology(DatabaseKind kind, const QueryResult &result);

// Time-Series SQL builders & extraction
QString buildTimeSeriesDatabasesSql(DatabaseKind kind, bool iotdbTable = false);
QString buildTimeSeriesCatalogSql(DatabaseKind kind,
                                  const QString &database = QString(),
                                  bool supertables = false,
                                  bool iotdbTable = false);
QString buildTimeSeriesDescribeSql(DatabaseKind kind,
                                   const QString &database,
                                   const QString &tableOrDevice,
                                   bool iotdbTable = false);
QString buildTimeSeriesQuerySql(const TimeSeriesQueryOptions &options);
QString buildTimeSeriesStorageSql(DatabaseKind kind,
                                  const QString &database = QString(),
                                  bool iotdbTable = false);

TimeSeriesPlotData extractTimeSeriesPlot(const QueryResult &result, int maxPoints = 2000);

} // namespace quesail
