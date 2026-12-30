// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/database_types.hpp"
#include "quesail/types.hpp"

#include <QByteArray>
#include <QMap>
#include <QString>
#include <QStringList>
#include <QVector>

namespace quesail {

constexpr int kObservabilityMaxSeries = 500;
constexpr int kObservabilityMaxPointsPerSeries = 2000;
constexpr int kObservabilityMaxLogEntries = 2000;
constexpr qint64 kObservabilityMaxReplyBytes = 8 * 1024 * 1024;
constexpr int kObservabilityHttpTimeoutMs = 15000;

enum class ObservabilityTimeRange {
    Last5m,
    Last15m,
    Last1h,
    Last6h,
    Last24h,
    Last7d
};

struct ObservabilityTimeRangeOption {
    ObservabilityTimeRange range = ObservabilityTimeRange::Last1h;
    QString key;
    QString label;
    int durationSec = 3600;
    int suggestedStepSec = 15;
};

struct ObservabilityTimeWindow {
    qint64 startSec = 0;
    qint64 endSec = 0;
    int suggestedStepSec = 15;
};

struct ObservabilityPoint {
    qint64 timestampMs = 0;
    double value = 0.0;
};

struct ObservabilitySeries {
    QString metricName;
    QString labelsSummary;
    QMap<QString, QString> labels;
    QVector<ObservabilityPoint> points;
    double minValue = 0.0;
    double maxValue = 0.0;
    double avgValue = 0.0;
    double lastValue = 0.0;
};

struct ObservabilityLogEntry {
    qint64 timestampNs = 0;
    QString timestampText;
    QString level;
    QString streamSummary;
    QMap<QString, QString> fields;
    QString line;
    QString rawJson;
};

struct ObservabilityQueryResult {
    bool ok = false;
    bool truncated = false;
    QString error;
    qint64 elapsedMs = 0;
    QVector<ObservabilitySeries> series;
    QVector<ObservabilityLogEntry> logs;
};

struct ObservabilityMetadataResult {
    bool ok = false;
    QString error;
    QStringList metrics;
    QStringList labels;
    QMap<QString, QStringList> labelValues;
};

QVector<ObservabilityTimeRangeOption> observabilityTimeRangeOptions();
ObservabilityTimeWindow observabilityRangeWindow(ObservabilityTimeRange range,
                                                 qint64 nowEpochSec = 0);
QString formatObservabilityDurationSec(int stepSec);

// URL builders
QString buildObservabilityBaseUrl(const ConnectionProfile &profile);
QString buildPrometheusQueryUrl(const ConnectionProfile &profile,
                                const QString &query,
                                bool isRange,
                                qint64 startSec = 0,
                                qint64 endSec = 0,
                                int stepSec = 0);
QString buildPrometheusLabelsUrl(const ConnectionProfile &profile);
QString buildPrometheusMetricsUrl(const ConnectionProfile &profile);
QString buildLokiLabelsUrl(const ConnectionProfile &profile);
QString buildLokiLabelValuesUrl(const ConnectionProfile &profile, const QString &labelName);
QString buildLokiQueryRangeUrl(const ConnectionProfile &profile,
                               const QString &query,
                               qint64 startNs,
                               qint64 endNs,
                               int limit = 500);
QString buildVictoriaLogsQueryUrl(const ConnectionProfile &profile,
                                  const QString &query,
                                  qint64 startSec,
                                  qint64 endSec,
                                  int limit = 500);

// Pure bounded parsers
QString classifyLogSeverity(const QString &line,
                            const QMap<QString, QString> &fields = {});
QStringList parsePrometheusStringListJson(const QByteArray &json);
ObservabilityQueryResult parsePrometheusQueryJson(
    const QByteArray &json,
    int maxSeries = kObservabilityMaxSeries,
    int maxPointsPerSeries = kObservabilityMaxPointsPerSeries);
ObservabilityQueryResult parseLokiStreamsJson(
    const QByteArray &json,
    int maxEntries = kObservabilityMaxLogEntries);
ObservabilityQueryResult parseVictoriaLogsNdjson(
    const QByteArray &ndjson,
    int maxEntries = kObservabilityMaxLogEntries);

// Runtime HTTP execution (worker-thread safe; credentials stay in memory only)
ObservabilityMetadataResult fetchObservabilityMetadata(const ConnectionProfile &profile);
ObservabilityQueryResult executeObservabilityQuery(const ConnectionProfile &profile,
                                                   const QString &query,
                                                   ObservabilityTimeRange range,
                                                   int stepSec = 0,
                                                   int limit = 500);

// Query snippet helper for metadata tree double-click
QString buildObservabilitySnippet(DatabaseKind kind,
                                  const QString &item,
                                  bool isMetric,
                                  const QString &labelName = {});

} // namespace quesail
