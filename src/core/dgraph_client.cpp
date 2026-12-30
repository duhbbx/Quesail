// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/dgraph_client.hpp"
#include "quesail/i18n.hpp"
#include "quesail/json_integer.hpp"

#include <QElapsedTimer>
#include <QEventLoop>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkProxy>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QSet>
#include <QSslCertificate>
#include <QSslConfiguration>
#include <QSslError>
#include <QTimer>
#include <QUrl>

#include <algorithm>
#include <cmath>

namespace quesail {
namespace {

void setError(QString *errorOut, const QString &message) {
    if (errorOut) *errorOut = message;
}

void setTruncated(bool *truncatedOut, bool truncated) {
    if (truncatedOut) *truncatedOut = truncated;
}

QString jsonScalarToString(const QJsonValue &val) {
    if (val.isNull() || val.isUndefined()) return {};
    if (val.isString()) return val.toString();
    if (val.isBool()) return val.toBool() ? QStringLiteral("true") : QStringLiteral("false");
    if (val.isDouble()) {
        const qint64 integer = jsonInteger(val, 0);
        const double raw = val.toDouble();
        if (std::isfinite(raw) && double(integer) == raw) {
            return QString::number(integer);
        }
        return QString::number(raw, 'g', 12);
    }
    if (val.isObject()) {
        return QString::fromUtf8(QJsonDocument(val.toObject()).toJson(QJsonDocument::Compact));
    }
    if (val.isArray()) {
        return QString::fromUtf8(QJsonDocument(val.toArray()).toJson(QJsonDocument::Compact));
    }
    return {};
}

QString jsonString(const QJsonObject &obj, QLatin1String key) {
    const QJsonValue v = obj.value(key);
    if (v.isString()) return v.toString();
    if (v.isBool()) return v.toBool() ? QStringLiteral("true") : QStringLiteral("false");
    if (v.isDouble()) return jsonScalarToString(v);
    return {};
}

QStringList jsonStringList(const QJsonValue &val) {
    QStringList out;
    if (val.isString()) {
        const QString s = val.toString().trimmed();
        if (!s.isEmpty()) out.append(s);
        return out;
    }
    if (!val.isArray()) return out;
    const QJsonArray arr = val.toArray();
    for (int i = 0; i < int(arr.size()); ++i) {
        const QString item = jsonScalarToString(arr.at(i)).trimmed();
        if (!item.isEmpty()) out.append(item);
    }
    return out;
}

QString prettyJsonFromDoc(const QJsonDocument &doc) {
    return QString::fromUtf8(doc.toJson(QJsonDocument::Indented));
}

bool parseJsonDocument(const QByteArray &json, QJsonDocument &docOut, QString *errorOut) {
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

QString extractDgraphErrorsArray(const QJsonObject &root) {
    const QJsonValue errsVal = root.value(QLatin1String("errors"));
    if (!errsVal.isArray()) return {};
    const QJsonArray errs = errsVal.toArray();
    QStringList messages;
    for (int i = 0; i < int(errs.size()); ++i) {
        const QJsonValue item = errs.at(i);
        if (item.isObject()) {
            const QString msg = jsonString(item.toObject(), QLatin1String("message")).trimmed();
            if (!msg.isEmpty()) messages.append(msg);
        } else if (item.isString()) {
            const QString msg = item.toString().trimmed();
            if (!msg.isEmpty()) messages.append(msg);
        }
    }
    return messages.join(QStringLiteral("; "));
}

QString extractHttpErrorMessage(const QByteArray &body) {
    const QByteArray trimmed = body.trimmed();
    if (trimmed.isEmpty()) return {};
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(trimmed, &err);
    if (err.error == QJsonParseError::NoError && doc.isObject()) {
        const QJsonObject obj = doc.object();
        const QString dgraphErrs = extractDgraphErrorsArray(obj);
        if (!dgraphErrs.isEmpty()) return dgraphErrs;
        for (const QLatin1String key : {QLatin1String("message"),
                                        QLatin1String("error"),
                                        QLatin1String("detail"),
                                        QLatin1String("msg")}) {
            const QString val = jsonString(obj, key).trimmed();
            if (!val.isEmpty()) return val;
        }
    }
    return QString::fromUtf8(trimmed.left(240)).simplified();
}

void applyDgraphAuthHeader(const ConnectionProfile &profile, QNetworkRequest &req) {
    // Credentials stay strictly in memory for this request; never log, persist, or echo.
    if (profile.password.isEmpty()) return;
    const QByteArray token = profile.password.toUtf8();
    req.setRawHeader(QByteArrayLiteral("X-Dgraph-AuthToken"), token);
    req.setRawHeader(QByteArrayLiteral("Authorization"), QByteArrayLiteral("Bearer ") + token);
}

bool ensureDgraphDriver(const ConnectionProfile &profile, QString *errorOut) {
    if (profile.driver == DatabaseKind::Dgraph) {
        return true;
    }
    setError(errorOut, quesail::trText(QStringLiteral("不支持的 Dgraph 连接类型")));
    return false;
}

struct DgraphHttpReply {
    bool ok = false;
    int statusCode = 0;
    QByteArray body;
    bool truncated = false;
    QString error;
    qint64 elapsedMs = 0;
};

DgraphHttpReply sendDgraphHttpRequest(const ConnectionProfile &profile,
                                      const QByteArray &method,
                                      const QString &urlText,
                                      const QByteArray &payload,
                                      const QByteArray &contentType,
                                      int timeoutOverrideMs = 0) {
    DgraphHttpReply result;
    QElapsedTimer elapsed;
    elapsed.start();

    const QUrl url(urlText);
    if (!url.isValid() || url.host().isEmpty()) {
        result.error = quesail::trText(QStringLiteral("无效的 Dgraph 服务地址"));
        result.elapsedMs = elapsed.elapsed();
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
    req.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("Quesail/Dgraph"));
    req.setRawHeader(QByteArrayLiteral("Accept"), QByteArrayLiteral("application/json, */*"));
    if (!contentType.isEmpty()) {
        req.setHeader(QNetworkRequest::ContentTypeHeader, contentType);
    }
    applyDgraphAuthHeader(profile, req);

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

    int timeoutMs = timeoutOverrideMs > 0 ? timeoutOverrideMs : kDgraphDefaultTimeoutMs;
    if (timeoutOverrideMs <= 0 && profile.advanced.connectTimeout > 0) {
        timeoutMs = qBound(3000, profile.advanced.connectTimeout * 1000, kDgraphDefaultTimeoutMs);
    }

    QNetworkReply *reply = nullptr;
    if (method == QByteArrayLiteral("GET")) {
        reply = nam.get(req);
    } else if (method == QByteArrayLiteral("POST")) {
        reply = nam.post(req, payload);
    } else {
        reply = nam.sendCustomRequest(req, method, payload);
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
        const qint64 remaining = kDgraphMaxReplyBytes - qint64(result.body.size());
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
        const qint64 remaining = kDgraphMaxReplyBytes - qint64(result.body.size());
        if (remaining > 0) {
            const QByteArray chunk = reply->read(remaining + 1);
            if (qint64(chunk.size()) > remaining) {
                result.body.append(chunk.left(int(remaining)));
                result.truncated = true;
                overflowed = true;
            } else {
                result.body.append(chunk);
            }
        } else {
            result.truncated = true;
            overflowed = true;
        }
    }

    result.statusCode = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    const QNetworkReply::NetworkError netErr = reply->error();
    const QString netErrStr = reply->errorString();
    reply->deleteLater();
    result.elapsedMs = elapsed.elapsed();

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
        result.error = redactDgraphSecrets(result.error, profile);
        return result;
    }
    if (netErr != QNetworkReply::NoError) {
        result.error = netErrStr.isEmpty()
                           ? quesail::trText(QStringLiteral("网络请求失败"))
                           : netErrStr;
        result.error = redactDgraphSecrets(result.error, profile);
        return result;
    }
    result.ok = true;
    return result;
}

QString formatBytesHuman(qint64 bytes) {
    if (bytes < 0) return {};
    if (bytes < 1024) return QStringLiteral("%1 B").arg(bytes);
    if (bytes < 1024 * 1024) return QStringLiteral("%1 KiB").arg(QString::number(double(bytes) / 1024.0, 'f', 1));
    if (bytes < 1024LL * 1024LL * 1024LL) {
        return QStringLiteral("%1 MiB").arg(QString::number(double(bytes) / (1024.0 * 1024.0), 'f', 1));
    }
    return QStringLiteral("%1 GiB").arg(QString::number(double(bytes) / (1024.0 * 1024.0 * 1024.0), 'f', 2));
}

void appendUniqueGroup(QStringList &groups, const QString &group) {
    const QString trimmed = group.trimmed();
    if (!trimmed.isEmpty() && !groups.contains(trimmed)) {
        groups.append(trimmed);
    }
}

void mergeHealthNode(const QJsonObject &node, DgraphHealthResult &out) {
    const QString status = jsonString(node, QLatin1String("status")).trimmed();
    if (!status.isEmpty()) {
        if (out.status.isEmpty() || status.compare(QLatin1String("healthy"), Qt::CaseInsensitive) != 0) {
            out.status = status;
        }
    }
    if (out.version.isEmpty()) {
        out.version = jsonString(node, QLatin1String("version")).trimmed();
    }
    if (out.instance.isEmpty()) {
        out.instance = jsonString(node, QLatin1String("instance")).trimmed();
    }
    if (out.address.isEmpty()) {
        out.address = jsonString(node, QLatin1String("address")).trimmed();
    }
    if (out.uptimeSeconds == 0 && node.contains(QLatin1String("uptime"))) {
        out.uptimeSeconds = jsonInteger(node.value(QLatin1String("uptime")), 0);
    }
    if (node.contains(QLatin1String("group"))) {
        appendUniqueGroup(out.groups, jsonString(node, QLatin1String("group")));
    }
    if (node.value(QLatin1String("groups")).isArray()) {
        const QStringList list = jsonStringList(node.value(QLatin1String("groups")));
        for (int i = 0; i < int(list.size()); ++i) {
            appendUniqueGroup(out.groups, list.at(i));
        }
    }
}

} // namespace

QString buildDgraphBaseUrl(const ConnectionProfile &profile) {
    QString host = profile.host.trimmed();
    if (host.isEmpty()) return {};
    while (host.endsWith(QLatin1Char('/'))) host.chop(1);
    if (host.startsWith(QLatin1String("http://"), Qt::CaseInsensitive) ||
        host.startsWith(QLatin1String("https://"), Qt::CaseInsensitive)) {
        return host;
    }

    const QString scheme = profile.tls ? QStringLiteral("https") : QStringLiteral("http");
    const int effectivePort = profile.port > 0 ? profile.port : kDgraphDefaultPort;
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

QString redactDgraphSecrets(const QString &text, const ConnectionProfile &profile) {
    if (text.isEmpty() || profile.password.isEmpty()) return text;
    QString out = text;
    const QString redacted = QStringLiteral("[REDACTED]");
    out.replace(profile.password, redacted, Qt::CaseSensitive);
    const QString encoded = QString::fromLatin1(QUrl::toPercentEncoding(profile.password));
    if (!encoded.isEmpty() && encoded != profile.password) {
        out.replace(encoded, redacted, Qt::CaseSensitive);
    }
    return out;
}

QString formatDgraphPrettyJson(const QString &rawJson) {
    const QString trimmed = rawJson.trimmed();
    if (trimmed.isEmpty()) return {};
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(trimmed.toUtf8(), &err);
    if (err.error != QJsonParseError::NoError) return trimmed;
    return prettyJsonFromDoc(doc);
}

DgraphHealthResult parseDgraphHealthJson(const QByteArray &json) {
    DgraphHealthResult res;
    QJsonDocument doc;
    QString err;
    if (!parseJsonDocument(json, doc, &err)) {
        res.error = err;
        return res;
    }
    res.rawJson = prettyJsonFromDoc(doc);

    if (doc.isArray()) {
        const QJsonArray arr = doc.array();
        if (arr.isEmpty()) {
            res.error = quesail::trText(QStringLiteral("Dgraph 健康检查响应为空数组"));
            return res;
        }
        for (int i = 0; i < int(arr.size()); ++i) {
            if (arr.at(i).isObject()) {
                mergeHealthNode(arr.at(i).toObject(), res);
            }
        }
    } else if (doc.isObject()) {
        const QJsonObject root = doc.object();
        const QString apiErr = extractDgraphErrorsArray(root);
        if (!apiErr.isEmpty()) {
            res.error = apiErr;
            return res;
        }
        mergeHealthNode(root, res);
    } else {
        res.error = quesail::trText(QStringLiteral("Dgraph 健康检查响应不是有效的 JSON 对象或数组"));
        return res;
    }

    res.ok = true;
    QStringList parts;
    if (!res.status.isEmpty()) parts.append(res.status);
    if (!res.version.isEmpty()) parts.append(res.version);
    if (!res.groups.isEmpty()) {
        parts.append(quesail::trText(QStringLiteral("分片组 %1")).arg(res.groups.join(QStringLiteral(", "))));
    }
    res.summary = parts.join(QStringLiteral(" · "));
    return res;
}

DgraphStateResult parseDgraphStateJson(const QByteArray &json) {
    DgraphStateResult res;
    QJsonDocument doc;
    QString err;
    if (!parseJsonDocument(json, doc, &err) || !doc.isObject()) {
        res.error = err.isEmpty() ? quesail::trText(QStringLiteral("Dgraph 状态响应不是有效的 JSON 对象")) : err;
        return res;
    }
    res.rawJson = prettyJsonFromDoc(doc);
    const QJsonObject root = doc.object();
    const QString apiErr = extractDgraphErrorsArray(root);
    if (!apiErr.isEmpty()) {
        res.error = apiErr;
        return res;
    }

    auto appendEntry = [&](const DgraphClusterEntry &entry) -> bool {
        if (int(res.entries.size()) >= kDgraphMaxItems) {
            res.truncated = true;
            return false;
        }
        res.entries.append(entry);
        return true;
    };

    const QJsonObject zerosObj = root.value(QLatin1String("zeros")).toObject();
    QStringList zeroKeys = zerosObj.keys();
    zeroKeys.sort();
    for (int i = 0; i < int(zeroKeys.size()); ++i) {
        const QString &key = zeroKeys.at(i);
        const QJsonObject node = zerosObj.value(key).toObject();
        DgraphClusterEntry entry;
        entry.role = QStringLiteral("zero");
        entry.groupId = jsonString(node, QLatin1String("groupId"));
        if (entry.groupId.isEmpty()) entry.groupId = QStringLiteral("0");
        entry.id = jsonString(node, QLatin1String("id"));
        if (entry.id.isEmpty()) entry.id = key;
        entry.address = jsonString(node, QLatin1String("addr"));
        QStringList details;
        if (node.value(QLatin1String("leader")).toBool()) details.append(QStringLiteral("leader"));
        if (node.value(QLatin1String("amDead")).toBool()) details.append(QStringLiteral("dead"));
        if (node.contains(QLatin1String("healthy"))) {
            details.append(node.value(QLatin1String("healthy")).toBool() ? QStringLiteral("healthy")
                                                                        : QStringLiteral("unhealthy"));
        }
        entry.detail = details.join(QStringLiteral(", "));
        if (appendEntry(entry)) ++res.zeroCount;
    }

    const QJsonObject groupsObj = root.value(QLatin1String("groups")).toObject();
    QStringList groupKeys = groupsObj.keys();
    groupKeys.sort();
    res.groupCount = int(groupKeys.size());
    for (int gi = 0; gi < int(groupKeys.size()); ++gi) {
        const QString &gid = groupKeys.at(gi);
        const QJsonObject group = groupsObj.value(gid).toObject();

        const QJsonObject membersObj = group.value(QLatin1String("members")).toObject();
        QStringList memberKeys = membersObj.keys();
        memberKeys.sort();
        for (int mi = 0; mi < int(memberKeys.size()); ++mi) {
            const QString &mk = memberKeys.at(mi);
            const QJsonObject node = membersObj.value(mk).toObject();
            DgraphClusterEntry entry;
            entry.role = QStringLiteral("alpha");
            entry.groupId = jsonString(node, QLatin1String("groupId"));
            if (entry.groupId.isEmpty()) entry.groupId = gid;
            entry.id = jsonString(node, QLatin1String("id"));
            if (entry.id.isEmpty()) entry.id = mk;
            entry.address = jsonString(node, QLatin1String("addr"));
            QStringList details;
            if (node.value(QLatin1String("leader")).toBool()) details.append(QStringLiteral("leader"));
            if (node.value(QLatin1String("amDead")).toBool()) details.append(QStringLiteral("dead"));
            if (node.value(QLatin1String("learner")).toBool()) details.append(QStringLiteral("learner"));
            entry.detail = details.join(QStringLiteral(", "));
            if (appendEntry(entry)) ++res.alphaCount;
        }

        const QJsonObject tabletsObj = group.value(QLatin1String("tablets")).toObject();
        QStringList tabletKeys = tabletsObj.keys();
        tabletKeys.sort();
        for (int ti = 0; ti < int(tabletKeys.size()); ++ti) {
            const QString &tk = tabletKeys.at(ti);
            const QJsonObject tab = tabletsObj.value(tk).toObject();
            DgraphClusterEntry entry;
            entry.role = QStringLiteral("tablet");
            entry.groupId = jsonString(tab, QLatin1String("groupId"));
            if (entry.groupId.isEmpty()) entry.groupId = gid;
            entry.id = jsonString(tab, QLatin1String("predicate"));
            if (entry.id.isEmpty()) entry.id = tk;
            QStringList details;
            if (tab.contains(QLatin1String("onDiskBytes"))) {
                details.append(QStringLiteral("disk=") +
                               formatBytesHuman(jsonInteger(tab.value(QLatin1String("onDiskBytes")), 0)));
            } else if (tab.contains(QLatin1String("space"))) {
                details.append(QStringLiteral("space=") +
                               formatBytesHuman(jsonInteger(tab.value(QLatin1String("space")), 0)));
            }
            if (tab.contains(QLatin1String("uncompressedBytes"))) {
                details.append(QStringLiteral("raw=") +
                               formatBytesHuman(jsonInteger(tab.value(QLatin1String("uncompressedBytes")), 0)));
            }
            if (tab.value(QLatin1String("readOnly")).toBool()) details.append(QStringLiteral("readOnly"));
            entry.detail = details.join(QStringLiteral(", "));
            if (appendEntry(entry)) ++res.tabletCount;
        }
    }

    res.ok = true;
    return res;
}

QVector<DgraphSchemaPredicate> parseDgraphSchemaJson(const QByteArray &json,
                                                     QString *errorOut,
                                                     bool *truncatedOut) {
    setTruncated(truncatedOut, false);
    QVector<DgraphSchemaPredicate> out;
    QJsonDocument doc;
    if (!parseJsonDocument(json, doc, errorOut)) {
        return out;
    }

    QJsonArray schemaArr;
    if (doc.isArray()) {
        schemaArr = doc.array();
    } else if (doc.isObject()) {
        const QJsonObject root = doc.object();
        const QString apiErr = extractDgraphErrorsArray(root);
        if (!apiErr.isEmpty()) {
            setError(errorOut, apiErr);
            return out;
        }
        if (root.value(QLatin1String("data")).isObject()) {
            const QJsonObject data = root.value(QLatin1String("data")).toObject();
            if (data.value(QLatin1String("schema")).isArray()) {
                schemaArr = data.value(QLatin1String("schema")).toArray();
            }
        } else if (root.value(QLatin1String("schema")).isArray()) {
            schemaArr = root.value(QLatin1String("schema")).toArray();
        } else {
            setError(errorOut, quesail::trText(QStringLiteral("Schema 响应缺少 schema 数组字段")));
            return out;
        }
    } else {
        setError(errorOut, quesail::trText(QStringLiteral("Schema 响应不是有效的 JSON 对象或数组")));
        return out;
    }

    bool truncated = false;
    for (int i = 0; i < int(schemaArr.size()); ++i) {
        if (int(out.size()) >= kDgraphMaxItems) {
            truncated = true;
            break;
        }
        if (!schemaArr.at(i).isObject()) continue;
        const QJsonObject obj = schemaArr.at(i).toObject();
        DgraphSchemaPredicate pred;
        pred.predicate = jsonString(obj, QLatin1String("predicate")).trimmed();
        pred.type = jsonString(obj, QLatin1String("type")).trimmed();
        pred.index = obj.value(QLatin1String("index")).toBool(false);
        pred.tokenizer = jsonStringList(obj.value(QLatin1String("tokenizer")));
        pred.list = obj.value(QLatin1String("list")).toBool(false);
        pred.count = obj.value(QLatin1String("count")).toBool(false);
        pred.upsert = obj.value(QLatin1String("upsert")).toBool(false);
        pred.lang = obj.value(QLatin1String("lang")).toBool(false);
        pred.reverse = obj.value(QLatin1String("reverse")).toBool(false);
        out.append(pred);
    }

    std::sort(out.begin(), out.end(),
              [](const DgraphSchemaPredicate &a, const DgraphSchemaPredicate &b) {
                  return a.predicate < b.predicate;
              });
    setTruncated(truncatedOut, truncated);
    return out;
}

DgraphQueryResult parseDgraphQueryJson(const QByteArray &json) {
    DgraphQueryResult res;
    QJsonDocument doc;
    QString err;
    if (!parseJsonDocument(json, doc, &err)) {
        res.error = err;
        return res;
    }
    res.rawJson = prettyJsonFromDoc(doc);

    if (doc.isObject()) {
        const QJsonObject root = doc.object();
        const QString apiErr = extractDgraphErrorsArray(root);
        if (!apiErr.isEmpty()) {
            res.error = apiErr;
            return res;
        }

        const QJsonObject payload = root.value(QLatin1String("data")).isObject()
                                        ? root.value(QLatin1String("data")).toObject()
                                        : root;
        // Find the first top-level array field to flatten into table columns.
        QJsonArray records;
        bool foundArray = false;
        QStringList topKeys = payload.keys();
        topKeys.sort();
        for (int i = 0; i < int(topKeys.size()); ++i) {
            const QJsonValue v = payload.value(topKeys.at(i));
            if (v.isArray()) {
                records = v.toArray();
                foundArray = true;
                break;
            }
        }

        if (foundArray) {
            QSet<QString> colSet;
            QStringList orderedCols;
            const int rowLimit = qMin(int(records.size()), kDgraphMaxItems);
            if (int(records.size()) > kDgraphMaxItems) res.truncated = true;

            bool hasUid = false;
            bool scalarOnly = false;
            for (int r = 0; r < rowLimit; ++r) {
                const QJsonValue item = records.at(r);
                if (!item.isObject()) {
                    scalarOnly = true;
                    continue;
                }
                const QJsonObject obj = item.toObject();
                for (auto it = obj.constBegin(); it != obj.constEnd(); ++it) {
                    if (it.key() == QLatin1String("uid")) {
                        hasUid = true;
                        continue;
                    }
                    if (!colSet.contains(it.key())) {
                        if (int(colSet.size()) >= kDgraphMaxColumns - (hasUid ? 1 : 0)) {
                            res.truncated = true;
                            continue;
                        }
                        colSet.insert(it.key());
                        orderedCols.append(it.key());
                    }
                }
            }

            if (scalarOnly && !hasUid && orderedCols.isEmpty()) {
                res.columns = QStringList{QStringLiteral("value")};
                for (int r = 0; r < rowLimit; ++r) {
                    res.rows.append(QStringList{jsonScalarToString(records.at(r))});
                }
            } else {
                orderedCols.sort();
                if (hasUid) {
                    orderedCols.prepend(QStringLiteral("uid"));
                }
                while (int(orderedCols.size()) > kDgraphMaxColumns) {
                    orderedCols.removeLast();
                    res.truncated = true;
                }
                if (scalarOnly && !colSet.contains(QStringLiteral("value")) &&
                    int(orderedCols.size()) < kDgraphMaxColumns) {
                    orderedCols.append(QStringLiteral("value"));
                }
                res.columns = orderedCols;
                for (int r = 0; r < rowLimit; ++r) {
                    QStringList rowValues;
                    rowValues.reserve(int(res.columns.size()));
                    const QJsonValue item = records.at(r);
                    if (item.isObject()) {
                        const QJsonObject obj = item.toObject();
                        for (int c = 0; c < int(res.columns.size()); ++c) {
                            const QString &col = res.columns.at(c);
                            rowValues.append(obj.contains(col) ? jsonScalarToString(obj.value(col))
                                                               : QString{});
                        }
                    } else {
                        for (int c = 0; c < int(res.columns.size()); ++c) {
                            rowValues.append(res.columns.at(c) == QLatin1String("value")
                                                 ? jsonScalarToString(item)
                                                 : QString{});
                        }
                    }
                    res.rows.append(rowValues);
                }
            }
        } else if (!topKeys.isEmpty()) {
            res.columns = QStringList{QStringLiteral("field"), QStringLiteral("value")};
            const int limit = qMin(int(topKeys.size()), kDgraphMaxItems);
            if (int(topKeys.size()) > kDgraphMaxItems) res.truncated = true;
            for (int i = 0; i < limit; ++i) {
                const QString &k = topKeys.at(i);
                res.rows.append(QStringList{k, jsonScalarToString(payload.value(k))});
            }
        }
    } else if (doc.isArray()) {
        const QJsonArray arr = doc.array();
        const int rowLimit = qMin(int(arr.size()), kDgraphMaxItems);
        if (int(arr.size()) > kDgraphMaxItems) res.truncated = true;
        res.columns = QStringList{QStringLiteral("value")};
        for (int i = 0; i < rowLimit; ++i) {
            res.rows.append(QStringList{jsonScalarToString(arr.at(i))});
        }
    }

    res.ok = true;
    return res;
}

DgraphHealthResult testDgraphConnection(const ConnectionProfile &profile, int timeoutMs) {
    DgraphHealthResult out;
    QString err;
    if (!ensureDgraphDriver(profile, &err)) {
        out.error = err;
        return out;
    }
    const QString baseUrl = buildDgraphBaseUrl(profile);
    if (baseUrl.isEmpty()) {
        out.error = quesail::trText(QStringLiteral("请填写 Dgraph 服务地址"));
        return out;
    }
    const DgraphHttpReply reply = sendDgraphHttpRequest(
        profile, QByteArrayLiteral("GET"), baseUrl + QStringLiteral("/health"), {}, {}, timeoutMs);
    out.statusCode = reply.statusCode;
    if (!reply.ok) {
        out.error = redactDgraphSecrets(reply.error, profile);
        return out;
    }
    out = parseDgraphHealthJson(reply.body);
    out.statusCode = reply.statusCode;
    if (!out.ok) {
        out.error = redactDgraphSecrets(out.error, profile);
    }
    return out;
}

DgraphStateResult fetchDgraphState(const ConnectionProfile &profile, int timeoutMs) {
    DgraphStateResult out;
    QString err;
    if (!ensureDgraphDriver(profile, &err)) {
        out.error = err;
        return out;
    }
    const QString baseUrl = buildDgraphBaseUrl(profile);
    if (baseUrl.isEmpty()) {
        out.error = quesail::trText(QStringLiteral("请填写 Dgraph 服务地址"));
        return out;
    }
    const DgraphHttpReply reply = sendDgraphHttpRequest(
        profile, QByteArrayLiteral("GET"), baseUrl + QStringLiteral("/state"), {}, {}, timeoutMs);
    out.statusCode = reply.statusCode;
    if (!reply.ok) {
        out.error = redactDgraphSecrets(reply.error, profile);
        return out;
    }
    out = parseDgraphStateJson(reply.body);
    out.statusCode = reply.statusCode;
    if (!out.ok) {
        out.error = redactDgraphSecrets(out.error, profile);
    }
    return out;
}

DgraphQueryResult executeDgraphQuery(const ConnectionProfile &profile,
                                     const QString &dql,
                                     int timeoutMs) {
    DgraphQueryResult out;
    QString err;
    if (!ensureDgraphDriver(profile, &err)) {
        out.error = err;
        return out;
    }
    const QString trimmedDql = dql.trimmed();
    if (trimmedDql.isEmpty()) {
        out.error = quesail::trText(QStringLiteral("DQL 查询不能为空"));
        return out;
    }
    const QString baseUrl = buildDgraphBaseUrl(profile);
    if (baseUrl.isEmpty()) {
        out.error = quesail::trText(QStringLiteral("请填写 Dgraph 服务地址"));
        return out;
    }
    const DgraphHttpReply reply = sendDgraphHttpRequest(
        profile,
        QByteArrayLiteral("POST"),
        baseUrl + QStringLiteral("/query"),
        trimmedDql.toUtf8(),
        QByteArrayLiteral("application/dql"),
        timeoutMs);
    out.statusCode = reply.statusCode;
    out.elapsedMs = reply.elapsedMs;
    if (!reply.ok) {
        out.error = redactDgraphSecrets(reply.error, profile);
        return out;
    }
    out = parseDgraphQueryJson(reply.body);
    out.statusCode = reply.statusCode;
    out.elapsedMs = reply.elapsedMs;
    if (!out.ok) {
        out.error = redactDgraphSecrets(out.error, profile);
    }
    return out;
}

QVector<DgraphSchemaPredicate> fetchDgraphSchema(const ConnectionProfile &profile,
                                                 QString *errorOut,
                                                 bool *truncatedOut,
                                                 int timeoutMs) {
    setTruncated(truncatedOut, false);
    QString err;
    if (!ensureDgraphDriver(profile, &err)) {
        setError(errorOut, err);
        return {};
    }
    const QString baseUrl = buildDgraphBaseUrl(profile);
    if (baseUrl.isEmpty()) {
        setError(errorOut, quesail::trText(QStringLiteral("请填写 Dgraph 服务地址")));
        return {};
    }
    const DgraphHttpReply reply = sendDgraphHttpRequest(
        profile,
        QByteArrayLiteral("POST"),
        baseUrl + QStringLiteral("/query"),
        QByteArrayLiteral("schema {}"),
        QByteArrayLiteral("application/dql"),
        timeoutMs);
    if (!reply.ok) {
        setError(errorOut, redactDgraphSecrets(reply.error, profile));
        return {};
    }
    QString parseErr;
    const QVector<DgraphSchemaPredicate> predicates =
        parseDgraphSchemaJson(reply.body, &parseErr, truncatedOut);
    if (!parseErr.isEmpty()) {
        setError(errorOut, redactDgraphSecrets(parseErr, profile));
    }
    return predicates;
}

} // namespace quesail
