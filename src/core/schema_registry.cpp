// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/schema_registry.hpp"

#include "quesail/i18n.hpp"
#include "quesail/json_integer.hpp"

#include <QByteArray>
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

#include <algorithm>
#include <vector>

namespace quesail {
namespace {

constexpr int kDefaultSchemaRegistryPort = 8081;
constexpr int kMaxListedSubjects = 20000;
constexpr int kMaxListedVersions = 10000;
constexpr qint64 kMaxLcsMatrixCells = 1000000;

struct HttpResponse {
    bool ok = false;
    bool timedOut = false;
    bool overflow = false;
    int statusCode = 0;
    QByteArray body;
    QString error;
};

QString trimTrailingSlashes(QString value) {
    while (value.endsWith(QLatin1Char('/')))
        value.chop(1);
    return value;
}

QString normalizeNewlines(QString text) {
    text.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    text.replace(QLatin1Char('\r'), QLatin1Char('\n'));
    return text;
}

QStringList splitNormalizedLines(const QString &text) {
    if (text.isEmpty())
        return {};
    return normalizeNewlines(text).split(QLatin1Char('\n'));
}

QString normalizeSchemaType(const QString &rawType) {
    const QString upper = rawType.trimmed().toUpper();
    if (upper == QLatin1String("AVRO") || upper == QLatin1String("JSON") ||
        upper == QLatin1String("PROTOBUF")) {
        return upper;
    }
    return upper;
}

QString encodePathSegment(const QString &segment) {
    return QString::fromLatin1(QUrl::toPercentEncoding(segment.trimmed()));
}

void applyAuthHeaders(QNetworkRequest &request, const ConnectionProfile &profile) {
    // Credentials are used strictly in memory for the current request and never logged.
    const QString user = profile.user.trimmed();
    const QString password = profile.password;
    if (user.isEmpty() && !password.isEmpty()) {
        request.setRawHeader("Authorization",
                             QByteArray("Bearer ") + password.toUtf8());
    } else if (user.compare(QLatin1String("bearer"), Qt::CaseInsensitive) == 0 &&
               !password.isEmpty()) {
        request.setRawHeader("Authorization",
                             QByteArray("Bearer ") + password.toUtf8());
    } else if (!user.isEmpty()) {
        const QByteArray token = (user + QLatin1Char(':') + password).toUtf8().toBase64();
        request.setRawHeader("Authorization", QByteArray("Basic ") + token);
    }
}

QString extractServerErrorMessage(const QByteArray &body) {
    if (body.trimmed().isEmpty())
        return {};
    QJsonParseError err{};
    const QJsonDocument doc = QJsonDocument::fromJson(body, &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject())
        return {};
    const QJsonObject obj = doc.object();
    const QString message = obj.value(QStringLiteral("message")).toString().trimmed();
    const qint64 code = jsonInteger(obj.value(QStringLiteral("error_code")), 0);
    if (!message.isEmpty() && code > 0)
        return QStringLiteral("%1 (error_code %2)").arg(message).arg(code);
    return message;
}

QString buildUrlForPath(const ConnectionProfile &profile, const QString &path, const QString &query = {}) {
    const QString base = buildSchemaRegistryBaseUrl(profile);
    if (base.isEmpty())
        return {};
    const QString normalizedPath = path.startsWith(QLatin1Char('/')) ? path : (QLatin1Char('/') + path);
    if (query.isEmpty())
        return base + normalizedPath;
    return base + normalizedPath + QLatin1Char('?') + query;
}

HttpResponse executeHttpRequest(const ConnectionProfile &profile,
                                const QByteArray &method,
                                const QString &path,
                                const QByteArray &payload = {},
                                const QString &query = {},
                                int timeoutMs = kDefaultSchemaRegistryRequestTimeoutMs) {
    HttpResponse resp;
    const QString urlString = buildUrlForPath(profile, path, query);
    const QUrl url(urlString);
    const QString scheme = url.scheme().toLower();
    if (!url.isValid() || (scheme != QLatin1String("http") && scheme != QLatin1String("https")) ||
        url.host().trimmed().isEmpty()) {
        resp.error = trText(QStringLiteral("Schema Registry 地址无效，请检查主机与端口配置"));
        return resp;
    }

    QNetworkAccessManager nam;
    QNetworkRequest request(url);
    request.setRawHeader("Accept", "application/vnd.schemaregistry.v1+json, application/vnd.schemaregistry+json, application/json, */*");
    if (!payload.isEmpty() || method == "POST" || method == "PUT") {
        request.setHeader(QNetworkRequest::ContentTypeHeader,
                          QStringLiteral("application/vnd.schemaregistry.v1+json"));
    }
    applyAuthHeaders(request, profile);

    QNetworkReply *reply = nullptr;
    if (method == "GET") {
        reply = nam.get(request);
    } else if (method == "POST") {
        reply = nam.post(request, payload);
    } else if (method == "DELETE") {
        reply = nam.deleteResource(request);
    } else {
        reply = nam.sendCustomRequest(request, method, payload);
    }

    QEventLoop loop;
    QTimer timer;
    timer.setSingleShot(true);
    QObject::connect(&timer, &QTimer::timeout, &loop, [&]() {
        resp.timedOut = true;
        reply->abort();
        loop.quit();
    });
    QObject::connect(reply, &QNetworkReply::readyRead, &loop, [&]() {
        const QByteArray chunk = reply->readAll();
        if (qint64(resp.body.size()) + qint64(chunk.size()) > kMaxSchemaRegistryBodyBytes) {
            resp.overflow = true;
            reply->abort();
            loop.quit();
            return;
        }
        resp.body.append(chunk);
    });
    QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);

    timer.start(qBound(500, timeoutMs, 60000));
    loop.exec();
    timer.stop();

    if (resp.overflow) {
        resp.error = trText(QStringLiteral("Schema Registry 响应超过 8 MiB 上限"));
        reply->deleteLater();
        return resp;
    }
    if (resp.timedOut) {
        resp.error = trText(QStringLiteral("连接 Schema Registry 超时"));
        reply->deleteLater();
        return resp;
    }

    const QByteArray tail = reply->readAll();
    if (qint64(resp.body.size()) + qint64(tail.size()) > kMaxSchemaRegistryBodyBytes) {
        resp.overflow = true;
        resp.error = trText(QStringLiteral("Schema Registry 响应超过 8 MiB 上限"));
        reply->deleteLater();
        return resp;
    }
    resp.body.append(tail);
    resp.statusCode = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    const QNetworkReply::NetworkError netErr = reply->error();
    const QString netErrString = reply->errorString();
    reply->deleteLater();

    if (resp.statusCode >= 200 && resp.statusCode < 300 && netErr == QNetworkReply::NoError) {
        resp.ok = true;
        return resp;
    }

    const QString serverMsg = extractServerErrorMessage(resp.body);
    if (!serverMsg.isEmpty()) {
        resp.error = trText(QStringLiteral("HTTP %1: %2"))
                         .arg(resp.statusCode)
                         .arg(serverMsg);
    } else if (resp.statusCode > 0) {
        resp.error = trText(QStringLiteral("Schema Registry 请求失败 (HTTP %1): %2"))
                         .arg(resp.statusCode)
                         .arg(netErrString);
    } else {
        resp.error = trText(QStringLiteral("无法连接 Schema Registry: %1")).arg(netErrString);
    }
    return resp;
}

QByteArray buildSchemaPayloadJson(const QString &schemaType, const QString &schemaText) {
    QJsonObject obj;
    obj.insert(QStringLiteral("schema"), schemaText);
    const QString normalizedType = normalizeSchemaType(schemaType);
    if (!normalizedType.isEmpty())
        obj.insert(QStringLiteral("schemaType"), normalizedType);
    return QJsonDocument(obj).toJson(QJsonDocument::Compact);
}

QString extractCompatibilityLevel(const QByteArray &body) {
    QJsonParseError err{};
    const QJsonDocument doc = QJsonDocument::fromJson(body, &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject())
        return {};
    const QJsonObject obj = doc.object();
    QString level = obj.value(QStringLiteral("compatibilityLevel")).toString().trimmed();
    if (level.isEmpty())
        level = obj.value(QStringLiteral("compatibility")).toString().trimmed();
    return level.toUpper();
}

void appendDiffLineBounded(QVector<SchemaDiffLine> &out,
                           SchemaDiffLineKind kind,
                           const QString &text,
                           int limit,
                           bool &truncated) {
    if (int(out.size()) >= limit) {
        truncated = true;
        return;
    }
    SchemaDiffLine line;
    line.kind = kind;
    line.text = text;
    out.append(line);
}

} // namespace

QString buildSchemaRegistryBaseUrl(const ConnectionProfile &profile) {
    const QString effectiveHost = profile.transportHost.trimmed().isEmpty()
                                      ? profile.host.trimmed()
                                      : profile.transportHost.trimmed();
    const int effectivePort = profile.transportPort > 0
                                  ? profile.transportPort
                                  : (profile.port > 0 ? profile.port : kDefaultSchemaRegistryPort);
    if (effectiveHost.isEmpty())
        return {};

    if (effectiveHost.contains(QStringLiteral("://"))) {
        QUrl url(effectiveHost);
        if (!url.isValid() || url.host().isEmpty())
            return {};
        const QString scheme = url.scheme().toLower();
        if (scheme != QLatin1String("http") && scheme != QLatin1String("https"))
            return {};
        if (!profile.transportHost.trimmed().isEmpty() && profile.transportPort > 0)
            url.setPort(profile.transportPort);
        return trimTrailingSlashes(url.toString(QUrl::FullyEncoded));
    }

    const QString scheme = profile.tls ? QStringLiteral("https") : QStringLiteral("http");
    QString hostLiteral = effectiveHost;
    if (hostLiteral.contains(QLatin1Char(':')) && !hostLiteral.startsWith(QLatin1Char('['))) {
        hostLiteral = QLatin1Char('[') + hostLiteral + QLatin1Char(']');
    }

    const bool omitPort = (profile.tls && effectivePort == 443) ||
                          (!profile.tls && effectivePort == 80);
    QString base = omitPort
                       ? QStringLiteral("%1://%2").arg(scheme, hostLiteral)
                       : QStringLiteral("%1://%2:%3").arg(scheme, hostLiteral).arg(effectivePort);

    QString pathPrefix = profile.database.trimmed();
    if (!pathPrefix.isEmpty()) {
        if (!pathPrefix.startsWith(QLatin1Char('/')))
            pathPrefix.prepend(QLatin1Char('/'));
        pathPrefix = trimTrailingSlashes(pathPrefix);
        base.append(pathPrefix);
    }
    return trimTrailingSlashes(base);
}

QString prettyFormatSchemaText(const QString &schemaType, const QString &rawText) {
    const QString normalized = normalizeNewlines(rawText).trimmed();
    if (normalized.isEmpty())
        return {};

    const QString upperType = normalizeSchemaType(schemaType);
    if (upperType == QLatin1String("PROTOBUF")) {
        const QStringList lines = normalized.split(QLatin1Char('\n'));
        QStringList cleaned;
        cleaned.reserve(int(lines.size()));
        for (int i = 0; i < int(lines.size()); ++i) {
            QString line = lines.at(i);
            while (line.endsWith(QLatin1Char(' ')) || line.endsWith(QLatin1Char('\t')))
                line.chop(1);
            cleaned.append(line);
        }
        return cleaned.join(QLatin1Char('\n'));
    }

    const bool looksJson = normalized.startsWith(QLatin1Char('{')) ||
                           normalized.startsWith(QLatin1Char('['));
    if (upperType == QLatin1String("AVRO") || upperType == QLatin1String("JSON") || looksJson) {
        QJsonParseError err{};
        const QJsonDocument doc = QJsonDocument::fromJson(normalized.toUtf8(), &err);
        if (err.error == QJsonParseError::NoError && !doc.isNull()) {
            QString formatted = QString::fromUtf8(doc.toJson(QJsonDocument::Indented));
            if (formatted.endsWith(QLatin1Char('\n')))
                formatted.chop(1);
            return formatted;
        }
    }
    return normalized;
}

QVector<SchemaDiffLine> computeSchemaLineDiff(const QString &oldText,
                                              const QString &newText,
                                              int maxLines) {
    const int limit = qBound(1, maxLines, 20000);
    const QStringList oldLines = splitNormalizedLines(oldText);
    const QStringList newLines = splitNormalizedLines(newText);

    const int oldCount = int(oldLines.size());
    const int newCount = int(newLines.size());
    if (oldCount == 0 && newCount == 0)
        return {};

    int prefix = 0;
    while (prefix < oldCount && prefix < newCount &&
           oldLines.at(prefix) == newLines.at(prefix)) {
        ++prefix;
    }

    int suffix = 0;
    while (suffix < (oldCount - prefix) && suffix < (newCount - prefix) &&
           oldLines.at(oldCount - 1 - suffix) == newLines.at(newCount - 1 - suffix)) {
        ++suffix;
    }

    QVector<SchemaDiffLine> result;
    result.reserve(qMin(limit, oldCount + newCount));
    bool truncated = false;

    for (int i = 0; i < prefix; ++i)
        appendDiffLineBounded(result, SchemaDiffLineKind::Context, oldLines.at(i), limit, truncated);

    const int midOld = oldCount - prefix - suffix;
    const int midNew = newCount - prefix - suffix;

    if (midOld == 0) {
        for (int j = 0; j < midNew; ++j) {
            appendDiffLineBounded(result, SchemaDiffLineKind::Added,
                                  newLines.at(prefix + j), limit, truncated);
        }
    } else if (midNew == 0) {
        for (int i = 0; i < midOld; ++i) {
            appendDiffLineBounded(result, SchemaDiffLineKind::Removed,
                                  oldLines.at(prefix + i), limit, truncated);
        }
    } else if (qint64(midOld) * qint64(midNew) <= kMaxLcsMatrixCells) {
        const int cols = midNew + 1;
        std::vector<int> dp(std::size_t(midOld + 1) * std::size_t(cols), 0);
        for (int i = midOld - 1; i >= 0; --i) {
            const QString &oldLine = oldLines.at(prefix + i);
            const std::size_t rowOffset = std::size_t(i) * std::size_t(cols);
            const std::size_t nextRowOffset = std::size_t(i + 1) * std::size_t(cols);
            for (int j = midNew - 1; j >= 0; --j) {
                if (oldLine == newLines.at(prefix + j)) {
                    dp[rowOffset + std::size_t(j)] = dp[nextRowOffset + std::size_t(j + 1)] + 1;
                } else {
                    const int down = dp[nextRowOffset + std::size_t(j)];
                    const int right = dp[rowOffset + std::size_t(j + 1)];
                    dp[rowOffset + std::size_t(j)] = down >= right ? down : right;
                }
            }
        }

        int i = 0;
        int j = 0;
        while (i < midOld && j < midNew) {
            if (oldLines.at(prefix + i) == newLines.at(prefix + j)) {
                appendDiffLineBounded(result, SchemaDiffLineKind::Context,
                                      oldLines.at(prefix + i), limit, truncated);
                ++i;
                ++j;
            } else {
                const int down = dp[std::size_t(i + 1) * std::size_t(cols) + std::size_t(j)];
                const int right = dp[std::size_t(i) * std::size_t(cols) + std::size_t(j + 1)];
                if (down >= right) {
                    appendDiffLineBounded(result, SchemaDiffLineKind::Removed,
                                          oldLines.at(prefix + i), limit, truncated);
                    ++i;
                } else {
                    appendDiffLineBounded(result, SchemaDiffLineKind::Added,
                                          newLines.at(prefix + j), limit, truncated);
                    ++j;
                }
            }
        }
        while (i < midOld) {
            appendDiffLineBounded(result, SchemaDiffLineKind::Removed,
                                  oldLines.at(prefix + i), limit, truncated);
            ++i;
        }
        while (j < midNew) {
            appendDiffLineBounded(result, SchemaDiffLineKind::Added,
                                  newLines.at(prefix + j), limit, truncated);
            ++j;
        }
    } else {
        for (int i = 0; i < midOld; ++i) {
            appendDiffLineBounded(result, SchemaDiffLineKind::Removed,
                                  oldLines.at(prefix + i), limit, truncated);
        }
        for (int j = 0; j < midNew; ++j) {
            appendDiffLineBounded(result, SchemaDiffLineKind::Added,
                                  newLines.at(prefix + j), limit, truncated);
        }
    }

    for (int k = 0; k < suffix; ++k) {
        appendDiffLineBounded(result, SchemaDiffLineKind::Context,
                              oldLines.at(oldCount - suffix + k), limit, truncated);
    }

    if (truncated && !result.isEmpty()) {
        SchemaDiffLine notice;
        notice.kind = SchemaDiffLineKind::Context;
        notice.text = trText(QStringLiteral("... (差异已截断，仅显示前 %1 行)")).arg(limit);
        result[int(result.size()) - 1] = notice;
    }
    return result;
}

SchemaVersionRecord parseSchemaVersionJson(const QByteArray &json) {
    SchemaVersionRecord record;
    QJsonParseError err{};
    const QJsonDocument doc = QJsonDocument::fromJson(json, &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject())
        return record;

    const QJsonObject obj = doc.object();
    record.subject = obj.value(QStringLiteral("subject")).toString();
    record.version = int(jsonInteger(obj.value(QStringLiteral("version")), 0));
    record.schemaId = int(jsonInteger(obj.value(QStringLiteral("id")), 0));
    const QString rawType = normalizeSchemaType(obj.value(QStringLiteral("schemaType")).toString());
    record.schemaType = rawType.isEmpty() ? QStringLiteral("AVRO") : rawType;

    const QJsonValue schemaVal = obj.value(QStringLiteral("schema"));
    if (schemaVal.isString()) {
        record.schemaText = schemaVal.toString();
    } else if (schemaVal.isObject()) {
        record.schemaText = QString::fromUtf8(
            QJsonDocument(schemaVal.toObject()).toJson(QJsonDocument::Compact));
    } else if (schemaVal.isArray()) {
        record.schemaText = QString::fromUtf8(
            QJsonDocument(schemaVal.toArray()).toJson(QJsonDocument::Compact));
    }
    return record;
}

SchemaCompatibilityResult parseCompatibilityJson(const QByteArray &json) {
    SchemaCompatibilityResult result;
    QJsonParseError err{};
    const QJsonDocument doc = QJsonDocument::fromJson(json, &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) {
        result.error = trText(QStringLiteral("兼容性检测响应不是有效的 JSON 对象"));
        return result;
    }

    const QJsonObject obj = doc.object();
    if (!obj.contains(QStringLiteral("is_compatible"))) {
        const QString msg = obj.value(QStringLiteral("message")).toString().trimmed();
        result.error = msg.isEmpty()
                           ? trText(QStringLiteral("兼容性响应缺少 is_compatible 字段"))
                           : msg;
        return result;
    }

    result.ok = true;
    result.compatible = obj.value(QStringLiteral("is_compatible")).toBool(false);
    const QJsonArray messages = obj.value(QStringLiteral("messages")).toArray();
    for (int i = 0; i < int(messages.size()); ++i) {
        const QString msg = messages.at(i).toString().trimmed();
        if (!msg.isEmpty())
            result.messages.append(msg);
    }
    return result;
}

bool testSchemaRegistryConnection(const ConnectionProfile &profile,
                                  QString *infoOut,
                                  QString *errorOut,
                                  int timeoutMs) {
    const int boundedTimeout = qBound(500, timeoutMs, 60000);
    const HttpResponse cfgResp = executeHttpRequest(profile, "GET",
                                                    QStringLiteral("/config"),
                                                    {}, {}, boundedTimeout);
    if (cfgResp.ok) {
        const QString level = extractCompatibilityLevel(cfgResp.body);
        if (infoOut) {
            *infoOut = level.isEmpty()
                           ? trText(QStringLiteral("已连接"))
                           : trText(QStringLiteral("已连接 (默认兼容级别: %1)")).arg(level);
        }
        return true;
    }

    // Some Apicurio ccompat gateways or restricted tokens deny /config; fall back to /subjects.
    if (cfgResp.statusCode == 403 || cfgResp.statusCode == 404 ||
        cfgResp.statusCode == 405 || cfgResp.statusCode == 501) {
        const HttpResponse subjResp = executeHttpRequest(profile, "GET",
                                                         QStringLiteral("/subjects"),
                                                         {}, {}, boundedTimeout);
        if (subjResp.ok) {
            QJsonParseError err{};
            const QJsonDocument doc = QJsonDocument::fromJson(subjResp.body, &err);
            const int count = (err.error == QJsonParseError::NoError && doc.isArray())
                                  ? int(doc.array().size())
                                  : 0;
            if (infoOut) {
                *infoOut = trText(QStringLiteral("已连接 (%1 个 Subject)")).arg(count);
            }
            return true;
        }
        if (errorOut)
            *errorOut = subjResp.error;
        return false;
    }

    if (errorOut)
        *errorOut = cfgResp.error;
    return false;
}

QStringList listSchemaSubjects(const ConnectionProfile &profile, QString *errorOut) {
    const HttpResponse resp = executeHttpRequest(profile, "GET", QStringLiteral("/subjects"));
    if (!resp.ok) {
        if (errorOut)
            *errorOut = resp.error;
        return {};
    }

    QJsonParseError err{};
    const QJsonDocument doc = QJsonDocument::fromJson(resp.body, &err);
    if (err.error != QJsonParseError::NoError || !doc.isArray()) {
        if (errorOut)
            *errorOut = trText(QStringLiteral("Subject 列表响应格式无效"));
        return {};
    }

    QStringList subjects;
    const QJsonArray array = doc.array();
    const int count = qMin(int(array.size()), kMaxListedSubjects);
    subjects.reserve(count);
    for (int i = 0; i < count; ++i) {
        const QString name = array.at(i).toString().trimmed();
        if (!name.isEmpty())
            subjects.append(name);
    }
    std::sort(subjects.begin(), subjects.end(), [](const QString &a, const QString &b) {
        return a.compare(b, Qt::CaseInsensitive) < 0;
    });
    return subjects;
}

QVector<int> listSubjectVersions(const ConnectionProfile &profile,
                                 const QString &subject,
                                 QString *errorOut) {
    if (subject.trimmed().isEmpty()) {
        if (errorOut)
            *errorOut = trText(QStringLiteral("Subject 名称不能为空"));
        return {};
    }

    const QString path = QStringLiteral("/subjects/%1/versions").arg(encodePathSegment(subject));
    const HttpResponse resp = executeHttpRequest(profile, "GET", path);
    if (!resp.ok) {
        if (errorOut)
            *errorOut = resp.error;
        return {};
    }

    QJsonParseError err{};
    const QJsonDocument doc = QJsonDocument::fromJson(resp.body, &err);
    if (err.error != QJsonParseError::NoError || !doc.isArray()) {
        if (errorOut)
            *errorOut = trText(QStringLiteral("版本列表响应格式无效"));
        return {};
    }

    QVector<int> versions;
    const QJsonArray array = doc.array();
    const int count = qMin(int(array.size()), kMaxListedVersions);
    versions.reserve(count);
    for (int i = 0; i < count; ++i) {
        const int v = int(jsonInteger(array.at(i), 0));
        if (v > 0)
            versions.append(v);
    }
    std::sort(versions.begin(), versions.end());
    return versions;
}

SchemaVersionRecord fetchSchemaVersion(const ConnectionProfile &profile,
                                       const QString &subject,
                                       int version,
                                       QString *errorOut) {
    SchemaVersionRecord record;
    if (subject.trimmed().isEmpty()) {
        if (errorOut)
            *errorOut = trText(QStringLiteral("Subject 名称不能为空"));
        return record;
    }

    const QString versionSegment = version <= 0 ? QStringLiteral("latest") : QString::number(version);
    const QString path = QStringLiteral("/subjects/%1/versions/%2")
                             .arg(encodePathSegment(subject), versionSegment);
    const HttpResponse resp = executeHttpRequest(profile, "GET", path);
    if (!resp.ok) {
        if (errorOut)
            *errorOut = resp.error;
        return record;
    }

    record = parseSchemaVersionJson(resp.body);
    if (record.subject.isEmpty())
        record.subject = subject.trimmed();
    if (record.version <= 0 && version > 0)
        record.version = version;
    if (record.schemaText.isEmpty()) {
        if (errorOut)
            *errorOut = trText(QStringLiteral("Schema 版本响应缺少 schema 定义"));
    }
    return record;
}

QString fetchSubjectCompatibilityLevel(const ConnectionProfile &profile,
                                       const QString &subject,
                                       QString *errorOut) {
    if (!subject.trimmed().isEmpty()) {
        const QString path = QStringLiteral("/config/%1").arg(encodePathSegment(subject));
        const HttpResponse subjectResp = executeHttpRequest(profile, "GET", path);
        if (subjectResp.ok) {
            const QString level = extractCompatibilityLevel(subjectResp.body);
            if (!level.isEmpty())
                return level;
        } else if (subjectResp.statusCode != 404 && subjectResp.statusCode != 405 &&
                   subjectResp.statusCode != 501) {
            if (errorOut)
                *errorOut = subjectResp.error;
            return {};
        }
    }

    const HttpResponse globalResp = executeHttpRequest(profile, "GET", QStringLiteral("/config"));
    if (!globalResp.ok) {
        if (errorOut)
            *errorOut = globalResp.error;
        return {};
    }
    const QString level = extractCompatibilityLevel(globalResp.body);
    if (level.isEmpty() && errorOut)
        *errorOut = trText(QStringLiteral("未返回兼容级别配置"));
    return level;
}

SchemaCompatibilityResult checkSchemaCompatibility(const ConnectionProfile &profile,
                                                   const QString &subject,
                                                   const QString &schemaType,
                                                   const QString &schemaText,
                                                   const QString &targetVersion) {
    SchemaCompatibilityResult result;
    if (subject.trimmed().isEmpty()) {
        result.error = trText(QStringLiteral("Subject 名称不能为空"));
        return result;
    }
    if (schemaText.trimmed().isEmpty()) {
        result.error = trText(QStringLiteral("待检测 Schema 内容不能为空"));
        return result;
    }

    const QString versionSeg = targetVersion.trimmed().isEmpty()
                                   ? QStringLiteral("latest")
                                   : targetVersion.trimmed();
    const QString path = QStringLiteral("/compatibility/subjects/%1/versions/%2")
                             .arg(encodePathSegment(subject), encodePathSegment(versionSeg));
    const QByteArray payload = buildSchemaPayloadJson(schemaType, schemaText);
    const HttpResponse resp = executeHttpRequest(profile, "POST", path, payload,
                                                 QStringLiteral("verbose=true"));
    if (!resp.ok) {
        result.error = resp.error;
        return result;
    }
    return parseCompatibilityJson(resp.body);
}

SchemaOpResult registerSchemaVersion(const ConnectionProfile &profile,
                                     const QString &subject,
                                     const QString &schemaType,
                                     const QString &schemaText) {
    SchemaOpResult result;
    if (subject.trimmed().isEmpty()) {
        result.error = trText(QStringLiteral("Subject 名称不能为空"));
        return result;
    }
    if (schemaText.trimmed().isEmpty()) {
        result.error = trText(QStringLiteral("Schema 定义不能为空"));
        return result;
    }

    const QString path = QStringLiteral("/subjects/%1/versions").arg(encodePathSegment(subject));
    const QByteArray payload = buildSchemaPayloadJson(schemaType, schemaText);
    const HttpResponse resp = executeHttpRequest(profile, "POST", path, payload);
    if (!resp.ok) {
        result.error = resp.error;
        return result;
    }

    QJsonParseError err{};
    const QJsonDocument doc = QJsonDocument::fromJson(resp.body, &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) {
        result.error = trText(QStringLiteral("注册响应不是有效的 JSON 对象"));
        return result;
    }

    result.ok = true;
    result.schemaId = int(jsonInteger(doc.object().value(QStringLiteral("id")), 0));
    result.message = result.schemaId > 0
                         ? trText(QStringLiteral("已注册 Schema (ID: %1)")).arg(result.schemaId)
                         : trText(QStringLiteral("已注册 Schema 新版本"));
    return result;
}

SchemaOpResult deleteSubjectVersion(const ConnectionProfile &profile,
                                    const QString &subject,
                                    int version) {
    SchemaOpResult result;
    if (subject.trimmed().isEmpty()) {
        result.error = trText(QStringLiteral("Subject 名称不能为空"));
        return result;
    }
    if (version <= 0) {
        result.error = trText(QStringLiteral("版本号必须大于 0"));
        return result;
    }

    const QString path = QStringLiteral("/subjects/%1/versions/%2")
                             .arg(encodePathSegment(subject))
                             .arg(version);
    const HttpResponse resp = executeHttpRequest(profile, "DELETE", path);
    if (!resp.ok) {
        result.error = resp.error;
        return result;
    }

    result.ok = true;
    result.message = trText(QStringLiteral("已删除版本 v%1")).arg(version);
    return result;
}

} // namespace quesail
