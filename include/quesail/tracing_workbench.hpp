// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/cancellation.hpp"
#include "quesail/database_types.hpp"
#include "quesail/types.hpp"

#include <QByteArray>
#include <QString>
#include <QStringList>
#include <QVector>
#include <optional>

namespace quesail {

constexpr qint64 kTracingMaxReplyBytes = 8 * 1024 * 1024;
constexpr int kTracingHttpTimeoutMs = 15000;
constexpr int kTracingMaxTraces = 200;
constexpr int kTracingMaxSpansPerTrace = 2000;

struct TraceTag {
    QString key;
    QString value;
};

struct TraceLogEvent {
    qint64 timestampUs = 0;
    QString name;
    QVector<TraceTag> fields;
};

struct TraceSpan {
    QString traceId;
    QString spanId;
    QString parentSpanId;
    QString serviceName;
    QString operationName;
    qint64 startTimeUs = 0;
    qint64 durationUs = 0;
    bool isError = false;
    int depth = 0;
    QVector<TraceTag> tags;
    QVector<TraceLogEvent> logs;
    QVector<TraceTag> processTags;
    QString rawJson;
};

struct TraceRecord {
    QString traceId;
    QString rootService;
    QString rootOperation;
    qint64 startTimeUs = 0;
    qint64 durationUs = 0;
    int spanCount = 0;
    int errorCount = 0;
    QVector<TraceSpan> spans;
};

struct TraceSearchFilter {
    QString service;
    QString operation;
    int lookbackSec = 3600;
    int minDurationMs = 0;
    int maxDurationMs = 0;
    int limit = 50;
    bool errorsOnly = false;
};

struct TraceSearchResult {
    bool ok = false;
    bool truncated = false;
    QString error;
    qint64 elapsedMs = 0;
    QVector<TraceRecord> traces;
};

// URL builder (respects tls, host, port, subpath, IPv6, transportHost/transportPort)
QString buildTracingBaseUrl(const ConnectionProfile &profile);

// Hierarchy & DFS ordering (cycle-safe, sorts spans by startTimeUs within each level)
void assignSpanDepths(QVector<TraceSpan> &spans);

// Pure bounded parsers
QStringList parseJaegerServicesJson(const QByteArray &json);
QStringList parseJaegerOperationsJson(const QByteArray &json);
TraceSearchResult parseJaegerTracesJson(const QByteArray &json,
                                        int maxTraces = kTracingMaxTraces);
QStringList parseTempoTagValuesJson(const QByteArray &json);
TraceSearchResult parseTempoSearchJson(const QByteArray &json,
                                       int maxTraces = kTracingMaxTraces);
std::optional<TraceRecord> parseTempoOtlpTraceJson(const QByteArray &json);

// Runtime HTTP execution (worker-thread safe; credentials remain in memory only)
bool testTracingConnection(const ConnectionProfile &profile,
                           QString *serverInfoOut = nullptr,
                           QString *errorOut = nullptr,
                           int timeoutMs = 6000,
                           const Cancellation &cancel = {});
QStringList fetchTracingServices(const ConnectionProfile &profile,
                                 QString *errorOut = nullptr,
                                 const Cancellation &cancel = {});
QStringList fetchTracingOperations(const ConnectionProfile &profile,
                                   const QString &service,
                                   QString *errorOut = nullptr,
                                   const Cancellation &cancel = {});
TraceSearchResult searchTraces(const ConnectionProfile &profile,
                               const TraceSearchFilter &filter,
                               const Cancellation &cancel = {});
std::optional<TraceRecord> fetchTraceById(const ConnectionProfile &profile,
                                          const QString &traceId,
                                          QString *errorOut = nullptr,
                                          const Cancellation &cancel = {});

} // namespace quesail
