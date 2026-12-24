// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/mongodb_dba.hpp"

#include "quesail/database.hpp"
#include "quesail/i18n.hpp"
#include "quesail/json_integer.hpp"

#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QMap>
#include <QRegularExpression>
#include <QStringList>
#include <QTimeZone>

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace quesail {
namespace {

bool containsControlChars(const QString &text, bool allowWhitespace = false) {
    for (int i = 0; i < int(text.size()); ++i) {
        const ushort ch = text.at(i).unicode();
        if (ch == 0)
            return true;
        if (ch < 0x20 || ch == 0x7f) {
            if (allowWhitespace && (ch == '\n' || ch == '\r' || ch == '\t'))
                continue;
            return true;
        }
    }
    return false;
}

int clampInt(int value, int minVal, int maxVal) {
    return std::max(minVal, std::min(value, maxVal));
}

qint64 clampInt64(qint64 value, qint64 minVal, qint64 maxVal) {
    return std::max(minVal, std::min(value, maxVal));
}

QString compactJsonObject(const QJsonObject &obj) {
    return QString::fromUtf8(QJsonDocument(obj).toJson(QJsonDocument::Compact));
}

QString compactJsonArray(const QJsonArray &arr) {
    return QString::fromUtf8(QJsonDocument(arr).toJson(QJsonDocument::Compact));
}

QJsonObject parseRowJson(const QueryResult &result, int rowIndex) {
    if (rowIndex < 0 || rowIndex >= int(result.rows.size()))
        return {};
    const auto &row = result.rows.at(rowIndex);
    if (row.isEmpty())
        return {};
    const QString text = row.at(0).toString().trimmed();
    if (text.isEmpty())
        return {};
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(text.toUtf8(), &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject())
        return {};
    return doc.object();
}

qint64 extJsonInt64(const QJsonValue &val, qint64 fallback = 0) {
    if (val.isUndefined() || val.isNull())
        return fallback;
    if (val.isDouble()) {
        const double d = val.toDouble();
        if (!std::isfinite(d))
            return fallback;
        return static_cast<qint64>(d);
    }
    if (val.isString()) {
        bool ok = false;
        const qint64 n = val.toString().trimmed().toLongLong(&ok);
        return ok ? n : fallback;
    }
    if (val.isObject()) {
        const QJsonObject o = val.toObject();
        if (o.contains(QStringLiteral("$numberLong")))
            return extJsonInt64(o.value(QStringLiteral("$numberLong")), fallback);
        if (o.contains(QStringLiteral("$numberInt")))
            return extJsonInt64(o.value(QStringLiteral("$numberInt")), fallback);
        if (o.contains(QStringLiteral("$numberDouble")))
            return static_cast<qint64>(o.value(QStringLiteral("$numberDouble")).toString().toDouble());
        if (o.contains(QStringLiteral("$timestamp"))) {
            const QJsonObject ts = o.value(QStringLiteral("$timestamp")).toObject();
            return extJsonInt64(ts.value(QStringLiteral("t")), fallback);
        }
    }
    return jsonInteger(val, fallback);
}

double extJsonDouble(const QJsonValue &val, double fallback = 0.0) {
    if (val.isUndefined() || val.isNull())
        return fallback;
    if (val.isDouble()) {
        const double d = val.toDouble();
        return std::isfinite(d) ? d : fallback;
    }
    if (val.isString()) {
        bool ok = false;
        const double parsed = val.toString().trimmed().toDouble(&ok);
        return (ok && std::isfinite(parsed)) ? parsed : fallback;
    }
    if (val.isObject()) {
        const QJsonObject o = val.toObject();
        if (o.contains(QStringLiteral("$numberDouble")))
            return extJsonDouble(o.value(QStringLiteral("$numberDouble")), fallback);
        if (o.contains(QStringLiteral("$numberLong")))
            return double(extJsonInt64(o.value(QStringLiteral("$numberLong")), qint64(fallback)));
        if (o.contains(QStringLiteral("$numberInt")))
            return double(extJsonInt64(o.value(QStringLiteral("$numberInt")), qint64(fallback)));
    }
    return fallback;
}

bool extJsonBool(const QJsonValue &val, bool fallback = false) {
    if (val.isBool())
        return val.toBool();
    if (val.isDouble())
        return val.toDouble() != 0.0;
    if (val.isString()) {
        const QString s = val.toString().trimmed().toLower();
        if (s == QLatin1String("true") || s == QLatin1String("1"))
            return true;
        if (s == QLatin1String("false") || s == QLatin1String("0"))
            return false;
    }
    return fallback;
}

QString extJsonDateString(const QJsonValue &val) {
    if (val.isUndefined() || val.isNull())
        return {};
    if (val.isString())
        return val.toString();
    if (val.isObject()) {
        const QJsonObject o = val.toObject();
        if (o.contains(QStringLiteral("$date"))) {
            const QJsonValue inner = o.value(QStringLiteral("$date"));
            if (inner.isString())
                return inner.toString();
            const qint64 ms = extJsonInt64(inner, -1);
            if (ms >= 0) {
                return QDateTime::fromMSecsSinceEpoch(ms, Qt::UTC).toString(Qt::ISODateWithMs);
            }
        }
        if (o.contains(QStringLiteral("$timestamp"))) {
            const qint64 secs = extJsonInt64(o, 0);
            if (secs > 0)
                return QDateTime::fromSecsSinceEpoch(secs, Qt::UTC).toString(Qt::ISODate);
        }
    }
    return {};
}

qint64 extJsonEpochSeconds(const QJsonValue &val) {
    if (val.isUndefined() || val.isNull())
        return 0;
    if (val.isDouble() || val.isString()) {
        const QString str = val.isString() ? val.toString().trimmed() : QString{};
        if (!str.isEmpty()) {
            const QDateTime dt = QDateTime::fromString(str, Qt::ISODateWithMs);
            if (dt.isValid())
                return dt.toSecsSinceEpoch();
            const QDateTime dt2 = QDateTime::fromString(str, Qt::ISODate);
            if (dt2.isValid())
                return dt2.toSecsSinceEpoch();
            bool ok = false;
            const qint64 raw = str.toLongLong(&ok);
            if (ok && raw > 0)
                return raw > 100000000000LL ? (raw / 1000) : raw;
            return 0;
        }
        const qint64 num = extJsonInt64(val, 0);
        if (num <= 0)
            return 0;
        return num > 100000000000LL ? (num / 1000) : num;
    }
    if (val.isObject()) {
        const QJsonObject o = val.toObject();
        if (o.contains(QStringLiteral("$timestamp"))) {
            return extJsonInt64(o.value(QStringLiteral("$timestamp")).toObject().value(QStringLiteral("t")), 0);
        }
        if (o.contains(QStringLiteral("$date"))) {
            const QJsonValue inner = o.value(QStringLiteral("$date"));
            if (inner.isString())
                return extJsonEpochSeconds(inner);
            const qint64 ms = extJsonInt64(inner, 0);
            return ms > 0 ? (ms / 1000) : 0;
        }
        if (o.contains(QStringLiteral("ts"))) {
            return extJsonEpochSeconds(o.value(QStringLiteral("ts")));
        }
    }
    return 0;
}

QString formatDurationHuman(qint64 seconds) {
    if (seconds <= 0)
        return QStringLiteral("0s");
    const qint64 days = seconds / 86400;
    const qint64 hours = (seconds % 86400) / 3600;
    const qint64 mins = (seconds % 3600) / 60;
    const qint64 secs = seconds % 60;
    if (days > 0)
        return QStringLiteral("%1d %2h %3m").arg(days).arg(hours).arg(mins);
    if (hours > 0)
        return QStringLiteral("%1h %2m").arg(hours).arg(mins);
    if (mins > 0)
        return QStringLiteral("%1m %2s").arg(mins).arg(secs);
    return QStringLiteral("%1s").arg(secs);
}

QString summarizeCommand(const QJsonObject &cmdObj) {
    if (cmdObj.isEmpty())
        return {};
    return compactJsonObject(cmdObj).left(240);
}

bool isValidBackupPath(const QString &path) {
    return !path.trimmed().isEmpty() && !containsControlChars(path, false);
}

QString formatHostPortArg(const QString &host, int port) {
    const QString h = MongoDbaValidateHost(host);
    if (port < 1 || port > 65535) {
        throw std::runtime_error(
            trText(QStringLiteral("MongoDB 端口号必须在 1 到 65535 之间")).toStdString());
    }
    return QStringLiteral("%1:%2").arg(h).arg(port);
}

} // namespace

// ---------------------------------------------------------------------------
// Validation & Encoding Helpers
// ---------------------------------------------------------------------------

QString MongoDbaValidateDatabaseName(const QString &dbName) {
    const QString trimmed = dbName.trimmed();
    if (trimmed.isEmpty()) {
        throw std::runtime_error(
            trText(QStringLiteral("MongoDB 数据库名不能为空")).toStdString());
    }
    if (trimmed.size() > 64 || containsControlChars(trimmed, false)) {
        throw std::runtime_error(
            trText(QStringLiteral("MongoDB 数据库名长度或字符无效")).toStdString());
    }
    static const QRegularExpression invalidChars(QStringLiteral("[/\\\\.\"$*<>:|?\\s]"));
    if (invalidChars.match(trimmed).hasMatch()) {
        throw std::runtime_error(
            trText(QStringLiteral("MongoDB 数据库名包含非法字符")).toStdString());
    }
    return trimmed;
}

QString MongoDbaValidateCollectionName(const QString &collectionName) {
    const QString trimmed = collectionName.trimmed();
    if (trimmed.isEmpty()) {
        throw std::runtime_error(
            trText(QStringLiteral("MongoDB 集合名不能为空")).toStdString());
    }
    if (trimmed.size() > 120 || containsControlChars(trimmed, false)) {
        throw std::runtime_error(
            trText(QStringLiteral("MongoDB 集合名长度或字符无效")).toStdString());
    }
    if (trimmed.startsWith(QLatin1String("system."))) {
        // Allowed for read-only inspection only when caller targets system.profile directly.
    }
    if (trimmed.contains(QLatin1Char('$')) || trimmed.contains(QLatin1Char('\0')) ||
        trimmed.startsWith(QLatin1Char('.')) || trimmed.endsWith(QLatin1Char('.')) ||
        trimmed.contains(QStringLiteral(".."))) {
        throw std::runtime_error(
            trText(QStringLiteral("MongoDB 集合名包含非法字符")).toStdString());
    }
    static const QRegularExpression invalidWs(QStringLiteral("[\\s/\\\\\"*<>:|?]"));
    if (invalidWs.match(trimmed).hasMatch()) {
        throw std::runtime_error(
            trText(QStringLiteral("MongoDB 集合名包含非法字符")).toStdString());
    }
    return trimmed;
}

QString MongoDbaValidateHost(const QString &host) {
    const QString trimmed = host.trimmed();
    if (trimmed.isEmpty()) {
        throw std::runtime_error(
            trText(QStringLiteral("MongoDB 主机地址不能为空")).toStdString());
    }
    if (containsControlChars(trimmed, false)) {
        throw std::runtime_error(
            trText(QStringLiteral("MongoDB 主机地址包含非法控制字符")).toStdString());
    }
    static const QRegularExpression validHost(QStringLiteral("^[A-Za-z0-9._:\\[\\]-]+$"));
    if (!validHost.match(trimmed).hasMatch()) {
        throw std::runtime_error(
            trText(QStringLiteral("MongoDB 主机地址格式无效")).toStdString());
    }
    return trimmed;
}

QString MongoDbaEscapeJsonString(const QString &value) {
    const QByteArray encoded = QJsonDocument(QJsonArray{value}).toJson(QJsonDocument::Compact);
    return QString::fromUtf8(encoded.mid(1, int(encoded.size()) - 2));
}

QString MongoDbaShellQuoteArg(const QString &value) {
    QString escaped = value;
    escaped.replace(QLatin1Char('\''), QStringLiteral("'\\''"));
    return QLatin1Char('\'') + escaped + QLatin1Char('\'');
}

// ---------------------------------------------------------------------------
// 1. Slow Log Profiler & Operations
// ---------------------------------------------------------------------------

QString MongoDbaBuildProfilerStatusCommand() {
    return QStringLiteral("{\"profile\":-1}");
}

MongoDbaProfilerStatus MongoDbaParseProfilerStatus(const QueryResult &result) {
    MongoDbaProfilerStatus out;
    const QJsonObject obj = parseRowJson(result, 0);
    if (obj.isEmpty())
        return out;
    out.level = int(extJsonInt64(obj.value(QStringLiteral("was")),
                                 extJsonInt64(obj.value(QStringLiteral("level")), 0)));
    out.slowMs = int(extJsonInt64(obj.value(QStringLiteral("slowms")), 100));
    out.sampleRate = obj.contains(QStringLiteral("sampleRate"))
        ? extJsonDouble(obj.value(QStringLiteral("sampleRate")), 1.0)
        : 1.0;
    out.ok = extJsonDouble(obj.value(QStringLiteral("ok")), 0.0) >= 0.5;
    return out;
}

QString MongoDbaBuildSetProfilerCommand(int level, int slowMs, double sampleRate) {
    if (level < 0 || level > 2) {
        throw std::runtime_error(
            trText(QStringLiteral("Profiler 级别必须为 0、1 或 2")).toStdString());
    }
    if (slowMs < 0 || slowMs > 3600000) {
        throw std::runtime_error(
            trText(QStringLiteral("slowms 阈值必须在 0 到 3600000 毫秒之间")).toStdString());
    }
    if (!std::isfinite(sampleRate) || sampleRate < 0.0 || sampleRate > 1.0) {
        throw std::runtime_error(
            trText(QStringLiteral("采样率 sampleRate 必须在 0.0 到 1.0 之间")).toStdString());
    }
    QString cmd = QStringLiteral("{\"profile\":%1,\"slowms\":%2").arg(level).arg(slowMs);
    if (sampleRate < 1.0) {
        cmd += QStringLiteral(",\"sampleRate\":%1").arg(QString::number(sampleRate, 'f', 3));
    }
    cmd += QLatin1Char('}');
    return cmd;
}

QString MongoDbaBuildSlowOpsCommand(int limit, qint64 minMillis) {
    if (minMillis < 0) {
        throw std::runtime_error(
            trText(QStringLiteral("最小耗时阈值不能为负数")).toStdString());
    }
    const int boundedLimit = clampInt(limit, 1, 500);
    QString filterJson = QStringLiteral("{}");
    if (minMillis > 0) {
        filterJson = QStringLiteral("{\"millis\":{\"$gte\":%1}}").arg(minMillis);
    }
    return QStringLiteral("{\"find\":\"system.profile\",\"filter\":%1,\"sort\":{\"millis\":-1},\"limit\":%2}")
        .arg(filterJson)
        .arg(boundedLimit);
}

QVector<MongoDbaSlowOpEntry> MongoDbaParseSlowOps(const QueryResult &result) {
    QVector<MongoDbaSlowOpEntry> out;
    out.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const QJsonObject obj = parseRowJson(result, r);
        if (obj.isEmpty())
            continue;
        MongoDbaSlowOpEntry entry;
        entry.timestamp = extJsonDateString(obj.value(QStringLiteral("ts")));
        entry.op = obj.value(QStringLiteral("op")).toString();
        entry.ns = obj.value(QStringLiteral("ns")).toString();
        entry.commandSummary = summarizeCommand(obj.value(QStringLiteral("command")).toObject());
        entry.planSummary = obj.value(QStringLiteral("planSummary")).toString();
        entry.millis = extJsonInt64(obj.value(QStringLiteral("millis")), 0);
        entry.docsExamined = extJsonInt64(obj.value(QStringLiteral("docsExamined")), 0);
        entry.keysExamined = extJsonInt64(obj.value(QStringLiteral("keysExamined")), 0);
        entry.nReturned = extJsonInt64(obj.value(QStringLiteral("nreturned")), 0);
        entry.user = obj.value(QStringLiteral("user")).toString();
        out.append(entry);
    }
    return out;
}

QString MongoDbaBuildCurrentOpCommand(bool activeOnly, int minSecsRunning) {
    if (minSecsRunning < 0) {
        throw std::runtime_error(
            trText(QStringLiteral("最小运行秒数不能为负数")).toStdString());
    }
    QString cmd = QStringLiteral("{\"currentOp\":1");
    if (activeOnly)
        cmd += QStringLiteral(",\"active\":true");
    if (minSecsRunning > 0)
        cmd += QStringLiteral(",\"secs_running\":{\"$gte\":%1}").arg(minSecsRunning);
    cmd += QLatin1Char('}');
    return cmd;
}

QVector<MongoDbaCurrentOpEntry> MongoDbaParseCurrentOps(const QueryResult &result) {
    QVector<MongoDbaCurrentOpEntry> out;
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const QJsonObject doc = parseRowJson(result, r);
        if (doc.isEmpty())
            continue;
        QJsonArray items;
        if (doc.contains(QStringLiteral("inprog")) && doc.value(QStringLiteral("inprog")).isArray()) {
            items = doc.value(QStringLiteral("inprog")).toArray();
        } else if (doc.contains(QStringLiteral("opid"))) {
            items.append(doc);
        }
        for (int i = 0; i < int(items.size()); ++i) {
            const QJsonObject item = items.at(i).toObject();
            if (item.isEmpty())
                continue;
            MongoDbaCurrentOpEntry entry;
            entry.opId = extJsonInt64(item.value(QStringLiteral("opid")), 0);
            entry.active = extJsonBool(item.value(QStringLiteral("active")), false);
            entry.secsRunning = extJsonInt64(item.value(QStringLiteral("secs_running")), 0);
            entry.microsecsRunning = extJsonInt64(item.value(QStringLiteral("microsecs_running")), 0);
            entry.op = item.value(QStringLiteral("op")).toString();
            entry.ns = item.value(QStringLiteral("ns")).toString();
            entry.client = item.value(QStringLiteral("client")).toString();
            entry.desc = item.value(QStringLiteral("desc")).toString();
            entry.waitingForLock = extJsonBool(item.value(QStringLiteral("waitingForLock")), false);
            entry.commandSummary = summarizeCommand(item.value(QStringLiteral("command")).toObject());
            out.append(entry);
        }
    }
    return out;
}

QString MongoDbaBuildKillOpCommand(qint64 opId) {
    if (opId <= 0) {
        throw std::runtime_error(
            trText(QStringLiteral("opid 必须为正整数")).toStdString());
    }
    return QStringLiteral("{\"killOp\":1,\"op\":%1}").arg(opId);
}

// ---------------------------------------------------------------------------
// 2. Replica Set & Oplog Lag
// ---------------------------------------------------------------------------

QString MongoDbaBuildReplSetGetStatusCommand() {
    return QStringLiteral("{\"replSetGetStatus\":1}");
}

MongoDbaReplicaSetStatus MongoDbaParseReplSetStatus(const QueryResult &result) {
    MongoDbaReplicaSetStatus status;
    const QJsonObject doc = parseRowJson(result, 0);
    if (doc.isEmpty())
        return status;
    status.setName = doc.value(QStringLiteral("set")).toString();
    status.date = extJsonDateString(doc.value(QStringLiteral("date")));
    status.ok = extJsonDouble(doc.value(QStringLiteral("ok")), 0.0) >= 0.5;

    qint64 primaryEpochSec = 0;
    const QJsonArray membersArr = doc.value(QStringLiteral("members")).toArray();
    status.members.reserve(int(membersArr.size()));
    for (int i = 0; i < int(membersArr.size()); ++i) {
        const QJsonObject m = membersArr.at(i).toObject();
        if (m.isEmpty())
            continue;
        MongoDbaReplicaMemberStatus info;
        info.id = int(extJsonInt64(m.value(QStringLiteral("_id")), 0));
        info.name = m.value(QStringLiteral("name")).toString();
        info.health = int(extJsonInt64(m.value(QStringLiteral("health")), 0));
        info.state = int(extJsonInt64(m.value(QStringLiteral("state")), 0));
        info.stateStr = m.value(QStringLiteral("stateStr")).toString();
        info.uptimeSec = extJsonInt64(m.value(QStringLiteral("uptime")), 0);
        info.optimeDate = extJsonDateString(m.value(QStringLiteral("optimeDate")));
        info.optimeEpochSec = extJsonEpochSeconds(m.value(QStringLiteral("optimeDate")));
        if (info.optimeEpochSec <= 0 && m.contains(QStringLiteral("optime"))) {
            const QJsonObject optObj = m.value(QStringLiteral("optime")).toObject();
            info.optimeEpochSec = extJsonEpochSeconds(optObj.value(QStringLiteral("ts")));
        }
        info.pingMs = extJsonDouble(m.value(QStringLiteral("pingMs")), 0.0);
        info.self = extJsonBool(m.value(QStringLiteral("self")), false);
        info.syncSourceHost = m.value(QStringLiteral("syncSourceHost")).toString();
        if (info.stateStr.compare(QLatin1String("PRIMARY"), Qt::CaseInsensitive) == 0) {
            status.primaryName = info.name;
            primaryEpochSec = info.optimeEpochSec;
        }
        status.members.append(info);
    }

    if (primaryEpochSec > 0) {
        for (int i = 0; i < int(status.members.size()); ++i) {
            MongoDbaReplicaMemberStatus &m = status.members[i];
            if (m.stateStr.compare(QLatin1String("PRIMARY"), Qt::CaseInsensitive) == 0) {
                m.lagSeconds = 0.0;
            } else if (m.optimeEpochSec > 0 && m.health > 0) {
                m.lagSeconds = double(std::max<qint64>(0, primaryEpochSec - m.optimeEpochSec));
                if (m.lagSeconds > status.maxLagSeconds)
                    status.maxLagSeconds = m.lagSeconds;
            }
        }
    }
    return status;
}

QString MongoDbaBuildOplogBoundsCommand(bool oldest) {
    const int sortDir = oldest ? 1 : -1;
    return QStringLiteral("{\"find\":\"oplog.rs\",\"projection\":{\"ts\":1,\"t\":1,\"wall\":1},\"sort\":{\"$natural\":%1},\"limit\":1}")
        .arg(sortDir);
}

qint64 MongoDbaParseOplogTimestampEpoch(const QJsonValue &tsOrWall) {
    return extJsonEpochSeconds(tsOrWall);
}

MongoDbaOplogWindowInfo MongoDbaCalculateOplogWindow(qint64 firstEpochSec,
                                                     qint64 lastEpochSec,
                                                     qint64 oplogSizeBytes,
                                                     qint64 oplogMaxSizeBytes,
                                                     qint64 usedBytes) {
    if (firstEpochSec < 0 || lastEpochSec < 0) {
        throw std::runtime_error(
            trText(QStringLiteral("Oplog 时间戳不能为负数")).toStdString());
    }
    if (lastEpochSec < firstEpochSec) {
        throw std::runtime_error(
            trText(QStringLiteral("Oplog 最新时间戳不能早于最早时间戳")).toStdString());
    }
    if (oplogSizeBytes < 0 || oplogMaxSizeBytes < 0 || usedBytes < 0) {
        throw std::runtime_error(
            trText(QStringLiteral("Oplog 容量字节数不能为负数")).toStdString());
    }
    MongoDbaOplogWindowInfo info;
    info.firstEpochSec = firstEpochSec;
    info.lastEpochSec = lastEpochSec;
    info.windowSeconds = lastEpochSec - firstEpochSec;
    info.windowHours = double(info.windowSeconds) / 3600.0;
    info.oplogSizeBytes = oplogSizeBytes;
    info.oplogMaxSizeBytes = oplogMaxSizeBytes;
    info.usedBytes = usedBytes > 0 ? usedBytes : oplogSizeBytes;
    if (oplogMaxSizeBytes > 0) {
        info.usedPercent = std::min(100.0, (double(info.usedBytes) * 100.0) / double(oplogMaxSizeBytes));
    }
    info.formattedWindow = formatDurationHuman(info.windowSeconds);
    info.valid = true;
    return info;
}

MongoDbaOplogWindowInfo MongoDbaParseOplogWindowFromResults(const QueryResult &oldestResult,
                                                            const QueryResult &newestResult,
                                                            const QueryResult &statsResult) {
    const QJsonObject oldestDoc = parseRowJson(oldestResult, 0);
    const QJsonObject newestDoc = parseRowJson(newestResult, 0);
    qint64 firstEpoch = extJsonEpochSeconds(oldestDoc.value(QStringLiteral("ts")));
    if (firstEpoch <= 0)
        firstEpoch = extJsonEpochSeconds(oldestDoc.value(QStringLiteral("wall")));
    qint64 lastEpoch = extJsonEpochSeconds(newestDoc.value(QStringLiteral("ts")));
    if (lastEpoch <= 0)
        lastEpoch = extJsonEpochSeconds(newestDoc.value(QStringLiteral("wall")));

    qint64 sizeBytes = 0;
    qint64 maxSizeBytes = 0;
    qint64 usedBytes = 0;
    const QJsonObject statsDoc = parseRowJson(statsResult, 0);
    if (!statsDoc.isEmpty()) {
        sizeBytes = extJsonInt64(statsDoc.value(QStringLiteral("size")), 0);
        maxSizeBytes = extJsonInt64(statsDoc.value(QStringLiteral("maxSize")), 0);
        usedBytes = extJsonInt64(statsDoc.value(QStringLiteral("storageSize")), sizeBytes);
    }
    if (firstEpoch <= 0 || lastEpoch <= 0 || lastEpoch < firstEpoch) {
        MongoDbaOplogWindowInfo empty;
        empty.oplogSizeBytes = sizeBytes;
        empty.oplogMaxSizeBytes = maxSizeBytes;
        empty.usedBytes = usedBytes;
        return empty;
    }
    return MongoDbaCalculateOplogWindow(firstEpoch, lastEpoch, sizeBytes, maxSizeBytes, usedBytes);
}

// ---------------------------------------------------------------------------
// 3. Sharding & Chunk Balancing
// ---------------------------------------------------------------------------

QString MongoDbaBuildListShardsCommand() {
    return QStringLiteral("{\"listShards\":1}");
}

QVector<MongoDbaShardInfo> MongoDbaParseShards(const QueryResult &result) {
    QVector<MongoDbaShardInfo> out;
    const QJsonObject doc = parseRowJson(result, 0);
    const QJsonArray arr = doc.value(QStringLiteral("shards")).toArray();
    out.reserve(int(arr.size()));
    for (int i = 0; i < int(arr.size()); ++i) {
        const QJsonObject item = arr.at(i).toObject();
        if (item.isEmpty())
            continue;
        MongoDbaShardInfo info;
        info.id = item.value(QStringLiteral("_id")).toString();
        info.host = item.value(QStringLiteral("host")).toString();
        info.state = int(extJsonInt64(item.value(QStringLiteral("state")), 0));
        info.draining = extJsonBool(item.value(QStringLiteral("draining")), false);
        const QJsonArray tagsArr = item.value(QStringLiteral("tags")).toArray();
        QStringList tags;
        for (int t = 0; t < int(tagsArr.size()); ++t)
            tags.append(tagsArr.at(t).toString());
        info.tags = tags.join(QStringLiteral(", "));
        out.append(info);
    }
    return out;
}

QString MongoDbaBuildBalancerStatusCommand() {
    return QStringLiteral("{\"balancerStatus\":1}");
}

MongoDbaBalancerStatus MongoDbaParseBalancerStatus(const QueryResult &result) {
    MongoDbaBalancerStatus status;
    const QJsonObject doc = parseRowJson(result, 0);
    if (doc.isEmpty())
        return status;
    status.mode = doc.value(QStringLiteral("mode")).toString();
    status.inBalancerRound = extJsonBool(doc.value(QStringLiteral("inBalancerRound")), false);
    status.numBalancerRounds = extJsonInt64(doc.value(QStringLiteral("numBalancerRounds")), 0);
    status.ok = extJsonDouble(doc.value(QStringLiteral("ok")), 0.0) >= 0.5;
    return status;
}

QString MongoDbaBuildBalancerStartCommand(int maxTimeMs) {
    if (maxTimeMs < 1000 || maxTimeMs > 600000) {
        throw std::runtime_error(
            trText(QStringLiteral("maxTimeMS 必须在 1000 到 600000 毫秒之间")).toStdString());
    }
    return QStringLiteral("{\"balancerStart\":1,\"maxTimeMS\":%1}").arg(maxTimeMs);
}

QString MongoDbaBuildBalancerStopCommand(int maxTimeMs) {
    if (maxTimeMs < 1000 || maxTimeMs > 600000) {
        throw std::runtime_error(
            trText(QStringLiteral("maxTimeMS 必须在 1000 到 600000 毫秒之间")).toStdString());
    }
    return QStringLiteral("{\"balancerStop\":1,\"maxTimeMS\":%1}").arg(maxTimeMs);
}

QString MongoDbaBuildChunkDistributionCommand(const QString &nsFilter, int limit) {
    const int boundedLimit = clampInt(limit, 1, 500);
    QJsonArray pipeline;
    const QString trimmedNs = nsFilter.trimmed();
    if (!trimmedNs.isEmpty()) {
        if (containsControlChars(trimmedNs, false)) {
            throw std::runtime_error(
                trText(QStringLiteral("命名空间过滤条件包含非法控制字符")).toStdString());
        }
        QJsonObject matchNs;
        matchNs.insert(QStringLiteral("ns"), trimmedNs);
        QJsonObject matchStage;
        matchStage.insert(QStringLiteral("$match"), matchNs);
        pipeline.append(matchStage);
    }
    QJsonObject groupId;
    groupId.insert(QStringLiteral("ns"), QStringLiteral("$ns"));
    groupId.insert(QStringLiteral("shard"), QStringLiteral("$shard"));
    QJsonObject sumOne;
    sumOne.insert(QStringLiteral("$sum"), 1);
    QJsonObject groupBody;
    groupBody.insert(QStringLiteral("_id"), groupId);
    groupBody.insert(QStringLiteral("chunks"), sumOne);
    QJsonObject groupStage;
    groupStage.insert(QStringLiteral("$group"), groupBody);
    pipeline.append(groupStage);

    QJsonObject sortBody;
    sortBody.insert(QStringLiteral("chunks"), -1);
    QJsonObject sortStage;
    sortStage.insert(QStringLiteral("$sort"), sortBody);
    pipeline.append(sortStage);

    QJsonObject limitStage;
    limitStage.insert(QStringLiteral("$limit"), boundedLimit);
    pipeline.append(limitStage);

    return QStringLiteral("{\"aggregate\":\"chunks\",\"pipeline\":%1,\"cursor\":{\"batchSize\":%2}}")
        .arg(compactJsonArray(pipeline))
        .arg(boundedLimit);
}

QVector<MongoDbaChunkDistribution> MongoDbaParseChunkDistribution(const QueryResult &result) {
    QVector<MongoDbaChunkDistribution> out;
    QMap<QString, qint64> nsTotals;
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const QJsonObject doc = parseRowJson(result, r);
        if (doc.isEmpty())
            continue;
        MongoDbaChunkDistribution item;
        const QJsonObject idObj = doc.value(QStringLiteral("_id")).toObject();
        item.ns = idObj.contains(QStringLiteral("ns"))
            ? idObj.value(QStringLiteral("ns")).toString()
            : doc.value(QStringLiteral("ns")).toString();
        item.shard = idObj.contains(QStringLiteral("shard"))
            ? idObj.value(QStringLiteral("shard")).toString()
            : doc.value(QStringLiteral("shard")).toString();
        item.chunkCount = extJsonInt64(doc.value(QStringLiteral("chunks")),
                                       extJsonInt64(doc.value(QStringLiteral("count")), 0));
        nsTotals[item.ns] = nsTotals.value(item.ns, 0) + std::max<qint64>(0, item.chunkCount);
        out.append(item);
    }
    for (int i = 0; i < int(out.size()); ++i) {
        const qint64 total = nsTotals.value(out.at(i).ns, 0);
        if (total > 0) {
            out[i].sharePercent = (double(out.at(i).chunkCount) * 100.0) / double(total);
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
// 4. Index Hit Stats, Collection Stats & Redacted Backup CLI Wizard
// ---------------------------------------------------------------------------

QString MongoDbaBuildIndexStatsCommand(const QString &collectionName) {
    const QString col = MongoDbaValidateCollectionName(collectionName);
    return QStringLiteral("{\"aggregate\":%1,\"pipeline\":[{\"$indexStats\":{}}],\"cursor\":{\"batchSize\":200}}")
        .arg(MongoDbaEscapeJsonString(col));
}

QVector<MongoDbaIndexStatEntry> MongoDbaParseIndexStats(const QueryResult &result) {
    QVector<MongoDbaIndexStatEntry> out;
    out.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const QJsonObject doc = parseRowJson(result, r);
        if (doc.isEmpty())
            continue;
        MongoDbaIndexStatEntry entry;
        entry.name = doc.value(QStringLiteral("name")).toString();
        entry.keyJson = compactJsonObject(doc.value(QStringLiteral("key")).toObject());
        entry.host = doc.value(QStringLiteral("host")).toString();
        const QJsonObject accesses = doc.value(QStringLiteral("accesses")).toObject();
        entry.accessesOps = extJsonInt64(accesses.value(QStringLiteral("ops")), 0);
        entry.since = extJsonDateString(accesses.value(QStringLiteral("since")));
        entry.isUnused = (entry.accessesOps == 0 && entry.name != QLatin1String("_id_"));
        out.append(entry);
    }
    return out;
}

QString MongoDbaBuildCollStatsCommand(const QString &collectionName, int scale) {
    const QString col = MongoDbaValidateCollectionName(collectionName);
    if (scale < 1 || scale > 1073741824) {
        throw std::runtime_error(
            trText(QStringLiteral("scale 参数必须在 1 到 1073741824 之间")).toStdString());
    }
    return QStringLiteral("{\"collStats\":%1,\"scale\":%2}")
        .arg(MongoDbaEscapeJsonString(col))
        .arg(scale);
}

MongoDbaCollStatsInfo MongoDbaParseCollStats(const QueryResult &result) {
    MongoDbaCollStatsInfo info;
    const QJsonObject doc = parseRowJson(result, 0);
    if (doc.isEmpty())
        return info;
    info.ns = doc.value(QStringLiteral("ns")).toString();
    info.count = extJsonInt64(doc.value(QStringLiteral("count")), 0);
    info.sizeBytes = extJsonInt64(doc.value(QStringLiteral("size")), 0);
    info.storageSizeBytes = extJsonInt64(doc.value(QStringLiteral("storageSize")), 0);
    info.totalIndexSizeBytes = extJsonInt64(doc.value(QStringLiteral("totalIndexSize")), 0);
    info.nIndexes = int(extJsonInt64(doc.value(QStringLiteral("nindexes")), 0));
    info.avgObjSizeBytes = extJsonInt64(doc.value(QStringLiteral("avgObjSize")), 0);
    info.capped = extJsonBool(doc.value(QStringLiteral("capped")), false);
    info.ok = extJsonDouble(doc.value(QStringLiteral("ok")), 0.0) >= 0.5;
    return info;
}

QString MongoDbaBuildDumpCliCommand(const MongoDbaBackupCliOptions &options) {
    if (!isValidBackupPath(options.targetPath)) {
        throw std::runtime_error(
            trText(QStringLiteral("备份输出路径不能为空且不能包含控制字符")).toStdString());
    }
    const int parallel = clampInt(options.numParallelCollections, 1, 64);
    QStringList parts;
    parts.append(QStringLiteral("mongodump"));
    parts.append(QStringLiteral("--host=%1").arg(MongoDbaShellQuoteArg(formatHostPortArg(options.host, options.port))));

    const QString user = options.username.trimmed();
    if (!user.isEmpty()) {
        if (containsControlChars(user, false)) {
            throw std::runtime_error(
                trText(QStringLiteral("用户名包含非法控制字符")).toStdString());
        }
        parts.append(QStringLiteral("--username=%1").arg(MongoDbaShellQuoteArg(user)));
        parts.append(QStringLiteral("--password='<PASSWORD>'"));
        const QString authDb = options.authDatabase.trimmed().isEmpty()
            ? QStringLiteral("admin")
            : MongoDbaValidateDatabaseName(options.authDatabase);
        parts.append(QStringLiteral("--authenticationDatabase=%1").arg(MongoDbaShellQuoteArg(authDb)));
    }
    if (!options.database.trimmed().isEmpty()) {
        parts.append(QStringLiteral("--db=%1").arg(MongoDbaShellQuoteArg(MongoDbaValidateDatabaseName(options.database))));
    }
    if (!options.collection.trimmed().isEmpty()) {
        parts.append(QStringLiteral("--collection=%1")
                         .arg(MongoDbaShellQuoteArg(MongoDbaValidateCollectionName(options.collection))));
    }
    if (options.useArchive) {
        parts.append(QStringLiteral("--archive=%1").arg(MongoDbaShellQuoteArg(options.targetPath.trimmed())));
    } else {
        parts.append(QStringLiteral("--out=%1").arg(MongoDbaShellQuoteArg(options.targetPath.trimmed())));
    }
    if (options.gzip)
        parts.append(QStringLiteral("--gzip"));
    if (options.oplog)
        parts.append(QStringLiteral("--oplog"));
    if (options.tls)
        parts.append(QStringLiteral("--tls"));
    parts.append(QStringLiteral("--numParallelCollections=%1").arg(parallel));
    return parts.join(QLatin1Char(' '));
}

QString MongoDbaBuildRestoreCliCommand(const MongoDbaBackupCliOptions &options) {
    if (!isValidBackupPath(options.targetPath)) {
        throw std::runtime_error(
            trText(QStringLiteral("恢复输入路径不能为空且不能包含控制字符")).toStdString());
    }
    const int parallel = clampInt(options.numParallelCollections, 1, 64);
    QStringList parts;
    parts.append(QStringLiteral("mongorestore"));
    parts.append(QStringLiteral("--host=%1").arg(MongoDbaShellQuoteArg(formatHostPortArg(options.host, options.port))));

    const QString user = options.username.trimmed();
    if (!user.isEmpty()) {
        if (containsControlChars(user, false)) {
            throw std::runtime_error(
                trText(QStringLiteral("用户名包含非法控制字符")).toStdString());
        }
        parts.append(QStringLiteral("--username=%1").arg(MongoDbaShellQuoteArg(user)));
        parts.append(QStringLiteral("--password='<PASSWORD>'"));
        const QString authDb = options.authDatabase.trimmed().isEmpty()
            ? QStringLiteral("admin")
            : MongoDbaValidateDatabaseName(options.authDatabase);
        parts.append(QStringLiteral("--authenticationDatabase=%1").arg(MongoDbaShellQuoteArg(authDb)));
    }
    if (!options.database.trimmed().isEmpty()) {
        parts.append(QStringLiteral("--db=%1").arg(MongoDbaShellQuoteArg(MongoDbaValidateDatabaseName(options.database))));
    }
    if (!options.collection.trimmed().isEmpty()) {
        parts.append(QStringLiteral("--collection=%1")
                         .arg(MongoDbaShellQuoteArg(MongoDbaValidateCollectionName(options.collection))));
    }
    if (!options.nsInclude.trimmed().isEmpty()) {
        if (containsControlChars(options.nsInclude, false)) {
            throw std::runtime_error(
                trText(QStringLiteral("nsInclude 包含非法控制字符")).toStdString());
        }
        parts.append(QStringLiteral("--nsInclude=%1").arg(MongoDbaShellQuoteArg(options.nsInclude.trimmed())));
    }
    if (options.useArchive) {
        parts.append(QStringLiteral("--archive=%1").arg(MongoDbaShellQuoteArg(options.targetPath.trimmed())));
    } else {
        parts.append(QStringLiteral("--dir=%1").arg(MongoDbaShellQuoteArg(options.targetPath.trimmed())));
    }
    if (options.gzip)
        parts.append(QStringLiteral("--gzip"));
    if (options.oplog)
        parts.append(QStringLiteral("--oplogReplay"));
    if (options.dropBeforeRestore)
        parts.append(QStringLiteral("--drop"));
    if (options.tls)
        parts.append(QStringLiteral("--tls"));
    parts.append(QStringLiteral("--numParallelCollections=%1").arg(parallel));
    return parts.join(QLatin1Char(' '));
}

// ---------------------------------------------------------------------------
// 5. Bounded Live Command Execution
// ---------------------------------------------------------------------------

QueryResult MongoDbaExecuteCommand(const ConnectionProfile &profile,
                                   const QString &database,
                                   const QString &commandJson,
                                   const Cancellation &cancel,
                                   QueryLimits limits) {
    if (cancel && cancel->load()) {
        QueryResult cancelled;
        cancelled.cancelled = true;
        return cancelled;
    }
    try {
        ConnectionProfile target = profile;
        if (!database.trimmed().isEmpty())
            target.database = database.trimmed();
        else if (target.database.trimmed().isEmpty())
            target.database = QStringLiteral("admin");

        QueryLimits bounded = limits;
        bounded.maxRows = int(clampInt64(limits.maxRows, 1, 500));
        bounded.maxBytes = clampInt64(limits.maxBytes, 1024, 16 * 1024 * 1024);
        bounded.maxCellBytes = int(clampInt64(limits.maxCellBytes, 256, 256 * 1024));

        auto db = connectDatabase(target);
        if (!db) {
            QueryResult err;
            err.error = trText(QStringLiteral("无法创建 MongoDB 数据库会话"));
            return err;
        }
        return db->execute(commandJson, bounded, cancel);
    } catch (const std::exception &e) {
        QueryResult err;
        err.error = QString::fromUtf8(e.what());
        return err;
    } catch (...) {
        QueryResult err;
        err.error = trText(QStringLiteral("执行 MongoDB DBA 命令时发生未知错误"));
        return err;
    }
}

} // namespace quesail
