// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/tracing_workbench.hpp"
#include "quesail/i18n.hpp"
#include "quesail/json_integer.hpp"

#include <QDateTime>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QNetworkAccessManager>
#include <QNetworkProxy>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QSslCertificate>
#include <QSslConfiguration>
#include <QSslError>
#include <QTimeZone>
#include <QTimer>
#include <QUrl>

#include <algorithm>
#include <limits>
#include <utility>

namespace quesail {
namespace {

constexpr int kMaxMetadataItems = 500;
constexpr int kMaxDepthLimit = 128;

QByteArray encodeQueryComponent(const QString &value) {
    return QUrl::toPercentEncoding(value);
}

QByteArray encodePathSegment(const QString &value) {
    return QUrl::toPercentEncoding(value);
}

QString escapeDoubleQuoted(const QString &value) {
    QString out = value;
    out.replace(QLatin1Char('\\'), QStringLiteral("\\\\"));
    out.replace(QLatin1Char('"'), QStringLiteral("\\\""));
    return out;
}

int defaultPortForTracingKind(DatabaseKind kind) {
    switch (kind) {
    case DatabaseKind::Jaeger: return 16686;
    case DatabaseKind::GrafanaTempo: return 3200;
    default: return 0;
    }
}

QString jsonValueToString(const QJsonValue &val) {
    if (val.isString())
        return val.toString();
    if (val.isBool())
        return val.toBool() ? QStringLiteral("true") : QStringLiteral("false");
    if (val.isDouble()) {
        const qint64 intVal = jsonInteger(val, std::numeric_limits<qint64>::min());
        if (intVal != std::numeric_limits<qint64>::min())
            return QString::number(intVal);
        return QString::number(val.toDouble(), 'g', 12);
    }
    if (val.isObject())
        return QString::fromUtf8(QJsonDocument(val.toObject()).toJson(QJsonDocument::Compact));
    if (val.isArray())
        return QString::fromUtf8(QJsonDocument(val.toArray()).toJson(QJsonDocument::Compact));
    return {};
}

qint64 jsonToInt64(const QJsonValue &val, qint64 fallback = 0) {
    if (val.isString()) {
        bool ok = false;
        const qint64 parsed = val.toString().trimmed().toLongLong(&ok);
        return ok ? parsed : fallback;
    }
    if (val.isDouble())
        return jsonInteger(val, fallback);
    return fallback;
}

QString otlpAnyValueToString(const QJsonObject &anyVal) {
    if (anyVal.contains(QStringLiteral("stringValue")))
        return anyVal.value(QStringLiteral("stringValue")).toString();
    if (anyVal.contains(QStringLiteral("boolValue")))
        return anyVal.value(QStringLiteral("boolValue")).toBool()
                   ? QStringLiteral("true")
                   : QStringLiteral("false");
    if (anyVal.contains(QStringLiteral("intValue")))
        return jsonValueToString(anyVal.value(QStringLiteral("intValue")));
    if (anyVal.contains(QStringLiteral("doubleValue")))
        return QString::number(anyVal.value(QStringLiteral("doubleValue")).toDouble(), 'g', 12);
    if (anyVal.contains(QStringLiteral("arrayValue"))) {
        const QJsonArray arr = anyVal.value(QStringLiteral("arrayValue"))
                                   .toObject()
                                   .value(QStringLiteral("values"))
                                   .toArray();
        QStringList parts;
        parts.reserve(int(arr.size()));
        for (int i = 0; i < int(arr.size()); ++i)
            parts.append(otlpAnyValueToString(arr.at(i).toObject()));
        return QLatin1Char('[') + parts.join(QStringLiteral(", ")) + QLatin1Char(']');
    }
    if (anyVal.contains(QStringLiteral("kvlistValue"))) {
        const QJsonArray arr = anyVal.value(QStringLiteral("kvlistValue"))
                                   .toObject()
                                   .value(QStringLiteral("values"))
                                   .toArray();
        QStringList parts;
        parts.reserve(int(arr.size()));
        for (int i = 0; i < int(arr.size()); ++i) {
            const QJsonObject kv = arr.at(i).toObject();
            parts.append(kv.value(QStringLiteral("key")).toString() + QLatin1Char('=') +
                         otlpAnyValueToString(kv.value(QStringLiteral("value")).toObject()));
        }
        return QLatin1Char('{') + parts.join(QStringLiteral(", ")) + QLatin1Char('}');
    }
    if (anyVal.contains(QStringLiteral("bytesValue")))
        return anyVal.value(QStringLiteral("bytesValue")).toString();
    return {};
}

bool tagListIndicatesError(const QVector<TraceTag> &tags) {
    for (int i = 0; i < int(tags.size()); ++i) {
        const QString keyLower = tags.at(i).key.trimmed().toLower();
        const QString valTrimmed = tags.at(i).value.trimmed();
        if (keyLower == QLatin1String("error")) {
            if (valTrimmed.compare(QStringLiteral("true"), Qt::CaseInsensitive) == 0 ||
                valTrimmed == QLatin1String("1")) {
                return true;
            }
        } else if (keyLower == QLatin1String("otel.status_code")) {
            if (valTrimmed.compare(QStringLiteral("ERROR"), Qt::CaseInsensitive) == 0)
                return true;
        } else if (keyLower == QLatin1String("http.status_code")) {
            bool ok = false;
            const int code = valTrimmed.toInt(&ok);
            if (ok && code >= 500)
                return true;
        }
    }
    return false;
}

void recomputeTraceSummary(TraceRecord &trace) {
    if (trace.spans.isEmpty()) {
        trace.spanCount = 0;
        trace.errorCount = 0;
        trace.startTimeUs = 0;
        trace.durationUs = 0;
        return;
    }

    qint64 minStart = std::numeric_limits<qint64>::max();
    qint64 maxEnd = std::numeric_limits<qint64>::min();
    int errors = 0;
    int rootIdx = 0;
    bool foundDepthZero = false;

    for (int i = 0; i < int(trace.spans.size()); ++i) {
        const TraceSpan &sp = trace.spans.at(i);
        if (sp.isError)
            ++errors;
        if (sp.startTimeUs < minStart)
            minStart = sp.startTimeUs;
        const qint64 endUs = sp.startTimeUs + qMax<qint64>(0, sp.durationUs);
        if (endUs > maxEnd)
            maxEnd = endUs;
        if (!foundDepthZero && sp.depth == 0) {
            rootIdx = i;
            foundDepthZero = true;
        }
    }

    trace.spanCount = int(trace.spans.size());
    trace.errorCount = errors;
    trace.startTimeUs = (minStart == std::numeric_limits<qint64>::max()) ? 0 : minStart;
    trace.durationUs = (maxEnd > trace.startTimeUs) ? (maxEnd - trace.startTimeUs) : 0;
    trace.rootService = trace.spans.at(rootIdx).serviceName;
    trace.rootOperation = trace.spans.at(rootIdx).operationName;
    if (trace.traceId.isEmpty())
        trace.traceId = trace.spans.at(rootIdx).traceId;
}

struct HttpFetchOutcome {
    bool ok = false;
    bool cancelled = false;
    int statusCode = 0;
    QByteArray body;
    bool truncated = false;
    QString error;
};

HttpFetchOutcome httpGetBounded(const ConnectionProfile &profile,
                                const QString &urlText,
                                int overrideTimeoutMs = 0,
                                const Cancellation &cancel = {}) {
    HttpFetchOutcome outcome;
    if (cancel && cancel->load(std::memory_order_relaxed)) {
        outcome.cancelled = true;
        outcome.error = quesail::trText(QStringLiteral("请求已取消"));
        return outcome;
    }

    const QUrl url(urlText);
    if (!url.isValid() || url.host().isEmpty()) {
        outcome.error = quesail::trText(QStringLiteral("无效的服务端点 URL"));
        return outcome;
    }

    QNetworkAccessManager nam;
    if (profile.proxy.type == ConnectionProxyType::None) {
        nam.setProxy(QNetworkProxy::NoProxy);
    } else {
        const QNetworkProxy::ProxyType proxyType =
            profile.proxy.type == ConnectionProxyType::Socks5
                ? QNetworkProxy::Socks5Proxy
                : QNetworkProxy::HttpProxy;
        nam.setProxy(QNetworkProxy(proxyType,
                                   profile.proxy.host.trimmed(),
                                   quint16(qBound(1, profile.proxy.port, 65535)),
                                   profile.proxy.user,
                                   profile.proxy.password));
    }

    QNetworkRequest req(url);
    req.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("Quesail/Tracing"));
    req.setRawHeader(QByteArrayLiteral("Accept"),
                     QByteArrayLiteral("application/json, text/plain, */*"));

    // Credentials remain strictly in memory for this request.
    if (!profile.user.isEmpty()) {
        const QByteArray token =
            (profile.user + QLatin1Char(':') + profile.password).toUtf8().toBase64();
        req.setRawHeader(QByteArrayLiteral("Authorization"), QByteArrayLiteral("Basic ") + token);
    } else if (!profile.password.isEmpty()) {
        req.setRawHeader(QByteArrayLiteral("Authorization"),
                         QByteArrayLiteral("Bearer ") + profile.password.toUtf8());
    }

    if (profile.driver == DatabaseKind::GrafanaTempo && !profile.database.trimmed().isEmpty()) {
        req.setRawHeader(QByteArrayLiteral("X-Scope-OrgID"), profile.database.trimmed().toUtf8());
    }

    const bool useHttps = url.scheme().compare(QStringLiteral("https"), Qt::CaseInsensitive) == 0;
    const bool skipTlsVerify = useHttps && (profile.ssl.verification == SslVerification::Encryption);
    if (useHttps) {
        QSslConfiguration sslCfg = QSslConfiguration::defaultConfiguration();
        sslCfg.setProtocol(QSsl::TlsV1_2OrLater);
        sslCfg.setPeerVerifyMode(skipTlsVerify ? QSslSocket::VerifyNone : QSslSocket::VerifyPeer);
        if (!profile.ssl.caFile.trimmed().isEmpty()) {
            const auto certs = QSslCertificate::fromPath(profile.ssl.caFile.trimmed(), QSsl::Pem);
            if (!certs.isEmpty())
                sslCfg.setCaCertificates(certs);
        }
        req.setSslConfiguration(sslCfg);
    }

    const int baseTimeout = profile.advanced.connectTimeout > 0
        ? qBound(3000, profile.advanced.connectTimeout * 1000, kTracingHttpTimeoutMs)
        : kTracingHttpTimeoutMs;
    const int timeoutMs = overrideTimeoutMs > 0
        ? qBound(500, overrideTimeoutMs, kTracingHttpTimeoutMs)
        : baseTimeout;

    QEventLoop loop;
    QTimer timer;
    timer.setSingleShot(true);
    QTimer cancelTimer;
    bool timedOut = false;
    bool overflowed = false;
    bool cancelled = false;

    QNetworkReply *reply = nam.get(req);
    if (skipTlsVerify) {
        QObject::connect(reply, &QNetworkReply::sslErrors, reply,
                         [reply](const QList<QSslError> &) { reply->ignoreSslErrors(); });
    }

    QObject::connect(reply, &QNetworkReply::readyRead, &loop, [&]() {
        if (cancel && cancel->load(std::memory_order_relaxed)) {
            cancelled = true;
            reply->abort();
            return;
        }
        const qint64 remaining = kTracingMaxReplyBytes - qint64(outcome.body.size());
        if (remaining <= 0) {
            overflowed = true;
            outcome.truncated = true;
            reply->abort();
            return;
        }
        const QByteArray chunk = reply->read(remaining + 1);
        if (qint64(chunk.size()) > remaining) {
            outcome.body.append(chunk.left(int(remaining)));
            overflowed = true;
            outcome.truncated = true;
            reply->abort();
        } else {
            outcome.body.append(chunk);
        }
    });

    QObject::connect(&timer, &QTimer::timeout, &loop, [&]() {
        timedOut = true;
        reply->abort();
    });

    if (cancel) {
        cancelTimer.setInterval(100);
        QObject::connect(&cancelTimer, &QTimer::timeout, &loop, [&]() {
            if (cancel->load(std::memory_order_relaxed)) {
                cancelled = true;
                reply->abort();
            }
        });
        cancelTimer.start();
    }

    QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);

    timer.start(timeoutMs);
    loop.exec();
    timer.stop();
    cancelTimer.stop();

    if (!cancelled && !overflowed && reply->bytesAvailable() > 0) {
        const qint64 remaining = kTracingMaxReplyBytes - qint64(outcome.body.size());
        if (remaining > 0) {
            outcome.body.append(reply->read(remaining));
        } else {
            outcome.truncated = true;
            overflowed = true;
        }
    }

    outcome.statusCode = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    const QNetworkReply::NetworkError netErr = reply->error();
    const QString netErrStr = reply->errorString();
    reply->deleteLater();

    if (cancelled) {
        outcome.cancelled = true;
        outcome.error = quesail::trText(QStringLiteral("请求已取消"));
        return outcome;
    }
    if (timedOut) {
        outcome.error = quesail::trText(QStringLiteral("请求超时（%1 秒）")).arg(qMax(1, timeoutMs / 1000));
        return outcome;
    }
    if (overflowed) {
        outcome.error = quesail::trText(QStringLiteral("响应体超过 %1 MB 上限，已截断"))
                            .arg(kTracingMaxReplyBytes / (1024 * 1024));
        return outcome;
    }
    if (outcome.statusCode == 401 || outcome.statusCode == 403) {
        outcome.error = quesail::trText(QStringLiteral("认证失败（HTTP %1），请检查用户名/密码或令牌"))
                            .arg(outcome.statusCode);
        return outcome;
    }
    if (outcome.statusCode >= 400) {
        const QString snippet = QString::fromUtf8(outcome.body.left(512)).trimmed();
        outcome.error = snippet.isEmpty()
            ? quesail::trText(QStringLiteral("服务端返回 HTTP %1")).arg(outcome.statusCode)
            : quesail::trText(QStringLiteral("服务端返回 HTTP %1：%2"))
                  .arg(outcome.statusCode)
                  .arg(snippet);
        return outcome;
    }
    if (netErr != QNetworkReply::NoError && outcome.statusCode == 0) {
        outcome.error = netErrStr;
        return outcome;
    }

    outcome.ok = (outcome.statusCode >= 200 && outcome.statusCode < 300) ||
                 (outcome.statusCode == 0 && !outcome.body.isEmpty());
    if (!outcome.ok && outcome.error.isEmpty())
        outcome.error = netErrStr.isEmpty() ? quesail::trText(QStringLiteral("请求失败")) : netErrStr;
    return outcome;
}

QString formatJaegerLookback(int lookbackSec) {
    const int sec = qMax(60, lookbackSec);
    if (sec % 86400 == 0)
        return QStringLiteral("%1d").arg(sec / 86400);
    if (sec % 3600 == 0)
        return QStringLiteral("%1h").arg(sec / 3600);
    if (sec % 60 == 0)
        return QStringLiteral("%1m").arg(sec / 60);
    return QStringLiteral("%1s").arg(sec);
}

QString buildTempoTraceQlQuery(const TraceSearchFilter &filter) {
    QStringList clauses;
    if (!filter.service.trimmed().isEmpty()) {
        clauses.append(QStringLiteral("resource.service.name=\"%1\"")
                           .arg(escapeDoubleQuoted(filter.service.trimmed())));
    }
    if (!filter.operation.trimmed().isEmpty()) {
        clauses.append(QStringLiteral("name=\"%1\"")
                           .arg(escapeDoubleQuoted(filter.operation.trimmed())));
    }
    if (filter.errorsOnly) {
        clauses.append(QStringLiteral("status=error"));
    }
    if (clauses.isEmpty())
        return {};
    return QStringLiteral("{ ") + clauses.join(QStringLiteral(" && ")) + QStringLiteral(" }");
}

qint64 currentUtcEpochSec() {
    return QDateTime::currentSecsSinceEpoch();
}

} // namespace

QString buildTracingBaseUrl(const ConnectionProfile &profile) {
    const QString rawHost = (profile.transportHost.trimmed().isEmpty()
                                 ? profile.host
                                 : profile.transportHost)
                                .trimmed();
    const int effectivePort = profile.transportPort > 0
        ? profile.transportPort
        : (profile.port > 0 ? profile.port : defaultPortForTracingKind(profile.driver));
    const QString defaultScheme = profile.tls ? QStringLiteral("https") : QStringLiteral("http");

    QString candidate = rawHost;
    const bool hasScheme = candidate.startsWith(QStringLiteral("http://"), Qt::CaseInsensitive) ||
                           candidate.startsWith(QStringLiteral("https://"), Qt::CaseInsensitive);
    if (!hasScheme) {
        candidate = defaultScheme + QStringLiteral("://") + candidate;
    }

    QUrl url(candidate);
    if (!url.isValid() || url.host().isEmpty()) {
        QString cleanHost = rawHost;
        if (cleanHost.contains(QLatin1Char(':')) && !cleanHost.startsWith(QLatin1Char('['))) {
            cleanHost = QLatin1Char('[') + cleanHost + QLatin1Char(']');
        }
        url = QUrl(defaultScheme + QStringLiteral("://") + cleanHost);
    }

    // Never leak embedded credentials in constructed URLs.
    url.setUserInfo(QString());
    url.setQuery(QString());
    url.setFragment(QString());

    if (!hasScheme && url.port() <= 0 && effectivePort > 0) {
        url.setPort(effectivePort);
    }

    QString path = url.path();
    while (path.endsWith(QLatin1Char('/')))
        path.chop(1);
    url.setPath(path);

    QString out = url.toString(QUrl::FullyEncoded);
    while (out.endsWith(QLatin1Char('/')))
        out.chop(1);
    return out;
}

void assignSpanDepths(QVector<TraceSpan> &spans) {
    const int n = int(spans.size());
    if (n == 0)
        return;

    // Sort spans deterministically by startTimeUs then spanId.
    std::stable_sort(spans.begin(), spans.end(), [](const TraceSpan &a, const TraceSpan &b) {
        if (a.startTimeUs != b.startTimeUs)
            return a.startTimeUs < b.startTimeUs;
        return a.spanId < b.spanId;
    });

    QHash<QString, int> idToIndex;
    idToIndex.reserve(n);
    for (int i = 0; i < n; ++i) {
        if (!spans.at(i).spanId.isEmpty() && !idToIndex.contains(spans.at(i).spanId)) {
            idToIndex.insert(spans.at(i).spanId, i);
        }
    }

    QVector<QVector<int>> children(n);
    QVector<int> roots;
    roots.reserve(n);
    for (int i = 0; i < n; ++i) {
        const QString &parentId = spans.at(i).parentSpanId;
        const auto it = parentId.isEmpty() ? idToIndex.constEnd() : idToIndex.constFind(parentId);
        if (it == idToIndex.constEnd() || it.value() == i) {
            roots.append(i);
        } else {
            children[it.value()].append(i);
        }
    }

    QVector<bool> visited(n, false);
    QVector<TraceSpan> ordered;
    ordered.reserve(n);

    auto runDfs = [&](int startIdx) {
        QVector<QPair<int, int>> stack;
        stack.append(qMakePair(startIdx, 0));
        while (!stack.isEmpty()) {
            const QPair<int, int> top = stack.takeLast();
            const int idx = top.first;
            const int depth = qMin(top.second, kMaxDepthLimit);
            if (visited.at(idx))
                continue;
            visited[idx] = true;

            TraceSpan sp = std::move(spans[idx]);
            sp.depth = depth;
            ordered.append(std::move(sp));

            // Push children in reverse order so earliest startTimeUs pops first.
            const QVector<int> &kids = children.at(idx);
            for (int k = int(kids.size()) - 1; k >= 0; --k) {
                const int childIdx = kids.at(k);
                if (!visited.at(childIdx))
                    stack.append(qMakePair(childIdx, depth + 1));
            }
        }
    };

    for (int i = 0; i < int(roots.size()); ++i) {
        if (!visited.at(roots.at(i)))
            runDfs(roots.at(i));
    }
    // Cycle safety: any remaining unvisited spans belong to disconnected cycles.
    for (int i = 0; i < n; ++i) {
        if (!visited.at(i))
            runDfs(i);
    }

    spans = std::move(ordered);
}

QStringList parseJaegerServicesJson(const QByteArray &json) {
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(json, &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject())
        return {};
    const QJsonArray data = doc.object().value(QStringLiteral("data")).toArray();
    QStringList out;
    const int count = qMin(int(data.size()), kMaxMetadataItems);
    out.reserve(count);
    for (int i = 0; i < count; ++i) {
        const QString s = data.at(i).toString().trimmed();
        if (!s.isEmpty())
            out.append(s);
    }
    out.sort(Qt::CaseInsensitive);
    return out;
}

QStringList parseJaegerOperationsJson(const QByteArray &json) {
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(json, &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject())
        return {};
    const QJsonArray data = doc.object().value(QStringLiteral("data")).toArray();
    QStringList out;
    const int count = qMin(int(data.size()), kMaxMetadataItems);
    out.reserve(count);
    for (int i = 0; i < count; ++i) {
        const QJsonValue item = data.at(i);
        QString op;
        if (item.isString()) {
            op = item.toString().trimmed();
        } else if (item.isObject()) {
            op = item.toObject().value(QStringLiteral("name")).toString().trimmed();
        }
        if (!op.isEmpty())
            out.append(op);
    }
    out.sort(Qt::CaseInsensitive);
    return out;
}

TraceSearchResult parseJaegerTracesJson(const QByteArray &json, int maxTraces) {
    TraceSearchResult res;
    const int traceLimit = qBound(1, maxTraces, kTracingMaxTraces);

    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(json, &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) {
        res.error = quesail::trText(QStringLiteral("Jaeger 响应不是合法 JSON：%1"))
                        .arg(err.errorString());
        return res;
    }

    const QJsonObject root = doc.object();
    const QJsonValue errorsVal = root.value(QStringLiteral("errors"));
    if (errorsVal.isArray() && !errorsVal.toArray().isEmpty()) {
        const QJsonObject firstErr = errorsVal.toArray().at(0).toObject();
        const QString msg = firstErr.value(QStringLiteral("msg")).toString().trimmed();
        if (!msg.isEmpty() && !root.value(QStringLiteral("data")).isArray()) {
            res.error = msg;
            return res;
        }
    }

    const QJsonArray data = root.value(QStringLiteral("data")).toArray();
    for (int t = 0; t < int(data.size()); ++t) {
        if (int(res.traces.size()) >= traceLimit) {
            res.truncated = true;
            break;
        }
        const QJsonObject traceObj = data.at(t).toObject();
        TraceRecord trace;
        trace.traceId = traceObj.value(QStringLiteral("traceID")).toString();

        // Parse process map: processID -> (serviceName, tags)
        struct ProcessInfo {
            QString serviceName;
            QVector<TraceTag> tags;
        };
        QHash<QString, ProcessInfo> processes;
        const QJsonObject procMap = traceObj.value(QStringLiteral("processes")).toObject();
        for (auto it = procMap.constBegin(); it != procMap.constEnd(); ++it) {
            const QJsonObject pObj = it.value().toObject();
            ProcessInfo info;
            info.serviceName = pObj.value(QStringLiteral("serviceName")).toString();
            const QJsonArray pTags = pObj.value(QStringLiteral("tags")).toArray();
            info.tags.reserve(int(pTags.size()));
            for (int k = 0; k < int(pTags.size()); ++k) {
                const QJsonObject tagObj = pTags.at(k).toObject();
                info.tags.append(TraceTag{
                    tagObj.value(QStringLiteral("key")).toString(),
                    jsonValueToString(tagObj.value(QStringLiteral("value")))
                });
            }
            processes.insert(it.key(), std::move(info));
        }

        const QJsonArray spansArr = traceObj.value(QStringLiteral("spans")).toArray();
        const int spanCount = qMin(int(spansArr.size()), kTracingMaxSpansPerTrace);
        if (int(spansArr.size()) > kTracingMaxSpansPerTrace)
            res.truncated = true;
        trace.spans.reserve(spanCount);

        for (int s = 0; s < spanCount; ++s) {
            const QJsonObject spObj = spansArr.at(s).toObject();
            TraceSpan sp;
            sp.traceId = spObj.value(QStringLiteral("traceID")).toString(trace.traceId);
            sp.spanId = spObj.value(QStringLiteral("spanID")).toString();
            sp.operationName = spObj.value(QStringLiteral("operationName")).toString();
            sp.startTimeUs = jsonToInt64(spObj.value(QStringLiteral("startTime")), 0);
            sp.durationUs = qMax<qint64>(0, jsonToInt64(spObj.value(QStringLiteral("duration")), 0));

            const QJsonArray refs = spObj.value(QStringLiteral("references")).toArray();
            for (int r = 0; r < int(refs.size()); ++r) {
                const QJsonObject refObj = refs.at(r).toObject();
                if (refObj.value(QStringLiteral("refType")).toString() == QLatin1String("CHILD_OF")) {
                    sp.parentSpanId = refObj.value(QStringLiteral("spanID")).toString();
                    break;
                }
            }
            if (sp.parentSpanId.isEmpty()) {
                sp.parentSpanId = spObj.value(QStringLiteral("parentSpanID")).toString();
            }

            const QString processId = spObj.value(QStringLiteral("processID")).toString();
            const auto pIt = processes.constFind(processId);
            if (pIt != processes.constEnd()) {
                sp.serviceName = pIt.value().serviceName;
                sp.processTags = pIt.value().tags;
            }

            const QJsonArray tagsArr = spObj.value(QStringLiteral("tags")).toArray();
            sp.tags.reserve(int(tagsArr.size()));
            for (int k = 0; k < int(tagsArr.size()); ++k) {
                const QJsonObject tagObj = tagsArr.at(k).toObject();
                sp.tags.append(TraceTag{
                    tagObj.value(QStringLiteral("key")).toString(),
                    jsonValueToString(tagObj.value(QStringLiteral("value")))
                });
            }
            sp.isError = tagListIndicatesError(sp.tags);

            const QJsonArray logsArr = spObj.value(QStringLiteral("logs")).toArray();
            sp.logs.reserve(int(logsArr.size()));
            for (int l = 0; l < int(logsArr.size()); ++l) {
                const QJsonObject logObj = logsArr.at(l).toObject();
                TraceLogEvent ev;
                ev.timestampUs = jsonToInt64(logObj.value(QStringLiteral("timestamp")), 0);
                const QJsonArray fieldsArr = logObj.value(QStringLiteral("fields")).toArray();
                ev.fields.reserve(int(fieldsArr.size()));
                for (int f = 0; f < int(fieldsArr.size()); ++f) {
                    const QJsonObject fObj = fieldsArr.at(f).toObject();
                    const QString key = fObj.value(QStringLiteral("key")).toString();
                    const QString val = jsonValueToString(fObj.value(QStringLiteral("value")));
                    if (ev.name.isEmpty() &&
                        (key == QLatin1String("event") || key == QLatin1String("name"))) {
                        ev.name = val;
                    }
                    ev.fields.append(TraceTag{key, val});
                }
                if (ev.name.isEmpty()) {
                    for (int f = 0; f < int(ev.fields.size()); ++f) {
                        if (ev.fields.at(f).key == QLatin1String("message")) {
                            ev.name = ev.fields.at(f).value.left(80);
                            break;
                        }
                    }
                }
                if (ev.name.isEmpty())
                    ev.name = QStringLiteral("log");
                sp.logs.append(std::move(ev));
            }

            sp.rawJson = QString::fromUtf8(QJsonDocument(spObj).toJson(QJsonDocument::Indented));
            trace.spans.append(std::move(sp));
        }

        assignSpanDepths(trace.spans);
        recomputeTraceSummary(trace);
        res.traces.append(std::move(trace));
    }

    std::stable_sort(res.traces.begin(), res.traces.end(),
                     [](const TraceRecord &a, const TraceRecord &b) {
                         return a.startTimeUs > b.startTimeUs;
                     });
    res.ok = true;
    return res;
}

QStringList parseTempoTagValuesJson(const QByteArray &json) {
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(json, &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject())
        return {};
    const QJsonObject root = doc.object();
    QJsonArray arr = root.value(QStringLiteral("tagValues")).toArray();
    if (arr.isEmpty())
        arr = root.value(QStringLiteral("values")).toArray();
    QStringList out;
    const int count = qMin(int(arr.size()), kMaxMetadataItems);
    out.reserve(count);
    for (int i = 0; i < count; ++i) {
        const QJsonValue item = arr.at(i);
        const QString val = item.isObject()
            ? item.toObject().value(QStringLiteral("value")).toString().trimmed()
            : item.toString().trimmed();
        if (!val.isEmpty())
            out.append(val);
    }
    out.sort(Qt::CaseInsensitive);
    return out;
}

TraceSearchResult parseTempoSearchJson(const QByteArray &json, int maxTraces) {
    TraceSearchResult res;
    const int traceLimit = qBound(1, maxTraces, kTracingMaxTraces);

    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(json, &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) {
        res.error = quesail::trText(QStringLiteral("Grafana Tempo 响应不是合法 JSON：%1"))
                        .arg(err.errorString());
        return res;
    }

    const QJsonObject root = doc.object();
    const QJsonArray traces = root.value(QStringLiteral("traces")).toArray();
    for (int i = 0; i < int(traces.size()); ++i) {
        if (int(res.traces.size()) >= traceLimit) {
            res.truncated = true;
            break;
        }
        const QJsonObject obj = traces.at(i).toObject();
        TraceRecord rec;
        rec.traceId = obj.value(QStringLiteral("traceID")).toString();
        if (rec.traceId.isEmpty())
            rec.traceId = obj.value(QStringLiteral("traceId")).toString();
        rec.rootService = obj.value(QStringLiteral("rootServiceName")).toString();
        rec.rootOperation = obj.value(QStringLiteral("rootTraceName")).toString();

        const qint64 startNs = jsonToInt64(obj.value(QStringLiteral("startTimeUnixNano")), 0);
        rec.startTimeUs = startNs > 0 ? (startNs / 1000LL) : 0;

        const QJsonValue durMsVal = obj.value(QStringLiteral("durationMs"));
        if (!durMsVal.isUndefined() && !durMsVal.isNull()) {
            rec.durationUs = qMax<qint64>(0, qint64(durMsVal.toDouble() * 1000.0));
        }

        // Tempo may provide matched span count via spanSet or spanSets.
        int matchedSpans = 0;
        const QJsonObject spanSet = obj.value(QStringLiteral("spanSet")).toObject();
        if (!spanSet.isEmpty()) {
            matchedSpans += int(jsonToInt64(spanSet.value(QStringLiteral("matched")),
                                            qint64(spanSet.value(QStringLiteral("spans")).toArray().size())));
        }
        const QJsonArray spanSets = obj.value(QStringLiteral("spanSets")).toArray();
        for (int s = 0; s < int(spanSets.size()); ++s) {
            const QJsonObject ss = spanSets.at(s).toObject();
            matchedSpans += int(jsonToInt64(ss.value(QStringLiteral("matched")),
                                            qint64(ss.value(QStringLiteral("spans")).toArray().size())));
        }
        rec.spanCount = matchedSpans;

        res.traces.append(std::move(rec));
    }

    std::stable_sort(res.traces.begin(), res.traces.end(),
                     [](const TraceRecord &a, const TraceRecord &b) {
                         return a.startTimeUs > b.startTimeUs;
                     });
    res.ok = true;
    return res;
}

std::optional<TraceRecord> parseTempoOtlpTraceJson(const QByteArray &json) {
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(json, &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject())
        return std::nullopt;

    const QJsonObject root = doc.object();
    QJsonArray batches = root.value(QStringLiteral("batches")).toArray();
    if (batches.isEmpty())
        batches = root.value(QStringLiteral("resourceSpans")).toArray();
    if (batches.isEmpty())
        return std::nullopt;

    TraceRecord record;
    for (int b = 0; b < int(batches.size()); ++b) {
        if (int(record.spans.size()) >= kTracingMaxSpansPerTrace)
            break;
        const QJsonObject batchObj = batches.at(b).toObject();
        const QJsonObject resourceObj = batchObj.value(QStringLiteral("resource")).toObject();
        const QJsonArray resAttrs = resourceObj.value(QStringLiteral("attributes")).toArray();

        QString serviceName;
        QVector<TraceTag> processTags;
        processTags.reserve(int(resAttrs.size()));
        for (int a = 0; a < int(resAttrs.size()); ++a) {
            const QJsonObject attrObj = resAttrs.at(a).toObject();
            const QString key = attrObj.value(QStringLiteral("key")).toString();
            const QString val = otlpAnyValueToString(attrObj.value(QStringLiteral("value")).toObject());
            if (key == QLatin1String("service.name"))
                serviceName = val;
            processTags.append(TraceTag{key, val});
        }

        QJsonArray scopeSpans = batchObj.value(QStringLiteral("scopeSpans")).toArray();
        if (scopeSpans.isEmpty())
            scopeSpans = batchObj.value(QStringLiteral("instrumentationLibrarySpans")).toArray();

        for (int sc = 0; sc < int(scopeSpans.size()); ++sc) {
            if (int(record.spans.size()) >= kTracingMaxSpansPerTrace)
                break;
            const QJsonArray spansArr = scopeSpans.at(sc).toObject().value(QStringLiteral("spans")).toArray();
            for (int s = 0; s < int(spansArr.size()); ++s) {
                if (int(record.spans.size()) >= kTracingMaxSpansPerTrace)
                    break;
                const QJsonObject spObj = spansArr.at(s).toObject();
                TraceSpan sp;
                sp.traceId = spObj.value(QStringLiteral("traceId")).toString();
                if (sp.traceId.isEmpty())
                    sp.traceId = spObj.value(QStringLiteral("traceID")).toString();
                sp.spanId = spObj.value(QStringLiteral("spanId")).toString();
                if (sp.spanId.isEmpty())
                    sp.spanId = spObj.value(QStringLiteral("spanID")).toString();
                sp.parentSpanId = spObj.value(QStringLiteral("parentSpanId")).toString();
                if (sp.parentSpanId.isEmpty())
                    sp.parentSpanId = spObj.value(QStringLiteral("parentSpanID")).toString();
                sp.serviceName = serviceName;
                sp.operationName = spObj.value(QStringLiteral("name")).toString();
                sp.processTags = processTags;

                const qint64 startNs = jsonToInt64(spObj.value(QStringLiteral("startTimeUnixNano")), 0);
                const qint64 endNs = jsonToInt64(spObj.value(QStringLiteral("endTimeUnixNano")), 0);
                sp.startTimeUs = startNs > 0 ? (startNs / 1000LL) : 0;
                sp.durationUs = (endNs > startNs && startNs > 0) ? ((endNs - startNs) / 1000LL) : 0;

                const QJsonArray attrs = spObj.value(QStringLiteral("attributes")).toArray();
                sp.tags.reserve(int(attrs.size()));
                for (int k = 0; k < int(attrs.size()); ++k) {
                    const QJsonObject attrObj = attrs.at(k).toObject();
                    sp.tags.append(TraceTag{
                        attrObj.value(QStringLiteral("key")).toString(),
                        otlpAnyValueToString(attrObj.value(QStringLiteral("value")).toObject())
                    });
                }

                const QJsonObject statusObj = spObj.value(QStringLiteral("status")).toObject();
                const QJsonValue codeVal = statusObj.value(QStringLiteral("code"));
                const bool statusError =
                    (codeVal.isDouble() && jsonInteger(codeVal, 0) == 2) ||
                    (codeVal.isString() &&
                     (codeVal.toString().compare(QStringLiteral("STATUS_CODE_ERROR"), Qt::CaseInsensitive) == 0 ||
                      codeVal.toString().compare(QStringLiteral("ERROR"), Qt::CaseInsensitive) == 0 ||
                      codeVal.toString() == QLatin1String("2")));
                sp.isError = statusError || tagListIndicatesError(sp.tags);

                const QJsonArray events = spObj.value(QStringLiteral("events")).toArray();
                sp.logs.reserve(int(events.size()));
                for (int e = 0; e < int(events.size()); ++e) {
                    const QJsonObject evObj = events.at(e).toObject();
                    TraceLogEvent ev;
                    const qint64 evNs = jsonToInt64(evObj.value(QStringLiteral("timeUnixNano")), 0);
                    ev.timestampUs = evNs > 0 ? (evNs / 1000LL) : 0;
                    ev.name = evObj.value(QStringLiteral("name")).toString();
                    if (ev.name.isEmpty())
                        ev.name = QStringLiteral("event");
                    const QJsonArray evAttrs = evObj.value(QStringLiteral("attributes")).toArray();
                    ev.fields.reserve(int(evAttrs.size()));
                    for (int f = 0; f < int(evAttrs.size()); ++f) {
                        const QJsonObject fObj = evAttrs.at(f).toObject();
                        ev.fields.append(TraceTag{
                            fObj.value(QStringLiteral("key")).toString(),
                            otlpAnyValueToString(fObj.value(QStringLiteral("value")).toObject())
                        });
                    }
                    sp.logs.append(std::move(ev));
                }

                sp.rawJson = QString::fromUtf8(QJsonDocument(spObj).toJson(QJsonDocument::Indented));
                record.spans.append(std::move(sp));
            }
        }
    }

    if (record.spans.isEmpty())
        return std::nullopt;

    assignSpanDepths(record.spans);
    recomputeTraceSummary(record);
    return record;
}

bool testTracingConnection(const ConnectionProfile &profile,
                           QString *serverInfoOut,
                           QString *errorOut,
                           int timeoutMs,
                           const Cancellation &cancel) {
    const QString base = buildTracingBaseUrl(profile);
    if (profile.driver == DatabaseKind::Jaeger) {
        const auto resp = httpGetBounded(profile, base + QStringLiteral("/api/services"), timeoutMs, cancel);
        if (!resp.ok) {
            if (errorOut) *errorOut = resp.error;
            return false;
        }
        const QStringList services = parseJaegerServicesJson(resp.body);
        if (serverInfoOut) {
            *serverInfoOut = quesail::trText(QStringLiteral("Jaeger 已连接（%1 个服务）"))
                                 .arg(int(services.size()));
        }
        return true;
    }

    if (profile.driver == DatabaseKind::GrafanaTempo) {
        auto resp = httpGetBounded(profile, base + QStringLiteral("/ready"), timeoutMs, cancel);
        if (!resp.ok && !resp.cancelled && resp.statusCode == 404) {
            resp = httpGetBounded(profile, base + QStringLiteral("/api/search/tags"), timeoutMs, cancel);
        }
        if (!resp.ok) {
            if (errorOut) *errorOut = resp.error;
            return false;
        }
        if (serverInfoOut) {
            const QString readyText = QString::fromUtf8(resp.body.left(64)).trimmed();
            *serverInfoOut = readyText.isEmpty()
                ? quesail::trText(QStringLiteral("Grafana Tempo 已连接"))
                : quesail::trText(QStringLiteral("Grafana Tempo 已连接（%1）")).arg(readyText);
        }
        return true;
    }

    if (errorOut)
        *errorOut = quesail::trText(QStringLiteral("不支持的链路追踪引擎类型"));
    return false;
}

QStringList fetchTracingServices(const ConnectionProfile &profile,
                                 QString *errorOut,
                                 const Cancellation &cancel) {
    const QString base = buildTracingBaseUrl(profile);
    if (profile.driver == DatabaseKind::Jaeger) {
        const auto resp = httpGetBounded(profile, base + QStringLiteral("/api/services"), 0, cancel);
        if (!resp.ok) {
            if (errorOut) *errorOut = resp.error;
            return {};
        }
        return parseJaegerServicesJson(resp.body);
    }

    if (profile.driver == DatabaseKind::GrafanaTempo) {
        auto resp = httpGetBounded(profile,
                                   base + QStringLiteral("/api/search/tag/service.name/values"),
                                   0,
                                   cancel);
        if (!resp.ok && !resp.cancelled && resp.statusCode == 404) {
            resp = httpGetBounded(profile,
                                  base + QStringLiteral("/api/v2/search/tag/service.name/values"),
                                  0,
                                  cancel);
        }
        if (!resp.ok) {
            if (errorOut) *errorOut = resp.error;
            return {};
        }
        return parseTempoTagValuesJson(resp.body);
    }

    if (errorOut)
        *errorOut = quesail::trText(QStringLiteral("不支持的链路追踪引擎类型"));
    return {};
}

QStringList fetchTracingOperations(const ConnectionProfile &profile,
                                   const QString &service,
                                   QString *errorOut,
                                   const Cancellation &cancel) {
    const QString base = buildTracingBaseUrl(profile);
    const QString trimmedService = service.trimmed();

    if (profile.driver == DatabaseKind::Jaeger) {
        if (trimmedService.isEmpty())
            return {};
        const QString url = base + QStringLiteral("/api/services/") +
                            QString::fromLatin1(encodePathSegment(trimmedService)) +
                            QStringLiteral("/operations");
        auto resp = httpGetBounded(profile, url, 0, cancel);
        if (!resp.ok && !resp.cancelled && resp.statusCode == 404) {
            const QString fallback = base + QStringLiteral("/api/operations?service=") +
                                     QString::fromLatin1(encodeQueryComponent(trimmedService));
            resp = httpGetBounded(profile, fallback, 0, cancel);
        }
        if (!resp.ok) {
            if (errorOut) *errorOut = resp.error;
            return {};
        }
        return parseJaegerOperationsJson(resp.body);
    }

    if (profile.driver == DatabaseKind::GrafanaTempo) {
        QString url = base + QStringLiteral("/api/search/tag/name/values");
        if (!trimmedService.isEmpty()) {
            const QString traceQl = QStringLiteral("{ resource.service.name=\"%1\" }")
                                        .arg(escapeDoubleQuoted(trimmedService));
            url += QStringLiteral("?q=") + QString::fromLatin1(encodeQueryComponent(traceQl));
        }
        auto resp = httpGetBounded(profile, url, 0, cancel);
        if (!resp.ok && !resp.cancelled && (resp.statusCode == 400 || resp.statusCode == 404)) {
            resp = httpGetBounded(profile, base + QStringLiteral("/api/search/tag/name/values"), 0, cancel);
        }
        if (!resp.ok) {
            if (errorOut) *errorOut = resp.error;
            return {};
        }
        return parseTempoTagValuesJson(resp.body);
    }

    if (errorOut)
        *errorOut = quesail::trText(QStringLiteral("不支持的链路追踪引擎类型"));
    return {};
}

TraceSearchResult searchTraces(const ConnectionProfile &profile,
                               const TraceSearchFilter &filter,
                               const Cancellation &cancel) {
    QElapsedTimer timer;
    timer.start();

    const QString base = buildTracingBaseUrl(profile);
    const int limit = qBound(1, filter.limit > 0 ? filter.limit : 50, kTracingMaxTraces);
    const int lookbackSec = qMax(60, filter.lookbackSec > 0 ? filter.lookbackSec : 3600);
    const qint64 endSec = currentUtcEpochSec();
    const qint64 startSec = qMax<qint64>(0, endSec - lookbackSec);

    if (profile.driver == DatabaseKind::Jaeger) {
        QStringList params;
        if (!filter.service.trimmed().isEmpty()) {
            params.append(QStringLiteral("service=") +
                          QString::fromLatin1(encodeQueryComponent(filter.service.trimmed())));
        }
        if (!filter.operation.trimmed().isEmpty()) {
            params.append(QStringLiteral("operation=") +
                          QString::fromLatin1(encodeQueryComponent(filter.operation.trimmed())));
        }
        params.append(QStringLiteral("lookback=") + formatJaegerLookback(lookbackSec));
        params.append(QStringLiteral("start=") + QString::number(startSec * 1000000LL));
        params.append(QStringLiteral("end=") + QString::number(endSec * 1000000LL));
        if (filter.minDurationMs > 0) {
            params.append(QStringLiteral("minDuration=%1ms").arg(filter.minDurationMs));
        }
        if (filter.maxDurationMs > 0) {
            params.append(QStringLiteral("maxDuration=%1ms").arg(filter.maxDurationMs));
        }
        if (filter.errorsOnly) {
            params.append(QStringLiteral("tags=") +
                          QString::fromLatin1(encodeQueryComponent(QStringLiteral("{\"error\":\"true\"}"))));
        }
        params.append(QStringLiteral("limit=%1").arg(limit));

        const QString url = base + QStringLiteral("/api/traces?") + params.join(QLatin1Char('&'));
        const auto resp = httpGetBounded(profile, url, 0, cancel);
        if (!resp.ok) {
            TraceSearchResult err;
            err.error = resp.error;
            err.elapsedMs = timer.elapsed();
            return err;
        }
        TraceSearchResult parsed = parseJaegerTracesJson(resp.body, limit);
        if (resp.truncated)
            parsed.truncated = true;
        if (filter.errorsOnly && parsed.ok) {
            QVector<TraceRecord> filtered;
            filtered.reserve(int(parsed.traces.size()));
            for (int i = 0; i < int(parsed.traces.size()); ++i) {
                if (parsed.traces.at(i).errorCount > 0)
                    filtered.append(std::move(parsed.traces[i]));
            }
            parsed.traces = std::move(filtered);
        }
        parsed.elapsedMs = timer.elapsed();
        return parsed;
    }

    if (profile.driver == DatabaseKind::GrafanaTempo) {
        QStringList params;
        const QString traceQl = buildTempoTraceQlQuery(filter);
        if (!traceQl.isEmpty()) {
            params.append(QStringLiteral("q=") +
                          QString::fromLatin1(encodeQueryComponent(traceQl)));
        }
        if (filter.minDurationMs > 0) {
            params.append(QStringLiteral("minDuration=%1ms").arg(filter.minDurationMs));
        }
        if (filter.maxDurationMs > 0) {
            params.append(QStringLiteral("maxDuration=%1ms").arg(filter.maxDurationMs));
        }
        params.append(QStringLiteral("start=") + QString::number(startSec));
        params.append(QStringLiteral("end=") + QString::number(endSec));
        params.append(QStringLiteral("limit=%1").arg(limit));

        const QString url = base + QStringLiteral("/api/search?") + params.join(QLatin1Char('&'));
        const auto resp = httpGetBounded(profile, url, 0, cancel);
        if (!resp.ok) {
            TraceSearchResult err;
            err.error = resp.error;
            err.elapsedMs = timer.elapsed();
            return err;
        }
        TraceSearchResult parsed = parseTempoSearchJson(resp.body, limit);
        if (resp.truncated)
            parsed.truncated = true;
        parsed.elapsedMs = timer.elapsed();
        return parsed;
    }

    TraceSearchResult err;
    err.error = quesail::trText(QStringLiteral("不支持的链路追踪引擎类型"));
    err.elapsedMs = timer.elapsed();
    return err;
}

std::optional<TraceRecord> fetchTraceById(const ConnectionProfile &profile,
                                          const QString &traceId,
                                          QString *errorOut,
                                          const Cancellation &cancel) {
    const QString trimmedId = traceId.trimmed();
    if (trimmedId.isEmpty()) {
        if (errorOut) *errorOut = quesail::trText(QStringLiteral("Trace ID 不能为空"));
        return std::nullopt;
    }

    const QString base = buildTracingBaseUrl(profile);
    const QString url = base + QStringLiteral("/api/traces/") +
                        QString::fromLatin1(encodePathSegment(trimmedId));
    const auto resp = httpGetBounded(profile, url, 0, cancel);
    if (!resp.ok) {
        if (errorOut) *errorOut = resp.error;
        return std::nullopt;
    }

    if (profile.driver == DatabaseKind::Jaeger) {
        const TraceSearchResult parsed = parseJaegerTracesJson(resp.body, 1);
        if (!parsed.ok || parsed.traces.isEmpty()) {
            if (errorOut) {
                *errorOut = parsed.error.isEmpty()
                    ? quesail::trText(QStringLiteral("未找到链路：%1")).arg(trimmedId)
                    : parsed.error;
            }
            return std::nullopt;
        }
        return parsed.traces.at(0);
    }

    if (profile.driver == DatabaseKind::GrafanaTempo) {
        auto parsed = parseTempoOtlpTraceJson(resp.body);
        if (!parsed.has_value()) {
            if (errorOut) {
                *errorOut = quesail::trText(QStringLiteral("无法解析 Grafana Tempo 链路数据"));
            }
            return std::nullopt;
        }
        return parsed;
    }

    if (errorOut)
        *errorOut = quesail::trText(QStringLiteral("不支持的链路追踪引擎类型"));
    return std::nullopt;
}

} // namespace quesail
