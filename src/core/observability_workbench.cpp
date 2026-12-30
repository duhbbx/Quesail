// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/observability_workbench.hpp"
#include "quesail/i18n.hpp"

#include <QDateTime>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkProxy>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QRegularExpression>
#include <QSet>
#include <QSslCertificate>
#include <QSslConfiguration>
#include <QSslError>
#include <QTimer>
#include <QUrl>

#include <algorithm>
#include <cmath>
#include <limits>

namespace quesail {
namespace {

constexpr int kMaxMetadataItems = 500;
constexpr int kMaxLabelValueFetch = 16;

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

QString formatLabelsSummary(const QMap<QString, QString> &labels, const QString &excludeKey = {}) {
    QStringList parts;
    for (auto it = labels.constBegin(); it != labels.constEnd(); ++it) {
        if (!excludeKey.isEmpty() && it.key() == excludeKey)
            continue;
        parts.append(QStringLiteral("%1=\"%2\"").arg(it.key(), it.value()));
    }
    return QLatin1Char('{') + parts.join(QStringLiteral(", ")) + QLatin1Char('}');
}

QString formatEpochMsUtc(qint64 epochMs) {
    if (epochMs <= 0)
        return {};
    return QDateTime::fromMSecsSinceEpoch(epochMs, Qt::UTC)
        .toString(QStringLiteral("yyyy-MM-dd HH:mm:ss.zzz"));
}

qint64 parseIsoTimeToNs(const QString &text, QString &displayText) {
    const QString trimmed = text.trimmed();
    if (trimmed.isEmpty())
        return 0;

    // Handle pure integer epoch timestamps (seconds, ms, or ns).
    bool okNum = false;
    const qint64 numVal = trimmed.toLongLong(&okNum);
    if (okNum && numVal > 0) {
        qint64 ns = numVal;
        if (numVal < 10000000000LL)
            ns = numVal * 1000000000LL;
        else if (numVal < 10000000000000LL)
            ns = numVal * 1000000LL;
        else if (numVal < 10000000000000000LL)
            ns = numVal * 1000LL;
        displayText = formatEpochMsUtc(ns / 1000000LL);
        return ns;
    }

    const QDateTime dt = QDateTime::fromString(trimmed, Qt::ISODateWithMs);
    if (dt.isValid()) {
        const qint64 ms = dt.toUTC().toMSecsSinceEpoch();
        displayText = formatEpochMsUtc(ms);
        return ms * 1000000LL;
    }
    const QDateTime dtBasic = QDateTime::fromString(trimmed, Qt::ISODate);
    if (dtBasic.isValid()) {
        const qint64 ms = dtBasic.toUTC().toMSecsSinceEpoch();
        displayText = formatEpochMsUtc(ms);
        return ms * 1000000LL;
    }
    displayText = trimmed;
    return 0;
}

QString normalizeSeverityToken(const QString &raw) {
    const QString upper = raw.trimmed().toUpper();
    if (upper.isEmpty())
        return {};
    if (upper == QLatin1String("ERROR") || upper == QLatin1String("ERR") ||
        upper == QLatin1String("FATAL") || upper == QLatin1String("PANIC") ||
        upper == QLatin1String("CRIT") || upper == QLatin1String("CRITICAL") ||
        upper == QLatin1String("SEVERE") || upper == QLatin1String("EMERGENCY") ||
        upper == QLatin1String("ALERT")) {
        return QStringLiteral("ERROR");
    }
    if (upper == QLatin1String("WARN") || upper == QLatin1String("WARNING")) {
        return QStringLiteral("WARN");
    }
    if (upper == QLatin1String("INFO") || upper == QLatin1String("INFORMATION") ||
        upper == QLatin1String("NOTICE")) {
        return QStringLiteral("INFO");
    }
    if (upper == QLatin1String("DEBUG") || upper == QLatin1String("DBG") ||
        upper == QLatin1String("TRACE")) {
        return QStringLiteral("DEBUG");
    }
    return {};
}

bool parseFiniteDouble(const QJsonValue &val, double &out) {
    double parsed = 0.0;
    if (val.isDouble()) {
        parsed = val.toDouble();
    } else if (val.isString()) {
        const QString s = val.toString().trimmed();
        if (s.compare(QStringLiteral("NaN"), Qt::CaseInsensitive) == 0 ||
            s.compare(QStringLiteral("+Inf"), Qt::CaseInsensitive) == 0 ||
            s.compare(QStringLiteral("-Inf"), Qt::CaseInsensitive) == 0 ||
            s.compare(QStringLiteral("Inf"), Qt::CaseInsensitive) == 0) {
            return false;
        }
        bool ok = false;
        parsed = s.toDouble(&ok);
        if (!ok)
            return false;
    } else {
        return false;
    }
    if (!std::isfinite(parsed))
        return false;
    out = parsed;
    return true;
}

void computeSeriesStats(ObservabilitySeries &series) {
    if (series.points.isEmpty()) {
        series.minValue = 0.0;
        series.maxValue = 0.0;
        series.avgValue = 0.0;
        series.lastValue = 0.0;
        return;
    }
    double minV = std::numeric_limits<double>::infinity();
    double maxV = -std::numeric_limits<double>::infinity();
    double sum = 0.0;
    int count = 0;
    double lastV = 0.0;
    for (const auto &pt : series.points) {
        if (!std::isfinite(pt.value))
            continue;
        if (pt.value < minV) minV = pt.value;
        if (pt.value > maxV) maxV = pt.value;
        sum += pt.value;
        lastV = pt.value;
        ++count;
    }
    if (count == 0) {
        series.minValue = 0.0;
        series.maxValue = 0.0;
        series.avgValue = 0.0;
        series.lastValue = 0.0;
        return;
    }
    series.minValue = minV;
    series.maxValue = maxV;
    series.avgValue = sum / double(count);
    series.lastValue = lastV;
}

QString jsonValueToString(const QJsonValue &val) {
    if (val.isString())
        return val.toString();
    if (val.isBool())
        return val.toBool() ? QStringLiteral("true") : QStringLiteral("false");
    if (val.isDouble())
        return QString::number(val.toDouble(), 'g', 12);
    if (val.isObject())
        return QString::fromUtf8(QJsonDocument(val.toObject()).toJson(QJsonDocument::Compact));
    if (val.isArray())
        return QString::fromUtf8(QJsonDocument(val.toArray()).toJson(QJsonDocument::Compact));
    return {};
}

struct HttpFetchOutcome {
    bool ok = false;
    int statusCode = 0;
    QByteArray body;
    bool truncated = false;
    QString error;
};

HttpFetchOutcome httpGetBounded(const ConnectionProfile &profile, const QString &urlText) {
    HttpFetchOutcome outcome;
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
    req.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("Quesail/Observability"));
    req.setRawHeader(QByteArrayLiteral("Accept"),
                     QByteArrayLiteral("application/json, application/x-ndjson, */*"));

    // Credentials remain strictly in memory for this request.
    if (!profile.user.isEmpty()) {
        const QByteArray token = (profile.user + QLatin1Char(':') + profile.password).toUtf8().toBase64();
        req.setRawHeader(QByteArrayLiteral("Authorization"), QByteArrayLiteral("Basic ") + token);
    } else if (!profile.password.isEmpty()) {
        req.setRawHeader(QByteArrayLiteral("Authorization"),
                         QByteArrayLiteral("Bearer ") + profile.password.toUtf8());
    }

    if (profile.driver == DatabaseKind::GrafanaLoki && !profile.database.trimmed().isEmpty()) {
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

    const int timeoutMs = profile.advanced.connectTimeout > 0
        ? qBound(3000, profile.advanced.connectTimeout * 1000, kObservabilityHttpTimeoutMs)
        : kObservabilityHttpTimeoutMs;

    QEventLoop loop;
    QTimer timer;
    timer.setSingleShot(true);
    bool timedOut = false;
    bool overflowed = false;

    QNetworkReply *reply = nam.get(req);
    if (skipTlsVerify) {
        QObject::connect(reply, &QNetworkReply::sslErrors, reply,
                         [reply](const QList<QSslError> &) { reply->ignoreSslErrors(); });
    }

    QObject::connect(reply, &QNetworkReply::readyRead, &loop, [&]() {
        const qint64 remaining = kObservabilityMaxReplyBytes - qint64(outcome.body.size());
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
    QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);

    timer.start(timeoutMs);
    loop.exec();
    timer.stop();

    if (!overflowed && reply->bytesAvailable() > 0) {
        const qint64 remaining = kObservabilityMaxReplyBytes - qint64(outcome.body.size());
        if (remaining > 0) {
            const QByteArray tail = reply->read(remaining);
            outcome.body.append(tail);
        } else {
            outcome.truncated = true;
            overflowed = true;
        }
    }

    outcome.statusCode = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    const QNetworkReply::NetworkError netErr = reply->error();
    const QString netErrStr = reply->errorString();
    reply->deleteLater();

    if (timedOut) {
        outcome.error = quesail::trText(QStringLiteral("请求超时（%1 秒）")).arg(timeoutMs / 1000);
        return outcome;
    }
    if (overflowed) {
        outcome.error = quesail::trText(QStringLiteral("响应体超过 %1 MB 上限，已截断")).arg(kObservabilityMaxReplyBytes / (1024 * 1024));
        return outcome;
    }
    if (outcome.statusCode == 401 || outcome.statusCode == 403) {
        outcome.error = quesail::trText(QStringLiteral("认证失败（HTTP %1），请检查用户名/密码或令牌")).arg(outcome.statusCode);
        return outcome;
    }
    if (outcome.statusCode >= 400) {
        const QString snippet = QString::fromUtf8(outcome.body.left(512)).trimmed();
        outcome.error = snippet.isEmpty()
            ? quesail::trText(QStringLiteral("服务端返回 HTTP %1")).arg(outcome.statusCode)
            : quesail::trText(QStringLiteral("服务端返回 HTTP %1：%2")).arg(outcome.statusCode).arg(snippet);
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

int defaultPortForKind(DatabaseKind kind) {
    switch (kind) {
    case DatabaseKind::Prometheus: return 9090;
    case DatabaseKind::GrafanaLoki: return 3100;
    case DatabaseKind::VictoriaLogs: return 9428;
    default: return 0;
    }
}

} // namespace

QVector<ObservabilityTimeRangeOption> observabilityTimeRangeOptions() {
    return QVector<ObservabilityTimeRangeOption>{
        {ObservabilityTimeRange::Last5m,  QStringLiteral("5m"),  QStringLiteral("5 分钟"),  300,    15},
        {ObservabilityTimeRange::Last15m, QStringLiteral("15m"), QStringLiteral("15 分钟"), 900,    15},
        {ObservabilityTimeRange::Last1h,  QStringLiteral("1h"),  QStringLiteral("1 小时"),  3600,   30},
        {ObservabilityTimeRange::Last6h,  QStringLiteral("6h"),  QStringLiteral("6 小时"),  21600,  120},
        {ObservabilityTimeRange::Last24h, QStringLiteral("24h"), QStringLiteral("24 小时"), 86400,  300},
        {ObservabilityTimeRange::Last7d,  QStringLiteral("7d"),  QStringLiteral("7 天"),    604800, 1800},
    };
}

ObservabilityTimeWindow observabilityRangeWindow(ObservabilityTimeRange range, qint64 nowEpochSec) {
    const qint64 endSec = nowEpochSec > 0 ? nowEpochSec : QDateTime::currentSecsSinceEpoch();
    const auto opts = observabilityTimeRangeOptions();
    for (const auto &opt : opts) {
        if (opt.range == range) {
            return ObservabilityTimeWindow{qMax<qint64>(0, endSec - opt.durationSec), endSec, opt.suggestedStepSec};
        }
    }
    return ObservabilityTimeWindow{qMax<qint64>(0, endSec - 3600), endSec, 30};
}

QString formatObservabilityDurationSec(int stepSec) {
    if (stepSec <= 0)
        return QStringLiteral("15s");
    if (stepSec % 86400 == 0)
        return QStringLiteral("%1d").arg(stepSec / 86400);
    if (stepSec % 3600 == 0)
        return QStringLiteral("%1h").arg(stepSec / 3600);
    if (stepSec % 60 == 0)
        return QStringLiteral("%1m").arg(stepSec / 60);
    return QStringLiteral("%1s").arg(stepSec);
}

QString buildObservabilityBaseUrl(const ConnectionProfile &profile) {
    const QString rawHost = (profile.transportHost.trimmed().isEmpty()
                                 ? profile.host
                                 : profile.transportHost)
                                .trimmed();
    const int effectivePort = profile.transportPort > 0
        ? profile.transportPort
        : (profile.port > 0 ? profile.port : defaultPortForKind(profile.driver));
    const QString defaultScheme = profile.tls ? QStringLiteral("https") : QStringLiteral("http");

    QString candidate = rawHost;
    const bool hasScheme = candidate.startsWith(QStringLiteral("http://"), Qt::CaseInsensitive) ||
                           candidate.startsWith(QStringLiteral("https://"), Qt::CaseInsensitive);
    if (!hasScheme) {
        candidate = defaultScheme + QStringLiteral("://") + candidate;
    }

    QUrl url(candidate);
    if (!url.isValid() || url.host().isEmpty()) {
        // Fallback for bare IPv6 literal without brackets.
        QString cleanHost = rawHost;
        if (cleanHost.contains(QLatin1Char(':')) && !cleanHost.startsWith(QLatin1Char('['))) {
            cleanHost = QLatin1Char('[') + cleanHost + QLatin1Char(']');
        }
        url = QUrl(defaultScheme + QStringLiteral("://") + cleanHost);
    }

    // Strip any embedded credentials to avoid leaking or duplicating them in URLs.
    url.setUserInfo(QString());
    url.setQuery(QString());
    url.setFragment(QString());

    // Only apply profile port when the host string did not include an explicit scheme
    // or port, avoiding double ports or overriding scheme-default endpoints.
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

QString buildPrometheusQueryUrl(const ConnectionProfile &profile,
                                const QString &query,
                                bool isRange,
                                qint64 startSec,
                                qint64 endSec,
                                int stepSec) {
    const QString base = buildObservabilityBaseUrl(profile);
    const QByteArray encodedQuery = encodeQueryComponent(query.trimmed());
    if (!isRange) {
        QString url = base + QStringLiteral("/api/v1/query?query=") + QString::fromLatin1(encodedQuery);
        if (endSec > 0)
            url += QStringLiteral("&time=") + QString::number(endSec);
        return url;
    }
    const qint64 s = startSec > 0 ? startSec : qMax<qint64>(0, QDateTime::currentSecsSinceEpoch() - 3600);
    const qint64 e = endSec >= s ? endSec : (s + 3600);
    const int st = stepSec > 0 ? stepSec : 30;
    return base + QStringLiteral("/api/v1/query_range?query=") + QString::fromLatin1(encodedQuery) +
           QStringLiteral("&start=") + QString::number(s) +
           QStringLiteral("&end=") + QString::number(e) +
           QStringLiteral("&step=") + QString::number(st);
}

QString buildPrometheusLabelsUrl(const ConnectionProfile &profile) {
    return buildObservabilityBaseUrl(profile) + QStringLiteral("/api/v1/labels");
}

QString buildPrometheusMetricsUrl(const ConnectionProfile &profile) {
    return buildObservabilityBaseUrl(profile) + QStringLiteral("/api/v1/label/__name__/values");
}

QString buildLokiLabelsUrl(const ConnectionProfile &profile) {
    return buildObservabilityBaseUrl(profile) + QStringLiteral("/loki/api/v1/labels");
}

QString buildLokiLabelValuesUrl(const ConnectionProfile &profile, const QString &labelName) {
    return buildObservabilityBaseUrl(profile) + QStringLiteral("/loki/api/v1/label/") +
           QString::fromLatin1(encodePathSegment(labelName.trimmed())) + QStringLiteral("/values");
}

QString buildLokiQueryRangeUrl(const ConnectionProfile &profile,
                               const QString &query,
                               qint64 startNs,
                               qint64 endNs,
                               int limit) {
    const int boundedLimit = qBound(1, limit, kObservabilityMaxLogEntries);
    return buildObservabilityBaseUrl(profile) +
           QStringLiteral("/loki/api/v1/query_range?query=") +
           QString::fromLatin1(encodeQueryComponent(query.trimmed())) +
           QStringLiteral("&start=") + QString::number(startNs) +
           QStringLiteral("&end=") + QString::number(endNs) +
           QStringLiteral("&limit=") + QString::number(boundedLimit) +
           QStringLiteral("&direction=backward");
}

QString buildVictoriaLogsQueryUrl(const ConnectionProfile &profile,
                                  const QString &query,
                                  qint64 startSec,
                                  qint64 endSec,
                                  int limit) {
    const int boundedLimit = qBound(1, limit, kObservabilityMaxLogEntries);
    const QString effectiveQuery = query.trimmed().isEmpty() ? QStringLiteral("*") : query.trimmed();
    QString url = buildObservabilityBaseUrl(profile) +
                  QStringLiteral("/select/logsql/query?query=") +
                  QString::fromLatin1(encodeQueryComponent(effectiveQuery)) +
                  QStringLiteral("&limit=") + QString::number(boundedLimit);
    if (startSec > 0)
        url += QStringLiteral("&start=") + QString::number(startSec);
    if (endSec > 0)
        url += QStringLiteral("&end=") + QString::number(endSec);
    return url;
}

QString classifyLogSeverity(const QString &line, const QMap<QString, QString> &fields) {
    static const QStringList kLevelKeys = {
        QStringLiteral("level"),
        QStringLiteral("severity"),
        QStringLiteral("lvl"),
        QStringLiteral("loglevel"),
        QStringLiteral("log_level"),
        QStringLiteral("priority")
    };
    for (auto it = fields.constBegin(); it != fields.constEnd(); ++it) {
        const QString lowerKey = it.key().trimmed().toLower();
        if (kLevelKeys.contains(lowerKey)) {
            const QString norm = normalizeSeverityToken(it.value());
            if (!norm.isEmpty())
                return norm;
        }
    }

    static const QRegularExpression kLevelKvRe(
        QStringLiteral(R"re((?:"(?:level|severity|lvl)"\s*:\s*"([a-zA-Z]+)"|\b(?:level|severity|lvl)=([a-zA-Z]+)\b))re"),
        QRegularExpression::CaseInsensitiveOption);
    const QRegularExpressionMatch kvMatch = kLevelKvRe.match(line);
    if (kvMatch.hasMatch()) {
        const QString candidate = kvMatch.captured(1).isEmpty() ? kvMatch.captured(2) : kvMatch.captured(1);
        const QString norm = normalizeSeverityToken(candidate);
        if (!norm.isEmpty())
            return norm;
    }

    static const QRegularExpression kErrorRe(
        QStringLiteral(R"(\b(ERROR|ERR|FATAL|PANIC|CRITICAL|CRIT|SEVERE)\b)"),
        QRegularExpression::CaseInsensitiveOption);
    if (kErrorRe.match(line).hasMatch())
        return QStringLiteral("ERROR");

    static const QRegularExpression kWarnRe(
        QStringLiteral(R"(\b(WARN|WARNING)\b)"),
        QRegularExpression::CaseInsensitiveOption);
    if (kWarnRe.match(line).hasMatch())
        return QStringLiteral("WARN");

    static const QRegularExpression kInfoRe(
        QStringLiteral(R"(\b(INFO|NOTICE)\b)"),
        QRegularExpression::CaseInsensitiveOption);
    if (kInfoRe.match(line).hasMatch())
        return QStringLiteral("INFO");

    static const QRegularExpression kDebugRe(
        QStringLiteral(R"(\b(DEBUG|TRACE)\b)"),
        QRegularExpression::CaseInsensitiveOption);
    if (kDebugRe.match(line).hasMatch())
        return QStringLiteral("DEBUG");

    return QStringLiteral("OTHER");
}

QStringList parsePrometheusStringListJson(const QByteArray &json) {
    QJsonParseError parseErr;
    const QJsonDocument doc = QJsonDocument::fromJson(json, &parseErr);
    if (parseErr.error != QJsonParseError::NoError || !doc.isObject())
        return {};
    const QJsonObject root = doc.object();
    if (root.value(QStringLiteral("status")).toString() != QLatin1String("success"))
        return {};
    const QJsonArray data = root.value(QStringLiteral("data")).toArray();
    QStringList out;
    const int count = qMin(int(data.size()), kMaxMetadataItems);
    out.reserve(count);
    for (int i = 0; i < count; ++i) {
        const QString item = data.at(i).toString().trimmed();
        if (!item.isEmpty())
            out.append(item);
    }
    return out;
}

ObservabilityQueryResult parsePrometheusQueryJson(const QByteArray &json,
                                                  int maxSeries,
                                                  int maxPointsPerSeries) {
    ObservabilityQueryResult res;
    const int seriesLimit = qBound(1, maxSeries, kObservabilityMaxSeries);
    const int pointLimit = qBound(1, maxPointsPerSeries, kObservabilityMaxPointsPerSeries);

    QJsonParseError parseErr;
    const QJsonDocument doc = QJsonDocument::fromJson(json, &parseErr);
    if (parseErr.error != QJsonParseError::NoError || !doc.isObject()) {
        res.error = quesail::trText(QStringLiteral("Prometheus 响应不是合法 JSON：%1")).arg(parseErr.errorString());
        return res;
    }

    const QJsonObject root = doc.object();
    if (root.value(QStringLiteral("status")).toString() != QLatin1String("success")) {
        const QString err = root.value(QStringLiteral("error")).toString().trimmed();
        res.error = err.isEmpty() ? quesail::trText(QStringLiteral("Prometheus 返回错误状态")) : err;
        return res;
    }

    const QJsonObject data = root.value(QStringLiteral("data")).toObject();
    const QString resultType = data.value(QStringLiteral("resultType")).toString();

    if (resultType == QLatin1String("vector")) {
        const QJsonArray items = data.value(QStringLiteral("result")).toArray();
        for (int i = 0; i < int(items.size()); ++i) {
            if (int(res.series.size()) >= seriesLimit) {
                res.truncated = true;
                break;
            }
            const QJsonObject obj = items.at(i).toObject();
            const QJsonObject metricObj = obj.value(QStringLiteral("metric")).toObject();
            ObservabilitySeries s;
            for (auto it = metricObj.constBegin(); it != metricObj.constEnd(); ++it)
                s.labels.insert(it.key(), it.value().toString());
            s.metricName = s.labels.value(QStringLiteral("__name__"));
            s.labelsSummary = formatLabelsSummary(s.labels, QStringLiteral("__name__"));

            const QJsonArray valArr = obj.value(QStringLiteral("value")).toArray();
            if (valArr.size() >= 2) {
                const qint64 tsMs = qint64(std::llround(valArr.at(0).toDouble() * 1000.0));
                double v = 0.0;
                if (parseFiniteDouble(valArr.at(1), v)) {
                    s.points.append(ObservabilityPoint{tsMs, v});
                }
            }
            computeSeriesStats(s);
            res.series.append(std::move(s));
        }
        res.ok = true;
        return res;
    }

    if (resultType == QLatin1String("matrix")) {
        const QJsonArray items = data.value(QStringLiteral("result")).toArray();
        for (int i = 0; i < int(items.size()); ++i) {
            if (int(res.series.size()) >= seriesLimit) {
                res.truncated = true;
                break;
            }
            const QJsonObject obj = items.at(i).toObject();
            const QJsonObject metricObj = obj.value(QStringLiteral("metric")).toObject();
            ObservabilitySeries s;
            for (auto it = metricObj.constBegin(); it != metricObj.constEnd(); ++it)
                s.labels.insert(it.key(), it.value().toString());
            s.metricName = s.labels.value(QStringLiteral("__name__"));
            s.labelsSummary = formatLabelsSummary(s.labels, QStringLiteral("__name__"));

            const QJsonArray values = obj.value(QStringLiteral("values")).toArray();
            const int n = int(values.size());
            s.points.reserve(qMin(n, pointLimit));
            for (int j = 0; j < n; ++j) {
                const QJsonArray pair = values.at(j).toArray();
                if (pair.size() < 2)
                    continue;
                const qint64 tsMs = qint64(std::llround(pair.at(0).toDouble() * 1000.0));
                double v = 0.0;
                if (parseFiniteDouble(pair.at(1), v)) {
                    s.points.append(ObservabilityPoint{tsMs, v});
                }
            }
            if (int(s.points.size()) > pointLimit) {
                res.truncated = true;
                s.points = s.points.mid(int(s.points.size()) - pointLimit);
            }
            computeSeriesStats(s);
            res.series.append(std::move(s));
        }
        res.ok = true;
        return res;
    }

    if (resultType == QLatin1String("scalar")) {
        const QJsonArray pair = data.value(QStringLiteral("result")).toArray();
        ObservabilitySeries s;
        s.metricName = QStringLiteral("scalar");
        s.labelsSummary = QStringLiteral("{}");
        if (pair.size() >= 2) {
            const qint64 tsMs = qint64(std::llround(pair.at(0).toDouble() * 1000.0));
            double v = 0.0;
            if (parseFiniteDouble(pair.at(1), v)) {
                s.points.append(ObservabilityPoint{tsMs, v});
            }
        }
        computeSeriesStats(s);
        res.series.append(std::move(s));
        res.ok = true;
        return res;
    }

    res.error = quesail::trText(QStringLiteral("不支持的 Prometheus 结果类型：%1")).arg(resultType);
    return res;
}

ObservabilityQueryResult parseLokiStreamsJson(const QByteArray &json, int maxEntries) {
    ObservabilityQueryResult res;
    const int entryLimit = qBound(1, maxEntries, kObservabilityMaxLogEntries);

    QJsonParseError parseErr;
    const QJsonDocument doc = QJsonDocument::fromJson(json, &parseErr);
    if (parseErr.error != QJsonParseError::NoError || !doc.isObject()) {
        res.error = quesail::trText(QStringLiteral("Loki 响应不是合法 JSON：%1")).arg(parseErr.errorString());
        return res;
    }

    const QJsonObject root = doc.object();
    if (root.value(QStringLiteral("status")).toString() != QLatin1String("success")) {
        const QString err = root.value(QStringLiteral("error")).toString().trimmed();
        res.error = err.isEmpty() ? quesail::trText(QStringLiteral("Loki 返回错误状态")) : err;
        return res;
    }

    const QJsonArray streams = root.value(QStringLiteral("data")).toObject().value(QStringLiteral("result")).toArray();
    for (int i = 0; i < int(streams.size()); ++i) {
        const QJsonObject streamObj = streams.at(i).toObject();
        const QJsonObject labelsObj = streamObj.value(QStringLiteral("stream")).toObject();
        QMap<QString, QString> streamFields;
        for (auto it = labelsObj.constBegin(); it != labelsObj.constEnd(); ++it)
            streamFields.insert(it.key(), it.value().toString());
        const QString streamSummary = formatLabelsSummary(streamFields);

        const QJsonArray values = streamObj.value(QStringLiteral("values")).toArray();
        for (int j = 0; j < int(values.size()); ++j) {
            if (int(res.logs.size()) >= entryLimit) {
                res.truncated = true;
                break;
            }
            const QJsonArray pair = values.at(j).toArray();
            if (pair.size() < 2)
                continue;

            ObservabilityLogEntry entry;
            const QString tsRaw = pair.at(0).toString();
            entry.timestampNs = tsRaw.toLongLong();
            entry.timestampText = formatEpochMsUtc(entry.timestampNs / 1000000LL);
            if (entry.timestampText.isEmpty())
                entry.timestampText = tsRaw;
            entry.fields = streamFields;
            entry.streamSummary = streamSummary;
            entry.line = pair.at(1).toString();
            entry.level = classifyLogSeverity(entry.line, entry.fields);

            QJsonObject rawObj;
            rawObj.insert(QStringLiteral("timestamp"), tsRaw);
            rawObj.insert(QStringLiteral("stream"), labelsObj);
            rawObj.insert(QStringLiteral("line"), entry.line);
            entry.rawJson = QString::fromUtf8(QJsonDocument(rawObj).toJson(QJsonDocument::Indented));

            res.logs.append(std::move(entry));
        }
        if (res.truncated)
            break;
    }

    std::stable_sort(res.logs.begin(), res.logs.end(),
                     [](const ObservabilityLogEntry &a, const ObservabilityLogEntry &b) {
                         return a.timestampNs > b.timestampNs;
                     });
    res.ok = true;
    return res;
}

ObservabilityQueryResult parseVictoriaLogsNdjson(const QByteArray &ndjson, int maxEntries) {
    ObservabilityQueryResult res;
    const int entryLimit = qBound(1, maxEntries, kObservabilityMaxLogEntries);
    const QList<QByteArray> lines = ndjson.split('\n');

    for (int i = 0; i < int(lines.size()); ++i) {
        const QByteArray raw = lines.at(i).trimmed();
        if (raw.isEmpty())
            continue;
        if (int(res.logs.size()) >= entryLimit) {
            res.truncated = true;
            break;
        }
        QJsonParseError parseErr;
        const QJsonDocument doc = QJsonDocument::fromJson(raw, &parseErr);
        if (parseErr.error != QJsonParseError::NoError || !doc.isObject())
            continue;

        const QJsonObject obj = doc.object();
        ObservabilityLogEntry entry;
        QString timeRaw = obj.value(QStringLiteral("_time")).toString();
        if (timeRaw.isEmpty())
            timeRaw = jsonValueToString(obj.value(QStringLiteral("time")));
        entry.timestampNs = parseIsoTimeToNs(timeRaw, entry.timestampText);
        if (entry.timestampText.isEmpty())
            entry.timestampText = timeRaw;

        QString msg = obj.value(QStringLiteral("_msg")).toString();
        if (msg.isEmpty())
            msg = obj.value(QStringLiteral("message")).toString();
        if (msg.isEmpty())
            msg = obj.value(QStringLiteral("msg")).toString();
        if (msg.isEmpty())
            msg = obj.value(QStringLiteral("line")).toString();
        entry.line = msg;

        QMap<QString, QString> streamPreview;
        for (auto it = obj.constBegin(); it != obj.constEnd(); ++it) {
            const QString k = it.key();
            if (k == QLatin1String("_msg") || k == QLatin1String("_time"))
                continue;
            const QString v = jsonValueToString(it.value());
            entry.fields.insert(k, v);
            if (int(streamPreview.size()) < 4 && k != QLatin1String("_stream_id"))
                streamPreview.insert(k, v);
        }
        const QString streamField = obj.value(QStringLiteral("_stream")).toString();
        entry.streamSummary = streamField.isEmpty() ? formatLabelsSummary(streamPreview) : streamField;
        entry.level = classifyLogSeverity(entry.line, entry.fields);
        entry.rawJson = QString::fromUtf8(doc.toJson(QJsonDocument::Indented));

        res.logs.append(std::move(entry));
    }

    res.ok = true;
    return res;
}

ObservabilityMetadataResult fetchObservabilityMetadata(const ConnectionProfile &profile) {
    ObservabilityMetadataResult out;
    if (profile.driver == DatabaseKind::Prometheus) {
        const auto metricsResp = httpGetBounded(profile, buildPrometheusMetricsUrl(profile));
        if (!metricsResp.ok) {
            out.error = metricsResp.error;
            return out;
        }
        out.metrics = parsePrometheusStringListJson(metricsResp.body);

        const auto labelsResp = httpGetBounded(profile, buildPrometheusLabelsUrl(profile));
        if (labelsResp.ok) {
            out.labels = parsePrometheusStringListJson(labelsResp.body);
        } else if (out.metrics.isEmpty()) {
            out.error = labelsResp.error;
            return out;
        }
        out.ok = true;
        return out;
    }

    if (profile.driver == DatabaseKind::GrafanaLoki) {
        const auto labelsResp = httpGetBounded(profile, buildLokiLabelsUrl(profile));
        if (!labelsResp.ok) {
            out.error = labelsResp.error;
            return out;
        }
        out.labels = parsePrometheusStringListJson(labelsResp.body);
        const int fetchCount = qMin(int(out.labels.size()), kMaxLabelValueFetch);
        for (int i = 0; i < fetchCount; ++i) {
            const QString lbl = out.labels.at(i);
            const auto valsResp = httpGetBounded(profile, buildLokiLabelValuesUrl(profile, lbl));
            if (valsResp.ok) {
                const QStringList vals = parsePrometheusStringListJson(valsResp.body);
                if (!vals.isEmpty())
                    out.labelValues.insert(lbl, vals);
            }
        }
        out.ok = true;
        return out;
    }

    if (profile.driver == DatabaseKind::VictoriaLogs) {
        const QString url = buildObservabilityBaseUrl(profile) +
                            QStringLiteral("/select/logsql/field_names?query=*");
        const auto resp = httpGetBounded(profile, url);
        if (!resp.ok) {
            out.error = resp.error;
            return out;
        }
        QJsonParseError parseErr;
        const QJsonDocument doc = QJsonDocument::fromJson(resp.body, &parseErr);
        if (parseErr.error == QJsonParseError::NoError && doc.isObject()) {
            const QJsonArray arr = doc.object().value(QStringLiteral("values")).toArray();
            const int count = qMin(int(arr.size()), kMaxMetadataItems);
            for (int i = 0; i < count; ++i) {
                const QString name = arr.at(i).toObject().value(QStringLiteral("value")).toString().trimmed();
                if (!name.isEmpty())
                    out.labels.append(name);
            }
        }
        out.ok = true;
        return out;
    }

    out.error = quesail::trText(QStringLiteral("不支持的可观测性引擎类型"));
    return out;
}

ObservabilityQueryResult executeObservabilityQuery(const ConnectionProfile &profile,
                                                   const QString &query,
                                                   ObservabilityTimeRange range,
                                                   int stepSec,
                                                   int limit) {
    QElapsedTimer timer;
    timer.start();

    const QString trimmed = query.trimmed();
    if (trimmed.isEmpty()) {
        ObservabilityQueryResult err;
        err.error = quesail::trText(QStringLiteral("请输入查询语句"));
        return err;
    }

    const ObservabilityTimeWindow win = observabilityRangeWindow(range);
    const int effectiveStep = stepSec > 0 ? stepSec : win.suggestedStepSec;
    const int boundedLimit = qBound(1, limit, kObservabilityMaxLogEntries);

    if (profile.driver == DatabaseKind::Prometheus) {
        const QString url = buildPrometheusQueryUrl(
            profile, trimmed, true, win.startSec, win.endSec, effectiveStep);
        const auto resp = httpGetBounded(profile, url);
        if (!resp.ok) {
            ObservabilityQueryResult err;
            err.error = resp.error;
            err.elapsedMs = timer.elapsed();
            return err;
        }
        ObservabilityQueryResult parsed = parsePrometheusQueryJson(
            resp.body, kObservabilityMaxSeries, kObservabilityMaxPointsPerSeries);
        if (resp.truncated)
            parsed.truncated = true;
        parsed.elapsedMs = timer.elapsed();
        return parsed;
    }

    if (profile.driver == DatabaseKind::GrafanaLoki) {
        const qint64 startNs = win.startSec * 1000000000LL;
        const qint64 endNs = win.endSec * 1000000000LL;
        const QString url = buildLokiQueryRangeUrl(profile, trimmed, startNs, endNs, boundedLimit);
        const auto resp = httpGetBounded(profile, url);
        if (!resp.ok) {
            ObservabilityQueryResult err;
            err.error = resp.error;
            err.elapsedMs = timer.elapsed();
            return err;
        }
        ObservabilityQueryResult parsed = parseLokiStreamsJson(resp.body, boundedLimit);
        if (resp.truncated)
            parsed.truncated = true;
        parsed.elapsedMs = timer.elapsed();
        return parsed;
    }

    if (profile.driver == DatabaseKind::VictoriaLogs) {
        const QString url = buildVictoriaLogsQueryUrl(profile, trimmed, win.startSec, win.endSec, boundedLimit);
        const auto resp = httpGetBounded(profile, url);
        if (!resp.ok) {
            ObservabilityQueryResult err;
            err.error = resp.error;
            err.elapsedMs = timer.elapsed();
            return err;
        }
        ObservabilityQueryResult parsed = parseVictoriaLogsNdjson(resp.body, boundedLimit);
        if (resp.truncated)
            parsed.truncated = true;
        parsed.elapsedMs = timer.elapsed();
        return parsed;
    }

    ObservabilityQueryResult err;
    err.error = quesail::trText(QStringLiteral("不支持的可观测性引擎类型"));
    err.elapsedMs = timer.elapsed();
    return err;
}

QString buildObservabilitySnippet(DatabaseKind kind,
                                  const QString &item,
                                  bool isMetric,
                                  const QString &labelName) {
    const QString trimmedItem = item.trimmed();
    const QString trimmedLabel = labelName.trimmed();
    if (kind == DatabaseKind::Prometheus) {
        if (isMetric)
            return trimmedItem;
        if (!trimmedLabel.isEmpty())
            return QStringLiteral("%1=\"%2\"").arg(trimmedLabel, escapeDoubleQuoted(trimmedItem));
        return trimmedItem;
    }
    if (kind == DatabaseKind::GrafanaLoki) {
        if (!trimmedLabel.isEmpty())
            return QStringLiteral("{%1=\"%2\"}").arg(trimmedLabel, escapeDoubleQuoted(trimmedItem));
        return QStringLiteral("{%1=\"\"}").arg(trimmedItem);
    }
    if (kind == DatabaseKind::VictoriaLogs) {
        if (!trimmedLabel.isEmpty())
            return QStringLiteral("%1:\"%2\"").arg(trimmedLabel, escapeDoubleQuoted(trimmedItem));
        return QStringLiteral("%1:*").arg(trimmedItem);
    }
    return trimmedItem;
}

} // namespace quesail
