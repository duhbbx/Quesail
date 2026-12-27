// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/config_watch_ops.hpp"

#include "quesail/i18n.hpp"

#include <QByteArray>
#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QRegularExpression>
#include <algorithm>

namespace quesail {
namespace {

QString compactJson(const QJsonObject &obj) {
    return QString::fromUtf8(QJsonDocument(obj).toJson(QJsonDocument::Compact));
}

QStringList splitNormalizedLines(const QString &text) {
    if (text.isEmpty())
        return {};
    QString normalized = text;
    normalized.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    normalized.replace(QLatin1Char('\r'), QLatin1Char('\n'));
    return normalized.split(QLatin1Char('\n'));
}

qint64 jsonToInt64(const QJsonValue &val, qint64 fallback = 0) {
    if (val.isDouble())
        return static_cast<qint64>(val.toDouble());
    if (val.isString()) {
        bool ok = false;
        const qint64 parsed = val.toString().trimmed().toLongLong(&ok);
        if (ok)
            return parsed;
    }
    return fallback;
}

int jsonToInt(const QJsonValue &val, int fallback = 0) {
    if (val.isDouble())
        return val.toInt(fallback);
    if (val.isString()) {
        bool ok = false;
        const int parsed = val.toString().trimmed().toInt(&ok);
        if (ok)
            return parsed;
    }
    return fallback;
}

double jsonToDouble(const QJsonValue &val, double fallback = 0.0) {
    if (val.isDouble())
        return val.toDouble(fallback);
    if (val.isString()) {
        bool ok = false;
        const double parsed = val.toString().trimmed().toDouble(&ok);
        if (ok)
            return parsed;
    }
    return fallback;
}

bool jsonToBool(const QJsonValue &val, bool fallback = false) {
    if (val.isBool())
        return val.toBool();
    if (val.isDouble())
        return val.toInt() != 0;
    if (val.isString()) {
        const QString lower = val.toString().trimmed().toLower();
        if (lower == QLatin1String("true") || lower == QLatin1String("1") ||
            lower == QLatin1String("yes") || lower == QLatin1String("passing") ||
            lower == QLatin1String("healthy")) {
            return true;
        }
        if (lower == QLatin1String("false") || lower == QLatin1String("0") ||
            lower == QLatin1String("no") || lower == QLatin1String("critical") ||
            lower == QLatin1String("warning") || lower == QLatin1String("unhealthy")) {
            return false;
        }
    }
    return fallback;
}

QString maybeDecodeBase64Utf8(const QString &input, bool tryDecode) {
    if (!tryDecode || input.isEmpty())
        return input;
    // Heuristic: only decode strict base64 strings that round-trip cleanly and look textual.
    if (input.size() % 4 != 0)
        return input;
    static const QRegularExpression b64Re(QStringLiteral("^[A-Za-z0-9+/]+={0,2}$"));
    if (!b64Re.match(input).hasMatch())
        return input;
    const QByteArray decoded = QByteArray::fromBase64(input.toLatin1());
    if (decoded.isEmpty())
        return input;
    if (QString::fromLatin1(decoded.toBase64()) != input)
        return input;
    for (int i = 0; i < int(decoded.size()); ++i) {
        const unsigned char ch = static_cast<unsigned char>(decoded.at(i));
        if (ch < 0x09 || (ch > 0x0d && ch < 0x20))
            return input;
    }
    return QString::fromUtf8(decoded);
}

QString currentTimestampIso() {
    return QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd HH:mm:ss"));
}

QString summarizeChange(ConfigWatchEventKind kind,
                        const QString &oldVal,
                        const QString &newVal) {
    switch (kind) {
    case ConfigWatchEventKind::Delete:
        return trText(QStringLiteral("已删除"));
    case ConfigWatchEventKind::Expire:
        return trText(QStringLiteral("租约过期"));
    case ConfigWatchEventKind::NodeCreated:
        return trText(QStringLiteral("创建节点（%1 字节）")).arg(int(newVal.toUtf8().size()));
    case ConfigWatchEventKind::HealthChanged:
        return newVal.isEmpty() ? trText(QStringLiteral("健康状态变更")) : newVal.left(80);
    case ConfigWatchEventKind::Put:
    case ConfigWatchEventKind::NodeDataChanged:
        if (!oldVal.isEmpty() && oldVal != newVal) {
            return trText(QStringLiteral("变更：%1 -> %2"))
                .arg(int(oldVal.toUtf8().size()))
                .arg(int(newVal.toUtf8().size()));
        }
        return trText(QStringLiteral("写入（%1 字节）")).arg(int(newVal.toUtf8().size()));
    }
    return {};
}

ConfigWatchEventKind parseWatchEventKind(const QString &raw,
                                         ConfigWatchEventKind fallback = ConfigWatchEventKind::Put) {
    const QString lower = raw.trimmed().toLower();
    if (lower == QLatin1String("delete") || lower == QLatin1String("deleted") ||
        lower == QLatin1String("nodedeleted") || lower == QLatin1String("remove")) {
        return ConfigWatchEventKind::Delete;
    }
    if (lower == QLatin1String("expire") || lower == QLatin1String("expired") ||
        lower == QLatin1String("leaseexpired")) {
        return ConfigWatchEventKind::Expire;
    }
    if (lower == QLatin1String("nodecreated") || lower == QLatin1String("create") ||
        lower == QLatin1String("created") || lower == QLatin1String("add")) {
        return ConfigWatchEventKind::NodeCreated;
    }
    if (lower == QLatin1String("nodedatachanged") || lower == QLatin1String("nodechildrenchanged") ||
        lower == QLatin1String("changed") || lower == QLatin1String("update") ||
        lower == QLatin1String("updated") || lower == QLatin1String("modify")) {
        return ConfigWatchEventKind::NodeDataChanged;
    }
    if (lower == QLatin1String("healthchanged") || lower == QLatin1String("health") ||
        lower == QLatin1String("check") || lower == QLatin1String("passing") ||
        lower == QLatin1String("warning") || lower == QLatin1String("critical")) {
        return ConfigWatchEventKind::HealthChanged;
    }
    if (lower == QLatin1String("put") || lower == QLatin1String("set") ||
        lower == QLatin1String("publish")) {
        return ConfigWatchEventKind::Put;
    }
    return fallback;
}

QString firstNonEmpty(const QJsonObject &obj, const QStringList &keys) {
    for (int i = 0; i < int(keys.size()); ++i) {
        const QJsonValue v = obj.value(keys.at(i));
        if (v.isString() && !v.toString().isEmpty())
            return v.toString();
        if (v.isDouble())
            return QString::number(static_cast<qint64>(v.toDouble()));
    }
    return {};
}

QMap<QString, QString> parseStringMap(const QJsonObject &obj) {
    QMap<QString, QString> out;
    for (auto it = obj.constBegin(); it != obj.constEnd(); ++it) {
        if (it.value().isString())
            out.insert(it.key(), it.value().toString());
        else if (it.value().isDouble())
            out.insert(it.key(), QString::number(it.value().toDouble()));
        else if (it.value().isBool())
            out.insert(it.key(), it.value().toBool() ? QStringLiteral("true") : QStringLiteral("false"));
    }
    return out;
}

QString stringifyJsonValue(const QJsonValue &val) {
    if (val.isString())
        return val.toString();
    if (val.isObject())
        return QString::fromUtf8(QJsonDocument(val.toObject()).toJson(QJsonDocument::Indented)).trimmed();
    if (val.isArray())
        return QString::fromUtf8(QJsonDocument(val.toArray()).toJson(QJsonDocument::Indented)).trimmed();
    if (val.isDouble())
        return QString::number(val.toDouble());
    if (val.isBool())
        return val.toBool() ? QStringLiteral("true") : QStringLiteral("false");
    return {};
}

ConfigWatchEvent parseSingleWatchObject(DatabaseKind kind, const QJsonObject &obj) {
    ConfigWatchEvent ev;
    ev.timestamp = firstNonEmpty(obj, QStringList{QStringLiteral("timestamp"),
                                                  QStringLiteral("time"),
                                                  QStringLiteral("eventTime"),
                                                  QStringLiteral("lastModifiedTime")});
    if (ev.timestamp.isEmpty())
        ev.timestamp = currentTimestampIso();

    if (isEtcd(kind)) {
        const QJsonObject kv = obj.contains(QStringLiteral("kv"))
            ? obj.value(QStringLiteral("kv")).toObject()
            : obj;
        const QJsonObject prevKv = obj.value(QStringLiteral("prev_kv")).toObject();
        const bool isB64 = obj.contains(QStringLiteral("kv")) ||
                           obj.value(QStringLiteral("base64")).toBool(false);
        const QString rawType = obj.value(QStringLiteral("type")).toString();
        ev.eventKind = parseWatchEventKind(rawType, ConfigWatchEventKind::Put);
        ev.key = maybeDecodeBase64Utf8(firstNonEmpty(kv, QStringList{QStringLiteral("key"),
                                                                     QStringLiteral("key_b64")}),
                                       isB64);
        ev.newValue = maybeDecodeBase64Utf8(kv.value(QStringLiteral("value")).toString(), isB64);
        ev.oldValue = maybeDecodeBase64Utf8(
            prevKv.isEmpty() ? obj.value(QStringLiteral("oldValue")).toString()
                             : prevKv.value(QStringLiteral("value")).toString(),
            isB64);
        ev.revision = jsonToInt64(kv.contains(QStringLiteral("mod_revision"))
                                      ? kv.value(QStringLiteral("mod_revision"))
                                      : obj.value(QStringLiteral("revision")));
    } else if (kind == DatabaseKind::ZooKeeper) {
        ev.eventKind = parseWatchEventKind(
            firstNonEmpty(obj, QStringList{QStringLiteral("type"), QStringLiteral("eventType")}),
            ConfigWatchEventKind::NodeDataChanged);
        ev.key = firstNonEmpty(obj, QStringList{QStringLiteral("path"), QStringLiteral("key")});
        ev.newValue = firstNonEmpty(obj, QStringList{QStringLiteral("data"), QStringLiteral("value"),
                                                     QStringLiteral("newValue")});
        ev.oldValue = firstNonEmpty(obj, QStringList{QStringLiteral("prevData"), QStringLiteral("oldValue")});
        ev.revision = jsonToInt64(obj.contains(QStringLiteral("zxid"))
                                      ? obj.value(QStringLiteral("zxid"))
                                      : (obj.contains(QStringLiteral("version"))
                                             ? obj.value(QStringLiteral("version"))
                                             : obj.value(QStringLiteral("revision"))));
    } else if (kind == DatabaseKind::Consul) {
        if (obj.contains(QStringLiteral("CheckID")) || obj.contains(QStringLiteral("Status"))) {
            ev.eventKind = ConfigWatchEventKind::HealthChanged;
            ev.key = firstNonEmpty(obj, QStringList{QStringLiteral("ServiceID"),
                                                    QStringLiteral("ServiceName"),
                                                    QStringLiteral("CheckID"),
                                                    QStringLiteral("Node")});
            ev.newValue = firstNonEmpty(obj, QStringList{QStringLiteral("Status"),
                                                         QStringLiteral("Output")});
            ev.oldValue = obj.value(QStringLiteral("PreviousStatus")).toString();
            ev.revision = jsonToInt64(obj.value(QStringLiteral("ModifyIndex")));
        } else {
            const QString rawType = obj.value(QStringLiteral("type")).toString();
            ev.eventKind = rawType.isEmpty() ? ConfigWatchEventKind::Put
                                             : parseWatchEventKind(rawType, ConfigWatchEventKind::Put);
            ev.key = firstNonEmpty(obj, QStringList{QStringLiteral("Key"), QStringLiteral("key")});
            const QString rawVal = obj.contains(QStringLiteral("Value"))
                ? obj.value(QStringLiteral("Value")).toString()
                : obj.value(QStringLiteral("value")).toString();
            ev.newValue = obj.contains(QStringLiteral("Value"))
                ? maybeDecodeBase64Utf8(rawVal, true)
                : rawVal;
            ev.oldValue = firstNonEmpty(obj, QStringList{QStringLiteral("oldValue"),
                                                         QStringLiteral("PreviousValue")});
            ev.revision = jsonToInt64(obj.contains(QStringLiteral("ModifyIndex"))
                                          ? obj.value(QStringLiteral("ModifyIndex"))
                                          : obj.value(QStringLiteral("revision")));
        }
    } else if (kind == DatabaseKind::Nacos) {
        ev.eventKind = parseWatchEventKind(
            firstNonEmpty(obj, QStringList{QStringLiteral("eventType"), QStringLiteral("type"),
                                           QStringLiteral("opType")}),
            ConfigWatchEventKind::Put);
        const QString grp = obj.value(QStringLiteral("group")).toString();
        const QString dataId = firstNonEmpty(obj, QStringList{QStringLiteral("dataId"),
                                                              QStringLiteral("key")});
        ev.key = (!grp.isEmpty() && !dataId.isEmpty()) ? (grp + QLatin1Char('/') + dataId) : dataId;
        ev.newValue = firstNonEmpty(obj, QStringList{QStringLiteral("content"),
                                                     QStringLiteral("newValue"),
                                                     QStringLiteral("value")});
        ev.oldValue = firstNonEmpty(obj, QStringList{QStringLiteral("prevContent"),
                                                     QStringLiteral("oldValue")});
        ev.revision = jsonToInt64(obj.contains(QStringLiteral("revision"))
                                      ? obj.value(QStringLiteral("revision"))
                                      : obj.value(QStringLiteral("id")));
    } else if (kind == DatabaseKind::Apollo) {
        ev.eventKind = parseWatchEventKind(
            firstNonEmpty(obj, QStringList{QStringLiteral("type"), QStringLiteral("changeType")}),
            ConfigWatchEventKind::Put);
        ev.key = firstNonEmpty(obj, QStringList{QStringLiteral("key"),
                                                QStringLiteral("namespaceName")});
        ev.newValue = firstNonEmpty(obj, QStringList{QStringLiteral("newValue"),
                                                     QStringLiteral("value")});
        ev.oldValue = firstNonEmpty(obj, QStringList{QStringLiteral("oldValue"),
                                                     QStringLiteral("previousValue")});
        ev.revision = jsonToInt64(obj.contains(QStringLiteral("releaseId"))
                                      ? obj.value(QStringLiteral("releaseId"))
                                      : (obj.contains(QStringLiteral("notificationId"))
                                             ? obj.value(QStringLiteral("notificationId"))
                                             : obj.value(QStringLiteral("revision"))));
    } else {
        ev.eventKind = parseWatchEventKind(
            firstNonEmpty(obj, QStringList{QStringLiteral("eventKind"), QStringLiteral("type")}),
            ConfigWatchEventKind::Put);
        ev.key = firstNonEmpty(obj, QStringList{QStringLiteral("key"), QStringLiteral("path")});
        ev.newValue = firstNonEmpty(obj, QStringList{QStringLiteral("newValue"), QStringLiteral("value")});
        ev.oldValue = obj.value(QStringLiteral("oldValue")).toString();
        ev.revision = jsonToInt64(obj.value(QStringLiteral("revision")));
    }

    ev.summary = obj.value(QStringLiteral("summary")).toString();
    if (ev.summary.isEmpty())
        ev.summary = summarizeChange(ev.eventKind, ev.oldValue, ev.newValue);
    return ev;
}

} // namespace

// ---------------------------------------------------------------------------
// Diff
// ---------------------------------------------------------------------------

QVector<ConfigDiffLine> computeConfigLineDiff(const QString &oldText,
                                              const QString &newText,
                                              int maxLines) {
    const QStringList left = splitNormalizedLines(oldText);
    const QStringList right = splitNormalizedLines(newText);
    const int m = int(left.size());
    const int n = int(right.size());
    QVector<ConfigDiffLine> out;

    int prefix = 0;
    while (prefix < m && prefix < n && left.at(prefix) == right.at(prefix))
        ++prefix;
    int suffix = 0;
    while (suffix < (m - prefix) && suffix < (n - prefix) &&
           left.at(m - 1 - suffix) == right.at(n - 1 - suffix)) {
        ++suffix;
    }

    out.reserve(qMax(m, n));
    for (int i = 0; i < prefix; ++i)
        out.push_back(ConfigDiffLine{ConfigDiffLine::Kind::Equal, i + 1, i + 1, left.at(i)});

    const int midM = m - prefix - suffix;
    const int midN = n - prefix - suffix;
    const qint64 cellBudget = 250000;
    const bool useDp = midM <= maxLines && midN <= maxLines &&
                       qint64(midM) * qint64(midN) <= cellBudget;

    if (useDp && midM > 0 && midN > 0) {
        const int cols = midN + 1;
        QVector<int> dp((midM + 1) * cols, 0);
        for (int i = midM - 1; i >= 0; --i) {
            for (int j = midN - 1; j >= 0; --j) {
                if (left.at(prefix + i) == right.at(prefix + j))
                    dp[i * cols + j] = dp[(i + 1) * cols + (j + 1)] + 1;
                else
                    dp[i * cols + j] = qMax(dp[(i + 1) * cols + j], dp[i * cols + (j + 1)]);
            }
        }
        int i = 0;
        int j = 0;
        while (i < midM && j < midN) {
            if (left.at(prefix + i) == right.at(prefix + j)) {
                out.push_back(ConfigDiffLine{ConfigDiffLine::Kind::Equal,
                                             prefix + i + 1, prefix + j + 1, left.at(prefix + i)});
                ++i;
                ++j;
            } else if (dp[(i + 1) * cols + j] >= dp[i * cols + (j + 1)]) {
                out.push_back(ConfigDiffLine{ConfigDiffLine::Kind::Removed,
                                             prefix + i + 1, 0, left.at(prefix + i)});
                ++i;
            } else {
                out.push_back(ConfigDiffLine{ConfigDiffLine::Kind::Added,
                                             0, prefix + j + 1, right.at(prefix + j)});
                ++j;
            }
        }
        while (i < midM) {
            out.push_back(ConfigDiffLine{ConfigDiffLine::Kind::Removed,
                                         prefix + i + 1, 0, left.at(prefix + i)});
            ++i;
        }
        while (j < midN) {
            out.push_back(ConfigDiffLine{ConfigDiffLine::Kind::Added,
                                         0, prefix + j + 1, right.at(prefix + j)});
            ++j;
        }
    } else {
        for (int i = 0; i < midM; ++i) {
            out.push_back(ConfigDiffLine{ConfigDiffLine::Kind::Removed,
                                         prefix + i + 1, 0, left.at(prefix + i)});
        }
        for (int j = 0; j < midN; ++j) {
            out.push_back(ConfigDiffLine{ConfigDiffLine::Kind::Added,
                                         0, prefix + j + 1, right.at(prefix + j)});
        }
    }

    for (int i = 0; i < suffix; ++i) {
        const int li = m - suffix + i;
        const int ri = n - suffix + i;
        out.push_back(ConfigDiffLine{ConfigDiffLine::Kind::Equal, li + 1, ri + 1, left.at(li)});
    }
    return out;
}

QString formatUnifiedConfigDiff(const QString &oldTitle,
                                const QString &oldText,
                                const QString &newTitle,
                                const QString &newText,
                                int contextLines) {
    const auto lines = computeConfigLineDiff(oldText, newText);
    const int total = int(lines.size());
    QStringList out;
    out << (QStringLiteral("--- ") + oldTitle);
    out << (QStringLiteral("+++ ") + newTitle);

    const int ctx = qMax(0, contextLines);
    QVector<bool> keep(total, false);
    bool anyChange = false;
    for (int i = 0; i < total; ++i) {
        if (lines.at(i).kind != ConfigDiffLine::Kind::Equal) {
            anyChange = true;
            const int start = qMax(0, i - ctx);
            const int end = qMin(total - 1, i + ctx);
            for (int k = start; k <= end; ++k)
                keep[k] = true;
        }
    }
    if (!anyChange)
        return out.join(QLatin1Char('\n'));

    int idx = 0;
    while (idx < total) {
        if (!keep.at(idx)) {
            ++idx;
            continue;
        }
        const int hunkStart = idx;
        while (idx < total && keep.at(idx))
            ++idx;
        const int hunkEnd = idx; // exclusive

        int oldStart = 0;
        int oldCount = 0;
        int newStart = 0;
        int newCount = 0;
        for (int k = hunkStart; k < hunkEnd; ++k) {
            const auto &line = lines.at(k);
            if (line.kind == ConfigDiffLine::Kind::Equal) {
                if (oldStart == 0) oldStart = line.oldLine;
                if (newStart == 0) newStart = line.newLine;
                ++oldCount;
                ++newCount;
            } else if (line.kind == ConfigDiffLine::Kind::Removed) {
                if (oldStart == 0) oldStart = line.oldLine;
                ++oldCount;
            } else {
                if (newStart == 0) newStart = line.newLine;
                ++newCount;
            }
        }
        out << QStringLiteral("@@ -%1,%2 +%3,%4 @@")
                   .arg(oldStart).arg(oldCount).arg(newStart).arg(newCount);
        for (int k = hunkStart; k < hunkEnd; ++k) {
            const auto &line = lines.at(k);
            if (line.kind == ConfigDiffLine::Kind::Removed)
                out << (QStringLiteral("- ") + line.text);
            else if (line.kind == ConfigDiffLine::Kind::Added)
                out << (QStringLiteral("+ ") + line.text);
            else
                out << (QStringLiteral("  ") + line.text);
        }
    }
    return out.join(QLatin1Char('\n'));
}

// ---------------------------------------------------------------------------
// Watch events
// ---------------------------------------------------------------------------

QString configWatchEventKindKey(ConfigWatchEventKind kind) {
    switch (kind) {
    case ConfigWatchEventKind::Put: return QStringLiteral("PUT");
    case ConfigWatchEventKind::Delete: return QStringLiteral("DELETE");
    case ConfigWatchEventKind::Expire: return QStringLiteral("EXPIRE");
    case ConfigWatchEventKind::NodeCreated: return QStringLiteral("NodeCreated");
    case ConfigWatchEventKind::NodeDataChanged: return QStringLiteral("NodeDataChanged");
    case ConfigWatchEventKind::HealthChanged: return QStringLiteral("HealthChanged");
    }
    return QStringLiteral("PUT");
}

QString configWatchEventKindLabel(ConfigWatchEventKind kind) {
    switch (kind) {
    case ConfigWatchEventKind::Put: return trText(QStringLiteral("写入"));
    case ConfigWatchEventKind::Delete: return trText(QStringLiteral("删除"));
    case ConfigWatchEventKind::Expire: return trText(QStringLiteral("过期"));
    case ConfigWatchEventKind::NodeCreated: return trText(QStringLiteral("节点创建"));
    case ConfigWatchEventKind::NodeDataChanged: return trText(QStringLiteral("数据变更"));
    case ConfigWatchEventKind::HealthChanged: return trText(QStringLiteral("健康变更"));
    }
    return trText(QStringLiteral("写入"));
}

QVector<ConfigWatchEvent> parseConfigWatchEvents(DatabaseKind kind,
                                                 const QString &jsonOrText) {
    QVector<ConfigWatchEvent> out;
    const QString trimmed = jsonOrText.trimmed();
    if (trimmed.isEmpty())
        return out;

    QJsonParseError err{};
    const QJsonDocument doc = QJsonDocument::fromJson(trimmed.toUtf8(), &err);
    if (err.error == QJsonParseError::NoError) {
        if (doc.isArray()) {
            const QJsonArray arr = doc.array();
            for (int i = 0; i < int(arr.size()); ++i) {
                if (arr.at(i).isObject())
                    out.push_back(parseSingleWatchObject(kind, arr.at(i).toObject()));
            }
            return out;
        }
        if (doc.isObject()) {
            const QJsonObject root = doc.object();
            const QStringList listKeys = QStringList{
                QStringLiteral("events"),
                QStringLiteral("changes"),
                QStringLiteral("configs"),
                QStringLiteral("list"),
                QStringLiteral("items"),
            };
            for (int k = 0; k < int(listKeys.size()); ++k) {
                const QJsonValue val = root.value(listKeys.at(k));
                if (val.isArray()) {
                    const QJsonArray arr = val.toArray();
                    for (int i = 0; i < int(arr.size()); ++i) {
                        if (arr.at(i).isObject())
                            out.push_back(parseSingleWatchObject(kind, arr.at(i).toObject()));
                    }
                    return out;
                }
            }
            if (root.value(QStringLiteral("result")).isObject()) {
                const QJsonObject resObj = root.value(QStringLiteral("result")).toObject();
                if (resObj.value(QStringLiteral("events")).isArray()) {
                    const QJsonArray arr = resObj.value(QStringLiteral("events")).toArray();
                    for (int i = 0; i < int(arr.size()); ++i) {
                        if (arr.at(i).isObject())
                            out.push_back(parseSingleWatchObject(kind, arr.at(i).toObject()));
                    }
                    return out;
                }
            }
            out.push_back(parseSingleWatchObject(kind, root));
            return out;
        }
    }

    // Plain-text fallback: lines like "PUT /app/key value" or "NodeCreated /zk/node v=3"
    const QStringList lines = splitNormalizedLines(trimmed);
    static const QRegularExpression textRe(
        QStringLiteral("^(\\S+)\\s+(\\S+)(?:\\s+(.*))?$"));
    for (int i = 0; i < int(lines.size()); ++i) {
        const QString line = lines.at(i).trimmed();
        if (line.isEmpty())
            continue;
        const auto m = textRe.match(line);
        if (!m.hasMatch())
            continue;
        ConfigWatchEvent ev;
        ev.timestamp = currentTimestampIso();
        ev.eventKind = parseWatchEventKind(m.captured(1), ConfigWatchEventKind::Put);
        ev.key = m.captured(2);
        ev.newValue = m.captured(3).trimmed();
        ev.summary = summarizeChange(ev.eventKind, ev.oldValue, ev.newValue);
        out.push_back(ev);
    }
    return out;
}

QString buildConfigWatchCommand(DatabaseKind kind,
                                const QString &prefixOrKey,
                                qint64 startRevision,
                                const QString &namespaceId) {
    const QString key = prefixOrKey.trimmed();
    if (isEtcd(kind)) {
        QJsonObject obj;
        obj.insert(QStringLiteral("operation"), QStringLiteral("watch"));
        if (!key.isEmpty())
            obj.insert(QStringLiteral("prefix"), key);
        if (startRevision > 0)
            obj.insert(QStringLiteral("revision"), QString::number(startRevision));
        return compactJson(obj);
    }
    if (kind == DatabaseKind::ZooKeeper) {
        return compactJson(QJsonObject{
            {QStringLiteral("operation"), QStringLiteral("watch")},
            {QStringLiteral("path"), key.isEmpty() ? QStringLiteral("/") : key},
        });
    }
    if (kind == DatabaseKind::Consul) {
        QJsonObject obj{
            {QStringLiteral("operation"), QStringLiteral("list")},
            {QStringLiteral("prefix"), key},
        };
        if (startRevision > 0)
            obj.insert(QStringLiteral("index"), QString::number(startRevision));
        return compactJson(obj);
    }
    if (kind == DatabaseKind::Nacos) {
        QJsonObject obj{{QStringLiteral("operation"), QStringLiteral("configs")}};
        if (!namespaceId.isEmpty())
            obj.insert(QStringLiteral("namespaceId"), namespaceId);
        if (!key.isEmpty())
            obj.insert(QStringLiteral("dataId"), key);
        return compactJson(obj);
    }
    if (kind == DatabaseKind::Apollo) {
        return compactJson(QJsonObject{
            {QStringLiteral("operation"), QStringLiteral("items")},
            {QStringLiteral("appId"), namespaceId},
            {QStringLiteral("env"), QStringLiteral("DEV")},
            {QStringLiteral("cluster"), QStringLiteral("default")},
            {QStringLiteral("namespaceName"), key.isEmpty() ? QStringLiteral("application") : key},
        });
    }
    return compactJson(QJsonObject{
        {QStringLiteral("operation"), QStringLiteral("watch")},
        {QStringLiteral("key"), key},
    });
}

// ---------------------------------------------------------------------------
// Revision history & rollback
// ---------------------------------------------------------------------------

QVector<ConfigRevisionEntry> parseConfigRevisionHistory(DatabaseKind kind,
                                                        const QString &jsonOrText) {
    QVector<ConfigRevisionEntry> out;
    const QString trimmed = jsonOrText.trimmed();
    if (trimmed.isEmpty())
        return out;

    QJsonParseError err{};
    const QJsonDocument doc = QJsonDocument::fromJson(trimmed.toUtf8(), &err);
    if (err.error != QJsonParseError::NoError)
        return out;

    QJsonArray items;
    if (doc.isArray()) {
        items = doc.array();
    } else if (doc.isObject()) {
        const QJsonObject root = doc.object();
        if (root.value(QStringLiteral("pageItems")).isArray())
            items = root.value(QStringLiteral("pageItems")).toArray();
        else if (root.value(QStringLiteral("releases")).isArray())
            items = root.value(QStringLiteral("releases")).toArray();
        else if (root.value(QStringLiteral("history")).isArray())
            items = root.value(QStringLiteral("history")).toArray();
        else if (root.value(QStringLiteral("revisions")).isArray())
            items = root.value(QStringLiteral("revisions")).toArray();
        else if (root.value(QStringLiteral("data")).isArray())
            items = root.value(QStringLiteral("data")).toArray();
        else if (root.value(QStringLiteral("data")).isObject()) {
            const QJsonObject dataObj = root.value(QStringLiteral("data")).toObject();
            if (dataObj.value(QStringLiteral("pageItems")).isArray())
                items = dataObj.value(QStringLiteral("pageItems")).toArray();
            else if (dataObj.value(QStringLiteral("list")).isArray())
                items = dataObj.value(QStringLiteral("list")).toArray();
        }
    }

    out.reserve(int(items.size()));
    for (int i = 0; i < int(items.size()); ++i) {
        if (!items.at(i).isObject())
            continue;
        const QJsonObject obj = items.at(i).toObject();
        ConfigRevisionEntry rev;
        rev.versionId = firstNonEmpty(obj, QStringList{
            QStringLiteral("versionId"),
            QStringLiteral("id"),
            QStringLiteral("releaseId"),
            QStringLiteral("revision"),
            QStringLiteral("mod_revision"),
            QStringLiteral("version"),
        });
        rev.author = firstNonEmpty(obj, QStringList{
            QStringLiteral("author"),
            QStringLiteral("srcUser"),
            QStringLiteral("dataChangeCreatedBy"),
            QStringLiteral("dataChangeLastModifiedBy"),
            QStringLiteral("operator"),
        });
        rev.timestamp = firstNonEmpty(obj, QStringList{
            QStringLiteral("timestamp"),
            QStringLiteral("lastModifiedTime"),
            QStringLiteral("dataChangeCreatedTime"),
            QStringLiteral("createdAt"),
            QStringLiteral("modifiedAt"),
        });
        if (kind == DatabaseKind::Apollo) {
            rev.summary = firstNonEmpty(obj, QStringList{
                QStringLiteral("comment"),
                QStringLiteral("name"),
                QStringLiteral("summary"),
            });
            rev.content = stringifyJsonValue(obj.contains(QStringLiteral("configurations"))
                                                 ? obj.value(QStringLiteral("configurations"))
                                                 : obj.value(QStringLiteral("content")));
        } else {
            rev.summary = firstNonEmpty(obj, QStringList{
                QStringLiteral("summary"),
                QStringLiteral("opType"),
                QStringLiteral("comment"),
                QStringLiteral("md5"),
            });
            rev.content = stringifyJsonValue(obj.contains(QStringLiteral("content"))
                                                 ? obj.value(QStringLiteral("content"))
                                                 : obj.value(QStringLiteral("value")));
        }
        if (!rev.versionId.isEmpty() || !rev.content.isEmpty())
            out.push_back(rev);
    }
    return out;
}

QString buildRollbackCommand(DatabaseKind kind,
                             const QString &key,
                             const QString &group,
                             const ConfigRevisionEntry &rev,
                             const QString &namespaceId) {
    if (kind == DatabaseKind::Nacos) {
        QJsonObject obj{
            {QStringLiteral("operation"), QStringLiteral("updateConfig")},
            {QStringLiteral("dataId"), key},
            {QStringLiteral("group"), group.isEmpty() ? QStringLiteral("DEFAULT_GROUP") : group},
            {QStringLiteral("content"), rev.content},
        };
        if (!rev.versionId.isEmpty())
            obj.insert(QStringLiteral("historyId"), rev.versionId);
        if (!namespaceId.isEmpty())
            obj.insert(QStringLiteral("namespaceId"), namespaceId);
        return compactJson(obj);
    }
    if (kind == DatabaseKind::Apollo) {
        QJsonObject obj{
            {QStringLiteral("operation"), QStringLiteral("rollback")},
            {QStringLiteral("releaseId"), rev.versionId},
            {QStringLiteral("namespaceName"), group.isEmpty() ? QStringLiteral("application") : group},
            {QStringLiteral("appId"), namespaceId},
            {QStringLiteral("env"), QStringLiteral("DEV")},
            {QStringLiteral("cluster"), QStringLiteral("default")},
        };
        return compactJson(obj);
    }
    if (kind == DatabaseKind::ZooKeeper) {
        return compactJson(QJsonObject{
            {QStringLiteral("operation"), QStringLiteral("set")},
            {QStringLiteral("path"), key},
            {QStringLiteral("value"), rev.content},
        });
    }
    QJsonObject obj{
        {QStringLiteral("operation"), QStringLiteral("put")},
        {QStringLiteral("key"), key},
        {QStringLiteral("value"), rev.content},
    };
    if (!rev.versionId.isEmpty())
        obj.insert(QStringLiteral("rollbackRevision"), rev.versionId);
    return compactJson(obj);
}

// ---------------------------------------------------------------------------
// Service instance governance (Nacos / Consul)
// ---------------------------------------------------------------------------

QVector<ServiceInstanceEntry> parseServiceInstances(DatabaseKind kind,
                                                    const QString &jsonOrText) {
    QVector<ServiceInstanceEntry> out;
    const QString trimmed = jsonOrText.trimmed();
    if (trimmed.isEmpty())
        return out;

    QJsonParseError err{};
    const QJsonDocument doc = QJsonDocument::fromJson(trimmed.toUtf8(), &err);
    if (err.error != QJsonParseError::NoError)
        return out;

    QString defaultService;
    QJsonArray items;
    if (doc.isArray()) {
        items = doc.array();
    } else if (doc.isObject()) {
        const QJsonObject root = doc.object();
        defaultService = firstNonEmpty(root, QStringList{QStringLiteral("name"),
                                                         QStringLiteral("serviceName"),
                                                         QStringLiteral("service")});
        if (root.value(QStringLiteral("hosts")).isArray())
            items = root.value(QStringLiteral("hosts")).toArray();
        else if (root.value(QStringLiteral("instances")).isArray())
            items = root.value(QStringLiteral("instances")).toArray();
        else if (root.value(QStringLiteral("list")).isArray())
            items = root.value(QStringLiteral("list")).toArray();
        else if (root.value(QStringLiteral("data")).isArray())
            items = root.value(QStringLiteral("data")).toArray();
        else if (root.value(QStringLiteral("data")).isObject()) {
            const QJsonObject dataObj = root.value(QStringLiteral("data")).toObject();
            if (dataObj.value(QStringLiteral("list")).isArray())
                items = dataObj.value(QStringLiteral("list")).toArray();
            else if (dataObj.value(QStringLiteral("hosts")).isArray())
                items = dataObj.value(QStringLiteral("hosts")).toArray();
        }
    }

    out.reserve(int(items.size()));
    for (int i = 0; i < int(items.size()); ++i) {
        if (!items.at(i).isObject())
            continue;
        const QJsonObject obj = items.at(i).toObject();
        ServiceInstanceEntry entry;

        if (kind == DatabaseKind::Consul && obj.contains(QStringLiteral("Service"))) {
            const QJsonObject svc = obj.value(QStringLiteral("Service")).toObject();
            const QJsonObject node = obj.value(QStringLiteral("Node")).toObject();
            entry.id = firstNonEmpty(svc, QStringList{QStringLiteral("ID"), QStringLiteral("id")});
            entry.service = firstNonEmpty(svc, QStringList{QStringLiteral("Service"),
                                                           QStringLiteral("name")});
            entry.host = firstNonEmpty(svc, QStringList{QStringLiteral("Address")});
            if (entry.host.isEmpty())
                entry.host = firstNonEmpty(node, QStringList{QStringLiteral("Address"),
                                                             QStringLiteral("Node")});
            entry.port = jsonToInt(svc.value(QStringLiteral("Port")));
            const QJsonObject weights = svc.value(QStringLiteral("Weights")).toObject();
            entry.weight = weights.contains(QStringLiteral("Passing"))
                ? jsonToDouble(weights.value(QStringLiteral("Passing")), 1.0)
                : 1.0;
            entry.ephemeral = false;
            entry.enabled = true;
            entry.healthy = true;
            const QJsonArray checks = obj.value(QStringLiteral("Checks")).toArray();
            for (int c = 0; c < int(checks.size()); ++c) {
                const QJsonObject chk = checks.at(c).toObject();
                const QString status = chk.value(QStringLiteral("Status")).toString().toLower();
                if (status == QLatin1String("maintenance"))
                    entry.enabled = false;
                if (status != QLatin1String("passing") && !status.isEmpty())
                    entry.healthy = false;
            }
            if (svc.value(QStringLiteral("Meta")).isObject())
                entry.metadata = parseStringMap(svc.value(QStringLiteral("Meta")).toObject());
        } else {
            entry.id = firstNonEmpty(obj, QStringList{QStringLiteral("instanceId"),
                                                      QStringLiteral("id"),
                                                      QStringLiteral("ID")});
            entry.service = firstNonEmpty(obj, QStringList{QStringLiteral("serviceName"),
                                                           QStringLiteral("service"),
                                                           QStringLiteral("Service")});
            if (entry.service.isEmpty())
                entry.service = defaultService;
            entry.host = firstNonEmpty(obj, QStringList{QStringLiteral("ip"),
                                                        QStringLiteral("host"),
                                                        QStringLiteral("Address")});
            entry.port = jsonToInt(obj.contains(QStringLiteral("port"))
                                       ? obj.value(QStringLiteral("port"))
                                       : obj.value(QStringLiteral("Port")));
            entry.weight = obj.contains(QStringLiteral("weight"))
                ? jsonToDouble(obj.value(QStringLiteral("weight")), 1.0)
                : 1.0;
            entry.healthy = obj.contains(QStringLiteral("healthy"))
                ? jsonToBool(obj.value(QStringLiteral("healthy")), true)
                : (obj.contains(QStringLiteral("Status"))
                       ? jsonToBool(obj.value(QStringLiteral("Status")), true)
                       : true);
            entry.enabled = obj.contains(QStringLiteral("enabled"))
                ? jsonToBool(obj.value(QStringLiteral("enabled")), true)
                : true;
            entry.ephemeral = obj.contains(QStringLiteral("ephemeral"))
                ? jsonToBool(obj.value(QStringLiteral("ephemeral")), kind != DatabaseKind::Consul)
                : (kind != DatabaseKind::Consul);
            if (obj.value(QStringLiteral("metadata")).isObject())
                entry.metadata = parseStringMap(obj.value(QStringLiteral("metadata")).toObject());
            else if (obj.value(QStringLiteral("Meta")).isObject())
                entry.metadata = parseStringMap(obj.value(QStringLiteral("Meta")).toObject());
            if (entry.id.isEmpty() && !entry.host.isEmpty())
                entry.id = QStringLiteral("%1:%2").arg(entry.host).arg(entry.port);
        }

        if (!entry.id.isEmpty() || !entry.host.isEmpty())
            out.push_back(entry);
    }
    return out;
}

QString buildServiceInstanceUpdateCommand(DatabaseKind kind,
                                          const ServiceInstanceEntry &instance,
                                          const QString &group,
                                          const QString &namespaceId) {
    QJsonObject metaObj;
    for (auto it = instance.metadata.constBegin(); it != instance.metadata.constEnd(); ++it)
        metaObj.insert(it.key(), it.value());

    if (kind == DatabaseKind::Consul) {
        QJsonObject obj{
            {QStringLiteral("operation"), QStringLiteral("updateServiceInstance")},
            {QStringLiteral("id"), instance.id},
            {QStringLiteral("service"), instance.service},
            {QStringLiteral("address"), instance.host},
            {QStringLiteral("port"), instance.port},
            {QStringLiteral("weight"), instance.weight},
            {QStringLiteral("maintenance"), !instance.enabled},
            {QStringLiteral("meta"), metaObj},
        };
        return compactJson(obj);
    }

    QJsonObject obj{
        {QStringLiteral("operation"), QStringLiteral("updateInstance")},
        {QStringLiteral("serviceName"), instance.service},
        {QStringLiteral("groupName"), group.isEmpty() ? QStringLiteral("DEFAULT_GROUP") : group},
        {QStringLiteral("ip"), instance.host},
        {QStringLiteral("port"), instance.port},
        {QStringLiteral("weight"), instance.weight},
        {QStringLiteral("enabled"), instance.enabled},
        {QStringLiteral("ephemeral"), instance.ephemeral},
        {QStringLiteral("metadata"), metaObj},
    };
    if (!instance.id.isEmpty())
        obj.insert(QStringLiteral("instanceId"), instance.id);
    if (!namespaceId.isEmpty())
        obj.insert(QStringLiteral("namespaceId"), namespaceId);
    return compactJson(obj);
}

// ---------------------------------------------------------------------------
// etcd Lease / Snapshot
// ---------------------------------------------------------------------------

QVector<EtcdLeaseInfo> parseEtcdLeases(const QString &jsonOrText) {
    QVector<EtcdLeaseInfo> out;
    const QString trimmed = jsonOrText.trimmed();
    if (trimmed.isEmpty())
        return out;

    QJsonParseError err{};
    const QJsonDocument doc = QJsonDocument::fromJson(trimmed.toUtf8(), &err);
    if (err.error != QJsonParseError::NoError)
        return out;

    QJsonArray items;
    if (doc.isArray()) {
        items = doc.array();
    } else if (doc.isObject()) {
        const QJsonObject root = doc.object();
        if (root.value(QStringLiteral("leases")).isArray())
            items = root.value(QStringLiteral("leases")).toArray();
        else if (root.contains(QStringLiteral("ID")) || root.contains(QStringLiteral("leaseId")))
            items.append(root);
    }

    out.reserve(int(items.size()));
    for (int i = 0; i < int(items.size()); ++i) {
        if (!items.at(i).isObject())
            continue;
        const QJsonObject obj = items.at(i).toObject();
        EtcdLeaseInfo info;
        info.leaseId = firstNonEmpty(obj, QStringList{QStringLiteral("leaseId"),
                                                      QStringLiteral("ID"),
                                                      QStringLiteral("id")});
        info.ttlSeconds = jsonToInt64(obj.contains(QStringLiteral("TTL"))
                                          ? obj.value(QStringLiteral("TTL"))
                                          : obj.value(QStringLiteral("ttlSeconds")));
        info.grantedTtlSeconds = jsonToInt64(obj.contains(QStringLiteral("grantedTTL"))
                                                 ? obj.value(QStringLiteral("grantedTTL"))
                                                 : obj.value(QStringLiteral("grantedTtlSeconds")),
                                             info.ttlSeconds);
        const QJsonArray keysArr = obj.contains(QStringLiteral("keys"))
            ? obj.value(QStringLiteral("keys")).toArray()
            : obj.value(QStringLiteral("attachedKeys")).toArray();
        for (int k = 0; k < int(keysArr.size()); ++k) {
            const QString keyStr = keysArr.at(k).toString();
            if (!keyStr.isEmpty())
                info.attachedKeys.push_back(keyStr);
        }
        if (!info.leaseId.isEmpty())
            out.push_back(info);
    }
    return out;
}

QString buildEtcdLeaseCommand(const QString &action,
                              const QString &leaseId,
                              qint64 ttlSeconds) {
    const QString act = action.trimmed().toLower();
    if (act == QLatin1String("grant")) {
        return compactJson(QJsonObject{
            {QStringLiteral("operation"), QStringLiteral("leaseGrant")},
            {QStringLiteral("TTL"), QString::number(qMax<qint64>(1, ttlSeconds))},
        });
    }
    if (act == QLatin1String("revoke")) {
        return compactJson(QJsonObject{
            {QStringLiteral("operation"), QStringLiteral("leaseRevoke")},
            {QStringLiteral("ID"), leaseId.trimmed()},
        });
    }
    if (act == QLatin1String("keepalive")) {
        return compactJson(QJsonObject{
            {QStringLiteral("operation"), QStringLiteral("leaseKeepAlive")},
            {QStringLiteral("ID"), leaseId.trimmed()},
        });
    }
    if (act == QLatin1String("timetolive") || act == QLatin1String("ttl")) {
        return compactJson(QJsonObject{
            {QStringLiteral("operation"), QStringLiteral("leaseTimeToLive")},
            {QStringLiteral("ID"), leaseId.trimmed()},
            {QStringLiteral("keys"), true},
        });
    }
    return compactJson(QJsonObject{
        {QStringLiteral("operation"), QStringLiteral("leaseList")},
    });
}

QString buildEtcdSnapshotCommand(const QString &outputPath,
                                 const QString &endpoints) {
    QStringList args;
    args << QStringLiteral("ETCDCTL_API=3") << QStringLiteral("etcdctl");
    if (!endpoints.trimmed().isEmpty())
        args << QStringLiteral("--endpoints=%1").arg(endpoints.trimmed());
    args << QStringLiteral("snapshot") << QStringLiteral("save");
    args << (outputPath.trimmed().isEmpty()
                 ? QStringLiteral("etcd-snapshot.db")
                 : outputPath.trimmed());
    return args.join(QLatin1Char(' '));
}

// ---------------------------------------------------------------------------
// ZooKeeper ephemeral / sequential / ACL
// ---------------------------------------------------------------------------

QString ConfigZkAclEntry::permString() const {
    return zkPermsToString(perms);
}

QString zkPermsToString(int perms) {
    QString out;
    if (perms & kZkPermCreate) out += QLatin1Char('c');
    if (perms & kZkPermDelete) out += QLatin1Char('d');
    if (perms & kZkPermRead) out += QLatin1Char('r');
    if (perms & kZkPermWrite) out += QLatin1Char('w');
    if (perms & kZkPermAdmin) out += QLatin1Char('a');
    return out;
}

int zkPermsFromString(const QString &permStr) {
    int perms = 0;
    const QString lower = permStr.trimmed().toLower();
    if (lower == QLatin1String("all"))
        return kZkPermAll;
    for (int i = 0; i < int(lower.size()); ++i) {
        const QChar ch = lower.at(i);
        if (ch == QLatin1Char('c')) perms |= kZkPermCreate;
        else if (ch == QLatin1Char('d')) perms |= kZkPermDelete;
        else if (ch == QLatin1Char('r')) perms |= kZkPermRead;
        else if (ch == QLatin1Char('w')) perms |= kZkPermWrite;
        else if (ch == QLatin1Char('a')) perms |= kZkPermAdmin;
    }
    return perms;
}

QVector<ConfigZkAclEntry> parseZkAclText(const QString &textOrJson) {
    QVector<ConfigZkAclEntry> out;
    const QString trimmed = textOrJson.trimmed();
    if (trimmed.isEmpty())
        return out;

    QJsonParseError err{};
    const QJsonDocument doc = QJsonDocument::fromJson(trimmed.toUtf8(), &err);
    if (err.error == QJsonParseError::NoError) {
        QJsonArray arr;
        if (doc.isArray())
            arr = doc.array();
        else if (doc.isObject() && doc.object().value(QStringLiteral("acl")).isArray())
            arr = doc.object().value(QStringLiteral("acl")).toArray();
        else if (doc.isObject() && doc.object().value(QStringLiteral("aclList")).isArray())
            arr = doc.object().value(QStringLiteral("aclList")).toArray();

        for (int i = 0; i < int(arr.size()); ++i) {
            if (!arr.at(i).isObject())
                continue;
            const QJsonObject obj = arr.at(i).toObject();
            ConfigZkAclEntry entry;
            entry.scheme = obj.value(QStringLiteral("scheme")).toString();
            entry.id = obj.value(QStringLiteral("id")).toString();
            const QJsonValue p = obj.value(QStringLiteral("perms"));
            entry.perms = p.isString() ? zkPermsFromString(p.toString()) : jsonToInt(p);
            if (!entry.scheme.isEmpty())
                out.push_back(entry);
        }
        if (!out.isEmpty())
            return out;
    }

    // Text formats:
    //   "world:anyone:cdrwa"
    //   "'world,'anyone : cdrwa"
    const QStringList lines = splitNormalizedLines(trimmed);
    static const QRegularExpression cliRe(
        QStringLiteral("^'?([^',:\\s]+)'?\\s*[,:]\\s*'?([^',:\\s]+)'?\\s*[:\\s]\\s*([cdrwaCDRWA]+|all|ALL)$"));
    for (int i = 0; i < int(lines.size()); ++i) {
        const QString line = lines.at(i).trimmed();
        if (line.isEmpty())
            continue;
        const auto m = cliRe.match(line);
        if (m.hasMatch()) {
            ConfigZkAclEntry entry;
            entry.scheme = m.captured(1).trimmed();
            entry.id = m.captured(2).trimmed();
            entry.perms = zkPermsFromString(m.captured(3));
            out.push_back(entry);
        }
    }
    return out;
}

ZkNodeMeta parseZkNodeMeta(const QString &jsonOrText) {
    ZkNodeMeta meta;
    const QString trimmed = jsonOrText.trimmed();
    if (trimmed.isEmpty())
        return meta;

    QJsonParseError err{};
    const QJsonDocument doc = QJsonDocument::fromJson(trimmed.toUtf8(), &err);
    if (err.error == QJsonParseError::NoError && doc.isObject()) {
        const QJsonObject obj = doc.object();
        meta.path = obj.value(QStringLiteral("path")).toString();
        meta.ephemeralOwner = jsonToInt64(obj.value(QStringLiteral("ephemeralOwner")));
        meta.ephemeral = obj.contains(QStringLiteral("ephemeral"))
            ? obj.value(QStringLiteral("ephemeral")).toBool()
            : (meta.ephemeralOwner != 0);
        meta.sequential = obj.value(QStringLiteral("sequential")).toBool(false);
        meta.version = jsonToInt(obj.contains(QStringLiteral("dataVersion"))
                                     ? obj.value(QStringLiteral("dataVersion"))
                                     : obj.value(QStringLiteral("version")));
        meta.cversion = jsonToInt(obj.value(QStringLiteral("cversion")));
        meta.aversion = jsonToInt(obj.value(QStringLiteral("aversion")));
        meta.aclList = parseZkAclText(trimmed);
        return meta;
    }
    meta.aclList = parseZkAclText(trimmed);
    return meta;
}

QString buildZkSetAclCommand(const QString &path,
                             const QVector<ConfigZkAclEntry> &aclList,
                             int version) {
    QJsonArray arr;
    for (int i = 0; i < int(aclList.size()); ++i) {
        const auto &e = aclList.at(i);
        arr.append(QJsonObject{
            {QStringLiteral("scheme"), e.scheme.trimmed()},
            {QStringLiteral("id"), e.id.trimmed()},
            {QStringLiteral("perms"), e.permString()},
        });
    }
    QJsonObject obj{
        {QStringLiteral("operation"), QStringLiteral("setAcl")},
        {QStringLiteral("path"), path.trimmed().isEmpty() ? QStringLiteral("/") : path.trimmed()},
        {QStringLiteral("acl"), arr},
        {QStringLiteral("version"), version},
    };
    return compactJson(obj);
}

// ---------------------------------------------------------------------------
// Formatting
// ---------------------------------------------------------------------------

QString formatTtlCountdown(qint64 seconds) {
    if (seconds < 0)
        return trText(QStringLiteral("永不过期"));
    if (seconds == 0)
        return trText(QStringLiteral("已过期"));
    if (seconds < 60)
        return QStringLiteral("%1s").arg(seconds);
    if (seconds < 3600)
        return QStringLiteral("%1m %2s").arg(seconds / 60).arg(seconds % 60);
    if (seconds < 86400)
        return QStringLiteral("%1h %2m").arg(seconds / 3600).arg((seconds % 3600) / 60);
    return QStringLiteral("%1d %2h").arg(seconds / 86400).arg((seconds % 86400) / 3600);
}

} // namespace quesail
