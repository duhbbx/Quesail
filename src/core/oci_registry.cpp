// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/oci_registry.hpp"

#include "quesail/i18n.hpp"
#include "quesail/json_integer.hpp"

#include <QEventLoop>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QSet>
#include <QTimer>
#include <QUrl>
#include <QUrlQuery>
#ifndef QT_NO_SSL
#include <QSslCertificate>
#include <QSslConfiguration>
#include <QSslKey>
#include <QSslSocket>
#endif
#include <algorithm>
#include <memory>

namespace quesail {
namespace {

constexpr qint64 kMaxOciResponseBytes = 8 * 1024 * 1024;
constexpr int kDefaultOciTimeoutMs = 15000;
constexpr int kMinCatalogLimit = 1;
constexpr int kMaxCatalogLimit = 10000;

struct OciHttpResponse {
    bool transportOk = false;
    bool timedOut = false;
    bool tooLarge = false;
    int statusCode = 0;
    QByteArray body;
    QByteArray wwwAuthenticate;
    QByteArray dockerContentDigest;
    QByteArray apiVersion;
    QString error;
};

QString stripTrailingV2AndSlashes(QString path) {
    while (path.endsWith(QLatin1Char('/'))) {
        path.chop(1);
    }
    if (path.endsWith(QLatin1String("/v2"), Qt::CaseInsensitive)) {
        path.chop(3);
        while (path.endsWith(QLatin1Char('/'))) {
            path.chop(1);
        }
    }
    return path;
}

QUrl parseRegistryEndpointUrl(const ConnectionProfile &profile, bool useTransportOverride) {
    QString raw = profile.host.trimmed();
    if (raw.isEmpty()) {
        raw = QStringLiteral("localhost");
    }

    const bool hasScheme = raw.startsWith(QLatin1String("http://"), Qt::CaseInsensitive) ||
                           raw.startsWith(QLatin1String("https://"), Qt::CaseInsensitive);
    QUrl url;
    if (hasScheme) {
        url = QUrl(raw);
    } else {
        const QString defaultScheme = profile.tls ? QStringLiteral("https") : QStringLiteral("http");
        QString candidate = raw;
        if (!candidate.startsWith(QLatin1Char('[')) &&
            candidate.count(QLatin1Char(':')) > 1 &&
            !candidate.contains(QLatin1Char('/'))) {
            candidate = QLatin1Char('[') + candidate + QLatin1Char(']');
        }
        url = QUrl(defaultScheme + QStringLiteral("://") + candidate);
    }

    const QString scheme = url.scheme().isEmpty()
                               ? (profile.tls ? QStringLiteral("https") : QStringLiteral("http"))
                               : url.scheme().toLower();
    url.setScheme(scheme);

    if (url.port() <= 0 && profile.port > 0) {
        url.setPort(profile.port);
    }

    if (useTransportOverride) {
        const QString transportHost = profile.transportHost.trimmed();
        if (!transportHost.isEmpty()) {
            url.setHost(transportHost);
            if (profile.transportPort > 0) {
                url.setPort(profile.transportPort);
            }
        }
    }

    const bool isDefaultPort = (scheme == QLatin1String("https") && url.port() == 443) ||
                               (scheme == QLatin1String("http") && url.port() == 80);
    if (isDefaultPort) {
        url.setPort(-1);
    }

    const QString cleanedPath = stripTrailingV2AndSlashes(url.path());
    url.setPath(cleanedPath);
    url.setQuery(QString());
    url.setFragment(QString());
    return url;
}

QString normalizeRepoName(const QString &repo) {
    QString clean = repo.trimmed();
    while (clean.startsWith(QLatin1Char('/'))) {
        clean.remove(0, 1);
    }
    while (clean.endsWith(QLatin1Char('/'))) {
        clean.chop(1);
    }
    return clean;
}

QString encodeRepoPath(const QString &repo) {
    const QString clean = normalizeRepoName(repo);
    const QStringList segments = clean.split(QLatin1Char('/'), Qt::SkipEmptyParts);
    QStringList encoded;
    encoded.reserve(int(segments.size()));
    for (int i = 0; i < int(segments.size()); ++i) {
        encoded.append(QString::fromUtf8(QUrl::toPercentEncoding(segments.at(i))));
    }
    return encoded.join(QLatin1Char('/'));
}

QString encodeManifestReference(const QString &reference) {
    return QString::fromUtf8(QUrl::toPercentEncoding(reference.trimmed(), QByteArrayLiteral(":")));
}

QString formatBoundedPrettyJson(const QByteArray &rawBytes, int maxPrettyBytes) {
    QByteArray output = rawBytes;
    const int limit = maxPrettyBytes > 0 ? maxPrettyBytes : 256 * 1024;
    if (int(output.size()) <= limit) {
        return QString::fromUtf8(output);
    }
    int cut = limit;
    while (cut > 0 && (static_cast<unsigned char>(output.at(cut)) & 0xC0) == 0x80) {
        --cut;
    }
    QString truncated = QString::fromUtf8(output.left(cut));
    truncated += QLatin1Char('\n');
    truncated += trText(QStringLiteral("/* 内容超过 %1 字节已截断 */")).arg(limit);
    return truncated;
}

bool isBearerSchemeAt(const QByteArray &text, int pos) {
    if (pos + 6 > int(text.size())) {
        return false;
    }
    const QByteArray word = text.mid(pos, 6).toLower();
    if (word != QByteArrayLiteral("bearer")) {
        return false;
    }
    if (pos > 0) {
        const char prev = text.at(pos - 1);
        if (prev != ' ' && prev != '\t' && prev != ',') {
            return false;
        }
    }
    const int after = pos + 6;
    if (after < int(text.size())) {
        const char next = text.at(after);
        return next == ' ' || next == '\t';
    }
    return false;
}

void skipSpaces(const QByteArray &text, int &pos) {
    while (pos < int(text.size()) && (text.at(pos) == ' ' || text.at(pos) == '\t')) {
        ++pos;
    }
}

QByteArray readChallengeParamValue(const QByteArray &text, int &pos) {
    skipSpaces(text, pos);
    if (pos >= int(text.size())) {
        return {};
    }
    if (text.at(pos) == '"') {
        ++pos;
        QByteArray out;
        while (pos < int(text.size())) {
            const char c = text.at(pos++);
            if (c == '\\' && pos < int(text.size())) {
                out.append(text.at(pos++));
            } else if (c == '"') {
                break;
            } else {
                out.append(c);
            }
        }
        return out;
    }
    const int start = pos;
    while (pos < int(text.size()) && text.at(pos) != ',' && text.at(pos) != ' ' && text.at(pos) != '\t') {
        ++pos;
    }
    return text.mid(start, pos - start);
}

QStringList sortedUniqueStrings(const QJsonArray &array) {
    QSet<QString> seen;
    QStringList result;
    result.reserve(int(array.size()));
    for (int i = 0; i < int(array.size()); ++i) {
        const QString item = array.at(i).toString().trimmed();
        if (!item.isEmpty() && !seen.contains(item)) {
            seen.insert(item);
            result.append(item);
        }
    }
    result.sort();
    return result;
}

QByteArray basicAuthHeader(const QString &user, const QString &password) {
    const QByteArray raw = user.toUtf8() + ':' + password.toUtf8();
    return QByteArrayLiteral("Basic ") + raw.toBase64();
}

bool hasCredentials(const ConnectionProfile &profile) {
    return !profile.user.isEmpty() || !profile.password.isEmpty();
}

void applySslConfig(QNetworkRequest &request, const ConnectionProfile &profile) {
#ifndef QT_NO_SSL
    if (request.url().scheme().toLower() != QLatin1String("https")) {
        return;
    }
    QSslConfiguration ssl = request.sslConfiguration();
    if (profile.ssl.verification == SslVerification::Encryption) {
        ssl.setPeerVerifyMode(QSslSocket::VerifyNone);
    } else {
        ssl.setPeerVerifyMode(QSslSocket::VerifyPeer);
    }
    const QString caFile = profile.ssl.caFile.trimmed();
    if (!caFile.isEmpty()) {
        const QList<QSslCertificate> certs = QSslCertificate::fromPath(caFile);
        if (!certs.isEmpty()) {
            ssl.setCaCertificates(certs);
        }
    }
    const QString certFile = profile.ssl.certificateFile.trimmed();
    const QString keyFile = profile.ssl.keyFile.trimmed();
    if (!certFile.isEmpty() && !keyFile.isEmpty()) {
        QFile cf(certFile);
        QFile kf(keyFile);
        if (cf.open(QIODevice::ReadOnly) && kf.open(QIODevice::ReadOnly)) {
            const QSslCertificate clientCert(&cf);
            const QSslKey clientKey(&kf, QSsl::Rsa);
            if (!clientCert.isNull() && !clientKey.isNull()) {
                ssl.setLocalCertificate(clientCert);
                ssl.setPrivateKey(clientKey);
            }
        }
    }
    request.setSslConfiguration(ssl);
#else
    Q_UNUSED(request);
    Q_UNUSED(profile);
#endif
}

QByteArray findHeaderCaseInsensitive(const QNetworkReply *reply,
                                     const QByteArray &nameLower,
                                     bool joinMultiple = false) {
    if (!reply) {
        return {};
    }
    const auto pairs = reply->rawHeaderPairs();
    QByteArray combined;
    for (int i = 0; i < int(pairs.size()); ++i) {
        if (pairs.at(i).first.toLower() == nameLower) {
            if (!joinMultiple) {
                return pairs.at(i).second;
            }
            if (!combined.isEmpty()) {
                combined.append(", ");
            }
            combined.append(pairs.at(i).second);
        }
    }
    return combined;
}

OciHttpResponse executeRawRequest(const QString &method,
                                  const QUrl &url,
                                  const ConnectionProfile &profile,
                                  const QByteArray &authHeader,
                                  const QByteArray &acceptHeader,
                                  int timeoutMs) {
    OciHttpResponse out;
    if (!url.isValid()) {
        out.error = trText(QStringLiteral("无效的 Registry URL：%1")).arg(url.toString());
        return out;
    }

    QNetworkAccessManager manager;
    QNetworkRequest request(url);
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                         QNetworkRequest::NoLessSafeRedirectPolicy);
    request.setRawHeader(QByteArrayLiteral("User-Agent"), QByteArrayLiteral("Quesail-OCI/1.0"));
    if (!acceptHeader.isEmpty()) {
        request.setRawHeader(QByteArrayLiteral("Accept"), acceptHeader);
    }
    if (!authHeader.isEmpty()) {
        request.setRawHeader(QByteArrayLiteral("Authorization"), authHeader);
    }
    applySslConfig(request, profile);

    QNetworkReply *reply = nullptr;
    if (method == QLatin1String("DELETE")) {
        reply = manager.deleteResource(request);
    } else if (method == QLatin1String("HEAD")) {
        reply = manager.head(request);
    } else {
        reply = manager.get(request);
    }

    QEventLoop loop;
    QTimer timer;
    timer.setSingleShot(true);

    auto appendBounded = [&out, reply, &loop]() {
        if (!reply || out.tooLarge) {
            return;
        }
        const qint64 available = reply->bytesAvailable();
        if (available <= 0) {
            return;
        }
        if (qint64(out.body.size()) + available > kMaxOciResponseBytes) {
            out.tooLarge = true;
            reply->abort();
            loop.quit();
            return;
        }
        out.body.append(reply->readAll());
    };

    QObject::connect(reply, &QNetworkReply::readyRead, &loop, appendBounded);
    QObject::connect(reply, &QNetworkReply::finished, &loop, [&loop, appendBounded]() {
        appendBounded();
        loop.quit();
    });
    QObject::connect(&timer, &QTimer::timeout, &loop, [&out, reply, &loop]() {
        out.timedOut = true;
        if (reply) {
            reply->abort();
        }
        loop.quit();
    });

    const int effectiveTimeout = timeoutMs > 0 ? timeoutMs : kDefaultOciTimeoutMs;
    timer.start(effectiveTimeout);
    loop.exec();
    timer.stop();

    out.statusCode = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    out.wwwAuthenticate =
        findHeaderCaseInsensitive(reply, QByteArrayLiteral("www-authenticate"), true);
    out.dockerContentDigest =
        findHeaderCaseInsensitive(reply, QByteArrayLiteral("docker-content-digest"));
    out.apiVersion =
        findHeaderCaseInsensitive(reply, QByteArrayLiteral("docker-distribution-api-version"));

    const QNetworkReply::NetworkError netErr = reply->error();
    const QString netErrStr = reply->errorString();
    reply->deleteLater();

    if (out.tooLarge) {
        out.error = trText(QStringLiteral("响应超过大小上限（%1 MB）")).arg(kMaxOciResponseBytes / (1024 * 1024));
        return out;
    }
    if (out.timedOut) {
        out.error = trText(QStringLiteral("请求超时（%1 毫秒）")).arg(effectiveTimeout);
        return out;
    }
    if (out.statusCode > 0) {
        out.transportOk = true;
        return out;
    }
    if (netErr != QNetworkReply::NoError) {
        out.error = netErrStr.isEmpty() ? trText(QStringLiteral("网络请求失败")) : netErrStr;
        return out;
    }
    out.error = trText(QStringLiteral("未收到有效的 HTTP 响应"));
    return out;
}

QString exchangeBearerToken(const WwwAuthBearerChallenge &challenge,
                            const ConnectionProfile &profile,
                            const QString &fallbackScope,
                            int timeoutMs,
                            QString *errorOut) {
    QUrl tokenUrl(challenge.realm.trimmed());
    const QString scheme = tokenUrl.scheme().toLower();
    if (!tokenUrl.isValid() || (scheme != QLatin1String("http") && scheme != QLatin1String("https"))) {
        if (errorOut) {
            *errorOut = trText(QStringLiteral("无效的认证令牌地址"));
        }
        return {};
    }

    QUrlQuery query(tokenUrl);
    if (!challenge.service.isEmpty() && !query.hasQueryItem(QStringLiteral("service"))) {
        query.addQueryItem(QStringLiteral("service"), challenge.service);
    }
    const QString scope = challenge.scope.isEmpty() ? fallbackScope : challenge.scope;
    if (!scope.isEmpty() && !query.hasQueryItem(QStringLiteral("scope"))) {
        query.addQueryItem(QStringLiteral("scope"), scope);
    }
    tokenUrl.setQuery(query);

    QByteArray authHeader;
    if (hasCredentials(profile)) {
        authHeader = basicAuthHeader(profile.user, profile.password);
    }

    const OciHttpResponse tokenResp = executeRawRequest(
        QStringLiteral("GET"), tokenUrl, profile, authHeader,
        QByteArrayLiteral("application/json"), timeoutMs);
    if (!tokenResp.transportOk) {
        if (errorOut) {
            *errorOut = trText(QStringLiteral("获取认证令牌失败：%1")).arg(tokenResp.error);
        }
        return {};
    }
    if (tokenResp.statusCode < 200 || tokenResp.statusCode >= 300) {
        if (errorOut) {
            *errorOut = trText(QStringLiteral("认证服务返回 HTTP %1")).arg(tokenResp.statusCode);
        }
        return {};
    }

    QJsonParseError parseError;
    const QJsonDocument doc = QJsonDocument::fromJson(tokenResp.body, &parseError);
    if (parseError.error != QJsonParseError::NoError || !doc.isObject()) {
        if (errorOut) {
            *errorOut = trText(QStringLiteral("认证服务返回无效 JSON"));
        }
        return {};
    }
    const QJsonObject obj = doc.object();
    QString token = obj.value(QStringLiteral("token")).toString().trimmed();
    if (token.isEmpty()) {
        token = obj.value(QStringLiteral("access_token")).toString().trimmed();
    }
    if (token.isEmpty() && errorOut) {
        *errorOut = trText(QStringLiteral("认证响应缺少 token 字段"));
    }
    return token;
}

OciHttpResponse executeOciRequest(const QString &method,
                                  const QUrl &url,
                                  const ConnectionProfile &profile,
                                  const QString &fallbackScope,
                                  const QByteArray &acceptHeader,
                                  int timeoutMs) {
    OciHttpResponse resp = executeRawRequest(method, url, profile, {}, acceptHeader, timeoutMs);
    if (!resp.transportOk || resp.statusCode != 401) {
        return resp;
    }

    const auto bearer = parseWwwAuthenticateBearer(resp.wwwAuthenticate);
    if (bearer.has_value()) {
        QString tokenError;
        const QString token = exchangeBearerToken(*bearer, profile, fallbackScope, timeoutMs, &tokenError);
        if (token.isEmpty()) {
            resp.error = tokenError.isEmpty()
                             ? trText(QStringLiteral("Registry 认证失败（HTTP 401）"))
                             : tokenError;
            return resp;
        }
        const QByteArray bearerHeader = QByteArrayLiteral("Bearer ") + token.toUtf8();
        return executeRawRequest(method, url, profile, bearerHeader, acceptHeader, timeoutMs);
    }

    if (hasCredentials(profile) &&
        resp.wwwAuthenticate.toLower().contains(QByteArrayLiteral("basic"))) {
        const QByteArray authHeader = basicAuthHeader(profile.user, profile.password);
        return executeRawRequest(method, url, profile, authHeader, acceptHeader, timeoutMs);
    }

    return resp;
}

QString formatHttpFailure(const OciHttpResponse &resp) {
    if (!resp.error.isEmpty()) {
        return resp.error;
    }
    if (resp.statusCode == 401) {
        return trText(QStringLiteral("认证失败（HTTP 401），请检查用户名或密码"));
    }
    if (resp.statusCode == 403) {
        return trText(QStringLiteral("权限不足（HTTP 403）"));
    }
    if (resp.statusCode == 404) {
        return trText(QStringLiteral("资源不存在（HTTP 404）"));
    }
    if (resp.statusCode == 405) {
        return trText(QStringLiteral("Registry 不允许此操作（HTTP 405），请确认已启用 delete（REGISTRY_STORAGE_DELETE_ENABLED=true）"));
    }
    return trText(QStringLiteral("Registry 返回 HTTP %1")).arg(resp.statusCode);
}

QByteArray manifestAcceptHeader() {
    return QByteArrayLiteral(
        "application/vnd.oci.image.index.v1+json, "
        "application/vnd.docker.distribution.manifest.list.v2+json, "
        "application/vnd.oci.image.manifest.v1+json, "
        "application/vnd.docker.distribution.manifest.v2+json, "
        "application/json");
}

} // namespace

QString buildOciRegistryBaseUrl(const ConnectionProfile &profile) {
    return parseRegistryEndpointUrl(profile, true).toString(QUrl::RemoveQuery | QUrl::RemoveFragment);
}

std::optional<WwwAuthBearerChallenge> parseWwwAuthenticateBearer(const QByteArray &headerValue) {
    int schemePos = -1;
    for (int i = 0; i < int(headerValue.size()); ++i) {
        if (isBearerSchemeAt(headerValue, i)) {
            schemePos = i;
            break;
        }
    }
    if (schemePos < 0) {
        return std::nullopt;
    }

    WwwAuthBearerChallenge challenge;
    int pos = schemePos + 6;
    while (pos < int(headerValue.size())) {
        skipSpaces(headerValue, pos);
        if (pos >= int(headerValue.size())) {
            break;
        }
        if (headerValue.at(pos) == ',') {
            ++pos;
            continue;
        }

        const int keyStart = pos;
        while (pos < int(headerValue.size()) &&
               headerValue.at(pos) != '=' &&
               headerValue.at(pos) != ',' &&
               headerValue.at(pos) != ' ' &&
               headerValue.at(pos) != '\t') {
            ++pos;
        }
        const QByteArray key = headerValue.mid(keyStart, pos - keyStart).toLower();
        skipSpaces(headerValue, pos);
        if (pos >= int(headerValue.size()) || headerValue.at(pos) != '=') {
            // Next challenge scheme reached (e.g. "Basic realm=...")
            break;
        }
        ++pos;
        const QString val = QString::fromUtf8(readChallengeParamValue(headerValue, pos));
        if (key == QByteArrayLiteral("realm")) {
            challenge.realm = val.trimmed();
        } else if (key == QByteArrayLiteral("service")) {
            challenge.service = val;
        } else if (key == QByteArrayLiteral("scope")) {
            challenge.scope = val;
        }
    }

    if (challenge.realm.isEmpty()) {
        return std::nullopt;
    }
    return challenge;
}

QStringList parseOciCatalogJson(const QByteArray &json) {
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(json, &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) {
        return {};
    }
    const QJsonValue reposVal = doc.object().value(QStringLiteral("repositories"));
    if (!reposVal.isArray()) {
        return {};
    }
    return sortedUniqueStrings(reposVal.toArray());
}

QStringList parseOciTagsJson(const QByteArray &json) {
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(json, &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) {
        return {};
    }
    const QJsonValue tagsVal = doc.object().value(QStringLiteral("tags"));
    if (!tagsVal.isArray()) {
        return {};
    }
    return sortedUniqueStrings(tagsVal.toArray());
}

OciManifestSummary parseOciManifestJson(const QByteArray &json,
                                        const QString &digestHeader,
                                        int maxPrettyBytes) {
    OciManifestSummary summary;
    summary.digest = digestHeader.trimmed();

    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(json, &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) {
        summary.prettyJson = formatBoundedPrettyJson(json, maxPrettyBytes);
        return summary;
    }

    const QJsonObject obj = doc.object();
    summary.mediaType = obj.value(QStringLiteral("mediaType")).toString().trimmed();
    const QJsonObject configObj = obj.value(QStringLiteral("config")).toObject();
    summary.configDigest = configObj.value(QStringLiteral("digest")).toString().trimmed();

    const bool hasManifestsArray = obj.value(QStringLiteral("manifests")).isArray();
    const bool isIndexMediaType =
        summary.mediaType == QLatin1String("application/vnd.oci.image.index.v1+json") ||
        summary.mediaType == QLatin1String("application/vnd.docker.distribution.manifest.list.v2+json");

    if (isIndexMediaType || hasManifestsArray) {
        summary.isIndex = true;
        const QJsonArray manifests = obj.value(QStringLiteral("manifests")).toArray();
        summary.platforms.reserve(int(manifests.size()));
        for (int i = 0; i < int(manifests.size()); ++i) {
            const QJsonObject entry = manifests.at(i).toObject();
            const QJsonObject platformObj = entry.value(QStringLiteral("platform")).toObject();
            OciPlatformInfo info;
            info.os = platformObj.value(QStringLiteral("os")).toString().trimmed();
            info.architecture = platformObj.value(QStringLiteral("architecture")).toString().trimmed();
            info.variant = platformObj.value(QStringLiteral("variant")).toString().trimmed();
            info.digest = entry.value(QStringLiteral("digest")).toString().trimmed();
            info.sizeBytes = std::max<qint64>(0, quesail::jsonInteger(entry.value(QStringLiteral("size")), 0));
            summary.totalSizeBytes += info.sizeBytes;
            summary.platforms.append(info);
        }
    } else {
        summary.isIndex = false;
        const QJsonArray layers = obj.value(QStringLiteral("layers")).toArray();
        summary.layers.reserve(int(layers.size()));
        for (int i = 0; i < int(layers.size()); ++i) {
            const QJsonObject entry = layers.at(i).toObject();
            OciLayerInfo layer;
            layer.digest = entry.value(QStringLiteral("digest")).toString().trimmed();
            layer.mediaType = entry.value(QStringLiteral("mediaType")).toString().trimmed();
            layer.sizeBytes = std::max<qint64>(0, quesail::jsonInteger(entry.value(QStringLiteral("size")), 0));
            summary.totalSizeBytes += layer.sizeBytes;
            summary.layers.append(layer);
        }
    }

    const QByteArray prettyBytes = doc.toJson(QJsonDocument::Indented);
    summary.prettyJson = formatBoundedPrettyJson(prettyBytes, maxPrettyBytes);
    return summary;
}

QString buildDockerPullCommand(const ConnectionProfile &profile,
                               const QString &repo,
                               const QString &tag) {
    const QUrl url = parseRegistryEndpointUrl(profile, false);
    QString registryRef = url.authority(QUrl::FullyEncoded);
    const QString path = url.path();
    if (!path.isEmpty() && path != QLatin1String("/")) {
        registryRef += path;
    }

    const QString cleanRepo = normalizeRepoName(repo);
    const QString cleanTag = tag.trimmed();
    QString suffix;
    if (!cleanTag.isEmpty()) {
        const bool isDigest = cleanTag.startsWith(QLatin1String("sha256:"), Qt::CaseInsensitive) ||
                              cleanTag.startsWith(QLatin1String("sha512:"), Qt::CaseInsensitive);
        suffix = (isDigest ? QStringLiteral("@") : QStringLiteral(":")) + cleanTag;
    }
    return QStringLiteral("docker pull %1/%2%3").arg(registryRef, cleanRepo, suffix);
}

bool testOciRegistryConnection(const ConnectionProfile &profile,
                               QString *infoOut,
                               QString *errorOut,
                               int timeoutMs) {
    const QUrl url(buildOciRegistryBaseUrl(profile) + QStringLiteral("/v2/"));
    const OciHttpResponse resp = executeOciRequest(
        QStringLiteral("GET"), url, profile, QString(),
        QByteArrayLiteral("application/json"), timeoutMs);
    if (!resp.transportOk) {
        if (errorOut) {
            *errorOut = resp.error;
        }
        return false;
    }
    if (resp.statusCode != 200) {
        if (errorOut) {
            *errorOut = formatHttpFailure(resp);
        }
        return false;
    }
    if (infoOut) {
        const QString apiVer = QString::fromUtf8(resp.apiVersion).trimmed();
        *infoOut = apiVer.isEmpty()
                       ? trText(QStringLiteral("已连接 OCI / Docker Registry"))
                       : trText(QStringLiteral("已连接（API：%1）")).arg(apiVer);
    }
    return true;
}

QStringList listOciRepositories(const ConnectionProfile &profile,
                                int maxRepos,
                                QString *errorOut) {
    const int boundedMax = std::clamp(maxRepos, kMinCatalogLimit, kMaxCatalogLimit);
    QUrl url(buildOciRegistryBaseUrl(profile) + QStringLiteral("/v2/_catalog"));
    QUrlQuery query;
    query.addQueryItem(QStringLiteral("n"), QString::number(boundedMax));
    url.setQuery(query);

    const OciHttpResponse resp = executeOciRequest(
        QStringLiteral("GET"), url, profile, QStringLiteral("registry:catalog:*"),
        QByteArrayLiteral("application/json"), kDefaultOciTimeoutMs);
    if (!resp.transportOk || resp.statusCode != 200) {
        if (errorOut) {
            *errorOut = formatHttpFailure(resp);
        }
        return {};
    }

    QStringList repos = parseOciCatalogJson(resp.body);
    if (int(repos.size()) > boundedMax) {
        repos = repos.mid(0, boundedMax);
    }
    return repos;
}

QStringList listOciTags(const ConnectionProfile &profile,
                        const QString &repo,
                        QString *errorOut) {
    const QString cleanRepo = normalizeRepoName(repo);
    if (cleanRepo.isEmpty()) {
        if (errorOut) {
            *errorOut = trText(QStringLiteral("仓库名称不能为空"));
        }
        return {};
    }
    const QUrl url(buildOciRegistryBaseUrl(profile) + QStringLiteral("/v2/") +
                   encodeRepoPath(cleanRepo) + QStringLiteral("/tags/list"));
    const QString scope = QStringLiteral("repository:%1:pull").arg(cleanRepo);
    const OciHttpResponse resp = executeOciRequest(
        QStringLiteral("GET"), url, profile, scope,
        QByteArrayLiteral("application/json"), kDefaultOciTimeoutMs);
    if (!resp.transportOk || resp.statusCode != 200) {
        if (errorOut) {
            *errorOut = formatHttpFailure(resp);
        }
        return {};
    }
    return parseOciTagsJson(resp.body);
}

OciManifestSummary fetchOciManifest(const ConnectionProfile &profile,
                                    const QString &repo,
                                    const QString &reference,
                                    QString *errorOut) {
    const QString cleanRepo = normalizeRepoName(repo);
    const QString cleanRef = reference.trimmed();
    if (cleanRepo.isEmpty() || cleanRef.isEmpty()) {
        if (errorOut) {
            *errorOut = trText(QStringLiteral("仓库名称与 Tag / Digest 不能为空"));
        }
        return {};
    }
    const QUrl url(buildOciRegistryBaseUrl(profile) + QStringLiteral("/v2/") +
                   encodeRepoPath(cleanRepo) + QStringLiteral("/manifests/") +
                   encodeManifestReference(cleanRef));
    const QString scope = QStringLiteral("repository:%1:pull").arg(cleanRepo);
    const OciHttpResponse resp = executeOciRequest(
        QStringLiteral("GET"), url, profile, scope, manifestAcceptHeader(), kDefaultOciTimeoutMs);
    if (!resp.transportOk || resp.statusCode != 200) {
        if (errorOut) {
            *errorOut = formatHttpFailure(resp);
        }
        return {};
    }
    return parseOciManifestJson(resp.body, QString::fromUtf8(resp.dockerContentDigest));
}

OciOpResult deleteOciManifest(const ConnectionProfile &profile,
                              const QString &repo,
                              const QString &digest) {
    OciOpResult result;
    const QString cleanRepo = normalizeRepoName(repo);
    const QString cleanDigest = digest.trimmed();
    if (cleanRepo.isEmpty() || cleanDigest.isEmpty()) {
        result.error = trText(QStringLiteral("仓库名称与 Digest 不能为空"));
        return result;
    }

    const QUrl url(buildOciRegistryBaseUrl(profile) + QStringLiteral("/v2/") +
                   encodeRepoPath(cleanRepo) + QStringLiteral("/manifests/") +
                   encodeManifestReference(cleanDigest));
    const QString scope = QStringLiteral("repository:%1:pull,push").arg(cleanRepo);
    const OciHttpResponse resp = executeOciRequest(
        QStringLiteral("DELETE"), url, profile, scope,
        QByteArrayLiteral("application/json"), kDefaultOciTimeoutMs);
    if (!resp.transportOk) {
        result.error = resp.error;
        return result;
    }
    if (resp.statusCode == 200 || resp.statusCode == 202 || resp.statusCode == 204) {
        result.ok = true;
        result.message = trText(QStringLiteral("已删除 Manifest：%1")).arg(cleanDigest);
        return result;
    }
    result.error = formatHttpFailure(resp);
    return result;
}

} // namespace quesail
