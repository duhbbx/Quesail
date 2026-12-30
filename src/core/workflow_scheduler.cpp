// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/workflow_scheduler.hpp"
#include "quesail/i18n.hpp"
#include "quesail/json_integer.hpp"

#include <QEventLoop>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkProxy>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QRegularExpression>
#include <QSslCertificate>
#include <QSslConfiguration>
#include <QSslError>
#include <QTimer>
#include <QUrl>
#include <QUrlQuery>

#include <cmath>

namespace quesail {
namespace {

constexpr qint64 kMaxWorkflowReplyBytes = 8 * 1024 * 1024;
constexpr int kDefaultWorkflowTimeoutMs = 15000;
constexpr int kMaxWorkflowItems = 1000;

int defaultWorkflowPort(DatabaseKind kind) {
    switch (kind) {
    case DatabaseKind::Airflow: return 8080;
    case DatabaseKind::DolphinScheduler: return 12345;
    case DatabaseKind::Temporal: return 7233;
    case DatabaseKind::XxlJob: return 8080;
    default: return 8080;
    }
}

void setError(QString *errorOut, const QString &message) {
    if (errorOut) *errorOut = message;
}

QString encodeSeg(const QString &value) {
    return QString::fromLatin1(QUrl::toPercentEncoding(value));
}

QString jsonIdString(const QJsonValue &value) {
    if (value.isString()) return value.toString().trimmed();
    if (value.isDouble()) {
        const qint64 integer = jsonInteger(value, 0);
        const double raw = value.toDouble();
        if (std::isfinite(raw) && double(integer) == raw) return QString::number(integer);
        return QString::number(raw, 'f', 0);
    }
    return {};
}

QString jsonString(const QJsonObject &obj, QLatin1String key) {
    const QJsonValue v = obj.value(key);
    if (v.isString()) return v.toString();
    if (v.isDouble() || v.isBool()) return v.toVariant().toString();
    return {};
}

QString firstNonEmpty(const QString &a, const QString &b) {
    return a.trimmed().isEmpty() ? b.trimmed() : a.trimmed();
}

QString parseAirflowSchedule(const QJsonObject &obj) {
    const QJsonValue schedVal = obj.value(QLatin1String("schedule_interval"));
    if (schedVal.isString() && !schedVal.toString().trimmed().isEmpty()) {
        return schedVal.toString().trimmed();
    }
    if (schedVal.isObject()) {
        const QJsonObject so = schedVal.toObject();
        const QString val = jsonString(so, QLatin1String("value")).trimmed();
        if (!val.isEmpty()) return val;
        if (so.contains(QLatin1String("seconds")))
            return QStringLiteral("%1s").arg(jsonInteger(so.value(QLatin1String("seconds"))));
        if (so.contains(QLatin1String("days")))
            return QStringLiteral("%1d").arg(jsonInteger(so.value(QLatin1String("days"))));
        const QString typeName = jsonString(so, QLatin1String("__type")).trimmed();
        if (!typeName.isEmpty()) return typeName;
    }
    return jsonString(obj, QLatin1String("timetable_description")).trimmed();
}

QString parseAirflowOwners(const QJsonObject &obj) {
    const QJsonValue ownersVal = obj.value(QLatin1String("owners"));
    if (ownersVal.isArray()) {
        const QJsonArray arr = ownersVal.toArray();
        QStringList parts;
        for (int i = 0; i < int(arr.size()); ++i) {
            const QString s = arr.at(i).toString().trimmed();
            if (!s.isEmpty()) parts.append(s);
        }
        return parts.join(QStringLiteral(", "));
    }
    return ownersVal.isString() ? ownersVal.toString().trimmed() : QString{};
}

double parseDurationSeconds(const QJsonValue &value) {
    if (value.isDouble()) {
        const double d = value.toDouble();
        return std::isfinite(d) && d >= 0.0 ? d : 0.0;
    }
    if (!value.isString()) return 0.0;
    const QString text = value.toString().trimmed();
    if (text.isEmpty()) return 0.0;
    bool okNum = false;
    const double direct = text.toDouble(&okNum);
    if (okNum && std::isfinite(direct) && direct >= 0.0) return direct;

    const QRegularExpression hmsRe(QStringLiteral("^(\\d+):(\\d{1,2}):(\\d{1,2})(?:\\.(\\d+))?$"));
    const QRegularExpressionMatch hms = hmsRe.match(text);
    if (hms.hasMatch()) {
        const double frac = hms.captured(4).isEmpty() ? 0.0 : QStringLiteral("0.%1").arg(hms.captured(4)).toDouble();
        return hms.captured(1).toDouble() * 3600.0 + hms.captured(2).toDouble() * 60.0 +
               hms.captured(3).toDouble() + frac;
    }
    double total = 0.0;
    bool matched = false;
    const QRegularExpression unitRe(QStringLiteral("(\\d+(?:\\.\\d+)?)\\s*(ms|s|m|h|d)"),
                                    QRegularExpression::CaseInsensitiveOption);
    QRegularExpressionMatchIterator it = unitRe.globalMatch(text);
    while (it.hasNext()) {
        const QRegularExpressionMatch m = it.next();
        const double v = m.captured(1).toDouble();
        const QString u = m.captured(2).toLower();
        if (u == QLatin1String("ms")) total += v / 1000.0;
        else if (u == QLatin1String("s")) total += v;
        else if (u == QLatin1String("m")) total += v * 60.0;
        else if (u == QLatin1String("h")) total += v * 3600.0;
        else if (u == QLatin1String("d")) total += v * 86400.0;
        matched = true;
    }
    return matched ? total : 0.0;
}

bool parseJsonObject(const QByteArray &json, QJsonObject &out, QString *errorOut) {
    if (json.trimmed().isEmpty()) {
        setError(errorOut, quesail::trText(QStringLiteral("响应内容为空")));
        return false;
    }
    QJsonParseError parseErr;
    const QJsonDocument doc = QJsonDocument::fromJson(json, &parseErr);
    if (parseErr.error != QJsonParseError::NoError) {
        setError(errorOut, quesail::trText(QStringLiteral("JSON 解析失败：%1")).arg(parseErr.errorString()));
        return false;
    }
    if (!doc.isObject()) {
        setError(errorOut, quesail::trText(QStringLiteral("响应不是有效的 JSON 对象")));
        return false;
    }
    out = doc.object();
    return true;
}

bool unwrapDolphinData(const QByteArray &json, QJsonValue &dataOut, QString *errorOut) {
    QJsonObject root;
    if (!parseJsonObject(json, root, errorOut)) return false;
    if (root.contains(QLatin1String("code"))) {
        const qint64 code = jsonInteger(root.value(QLatin1String("code")), -1);
        if (code != 0) {
            const QString msg = jsonString(root, QLatin1String("msg")).trimmed();
            setError(errorOut, msg.isEmpty()
                                   ? quesail::trText(QStringLiteral("DolphinScheduler 接口返回错误码 %1")).arg(code)
                                   : msg);
            return false;
        }
    }
    if (root.contains(QLatin1String("success")) && root.value(QLatin1String("success")).isBool() &&
        !root.value(QLatin1String("success")).toBool()) {
        const QString msg = jsonString(root, QLatin1String("msg")).trimmed();
        setError(errorOut, msg.isEmpty() ? quesail::trText(QStringLiteral("DolphinScheduler 请求失败")) : msg);
        return false;
    }
    dataOut = root.contains(QLatin1String("data")) ? root.value(QLatin1String("data")) : QJsonValue(root);
    return true;
}

QJsonArray extractDolphinList(const QJsonValue &data) {
    if (data.isArray()) return data.toArray();
    if (data.isObject()) {
        const QJsonObject obj = data.toObject();
        for (const QLatin1String key : {QLatin1String("totalList"), QLatin1String("records"), QLatin1String("list")}) {
            if (obj.value(key).isArray()) return obj.value(key).toArray();
        }
    }
    return {};
}

QString extractDolphinProjectCode(const QString &scope) {
    const QString trimmed = scope.trimmed();
    if (trimmed.isEmpty()) return {};
    bool isDigits = false;
    trimmed.toLongLong(&isDigits);
    if (isDigits) return trimmed;
    const QRegularExpressionMatch parenMatch = QRegularExpression(QStringLiteral("\\((\\d+)\\)\\s*$")).match(trimmed);
    if (parenMatch.hasMatch()) return parenMatch.captured(1);
    const QRegularExpressionMatch prefixMatch = QRegularExpression(QStringLiteral("^(\\d+)\\s*[:\\-]")).match(trimmed);
    if (prefixMatch.hasMatch()) return prefixMatch.captured(1);
    return trimmed;
}

QString dolphinApiBase(const ConnectionProfile &profile) {
    QString base = buildWorkflowBaseUrl(profile);
    if (!base.isEmpty() && !base.endsWith(QLatin1String("/dolphinscheduler"), Qt::CaseInsensitive)) {
        base += QStringLiteral("/dolphinscheduler");
    }
    return base;
}

QString stripPrefixCI(const QString &raw, QLatin1String prefix) {
    QString s = raw.trimmed();
    return s.startsWith(prefix, Qt::CaseInsensitive) ? s.mid(int(prefix.size())) : s;
}

QString temporalEventState(const QString &shortEventType) {
    const QString upper = shortEventType.toUpper();
    if (upper.contains(QLatin1String("FAILED"))) return QStringLiteral("FAILED");
    if (upper.contains(QLatin1String("TIMED_OUT"))) return QStringLiteral("TIMED_OUT");
    if (upper.contains(QLatin1String("CANCELED"))) return QStringLiteral("CANCELED");
    if (upper.contains(QLatin1String("TERMINATED"))) return QStringLiteral("TERMINATED");
    if (upper.contains(QLatin1String("COMPLETED"))) return QStringLiteral("COMPLETED");
    if (upper.contains(QLatin1String("STARTED"))) return QStringLiteral("STARTED");
    if (upper.contains(QLatin1String("SCHEDULED"))) return QStringLiteral("SCHEDULED");
    return shortEventType;
}

QString extractTemporalAttrString(const QJsonObject &eventObj, QLatin1String attrKey) {
    for (auto it = eventObj.constBegin(); it != eventObj.constEnd(); ++it) {
        if (!it.value().isObject()) continue;
        const QString val = jsonString(it.value().toObject(), attrKey).trimmed();
        if (!val.isEmpty()) return val;
    }
    return {};
}

int extractTemporalAttempt(const QJsonObject &eventObj) {
    for (auto it = eventObj.constBegin(); it != eventObj.constEnd(); ++it) {
        if (!it.value().isObject()) continue;
        const QJsonObject attrs = it.value().toObject();
        if (attrs.contains(QLatin1String("attempt"))) {
            const int attempt = int(jsonInteger(attrs.value(QLatin1String("attempt")), 1));
            return attempt > 0 ? attempt : 1;
        }
    }
    return 1;
}

QString extractHttpErrorMessage(const QByteArray &body) {
    const QByteArray trimmed = body.trimmed();
    if (trimmed.isEmpty()) return {};
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(trimmed, &err);
    if (err.error == QJsonParseError::NoError && doc.isObject()) {
        const QJsonObject obj = doc.object();
        for (const QLatin1String key : {QLatin1String("detail"), QLatin1String("message"),
                                        QLatin1String("msg"), QLatin1String("title"), QLatin1String("error")}) {
            const QString val = jsonString(obj, key).trimmed();
            if (!val.isEmpty()) return val;
        }
    }
    return QString::fromUtf8(trimmed.left(240)).simplified();
}

struct WorkflowHttpResult {
    bool ok = false;
    int statusCode = 0;
    QByteArray body;
    QByteArray xxlJobIdentity;
    bool truncated = false;
    QString error;
};

QByteArray extractCookieValue(const QNetworkReply *reply, const QByteArray &cookieName) {
    if (!reply) return {};
    const QByteArray prefix = cookieName + '=';
    const auto pairs = reply->rawHeaderPairs();
    for (int i = 0; i < int(pairs.size()); ++i) {
        if (pairs.at(i).first.toLower() != QByteArrayLiteral("set-cookie")) continue;
        const QList<QByteArray> lines = pairs.at(i).second.split('\n');
        for (int j = 0; j < int(lines.size()); ++j) {
            QByteArray line = lines.at(j).trimmed();
            const int semi = line.indexOf(';');
            if (semi >= 0) line = line.left(semi).trimmed();
            if (line.startsWith(prefix)) {
                QByteArray val = line.mid(int(prefix.size())).trimmed();
                val.replace('\r', QByteArray{});
                val.replace('\n', QByteArray{});
                if (!val.isEmpty()) return val;
            }
        }
    }
    return {};
}

WorkflowHttpResult sendWorkflowHttpRequest(const ConnectionProfile &profile,
                                           const QByteArray &method,
                                           const QString &urlText,
                                           const QByteArray &requestBody = {},
                                           const QByteArray &contentType = {},
                                           int timeoutOverrideMs = 0,
                                           const QByteArray &cookieHeader = {}) {
    WorkflowHttpResult result;
    const QUrl url(urlText);
    if (!url.isValid() || url.host().isEmpty()) {
        result.error = quesail::trText(QStringLiteral("无效的调度服务 URL"));
        return result;
    }

    QNetworkAccessManager nam;
    if (profile.proxy.type == ConnectionProxyType::None) {
        nam.setProxy(QNetworkProxy::NoProxy);
    } else {
        const QNetworkProxy::ProxyType proxyType = profile.proxy.type == ConnectionProxyType::Socks5
                                                       ? QNetworkProxy::Socks5Proxy
                                                       : QNetworkProxy::HttpProxy;
        nam.setProxy(QNetworkProxy(proxyType, profile.proxy.host.trimmed(),
                                   quint16(qBound(1, profile.proxy.port, 65535)),
                                   profile.proxy.user, profile.proxy.password));
    }

    QNetworkRequest req(url);
    req.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("Quesail/WorkflowScheduler"));
    req.setRawHeader(QByteArrayLiteral("Accept"), QByteArrayLiteral("application/json, text/plain, */*"));
    if (!contentType.isEmpty()) req.setHeader(QNetworkRequest::ContentTypeHeader, contentType);

    // Credentials remain strictly in memory for the lifetime of this request.
    if (profile.driver == DatabaseKind::Airflow && (!profile.user.isEmpty() || !profile.password.isEmpty())) {
        const QByteArray creds = (profile.user + QLatin1Char(':') + profile.password).toUtf8().toBase64();
        req.setRawHeader(QByteArrayLiteral("Authorization"), QByteArrayLiteral("Basic ") + creds);
    } else if (profile.driver == DatabaseKind::DolphinScheduler && !profile.password.isEmpty()) {
        req.setRawHeader(QByteArrayLiteral("token"), profile.password.toUtf8());
    } else if (profile.driver == DatabaseKind::Temporal && !profile.password.isEmpty()) {
        req.setRawHeader(QByteArrayLiteral("Authorization"), QByteArrayLiteral("Bearer ") + profile.password.toUtf8());
    }

    if (!cookieHeader.isEmpty()) {
        req.setRawHeader(QByteArrayLiteral("Cookie"), cookieHeader);
    }

    const bool useHttps = url.scheme().compare(QStringLiteral("https"), Qt::CaseInsensitive) == 0;
    const bool skipTlsVerify = useHttps && (profile.ssl.verification == SslVerification::Encryption);
    if (useHttps) {
        QSslConfiguration sslCfg = QSslConfiguration::defaultConfiguration();
        sslCfg.setProtocol(QSsl::TlsV1_2OrLater);
        sslCfg.setPeerVerifyMode(skipTlsVerify ? QSslSocket::VerifyNone : QSslSocket::VerifyPeer);
        if (!profile.ssl.caFile.trimmed().isEmpty()) {
            const auto certs = QSslCertificate::fromPath(profile.ssl.caFile.trimmed(), QSsl::Pem);
            if (!certs.isEmpty()) sslCfg.setCaCertificates(certs);
        }
        req.setSslConfiguration(sslCfg);
    }

    int timeoutMs = timeoutOverrideMs > 0 ? timeoutOverrideMs : kDefaultWorkflowTimeoutMs;
    if (timeoutOverrideMs <= 0 && profile.advanced.connectTimeout > 0) {
        timeoutMs = qBound(3000, profile.advanced.connectTimeout * 1000, kDefaultWorkflowTimeoutMs);
    }

    QNetworkReply *reply = method == QByteArrayLiteral("GET")
                               ? nam.get(req)
                               : (method == QByteArrayLiteral("POST")
                                      ? nam.post(req, requestBody)
                                      : nam.sendCustomRequest(req, method, requestBody));
    if (skipTlsVerify) {
        QObject::connect(reply, &QNetworkReply::sslErrors, reply,
                         [reply](const QList<QSslError> &) { reply->ignoreSslErrors(); });
    }

    QEventLoop loop;
    QTimer timer;
    timer.setSingleShot(true);
    bool timedOut = false;
    bool overflowed = false;

    QObject::connect(reply, &QNetworkReply::readyRead, &loop, [&]() {
        const qint64 remaining = kMaxWorkflowReplyBytes - qint64(result.body.size());
        if (remaining <= 0) {
            overflowed = true;
            result.truncated = true;
            reply->abort();
            return;
        }
        const QByteArray chunk = reply->read(remaining + 1);
        if (qint64(chunk.size()) > remaining) {
            result.body.append(chunk.left(int(remaining)));
            overflowed = true;
            result.truncated = true;
            reply->abort();
        } else {
            result.body.append(chunk);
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
        const qint64 remaining = kMaxWorkflowReplyBytes - qint64(result.body.size());
        if (remaining > 0) result.body.append(reply->read(remaining));
        else { result.truncated = true; overflowed = true; }
    }

    result.statusCode = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    if (profile.driver == DatabaseKind::XxlJob) {
        result.xxlJobIdentity = extractCookieValue(reply, QByteArrayLiteral("XXL_JOB_LOGIN_IDENTITY"));
    }
    const QNetworkReply::NetworkError netErr = reply->error();
    const QString netErrStr = reply->errorString();
    reply->deleteLater();

    if (timedOut) {
        result.error = quesail::trText(QStringLiteral("请求超时（%1 秒）")).arg(qMax(1, (timeoutMs + 999) / 1000));
        return result;
    }
    if (overflowed) {
        result.error = quesail::trText(QStringLiteral("响应体超过 8 MB 上限"));
        return result;
    }
    if (result.statusCode >= 400) {
        const QString detail = extractHttpErrorMessage(result.body);
        result.error = detail.isEmpty()
                           ? quesail::trText(QStringLiteral("HTTP 请求失败（状态码 %1）")).arg(result.statusCode)
                           : quesail::trText(QStringLiteral("HTTP %1：%2")).arg(result.statusCode).arg(detail);
        return result;
    }
    if (netErr != QNetworkReply::NoError) {
        result.error = netErrStr.isEmpty() ? quesail::trText(QStringLiteral("网络请求失败")) : netErrStr;
        return result;
    }
    result.ok = true;
    return result;
}

QString resolveDolphinScopeCode(const ConnectionProfile &profile, const QString &scope, QString *errorOut) {
    QString code = extractDolphinProjectCode(scope);
    if (!code.isEmpty()) return code;
    code = extractDolphinProjectCode(profile.database);
    if (!code.isEmpty()) return code;
    const QStringList projects = listWorkflowScopes(profile, errorOut);
    if (projects.isEmpty()) {
        if (errorOut && errorOut->isEmpty())
            *errorOut = quesail::trText(QStringLiteral("未找到可用的 DolphinScheduler 项目"));
        return {};
    }
    return extractDolphinProjectCode(projects.first());
}

QString resolveTemporalNamespace(const ConnectionProfile &profile, const QString &scope) {
    const QString s = firstNonEmpty(scope, profile.database);
    return s.isEmpty() ? QStringLiteral("default") : s;
}

QByteArray encodeFormPair(QLatin1String key, const QString &value) {
    return QByteArray(key.data(), int(key.size())) + '=' + QUrl::toPercentEncoding(value);
}

QString sanitizeXxlJobError(const QString &raw, const QString &password, const QByteArray &identity) {
    QString out = raw;
    if (int(password.size()) >= 4) out.replace(password, QStringLiteral("***"));
    const QString idStr = QString::fromUtf8(identity);
    if (int(idStr.size()) >= 4) out.replace(idStr, QStringLiteral("***"));
    out.replace(QRegularExpression(QStringLiteral("XXL_JOB_LOGIN_IDENTITY=[^;\\s\"']+")),
                QStringLiteral("XXL_JOB_LOGIN_IDENTITY=***"));
    return out;
}

bool xxlJobReturnOk(const QByteArray &body, QJsonValue *contentOut, QString *errorOut, const QString &fallbackMsg) {
    QJsonObject root;
    if (!parseJsonObject(body, root, errorOut)) return false;
    if (root.contains(QLatin1String("code"))) {
        const qint64 code = jsonInteger(root.value(QLatin1String("code")), -1);
        if (code != 200) {
            const QString msg = jsonString(root, QLatin1String("msg")).trimmed();
            setError(errorOut, msg.isEmpty() ? fallbackMsg : msg);
            return false;
        }
    }
    if (contentOut) *contentOut = root.value(QLatin1String("content"));
    return true;
}

bool unwrapXxlJobPageList(const QByteArray &json, QJsonArray &listOut, QString *errorOut) {
    QJsonObject root;
    if (!parseJsonObject(json, root, errorOut)) return false;
    if (root.contains(QLatin1String("code"))) {
        const qint64 code = jsonInteger(root.value(QLatin1String("code")), -1);
        if (code != 200 && code != 0) {
            const QString msg = jsonString(root, QLatin1String("msg")).trimmed();
            setError(errorOut, msg.isEmpty()
                                   ? quesail::trText(QStringLiteral("XXL-JOB 接口返回错误码 %1")).arg(code)
                                   : msg);
            return false;
        }
    }
    if (root.value(QLatin1String("data")).isArray()) {
        listOut = root.value(QLatin1String("data")).toArray();
        return true;
    }
    if (root.value(QLatin1String("content")).isArray()) {
        listOut = root.value(QLatin1String("content")).toArray();
        return true;
    }
    listOut = QJsonArray{};
    return true;
}

QString extractXxlJobGroupId(const QString &scope) {
    const QString trimmed = scope.trimmed();
    if (trimmed.isEmpty()) return {};
    bool isDigits = false;
    trimmed.toLongLong(&isDigits);
    if (isDigits) return trimmed;
    const QRegularExpressionMatch parenMatch = QRegularExpression(QStringLiteral("\\((\\d+)\\)\\s*$")).match(trimmed);
    if (parenMatch.hasMatch()) return parenMatch.captured(1);
    const QRegularExpressionMatch prefixMatch = QRegularExpression(QStringLiteral("^(\\d+)\\s*[:\\-]")).match(trimmed);
    if (prefixMatch.hasMatch()) return prefixMatch.captured(1);
    return {};
}

QString resolveXxlJobGroupId(const ConnectionProfile &profile, const QString &scope) {
    const QString fromScope = extractXxlJobGroupId(scope);
    if (!fromScope.isEmpty()) return fromScope;
    const QString fromDb = extractXxlJobGroupId(profile.database);
    return fromDb.isEmpty() ? QStringLiteral("0") : fromDb;
}

QByteArray xxlJobFormatCookie(const QByteArray &identity) {
    return identity.isEmpty() ? QByteArray{} : QByteArrayLiteral("XXL_JOB_LOGIN_IDENTITY=") + identity;
}

bool xxlJobAuthenticate(const ConnectionProfile &profile, const QString &base,
                        QByteArray &identityOut, QString *errorOut, int timeoutMs = 0) {
    identityOut.clear();
    if (profile.user.trimmed().isEmpty()) {
        QString raw = profile.password.trimmed();
        if (raw.startsWith(QLatin1String("XXL_JOB_LOGIN_IDENTITY="), Qt::CaseInsensitive))
            raw = raw.mid(23);
        const int semi = raw.indexOf(QLatin1Char(';'));
        if (semi >= 0) raw = raw.left(semi).trimmed();
        raw.remove(QLatin1Char('\r'));
        raw.remove(QLatin1Char('\n'));
        identityOut = raw.toUtf8();
        return true;
    }
    const QByteArray body = encodeFormPair(QLatin1String("userName"), profile.user.trimmed()) + '&' +
                            encodeFormPair(QLatin1String("password"), profile.password);
    const auto res = sendWorkflowHttpRequest(
        profile, QByteArrayLiteral("POST"), base + QStringLiteral("/login"), body,
        QByteArrayLiteral("application/x-www-form-urlencoded"), timeoutMs);
    if (!res.ok) {
        setError(errorOut, sanitizeXxlJobError(res.error, profile.password, res.xxlJobIdentity));
        return false;
    }
    if (!res.body.trimmed().isEmpty()) {
        QString err;
        if (!xxlJobReturnOk(res.body, nullptr, &err, quesail::trText(QStringLiteral("XXL-JOB 登录失败")))) {
            setError(errorOut, sanitizeXxlJobError(err, profile.password, res.xxlJobIdentity));
            return false;
        }
    }
    if (res.xxlJobIdentity.isEmpty()) {
        setError(errorOut, quesail::trText(QStringLiteral("XXL-JOB 登录响应未返回会话 Cookie")));
        return false;
    }
    identityOut = res.xxlJobIdentity;
    return true;
}

WorkflowHttpResult xxlJobRequest(const ConnectionProfile &profile, const QByteArray &method,
                                 const QString &url, const QByteArray &identity,
                                 const QByteArray &body = {}, const QByteArray &contentType = {},
                                 int timeoutMs = 0) {
    auto res = sendWorkflowHttpRequest(profile, method, url, body, contentType, timeoutMs,
                                       xxlJobFormatCookie(identity));
    if (!res.ok) res.error = sanitizeXxlJobError(res.error, profile.password, identity);
    return res;
}

WorkflowOpResult xxlJobPostOp(const ConnectionProfile &profile, const QString &base,
                              const QString &path, const QByteArray &body,
                              const QString &successMessage, const QString &failMessage) {
    WorkflowOpResult out;
    QByteArray identity;
    QString authErr;
    if (!xxlJobAuthenticate(profile, base, identity, &authErr)) {
        out.error = authErr;
        return out;
    }
    const auto res = xxlJobRequest(profile, QByteArrayLiteral("POST"), base + path, identity, body,
                                   QByteArrayLiteral("application/x-www-form-urlencoded"));
    if (!res.ok) { out.error = res.error; return out; }
    QString err;
    if (!xxlJobReturnOk(res.body, nullptr, &err, failMessage)) {
        out.error = sanitizeXxlJobError(err, profile.password, identity);
        return out;
    }
    out.ok = true;
    out.message = successMessage;
    return out;
}

WorkflowOpResult postDolphinForm(const ConnectionProfile &profile,
                                 const QString &url,
                                 const QUrlQuery &form,
                                 const QString &successMessage) {
    WorkflowOpResult out;
    const QByteArray payload = form.toString(QUrl::FullyEncoded).toUtf8();
    const auto res = sendWorkflowHttpRequest(
        profile, QByteArrayLiteral("POST"), url, payload,
        QByteArrayLiteral("application/x-www-form-urlencoded"));
    if (!res.ok) {
        out.error = res.error;
        return out;
    }
    QJsonValue data;
    QString parseErr;
    if (!unwrapDolphinData(res.body, data, &parseErr)) {
        out.error = parseErr;
        return out;
    }
    out.ok = true;
    out.message = successMessage;
    return out;
}

QString formatTemporalEventsAsLog(const QVector<WorkflowTaskInstance> &events, const QString &taskId) {
    QStringList lines;
    const QString filter = taskId.trimmed();
    for (int i = 0; i < int(events.size()); ++i) {
        const auto &ev = events.at(i);
        if (!filter.isEmpty() && ev.taskId != filter) continue;
        lines.append(QStringLiteral("%1 | %2 | %3 | %4").arg(ev.startTime, ev.taskId, ev.state, ev.hostName));
    }
    if (lines.isEmpty() && !events.isEmpty()) {
        for (int i = 0; i < int(events.size()); ++i) {
            const auto &ev = events.at(i);
            lines.append(QStringLiteral("%1 | %2 | %3 | %4").arg(ev.startTime, ev.taskId, ev.state, ev.hostName));
        }
    }
    return lines.join(QLatin1Char('\n'));
}

} // namespace

QString buildWorkflowBaseUrl(const ConnectionProfile &profile) {
    QString host = profile.host.trimmed();
    if (host.isEmpty()) return {};
    while (host.endsWith(QLatin1Char('/'))) host.chop(1);
    if (host.startsWith(QLatin1String("http://"), Qt::CaseInsensitive) ||
        host.startsWith(QLatin1String("https://"), Qt::CaseInsensitive)) {
        return host;
    }

    const QString scheme = profile.tls ? QStringLiteral("https") : QStringLiteral("http");
    const int effectivePort = profile.port > 0 ? profile.port : defaultWorkflowPort(profile.driver);
    const int slashIdx = host.indexOf(QLatin1Char('/'));
    QString authority = slashIdx >= 0 ? host.left(slashIdx) : host;
    const QString pathSuffix = slashIdx >= 0 ? host.mid(slashIdx) : QString{};

    bool hasExplicitPort = false;
    if (authority.startsWith(QLatin1Char('['))) {
        const int closeIdx = authority.indexOf(QLatin1Char(']'));
        hasExplicitPort = closeIdx > 0 && closeIdx + 1 < int(authority.size()) &&
                          authority.at(closeIdx + 1) == QLatin1Char(':');
    } else {
        const int colonCount = authority.count(QLatin1Char(':'));
        if (colonCount == 1) {
            bool portOk = false;
            const int p = authority.mid(authority.indexOf(QLatin1Char(':')) + 1).toInt(&portOk);
            hasExplicitPort = portOk && p > 0 && p <= 65535;
        } else if (colonCount > 1) {
            authority = QLatin1Char('[') + authority + QLatin1Char(']');
        }
    }
    if (!hasExplicitPort && effectivePort > 0) authority += QLatin1Char(':') + QString::number(effectivePort);
    return scheme + QStringLiteral("://") + authority + pathSuffix;
}

QVector<WorkflowDefinition> parseAirflowDagsJson(const QByteArray &json, QString *errorOut) {
    QVector<WorkflowDefinition> out;
    QJsonObject root;
    if (!parseJsonObject(json, root, errorOut)) return out;
    const QJsonArray dags = root.value(QLatin1String("dags")).toArray();
    const int limit = qMin(int(dags.size()), kMaxWorkflowItems);
    out.reserve(limit);
    for (int i = 0; i < limit; ++i) {
        if (!dags.at(i).isObject()) continue;
        const QJsonObject obj = dags.at(i).toObject();
        WorkflowDefinition def;
        def.id = jsonString(obj, QLatin1String("dag_id")).trimmed();
        def.name = firstNonEmpty(jsonString(obj, QLatin1String("dag_display_name")), def.id);
        def.paused = obj.value(QLatin1String("is_paused")).toBool(false);
        def.schedule = parseAirflowSchedule(obj);
        def.owners = parseAirflowOwners(obj);
        def.description = jsonString(obj, QLatin1String("description")).trimmed();
        def.scopeCode = QStringLiteral("default");
        if (!def.id.isEmpty()) out.append(def);
    }
    return out;
}

QVector<WorkflowRun> parseAirflowRunsJson(const QByteArray &json, QString *errorOut) {
    QVector<WorkflowRun> out;
    QJsonObject root;
    if (!parseJsonObject(json, root, errorOut)) return out;
    const QJsonArray runs = root.value(QLatin1String("dag_runs")).toArray();
    const int limit = qMin(int(runs.size()), kMaxWorkflowItems);
    out.reserve(limit);
    for (int i = 0; i < limit; ++i) {
        if (!runs.at(i).isObject()) continue;
        const QJsonObject obj = runs.at(i).toObject();
        WorkflowRun run;
        run.runId = jsonString(obj, QLatin1String("dag_run_id")).trimmed();
        run.workflowId = jsonString(obj, QLatin1String("dag_id")).trimmed();
        run.state = jsonString(obj, QLatin1String("state")).trimmed();
        run.startTime = firstNonEmpty(jsonString(obj, QLatin1String("start_date")),
                                      jsonString(obj, QLatin1String("logical_date")));
        if (run.startTime.isEmpty()) run.startTime = jsonString(obj, QLatin1String("execution_date")).trimmed();
        run.endTime = jsonString(obj, QLatin1String("end_date")).trimmed();
        run.triggerType = jsonString(obj, QLatin1String("run_type")).trimmed();
        if (run.triggerType.isEmpty() && obj.contains(QLatin1String("external_trigger"))) {
            run.triggerType = obj.value(QLatin1String("external_trigger")).toBool()
                                  ? QStringLiteral("manual") : QStringLiteral("scheduled");
        }
        if (!run.runId.isEmpty()) out.append(run);
    }
    return out;
}

QVector<WorkflowTaskInstance> parseAirflowTasksJson(const QByteArray &json, QString *errorOut) {
    QVector<WorkflowTaskInstance> out;
    QJsonObject root;
    if (!parseJsonObject(json, root, errorOut)) return out;
    const QJsonArray tasks = root.value(QLatin1String("task_instances")).toArray();
    const int limit = qMin(int(tasks.size()), kMaxWorkflowItems);
    out.reserve(limit);
    for (int i = 0; i < limit; ++i) {
        if (!tasks.at(i).isObject()) continue;
        const QJsonObject obj = tasks.at(i).toObject();
        WorkflowTaskInstance ti;
        ti.taskId = jsonString(obj, QLatin1String("task_id")).trimmed();
        ti.state = jsonString(obj, QLatin1String("state")).trimmed();
        const int tryNum = int(jsonInteger(obj.value(QLatin1String("try_number")), 1));
        ti.tryNumber = tryNum > 0 ? tryNum : 1;
        ti.durationSec = parseDurationSeconds(obj.value(QLatin1String("duration")));
        ti.hostName = jsonString(obj, QLatin1String("hostname")).trimmed();
        ti.startTime = jsonString(obj, QLatin1String("start_date")).trimmed();
        if (!ti.taskId.isEmpty()) out.append(ti);
    }
    return out;
}

QString parseAirflowLogResponse(const QByteArray &body, QString *errorOut) {
    const QByteArray trimmed = body.trimmed();
    if (trimmed.isEmpty()) return {};
    if (trimmed.startsWith('{')) {
        QJsonParseError err;
        const QJsonDocument doc = QJsonDocument::fromJson(trimmed, &err);
        if (err.error == QJsonParseError::NoError && doc.isObject()) {
            const QJsonObject obj = doc.object();
            if (obj.contains(QLatin1String("content"))) {
                const QJsonValue content = obj.value(QLatin1String("content"));
                if (content.isString()) return content.toString();
                if (content.isArray()) {
                    const QJsonArray arr = content.toArray();
                    QStringList lines;
                    for (int i = 0; i < int(arr.size()); ++i) {
                        const QJsonValue item = arr.at(i);
                        if (item.isString()) lines.append(item.toString());
                        else if (item.isArray()) {
                            const QJsonArray pair = item.toArray();
                            if (pair.size() >= 2)
                                lines.append(QStringLiteral("[%1] %2").arg(pair.at(0).toString(), pair.at(1).toString()));
                            else if (pair.size() == 1)
                                lines.append(pair.at(0).toString());
                        }
                    }
                    return lines.join(QLatin1Char('\n'));
                }
                return {};
            }
            const QString detail = firstNonEmpty(jsonString(obj, QLatin1String("detail")),
                                                 jsonString(obj, QLatin1String("title")));
            if (!detail.isEmpty()) {
                setError(errorOut, detail);
                return {};
            }
        }
    }
    return QString::fromUtf8(body);
}

QStringList parseDolphinProjectsJson(const QByteArray &json, QString *errorOut) {
    QStringList out;
    QJsonValue data;
    if (!unwrapDolphinData(json, data, errorOut)) return out;
    const QJsonArray list = extractDolphinList(data);
    const int limit = qMin(int(list.size()), kMaxWorkflowItems);
    for (int i = 0; i < limit; ++i) {
        if (!list.at(i).isObject()) continue;
        const QJsonObject obj = list.at(i).toObject();
        const QString code = firstNonEmpty(jsonIdString(obj.value(QLatin1String("code"))),
                                           jsonIdString(obj.value(QLatin1String("id"))));
        const QString name = jsonString(obj, QLatin1String("name")).trimmed();
        if (!name.isEmpty() && !code.isEmpty()) out.append(QStringLiteral("%1 (%2)").arg(name, code));
        else if (!code.isEmpty()) out.append(code);
        else if (!name.isEmpty()) out.append(name);
    }
    return out;
}

QVector<WorkflowDefinition> parseDolphinDefinitionsJson(const QByteArray &json, QString *errorOut) {
    QVector<WorkflowDefinition> out;
    QJsonValue data;
    if (!unwrapDolphinData(json, data, errorOut)) return out;
    const QJsonArray list = extractDolphinList(data);
    const int limit = qMin(int(list.size()), kMaxWorkflowItems);
    out.reserve(limit);
    for (int i = 0; i < limit; ++i) {
        if (!list.at(i).isObject()) continue;
        const QJsonObject obj = list.at(i).toObject();
        WorkflowDefinition def;
        def.id = firstNonEmpty(jsonIdString(obj.value(QLatin1String("code"))),
                               jsonIdString(obj.value(QLatin1String("id"))));
        def.name = firstNonEmpty(jsonString(obj, QLatin1String("name")), def.id);
        def.paused = jsonString(obj, QLatin1String("releaseState")).trimmed()
                         .compare(QStringLiteral("OFFLINE"), Qt::CaseInsensitive) == 0;
        def.schedule = firstNonEmpty(jsonString(obj, QLatin1String("crontab")),
                                     jsonString(obj, QLatin1String("scheduleReleaseState")));
        def.owners = firstNonEmpty(jsonString(obj, QLatin1String("userName")),
                                   jsonString(obj, QLatin1String("modifyBy")));
        def.description = jsonString(obj, QLatin1String("description")).trimmed();
        def.scopeCode = jsonIdString(obj.value(QLatin1String("projectCode")));
        if (!def.id.isEmpty()) out.append(def);
    }
    return out;
}

QVector<WorkflowRun> parseDolphinInstancesJson(const QByteArray &json, QString *errorOut) {
    QVector<WorkflowRun> out;
    QJsonValue data;
    if (!unwrapDolphinData(json, data, errorOut)) return out;
    const QJsonArray list = extractDolphinList(data);
    const int limit = qMin(int(list.size()), kMaxWorkflowItems);
    out.reserve(limit);
    for (int i = 0; i < limit; ++i) {
        if (!list.at(i).isObject()) continue;
        const QJsonObject obj = list.at(i).toObject();
        WorkflowRun run;
        run.runId = jsonIdString(obj.value(QLatin1String("id")));
        run.workflowId = firstNonEmpty(jsonIdString(obj.value(QLatin1String("processDefinitionCode"))),
                                       jsonIdString(obj.value(QLatin1String("processDefinitionId"))));
        if (run.workflowId.isEmpty()) run.workflowId = jsonString(obj, QLatin1String("name")).trimmed();
        run.state = jsonString(obj, QLatin1String("state")).trimmed();
        run.startTime = jsonString(obj, QLatin1String("startTime")).trimmed();
        run.endTime = jsonString(obj, QLatin1String("endTime")).trimmed();
        run.triggerType = jsonString(obj, QLatin1String("commandType")).trimmed();
        if (!run.runId.isEmpty()) out.append(run);
    }
    return out;
}

QVector<WorkflowTaskInstance> parseDolphinTaskInstancesJson(const QByteArray &json, QString *errorOut) {
    QVector<WorkflowTaskInstance> out;
    QJsonValue data;
    if (!unwrapDolphinData(json, data, errorOut)) return out;
    const QJsonArray list = extractDolphinList(data);
    const int limit = qMin(int(list.size()), kMaxWorkflowItems);
    out.reserve(limit);
    for (int i = 0; i < limit; ++i) {
        if (!list.at(i).isObject()) continue;
        const QJsonObject obj = list.at(i).toObject();
        WorkflowTaskInstance ti;
        ti.taskId = firstNonEmpty(jsonIdString(obj.value(QLatin1String("id"))),
                                  jsonString(obj, QLatin1String("name")));
        ti.state = jsonString(obj, QLatin1String("state")).trimmed();
        if (obj.contains(QLatin1String("retryTimes"))) {
            const int retries = int(jsonInteger(obj.value(QLatin1String("retryTimes")), 0));
            ti.tryNumber = retries >= 0 ? retries + 1 : 1;
        } else if (obj.contains(QLatin1String("tryNumber"))) {
            const int tryNum = int(jsonInteger(obj.value(QLatin1String("tryNumber")), 1));
            ti.tryNumber = tryNum > 0 ? tryNum : 1;
        }
        ti.durationSec = parseDurationSeconds(obj.value(QLatin1String("duration")));
        ti.hostName = jsonString(obj, QLatin1String("host")).trimmed();
        ti.startTime = jsonString(obj, QLatin1String("startTime")).trimmed();
        if (!ti.taskId.isEmpty()) out.append(ti);
    }
    return out;
}

QString parseDolphinLogJson(const QByteArray &json, QString *errorOut) {
    QJsonValue data;
    if (!unwrapDolphinData(json, data, errorOut)) return {};
    if (data.isString()) return data.toString();
    if (data.isObject()) {
        const QJsonObject obj = data.toObject();
        if (obj.value(QLatin1String("message")).isString()) return obj.value(QLatin1String("message")).toString();
        if (obj.value(QLatin1String("log")).isString()) return obj.value(QLatin1String("log")).toString();
    }
    return {};
}

QStringList parseTemporalNamespacesJson(const QByteArray &json, QString *errorOut) {
    QStringList out;
    QJsonObject root;
    if (!parseJsonObject(json, root, errorOut)) return out;
    const QJsonArray arr = root.value(QLatin1String("namespaces")).toArray();
    const int limit = qMin(int(arr.size()), kMaxWorkflowItems);
    for (int i = 0; i < limit; ++i) {
        const QJsonValue item = arr.at(i);
        if (item.isString()) {
            const QString name = item.toString().trimmed();
            if (!name.isEmpty()) out.append(name);
            continue;
        }
        if (!item.isObject()) continue;
        const QJsonObject obj = item.toObject();
        QString name = obj.value(QLatin1String("namespaceInfo")).isObject()
                           ? jsonString(obj.value(QLatin1String("namespaceInfo")).toObject(),
                                        QLatin1String("name")).trimmed()
                           : QString{};
        if (name.isEmpty()) name = jsonString(obj, QLatin1String("name")).trimmed();
        if (!name.isEmpty()) out.append(name);
    }
    return out;
}

QVector<WorkflowRun> parseTemporalWorkflowsJson(const QByteArray &json, QString *errorOut) {
    QVector<WorkflowRun> out;
    QJsonObject root;
    if (!parseJsonObject(json, root, errorOut)) return out;
    const QJsonArray arr = root.value(QLatin1String("executions")).toArray();
    const int limit = qMin(int(arr.size()), kMaxWorkflowItems);
    out.reserve(limit);
    for (int i = 0; i < limit; ++i) {
        if (!arr.at(i).isObject()) continue;
        const QJsonObject obj = arr.at(i).toObject();
        const QJsonObject execObj = obj.value(QLatin1String("execution")).toObject();
        const QJsonObject typeObj = obj.value(QLatin1String("type")).toObject();
        WorkflowRun run;
        run.workflowId = firstNonEmpty(jsonString(execObj, QLatin1String("workflowId")),
                                       jsonString(obj, QLatin1String("workflowId")));
        run.runId = firstNonEmpty(jsonString(execObj, QLatin1String("runId")),
                                  jsonString(obj, QLatin1String("runId")));
        run.state = stripPrefixCI(jsonString(obj, QLatin1String("status")), QLatin1String("WORKFLOW_EXECUTION_STATUS_"));
        run.startTime = jsonString(obj, QLatin1String("startTime")).trimmed();
        run.endTime = jsonString(obj, QLatin1String("closeTime")).trimmed();
        run.triggerType = firstNonEmpty(jsonString(typeObj, QLatin1String("name")),
                                        jsonString(obj, QLatin1String("taskQueue")));
        if (!run.runId.isEmpty() || !run.workflowId.isEmpty()) out.append(run);
    }
    return out;
}

QVector<WorkflowTaskInstance> parseTemporalHistoryJson(const QByteArray &json, QString *errorOut) {
    QVector<WorkflowTaskInstance> out;
    QJsonObject root;
    if (!parseJsonObject(json, root, errorOut)) return out;
    const QJsonArray events = root.value(QLatin1String("history")).isObject()
                                  ? root.value(QLatin1String("history")).toObject().value(QLatin1String("events")).toArray()
                                  : root.value(QLatin1String("events")).toArray();
    const int limit = qMin(int(events.size()), kMaxWorkflowItems);
    out.reserve(limit);
    for (int i = 0; i < limit; ++i) {
        if (!events.at(i).isObject()) continue;
        const QJsonObject obj = events.at(i).toObject();
        const QString eventId = jsonIdString(obj.value(QLatin1String("eventId")));
        const QString shortType = stripPrefixCI(jsonString(obj, QLatin1String("eventType")), QLatin1String("EVENT_TYPE_"));
        WorkflowTaskInstance ti;
        ti.taskId = eventId.isEmpty() ? shortType : QStringLiteral("%1: %2").arg(eventId, shortType);
        ti.state = temporalEventState(shortType);
        ti.tryNumber = extractTemporalAttempt(obj);
        ti.hostName = extractTemporalAttrString(obj, QLatin1String("identity"));
        ti.startTime = jsonString(obj, QLatin1String("eventTime")).trimmed();
        if (!ti.taskId.isEmpty()) out.append(ti);
    }
    return out;
}

QStringList parseXxlJobGroupsJson(const QByteArray &json, QString *errorOut) {
    QStringList out;
    QJsonArray list;
    if (!unwrapXxlJobPageList(json, list, errorOut)) return out;
    const int limit = qMin(int(list.size()), kMaxWorkflowItems);
    for (int i = 0; i < limit; ++i) {
        if (!list.at(i).isObject()) continue;
        const QJsonObject obj = list.at(i).toObject();
        const QString id = jsonIdString(obj.value(QLatin1String("id")));
        const QString name = firstNonEmpty(jsonString(obj, QLatin1String("title")),
                                           jsonString(obj, QLatin1String("appname")));
        if (!name.isEmpty() && !id.isEmpty()) out.append(QStringLiteral("%1 (%2)").arg(name, id));
        else if (!id.isEmpty()) out.append(id);
        else if (!name.isEmpty()) out.append(name);
    }
    return out;
}

QVector<WorkflowDefinition> parseXxlJobInfosJson(const QByteArray &json, QString *errorOut) {
    QVector<WorkflowDefinition> out;
    QJsonArray list;
    if (!unwrapXxlJobPageList(json, list, errorOut)) return out;
    const int limit = qMin(int(list.size()), kMaxWorkflowItems);
    out.reserve(limit);
    for (int i = 0; i < limit; ++i) {
        if (!list.at(i).isObject()) continue;
        const QJsonObject obj = list.at(i).toObject();
        WorkflowDefinition def;
        def.id = jsonIdString(obj.value(QLatin1String("id")));
        def.name = firstNonEmpty(firstNonEmpty(jsonString(obj, QLatin1String("jobDesc")),
                                               jsonString(obj, QLatin1String("executorHandler"))),
                                 def.id);
        def.paused = (jsonInteger(obj.value(QLatin1String("triggerStatus")), 0) == 0);
        const QString schedType = jsonString(obj, QLatin1String("scheduleType")).trimmed();
        const QString schedConf = firstNonEmpty(jsonString(obj, QLatin1String("scheduleConf")),
                                                jsonString(obj, QLatin1String("jobCron")));
        if (!schedConf.isEmpty() && !schedType.isEmpty() &&
            schedType.compare(QStringLiteral("CRON"), Qt::CaseInsensitive) != 0 &&
            schedType.compare(QStringLiteral("NONE"), Qt::CaseInsensitive) != 0) {
            def.schedule = QStringLiteral("%1 (%2)").arg(schedConf, schedType);
        } else {
            def.schedule = schedConf.isEmpty() ? schedType : schedConf;
        }
        def.owners = jsonString(obj, QLatin1String("author")).trimmed();
        def.description = firstNonEmpty(jsonString(obj, QLatin1String("executorHandler")),
                                        jsonString(obj, QLatin1String("glueType")));
        def.scopeCode = jsonIdString(obj.value(QLatin1String("jobGroup")));
        if (!def.id.isEmpty()) out.append(def);
    }
    return out;
}

QVector<WorkflowRun> parseXxlJobLogsJson(const QByteArray &json, QString *errorOut) {
    QVector<WorkflowRun> out;
    QJsonArray list;
    if (!unwrapXxlJobPageList(json, list, errorOut)) return out;
    const int limit = qMin(int(list.size()), kMaxWorkflowItems);
    out.reserve(limit);
    for (int i = 0; i < limit; ++i) {
        if (!list.at(i).isObject()) continue;
        const QJsonObject obj = list.at(i).toObject();
        WorkflowRun run;
        run.runId = jsonIdString(obj.value(QLatin1String("id")));
        run.workflowId = jsonIdString(obj.value(QLatin1String("jobId")));
        const qint64 trigCode = jsonInteger(obj.value(QLatin1String("triggerCode")), 0);
        const qint64 handleCode = jsonInteger(obj.value(QLatin1String("handleCode")), 0);
        if (trigCode != 0 && trigCode != 200) run.state = QStringLiteral("TRIGGER_FAIL");
        else if (handleCode == 200) run.state = QStringLiteral("SUCCESS");
        else if (handleCode != 0) run.state = QStringLiteral("FAIL");
        else if (trigCode == 200) run.state = QStringLiteral("RUNNING");
        else run.state = QStringLiteral("WAITING");
        run.startTime = jsonString(obj, QLatin1String("triggerTime")).trimmed();
        run.endTime = jsonString(obj, QLatin1String("handleTime")).trimmed();
        run.triggerType = firstNonEmpty(jsonString(obj, QLatin1String("executorAddress")),
                                        jsonString(obj, QLatin1String("executorHandler")));
        if (!run.runId.isEmpty()) out.append(run);
    }
    return out;
}

QString parseXxlJobLogDetailJson(const QByteArray &json, QString *errorOut) {
    QJsonValue content;
    if (!xxlJobReturnOk(json, &content, errorOut, quesail::trText(QStringLiteral("读取 XXL-JOB 日志失败"))))
        return {};
    if (content.isString()) return content.toString();
    if (content.isObject()) return jsonString(content.toObject(), QLatin1String("logContent"));
    return {};
}

bool testWorkflowSchedulerConnection(const ConnectionProfile &profile,
                                     QString *infoOut, QString *errorOut, int timeoutMs) {
    const QString base = buildWorkflowBaseUrl(profile);
    if (base.isEmpty()) {
        setError(errorOut, quesail::trText(QStringLiteral("请填写调度服务主机地址")));
        return false;
    }
    const int effTimeout = timeoutMs > 0 ? timeoutMs : 6000;

    if (profile.driver == DatabaseKind::Airflow) {
        const auto res = sendWorkflowHttpRequest(profile, QByteArrayLiteral("GET"),
                                                 base + QStringLiteral("/api/v1/health"), {}, {}, effTimeout);
        if (!res.ok) { setError(errorOut, res.error); return false; }
        if (infoOut) {
            QJsonObject obj; QString dummy;
            if (parseJsonObject(res.body, obj, &dummy)) {
                const QString meta = jsonString(obj.value(QLatin1String("metadatabase")).toObject(), QLatin1String("status"));
                const QString sched = jsonString(obj.value(QLatin1String("scheduler")).toObject(), QLatin1String("status"));
                *infoOut = quesail::trText(QStringLiteral("Airflow 健康（元数据库：%1，调度器：%2）"))
                               .arg(meta.isEmpty() ? QStringLiteral("unknown") : meta,
                                    sched.isEmpty() ? QStringLiteral("unknown") : sched);
            } else {
                *infoOut = quesail::trText(QStringLiteral("Airflow 连接成功"));
            }
        }
        return true;
    }
    if (profile.driver == DatabaseKind::DolphinScheduler) {
        const auto res = sendWorkflowHttpRequest(profile, QByteArrayLiteral("GET"),
                                                 dolphinApiBase(profile) + QStringLiteral("/projects?pageNo=1&pageSize=1"),
                                                 {}, {}, effTimeout);
        if (!res.ok) { setError(errorOut, res.error); return false; }
        QString parseErr;
        const QStringList projects = parseDolphinProjectsJson(res.body, &parseErr);
        if (!parseErr.isEmpty()) { setError(errorOut, parseErr); return false; }
        if (infoOut)
            *infoOut = quesail::trText(QStringLiteral("DolphinScheduler 连接成功（检测到 %1 个项目样例）")).arg(int(projects.size()));
        return true;
    }
    if (profile.driver == DatabaseKind::Temporal) {
        const auto res = sendWorkflowHttpRequest(profile, QByteArrayLiteral("GET"),
                                                 base + QStringLiteral("/api/v1/namespaces"), {}, {}, effTimeout);
        if (!res.ok) { setError(errorOut, res.error); return false; }
        QString parseErr;
        const QStringList ns = parseTemporalNamespacesJson(res.body, &parseErr);
        if (!parseErr.isEmpty()) { setError(errorOut, parseErr); return false; }
        if (infoOut)
            *infoOut = quesail::trText(QStringLiteral("Temporal 连接成功（%1 个命名空间）")).arg(int(ns.size()));
        return true;
    }
    if (profile.driver == DatabaseKind::XxlJob) {
        QByteArray identity;
        if (!xxlJobAuthenticate(profile, base, identity, errorOut, effTimeout)) return false;
        const auto res = xxlJobRequest(profile, QByteArrayLiteral("POST"),
                                       base + QStringLiteral("/jobgroup/pageList"), identity,
                                       QByteArrayLiteral("start=0&length=1&appname=&title="),
                                       QByteArrayLiteral("application/x-www-form-urlencoded"), effTimeout);
        if (!res.ok) { setError(errorOut, res.error); return false; }
        QString parseErr;
        const QStringList groups = parseXxlJobGroupsJson(res.body, &parseErr);
        if (!parseErr.isEmpty()) {
            setError(errorOut, sanitizeXxlJobError(parseErr, profile.password, identity));
            return false;
        }
        if (infoOut)
            *infoOut = quesail::trText(QStringLiteral("XXL-JOB 连接成功（检测到 %1 个执行器样例）")).arg(int(groups.size()));
        return true;
    }
    setError(errorOut, quesail::trText(QStringLiteral("不支持的工作流调度引擎")));
    return false;
}

QStringList listWorkflowScopes(const ConnectionProfile &profile, QString *errorOut) {
    if (profile.driver == DatabaseKind::Airflow) return QStringList{QStringLiteral("default")};
    const QString base = buildWorkflowBaseUrl(profile);
    if (base.isEmpty()) {
        setError(errorOut, quesail::trText(QStringLiteral("请填写调度服务主机地址")));
        return {};
    }
    if (profile.driver == DatabaseKind::DolphinScheduler) {
        const auto res = sendWorkflowHttpRequest(profile, QByteArrayLiteral("GET"),
                                                 dolphinApiBase(profile) + QStringLiteral("/projects?pageNo=1&pageSize=100"));
        if (!res.ok) { setError(errorOut, res.error); return {}; }
        return parseDolphinProjectsJson(res.body, errorOut);
    }
    if (profile.driver == DatabaseKind::Temporal) {
        const auto res = sendWorkflowHttpRequest(profile, QByteArrayLiteral("GET"),
                                                 base + QStringLiteral("/api/v1/namespaces"));
        if (!res.ok) { setError(errorOut, res.error); return {}; }
        return parseTemporalNamespacesJson(res.body, errorOut);
    }
    if (profile.driver == DatabaseKind::XxlJob) {
        QByteArray identity;
        if (!xxlJobAuthenticate(profile, base, identity, errorOut)) return {};
        const auto res = xxlJobRequest(profile, QByteArrayLiteral("POST"),
                                       base + QStringLiteral("/jobgroup/pageList"), identity,
                                       QByteArrayLiteral("start=0&length=100&appname=&title="),
                                       QByteArrayLiteral("application/x-www-form-urlencoded"));
        if (!res.ok) { setError(errorOut, res.error); return {}; }
        QString parseErr;
        const QStringList groups = parseXxlJobGroupsJson(res.body, &parseErr);
        if (!parseErr.isEmpty()) setError(errorOut, sanitizeXxlJobError(parseErr, profile.password, identity));
        return groups;
    }
    setError(errorOut, quesail::trText(QStringLiteral("不支持的工作流调度引擎")));
    return {};
}

QVector<WorkflowDefinition> listWorkflowDefinitions(const ConnectionProfile &profile,
                                                    const QString &scope, QString *errorOut) {
    const QString base = buildWorkflowBaseUrl(profile);
    if (base.isEmpty()) { setError(errorOut, quesail::trText(QStringLiteral("请填写调度服务主机地址"))); return {}; }
    if (profile.driver == DatabaseKind::Airflow) {
        const auto res = sendWorkflowHttpRequest(profile, QByteArrayLiteral("GET"),
                                                 base + QStringLiteral("/api/v1/dags?limit=100"));
        if (!res.ok) { setError(errorOut, res.error); return {}; }
        return parseAirflowDagsJson(res.body, errorOut);
    }
    if (profile.driver == DatabaseKind::DolphinScheduler) {
        const QString code = resolveDolphinScopeCode(profile, scope, errorOut);
        if (code.isEmpty()) return {};
        const QString url = dolphinApiBase(profile) + QStringLiteral("/projects/") + encodeSeg(code) +
                            QStringLiteral("/process-definition?pageNo=1&pageSize=100");
        const auto res = sendWorkflowHttpRequest(profile, QByteArrayLiteral("GET"), url);
        if (!res.ok) { setError(errorOut, res.error); return {}; }
        return parseDolphinDefinitionsJson(res.body, errorOut);
    }
    if (profile.driver == DatabaseKind::Temporal) {
        const QString ns = resolveTemporalNamespace(profile, scope);
        const QString url = base + QStringLiteral("/api/v1/namespaces/") + encodeSeg(ns) +
                            QStringLiteral("/workflows?pageSize=100");
        const auto res = sendWorkflowHttpRequest(profile, QByteArrayLiteral("GET"), url);
        if (!res.ok) { setError(errorOut, res.error); return {}; }
        const QVector<WorkflowRun> runs = parseTemporalWorkflowsJson(res.body, errorOut);
        QVector<WorkflowDefinition> defs;
        QHash<QString, int> seen;
        for (int i = 0; i < int(runs.size()); ++i) {
            const WorkflowRun &r = runs.at(i);
            if (r.workflowId.isEmpty() || seen.contains(r.workflowId)) continue;
            seen.insert(r.workflowId, int(defs.size()));
            defs.append(WorkflowDefinition{r.workflowId, r.workflowId, false, r.triggerType, ns, r.state, ns});
        }
        return defs;
    }
    if (profile.driver == DatabaseKind::XxlJob) {
        QByteArray identity;
        if (!xxlJobAuthenticate(profile, base, identity, errorOut)) return {};
        const QByteArray form = encodeFormPair(QLatin1String("jobGroup"), resolveXxlJobGroupId(profile, scope)) +
                                QByteArrayLiteral("&triggerStatus=-1&jobDesc=&executorHandler=&author=&start=0&length=100");
        const auto res = xxlJobRequest(profile, QByteArrayLiteral("POST"),
                                       base + QStringLiteral("/jobinfo/pageList"), identity, form,
                                       QByteArrayLiteral("application/x-www-form-urlencoded"));
        if (!res.ok) { setError(errorOut, res.error); return {}; }
        QString parseErr;
        const auto defs = parseXxlJobInfosJson(res.body, &parseErr);
        if (!parseErr.isEmpty()) setError(errorOut, sanitizeXxlJobError(parseErr, profile.password, identity));
        return defs;
    }
    setError(errorOut, quesail::trText(QStringLiteral("不支持的工作流调度引擎")));
    return {};
}

QVector<WorkflowRun> listWorkflowRuns(const ConnectionProfile &profile, const QString &workflowId,
                                      const QString &scope, QString *errorOut) {
    const QString base = buildWorkflowBaseUrl(profile);
    if (base.isEmpty()) { setError(errorOut, quesail::trText(QStringLiteral("请填写调度服务主机地址"))); return {}; }
    if (profile.driver == DatabaseKind::Airflow) {
        if (workflowId.trimmed().isEmpty()) { setError(errorOut, quesail::trText(QStringLiteral("请选择一个 DAG"))); return {}; }
        const QString url = base + QStringLiteral("/api/v1/dags/") + encodeSeg(workflowId.trimmed()) +
                            QStringLiteral("/dagRuns?limit=50&order_by=-start_date");
        const auto res = sendWorkflowHttpRequest(profile, QByteArrayLiteral("GET"), url);
        if (!res.ok) { setError(errorOut, res.error); return {}; }
        return parseAirflowRunsJson(res.body, errorOut);
    }
    if (profile.driver == DatabaseKind::DolphinScheduler) {
        const QString code = resolveDolphinScopeCode(profile, scope, errorOut);
        if (code.isEmpty()) return {};
        QString url = dolphinApiBase(profile) + QStringLiteral("/projects/") + encodeSeg(code) +
                      QStringLiteral("/process-instances?pageNo=1&pageSize=50");
        if (!workflowId.trimmed().isEmpty())
            url += QStringLiteral("&processDefinitionCode=") + encodeSeg(workflowId.trimmed());
        const auto res = sendWorkflowHttpRequest(profile, QByteArrayLiteral("GET"), url);
        if (!res.ok) { setError(errorOut, res.error); return {}; }
        return parseDolphinInstancesJson(res.body, errorOut);
    }
    if (profile.driver == DatabaseKind::Temporal) {
        const QString ns = resolveTemporalNamespace(profile, scope);
        const QString url = base + QStringLiteral("/api/v1/namespaces/") + encodeSeg(ns) +
                            QStringLiteral("/workflows?pageSize=100");
        const auto res = sendWorkflowHttpRequest(profile, QByteArrayLiteral("GET"), url);
        if (!res.ok) { setError(errorOut, res.error); return {}; }
        const QVector<WorkflowRun> allRuns = parseTemporalWorkflowsJson(res.body, errorOut);
        const QString filterId = workflowId.trimmed();
        if (filterId.isEmpty()) return allRuns;
        QVector<WorkflowRun> filtered;
        for (int i = 0; i < int(allRuns.size()); ++i) {
            if (allRuns.at(i).workflowId == filterId) filtered.append(allRuns.at(i));
        }
        return filtered;
    }
    if (profile.driver == DatabaseKind::XxlJob) {
        QByteArray identity;
        if (!xxlJobAuthenticate(profile, base, identity, errorOut)) return {};
        const QString jobId = workflowId.trimmed().isEmpty() ? QStringLiteral("0") : workflowId.trimmed();
        const QByteArray form = encodeFormPair(QLatin1String("jobGroup"), resolveXxlJobGroupId(profile, scope)) + '&' +
                                encodeFormPair(QLatin1String("jobId"), jobId) +
                                QByteArrayLiteral("&logStatus=-1&filterTime=&start=0&length=50");
        const auto res = xxlJobRequest(profile, QByteArrayLiteral("POST"),
                                       base + QStringLiteral("/joblog/pageList"), identity, form,
                                       QByteArrayLiteral("application/x-www-form-urlencoded"));
        if (!res.ok) { setError(errorOut, res.error); return {}; }
        QString parseErr;
        const auto runs = parseXxlJobLogsJson(res.body, &parseErr);
        if (!parseErr.isEmpty()) setError(errorOut, sanitizeXxlJobError(parseErr, profile.password, identity));
        return runs;
    }
    setError(errorOut, quesail::trText(QStringLiteral("不支持的工作流调度引擎")));
    return {};
}

QVector<WorkflowTaskInstance> listWorkflowTasks(const ConnectionProfile &profile, const QString &workflowId,
                                                const QString &runId, const QString &scope, QString *errorOut) {
    const QString base = buildWorkflowBaseUrl(profile);
    if (base.isEmpty()) { setError(errorOut, quesail::trText(QStringLiteral("请填写调度服务主机地址"))); return {}; }
    if (profile.driver == DatabaseKind::Airflow) {
        if (workflowId.trimmed().isEmpty() || runId.trimmed().isEmpty()) {
            setError(errorOut, quesail::trText(QStringLiteral("请先选择工作流及运行记录"))); return {};
        }
        const QString url = base + QStringLiteral("/api/v1/dags/") + encodeSeg(workflowId.trimmed()) +
                            QStringLiteral("/dagRuns/") + encodeSeg(runId.trimmed()) +
                            QStringLiteral("/taskInstances?limit=100");
        const auto res = sendWorkflowHttpRequest(profile, QByteArrayLiteral("GET"), url);
        if (!res.ok) { setError(errorOut, res.error); return {}; }
        return parseAirflowTasksJson(res.body, errorOut);
    }
    if (profile.driver == DatabaseKind::DolphinScheduler) {
        const QString code = resolveDolphinScopeCode(profile, scope, errorOut);
        if (code.isEmpty()) return {};
        if (runId.trimmed().isEmpty()) { setError(errorOut, quesail::trText(QStringLiteral("请先选择工作流实例"))); return {}; }
        const QString url = dolphinApiBase(profile) + QStringLiteral("/projects/") + encodeSeg(code) +
                            QStringLiteral("/task-instances?pageNo=1&pageSize=100&processInstanceId=") +
                            encodeSeg(runId.trimmed());
        const auto res = sendWorkflowHttpRequest(profile, QByteArrayLiteral("GET"), url);
        if (!res.ok) { setError(errorOut, res.error); return {}; }
        return parseDolphinTaskInstancesJson(res.body, errorOut);
    }
    if (profile.driver == DatabaseKind::Temporal) {
        if (workflowId.trimmed().isEmpty()) { setError(errorOut, quesail::trText(QStringLiteral("请先选择工作流"))); return {}; }
        const QString ns = resolveTemporalNamespace(profile, scope);
        QString url = base + QStringLiteral("/api/v1/namespaces/") + encodeSeg(ns) +
                      QStringLiteral("/workflows/") + encodeSeg(workflowId.trimmed()) + QStringLiteral("/history");
        if (!runId.trimmed().isEmpty()) url += QStringLiteral("?execution.runId=") + encodeSeg(runId.trimmed());
        const auto res = sendWorkflowHttpRequest(profile, QByteArrayLiteral("GET"), url);
        if (!res.ok) { setError(errorOut, res.error); return {}; }
        return parseTemporalHistoryJson(res.body, errorOut);
    }
    if (profile.driver == DatabaseKind::XxlJob) {
        const QString logId = runId.trimmed();
        if (logId.isEmpty()) return {};
        return QVector<WorkflowTaskInstance>{
            WorkflowTaskInstance{logId, QStringLiteral("LOG"), 1, 0.0, {}, {}}};
    }
    setError(errorOut, quesail::trText(QStringLiteral("不支持的工作流调度引擎")));
    return {};
}

QString fetchWorkflowTaskLog(const ConnectionProfile &profile, const QString &workflowId,
                             const QString &runId, const QString &taskId, int tryNumber,
                             const QString &scope, QString *errorOut) {
    const QString base = buildWorkflowBaseUrl(profile);
    if (base.isEmpty()) { setError(errorOut, quesail::trText(QStringLiteral("请填写调度服务主机地址"))); return {}; }
    const int safeTry = tryNumber > 0 ? tryNumber : 1;
    if (profile.driver == DatabaseKind::Airflow) {
        if (workflowId.trimmed().isEmpty() || runId.trimmed().isEmpty() || taskId.trimmed().isEmpty()) {
            setError(errorOut, quesail::trText(QStringLiteral("请选择工作流、运行记录及任务实例"))); return {};
        }
        const QString url = base + QStringLiteral("/api/v1/dags/") + encodeSeg(workflowId.trimmed()) +
                            QStringLiteral("/dagRuns/") + encodeSeg(runId.trimmed()) +
                            QStringLiteral("/taskInstances/") + encodeSeg(taskId.trimmed()) +
                            QStringLiteral("/logs/") + QString::number(safeTry);
        const auto res = sendWorkflowHttpRequest(profile, QByteArrayLiteral("GET"), url);
        if (!res.ok) { setError(errorOut, res.error); return {}; }
        return parseAirflowLogResponse(res.body, errorOut);
    }
    if (profile.driver == DatabaseKind::DolphinScheduler) {
        if (taskId.trimmed().isEmpty()) { setError(errorOut, quesail::trText(QStringLiteral("请选择任务实例"))); return {}; }
        const QString url = dolphinApiBase(profile) + QStringLiteral("/log/detail?taskInstanceId=") +
                            encodeSeg(taskId.trimmed()) + QStringLiteral("&skipLineNum=0&limit=2000");
        const auto res = sendWorkflowHttpRequest(profile, QByteArrayLiteral("GET"), url);
        if (!res.ok) { setError(errorOut, res.error); return {}; }
        return parseDolphinLogJson(res.body, errorOut);
    }
    if (profile.driver == DatabaseKind::Temporal) {
        QString err;
        const auto events = listWorkflowTasks(profile, workflowId, runId, scope, &err);
        if (!err.isEmpty()) { setError(errorOut, err); return {}; }
        return formatTemporalEventsAsLog(events, taskId);
    }
    if (profile.driver == DatabaseKind::XxlJob) {
        const QString logId = firstNonEmpty(runId, taskId);
        if (logId.isEmpty()) { setError(errorOut, quesail::trText(QStringLiteral("请选择调度记录"))); return {}; }
        QByteArray identity;
        if (!xxlJobAuthenticate(profile, base, identity, errorOut)) return {};
        const QString url = base + QStringLiteral("/joblog/logDetailCat?logId=") +
                            encodeSeg(logId) + QStringLiteral("&fromLineNum=1");
        const auto res = xxlJobRequest(profile, QByteArrayLiteral("GET"), url, identity);
        if (!res.ok) { setError(errorOut, res.error); return {}; }
        QString parseErr;
        const QString log = parseXxlJobLogDetailJson(res.body, &parseErr);
        if (!parseErr.isEmpty()) setError(errorOut, sanitizeXxlJobError(parseErr, profile.password, identity));
        return log;
    }
    setError(errorOut, quesail::trText(QStringLiteral("不支持的工作流调度引擎")));
    return {};
}

WorkflowOpResult triggerWorkflowRun(const ConnectionProfile &profile, const QString &workflowId, const QString &scope) {
    WorkflowOpResult out;
    if (profile.readOnly) { out.error = quesail::trText(QStringLiteral("只读连接不允许触发工作流运行")); return out; }
    const QString base = buildWorkflowBaseUrl(profile);
    if (base.isEmpty()) { out.error = quesail::trText(QStringLiteral("请填写调度服务主机地址")); return out; }
    const QString wfId = workflowId.trimmed();
    if (wfId.isEmpty()) { out.error = quesail::trText(QStringLiteral("请先选择要触发的工作流")); return out; }

    if (profile.driver == DatabaseKind::Airflow) {
        const QString url = base + QStringLiteral("/api/v1/dags/") + encodeSeg(wfId) + QStringLiteral("/dagRuns");
        const auto res = sendWorkflowHttpRequest(profile, QByteArrayLiteral("POST"), url,
                                                 QByteArrayLiteral("{\"conf\":{}}"), QByteArrayLiteral("application/json"));
        if (!res.ok) { out.error = res.error; return out; }
        out.ok = true;
        out.message = quesail::trText(QStringLiteral("已触发 DAG：%1")).arg(wfId);
        return out;
    }
    if (profile.driver == DatabaseKind::DolphinScheduler) {
        QString scopeErr;
        const QString code = resolveDolphinScopeCode(profile, scope, &scopeErr);
        if (code.isEmpty()) { out.error = scopeErr; return out; }
        const QString url = dolphinApiBase(profile) + QStringLiteral("/projects/") + encodeSeg(code) +
                            QStringLiteral("/executors/start-process-instance");
        QUrlQuery form;
        form.addQueryItem(QStringLiteral("processDefinitionCode"), wfId);
        form.addQueryItem(QStringLiteral("scheduleTime"), QString{});
        form.addQueryItem(QStringLiteral("failureStrategy"), QStringLiteral("CONTINUE"));
        form.addQueryItem(QStringLiteral("warningType"), QStringLiteral("NONE"));
        form.addQueryItem(QStringLiteral("processInstancePriority"), QStringLiteral("MEDIUM"));
        form.addQueryItem(QStringLiteral("execType"), QStringLiteral("START_PROCESS"));
        return postDolphinForm(profile, url, form, quesail::trText(QStringLiteral("已触发工作流：%1")).arg(wfId));
    }
    if (profile.driver == DatabaseKind::XxlJob) {
        const QByteArray form = encodeFormPair(QLatin1String("id"), wfId) +
                                QByteArrayLiteral("&executorParam=&addressList=");
        return xxlJobPostOp(profile, base, QStringLiteral("/jobinfo/trigger"), form,
                            quesail::trText(QStringLiteral("已触发任务：%1")).arg(wfId),
                            quesail::trText(QStringLiteral("触发 XXL-JOB 任务失败")));
    }
    out.error = profile.driver == DatabaseKind::Temporal
                    ? quesail::trText(QStringLiteral("Temporal HTTP 接口暂不支持直接触发工作流"))
                    : quesail::trText(QStringLiteral("不支持的工作流调度引擎"));
    return out;
}

WorkflowOpResult setWorkflowPaused(const ConnectionProfile &profile, const QString &workflowId,
                                   bool paused, const QString &scope) {
    WorkflowOpResult out;
    if (profile.readOnly) { out.error = quesail::trText(QStringLiteral("只读连接不允许修改工作流状态")); return out; }
    const QString base = buildWorkflowBaseUrl(profile);
    if (base.isEmpty()) { out.error = quesail::trText(QStringLiteral("请填写调度服务主机地址")); return out; }
    const QString wfId = workflowId.trimmed();
    if (wfId.isEmpty()) { out.error = quesail::trText(QStringLiteral("请先选择工作流")); return out; }

    if (profile.driver == DatabaseKind::Airflow) {
        const QString url = base + QStringLiteral("/api/v1/dags/") + encodeSeg(wfId);
        const QByteArray payload = paused ? QByteArrayLiteral("{\"is_paused\":true}") : QByteArrayLiteral("{\"is_paused\":false}");
        const auto res = sendWorkflowHttpRequest(profile, QByteArrayLiteral("PATCH"), url, payload, QByteArrayLiteral("application/json"));
        if (!res.ok) { out.error = res.error; return out; }
        out.ok = true;
        out.message = paused ? quesail::trText(QStringLiteral("已暂停 DAG：%1")).arg(wfId)
                             : quesail::trText(QStringLiteral("已恢复 DAG：%1")).arg(wfId);
        return out;
    }
    if (profile.driver == DatabaseKind::DolphinScheduler) {
        QString scopeErr;
        const QString code = resolveDolphinScopeCode(profile, scope, &scopeErr);
        if (code.isEmpty()) { out.error = scopeErr; return out; }
        const QString url = dolphinApiBase(profile) + QStringLiteral("/projects/") + encodeSeg(code) +
                            QStringLiteral("/process-definition/") + encodeSeg(wfId) + QStringLiteral("/release");
        QUrlQuery form;
        form.addQueryItem(QStringLiteral("releaseState"), paused ? QStringLiteral("OFFLINE") : QStringLiteral("ONLINE"));
        const QString msg = paused ? quesail::trText(QStringLiteral("已下线工作流：%1")).arg(wfId)
                                   : quesail::trText(QStringLiteral("已上线工作流：%1")).arg(wfId);
        return postDolphinForm(profile, url, form, msg);
    }
    if (profile.driver == DatabaseKind::XxlJob) {
        const QString path = paused ? QStringLiteral("/jobinfo/stop") : QStringLiteral("/jobinfo/start");
        const QString msg = paused ? quesail::trText(QStringLiteral("已停止任务：%1")).arg(wfId)
                                   : quesail::trText(QStringLiteral("已启动任务：%1")).arg(wfId);
        const QString fail = paused ? quesail::trText(QStringLiteral("停止 XXL-JOB 任务失败"))
                                    : quesail::trText(QStringLiteral("启动 XXL-JOB 任务失败"));
        return xxlJobPostOp(profile, base, path, encodeFormPair(QLatin1String("id"), wfId), msg, fail);
    }
    out.error = profile.driver == DatabaseKind::Temporal
                    ? quesail::trText(QStringLiteral("Temporal 不支持暂停或恢复工作流定义"))
                    : quesail::trText(QStringLiteral("不支持的工作流调度引擎"));
    return out;
}

} // namespace quesail
