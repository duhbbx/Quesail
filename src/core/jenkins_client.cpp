// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/jenkins_client.hpp"
#include "quesail/i18n.hpp"
#include "quesail/json_integer.hpp"

#include <QEventLoop>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QList>
#include <QNetworkAccessManager>
#include <QNetworkProxy>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPair>
#include <QRegularExpression>
#include <QSslCertificate>
#include <QSslConfiguration>
#include <QSslError>
#include <QSslSocket>
#include <QStringList>
#include <QTimer>
#include <QUrl>

#include <algorithm>
#include <cmath>

namespace quesail {
namespace {

constexpr int kJenkinsDefaultPort = 8080;

void setError(QString *errorOut, const QString &message) {
    if (errorOut) *errorOut = message;
}

void setTruncated(bool *truncatedOut, bool truncated) {
    if (truncatedOut) *truncatedOut = truncated;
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
        const QStringList keys = {
            QStringLiteral("message"),
            QStringLiteral("error"),
            QStringLiteral("detail"),
            QStringLiteral("error_msg")
        };
        for (int i = 0; i < int(keys.size()); ++i) {
            const QString val = obj.value(keys.at(i)).toString().trimmed();
            if (!val.isEmpty()) return val;
        }
    }
    // Strip basic HTML tags if Jenkins returns an HTML error page.
    QString raw = QString::fromUtf8(trimmed.left(600));
    raw.remove(QRegularExpression(QStringLiteral("<style[^>]*>.*?</style>"),
                                  QRegularExpression::CaseInsensitiveOption |
                                      QRegularExpression::DotMatchesEverythingOption));
    raw.remove(QRegularExpression(QStringLiteral("<script[^>]*>.*?</script>"),
                                  QRegularExpression::CaseInsensitiveOption |
                                      QRegularExpression::DotMatchesEverythingOption));
    raw.remove(QRegularExpression(QStringLiteral("<[^>]+>")));
    return raw.simplified().left(240);
}

QString redactIfNeeded(const QString &text, const ConnectionProfile &profile) {
    return redactJenkinsSecrets(text, profile);
}

struct JenkinsHttpResult {
    bool ok = false;
    int statusCode = 0;
    QByteArray body;
    QString locationHeader;
    bool truncated = false;
    QString error;
};

void configureNetworkProxy(QNetworkAccessManager &nam, const ConnectionProfile &profile) {
    if (profile.proxy.type == ConnectionProxyType::None) {
        nam.setProxy(QNetworkProxy::NoProxy);
        return;
    }
    const QNetworkProxy::ProxyType proxyType = profile.proxy.type == ConnectionProxyType::Socks5
                                                   ? QNetworkProxy::Socks5Proxy
                                                   : QNetworkProxy::HttpProxy;
    nam.setProxy(QNetworkProxy(proxyType, profile.proxy.host.trimmed(),
                               quint16(qBound(1, profile.proxy.port, 65535)),
                               profile.proxy.user, profile.proxy.password));
}

void applyJenkinsAuthHeader(const ConnectionProfile &profile, QNetworkRequest &req) {
    // Credentials remain strictly in memory for this request; never log, persist, or echo.
    if (profile.password.isEmpty()) {
        return;
    }
    const QString user = profile.user.trimmed();
    if (!user.isEmpty()) {
        const QByteArray creds = (user + QLatin1Char(':') + profile.password).toUtf8().toBase64();
        req.setRawHeader(QByteArrayLiteral("Authorization"), QByteArrayLiteral("Basic ") + creds);
    } else {
        req.setRawHeader(QByteArrayLiteral("Authorization"),
                         QByteArrayLiteral("Bearer ") + profile.password.toUtf8());
    }
}

void applyJenkinsSsl(const ConnectionProfile &profile, const QUrl &url, QNetworkRequest &req,
                     bool &skipTlsVerifyOut) {
    const bool useHttps = url.scheme().compare(QStringLiteral("https"), Qt::CaseInsensitive) == 0;
    skipTlsVerifyOut = useHttps && (profile.ssl.verification == SslVerification::Encryption);
    if (!useHttps) return;

    QSslConfiguration sslCfg = QSslConfiguration::defaultConfiguration();
    sslCfg.setProtocol(QSsl::TlsV1_2OrLater);
    sslCfg.setPeerVerifyMode(skipTlsVerifyOut ? QSslSocket::VerifyNone : QSslSocket::VerifyPeer);
    if (!profile.ssl.caFile.trimmed().isEmpty()) {
        const auto certs = QSslCertificate::fromPath(profile.ssl.caFile.trimmed(), QSsl::Pem);
        if (!certs.isEmpty()) sslCfg.setCaCertificates(certs);
    }
    req.setSslConfiguration(sslCfg);
}

int effectiveTimeoutMs(const ConnectionProfile &profile, int timeoutOverrideMs) {
    if (timeoutOverrideMs > 0) return timeoutOverrideMs;
    if (profile.advanced.connectTimeout > 0) {
        return qBound(3000, profile.advanced.connectTimeout * 1000, kJenkinsDefaultTimeoutMs);
    }
    return kJenkinsDefaultTimeoutMs;
}

JenkinsHttpResult sendJenkinsHttpRequest(QNetworkAccessManager &nam,
                                         const ConnectionProfile &profile,
                                         const QByteArray &method,
                                         const QString &urlText,
                                         const QByteArray &acceptHeader,
                                         const QList<QPair<QByteArray, QByteArray>> &extraHeaders,
                                         int timeoutOverrideMs,
                                         bool allowTruncatedBody) {
    JenkinsHttpResult result;
    const QUrl url(urlText);
    if (!url.isValid() || url.host().isEmpty()) {
        result.error = quesail::trText(QStringLiteral("无效的 Jenkins 服务地址"));
        return result;
    }

    QNetworkRequest req(url);
    req.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("Quesail/Jenkins"));
    if (!acceptHeader.isEmpty()) {
        req.setRawHeader(QByteArrayLiteral("Accept"), acceptHeader);
    }
    applyJenkinsAuthHeader(profile, req);
    for (int i = 0; i < int(extraHeaders.size()); ++i) {
        req.setRawHeader(extraHeaders.at(i).first, extraHeaders.at(i).second);
    }

    bool skipTlsVerify = false;
    applyJenkinsSsl(profile, url, req, skipTlsVerify);

    const int timeoutMs = effectiveTimeoutMs(profile, timeoutOverrideMs);

    QNetworkReply *reply = nullptr;
    if (method == QByteArrayLiteral("GET")) {
        reply = nam.get(req);
    } else if (method == QByteArrayLiteral("POST")) {
        req.setHeader(QNetworkRequest::ContentTypeHeader,
                      QByteArrayLiteral("application/x-www-form-urlencoded"));
        reply = nam.post(req, QByteArray());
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
        const qint64 remaining = kJenkinsMaxReplyBytes - qint64(result.body.size());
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
        const qint64 remaining = kJenkinsMaxReplyBytes - qint64(result.body.size());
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
    result.locationHeader = QString::fromUtf8(reply->rawHeader(QByteArrayLiteral("Location"))).trimmed();
    const QNetworkReply::NetworkError netErr = reply->error();
    const QString netErrStr = reply->errorString();
    reply->deleteLater();

    if (timedOut) {
        result.error = quesail::trText(QStringLiteral("请求超时（%1 秒）"))
                           .arg(qMax(1, (timeoutMs + 999) / 1000));
        return result;
    }
    if (overflowed) {
        if (allowTruncatedBody && result.statusCode < 400) {
            result.ok = true;
            return result;
        }
        result.error = quesail::trText(QStringLiteral("响应体超过 8 MB 上限"));
        return result;
    }
    if (result.statusCode >= 400) {
        const QString detail = extractHttpErrorMessage(result.body);
        const QString rawErr = detail.isEmpty()
                                   ? quesail::trText(QStringLiteral("HTTP 请求失败（状态码 %1）"))
                                         .arg(result.statusCode)
                                   : quesail::trText(QStringLiteral("HTTP %1：%2"))
                                         .arg(result.statusCode)
                                         .arg(detail);
        result.error = redactIfNeeded(rawErr, profile);
        return result;
    }
    if (netErr != QNetworkReply::NoError) {
        const QString rawErr = netErrStr.isEmpty()
                                   ? quesail::trText(QStringLiteral("网络请求失败"))
                                   : netErrStr;
        result.error = redactIfNeeded(rawErr, profile);
        return result;
    }
    result.ok = true;
    return result;
}

JenkinsHttpResult sendJenkinsHttp(const ConnectionProfile &profile,
                                  const QByteArray &method,
                                  const QString &urlText,
                                  const QByteArray &acceptHeader,
                                  const QList<QPair<QByteArray, QByteArray>> &extraHeaders,
                                  int timeoutOverrideMs,
                                  bool allowTruncatedBody = false) {
    QNetworkAccessManager nam;
    configureNetworkProxy(nam, profile);
    return sendJenkinsHttpRequest(nam, profile, method, urlText, acceptHeader,
                                  extraHeaders, timeoutOverrideMs, allowTruncatedBody);
}

QString jenkinsServerInfoUrl(const QString &baseUrl) {
    return baseUrl + QStringLiteral(
                         "/api/json?tree=mode,nodeDescription,jobs[name,url,color,fullName,_class]");
}

QString jenkinsBuildsUrl(const QString &baseUrl, const QString &encodedJobPath) {
    return baseUrl + encodedJobPath +
           QStringLiteral("/api/json?tree=builds[number,result,duration,timestamp,building,url]{0,50}");
}

QString jenkinsConsoleUrl(const QString &baseUrl, const QString &encodedJobPath, qint64 buildNumber) {
    return baseUrl + encodedJobPath + QLatin1Char('/') + QString::number(buildNumber) +
           QStringLiteral("/consoleText");
}

QString jenkinsCrumbUrl(const QString &baseUrl) {
    return baseUrl + QStringLiteral("/crumbIssuer/api/json");
}

QString jenkinsTriggerUrl(const QString &baseUrl, const QString &encodedJobPath) {
    return baseUrl + encodedJobPath + QStringLiteral("/build");
}

} // namespace

QString buildJenkinsBaseUrl(const ConnectionProfile &profile) {
    QString host = profile.host.trimmed();
    if (host.isEmpty()) return {};
    while (host.endsWith(QLatin1Char('/'))) host.chop(1);

    const bool hasTransport = !profile.transportHost.trimmed().isEmpty() && profile.transportPort > 0;

    if (host.startsWith(QLatin1String("http://"), Qt::CaseInsensitive) ||
        host.startsWith(QLatin1String("https://"), Qt::CaseInsensitive)) {
        if (!hasTransport) {
            return host;
        }
        QUrl parsed(host);
        if (!parsed.isValid()) return host;
        parsed.setHost(profile.transportHost.trimmed());
        parsed.setPort(profile.transportPort);
        QString out = parsed.toString(QUrl::FullyEncoded);
        while (out.endsWith(QLatin1Char('/'))) out.chop(1);
        return out;
    }

    const QString scheme = profile.tls ? QStringLiteral("https") : QStringLiteral("http");
    const int slashIdx = host.indexOf(QLatin1Char('/'));
    QString authority = slashIdx >= 0 ? host.left(slashIdx) : host;
    const QString pathSuffix = slashIdx >= 0 ? host.mid(slashIdx) : QString{};

    if (hasTransport) {
        QString th = profile.transportHost.trimmed();
        if (th.count(QLatin1Char(':')) > 1 && !th.startsWith(QLatin1Char('['))) {
            th = QLatin1Char('[') + th + QLatin1Char(']');
        }
        return scheme + QStringLiteral("://") + th + QLatin1Char(':') +
               QString::number(profile.transportPort) + pathSuffix;
    }

    const int effectivePort = profile.port > 0 ? profile.port : kJenkinsDefaultPort;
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

QString encodeJenkinsJobPath(const QString &fullName) {
    const QString trimmed = fullName.trimmed();
    if (trimmed.isEmpty()) return {};
    const QStringList rawSegments = trimmed.split(QLatin1Char('/'), Qt::SkipEmptyParts);
    if (rawSegments.isEmpty()) return {};
    QString encoded;
    for (int i = 0; i < int(rawSegments.size()); ++i) {
        const QString seg = rawSegments.at(i).trimmed();
        if (seg.isEmpty()) continue;
        encoded += QStringLiteral("/job/");
        encoded += QString::fromLatin1(QUrl::toPercentEncoding(seg));
    }
    return encoded;
}

bool isJenkinsFolderClass(const QString &className) {
    const QString lower = className.trimmed().toLower();
    if (lower.isEmpty()) return false;
    return lower.contains(QLatin1String("folder")) ||
           lower.contains(QLatin1String("organizationfolder")) ||
           lower.contains(QLatin1String("workflowmultibranchproject")) ||
           lower.contains(QLatin1String("computedfolder"));
}

QString jenkinsColorStateKey(const QString &color) {
    const QString lower = color.trimmed().toLower();
    if (lower.isEmpty()) return QStringLiteral("unknown");
    if (lower.endsWith(QLatin1String("_anime"))) return QStringLiteral("running");
    if (lower == QLatin1String("blue")) return QStringLiteral("success");
    if (lower == QLatin1String("red")) return QStringLiteral("failure");
    if (lower == QLatin1String("yellow")) return QStringLiteral("unstable");
    if (lower == QLatin1String("aborted")) return QStringLiteral("aborted");
    if (lower == QLatin1String("disabled")) return QStringLiteral("disabled");
    if (lower == QLatin1String("notbuilt") || lower == QLatin1String("grey")) {
        return QStringLiteral("notbuilt");
    }
    return QStringLiteral("unknown");
}

QString jenkinsColorStatusLabel(const QString &color, bool isFolder) {
    if (isFolder) return quesail::trText(QStringLiteral("文件夹"));
    const QString state = jenkinsColorStateKey(color);
    if (state == QLatin1String("running")) return quesail::trText(QStringLiteral("构建中"));
    if (state == QLatin1String("success")) return quesail::trText(QStringLiteral("成功"));
    if (state == QLatin1String("failure")) return quesail::trText(QStringLiteral("失败"));
    if (state == QLatin1String("unstable")) return quesail::trText(QStringLiteral("不稳定"));
    if (state == QLatin1String("aborted")) return quesail::trText(QStringLiteral("已中止"));
    if (state == QLatin1String("disabled")) return quesail::trText(QStringLiteral("已禁用"));
    if (state == QLatin1String("notbuilt")) return quesail::trText(QStringLiteral("未构建"));
    return color.trimmed().isEmpty() ? quesail::trText(QStringLiteral("未知")) : color.trimmed();
}

QString redactJenkinsSecrets(const QString &text, const ConnectionProfile &profile) {
    QString out = text;
    if (out.isEmpty()) return out;

    const QString replacement = QStringLiteral("***");
    const QString user = profile.user.trimmed();
    const QString token = profile.password;

    if (!token.isEmpty()) {
        if (!user.isEmpty()) {
            const QString userPass = user + QLatin1Char(':') + token;
            out.replace(userPass, replacement);
            const QString b64 = QString::fromLatin1(userPass.toUtf8().toBase64());
            if (!b64.isEmpty()) out.replace(b64, replacement);
        }
        out.replace(token, replacement);
        const QString encodedToken = QString::fromLatin1(QUrl::toPercentEncoding(token));
        if (!encodedToken.isEmpty() && encodedToken != token) {
            out.replace(encodedToken, replacement);
        }
    }

    out.replace(QRegularExpression(QStringLiteral("(?i)(authorization\\s*[:=]\\s*(?:basic|bearer)\\s+)[^\\s,;\"']+")),
                QStringLiteral("\\1***"));
    out.replace(QRegularExpression(QStringLiteral("(?i)(bearer\\s+)[A-Za-z0-9._~+/=-]{4,}")),
                QStringLiteral("\\1***"));
    out.replace(QRegularExpression(QStringLiteral("(?i)(basic\\s+)[A-Za-z0-9+/=]{4,}")),
                QStringLiteral("\\1***"));
    return out;
}

JenkinsServerInfo parseJenkinsServerInfoJson(const QByteArray &json,
                                             QString *errorOut,
                                             bool *truncatedOut) {
    JenkinsServerInfo info;
    setTruncated(truncatedOut, false);

    QJsonDocument doc;
    if (!parseJsonDoc(json, doc, errorOut)) return info;
    if (!doc.isObject()) {
        setError(errorOut, quesail::trText(QStringLiteral("Jenkins 响应格式错误：根节点不是 JSON 对象")));
        return info;
    }

    const QJsonObject root = doc.object();
    info.mode = jsonString(root, QLatin1String("mode")).trimmed();
    info.nodeDescription = jsonString(root, QLatin1String("nodeDescription")).trimmed();

    const QJsonValue jobsVal = root.value(QLatin1String("jobs"));
    if (jobsVal.isArray()) {
        const QJsonArray jobsArr = jobsVal.toArray();
        for (int i = 0; i < int(jobsArr.size()); ++i) {
            if (int(info.jobs.size()) >= kJenkinsMaxJobs) {
                info.truncated = true;
                break;
            }
            if (!jobsArr.at(i).isObject()) continue;
            const QJsonObject obj = jobsArr.at(i).toObject();
            JenkinsJob job;
            job.name = jsonString(obj, QLatin1String("name")).trimmed();
            job.fullName = jsonString(obj, QLatin1String("fullName")).trimmed();
            if (job.fullName.isEmpty()) job.fullName = job.name;
            if (job.name.isEmpty()) {
                const int slash = job.fullName.lastIndexOf(QLatin1Char('/'));
                job.name = slash >= 0 ? job.fullName.mid(slash + 1) : job.fullName;
            }
            job.url = jsonString(obj, QLatin1String("url")).trimmed();
            job.color = jsonString(obj, QLatin1String("color")).trimmed();
            job.className = jsonString(obj, QLatin1String("_class")).trimmed();
            job.isFolder = isJenkinsFolderClass(job.className);
            job.isBuilding = job.color.toLower().endsWith(QLatin1String("_anime"));
            if (!job.fullName.isEmpty()) {
                info.jobs.append(job);
            }
        }
    }

    setTruncated(truncatedOut, info.truncated);
    return info;
}

QVector<JenkinsBuild> parseJenkinsBuildsJson(const QByteArray &json,
                                             QString *errorOut,
                                             bool *truncatedOut) {
    QVector<JenkinsBuild> builds;
    setTruncated(truncatedOut, false);

    QJsonDocument doc;
    if (!parseJsonDoc(json, doc, errorOut)) return builds;
    if (!doc.isObject()) {
        setError(errorOut, quesail::trText(QStringLiteral("Jenkins 构建历史响应格式错误")));
        return builds;
    }

    const QJsonObject root = doc.object();
    const QJsonValue buildsVal = root.value(QLatin1String("builds"));
    if (!buildsVal.isArray()) {
        return builds;
    }

    bool truncated = false;
    const QJsonArray arr = buildsVal.toArray();
    for (int i = 0; i < int(arr.size()); ++i) {
        if (int(builds.size()) >= kJenkinsMaxBuilds) {
            truncated = true;
            break;
        }
        if (!arr.at(i).isObject()) continue;
        const QJsonObject obj = arr.at(i).toObject();
        JenkinsBuild b;
        b.number = jsonInteger(obj.value(QLatin1String("number")), 0);
        b.result = jsonString(obj, QLatin1String("result")).trimmed();
        b.durationMs = jsonInteger(obj.value(QLatin1String("duration")), 0);
        b.timestampMs = jsonInteger(obj.value(QLatin1String("timestamp")), 0);
        b.building = obj.value(QLatin1String("building")).toBool(false);
        b.url = jsonString(obj, QLatin1String("url")).trimmed();
        if (b.number > 0) {
            builds.append(b);
        }
    }

    setTruncated(truncatedOut, truncated);
    return builds;
}

JenkinsCrumb parseJenkinsCrumbJson(const QByteArray &json, QString *errorOut) {
    JenkinsCrumb crumb;
    QJsonDocument doc;
    if (!parseJsonDoc(json, doc, errorOut)) {
        crumb.error = errorOut ? *errorOut : QString{};
        return crumb;
    }
    if (!doc.isObject()) {
        const QString err = quesail::trText(QStringLiteral("Jenkins Crumb 响应格式错误"));
        setError(errorOut, err);
        crumb.error = err;
        return crumb;
    }
    const QJsonObject root = doc.object();
    crumb.crumbRequestField = jsonString(root, QLatin1String("crumbRequestField")).trimmed();
    crumb.crumb = jsonString(root, QLatin1String("crumb")).trimmed();
    if (crumb.crumbRequestField.isEmpty() || crumb.crumb.isEmpty()) {
        const QString err = quesail::trText(QStringLiteral("Jenkins Crumb 字段缺失"));
        setError(errorOut, err);
        crumb.error = err;
        return crumb;
    }
    crumb.enabled = true;
    return crumb;
}

JenkinsTestResult testJenkinsConnection(const ConnectionProfile &profile, int timeoutMs) {
    JenkinsTestResult result;
    const QString base = buildJenkinsBaseUrl(profile);
    if (base.isEmpty()) {
        result.error = quesail::trText(QStringLiteral("请填写 Jenkins 服务地址"));
        return result;
    }

    const JenkinsHttpResult http = sendJenkinsHttp(
        profile, QByteArrayLiteral("GET"), jenkinsServerInfoUrl(base),
        QByteArrayLiteral("application/json"), {}, timeoutMs);
    result.statusCode = http.statusCode;
    if (!http.ok) {
        result.error = redactIfNeeded(http.error, profile);
        return result;
    }

    QString parseErr;
    const JenkinsServerInfo info = parseJenkinsServerInfoJson(http.body, &parseErr);
    if (!parseErr.isEmpty()) {
        result.error = redactIfNeeded(parseErr, profile);
        return result;
    }
    result.ok = true;
    result.mode = info.mode;
    result.nodeDescription = info.nodeDescription;
    result.jobCount = int(info.jobs.size());
    result.summary = quesail::trText(QStringLiteral("Jenkins 连接成功，任务数 %1"))
                         .arg(result.jobCount);
    return result;
}

JenkinsServerInfo fetchJenkinsServerInfo(const ConnectionProfile &profile,
                                         QString *errorOut,
                                         int timeoutMs) {
    JenkinsServerInfo info;
    const QString base = buildJenkinsBaseUrl(profile);
    if (base.isEmpty()) {
        setError(errorOut, quesail::trText(QStringLiteral("请填写 Jenkins 服务地址")));
        return info;
    }

    const JenkinsHttpResult http = sendJenkinsHttp(
        profile, QByteArrayLiteral("GET"), jenkinsServerInfoUrl(base),
        QByteArrayLiteral("application/json"), {}, timeoutMs);
    if (!http.ok) {
        setError(errorOut, redactIfNeeded(http.error, profile));
        return info;
    }

    QString parseErr;
    bool truncated = false;
    info = parseJenkinsServerInfoJson(http.body, &parseErr, &truncated);
    info.truncated = info.truncated || truncated || http.truncated;
    if (!parseErr.isEmpty()) {
        setError(errorOut, redactIfNeeded(parseErr, profile));
    }
    return info;
}

QVector<JenkinsBuild> fetchJenkinsJobBuilds(const ConnectionProfile &profile,
                                            const QString &jobFullName,
                                            QString *errorOut,
                                            int timeoutMs) {
    const QString base = buildJenkinsBaseUrl(profile);
    if (base.isEmpty()) {
        setError(errorOut, quesail::trText(QStringLiteral("请填写 Jenkins 服务地址")));
        return {};
    }
    const QString encodedPath = encodeJenkinsJobPath(jobFullName);
    if (encodedPath.isEmpty()) {
        setError(errorOut, quesail::trText(QStringLiteral("任务名称不能为空")));
        return {};
    }

    const JenkinsHttpResult http = sendJenkinsHttp(
        profile, QByteArrayLiteral("GET"), jenkinsBuildsUrl(base, encodedPath),
        QByteArrayLiteral("application/json"), {}, timeoutMs);
    if (!http.ok) {
        setError(errorOut, redactIfNeeded(http.error, profile));
        return {};
    }

    QString parseErr;
    const QVector<JenkinsBuild> builds = parseJenkinsBuildsJson(http.body, &parseErr);
    if (!parseErr.isEmpty()) {
        setError(errorOut, redactIfNeeded(parseErr, profile));
    }
    return builds;
}

JenkinsConsoleLog fetchJenkinsConsoleText(const ConnectionProfile &profile,
                                          const QString &jobFullName,
                                          qint64 buildNumber,
                                          int timeoutMs) {
    JenkinsConsoleLog log;
    const QString base = buildJenkinsBaseUrl(profile);
    if (base.isEmpty()) {
        log.error = quesail::trText(QStringLiteral("请填写 Jenkins 服务地址"));
        return log;
    }
    const QString encodedPath = encodeJenkinsJobPath(jobFullName);
    if (encodedPath.isEmpty() || buildNumber <= 0) {
        log.error = quesail::trText(QStringLiteral("无效的任务或构建编号"));
        return log;
    }

    const JenkinsHttpResult http = sendJenkinsHttp(
        profile, QByteArrayLiteral("GET"), jenkinsConsoleUrl(base, encodedPath, buildNumber),
        QByteArrayLiteral("text/plain, */*"), {}, timeoutMs, true);
    log.statusCode = http.statusCode;
    log.truncated = http.truncated;
    if (!http.ok) {
        log.error = redactIfNeeded(http.error, profile);
        return log;
    }
    log.ok = true;
    log.text = QString::fromUtf8(http.body);
    return log;
}

JenkinsCrumb fetchJenkinsCrumb(const ConnectionProfile &profile, int timeoutMs) {
    JenkinsCrumb crumb;
    const QString base = buildJenkinsBaseUrl(profile);
    if (base.isEmpty()) {
        crumb.error = quesail::trText(QStringLiteral("请填写 Jenkins 服务地址"));
        return crumb;
    }

    const JenkinsHttpResult http = sendJenkinsHttp(
        profile, QByteArrayLiteral("GET"), jenkinsCrumbUrl(base),
        QByteArrayLiteral("application/json"), {}, timeoutMs);
    if (http.statusCode == 404) {
        // CSRF protection disabled on this Jenkins server.
        crumb.enabled = false;
        return crumb;
    }
    if (!http.ok) {
        crumb.error = redactIfNeeded(http.error, profile);
        return crumb;
    }

    QString parseErr;
    crumb = parseJenkinsCrumbJson(http.body, &parseErr);
    if (!parseErr.isEmpty()) {
        crumb.error = redactIfNeeded(parseErr, profile);
    }
    return crumb;
}

JenkinsOpResult triggerJenkinsBuild(const ConnectionProfile &profile,
                                    const QString &jobFullName,
                                    int timeoutMs) {
    JenkinsOpResult result;
    if (profile.readOnly) {
        result.error = quesail::trText(QStringLiteral("只读连接不允许触发构建"));
        return result;
    }

    const QString base = buildJenkinsBaseUrl(profile);
    if (base.isEmpty()) {
        result.error = quesail::trText(QStringLiteral("请填写 Jenkins 服务地址"));
        return result;
    }
    const QString encodedPath = encodeJenkinsJobPath(jobFullName);
    if (encodedPath.isEmpty()) {
        result.error = quesail::trText(QStringLiteral("任务名称不能为空"));
        return result;
    }

    // Share one QNetworkAccessManager so session cookies (e.g. JSESSIONID) from
    // /crumbIssuer/api/json are preserved on the subsequent build POST request.
    QNetworkAccessManager nam;
    configureNetworkProxy(nam, profile);

    QList<QPair<QByteArray, QByteArray>> postHeaders;
    const JenkinsHttpResult crumbHttp = sendJenkinsHttpRequest(
        nam, profile, QByteArrayLiteral("GET"), jenkinsCrumbUrl(base),
        QByteArrayLiteral("application/json"), {}, timeoutMs, false);

    if (crumbHttp.ok) {
        QString parseErr;
        const JenkinsCrumb crumb = parseJenkinsCrumbJson(crumbHttp.body, &parseErr);
        if (crumb.enabled) {
            postHeaders.append(qMakePair(crumb.crumbRequestField.toUtf8(), crumb.crumb.toUtf8()));
        } else if (!parseErr.isEmpty()) {
            result.statusCode = crumbHttp.statusCode;
            result.error = redactIfNeeded(parseErr, profile);
            return result;
        }
    } else if (crumbHttp.statusCode != 404) {
        result.statusCode = crumbHttp.statusCode;
        result.error = redactIfNeeded(crumbHttp.error, profile);
        return result;
    }

    const JenkinsHttpResult postHttp = sendJenkinsHttpRequest(
        nam, profile, QByteArrayLiteral("POST"), jenkinsTriggerUrl(base, encodedPath),
        QByteArrayLiteral("application/json, */*"), postHeaders, timeoutMs, false);
    result.statusCode = postHttp.statusCode;
    result.queueUrl = postHttp.locationHeader;
    if (!postHttp.ok) {
        result.error = redactIfNeeded(postHttp.error, profile);
        return result;
    }

    result.ok = true;
    result.message = quesail::trText(QStringLiteral("已触发构建：%1")).arg(jobFullName.trimmed());
    return result;
}

} // namespace quesail
