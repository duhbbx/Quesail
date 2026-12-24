// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/cancellation.hpp"
#include "quesail/database_types.hpp"
#include "quesail/types.hpp"

#include <QMetaType>
#include <QString>
#include <QVector>

namespace quesail {

enum class DbaAlertSeverity {
    Ok,
    Warn,
    Critical
};

QString dbaAlertSeverityKey(DbaAlertSeverity severity);
QString dbaAlertSeverityLabel(DbaAlertSeverity severity);

struct DbaTelemetrySample {
    qint64 timestampMs = 0;
    qint64 activeConnections = 0;
    qint64 maxConnections = 0;
    double qps = 0.0;
    qint64 lockWaits = 0;
    double cacheHitRatioPct = -1.0;  // 0..100, or -1 if unavailable
    double replicationLagSec = -1.0; // >= 0 seconds, or -1 if unavailable
    QString note;

    double connectionUtilizationPct() const;
};

struct DbaTelemetryCounters {
    bool hasPrevious = false;
    qint64 lastTimestampMs = 0;
    qint64 lastQueryCount = 0;

    void reset();
    double computeQps(qint64 currentQueryCount, qint64 currentTimestampMs);
};

struct DbaAlertThresholds {
    double connectionWarnPct = 70.0;
    double connectionCritPct = 90.0;
    qint64 lockWaitWarn = 3;
    qint64 lockWaitCrit = 10;
    double cacheHitWarnMinPct = 95.0;
    double cacheHitCritMinPct = 85.0;
    double replicationLagWarnSec = 5.0;
    double replicationLagCritSec = 30.0;
};

struct DbaAlertEvent {
    qint64 timestampMs = 0;
    DbaAlertSeverity severity = DbaAlertSeverity::Ok;
    QString metricKey;
    QString metricLabel;
    double value = 0.0;
    double threshold = 0.0;
    QString message;
};

struct DbaTelemetryProbeSql {
    QString connectionsSql;
    QString queryCountSql;
    QString lockWaitsSql;
    QString cacheHitSql;
    QString replicationLagSql;

    bool isValid() const;
};

bool supportsDbaTelemetry(DatabaseKind kind);
QString dbaTelemetryFamilyKey(DatabaseKind kind);
QString dbaTelemetryFamilyLabel(DatabaseKind kind);

DbaTelemetryProbeSql buildDbaTelemetryProbes(DatabaseKind kind);

bool parseDbaTelemetryConnections(const QueryResult &result, qint64 &activeOut, qint64 &maxOut);
bool parseDbaTelemetryQueryCount(const QueryResult &result, qint64 &countOut);
bool parseDbaTelemetryLockWaits(const QueryResult &result, qint64 &waitsOut);
bool parseDbaTelemetryCacheHit(const QueryResult &result, double &ratioPctOut);
bool parseDbaTelemetryReplicationLag(const QueryResult &result, double &lagSecOut);

QVector<DbaAlertEvent> evaluateDbaAlerts(const DbaTelemetrySample &sample,
                                         const DbaAlertThresholds &thresholds = DbaAlertThresholds{});
DbaAlertSeverity highestDbaAlertSeverity(const QVector<DbaAlertEvent> &events);

DbaTelemetrySample sampleDbaTelemetry(const ConnectionProfile &profile,
                                      DbaTelemetryCounters &ioCounters,
                                      const Cancellation &cancel = cancellation());

DbaTelemetrySample buildDemoDbaTelemetrySample(DatabaseKind kind,
                                               int tick,
                                               qint64 timestampMs = 0);

QString exportDbaTelemetryCsv(const QVector<DbaTelemetrySample> &samples);
QString exportDbaTelemetryJson(const QVector<DbaTelemetrySample> &samples);

} // namespace quesail

Q_DECLARE_METATYPE(quesail::DbaTelemetrySample)
Q_DECLARE_METATYPE(quesail::DbaAlertEvent)
