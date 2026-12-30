// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/vespa_client.hpp"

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

namespace quesail {
namespace {

constexpr int kMaxSummaryChars = 240;

QString encodePathSegment(const QString &segment) {
    return QString::fromLatin1(QUrl::toPercentEncoding(segment));
}

QByteArray encodeQueryParam(const QString &key, const QString &value) {
    return QUrl::toPercentEncoding(key) + '=' + QUrl::toPercentEncoding(value);
}

QStringList profileSecrets(const ConnectionProfile &profile) {
    QStringList secrets;
    if (!profile.password.isEmpty()) {
        secrets.append(profile.password);
    }
    const QByteArray auth = buildVespaAuthHeader(profile);
    if (!auth.isEmpty()) {
        const QString authStr = QString::fromLatin1(auth);
        secrets.append(authStr);
        const int space = authStr.indexOf(QLatin1Char(' '));
        if (space >= 0 && space + 1 < int(authStr.size())) {
            secrets.append(authStr.mid(space + 1));
        }
    }
    return secrets;
}

QString redactAll(QString text, const QStringList &secrets) {
    for (int i = 0; i < int(secrets.size()); ++i) {
        text = redactVespaSecret(std::move(text), secrets.at(i));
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
        QStringLiteral("message"),
        QStringLiteral("error"),
        QStringLiteral("error_description"),
        QStringLiteral("summary"),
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
    const QJsonObject rootObj = obj.value(QStringLiteral("root")).toObject();
    const QJsonArray errors = rootObj.value(QStringLiteral("errors")).toArray();
    if (!errors.isEmpty() && errors.at(0).isObject()) {
        const QJsonObject first = errors.at(0).toObject();
        const QString msg = first.value(QStringLiteral("message")).toString().trimmed();
        const QString sum = first.value(QStringLiteral("summary")).toString().trimmed();
        if (!sum.isEmpty() && !msg.isEmpty())
            return sum + QStringLiteral(": ") + msg;
        if (!msg.isEmpty())
            return msg;
        if (!sum.isEmpty())
            return sum;
    }
    return {};
}

QString compactValueText(const QJsonValue &val) {
    if (val.isString())
        return val.toString();
    if (val.isBool())
        return val.toBool() ? QStringLiteral("true") : QStringLiteral("false");
    if (val.isDouble())
        return QString::number(val.toDouble(), 'g', 10);
    if (val.isNull() || val.isUndefined())
        return QStringLiteral("null");
    if (val.isArray()) {
        return QString::fromUtf8(QJsonDocument(val.toArray()).toJson(QJsonDocument::Compact));
    }
    if (val.isObject()) {
        return QString::fromUtf8(QJsonDocument(val.toObject()).toJson(QJsonDocument::Compact));
    }
    return {};
}

QString buildFieldsSummary(const QJsonObject &fields) {
    QStringList parts;
    const QStringList keys = fields.keys();
    for (int i = 0; i < int(keys.size()); ++i) {
        const QString &k = keys.at(i);
        QString v = compactValueText(fields.value(k));
        v.replace(QLatin1Char('\n'), QLatin1Char(' '));
        v.replace(QLatin1Char('\r'), QLatin1Char(' '));
        if (int(v.size()) > 80) {
            v = v.left(77) + QStringLiteral("...");
        }
        parts.append(k + QLatin1Char('=') + v);
        if (int(parts.join(QStringLiteral(", ")).size()) >= kMaxSummaryChars)
            break;
    }
    QString joined = parts.join(QStringLiteral(", "));
    if (int(joined.size()) > kMaxSummaryChars) {
        joined = joined.left(kMaxSummaryChars - 3) + QStringLiteral("...");
    }
    return joined;
}

void appendComponentFromObject(QVector<VespaComponentEntry> &entries,
                               bool &truncated,
                               const QString &category,
                               const QJsonObject &obj,
                               const QString &fallbackId = {}) {
    if (int(entries.size()) >= kVespaMaxComponents) {
        truncated = true;
        return;
    }
    VespaComponentEntry entry;
    entry.category = category;
    entry.id = obj.value(QStringLiteral("id")).toString();
    if (entry.id.isEmpty())
        entry.id = obj.value(QStringLiteral("name")).toString();
    if (entry.id.isEmpty())
        entry.id = fallbackId;

    entry.className = obj.value(QStringLiteral("class")).toString();
    if (entry.className.isEmpty())
        entry.className = obj.value(QStringLiteral("className")).toString();

    entry.bundle = obj.value(QStringLiteral("bundle")).toString();

    QStringList detailParts;
    const QJsonArray bindings = obj.value(QStringLiteral("serverBindings")).toArray();
    if (!bindings.isEmpty()) {
        QStringList bList;
        for (int i = 0; i < int(bindings.size()) && i < 4; ++i) {
            const QString b = bindings.at(i).toString().trimmed();
            if (!b.isEmpty())
                bList.append(b);
        }
        if (!bList.isEmpty())
            detailParts.append(bList.join(QStringLiteral(", ")));
    }
    const QString version = obj.value(QStringLiteral("version")).toString();
    if (!version.isEmpty())
        detailParts.append(QStringLiteral("v") + version);
    const QString type = obj.value(QStringLiteral("type")).toString();
    if (!type.isEmpty())
        detailParts.append(type);
    entry.details = detailParts.join(QStringLiteral(" | "));
    entries.append(entry);
}

void appendEntriesFromValue(QVector<VespaComponentEntry> &entries,
                            bool &truncated,
                            const QString &category,
                            const QJsonValue &val) {
    if (val.isArray()) {
        const QJsonArray arr = val.toArray();
        for (int i = 0; i < int(arr.size()); ++i) {
            if (int(entries.size()) >= kVespaMaxComponents) {
                truncated = true;
                return;
            }
            const QJsonValue item = arr.at(i);
            if (item.isObject()) {
                appendComponentFromObject(entries, truncated, category, item.toObject());
            } else if (item.isString()) {
                VespaComponentEntry entry;
                entry.category = category;
                entry.id = item.toString();
                entries.append(entry);
            }
        }
    } else if (val.isObject()) {
        const QJsonObject obj = val.toObject();
        const QStringList keys = obj.keys();
        for (int i = 0; i < int(keys.size()); ++i) {
            if (int(entries.size()) >= kVespaMaxComponents) {
                truncated = true;
                return;
            }
            const QString &key = keys.at(i);
            const QJsonValue sub = obj.value(key);
            if (sub.isArray()) {
                const QJsonArray arr = sub.toArray();
                VespaComponentEntry entry;
                entry.category = category;
                entry.id = key;
                entry.details = quesail::trText(QStringLiteral("%1 个成员")).arg(int(arr.size()));
                entries.append(entry);
            } else if (sub.isObject()) {
                appendComponentFromObject(entries, truncated, category, sub.toObject(), key);
            } else {
                VespaComponentEntry entry;
                entry.category = category;
                entry.id = key;
                entry.details = compactValueText(sub);
                entries.append(entry);
            }
        }
    }
}

struct HttpResponse {
    bool ok = false;
    int statusCode = 0;
    QByteArray body;
    QString error;
};

HttpResponse executeBoundedGet(const QString &urlText,
                               const ConnectionProfile &profile,
                               int timeoutMs) {
    HttpResponse res;
    const QStringList secrets = profileSecrets(profile);
    const QUrl url(urlText);
    if (!url.isValid() ||
        (url.scheme() != QLatin1String("http") && url.scheme() != QLatin1String("https"))) {
        res.error = redactAll(
            quesail::trText(QStringLiteral("无效的 Vespa API 地址：%1")).arg(urlText),
            secrets);
        return res;
    }

    QNetworkAccessManager nam;
    QNetworkRequest req(url);
    req.setRawHeader("Accept", "application/json");
    const QByteArray authHeader = buildVespaAuthHeader(profile);
    if (!authHeader.isEmpty()) {
        req.setRawHeader("Authorization", authHeader);
    }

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
        if (qint64(bodyBuf.size()) + qint64(chunk.size()) > kVespaMaxResponseBytes) {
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
        if (qint64(bodyBuf.size()) + qint64(tail.size()) > kVespaMaxResponseBytes) {
            oversized = true;
        } else {
            bodyBuf.append(tail);
        }
    }

    res.statusCode = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    res.body = bodyBuf;
    const QNetworkReply::NetworkError netErr = reply->error();
    const QString netErrStr = redactAll(reply->errorString(), secrets);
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
        const QString detail = redactAll(extractJsonErrorMessage(res.body), secrets);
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
        const QString detail = redactAll(extractJsonErrorMessage(res.body), secrets);
        res.error = detail.isEmpty()
                        ? quesail::trText(QStringLiteral("HTTP %1")).arg(res.statusCode)
                        : quesail::trText(QStringLiteral("HTTP %1：%2")).arg(res.statusCode).arg(detail);
        return res;
    }

    res.ok = true;
    return res;
}

} // namespace

QByteArray buildVespaAuthHeader(const ConnectionProfile &profile) {
    if (profile.password.isEmpty())
        return {};
    if (profile.user.trimmed().isEmpty()) {
        return QByteArray("Bearer ") + profile.password.toUtf8();
    }
    const QByteArray credentials = profile.user.toUtf8() + ':' + profile.password.toUtf8();
    return QByteArray("Basic ") + credentials.toBase64();
}

QString redactVespaSecret(QString text, const QString &secret) {
    if (!secret.isEmpty() && text.contains(secret)) {
        text.replace(secret, QStringLiteral("***"));
    }
    return text;
}

QString redactVespaProfileSecrets(QString text, const ConnectionProfile &profile) {
    return redactAll(std::move(text), profileSecrets(profile));
}

QByteArray formatVespaJson(const QByteArray &rawJson) {
    if (rawJson.trimmed().isEmpty())
        return {};
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(rawJson, &err);
    if (err.error != QJsonParseError::NoError)
        return rawJson;
    return doc.toJson(QJsonDocument::Indented);
}

QString buildVespaBaseUrl(const ConnectionProfile &profile) {
    QString rawHost = profile.host.trimmed();
    if (rawHost.isEmpty())
        return {};

    QString scheme = profile.tls ? QStringLiteral("https") : QStringLiteral("http");
    const int fallbackPort = profile.port > 0 ? profile.port : kVespaDefaultPort;

    if (rawHost.startsWith(QLatin1String("http://"), Qt::CaseInsensitive) ||
        rawHost.startsWith(QLatin1String("https://"), Qt::CaseInsensitive)) {
        const QUrl parsed(rawHost);
        if (parsed.isValid() && !parsed.host().isEmpty()) {
            scheme = parsed.scheme().toLower();
            QString hostOut = parsed.host();
            if (hostOut.contains(QLatin1Char(':')))
                hostOut = QLatin1Char('[') + hostOut + QLatin1Char(']');
            const int port = parsed.port() > 0 ? parsed.port() : fallbackPort;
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

    QString pathSuffix;
    const int slashIdx = rawHost.indexOf(QLatin1Char('/'));
    if (slashIdx >= 0) {
        pathSuffix = rawHost.mid(slashIdx);
        rawHost = rawHost.left(slashIdx);
        while (pathSuffix.endsWith(QLatin1Char('/')))
            pathSuffix.chop(1);
    }

    QString hostOnly = rawHost;
    int port = fallbackPort;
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

QString buildVespaHealthUrl(const ConnectionProfile &profile) {
    const QString base = buildVespaBaseUrl(profile);
    if (base.isEmpty())
        return {};
    return base + QStringLiteral("/state/v1/health");
}

QString buildVespaApplicationStatusUrl(const ConnectionProfile &profile) {
    const QString base = buildVespaBaseUrl(profile);
    if (base.isEmpty())
        return {};
    return base + QStringLiteral("/ApplicationStatus");
}

QString buildVespaSearchUrl(const ConnectionProfile &profile,
                            const QString &yql,
                            int hits,
                            const QString &ranking) {
    const QString base = buildVespaBaseUrl(profile);
    if (base.isEmpty())
        return {};
    const int clampedHits = qBound(1, hits, kVespaMaxHits);
    QByteArray query;
    query.append(encodeQueryParam(QStringLiteral("yql"), yql));
    query.append('&');
    query.append(encodeQueryParam(QStringLiteral("hits"), QString::number(clampedHits)));
    const QString trimmedRanking = ranking.trimmed();
    if (!trimmedRanking.isEmpty()) {
        query.append('&');
        query.append(encodeQueryParam(QStringLiteral("ranking"), trimmedRanking));
    }
    return base + QStringLiteral("/search/?") + QString::fromLatin1(query);
}

QString buildVespaDocumentUrl(const ConnectionProfile &profile,
                              const QString &namespaceName,
                              const QString &docType,
                              const QString &docId) {
    const QString base = buildVespaBaseUrl(profile);
    if (base.isEmpty())
        return {};
    return base + QStringLiteral("/document/v1/") +
           encodePathSegment(namespaceName.trimmed()) + QLatin1Char('/') +
           encodePathSegment(docType.trimmed()) + QStringLiteral("/docid/") +
           encodePathSegment(docId.trimmed());
}

VespaHealthInfo parseVespaHealthJson(const QByteArray &json, QString *errorOut) {
    VespaHealthInfo info;
    info.rawJson = formatVespaJson(json);

    QJsonParseError pe;
    const QJsonDocument doc = QJsonDocument::fromJson(json, &pe);
    if (pe.error != QJsonParseError::NoError || !doc.isObject()) {
        const QString err = quesail::trText(QStringLiteral("Vespa 健康检查响应不是合法 JSON：%1"))
                                .arg(pe.errorString());
        info.error = err;
        if (errorOut)
            *errorOut = err;
        return info;
    }

    const QJsonObject root = doc.object();
    const QJsonValue statusVal = root.value(QStringLiteral("status"));
    if (statusVal.isObject()) {
        const QJsonObject statusObj = statusVal.toObject();
        info.status = statusObj.value(QStringLiteral("code")).toString().trimmed();
        info.message = statusObj.value(QStringLiteral("message")).toString().trimmed();
    } else if (statusVal.isString()) {
        info.status = statusVal.toString().trimmed();
    }
    if (info.message.isEmpty()) {
        info.message = root.value(QStringLiteral("message")).toString().trimmed();
    }
    if (info.status.isEmpty()) {
        info.status = QStringLiteral("unknown");
    }
    info.ok = info.status.compare(QLatin1String("up"), Qt::CaseInsensitive) == 0 ||
              info.status.compare(QLatin1String("ok"), Qt::CaseInsensitive) == 0;
    return info;
}

VespaApplicationStatus parseVespaApplicationStatusJson(const QByteArray &json,
                                                       QString *errorOut) {
    VespaApplicationStatus status;
    status.rawJson = formatVespaJson(json);

    QJsonParseError pe;
    const QJsonDocument doc = QJsonDocument::fromJson(json, &pe);
    if (pe.error != QJsonParseError::NoError || !doc.isObject()) {
        const QString err = quesail::trText(QStringLiteral("Vespa 应用状态响应不是合法 JSON：%1"))
                                .arg(pe.errorString());
        status.error = err;
        if (errorOut)
            *errorOut = err;
        return status;
    }

    const QJsonObject root = doc.object();
    int handlerCount = 0;
    int chainCount = 0;
    int componentCount = 0;

    const QJsonValue handlersVal = root.value(QStringLiteral("handlers"));
    const int beforeHandlers = int(status.entries.size());
    appendEntriesFromValue(status.entries, status.truncated, QStringLiteral("handler"), handlersVal);
    handlerCount = int(status.entries.size()) - beforeHandlers;

    const int beforeChains = int(status.entries.size());
    if (root.contains(QStringLiteral("chains"))) {
        appendEntriesFromValue(status.entries, status.truncated, QStringLiteral("chain"),
                               root.value(QStringLiteral("chains")));
    }
    if (root.contains(QStringLiteral("searchChains"))) {
        appendEntriesFromValue(status.entries, status.truncated, QStringLiteral("searchChain"),
                               root.value(QStringLiteral("searchChains")));
    }
    if (root.contains(QStringLiteral("docprocChains"))) {
        appendEntriesFromValue(status.entries, status.truncated, QStringLiteral("docprocChain"),
                               root.value(QStringLiteral("docprocChains")));
    }
    if (root.contains(QStringLiteral("documentProcessors"))) {
        appendEntriesFromValue(status.entries, status.truncated, QStringLiteral("docproc"),
                               root.value(QStringLiteral("documentProcessors")));
    }
    chainCount = int(status.entries.size()) - beforeChains;

    const int beforeComps = int(status.entries.size());
    appendEntriesFromValue(status.entries, status.truncated, QStringLiteral("component"),
                           root.value(QStringLiteral("components")));
    componentCount = int(status.entries.size()) - beforeComps;

    const QJsonObject appObj = root.value(QStringLiteral("application")).toObject();
    const QJsonObject metaObj = appObj.value(QStringLiteral("meta")).toObject();
    const QString appName = metaObj.value(QStringLiteral("application")).toString();
    const QString tenant = metaObj.value(QStringLiteral("tenant")).toString();
    const qint64 generation = quesail::jsonInteger(metaObj.value(QStringLiteral("generation")), -1);

    QStringList summaryParts;
    if (!tenant.isEmpty() || !appName.isEmpty()) {
        const QString idText = (!tenant.isEmpty() && !appName.isEmpty())
                                   ? (tenant + QLatin1Char('/') + appName)
                                   : (!appName.isEmpty() ? appName : tenant);
        summaryParts.append(idText);
    }
    if (generation >= 0) {
        summaryParts.append(quesail::trText(QStringLiteral("代次 %1")).arg(generation));
    }
    summaryParts.append(quesail::trText(QStringLiteral("Handlers %1 / Chains %2 / Components %3"))
                            .arg(handlerCount)
                            .arg(chainCount)
                            .arg(componentCount));
    status.clusterSummary = summaryParts.join(QStringLiteral(" · "));
    status.ok = true;
    return status;
}

VespaSearchResult parseVespaSearchJson(const QByteArray &json, QString *errorOut) {
    VespaSearchResult result;
    result.rawJson = formatVespaJson(json);

    QJsonParseError pe;
    const QJsonDocument doc = QJsonDocument::fromJson(json, &pe);
    if (pe.error != QJsonParseError::NoError || !doc.isObject()) {
        const QString err = quesail::trText(QStringLiteral("Vespa 查询响应不是合法 JSON：%1"))
                                .arg(pe.errorString());
        result.error = err;
        if (errorOut)
            *errorOut = err;
        return result;
    }

    const QJsonObject rootObj = doc.object();
    const QJsonObject root = rootObj.value(QStringLiteral("root")).toObject();
    const QJsonObject rootFields = root.value(QStringLiteral("fields")).toObject();
    result.totalCount = quesail::jsonInteger(rootFields.value(QStringLiteral("totalCount")), 0);

    const QJsonObject coverage = root.value(QStringLiteral("coverage")).toObject();
    if (!coverage.isEmpty()) {
        result.coveragePercent = coverage.value(QStringLiteral("coverage")).toDouble(0.0);
        result.coverageFull = coverage.value(QStringLiteral("full")).toBool(false);
        result.coverageDocuments = quesail::jsonInteger(coverage.value(QStringLiteral("documents")), 0);
    }

    const QJsonObject timing = rootObj.value(QStringLiteral("timing")).toObject();
    if (!timing.isEmpty()) {
        const double queryTime = timing.value(QStringLiteral("querytime")).toDouble(-1.0);
        const double searchTime = timing.value(QStringLiteral("searchtime")).toDouble(-1.0);
        QStringList tParts;
        if (searchTime >= 0.0) {
            tParts.append(quesail::trText(QStringLiteral("搜索 %1 ms"))
                              .arg(QString::number(searchTime * 1000.0, 'f', 1)));
        }
        if (queryTime >= 0.0) {
            tParts.append(quesail::trText(QStringLiteral("查询 %1 ms"))
                              .arg(QString::number(queryTime * 1000.0, 'f', 1)));
        }
        result.timingSummary = tParts.join(QStringLiteral(", "));
    }

    const QJsonArray errors = root.value(QStringLiteral("errors")).toArray();
    if (!errors.isEmpty() && errors.at(0).isObject()) {
        const QJsonObject firstErr = errors.at(0).toObject();
        const QString msg = firstErr.value(QStringLiteral("message")).toString().trimmed();
        const QString summary = firstErr.value(QStringLiteral("summary")).toString().trimmed();
        if (!summary.isEmpty() && !msg.isEmpty()) {
            result.error = summary + QStringLiteral(": ") + msg;
        } else if (!msg.isEmpty()) {
            result.error = msg;
        } else if (!summary.isEmpty()) {
            result.error = summary;
        }
        if (!result.error.isEmpty() && errorOut) {
            *errorOut = result.error;
        }
    }

    const QJsonArray children = root.value(QStringLiteral("children")).toArray();
    const int count = int(children.size());
    result.hits.reserve(qMin(count, kVespaMaxHits));
    for (int i = 0; i < count; ++i) {
        if (int(result.hits.size()) >= kVespaMaxHits) {
            result.truncated = true;
            break;
        }
        if (!children.at(i).isObject())
            continue;
        const QJsonObject child = children.at(i).toObject();
        VespaHit hit;
        hit.id = child.value(QStringLiteral("id")).toString();
        hit.relevance = child.value(QStringLiteral("relevance")).toDouble(0.0);
        hit.source = child.value(QStringLiteral("source")).toString();
        const QJsonObject fields = child.value(QStringLiteral("fields")).toObject();
        hit.fields = fields.toVariantMap();
        hit.fieldsSummary = buildFieldsSummary(fields);
        hit.rawJson = QJsonDocument(child).toJson(QJsonDocument::Indented);
        result.hits.append(hit);
    }

    result.ok = result.error.isEmpty() || !result.hits.isEmpty();
    return result;
}

VespaDocumentResult parseVespaDocumentJson(const QByteArray &json, QString *errorOut) {
    VespaDocumentResult result;
    result.rawJson = formatVespaJson(json);

    QJsonParseError pe;
    const QJsonDocument doc = QJsonDocument::fromJson(json, &pe);
    if (pe.error != QJsonParseError::NoError || !doc.isObject()) {
        const QString err = quesail::trText(QStringLiteral("Vespa 文档响应不是合法 JSON：%1"))
                                .arg(pe.errorString());
        result.error = err;
        if (errorOut)
            *errorOut = err;
        return result;
    }

    const QJsonObject root = doc.object();
    result.id = root.value(QStringLiteral("id")).toString();
    result.pathId = root.value(QStringLiteral("pathId")).toString();
    const QJsonObject fields = root.value(QStringLiteral("fields")).toObject();
    result.fields = fields.toVariantMap();
    result.found = !result.id.isEmpty() || !result.pathId.isEmpty() || !fields.isEmpty();
    result.ok = true;
    return result;
}

VespaHealthInfo fetchVespaHealth(const ConnectionProfile &profile, int timeoutMs) {
    VespaHealthInfo info;
    const QString url = buildVespaHealthUrl(profile);
    if (url.isEmpty()) {
        info.error = quesail::trText(QStringLiteral("主机地址不能为空"));
        return info;
    }
    const HttpResponse resp = executeBoundedGet(url, profile, timeoutMs);
    info.statusCode = resp.statusCode;
    if (!resp.ok) {
        info.error = redactVespaProfileSecrets(resp.error, profile);
        info.rawJson = formatVespaJson(resp.body);
        return info;
    }
    QString parseErr;
    info = parseVespaHealthJson(resp.body, &parseErr);
    info.statusCode = resp.statusCode;
    if (!parseErr.isEmpty()) {
        info.error = redactVespaProfileSecrets(parseErr, profile);
    }
    return info;
}

bool testVespaConnection(const ConnectionProfile &profile,
                         QString *summaryOut,
                         QString *errorOut,
                         int timeoutMs) {
    const VespaHealthInfo health = fetchVespaHealth(profile, timeoutMs);
    if (!health.error.isEmpty()) {
        if (errorOut)
            *errorOut = health.error;
        return false;
    }
    if (!health.ok) {
        const QString msg = health.message.isEmpty()
                                ? quesail::trText(QStringLiteral("Vespa 状态异常：%1")).arg(health.status)
                                : quesail::trText(QStringLiteral("Vespa 状态异常：%1（%2）"))
                                      .arg(health.status)
                                      .arg(health.message);
        if (errorOut)
            *errorOut = redactVespaProfileSecrets(msg, profile);
        return false;
    }
    if (summaryOut) {
        *summaryOut = health.message.isEmpty()
                          ? quesail::trText(QStringLiteral("Vespa 节点状态：%1")).arg(health.status)
                          : quesail::trText(QStringLiteral("Vespa 节点状态：%1（%2）"))
                                .arg(health.status)
                                .arg(health.message);
    }
    return true;
}

VespaApplicationStatus fetchVespaApplicationStatus(const ConnectionProfile &profile,
                                                   int timeoutMs) {
    VespaApplicationStatus status;
    const QString url = buildVespaApplicationStatusUrl(profile);
    if (url.isEmpty()) {
        status.error = quesail::trText(QStringLiteral("主机地址不能为空"));
        return status;
    }
    const HttpResponse resp = executeBoundedGet(url, profile, timeoutMs);
    if (!resp.ok) {
        status.error = redactVespaProfileSecrets(resp.error, profile);
        status.rawJson = formatVespaJson(resp.body);
        return status;
    }
    QString parseErr;
    status = parseVespaApplicationStatusJson(resp.body, &parseErr);
    if (!parseErr.isEmpty()) {
        status.error = redactVespaProfileSecrets(parseErr, profile);
    }
    return status;
}

VespaSearchResult executeVespaSearch(const ConnectionProfile &profile,
                                     const QString &yql,
                                     int hits,
                                     const QString &ranking,
                                     int timeoutMs) {
    VespaSearchResult result;
    const QString trimmedYql = yql.trimmed();
    if (trimmedYql.isEmpty()) {
        result.error = quesail::trText(QStringLiteral("YQL 查询语句不能为空"));
        return result;
    }
    const QString url = buildVespaSearchUrl(profile, trimmedYql, hits, ranking);
    if (url.isEmpty()) {
        result.error = quesail::trText(QStringLiteral("主机地址不能为空"));
        return result;
    }
    const HttpResponse resp = executeBoundedGet(url, profile, timeoutMs);
    if (!resp.ok) {
        result.error = redactVespaProfileSecrets(resp.error, profile);
        result.rawJson = formatVespaJson(resp.body);
        return result;
    }
    QString parseErr;
    result = parseVespaSearchJson(resp.body, &parseErr);
    if (!parseErr.isEmpty()) {
        result.error = redactVespaProfileSecrets(parseErr, profile);
    }
    return result;
}

VespaDocumentResult fetchVespaDocument(const ConnectionProfile &profile,
                                       const QString &namespaceName,
                                       const QString &docType,
                                       const QString &docId,
                                       int timeoutMs) {
    VespaDocumentResult result;
    if (namespaceName.trimmed().isEmpty() || docType.trimmed().isEmpty() ||
        docId.trimmed().isEmpty()) {
        result.error = quesail::trText(QStringLiteral("请填写 namespace、docType 和 docId"));
        return result;
    }
    const QString url = buildVespaDocumentUrl(profile, namespaceName, docType, docId);
    if (url.isEmpty()) {
        result.error = quesail::trText(QStringLiteral("主机地址不能为空"));
        return result;
    }
    const HttpResponse resp = executeBoundedGet(url, profile, timeoutMs);
    if (resp.statusCode == 404) {
        result.ok = true;
        result.found = false;
        result.rawJson = formatVespaJson(resp.body);
        result.error = quesail::trText(QStringLiteral("未找到文档：%1")).arg(docId.trimmed());
        return result;
    }
    if (!resp.ok) {
        result.error = redactVespaProfileSecrets(resp.error, profile);
        result.rawJson = formatVespaJson(resp.body);
        return result;
    }
    QString parseErr;
    result = parseVespaDocumentJson(resp.body, &parseErr);
    if (!parseErr.isEmpty()) {
        result.error = redactVespaProfileSecrets(parseErr, profile);
    }
    return result;
}

} // namespace quesail
