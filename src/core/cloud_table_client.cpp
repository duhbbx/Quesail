// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/cloud_table_client.hpp"

#include "quesail/i18n.hpp"
#include "quesail/types.hpp"

#include <QElapsedTimer>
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
#include <QSaveFile>
#include <QSet>
#include <QTimer>
#include <QUrl>
#include <QUrlQuery>

#include <cmath>

namespace quesail {
namespace {

constexpr int kMaxCloudTableRows = 1000;
constexpr const char *kNotionApiVersion = "2022-06-28";

QString redactToken(QString text, const QString &token) {
    if (!token.isEmpty() && text.contains(token))
        text.replace(token, QStringLiteral("***"));
    return text;
}

QString redactSecrets(QString text, const QString &secretA, const QString &secretB) {
    text = redactToken(std::move(text), secretA);
    if (!secretB.isEmpty()) {
        text = redactToken(std::move(text), secretB);
        const QString encoded = QString::fromUtf8(QUrl::toPercentEncoding(secretB));
        text = redactToken(std::move(text), encoded);
    }
    return text;
}

bool isGoogleSheetsApiKeyAuth(const ConnectionProfile &profile) {
    return profile.user.compare(QLatin1String("apikey"), Qt::CaseInsensitive) == 0;
}

QString stripGoogleSheetsApiPath(QString path) {
    const int marker = path.indexOf(QStringLiteral("/v4/spreadsheets"), 0, Qt::CaseInsensitive);
    if (marker >= 0)
        path = path.left(marker);
    while (path.endsWith(QLatin1Char('/')))
        path.chop(1);
    return path;
}

QString defaultBaseUrlForKind(DatabaseKind kind) {
    switch (kind) {
    case DatabaseKind::FeishuBitable:
        return QStringLiteral("https://open.feishu.cn");
    case DatabaseKind::NotionDb:
        return QStringLiteral("https://api.notion.com");
    case DatabaseKind::Airtable:
        return QStringLiteral("https://api.airtable.com");
    case DatabaseKind::GoogleSheets:
        return QStringLiteral("https://sheets.googleapis.com");
    default:
        return {};
    }
}

QString numberValueToString(const QJsonValue &val) {
    const double d = val.toDouble();
    if (!std::isfinite(d))
        return QStringLiteral("NaN");
    const double rounded = std::round(d);
    if (d == rounded && std::fabs(d) < 9.0e15)
        return QString::number(static_cast<qint64>(rounded));
    return QString::number(d, 'g', 12);
}

QString flattenGenericJsonValue(const QJsonValue &val) {
    if (val.isNull() || val.isUndefined())
        return {};
    if (val.isBool())
        return val.toBool() ? QStringLiteral("true") : QStringLiteral("false");
    if (val.isDouble())
        return numberValueToString(val);
    if (val.isString())
        return val.toString();
    if (val.isArray()) {
        const QJsonArray arr = val.toArray();
        QStringList parts;
        parts.reserve(int(arr.size()));
        for (int i = 0; i < int(arr.size()); ++i) {
            const QString item = flattenGenericJsonValue(arr.at(i));
            if (!item.isEmpty())
                parts.append(item);
        }
        return parts.join(QStringLiteral(", "));
    }
    if (val.isObject()) {
        const QJsonObject obj = val.toObject();
        const QStringList preferredKeys = QStringList{
            QStringLiteral("plain_text"),
            QStringLiteral("text"),
            QStringLiteral("name"),
            QStringLiteral("label"),
            QStringLiteral("en_name"),
            QStringLiteral("title"),
            QStringLiteral("email"),
            QStringLiteral("url"),
            QStringLiteral("link"),
            QStringLiteral("value")
        };
        for (int i = 0; i < int(preferredKeys.size()); ++i) {
            const QJsonValue candidate = obj.value(preferredKeys.at(i));
            if (candidate.isString() && !candidate.toString().isEmpty())
                return candidate.toString();
            if (candidate.isDouble())
                return numberValueToString(candidate);
        }
        return QString::fromUtf8(QJsonDocument(obj).toJson(QJsonDocument::Compact));
    }
    return {};
}

QString flattenNotionRichTextArray(const QJsonArray &arr) {
    QStringList parts;
    parts.reserve(int(arr.size()));
    for (int i = 0; i < int(arr.size()); ++i) {
        const QJsonObject seg = arr.at(i).toObject();
        QString text = seg.value(QStringLiteral("plain_text")).toString();
        if (text.isEmpty())
            text = seg.value(QStringLiteral("text")).toObject().value(QStringLiteral("content")).toString();
        if (!text.isEmpty())
            parts.append(text);
    }
    return parts.join(QString());
}

QString flattenNotionDateObject(const QJsonObject &dateObj) {
    const QString start = dateObj.value(QStringLiteral("start")).toString();
    const QString end = dateObj.value(QStringLiteral("end")).toString();
    if (start.isEmpty())
        return {};
    if (!end.isEmpty())
        return start + QStringLiteral(" -> ") + end;
    return start;
}

QString flattenNotionProperty(const QJsonObject &prop) {
    const QString type = prop.value(QStringLiteral("type")).toString();
    if (type == QLatin1String("title"))
        return flattenNotionRichTextArray(prop.value(QStringLiteral("title")).toArray());
    if (type == QLatin1String("rich_text"))
        return flattenNotionRichTextArray(prop.value(QStringLiteral("rich_text")).toArray());
    if (type == QLatin1String("number")) {
        const QJsonValue num = prop.value(QStringLiteral("number"));
        return num.isDouble() ? numberValueToString(num) : QString();
    }
    if (type == QLatin1String("select"))
        return prop.value(QStringLiteral("select")).toObject().value(QStringLiteral("name")).toString();
    if (type == QLatin1String("multi_select")) {
        const QJsonArray arr = prop.value(QStringLiteral("multi_select")).toArray();
        QStringList names;
        names.reserve(int(arr.size()));
        for (int i = 0; i < int(arr.size()); ++i) {
            const QString n = arr.at(i).toObject().value(QStringLiteral("name")).toString();
            if (!n.isEmpty())
                names.append(n);
        }
        return names.join(QStringLiteral(", "));
    }
    if (type == QLatin1String("date"))
        return flattenNotionDateObject(prop.value(QStringLiteral("date")).toObject());
    if (type == QLatin1String("checkbox"))
        return prop.value(QStringLiteral("checkbox")).toBool() ? QStringLiteral("true") : QStringLiteral("false");
    if (type == QLatin1String("url"))
        return prop.value(QStringLiteral("url")).toString();
    if (type == QLatin1String("email"))
        return prop.value(QStringLiteral("email")).toString();
    if (type == QLatin1String("phone_number"))
        return prop.value(QStringLiteral("phone_number")).toString();
    if (type == QLatin1String("status"))
        return prop.value(QStringLiteral("status")).toObject().value(QStringLiteral("name")).toString();
    if (type == QLatin1String("people")) {
        const QJsonArray arr = prop.value(QStringLiteral("people")).toArray();
        QStringList names;
        names.reserve(int(arr.size()));
        for (int i = 0; i < int(arr.size()); ++i) {
            const QJsonObject person = arr.at(i).toObject();
            QString label = person.value(QStringLiteral("name")).toString();
            if (label.isEmpty())
                label = person.value(QStringLiteral("person")).toObject().value(QStringLiteral("email")).toString();
            if (label.isEmpty())
                label = person.value(QStringLiteral("id")).toString();
            if (!label.isEmpty())
                names.append(label);
        }
        return names.join(QStringLiteral(", "));
    }
    if (type == QLatin1String("formula")) {
        const QJsonObject f = prop.value(QStringLiteral("formula")).toObject();
        const QString fType = f.value(QStringLiteral("type")).toString();
        if (fType == QLatin1String("string"))
            return f.value(QStringLiteral("string")).toString();
        if (fType == QLatin1String("number")) {
            const QJsonValue n = f.value(QStringLiteral("number"));
            return n.isDouble() ? numberValueToString(n) : QString();
        }
        if (fType == QLatin1String("boolean"))
            return f.value(QStringLiteral("boolean")).toBool() ? QStringLiteral("true") : QStringLiteral("false");
        if (fType == QLatin1String("date"))
            return flattenNotionDateObject(f.value(QStringLiteral("date")).toObject());
        return flattenGenericJsonValue(f);
    }
    if (type == QLatin1String("created_time") || type == QLatin1String("last_edited_time"))
        return prop.value(type).toString();
    if (type == QLatin1String("created_by") || type == QLatin1String("last_edited_by")) {
        const QJsonObject user = prop.value(type).toObject();
        const QString name = user.value(QStringLiteral("name")).toString();
        return name.isEmpty() ? user.value(QStringLiteral("id")).toString() : name;
    }
    if (type == QLatin1String("files")) {
        const QJsonArray arr = prop.value(QStringLiteral("files")).toArray();
        QStringList names;
        names.reserve(int(arr.size()));
        for (int i = 0; i < int(arr.size()); ++i) {
            const QJsonObject f = arr.at(i).toObject();
            QString label = f.value(QStringLiteral("name")).toString();
            if (label.isEmpty())
                label = f.value(QStringLiteral("external")).toObject().value(QStringLiteral("url")).toString();
            if (label.isEmpty())
                label = f.value(QStringLiteral("file")).toObject().value(QStringLiteral("url")).toString();
            if (!label.isEmpty())
                names.append(label);
        }
        return names.join(QStringLiteral(", "));
    }
    if (type == QLatin1String("relation")) {
        const QJsonArray arr = prop.value(QStringLiteral("relation")).toArray();
        QStringList ids;
        ids.reserve(int(arr.size()));
        for (int i = 0; i < int(arr.size()); ++i) {
            const QString id = arr.at(i).toObject().value(QStringLiteral("id")).toString();
            if (!id.isEmpty())
                ids.append(id);
        }
        return ids.join(QStringLiteral(", "));
    }
    if (!type.isEmpty() && prop.contains(type))
        return flattenGenericJsonValue(prop.value(type));
    return {};
}

QString extractAirtableError(const QByteArray &json) {
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(json, &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject())
        return {};
    const QJsonValue errVal = doc.object().value(QStringLiteral("error"));
    if (errVal.isString())
        return errVal.toString().trimmed();
    if (errVal.isObject()) {
        const QJsonObject errObj = errVal.toObject();
        const QString msg = errObj.value(QStringLiteral("message")).toString().trimmed();
        const QString type = errObj.value(QStringLiteral("type")).toString().trimmed();
        if (!msg.isEmpty() && !type.isEmpty())
            return type + QStringLiteral(": ") + msg;
        if (!msg.isEmpty())
            return msg;
        if (!type.isEmpty())
            return type;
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
                                       const QVector<QPair<QByteArray, QByteArray>> &extraHeaders,
                                       const QByteArray &payload,
                                       int timeoutMs,
                                       const QString &extraSecretToRedact = {}) {
    HttpResponse res;
    const QUrl url(urlText);
    if (!url.isValid() || (url.scheme() != QLatin1String("http") && url.scheme() != QLatin1String("https"))) {
        res.error = quesail::trText(QStringLiteral("无效的云端表格 API 地址：%1"))
                        .arg(redactSecrets(urlText, bearerToken, extraSecretToRedact));
        return res;
    }

    QNetworkAccessManager nam;
    QNetworkRequest req(url);
    req.setRawHeader("Accept", "application/json");
    if (!bearerToken.isEmpty()) {
        req.setRawHeader("Authorization", QByteArray("Bearer ") + bearerToken.toUtf8());
    }
    for (int i = 0; i < int(extraHeaders.size()); ++i) {
        req.setRawHeader(extraHeaders.at(i).first, extraHeaders.at(i).second);
    }

    QNetworkReply *reply = nullptr;
    if (method == "POST") {
        req.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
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
        if (qint64(bodyBuf.size()) + qint64(chunk.size()) > kCloudTableMaxResponseBytes) {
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
        if (qint64(bodyBuf.size()) + qint64(tail.size()) > kCloudTableMaxResponseBytes) {
            oversized = true;
        } else {
            bodyBuf.append(tail);
        }
    }

    res.statusCode = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    res.body = bodyBuf;
    const QNetworkReply::NetworkError netErr = reply->error();
    const QString netErrStr = redactSecrets(reply->errorString(), bearerToken, extraSecretToRedact);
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
            const QString airErr = extractAirtableError(res.body);
            if (!airErr.isEmpty()) {
                detail = airErr;
            } else {
                QJsonParseError pe;
                const QJsonDocument doc = QJsonDocument::fromJson(res.body, &pe);
                if (pe.error == QJsonParseError::NoError && doc.isObject()) {
                    const QJsonObject obj = doc.object();
                    detail = obj.value(QStringLiteral("message")).toString().trimmed();
                    if (detail.isEmpty())
                        detail = obj.value(QStringLiteral("msg")).toString().trimmed();
                }
            }
        }
        detail = redactSecrets(detail, bearerToken, extraSecretToRedact);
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

QByteArray encodeCsvField(const QString &field) {
    bool needsQuotes = false;
    for (int i = 0; i < int(field.size()); ++i) {
        const QChar ch = field.at(i);
        if (ch == QLatin1Char(',') || ch == QLatin1Char('"') ||
            ch == QLatin1Char('\r') || ch == QLatin1Char('\n')) {
            needsQuotes = true;
            break;
        }
    }
    if (!needsQuotes)
        return field.toUtf8();
    QString escaped = field;
    escaped.replace(QLatin1Char('"'), QStringLiteral("\"\""));
    return (QLatin1Char('"') + escaped + QLatin1Char('"')).toUtf8();
}

} // namespace

QString buildCloudTableBaseUrl(const ConnectionProfile &profile) {
    QString rawHost = profile.host.trimmed();
    if (rawHost.isEmpty())
        return defaultBaseUrlForKind(profile.driver);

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
            if (port > 0 && !isDefaultPort)
                base += QLatin1Char(':') + QString::number(port);
            QString path = parsed.path();
            if (profile.driver == DatabaseKind::GoogleSheets)
                path = stripGoogleSheetsApiPath(path);
            while (path.endsWith(QLatin1Char('/')))
                path.chop(1);
            return base + path;
        }
    }

    if (profile.driver == DatabaseKind::GoogleSheets)
        rawHost = stripGoogleSheetsApiPath(rawHost);

    while (rawHost.endsWith(QLatin1Char('/')))
        rawHost.chop(1);

    // Strip any inline port if present when host is not IPv6 bracketed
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
    return base;
}

QString extractGoogleSpreadsheetId(const ConnectionProfile &profile) {
    const QString db = profile.database.trimmed();
    if (!db.isEmpty())
        return db;

    const QString rawHost = profile.host.trimmed();
    const QString marker = QStringLiteral("/v4/spreadsheets/");
    const int idx = rawHost.indexOf(marker, 0, Qt::CaseInsensitive);
    if (idx < 0)
        return {};

    QString tail = rawHost.mid(idx + int(marker.size()));
    int cut = int(tail.size());
    const int slash = tail.indexOf(QLatin1Char('/'));
    if (slash >= 0 && slash < cut)
        cut = slash;
    const int qmark = tail.indexOf(QLatin1Char('?'));
    if (qmark >= 0 && qmark < cut)
        cut = qmark;
    const int hash = tail.indexOf(QLatin1Char('#'));
    if (hash >= 0 && hash < cut)
        cut = hash;
    return QUrl::fromPercentEncoding(tail.left(cut).toUtf8()).trimmed();
}

QVector<CloudTableMeta> parseFeishuTablesJson(const QByteArray &json, QString *errorOut) {
    QVector<CloudTableMeta> out;
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(json, &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("飞书响应不是合法 JSON：%1")).arg(err.errorString());
        return out;
    }

    const QJsonObject root = doc.object();
    const int code = root.value(QStringLiteral("code")).toInt(0);
    if (code != 0) {
        if (errorOut) {
            const QString msg = root.value(QStringLiteral("msg")).toString().trimmed();
            *errorOut = msg.isEmpty()
                            ? quesail::trText(QStringLiteral("飞书接口返回错误码：%1")).arg(code)
                            : quesail::trText(QStringLiteral("飞书接口错误（%1）：%2")).arg(code).arg(msg);
        }
        return out;
    }

    const QJsonArray items = root.value(QStringLiteral("data")).toObject().value(QStringLiteral("items")).toArray();
    for (int i = 0; i < int(items.size()); ++i) {
        const QJsonObject item = items.at(i).toObject();
        CloudTableMeta meta;
        meta.id = item.value(QStringLiteral("table_id")).toString();
        meta.name = item.value(QStringLiteral("name")).toString();
        if (meta.name.isEmpty())
            meta.name = meta.id;
        const int rev = item.value(QStringLiteral("revision")).toInt(-1);
        if (rev >= 0)
            meta.description = quesail::trText(QStringLiteral("版本 %1")).arg(rev);
        if (!meta.id.isEmpty())
            out.append(std::move(meta));
    }
    return out;
}

CloudTablePage parseFeishuRecordsJson(const QByteArray &json, QString *errorOut) {
    CloudTablePage page;
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(json, &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) {
        page.error = quesail::trText(QStringLiteral("飞书记录响应不是合法 JSON：%1")).arg(err.errorString());
        if (errorOut)
            *errorOut = page.error;
        return page;
    }

    const QJsonObject root = doc.object();
    const int code = root.value(QStringLiteral("code")).toInt(0);
    if (code != 0) {
        const QString msg = root.value(QStringLiteral("msg")).toString().trimmed();
        page.error = msg.isEmpty()
                         ? quesail::trText(QStringLiteral("飞书接口返回错误码：%1")).arg(code)
                         : quesail::trText(QStringLiteral("飞书接口错误（%1）：%2")).arg(code).arg(msg);
        if (errorOut)
            *errorOut = page.error;
        return page;
    }

    const QJsonObject data = root.value(QStringLiteral("data")).toObject();
    page.hasMore = data.value(QStringLiteral("has_more")).toBool(false);
    page.nextCursor = data.value(QStringLiteral("page_token")).toString();

    const QJsonArray items = data.value(QStringLiteral("items")).toArray();
    QSet<QString> seenCols;
    bool hasRecordId = false;
    for (int i = 0; i < int(items.size()); ++i) {
        const QJsonObject item = items.at(i).toObject();
        if (!item.value(QStringLiteral("record_id")).toString().isEmpty())
            hasRecordId = true;
        const QJsonObject fields = item.value(QStringLiteral("fields")).toObject();
        for (auto it = fields.constBegin(); it != fields.constEnd(); ++it) {
            if (!seenCols.contains(it.key())) {
                seenCols.insert(it.key());
                page.columns.append(it.key());
            }
        }
    }
    if (hasRecordId)
        page.columns.prepend(QStringLiteral("record_id"));

    for (int i = 0; i < int(items.size()); ++i) {
        if (int(page.rows.size()) >= kMaxCloudTableRows) {
            page.truncated = true;
            break;
        }
        const QJsonObject item = items.at(i).toObject();
        const QJsonObject fields = item.value(QStringLiteral("fields")).toObject();
        QStringList row;
        row.reserve(int(page.columns.size()));
        for (int c = 0; c < int(page.columns.size()); ++c) {
            const QString col = page.columns.at(c);
            if (hasRecordId && c == 0)
                row.append(item.value(QStringLiteral("record_id")).toString());
            else
                row.append(flattenGenericJsonValue(fields.value(col)));
        }
        page.rows.append(std::move(row));
    }

    page.ok = true;
    return page;
}

QVector<CloudTableMeta> parseNotionDatabasesJson(const QByteArray &json, QString *errorOut) {
    QVector<CloudTableMeta> out;
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(json, &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("Notion 响应不是合法 JSON：%1")).arg(err.errorString());
        return out;
    }

    const QJsonObject root = doc.object();
    if (root.value(QStringLiteral("object")).toString() == QLatin1String("error")) {
        if (errorOut) {
            const QString msg = root.value(QStringLiteral("message")).toString().trimmed();
            *errorOut = msg.isEmpty() ? quesail::trText(QStringLiteral("Notion 接口返回错误")) : msg;
        }
        return out;
    }

    const QJsonArray results = root.value(QStringLiteral("results")).toArray();
    for (int i = 0; i < int(results.size()); ++i) {
        const QJsonObject obj = results.at(i).toObject();
        const QString objType = obj.value(QStringLiteral("object")).toString();
        if (!objType.isEmpty() && objType != QLatin1String("database"))
            continue;
        CloudTableMeta meta;
        meta.id = obj.value(QStringLiteral("id")).toString();
        meta.name = flattenNotionRichTextArray(obj.value(QStringLiteral("title")).toArray());
        if (meta.name.isEmpty())
            meta.name = meta.id;
        meta.description = flattenNotionRichTextArray(obj.value(QStringLiteral("description")).toArray());
        const QJsonObject props = obj.value(QStringLiteral("properties")).toObject();
        for (auto it = props.constBegin(); it != props.constEnd(); ++it)
            meta.fieldNames.append(it.key());
        if (!meta.id.isEmpty())
            out.append(std::move(meta));
    }
    return out;
}

CloudTablePage parseNotionQueryJson(const QByteArray &json, QString *errorOut) {
    CloudTablePage page;
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(json, &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) {
        page.error = quesail::trText(QStringLiteral("Notion 查询响应不是合法 JSON：%1")).arg(err.errorString());
        if (errorOut)
            *errorOut = page.error;
        return page;
    }

    const QJsonObject root = doc.object();
    if (root.value(QStringLiteral("object")).toString() == QLatin1String("error")) {
        const QString msg = root.value(QStringLiteral("message")).toString().trimmed();
        page.error = msg.isEmpty() ? quesail::trText(QStringLiteral("Notion 接口返回错误")) : msg;
        if (errorOut)
            *errorOut = page.error;
        return page;
    }

    page.hasMore = root.value(QStringLiteral("has_more")).toBool(false);
    const QJsonValue cursorVal = root.value(QStringLiteral("next_cursor"));
    page.nextCursor = cursorVal.isString() ? cursorVal.toString() : QString();

    const QJsonArray results = root.value(QStringLiteral("results")).toArray();
    QSet<QString> seenCols;
    for (int i = 0; i < int(results.size()); ++i) {
        const QJsonObject props = results.at(i).toObject().value(QStringLiteral("properties")).toObject();
        for (auto it = props.constBegin(); it != props.constEnd(); ++it) {
            if (!seenCols.contains(it.key())) {
                seenCols.insert(it.key());
                page.columns.append(it.key());
            }
        }
    }

    for (int i = 0; i < int(results.size()); ++i) {
        if (int(page.rows.size()) >= kMaxCloudTableRows) {
            page.truncated = true;
            break;
        }
        const QJsonObject props = results.at(i).toObject().value(QStringLiteral("properties")).toObject();
        QStringList row;
        row.reserve(int(page.columns.size()));
        for (int c = 0; c < int(page.columns.size()); ++c) {
            const QString col = page.columns.at(c);
            row.append(flattenNotionProperty(props.value(col).toObject()));
        }
        page.rows.append(std::move(row));
    }

    page.ok = true;
    return page;
}

QVector<CloudTableMeta> parseAirtableTablesJson(const QByteArray &json, QString *errorOut) {
    QVector<CloudTableMeta> out;
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(json, &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("Airtable 响应不是合法 JSON：%1")).arg(err.errorString());
        return out;
    }

    const QString airErr = extractAirtableError(json);
    if (!airErr.isEmpty()) {
        if (errorOut)
            *errorOut = airErr;
        return out;
    }

    const QJsonArray tables = doc.object().value(QStringLiteral("tables")).toArray();
    for (int i = 0; i < int(tables.size()); ++i) {
        const QJsonObject tbl = tables.at(i).toObject();
        CloudTableMeta meta;
        meta.id = tbl.value(QStringLiteral("id")).toString();
        meta.name = tbl.value(QStringLiteral("name")).toString();
        if (meta.name.isEmpty())
            meta.name = meta.id;
        meta.description = tbl.value(QStringLiteral("description")).toString();
        const QJsonArray fields = tbl.value(QStringLiteral("fields")).toArray();
        for (int j = 0; j < int(fields.size()); ++j) {
            const QString fname = fields.at(j).toObject().value(QStringLiteral("name")).toString();
            if (!fname.isEmpty())
                meta.fieldNames.append(fname);
        }
        if (!meta.id.isEmpty())
            out.append(std::move(meta));
    }
    return out;
}

CloudTablePage parseAirtableRecordsJson(const QByteArray &json, QString *errorOut) {
    CloudTablePage page;
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(json, &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) {
        page.error = quesail::trText(QStringLiteral("Airtable 记录响应不是合法 JSON：%1")).arg(err.errorString());
        if (errorOut)
            *errorOut = page.error;
        return page;
    }

    const QString airErr = extractAirtableError(json);
    if (!airErr.isEmpty()) {
        page.error = airErr;
        if (errorOut)
            *errorOut = airErr;
        return page;
    }

    const QJsonObject root = doc.object();
    page.nextCursor = root.value(QStringLiteral("offset")).toString();
    page.hasMore = !page.nextCursor.isEmpty();

    const QJsonArray records = root.value(QStringLiteral("records")).toArray();
    QSet<QString> seenCols;
    bool hasId = false;
    for (int i = 0; i < int(records.size()); ++i) {
        const QJsonObject rec = records.at(i).toObject();
        if (!rec.value(QStringLiteral("id")).toString().isEmpty())
            hasId = true;
        const QJsonObject fields = rec.value(QStringLiteral("fields")).toObject();
        for (auto it = fields.constBegin(); it != fields.constEnd(); ++it) {
            if (!seenCols.contains(it.key())) {
                seenCols.insert(it.key());
                page.columns.append(it.key());
            }
        }
    }
    if (hasId)
        page.columns.prepend(QStringLiteral("id"));

    for (int i = 0; i < int(records.size()); ++i) {
        if (int(page.rows.size()) >= kMaxCloudTableRows) {
            page.truncated = true;
            break;
        }
        const QJsonObject rec = records.at(i).toObject();
        const QJsonObject fields = rec.value(QStringLiteral("fields")).toObject();
        QStringList row;
        row.reserve(int(page.columns.size()));
        for (int c = 0; c < int(page.columns.size()); ++c) {
            const QString col = page.columns.at(c);
            if (hasId && c == 0)
                row.append(rec.value(QStringLiteral("id")).toString());
            else
                row.append(flattenGenericJsonValue(fields.value(col)));
        }
        page.rows.append(std::move(row));
    }

    page.ok = true;
    return page;
}

QVector<CloudTableMeta> parseGoogleSheetsMetaJson(const QByteArray &json, QString *errorOut) {
    QVector<CloudTableMeta> out;
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(json, &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("Google Sheets 响应不是合法 JSON：%1"))
                            .arg(err.errorString());
        return out;
    }

    const QString apiErr = extractAirtableError(json);
    if (!apiErr.isEmpty()) {
        if (errorOut)
            *errorOut = apiErr;
        return out;
    }

    const QJsonObject root = doc.object();
    const QString docTitle = root.value(QStringLiteral("properties"))
                                 .toObject()
                                 .value(QStringLiteral("title"))
                                 .toString()
                                 .trimmed();
    const QJsonArray sheets = root.value(QStringLiteral("sheets")).toArray();
    for (int i = 0; i < int(sheets.size()); ++i) {
        const QJsonObject props = sheets.at(i).toObject().value(QStringLiteral("properties")).toObject();
        const QString title = props.value(QStringLiteral("title")).toString();
        if (title.isEmpty())
            continue;
        CloudTableMeta meta;
        meta.id = title;
        meta.name = title;
        const QJsonObject grid = props.value(QStringLiteral("gridProperties")).toObject();
        const int rowCount = grid.value(QStringLiteral("rowCount")).toInt(0);
        const int colCount = grid.value(QStringLiteral("columnCount")).toInt(0);
        QString desc;
        if (!docTitle.isEmpty())
            desc = docTitle;
        if (rowCount > 0 && colCount > 0) {
            const QString sizeText =
                quesail::trText(QStringLiteral("%1 行 × %2 列")).arg(rowCount).arg(colCount);
            desc = desc.isEmpty() ? sizeText : (desc + QStringLiteral(" · ") + sizeText);
        }
        meta.description = desc;
        out.append(std::move(meta));
    }
    return out;
}

CloudTablePage parseGoogleSheetsValuesJson(const QByteArray &json,
                                           int startOffset,
                                           int pageSize,
                                           QString *errorOut) {
    CloudTablePage page;
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(json, &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) {
        page.error = quesail::trText(QStringLiteral("Google Sheets 数据响应不是合法 JSON：%1"))
                         .arg(err.errorString());
        if (errorOut)
            *errorOut = page.error;
        return page;
    }

    const QString apiErr = extractAirtableError(json);
    if (!apiErr.isEmpty()) {
        page.error = apiErr;
        if (errorOut)
            *errorOut = apiErr;
        return page;
    }

    const QJsonArray values = doc.object().value(QStringLiteral("values")).toArray();
    if (values.isEmpty()) {
        page.ok = true;
        return page;
    }

    const QJsonArray headerArr = values.at(0).toArray();
    int maxCols = int(headerArr.size());
    const int totalDataRows = qMax(0, int(values.size()) - 1);
    const int safeOffset = qMax(0, startOffset);
    const int effectivePageSize = qBound(1, pageSize, kMaxCloudTableRows);
    const int endOffset = qMin(totalDataRows, safeOffset + effectivePageSize);

    for (int r = safeOffset; r < endOffset; ++r) {
        const QJsonArray rowArr = values.at(1 + r).toArray();
        if (int(rowArr.size()) > maxCols)
            maxCols = int(rowArr.size());
    }

    page.columns.reserve(maxCols);
    for (int c = 0; c < maxCols; ++c) {
        QString colName = c < int(headerArr.size()) ? flattenGenericJsonValue(headerArr.at(c)).trimmed() : QString();
        if (colName.isEmpty())
            colName = QStringLiteral("col_%1").arg(c + 1);
        page.columns.append(std::move(colName));
    }

    for (int r = safeOffset; r < endOffset; ++r) {
        if (int(page.rows.size()) >= kMaxCloudTableRows) {
            page.truncated = true;
            break;
        }
        const QJsonArray rowArr = values.at(1 + r).toArray();
        QStringList row;
        row.reserve(maxCols);
        for (int c = 0; c < maxCols; ++c) {
            row.append(c < int(rowArr.size()) ? flattenGenericJsonValue(rowArr.at(c)) : QString());
        }
        page.rows.append(std::move(row));
    }

    const int consumedEnd = safeOffset + int(page.rows.size());
    if (consumedEnd < totalDataRows) {
        page.hasMore = true;
        page.nextCursor = QString::number(consumedEnd);
    }

    page.ok = true;
    return page;
}

bool testCloudTableConnection(const ConnectionProfile &profile,
                              QString *summaryOut,
                              QString *errorOut,
                              int timeoutMs) {
    QString err;
    const QVector<CloudTableMeta> tables = listCloudTables(profile, &err, timeoutMs);
    if (!err.isEmpty()) {
        if (errorOut)
            *errorOut = err;
        return false;
    }
    if (summaryOut) {
        *summaryOut = quesail::trText(QStringLiteral("连接成功，共发现 %1 张表")).arg(int(tables.size()));
    }
    return true;
}

QVector<CloudTableMeta> listCloudTables(const ConnectionProfile &profile,
                                        QString *errorOut,
                                        int timeoutMs) {
    QVector<CloudTableMeta> tables;
    const QString baseUrl = buildCloudTableBaseUrl(profile);
    if (baseUrl.isEmpty()) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("不支持的云端表格数据源类型"));
        return tables;
    }

    const QString token = profile.password;
    const QString baseId = profile.database.trimmed();
    QVector<QPair<QByteArray, QByteArray>> headers;

    if (profile.driver == DatabaseKind::FeishuBitable) {
        if (baseId.isEmpty()) {
            if (errorOut)
                *errorOut = quesail::trText(QStringLiteral("请填写飞书多维表格 App Token"));
            return tables;
        }
        const QString url = baseUrl +
                            QStringLiteral("/open-apis/bitable/v1/apps/%1/tables?page_size=100")
                                .arg(QString::fromUtf8(QUrl::toPercentEncoding(baseId)));
        const HttpResponse resp = executeBoundedHttpRequest(url, "GET", token, headers, {}, timeoutMs);
        if (!resp.ok) {
            if (errorOut)
                *errorOut = resp.error;
            return tables;
        }
        return parseFeishuTablesJson(resp.body, errorOut);
    }

    if (profile.driver == DatabaseKind::NotionDb) {
        headers.append(qMakePair(QByteArray("Notion-Version"), QByteArray(kNotionApiVersion)));
        QJsonObject filter;
        filter.insert(QStringLiteral("value"), QStringLiteral("database"));
        filter.insert(QStringLiteral("property"), QStringLiteral("object"));
        QJsonObject body;
        body.insert(QStringLiteral("filter"), filter);
        body.insert(QStringLiteral("page_size"), 100);
        const QString url = baseUrl + QStringLiteral("/v1/search");
        const HttpResponse resp = executeBoundedHttpRequest(
            url, "POST", token, headers, QJsonDocument(body).toJson(QJsonDocument::Compact), timeoutMs);
        if (!resp.ok) {
            if (errorOut)
                *errorOut = resp.error;
            return tables;
        }
        return parseNotionDatabasesJson(resp.body, errorOut);
    }

    if (profile.driver == DatabaseKind::Airtable) {
        if (baseId.isEmpty()) {
            if (errorOut)
                *errorOut = quesail::trText(QStringLiteral("请填写 Airtable Base ID"));
            return tables;
        }
        const QString url = baseUrl +
                            QStringLiteral("/v0/meta/bases/%1/tables")
                                .arg(QString::fromUtf8(QUrl::toPercentEncoding(baseId)));
        const HttpResponse resp = executeBoundedHttpRequest(url, "GET", token, headers, {}, timeoutMs);
        if (!resp.ok) {
            if (errorOut)
                *errorOut = resp.error;
            return tables;
        }
        return parseAirtableTablesJson(resp.body, errorOut);
    }

    if (profile.driver == DatabaseKind::GoogleSheets) {
        const QString spreadsheetId = extractGoogleSpreadsheetId(profile);
        if (spreadsheetId.isEmpty()) {
            if (errorOut)
                *errorOut = quesail::trText(QStringLiteral("请填写 Google Sheets Spreadsheet ID"));
            return tables;
        }
        QUrl url(baseUrl +
                 QStringLiteral("/v4/spreadsheets/%1")
                     .arg(QString::fromUtf8(QUrl::toPercentEncoding(spreadsheetId))));
        QUrlQuery query;
        query.addQueryItem(QStringLiteral("fields"), QStringLiteral("properties.title,sheets.properties"));
        const bool useApiKey = isGoogleSheetsApiKeyAuth(profile);
        if (useApiKey && !token.isEmpty())
            query.addQueryItem(QStringLiteral("key"), token);
        url.setQuery(query);
        const HttpResponse resp = executeBoundedHttpRequest(
            url.toString(QUrl::FullyEncoded),
            "GET",
            useApiKey ? QString() : token,
            headers,
            {},
            timeoutMs,
            useApiKey ? token : QString());
        if (!resp.ok) {
            if (errorOut)
                *errorOut = resp.error;
            return tables;
        }
        return parseGoogleSheetsMetaJson(resp.body, errorOut);
    }

    if (errorOut)
        *errorOut = quesail::trText(QStringLiteral("不支持的云端表格数据源类型"));
    return tables;
}

CloudTablePage fetchCloudTablePage(const ConnectionProfile &profile,
                                   const QString &tableId,
                                   const QString &cursor,
                                   int pageSize,
                                   int timeoutMs) {
    CloudTablePage page;
    const QString trimmedTable = tableId.trimmed();
    if (trimmedTable.isEmpty()) {
        page.error = quesail::trText(QStringLiteral("表 ID 不能为空"));
        return page;
    }

    const QString baseUrl = buildCloudTableBaseUrl(profile);
    if (baseUrl.isEmpty()) {
        page.error = quesail::trText(QStringLiteral("不支持的云端表格数据源类型"));
        return page;
    }

    const int boundedPageSize = qBound(1, pageSize, kCloudTableMaxPageSize);
    const QString token = profile.password;
    const QString baseId = profile.database.trimmed();
    QVector<QPair<QByteArray, QByteArray>> headers;

    if (profile.driver == DatabaseKind::FeishuBitable) {
        if (baseId.isEmpty()) {
            page.error = quesail::trText(QStringLiteral("请填写飞书多维表格 App Token"));
            return page;
        }
        QUrl url(baseUrl +
                 QStringLiteral("/open-apis/bitable/v1/apps/%1/tables/%2/records")
                     .arg(QString::fromUtf8(QUrl::toPercentEncoding(baseId)),
                          QString::fromUtf8(QUrl::toPercentEncoding(trimmedTable))));
        QUrlQuery query;
        query.addQueryItem(QStringLiteral("page_size"), QString::number(boundedPageSize));
        if (!cursor.trimmed().isEmpty())
            query.addQueryItem(QStringLiteral("page_token"), cursor.trimmed());
        url.setQuery(query);
        const HttpResponse resp =
            executeBoundedHttpRequest(url.toString(QUrl::FullyEncoded), "GET", token, headers, {}, timeoutMs);
        if (!resp.ok) {
            page.error = resp.error;
            return page;
        }
        return parseFeishuRecordsJson(resp.body, &page.error);
    }

    if (profile.driver == DatabaseKind::NotionDb) {
        headers.append(qMakePair(QByteArray("Notion-Version"), QByteArray(kNotionApiVersion)));
        QJsonObject body;
        body.insert(QStringLiteral("page_size"), boundedPageSize);
        if (!cursor.trimmed().isEmpty())
            body.insert(QStringLiteral("start_cursor"), cursor.trimmed());
        const QString url = baseUrl +
                            QStringLiteral("/v1/databases/%1/query")
                                .arg(QString::fromUtf8(QUrl::toPercentEncoding(trimmedTable)));
        const HttpResponse resp = executeBoundedHttpRequest(
            url, "POST", token, headers, QJsonDocument(body).toJson(QJsonDocument::Compact), timeoutMs);
        if (!resp.ok) {
            page.error = resp.error;
            return page;
        }
        return parseNotionQueryJson(resp.body, &page.error);
    }

    if (profile.driver == DatabaseKind::Airtable) {
        if (baseId.isEmpty()) {
            page.error = quesail::trText(QStringLiteral("请填写 Airtable Base ID"));
            return page;
        }
        QUrl url(baseUrl +
                 QStringLiteral("/v0/%1/%2")
                     .arg(QString::fromUtf8(QUrl::toPercentEncoding(baseId)),
                          QString::fromUtf8(QUrl::toPercentEncoding(trimmedTable))));
        QUrlQuery query;
        query.addQueryItem(QStringLiteral("pageSize"), QString::number(boundedPageSize));
        if (!cursor.trimmed().isEmpty())
            query.addQueryItem(QStringLiteral("offset"), cursor.trimmed());
        url.setQuery(query);
        const HttpResponse resp =
            executeBoundedHttpRequest(url.toString(QUrl::FullyEncoded), "GET", token, headers, {}, timeoutMs);
        if (!resp.ok) {
            page.error = resp.error;
            return page;
        }
        return parseAirtableRecordsJson(resp.body, &page.error);
    }

    if (profile.driver == DatabaseKind::GoogleSheets) {
        const QString spreadsheetId = extractGoogleSpreadsheetId(profile);
        if (spreadsheetId.isEmpty()) {
            page.error = quesail::trText(QStringLiteral("请填写 Google Sheets Spreadsheet ID"));
            return page;
        }
        int rowOffset = 0;
        const QString trimmedCursor = cursor.trimmed();
        if (!trimmedCursor.isEmpty()) {
            bool ok = false;
            const int parsedOffset = trimmedCursor.toInt(&ok);
            if (!ok || parsedOffset < 0) {
                page.error = quesail::trText(QStringLiteral("无效的分页游标：%1")).arg(trimmedCursor);
                return page;
            }
            rowOffset = parsedOffset;
        }
        QUrl url(baseUrl +
                 QStringLiteral("/v4/spreadsheets/%1/values/%2")
                     .arg(QString::fromUtf8(QUrl::toPercentEncoding(spreadsheetId)),
                          QString::fromUtf8(QUrl::toPercentEncoding(trimmedTable))));
        const bool useApiKey = isGoogleSheetsApiKeyAuth(profile);
        if (useApiKey && !token.isEmpty()) {
            QUrlQuery query;
            query.addQueryItem(QStringLiteral("key"), token);
            url.setQuery(query);
        }
        const HttpResponse resp = executeBoundedHttpRequest(
            url.toString(QUrl::FullyEncoded),
            "GET",
            useApiKey ? QString() : token,
            headers,
            {},
            timeoutMs,
            useApiKey ? token : QString());
        if (!resp.ok) {
            page.error = resp.error;
            return page;
        }
        return parseGoogleSheetsValuesJson(resp.body, rowOffset, boundedPageSize, &page.error);
    }

    page.error = quesail::trText(QStringLiteral("不支持的云端表格数据源类型"));
    return page;
}

CloudTableExportResult exportCloudTableToCsv(const CloudTablePage &page,
                                             const QString &localPath) {
    CloudTableExportResult out;
    const QString trimmedPath = localPath.trimmed();
    if (trimmedPath.isEmpty()) {
        out.error = quesail::trText(QStringLiteral("导出路径不能为空"));
        return out;
    }

    QSaveFile file(trimmedPath);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        out.error = quesail::trText(QStringLiteral("无法打开导出文件：%1")).arg(file.errorString());
        return out;
    }

    auto writeRow = [&file](const QStringList &cells) -> bool {
        QByteArray line;
        for (int i = 0; i < int(cells.size()); ++i) {
            if (i > 0)
                line.append(',');
            line.append(encodeCsvField(cells.at(i)));
        }
        line.append("\r\n");
        return file.write(line) == line.size();
    };

    if (!page.columns.isEmpty() && !writeRow(page.columns)) {
        file.cancelWriting();
        out.error = quesail::trText(QStringLiteral("写入 CSV 表头失败：%1")).arg(file.errorString());
        return out;
    }

    for (int r = 0; r < int(page.rows.size()); ++r) {
        QStringList cells = page.rows.at(r);
        while (int(cells.size()) < int(page.columns.size()))
            cells.append(QString());
        if (!writeRow(cells)) {
            file.cancelWriting();
            out.error = quesail::trText(QStringLiteral("写入 CSV 数据行失败：%1")).arg(file.errorString());
            return out;
        }
        ++out.rowCount;
    }

    if (!file.commit()) {
        out.error = quesail::trText(QStringLiteral("提交导出文件失败：%1")).arg(file.errorString());
        return out;
    }

    out.ok = true;
    return out;
}

} // namespace quesail
