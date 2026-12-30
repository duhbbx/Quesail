// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/devops_platform_client.hpp"

#include "quesail/i18n.hpp"
#include "quesail/json_integer.hpp"
#include "quesail/types.hpp"

#include <QEventLoop>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QTimer>
#include <QUrl>
#include <QUrlQuery>

namespace quesail {
namespace {

QString encodePathSegment(const QString &segment) {
    return QString::fromLatin1(QUrl::toPercentEncoding(segment));
}

QByteArray encodeFormUrlEncoded(const QVector<QPair<QString, QString>> &pairs) {
    QByteArray out;
    for (int i = 0; i < int(pairs.size()); ++i) {
        if (i > 0)
            out.append('&');
        out.append(QUrl::toPercentEncoding(pairs.at(i).first));
        out.append('=');
        out.append(QUrl::toPercentEncoding(pairs.at(i).second));
    }
    return out;
}

QString redactSecrets(QString text, const QStringList &secrets) {
    for (int i = 0; i < int(secrets.size()); ++i) {
        text = redactDevopsSecret(std::move(text), secrets.at(i));
    }
    return text;
}

QString extractJsonErrorMessage(const QByteArray &body) {
    if (body.isEmpty())
        return {};
    QJsonParseError pe;
    const QJsonDocument doc = QJsonDocument::fromJson(body, &pe);
    if (pe.error != QJsonParseError::NoError || !doc.isObject())
        return {};
    const QJsonObject obj = doc.object();
    const QStringList keys = QStringList{
        QStringLiteral("error_description"),
        QStringLiteral("errorMessage"),
        QStringLiteral("message"),
        QStringLiteral("error"),
        QStringLiteral("msg")
    };
    for (int i = 0; i < int(keys.size()); ++i) {
        const QJsonValue v = obj.value(keys.at(i));
        if (v.isString()) {
            const QString s = v.toString().trimmed();
            if (!s.isEmpty())
                return s;
        }
    }
    return {};
}

struct HttpResponse {
    bool ok = false;
    int statusCode = 0;
    QByteArray body;
    QString error;
};

HttpResponse executeBoundedHttpRequest(const QString &urlText,
                                       const QByteArray &method,
                                       const QString &bearerToken,
                                       const QByteArray &contentType,
                                       const QByteArray &payload,
                                       const QStringList &extraSecretsToRedact,
                                       int timeoutMs) {
    HttpResponse res;
    QStringList secrets = extraSecretsToRedact;
    if (!bearerToken.isEmpty())
        secrets.append(bearerToken);

    const QUrl url(urlText);
    if (!url.isValid() ||
        (url.scheme() != QLatin1String("http") && url.scheme() != QLatin1String("https"))) {
        res.error = redactSecrets(
            quesail::trText(QStringLiteral("无效的平台 API 地址：%1")).arg(urlText),
            secrets);
        return res;
    }

    QNetworkAccessManager nam;
    QNetworkRequest req(url);
    req.setRawHeader("Accept", "application/json");
    if (!bearerToken.isEmpty()) {
        req.setRawHeader("Authorization", QByteArray("Bearer ") + bearerToken.toUtf8());
    }

    QNetworkReply *reply = nullptr;
    if (method == "POST") {
        if (!contentType.isEmpty())
            req.setHeader(QNetworkRequest::ContentTypeHeader, QString::fromLatin1(contentType));
        reply = nam.post(req, payload);
    } else {
        reply = nam.get(req);
    }

    const int effectiveTimeoutMs = qBound(1000, timeoutMs, 60000);
    bool timedOut = false;
    bool oversized = false;
    QByteArray bodyBuf;

    QEventLoop loop;
    QTimer timer;
    timer.setSingleShot(true);
    QObject::connect(&timer, &QTimer::timeout, &loop, [&]() {
        timedOut = true;
        reply->abort();
        loop.quit();
    });
    QObject::connect(reply, &QNetworkReply::readyRead, &loop, [&]() {
        const QByteArray chunk = reply->readAll();
        if (qint64(bodyBuf.size()) + qint64(chunk.size()) > kDevopsMaxResponseBytes) {
            oversized = true;
            reply->abort();
            return;
        }
        bodyBuf.append(chunk);
    });
    QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);

    timer.start(effectiveTimeoutMs);
    loop.exec();
    timer.stop();

    if (!oversized) {
        const QByteArray tail = reply->readAll();
        if (qint64(bodyBuf.size()) + qint64(tail.size()) > kDevopsMaxResponseBytes) {
            oversized = true;
        } else {
            bodyBuf.append(tail);
        }
    }

    res.statusCode = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    res.body = bodyBuf;
    const QNetworkReply::NetworkError netErr = reply->error();
    const QString netErrStr = redactSecrets(reply->errorString(), secrets);
    reply->deleteLater();

    if (timedOut) {
        res.error = quesail::trText(QStringLiteral("请求超时（%1 ms）")).arg(effectiveTimeoutMs);
        return res;
    }
    if (oversized) {
        res.error = quesail::trText(QStringLiteral("响应体超过 8 MB 上限"));
        return res;
    }
    if (netErr != QNetworkReply::NoError) {
        const QString detail = redactSecrets(extractJsonErrorMessage(res.body), secrets);
        if (!detail.isEmpty()) {
            res.error = res.statusCode > 0
                            ? quesail::trText(QStringLiteral("HTTP %1：%2")).arg(res.statusCode).arg(detail)
                            : detail;
        } else if (res.statusCode > 0) {
            res.error = quesail::trText(QStringLiteral("HTTP %1：%2")).arg(res.statusCode).arg(netErrStr);
        } else {
            res.error = netErrStr;
        }
        return res;
    }

    if (res.statusCode >= 400) {
        const QString detail = redactSecrets(extractJsonErrorMessage(res.body), secrets);
        res.error = detail.isEmpty()
                        ? quesail::trText(QStringLiteral("HTTP %1")).arg(res.statusCode)
                        : quesail::trText(QStringLiteral("HTTP %1：%2")).arg(res.statusCode).arg(detail);
        return res;
    }

    res.ok = true;
    return res;
}

ArgoCdApplication parseArgoCdAppObject(const QJsonObject &obj) {
    ArgoCdApplication app;
    const QJsonObject meta = obj.value(QStringLiteral("metadata")).toObject();
    const QJsonObject spec = obj.value(QStringLiteral("spec")).toObject();
    const QJsonObject dest = spec.value(QStringLiteral("destination")).toObject();
    const QJsonObject src = spec.value(QStringLiteral("source")).toObject();
    const QJsonObject status = obj.value(QStringLiteral("status")).toObject();
    const QJsonObject sync = status.value(QStringLiteral("sync")).toObject();
    const QJsonObject health = status.value(QStringLiteral("health")).toObject();
    const QJsonObject opState = status.value(QStringLiteral("operationState")).toObject();

    app.name = meta.value(QStringLiteral("name")).toString();
    app.project = spec.value(QStringLiteral("project")).toString();
    app.namespaceName = dest.value(QStringLiteral("namespace")).toString();
    app.server = dest.value(QStringLiteral("server")).toString();
    app.repoUrl = src.value(QStringLiteral("repoURL")).toString();
    app.path = src.value(QStringLiteral("path")).toString();
    app.targetRevision = src.value(QStringLiteral("targetRevision")).toString();
    app.syncStatus = sync.value(QStringLiteral("status")).toString();
    if (app.syncStatus.isEmpty())
        app.syncStatus = QStringLiteral("Unknown");
    app.revision = sync.value(QStringLiteral("revision")).toString();
    app.healthStatus = health.value(QStringLiteral("status")).toString();
    if (app.healthStatus.isEmpty())
        app.healthStatus = QStringLiteral("Unknown");
    app.operationPhase = opState.value(QStringLiteral("phase")).toString();
    app.message = opState.value(QStringLiteral("message")).toString();
    if (app.message.isEmpty())
        app.message = health.value(QStringLiteral("message")).toString();
    app.rawJson = QJsonDocument(obj).toJson(QJsonDocument::Compact);
    return app;
}

QString resolveKeycloakBearer(const ConnectionProfile &profile,
                              const QString &providedToken,
                              QString *errorOut,
                              int timeoutMs) {
    if (!providedToken.isEmpty())
        return providedToken;
    return exchangeKeycloakAccessToken(profile, errorOut, timeoutMs);
}

QJsonArray parseKeycloakArrayRoot(const QByteArray &json,
                                  const QString &contextLabel,
                                  QString *errorOut) {
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(json, &err);
    if (err.error != QJsonParseError::NoError) {
        if (errorOut) {
            *errorOut = quesail::trText(QStringLiteral("%1 响应不是合法 JSON：%2"))
                            .arg(contextLabel)
                            .arg(err.errorString());
        }
        return {};
    }
    if (doc.isObject()) {
        const QString msg = extractJsonErrorMessage(json);
        if (errorOut) {
            *errorOut = msg.isEmpty()
                            ? quesail::trText(QStringLiteral("%1 响应格式异常：期望 JSON 数组")).arg(contextLabel)
                            : msg;
        }
        return {};
    }
    if (!doc.isArray()) {
        if (errorOut) {
            *errorOut = quesail::trText(QStringLiteral("%1 响应格式异常：期望 JSON 数组")).arg(contextLabel);
        }
        return {};
    }
    return doc.array();
}

} // namespace

QString redactDevopsSecret(QString text, const QString &secret) {
    if (!secret.isEmpty() && text.contains(secret))
        text.replace(secret, QStringLiteral("***"));
    return text;
}

QByteArray formatDevopsJson(const QByteArray &rawJson) {
    if (rawJson.trimmed().isEmpty())
        return {};
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(rawJson, &err);
    if (err.error != QJsonParseError::NoError)
        return rawJson;
    return doc.toJson(QJsonDocument::Indented);
}

QString resolveKeycloakRealm(const ConnectionProfile &profile,
                             const QString &realmOverride) {
    const QString candidate = realmOverride.trimmed();
    if (!candidate.isEmpty())
        return candidate;
    const QString db = profile.database.trimmed();
    if (!db.isEmpty())
        return db;
    return QStringLiteral("master");
}

QString buildDevopsBaseUrl(const ConnectionProfile &profile) {
    QString rawHost = profile.host.trimmed();
    if (rawHost.isEmpty())
        return {};

    QString scheme = profile.tls ? QStringLiteral("https") : QStringLiteral("http");
    if (rawHost.startsWith(QLatin1String("http://"), Qt::CaseInsensitive) ||
        rawHost.startsWith(QLatin1String("https://"), Qt::CaseInsensitive)) {
        const QUrl parsed(rawHost);
        if (parsed.isValid() && !parsed.host().isEmpty()) {
            scheme = parsed.scheme().toLower();
            QString hostOut = parsed.host();
            if (hostOut.contains(QLatin1Char(':')))
                hostOut = QLatin1Char('[') + hostOut + QLatin1Char(']');
            const int port = parsed.port() > 0 ? parsed.port() : profile.port;
            const bool isDefaultPort = (scheme == QLatin1String("http") && port == 80) ||
                                       (scheme == QLatin1String("https") && port == 443);
            QString base = scheme + QStringLiteral("://") + hostOut;
            if (port > 0 && port <= 65535 && !isDefaultPort)
                base += QLatin1Char(':') + QString::number(port);
            QString path = parsed.path();
            while (path.endsWith(QLatin1Char('/')))
                path.chop(1);
            return base + path;
        }
    }

    // Separate optional path suffix when no scheme was provided (e.g. "host:8080/auth/")
    QString pathSuffix;
    const int slashIdx = rawHost.indexOf(QLatin1Char('/'));
    if (slashIdx >= 0) {
        pathSuffix = rawHost.mid(slashIdx);
        rawHost = rawHost.left(slashIdx);
        while (pathSuffix.endsWith(QLatin1Char('/')))
            pathSuffix.chop(1);
    }

    QString hostOnly = rawHost;
    int port = profile.port;
    if (rawHost.startsWith(QLatin1Char('['))) {
        const int closeIdx = rawHost.indexOf(QLatin1Char(']'));
        if (closeIdx > 0) {
            hostOnly = rawHost.left(closeIdx + 1);
            if (closeIdx + 1 < int(rawHost.size()) && rawHost.at(closeIdx + 1) == QLatin1Char(':')) {
                bool ok = false;
                const int p = rawHost.mid(closeIdx + 2).toInt(&ok);
                if (ok && p > 0 && p <= 65535)
                    port = p;
            }
        }
    } else if (rawHost.count(QLatin1Char(':')) == 1) {
        const int colon = rawHost.indexOf(QLatin1Char(':'));
        bool ok = false;
        const int p = rawHost.mid(colon + 1).toInt(&ok);
        if (ok && p > 0 && p <= 65535) {
            hostOnly = rawHost.left(colon);
            port = p;
        }
    } else if (rawHost.contains(QLatin1Char(':'))) {
        hostOnly = QLatin1Char('[') + rawHost + QLatin1Char(']');
    }

    const bool isDefaultPort = (scheme == QLatin1String("http") && port == 80) ||
                               (scheme == QLatin1String("https") && port == 443);
    QString base = scheme + QStringLiteral("://") + hostOnly;
    if (port > 0 && port <= 65535 && !isDefaultPort)
        base += QLatin1Char(':') + QString::number(port);
    return base + pathSuffix;
}

QString buildArgoCdVersionUrl(const ConnectionProfile &profile) {
    const QString base = buildDevopsBaseUrl(profile);
    return base.isEmpty() ? QString() : base + QStringLiteral("/api/v1/version");
}

QString buildArgoCdApplicationsUrl(const ConnectionProfile &profile) {
    const QString base = buildDevopsBaseUrl(profile);
    return base.isEmpty() ? QString() : base + QStringLiteral("/api/v1/applications");
}

QString buildArgoCdApplicationRefreshUrl(const ConnectionProfile &profile,
                                         const QString &appName,
                                         bool hardRefresh) {
    const QString base = buildDevopsBaseUrl(profile);
    const QString name = appName.trimmed();
    if (base.isEmpty() || name.isEmpty())
        return {};
    return base + QStringLiteral("/api/v1/applications/") + encodePathSegment(name) +
           QStringLiteral("?refresh=") + (hardRefresh ? QStringLiteral("hard") : QStringLiteral("normal"));
}

QString buildArgoCdApplicationSyncUrl(const ConnectionProfile &profile,
                                      const QString &appName) {
    const QString base = buildDevopsBaseUrl(profile);
    const QString name = appName.trimmed();
    if (base.isEmpty() || name.isEmpty())
        return {};
    return base + QStringLiteral("/api/v1/applications/") + encodePathSegment(name) +
           QStringLiteral("/sync");
}

QString buildArgoCdResourceTreeUrl(const ConnectionProfile &profile,
                                   const QString &appName) {
    const QString base = buildDevopsBaseUrl(profile);
    const QString name = appName.trimmed();
    if (base.isEmpty() || name.isEmpty())
        return {};
    return base + QStringLiteral("/api/v1/applications/") + encodePathSegment(name) +
           QStringLiteral("/resource-tree");
}

QString buildKeycloakOidcDiscoveryUrl(const ConnectionProfile &profile,
                                      const QString &realm) {
    const QString base = buildDevopsBaseUrl(profile);
    if (base.isEmpty())
        return {};
    return base + QStringLiteral("/realms/") + encodePathSegment(resolveKeycloakRealm(profile, realm)) +
           QStringLiteral("/.well-known/openid-configuration");
}

QString buildKeycloakTokenUrl(const ConnectionProfile &profile,
                              const QString &authRealm) {
    const QString base = buildDevopsBaseUrl(profile);
    if (base.isEmpty())
        return {};
    const QString realm = authRealm.trimmed().isEmpty() ? QStringLiteral("master") : authRealm.trimmed();
    return base + QStringLiteral("/realms/") + encodePathSegment(realm) +
           QStringLiteral("/protocol/openid-connect/token");
}

QString buildKeycloakRealmsUrl(const ConnectionProfile &profile) {
    const QString base = buildDevopsBaseUrl(profile);
    return base.isEmpty() ? QString() : base + QStringLiteral("/admin/realms");
}

QString buildKeycloakClientsUrl(const ConnectionProfile &profile,
                                const QString &realm) {
    const QString base = buildDevopsBaseUrl(profile);
    if (base.isEmpty())
        return {};
    return base + QStringLiteral("/admin/realms/") +
           encodePathSegment(resolveKeycloakRealm(profile, realm)) +
           QStringLiteral("/clients");
}

QString buildKeycloakUsersUrl(const ConnectionProfile &profile,
                              const QString &realm,
                              const QString &search,
                              int maxResults) {
    const QString base = buildDevopsBaseUrl(profile);
    if (base.isEmpty())
        return {};
    QUrl url(base + QStringLiteral("/admin/realms/") +
             encodePathSegment(resolveKeycloakRealm(profile, realm)) +
             QStringLiteral("/users"));
    QUrlQuery query;
    const QString trimmedSearch = search.trimmed();
    if (!trimmedSearch.isEmpty())
        query.addQueryItem(QStringLiteral("search"), trimmedSearch);
    const int boundedMax = qBound(1, maxResults, kDevopsMaxItems);
    query.addQueryItem(QStringLiteral("max"), QString::number(boundedMax));
    url.setQuery(query);
    return url.toString(QUrl::FullyEncoded);
}

QString buildKeycloakRolesUrl(const ConnectionProfile &profile,
                              const QString &realm) {
    const QString base = buildDevopsBaseUrl(profile);
    if (base.isEmpty())
        return {};
    return base + QStringLiteral("/admin/realms/") +
           encodePathSegment(resolveKeycloakRealm(profile, realm)) +
           QStringLiteral("/roles");
}

QString parseArgoCdVersionJson(const QByteArray &json, QString *errorOut) {
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(json, &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) {
        if (errorOut) {
            *errorOut = quesail::trText(QStringLiteral("Argo CD 版本响应不是合法 JSON：%1"))
                            .arg(err.errorString());
        }
        return {};
    }
    const QJsonObject obj = doc.object();
    const QString version = obj.value(QStringLiteral("Version")).toString().trimmed();
    if (!version.isEmpty())
        return version;
    return obj.value(QStringLiteral("version")).toString().trimmed();
}

ArgoCdApplication parseArgoCdApplicationJson(const QByteArray &json, QString *errorOut) {
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(json, &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) {
        if (errorOut) {
            *errorOut = quesail::trText(QStringLiteral("Argo CD 应用响应不是合法 JSON：%1"))
                            .arg(err.errorString());
        }
        return {};
    }
    const QJsonObject obj = doc.object();
    if (obj.contains(QStringLiteral("error")) && !obj.contains(QStringLiteral("metadata"))) {
        if (errorOut) {
            const QString msg = extractJsonErrorMessage(json);
            *errorOut = msg.isEmpty() ? quesail::trText(QStringLiteral("Argo CD 接口返回错误")) : msg;
        }
        return {};
    }
    return parseArgoCdAppObject(obj);
}

QVector<ArgoCdApplication> parseArgoCdApplicationsJson(const QByteArray &json,
                                                       bool *truncatedOut,
                                                       QString *errorOut) {
    if (truncatedOut)
        *truncatedOut = false;
    QVector<ArgoCdApplication> out;
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(json, &err);
    if (err.error != QJsonParseError::NoError) {
        if (errorOut) {
            *errorOut = quesail::trText(QStringLiteral("Argo CD 应用列表不是合法 JSON：%1"))
                            .arg(err.errorString());
        }
        return out;
    }

    QJsonArray items;
    if (doc.isArray()) {
        items = doc.array();
    } else if (doc.isObject()) {
        const QJsonObject root = doc.object();
        if (root.contains(QStringLiteral("error")) && !root.contains(QStringLiteral("items"))) {
            if (errorOut) {
                const QString msg = extractJsonErrorMessage(json);
                *errorOut = msg.isEmpty() ? quesail::trText(QStringLiteral("Argo CD 接口返回错误")) : msg;
            }
            return out;
        }
        items = root.value(QStringLiteral("items")).toArray();
    } else {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("Argo CD 应用列表响应格式异常"));
        return out;
    }

    const int count = int(items.size());
    out.reserve(qMin(count, kDevopsMaxItems));
    for (int i = 0; i < count; ++i) {
        if (int(out.size()) >= kDevopsMaxItems) {
            if (truncatedOut)
                *truncatedOut = true;
            break;
        }
        const QJsonValue itemVal = items.at(i);
        if (!itemVal.isObject())
            continue;
        out.append(parseArgoCdAppObject(itemVal.toObject()));
    }
    return out;
}

QVector<ArgoCdResourceNode> parseArgoCdResourceTreeJson(const QByteArray &json,
                                                        bool *truncatedOut,
                                                        QString *errorOut) {
    if (truncatedOut)
        *truncatedOut = false;
    QVector<ArgoCdResourceNode> out;
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(json, &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) {
        if (errorOut) {
            *errorOut = quesail::trText(QStringLiteral("Argo CD 资源树响应不是合法 JSON：%1"))
                            .arg(err.errorString());
        }
        return out;
    }

    const QJsonObject root = doc.object();
    if (root.contains(QStringLiteral("error")) && !root.contains(QStringLiteral("nodes"))) {
        if (errorOut) {
            const QString msg = extractJsonErrorMessage(json);
            *errorOut = msg.isEmpty() ? quesail::trText(QStringLiteral("Argo CD 接口返回错误")) : msg;
        }
        return out;
    }

    const QJsonArray nodes = root.value(QStringLiteral("nodes")).toArray();
    const int count = int(nodes.size());
    out.reserve(qMin(count, kDevopsMaxItems));
    for (int i = 0; i < count; ++i) {
        if (int(out.size()) >= kDevopsMaxItems) {
            if (truncatedOut)
                *truncatedOut = true;
            break;
        }
        const QJsonObject obj = nodes.at(i).toObject();
        ArgoCdResourceNode node;
        node.group = obj.value(QStringLiteral("group")).toString();
        node.version = obj.value(QStringLiteral("version")).toString();
        node.kind = obj.value(QStringLiteral("kind")).toString();
        node.namespaceName = obj.value(QStringLiteral("namespace")).toString();
        node.name = obj.value(QStringLiteral("name")).toString();
        node.uid = obj.value(QStringLiteral("uid")).toString();
        node.createdAt = obj.value(QStringLiteral("createdAt")).toString();

        const QJsonObject health = obj.value(QStringLiteral("health")).toObject();
        node.healthStatus = health.value(QStringLiteral("status")).toString();
        node.healthMessage = health.value(QStringLiteral("message")).toString();

        const QJsonArray parents = obj.value(QStringLiteral("parentRefs")).toArray();
        QStringList parentParts;
        parentParts.reserve(int(parents.size()));
        for (int p = 0; p < int(parents.size()); ++p) {
            const QJsonObject ref = parents.at(p).toObject();
            const QString refKind = ref.value(QStringLiteral("kind")).toString();
            const QString refName = ref.value(QStringLiteral("name")).toString();
            if (!refKind.isEmpty() && !refName.isEmpty())
                parentParts.append(refKind + QLatin1Char('/') + refName);
            else if (!refName.isEmpty())
                parentParts.append(refName);
        }
        node.parentRefsSummary = parentParts.join(QStringLiteral(", "));
        out.append(std::move(node));
    }
    return out;
}

QString parseKeycloakAccessTokenJson(const QByteArray &json, QString *errorOut) {
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(json, &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) {
        if (errorOut) {
            *errorOut = quesail::trText(QStringLiteral("Keycloak 令牌响应不是合法 JSON：%1"))
                            .arg(err.errorString());
        }
        return {};
    }
    const QJsonObject obj = doc.object();
    const QString token = obj.value(QStringLiteral("access_token")).toString().trimmed();
    if (token.isEmpty()) {
        if (errorOut) {
            const QString msg = extractJsonErrorMessage(json);
            *errorOut = msg.isEmpty()
                            ? quesail::trText(QStringLiteral("Keycloak 响应中缺少 access_token"))
                            : msg;
        }
        return {};
    }
    return token;
}

KeycloakOidcDiscovery parseKeycloakOidcDiscoveryJson(const QByteArray &json, QString *errorOut) {
    KeycloakOidcDiscovery out;
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(json, &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) {
        out.error = quesail::trText(QStringLiteral("OIDC Discovery 响应不是合法 JSON：%1"))
                        .arg(err.errorString());
        if (errorOut)
            *errorOut = out.error;
        return out;
    }
    const QJsonObject obj = doc.object();
    if (obj.contains(QStringLiteral("error")) && !obj.contains(QStringLiteral("issuer"))) {
        out.error = extractJsonErrorMessage(json);
        if (out.error.isEmpty())
            out.error = quesail::trText(QStringLiteral("OIDC Discovery 接口返回错误"));
        if (errorOut)
            *errorOut = out.error;
        return out;
    }
    out.issuer = obj.value(QStringLiteral("issuer")).toString();
    out.authorizationEndpoint = obj.value(QStringLiteral("authorization_endpoint")).toString();
    out.tokenEndpoint = obj.value(QStringLiteral("token_endpoint")).toString();
    out.userinfoEndpoint = obj.value(QStringLiteral("userinfo_endpoint")).toString();
    out.jwksUri = obj.value(QStringLiteral("jwks_uri")).toString();
    out.endSessionEndpoint = obj.value(QStringLiteral("end_session_endpoint")).toString();
    out.rawJson = QJsonDocument(obj).toJson(QJsonDocument::Indented);
    out.ok = true;
    return out;
}

QVector<KeycloakRealmInfo> parseKeycloakRealmsJson(const QByteArray &json, QString *errorOut) {
    QVector<KeycloakRealmInfo> out;
    const QJsonArray arr = parseKeycloakArrayRoot(json, QStringLiteral("Keycloak Realms"), errorOut);
    const int count = int(arr.size());
    out.reserve(qMin(count, kDevopsMaxItems));
    for (int i = 0; i < count; ++i) {
        if (int(out.size()) >= kDevopsMaxItems)
            break;
        const QJsonObject obj = arr.at(i).toObject();
        KeycloakRealmInfo info;
        info.realm = obj.value(QStringLiteral("realm")).toString();
        info.displayName = obj.value(QStringLiteral("displayName")).toString();
        info.enabled = obj.value(QStringLiteral("enabled")).toBool(true);
        if (!info.realm.isEmpty())
            out.append(std::move(info));
    }
    return out;
}

QVector<KeycloakClientInfo> parseKeycloakClientsJson(const QByteArray &json,
                                                     bool *truncatedOut,
                                                     QString *errorOut) {
    if (truncatedOut)
        *truncatedOut = false;
    QVector<KeycloakClientInfo> out;
    const QJsonArray arr = parseKeycloakArrayRoot(json, QStringLiteral("Keycloak Clients"), errorOut);
    const int count = int(arr.size());
    out.reserve(qMin(count, kDevopsMaxItems));
    for (int i = 0; i < count; ++i) {
        if (int(out.size()) >= kDevopsMaxItems) {
            if (truncatedOut)
                *truncatedOut = true;
            break;
        }
        const QJsonObject obj = arr.at(i).toObject();
        KeycloakClientInfo info;
        info.id = obj.value(QStringLiteral("id")).toString();
        info.clientId = obj.value(QStringLiteral("clientId")).toString();
        info.name = obj.value(QStringLiteral("name")).toString();
        info.protocol = obj.value(QStringLiteral("protocol")).toString();
        info.enabled = obj.value(QStringLiteral("enabled")).toBool(true);
        info.publicClient = obj.value(QStringLiteral("publicClient")).toBool(false);
        info.rootUrl = obj.value(QStringLiteral("rootUrl")).toString();
        info.rawJson = QJsonDocument(obj).toJson(QJsonDocument::Compact);
        out.append(std::move(info));
    }
    return out;
}

QVector<KeycloakUserInfo> parseKeycloakUsersJson(const QByteArray &json,
                                                 bool *truncatedOut,
                                                 QString *errorOut) {
    if (truncatedOut)
        *truncatedOut = false;
    QVector<KeycloakUserInfo> out;
    const QJsonArray arr = parseKeycloakArrayRoot(json, QStringLiteral("Keycloak Users"), errorOut);
    const int count = int(arr.size());
    out.reserve(qMin(count, kDevopsMaxItems));
    for (int i = 0; i < count; ++i) {
        if (int(out.size()) >= kDevopsMaxItems) {
            if (truncatedOut)
                *truncatedOut = true;
            break;
        }
        const QJsonObject obj = arr.at(i).toObject();
        KeycloakUserInfo info;
        info.id = obj.value(QStringLiteral("id")).toString();
        info.username = obj.value(QStringLiteral("username")).toString();
        info.email = obj.value(QStringLiteral("email")).toString();
        info.firstName = obj.value(QStringLiteral("firstName")).toString();
        info.lastName = obj.value(QStringLiteral("lastName")).toString();
        info.enabled = obj.value(QStringLiteral("enabled")).toBool(true);
        info.emailVerified = obj.value(QStringLiteral("emailVerified")).toBool(false);
        info.createdTimestampMs = quesail::jsonInteger(obj.value(QStringLiteral("createdTimestamp")), 0);
        info.rawJson = QJsonDocument(obj).toJson(QJsonDocument::Compact);
        out.append(std::move(info));
    }
    return out;
}

QVector<KeycloakRoleInfo> parseKeycloakRolesJson(const QByteArray &json,
                                                 bool *truncatedOut,
                                                 QString *errorOut) {
    if (truncatedOut)
        *truncatedOut = false;
    QVector<KeycloakRoleInfo> out;
    const QJsonArray arr = parseKeycloakArrayRoot(json, QStringLiteral("Keycloak Roles"), errorOut);
    const int count = int(arr.size());
    out.reserve(qMin(count, kDevopsMaxItems));
    for (int i = 0; i < count; ++i) {
        if (int(out.size()) >= kDevopsMaxItems) {
            if (truncatedOut)
                *truncatedOut = true;
            break;
        }
        const QJsonObject obj = arr.at(i).toObject();
        KeycloakRoleInfo info;
        info.id = obj.value(QStringLiteral("id")).toString();
        info.name = obj.value(QStringLiteral("name")).toString();
        info.description = obj.value(QStringLiteral("description")).toString();
        info.composite = obj.value(QStringLiteral("composite")).toBool(false);
        info.clientRole = obj.value(QStringLiteral("clientRole")).toBool(false);
        info.rawJson = QJsonDocument(obj).toJson(QJsonDocument::Compact);
        out.append(std::move(info));
    }
    return out;
}

bool testDevopsPlatformConnection(const ConnectionProfile &profile,
                                  QString *summaryOut,
                                  QString *errorOut,
                                  int timeoutMs) {
    if (profile.driver == DatabaseKind::ArgoCd) {
        QString err;
        const QString version = fetchArgoCdVersion(profile, &err, timeoutMs);
        if (!err.isEmpty()) {
            if (errorOut)
                *errorOut = err;
            return false;
        }
        if (summaryOut) {
            *summaryOut = version.isEmpty()
                              ? quesail::trText(QStringLiteral("已连接 Argo CD"))
                              : quesail::trText(QStringLiteral("已连接 Argo CD（版本 %1）")).arg(version);
        }
        return true;
    }

    if (profile.driver == DatabaseKind::Keycloak) {
        const QString realm = resolveKeycloakRealm(profile);
        const KeycloakOidcDiscovery discovery = fetchKeycloakOidcDiscovery(profile, realm, timeoutMs);
        if (!discovery.ok) {
            if (errorOut)
                *errorOut = discovery.error;
            return false;
        }
        QString tokenErr;
        const QString token = exchangeKeycloakAccessToken(profile, &tokenErr, timeoutMs);
        if (!tokenErr.isEmpty()) {
            if (errorOut)
                *errorOut = tokenErr;
            return false;
        }
        if (!token.isEmpty()) {
            QString realmsErr;
            const QVector<KeycloakRealmInfo> realms = listKeycloakRealms(profile, token, &realmsErr, timeoutMs);
            if (!realmsErr.isEmpty()) {
                if (errorOut)
                    *errorOut = realmsErr;
                return false;
            }
            if (summaryOut) {
                *summaryOut = quesail::trText(QStringLiteral("已连接 Keycloak（Realm：%1，可见 %2 个 Realm）"))
                                  .arg(realm)
                                  .arg(int(realms.size()));
            }
            return true;
        }
        if (summaryOut) {
            *summaryOut = quesail::trText(QStringLiteral("已连接 Keycloak OIDC Discovery（Realm：%1）")).arg(realm);
        }
        return true;
    }

    if (errorOut)
        *errorOut = quesail::trText(QStringLiteral("不支持的 DevOps 平台类型"));
    return false;
}

QString fetchArgoCdVersion(const ConnectionProfile &profile,
                           QString *errorOut,
                           int timeoutMs) {
    const QString url = buildArgoCdVersionUrl(profile);
    const HttpResponse res = executeBoundedHttpRequest(
        url, "GET", profile.password, QByteArray(), QByteArray(),
        QStringList{profile.password}, timeoutMs);
    if (!res.ok) {
        if (errorOut)
            *errorOut = res.error;
        return {};
    }
    return parseArgoCdVersionJson(res.body, errorOut);
}

QVector<ArgoCdApplication> listArgoCdApplications(const ConnectionProfile &profile,
                                                  bool *truncatedOut,
                                                  QString *errorOut,
                                                  int timeoutMs) {
    const QString url = buildArgoCdApplicationsUrl(profile);
    const HttpResponse res = executeBoundedHttpRequest(
        url, "GET", profile.password, QByteArray(), QByteArray(),
        QStringList{profile.password}, timeoutMs);
    if (!res.ok) {
        if (errorOut)
            *errorOut = res.error;
        return {};
    }
    return parseArgoCdApplicationsJson(res.body, truncatedOut, errorOut);
}

QVector<ArgoCdResourceNode> fetchArgoCdResourceTree(const ConnectionProfile &profile,
                                                    const QString &appName,
                                                    bool *truncatedOut,
                                                    QString *errorOut,
                                                    int timeoutMs) {
    const QString url = buildArgoCdResourceTreeUrl(profile, appName);
    if (url.isEmpty()) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("应用名称不能为空"));
        return {};
    }
    const HttpResponse res = executeBoundedHttpRequest(
        url, "GET", profile.password, QByteArray(), QByteArray(),
        QStringList{profile.password}, timeoutMs);
    if (!res.ok) {
        if (errorOut)
            *errorOut = res.error;
        return {};
    }
    return parseArgoCdResourceTreeJson(res.body, truncatedOut, errorOut);
}

ArgoCdActionResult refreshArgoCdApplication(const ConnectionProfile &profile,
                                            const QString &appName,
                                            bool hardRefresh,
                                            int timeoutMs) {
    ArgoCdActionResult result;
    const QString url = buildArgoCdApplicationRefreshUrl(profile, appName, hardRefresh);
    if (url.isEmpty()) {
        result.error = quesail::trText(QStringLiteral("应用名称不能为空"));
        return result;
    }
    const HttpResponse res = executeBoundedHttpRequest(
        url, "GET", profile.password, QByteArray(), QByteArray(),
        QStringList{profile.password}, timeoutMs);
    if (!res.ok) {
        result.error = res.error;
        return result;
    }
    QString parseErr;
    const ArgoCdApplication app = parseArgoCdApplicationJson(res.body, &parseErr);
    if (!parseErr.isEmpty()) {
        result.error = parseErr;
        return result;
    }
    result.ok = true;
    result.syncStatus = app.syncStatus;
    result.healthStatus = app.healthStatus;
    result.operationPhase = app.operationPhase;
    result.message = app.message;
    result.rawJson = app.rawJson;
    return result;
}

ArgoCdActionResult syncArgoCdApplication(const ConnectionProfile &profile,
                                         const QString &appName,
                                         bool prune,
                                         bool dryRun,
                                         int timeoutMs) {
    ArgoCdActionResult result;
    const QString url = buildArgoCdApplicationSyncUrl(profile, appName);
    if (url.isEmpty()) {
        result.error = quesail::trText(QStringLiteral("应用名称不能为空"));
        return result;
    }
    QJsonObject body;
    body.insert(QStringLiteral("prune"), prune);
    body.insert(QStringLiteral("dryRun"), dryRun);
    const QByteArray payload = QJsonDocument(body).toJson(QJsonDocument::Compact);

    const HttpResponse res = executeBoundedHttpRequest(
        url, "POST", profile.password, QByteArrayLiteral("application/json"), payload,
        QStringList{profile.password}, timeoutMs);
    if (!res.ok) {
        result.error = res.error;
        return result;
    }
    if (!res.body.trimmed().isEmpty()) {
        QString parseErr;
        const ArgoCdApplication app = parseArgoCdApplicationJson(res.body, &parseErr);
        if (parseErr.isEmpty()) {
            result.syncStatus = app.syncStatus;
            result.healthStatus = app.healthStatus;
            result.operationPhase = app.operationPhase;
            result.message = app.message;
            result.rawJson = app.rawJson;
        } else {
            result.rawJson = res.body;
        }
    }
    result.ok = true;
    return result;
}

QString exchangeKeycloakAccessToken(const ConnectionProfile &profile,
                                    QString *errorOut,
                                    int timeoutMs) {
    const QString user = profile.user.trimmed();
    // Bearer token mode when username is empty
    if (user.isEmpty())
        return profile.password;

    const QString tokenUrl = buildKeycloakTokenUrl(profile, QStringLiteral("master"));
    QVector<QPair<QString, QString>> form;
    form.append(qMakePair(QStringLiteral("grant_type"), QStringLiteral("password")));
    form.append(qMakePair(QStringLiteral("client_id"), QStringLiteral("admin-cli")));
    form.append(qMakePair(QStringLiteral("username"), user));
    form.append(qMakePair(QStringLiteral("password"), profile.password));
    const QByteArray payload = encodeFormUrlEncoded(form);

    const HttpResponse res = executeBoundedHttpRequest(
        tokenUrl, "POST", QString(),
        QByteArrayLiteral("application/x-www-form-urlencoded"),
        payload, QStringList{profile.password}, timeoutMs);
    if (!res.ok) {
        if (errorOut)
            *errorOut = redactDevopsSecret(res.error, profile.password);
        return {};
    }
    QString parseErr;
    const QString token = parseKeycloakAccessTokenJson(res.body, &parseErr);
    if (token.isEmpty() && errorOut)
        *errorOut = redactDevopsSecret(parseErr, profile.password);
    return token;
}

KeycloakOidcDiscovery fetchKeycloakOidcDiscovery(const ConnectionProfile &profile,
                                                 const QString &realm,
                                                 int timeoutMs) {
    const QString url = buildKeycloakOidcDiscoveryUrl(profile, realm);
    const HttpResponse res = executeBoundedHttpRequest(
        url, "GET", QString(), QByteArray(), QByteArray(),
        QStringList{profile.password}, timeoutMs);
    if (!res.ok) {
        KeycloakOidcDiscovery out;
        out.error = res.error;
        return out;
    }
    return parseKeycloakOidcDiscoveryJson(res.body, nullptr);
}

QVector<KeycloakRealmInfo> listKeycloakRealms(const ConnectionProfile &profile,
                                              const QString &bearerToken,
                                              QString *errorOut,
                                              int timeoutMs) {
    QString tokenErr;
    const QString token = resolveKeycloakBearer(profile, bearerToken, &tokenErr, timeoutMs);
    if (!tokenErr.isEmpty()) {
        if (errorOut)
            *errorOut = tokenErr;
        return {};
    }
    const QString url = buildKeycloakRealmsUrl(profile);
    const HttpResponse res = executeBoundedHttpRequest(
        url, "GET", token, QByteArray(), QByteArray(),
        QStringList{profile.password, token}, timeoutMs);
    if (!res.ok) {
        if (errorOut)
            *errorOut = res.error;
        return {};
    }
    return parseKeycloakRealmsJson(res.body, errorOut);
}

QVector<KeycloakClientInfo> listKeycloakClients(const ConnectionProfile &profile,
                                                const QString &realm,
                                                const QString &bearerToken,
                                                bool *truncatedOut,
                                                QString *errorOut,
                                                int timeoutMs) {
    QString tokenErr;
    const QString token = resolveKeycloakBearer(profile, bearerToken, &tokenErr, timeoutMs);
    if (!tokenErr.isEmpty()) {
        if (errorOut)
            *errorOut = tokenErr;
        return {};
    }
    const QString url = buildKeycloakClientsUrl(profile, realm);
    const HttpResponse res = executeBoundedHttpRequest(
        url, "GET", token, QByteArray(), QByteArray(),
        QStringList{profile.password, token}, timeoutMs);
    if (!res.ok) {
        if (errorOut)
            *errorOut = res.error;
        return {};
    }
    return parseKeycloakClientsJson(res.body, truncatedOut, errorOut);
}

QVector<KeycloakUserInfo> listKeycloakUsers(const ConnectionProfile &profile,
                                            const QString &realm,
                                            const QString &search,
                                            const QString &bearerToken,
                                            bool *truncatedOut,
                                            QString *errorOut,
                                            int timeoutMs) {
    QString tokenErr;
    const QString token = resolveKeycloakBearer(profile, bearerToken, &tokenErr, timeoutMs);
    if (!tokenErr.isEmpty()) {
        if (errorOut)
            *errorOut = tokenErr;
        return {};
    }
    const QString url = buildKeycloakUsersUrl(profile, realm, search);
    const HttpResponse res = executeBoundedHttpRequest(
        url, "GET", token, QByteArray(), QByteArray(),
        QStringList{profile.password, token}, timeoutMs);
    if (!res.ok) {
        if (errorOut)
            *errorOut = res.error;
        return {};
    }
    return parseKeycloakUsersJson(res.body, truncatedOut, errorOut);
}

QVector<KeycloakRoleInfo> listKeycloakRoles(const ConnectionProfile &profile,
                                            const QString &realm,
                                            const QString &bearerToken,
                                            bool *truncatedOut,
                                            QString *errorOut,
                                            int timeoutMs) {
    QString tokenErr;
    const QString token = resolveKeycloakBearer(profile, bearerToken, &tokenErr, timeoutMs);
    if (!tokenErr.isEmpty()) {
        if (errorOut)
            *errorOut = tokenErr;
        return {};
    }
    const QString url = buildKeycloakRolesUrl(profile, realm);
    const HttpResponse res = executeBoundedHttpRequest(
        url, "GET", token, QByteArray(), QByteArray(),
        QStringList{profile.password, token}, timeoutMs);
    if (!res.ok) {
        if (errorOut)
            *errorOut = res.error;
        return {};
    }
    return parseKeycloakRolesJson(res.body, truncatedOut, errorOut);
}

} // namespace quesail
