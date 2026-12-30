// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/tikv_pd_client.hpp"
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

QString redactSingleSecret(QString text, const QString &secret) {
    if (secret.isEmpty()) return text;
    text.replace(secret, QStringLiteral("[REDACTED]"));
    return text;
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

qint64 jsonNumberOrFallback(const QJsonObject &obj, QLatin1String primaryKey, QLatin1String fallbackKey) {
    const QJsonValue primary = obj.value(primaryKey);
    if (primary.isDouble() || primary.isString()) {
        if (primary.isDouble()) return jsonInteger(primary, 0);
        bool ok = false;
        const qint64 parsed = primary.toString().trimmed().toLongLong(&ok);
        if (ok) return parsed;
    }
    if (fallbackKey.size() > 0) {
        const QJsonValue fb = obj.value(fallbackKey);
        if (fb.isDouble()) return jsonInteger(fb, 0);
        if (fb.isString()) {
            bool ok = false;
            const qint64 parsed = fb.toString().trimmed().toLongLong(&ok);
            if (ok) return parsed;
        }
    }
    return 0;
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

QString formatLabelsArray(const QJsonValue &val) {
    if (!val.isArray()) return {};
    const QJsonArray arr = val.toArray();
    QStringList parts;
    for (int i = 0; i < int(arr.size()); ++i) {
        if (!arr.at(i).isObject()) continue;
        const QJsonObject label = arr.at(i).toObject();
        const QString k = jsonString(label, QLatin1String("key")).trimmed();
        const QString v = jsonString(label, QLatin1String("value")).trimmed();
        if (!k.isEmpty()) {
            parts.append(QStringLiteral("%1=%2").arg(k, v));
        }
    }
    return parts.join(QStringLiteral(", "));
}

QString formatStoreState(const QJsonObject &storeObj) {
    const QString name = jsonString(storeObj, QLatin1String("state_name")).trimmed();
    if (!name.isEmpty()) return name;
    if (!storeObj.contains(QLatin1String("state"))) return QStringLiteral("Unknown");
    const qint64 code = jsonInteger(storeObj.value(QLatin1String("state")), -1);
    switch (code) {
    case 0: return QStringLiteral("Up");
    case 1: return QStringLiteral("Offline");
    case 2: return QStringLiteral("Tombstone");
    default: return QString::number(code);
    }
}

QString formatPeers(const QJsonValue &val) {
    if (!val.isArray()) return {};
    const QJsonArray arr = val.toArray();
    QStringList parts;
    for (int i = 0; i < int(arr.size()); ++i) {
        if (!arr.at(i).isObject()) continue;
        const QJsonObject peer = arr.at(i).toObject();
        const QString storeId = jsonIdString(peer.value(QLatin1String("store_id")));
        const QString peerId = jsonIdString(peer.value(QLatin1String("id")));
        const bool isLearner = peer.value(QLatin1String("is_learner")).toBool(false);
        const QString roleTag = isLearner ? QStringLiteral("(learner)") : QString{};
        if (!storeId.isEmpty()) {
            parts.append(QStringLiteral("s%1%2").arg(storeId, roleTag));
        } else if (!peerId.isEmpty()) {
            parts.append(QStringLiteral("p%1%2").arg(peerId, roleTag));
        }
    }
    return parts.join(QStringLiteral(", "));
}

QString formatLabelConstraints(const QJsonObject &ruleObj) {
    const QJsonValue val = ruleObj.value(QLatin1String("label_constraints"));
    QStringList parts;
    if (val.isArray()) {
        const QJsonArray arr = val.toArray();
        for (int i = 0; i < int(arr.size()); ++i) {
            if (!arr.at(i).isObject()) continue;
            const QJsonObject item = arr.at(i).toObject();
            const QString key = jsonString(item, QLatin1String("key")).trimmed();
            const QString op = jsonString(item, QLatin1String("op")).trimmed();
            const QString values = joinStringArray(item.value(QLatin1String("values")), QStringLiteral("|"));
            if (!key.isEmpty()) {
                parts.append(QStringLiteral("%1 %2 [%3]").arg(key, op, values));
            }
        }
    }
    const QString locLabels = joinStringArray(ruleObj.value(QLatin1String("location_labels")));
    if (!locLabels.isEmpty()) {
        parts.append(QStringLiteral("loc=%1").arg(locLabels));
    }
    return parts.join(QStringLiteral("; "));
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

QString extractHttpErrorMessage(const QByteArray &body) {
    const QByteArray trimmed = body.trimmed();
    if (trimmed.isEmpty()) return {};
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(trimmed, &err);
    if (err.error == QJsonParseError::NoError && doc.isObject()) {
        const QJsonObject obj = doc.object();
        const QLatin1String keys[] = {
            QLatin1String("message"),
            QLatin1String("error"),
            QLatin1String("msg"),
            QLatin1String("detail")
        };
        for (int i = 0; i < 4; ++i) {
            const QString val = jsonString(obj, keys[i]).trimmed();
            if (!val.isEmpty()) return val;
        }
    }
    return QString::fromUtf8(trimmed.left(240)).simplified();
}

void appendHotSection(const QJsonValue &sectionVal,
                      const QString &role,
                      QVector<TiKvPdHotStat> &out,
                      bool &truncated) {
    if (!sectionVal.isObject() || truncated) return;
    const QJsonObject storesObj = sectionVal.toObject();
    for (auto it = storesObj.constBegin(); it != storesObj.constEnd(); ++it) {
        if (truncated) break;
        const QString storeId = it.key();
        if (!it.value().isObject()) continue;
        const QJsonObject storeStat = it.value().toObject();
        const QJsonValue statsVal = storeStat.value(QLatin1String("statistics"));
        if (statsVal.isArray()) {
            const QJsonArray arr = statsVal.toArray();
            if (arr.isEmpty()) {
                if (int(out.size()) >= kTiKvPdMaxItems) {
                    truncated = true;
                    break;
                }
                TiKvPdHotStat s;
                s.storeId = storeId;
                s.role = role;
                s.flowBytes = jsonNumberOrFallback(storeStat, QLatin1String("total_flow_bytes"),
                                                   QLatin1String("total_byte_rate"));
                s.flowKeys = jsonNumberOrFallback(storeStat, QLatin1String("total_flow_keys"),
                                                  QLatin1String("total_key_rate"));
                s.flowQuery = jsonNumberOrFallback(storeStat, QLatin1String("total_flow_query"),
                                                   QLatin1String("total_query_rate"));
                s.rawJson = compactJsonObject(storeStat);
                out.append(s);
                continue;
            }
            for (int i = 0; i < int(arr.size()); ++i) {
                if (int(out.size()) >= kTiKvPdMaxItems) {
                    truncated = true;
                    break;
                }
                if (!arr.at(i).isObject()) continue;
                const QJsonObject item = arr.at(i).toObject();
                TiKvPdHotStat s;
                s.storeId = storeId;
                s.regionId = jsonIdString(item.value(QLatin1String("region_id")));
                s.role = item.contains(QLatin1String("is_leader"))
                             ? (item.value(QLatin1String("is_leader")).toBool()
                                    ? QStringLiteral("leader")
                                    : QStringLiteral("peer"))
                             : role;
                s.flowBytes = jsonNumberOrFallback(item, QLatin1String("flow_bytes"),
                                                   QLatin1String("byte_rate"));
                s.flowKeys = jsonNumberOrFallback(item, QLatin1String("flow_keys"),
                                                  QLatin1String("key_rate"));
                s.flowQuery = jsonNumberOrFallback(item, QLatin1String("flow_query"),
                                                   QLatin1String("query_rate"));
                s.hotDegree = jsonInteger(item.value(QLatin1String("hot_degree")), 0);
                s.lastUpdateTime = jsonString(item, QLatin1String("last_update_time")).trimmed();
                s.rawJson = compactJsonObject(item);
                out.append(s);
            }
        } else {
            if (int(out.size()) >= kTiKvPdMaxItems) {
                truncated = true;
                break;
            }
            TiKvPdHotStat s;
            s.storeId = storeId;
            s.role = role;
            s.flowBytes = jsonNumberOrFallback(storeStat, QLatin1String("total_flow_bytes"),
                                               QLatin1String("total_byte_rate"));
            s.flowKeys = jsonNumberOrFallback(storeStat, QLatin1String("total_flow_keys"),
                                              QLatin1String("total_key_rate"));
            s.flowQuery = jsonNumberOrFallback(storeStat, QLatin1String("total_flow_query"),
                                               QLatin1String("total_query_rate"));
            s.rawJson = compactJsonObject(storeStat);
            out.append(s);
        }
    }
}

struct TiKvPdHttpResult {
    bool ok = false;
    int statusCode = 0;
    QByteArray body;
    bool truncated = false;
    QString error;
};

void applyTiKvPdAuthHeader(const ConnectionProfile &profile, QNetworkRequest &req) {
    // Credentials stay strictly in memory for this single request; never log, persist, or echo.
    if (profile.password.isEmpty()) return;
    const QString user = profile.user.trimmed();
    const bool isBearerUser = user.compare(QLatin1String("bearer"), Qt::CaseInsensitive) == 0;
    if (!user.isEmpty() && !isBearerUser) {
        const QByteArray creds = (user + QLatin1Char(':') + profile.password).toUtf8().toBase64();
        req.setRawHeader(QByteArrayLiteral("Authorization"), QByteArrayLiteral("Basic ") + creds);
    } else {
        req.setRawHeader(QByteArrayLiteral("Authorization"),
                         QByteArrayLiteral("Bearer ") + profile.password.toUtf8());
    }
}

TiKvPdHttpResult sendTiKvPdGet(const ConnectionProfile &profile,
                               const QString &urlText,
                               int timeoutOverrideMs = 0) {
    TiKvPdHttpResult result;
    const QUrl url(urlText);
    if (!url.isValid() || url.host().isEmpty()) {
        result.error = redactTiKvPdSecrets(quesail::trText(QStringLiteral("无效的 TiKV PD 地址")), profile);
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
    req.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("Quesail/TiKvPd"));
    req.setRawHeader(QByteArrayLiteral("Accept"), QByteArrayLiteral("application/json, */*"));
    applyTiKvPdAuthHeader(profile, req);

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

    int timeoutMs = timeoutOverrideMs > 0 ? timeoutOverrideMs : kTiKvPdDefaultTimeoutMs;
    if (timeoutOverrideMs <= 0 && profile.advanced.connectTimeout > 0) {
        timeoutMs = qBound(3000, profile.advanced.connectTimeout * 1000, kTiKvPdDefaultTimeoutMs);
    }

    QNetworkReply *reply = nam.get(req);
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
        const qint64 remaining = kTiKvPdMaxReplyBytes - qint64(result.body.size());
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
        const qint64 remaining = kTiKvPdMaxReplyBytes - qint64(result.body.size());
        if (remaining > 0) {
            result.body.append(reply->read(remaining));
        } else {
            result.truncated = true;
            overflowed = true;
        }
    }

    result.statusCode = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    const QNetworkReply::NetworkError netErr = reply->error();
    const QString netErrStr = redactTiKvPdSecrets(reply->errorString(), profile);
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
        const QString detail = redactTiKvPdSecrets(extractHttpErrorMessage(result.body), profile);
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
    if (profile.driver == DatabaseKind::TiKvPd) {
        return true;
    }
    setError(errorOut, quesail::trText(QStringLiteral("不支持的连接类型，期望 TiKV / PD")));
    return false;
}

} // namespace

QString buildTiKvPdBaseUrl(const ConnectionProfile &profile) {
    QString host = profile.host.trimmed();
    if (host.isEmpty()) return {};
    while (host.endsWith(QLatin1Char('/'))) host.chop(1);
    if (host.startsWith(QLatin1String("http://"), Qt::CaseInsensitive) ||
        host.startsWith(QLatin1String("https://"), Qt::CaseInsensitive)) {
        return host;
    }

    const QString scheme = profile.tls ? QStringLiteral("https") : QStringLiteral("http");
    const int effectivePort = profile.port > 0 ? profile.port : kTiKvPdDefaultPort;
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

QString tikvPdResourceDisplayName(TiKvPdResourceKind kind) {
    switch (kind) {
    case TiKvPdResourceKind::Stores: return QStringLiteral("Stores");
    case TiKvPdResourceKind::Regions: return QStringLiteral("Regions");
    case TiKvPdResourceKind::HotRead: return quesail::trText(QStringLiteral("读热点"));
    case TiKvPdResourceKind::HotWrite: return quesail::trText(QStringLiteral("写热点"));
    case TiKvPdResourceKind::Rules: return QStringLiteral("Placement Rules");
    case TiKvPdResourceKind::Health: return quesail::trText(QStringLiteral("健康成员"));
    }
    return {};
}

QString formatTiKvPdPrettyJson(const QString &rawJson) {
    const QString trimmed = rawJson.trimmed();
    if (trimmed.isEmpty()) return {};
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(trimmed.toUtf8(), &err);
    if (err.error != QJsonParseError::NoError || doc.isNull()) {
        return trimmed;
    }
    return QString::fromUtf8(doc.toJson(QJsonDocument::Indented)).trimmed();
}

QString redactTiKvPdSecrets(QString text, const ConnectionProfile &profile) {
    if (text.isEmpty()) return text;
    if (!profile.password.isEmpty()) {
        text = redactSingleSecret(std::move(text), profile.password);
        const QString encoded = QString::fromLatin1(QUrl::toPercentEncoding(profile.password));
        if (encoded != profile.password) {
            text = redactSingleSecret(std::move(text), encoded);
        }
        const QString user = profile.user.trimmed();
        if (!user.isEmpty()) {
            const QString b64 = QString::fromLatin1(
                (user + QLatin1Char(':') + profile.password).toUtf8().toBase64());
            text = redactSingleSecret(std::move(text), b64);
        }
    }
    if (!profile.proxy.password.isEmpty()) {
        text = redactSingleSecret(std::move(text), profile.proxy.password);
    }
    return text;
}

QString parseTiKvPdVersionJson(const QByteArray &json, QString *errorOut) {
    const QByteArray trimmed = json.trimmed();
    if (trimmed.isEmpty()) {
        setError(errorOut, quesail::trText(QStringLiteral("PD 版本响应为空")));
        return {};
    }
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(trimmed, &err);
    if (err.error == QJsonParseError::NoError && doc.isObject()) {
        const QString ver = jsonString(doc.object(), QLatin1String("version")).trimmed();
        if (!ver.isEmpty()) return ver;
        setError(errorOut, quesail::trText(QStringLiteral("PD 版本响应缺少 version 字段")));
        return {};
    }
    if (trimmed.startsWith('{') || trimmed.startsWith('[')) {
        setError(errorOut, quesail::trText(QStringLiteral("JSON 解析失败：%1")).arg(err.errorString()));
        return {};
    }
    QString plain = QString::fromUtf8(trimmed).trimmed();
    if (plain.startsWith(QLatin1Char('"')) && plain.endsWith(QLatin1Char('"')) && int(plain.size()) >= 2) {
        plain = plain.mid(1, int(plain.size()) - 2);
    }
    return plain;
}

QVector<TiKvPdHealthMember> parseTiKvPdHealthJson(const QByteArray &json,
                                                   QString *errorOut,
                                                   bool *truncatedOut) {
    setTruncated(truncatedOut, false);
    QVector<TiKvPdHealthMember> out;
    QJsonDocument doc;
    if (!parseJsonDoc(json, doc, errorOut)) return out;

    QJsonArray arr;
    if (doc.isArray()) {
        arr = doc.array();
    } else if (doc.isObject()) {
        const QJsonObject root = doc.object();
        if (root.value(QLatin1String("members")).isArray()) {
            arr = root.value(QLatin1String("members")).toArray();
        } else {
            setError(errorOut, quesail::trText(QStringLiteral("PD 健康检查响应不是有效的成员数组")));
            return out;
        }
    } else {
        setError(errorOut, quesail::trText(QStringLiteral("PD 健康检查响应不是有效的 JSON")));
        return out;
    }

    bool truncated = false;
    for (int i = 0; i < int(arr.size()); ++i) {
        if (int(out.size()) >= kTiKvPdMaxItems) {
            truncated = true;
            break;
        }
        if (!arr.at(i).isObject()) continue;
        const QJsonObject obj = arr.at(i).toObject();
        TiKvPdHealthMember m;
        m.name = jsonString(obj, QLatin1String("name")).trimmed();
        m.memberId = jsonIdString(obj.value(QLatin1String("member_id")));
        m.clientUrls = joinStringArray(obj.value(QLatin1String("client_urls")));
        m.healthy = obj.value(QLatin1String("health")).toBool(false);
        m.rawJson = compactJsonObject(obj);
        out.append(m);
    }
    setTruncated(truncatedOut, truncated);
    return out;
}

QVector<TiKvPdStore> parseTiKvPdStoresJson(const QByteArray &json,
                                            QString *errorOut,
                                            bool *truncatedOut) {
    setTruncated(truncatedOut, false);
    QVector<TiKvPdStore> out;
    QJsonDocument doc;
    if (!parseJsonDoc(json, doc, errorOut)) return out;

    QJsonArray arr;
    if (doc.isArray()) {
        arr = doc.array();
    } else if (doc.isObject()) {
        const QJsonObject root = doc.object();
        if (root.value(QLatin1String("stores")).isArray()) {
            arr = root.value(QLatin1String("stores")).toArray();
        } else if (root.value(QLatin1String("stores")).isNull() && root.contains(QLatin1String("count"))) {
            return out;
        } else {
            setError(errorOut, quesail::trText(QStringLiteral("PD Stores 响应缺少 stores 数组字段")));
            return out;
        }
    } else {
        setError(errorOut, quesail::trText(QStringLiteral("PD Stores 响应不是有效的 JSON")));
        return out;
    }

    bool truncated = false;
    for (int i = 0; i < int(arr.size()); ++i) {
        if (int(out.size()) >= kTiKvPdMaxItems) {
            truncated = true;
            break;
        }
        if (!arr.at(i).isObject()) continue;
        const QJsonObject entry = arr.at(i).toObject();
        const QJsonObject storeObj = entry.value(QLatin1String("store")).isObject()
                                         ? entry.value(QLatin1String("store")).toObject()
                                         : entry;
        const QJsonObject statusObj = entry.value(QLatin1String("status")).isObject()
                                          ? entry.value(QLatin1String("status")).toObject()
                                          : QJsonObject{};

        TiKvPdStore st;
        st.id = jsonIdString(storeObj.value(QLatin1String("id")));
        st.address = jsonString(storeObj, QLatin1String("address")).trimmed();
        st.version = jsonString(storeObj, QLatin1String("version")).trimmed();
        st.state = formatStoreState(storeObj);
        st.capacity = jsonString(statusObj, QLatin1String("capacity")).trimmed();
        st.available = jsonString(statusObj, QLatin1String("available")).trimmed();
        st.usedSize = jsonString(statusObj, QLatin1String("used_size")).trimmed();
        st.regionCount = jsonInteger(statusObj.value(QLatin1String("region_count")), 0);
        st.leaderCount = jsonInteger(statusObj.value(QLatin1String("leader_count")), 0);
        st.labels = formatLabelsArray(storeObj.value(QLatin1String("labels")));
        st.rawJson = compactJsonObject(entry);
        out.append(st);
    }
    setTruncated(truncatedOut, truncated);
    return out;
}

QVector<TiKvPdRegion> parseTiKvPdRegionsJson(const QByteArray &json,
                                              QString *errorOut,
                                              bool *truncatedOut) {
    setTruncated(truncatedOut, false);
    QVector<TiKvPdRegion> out;
    QJsonDocument doc;
    if (!parseJsonDoc(json, doc, errorOut)) return out;

    QJsonArray arr;
    if (doc.isArray()) {
        arr = doc.array();
    } else if (doc.isObject()) {
        const QJsonObject root = doc.object();
        if (root.value(QLatin1String("regions")).isArray()) {
            arr = root.value(QLatin1String("regions")).toArray();
        } else if (root.value(QLatin1String("regions")).isNull() && root.contains(QLatin1String("count"))) {
            return out;
        } else {
            setError(errorOut, quesail::trText(QStringLiteral("PD Regions 响应缺少 regions 数组字段")));
            return out;
        }
    } else {
        setError(errorOut, quesail::trText(QStringLiteral("PD Regions 响应不是有效的 JSON")));
        return out;
    }

    bool truncated = false;
    for (int i = 0; i < int(arr.size()); ++i) {
        if (int(out.size()) >= kTiKvPdMaxItems) {
            truncated = true;
            break;
        }
        if (!arr.at(i).isObject()) continue;
        const QJsonObject obj = arr.at(i).toObject();
        TiKvPdRegion r;
        r.id = jsonIdString(obj.value(QLatin1String("id")));
        r.startKey = jsonString(obj, QLatin1String("start_key"));
        r.endKey = jsonString(obj, QLatin1String("end_key"));
        if (obj.value(QLatin1String("leader")).isObject()) {
            r.leaderStoreId = jsonIdString(obj.value(QLatin1String("leader")).toObject().value(QLatin1String("store_id")));
        } else {
            r.leaderStoreId = jsonIdString(obj.value(QLatin1String("leader_store_id")));
        }
        r.approximateSizeMb = jsonInteger(obj.value(QLatin1String("approximate_size")), 0);
        r.approximateKeys = jsonInteger(obj.value(QLatin1String("approximate_keys")), 0);
        r.peers = formatPeers(obj.value(QLatin1String("peers")));
        r.rawJson = compactJsonObject(obj);
        out.append(r);
    }
    setTruncated(truncatedOut, truncated);
    return out;
}

QVector<TiKvPdHotStat> parseTiKvPdHotspotJson(const QByteArray &json,
                                              QString *errorOut,
                                              bool *truncatedOut) {
    setTruncated(truncatedOut, false);
    QVector<TiKvPdHotStat> out;
    QJsonDocument doc;
    if (!parseJsonDoc(json, doc, errorOut)) return out;

    bool truncated = false;
    if (doc.isObject()) {
        const QJsonObject root = doc.object();
        appendHotSection(root.value(QLatin1String("as_leader")), QStringLiteral("leader"), out, truncated);
        appendHotSection(root.value(QLatin1String("as_peer")), QStringLiteral("peer"), out, truncated);
    } else if (doc.isArray()) {
        const QJsonArray arr = doc.array();
        for (int i = 0; i < int(arr.size()); ++i) {
            if (int(out.size()) >= kTiKvPdMaxItems) {
                truncated = true;
                break;
            }
            if (!arr.at(i).isObject()) continue;
            const QJsonObject item = arr.at(i).toObject();
            TiKvPdHotStat s;
            s.storeId = jsonIdString(item.value(QLatin1String("store_id")));
            s.regionId = jsonIdString(item.value(QLatin1String("region_id")));
            s.role = jsonString(item, QLatin1String("role")).trimmed();
            s.flowBytes = jsonNumberOrFallback(item, QLatin1String("flow_bytes"),
                                               QLatin1String("byte_rate"));
            s.flowKeys = jsonNumberOrFallback(item, QLatin1String("flow_keys"),
                                              QLatin1String("key_rate"));
            s.flowQuery = jsonNumberOrFallback(item, QLatin1String("flow_query"),
                                               QLatin1String("query_rate"));
            s.hotDegree = jsonInteger(item.value(QLatin1String("hot_degree")), 0);
            s.lastUpdateTime = jsonString(item, QLatin1String("last_update_time")).trimmed();
            s.rawJson = compactJsonObject(item);
            out.append(s);
        }
    } else {
        setError(errorOut, quesail::trText(QStringLiteral("PD 热点响应不是有效的 JSON 对象或数组")));
        return out;
    }

    setTruncated(truncatedOut, truncated);
    return out;
}

QVector<TiKvPdPlacementRule> parseTiKvPdRulesJson(const QByteArray &json,
                                                  QString *errorOut,
                                                  bool *truncatedOut) {
    setTruncated(truncatedOut, false);
    QVector<TiKvPdPlacementRule> out;
    QJsonDocument doc;
    if (!parseJsonDoc(json, doc, errorOut)) return out;

    QJsonArray arr;
    if (doc.isArray()) {
        arr = doc.array();
    } else if (doc.isObject()) {
        const QJsonObject root = doc.object();
        if (root.value(QLatin1String("rules")).isArray()) {
            arr = root.value(QLatin1String("rules")).toArray();
        } else {
            setError(errorOut, quesail::trText(QStringLiteral("PD Placement Rules 响应不是有效的数组")));
            return out;
        }
    } else {
        setError(errorOut, quesail::trText(QStringLiteral("PD Placement Rules 响应不是有效的 JSON")));
        return out;
    }

    bool truncated = false;
    for (int i = 0; i < int(arr.size()); ++i) {
        if (int(out.size()) >= kTiKvPdMaxItems) {
            truncated = true;
            break;
        }
        if (!arr.at(i).isObject()) continue;
        const QJsonObject obj = arr.at(i).toObject();
        TiKvPdPlacementRule rule;
        rule.groupId = jsonString(obj, QLatin1String("group_id")).trimmed();
        rule.id = jsonString(obj, QLatin1String("id")).trimmed();
        rule.role = jsonString(obj, QLatin1String("role")).trimmed();
        rule.count = jsonInteger(obj.value(QLatin1String("count")), 0);
        rule.startKey = jsonString(obj, QLatin1String("start_key"));
        rule.endKey = jsonString(obj, QLatin1String("end_key"));
        rule.constraints = formatLabelConstraints(obj);
        rule.rawJson = compactJsonObject(obj);
        out.append(rule);
    }
    setTruncated(truncatedOut, truncated);
    return out;
}

TiKvPdTestResult testTiKvPdConnection(const ConnectionProfile &profile, int timeoutMs) {
    TiKvPdTestResult result;
    if (!ensureSupportedDriver(profile, &result.error)) return result;

    const QString base = buildTiKvPdBaseUrl(profile);
    if (base.isEmpty()) {
        result.error = quesail::trText(QStringLiteral("请填写 TiKV PD 主机地址"));
        return result;
    }

    const TiKvPdHttpResult verHttp = sendTiKvPdGet(profile, base + QStringLiteral("/pd/api/v1/version"), timeoutMs);
    result.statusCode = verHttp.statusCode;
    if (!verHttp.ok) {
        result.error = verHttp.error;
        return result;
    }

    QString parseErr;
    result.version = parseTiKvPdVersionJson(verHttp.body, &parseErr);

    const TiKvPdHttpResult healthHttp = sendTiKvPdGet(profile, base + QStringLiteral("/pd/api/v1/health"), timeoutMs);
    if (healthHttp.ok) {
        QString hErr;
        const QVector<TiKvPdHealthMember> members = parseTiKvPdHealthJson(healthHttp.body, &hErr);
        result.totalMembers = int(members.size());
        for (int i = 0; i < int(members.size()); ++i) {
            if (members.at(i).healthy) ++result.healthyMembers;
        }
    }

    result.ok = true;
    if (result.totalMembers > 0) {
        result.summary = quesail::trText(QStringLiteral("TiKV / PD 连接成功（版本 %1，健康成员 %2/%3）"))
                             .arg(result.version.isEmpty() ? QStringLiteral("unknown") : result.version)
                             .arg(result.healthyMembers)
                             .arg(result.totalMembers);
    } else if (!result.version.isEmpty()) {
        result.summary = quesail::trText(QStringLiteral("TiKV / PD 连接成功（版本 %1）")).arg(result.version);
    } else {
        result.summary = quesail::trText(QStringLiteral("TiKV / PD 连接成功"));
    }
    return result;
}

QVector<TiKvPdStore> listTiKvPdStores(const ConnectionProfile &profile,
                                      QString *errorOut,
                                      int timeoutMs) {
    if (!ensureSupportedDriver(profile, errorOut)) return {};
    const QString base = buildTiKvPdBaseUrl(profile);
    if (base.isEmpty()) {
        setError(errorOut, quesail::trText(QStringLiteral("请填写 TiKV PD 主机地址")));
        return {};
    }
    const TiKvPdHttpResult http = sendTiKvPdGet(profile, base + QStringLiteral("/pd/api/v1/stores"), timeoutMs);
    if (!http.ok) {
        setError(errorOut, http.error);
        return {};
    }
    return parseTiKvPdStoresJson(http.body, errorOut);
}

QVector<TiKvPdRegion> listTiKvPdRegions(const ConnectionProfile &profile,
                                        int limit,
                                        QString *errorOut,
                                        int timeoutMs) {
    if (!ensureSupportedDriver(profile, errorOut)) return {};
    const QString base = buildTiKvPdBaseUrl(profile);
    if (base.isEmpty()) {
        setError(errorOut, quesail::trText(QStringLiteral("请填写 TiKV PD 主机地址")));
        return {};
    }
    const int boundedLimit = qBound(1, limit, kTiKvPdMaxItems);
    const QString url = QStringLiteral("%1/pd/api/v1/regions?limit=%2")
                            .arg(base, QString::number(boundedLimit));
    const TiKvPdHttpResult http = sendTiKvPdGet(profile, url, timeoutMs);
    if (!http.ok) {
        setError(errorOut, http.error);
        return {};
    }
    return parseTiKvPdRegionsJson(http.body, errorOut);
}

QVector<TiKvPdHotStat> listTiKvPdHotspot(const ConnectionProfile &profile,
                                         bool isWrite,
                                         QString *errorOut,
                                         int timeoutMs) {
    if (!ensureSupportedDriver(profile, errorOut)) return {};
    const QString base = buildTiKvPdBaseUrl(profile);
    if (base.isEmpty()) {
        setError(errorOut, quesail::trText(QStringLiteral("请填写 TiKV PD 主机地址")));
        return {};
    }
    const QString path = isWrite ? QStringLiteral("/pd/api/v1/hotspot/write")
                                 : QStringLiteral("/pd/api/v1/hotspot/read");
    const TiKvPdHttpResult http = sendTiKvPdGet(profile, base + path, timeoutMs);
    if (!http.ok) {
        setError(errorOut, http.error);
        return {};
    }
    return parseTiKvPdHotspotJson(http.body, errorOut);
}

QVector<TiKvPdPlacementRule> listTiKvPdRules(const ConnectionProfile &profile,
                                             QString *errorOut,
                                             int timeoutMs) {
    if (!ensureSupportedDriver(profile, errorOut)) return {};
    const QString base = buildTiKvPdBaseUrl(profile);
    if (base.isEmpty()) {
        setError(errorOut, quesail::trText(QStringLiteral("请填写 TiKV PD 主机地址")));
        return {};
    }
    const TiKvPdHttpResult http = sendTiKvPdGet(profile, base + QStringLiteral("/pd/api/v1/config/rules"), timeoutMs);
    if (!http.ok) {
        setError(errorOut, http.error);
        return {};
    }
    return parseTiKvPdRulesJson(http.body, errorOut);
}

QVector<TiKvPdHealthMember> listTiKvPdHealth(const ConnectionProfile &profile,
                                             QString *errorOut,
                                             int timeoutMs) {
    if (!ensureSupportedDriver(profile, errorOut)) return {};
    const QString base = buildTiKvPdBaseUrl(profile);
    if (base.isEmpty()) {
        setError(errorOut, quesail::trText(QStringLiteral("请填写 TiKV PD 主机地址")));
        return {};
    }
    const TiKvPdHttpResult http = sendTiKvPdGet(profile, base + QStringLiteral("/pd/api/v1/health"), timeoutMs);
    if (!http.ok) {
        setError(errorOut, http.error);
        return {};
    }
    return parseTiKvPdHealthJson(http.body, errorOut);
}

TiKvPdSnapshot fetchTiKvPdSnapshot(const ConnectionProfile &profile,
                                   QString *errorOut,
                                   int regionsLimit,
                                   int timeoutMs) {
    TiKvPdSnapshot snap;
    if (!ensureSupportedDriver(profile, errorOut)) return snap;

    const QString base = buildTiKvPdBaseUrl(profile);
    if (base.isEmpty()) {
        setError(errorOut, quesail::trText(QStringLiteral("请填写 TiKV PD 主机地址")));
        return snap;
    }

    QString firstError;
    auto recordError = [&firstError](const QString &err) {
        if (firstError.isEmpty() && !err.isEmpty()) firstError = err;
    };

    const TiKvPdHttpResult storesHttp = sendTiKvPdGet(profile, base + QStringLiteral("/pd/api/v1/stores"), timeoutMs);
    if (!storesHttp.ok) {
        setError(errorOut, storesHttp.error);
        return snap;
    }
    bool trunc = false;
    QString err;
    snap.stores = parseTiKvPdStoresJson(storesHttp.body, &err, &trunc);
    snap.truncated = snap.truncated || trunc;
    recordError(err);

    const TiKvPdHttpResult verHttp = sendTiKvPdGet(profile, base + QStringLiteral("/pd/api/v1/version"), timeoutMs);
    if (verHttp.ok) {
        QString vErr;
        snap.version = parseTiKvPdVersionJson(verHttp.body, &vErr);
    }

    const int boundedLimit = qBound(1, regionsLimit, kTiKvPdMaxItems);
    const TiKvPdHttpResult regionsHttp = sendTiKvPdGet(
        profile,
        QStringLiteral("%1/pd/api/v1/regions?limit=%2").arg(base, QString::number(boundedLimit)),
        timeoutMs);
    if (regionsHttp.ok) {
        err.clear();
        trunc = false;
        snap.regions = parseTiKvPdRegionsJson(regionsHttp.body, &err, &trunc);
        snap.truncated = snap.truncated || trunc;
        recordError(err);
    } else {
        recordError(regionsHttp.error);
    }

    const TiKvPdHttpResult hotReadHttp = sendTiKvPdGet(profile, base + QStringLiteral("/pd/api/v1/hotspot/read"), timeoutMs);
    if (hotReadHttp.ok) {
        err.clear();
        trunc = false;
        snap.hotReads = parseTiKvPdHotspotJson(hotReadHttp.body, &err, &trunc);
        snap.truncated = snap.truncated || trunc;
        recordError(err);
    } else {
        recordError(hotReadHttp.error);
    }

    const TiKvPdHttpResult hotWriteHttp = sendTiKvPdGet(profile, base + QStringLiteral("/pd/api/v1/hotspot/write"), timeoutMs);
    if (hotWriteHttp.ok) {
        err.clear();
        trunc = false;
        snap.hotWrites = parseTiKvPdHotspotJson(hotWriteHttp.body, &err, &trunc);
        snap.truncated = snap.truncated || trunc;
        recordError(err);
    } else {
        recordError(hotWriteHttp.error);
    }

    const TiKvPdHttpResult rulesHttp = sendTiKvPdGet(profile, base + QStringLiteral("/pd/api/v1/config/rules"), timeoutMs);
    if (rulesHttp.ok) {
        err.clear();
        trunc = false;
        snap.rules = parseTiKvPdRulesJson(rulesHttp.body, &err, &trunc);
        snap.truncated = snap.truncated || trunc;
        recordError(err);
    } else {
        recordError(rulesHttp.error);
    }

    const TiKvPdHttpResult healthHttp = sendTiKvPdGet(profile, base + QStringLiteral("/pd/api/v1/health"), timeoutMs);
    if (healthHttp.ok) {
        err.clear();
        trunc = false;
        snap.healthMembers = parseTiKvPdHealthJson(healthHttp.body, &err, &trunc);
        snap.truncated = snap.truncated || trunc;
        recordError(err);
    } else {
        recordError(healthHttp.error);
    }

    if (!firstError.isEmpty()) setError(errorOut, redactTiKvPdSecrets(firstError, profile));
    return snap;
}

} // namespace quesail
