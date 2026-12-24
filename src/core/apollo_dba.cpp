// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/apollo_dba.hpp"

#include "quesail/apollo_commands.hpp"
#include "quesail/database.hpp"
#include "quesail/i18n.hpp"
#include "quesail/json_integer.hpp"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QSet>
#include <QUrl>

#include <algorithm>
#include <stdexcept>

namespace quesail {
namespace {

[[noreturn]] void failDba(const QString &msg) {
    throw std::runtime_error(msg.toUtf8().constData());
}

QString compactJsonStr(const QJsonObject &obj) { return QString::fromUtf8(QJsonDocument(obj).toJson(QJsonDocument::Compact)); }
QByteArray encodeSeg(const QString &seg) { return QUrl::toPercentEncoding(seg); }

QString jsonValueAsText(const QJsonValue &val) {
    if (val.isUndefined() || val.isNull()) return {};
    if (val.isString()) return val.toString();
    if (val.isBool()) return val.toBool() ? QStringLiteral("true") : QStringLiteral("false");
    if (val.isDouble()) return QString::number(val.toDouble(), 'g', 15);
    if (val.isObject()) return QString::fromUtf8(QJsonDocument(val.toObject()).toJson(QJsonDocument::Compact));
    if (val.isArray()) return QString::fromUtf8(QJsonDocument(val.toArray()).toJson(QJsonDocument::Compact));
    return {};
}

QString namespaceOpenApiUrl(const ConnectionProfile &profile, const ApolloScope &scope) {
    const QString appId = apolloValidateSegment(scope.appId, QStringLiteral("AppId"));
    const QString env = apolloValidateSegment(scope.env, QStringLiteral("环境"));
    const QString cluster = apolloValidateSegment(scope.cluster, QStringLiteral("集群"));
    const QString ns = apolloValidateSegment(scope.namespaceName, QStringLiteral("命名空间"));
    return apolloNormalizeBaseUrl(profile) +
           QStringLiteral("/openapi/v1/envs/") + QString::fromLatin1(encodeSeg(env)) +
           QStringLiteral("/apps/") + QString::fromLatin1(encodeSeg(appId)) +
           QStringLiteral("/clusters/") + QString::fromLatin1(encodeSeg(cluster)) +
           QStringLiteral("/namespaces/") + QString::fromLatin1(encodeSeg(ns));
}

ApolloDiffSummary computeMapDiff(const QMap<QString, ApolloConfigItem> &baseItems,
                                 const QMap<QString, ApolloConfigItem> &nextItems) {
    ApolloDiffSummary summary;
    QSet<QString> keySet;
    for (auto it = baseItems.constBegin(); it != baseItems.constEnd(); ++it)
        keySet.insert(it.key());
    for (auto it = nextItems.constBegin(); it != nextItems.constEnd(); ++it)
        keySet.insert(it.key());

    QStringList allKeys = keySet.values();
    std::sort(allKeys.begin(), allKeys.end());

    QStringList diffLines;
    for (int i = 0; i < int(allKeys.size()); ++i) {
        const QString &key = allKeys.at(i);
        const bool inBase = baseItems.contains(key);
        const bool inNext = nextItems.contains(key);
        ApolloDiffEntry entry;
        entry.key = key;
        if (!inBase && inNext) {
            entry.kind = ApolloDiffKind::Added;
            entry.newValue = nextItems.value(key).value;
            entry.comment = nextItems.value(key).comment;
            summary.added++;
            diffLines.append(QStringLiteral("+ %1=%2").arg(key, entry.newValue));
        } else if (inBase && !inNext) {
            entry.kind = ApolloDiffKind::Deleted;
            entry.oldValue = baseItems.value(key).value;
            entry.comment = baseItems.value(key).comment;
            summary.deleted++;
            diffLines.append(QStringLiteral("- %1=%2").arg(key, entry.oldValue));
        } else {
            const ApolloConfigItem &b = baseItems.value(key);
            const ApolloConfigItem &n = nextItems.value(key);
            entry.oldValue = b.value;
            entry.newValue = n.value;
            entry.comment = n.comment.isEmpty() ? b.comment : n.comment;
            if (b.value == n.value) {
                entry.kind = ApolloDiffKind::Unchanged;
                summary.unchanged++;
            } else {
                entry.kind = ApolloDiffKind::Modified;
                summary.modified++;
                diffLines.append(QStringLiteral("- %1=%2").arg(key, b.value));
                diffLines.append(QStringLiteral("+ %1=%2").arg(key, n.value));
            }
        }
        summary.entries.append(std::move(entry));
    }
    summary.unifiedDiff = diffLines.join(QLatin1Char('\n'));
    return summary;
}

QMap<QString, ApolloConfigItem> indexItems(const QVector<ApolloConfigItem> &items) {
    QMap<QString, ApolloConfigItem> map;
    for (int i = 0; i < int(items.size()); ++i) {
        const ApolloConfigItem &item = items.at(i);
        if (!item.key.isEmpty())
            map.insert(item.key, item);
    }
    return map;
}

void flattenJsonToMap(const QJsonValue &val, const QString &prefix, QMap<QString, QString> &out) {
    if (val.isObject()) {
        const QJsonObject obj = val.toObject();
        for (auto it = obj.constBegin(); it != obj.constEnd(); ++it) {
            const QString nextKey = prefix.isEmpty() ? it.key() : (prefix + QLatin1Char('.') + it.key());
            flattenJsonToMap(it.value(), nextKey, out);
        }
    } else if (!prefix.isEmpty()) {
        out.insert(prefix, jsonValueAsText(val));
    }
}

void insertDottedValue(QJsonObject &root, const QStringList &parts, const QString &rawVal) {
    if (parts.isEmpty())
        return;
    const QString &head = parts.at(0);
    if (parts.size() == 1) {
        if (rawVal == QLatin1String("true"))
            root.insert(head, true);
        else if (rawVal == QLatin1String("false"))
            root.insert(head, false);
        else if (rawVal == QLatin1String("null"))
            root.insert(head, QJsonValue::Null);
        else {
            bool intOk = false;
            const qint64 iv = rawVal.toLongLong(&intOk);
            if (intOk && QString::number(iv) == rawVal) {
                root.insert(head, iv);
            } else {
                bool dblOk = false;
                const double dv = rawVal.toDouble(&dblOk);
                if (dblOk && !rawVal.isEmpty() && rawVal.contains(QLatin1Char('.')))
                    root.insert(head, dv);
                else
                    root.insert(head, rawVal);
            }
        }
        return;
    }
    QJsonObject child = root.value(head).isObject() ? root.value(head).toObject() : QJsonObject{};
    QStringList tail;
    for (int i = 1; i < int(parts.size()); ++i)
        tail.append(parts.at(i));
    insertDottedValue(child, tail, rawVal);
    root.insert(head, child);
}

QString formatYamlScalar(const QJsonValue &val) {
    if (val.isNull() || val.isUndefined())
        return QStringLiteral("null");
    if (val.isBool())
        return val.toBool() ? QStringLiteral("true") : QStringLiteral("false");
    if (val.isDouble())
        return QString::number(val.toDouble(), 'g', 15);
    if (val.isArray())
        return QString::fromUtf8(QJsonDocument(val.toArray()).toJson(QJsonDocument::Compact));
    QString s = val.toString();
    const bool needsQuote = s.isEmpty() || s.trimmed() != s ||
                            s.contains(QLatin1Char(':')) || s.contains(QLatin1Char('#')) ||
                            s.contains(QLatin1Char('\n')) || s.contains(QLatin1Char('"')) ||
                            s == QLatin1String("true") || s == QLatin1String("false") ||
                            s == QLatin1String("null");
    if (!needsQuote)
        return s;
    s.replace(QLatin1Char('\\'), QStringLiteral("\\\\"));
    s.replace(QLatin1Char('"'), QStringLiteral("\\\""));
    s.replace(QLatin1Char('\n'), QStringLiteral("\\n"));
    return QLatin1Char('"') + s + QLatin1Char('"');
}

void writeYamlObject(const QJsonObject &obj, int indent, QStringList &lines) {
    const QString pad(indent, QLatin1Char(' '));
    QStringList keys = obj.keys();
    std::sort(keys.begin(), keys.end());
    for (int i = 0; i < int(keys.size()); ++i) {
        const QString &key = keys.at(i);
        const QJsonValue val = obj.value(key);
        if (val.isObject()) {
            const QJsonObject sub = val.toObject();
            if (sub.isEmpty()) {
                lines.append(pad + key + QStringLiteral(": {}"));
            } else {
                lines.append(pad + key + QLatin1Char(':'));
                writeYamlObject(sub, indent + 2, lines);
            }
        } else {
            lines.append(pad + key + QStringLiteral(": ") + formatYamlScalar(val));
        }
    }
}

QString unquoteYamlScalar(const QString &raw, bool *ok) {
    *ok = true;
    const QString t = raw.trimmed();
    if (t.isEmpty())
        return {};
    if (t.startsWith(QLatin1Char('"')) || t.startsWith(QLatin1Char('\''))) {
        const QChar quote = t.at(0);
        if (t.size() < 2 || t.at(int(t.size()) - 1) != quote) {
            *ok = false;
            return {};
        }
        QString inner = t.mid(1, int(t.size()) - 2);
        if (quote == QLatin1Char('"')) {
            inner.replace(QStringLiteral("\\n"), QStringLiteral("\n"));
            inner.replace(QStringLiteral("\\\""), QStringLiteral("\""));
            inner.replace(QStringLiteral("\\\\"), QStringLiteral("\\"));
        }
        return inner;
    }
    const int hashPos = t.indexOf(QStringLiteral(" #"));
    return (hashPos >= 0 ? t.left(hashPos) : t).trimmed();
}

void parsePropertiesContent(const QString &content,
                            QMap<QString, QString> &outMap,
                            QStringList &errors,
                            QStringList &warnings) {
    const QStringList rawLines = content.split(QLatin1Char('\n'));
    QString carried;
    int carriedLineNo = 0;
    for (int i = 0; i < int(rawLines.size()); ++i) {
        QString line = rawLines.at(i);
        if (line.endsWith(QLatin1Char('\r')))
            line.chop(1);
        if (!carried.isEmpty()) {
            line = carried + line.trimmed();
            carried.clear();
        } else {
            carriedLineNo = i + 1;
        }
        const QString trimmed = line.trimmed();
        if (trimmed.isEmpty() || trimmed.startsWith(QLatin1Char('#')) || trimmed.startsWith(QLatin1Char('!')))
            continue;
        if (trimmed.endsWith(QLatin1Char('\\'))) {
            carried = trimmed.left(int(trimmed.size()) - 1);
            continue;
        }
        const int eqPos = trimmed.indexOf(QLatin1Char('='));
        const int colonPos = trimmed.indexOf(QLatin1Char(':'));
        int sep = -1;
        if (eqPos >= 0 && colonPos >= 0)
            sep = qMin(eqPos, colonPos);
        else
            sep = qMax(eqPos, colonPos);
        if (sep <= 0) {
            errors.append(quesail::trText(QStringLiteral("第 %1 行缺少有效分隔符（= 或 :）：%2"))
                              .arg(carriedLineNo).arg(trimmed.left(60)));
            continue;
        }
        const QString key = trimmed.left(sep).trimmed();
        const QString value = trimmed.mid(sep + 1).trimmed();
        if (key.isEmpty()) {
            errors.append(quesail::trText(QStringLiteral("第 %1 行 Key 为空。")).arg(carriedLineNo));
            continue;
        }
        if (outMap.contains(key)) {
            warnings.append(quesail::trText(QStringLiteral("第 %1 行存在重复 Key：%2")).arg(carriedLineNo).arg(key));
        }
        outMap.insert(key, value);
    }
    if (!carried.isEmpty()) {
        errors.append(quesail::trText(QStringLiteral("第 %1 行续行符（\\）未正确结束。")).arg(carriedLineNo));
    }
}

void parseYamlContent(const QString &content,
                      QMap<QString, QString> &outMap,
                      QStringList &errors,
                      QStringList &warnings) {
    const QStringList lines = content.split(QLatin1Char('\n'));
    QVector<QPair<int, QString>> stack;
    for (int i = 0; i < int(lines.size()); ++i) {
        QString line = lines.at(i);
        if (line.endsWith(QLatin1Char('\r')))
            line.chop(1);
        const int lineNo = i + 1;
        if (line.trimmed().isEmpty() || line.trimmed().startsWith(QLatin1Char('#')))
            continue;
        int indent = 0;
        while (indent < int(line.size()) && line.at(indent) == QLatin1Char(' '))
            indent++;
        if (indent < int(line.size()) && line.at(indent) == QLatin1Char('\t')) {
            errors.append(quesail::trText(QStringLiteral("第 %1 行 YAML 缩进不能使用 Tab。")).arg(lineNo));
            continue;
        }
        const QString trimmed = line.mid(indent).trimmed();
        if (trimmed.startsWith(QLatin1String("- "))) {
            while (!stack.isEmpty() && stack.last().first >= indent)
                stack.removeLast();
            QStringList keyParts;
            for (int k = 0; k < int(stack.size()); ++k)
                keyParts.append(stack.at(k).second);
            const QString parentKey = keyParts.join(QLatin1Char('.'));
            bool valOk = true;
            const QString itemVal = unquoteYamlScalar(trimmed.mid(2), &valOk);
            if (!valOk) {
                errors.append(quesail::trText(QStringLiteral("第 %1 行字符串引号未闭合。")).arg(lineNo));
                continue;
            }
            const QString prev = outMap.value(parentKey);
            outMap.insert(parentKey, prev.isEmpty() ? itemVal : (prev + QLatin1Char(',') + itemVal));
            continue;
        }
        const int colonPos = trimmed.indexOf(QLatin1Char(':'));
        if (colonPos <= 0) {
            errors.append(quesail::trText(QStringLiteral("第 %1 行缺少 YAML 键值分隔符（:）。")).arg(lineNo));
            continue;
        }
        const QString key = trimmed.left(colonPos).trimmed();
        const QString afterColon = trimmed.mid(colonPos + 1).trimmed();
        while (!stack.isEmpty() && stack.last().first >= indent)
            stack.removeLast();
        QStringList fullParts;
        for (int k = 0; k < int(stack.size()); ++k)
            fullParts.append(stack.at(k).second);
        fullParts.append(key);
        const QString fullKey = fullParts.join(QLatin1Char('.'));
        if (afterColon.isEmpty()) {
            stack.append(qMakePair(indent, key));
        } else {
            bool valOk = true;
            const QString val = unquoteYamlScalar(afterColon, &valOk);
            if (!valOk) {
                errors.append(quesail::trText(QStringLiteral("第 %1 行字符串引号未闭合。")).arg(lineNo));
                continue;
            }
            if (outMap.contains(fullKey))
                warnings.append(quesail::trText(QStringLiteral("第 %1 行存在重复 Key：%2")).arg(lineNo).arg(fullKey));
            outMap.insert(fullKey, val);
        }
    }
}

QJsonObject mapToNestedJson(const QMap<QString, QString> &flat) {
    QJsonObject root;
    for (auto it = flat.constBegin(); it != flat.constEnd(); ++it)
        insertDottedValue(root, it.key().split(QLatin1Char('.')), it.value());
    return root;
}

QString mapToProperties(const QMap<QString, QString> &flat) {
    QStringList lines;
    for (auto it = flat.constBegin(); it != flat.constEnd(); ++it)
        lines.append(it.key() + QLatin1Char('=') + it.value());
    return lines.join(QLatin1Char('\n'));
}

QStringList curlPreamble() {
    return QStringList{
        QStringLiteral("#!/usr/bin/env bash"),
        QStringLiteral("set -euo pipefail"),
        QStringLiteral(": \"${APOLLO_OPENAPI_TOKEN:?请先导出环境变量 APOLLO_OPENAPI_TOKEN}\"")
    };
}

QStringList nonEmptyTrimmed(const QStringList &items) {
    QStringList out;
    for (int i = 0; i < int(items.size()); ++i) {
        const QString t = items.at(i).trimmed();
        if (!t.isEmpty())
            out.append(t);
    }
    return out;
}

} // namespace

QString apolloValidateSegment(const QString &value, const QString &label) {
    const QString trimmed = value.trimmed();
    if (trimmed.isEmpty() || int(trimmed.size()) > 256 ||
        trimmed.contains(QLatin1Char('/')) || trimmed.contains(QLatin1Char('\\')) ||
        trimmed == QStringLiteral(".") || trimmed == QStringLiteral("..")) {
        failDba(quesail::trText(QStringLiteral("Apollo %1 无效。")).arg(label));
    }
    for (int i = 0; i < int(trimmed.size()); ++i) {
        const ushort ch = trimmed.at(i).unicode();
        if (ch < 0x20 || ch == 0x7f)
            failDba(quesail::trText(QStringLiteral("Apollo %1 包含非法控制字符。")).arg(label));
    }
    return trimmed;
}

QString apolloShellQuote(const QString &value) {
    QString escaped = value;
    escaped.replace(QLatin1Char('\''), QStringLiteral("'\"'\"'"));
    return QLatin1Char('\'') + escaped + QLatin1Char('\'');
}

QString apolloNormalizeBaseUrl(const ConnectionProfile &profile) {
    const QString scheme = profile.tls ? QStringLiteral("https") : QStringLiteral("http");
    QString host = profile.host.trimmed().isEmpty() ? QStringLiteral("127.0.0.1") : profile.host.trimmed();
    if (host.startsWith(QStringLiteral("http://")))
        return host.endsWith(QLatin1Char('/')) ? host.left(int(host.size()) - 1) : host;
    if (host.startsWith(QStringLiteral("https://")))
        return host.endsWith(QLatin1Char('/')) ? host.left(int(host.size()) - 1) : host;
    while (host.endsWith(QLatin1Char('/')))
        host.chop(1);
    const int port = profile.port > 0 ? profile.port : 8070;
    return QStringLiteral("%1://%2:%3").arg(scheme, host).arg(port);
}

QueryResult apolloExecuteCommand(const ConnectionProfile &profile,
                                 const QJsonObject &command,
                                 const Cancellation &cancel,
                                 QueryLimits limits) {
    if (cancel && cancel->load()) {
        QueryResult cancelled;
        cancelled.cancelled = true;
        return cancelled;
    }
    try {
        auto db = connectDatabase(profile);
        if (!db) {
            QueryResult err;
            err.error = quesail::trText(QStringLiteral("无法创建 Apollo 会话。"));
            return err;
        }
        return db->execute(compactJsonStr(command), limits, cancel);
    } catch (const std::exception &e) {
        QueryResult err;
        err.error = QString::fromUtf8(e.what());
        return err;
    } catch (...) {
        QueryResult err;
        err.error = quesail::trText(QStringLiteral("执行 Apollo 命令时发生未知错误。"));
        return err;
    }
}

QVector<ApolloConfigItem> parseApolloItemsJson(const QString &rawJson, QString *error) {
    QVector<ApolloConfigItem> items;
    const QString trimmed = rawJson.trimmed();
    if (trimmed.isEmpty())
        return items;
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(trimmed.toUtf8(), &err);
    if (err.error != QJsonParseError::NoError) {
        if (error)
            *error = quesail::trText(QStringLiteral("配置项 JSON 解析失败：%1")).arg(err.errorString());
        return items;
    }
    if (doc.isArray()) {
        const QJsonArray arr = doc.array();
        for (int i = 0; i < int(arr.size()); ++i) {
            const QJsonObject obj = arr.at(i).toObject();
            const QString key = obj.value(QStringLiteral("key")).toString();
            if (key.isEmpty())
                continue;
            ApolloConfigItem item;
            item.key = key;
            item.value = jsonValueAsText(obj.value(QStringLiteral("value")));
            item.comment = obj.value(QStringLiteral("comment")).toString();
            item.lastModifiedBy = obj.value(QStringLiteral("dataChangeLastModifiedBy")).toString();
            item.lastModifiedTime = obj.value(QStringLiteral("dataChangeLastModifiedTime")).toString();
            items.append(std::move(item));
        }
        return items;
    }
    if (doc.isObject()) {
        const QJsonObject obj = doc.object();
        if (obj.value(QStringLiteral("items")).isArray())
            return parseApolloItemsJson(
                QString::fromUtf8(QJsonDocument(obj.value(QStringLiteral("items")).toArray()).toJson(QJsonDocument::Compact)),
                error);
        if (obj.value(QStringLiteral("content")).isArray())
            return parseApolloItemsJson(
                QString::fromUtf8(QJsonDocument(obj.value(QStringLiteral("content")).toArray()).toJson(QJsonDocument::Compact)),
                error);
        for (auto it = obj.constBegin(); it != obj.constEnd(); ++it) {
            ApolloConfigItem item;
            item.key = it.key();
            item.value = jsonValueAsText(it.value());
            items.append(std::move(item));
        }
    }
    return items;
}

QMap<QString, QString> parseApolloReleaseConfigsJson(const QString &rawJson,
                                                     QString *releaseKeyOut,
                                                     QString *releaseNameOut,
                                                     QString *error) {
    QMap<QString, QString> configs;
    const QString trimmed = rawJson.trimmed();
    if (trimmed.isEmpty())
        return configs;
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(trimmed.toUtf8(), &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) {
        if (error)
            *error = quesail::trText(QStringLiteral("已发布版本 JSON 解析失败。"));
        return configs;
    }
    const QJsonObject obj = doc.object();
    if (releaseKeyOut)
        *releaseKeyOut = obj.value(QStringLiteral("releaseKey")).toString();
    if (releaseNameOut)
        *releaseNameOut = obj.value(QStringLiteral("name")).toString();
    QJsonObject cfgObj;
    const QJsonValue cfgVal = obj.value(QStringLiteral("configurations"));
    if (cfgVal.isObject()) {
        cfgObj = cfgVal.toObject();
    } else if (cfgVal.isString()) {
        const QJsonDocument inner = QJsonDocument::fromJson(cfgVal.toString().toUtf8(), &err);
        if (err.error == QJsonParseError::NoError && inner.isObject())
            cfgObj = inner.object();
    } else {
        cfgObj = obj;
    }
    for (auto it = cfgObj.constBegin(); it != cfgObj.constEnd(); ++it)
        configs.insert(it.key(), jsonValueAsText(it.value()));
    return configs;
}

ApolloDiffSummary diffApolloDraftVsPublished(const QVector<ApolloConfigItem> &items,
                                             const QJsonObject &publishedRelease) {
    QMap<QString, QString> published;
    const QJsonValue cfgVal = publishedRelease.value(QStringLiteral("configurations"));
    QJsonObject cfgObj;
    if (cfgVal.isObject()) {
        cfgObj = cfgVal.toObject();
    } else if (cfgVal.isString()) {
        QJsonParseError err;
        const QJsonDocument doc = QJsonDocument::fromJson(cfgVal.toString().toUtf8(), &err);
        if (err.error == QJsonParseError::NoError && doc.isObject())
            cfgObj = doc.object();
    } else {
        cfgObj = publishedRelease;
    }
    for (auto it = cfgObj.constBegin(); it != cfgObj.constEnd(); ++it)
        published.insert(it.key(), jsonValueAsText(it.value()));
    return diffApolloDraftVsPublished(items, published);
}

ApolloDiffSummary diffApolloDraftVsPublished(const QVector<ApolloConfigItem> &items,
                                             const QMap<QString, QString> &publishedConfigs) {
    QMap<QString, ApolloConfigItem> baseMap;
    for (auto it = publishedConfigs.constBegin(); it != publishedConfigs.constEnd(); ++it) {
        ApolloConfigItem item;
        item.key = it.key();
        item.value = it.value();
        baseMap.insert(it.key(), item);
    }
    return computeMapDiff(baseMap, indexItems(items));
}

ApolloDiffSummary diffApolloEnvironments(const QVector<ApolloConfigItem> &sourceItems,
                                         const QVector<ApolloConfigItem> &targetItems) {
    return computeMapDiff(indexItems(targetItems), indexItems(sourceItems));
}

QVector<QJsonObject> buildApolloSyncCommands(const ApolloScope &targetScope,
                                             const QVector<ApolloConfigItem> &sourceItems,
                                             const QVector<ApolloConfigItem> &targetItems,
                                             bool includeDeletes) {
    const QString appId = apolloValidateSegment(targetScope.appId, QStringLiteral("AppId"));
    const QString env = apolloValidateSegment(targetScope.env, QStringLiteral("环境"));
    const QString cluster = apolloValidateSegment(targetScope.cluster, QStringLiteral("集群"));
    const QString ns = apolloValidateSegment(targetScope.namespaceName, QStringLiteral("命名空间"));
    const QString op = targetScope.operatorName.trimmed().isEmpty()
        ? QStringLiteral("apollo")
        : targetScope.operatorName.trimmed();
    const ApolloDiffSummary diff = diffApolloEnvironments(sourceItems, targetItems);

    QVector<QJsonObject> cmds;
    for (int i = 0; i < int(diff.entries.size()); ++i) {
        const ApolloDiffEntry &e = diff.entries.at(i);
        if (e.kind == ApolloDiffKind::Added) {
            cmds.append(apolloMutationCommand(
                QStringLiteral("createItem"), appId, env, cluster, ns,
                QJsonObject{{QStringLiteral("key"), e.key},
                            {QStringLiteral("value"), e.newValue},
                            {QStringLiteral("comment"), e.comment},
                            {QStringLiteral("dataChangeCreatedBy"), op}}));
        } else if (e.kind == ApolloDiffKind::Modified) {
            cmds.append(apolloMutationCommand(
                QStringLiteral("updateItem"), appId, env, cluster, ns,
                QJsonObject{{QStringLiteral("key"), e.key},
                            {QStringLiteral("value"), e.newValue},
                            {QStringLiteral("comment"), e.comment},
                            {QStringLiteral("dataChangeLastModifiedBy"), op}}));
        } else if (e.kind == ApolloDiffKind::Deleted && includeDeletes) {
            cmds.append(apolloMutationCommand(
                QStringLiteral("deleteItem"), appId, env, cluster, ns,
                QJsonObject{{QStringLiteral("key"), e.key},
                            {QStringLiteral("confirm"), e.key},
                            {QStringLiteral("operator"), op}}));
        }
    }
    return cmds;
}

QString buildApolloSyncCurlScript(const ConnectionProfile &profile,
                                  const ApolloScope &targetScope,
                                  const QVector<ApolloConfigItem> &sourceItems,
                                  const QVector<ApolloConfigItem> &targetItems,
                                  bool includeDeletes) {
    const QVector<QJsonObject> cmds = buildApolloSyncCommands(targetScope, sourceItems, targetItems, includeDeletes);
    const QString base = apolloNormalizeBaseUrl(profile);
    QStringList lines = curlPreamble();
    lines.append(QString());
    if (cmds.isEmpty()) {
        lines.append(QStringLiteral("# 源环境与目标环境配置完全一致，无需同步。"));
        return lines.join(QLatin1Char('\n'));
    }
    for (int i = 0; i < int(cmds.size()); ++i) {
        const ApolloRequest req = apolloCommand(cmds.at(i));
        const QString url = base + QString::fromUtf8(req.path);
        if (req.body.isEmpty()) {
            lines.append(QStringLiteral("curl -fsS -X %1 -H \"Authorization: ${APOLLO_OPENAPI_TOKEN}\" %2")
                             .arg(QString::fromLatin1(req.method), apolloShellQuote(url)));
        } else {
            lines.append(QStringLiteral("curl -fsS -X %1 -H \"Authorization: ${APOLLO_OPENAPI_TOKEN}\" -H \"Content-Type: application/json\" -d %2 %3")
                             .arg(QString::fromLatin1(req.method),
                                  apolloShellQuote(QString::fromUtf8(req.body)),
                                  apolloShellQuote(url)));
        }
    }
    return lines.join(QLatin1Char('\n'));
}

QString apolloFormatKey(ApolloConfigFormat format) {
    switch (format) {
    case ApolloConfigFormat::Properties: return QStringLiteral("properties");
    case ApolloConfigFormat::Yaml: return QStringLiteral("yaml");
    case ApolloConfigFormat::Json: return QStringLiteral("json");
    }
    return QStringLiteral("properties");
}

ApolloConfigFormat parseApolloConfigFormat(const QString &text, bool *ok) {
    const QString norm = text.trimmed().toLower();
    if (ok) *ok = true;
    if (norm == QLatin1String("yaml") || norm == QLatin1String("yml")) return ApolloConfigFormat::Yaml;
    if (norm == QLatin1String("json")) return ApolloConfigFormat::Json;
    if (norm == QLatin1String("properties") || norm == QLatin1String("prop")) return ApolloConfigFormat::Properties;
    if (ok) *ok = false;
    return ApolloConfigFormat::Properties;
}

ApolloFormatResult validateApolloConfig(const QString &content, ApolloConfigFormat format) {
    ApolloFormatResult res;
    res.sourceFormat = format;
    res.targetFormat = format;
    QMap<QString, QString> flat;
    if (format == ApolloConfigFormat::Json) {
        QJsonParseError err;
        const QJsonDocument doc = QJsonDocument::fromJson(content.toUtf8(), &err);
        if (err.error != QJsonParseError::NoError || (!doc.isObject() && !doc.isArray())) {
            res.errors.append(quesail::trText(QStringLiteral("JSON 语法错误：%1")).arg(err.errorString()));
            res.ok = false;
            return res;
        }
        if (doc.isObject())
            flattenJsonToMap(doc.object(), QString{}, flat);
        else
            res.warnings.append(quesail::trText(QStringLiteral("顶层为 JSON 数组，转换为 properties 时建议使用对象。")));
        res.keyCount = doc.isObject() ? int(flat.size()) : int(doc.array().size());
        res.ok = true;
        res.converted = QString::fromUtf8(doc.toJson(QJsonDocument::Indented));
        return res;
    }
    if (format == ApolloConfigFormat::Properties) {
        parsePropertiesContent(content, flat, res.errors, res.warnings);
        res.keyCount = int(flat.size());
        res.ok = res.errors.isEmpty();
        res.converted = mapToProperties(flat);
        return res;
    }
    parseYamlContent(content, flat, res.errors, res.warnings);
    res.keyCount = int(flat.size());
    res.ok = res.errors.isEmpty();
    QStringList yamlLines;
    writeYamlObject(mapToNestedJson(flat), 0, yamlLines);
    res.converted = yamlLines.join(QLatin1Char('\n'));
    return res;
}

ApolloFormatResult convertApolloConfig(const QString &content,
                                       ApolloConfigFormat from,
                                       ApolloConfigFormat to) {
    ApolloFormatResult res;
    res.sourceFormat = from;
    res.targetFormat = to;
    QMap<QString, QString> flat;
    QJsonObject nested;

    if (from == ApolloConfigFormat::Json) {
        QJsonParseError err;
        const QJsonDocument doc = QJsonDocument::fromJson(content.toUtf8(), &err);
        if (err.error != QJsonParseError::NoError || !doc.isObject()) {
            res.errors.append(quesail::trText(QStringLiteral("源 JSON 必须为有效对象：%1")).arg(err.errorString()));
            return res;
        }
        nested = doc.object();
        flattenJsonToMap(nested, QString{}, flat);
    } else if (from == ApolloConfigFormat::Properties) {
        parsePropertiesContent(content, flat, res.errors, res.warnings);
        nested = mapToNestedJson(flat);
    } else {
        parseYamlContent(content, flat, res.errors, res.warnings);
        nested = mapToNestedJson(flat);
    }

    res.keyCount = int(flat.size());
    res.ok = res.errors.isEmpty();
    if (!res.ok)
        return res;

    if (to == ApolloConfigFormat::Properties) {
        res.converted = mapToProperties(flat);
    } else if (to == ApolloConfigFormat::Json) {
        res.converted = QString::fromUtf8(QJsonDocument(nested).toJson(QJsonDocument::Indented));
    } else {
        QStringList yamlLines;
        writeYamlObject(nested, 0, yamlLines);
        res.converted = yamlLines.join(QLatin1Char('\n'));
    }
    return res;
}

QJsonObject buildApolloPublishCommand(const ApolloScope &scope,
                                      const QString &releaseTitle,
                                      const QString &releaseComment,
                                      bool emergencyPublish) {
    const QString title = releaseTitle.trimmed();
    if (title.isEmpty())
        failDba(quesail::trText(QStringLiteral("请填写 Apollo 发布标题。")));
    const QString op = scope.operatorName.trimmed().isEmpty()
        ? QStringLiteral("apollo")
        : scope.operatorName.trimmed();
    return apolloMutationCommand(
        QStringLiteral("publish"),
        apolloValidateSegment(scope.appId, QStringLiteral("AppId")),
        apolloValidateSegment(scope.env, QStringLiteral("环境")),
        apolloValidateSegment(scope.cluster, QStringLiteral("集群")),
        apolloValidateSegment(scope.namespaceName, QStringLiteral("命名空间")),
        QJsonObject{{QStringLiteral("releaseTitle"), title},
                    {QStringLiteral("releaseComment"), releaseComment},
                    {QStringLiteral("releasedBy"), op},
                    {QStringLiteral("isEmergencyPublish"), emergencyPublish}});
}

QJsonObject buildApolloRollbackCommand(const ApolloScope &scope, const QString &releaseId) {
    const QString rid = releaseId.trimmed();
    bool ok = false;
    if (rid.toLongLong(&ok) <= 0 || !ok)
        failDba(quesail::trText(QStringLiteral("Apollo 发布 ID 必须为正整数。")));
    const QString op = scope.operatorName.trimmed().isEmpty()
        ? QStringLiteral("apollo")
        : scope.operatorName.trimmed();
    return QJsonObject{
        {QStringLiteral("operation"), QStringLiteral("rollback")},
        {QStringLiteral("appId"), apolloValidateSegment(scope.appId, QStringLiteral("AppId"))},
        {QStringLiteral("env"), apolloValidateSegment(scope.env, QStringLiteral("环境"))},
        {QStringLiteral("releaseId"), rid},
        {QStringLiteral("operator"), op}
    };
}

QJsonObject buildApolloGrayBranchPayload(const ApolloScope &scope,
                                         const QVector<ApolloGrayRule> &rules,
                                         const QString &branchName) {
    const QString op = scope.operatorName.trimmed().isEmpty()
        ? QStringLiteral("apollo")
        : scope.operatorName.trimmed();
    QJsonArray ruleItems;
    for (int i = 0; i < int(rules.size()); ++i) {
        const ApolloGrayRule &r = rules.at(i);
        const QString clientApp = r.clientAppId.trimmed();
        if (clientApp.isEmpty()) continue;
        QJsonArray ipArr;
        for (const QString &ip : nonEmptyTrimmed(r.clientIpList)) ipArr.append(ip);
        QJsonArray labelArr;
        for (const QString &lbl : nonEmptyTrimmed(r.clientLabelList)) labelArr.append(lbl);
        ruleItems.append(QJsonObject{{QStringLiteral("clientAppId"), clientApp},
                                     {QStringLiteral("clientIpList"), ipArr},
                                     {QStringLiteral("clientLabelList"), labelArr}});
    }
    return QJsonObject{
        {QStringLiteral("branchName"), branchName.trimmed().isEmpty() ? QStringLiteral("gray") : branchName.trimmed()},
        {QStringLiteral("ruleItems"), ruleItems},
        {QStringLiteral("dataChangeLastModifiedBy"), op}
    };
}

QString buildApolloPublishCurlScript(const ConnectionProfile &profile,
                                     const ApolloScope &scope,
                                     const QString &releaseTitle,
                                     const QString &releaseComment,
                                     bool emergencyPublish) {
    const ApolloRequest req = apolloCommand(buildApolloPublishCommand(scope, releaseTitle, releaseComment, emergencyPublish));
    const QString url = apolloNormalizeBaseUrl(profile) + QString::fromUtf8(req.path);
    QStringList lines = curlPreamble();
    lines.append(QStringLiteral("curl -fsS -X POST -H \"Authorization: ${APOLLO_OPENAPI_TOKEN}\" -H \"Content-Type: application/json\" -d %1 %2")
                     .arg(apolloShellQuote(QString::fromUtf8(req.body)), apolloShellQuote(url)));
    return lines.join(QLatin1Char('\n'));
}

QString buildApolloRollbackCurlScript(const ConnectionProfile &profile,
                                      const ApolloScope &scope,
                                      const QString &releaseId) {
    const ApolloRequest req = apolloCommand(buildApolloRollbackCommand(scope, releaseId));
    const QString url = apolloNormalizeBaseUrl(profile) + QString::fromUtf8(req.path);
    QStringList lines = curlPreamble();
    lines.append(QStringLiteral("curl -fsS -X PUT -H \"Authorization: ${APOLLO_OPENAPI_TOKEN}\" %1")
                     .arg(apolloShellQuote(url)));
    return lines.join(QLatin1Char('\n'));
}

QString buildApolloGrayBranchCurlScript(const ConnectionProfile &profile,
                                        const ApolloScope &scope,
                                        const QVector<ApolloGrayRule> &rules,
                                        const QString &branchName) {
    const QString nsUrl = namespaceOpenApiUrl(profile, scope);
    const QJsonObject payload = buildApolloGrayBranchPayload(scope, rules, branchName);
    const QString branch = payload.value(QStringLiteral("branchName")).toString();
    const QString payloadJson = compactJsonStr(payload);
    QStringList lines = curlPreamble();
    lines.append(QStringLiteral("# 1) 创建灰度分支（若已存在可跳过）"));
    lines.append(QStringLiteral("curl -fsS -X POST -H \"Authorization: ${APOLLO_OPENAPI_TOKEN}\" %1")
                     .arg(apolloShellQuote(nsUrl + QStringLiteral("/branches"))));
    lines.append(QStringLiteral("# 2) 更新灰度发布规则"));
    lines.append(QStringLiteral("curl -fsS -X PUT -H \"Authorization: ${APOLLO_OPENAPI_TOKEN}\" -H \"Content-Type: application/json\" -d %1 %2")
                     .arg(apolloShellQuote(payloadJson),
                          apolloShellQuote(nsUrl + QStringLiteral("/branches/") +
                                           QString::fromLatin1(encodeSeg(branch)) +
                                           QStringLiteral("/rules"))));
    return lines.join(QLatin1Char('\n'));
}

QVector<ApolloInstanceInfo> parseApolloInstancesJson(const QString &rawJson, QString *error) {
    QVector<ApolloInstanceInfo> out;
    const QString trimmed = rawJson.trimmed();
    if (trimmed.isEmpty())
        return out;
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(trimmed.toUtf8(), &err);
    if (err.error != QJsonParseError::NoError) {
        if (error)
            *error = quesail::trText(QStringLiteral("实例 JSON 解析失败：%1")).arg(err.errorString());
        return out;
    }
    QJsonArray arr;
    if (doc.isArray())
        arr = doc.array();
    else if (doc.isObject() && doc.object().value(QStringLiteral("content")).isArray())
        arr = doc.object().value(QStringLiteral("content")).toArray();
    else if (doc.isObject() && doc.object().value(QStringLiteral("instances")).isArray())
        arr = doc.object().value(QStringLiteral("instances")).toArray();
    for (int i = 0; i < int(arr.size()); ++i) {
        const QJsonObject obj = arr.at(i).toObject();
        ApolloInstanceInfo info;
        info.ip = obj.value(QStringLiteral("ip")).toString();
        info.dataCenter = obj.value(QStringLiteral("dataCenter")).toString();
        info.cluster = obj.value(QStringLiteral("clusterName")).toString();
        info.releaseKey = obj.value(QStringLiteral("releaseKey")).toString();
        info.namespaceName = obj.value(QStringLiteral("namespaceName")).toString();
        const qint64 idVal = jsonInteger(obj.value(QStringLiteral("id")), -1);
        info.instanceId = idVal >= 0 ? QString::number(idVal) : obj.value(QStringLiteral("id")).toString();
        const QJsonArray cfgs = obj.value(QStringLiteral("configs")).toArray();
        if (info.releaseKey.isEmpty() && !cfgs.isEmpty()) {
            const QJsonObject c0 = cfgs.at(0).toObject();
            info.releaseKey = c0.value(QStringLiteral("releaseKey")).toString();
            if (info.namespaceName.isEmpty())
                info.namespaceName = c0.value(QStringLiteral("namespaceName")).toString();
        }
        if (!info.ip.isEmpty() || !info.instanceId.isEmpty())
            out.append(std::move(info));
    }
    return out;
}

ApolloInstanceAnalysis analyzeApolloInstances(const QVector<ApolloInstanceInfo> &instances,
                                              const QString &latestReleaseKey) {
    ApolloInstanceAnalysis res;
    res.totalInstances = int(instances.size());
    res.latestReleaseKey = latestReleaseKey.trimmed();
    QMap<QString, int> counts;
    for (int i = 0; i < int(instances.size()); ++i) {
        const ApolloInstanceInfo &inst = instances.at(i);
        const QString key = inst.releaseKey.trimmed().isEmpty()
            ? QStringLiteral("<unknown>")
            : inst.releaseKey.trimmed();
        counts[key] = counts.value(key, 0) + 1;
        if (key == QLatin1String("<unknown>")) {
            res.unknownCount++;
            res.outdatedInstances.append(inst);
        } else if (!res.latestReleaseKey.isEmpty() && key == res.latestReleaseKey) {
            res.upToDateCount++;
        } else if (!res.latestReleaseKey.isEmpty()) {
            res.outdatedCount++;
            res.outdatedInstances.append(inst);
        }
    }
    if (res.totalInstances > 0 && res.latestReleaseKey.isEmpty()) {
        QString topKey;
        int topCount = -1;
        for (auto it = counts.constBegin(); it != counts.constEnd(); ++it) {
            if (it.value() > topCount && it.key() != QLatin1String("<unknown>")) {
                topCount = it.value();
                topKey = it.key();
            }
        }
        res.latestReleaseKey = topKey;
        res.upToDateCount = topCount > 0 ? topCount : 0;
        res.outdatedCount = res.totalInstances - res.upToDateCount - res.unknownCount;
        res.outdatedInstances.clear();
        for (int i = 0; i < int(instances.size()); ++i) {
            if (instances.at(i).releaseKey.trimmed() != res.latestReleaseKey)
                res.outdatedInstances.append(instances.at(i));
        }
    }

    for (auto it = counts.constBegin(); it != counts.constEnd(); ++it) {
        ApolloVersionBucket bucket;
        bucket.releaseKey = it.key();
        bucket.count = it.value();
        bucket.sharePercent = res.totalInstances > 0
            ? (100.0 * double(it.value()) / double(res.totalInstances))
            : 0.0;
        bucket.isLatest = (!res.latestReleaseKey.isEmpty() && it.key() == res.latestReleaseKey);
        res.distribution.append(bucket);
    }
    std::sort(res.distribution.begin(), res.distribution.end(),
              [](const ApolloVersionBucket &a, const ApolloVersionBucket &b) {
                  if (a.isLatest != b.isLatest)
                      return a.isLatest;
                  return a.count > b.count;
              });

    if (res.totalInstances == 0) {
        res.consistencyPercent = 0.0;
        res.healthTone = QStringLiteral("default");
        res.healthLabel = quesail::trText(QStringLiteral("无在线实例"));
    } else {
        res.consistencyPercent = 100.0 * double(res.upToDateCount) / double(res.totalInstances);
        if (res.outdatedCount == 0 && res.unknownCount == 0) {
            res.healthTone = QStringLiteral("success");
            res.healthLabel = quesail::trText(QStringLiteral("全部一致"));
        } else if (res.consistencyPercent >= 80.0) {
            res.healthTone = QStringLiteral("warning");
            res.healthLabel = quesail::trText(QStringLiteral("部分实例滞后"));
        } else {
            res.healthTone = QStringLiteral("danger");
            res.healthLabel = quesail::trText(QStringLiteral("版本严重不一致"));
        }
    }
    return res;
}

QString buildApolloInspectCurlScript(const ConnectionProfile &profile, const ApolloScope &scope) {
    const QString nsUrl = namespaceOpenApiUrl(profile, scope);
    QStringList lines = curlPreamble();
    lines.append(QStringLiteral("# 1) 读取命名空间当前配置"));
    lines.append(QStringLiteral("curl -fsS -H \"Authorization: ${APOLLO_OPENAPI_TOKEN}\" %1")
                     .arg(apolloShellQuote(nsUrl)));
    lines.append(QStringLiteral("# 2) 读取最新发布版本"));
    lines.append(QStringLiteral("curl -fsS -H \"Authorization: ${APOLLO_OPENAPI_TOKEN}\" %1")
                     .arg(apolloShellQuote(nsUrl + QStringLiteral("/releases/latest"))));
    lines.append(QStringLiteral("# 3) 查询在线实例与 Release Key"));
    lines.append(QStringLiteral("curl -fsS -H \"Authorization: ${APOLLO_OPENAPI_TOKEN}\" %1")
                     .arg(apolloShellQuote(nsUrl + QStringLiteral("/instances"))));
    return lines.join(QLatin1Char('\n'));
}

} // namespace quesail
