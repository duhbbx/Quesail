// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/emqx_client.hpp"
#include "quesail/i18n.hpp"
#include "quesail/json_integer.hpp"

#include <QEventLoop>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkProxy>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QSslCertificate>
#include <QSslConfiguration>
#include <QSslError>
#include <QTimer>
#include <QUrl>

#include <cmath>

namespace quesail {
namespace {

void setError(QString *errorOut, const QString &message) {
    if (errorOut) *errorOut = message;
}

void setTruncated(bool *truncatedOut, bool truncated) {
    if (truncatedOut) *truncatedOut = truncated;
}

QString encodePathSegment(const QString &value) {
    return QString::fromLatin1(QUrl::toPercentEncoding(value));
}

QString compactJsonObject(const QJsonObject &obj) {
    return QString::fromUtf8(QJsonDocument(obj).toJson(QJsonDocument::Compact));
}

QString jsonString(const QJsonObject &obj, QLatin1String key) {
    const QJsonValue v = obj.value(key);
    if (v.isString()) return v.toString();
    if (v.isDouble()) {
        const qint64 integer = jsonInteger(v, 0);
        const double raw = v.toDouble();
        if (std::isfinite(raw) && double(integer) == raw) return QString::number(integer);
        return QString::number(raw, 'g', 12);
    }
    if (v.isBool()) return v.toBool() ? QStringLiteral("true") : QStringLiteral("false");
    return {};
}

bool jsonBool(const QJsonObject &obj, QLatin1String key, bool fallback = false) {
    const QJsonValue v = obj.value(key);
    if (v.isBool()) return v.toBool();
    if (v.isDouble()) return jsonInteger(v, fallback ? 1 : 0) != 0;
    if (v.isString()) {
        const QString s = v.toString().trimmed().toLower();
        if (s == QLatin1String("true") || s == QLatin1String("1") ||
            s == QLatin1String("yes") || s == QLatin1String("enabled")) {
            return true;
        }
        if (s == QLatin1String("false") || s == QLatin1String("0") ||
            s == QLatin1String("no") || s == QLatin1String("disabled")) {
            return false;
        }
    }
    return fallback;
}

bool parseJsonDoc(const QByteArray &json, QJsonDocument &docOut, QString *errorOut) {
    if (json.trimmed().isEmpty()) {
        setError(errorOut, quesail::trText(QStringLiteral("响应内容为空")));
        return false;
    }
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(json, &err);
    if (err.error != QJsonParseError::NoError) {
        setError(errorOut, quesail::trText(QStringLiteral("JSON 解析失败：%1")).arg(err.errorString()));
        return false;
    }
    docOut = doc;
    return true;
}

// Extracts resource objects from EMQX v5 responses ({data:[...]} or plain JSON array).
bool extractEmqxArray(const QByteArray &json,
                      QVector<QJsonObject> &itemsOut,
                      QString *errorOut,
                      bool *truncatedOut) {
    setTruncated(truncatedOut, false);
    QJsonDocument doc;
    if (!parseJsonDoc(json, doc, errorOut)) return false;

    QJsonArray rawArr;
    if (doc.isArray()) {
        rawArr = doc.array();
    } else if (doc.isObject()) {
        const QJsonObject root = doc.object();
        if (root.value(QLatin1String("data")).isArray()) {
            rawArr = root.value(QLatin1String("data")).toArray();
        } else if (root.contains(QLatin1String("message"))) {
            const QString msg = jsonString(root, QLatin1String("message")).trimmed();
            setError(errorOut, msg.isEmpty() ? quesail::trText(QStringLiteral("EMQX 接口返回错误")) : msg);
            return false;
        } else {
            setError(errorOut, quesail::trText(QStringLiteral("EMQX 响应缺少 data 数组字段")));
            return false;
        }
    } else {
        setError(errorOut, quesail::trText(QStringLiteral("响应不是有效的 JSON 对象或数组")));
        return false;
    }

    bool truncated = false;
    for (int i = 0; i < int(rawArr.size()); ++i) {
        if (int(itemsOut.size()) >= kEmqxMaxItems) {
            truncated = true;
            break;
        }
        if (rawArr.at(i).isObject()) {
            itemsOut.append(rawArr.at(i).toObject());
        }
    }
    setTruncated(truncatedOut, truncated);
    return true;
}

QString extractHttpErrorMessage(const QByteArray &body, const QString &user, const QString &password) {
    const QByteArray trimmed = body.trimmed();
    if (trimmed.isEmpty()) return {};
    QString raw;
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(trimmed, &err);
    if (err.error == QJsonParseError::NoError && doc.isObject()) {
        const QJsonObject obj = doc.object();
        for (const QLatin1String key : {QLatin1String("message"), QLatin1String("error"),
                                        QLatin1String("code"), QLatin1String("detail"),
                                        QLatin1String("reason")}) {
            const QString val = jsonString(obj, key).trimmed();
            if (!val.isEmpty()) {
                raw = val;
                break;
            }
        }
    }
    if (raw.isEmpty()) {
        raw = QString::fromUtf8(trimmed.left(240)).simplified();
    }
    return redactEmqxSecret(raw, user, password);
}

QString formatUptimeValue(const QJsonValue &uptimeVal) {
    if (uptimeVal.isString()) return uptimeVal.toString().trimmed();
    if (!uptimeVal.isDouble()) return {};
    qint64 seconds = jsonInteger(uptimeVal, 0);
    if (seconds > 1000000000LL) {
        seconds /= 1000;
    }
    if (seconds <= 0) return {};
    const qint64 days = seconds / 86400;
    const qint64 hours = (seconds % 86400) / 3600;
    const qint64 mins = (seconds % 3600) / 60;
    if (days > 0) {
        return quesail::trText(QStringLiteral("%1天 %2小时")).arg(days).arg(hours);
    }
    if (hours > 0) {
        return quesail::trText(QStringLiteral("%1小时 %2分")).arg(hours).arg(mins);
    }
    return quesail::trText(QStringLiteral("%1分")).arg(qMax<qint64>(1, mins));
}

void applyEmqxAuthHeader(const ConnectionProfile &profile, QNetworkRequest &req) {
    // Credentials remain strictly in memory for this request; never log, persist, or echo.
    const QString user = profile.user.trimmed();
    if (!user.isEmpty()) {
        const QByteArray creds = (user + QLatin1Char(':') + profile.password).toUtf8().toBase64();
        req.setRawHeader(QByteArrayLiteral("Authorization"), QByteArrayLiteral("Basic ") + creds);
    } else if (!profile.password.isEmpty()) {
        req.setRawHeader(QByteArrayLiteral("Authorization"),
                         QByteArrayLiteral("Bearer ") + profile.password.toUtf8());
    }
}

struct EmqxHttpResult {
    bool ok = false;
    int statusCode = 0;
    QByteArray body;
    bool truncated = false;
    QString error;
};

EmqxHttpResult sendEmqxHttpRequest(const ConnectionProfile &profile,
                                   const QByteArray &method,
                                   const QString &urlText,
                                   int timeoutOverrideMs = 0) {
    EmqxHttpResult result;
    const QUrl url(urlText);
    if (!url.isValid() || url.host().isEmpty()) {
        result.error = quesail::trText(QStringLiteral("无效的 EMQX 管理地址"));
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
    req.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("Quesail/Emqx"));
    req.setRawHeader(QByteArrayLiteral("Accept"), QByteArrayLiteral("application/json, text/plain, */*"));
    applyEmqxAuthHeader(profile, req);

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

    int timeoutMs = timeoutOverrideMs > 0 ? timeoutOverrideMs : kEmqxDefaultTimeoutMs;
    if (timeoutOverrideMs <= 0 && profile.advanced.connectTimeout > 0) {
        timeoutMs = qBound(3000, profile.advanced.connectTimeout * 1000, kEmqxDefaultTimeoutMs);
    }

    QNetworkReply *reply = nullptr;
    if (method == QByteArrayLiteral("GET")) {
        reply = nam.get(req);
    } else if (method == QByteArrayLiteral("DELETE")) {
        reply = nam.deleteResource(req);
    } else {
        reply = nam.sendCustomRequest(req, method);
    }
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
        const qint64 remaining = kEmqxMaxReplyBytes - qint64(result.body.size());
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
        const qint64 remaining = kEmqxMaxReplyBytes - qint64(result.body.size());
        if (remaining > 0) {
            result.body.append(reply->read(remaining));
        } else {
            result.truncated = true;
            overflowed = true;
        }
    }

    result.statusCode = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    const QNetworkReply::NetworkError netErr = reply->error();
    const QString netErrStr = redactEmqxSecret(reply->errorString(), profile.user, profile.password);
    reply->deleteLater();

    if (timedOut) {
        result.error = quesail::trText(QStringLiteral("请求超时（%1 秒）"))
                           .arg(qMax(1, (timeoutMs + 999) / 1000));
        return result;
    }
    if (overflowed) {
        result.error = quesail::trText(QStringLiteral("响应体超过 8 MB 上限"));
        return result;
    }
    if (result.statusCode >= 400) {
        const QString detail = extractHttpErrorMessage(result.body, profile.user, profile.password);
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

bool ensureBaseUrl(const ConnectionProfile &profile, QString &baseUrlOut, QString *errorOut) {
    baseUrlOut = buildEmqxBaseUrl(profile);
    if (baseUrlOut.isEmpty()) {
        setError(errorOut, quesail::trText(QStringLiteral("请先填写 EMQX 服务地址")));
        return false;
    }
    return true;
}

QString extractFirstVersionToken(const QString &text) {
    const QStringList lines = text.split(QLatin1Char('\n'));
    for (int i = 0; i < int(lines.size()); ++i) {
        const QString line = lines.at(i).trimmed();
        if (line.contains(QLatin1String("emqx"), Qt::CaseInsensitive)) {
            const QStringList tokens = line.split(QLatin1Char(' '), Qt::SkipEmptyParts);
            for (int j = 0; j < int(tokens.size()); ++j) {
                const QString tok = tokens.at(j).trimmed();
                if (!tok.isEmpty() && tok.at(0).isDigit() && tok.contains(QLatin1Char('.'))) {
                    return tok;
                }
            }
        }
    }
    return {};
}

} // namespace

QString buildEmqxBaseUrl(const ConnectionProfile &profile) {
    QString host = profile.host.trimmed();
    if (host.isEmpty()) return {};
    while (host.endsWith(QLatin1Char('/'))) host.chop(1);
    if (host.startsWith(QLatin1String("http://"), Qt::CaseInsensitive) ||
        host.startsWith(QLatin1String("https://"), Qt::CaseInsensitive)) {
        return host;
    }

    const QString scheme = profile.tls ? QStringLiteral("https") : QStringLiteral("http");
    const int effectivePort = profile.port > 0 ? profile.port : kEmqxDefaultPort;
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
    if (!hasExplicitPort && effectivePort > 0) {
        authority += QLatin1Char(':') + QString::number(effectivePort);
    }
    return scheme + QStringLiteral("://") + authority + pathSuffix;
}

QString emqxResourceDisplayName(EmqxResourceKind kind) {
    switch (kind) {
    case EmqxResourceKind::Clients: return quesail::trText(QStringLiteral("在线客户端"));
    case EmqxResourceKind::Subscriptions: return quesail::trText(QStringLiteral("订阅"));
    case EmqxResourceKind::Rules: return quesail::trText(QStringLiteral("规则引擎"));
    case EmqxResourceKind::Bridges: return quesail::trText(QStringLiteral("桥接与连接器"));
    case EmqxResourceKind::Nodes: return quesail::trText(QStringLiteral("节点"));
    }
    return {};
}

QString formatEmqxPrettyJson(const QString &rawJson) {
    const QByteArray bytes = rawJson.trimmed().toUtf8();
    if (bytes.isEmpty()) return {};
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(bytes, &err);
    if (err.error != QJsonParseError::NoError || (!doc.isObject() && !doc.isArray())) {
        return rawJson.trimmed();
    }
    return QString::fromUtf8(doc.toJson(QJsonDocument::Indented)).trimmed();
}

QString redactEmqxSecret(QString text, const QString &user, const QString &password) {
    if (password.isEmpty()) {
        return text;
    }
    const QString trimmedUser = user.trimmed();
    if (!trimmedUser.isEmpty()) {
        const QString combo = trimmedUser + QLatin1Char(':') + password;
        text.replace(combo, QStringLiteral("***"));
        const QString b64 = QString::fromLatin1(combo.toUtf8().toBase64());
        if (!b64.isEmpty()) {
            text.replace(b64, QStringLiteral("***"));
        }
    }
    const QString encoded = QString::fromLatin1(QUrl::toPercentEncoding(password));
    if (!encoded.isEmpty() && encoded != password) {
        text.replace(encoded, QStringLiteral("***"));
    }
    text.replace(password, QStringLiteral("***"));
    return text;
}

EmqxTestResult parseEmqxStatusResponse(const QByteArray &body) {
    EmqxTestResult res;
    const QByteArray trimmed = body.trimmed();
    if (trimmed.isEmpty()) {
        res.ok = true;
        res.summary = quesail::trText(QStringLiteral("EMQX 服务已响应"));
        return res;
    }
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(trimmed, &err);
    if (err.error == QJsonParseError::NoError && doc.isObject()) {
        const QJsonObject obj = doc.object();
        res.ok = true;
        res.version = jsonString(obj, QLatin1String("version")).trimmed();
        const QString node = jsonString(obj, QLatin1String("node")).trimmed();
        const QString status = jsonString(obj, QLatin1String("node_status")).trimmed();
        const QString fallbackStatus = jsonString(obj, QLatin1String("status")).trimmed();
        const QString effectiveStatus = status.isEmpty() ? fallbackStatus : status;
        if (!node.isEmpty() && !effectiveStatus.isEmpty()) {
            res.summary = quesail::trText(QStringLiteral("%1 (%2)")).arg(node, effectiveStatus);
        } else if (!node.isEmpty()) {
            res.summary = node;
        } else if (!effectiveStatus.isEmpty()) {
            res.summary = effectiveStatus;
        } else {
            res.summary = quesail::trText(QStringLiteral("EMQX 服务运行正常"));
        }
        return res;
    }
    const QString text = QString::fromUtf8(trimmed);
    res.ok = true;
    res.version = extractFirstVersionToken(text);
    const QString firstLine = text.section(QLatin1Char('\n'), 0, 0).trimmed();
    res.summary = firstLine.isEmpty() ? quesail::trText(QStringLiteral("EMQX 服务运行正常"))
                                      : firstLine.left(160);
    return res;
}

QVector<EmqxClientInfo> parseEmqxClientsJson(const QByteArray &json,
                                             QString *errorOut,
                                             bool *truncatedOut) {
    QVector<QJsonObject> items;
    if (!extractEmqxArray(json, items, errorOut, truncatedOut)) return {};
    QVector<EmqxClientInfo> out;
    out.reserve(int(items.size()));
    for (int i = 0; i < int(items.size()); ++i) {
        const QJsonObject &obj = items.at(i);
        EmqxClientInfo info;
        info.clientId = jsonString(obj, QLatin1String("clientid")).trimmed();
        info.username = jsonString(obj, QLatin1String("username")).trimmed();
        info.ipAddress = jsonString(obj, QLatin1String("ip_address")).trimmed();
        info.connected = jsonBool(obj, QLatin1String("connected"), false);
        info.keepalive = int(jsonInteger(obj.value(QLatin1String("keepalive")), 0));
        info.protoVer = int(jsonInteger(obj.value(QLatin1String("proto_ver")), 0));
        info.cleanStart = jsonBool(obj, QLatin1String("clean_start"), false);
        info.node = jsonString(obj, QLatin1String("node")).trimmed();
        info.rawJson = compactJsonObject(obj);
        out.append(info);
    }
    return out;
}

QVector<EmqxSubscriptionInfo> parseEmqxSubscriptionsJson(const QByteArray &json,
                                                         QString *errorOut,
                                                         bool *truncatedOut) {
    QVector<QJsonObject> items;
    if (!extractEmqxArray(json, items, errorOut, truncatedOut)) return {};
    QVector<EmqxSubscriptionInfo> out;
    out.reserve(int(items.size()));
    for (int i = 0; i < int(items.size()); ++i) {
        const QJsonObject &obj = items.at(i);
        EmqxSubscriptionInfo info;
        info.clientId = jsonString(obj, QLatin1String("clientid")).trimmed();
        info.topic = jsonString(obj, QLatin1String("topic")).trimmed();
        info.qos = int(jsonInteger(obj.value(QLatin1String("qos")), 0));
        info.node = jsonString(obj, QLatin1String("node")).trimmed();
        info.rawJson = compactJsonObject(obj);
        out.append(info);
    }
    return out;
}

QVector<EmqxRuleInfo> parseEmqxRulesJson(const QByteArray &json,
                                         QString *errorOut,
                                         bool *truncatedOut) {
    QVector<QJsonObject> items;
    if (!extractEmqxArray(json, items, errorOut, truncatedOut)) return {};
    QVector<EmqxRuleInfo> out;
    out.reserve(int(items.size()));
    for (int i = 0; i < int(items.size()); ++i) {
        const QJsonObject &obj = items.at(i);
        EmqxRuleInfo info;
        info.id = jsonString(obj, QLatin1String("id")).trimmed();
        info.enable = jsonBool(obj, QLatin1String("enable"), false);
        info.sql = jsonString(obj, QLatin1String("sql")).trimmed();
        info.description = jsonString(obj, QLatin1String("description")).trimmed();
        info.rawJson = compactJsonObject(obj);
        out.append(info);
    }
    return out;
}

QVector<EmqxBridgeInfo> parseEmqxBridgesJson(const QByteArray &json,
                                             bool isConnector,
                                             QString *errorOut,
                                             bool *truncatedOut) {
    QVector<QJsonObject> items;
    if (!extractEmqxArray(json, items, errorOut, truncatedOut)) return {};
    QVector<EmqxBridgeInfo> out;
    out.reserve(int(items.size()));
    for (int i = 0; i < int(items.size()); ++i) {
        const QJsonObject &obj = items.at(i);
        EmqxBridgeInfo info;
        info.name = jsonString(obj, QLatin1String("name")).trimmed();
        if (info.name.isEmpty()) {
            info.name = jsonString(obj, QLatin1String("id")).trimmed();
        }
        info.type = jsonString(obj, QLatin1String("type")).trimmed();
        info.enable = jsonBool(obj, QLatin1String("enable"), true);
        info.status = jsonString(obj, QLatin1String("status")).trimmed();
        if (info.status.isEmpty()) {
            info.status = info.enable ? QStringLiteral("connected") : QStringLiteral("disabled");
        }
        info.resourceType = jsonString(obj, QLatin1String("resource_type")).trimmed();
        if (info.resourceType.isEmpty()) {
            info.resourceType = isConnector ? QStringLiteral("connector") : QStringLiteral("bridge");
        }
        info.description = jsonString(obj, QLatin1String("description")).trimmed();
        info.rawJson = compactJsonObject(obj);
        out.append(info);
    }
    return out;
}

QVector<EmqxNodeInfo> parseEmqxNodesJson(const QByteArray &json,
                                         QString *errorOut,
                                         bool *truncatedOut) {
    QVector<QJsonObject> items;
    if (!extractEmqxArray(json, items, errorOut, truncatedOut)) return {};
    QVector<EmqxNodeInfo> out;
    out.reserve(int(items.size()));
    for (int i = 0; i < int(items.size()); ++i) {
        const QJsonObject &obj = items.at(i);
        EmqxNodeInfo info;
        info.node = jsonString(obj, QLatin1String("node")).trimmed();
        info.version = jsonString(obj, QLatin1String("version")).trimmed();
        info.nodeStatus = jsonString(obj, QLatin1String("node_status")).trimmed();
        if (info.nodeStatus.isEmpty()) {
            info.nodeStatus = jsonString(obj, QLatin1String("status")).trimmed();
        }
        info.role = jsonString(obj, QLatin1String("role")).trimmed();
        if (obj.contains(QLatin1String("connections"))) {
            info.connections = jsonInteger(obj.value(QLatin1String("connections")), 0);
        } else {
            info.connections = jsonInteger(obj.value(QLatin1String("live_connections")), 0);
        }
        info.uptime = formatUptimeValue(obj.value(QLatin1String("uptime")));
        info.rawJson = compactJsonObject(obj);
        out.append(info);
    }
    return out;
}

EmqxTestResult testEmqxConnection(const ConnectionProfile &profile, int timeoutMs) {
    EmqxTestResult res;
    QString baseUrl;
    if (!ensureBaseUrl(profile, baseUrl, &res.error)) {
        return res;
    }

    const EmqxHttpResult statusHttp = sendEmqxHttpRequest(
        profile, QByteArrayLiteral("GET"), baseUrl + QStringLiteral("/api/v5/status"), timeoutMs);
    res.statusCode = statusHttp.statusCode;
    if (!statusHttp.ok) {
        res.error = redactEmqxSecret(statusHttp.error, profile.user, profile.password);
        return res;
    }

    res = parseEmqxStatusResponse(statusHttp.body);
    res.statusCode = statusHttp.statusCode;

    // Query /api/v5/nodes to enrich version and cluster node count.
    const EmqxHttpResult nodesHttp = sendEmqxHttpRequest(
        profile, QByteArrayLiteral("GET"), baseUrl + QStringLiteral("/api/v5/nodes"), timeoutMs);
    if (nodesHttp.ok) {
        QString parseErr;
        const QVector<EmqxNodeInfo> nodes = parseEmqxNodesJson(nodesHttp.body, &parseErr);
        if (parseErr.isEmpty() && !nodes.isEmpty()) {
            res.nodeCount = int(nodes.size());
            if (res.version.isEmpty() && !nodes.at(0).version.isEmpty()) {
                res.version = nodes.at(0).version;
            }
            const QString nodeLabel = nodes.at(0).node;
            if (!nodeLabel.isEmpty()) {
                res.summary = quesail::trText(QStringLiteral("%1 个节点 · %2"))
                                  .arg(res.nodeCount)
                                  .arg(nodeLabel);
            }
        }
    }
    return res;
}

QVector<EmqxClientInfo> listEmqxClients(const ConnectionProfile &profile,
                                        int limit,
                                        QString *errorOut,
                                        int timeoutMs) {
    QString baseUrl;
    if (!ensureBaseUrl(profile, baseUrl, errorOut)) return {};
    const int safeLimit = qBound(1, limit, kEmqxMaxItems);
    const QString url = baseUrl + QStringLiteral("/api/v5/clients?limit=") + QString::number(safeLimit);
    const EmqxHttpResult http = sendEmqxHttpRequest(profile, QByteArrayLiteral("GET"), url, timeoutMs);
    if (!http.ok) {
        setError(errorOut, redactEmqxSecret(http.error, profile.user, profile.password));
        return {};
    }
    QString parseErr;
    const auto out = parseEmqxClientsJson(http.body, &parseErr);
    if (!parseErr.isEmpty()) setError(errorOut, redactEmqxSecret(parseErr, profile.user, profile.password));
    return out;
}

QVector<EmqxSubscriptionInfo> listEmqxSubscriptions(const ConnectionProfile &profile,
                                                    int limit,
                                                    QString *errorOut,
                                                    int timeoutMs) {
    QString baseUrl;
    if (!ensureBaseUrl(profile, baseUrl, errorOut)) return {};
    const int safeLimit = qBound(1, limit, kEmqxMaxItems);
    const QString url =
        baseUrl + QStringLiteral("/api/v5/subscriptions?limit=") + QString::number(safeLimit);
    const EmqxHttpResult http = sendEmqxHttpRequest(profile, QByteArrayLiteral("GET"), url, timeoutMs);
    if (!http.ok) {
        setError(errorOut, redactEmqxSecret(http.error, profile.user, profile.password));
        return {};
    }
    QString parseErr;
    const auto out = parseEmqxSubscriptionsJson(http.body, &parseErr);
    if (!parseErr.isEmpty()) setError(errorOut, redactEmqxSecret(parseErr, profile.user, profile.password));
    return out;
}

QVector<EmqxRuleInfo> listEmqxRules(const ConnectionProfile &profile,
                                    QString *errorOut,
                                    int timeoutMs) {
    QString baseUrl;
    if (!ensureBaseUrl(profile, baseUrl, errorOut)) return {};
    const EmqxHttpResult http = sendEmqxHttpRequest(
        profile, QByteArrayLiteral("GET"), baseUrl + QStringLiteral("/api/v5/rules"), timeoutMs);
    if (!http.ok) {
        setError(errorOut, redactEmqxSecret(http.error, profile.user, profile.password));
        return {};
    }
    QString parseErr;
    const auto out = parseEmqxRulesJson(http.body, &parseErr);
    if (!parseErr.isEmpty()) setError(errorOut, redactEmqxSecret(parseErr, profile.user, profile.password));
    return out;
}

QVector<EmqxBridgeInfo> listEmqxBridges(const ConnectionProfile &profile,
                                        bool *usedConnectorsFallbackOut,
                                        QString *errorOut,
                                        int timeoutMs) {
    if (usedConnectorsFallbackOut) *usedConnectorsFallbackOut = false;
    QString baseUrl;
    if (!ensureBaseUrl(profile, baseUrl, errorOut)) return {};

    EmqxHttpResult http = sendEmqxHttpRequest(
        profile, QByteArrayLiteral("GET"), baseUrl + QStringLiteral("/api/v5/bridges"), timeoutMs);
    bool isConnector = false;
    if (!http.ok && http.statusCode == 404) {
        http = sendEmqxHttpRequest(
            profile, QByteArrayLiteral("GET"), baseUrl + QStringLiteral("/api/v5/connectors"), timeoutMs);
        isConnector = true;
        if (usedConnectorsFallbackOut) *usedConnectorsFallbackOut = true;
    }
    if (!http.ok) {
        setError(errorOut, redactEmqxSecret(http.error, profile.user, profile.password));
        return {};
    }
    QString parseErr;
    const auto out = parseEmqxBridgesJson(http.body, isConnector, &parseErr);
    if (!parseErr.isEmpty()) setError(errorOut, redactEmqxSecret(parseErr, profile.user, profile.password));
    return out;
}

QVector<EmqxNodeInfo> listEmqxNodes(const ConnectionProfile &profile,
                                    QString *errorOut,
                                    int timeoutMs) {
    QString baseUrl;
    if (!ensureBaseUrl(profile, baseUrl, errorOut)) return {};
    const EmqxHttpResult http = sendEmqxHttpRequest(
        profile, QByteArrayLiteral("GET"), baseUrl + QStringLiteral("/api/v5/nodes"), timeoutMs);
    if (!http.ok) {
        setError(errorOut, redactEmqxSecret(http.error, profile.user, profile.password));
        return {};
    }
    QString parseErr;
    const auto out = parseEmqxNodesJson(http.body, &parseErr);
    if (!parseErr.isEmpty()) setError(errorOut, redactEmqxSecret(parseErr, profile.user, profile.password));
    return out;
}

EmqxSnapshot fetchEmqxSnapshot(const ConnectionProfile &profile,
                               QString *errorOut,
                               int timeoutMs) {
    EmqxSnapshot snap;
    QString baseUrl;
    if (!ensureBaseUrl(profile, baseUrl, errorOut)) {
        return snap;
    }

    QStringList errors;
    auto recordErr = [&errors, &profile](const QString &label, const QString &err) {
        if (!err.isEmpty()) {
            const QString safe = redactEmqxSecret(err, profile.user, profile.password);
            errors.append(quesail::trText(QStringLiteral("%1：%2")).arg(label, safe));
        }
    };

    bool trunc = false;
    {
        const EmqxHttpResult http = sendEmqxHttpRequest(
            profile, QByteArrayLiteral("GET"), baseUrl + QStringLiteral("/api/v5/clients?limit=100"), timeoutMs);
        if (!http.ok) {
            recordErr(emqxResourceDisplayName(EmqxResourceKind::Clients), http.error);
        } else {
            QString parseErr;
            snap.clients = parseEmqxClientsJson(http.body, &parseErr, &trunc);
            if (trunc) snap.truncated = true;
            recordErr(emqxResourceDisplayName(EmqxResourceKind::Clients), parseErr);
        }
    }
    {
        const EmqxHttpResult http = sendEmqxHttpRequest(
            profile, QByteArrayLiteral("GET"),
            baseUrl + QStringLiteral("/api/v5/subscriptions?limit=100"), timeoutMs);
        if (!http.ok) {
            recordErr(emqxResourceDisplayName(EmqxResourceKind::Subscriptions), http.error);
        } else {
            QString parseErr;
            snap.subscriptions = parseEmqxSubscriptionsJson(http.body, &parseErr, &trunc);
            if (trunc) snap.truncated = true;
            recordErr(emqxResourceDisplayName(EmqxResourceKind::Subscriptions), parseErr);
        }
    }
    {
        const EmqxHttpResult http = sendEmqxHttpRequest(
            profile, QByteArrayLiteral("GET"), baseUrl + QStringLiteral("/api/v5/rules"), timeoutMs);
        if (!http.ok) {
            recordErr(emqxResourceDisplayName(EmqxResourceKind::Rules), http.error);
        } else {
            QString parseErr;
            snap.rules = parseEmqxRulesJson(http.body, &parseErr, &trunc);
            if (trunc) snap.truncated = true;
            recordErr(emqxResourceDisplayName(EmqxResourceKind::Rules), parseErr);
        }
    }
    {
        EmqxHttpResult http = sendEmqxHttpRequest(
            profile, QByteArrayLiteral("GET"), baseUrl + QStringLiteral("/api/v5/bridges"), timeoutMs);
        bool isConnector = false;
        if (!http.ok && http.statusCode == 404) {
            http = sendEmqxHttpRequest(
                profile, QByteArrayLiteral("GET"), baseUrl + QStringLiteral("/api/v5/connectors"), timeoutMs);
            isConnector = true;
            snap.usedConnectorsFallback = true;
        }
        if (!http.ok) {
            recordErr(emqxResourceDisplayName(EmqxResourceKind::Bridges), http.error);
        } else {
            QString parseErr;
            snap.bridges = parseEmqxBridgesJson(http.body, isConnector, &parseErr, &trunc);
            if (trunc) snap.truncated = true;
            recordErr(emqxResourceDisplayName(EmqxResourceKind::Bridges), parseErr);
        }
    }
    {
        const EmqxHttpResult http = sendEmqxHttpRequest(
            profile, QByteArrayLiteral("GET"), baseUrl + QStringLiteral("/api/v5/nodes"), timeoutMs);
        if (!http.ok) {
            recordErr(emqxResourceDisplayName(EmqxResourceKind::Nodes), http.error);
        } else {
            QString parseErr;
            snap.nodes = parseEmqxNodesJson(http.body, &parseErr, &trunc);
            if (trunc) snap.truncated = true;
            recordErr(emqxResourceDisplayName(EmqxResourceKind::Nodes), parseErr);
        }
    }

    if (!errors.isEmpty()) {
        setError(errorOut, errors.join(QStringLiteral("；")));
    }
    return snap;
}

EmqxOpResult kickEmqxClient(const ConnectionProfile &profile,
                            const QString &clientId,
                            int timeoutMs) {
    EmqxOpResult res;
    if (profile.readOnly) {
        res.error = quesail::trText(QStringLiteral("只读连接不允许踢下线客户端"));
        return res;
    }
    const QString trimmedId = clientId.trimmed();
    if (trimmedId.isEmpty()) {
        res.error = quesail::trText(QStringLiteral("客户端 ID 不能为空"));
        return res;
    }
    QString baseUrl;
    if (!ensureBaseUrl(profile, baseUrl, &res.error)) {
        return res;
    }
    const QString url = baseUrl + QStringLiteral("/api/v5/clients/") + encodePathSegment(trimmedId);
    const EmqxHttpResult http = sendEmqxHttpRequest(profile, QByteArrayLiteral("DELETE"), url, timeoutMs);
    res.statusCode = http.statusCode;
    if (!http.ok) {
        res.error = redactEmqxSecret(http.error, profile.user, profile.password);
        return res;
    }
    res.ok = true;
    res.message = quesail::trText(QStringLiteral("已踢下线客户端 %1")).arg(trimmedId);
    return res;
}

} // namespace quesail
