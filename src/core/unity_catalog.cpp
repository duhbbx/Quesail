// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/unity_catalog.hpp"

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
#include <QSet>
#include <QStringList>
#include <QTimer>
#include <QUrl>
#include <QUrlQuery>

namespace quesail {
namespace {

constexpr const char *kUcApiPrefix = "/api/2.1/unity-catalog";
constexpr int kMaxUcPages = 10;

QString redactToken(QString text, const QString &token) {
    if (!token.isEmpty() && text.contains(token))
        text.replace(token, QStringLiteral("***"));
    return text;
}

QString trimTrailingSlashes(QString path) {
    while (path.endsWith(QLatin1Char('/')))
        path.chop(1);
    return path;
}

QString stripUcApiSuffix(QString path) {
    path = trimTrailingSlashes(std::move(path));
    const QString suffix = QString::fromLatin1(kUcApiPrefix);
    if (path.endsWith(suffix, Qt::CaseInsensitive))
        path = trimTrailingSlashes(path.left(int(path.size()) - int(suffix.size())));
    return path;
}

QString escapeSqlSingleQuoted(QString text) {
    text.replace(QLatin1Char('\''), QStringLiteral("''"));
    return text;
}

QString escapeSqlDoubleQuoted(QString text) {
    text.replace(QLatin1Char('"'), QStringLiteral("\"\""));
    return text;
}

QString escapeSparkBacktick(QString text) {
    text.replace(QLatin1Char('`'), QStringLiteral("``"));
    return text;
}

QString extractUcApiError(const QJsonObject &obj) {
    const QString message = obj.value(QStringLiteral("message")).toString().trimmed();
    const QString errorCode = obj.value(QStringLiteral("error_code")).toString().trimmed();
    if (!errorCode.isEmpty() && !message.isEmpty())
        return errorCode + QStringLiteral(": ") + message;
    if (!message.isEmpty())
        return message;
    if (!errorCode.isEmpty())
        return errorCode;
    return {};
}

bool parseUcObjectRoot(const QByteArray &json,
                       const QString &expectedArrayKey,
                       const QString &entityLabel,
                       QJsonArray &itemsOut,
                       QString *errorOut,
                       QString *nextPageTokenOut) {
    if (nextPageTokenOut)
        nextPageTokenOut->clear();
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(json, &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) {
        if (errorOut) {
            *errorOut = quesail::trText(QStringLiteral("%1响应不是合法 JSON：%2"))
                            .arg(entityLabel, err.errorString());
        }
        return false;
    }

    const QJsonObject root = doc.object();
    const QJsonValue arrVal = root.value(expectedArrayKey);
    if (!arrVal.isArray()) {
        const QString apiErr = extractUcApiError(root);
        if (!apiErr.isEmpty()) {
            if (errorOut)
                *errorOut = apiErr;
            return false;
        }
        // Unity Catalog OSS may omit empty collection arrays and return `{}`.
        itemsOut = QJsonArray{};
        if (nextPageTokenOut)
            *nextPageTokenOut = root.value(QStringLiteral("next_page_token")).toString();
        return true;
    }

    itemsOut = arrVal.toArray();
    if (nextPageTokenOut)
        *nextPageTokenOut = root.value(QStringLiteral("next_page_token")).toString();
    return true;
}

struct HttpResponse {
    bool ok = false;
    int statusCode = 0;
    QByteArray body;
    QString error;
};

HttpResponse executeUcGet(const QUrl &url, const QString &bearerToken, int timeoutMs) {
    HttpResponse res;
    if (!url.isValid() || (url.scheme() != QLatin1String("http") && url.scheme() != QLatin1String("https"))) {
        res.error = quesail::trText(QStringLiteral("无效的 Unity Catalog 地址：%1"))
                        .arg(redactToken(url.toString(), bearerToken));
        return res;
    }

    QNetworkAccessManager nam;
    QNetworkRequest req(url);
    req.setRawHeader("Accept", "application/json");
    if (!bearerToken.isEmpty())
        req.setRawHeader("Authorization", QByteArray("Bearer ") + bearerToken.toUtf8());

    QNetworkReply *reply = nam.get(req);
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
        if (qint64(bodyBuf.size()) + qint64(chunk.size()) > kUnityCatalogMaxResponseBytes) {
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
        if (qint64(bodyBuf.size()) + qint64(tail.size()) > kUnityCatalogMaxResponseBytes) {
            oversized = true;
        } else {
            bodyBuf.append(tail);
        }
    }

    res.statusCode = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    res.body = bodyBuf;
    const QNetworkReply::NetworkError netErr = reply->error();
    const QString netErrStr = redactToken(reply->errorString(), bearerToken);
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
        QString detail;
        if (!res.body.isEmpty()) {
            QJsonParseError pe;
            const QJsonDocument doc = QJsonDocument::fromJson(res.body, &pe);
            if (pe.error == QJsonParseError::NoError && doc.isObject())
                detail = extractUcApiError(doc.object());
        }
        detail = redactToken(detail, bearerToken);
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
        res.error = quesail::trText(QStringLiteral("HTTP %1")).arg(res.statusCode);
        return res;
    }

    res.ok = true;
    return res;
}

QUrl buildEndpointUrl(const QString &baseUrl,
                      const char *resourcePath,
                      const QList<QPair<QString, QString>> &params,
                      const QString &pageToken) {
    QUrl url(baseUrl + QString::fromLatin1(kUcApiPrefix) + QString::fromLatin1(resourcePath));
    QUrlQuery query;
    for (int i = 0; i < int(params.size()); ++i)
        query.addQueryItem(params.at(i).first, params.at(i).second);
    if (!pageToken.isEmpty())
        query.addQueryItem(QStringLiteral("page_token"), pageToken);
    if (!query.isEmpty())
        url.setQuery(query);
    return url;
}

template <typename Item, typename ParseFn>
QVector<Item> fetchPaginatedList(const ConnectionProfile &profile,
                                 const char *resourcePath,
                                 const QList<QPair<QString, QString>> &params,
                                 ParseFn parseFn,
                                 QString *errorOut,
                                 int timeoutMs) {
    QVector<Item> out;
    const QString baseUrl = buildUnityCatalogBaseUrl(profile);
    if (baseUrl.isEmpty()) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("Unity Catalog 服务地址为空"));
        return out;
    }

    const QString token = profile.password;
    QString pageToken;
    QSet<QString> seenTokens;

    for (int page = 0; page < kMaxUcPages; ++page) {
        const QUrl url = buildEndpointUrl(baseUrl, resourcePath, params, pageToken);
        const HttpResponse resp = executeUcGet(url, token, timeoutMs);
        if (!resp.ok) {
            if (errorOut)
                *errorOut = resp.error;
            return out;
        }

        QString parseErr;
        QString nextToken;
        const QVector<Item> batch = parseFn(resp.body, &parseErr, &nextToken);
        if (!parseErr.isEmpty()) {
            if (errorOut)
                *errorOut = redactToken(parseErr, token);
            return out;
        }
        for (int i = 0; i < int(batch.size()); ++i)
            out.append(batch.at(i));

        if (nextToken.isEmpty() || seenTokens.contains(nextToken))
            break;
        seenTokens.insert(nextToken);
        pageToken = nextToken;
    }

    return out;
}

QString formatInputParamsSummary(const QJsonObject &funcObj) {
    const QJsonArray params =
        funcObj.value(QStringLiteral("input_params")).toObject().value(QStringLiteral("parameters")).toArray();
    if (params.isEmpty())
        return {};
    QStringList parts;
    parts.reserve(int(params.size()));
    for (int i = 0; i < int(params.size()); ++i) {
        const QJsonObject p = params.at(i).toObject();
        const QString name = p.value(QStringLiteral("name")).toString();
        QString type = p.value(QStringLiteral("type_text")).toString();
        if (type.isEmpty())
            type = p.value(QStringLiteral("type_name")).toString();
        if (!name.isEmpty() && !type.isEmpty())
            parts.append(name + QLatin1Char(' ') + type);
        else if (!type.isEmpty())
            parts.append(type);
        else if (!name.isEmpty())
            parts.append(name);
    }
    return parts.join(QStringLiteral(", "));
}

} // namespace

QString buildUnityCatalogBaseUrl(const ConnectionProfile &profile) {
    QString rawHost = !profile.transportHost.trimmed().isEmpty()
                          ? profile.transportHost.trimmed()
                          : profile.host.trimmed();
    if (rawHost.isEmpty())
        return {};

    const bool hasTransportOverride = !profile.transportHost.trimmed().isEmpty() && profile.transportPort > 0;
    const int profilePort = hasTransportOverride ? profile.transportPort : profile.port;
    const QString defaultScheme = profile.tls ? QStringLiteral("https") : QStringLiteral("http");

    QString dbPrefix;
    const QString trimmedDb = profile.database.trimmed();
    if (trimmedDb.startsWith(QLatin1Char('/')))
        dbPrefix = stripUcApiSuffix(trimmedDb);

    if (rawHost.startsWith(QLatin1String("http://"), Qt::CaseInsensitive) ||
        rawHost.startsWith(QLatin1String("https://"), Qt::CaseInsensitive)) {
        const QUrl parsed(rawHost);
        if (parsed.isValid() && !parsed.host().isEmpty()) {
            const QString scheme = parsed.scheme().toLower();
            QString hostOut = parsed.host();
            if (hostOut.contains(QLatin1Char(':')) && !hostOut.startsWith(QLatin1Char('[')))
                hostOut = QLatin1Char('[') + hostOut + QLatin1Char(']');
            const int port = hasTransportOverride
                                 ? profilePort
                                 : (parsed.port() > 0 ? parsed.port() : profilePort);
            const bool isDefaultPort = (scheme == QLatin1String("http") && port == 80) ||
                                       (scheme == QLatin1String("https") && port == 443);
            QString base = scheme + QStringLiteral("://") + hostOut;
            if (port > 0 && port <= 65535 && !isDefaultPort)
                base += QLatin1Char(':') + QString::number(port);
            QString path = stripUcApiSuffix(parsed.path());
            if (path.isEmpty() && !dbPrefix.isEmpty())
                path = dbPrefix;
            return base + path;
        }
    }

    rawHost = trimTrailingSlashes(std::move(rawHost));
    QString hostOnly = rawHost;
    QString inlinePath;
    const int slashIdx = rawHost.indexOf(QLatin1Char('/'));
    if (slashIdx >= 0) {
        hostOnly = rawHost.left(slashIdx);
        inlinePath = stripUcApiSuffix(rawHost.mid(slashIdx));
    }

    int port = profilePort;
    if (hostOnly.startsWith(QLatin1Char('['))) {
        const int closeIdx = hostOnly.indexOf(QLatin1Char(']'));
        if (closeIdx > 0) {
            const QString bracketHost = hostOnly.left(closeIdx + 1);
            if (closeIdx + 1 < int(hostOnly.size()) && hostOnly.at(closeIdx + 1) == QLatin1Char(':')) {
                bool ok = false;
                const int p = hostOnly.mid(closeIdx + 2).toInt(&ok);
                if (!hasTransportOverride && ok && p > 0 && p <= 65535)
                    port = p;
            }
            hostOnly = bracketHost;
        }
    } else if (hostOnly.count(QLatin1Char(':')) == 1) {
        const int colon = hostOnly.indexOf(QLatin1Char(':'));
        bool ok = false;
        const int p = hostOnly.mid(colon + 1).toInt(&ok);
        if (ok && p > 0 && p <= 65535) {
            hostOnly = hostOnly.left(colon);
            if (!hasTransportOverride)
                port = p;
        }
    } else if (hostOnly.contains(QLatin1Char(':'))) {
        hostOnly = QLatin1Char('[') + hostOnly + QLatin1Char(']');
    }

    const bool isDefaultPort = (defaultScheme == QLatin1String("http") && port == 80) ||
                               (defaultScheme == QLatin1String("https") && port == 443);
    QString base = defaultScheme + QStringLiteral("://") + hostOnly;
    if (port > 0 && port <= 65535 && !isDefaultPort)
        base += QLatin1Char(':') + QString::number(port);
    const QString path = !inlinePath.isEmpty() ? inlinePath : dbPrefix;
    return base + path;
}

QVector<UcCatalog> parseUcCatalogsJson(const QByteArray &json,
                                       QString *errorOut,
                                       QString *nextPageTokenOut) {
    QVector<UcCatalog> out;
    QJsonArray items;
    if (!parseUcObjectRoot(json, QStringLiteral("catalogs"),
                           quesail::trText(QStringLiteral("Catalog")),
                           items, errorOut, nextPageTokenOut)) {
        return out;
    }

    out.reserve(int(items.size()));
    for (int i = 0; i < int(items.size()); ++i) {
        const QJsonObject obj = items.at(i).toObject();
        UcCatalog c;
        c.name = obj.value(QStringLiteral("name")).toString();
        c.comment = obj.value(QStringLiteral("comment")).toString();
        c.owner = obj.value(QStringLiteral("owner")).toString();
        c.storageRoot = obj.value(QStringLiteral("storage_root")).toString();
        c.catalogType = obj.value(QStringLiteral("catalog_type")).toString();
        c.createdAtMs = quesail::jsonInteger(obj.value(QStringLiteral("created_at")), 0);
        c.updatedAtMs = quesail::jsonInteger(obj.value(QStringLiteral("updated_at")), 0);
        if (!c.name.isEmpty())
            out.append(std::move(c));
    }
    return out;
}

QVector<UcSchema> parseUcSchemasJson(const QByteArray &json,
                                     QString *errorOut,
                                     QString *nextPageTokenOut) {
    QVector<UcSchema> out;
    QJsonArray items;
    if (!parseUcObjectRoot(json, QStringLiteral("schemas"),
                           quesail::trText(QStringLiteral("Schema")),
                           items, errorOut, nextPageTokenOut)) {
        return out;
    }

    out.reserve(int(items.size()));
    for (int i = 0; i < int(items.size()); ++i) {
        const QJsonObject obj = items.at(i).toObject();
        UcSchema s;
        s.name = obj.value(QStringLiteral("name")).toString();
        s.catalogName = obj.value(QStringLiteral("catalog_name")).toString();
        s.fullName = obj.value(QStringLiteral("full_name")).toString();
        if (s.fullName.isEmpty() && !s.name.isEmpty()) {
            s.fullName = s.catalogName.isEmpty()
                             ? s.name
                             : (s.catalogName + QLatin1Char('.') + s.name);
        }
        s.comment = obj.value(QStringLiteral("comment")).toString();
        s.owner = obj.value(QStringLiteral("owner")).toString();
        s.storageRoot = obj.value(QStringLiteral("storage_root")).toString();
        s.createdAtMs = quesail::jsonInteger(obj.value(QStringLiteral("created_at")), 0);
        s.updatedAtMs = quesail::jsonInteger(obj.value(QStringLiteral("updated_at")), 0);
        if (!s.name.isEmpty())
            out.append(std::move(s));
    }
    return out;
}

QVector<UcTable> parseUcTablesJson(const QByteArray &json,
                                   QString *errorOut,
                                   QString *nextPageTokenOut) {
    QVector<UcTable> out;
    QJsonArray items;
    if (!parseUcObjectRoot(json, QStringLiteral("tables"),
                           quesail::trText(QStringLiteral("数据表")),
                           items, errorOut, nextPageTokenOut)) {
        return out;
    }

    out.reserve(int(items.size()));
    for (int i = 0; i < int(items.size()); ++i) {
        const QJsonObject obj = items.at(i).toObject();
        UcTable t;
        t.name = obj.value(QStringLiteral("name")).toString();
        t.catalogName = obj.value(QStringLiteral("catalog_name")).toString();
        t.schemaName = obj.value(QStringLiteral("schema_name")).toString();
        t.fullName = obj.value(QStringLiteral("full_name")).toString();
        if (t.fullName.isEmpty() && !t.name.isEmpty()) {
            QStringList parts;
            if (!t.catalogName.isEmpty())
                parts.append(t.catalogName);
            if (!t.schemaName.isEmpty())
                parts.append(t.schemaName);
            parts.append(t.name);
            t.fullName = parts.join(QLatin1Char('.'));
        }
        t.tableType = obj.value(QStringLiteral("table_type")).toString();
        t.dataSourceFormat = obj.value(QStringLiteral("data_source_format")).toString();
        t.storageLocation = obj.value(QStringLiteral("storage_location")).toString();
        t.comment = obj.value(QStringLiteral("comment")).toString();
        t.owner = obj.value(QStringLiteral("owner")).toString();
        t.createdAtMs = quesail::jsonInteger(obj.value(QStringLiteral("created_at")), 0);
        t.updatedAtMs = quesail::jsonInteger(obj.value(QStringLiteral("updated_at")), 0);

        const QJsonArray cols = obj.value(QStringLiteral("columns")).toArray();
        t.columns.reserve(int(cols.size()));
        for (int j = 0; j < int(cols.size()); ++j) {
            const QJsonObject colObj = cols.at(j).toObject();
            UcColumn col;
            col.name = colObj.value(QStringLiteral("name")).toString();
            col.typeName = colObj.value(QStringLiteral("type_name")).toString();
            col.typeText = colObj.value(QStringLiteral("type_text")).toString();
            if (col.typeText.isEmpty())
                col.typeText = col.typeName;
            col.nullable = colObj.value(QStringLiteral("nullable")).toBool(true);
            col.position = int(quesail::jsonInteger(colObj.value(QStringLiteral("position")), j));
            col.comment = colObj.value(QStringLiteral("comment")).toString();
            if (!col.name.isEmpty())
                t.columns.append(std::move(col));
        }

        if (!t.name.isEmpty())
            out.append(std::move(t));
    }
    return out;
}

QVector<UcVolume> parseUcVolumesJson(const QByteArray &json,
                                     QString *errorOut,
                                     QString *nextPageTokenOut) {
    QVector<UcVolume> out;
    QJsonArray items;
    if (!parseUcObjectRoot(json, QStringLiteral("volumes"),
                           quesail::trText(QStringLiteral("Volume")),
                           items, errorOut, nextPageTokenOut)) {
        return out;
    }

    out.reserve(int(items.size()));
    for (int i = 0; i < int(items.size()); ++i) {
        const QJsonObject obj = items.at(i).toObject();
        UcVolume v;
        v.name = obj.value(QStringLiteral("name")).toString();
        v.catalogName = obj.value(QStringLiteral("catalog_name")).toString();
        v.schemaName = obj.value(QStringLiteral("schema_name")).toString();
        v.fullName = obj.value(QStringLiteral("full_name")).toString();
        if (v.fullName.isEmpty() && !v.name.isEmpty()) {
            QStringList parts;
            if (!v.catalogName.isEmpty())
                parts.append(v.catalogName);
            if (!v.schemaName.isEmpty())
                parts.append(v.schemaName);
            parts.append(v.name);
            v.fullName = parts.join(QLatin1Char('.'));
        }
        v.volumeType = obj.value(QStringLiteral("volume_type")).toString();
        v.storageLocation = obj.value(QStringLiteral("storage_location")).toString();
        v.comment = obj.value(QStringLiteral("comment")).toString();
        v.owner = obj.value(QStringLiteral("owner")).toString();
        v.createdAtMs = quesail::jsonInteger(obj.value(QStringLiteral("created_at")), 0);
        v.updatedAtMs = quesail::jsonInteger(obj.value(QStringLiteral("updated_at")), 0);
        if (!v.name.isEmpty())
            out.append(std::move(v));
    }
    return out;
}

QVector<UcFunction> parseUcFunctionsJson(const QByteArray &json,
                                         QString *errorOut,
                                         QString *nextPageTokenOut) {
    QVector<UcFunction> out;
    QJsonArray items;
    if (!parseUcObjectRoot(json, QStringLiteral("functions"),
                           quesail::trText(QStringLiteral("函数")),
                           items, errorOut, nextPageTokenOut)) {
        return out;
    }

    out.reserve(int(items.size()));
    for (int i = 0; i < int(items.size()); ++i) {
        const QJsonObject obj = items.at(i).toObject();
        UcFunction f;
        f.name = obj.value(QStringLiteral("name")).toString();
        f.catalogName = obj.value(QStringLiteral("catalog_name")).toString();
        f.schemaName = obj.value(QStringLiteral("schema_name")).toString();
        f.fullName = obj.value(QStringLiteral("full_name")).toString();
        if (f.fullName.isEmpty() && !f.name.isEmpty()) {
            QStringList parts;
            if (!f.catalogName.isEmpty())
                parts.append(f.catalogName);
            if (!f.schemaName.isEmpty())
                parts.append(f.schemaName);
            parts.append(f.name);
            f.fullName = parts.join(QLatin1Char('.'));
        }
        f.dataType = obj.value(QStringLiteral("data_type")).toString();
        f.fullDataType = obj.value(QStringLiteral("full_data_type")).toString();
        f.routineBody = obj.value(QStringLiteral("routine_body")).toString();
        f.routineDefinition = obj.value(QStringLiteral("routine_definition")).toString();
        f.parameterStyle = obj.value(QStringLiteral("parameter_style")).toString();
        f.inputParamsSummary = formatInputParamsSummary(obj);
        f.comment = obj.value(QStringLiteral("comment")).toString();
        f.owner = obj.value(QStringLiteral("owner")).toString();
        f.createdAtMs = quesail::jsonInteger(obj.value(QStringLiteral("created_at")), 0);
        f.updatedAtMs = quesail::jsonInteger(obj.value(QStringLiteral("updated_at")), 0);
        if (!f.name.isEmpty())
            out.append(std::move(f));
    }
    return out;
}

QString buildUcDuckDbSnippet(const ConnectionProfile &profile, const UcTable &table) {
    const QString baseUrl = buildUnityCatalogBaseUrl(profile);
    const QString catalog = table.catalogName.isEmpty() ? QStringLiteral("unity") : table.catalogName;
    const QString schema = table.schemaName.isEmpty() ? QStringLiteral("default") : table.schemaName;
    const QString name = table.name.isEmpty() ? QStringLiteral("table_name") : table.name;

    QStringList lines;
    lines.append(QStringLiteral("INSTALL uc_catalog;"));
    lines.append(QStringLiteral("LOAD uc_catalog;"));
    lines.append(QStringLiteral("INSTALL delta;"));
    lines.append(QStringLiteral("LOAD delta;"));
    lines.append(QString());
    lines.append(QStringLiteral("CREATE OR REPLACE SECRET uc_secret ("));
    lines.append(QStringLiteral("    TYPE UC,"));
    // Never embed real credentials into generated SQL snippets.
    lines.append(QStringLiteral("    TOKEN '<YOUR_TOKEN>',"));
    lines.append(QStringLiteral("    ENDPOINT '%1',").arg(escapeSqlSingleQuoted(baseUrl)));
    lines.append(QStringLiteral("    AWS_REGION 'us-east-1'"));
    lines.append(QStringLiteral(");"));
    lines.append(QString());
    lines.append(QStringLiteral("ATTACH '%1' AS \"%2\" (TYPE UC_CATALOG);")
                     .arg(escapeSqlSingleQuoted(catalog), escapeSqlDoubleQuoted(catalog)));
    lines.append(QStringLiteral("SELECT * FROM \"%1\".\"%2\".\"%3\" LIMIT 100;")
                     .arg(escapeSqlDoubleQuoted(catalog),
                          escapeSqlDoubleQuoted(schema),
                          escapeSqlDoubleQuoted(name)));
    if (!table.storageLocation.isEmpty()) {
        lines.append(QString());
        lines.append(QStringLiteral("-- SELECT * FROM delta_scan('%1') LIMIT 100;")
                         .arg(escapeSqlSingleQuoted(table.storageLocation)));
    }
    return lines.join(QLatin1Char('\n'));
}

QString buildUcSparkSqlSnippet(const UcTable &table) {
    const QString catalog = table.catalogName.isEmpty() ? QStringLiteral("unity") : table.catalogName;
    const QString schema = table.schemaName.isEmpty() ? QStringLiteral("default") : table.schemaName;
    const QString name = table.name.isEmpty() ? QStringLiteral("table_name") : table.name;

    const QString qualified = QStringLiteral("`%1`.`%2`.`%3`")
                                  .arg(escapeSparkBacktick(catalog),
                                       escapeSparkBacktick(schema),
                                       escapeSparkBacktick(name));
    QStringList lines;
    lines.append(QStringLiteral("SELECT * FROM %1 LIMIT 100;").arg(qualified));
    lines.append(QStringLiteral("DESCRIBE EXTENDED %1;").arg(qualified));
    if (!table.storageLocation.isEmpty())
        lines.append(QStringLiteral("-- LOCATION '%1'").arg(escapeSqlSingleQuoted(table.storageLocation)));
    return lines.join(QLatin1Char('\n'));
}

bool testUnityCatalogConnection(const ConnectionProfile &profile,
                                QString *summaryOut,
                                QString *errorOut,
                                int timeoutMs) {
    QString err;
    const QVector<UcCatalog> catalogs = listUcCatalogs(profile, &err, timeoutMs);
    if (!err.isEmpty()) {
        if (errorOut)
            *errorOut = err;
        return false;
    }
    if (summaryOut) {
        *summaryOut = quesail::trText(QStringLiteral("连接成功，共 %1 个 Catalog"))
                          .arg(int(catalogs.size()));
    }
    return true;
}

QVector<UcCatalog> listUcCatalogs(const ConnectionProfile &profile,
                                  QString *errorOut,
                                  int timeoutMs) {
    return fetchPaginatedList<UcCatalog>(
        profile,
        "/catalogs",
        {},
        [](const QByteArray &body, QString *err, QString *nextToken) {
            return parseUcCatalogsJson(body, err, nextToken);
        },
        errorOut,
        timeoutMs);
}

QVector<UcSchema> listUcSchemas(const ConnectionProfile &profile,
                                const QString &catalogName,
                                QString *errorOut,
                                int timeoutMs) {
    if (catalogName.trimmed().isEmpty()) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("Catalog 名称不能为空"));
        return {};
    }
    return fetchPaginatedList<UcSchema>(
        profile,
        "/schemas",
        {{QStringLiteral("catalog_name"), catalogName}},
        [](const QByteArray &body, QString *err, QString *nextToken) {
            return parseUcSchemasJson(body, err, nextToken);
        },
        errorOut,
        timeoutMs);
}

QVector<UcTable> listUcTables(const ConnectionProfile &profile,
                              const QString &catalogName,
                              const QString &schemaName,
                              QString *errorOut,
                              int timeoutMs) {
    if (catalogName.trimmed().isEmpty() || schemaName.trimmed().isEmpty()) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("Catalog 和 Schema 名称不能为空"));
        return {};
    }
    return fetchPaginatedList<UcTable>(
        profile,
        "/tables",
        {{QStringLiteral("catalog_name"), catalogName},
         {QStringLiteral("schema_name"), schemaName}},
        [](const QByteArray &body, QString *err, QString *nextToken) {
            return parseUcTablesJson(body, err, nextToken);
        },
        errorOut,
        timeoutMs);
}

QVector<UcVolume> listUcVolumes(const ConnectionProfile &profile,
                                const QString &catalogName,
                                const QString &schemaName,
                                QString *errorOut,
                                int timeoutMs) {
    if (catalogName.trimmed().isEmpty() || schemaName.trimmed().isEmpty()) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("Catalog 和 Schema 名称不能为空"));
        return {};
    }
    return fetchPaginatedList<UcVolume>(
        profile,
        "/volumes",
        {{QStringLiteral("catalog_name"), catalogName},
         {QStringLiteral("schema_name"), schemaName}},
        [](const QByteArray &body, QString *err, QString *nextToken) {
            return parseUcVolumesJson(body, err, nextToken);
        },
        errorOut,
        timeoutMs);
}

QVector<UcFunction> listUcFunctions(const ConnectionProfile &profile,
                                    const QString &catalogName,
                                    const QString &schemaName,
                                    QString *errorOut,
                                    int timeoutMs) {
    if (catalogName.trimmed().isEmpty() || schemaName.trimmed().isEmpty()) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("Catalog 和 Schema 名称不能为空"));
        return {};
    }
    return fetchPaginatedList<UcFunction>(
        profile,
        "/functions",
        {{QStringLiteral("catalog_name"), catalogName},
         {QStringLiteral("schema_name"), schemaName}},
        [](const QByteArray &body, QString *err, QString *nextToken) {
            return parseUcFunctionsJson(body, err, nextToken);
        },
        errorOut,
        timeoutMs);
}

} // namespace quesail
