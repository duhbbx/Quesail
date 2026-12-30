// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/vault_secret_client.hpp"
#include "quesail/i18n.hpp"
#include "quesail/types.hpp"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QSslCertificate>
#include <QSslConfiguration>
#include <QSslSocket>
#include <QTimer>
#include <QUrl>

#include <algorithm>
#include <mutex>
#include <stdexcept>

namespace quesail {
namespace {

constexpr qint64 kMaxVaultResponseBytes = 1024 * 1024;
constexpr qint64 kMinRenewWindowSec = 30;
constexpr int kPollSliceMs = 100;

void wipeString(QString &s) noexcept {
    if (!s.isEmpty()) {
        s.fill(QChar(0));
        s.clear();
    }
}

void wipeBytes(QByteArray &b) noexcept {
    if (!b.isEmpty()) {
        b.fill('\0');
        b.clear();
    }
}

bool hasControlChars(const QString &s) {
    for (int i = 0; i < int(s.size()); ++i) {
        const ushort code = s.at(i).unicode();
        if (code < 0x20 || code == 0x7f)
            return true;
    }
    return false;
}

QString stripVaultScheme(const QString &uri) {
    QString trimmed = uri.trimmed();
    if (trimmed.startsWith(QLatin1String("vault://"), Qt::CaseInsensitive))
        trimmed = trimmed.mid(8);
    while (trimmed.startsWith(QLatin1Char('/')))
        trimmed.remove(0, 1);
    return trimmed;
}

void splitVaultPathAndField(const QString &body, QString &pathOut, QString &fieldOut) {
    const int hashPos = int(body.indexOf(QLatin1Char('#')));
    if (hashPos >= 0) {
        pathOut = body.left(hashPos).trimmed();
        fieldOut = body.mid(hashPos + 1).trimmed();
    } else {
        pathOut = body.trimmed();
        fieldOut.clear();
    }
    while (pathOut.startsWith(QLatin1Char('/')))
        pathOut.remove(0, 1);
    while (pathOut.endsWith(QLatin1Char('/')))
        pathOut.chop(1);
}

QString effectiveVaultAddress(const SecretReference &ref) {
    QString addr = ref.vaultAddress.trimmed();
    if (addr.isEmpty())
        addr = qEnvironmentVariable("VAULT_ADDR").trimmed();
    while (addr.endsWith(QLatin1Char('/')))
        addr.chop(1);
    return addr;
}

QString effectiveVaultNamespace(const SecretReference &ref) {
    QString ns = ref.vaultNamespace.trimmed();
    if (ns.isEmpty())
        ns = qEnvironmentVariable("VAULT_NAMESPACE").trimmed();
    return ns;
}

QString effectiveVaultMount(const QString &configured, const char *fallback) {
    QString mount = configured.trimmed();
    while (mount.startsWith(QLatin1Char('/')))
        mount.remove(0, 1);
    while (mount.endsWith(QLatin1Char('/')))
        mount.chop(1);
    return mount.isEmpty() ? QString::fromLatin1(fallback) : mount;
}

QString readVaultTokenFromFile() {
    QFile file(QDir::home().filePath(QStringLiteral(".vault-token")));
    if (!file.exists() || !file.open(QIODevice::ReadOnly))
        return {};
    if (file.size() <= 0 || file.size() > 16384)
        return {};
    QByteArray bytes = file.readAll();
    const QString token = QString::fromUtf8(bytes).trimmed();
    wipeBytes(bytes);
    return token;
}

struct VaultHttpResponse {
    bool ok = false;
    bool cancelled = false;
    int statusCode = 0;
    QByteArray body;
    QString error;

    ~VaultHttpResponse() { wipeBytes(body); }
};

QString extractVaultErrorText(const QByteArray &body, int statusCode) {
    const QJsonDocument doc = QJsonDocument::fromJson(body);
    if (doc.isObject()) {
        const QJsonArray errors = doc.object().value(QStringLiteral("errors")).toArray();
        if (!errors.isEmpty()) {
            QStringList msgs;
            for (const QJsonValue &v : errors) {
                const QString s = v.toString().trimmed();
                if (!s.isEmpty())
                    msgs << s;
            }
            if (!msgs.isEmpty())
                return msgs.join(QStringLiteral("; "));
        }
    }
    return statusCode > 0 ? QStringLiteral("HTTP %1").arg(statusCode) : QString{};
}

VaultHttpResponse sendVaultRequest(const QString &method,
                                   const QUrl &url,
                                   const SecretReference &ref,
                                   const QString &token,
                                   const QByteArray &jsonBody,
                                   const Cancellation &cancel,
                                   int timeoutMs) {
    VaultHttpResponse out;
    if (cancel && cancel->load()) {
        out.cancelled = true;
        out.error = trText(QStringLiteral("Vault 请求已取消。"));
        return out;
    }
    const QString scheme = url.scheme().toLower();
    if (!url.isValid() || (scheme != QLatin1String("http") && scheme != QLatin1String("https"))) {
        out.error = trText(QStringLiteral("Vault 地址无效，仅支持 http:// 或 https://。"));
        return out;
    }

    QNetworkAccessManager nam;
    QNetworkRequest req(url);
    req.setRawHeader(QByteArrayLiteral("Accept"), QByteArrayLiteral("application/json"));
    const QString ns = effectiveVaultNamespace(ref);
    if (!ns.isEmpty())
        req.setRawHeader(QByteArrayLiteral("X-Vault-Namespace"), ns.toUtf8());
    if (!token.isEmpty())
        req.setRawHeader(QByteArrayLiteral("X-Vault-Token"), token.toUtf8());
    if (!jsonBody.isEmpty())
        req.setHeader(QNetworkRequest::ContentTypeHeader, QByteArrayLiteral("application/json"));

    if (scheme == QLatin1String("https")) {
        QSslConfiguration ssl = QSslConfiguration::defaultConfiguration();
        const QString caPath = ref.vaultCaFile.trimmed();
        if (!caPath.isEmpty()) {
            const auto certs = QSslCertificate::fromPath(caPath);
            if (certs.isEmpty()) {
                out.error = trText(QStringLiteral("无法加载 Vault CA 证书：%1")).arg(caPath);
                return out;
            }
            ssl.setCaCertificates(certs);
        }
        if (ref.vaultInsecureSkipVerify)
            ssl.setPeerVerifyMode(QSslSocket::VerifyNone);
        req.setSslConfiguration(ssl);
    }

    QNetworkReply *reply = nullptr;
    if (method == QLatin1String("GET"))
        reply = nam.get(req);
    else if (method == QLatin1String("POST"))
        reply = nam.post(req, jsonBody);
    else
        reply = nam.sendCustomRequest(req, method.toLatin1(), jsonBody);

    if (ref.vaultInsecureSkipVerify && scheme == QLatin1String("https"))
        reply->ignoreSslErrors();

    QEventLoop loop;
    QTimer timeoutTimer;
    timeoutTimer.setSingleShot(true);
    const int boundedMs = std::clamp(timeoutMs > 0 ? timeoutMs : 10000, 500, 60000);
    timeoutTimer.setInterval(boundedMs);

    QTimer pollTimer;
    pollTimer.setInterval(kPollSliceMs);

    bool timedOut = false;
    bool exceeded = false;

    QObject::connect(reply, &QNetworkReply::readyRead, &loop, [&] {
        if (reply->bytesAvailable() + out.body.size() > kMaxVaultResponseBytes) {
            exceeded = true;
            reply->abort();
            return;
        }
        out.body.append(reply->readAll());
    });
    QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    QObject::connect(&timeoutTimer, &QTimer::timeout, &loop, [&] {
        timedOut = true;
        reply->abort();
    });
    QObject::connect(&pollTimer, &QTimer::timeout, &loop, [&] {
        if (cancel && cancel->load()) {
            out.cancelled = true;
            reply->abort();
        }
    });

    timeoutTimer.start();
    pollTimer.start();
    loop.exec();
    timeoutTimer.stop();
    pollTimer.stop();

    if (reply->bytesAvailable() > 0 && !exceeded) {
        const QByteArray tail = reply->readAll();
        if (out.body.size() + tail.size() > kMaxVaultResponseBytes)
            exceeded = true;
        else
            out.body.append(tail);
    }

    out.statusCode = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    const QString netErr = reply->error() != QNetworkReply::NoError ? reply->errorString() : QString{};
    reply->deleteLater();

    if (out.cancelled) {
        wipeBytes(out.body);
        out.error = trText(QStringLiteral("Vault 请求已取消。"));
        return out;
    }
    if (timedOut) {
        wipeBytes(out.body);
        out.error = trText(QStringLiteral("Vault 请求超时（%1 ms）。")).arg(boundedMs);
        return out;
    }
    if (exceeded) {
        wipeBytes(out.body);
        out.error = trText(QStringLiteral("Vault 响应超过大小上限。"));
        return out;
    }
    if (out.statusCode < 200 || out.statusCode >= 300) {
        const QString vaultErr = extractVaultErrorText(out.body, out.statusCode);
        out.error = !vaultErr.isEmpty() ? vaultErr : netErr;
        return out;
    }
    out.ok = true;
    return out;
}

struct CachedAuthToken {
    QString token;
    qint64 expiresAtEpochSec = 0;
    bool renewable = false;
};

struct CachedLease {
    QString username;
    QString value;
    QString leaseId;
    qint64 leaseDurationSec = 0;
    qint64 expiresAtEpochSec = 0;
    bool renewable = false;
    bool isDynamicCredential = false;
};

struct VaultCacheState {
    std::mutex mutex;
    QHash<QString, CachedAuthToken> authTokens;
    QHash<QString, CachedLease> leases;
};

VaultCacheState &cacheState() {
    static VaultCacheState state;
    return state;
}

QString hashSecretShort(const QString &secret) {
    if (secret.isEmpty())
        return {};
    return QString::fromLatin1(QCryptographicHash::hash(secret.toUtf8(), QCryptographicHash::Sha256).toHex().left(16));
}

QString authCacheKey(const SecretReference &ref, const QString &addr, const QString &ns) {
    return QStringLiteral("%1|%2|%3|%4|%5|%6")
        .arg(addr, ns, vaultAuthMethodKey(ref.vaultAuthMethod),
             ref.vaultAuthMount.trimmed(), ref.vaultAuthId.trimmed(),
             hashSecretShort(ref.vaultAuthSecret));
}

QString leaseCacheKey(const SecretReference &ref,
                      const QString &addr,
                      const QString &ns,
                      const QString &secretPath,
                      const QString &field,
                      const QString &userField) {
    return QStringLiteral("%1|%2|%3|%4|%5|%6|%7|%8")
        .arg(addr, ns, vaultAuthMethodKey(ref.vaultAuthMethod),
             ref.vaultAuthMount.trimmed(), ref.vaultAuthId.trimmed(),
             secretPath, field, userField);
}

QString resolveVaultClientToken(const SecretReference &ref,
                                const QString &addr,
                                const Cancellation &cancel,
                                int timeoutMs,
                                QString &errorOut) {
    const qint64 nowSec = QDateTime::currentSecsSinceEpoch();
    const QString ns = effectiveVaultNamespace(ref);

    if (ref.vaultAuthMethod == VaultAuthMethod::Token) {
        QString tok = ref.vaultAuthSecret.trimmed();
        if (tok.isEmpty())
            tok = qEnvironmentVariable("VAULT_TOKEN").trimmed();
        if (tok.isEmpty())
            tok = readVaultTokenFromFile();
        if (tok.isEmpty()) {
            errorOut = trText(QStringLiteral("未提供 Vault Token（请在密钥设置中填写，或设置 VAULT_TOKEN / ~/.vault-token）。"));
            return {};
        }
        return tok;
    }

    const QString aKey = authCacheKey(ref, addr, ns);
    {
        auto &st = cacheState();
        std::lock_guard<std::mutex> lock(st.mutex);
        const auto it = st.authTokens.constFind(aKey);
        if (it != st.authTokens.constEnd() && it.value().expiresAtEpochSec > nowSec + kMinRenewWindowSec)
            return it.value().token;
    }

    QString urlStr;
    QByteArray payload;
    if (ref.vaultAuthMethod == VaultAuthMethod::AppRole) {
        const QString roleId = ref.vaultAuthId.trimmed();
        if (roleId.isEmpty()) {
            errorOut = trText(QStringLiteral("Vault AppRole 认证缺少 Role ID。"));
            return {};
        }
        const QString mount = effectiveVaultMount(ref.vaultAuthMount, "approle");
        urlStr = QStringLiteral("%1/v1/auth/%2/login").arg(addr, mount);
        QJsonObject body;
        body.insert(QStringLiteral("role_id"), roleId);
        if (!ref.vaultAuthSecret.isEmpty())
            body.insert(QStringLiteral("secret_id"), ref.vaultAuthSecret);
        payload = QJsonDocument(body).toJson(QJsonDocument::Compact);
    } else if (ref.vaultAuthMethod == VaultAuthMethod::Userpass) {
        const QString user = ref.vaultAuthId.trimmed();
        if (user.isEmpty() || ref.vaultAuthSecret.isEmpty()) {
            errorOut = trText(QStringLiteral("Vault Userpass 认证缺少用户名或密码。"));
            return {};
        }
        const QString mount = effectiveVaultMount(ref.vaultAuthMount, "userpass");
        const QString encodedUser = QString::fromLatin1(QUrl::toPercentEncoding(user));
        urlStr = QStringLiteral("%1/v1/auth/%2/login/%3").arg(addr, mount, encodedUser);
        QJsonObject body;
        body.insert(QStringLiteral("password"), ref.vaultAuthSecret);
        payload = QJsonDocument(body).toJson(QJsonDocument::Compact);
    }

    const VaultHttpResponse resp = sendVaultRequest(
        QStringLiteral("POST"), QUrl(urlStr), ref, QString{}, payload, cancel, timeoutMs);
    wipeBytes(payload);
    if (!resp.ok) {
        errorOut = trText(QStringLiteral("Vault 登录认证失败：%1")).arg(resp.error);
        return {};
    }

    const QJsonObject root = QJsonDocument::fromJson(resp.body).object();
    const QJsonObject auth = root.value(QStringLiteral("auth")).toObject();
    const QString token = auth.value(QStringLiteral("client_token")).toString().trimmed();
    if (token.isEmpty()) {
        errorOut = trText(QStringLiteral("Vault 登录响应未包含 client_token。"));
        return {};
    }
    const qint64 leaseSec = qint64(auth.value(QStringLiteral("lease_duration")).toDouble(0));
    if (leaseSec > 0) {
        auto &st = cacheState();
        std::lock_guard<std::mutex> lock(st.mutex);
        CachedAuthToken cached;
        cached.token = token;
        cached.expiresAtEpochSec = nowSec + leaseSec;
        cached.renewable = auth.value(QStringLiteral("renewable")).toBool(false);
        st.authTokens.insert(aKey, cached);
    }
    return token;
}

QString extractFieldFromObject(const QJsonObject &obj, const QString &preferred, const QStringList &fallbacks) {
    const QString target = preferred.trimmed();
    if (!target.isEmpty()) {
        const QJsonValue v = obj.value(target);
        if (v.isString()) return v.toString();
        if (v.isDouble()) return QString::number(v.toDouble());
        if (v.isBool()) return v.toBool() ? QStringLiteral("true") : QStringLiteral("false");
        return {};
    }
    for (const QString &fb : fallbacks) {
        const QJsonValue v = obj.value(fb);
        if (v.isString() && !v.toString().isEmpty())
            return v.toString();
    }
    return {};
}

QString rewriteKvV2Path(const QString &path) {
    const int slash = int(path.indexOf(QLatin1Char('/')));
    if (slash <= 0 || slash >= int(path.size()) - 1)
        return {};
    const QString mount = path.left(slash);
    const QString rest = path.mid(slash + 1);
    if (rest.startsWith(QLatin1String("data/")))
        return path;
    return QStringLiteral("%1/data/%2").arg(mount, rest);
}

QJsonObject extractKvDataObject(const QJsonObject &root) {
    const QJsonObject outer = root.value(QStringLiteral("data")).toObject();
    if (outer.contains(QStringLiteral("data")) && outer.value(QStringLiteral("data")).isObject())
        return outer.value(QStringLiteral("data")).toObject();
    return outer;
}

bool renewVaultLease(const SecretReference &ref,
                     const QString &addr,
                     const QString &token,
                     CachedLease &lease,
                     const Cancellation &cancel,
                     int timeoutMs) {
    if (!lease.renewable || lease.leaseId.isEmpty())
        return false;
    QJsonObject body;
    body.insert(QStringLiteral("lease_id"), lease.leaseId);
    QByteArray payload = QJsonDocument(body).toJson(QJsonDocument::Compact);
    const QUrl url(QStringLiteral("%1/v1/sys/leases/renew").arg(addr));
    const VaultHttpResponse resp = sendVaultRequest(
        QStringLiteral("POST"), url, ref, token, payload, cancel, timeoutMs);
    wipeBytes(payload);
    if (!resp.ok)
        return false;
    const QJsonObject root = QJsonDocument::fromJson(resp.body).object();
    const qint64 nextDuration = qint64(root.value(QStringLiteral("lease_duration")).toDouble(0));
    if (nextDuration <= 0)
        return false;
    lease.leaseDurationSec = nextDuration;
    lease.expiresAtEpochSec = QDateTime::currentSecsSinceEpoch() + nextDuration;
    lease.renewable = root.value(QStringLiteral("renewable")).toBool(lease.renewable);
    const QString nextId = root.value(QStringLiteral("lease_id")).toString().trimmed();
    if (!nextId.isEmpty())
        lease.leaseId = nextId;
    return true;
}

qint64 computeRenewWindowSec(qint64 leaseDurationSec) {
    if (leaseDurationSec <= 0)
        return kMinRenewWindowSec;
    return std::max<qint64>(kMinRenewWindowSec, leaseDurationSec / 5);
}

} // namespace

bool isVaultDatabaseCredsPath(const QString &path) {
    QString normalized = stripVaultScheme(path);
    QString field;
    splitVaultPathAndField(normalized, normalized, field);
    if (normalized.isEmpty())
        return false;
    return normalized.contains(QLatin1String("/creds/")) ||
           normalized.contains(QLatin1String("/static-creds/"));
}

SecretResolutionResult resolveVaultSecretHttp(const SecretReference &ref,
                                              const Cancellation &cancel,
                                              int timeoutMs,
                                              bool useLeaseCache) {
    SecretResolutionResult result;
    result.sourceLabel = QStringLiteral("HashiCorp Vault (HTTP API)");

    if (cancel && cancel->load()) {
        result.error = trText(QStringLiteral("Vault 请求已取消。"));
        return result;
    }

    const QString addr = effectiveVaultAddress(ref);
    if (addr.isEmpty()) {
        result.error = trText(QStringLiteral("未配置 Vault 服务地址（请填写 Vault 地址或设置 VAULT_ADDR）。"));
        return result;
    }
    if (hasControlChars(addr) || hasControlChars(ref.referenceUri) ||
        hasControlChars(ref.vaultNamespace) || hasControlChars(ref.vaultAuthMount) ||
        hasControlChars(ref.vaultAuthId) || hasControlChars(ref.fieldName) ||
        hasControlChars(ref.usernameField)) {
        result.error = trText(QStringLiteral("Vault 参数包含非法控制字符，已拒绝执行。"));
        return result;
    }

    const QString body = stripVaultScheme(ref.referenceUri);
    QString secretPath;
    QString uriField;
    splitVaultPathAndField(body, secretPath, uriField);
    if (secretPath.isEmpty()) {
        result.error = trText(QStringLiteral("HashiCorp Vault 引用 URI 格式无效，应为 vault://kv/data/path#field。"));
        return result;
    }

    const QString field = !ref.fieldName.trimmed().isEmpty() ? ref.fieldName.trimmed() : uriField;
    const QString userField = ref.usernameField.trimmed();
    const QString ns = effectiveVaultNamespace(ref);
    const bool isDbCreds = isVaultDatabaseCredsPath(secretPath);
    const qint64 nowSec = QDateTime::currentSecsSinceEpoch();
    const QString lKey = leaseCacheKey(ref, addr, ns, secretPath, field, userField);

    // Check in-memory lease cache before calling Vault.
    CachedLease staleLease;
    bool hasStaleLease = false;
    if (useLeaseCache && isDbCreds) {
        auto &st = cacheState();
        std::lock_guard<std::mutex> lock(st.mutex);
        const auto it = st.leases.constFind(lKey);
        if (it != st.leases.constEnd()) {
            const CachedLease &entry = it.value();
            const qint64 renewWindow = computeRenewWindowSec(entry.leaseDurationSec);
            if (entry.expiresAtEpochSec > nowSec + renewWindow) {
                result.ok = true;
                result.value = entry.value;
                result.username = entry.username;
                result.leaseId = entry.leaseId;
                result.leaseDurationSec = entry.leaseDurationSec;
                result.expiresAtEpochSec = entry.expiresAtEpochSec;
                result.renewable = entry.renewable;
                result.isDynamicCredential = entry.isDynamicCredential;
                result.fromCache = true;
                return result;
            }
            if (entry.expiresAtEpochSec > nowSec && entry.renewable && !entry.leaseId.isEmpty()) {
                staleLease = entry;
                hasStaleLease = true;
            }
        }
    }

    QString authErr;
    QString token = resolveVaultClientToken(ref, addr, cancel, timeoutMs, authErr);
    if (token.isEmpty()) {
        result.error = authErr;
        return result;
    }

    // Attempt lease renewal when approaching expiry.
    if (hasStaleLease) {
        if (renewVaultLease(ref, addr, token, staleLease, cancel, timeoutMs)) {
            {
                auto &st = cacheState();
                std::lock_guard<std::mutex> lock(st.mutex);
                st.leases.insert(lKey, staleLease);
            }
            result.ok = true;
            result.value = staleLease.value;
            result.username = staleLease.username;
            result.leaseId = staleLease.leaseId;
            result.leaseDurationSec = staleLease.leaseDurationSec;
            result.expiresAtEpochSec = staleLease.expiresAtEpochSec;
            result.renewable = staleLease.renewable;
            result.isDynamicCredential = staleLease.isDynamicCredential;
            result.fromCache = true;
            wipeString(token);
            wipeString(staleLease.value);
            wipeString(staleLease.username);
            wipeString(staleLease.leaseId);
            return result;
        }
        wipeString(staleLease.value);
        wipeString(staleLease.username);
        wipeString(staleLease.leaseId);
    }

    VaultHttpResponse resp;
    if (isDbCreds) {
        const QUrl url(QStringLiteral("%1/v1/%2").arg(addr, secretPath));
        resp = sendVaultRequest(QStringLiteral("GET"), url, ref, token, QByteArray{}, cancel, timeoutMs);
    } else if (secretPath.contains(QLatin1String("/data/"))) {
        const QUrl url(QStringLiteral("%1/v1/%2").arg(addr, secretPath));
        resp = sendVaultRequest(QStringLiteral("GET"), url, ref, token, QByteArray{}, cancel, timeoutMs);
    } else {
        const QString v2Path = rewriteKvV2Path(secretPath);
        if (!v2Path.isEmpty()) {
            resp = sendVaultRequest(
                QStringLiteral("GET"), QUrl(QStringLiteral("%1/v1/%2").arg(addr, v2Path)),
                ref, token, QByteArray{}, cancel, timeoutMs);
        }
        if (!resp.ok && !resp.cancelled && (v2Path.isEmpty() || resp.statusCode == 404)) {
            resp = sendVaultRequest(
                QStringLiteral("GET"), QUrl(QStringLiteral("%1/v1/%2").arg(addr, secretPath)),
                ref, token, QByteArray{}, cancel, timeoutMs);
        }
    }
    wipeString(token);

    if (!resp.ok) {
        result.error = trText(QStringLiteral("HashiCorp Vault 读取失败：%1")).arg(resp.error);
        return result;
    }

    const QJsonObject root = QJsonDocument::fromJson(resp.body).object();
    const QJsonObject dataObj = isDbCreds ? root.value(QStringLiteral("data")).toObject() : extractKvDataObject(root);

    const QStringList pwdFallbacks = QStringList{
        QStringLiteral("password"), QStringLiteral("secret"), QStringLiteral("value"), QStringLiteral("token")};
    result.value = extractFieldFromObject(dataObj, field, pwdFallbacks);

    if (isDbCreds) {
        result.username = extractFieldFromObject(
            dataObj, userField, QStringList{QStringLiteral("username"), QStringLiteral("user")});
        result.isDynamicCredential = true;
        result.leaseId = root.value(QStringLiteral("lease_id")).toString().trimmed();
        qint64 duration = qint64(root.value(QStringLiteral("lease_duration")).toDouble(0));
        if (duration <= 0)
            duration = qint64(dataObj.value(QStringLiteral("ttl")).toDouble(0));
        result.leaseDurationSec = duration;
        result.renewable = root.value(QStringLiteral("renewable")).toBool(false);
        if (duration > 0)
            result.expiresAtEpochSec = nowSec + duration;
    } else if (!userField.isEmpty()) {
        result.username = extractFieldFromObject(dataObj, userField, QStringList{});
    }

    if (result.value.isEmpty()) {
        result.error = trText(QStringLiteral("HashiCorp Vault 未返回对应字段的密钥值。"));
        return result;
    }

    result.ok = true;
    if (useLeaseCache && isDbCreds && result.leaseDurationSec > 0) {
        auto &st = cacheState();
        std::lock_guard<std::mutex> lock(st.mutex);
        CachedLease cached;
        cached.username = result.username;
        cached.value = result.value;
        cached.leaseId = result.leaseId;
        cached.leaseDurationSec = result.leaseDurationSec;
        cached.expiresAtEpochSec = result.expiresAtEpochSec;
        cached.renewable = result.renewable;
        cached.isDynamicCredential = true;
        st.leases.insert(lKey, cached);
    }
    return result;
}

void invalidateVaultLeaseCache(const SecretReference &ref) {
    const QString addr = effectiveVaultAddress(ref);
    const QString ns = effectiveVaultNamespace(ref);
    const QString body = stripVaultScheme(ref.referenceUri);
    QString secretPath;
    QString uriField;
    splitVaultPathAndField(body, secretPath, uriField);
    const QString field = !ref.fieldName.trimmed().isEmpty() ? ref.fieldName.trimmed() : uriField;
    const QString key = leaseCacheKey(ref, addr, ns, secretPath, field, ref.usernameField.trimmed());
    auto &st = cacheState();
    std::lock_guard<std::mutex> lock(st.mutex);
    auto it = st.leases.find(key);
    if (it != st.leases.end()) {
        wipeString(it.value().value);
        wipeString(it.value().username);
        wipeString(it.value().leaseId);
        st.leases.erase(it);
    }
}

void clearVaultLeaseCache() {
    auto &st = cacheState();
    std::lock_guard<std::mutex> lock(st.mutex);
    for (auto it = st.authTokens.begin(); it != st.authTokens.end(); ++it)
        wipeString(it.value().token);
    st.authTokens.clear();
    for (auto it = st.leases.begin(); it != st.leases.end(); ++it) {
        wipeString(it.value().value);
        wipeString(it.value().username);
        wipeString(it.value().leaseId);
    }
    st.leases.clear();
}

SecretReference inheritVaultSecretReference(const QString &uri, const SecretReference &baseRef) {
    const QString trimmed = uri.trimmed();
    if (trimmed.isEmpty())
        return {};
    SecretReference parsed = parseSecretReferenceUri(trimmed);
    if (parsed.kind == SecretManagerKind::None && baseRef.kind == SecretManagerKind::HashiCorpVault &&
        !trimmed.contains(QStringLiteral("://"))) {
        parsed.kind = SecretManagerKind::HashiCorpVault;
        parsed.referenceUri = QStringLiteral("vault://") + trimmed;
        QString path;
        splitVaultPathAndField(stripVaultScheme(parsed.referenceUri), path, parsed.fieldName);
    }
    if (parsed.kind == SecretManagerKind::HashiCorpVault) {
        parsed.vaultAddress = baseRef.vaultAddress;
        parsed.vaultTransport = baseRef.vaultTransport;
        parsed.vaultAuthMethod = baseRef.vaultAuthMethod;
        parsed.vaultNamespace = baseRef.vaultNamespace;
        parsed.vaultAuthMount = baseRef.vaultAuthMount;
        parsed.vaultAuthId = baseRef.vaultAuthId;
        parsed.vaultCaFile = baseRef.vaultCaFile;
        parsed.vaultInsecureSkipVerify = baseRef.vaultInsecureSkipVerify;
        parsed.vaultAuthSecret = baseRef.vaultAuthSecret;
    }
    return parsed;
}

void resolveTransportExternalSecrets(ConnectionProfile &profile,
                                     const Cancellation &cancel,
                                     int timeoutMs) {
    const auto fetchOne = [&](const QString &uri, const QString &label) -> QString {
        const SecretReference ref = inheritVaultSecretReference(uri, profile.secretReference);
        if (ref.kind == SecretManagerKind::None) {
            throw std::runtime_error(
                trText(QStringLiteral("%1 密钥引用格式无效：%2")).arg(label, uri).toUtf8().constData());
        }
        SecretResolutionResult res = resolveExternalSecret(ref, cancel, timeoutMs);
        if (!res.ok || res.value.isEmpty()) {
            throw std::runtime_error(
                trText(QStringLiteral("%1 外部密钥读取失败：%2")).arg(label, res.error).toUtf8().constData());
        }
        const QString val = res.value;
        res.scrub();
        return val;
    };

    if (!profile.ssh.passwordSecretUri.trimmed().isEmpty() && profile.ssh.password.isEmpty())
        profile.ssh.password = fetchOne(profile.ssh.passwordSecretUri, trText(QStringLiteral("SSH 密码")));
    if (!profile.ssh.passphraseSecretUri.trimmed().isEmpty() && profile.ssh.passphrase.isEmpty())
        profile.ssh.passphrase = fetchOne(profile.ssh.passphraseSecretUri, trText(QStringLiteral("SSH 私钥口令")));

    for (int i = 0; i < int(profile.ssh.inlineJumps.size()); ++i) {
        auto &hop = profile.ssh.inlineJumps[i];
        if (!hop.passwordSecretUri.trimmed().isEmpty() && hop.password.isEmpty())
            hop.password = fetchOne(hop.passwordSecretUri, trText(QStringLiteral("SSH 跳板密码")));
        if (!hop.passphraseSecretUri.trimmed().isEmpty() && hop.passphrase.isEmpty())
            hop.passphrase = fetchOne(hop.passphraseSecretUri, trText(QStringLiteral("SSH 跳板私钥口令")));
    }
    for (int i = 0; i < int(profile.sshJumps.size()); ++i) {
        auto &hop = profile.sshJumps[i];
        if (!hop.passwordSecretUri.trimmed().isEmpty() && hop.password.isEmpty())
            hop.password = fetchOne(hop.passwordSecretUri, trText(QStringLiteral("SSH 跳板密码")));
        if (!hop.passphraseSecretUri.trimmed().isEmpty() && hop.passphrase.isEmpty())
            hop.passphrase = fetchOne(hop.passphraseSecretUri, trText(QStringLiteral("SSH 跳板私钥口令")));
    }

    if (!profile.ssl.keystoreSecretUri.trimmed().isEmpty() && profile.ssl.damengKeystorePassword.isEmpty())
        profile.ssl.damengKeystorePassword =
            fetchOne(profile.ssl.keystoreSecretUri, trText(QStringLiteral("SSL 密钥库密码")));
}

} // namespace quesail
