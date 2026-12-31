// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/obs_ops_client.hpp"

#include "quesail/database_types.hpp"
#include "quesail/i18n.hpp"
#include "quesail/json_integer.hpp"
#include "quesail/types.hpp"

#include <QEventLoop>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QJsonValue>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPair>
#include <QTimer>
#include <QUrl>
#include <QUrlQuery>

#include <algorithm>
#include <cmath>

namespace quesail {
namespace {

constexpr int kMaxPrettyJsonBytes = 256 * 1024;
constexpr int kMinTimeoutMs = 500;
constexpr int kMaxTimeoutMs = 120000;

struct HttpResponse {
    bool ok = false;
    int statusCode = 0;
    QByteArray body;
    QString error;
};

int defaultPortForKind(DatabaseKind kind) {
    static constexpr struct { DatabaseKind kind; int port; } kTable[] = {
        {DatabaseKind::Alertmanager, 9093},
        {DatabaseKind::Grafana, 3000},
        {DatabaseKind::Sentry, 443},
        {DatabaseKind::Pyroscope, 4040},
    };
    for (int i = 0; i < int(sizeof(kTable) / sizeof(kTable[0])); ++i) {
        if (kTable[i].kind == kind)
            return kTable[i].port;
    }
    return 80;
}

int clampTimeoutMs(int timeoutMs) {
    if (timeoutMs <= 0)
        return kObsOpsDefaultTimeoutMs;
    return qBound(kMinTimeoutMs, timeoutMs, kMaxTimeoutMs);
}

QString boundedPrettyJson(const QJsonObject &obj) {
    QByteArray pretty = QJsonDocument(obj).toJson(QJsonDocument::Indented);
    if (pretty.size() > kMaxPrettyJsonBytes) {
        pretty = QJsonDocument(obj).toJson(QJsonDocument::Compact);
        if (pretty.size() > kMaxPrettyJsonBytes)
            pretty.truncate(kMaxPrettyJsonBytes);
    }
    return QString::fromUtf8(pretty);
}

QString boundedPrettyJson(const QJsonDocument &doc) {
    QByteArray pretty = doc.toJson(QJsonDocument::Indented);
    if (pretty.size() > kMaxPrettyJsonBytes) {
        pretty = doc.toJson(QJsonDocument::Compact);
        if (pretty.size() > kMaxPrettyJsonBytes)
            pretty.truncate(kMaxPrettyJsonBytes);
    }
    return QString::fromUtf8(pretty);
}

QString extractErrorMessageFromBody(const QByteArray &body) {
    if (body.isEmpty())
        return {};
    QJsonParseError pe;
    const QJsonDocument doc = QJsonDocument::fromJson(body, &pe);
    if (pe.error == QJsonParseError::NoError && doc.isObject()) {
        const QJsonObject obj = doc.object();
        const QStringList keys = QStringList{
            QStringLiteral("message"),
            QStringLiteral("detail"),
            QStringLiteral("error"),
            QStringLiteral("msg")
        };
        for (int i = 0; i < int(keys.size()); ++i) {
            const QJsonValue v = obj.value(keys.at(i));
            if (v.isString() && !v.toString().trimmed().isEmpty())
                return v.toString().trimmed();
        }
    }
    const QString text = QString::fromUtf8(body.left(512)).trimmed();
    return text;
}

QByteArray buildAuthorizationHeader(const ConnectionProfile &profile) {
    if (!profile.user.isEmpty() && !profile.password.isEmpty()) {
        const QByteArray creds = profile.user.toUtf8() + ':' + profile.password.toUtf8();
        return QByteArrayLiteral("Basic ") + creds.toBase64();
    }
    if (!profile.password.isEmpty()) {
        return QByteArrayLiteral("Bearer ") + profile.password.toUtf8();
    }
    return {};
}

QUrl buildEndpointUrl(const ConnectionProfile &profile,
                      const QString &apiPath,
                      const QVector<QPair<QString, QString>> &queryItems = {}) {
    const QString baseStr = buildObsOpsBaseUrl(profile);
    QUrl baseUrl(baseStr);
    QString basePath = baseUrl.path();
    while (basePath.endsWith(QLatin1Char('/')))
        basePath.chop(1);
    const QString relPath = apiPath.startsWith(QLatin1Char('/')) ? apiPath : (QLatin1Char('/') + apiPath);
    baseUrl.setPath(basePath + relPath);
    if (!queryItems.isEmpty()) {
        QUrlQuery query;
        for (int i = 0; i < int(queryItems.size()); ++i) {
            const auto &item = queryItems.at(i);
            if (!item.second.isEmpty())
                query.addQueryItem(item.first, item.second);
        }
        baseUrl.setQuery(query);
    }
    return baseUrl;
}

HttpResponse performHttpRequest(const ConnectionProfile &profile,
                                const QByteArray &method,
                                const QString &apiPath,
                                const QVector<QPair<QString, QString>> &queryItems,
                                const QByteArray &requestBody,
                                int timeoutMs) {
    HttpResponse res;
    const QUrl url = buildEndpointUrl(profile, apiPath, queryItems);
    if (!url.isValid() || url.scheme().isEmpty() || url.host().isEmpty()) {
        res.error = quesail::trText(QStringLiteral("无效的服务端地址"));
        return res;
    }

    const int effectiveTimeoutMs = clampTimeoutMs(timeoutMs);
    QNetworkAccessManager nam;
    QNetworkRequest req(url);
    req.setRawHeader(QByteArrayLiteral("Accept"), QByteArrayLiteral("application/json"));
    if (!requestBody.isEmpty())
        req.setHeader(QNetworkRequest::ContentTypeHeader, QByteArrayLiteral("application/json"));

    const QByteArray authHeader = buildAuthorizationHeader(profile);
    if (!authHeader.isEmpty())
        req.setRawHeader(QByteArrayLiteral("Authorization"), authHeader);

    if (profile.driver == DatabaseKind::Grafana) {
        const QString db = profile.database.trimmed();
        bool isOrgId = false;
        const qint64 orgId = db.toLongLong(&isOrgId);
        if (isOrgId && orgId > 0)
            req.setRawHeader(QByteArrayLiteral("X-Grafana-Org-Id"), QByteArray::number(orgId));
    }

    QNetworkReply *reply = nullptr;
    if (method == "GET") {
        reply = nam.get(req);
    } else if (method == "POST") {
        reply = nam.post(req, requestBody);
    } else if (method == "PUT") {
        reply = nam.put(req, requestBody);
    } else if (method == "DELETE") {
        reply = nam.deleteResource(req);
    } else {
        reply = nam.sendCustomRequest(req, method, requestBody);
    }

    if (!reply) {
        res.error = quesail::trText(QStringLiteral("无法创建 HTTP 请求"));
        return res;
    }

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
        if (qint64(bodyBuf.size()) + qint64(chunk.size()) > kObsOpsMaxResponseBytes) {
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
        if (qint64(bodyBuf.size()) + qint64(tail.size()) > kObsOpsMaxResponseBytes) {
            oversized = true;
        } else {
            bodyBuf.append(tail);
        }
    }

    res.statusCode = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    res.body = bodyBuf;
    const QNetworkReply::NetworkError netErr = reply->error();
    const QString netErrStr = redactObsOpsSecret(reply->errorString(), profile.user, profile.password);
    reply->deleteLater();

    if (timedOut) {
        res.error = quesail::trText(QStringLiteral("请求超时（%1 ms）")).arg(effectiveTimeoutMs);
        return res;
    }
    if (oversized) {
        res.error = quesail::trText(QStringLiteral("响应体超过 8 MB 上限"));
        return res;
    }
    if (netErr != QNetworkReply::NoError || res.statusCode < 200 || res.statusCode >= 300) {
        QString detail = redactObsOpsSecret(extractErrorMessageFromBody(res.body), profile.user, profile.password);
        if (!detail.isEmpty() && res.statusCode > 0) {
            res.error = quesail::trText(QStringLiteral("HTTP %1：%2")).arg(res.statusCode).arg(detail);
        } else if (res.statusCode > 0) {
            res.error = quesail::trText(QStringLiteral("HTTP %1：%2")).arg(res.statusCode).arg(netErrStr);
        } else if (!detail.isEmpty()) {
            res.error = detail;
        } else {
            res.error = netErrStr.isEmpty()
                            ? quesail::trText(QStringLiteral("网络请求失败"))
                            : netErrStr;
        }
        return res;
    }

    res.ok = true;
    return res;
}

bool parseJsonDocument(const QByteArray &json, QJsonDocument *docOut, QString *errorOut) {
    QJsonParseError pe;
    const QJsonDocument doc = QJsonDocument::fromJson(json, &pe);
    if (pe.error != QJsonParseError::NoError) {
        if (errorOut) {
            *errorOut = quesail::trText(QStringLiteral("JSON 解析失败：%1")).arg(pe.errorString());
        }
        return false;
    }
    *docOut = doc;
    return true;
}

QString formatMatchersSummary(const QJsonArray &matchers) {
    QStringList parts;
    parts.reserve(int(matchers.size()));
    for (int i = 0; i < int(matchers.size()); ++i) {
        const QJsonObject m = matchers.at(i).toObject();
        const QString name = m.value(QStringLiteral("name")).toString();
        const QString value = m.value(QStringLiteral("value")).toString();
        const bool isRegex = m.value(QStringLiteral("isRegex")).toBool(false);
        const bool isEqual = m.value(QStringLiteral("isEqual")).toBool(true);
        QString op;
        if (isRegex)
            op = isEqual ? QStringLiteral("=~") : QStringLiteral("!~");
        else
            op = isEqual ? QStringLiteral("=") : QStringLiteral("!=");
        if (!name.isEmpty())
            parts.append(name + op + value);
    }
    return parts.join(QStringLiteral(", "));
}

} // namespace

QString buildObsOpsBaseUrl(const ConnectionProfile &profile) {
    const QString rawHost = profile.host.trimmed();
    const bool hasTransport = !profile.transportHost.trimmed().isEmpty() && profile.transportPort > 0;

    if (rawHost.startsWith(QLatin1String("http://"), Qt::CaseInsensitive) ||
        rawHost.startsWith(QLatin1String("https://"), Qt::CaseInsensitive)) {
        QUrl url(rawHost);
        if (hasTransport) {
            url.setHost(profile.transportHost.trimmed());
            url.setPort(profile.transportPort);
        }
        QString path = url.path();
        while (path.endsWith(QLatin1Char('/')))
            path.chop(1);
        url.setPath(path);
        url.setQuery(QString());
        url.setFragment(QString());
        QString out = url.toString();
        while (out.endsWith(QLatin1Char('/')))
            out.chop(1);
        return out;
    }

    const QString host = hasTransport
                             ? profile.transportHost.trimmed()
                             : (rawHost.isEmpty() ? QStringLiteral("localhost") : rawHost);
    const int port = hasTransport
                         ? profile.transportPort
                         : (profile.port > 0 ? profile.port : defaultPortForKind(profile.driver));
    const QString scheme = profile.tls ? QStringLiteral("https") : QStringLiteral("http");

    QUrl url;
    url.setScheme(scheme);
    url.setHost(host);
    const bool isDefaultPort = (scheme == QLatin1String("http") && port == 80) ||
                               (scheme == QLatin1String("https") && port == 443);
    if (!isDefaultPort)
        url.setPort(port);

    QString out = url.toString();
    while (out.endsWith(QLatin1Char('/')))
        out.chop(1);
    return out;
}

QString redactObsOpsSecret(QString text, const QString &user, const QString &password) {
    if (!password.isEmpty()) {
        text.replace(password, QStringLiteral("***"));
        if (!user.isEmpty()) {
            const QString b64 = QString::fromLatin1((user.toUtf8() + ':' + password.toUtf8()).toBase64());
            if (!b64.isEmpty())
                text.replace(b64, QStringLiteral("***"));
        }
    }
    return text;
}

QString parseAlertmanagerStatusVersion(const QByteArray &json, QString *errorOut) {
    QJsonDocument doc;
    if (!parseJsonDocument(json, &doc, errorOut))
        return {};
    if (!doc.isObject()) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("Alertmanager 状态响应格式无效"));
        return {};
    }
    const QJsonObject root = doc.object();
    const QJsonObject versionInfo = root.value(QStringLiteral("versionInfo")).toObject();
    const QString version = versionInfo.value(QStringLiteral("version")).toString().trimmed();
    if (!version.isEmpty())
        return version;
    const QString clusterStatus = root.value(QStringLiteral("cluster")).toObject().value(QStringLiteral("status")).toString().trimmed();
    return clusterStatus;
}

QVector<AlertmanagerAlert> parseAlertmanagerAlertsJson(const QByteArray &json, QString *errorOut) {
    QVector<AlertmanagerAlert> out;
    QJsonDocument doc;
    if (!parseJsonDocument(json, &doc, errorOut))
        return out;
    if (!doc.isArray()) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("Alertmanager 告警响应不是数组"));
        return out;
    }
    const QJsonArray arr = doc.array();
    const int limit = qMin(int(arr.size()), kObsOpsMaxListItems);
    out.reserve(limit);
    for (int i = 0; i < limit; ++i) {
        const QJsonObject obj = arr.at(i).toObject();
        const QJsonObject labels = obj.value(QStringLiteral("labels")).toObject();
        const QJsonObject annotations = obj.value(QStringLiteral("annotations")).toObject();
        const QJsonObject status = obj.value(QStringLiteral("status")).toObject();

        AlertmanagerAlert item;
        item.fingerprint = obj.value(QStringLiteral("fingerprint")).toString();
        item.alertName = labels.value(QStringLiteral("alertname")).toString();
        item.severity = labels.value(QStringLiteral("severity")).toString();
        item.instance = labels.value(QStringLiteral("instance")).toString();
        if (item.instance.isEmpty())
            item.instance = labels.value(QStringLiteral("job")).toString();
        item.state = status.value(QStringLiteral("state")).toString();
        item.summary = annotations.value(QStringLiteral("summary")).toString();
        if (item.summary.isEmpty())
            item.summary = annotations.value(QStringLiteral("description")).toString();
        item.startsAt = obj.value(QStringLiteral("startsAt")).toString();
        item.endsAt = obj.value(QStringLiteral("endsAt")).toString();
        item.generatorUrl = obj.value(QStringLiteral("generatorURL")).toString();
        item.rawJson = boundedPrettyJson(obj);
        out.append(item);
    }
    return out;
}

QVector<AlertmanagerSilence> parseAlertmanagerSilencesJson(const QByteArray &json, QString *errorOut) {
    QVector<AlertmanagerSilence> out;
    QJsonDocument doc;
    if (!parseJsonDocument(json, &doc, errorOut))
        return out;
    if (!doc.isArray()) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("Alertmanager 静默响应不是数组"));
        return out;
    }
    const QJsonArray arr = doc.array();
    const int limit = qMin(int(arr.size()), kObsOpsMaxListItems);
    out.reserve(limit);
    for (int i = 0; i < limit; ++i) {
        const QJsonObject obj = arr.at(i).toObject();
        const QJsonObject status = obj.value(QStringLiteral("status")).toObject();

        AlertmanagerSilence item;
        item.id = obj.value(QStringLiteral("id")).toString();
        item.state = status.value(QStringLiteral("state")).toString();
        item.createdBy = obj.value(QStringLiteral("createdBy")).toString();
        item.comment = obj.value(QStringLiteral("comment")).toString();
        item.matchersSummary = formatMatchersSummary(obj.value(QStringLiteral("matchers")).toArray());
        item.startsAt = obj.value(QStringLiteral("startsAt")).toString();
        item.endsAt = obj.value(QStringLiteral("endsAt")).toString();
        item.rawJson = boundedPrettyJson(obj);
        out.append(item);
    }
    return out;
}

QByteArray buildAlertmanagerSilencePayload(const QVector<AlertmanagerSilenceMatcher> &matchers,
                                           const QString &createdBy,
                                           const QString &comment,
                                           int durationMinutes,
                                           const QDateTime &nowUtc) {
    const QDateTime start = nowUtc.isValid() ? nowUtc.toUTC() : QDateTime::currentDateTimeUtc();
    const int safeMinutes = qMax(1, durationMinutes);
    const QDateTime end = start.addSecs(qint64(safeMinutes) * 60);

    QJsonArray matchersArr;
    for (int i = 0; i < int(matchers.size()); ++i) {
        const auto &m = matchers.at(i);
        if (m.name.trimmed().isEmpty())
            continue;
        QJsonObject mObj;
        mObj.insert(QStringLiteral("name"), m.name.trimmed());
        mObj.insert(QStringLiteral("value"), m.value);
        mObj.insert(QStringLiteral("isRegex"), m.isRegex);
        mObj.insert(QStringLiteral("isEqual"), m.isEqual);
        matchersArr.append(mObj);
    }

    QJsonObject root;
    root.insert(QStringLiteral("matchers"), matchersArr);
    root.insert(QStringLiteral("startsAt"), start.toString(Qt::ISODate));
    root.insert(QStringLiteral("endsAt"), end.toString(Qt::ISODate));
    root.insert(QStringLiteral("createdBy"), createdBy.trimmed().isEmpty() ? QStringLiteral("quesail") : createdBy.trimmed());
    root.insert(QStringLiteral("comment"), comment.trimmed());
    return QJsonDocument(root).toJson(QJsonDocument::Compact);
}

QString parseAlertmanagerSilenceCreatedId(const QByteArray &json, QString *errorOut) {
    QJsonDocument doc;
    if (!parseJsonDocument(json, &doc, errorOut))
        return {};
    if (!doc.isObject()) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("Alertmanager 创建静默响应格式无效"));
        return {};
    }
    const QString id = doc.object().value(QStringLiteral("silenceID")).toString().trimmed();
    if (id.isEmpty() && errorOut)
        *errorOut = quesail::trText(QStringLiteral("响应中缺少 silenceID"));
    return id;
}

QString parseGrafanaHealthJson(const QByteArray &json, QString *errorOut) {
    QJsonDocument doc;
    if (!parseJsonDocument(json, &doc, errorOut))
        return {};
    if (!doc.isObject()) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("Grafana 健康检查响应格式无效"));
        return {};
    }
    const QJsonObject obj = doc.object();
    const QString version = obj.value(QStringLiteral("version")).toString().trimmed();
    const QString db = obj.value(QStringLiteral("database")).toString().trimmed();
    if (!version.isEmpty() && !db.isEmpty())
        return version + QStringLiteral(" (") + db + QLatin1Char(')');
    return !version.isEmpty() ? version : db;
}

QVector<GrafanaSearchItem> parseGrafanaSearchJson(const QByteArray &json, QString *errorOut) {
    QVector<GrafanaSearchItem> out;
    QJsonDocument doc;
    if (!parseJsonDocument(json, &doc, errorOut))
        return out;
    if (!doc.isArray()) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("Grafana 搜索响应不是数组"));
        return out;
    }
    const QJsonArray arr = doc.array();
    const int limit = qMin(int(arr.size()), kObsOpsMaxListItems);
    out.reserve(limit);
    for (int i = 0; i < limit; ++i) {
        const QJsonObject obj = arr.at(i).toObject();
        QStringList tags;
        const QJsonArray tagsArr = obj.value(QStringLiteral("tags")).toArray();
        tags.reserve(int(tagsArr.size()));
        for (int t = 0; t < int(tagsArr.size()); ++t)
            tags.append(tagsArr.at(t).toString());

        GrafanaSearchItem item;
        item.uid = obj.value(QStringLiteral("uid")).toString();
        item.title = obj.value(QStringLiteral("title")).toString();
        item.type = obj.value(QStringLiteral("type")).toString();
        item.folderTitle = obj.value(QStringLiteral("folderTitle")).toString();
        item.url = obj.value(QStringLiteral("url")).toString();
        item.tagsSummary = tags.join(QStringLiteral(", "));
        item.rawJson = boundedPrettyJson(obj);
        out.append(item);
    }
    return out;
}

QVector<GrafanaDataSource> parseGrafanaDataSourcesJson(const QByteArray &json, QString *errorOut) {
    QVector<GrafanaDataSource> out;
    QJsonDocument doc;
    if (!parseJsonDocument(json, &doc, errorOut))
        return out;
    if (!doc.isArray()) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("Grafana 数据源响应不是数组"));
        return out;
    }
    const QJsonArray arr = doc.array();
    const int limit = qMin(int(arr.size()), kObsOpsMaxListItems);
    out.reserve(limit);
    for (int i = 0; i < limit; ++i) {
        const QJsonObject obj = arr.at(i).toObject();
        GrafanaDataSource item;
        item.id = quesail::jsonInteger(obj.value(QStringLiteral("id")), 0);
        item.uid = obj.value(QStringLiteral("uid")).toString();
        item.name = obj.value(QStringLiteral("name")).toString();
        item.type = obj.value(QStringLiteral("type")).toString();
        item.url = obj.value(QStringLiteral("url")).toString();
        item.isDefault = obj.value(QStringLiteral("isDefault")).toBool(false);
        item.access = obj.value(QStringLiteral("access")).toString();
        item.rawJson = boundedPrettyJson(obj);
        out.append(item);
    }
    return out;
}

QVector<GrafanaAlertRule> parseGrafanaAlertRulesJson(const QByteArray &json, QString *errorOut) {
    QVector<GrafanaAlertRule> out;
    QJsonDocument doc;
    if (!parseJsonDocument(json, &doc, errorOut))
        return out;
    if (!doc.isArray()) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("Grafana 告警规则响应不是数组"));
        return out;
    }
    const QJsonArray arr = doc.array();
    const int limit = qMin(int(arr.size()), kObsOpsMaxListItems);
    out.reserve(limit);
    for (int i = 0; i < limit; ++i) {
        const QJsonObject obj = arr.at(i).toObject();
        GrafanaAlertRule item;
        item.uid = obj.value(QStringLiteral("uid")).toString();
        item.title = obj.value(QStringLiteral("title")).toString();
        item.folderUid = obj.value(QStringLiteral("folderUID")).toString();
        item.ruleGroup = obj.value(QStringLiteral("ruleGroup")).toString();
        item.condition = obj.value(QStringLiteral("condition")).toString();
        item.execErrState = obj.value(QStringLiteral("execErrState")).toString();
        item.noDataState = obj.value(QStringLiteral("noDataState")).toString();
        item.duration = obj.value(QStringLiteral("for")).toString();
        item.rawJson = boundedPrettyJson(obj);
        out.append(item);
    }
    return out;
}

QVector<SentryProject> parseSentryProjectsJson(const QByteArray &json, QString *errorOut) {
    QVector<SentryProject> out;
    QJsonDocument doc;
    if (!parseJsonDocument(json, &doc, errorOut))
        return out;
    if (!doc.isArray()) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("Sentry 项目响应不是数组"));
        return out;
    }
    const QJsonArray arr = doc.array();
    const int limit = qMin(int(arr.size()), kObsOpsMaxListItems);
    out.reserve(limit);
    for (int i = 0; i < limit; ++i) {
        const QJsonObject obj = arr.at(i).toObject();
        const QJsonObject org = obj.value(QStringLiteral("organization")).toObject();
        SentryProject item;
        item.id = obj.value(QStringLiteral("id")).toString();
        if (item.id.isEmpty() && obj.value(QStringLiteral("id")).isDouble())
            item.id = QString::number(quesail::jsonInteger(obj.value(QStringLiteral("id")), 0));
        item.orgSlug = org.value(QStringLiteral("slug")).toString();
        item.slug = obj.value(QStringLiteral("slug")).toString();
        item.name = obj.value(QStringLiteral("name")).toString();
        item.platform = obj.value(QStringLiteral("platform")).toString();
        item.status = obj.value(QStringLiteral("status")).toString();
        item.rawJson = boundedPrettyJson(obj);
        out.append(item);
    }
    return out;
}

QVector<SentryIssue> parseSentryIssuesJson(const QByteArray &json, QString *errorOut) {
    QVector<SentryIssue> out;
    QJsonDocument doc;
    if (!parseJsonDocument(json, &doc, errorOut))
        return out;
    if (!doc.isArray()) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("Sentry Issue 响应不是数组"));
        return out;
    }
    const QJsonArray arr = doc.array();
    const int limit = qMin(int(arr.size()), kObsOpsMaxListItems);
    out.reserve(limit);
    for (int i = 0; i < limit; ++i) {
        const QJsonObject obj = arr.at(i).toObject();
        const QJsonObject proj = obj.value(QStringLiteral("project")).toObject();
        SentryIssue item;
        item.id = obj.value(QStringLiteral("id")).toString();
        if (item.id.isEmpty() && obj.value(QStringLiteral("id")).isDouble())
            item.id = QString::number(quesail::jsonInteger(obj.value(QStringLiteral("id")), 0));
        item.shortId = obj.value(QStringLiteral("shortId")).toString();
        item.title = obj.value(QStringLiteral("title")).toString();
        item.culprit = obj.value(QStringLiteral("culprit")).toString();
        item.level = obj.value(QStringLiteral("level")).toString();
        item.status = obj.value(QStringLiteral("status")).toString();
        const QJsonValue countVal = obj.value(QStringLiteral("count"));
        item.count = countVal.isString()
                         ? countVal.toString()
                         : QString::number(quesail::jsonInteger(countVal, 0));
        item.userCount = quesail::jsonInteger(obj.value(QStringLiteral("userCount")), 0);
        item.lastSeen = obj.value(QStringLiteral("lastSeen")).toString();
        item.firstSeen = obj.value(QStringLiteral("firstSeen")).toString();
        item.projectSlug = proj.value(QStringLiteral("slug")).toString();
        item.rawJson = boundedPrettyJson(obj);
        out.append(item);
    }
    return out;
}

QVector<SentryEvent> parseSentryEventsJson(const QByteArray &json, QString *errorOut) {
    QVector<SentryEvent> out;
    QJsonDocument doc;
    if (!parseJsonDocument(json, &doc, errorOut))
        return out;
    if (!doc.isArray()) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("Sentry 事件响应不是数组"));
        return out;
    }
    const QJsonArray arr = doc.array();
    const int limit = qMin(int(arr.size()), kObsOpsMaxListItems);
    out.reserve(limit);
    for (int i = 0; i < limit; ++i) {
        const QJsonObject obj = arr.at(i).toObject();
        SentryEvent item;
        item.id = obj.value(QStringLiteral("id")).toString();
        item.eventId = obj.value(QStringLiteral("eventID")).toString();
        if (item.eventId.isEmpty())
            item.eventId = obj.value(QStringLiteral("eventId")).toString();
        item.title = obj.value(QStringLiteral("title")).toString();
        item.message = obj.value(QStringLiteral("message")).toString();
        item.platform = obj.value(QStringLiteral("platform")).toString();
        item.dateCreated = obj.value(QStringLiteral("dateCreated")).toString();
        const QJsonArray tags = obj.value(QStringLiteral("tags")).toArray();
        for (int t = 0; t < int(tags.size()); ++t) {
            const QJsonObject tagObj = tags.at(t).toObject();
            if (tagObj.value(QStringLiteral("key")).toString() == QLatin1String("environment")) {
                item.environment = tagObj.value(QStringLiteral("value")).toString();
                break;
            }
        }
        item.rawJson = boundedPrettyJson(obj);
        out.append(item);
    }
    return out;
}

QVector<PyroscopeApp> parsePyroscopeAppsJson(const QByteArray &json, QString *errorOut) {
    QVector<PyroscopeApp> out;
    QJsonDocument doc;
    if (!parseJsonDocument(json, &doc, errorOut))
        return out;

    QJsonArray arr;
    if (doc.isArray()) {
        arr = doc.array();
    } else if (doc.isObject()) {
        const QJsonValue appsVal = doc.object().value(QStringLiteral("apps"));
        if (appsVal.isArray())
            arr = appsVal.toArray();
    }
    if (arr.isEmpty() && !doc.isArray() && !(doc.isObject() && doc.object().contains(QStringLiteral("apps")))) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("Pyroscope 应用列表格式无效"));
        return out;
    }

    const int limit = qMin(int(arr.size()), kObsOpsMaxListItems);
    out.reserve(limit);
    for (int i = 0; i < limit; ++i) {
        const QJsonValue val = arr.at(i);
        PyroscopeApp item;
        if (val.isString()) {
            item.name = val.toString();
        } else if (val.isObject()) {
            const QJsonObject obj = val.toObject();
            item.name = obj.value(QStringLiteral("name")).toString();
            item.spyName = obj.value(QStringLiteral("spyName")).toString();
            item.units = obj.value(QStringLiteral("units")).toString();
            const QJsonValue sr = obj.value(QStringLiteral("sampleRate"));
            if (sr.isDouble())
                item.sampleRate = QString::number(quesail::jsonInteger(sr, 0));
            else if (sr.isString())
                item.sampleRate = sr.toString();
            item.rawJson = boundedPrettyJson(obj);
        }
        if (!item.name.isEmpty())
            out.append(item);
    }
    return out;
}

QVector<PyroscopeApp> parsePyroscopeLabelValuesJson(const QByteArray &json, QString *errorOut) {
    QVector<PyroscopeApp> out;
    QJsonDocument doc;
    if (!parseJsonDocument(json, &doc, errorOut))
        return out;
    if (!doc.isObject()) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("Pyroscope LabelValues 响应格式无效"));
        return out;
    }
    const QJsonArray names = doc.object().value(QStringLiteral("names")).toArray();
    const int limit = qMin(int(names.size()), kObsOpsMaxListItems);
    out.reserve(limit);
    for (int i = 0; i < limit; ++i) {
        const QString name = names.at(i).toString().trimmed();
        if (name.isEmpty())
            continue;
        PyroscopeApp item;
        item.name = name;
        out.append(item);
    }
    return out;
}

PyroscopeFlamebearerResult parsePyroscopeFlamebearerJson(const QByteArray &json, QString *errorOut) {
    PyroscopeFlamebearerResult res;
    QJsonDocument doc;
    if (!parseJsonDocument(json, &doc, errorOut))
        return res;
    if (!doc.isObject()) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("Pyroscope Flamebearer 响应格式无效"));
        return res;
    }

    const QJsonObject root = doc.object();
    const QJsonObject fb = root.value(QStringLiteral("flamebearer")).isObject()
                               ? root.value(QStringLiteral("flamebearer")).toObject()
                               : root;
    const QJsonObject metadata = root.value(QStringLiteral("metadata")).toObject();

    res.numTicks = quesail::jsonInteger(fb.value(QStringLiteral("numTicks")), 0);
    res.units = fb.value(QStringLiteral("units")).toString();
    if (res.units.isEmpty())
        res.units = metadata.value(QStringLiteral("units")).toString();
    res.name = metadata.value(QStringLiteral("name")).toString();
    res.rawJson = boundedPrettyJson(doc);

    const QJsonArray names = fb.value(QStringLiteral("names")).toArray();
    const QJsonArray levels = fb.value(QStringLiteral("levels")).toArray();
    const QString format = fb.value(QStringLiteral("format")).toString();
    const int step = (format == QLatin1String("double")) ? 7 : 4;
    const int nameOffset = (step == 7) ? 6 : 3;

    if (names.isEmpty() || levels.isEmpty()) {
        if (errorOut && !fb.contains(QStringLiteral("levels")))
            *errorOut = quesail::trText(QStringLiteral("响应中缺少 flamebearer levels 字段"));
        return res;
    }

    struct FuncAccum {
        qint64 selfSamples = 0;
        qint64 totalSamples = 0;
        QVector<QPair<qint64, qint64>> seenIntervals;
    };
    QHash<int, FuncAccum> accum;
    qint64 rootTotal = 0;

    for (int lvl = 0; lvl < int(levels.size()); ++lvl) {
        const QJsonArray levelArr = levels.at(lvl).toArray();
        qint64 prev = 0;
        for (int i = 0; i + step - 1 < int(levelArr.size()); i += step) {
            const qint64 delta = quesail::jsonInteger(levelArr.at(i), 0);
            const qint64 total = quesail::jsonInteger(levelArr.at(i + 1), 0);
            const qint64 self = quesail::jsonInteger(levelArr.at(i + 2), 0);
            const int nameIdx = int(quesail::jsonInteger(levelArr.at(i + nameOffset), -1));

            const qint64 start = prev + delta;
            const qint64 end = start + total;
            prev = end;

            if (lvl == 0)
                rootTotal += total;
            if (nameIdx < 0 || nameIdx >= int(names.size()))
                continue;

            FuncAccum &entry = accum[nameIdx];
            entry.selfSamples += self;

            bool coveredByAncestor = false;
            if (total > 0) {
                for (int k = 0; k < int(entry.seenIntervals.size()); ++k) {
                    const auto &iv = entry.seenIntervals.at(k);
                    if (iv.first <= start && end <= iv.second) {
                        coveredByAncestor = true;
                        break;
                    }
                }
                if (!coveredByAncestor) {
                    entry.totalSamples += total;
                    entry.seenIntervals.append(qMakePair(start, end));
                }
            }
        }
    }

    const qint64 denominator = res.numTicks > 0 ? res.numTicks : rootTotal;
    if (res.numTicks <= 0)
        res.numTicks = rootTotal;

    QVector<PyroscopeTopFunction> rows;
    rows.reserve(int(accum.size()));
    for (auto it = accum.constBegin(); it != accum.constEnd(); ++it) {
        const QString funcName = names.at(it.key()).toString();
        if (funcName.isEmpty())
            continue;
        PyroscopeTopFunction fn;
        fn.functionName = funcName;
        fn.selfSamples = it.value().selfSamples;
        fn.totalSamples = it.value().totalSamples;
        if (denominator > 0) {
            fn.selfPercent = (double(fn.selfSamples) * 100.0) / double(denominator);
            fn.totalPercent = (double(fn.totalSamples) * 100.0) / double(denominator);
        }
        rows.append(fn);
    }

    std::sort(rows.begin(), rows.end(), [](const PyroscopeTopFunction &a, const PyroscopeTopFunction &b) {
        if (a.selfSamples != b.selfSamples)
            return a.selfSamples > b.selfSamples;
        if (a.totalSamples != b.totalSamples)
            return a.totalSamples > b.totalSamples;
        return a.functionName < b.functionName;
    });

    if (int(rows.size()) > kObsOpsMaxTopFunctions)
        rows.resize(kObsOpsMaxTopFunctions);
    res.topFunctions = rows;
    return res;
}

bool testObsOpsConnection(const ConnectionProfile &profile,
                          QString *summaryOut,
                          QString *errorOut,
                          int timeoutMs) {
    HttpResponse res;
    switch (profile.driver) {
    case DatabaseKind::Alertmanager: {
        res = performHttpRequest(profile, "GET", QStringLiteral("/api/v2/status"), {}, {}, timeoutMs);
        if (!res.ok) {
            if (errorOut) *errorOut = res.error;
            return false;
        }
        QString parseErr;
        const QString ver = parseAlertmanagerStatusVersion(res.body, &parseErr);
        if (summaryOut) {
            *summaryOut = ver.isEmpty()
                              ? quesail::trText(QStringLiteral("Alertmanager 连接成功"))
                              : quesail::trText(QStringLiteral("Alertmanager %1")).arg(ver);
        }
        return true;
    }
    case DatabaseKind::Grafana: {
        res = performHttpRequest(profile, "GET", QStringLiteral("/api/health"), {}, {}, timeoutMs);
        if (!res.ok) {
            if (errorOut) *errorOut = res.error;
            return false;
        }
        QString parseErr;
        const QString info = parseGrafanaHealthJson(res.body, &parseErr);
        if (summaryOut) {
            *summaryOut = info.isEmpty()
                              ? quesail::trText(QStringLiteral("Grafana 连接成功"))
                              : quesail::trText(QStringLiteral("Grafana %1")).arg(info);
        }
        return true;
    }
    case DatabaseKind::Sentry: {
        res = performHttpRequest(profile, "GET", QStringLiteral("/api/0/projects/"), {}, {}, timeoutMs);
        if (!res.ok) {
            if (errorOut) *errorOut = res.error;
            return false;
        }
        QString parseErr;
        const QVector<SentryProject> projects = parseSentryProjectsJson(res.body, &parseErr);
        if (!parseErr.isEmpty()) {
            if (errorOut) *errorOut = parseErr;
            return false;
        }
        if (summaryOut) {
            *summaryOut = quesail::trText(QStringLiteral("Sentry 连接成功（%1 个项目）")).arg(int(projects.size()));
        }
        return true;
    }
    case DatabaseKind::Pyroscope: {
        res = performHttpRequest(profile, "GET", QStringLiteral("/ready"), {}, {}, timeoutMs);
        if (!res.ok) {
            if (errorOut) *errorOut = res.error;
            return false;
        }
        if (summaryOut)
            *summaryOut = quesail::trText(QStringLiteral("Pyroscope 服务就绪"));
        return true;
    }
    default:
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("不支持的观测运维引擎"));
        return false;
    }
}

QVector<AlertmanagerAlert> fetchAlertmanagerAlerts(const ConnectionProfile &profile,
                                                   QString *errorOut,
                                                   int timeoutMs) {
    const HttpResponse res = performHttpRequest(profile, "GET", QStringLiteral("/api/v2/alerts"), {}, {}, timeoutMs);
    if (!res.ok) {
        if (errorOut) *errorOut = res.error;
        return {};
    }
    return parseAlertmanagerAlertsJson(res.body, errorOut);
}

QVector<AlertmanagerSilence> fetchAlertmanagerSilences(const ConnectionProfile &profile,
                                                       QString *errorOut,
                                                       int timeoutMs) {
    const HttpResponse res = performHttpRequest(profile, "GET", QStringLiteral("/api/v2/silences"), {}, {}, timeoutMs);
    if (!res.ok) {
        if (errorOut) *errorOut = res.error;
        return {};
    }
    return parseAlertmanagerSilencesJson(res.body, errorOut);
}

QString createAlertmanagerSilence(const ConnectionProfile &profile,
                                  const QVector<AlertmanagerSilenceMatcher> &matchers,
                                  const QString &createdBy,
                                  const QString &comment,
                                  int durationMinutes,
                                  QString *errorOut,
                                  int timeoutMs) {
    if (matchers.isEmpty()) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("至少需要一条匹配条件"));
        return {};
    }
    const QByteArray payload = buildAlertmanagerSilencePayload(matchers, createdBy, comment, durationMinutes);
    const HttpResponse res = performHttpRequest(profile, "POST", QStringLiteral("/api/v2/silences"), {}, payload, timeoutMs);
    if (!res.ok) {
        if (errorOut) *errorOut = res.error;
        return {};
    }
    return parseAlertmanagerSilenceCreatedId(res.body, errorOut);
}

bool expireAlertmanagerSilence(const ConnectionProfile &profile,
                               const QString &silenceId,
                               QString *errorOut,
                               int timeoutMs) {
    const QString id = silenceId.trimmed();
    if (id.isEmpty()) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("静默规则 ID 不能为空"));
        return false;
    }
    const QString encodedId = QString::fromUtf8(QUrl::toPercentEncoding(id));
    const HttpResponse res = performHttpRequest(profile, "DELETE", QStringLiteral("/api/v2/silence/") + encodedId, {}, {}, timeoutMs);
    if (!res.ok) {
        if (errorOut) *errorOut = res.error;
        return false;
    }
    return true;
}

QVector<GrafanaSearchItem> fetchGrafanaSearch(const ConnectionProfile &profile,
                                              const QString &query,
                                              QString *errorOut,
                                              int timeoutMs) {
    QVector<QPair<QString, QString>> params;
    if (!query.trimmed().isEmpty())
        params.append(qMakePair(QStringLiteral("query"), query.trimmed()));
    const HttpResponse res = performHttpRequest(profile, "GET", QStringLiteral("/api/search"), params, {}, timeoutMs);
    if (!res.ok) {
        if (errorOut) *errorOut = res.error;
        return {};
    }
    return parseGrafanaSearchJson(res.body, errorOut);
}

QVector<GrafanaDataSource> fetchGrafanaDataSources(const ConnectionProfile &profile,
                                                   QString *errorOut,
                                                   int timeoutMs) {
    const HttpResponse res = performHttpRequest(profile, "GET", QStringLiteral("/api/datasources"), {}, {}, timeoutMs);
    if (!res.ok) {
        if (errorOut) *errorOut = res.error;
        return {};
    }
    return parseGrafanaDataSourcesJson(res.body, errorOut);
}

QVector<GrafanaAlertRule> fetchGrafanaAlertRules(const ConnectionProfile &profile,
                                                 QString *errorOut,
                                                 int timeoutMs) {
    const HttpResponse res = performHttpRequest(profile, "GET", QStringLiteral("/api/v1/provisioning/alert-rules"), {}, {}, timeoutMs);
    if (!res.ok) {
        if (errorOut) *errorOut = res.error;
        return {};
    }
    return parseGrafanaAlertRulesJson(res.body, errorOut);
}

QByteArray fetchGrafanaDashboardJson(const ConnectionProfile &profile,
                                     const QString &uid,
                                     QString *errorOut,
                                     int timeoutMs) {
    const QString trimmedUid = uid.trimmed();
    if (trimmedUid.isEmpty()) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("仪表盘 UID 不能为空"));
        return {};
    }
    const QString encodedUid = QString::fromUtf8(QUrl::toPercentEncoding(trimmedUid));
    const HttpResponse res = performHttpRequest(profile, "GET", QStringLiteral("/api/dashboards/uid/") + encodedUid, {}, {}, timeoutMs);
    if (!res.ok) {
        if (errorOut) *errorOut = res.error;
        return {};
    }
    QJsonParseError pe;
    const QJsonDocument doc = QJsonDocument::fromJson(res.body, &pe);
    if (pe.error == QJsonParseError::NoError && !doc.isNull())
        return doc.toJson(QJsonDocument::Indented);
    return res.body;
}

QVector<SentryProject> fetchSentryProjects(const ConnectionProfile &profile,
                                           QString *errorOut,
                                           int timeoutMs) {
    const HttpResponse res = performHttpRequest(profile, "GET", QStringLiteral("/api/0/projects/"), {}, {}, timeoutMs);
    if (!res.ok) {
        if (errorOut) *errorOut = res.error;
        return {};
    }
    return parseSentryProjectsJson(res.body, errorOut);
}

QVector<SentryIssue> fetchSentryIssues(const ConnectionProfile &profile,
                                       const QString &orgSlug,
                                       const QString &projectSlug,
                                       const QString &query,
                                       QString *errorOut,
                                       int timeoutMs) {
    const QString org = orgSlug.trimmed();
    const QString proj = projectSlug.trimmed();
    if (org.isEmpty() || proj.isEmpty()) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("组织或项目标识不能为空"));
        return {};
    }
    const QString path = QStringLiteral("/api/0/projects/") +
                         QString::fromUtf8(QUrl::toPercentEncoding(org)) +
                         QLatin1Char('/') +
                         QString::fromUtf8(QUrl::toPercentEncoding(proj)) +
                         QStringLiteral("/issues/");
    QVector<QPair<QString, QString>> params;
    if (!query.trimmed().isEmpty())
        params.append(qMakePair(QStringLiteral("query"), query.trimmed()));
    const HttpResponse res = performHttpRequest(profile, "GET", path, params, {}, timeoutMs);
    if (!res.ok) {
        if (errorOut) *errorOut = res.error;
        return {};
    }
    return parseSentryIssuesJson(res.body, errorOut);
}

QVector<SentryEvent> fetchSentryEvents(const ConnectionProfile &profile,
                                       const QString &issueId,
                                       QString *errorOut,
                                       int timeoutMs) {
    const QString id = issueId.trimmed();
    if (id.isEmpty()) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("Issue ID 不能为空"));
        return {};
    }
    const QString path = QStringLiteral("/api/0/issues/") +
                         QString::fromUtf8(QUrl::toPercentEncoding(id)) +
                         QStringLiteral("/events/");
    const HttpResponse res = performHttpRequest(profile, "GET", path, {}, {}, timeoutMs);
    if (!res.ok) {
        if (errorOut) *errorOut = res.error;
        return {};
    }
    return parseSentryEventsJson(res.body, errorOut);
}

bool updateSentryIssueStatus(const ConnectionProfile &profile,
                             const QString &issueId,
                             const QString &status,
                             QString *errorOut,
                             int timeoutMs) {
    const QString id = issueId.trimmed();
    const QString st = status.trimmed().toLower();
    if (id.isEmpty()) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("Issue ID 不能为空"));
        return false;
    }
    if (st != QLatin1String("resolved") && st != QLatin1String("ignored") && st != QLatin1String("unresolved")) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("无效的 Issue 状态：%1")).arg(status);
        return false;
    }
    QJsonObject payload;
    payload.insert(QStringLiteral("status"), st);
    const QString path = QStringLiteral("/api/0/issues/") +
                         QString::fromUtf8(QUrl::toPercentEncoding(id)) +
                         QLatin1Char('/');
    const HttpResponse res = performHttpRequest(profile, "PUT", path, {}, QJsonDocument(payload).toJson(QJsonDocument::Compact), timeoutMs);
    if (!res.ok) {
        if (errorOut) *errorOut = res.error;
        return false;
    }
    return true;
}

QVector<PyroscopeApp> fetchPyroscopeApps(const ConnectionProfile &profile,
                                         QString *errorOut,
                                         int timeoutMs) {
    const HttpResponse primary = performHttpRequest(profile, "GET", QStringLiteral("/api/v1/apps"), {}, {}, timeoutMs);
    if (primary.ok) {
        QString parseErr;
        const QVector<PyroscopeApp> apps = parsePyroscopeAppsJson(primary.body, &parseErr);
        if (parseErr.isEmpty())
            return apps;
    }

    QJsonObject body;
    body.insert(QStringLiteral("name"), QStringLiteral("service_name"));
    const HttpResponse fallback = performHttpRequest(
        profile,
        "POST",
        QStringLiteral("/querier.v1.QuerierService/LabelValues"),
        {},
        QJsonDocument(body).toJson(QJsonDocument::Compact),
        timeoutMs);
    if (fallback.ok) {
        return parsePyroscopeLabelValuesJson(fallback.body, errorOut);
    }

    if (errorOut)
        *errorOut = !primary.error.isEmpty() ? primary.error : fallback.error;
    return {};
}

PyroscopeFlamebearerResult fetchPyroscopeRender(const ConnectionProfile &profile,
                                                const QString &query,
                                                const QString &from,
                                                const QString &until,
                                                QString *errorOut,
                                                int timeoutMs) {
    const QString q = query.trimmed();
    if (q.isEmpty()) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("Pyroscope 查询表达式不能为空"));
        return {};
    }
    QVector<QPair<QString, QString>> params;
    params.append(qMakePair(QStringLiteral("query"), q));
    params.append(qMakePair(QStringLiteral("from"), from.trimmed().isEmpty() ? QStringLiteral("now-1h") : from.trimmed()));
    params.append(qMakePair(QStringLiteral("until"), until.trimmed().isEmpty() ? QStringLiteral("now") : until.trimmed()));
    params.append(qMakePair(QStringLiteral("format"), QStringLiteral("json")));
    const HttpResponse res = performHttpRequest(profile, "GET", QStringLiteral("/pyroscope/render"), params, {}, timeoutMs);
    if (!res.ok) {
        if (errorOut) *errorOut = res.error;
        return {};
    }
    return parsePyroscopeFlamebearerJson(res.body, errorOut);
}

} // namespace quesail
