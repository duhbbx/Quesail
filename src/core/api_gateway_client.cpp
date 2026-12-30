// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/api_gateway_client.hpp"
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

int defaultGatewayPort(DatabaseKind kind) {
    switch (kind) {
    case DatabaseKind::Apisix: return 9180;
    case DatabaseKind::Kong: return 8001;
    default: return 9180;
    }
}

void setError(QString *errorOut, const QString &message) {
    if (errorOut) *errorOut = message;
}

void setTruncated(bool *truncatedOut, bool truncated) {
    if (truncatedOut) *truncatedOut = truncated;
}

QString encodePathSegment(const QString &value) {
    return QString::fromLatin1(QUrl::toPercentEncoding(value));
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

QString jsonIdString(const QJsonValue &val) {
    if (val.isString()) return val.toString().trimmed();
    if (val.isDouble()) {
        const qint64 integer = jsonInteger(val, 0);
        const double raw = val.toDouble();
        if (std::isfinite(raw) && double(integer) == raw) return QString::number(integer);
        return QString::number(raw, 'f', 0);
    }
    return {};
}

QString nestedIdString(const QJsonObject &obj, QLatin1String key) {
    const QJsonValue v = obj.value(key);
    if (v.isObject()) return jsonIdString(v.toObject().value(QLatin1String("id")));
    return jsonIdString(v);
}

QString joinStringArray(const QJsonValue &val, const QString &sep = QStringLiteral(", ")) {
    if (val.isString()) return val.toString().trimmed();
    if (!val.isArray()) return {};
    const QJsonArray arr = val.toArray();
    QStringList parts;
    for (int i = 0; i < int(arr.size()); ++i) {
        const QString item = arr.at(i).toString().trimmed();
        if (!item.isEmpty()) parts.append(item);
    }
    return parts.join(sep);
}

QString compactJsonObject(const QJsonObject &obj) {
    return QString::fromUtf8(QJsonDocument(obj).toJson(QJsonDocument::Compact));
}

QString lastPathSegment(const QString &keyPath) {
    const QString trimmed = keyPath.trimmed();
    const int slash = trimmed.lastIndexOf(QLatin1Char('/'));
    if (slash >= 0 && slash + 1 < int(trimmed.size())) {
        return trimmed.mid(slash + 1);
    }
    return trimmed;
}

QString formatApisixStatus(const QJsonObject &obj) {
    if (!obj.contains(QLatin1String("status"))) return QStringLiteral("enabled");
    const QJsonValue st = obj.value(QLatin1String("status"));
    if (st.isDouble()) {
        return jsonInteger(st, 1) == 0 ? QStringLiteral("disabled") : QStringLiteral("enabled");
    }
    if (st.isBool()) {
        return st.toBool() ? QStringLiteral("enabled") : QStringLiteral("disabled");
    }
    const QString s = st.toString().trimmed();
    return s.isEmpty() ? QStringLiteral("enabled") : s;
}

QString formatApisixNodes(const QJsonValue &nodesVal) {
    if (nodesVal.isObject()) {
        const QJsonObject nodesObj = nodesVal.toObject();
        QStringList parts;
        for (auto it = nodesObj.constBegin(); it != nodesObj.constEnd(); ++it) {
            const qint64 weight = jsonInteger(it.value(), 1);
            parts.append(QStringLiteral("%1 (w=%2)").arg(it.key(), QString::number(weight)));
        }
        return parts.join(QStringLiteral(", "));
    }
    if (nodesVal.isArray()) {
        const QJsonArray arr = nodesVal.toArray();
        QStringList parts;
        for (int i = 0; i < int(arr.size()); ++i) {
            if (!arr.at(i).isObject()) continue;
            const QJsonObject node = arr.at(i).toObject();
            const QString host = jsonString(node, QLatin1String("host")).trimmed();
            const qint64 port = jsonInteger(node.value(QLatin1String("port")), 0);
            const qint64 weight = jsonInteger(node.value(QLatin1String("weight")), 1);
            const QString endpoint = port > 0 ? QStringLiteral("%1:%2").arg(host, QString::number(port)) : host;
            if (!endpoint.isEmpty()) {
                parts.append(QStringLiteral("%1 (w=%2)").arg(endpoint, QString::number(weight)));
            }
        }
        return parts.join(QStringLiteral(", "));
    }
    return {};
}

QString formatObjectKeys(const QJsonObject &obj, QLatin1String key) {
    const QJsonValue val = obj.value(key);
    if (!val.isObject()) return {};
    const QJsonObject inner = val.toObject();
    QStringList keys = inner.keys();
    keys.sort();
    return keys.join(QStringLiteral(", "));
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

// Extracts resource objects from APISIX Admin API v3 ({list:[{key,value}]}), v2 ({node:{nodes:[...]}}),
// or a plain JSON array.
bool extractApisixItems(const QByteArray &json,
                        QVector<QJsonObject> &itemsOut,
                        QStringList &keysOut,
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
        if (root.value(QLatin1String("list")).isArray()) {
            rawArr = root.value(QLatin1String("list")).toArray();
        } else if (root.value(QLatin1String("node")).isObject()) {
            const QJsonObject nodeObj = root.value(QLatin1String("node")).toObject();
            if (nodeObj.value(QLatin1String("nodes")).isArray()) {
                rawArr = nodeObj.value(QLatin1String("nodes")).toArray();
            } else if (nodeObj.value(QLatin1String("value")).isObject()) {
                rawArr.append(nodeObj);
            }
        } else if (root.contains(QLatin1String("error_msg"))) {
            const QString msg = jsonString(root, QLatin1String("error_msg")).trimmed();
            setError(errorOut, msg.isEmpty() ? quesail::trText(QStringLiteral("APISIX 接口返回错误")) : msg);
            return false;
        }
    } else {
        setError(errorOut, quesail::trText(QStringLiteral("响应不是有效的 JSON 对象或数组")));
        return false;
    }

    bool truncated = false;
    for (int i = 0; i < int(rawArr.size()); ++i) {
        if (int(itemsOut.size()) >= kApiGatewayMaxItems) {
            truncated = true;
            break;
        }
        if (!rawArr.at(i).isObject()) continue;
        const QJsonObject entry = rawArr.at(i).toObject();
        if (entry.value(QLatin1String("value")).isObject()) {
            itemsOut.append(entry.value(QLatin1String("value")).toObject());
            keysOut.append(jsonString(entry, QLatin1String("key")));
        } else {
            itemsOut.append(entry);
            keysOut.append(jsonString(entry, QLatin1String("id")));
        }
    }
    setTruncated(truncatedOut, truncated);
    return true;
}

bool extractKongItems(const QByteArray &json,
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
            setError(errorOut, msg.isEmpty() ? quesail::trText(QStringLiteral("Kong 接口返回错误")) : msg);
            return false;
        } else {
            setError(errorOut, quesail::trText(QStringLiteral("Kong 响应缺少 data 数组字段")));
            return false;
        }
    } else {
        setError(errorOut, quesail::trText(QStringLiteral("响应不是有效的 JSON 对象或数组")));
        return false;
    }

    bool truncated = false;
    for (int i = 0; i < int(rawArr.size()); ++i) {
        if (int(itemsOut.size()) >= kApiGatewayMaxItems) {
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

QString extractHttpErrorMessage(const QByteArray &body) {
    const QByteArray trimmed = body.trimmed();
    if (trimmed.isEmpty()) return {};
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(trimmed, &err);
    if (err.error == QJsonParseError::NoError && doc.isObject()) {
        const QJsonObject obj = doc.object();
        for (const QLatin1String key : {QLatin1String("error_msg"), QLatin1String("message"),
                                        QLatin1String("error"), QLatin1String("detail"),
                                        QLatin1String("msg")}) {
            const QString val = jsonString(obj, key).trimmed();
            if (!val.isEmpty()) return val;
        }
    }
    return QString::fromUtf8(trimmed.left(240)).simplified();
}

struct GatewayHttpResult {
    bool ok = false;
    int statusCode = 0;
    QByteArray body;
    bool truncated = false;
    QString error;
};

void applyGatewayAuthHeader(const ConnectionProfile &profile, QNetworkRequest &req) {
    // Credentials remain strictly in memory for this request; never log, persist, or echo.
    if (profile.driver == DatabaseKind::Apisix) {
        if (!profile.password.isEmpty()) {
            req.setRawHeader(QByteArrayLiteral("X-API-KEY"), profile.password.toUtf8());
        }
        return;
    }
    if (profile.driver == DatabaseKind::Kong) {
        const QString user = profile.user.trimmed();
        const bool isApiKeyUser = user.compare(QLatin1String("apikey"), Qt::CaseInsensitive) == 0;
        if (!user.isEmpty() && !profile.password.isEmpty() && !isApiKeyUser) {
            const QByteArray creds = (user + QLatin1Char(':') + profile.password).toUtf8().toBase64();
            req.setRawHeader(QByteArrayLiteral("Authorization"), QByteArrayLiteral("Basic ") + creds);
        } else if (!profile.password.isEmpty()) {
            const QByteArray token = profile.password.toUtf8();
            req.setRawHeader(QByteArrayLiteral("Kong-Admin-Token"), token);
            req.setRawHeader(QByteArrayLiteral("apikey"), token);
        }
    }
}

GatewayHttpResult sendGatewayHttpRequest(const ConnectionProfile &profile,
                                         const QByteArray &method,
                                         const QString &urlText,
                                         int timeoutOverrideMs = 0) {
    GatewayHttpResult result;
    const QUrl url(urlText);
    if (!url.isValid() || url.host().isEmpty()) {
        result.error = quesail::trText(QStringLiteral("无效的 API 网关地址"));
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
    req.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("Quesail/ApiGateway"));
    req.setRawHeader(QByteArrayLiteral("Accept"), QByteArrayLiteral("application/json, */*"));
    applyGatewayAuthHeader(profile, req);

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

    int timeoutMs = timeoutOverrideMs > 0 ? timeoutOverrideMs : kApiGatewayDefaultTimeoutMs;
    if (timeoutOverrideMs <= 0 && profile.advanced.connectTimeout > 0) {
        timeoutMs = qBound(3000, profile.advanced.connectTimeout * 1000, kApiGatewayDefaultTimeoutMs);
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
        const qint64 remaining = kApiGatewayMaxReplyBytes - qint64(result.body.size());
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
        const qint64 remaining = kApiGatewayMaxReplyBytes - qint64(result.body.size());
        if (remaining > 0) {
            result.body.append(reply->read(remaining));
        } else {
            result.truncated = true;
            overflowed = true;
        }
    }

    result.statusCode = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    const QNetworkReply::NetworkError netErr = reply->error();
    const QString netErrStr = reply->errorString();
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

bool ensureSupportedDriver(const ConnectionProfile &profile, QString *errorOut) {
    if (profile.driver == DatabaseKind::Apisix || profile.driver == DatabaseKind::Kong) {
        return true;
    }
    setError(errorOut, quesail::trText(QStringLiteral("不支持的 API 网关类型")));
    return false;
}

QString resourcePath(DatabaseKind kind, ApiGatewayResourceKind resource) {
    if (kind == DatabaseKind::Apisix) {
        switch (resource) {
        case ApiGatewayResourceKind::Routes: return QStringLiteral("/apisix/admin/routes");
        case ApiGatewayResourceKind::Services: return QStringLiteral("/apisix/admin/services");
        case ApiGatewayResourceKind::Upstreams: return QStringLiteral("/apisix/admin/upstreams");
        case ApiGatewayResourceKind::Plugins: return QStringLiteral("/apisix/admin/plugins/list");
        case ApiGatewayResourceKind::Consumers: return QStringLiteral("/apisix/admin/consumers");
        }
    }
    switch (resource) {
    case ApiGatewayResourceKind::Routes: return QStringLiteral("/routes");
    case ApiGatewayResourceKind::Services: return QStringLiteral("/services");
    case ApiGatewayResourceKind::Upstreams: return QStringLiteral("/upstreams");
    case ApiGatewayResourceKind::Plugins: return QStringLiteral("/plugins");
    case ApiGatewayResourceKind::Consumers: return QStringLiteral("/consumers");
    }
    return {};
}

} // namespace

QString buildApiGatewayBaseUrl(const ConnectionProfile &profile) {
    QString host = profile.host.trimmed();
    if (host.isEmpty()) return {};
    while (host.endsWith(QLatin1Char('/'))) host.chop(1);
    if (host.startsWith(QLatin1String("http://"), Qt::CaseInsensitive) ||
        host.startsWith(QLatin1String("https://"), Qt::CaseInsensitive)) {
        return host;
    }

    const QString scheme = profile.tls ? QStringLiteral("https") : QStringLiteral("http");
    const int effectivePort = profile.port > 0 ? profile.port : defaultGatewayPort(profile.driver);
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

QString apiGatewayResourceDisplayName(ApiGatewayResourceKind kind) {
    switch (kind) {
    case ApiGatewayResourceKind::Routes: return quesail::trText(QStringLiteral("路由"));
    case ApiGatewayResourceKind::Services: return quesail::trText(QStringLiteral("服务"));
    case ApiGatewayResourceKind::Upstreams: return quesail::trText(QStringLiteral("上游"));
    case ApiGatewayResourceKind::Plugins: return quesail::trText(QStringLiteral("插件"));
    case ApiGatewayResourceKind::Consumers: return quesail::trText(QStringLiteral("消费者"));
    }
    return {};
}

QString formatApiGatewayPrettyJson(const QString &rawJson) {
    const QString trimmed = rawJson.trimmed();
    if (trimmed.isEmpty()) return {};
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(trimmed.toUtf8(), &err);
    if (err.error != QJsonParseError::NoError || doc.isNull()) {
        return trimmed;
    }
    return QString::fromUtf8(doc.toJson(QJsonDocument::Indented)).trimmed();
}

QVector<ApiGatewayRoute> parseApisixRoutesJson(const QByteArray &json,
                                               QString *errorOut,
                                               bool *truncatedOut) {
    QVector<ApiGatewayRoute> out;
    QVector<QJsonObject> items;
    QStringList keys;
    if (!extractApisixItems(json, items, keys, errorOut, truncatedOut)) return out;

    for (int i = 0; i < int(items.size()); ++i) {
        const QJsonObject &obj = items.at(i);
        ApiGatewayRoute route;
        route.id = jsonIdString(obj.value(QLatin1String("id")));
        if (route.id.isEmpty()) route.id = lastPathSegment(keys.at(i));
        route.name = jsonString(obj, QLatin1String("name")).trimmed();
        if (route.name.isEmpty()) route.name = route.id;
        route.uri = jsonString(obj, QLatin1String("uri")).trimmed();
        if (route.uri.isEmpty()) route.uri = joinStringArray(obj.value(QLatin1String("uris")));
        route.methods = joinStringArray(obj.value(QLatin1String("methods")));
        route.hosts = jsonString(obj, QLatin1String("host")).trimmed();
        if (route.hosts.isEmpty()) route.hosts = joinStringArray(obj.value(QLatin1String("hosts")));
        route.serviceId = jsonIdString(obj.value(QLatin1String("service_id")));
        route.upstreamId = jsonIdString(obj.value(QLatin1String("upstream_id")));
        route.status = formatApisixStatus(obj);
        route.rawJson = compactJsonObject(obj);
        out.append(route);
    }
    return out;
}

QVector<ApiGatewayService> parseApisixServicesJson(const QByteArray &json,
                                                   QString *errorOut,
                                                   bool *truncatedOut) {
    QVector<ApiGatewayService> out;
    QVector<QJsonObject> items;
    QStringList keys;
    if (!extractApisixItems(json, items, keys, errorOut, truncatedOut)) return out;

    for (int i = 0; i < int(items.size()); ++i) {
        const QJsonObject &obj = items.at(i);
        ApiGatewayService svc;
        svc.id = jsonIdString(obj.value(QLatin1String("id")));
        if (svc.id.isEmpty()) svc.id = lastPathSegment(keys.at(i));
        svc.name = jsonString(obj, QLatin1String("name")).trimmed();
        if (svc.name.isEmpty()) svc.name = svc.id;
        svc.host = joinStringArray(obj.value(QLatin1String("hosts")));
        if (svc.host.isEmpty()) svc.host = jsonString(obj, QLatin1String("host")).trimmed();
        svc.upstreamId = jsonIdString(obj.value(QLatin1String("upstream_id")));
        if (obj.value(QLatin1String("upstream")).isObject()) {
            const QJsonObject up = obj.value(QLatin1String("upstream")).toObject();
            svc.protocol = jsonString(up, QLatin1String("scheme")).trimmed();
            if (svc.host.isEmpty()) svc.host = formatApisixNodes(up.value(QLatin1String("nodes")));
        }
        svc.rawJson = compactJsonObject(obj);
        out.append(svc);
    }
    return out;
}

QVector<ApiGatewayUpstream> parseApisixUpstreamsJson(const QByteArray &json,
                                                     QString *errorOut,
                                                     bool *truncatedOut) {
    QVector<ApiGatewayUpstream> out;
    QVector<QJsonObject> items;
    QStringList keys;
    if (!extractApisixItems(json, items, keys, errorOut, truncatedOut)) return out;

    for (int i = 0; i < int(items.size()); ++i) {
        const QJsonObject &obj = items.at(i);
        ApiGatewayUpstream up;
        up.id = jsonIdString(obj.value(QLatin1String("id")));
        if (up.id.isEmpty()) up.id = lastPathSegment(keys.at(i));
        up.name = jsonString(obj, QLatin1String("name")).trimmed();
        if (up.name.isEmpty()) up.name = up.id;
        up.type = jsonString(obj, QLatin1String("type")).trimmed();
        up.nodes = formatApisixNodes(obj.value(QLatin1String("nodes")));
        up.scheme = jsonString(obj, QLatin1String("scheme")).trimmed();
        up.rawJson = compactJsonObject(obj);
        out.append(up);
    }
    return out;
}

QVector<ApiGatewayPlugin> parseApisixPluginsJson(const QByteArray &json,
                                                 QString *errorOut,
                                                 bool *truncatedOut) {
    setTruncated(truncatedOut, false);
    QVector<ApiGatewayPlugin> out;
    QJsonDocument doc;
    if (!parseJsonDoc(json, doc, errorOut)) return out;

    QJsonArray arr;
    if (doc.isArray()) {
        arr = doc.array();
    } else if (doc.isObject()) {
        const QJsonObject root = doc.object();
        if (root.value(QLatin1String("list")).isArray()) {
            arr = root.value(QLatin1String("list")).toArray();
        } else if (root.value(QLatin1String("plugins")).isArray()) {
            arr = root.value(QLatin1String("plugins")).toArray();
        } else if (root.contains(QLatin1String("error_msg"))) {
            const QString msg = jsonString(root, QLatin1String("error_msg")).trimmed();
            setError(errorOut, msg.isEmpty() ? quesail::trText(QStringLiteral("APISIX 插件列表接口返回错误")) : msg);
            return out;
        }
    } else {
        setError(errorOut, quesail::trText(QStringLiteral("APISIX 插件列表不是有效的 JSON 数组")));
        return out;
    }

    bool truncated = false;
    for (int i = 0; i < int(arr.size()); ++i) {
        if (int(out.size()) >= kApiGatewayMaxItems) {
            truncated = true;
            break;
        }
        const QJsonValue v = arr.at(i);
        if (v.isString()) {
            const QString name = v.toString().trimmed();
            if (name.isEmpty()) continue;
            ApiGatewayPlugin p;
            p.id = name;
            p.name = name;
            p.scope = QStringLiteral("catalog");
            p.status = QStringLiteral("available");
            QJsonObject rawObj;
            rawObj.insert(QLatin1String("name"), name);
            rawObj.insert(QLatin1String("scope"), p.scope);
            rawObj.insert(QLatin1String("status"), p.status);
            p.rawJson = compactJsonObject(rawObj);
            out.append(p);
        } else if (v.isObject()) {
            const QJsonObject obj = v.toObject();
            const QJsonObject valObj = obj.value(QLatin1String("value")).isObject()
                                           ? obj.value(QLatin1String("value")).toObject()
                                           : obj;
            ApiGatewayPlugin p;
            p.name = jsonString(valObj, QLatin1String("name")).trimmed();
            p.id = jsonIdString(valObj.value(QLatin1String("id")));
            if (p.id.isEmpty()) p.id = p.name;
            if (p.name.isEmpty()) p.name = p.id;
            p.scope = jsonString(valObj, QLatin1String("scope")).trimmed();
            if (p.scope.isEmpty()) p.scope = QStringLiteral("global");
            p.status = formatApisixStatus(valObj);
            p.rawJson = compactJsonObject(valObj);
            out.append(p);
        }
    }
    setTruncated(truncatedOut, truncated);
    return out;
}

QVector<ApiGatewayConsumer> parseApisixConsumersJson(const QByteArray &json,
                                                     QString *errorOut,
                                                     bool *truncatedOut) {
    QVector<ApiGatewayConsumer> out;
    QVector<QJsonObject> items;
    QStringList keys;
    if (!extractApisixItems(json, items, keys, errorOut, truncatedOut)) return out;

    for (int i = 0; i < int(items.size()); ++i) {
        const QJsonObject &obj = items.at(i);
        ApiGatewayConsumer c;
        c.username = jsonString(obj, QLatin1String("username")).trimmed();
        c.id = jsonIdString(obj.value(QLatin1String("id")));
        if (c.id.isEmpty()) c.id = c.username.isEmpty() ? lastPathSegment(keys.at(i)) : c.username;
        c.customId = jsonString(obj, QLatin1String("desc")).trimmed();
        c.tags = formatObjectKeys(obj, QLatin1String("labels"));
        c.pluginsSummary = formatObjectKeys(obj, QLatin1String("plugins"));
        c.rawJson = compactJsonObject(obj);
        out.append(c);
    }
    return out;
}

ApiGatewayTestResult parseKongStatusJson(const QByteArray &json) {
    ApiGatewayTestResult res;
    QJsonDocument doc;
    QString err;
    if (!parseJsonDoc(json, doc, &err) || !doc.isObject()) {
        res.error = err.isEmpty() ? quesail::trText(QStringLiteral("Kong 状态响应不是有效的 JSON 对象")) : err;
        return res;
    }
    const QJsonObject root = doc.object();
    res.ok = true;
    res.version = jsonString(root, QLatin1String("version")).trimmed();
    QStringList summaryParts;
    const QJsonObject dbObj = root.value(QLatin1String("database")).toObject();
    if (dbObj.contains(QLatin1String("reachable"))) {
        const bool reachable = dbObj.value(QLatin1String("reachable")).toBool();
        summaryParts.append(reachable ? quesail::trText(QStringLiteral("数据库可达"))
                                      : quesail::trText(QStringLiteral("数据库不可达")));
    }
    const QJsonObject srvObj = root.value(QLatin1String("server")).toObject();
    if (srvObj.contains(QLatin1String("connections_active"))) {
        summaryParts.append(quesail::trText(QStringLiteral("活跃连接 %1"))
                                .arg(jsonInteger(srvObj.value(QLatin1String("connections_active")))));
    }
    if (srvObj.contains(QLatin1String("total_requests"))) {
        summaryParts.append(quesail::trText(QStringLiteral("总请求 %1"))
                                .arg(jsonInteger(srvObj.value(QLatin1String("total_requests")))));
    }
    res.summary = summaryParts.join(QStringLiteral(" · "));
    return res;
}

QVector<ApiGatewayRoute> parseKongRoutesJson(const QByteArray &json,
                                             QString *errorOut,
                                             bool *truncatedOut) {
    QVector<ApiGatewayRoute> out;
    QVector<QJsonObject> items;
    if (!extractKongItems(json, items, errorOut, truncatedOut)) return out;

    for (int i = 0; i < int(items.size()); ++i) {
        const QJsonObject &obj = items.at(i);
        ApiGatewayRoute route;
        route.id = jsonIdString(obj.value(QLatin1String("id")));
        route.name = jsonString(obj, QLatin1String("name")).trimmed();
        if (route.name.isEmpty()) route.name = route.id;
        route.uri = joinStringArray(obj.value(QLatin1String("paths")));
        route.methods = joinStringArray(obj.value(QLatin1String("methods")));
        route.hosts = joinStringArray(obj.value(QLatin1String("hosts")));
        route.serviceId = nestedIdString(obj, QLatin1String("service"));
        route.status = QStringLiteral("enabled");
        route.rawJson = compactJsonObject(obj);
        out.append(route);
    }
    return out;
}

QVector<ApiGatewayService> parseKongServicesJson(const QByteArray &json,
                                                 QString *errorOut,
                                                 bool *truncatedOut) {
    QVector<ApiGatewayService> out;
    QVector<QJsonObject> items;
    if (!extractKongItems(json, items, errorOut, truncatedOut)) return out;

    for (int i = 0; i < int(items.size()); ++i) {
        const QJsonObject &obj = items.at(i);
        ApiGatewayService svc;
        svc.id = jsonIdString(obj.value(QLatin1String("id")));
        svc.name = jsonString(obj, QLatin1String("name")).trimmed();
        if (svc.name.isEmpty()) svc.name = svc.id;
        svc.host = jsonString(obj, QLatin1String("host")).trimmed();
        svc.protocol = jsonString(obj, QLatin1String("protocol")).trimmed();
        svc.port = jsonIdString(obj.value(QLatin1String("port")));
        svc.upstreamId = nestedIdString(obj, QLatin1String("upstream"));
        if (svc.upstreamId.isEmpty() && obj.value(QLatin1String("enabled")).isBool() &&
            !obj.value(QLatin1String("enabled")).toBool()) {
            svc.upstreamId = QStringLiteral("disabled");
        }
        svc.rawJson = compactJsonObject(obj);
        out.append(svc);
    }
    return out;
}

QVector<ApiGatewayUpstream> parseKongUpstreamsJson(const QByteArray &json,
                                                   QString *errorOut,
                                                   bool *truncatedOut) {
    QVector<ApiGatewayUpstream> out;
    QVector<QJsonObject> items;
    if (!extractKongItems(json, items, errorOut, truncatedOut)) return out;

    for (int i = 0; i < int(items.size()); ++i) {
        const QJsonObject &obj = items.at(i);
        ApiGatewayUpstream up;
        up.id = jsonIdString(obj.value(QLatin1String("id")));
        up.name = jsonString(obj, QLatin1String("name")).trimmed();
        if (up.name.isEmpty()) up.name = up.id;
        up.type = jsonString(obj, QLatin1String("algorithm")).trimmed();
        if (obj.contains(QLatin1String("slots"))) {
            up.nodes = QStringLiteral("slots=%1").arg(jsonInteger(obj.value(QLatin1String("slots"))));
        }
        up.scheme = jsonString(obj, QLatin1String("host_header")).trimmed();
        up.rawJson = compactJsonObject(obj);
        out.append(up);
    }
    return out;
}

QVector<ApiGatewayPlugin> parseKongPluginsJson(const QByteArray &json,
                                               QString *errorOut,
                                               bool *truncatedOut) {
    QVector<ApiGatewayPlugin> out;
    QVector<QJsonObject> items;
    if (!extractKongItems(json, items, errorOut, truncatedOut)) return out;

    for (int i = 0; i < int(items.size()); ++i) {
        const QJsonObject &obj = items.at(i);
        ApiGatewayPlugin p;
        p.id = jsonIdString(obj.value(QLatin1String("id")));
        p.name = jsonString(obj, QLatin1String("name")).trimmed();
        p.routeId = nestedIdString(obj, QLatin1String("route"));
        p.serviceId = nestedIdString(obj, QLatin1String("service"));
        p.consumerId = nestedIdString(obj, QLatin1String("consumer"));
        QStringList scopes;
        if (!p.routeId.isEmpty()) scopes.append(QStringLiteral("route"));
        if (!p.serviceId.isEmpty()) scopes.append(QStringLiteral("service"));
        if (!p.consumerId.isEmpty()) scopes.append(QStringLiteral("consumer"));
        p.scope = scopes.isEmpty() ? QStringLiteral("global") : scopes.join(QStringLiteral(", "));
        const bool enabled = !obj.contains(QLatin1String("enabled")) ||
                             obj.value(QLatin1String("enabled")).toBool(true);
        p.status = enabled ? QStringLiteral("enabled") : QStringLiteral("disabled");
        p.rawJson = compactJsonObject(obj);
        out.append(p);
    }
    return out;
}

QVector<ApiGatewayConsumer> parseKongConsumersJson(const QByteArray &json,
                                                   QString *errorOut,
                                                   bool *truncatedOut) {
    QVector<ApiGatewayConsumer> out;
    QVector<QJsonObject> items;
    if (!extractKongItems(json, items, errorOut, truncatedOut)) return out;

    for (int i = 0; i < int(items.size()); ++i) {
        const QJsonObject &obj = items.at(i);
        ApiGatewayConsumer c;
        c.id = jsonIdString(obj.value(QLatin1String("id")));
        c.username = jsonString(obj, QLatin1String("username")).trimmed();
        c.customId = jsonString(obj, QLatin1String("custom_id")).trimmed();
        c.tags = joinStringArray(obj.value(QLatin1String("tags")));
        c.rawJson = compactJsonObject(obj);
        out.append(c);
    }
    return out;
}

ApiGatewayTestResult testApiGatewayConnection(const ConnectionProfile &profile, int timeoutMs) {
    ApiGatewayTestResult result;
    if (!ensureSupportedDriver(profile, &result.error)) return result;

    const QString base = buildApiGatewayBaseUrl(profile);
    if (base.isEmpty()) {
        result.error = quesail::trText(QStringLiteral("请填写 API 网关主机地址"));
        return result;
    }

    if (profile.driver == DatabaseKind::Kong) {
        const GatewayHttpResult http = sendGatewayHttpRequest(profile, QByteArrayLiteral("GET"),
                                                              base + QStringLiteral("/status"), timeoutMs);
        result.statusCode = http.statusCode;
        if (!http.ok) {
            result.error = http.error;
            return result;
        }
        result = parseKongStatusJson(http.body);
        result.statusCode = http.statusCode;
        if (result.ok && result.summary.isEmpty()) {
            result.summary = quesail::trText(QStringLiteral("Kong Admin API 连接成功"));
        }
        return result;
    }

    const GatewayHttpResult http = sendGatewayHttpRequest(
        profile, QByteArrayLiteral("GET"), base + QStringLiteral("/apisix/admin/routes"), timeoutMs);
    result.statusCode = http.statusCode;
    if (!http.ok) {
        result.error = http.error;
        return result;
    }
    QString parseErr;
    const QVector<ApiGatewayRoute> routes = parseApisixRoutesJson(http.body, &parseErr);
    if (!parseErr.isEmpty()) {
        result.error = parseErr;
        return result;
    }
    result.ok = true;
    result.summary = quesail::trText(QStringLiteral("APISIX Admin API 连接成功，当前路由数 %1"))
                         .arg(int(routes.size()));
    return result;
}

QVector<ApiGatewayRoute> listApiGatewayRoutes(const ConnectionProfile &profile,
                                              QString *errorOut,
                                              int timeoutMs) {
    if (!ensureSupportedDriver(profile, errorOut)) return {};
    const QString base = buildApiGatewayBaseUrl(profile);
    if (base.isEmpty()) {
        setError(errorOut, quesail::trText(QStringLiteral("请填写 API 网关主机地址")));
        return {};
    }
    const GatewayHttpResult http = sendGatewayHttpRequest(
        profile, QByteArrayLiteral("GET"), base + resourcePath(profile.driver, ApiGatewayResourceKind::Routes),
        timeoutMs);
    if (!http.ok) {
        setError(errorOut, http.error);
        return {};
    }
    return profile.driver == DatabaseKind::Apisix
               ? parseApisixRoutesJson(http.body, errorOut)
               : parseKongRoutesJson(http.body, errorOut);
}

QVector<ApiGatewayService> listApiGatewayServices(const ConnectionProfile &profile,
                                                  QString *errorOut,
                                                  int timeoutMs) {
    if (!ensureSupportedDriver(profile, errorOut)) return {};
    const QString base = buildApiGatewayBaseUrl(profile);
    if (base.isEmpty()) {
        setError(errorOut, quesail::trText(QStringLiteral("请填写 API 网关主机地址")));
        return {};
    }
    const GatewayHttpResult http = sendGatewayHttpRequest(
        profile, QByteArrayLiteral("GET"), base + resourcePath(profile.driver, ApiGatewayResourceKind::Services),
        timeoutMs);
    if (!http.ok) {
        setError(errorOut, http.error);
        return {};
    }
    return profile.driver == DatabaseKind::Apisix
               ? parseApisixServicesJson(http.body, errorOut)
               : parseKongServicesJson(http.body, errorOut);
}

QVector<ApiGatewayUpstream> listApiGatewayUpstreams(const ConnectionProfile &profile,
                                                    QString *errorOut,
                                                    int timeoutMs) {
    if (!ensureSupportedDriver(profile, errorOut)) return {};
    const QString base = buildApiGatewayBaseUrl(profile);
    if (base.isEmpty()) {
        setError(errorOut, quesail::trText(QStringLiteral("请填写 API 网关主机地址")));
        return {};
    }
    const GatewayHttpResult http = sendGatewayHttpRequest(
        profile, QByteArrayLiteral("GET"), base + resourcePath(profile.driver, ApiGatewayResourceKind::Upstreams),
        timeoutMs);
    if (!http.ok) {
        setError(errorOut, http.error);
        return {};
    }
    return profile.driver == DatabaseKind::Apisix
               ? parseApisixUpstreamsJson(http.body, errorOut)
               : parseKongUpstreamsJson(http.body, errorOut);
}

QVector<ApiGatewayPlugin> listApiGatewayPlugins(const ConnectionProfile &profile,
                                                QString *errorOut,
                                                int timeoutMs) {
    if (!ensureSupportedDriver(profile, errorOut)) return {};
    const QString base = buildApiGatewayBaseUrl(profile);
    if (base.isEmpty()) {
        setError(errorOut, quesail::trText(QStringLiteral("请填写 API 网关主机地址")));
        return {};
    }
    const GatewayHttpResult http = sendGatewayHttpRequest(
        profile, QByteArrayLiteral("GET"), base + resourcePath(profile.driver, ApiGatewayResourceKind::Plugins),
        timeoutMs);
    if (!http.ok) {
        setError(errorOut, http.error);
        return {};
    }
    return profile.driver == DatabaseKind::Apisix
               ? parseApisixPluginsJson(http.body, errorOut)
               : parseKongPluginsJson(http.body, errorOut);
}

QVector<ApiGatewayConsumer> listApiGatewayConsumers(const ConnectionProfile &profile,
                                                    QString *errorOut,
                                                    int timeoutMs) {
    if (!ensureSupportedDriver(profile, errorOut)) return {};
    const QString base = buildApiGatewayBaseUrl(profile);
    if (base.isEmpty()) {
        setError(errorOut, quesail::trText(QStringLiteral("请填写 API 网关主机地址")));
        return {};
    }
    const GatewayHttpResult http = sendGatewayHttpRequest(
        profile, QByteArrayLiteral("GET"), base + resourcePath(profile.driver, ApiGatewayResourceKind::Consumers),
        timeoutMs);
    if (!http.ok) {
        setError(errorOut, http.error);
        return {};
    }
    return profile.driver == DatabaseKind::Apisix
               ? parseApisixConsumersJson(http.body, errorOut)
               : parseKongConsumersJson(http.body, errorOut);
}

ApiGatewaySnapshot fetchApiGatewaySnapshot(const ConnectionProfile &profile,
                                           QString *errorOut,
                                           int timeoutMs) {
    ApiGatewaySnapshot snapshot;
    if (!ensureSupportedDriver(profile, errorOut)) return snapshot;

    const QString base = buildApiGatewayBaseUrl(profile);
    if (base.isEmpty()) {
        setError(errorOut, quesail::trText(QStringLiteral("请填写 API 网关主机地址")));
        return snapshot;
    }

    QString firstError;
    auto recordError = [&firstError](const QString &err) {
        if (firstError.isEmpty() && !err.isEmpty()) firstError = err;
    };

    const bool isApisix = (profile.driver == DatabaseKind::Apisix);

    const GatewayHttpResult routesHttp = sendGatewayHttpRequest(
        profile, QByteArrayLiteral("GET"), base + resourcePath(profile.driver, ApiGatewayResourceKind::Routes),
        timeoutMs);
    if (!routesHttp.ok) {
        setError(errorOut, routesHttp.error);
        return snapshot;
    }
    bool trunc = false;
    QString err;
    snapshot.routes = isApisix ? parseApisixRoutesJson(routesHttp.body, &err, &trunc)
                               : parseKongRoutesJson(routesHttp.body, &err, &trunc);
    snapshot.truncated = snapshot.truncated || trunc;
    recordError(err);

    const GatewayHttpResult servicesHttp = sendGatewayHttpRequest(
        profile, QByteArrayLiteral("GET"), base + resourcePath(profile.driver, ApiGatewayResourceKind::Services),
        timeoutMs);
    if (servicesHttp.ok) {
        err.clear();
        trunc = false;
        snapshot.services = isApisix ? parseApisixServicesJson(servicesHttp.body, &err, &trunc)
                                     : parseKongServicesJson(servicesHttp.body, &err, &trunc);
        snapshot.truncated = snapshot.truncated || trunc;
        recordError(err);
    } else {
        recordError(servicesHttp.error);
    }

    const GatewayHttpResult upstreamsHttp = sendGatewayHttpRequest(
        profile, QByteArrayLiteral("GET"), base + resourcePath(profile.driver, ApiGatewayResourceKind::Upstreams),
        timeoutMs);
    if (upstreamsHttp.ok) {
        err.clear();
        trunc = false;
        snapshot.upstreams = isApisix ? parseApisixUpstreamsJson(upstreamsHttp.body, &err, &trunc)
                                      : parseKongUpstreamsJson(upstreamsHttp.body, &err, &trunc);
        snapshot.truncated = snapshot.truncated || trunc;
        recordError(err);
    } else {
        recordError(upstreamsHttp.error);
    }

    const GatewayHttpResult pluginsHttp = sendGatewayHttpRequest(
        profile, QByteArrayLiteral("GET"), base + resourcePath(profile.driver, ApiGatewayResourceKind::Plugins),
        timeoutMs);
    if (pluginsHttp.ok) {
        err.clear();
        trunc = false;
        snapshot.plugins = isApisix ? parseApisixPluginsJson(pluginsHttp.body, &err, &trunc)
                                    : parseKongPluginsJson(pluginsHttp.body, &err, &trunc);
        snapshot.truncated = snapshot.truncated || trunc;
        recordError(err);
    } else {
        recordError(pluginsHttp.error);
    }

    const GatewayHttpResult consumersHttp = sendGatewayHttpRequest(
        profile, QByteArrayLiteral("GET"), base + resourcePath(profile.driver, ApiGatewayResourceKind::Consumers),
        timeoutMs);
    if (consumersHttp.ok) {
        err.clear();
        trunc = false;
        snapshot.consumers = isApisix ? parseApisixConsumersJson(consumersHttp.body, &err, &trunc)
                                      : parseKongConsumersJson(consumersHttp.body, &err, &trunc);
        snapshot.truncated = snapshot.truncated || trunc;
        recordError(err);
    } else {
        recordError(consumersHttp.error);
    }

    if (!firstError.isEmpty()) setError(errorOut, firstError);
    return snapshot;
}

ApiGatewayOpResult deleteApiGatewayRoute(const ConnectionProfile &profile,
                                         const QString &routeId,
                                         int timeoutMs) {
    ApiGatewayOpResult result;
    if (!ensureSupportedDriver(profile, &result.error)) return result;
    if (profile.readOnly) {
        result.error = quesail::trText(QStringLiteral("只读连接不允许删除路由"));
        return result;
    }
    const QString trimmedId = routeId.trimmed();
    if (trimmedId.isEmpty()) {
        result.error = quesail::trText(QStringLiteral("路由 ID 不能为空"));
        return result;
    }
    const QString base = buildApiGatewayBaseUrl(profile);
    if (base.isEmpty()) {
        result.error = quesail::trText(QStringLiteral("请填写 API 网关主机地址"));
        return result;
    }

    const QString url = base + resourcePath(profile.driver, ApiGatewayResourceKind::Routes) +
                        QLatin1Char('/') + encodePathSegment(trimmedId);
    const GatewayHttpResult http = sendGatewayHttpRequest(profile, QByteArrayLiteral("DELETE"), url, timeoutMs);
    result.statusCode = http.statusCode;
    if (!http.ok) {
        result.error = http.error;
        return result;
    }
    result.ok = true;
    result.message = quesail::trText(QStringLiteral("已删除路由 %1")).arg(trimmedId);
    return result;
}

} // namespace quesail
