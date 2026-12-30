// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/cloud_platform_client.hpp"

#include "quesail/i18n.hpp"
#include "quesail/json_integer.hpp"
#include "quesail/types.hpp"

#include <QEventLoop>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QJsonValue>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPair>
#include <QSet>
#include <QTimer>
#include <QUrl>
#include <QUrlQuery>

#include <algorithm>
#include <cmath>

namespace quesail {
namespace {

constexpr int kMaxCloudPlatformRows = 1000;

QString redactSecret(QString text, const QString &secret) {
    if (!secret.isEmpty() && text.contains(secret)) {
        text.replace(secret, QStringLiteral("***"));
    }
    return text;
}

QString compactJson(const QJsonObject &obj) {
    return QString::fromUtf8(QJsonDocument(obj).toJson(QJsonDocument::Indented));
}

QString stripTrailingSlashes(QString text) {
    while (text.endsWith(QLatin1Char('/'))) {
        text.chop(1);
    }
    return text;
}

QString flattenValue(const QJsonValue &val) {
    if (val.isNull() || val.isUndefined())
        return {};
    if (val.isBool())
        return val.toBool() ? QStringLiteral("true") : QStringLiteral("false");
    if (val.isDouble()) {
        const double d = val.toDouble();
        if (!std::isfinite(d))
            return QStringLiteral("NaN");
        const double rounded = std::round(d);
        if (d == rounded && std::fabs(d) < 9.0e15)
            return QString::number(static_cast<qint64>(rounded));
        return QString::number(d, 'g', 12);
    }
    if (val.isString())
        return val.toString();
    if (val.isArray())
        return QString::fromUtf8(QJsonDocument(val.toArray()).toJson(QJsonDocument::Compact));
    if (val.isObject())
        return QString::fromUtf8(QJsonDocument(val.toObject()).toJson(QJsonDocument::Compact));
    return {};
}

bool parseJsonDocumentStrict(const QByteArray &json, QJsonDocument *docOut, QString *errorOut) {
    QJsonParseError pe;
    const QJsonDocument doc = QJsonDocument::fromJson(json, &pe);
    if (pe.error != QJsonParseError::NoError) {
        if (errorOut) {
            *errorOut = quesail::trText(QStringLiteral("JSON 解析失败：%1")).arg(pe.errorString());
        }
        return false;
    }
    if (docOut)
        *docOut = doc;
    return true;
}

QString extractApiError(const QByteArray &body, const QString &secret) {
    if (body.isEmpty())
        return {};
    QJsonParseError pe;
    const QJsonDocument doc = QJsonDocument::fromJson(body, &pe);
    if (pe.error == QJsonParseError::NoError && doc.isObject()) {
        const QJsonObject obj = doc.object();
        const QStringList keys = QStringList{
            QStringLiteral("message"),
            QStringLiteral("msg"),
            QStringLiteral("error_description"),
            QStringLiteral("error"),
            QStringLiteral("hint")
        };
        for (int i = 0; i < int(keys.size()); ++i) {
            const QJsonValue v = obj.value(keys.at(i));
            if (v.isString() && !v.toString().trimmed().isEmpty()) {
                return redactSecret(v.toString().trimmed(), secret);
            }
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

HttpResponse executeBoundedRequest(const QString &urlText,
                                   const QByteArray &method,
                                   const QString &secretToken,
                                   const QVector<QPair<QByteArray, QByteArray>> &extraHeaders,
                                   const QByteArray &payload,
                                   int timeoutMs,
                                   bool sendBearer = true) {
    HttpResponse res;
    const QUrl url(urlText);
    if (!url.isValid() ||
        (url.scheme() != QLatin1String("http") && url.scheme() != QLatin1String("https"))) {
        res.error = quesail::trText(QStringLiteral("无效的云平台 API 地址：%1")).arg(urlText);
        return res;
    }

    QNetworkAccessManager nam;
    QNetworkRequest req(url);
    req.setRawHeader("Accept", "application/json");
    if (sendBearer && !secretToken.isEmpty()) {
        req.setRawHeader("Authorization", QByteArray("Bearer ") + secretToken.toUtf8());
    }
    for (int i = 0; i < int(extraHeaders.size()); ++i) {
        req.setRawHeader(extraHeaders.at(i).first, extraHeaders.at(i).second);
    }

    QNetworkReply *reply = nullptr;
    if (method == "POST") {
        req.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
        reply = nam.post(req, payload);
    } else if (method == "DELETE") {
        reply = nam.deleteResource(req);
    } else if (method == "PUT") {
        req.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
        reply = nam.put(req, payload);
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
        if (qint64(bodyBuf.size()) + qint64(chunk.size()) > kCloudPlatformMaxResponseBytes) {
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
        if (qint64(bodyBuf.size()) + qint64(tail.size()) > kCloudPlatformMaxResponseBytes) {
            oversized = true;
        } else {
            bodyBuf.append(tail);
        }
    }

    res.statusCode = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    res.body = bodyBuf;
    const QNetworkReply::NetworkError netErr = reply->error();
    const QString netErrStr = redactSecret(reply->errorString(), secretToken);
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
        const QString apiDetail = extractApiError(res.body, secretToken);
        const QString detail = apiDetail.isEmpty() ? netErrStr : apiDetail;
        if (res.statusCode > 0) {
            res.error = quesail::trText(QStringLiteral("HTTP %1：%2")).arg(res.statusCode).arg(detail);
        } else {
            res.error = detail;
        }
        return res;
    }

    res.ok = true;
    return res;
}

QVector<QPair<QByteArray, QByteArray>> supabaseHeaders(const ConnectionProfile &profile,
                                                       bool openApiAccept = false) {
    QVector<QPair<QByteArray, QByteArray>> headers;
    if (!profile.password.isEmpty()) {
        headers.append(qMakePair(QByteArray("apikey"), profile.password.toUtf8()));
    }
    if (openApiAccept) {
        headers.append(qMakePair(QByteArray("Accept"), QByteArray("application/openapi+json, application/json")));
    }
    return headers;
}

QString encodeSegment(const QString &seg) {
    return QString::fromUtf8(QUrl::toPercentEncoding(seg));
}

void buildTabularPageFromObjects(const QJsonArray &arr, CloudPlatformPageResult &page) {
    QSet<QString> seenCols;
    const int total = int(arr.size());
    for (int i = 0; i < total; ++i) {
        if (!arr.at(i).isObject())
            continue;
        const QJsonObject obj = arr.at(i).toObject();
        for (auto it = obj.constBegin(); it != obj.constEnd(); ++it) {
            if (!seenCols.contains(it.key())) {
                seenCols.insert(it.key());
                page.columns.append(it.key());
            }
        }
    }

    for (int i = 0; i < total; ++i) {
        if (int(page.rows.size()) >= kMaxCloudPlatformRows) {
            page.truncated = true;
            break;
        }
        if (!arr.at(i).isObject())
            continue;
        const QJsonObject obj = arr.at(i).toObject();
        QStringList row;
        row.reserve(int(page.columns.size()));
        for (int c = 0; c < int(page.columns.size()); ++c) {
            row.append(flattenValue(obj.value(page.columns.at(c))));
        }
        page.rows.append(std::move(row));
        page.rawObjectsJson.append(compactJson(obj));
    }
}

QString extractSupabaseProjectRef(const QString &host) {
    const QString lower = host.trimmed().toLower();
    const QString suffix = QStringLiteral(".supabase.co");
    if (!lower.endsWith(suffix))
        return {};
    QString ref = host.trimmed().left(int(host.trimmed().size()) - int(suffix.size()));
    if (ref.startsWith(QLatin1String("db."), Qt::CaseInsensitive)) {
        ref = ref.mid(3);
    }
    if (ref.contains(QLatin1Char('.'))) {
        return {};
    }
    return ref;
}

CloudPlatformActionResult executeNeonEndpointAction(const ConnectionProfile &profile,
                                                    const QString &projectId,
                                                    const QString &endpointId,
                                                    const QString &action,
                                                    int timeoutMs) {
    CloudPlatformActionResult out;
    const QString baseUrl = buildCloudPlatformBaseUrl(profile);
    if (baseUrl.isEmpty()) {
        out.error = quesail::trText(QStringLiteral("无效的 Neon API 地址"));
        return out;
    }
    const QString pid = projectId.trimmed();
    const QString eid = endpointId.trimmed();
    if (pid.isEmpty() || eid.isEmpty()) {
        out.error = quesail::trText(QStringLiteral("Neon Project ID 与 Endpoint ID 不能为空"));
        return out;
    }
    const QString url = baseUrl + QStringLiteral("/api/v2/projects/%1/endpoints/%2/%3")
                                      .arg(encodeSegment(pid), encodeSegment(eid), action);
    const HttpResponse resp =
        executeBoundedRequest(url, "POST", profile.password, {}, QByteArrayLiteral("{}"), timeoutMs);
    out.statusCode = resp.statusCode;
    out.responseJson = QString::fromUtf8(resp.body);
    if (!resp.ok) {
        out.error = resp.error;
        return out;
    }
    out.ok = true;
    out.message = action == QLatin1String("start")
                      ? quesail::trText(QStringLiteral("已请求启动 Endpoint：%1")).arg(eid)
                      : quesail::trText(QStringLiteral("已请求挂起 Endpoint：%1")).arg(eid);
    return out;
}

} // namespace

QString buildCloudPlatformBaseUrl(const ConnectionProfile &profile) {
    QString rawHost = profile.host.trimmed();
    if (rawHost.isEmpty()) {
        if (profile.driver == DatabaseKind::Neon) {
            return QStringLiteral("https://console.neon.tech");
        }
        if (profile.driver == DatabaseKind::PocketBase) {
            return QStringLiteral("http://127.0.0.1:8090");
        }
        return {};
    }

    if (rawHost.startsWith(QLatin1String("http://"), Qt::CaseInsensitive) ||
        rawHost.startsWith(QLatin1String("https://"), Qt::CaseInsensitive)) {
        const QUrl parsed(rawHost);
        if (!parsed.isValid() || parsed.host().isEmpty())
            return {};
        QString base = parsed.scheme().toLower() + QStringLiteral("://") + parsed.host();
        const int defaultPort = (parsed.scheme().toLower() == QLatin1String("https")) ? 443 : 80;
        if (parsed.port() > 0 && parsed.port() != defaultPort) {
            base += QLatin1Char(':') + QString::number(parsed.port());
        }
        const QString path = stripTrailingSlashes(parsed.path());
        if (!path.isEmpty())
            base += path;
        return base;
    }

    const QString scheme = profile.tls ? QStringLiteral("https") : QStringLiteral("http");
    const int defaultPort = profile.tls ? 443 : 80;
    const int effectivePort = profile.port > 0 ? profile.port : defaultPort;

    // Strip any path suffix if user entered host/path
    QString hostOnly = stripTrailingSlashes(rawHost);
    QString pathSuffix;
    const int slashPos = hostOnly.indexOf(QLatin1Char('/'));
    if (slashPos >= 0) {
        pathSuffix = stripTrailingSlashes(hostOnly.mid(slashPos));
        hostOnly = hostOnly.left(slashPos);
    }

    QString out = scheme + QStringLiteral("://") + hostOnly;
    if (!hostOnly.contains(QLatin1Char(':')) && effectivePort != defaultPort) {
        out += QLatin1Char(':') + QString::number(effectivePort);
    }
    if (!pathSuffix.isEmpty()) {
        out += pathSuffix;
    }
    return stripTrailingSlashes(out);
}

QString buildSupabaseTableRowsUrl(const ConnectionProfile &profile,
                                  const QString &tableName,
                                  int limit,
                                  int offset) {
    const QString base = buildCloudPlatformBaseUrl(profile);
    const QString table = tableName.trimmed();
    if (base.isEmpty() || table.isEmpty())
        return {};
    const int boundedLimit = qBound(1, limit, kCloudPlatformMaxPageSize);
    const int boundedOffset = qMax(0, offset);
    QUrl url(base + QStringLiteral("/rest/v1/%1").arg(encodeSegment(table)));
    QUrlQuery q;
    q.addQueryItem(QStringLiteral("limit"), QString::number(boundedLimit));
    q.addQueryItem(QStringLiteral("offset"), QString::number(boundedOffset));
    url.setQuery(q);
    return url.toString(QUrl::FullyEncoded);
}

QString buildPocketBaseRecordsUrl(const ConnectionProfile &profile,
                                  const QString &collectionName,
                                  int page,
                                  int perPage,
                                  const QString &filter) {
    const QString base = buildCloudPlatformBaseUrl(profile);
    const QString col = collectionName.trimmed();
    if (base.isEmpty() || col.isEmpty())
        return {};
    const int boundedPage = qMax(1, page);
    const int boundedPerPage = qBound(1, perPage, kCloudPlatformMaxPageSize);
    QUrl url(base + QStringLiteral("/api/collections/%1/records").arg(encodeSegment(col)));
    QUrlQuery q;
    q.addQueryItem(QStringLiteral("page"), QString::number(boundedPage));
    q.addQueryItem(QStringLiteral("perPage"), QString::number(boundedPerPage));
    if (!filter.trimmed().isEmpty()) {
        q.addQueryItem(QStringLiteral("filter"), filter.trimmed());
    }
    url.setQuery(q);
    return url.toString(QUrl::FullyEncoded);
}

ConnectionProfile buildSupabasePgDraft(const ConnectionProfile &profile) {
    ConnectionProfile draft;
    draft.driver = DatabaseKind::PostgreSQL;
    draft.name = profile.name.trimmed().isEmpty()
                     ? QStringLiteral("Supabase PostgreSQL")
                     : profile.name.trimmed() + QStringLiteral(" (PG)");

    const QString baseUrl = buildCloudPlatformBaseUrl(profile);
    const QUrl parsed(baseUrl);
    const QString urlHost = parsed.isValid() && !parsed.host().isEmpty()
                                ? parsed.host()
                                : profile.host.trimmed();
    const QString ref = extractSupabaseProjectRef(urlHost);
    if (!ref.isEmpty()) {
        draft.host = QStringLiteral("db.%1.supabase.co").arg(ref);
    } else {
        draft.host = urlHost;
    }
    draft.port = 5432;
    draft.tls = true;
    draft.database = QStringLiteral("postgres");
    draft.user = profile.user.trimmed().isEmpty() ? QStringLiteral("postgres") : profile.user.trimmed();
    // Never copy Supabase API key into PostgreSQL password.
    draft.password.clear();
    draft.savePassword = false;
    draft.credentialSource = CredentialSource::Prompt;
    draft.environment = profile.environment;
    draft.groupId = profile.groupId;
    draft.notes = quesail::trText(
        QStringLiteral("由 Supabase 连接生成；请输入数据库密码（若使用 Supavisor 连接池，请改用 <role>.<project-ref> 与对应池化主机）。"));
    return draft;
}

ConnectionProfile buildNeonPgDraft(const ConnectionProfile &profile,
                                   const QString &endpointHost) {
    ConnectionProfile draft;
    draft.driver = DatabaseKind::PostgreSQL;
    draft.name = profile.name.trimmed().isEmpty()
                     ? QStringLiteral("Neon PostgreSQL")
                     : profile.name.trimmed() + QStringLiteral(" (PG)");
    draft.host = endpointHost.trimmed();
    draft.port = 5432;
    draft.tls = true;
    draft.database = profile.database.trimmed().isEmpty()
                         ? QStringLiteral("neondb")
                         : profile.database.trimmed();
    draft.user = profile.user.trimmed().isEmpty()
                     ? QStringLiteral("neondb_owner")
                     : profile.user.trimmed();
    // Never copy Neon API key into PostgreSQL password.
    draft.password.clear();
    draft.savePassword = false;
    draft.credentialSource = CredentialSource::Prompt;
    draft.environment = profile.environment;
    draft.groupId = profile.groupId;
    draft.notes = quesail::trText(
        QStringLiteral("由 Neon Endpoint 生成；已默认启用 TLS（端口 5432），请输入数据库角色密码。"));
    return draft;
}

QVector<CloudPlatformTableInfo> parseSupabaseOpenApiTablesJson(const QByteArray &json,
                                                               QString *errorOut) {
    QVector<CloudPlatformTableInfo> tables;
    QJsonDocument doc;
    if (!parseJsonDocumentStrict(json, &doc, errorOut))
        return tables;
    if (!doc.isObject()) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("Supabase OpenAPI 响应不是有效的 JSON 对象"));
        return tables;
    }

    const QJsonObject root = doc.object();
    QJsonObject defs = root.value(QStringLiteral("definitions")).toObject();
    if (defs.isEmpty()) {
        defs = root.value(QStringLiteral("components")).toObject()
                   .value(QStringLiteral("schemas")).toObject();
    }

    QSet<QString> seen;
    if (!defs.isEmpty()) {
        for (auto it = defs.constBegin(); it != defs.constEnd(); ++it) {
            const QString name = it.key().trimmed();
            if (name.isEmpty())
                continue;
            const QJsonObject schemaObj = it.value().toObject();
            CloudPlatformTableInfo info;
            info.name = name;
            info.schemaName = QStringLiteral("public");
            info.description = schemaObj.value(QStringLiteral("description")).toString();
            const QJsonObject props = schemaObj.value(QStringLiteral("properties")).toObject();
            for (auto pit = props.constBegin(); pit != props.constEnd(); ++pit) {
                info.columns.append(pit.key());
            }
            info.rawJson = compactJson(schemaObj);
            tables.append(std::move(info));
            seen.insert(name);
        }
    }

    const QJsonObject paths = root.value(QStringLiteral("paths")).toObject();
    for (auto it = paths.constBegin(); it != paths.constEnd(); ++it) {
        QString path = it.key().trimmed();
        if (!path.startsWith(QLatin1Char('/')) || path == QLatin1String("/"))
            continue;
        if (path.startsWith(QLatin1String("/rpc/"), Qt::CaseInsensitive))
            continue;
        const QString name = path.mid(1).trimmed();
        if (name.isEmpty() || name.contains(QLatin1Char('/')) || seen.contains(name))
            continue;
        CloudPlatformTableInfo info;
        info.name = name;
        info.schemaName = QStringLiteral("public");
        info.rawJson = compactJson(it.value().toObject());
        tables.append(std::move(info));
        seen.insert(name);
    }

    std::sort(tables.begin(), tables.end(), [](const CloudPlatformTableInfo &a, const CloudPlatformTableInfo &b) {
        return a.name.compare(b.name, Qt::CaseInsensitive) < 0;
    });
    return tables;
}

CloudPlatformPageResult parseSupabaseRowsJson(const QByteArray &json,
                                              int limit,
                                              int offset,
                                              QString *errorOut) {
    CloudPlatformPageResult page;
    page.perPage = qBound(1, limit, kCloudPlatformMaxPageSize);
    page.offset = qMax(0, offset);
    page.page = (page.offset / page.perPage) + 1;

    QJsonDocument doc;
    if (!parseJsonDocumentStrict(json, &doc, errorOut)) {
        if (errorOut)
            page.error = *errorOut;
        return page;
    }
    if (!doc.isArray()) {
        const QString msg = quesail::trText(QStringLiteral("Supabase 表记录响应不是 JSON 数组"));
        page.error = msg;
        if (errorOut)
            *errorOut = msg;
        return page;
    }

    const QJsonArray arr = doc.array();
    buildTabularPageFromObjects(arr, page);
    page.hasMore = int(arr.size()) >= page.perPage;
    page.ok = true;
    return page;
}

QVector<CloudPlatformStorageBucket> parseSupabaseBucketsJson(const QByteArray &json,
                                                             QString *errorOut) {
    QVector<CloudPlatformStorageBucket> buckets;
    QJsonDocument doc;
    if (!parseJsonDocumentStrict(json, &doc, errorOut))
        return buckets;
    if (!doc.isArray()) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("Supabase Storage Buckets 响应不是 JSON 数组"));
        return buckets;
    }

    const QJsonArray arr = doc.array();
    buckets.reserve(int(arr.size()));
    for (int i = 0; i < int(arr.size()); ++i) {
        if (!arr.at(i).isObject())
            continue;
        const QJsonObject obj = arr.at(i).toObject();
        CloudPlatformStorageBucket b;
        b.id = obj.value(QStringLiteral("id")).toString();
        b.name = obj.value(QStringLiteral("name")).toString();
        if (b.name.isEmpty())
            b.name = b.id;
        b.isPublic = obj.value(QStringLiteral("public")).toBool(false);
        b.createdAt = obj.value(QStringLiteral("created_at")).toString();
        b.updatedAt = obj.value(QStringLiteral("updated_at")).toString();
        const QJsonValue limitVal = obj.value(QStringLiteral("file_size_limit"));
        b.fileSizeLimit = limitVal.isNull() || limitVal.isUndefined() ? -1 : quesail::jsonInteger(limitVal, -1);
        b.rawJson = compactJson(obj);
        buckets.append(std::move(b));
    }
    return buckets;
}

QVector<CloudPlatformAuthUser> parseSupabaseAuthUsersJson(const QByteArray &json,
                                                          QString *errorOut) {
    QVector<CloudPlatformAuthUser> users;
    QJsonDocument doc;
    if (!parseJsonDocumentStrict(json, &doc, errorOut))
        return users;

    QJsonArray arr;
    if (doc.isArray()) {
        arr = doc.array();
    } else if (doc.isObject()) {
        arr = doc.object().value(QStringLiteral("users")).toArray();
    } else {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("Supabase Auth 用户响应格式无效"));
        return users;
    }

    users.reserve(int(arr.size()));
    for (int i = 0; i < int(arr.size()); ++i) {
        if (!arr.at(i).isObject())
            continue;
        const QJsonObject obj = arr.at(i).toObject();
        CloudPlatformAuthUser u;
        u.id = obj.value(QStringLiteral("id")).toString();
        u.email = obj.value(QStringLiteral("email")).toString();
        u.phone = obj.value(QStringLiteral("phone")).toString();
        u.role = obj.value(QStringLiteral("role")).toString();
        u.createdAt = obj.value(QStringLiteral("created_at")).toString();
        u.lastSignInAt = obj.value(QStringLiteral("last_sign_in_at")).toString();
        u.confirmed = !obj.value(QStringLiteral("email_confirmed_at")).toString().isEmpty() ||
                      !obj.value(QStringLiteral("confirmed_at")).toString().isEmpty();
        u.rawJson = compactJson(obj);
        users.append(std::move(u));
    }
    return users;
}

QVector<NeonProjectInfo> parseNeonProjectsJson(const QByteArray &json, QString *errorOut) {
    QVector<NeonProjectInfo> projects;
    QJsonDocument doc;
    if (!parseJsonDocumentStrict(json, &doc, errorOut))
        return projects;
    if (!doc.isObject()) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("Neon 项目响应不是 JSON 对象"));
        return projects;
    }

    const QJsonArray arr = doc.object().value(QStringLiteral("projects")).toArray();
    projects.reserve(int(arr.size()));
    for (int i = 0; i < int(arr.size()); ++i) {
        if (!arr.at(i).isObject())
            continue;
        const QJsonObject obj = arr.at(i).toObject();
        NeonProjectInfo p;
        p.id = obj.value(QStringLiteral("id")).toString();
        p.name = obj.value(QStringLiteral("name")).toString();
        p.regionId = obj.value(QStringLiteral("region_id")).toString();
        p.platformId = obj.value(QStringLiteral("platform_id")).toString();
        p.pgVersion = int(quesail::jsonInteger(obj.value(QStringLiteral("pg_version")), 0));
        p.createdAt = obj.value(QStringLiteral("created_at")).toString();
        p.rawJson = compactJson(obj);
        projects.append(std::move(p));
    }
    return projects;
}

QVector<NeonBranchInfo> parseNeonBranchesJson(const QByteArray &json, QString *errorOut) {
    QVector<NeonBranchInfo> branches;
    QJsonDocument doc;
    if (!parseJsonDocumentStrict(json, &doc, errorOut))
        return branches;
    if (!doc.isObject()) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("Neon 分支响应不是 JSON 对象"));
        return branches;
    }

    const QJsonArray arr = doc.object().value(QStringLiteral("branches")).toArray();
    branches.reserve(int(arr.size()));
    for (int i = 0; i < int(arr.size()); ++i) {
        if (!arr.at(i).isObject())
            continue;
        const QJsonObject obj = arr.at(i).toObject();
        NeonBranchInfo b;
        b.id = obj.value(QStringLiteral("id")).toString();
        b.projectId = obj.value(QStringLiteral("project_id")).toString();
        b.name = obj.value(QStringLiteral("name")).toString();
        b.isPrimary = obj.value(QStringLiteral("primary")).toBool(false);
        b.isDefault = obj.value(QStringLiteral("default")).toBool(false);
        b.currentState = obj.value(QStringLiteral("current_state")).toString();
        b.createdAt = obj.value(QStringLiteral("created_at")).toString();
        b.rawJson = compactJson(obj);
        branches.append(std::move(b));
    }
    return branches;
}

QVector<NeonEndpointInfo> parseNeonEndpointsJson(const QByteArray &json, QString *errorOut) {
    QVector<NeonEndpointInfo> endpoints;
    QJsonDocument doc;
    if (!parseJsonDocumentStrict(json, &doc, errorOut))
        return endpoints;
    if (!doc.isObject()) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("Neon Endpoint 响应不是 JSON 对象"));
        return endpoints;
    }

    const QJsonArray arr = doc.object().value(QStringLiteral("endpoints")).toArray();
    endpoints.reserve(int(arr.size()));
    for (int i = 0; i < int(arr.size()); ++i) {
        if (!arr.at(i).isObject())
            continue;
        const QJsonObject obj = arr.at(i).toObject();
        NeonEndpointInfo e;
        e.id = obj.value(QStringLiteral("id")).toString();
        e.projectId = obj.value(QStringLiteral("project_id")).toString();
        e.branchId = obj.value(QStringLiteral("branch_id")).toString();
        e.host = obj.value(QStringLiteral("host")).toString();
        e.type = obj.value(QStringLiteral("type")).toString();
        e.currentState = obj.value(QStringLiteral("current_state")).toString();
        e.disabled = obj.value(QStringLiteral("disabled")).toBool(false);
        e.poolerEnabled = obj.value(QStringLiteral("pooler_enabled")).toBool(false);
        e.minCu = obj.value(QStringLiteral("autoscaling_limit_min_cu")).toDouble(0.0);
        e.maxCu = obj.value(QStringLiteral("autoscaling_limit_max_cu")).toDouble(0.0);
        e.rawJson = compactJson(obj);
        endpoints.append(std::move(e));
    }
    return endpoints;
}

PocketBaseHealthInfo parsePocketBaseHealthJson(const QByteArray &json, QString *errorOut) {
    PocketBaseHealthInfo info;
    QJsonDocument doc;
    if (!parseJsonDocumentStrict(json, &doc, errorOut)) {
        if (errorOut)
            info.error = *errorOut;
        return info;
    }
    if (!doc.isObject()) {
        const QString msg = quesail::trText(QStringLiteral("PocketBase 健康检查响应不是 JSON 对象"));
        info.error = msg;
        if (errorOut)
            *errorOut = msg;
        return info;
    }
    const QJsonObject root = doc.object();
    info.code = int(quesail::jsonInteger(root.value(QStringLiteral("code")), 200));
    info.message = root.value(QStringLiteral("message")).toString();
    info.canBackup = root.value(QStringLiteral("data")).toObject().value(QStringLiteral("canBackup")).toBool(false);
    info.rawJson = compactJson(root);
    info.ok = (info.code >= 200 && info.code < 300);
    return info;
}

QVector<PocketBaseCollectionInfo> parsePocketBaseCollectionsJson(const QByteArray &json,
                                                                 QString *errorOut) {
    QVector<PocketBaseCollectionInfo> cols;
    QJsonDocument doc;
    if (!parseJsonDocumentStrict(json, &doc, errorOut))
        return cols;

    QJsonArray arr;
    if (doc.isArray()) {
        arr = doc.array();
    } else if (doc.isObject()) {
        arr = doc.object().value(QStringLiteral("items")).toArray();
    } else {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("PocketBase Collections 响应格式无效"));
        return cols;
    }

    cols.reserve(int(arr.size()));
    for (int i = 0; i < int(arr.size()); ++i) {
        if (!arr.at(i).isObject())
            continue;
        const QJsonObject obj = arr.at(i).toObject();
        PocketBaseCollectionInfo c;
        c.id = obj.value(QStringLiteral("id")).toString();
        c.name = obj.value(QStringLiteral("name")).toString();
        c.type = obj.value(QStringLiteral("type")).toString();
        c.isSystem = obj.value(QStringLiteral("system")).toBool(false);

        QJsonArray fields = obj.value(QStringLiteral("fields")).toArray();
        if (fields.isEmpty()) {
            fields = obj.value(QStringLiteral("schema")).toArray();
        }
        for (int f = 0; f < int(fields.size()); ++f) {
            const QString fname = fields.at(f).toObject().value(QStringLiteral("name")).toString();
            if (!fname.isEmpty())
                c.fieldNames.append(fname);
        }
        c.rawJson = compactJson(obj);
        cols.append(std::move(c));
    }
    return cols;
}

CloudPlatformPageResult parsePocketBaseRecordsJson(const QByteArray &json, QString *errorOut) {
    CloudPlatformPageResult page;
    QJsonDocument doc;
    if (!parseJsonDocumentStrict(json, &doc, errorOut)) {
        if (errorOut)
            page.error = *errorOut;
        return page;
    }
    if (!doc.isObject()) {
        const QString msg = quesail::trText(QStringLiteral("PocketBase 记录响应不是 JSON 对象"));
        page.error = msg;
        if (errorOut)
            *errorOut = msg;
        return page;
    }

    const QJsonObject root = doc.object();
    page.page = int(quesail::jsonInteger(root.value(QStringLiteral("page")), 1));
    page.perPage = int(quesail::jsonInteger(root.value(QStringLiteral("perPage")), kCloudPlatformDefaultPageSize));
    page.totalItems = quesail::jsonInteger(root.value(QStringLiteral("totalItems")), -1);
    page.totalPages = int(quesail::jsonInteger(root.value(QStringLiteral("totalPages")), -1));
    page.offset = qMax(0, (page.page - 1) * page.perPage);
    page.hasMore = (page.totalPages > 0) && (page.page < page.totalPages);

    const QJsonArray items = root.value(QStringLiteral("items")).toArray();
    buildTabularPageFromObjects(items, page);
    page.ok = true;
    return page;
}

bool testCloudPlatformConnection(const ConnectionProfile &profile,
                                 QString *summaryOut,
                                 QString *errorOut,
                                 int timeoutMs) {
    if (profile.driver == DatabaseKind::Supabase) {
        QString err;
        const auto tables = listSupabaseTables(profile, &err, timeoutMs);
        if (!err.isEmpty()) {
            if (errorOut)
                *errorOut = err;
            return false;
        }
        if (summaryOut) {
            *summaryOut = quesail::trText(QStringLiteral("Supabase 连接成功，共发现 %1 张表"))
                              .arg(int(tables.size()));
        }
        return true;
    }

    if (profile.driver == DatabaseKind::Neon) {
        QString err;
        const auto projects = listNeonProjects(profile, &err, timeoutMs);
        if (!err.isEmpty()) {
            if (errorOut)
                *errorOut = err;
            return false;
        }
        if (summaryOut) {
            *summaryOut = quesail::trText(QStringLiteral("Neon 连接成功，共发现 %1 个项目"))
                              .arg(int(projects.size()));
        }
        return true;
    }

    if (profile.driver == DatabaseKind::PocketBase) {
        const PocketBaseHealthInfo health = checkPocketBaseHealth(profile, timeoutMs);
        if (!health.ok) {
            if (errorOut)
                *errorOut = health.error.isEmpty() ? health.message : health.error;
            return false;
        }
        if (summaryOut) {
            *summaryOut = quesail::trText(QStringLiteral("PocketBase 连接成功：%1"))
                              .arg(health.message.isEmpty() ? QStringLiteral("OK") : health.message);
        }
        return true;
    }

    if (errorOut)
        *errorOut = quesail::trText(QStringLiteral("不支持的云平台连接类型"));
    return false;
}

QVector<CloudPlatformTableInfo> listSupabaseTables(const ConnectionProfile &profile,
                                                   QString *errorOut,
                                                   int timeoutMs) {
    const QString base = buildCloudPlatformBaseUrl(profile);
    if (base.isEmpty()) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("请填写 Supabase 项目 URL"));
        return {};
    }
    const QString url = base + QStringLiteral("/rest/v1/");
    const HttpResponse resp =
        executeBoundedRequest(url, "GET", profile.password, supabaseHeaders(profile, true), {}, timeoutMs);
    if (!resp.ok) {
        if (errorOut)
            *errorOut = resp.error;
        return {};
    }
    return parseSupabaseOpenApiTablesJson(resp.body, errorOut);
}

CloudPlatformPageResult fetchSupabaseRows(const ConnectionProfile &profile,
                                          const QString &tableName,
                                          int limit,
                                          int offset,
                                          int timeoutMs) {
    CloudPlatformPageResult page;
    const QString url = buildSupabaseTableRowsUrl(profile, tableName, limit, offset);
    if (url.isEmpty()) {
        page.error = quesail::trText(QStringLiteral("Supabase 项目 URL 或表名无效"));
        return page;
    }
    const HttpResponse resp =
        executeBoundedRequest(url, "GET", profile.password, supabaseHeaders(profile), {}, timeoutMs);
    if (!resp.ok) {
        page.error = resp.error;
        return page;
    }
    return parseSupabaseRowsJson(resp.body, limit, offset, &page.error);
}

QVector<CloudPlatformStorageBucket> listSupabaseBuckets(const ConnectionProfile &profile,
                                                        QString *errorOut,
                                                        int timeoutMs) {
    const QString base = buildCloudPlatformBaseUrl(profile);
    if (base.isEmpty()) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("请填写 Supabase 项目 URL"));
        return {};
    }
    const QString url = base + QStringLiteral("/storage/v1/bucket");
    const HttpResponse resp =
        executeBoundedRequest(url, "GET", profile.password, supabaseHeaders(profile), {}, timeoutMs);
    if (!resp.ok) {
        if (errorOut)
            *errorOut = resp.error;
        return {};
    }
    return parseSupabaseBucketsJson(resp.body, errorOut);
}

QVector<CloudPlatformAuthUser> listSupabaseAuthUsers(const ConnectionProfile &profile,
                                                     QString *errorOut,
                                                     int timeoutMs) {
    const QString base = buildCloudPlatformBaseUrl(profile);
    if (base.isEmpty()) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("请填写 Supabase 项目 URL"));
        return {};
    }
    const QString url = base + QStringLiteral("/auth/v1/admin/users?page=1&per_page=50");
    const HttpResponse resp =
        executeBoundedRequest(url, "GET", profile.password, supabaseHeaders(profile), {}, timeoutMs);
    if (!resp.ok) {
        if (errorOut)
            *errorOut = resp.error;
        return {};
    }
    return parseSupabaseAuthUsersJson(resp.body, errorOut);
}

QVector<NeonProjectInfo> listNeonProjects(const ConnectionProfile &profile,
                                          QString *errorOut,
                                          int timeoutMs) {
    const QString base = buildCloudPlatformBaseUrl(profile);
    if (base.isEmpty()) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("无效的 Neon API 地址"));
        return {};
    }
    const QString url = base + QStringLiteral("/api/v2/projects");
    const HttpResponse resp =
        executeBoundedRequest(url, "GET", profile.password, {}, {}, timeoutMs);
    if (!resp.ok) {
        if (errorOut)
            *errorOut = resp.error;
        return {};
    }
    return parseNeonProjectsJson(resp.body, errorOut);
}

QVector<NeonBranchInfo> listNeonBranches(const ConnectionProfile &profile,
                                         const QString &projectId,
                                         QString *errorOut,
                                         int timeoutMs) {
    const QString base = buildCloudPlatformBaseUrl(profile);
    const QString pid = projectId.trimmed();
    if (base.isEmpty() || pid.isEmpty()) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("Neon API 地址或 Project ID 无效"));
        return {};
    }
    const QString url = base + QStringLiteral("/api/v2/projects/%1/branches").arg(encodeSegment(pid));
    const HttpResponse resp =
        executeBoundedRequest(url, "GET", profile.password, {}, {}, timeoutMs);
    if (!resp.ok) {
        if (errorOut)
            *errorOut = resp.error;
        return {};
    }
    return parseNeonBranchesJson(resp.body, errorOut);
}

QVector<NeonEndpointInfo> listNeonEndpoints(const ConnectionProfile &profile,
                                            const QString &projectId,
                                            QString *errorOut,
                                            int timeoutMs) {
    const QString base = buildCloudPlatformBaseUrl(profile);
    const QString pid = projectId.trimmed();
    if (base.isEmpty() || pid.isEmpty()) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("Neon API 地址或 Project ID 无效"));
        return {};
    }
    const QString url = base + QStringLiteral("/api/v2/projects/%1/endpoints").arg(encodeSegment(pid));
    const HttpResponse resp =
        executeBoundedRequest(url, "GET", profile.password, {}, {}, timeoutMs);
    if (!resp.ok) {
        if (errorOut)
            *errorOut = resp.error;
        return {};
    }
    return parseNeonEndpointsJson(resp.body, errorOut);
}

CloudPlatformActionResult startNeonEndpoint(const ConnectionProfile &profile,
                                            const QString &projectId,
                                            const QString &endpointId,
                                            int timeoutMs) {
    return executeNeonEndpointAction(profile, projectId, endpointId, QStringLiteral("start"), timeoutMs);
}

CloudPlatformActionResult suspendNeonEndpoint(const ConnectionProfile &profile,
                                              const QString &projectId,
                                              const QString &endpointId,
                                              int timeoutMs) {
    return executeNeonEndpointAction(profile, projectId, endpointId, QStringLiteral("suspend"), timeoutMs);
}

PocketBaseHealthInfo checkPocketBaseHealth(const ConnectionProfile &profile, int timeoutMs) {
    PocketBaseHealthInfo info;
    const QString base = buildCloudPlatformBaseUrl(profile);
    if (base.isEmpty()) {
        info.error = quesail::trText(QStringLiteral("无效的 PocketBase 地址"));
        return info;
    }
    const QString url = base + QStringLiteral("/api/health");
    const HttpResponse resp =
        executeBoundedRequest(url, "GET", profile.password, {}, {}, timeoutMs, !profile.password.isEmpty());
    if (!resp.ok) {
        info.error = resp.error;
        return info;
    }
    return parsePocketBaseHealthJson(resp.body, &info.error);
}

QVector<PocketBaseCollectionInfo> listPocketBaseCollections(const ConnectionProfile &profile,
                                                            QString *errorOut,
                                                            int timeoutMs) {
    const QString base = buildCloudPlatformBaseUrl(profile);
    if (base.isEmpty()) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("无效的 PocketBase 地址"));
        return {};
    }
    const QString url = base + QStringLiteral("/api/collections?perPage=200");
    const HttpResponse resp =
        executeBoundedRequest(url, "GET", profile.password, {}, {}, timeoutMs, !profile.password.isEmpty());
    if (!resp.ok) {
        if (errorOut)
            *errorOut = resp.error;
        return {};
    }
    return parsePocketBaseCollectionsJson(resp.body, errorOut);
}

CloudPlatformPageResult listPocketBaseRecords(const ConnectionProfile &profile,
                                              const QString &collectionName,
                                              int page,
                                              int perPage,
                                              const QString &filter,
                                              int timeoutMs) {
    CloudPlatformPageResult out;
    const QString url = buildPocketBaseRecordsUrl(profile, collectionName, page, perPage, filter);
    if (url.isEmpty()) {
        out.error = quesail::trText(QStringLiteral("PocketBase 地址或 Collection 名称无效"));
        return out;
    }
    const HttpResponse resp =
        executeBoundedRequest(url, "GET", profile.password, {}, {}, timeoutMs, !profile.password.isEmpty());
    if (!resp.ok) {
        out.error = resp.error;
        return out;
    }
    return parsePocketBaseRecordsJson(resp.body, &out.error);
}

CloudPlatformActionResult createPocketBaseRecord(const ConnectionProfile &profile,
                                                 const QString &collectionName,
                                                 const QByteArray &jsonBody,
                                                 int timeoutMs) {
    CloudPlatformActionResult out;
    const QString base = buildCloudPlatformBaseUrl(profile);
    const QString col = collectionName.trimmed();
    if (base.isEmpty() || col.isEmpty()) {
        out.error = quesail::trText(QStringLiteral("PocketBase 地址或 Collection 名称无效"));
        return out;
    }
    QJsonParseError pe;
    const QJsonDocument doc = QJsonDocument::fromJson(jsonBody, &pe);
    if (pe.error != QJsonParseError::NoError || !doc.isObject()) {
        out.error = quesail::trText(QStringLiteral("新增记录的 JSON 内容必须是合法对象"));
        return out;
    }
    const QString url = base + QStringLiteral("/api/collections/%1/records").arg(encodeSegment(col));
    const HttpResponse resp = executeBoundedRequest(
        url, "POST", profile.password, {}, doc.toJson(QJsonDocument::Compact), timeoutMs, !profile.password.isEmpty());
    out.statusCode = resp.statusCode;
    out.responseJson = QString::fromUtf8(resp.body);
    if (!resp.ok) {
        out.error = resp.error;
        return out;
    }
    out.ok = true;
    out.message = quesail::trText(QStringLiteral("已创建记录"));
    return out;
}

CloudPlatformActionResult deletePocketBaseRecord(const ConnectionProfile &profile,
                                                 const QString &collectionName,
                                                 const QString &recordId,
                                                 int timeoutMs) {
    CloudPlatformActionResult out;
    const QString base = buildCloudPlatformBaseUrl(profile);
    const QString col = collectionName.trimmed();
    const QString rid = recordId.trimmed();
    if (base.isEmpty() || col.isEmpty() || rid.isEmpty()) {
        out.error = quesail::trText(QStringLiteral("PocketBase 地址、Collection 或记录 ID 不能为空"));
        return out;
    }
    const QString url = base + QStringLiteral("/api/collections/%1/records/%2")
                                   .arg(encodeSegment(col), encodeSegment(rid));
    const HttpResponse resp =
        executeBoundedRequest(url, "DELETE", profile.password, {}, {}, timeoutMs, !profile.password.isEmpty());
    out.statusCode = resp.statusCode;
    out.responseJson = QString::fromUtf8(resp.body);
    if (!resp.ok) {
        out.error = resp.error;
        return out;
    }
    out.ok = true;
    out.message = quesail::trText(QStringLiteral("已删除记录：%1")).arg(rid);
    return out;
}

} // namespace quesail
