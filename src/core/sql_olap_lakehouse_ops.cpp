// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql_olap_lakehouse_ops.hpp"

#include "quesail/i18n.hpp"

#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QRegularExpression>
#include <QSet>

#include <algorithm>
#include <cmath>
#include <functional>

namespace quesail {
namespace {

// ---------------------------------------------------------------------------
// Common Helpers (Qt 5.15 / C++17 compatible)
// ---------------------------------------------------------------------------

qint64 jsonValueToInt64(const QJsonValue &val, qint64 fallback = -1) {
    if (val.isUndefined() || val.isNull())
        return fallback;
    if (val.isDouble()) {
        const double d = val.toDouble();
        if (!std::isfinite(d) || d < 0.0)
            return fallback;
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
        return val.toInteger(fallback);
#else
        return static_cast<qint64>(std::llround(d));
#endif
    }
    if (val.isString()) {
        const QString s = val.toString().trimmed();
        if (s.isEmpty() || s.compare(QStringLiteral("NaN"), Qt::CaseInsensitive) == 0 || s == QStringLiteral("?"))
            return fallback;
        bool ok = false;
        const double d = s.toDouble(&ok);
        if (ok && std::isfinite(d) && d >= 0.0)
            return static_cast<qint64>(std::llround(d));
    }
    return fallback;
}

qint64 parseHumanCount(const QString &raw) {
    QString s = raw.trimmed();
    s.remove(QLatin1Char(','));
    if (s.isEmpty() || s == QStringLiteral("?") || s.compare(QStringLiteral("NaN"), Qt::CaseInsensitive) == 0)
        return -1;
    static const QRegularExpression kCountRe(
        QStringLiteral("^([0-9]+(?:\\.[0-9]+)?)\\s*([kKmMbBtT]?)$"));
    const QRegularExpressionMatch m = kCountRe.match(s);
    if (!m.hasMatch())
        return -1;
    bool ok = false;
    double v = m.captured(1).toDouble(&ok);
    if (!ok || !std::isfinite(v) || v < 0.0)
        return -1;
    const QString unit = m.captured(2).toUpper();
    if (unit == QStringLiteral("K"))
        v *= 1000.0;
    else if (unit == QStringLiteral("M"))
        v *= 1000000.0;
    else if (unit == QStringLiteral("B"))
        v *= 1000000000.0;
    else if (unit == QStringLiteral("T"))
        v *= 1000000000000.0;
    return static_cast<qint64>(std::llround(v));
}

qint64 parseHumanBytes(const QString &raw) {
    QString s = raw.trimmed();
    s.remove(QLatin1Char(','));
    if (s.isEmpty() || s == QStringLiteral("?") || s.compare(QStringLiteral("NaN"), Qt::CaseInsensitive) == 0)
        return -1;
    static const QRegularExpression kBytesRe(
        QStringLiteral("^([0-9]+(?:\\.[0-9]+)?)\\s*([kKmMgGtTpP]?i?[bB]?)$"));
    const QRegularExpressionMatch m = kBytesRe.match(s);
    if (!m.hasMatch())
        return -1;
    bool ok = false;
    double v = m.captured(1).toDouble(&ok);
    if (!ok || !std::isfinite(v) || v < 0.0)
        return -1;
    const QString unit = m.captured(2).toUpper();
    if (unit.startsWith(QLatin1Char('K')))
        v *= 1024.0;
    else if (unit.startsWith(QLatin1Char('M')))
        v *= 1024.0 * 1024.0;
    else if (unit.startsWith(QLatin1Char('G')))
        v *= 1024.0 * 1024.0 * 1024.0;
    else if (unit.startsWith(QLatin1Char('T')))
        v *= 1024.0 * 1024.0 * 1024.0 * 1024.0;
    else if (unit.startsWith(QLatin1Char('P')))
        v *= 1024.0 * 1024.0 * 1024.0 * 1024.0 * 1024.0;
    return static_cast<qint64>(std::llround(v));
}

QString escapeSqlLiteral(const QString &raw) {
    QString out = raw;
    out.replace(QLatin1Char('\''), QStringLiteral("''"));
    return out;
}

QString quoteDoubleId(const QString &ident) {
    QString out = ident.trimmed();
    out.replace(QLatin1Char('"'), QStringLiteral("\"\""));
    return QLatin1Char('"') + out + QLatin1Char('"');
}

QString quoteBacktickId(const QString &ident) {
    QString out = ident.trimmed();
    out.replace(QLatin1Char('`'), QStringLiteral("``"));
    return QLatin1Char('`') + out + QLatin1Char('`');
}

QString quoteIdForKind(DatabaseKind kind, const QString &ident) {
    static constexpr DatabaseKind kBacktickKinds[] = {
        DatabaseKind::Hive, DatabaseKind::SparkSql, DatabaseKind::Kyuubi,
        DatabaseKind::DatabricksSql, DatabaseKind::Impala, DatabaseKind::BigQuery,
        DatabaseKind::ClickHouse, DatabaseKind::Doris, DatabaseKind::StarRocks,
        DatabaseKind::SelectDb,
    };
    for (const auto k : kBacktickKinds) {
        if (k == kind)
            return quoteBacktickId(ident);
    }
    return quoteDoubleId(ident);
}

QString qualifyTable(DatabaseKind kind,
                     const QString &catalog,
                     const QString &schema,
                     const QString &table) {
    QStringList parts;
    if (!catalog.trimmed().isEmpty())
        parts.append(quoteIdForKind(kind, catalog));
    if (!schema.trimmed().isEmpty())
        parts.append(quoteIdForKind(kind, schema));
    const QString t = table.trimmed().isEmpty() ? QStringLiteral("tbl") : table.trimmed();
    parts.append(quoteIdForKind(kind, t));
    return parts.join(QLatin1Char('.'));
}

QString inferDistributionFromText(const QString &text) {
    const QString upper = text.toUpper();
    if (upper.contains(QStringLiteral("COORDINATOR_ONLY")))
        return QStringLiteral("COORDINATOR_ONLY");
    if (upper.contains(QStringLiteral("SINGLE")) || upper.contains(QStringLiteral("UNPARTITIONED"))
        || upper.contains(QStringLiteral("GATHER")))
        return QStringLiteral("SINGLE");
    if (upper.contains(QStringLiteral("BROADCAST")) || upper.contains(QStringLiteral("REPLICATE"))
        || upper.contains(QStringLiteral("DS_BCAST")) || upper.contains(QStringLiteral("BTQ"))
        || upper.contains(QStringLiteral("MAP JOIN")))
        return QStringLiteral("BROADCAST");
    if (upper.contains(QStringLiteral("ROUND_ROBIN")) || upper.contains(QStringLiteral("ROUNDROBIN")))
        return QStringLiteral("ROUND_ROBIN");
    if (upper.contains(QStringLiteral("RANGEPARTITIONING")))
        return QStringLiteral("RANGE");
    if (upper.contains(QStringLiteral("HASH")) || upper.contains(QStringLiteral("REPARTITION"))
        || upper.contains(QStringLiteral("DS_DIST_BOTH")) || upper.contains(QStringLiteral("DTQ"))
        || upper.contains(QStringLiteral("SHUFFLE")) || upper.contains(QStringLiteral("REDUCE OUTPUT")))
        return QStringLiteral("HASH");
    if (upper.contains(QStringLiteral("DS_DIST_NONE")) || upper.contains(QStringLiteral("DS_DIST_ALL_NONE"))
        || upper.contains(QStringLiteral("LTQ")))
        return QStringLiteral("LOCAL");
    if (upper.contains(QStringLiteral("DS_DIST_INNER")) || upper.contains(QStringLiteral("DS_DIST_OUTER")))
        return QStringLiteral("REDISTRIBUTE");
    if (upper.contains(QStringLiteral("SOURCE")))
        return QStringLiteral("SOURCE");
    return {};
}

int leadingSpaces(const QString &line) {
    int count = 0;
    for (int i = 0; i < int(line.size()); ++i) {
        const QChar ch = line.at(i);
        if (ch == QLatin1Char(' '))
            ++count;
        else if (ch == QLatin1Char('\t'))
            count += 4;
        else
            break;
    }
    return count;
}

void attachNodeToStack(QVector<DistPlanNode> &roots,
                       QVector<QPair<int, QVector<int>>> &stack,
                       int depth,
                       const DistPlanNode &node) {
    while (!stack.isEmpty() && stack.last().first >= depth)
        stack.removeLast();

    if (stack.isEmpty()) {
        roots.append(node);
        stack.append(qMakePair(depth, QVector<int>{int(roots.size()) - 1}));
        return;
    }

    QVector<int> path = stack.last().second;
    DistPlanNode *parent = &roots[path.at(0)];
    for (int i = 1; i < int(path.size()); ++i)
        parent = &parent->children[path.at(i)];
    parent->children.append(node);
    path.append(int(parent->children.size()) - 1);
    stack.append(qMakePair(depth, path));
}

DistPlanNode *lastNodeByStack(QVector<DistPlanNode> &roots,
                              const QVector<QPair<int, QVector<int>>> &stack) {
    if (stack.isEmpty())
        return nullptr;
    const QVector<int> &path = stack.last().second;
    if (path.isEmpty() || path.at(0) < 0 || path.at(0) >= int(roots.size()))
        return nullptr;
    DistPlanNode *cur = &roots[path.at(0)];
    for (int i = 1; i < int(path.size()); ++i) {
        const int idx = path.at(i);
        if (idx < 0 || idx >= int(cur->children.size()))
            return cur;
        cur = &cur->children[idx];
    }
    return cur;
}

// ---------------------------------------------------------------------------
// Distributed Plan Parsers
// ---------------------------------------------------------------------------

DistPlanNode parseTrinoJsonNode(const QJsonObject &obj,
                                const QHash<QString, QJsonObject> &fragmentMap,
                                QSet<QString> &visitedFragments,
                                int &autoIdCounter) {
    DistPlanNode node;
    node.id = obj.value(QStringLiteral("id")).toString();
    if (node.id.isEmpty())
        node.id = QString::number(++autoIdCounter);

    node.operatorName = obj.value(QStringLiteral("name")).toString();
    if (node.operatorName.isEmpty())
        node.operatorName = obj.value(QStringLiteral("operatorType")).toString();
    if (node.operatorName.isEmpty())
        node.operatorName = obj.value(QStringLiteral("type")).toString();
    if (node.operatorName.isEmpty())
        node.operatorName = QStringLiteral("PlanNode");

    // Detail from descriptor / details / table
    const QJsonValue descVal = obj.value(QStringLiteral("descriptor"));
    if (descVal.isObject()) {
        const QJsonObject desc = descVal.toObject();
        QStringList parts;
        for (auto it = desc.constBegin(); it != desc.constEnd(); ++it) {
            if (it.value().isString())
                parts.append(it.key() + QLatin1Char('=') + it.value().toString());
            else if (it.value().isDouble())
                parts.append(it.key() + QLatin1Char('=') + QString::number(it.value().toDouble()));
            else if (it.value().isBool())
                parts.append(it.key() + QLatin1Char('=') + (it.value().toBool() ? QStringLiteral("true") : QStringLiteral("false")));
        }
        node.detail = parts.join(QStringLiteral(", "));
        if (node.distribution.isEmpty())
            node.distribution = desc.value(QStringLiteral("type")).toString();
    } else if (obj.contains(QStringLiteral("details")) && obj.value(QStringLiteral("details")).isString()) {
        node.detail = obj.value(QStringLiteral("details")).toString();
    } else if (obj.contains(QStringLiteral("outputLayout")) && obj.value(QStringLiteral("outputLayout")).isArray()) {
        QStringList cols;
        const QJsonArray arr = obj.value(QStringLiteral("outputLayout")).toArray();
        for (int i = 0; i < int(arr.size()); ++i) {
            if (arr.at(i).isString())
                cols.append(arr.at(i).toString());
        }
        if (!cols.isEmpty())
            node.detail = cols.join(QStringLiteral(", "));
    }

    // Estimates
    const QJsonValue estVal = obj.value(QStringLiteral("estimates"));
    if (estVal.isArray()) {
        const QJsonArray estArr = estVal.toArray();
        if (!estArr.isEmpty() && estArr.at(0).isObject()) {
            const QJsonObject est = estArr.at(0).toObject();
            node.estimatedRows = jsonValueToInt64(est.value(QStringLiteral("outputRowCount")));
            node.estimatedBytes = jsonValueToInt64(est.value(QStringLiteral("outputSizeInBytes")));
        }
    } else if (estVal.isObject()) {
        const QJsonObject est = estVal.toObject();
        node.estimatedRows = jsonValueToInt64(est.value(QStringLiteral("outputRowCount")));
        node.estimatedBytes = jsonValueToInt64(est.value(QStringLiteral("outputSizeInBytes")));
    }
    if (node.estimatedRows < 0)
        node.estimatedRows = jsonValueToInt64(obj.value(QStringLiteral("outputRowCount")));
    if (node.estimatedRows < 0)
        node.estimatedRows = jsonValueToInt64(obj.value(QStringLiteral("estimatedRows")));
    if (node.estimatedRows < 0)
        node.estimatedRows = jsonValueToInt64(obj.value(QStringLiteral("rowCount")));
    if (node.estimatedBytes < 0)
        node.estimatedBytes = jsonValueToInt64(obj.value(QStringLiteral("outputSizeInBytes")));
    if (node.estimatedBytes < 0)
        node.estimatedBytes = jsonValueToInt64(obj.value(QStringLiteral("estimatedBytes")));
    if (node.estimatedBytes < 0)
        node.estimatedBytes = jsonValueToInt64(obj.value(QStringLiteral("sizeInBytes")));

    // Distribution
    const QStringList distKeys = QStringList{
        QStringLiteral("distribution"),
        QStringLiteral("partitioning"),
        QStringLiteral("exchangeType"),
        QStringLiteral("scheme")
    };
    for (int i = 0; i < int(distKeys.size()); ++i) {
        const QJsonValue dv = obj.value(distKeys.at(i));
        if (dv.isString() && !dv.toString().trimmed().isEmpty()) {
            node.distribution = dv.toString().trimmed();
            break;
        }
    }
    if (node.distribution.isEmpty())
        node.distribution = inferDistributionFromText(node.operatorName + QLatin1Char(' ') + node.detail);

    // Inline children
    const QJsonArray childrenArr = obj.value(QStringLiteral("children")).toArray();
    for (int i = 0; i < int(childrenArr.size()); ++i) {
        if (childrenArr.at(i).isObject()) {
            node.children.append(parseTrinoJsonNode(
                childrenArr.at(i).toObject(), fragmentMap, visitedFragments, autoIdCounter));
        }
    }

    // Linked sourceFragmentIds (Trino RemoteSource)
    if (descVal.isObject() && !fragmentMap.isEmpty()) {
        const QJsonObject desc = descVal.toObject();
        const QString srcIdsRaw = desc.value(QStringLiteral("sourceFragmentIds")).toString();
        QStringList srcIds;
        if (!srcIdsRaw.isEmpty()) {
            QString cleaned = srcIdsRaw;
            cleaned.remove(QLatin1Char('[')).remove(QLatin1Char(']'));
            srcIds = cleaned.split(QLatin1Char(','), Qt::SkipEmptyParts);
        } else if (desc.value(QStringLiteral("sourceFragmentIds")).isArray()) {
            const QJsonArray arr = desc.value(QStringLiteral("sourceFragmentIds")).toArray();
            for (int i = 0; i < int(arr.size()); ++i)
                srcIds.append(arr.at(i).toVariant().toString());
        }
        for (int i = 0; i < int(srcIds.size()); ++i) {
            const QString fid = srcIds.at(i).trimmed();
            if (fragmentMap.contains(fid) && !visitedFragments.contains(fid)) {
                visitedFragments.insert(fid);
                node.children.append(parseTrinoJsonNode(
                    fragmentMap.value(fid), fragmentMap, visitedFragments, autoIdCounter));
            }
        }
    }

    return node;
}

QVector<DistPlanNode> parseBigQueryJsonPlan(const QJsonArray &stages) {
    QVector<DistPlanNode> out;
    for (int i = 0; i < int(stages.size()); ++i) {
        if (!stages.at(i).isObject())
            continue;
        const QJsonObject st = stages.at(i).toObject();
        DistPlanNode node;
        node.id = st.value(QStringLiteral("id")).toVariant().toString();
        node.operatorName = st.value(QStringLiteral("name")).toString();
        if (node.operatorName.isEmpty())
            node.operatorName = QStringLiteral("Stage %1").arg(node.id);
        node.estimatedRows = jsonValueToInt64(st.value(QStringLiteral("recordsRead")));
        node.estimatedBytes = jsonValueToInt64(st.value(QStringLiteral("shuffleOutputBytes")));
        node.distribution = st.value(QStringLiteral("parallelInputs")).toInt() > 1
                                ? QStringLiteral("SHUFFLE")
                                : QStringLiteral("SINGLE");
        const QJsonArray steps = st.value(QStringLiteral("steps")).toArray();
        QStringList stepKinds;
        for (int j = 0; j < int(steps.size()); ++j) {
            if (steps.at(j).isObject()) {
                const QString k = steps.at(j).toObject().value(QStringLiteral("kind")).toString();
                if (!k.isEmpty())
                    stepKinds.append(k);
            }
        }
        node.detail = stepKinds.join(QStringLiteral(" -> "));
        out.append(node);
    }
    return out;
}

QVector<DistPlanNode> parseJsonExplainPlan(DatabaseKind kind, const QString &raw) {
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(raw.toUtf8(), &err);
    if (err.error != QJsonParseError::NoError || doc.isNull())
        return {};

    int autoId = 0;
    QSet<QString> visited;
    QHash<QString, QJsonObject> fragMap;

    if (doc.isArray()) {
        const QJsonArray arr = doc.array();
        if (kind == DatabaseKind::BigQuery)
            return parseBigQueryJsonPlan(arr);
        QVector<DistPlanNode> roots;
        for (int i = 0; i < int(arr.size()); ++i) {
            if (arr.at(i).isObject()) {
                roots.append(parseTrinoJsonNode(arr.at(i).toObject(), fragMap, visited, autoId));
            }
        }
        return roots;
    }

    if (!doc.isObject())
        return {};

    const QJsonObject rootObj = doc.object();
    if (rootObj.contains(QStringLiteral("queryPlan")) && rootObj.value(QStringLiteral("queryPlan")).isArray())
        return parseBigQueryJsonPlan(rootObj.value(QStringLiteral("queryPlan")).toArray());
    if (rootObj.contains(QStringLiteral("stages")) && rootObj.value(QStringLiteral("stages")).isArray())
        return parseBigQueryJsonPlan(rootObj.value(QStringLiteral("stages")).toArray());
    if (rootObj.contains(QStringLiteral("plan")) && rootObj.value(QStringLiteral("plan")).isObject()) {
        return QVector<DistPlanNode>{
            parseTrinoJsonNode(rootObj.value(QStringLiteral("plan")).toObject(), fragMap, visited, autoId)
        };
    }

    // Check if object is a Trino fragments dictionary ({"0": {...}, "1": {...}})
    bool looksLikeFragmentDict = !rootObj.isEmpty();
    for (auto it = rootObj.constBegin(); it != rootObj.constEnd(); ++it) {
        bool ok = false;
        it.key().toInt(&ok);
        if (!ok || !it.value().isObject()) {
            looksLikeFragmentDict = false;
            break;
        }
    }
    if (looksLikeFragmentDict) {
        for (auto it = rootObj.constBegin(); it != rootObj.constEnd(); ++it)
            fragMap.insert(it.key(), it.value().toObject());
        QString rootKey = rootObj.contains(QStringLiteral("0")) ? QStringLiteral("0") : rootObj.keys().first();
        visited.insert(rootKey);
        return QVector<DistPlanNode>{
            parseTrinoJsonNode(fragMap.value(rootKey), fragMap, visited, autoId)
        };
    }

    return QVector<DistPlanNode>{
        parseTrinoJsonNode(rootObj, fragMap, visited, autoId)
    };
}

QVector<DistPlanNode> parseTrinoTextPlan(const QString &raw) {
    QVector<DistPlanNode> roots;
    QVector<QPair<int, QVector<int>>> stack;
    QString currentFragmentDist;
    int autoId = 0;

    static const QRegularExpression kFragRe(
        QStringLiteral("^Fragment\\s+([0-9]+)\\s*\\[([^\\]]+)\\]"));
    static const QRegularExpression kEstRe(
        QStringLiteral("Estimates:\\s*\\{[^}]*rows:\\s*([^\\s,}]+)(?:\\s*\\(([^)]+)\\))?"));
    static const QRegularExpression kOpRe(
        QStringLiteral("^(?:[-+*]\\s+)?([A-Za-z][A-Za-z0-9_]*)(?:\\[([^\\]]*)\\])?(.*)$"));

    const QStringList lines = raw.split(QLatin1Char('\n'));
    for (int i = 0; i < int(lines.size()); ++i) {
        const QString &line = lines.at(i);
        const QString trimmed = line.trimmed();
        if (trimmed.isEmpty())
            continue;

        const QRegularExpressionMatch fm = kFragRe.match(trimmed);
        if (fm.hasMatch()) {
            DistPlanNode frag;
            frag.id = QStringLiteral("F") + fm.captured(1);
            frag.operatorName = QStringLiteral("Fragment ") + fm.captured(1);
            frag.distribution = fm.captured(2).trimmed();
            currentFragmentDist = frag.distribution;
            stack.clear();
            roots.append(frag);
            stack.append(qMakePair(0, QVector<int>{int(roots.size()) - 1}));
            continue;
        }

        if (trimmed.startsWith(QStringLiteral("Estimates:"))) {
            if (auto *last = lastNodeByStack(roots, stack)) {
                const QRegularExpressionMatch em = kEstRe.match(trimmed);
                if (em.hasMatch()) {
                    const qint64 r = parseHumanCount(em.captured(1));
                    if (r >= 0)
                        last->estimatedRows = r;
                    const qint64 b = parseHumanBytes(em.captured(2));
                    if (b >= 0)
                        last->estimatedBytes = b;
                }
            }
            continue;
        }

        if (trimmed.startsWith(QStringLiteral("Output layout:"))
            || trimmed.startsWith(QStringLiteral("Output partitioning:"))
            || trimmed.startsWith(QStringLiteral("Layout:"))
            || trimmed.startsWith(QStringLiteral("Input avg.:"))
            || trimmed.startsWith(QStringLiteral("Input std.:"))
            || trimmed.startsWith(QStringLiteral("CPU:"))
            || trimmed.startsWith(QStringLiteral("Input:"))) {
            if (auto *last = lastNodeByStack(roots, stack)) {
                if (trimmed.startsWith(QStringLiteral("Output partitioning:"))) {
                    const QString d = inferDistributionFromText(trimmed);
                    if (!d.isEmpty())
                        last->distribution = d;
                }
            }
            continue;
        }

        const QRegularExpressionMatch om = kOpRe.match(trimmed);
        if (!om.hasMatch())
            continue;

        DistPlanNode node;
        node.id = QString::number(++autoId);
        node.operatorName = om.captured(1);
        const QString bracket = om.captured(2).trimmed();
        const QString rest = om.captured(3).trimmed();
        if (!bracket.isEmpty() && !rest.isEmpty())
            node.detail = QStringLiteral("[%1] %2").arg(bracket, rest);
        else if (!bracket.isEmpty())
            node.detail = QStringLiteral("[%1]").arg(bracket);
        else
            node.detail = rest;

        node.distribution = inferDistributionFromText(bracket + QLatin1Char(' ') + node.operatorName);
        if (node.distribution.isEmpty())
            node.distribution = currentFragmentDist;

        const int depth = leadingSpaces(line) + 1;
        attachNodeToStack(roots, stack, depth, node);
    }
    return roots;
}

QVector<DistPlanNode> parseSparkOrHiveTextPlan(DatabaseKind kind, const QString &raw) {
    QVector<DistPlanNode> roots;
    QVector<QPair<int, QVector<int>>> stack;
    int autoId = 0;

    // Prefer Physical Plan section if present (SparkSQL)
    QString section = raw;
    const int physIdx = raw.indexOf(QStringLiteral("== Physical Plan =="));
    if (physIdx >= 0) {
        section = raw.mid(physIdx + int(QStringLiteral("== Physical Plan ==").size()));
        const int nextSec = section.indexOf(QStringLiteral("== "));
        if (nextSec > 0)
            section = section.left(nextSec);
    }

    static const QRegularExpression kSparkPrefixRe(
        QStringLiteral("^([:\\s|]*)(?:[+:]\\-\\s+)?(?:\\*\\(\\d+\\)\\s+)?([A-Za-z][A-Za-z0-9_]*)(.*)$"));
    static const QRegularExpression kHiveStatsRe(
        QStringLiteral("Statistics:\\s*Num rows:\\s*([0-9,]+)\\s*Data size:\\s*([0-9,]+)"));
    static const QRegularExpression kImpalaOpRe(
        QStringLiteral("^([0-9]+):([A-Za-z_][A-Za-z0-9_ ]*?)(?:\\s+\\[([^\\]]+)\\])?(?:\\s+(.*))?$"));
    static const QRegularExpression kImpalaCardRe(
        QStringLiteral("cardinality=([0-9.,kKmMbBtT]+)"));

    const QStringList lines = section.split(QLatin1Char('\n'));
    for (int i = 0; i < int(lines.size()); ++i) {
        const QString &line = lines.at(i);
        const QString trimmed = line.trimmed();
        if (trimmed.isEmpty() || trimmed.startsWith(QStringLiteral("== ")))
            continue;

        // Hive Statistics attachment
        const QRegularExpressionMatch sm = kHiveStatsRe.match(trimmed);
        if (sm.hasMatch()) {
            if (auto *last = lastNodeByStack(roots, stack)) {
                last->estimatedRows = parseHumanCount(sm.captured(1));
                last->estimatedBytes = parseHumanCount(sm.captured(2));
            }
            continue;
        }

        // Impala cardinality attachment
        if (trimmed.contains(QStringLiteral("cardinality="))) {
            if (auto *last = lastNodeByStack(roots, stack)) {
                const QRegularExpressionMatch cm = kImpalaCardRe.match(trimmed);
                if (cm.hasMatch())
                    last->estimatedRows = parseHumanCount(cm.captured(1));
            }
            continue;
        }

        // Skip Hive metadata noise lines
        if (trimmed.startsWith(QStringLiteral("STAGE DEPENDENCIES"))
            || trimmed.startsWith(QStringLiteral("STAGE PLANS"))
            || trimmed.startsWith(QStringLiteral("alias:"))
            || trimmed.startsWith(QStringLiteral("expressions:"))
            || trimmed.startsWith(QStringLiteral("outputColumnNames:"))
            || trimmed.startsWith(QStringLiteral("predicate:"))
            || trimmed.startsWith(QStringLiteral("key expressions:"))
            || trimmed.startsWith(QStringLiteral("sort order:"))) {
            continue;
        }

        // Impala line: "01:AGGREGATE [FINALIZE]"
        if (kind == DatabaseKind::Impala) {
            const QRegularExpressionMatch im = kImpalaOpRe.match(trimmed);
            if (im.hasMatch()) {
                DistPlanNode node;
                node.id = im.captured(1);
                node.operatorName = im.captured(2).trimmed();
                const QString br = im.captured(3).trimmed();
                const QString rest = im.captured(4).trimmed();
                node.detail = br.isEmpty() ? rest : (QStringLiteral("[%1] %2").arg(br, rest)).trimmed();
                node.distribution = inferDistributionFromText(br + QLatin1Char(' ') + node.operatorName);
                attachNodeToStack(roots, stack, leadingSpaces(line), node);
                continue;
            }
        }

        // Hive stage header
        if (trimmed.startsWith(QStringLiteral("Stage:"))) {
            DistPlanNode st;
            st.id = QString::number(++autoId);
            st.operatorName = trimmed;
            st.distribution = QStringLiteral("STAGE");
            stack.clear();
            roots.append(st);
            stack.append(qMakePair(0, QVector<int>{int(roots.size()) - 1}));
            continue;
        }

        // SparkSQL / Hive operator node
        const QRegularExpressionMatch pm = kSparkPrefixRe.match(line);
        if (!pm.hasMatch())
            continue;

        const QString prefix = pm.captured(1);
        const QString opName = pm.captured(2).trimmed();
        const QString detail = pm.captured(3).trimmed();

        // Filter out non-operator Hive tree headers
        if (opName == QStringLiteral("Map") && detail.startsWith(QStringLiteral("Operator Tree")))
            continue;
        if (opName == QStringLiteral("Reduce") && detail.startsWith(QStringLiteral("Operator Tree")))
            continue;

        DistPlanNode node;
        node.id = QString::number(++autoId);
        // Keep friendly Hive multi-word operator names like "TableScan" or "Reduce Output Operator"
        if (detail.startsWith(QStringLiteral("Output Operator"))
            || detail.startsWith(QStringLiteral("Operator"))
            || detail.startsWith(QStringLiteral("Join Operator"))
            || detail.startsWith(QStringLiteral("By Operator"))) {
            node.operatorName = (opName + QLatin1Char(' ') + detail).trimmed();
        } else {
            node.operatorName = opName;
            node.detail = detail;
        }
        node.distribution = inferDistributionFromText(node.operatorName + QLatin1Char(' ') + node.detail);
        if (node.distribution.isEmpty() && node.operatorName.contains(QStringLiteral("Scan"), Qt::CaseInsensitive))
            node.distribution = QStringLiteral("LOCAL");

        int depth = int(prefix.size());
        if (line.contains(QStringLiteral("+-")) || line.contains(QStringLiteral(":-")))
            depth += 2;
        attachNodeToStack(roots, stack, depth, node);
    }
    return roots;
}

QVector<DistPlanNode> parseCloudDwTextPlan(DatabaseKind kind, const QString &raw) {
    QVector<DistPlanNode> roots;
    QVector<QPair<int, QVector<int>>> stack;
    int autoId = 0;

    static const QRegularExpression kRedshiftRe(
        QStringLiteral("^(?:\\s*->\\s*)?([A-Za-z][A-Za-z0-9_ ]*?)\\s+\\(cost=[0-9.]+\\.\\.[0-9.]+\\s+rows=([0-9]+)\\s+width=([0-9]+)\\)(.*)$"));
    static const QRegularExpression kSnowflakePipeRe(
        QStringLiteral("^\\s*([0-9]+)\\s*\\|\\s*([0-9]*)\\s*\\|\\s*([^|]+)\\|\\s*([^|]*)\\|"));
    static const QRegularExpression kSnowflakeTextRe(
        QStringLiteral("^\\s*(?:\\[([0-9.]+)\\]\\s*)?([A-Za-z][A-Za-z0-9_]+)(?:\\s*\\(([^)]*)\\))?(.*)$"));
    static const QRegularExpression kGenericRowsRe(
        QStringLiteral("(?:rows|card|cardinality)\\s*[=:]\\s*([0-9.,kKmMbBtT]+)"),
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression kGenericBytesRe(
        QStringLiteral("(?:bytes|size)\\s*[=:]\\s*([0-9.,kKmMgGtTpPiIbB]+)"),
        QRegularExpression::CaseInsensitiveOption);

    const QStringList lines = raw.split(QLatin1Char('\n'));

    // Snowflake tabular EXPLAIN USING TABULAR check
    if (kind == DatabaseKind::Snowflake && raw.contains(QLatin1Char('|'))) {
        QHash<QString, DistPlanNode> byId;
        QHash<QString, QString> parentOf;
        QStringList order;
        for (int i = 0; i < int(lines.size()); ++i) {
            const QRegularExpressionMatch m = kSnowflakePipeRe.match(lines.at(i));
            if (!m.hasMatch())
                continue;
            const QString id = m.captured(1).trimmed();
            const QString pid = m.captured(2).trimmed();
            const QString op = m.captured(3).trimmed();
            if (op.compare(QStringLiteral("operation"), Qt::CaseInsensitive) == 0)
                continue;
            DistPlanNode node;
            node.id = id;
            node.operatorName = op;
            node.detail = m.captured(4).trimmed();
            node.distribution = inferDistributionFromText(op + QLatin1Char(' ') + node.detail);
            const QStringList cols = lines.at(i).split(QLatin1Char('|'));
            for (int c = int(cols.size()) - 1; c >= 4; --c) {
                const QString ct = cols.at(c).trimmed();
                bool ok = false;
                const qint64 num = ct.toLongLong(&ok);
                if (ok && num > 0 && node.estimatedBytes < 0) {
                    node.estimatedBytes = num;
                    break;
                }
            }
            byId.insert(id, node);
            parentOf.insert(id, pid);
            order.append(id);
        }
        if (!order.isEmpty()) {
            // Build bottom-up tree via recursion
            std::function<DistPlanNode(const QString &)> build = [&](const QString &id) {
                DistPlanNode n = byId.value(id);
                for (int i = 0; i < int(order.size()); ++i) {
                    const QString cid = order.at(i);
                    if (parentOf.value(cid) == id && cid != id)
                        n.children.append(build(cid));
                }
                return n;
            };
            for (int i = 0; i < int(order.size()); ++i) {
                const QString id = order.at(i);
                const QString pid = parentOf.value(id);
                if (pid.isEmpty() || !byId.contains(pid))
                    roots.append(build(id));
            }
            return roots;
        }
    }

    for (int i = 0; i < int(lines.size()); ++i) {
        const QString &line = lines.at(i);
        const QString trimmed = line.trimmed();
        if (trimmed.isEmpty()
            || trimmed.startsWith(QStringLiteral("QUERY PLAN"))
            || trimmed.startsWith(QStringLiteral("---"))
            || trimmed.startsWith(QStringLiteral("GlobalStats:"))
            || trimmed.startsWith(QStringLiteral("Access Plan:"))) {
            continue;
        }

        // Redshift / Postgres-style line
        const QRegularExpressionMatch rm = kRedshiftRe.match(line);
        if (rm.hasMatch()) {
            DistPlanNode node;
            node.id = QString::number(++autoId);
            node.operatorName = rm.captured(1).trimmed();
            const qint64 estRows = rm.captured(2).toLongLong();
            const qint64 width = rm.captured(3).toLongLong();
            node.estimatedRows = estRows;
            node.estimatedBytes = (estRows >= 0 && width > 0) ? (estRows * width) : -1;
            node.detail = rm.captured(4).trimmed();
            node.distribution = inferDistributionFromText(node.operatorName + QLatin1Char(' ') + node.detail);
            attachNodeToStack(roots, stack, leadingSpaces(line), node);
            continue;
        }

        // Redshift / Postgres filter/dist metadata line
        if (trimmed.startsWith(QStringLiteral("DS_"))
            || trimmed.startsWith(QStringLiteral("Hash Cond:"))
            || trimmed.startsWith(QStringLiteral("Filter:"))
            || trimmed.startsWith(QStringLiteral("Sort Key:"))) {
            if (auto *last = lastNodeByStack(roots, stack)) {
                const QString d = inferDistributionFromText(trimmed);
                if (!d.isEmpty())
                    last->distribution = d;
                last->detail = last->detail.isEmpty() ? trimmed : (last->detail + QStringLiteral("; ") + trimmed);
            }
            continue;
        }

        // BigQuery / Snowflake / SAP HANA / DB2 generic line
        const QRegularExpressionMatch gm = kSnowflakeTextRe.match(line);
        if (!gm.hasMatch())
            continue;

        DistPlanNode node;
        node.id = gm.captured(1).isEmpty() ? QString::number(++autoId) : gm.captured(1);
        node.operatorName = gm.captured(2).trimmed();
        const QString paren = gm.captured(3).trimmed();
        const QString tail = gm.captured(4).trimmed();
        node.detail = paren.isEmpty() ? tail : (QStringLiteral("(%1) %2").arg(paren, tail)).trimmed();
        node.distribution = inferDistributionFromText(node.operatorName + QLatin1Char(' ') + node.detail);

        const QRegularExpressionMatch rowM = kGenericRowsRe.match(trimmed);
        if (rowM.hasMatch())
            node.estimatedRows = parseHumanCount(rowM.captured(1));
        const QRegularExpressionMatch byteM = kGenericBytesRe.match(trimmed);
        if (byteM.hasMatch())
            node.estimatedBytes = parseHumanBytes(byteM.captured(1));

        attachNodeToStack(roots, stack, leadingSpaces(line), node);
    }

    return roots;
}

} // namespace

// ---------------------------------------------------------------------------
// Public API Implementations
// ---------------------------------------------------------------------------

QVector<DistPlanNode> parseDistributedExplainPlan(DatabaseKind kind,
                                                  const QString &rawTextOrJson) {
    const QString trimmed = rawTextOrJson.trimmed();
    if (trimmed.isEmpty())
        return {};

    // Auto-detect JSON first
    if (trimmed.startsWith(QLatin1Char('{')) || trimmed.startsWith(QLatin1Char('['))) {
        const QVector<DistPlanNode> jsonNodes = parseJsonExplainPlan(kind, trimmed);
        if (!jsonNodes.isEmpty())
            return jsonNodes;
    }

    struct PlanParserSpec {
        DatabaseKind kind;
        QVector<DistPlanNode> (*parse)(DatabaseKind, const QString &);
    };
    static constexpr PlanParserSpec kPlanParsers[] = {
        {DatabaseKind::Trino, [](DatabaseKind, const QString &t) { return parseTrinoTextPlan(t); }},
        {DatabaseKind::PrestoSql, [](DatabaseKind, const QString &t) { return parseTrinoTextPlan(t); }},
        {DatabaseKind::SparkSql, &parseSparkOrHiveTextPlan},
        {DatabaseKind::Hive, &parseSparkOrHiveTextPlan},
        {DatabaseKind::Kyuubi, &parseSparkOrHiveTextPlan},
        {DatabaseKind::DatabricksSql, &parseSparkOrHiveTextPlan},
        {DatabaseKind::Impala, &parseSparkOrHiveTextPlan},
        {DatabaseKind::Snowflake, &parseCloudDwTextPlan},
        {DatabaseKind::BigQuery, &parseCloudDwTextPlan},
        {DatabaseKind::Redshift, &parseCloudDwTextPlan},
        {DatabaseKind::SapHana, &parseCloudDwTextPlan},
        {DatabaseKind::Db2, &parseCloudDwTextPlan},
    };
    for (const auto &spec : kPlanParsers) {
        if (spec.kind == kind)
            return spec.parse(kind, trimmed);
    }
    if (trimmed.contains(QStringLiteral("Fragment ")))
        return parseTrinoTextPlan(trimmed);
    if (trimmed.contains(QStringLiteral("+- ")) || trimmed.contains(QStringLiteral("Stage:")))
        return parseSparkOrHiveTextPlan(DatabaseKind::SparkSql, trimmed);
    return parseCloudDwTextPlan(kind, trimmed);
}

QString decompileLakehouseTableDdl(DatabaseKind kind, const LakehouseTableMeta &meta) {
    const QString fqTable = qualifyTable(kind, meta.catalog, meta.schema, meta.table);
    const QString fmtUpper = meta.format.trimmed().isEmpty()
                                 ? QStringLiteral("PARQUET")
                                 : meta.format.trimmed().toUpper();

    QSet<QString> partKeyLower;
    for (int i = 0; i < int(meta.partitionKeys.size()); ++i) {
        const QString k = meta.partitionKeys.at(i).trimmed().toLower();
        if (!k.isEmpty())
            partKeyLower.insert(k);
    }

    auto formatColumn = [&](const LakehouseColumnMeta &col) {
        QString s = quoteIdForKind(kind, col.name) + QLatin1Char(' ')
                    + (col.dataType.trimmed().isEmpty() ? QStringLiteral("STRING") : col.dataType.trimmed());
        if (!col.nullable)
            s += QStringLiteral(" NOT NULL");
        if (!col.comment.trimmed().isEmpty())
            s += QStringLiteral(" COMMENT '%1'").arg(escapeSqlLiteral(col.comment.trimmed()));
        return s;
    };

    QStringList allCols;
    QStringList nonPartCols;
    QStringList partColDefs;
    QHash<QString, LakehouseColumnMeta> colByLower;
    for (int i = 0; i < int(meta.columns.size()); ++i) {
        const LakehouseColumnMeta &c = meta.columns.at(i);
        if (c.name.trimmed().isEmpty())
            continue;
        allCols.append(formatColumn(c));
        colByLower.insert(c.name.trimmed().toLower(), c);
        if (partKeyLower.contains(c.name.trimmed().toLower()))
            partColDefs.append(formatColumn(c));
        else
            nonPartCols.append(formatColumn(c));
    }
    // Ensure partition keys without explicit column entries still appear
    for (int i = 0; i < int(meta.partitionKeys.size()); ++i) {
        const QString pk = meta.partitionKeys.at(i).trimmed();
        if (!pk.isEmpty() && !colByLower.contains(pk.toLower())) {
            partColDefs.append(quoteIdForKind(kind, pk) + QStringLiteral(" STRING"));
        }
    }

    auto quotedList = [&](const QStringList &keys) {
        QStringList q;
        for (int i = 0; i < int(keys.size()); ++i) {
            const QString k = keys.at(i).trimmed();
            if (!k.isEmpty())
                q.append(quoteIdForKind(kind, k));
        }
        return q;
    };

    auto literalList = [&](const QStringList &keys) {
        QStringList q;
        for (int i = 0; i < int(keys.size()); ++i) {
            const QString k = keys.at(i).trimmed();
            if (!k.isEmpty())
                q.append(QLatin1Char('\'') + escapeSqlLiteral(k) + QLatin1Char('\''));
        }
        return q;
    };

    QString ddl;

    if (kind == DatabaseKind::Trino || kind == DatabaseKind::PrestoSql) {
        const bool isIceberg = (fmtUpper == QStringLiteral("ICEBERG"));
        ddl = QStringLiteral("CREATE TABLE %1 (\n    %2\n)")
                  .arg(fqTable, allCols.isEmpty() ? QStringLiteral("-- columns") : allCols.join(QStringLiteral(",\n    ")));
        QStringList props;
        if (!fmtUpper.isEmpty())
            props.append(QStringLiteral("format = '%1'").arg(escapeSqlLiteral(fmtUpper)));
        const QStringList partLits = literalList(meta.partitionKeys);
        if (!partLits.isEmpty()) {
            const QString propKey = isIceberg ? QStringLiteral("partitioning") : QStringLiteral("partitioned_by");
            props.append(QStringLiteral("%1 = ARRAY[%2]").arg(propKey, partLits.join(QStringLiteral(", "))));
        }
        const QStringList bucketLits = literalList(meta.bucketKeys);
        if (!bucketLits.isEmpty()) {
            props.append(QStringLiteral("bucketed_by = ARRAY[%1]").arg(bucketLits.join(QStringLiteral(", "))));
            if (meta.buckets > 0)
                props.append(QStringLiteral("bucket_count = %1").arg(meta.buckets));
        }
        if (!meta.location.trimmed().isEmpty()) {
            const QString locKey = isIceberg ? QStringLiteral("location") : QStringLiteral("external_location");
            props.append(QStringLiteral("%1 = '%2'").arg(locKey, escapeSqlLiteral(meta.location.trimmed())));
        }
        for (int i = 0; i < int(meta.properties.size()); ++i) {
            props.append(QStringLiteral("%1 = '%2'")
                             .arg(meta.properties.at(i).first.trimmed(),
                                  escapeSqlLiteral(meta.properties.at(i).second)));
        }
        if (!props.isEmpty())
            ddl += QStringLiteral("\nWITH (\n    %1\n)").arg(props.join(QStringLiteral(",\n    ")));
        ddl += QLatin1Char(';');
        return ddl;
    }

    if (kind == DatabaseKind::Hive || kind == DatabaseKind::SparkSql
        || kind == DatabaseKind::Kyuubi || kind == DatabaseKind::DatabricksSql
        || kind == DatabaseKind::Impala) {
        const bool isExternal = !meta.location.trimmed().isEmpty();
        ddl = QStringLiteral("CREATE %1TABLE %2 (\n    %3\n)")
                  .arg(isExternal ? QStringLiteral("EXTERNAL ") : QString{},
                       fqTable,
                       nonPartCols.isEmpty() ? (allCols.isEmpty() ? QStringLiteral("-- columns") : allCols.join(QStringLiteral(",\n    ")))
                                             : nonPartCols.join(QStringLiteral(",\n    ")));
        if (!partColDefs.isEmpty())
            ddl += QStringLiteral("\nPARTITIONED BY (%1)").arg(partColDefs.join(QStringLiteral(", ")));
        const QStringList bKeys = quotedList(meta.bucketKeys);
        if (!bKeys.isEmpty() && meta.buckets > 0 && kind != DatabaseKind::Impala) {
            ddl += QStringLiteral("\nCLUSTERED BY (%1) INTO %2 BUCKETS")
                       .arg(bKeys.join(QStringLiteral(", ")))
                       .arg(meta.buckets);
        }
        ddl += QStringLiteral("\nSTORED AS %1").arg(fmtUpper);
        if (isExternal)
            ddl += QStringLiteral("\nLOCATION '%1'").arg(escapeSqlLiteral(meta.location.trimmed()));
        if (!meta.properties.isEmpty()) {
            QStringList tblProps;
            for (int i = 0; i < int(meta.properties.size()); ++i) {
                tblProps.append(QStringLiteral("'%1' = '%2'")
                                    .arg(escapeSqlLiteral(meta.properties.at(i).first.trimmed()),
                                         escapeSqlLiteral(meta.properties.at(i).second)));
            }
            ddl += QStringLiteral("\nTBLPROPERTIES (%1)").arg(tblProps.join(QStringLiteral(", ")));
        }
        ddl += QLatin1Char(';');
        return ddl;
    }

    if (kind == DatabaseKind::Snowflake) {
        ddl = QStringLiteral("CREATE TABLE %1 (\n    %2\n)")
                  .arg(fqTable, allCols.isEmpty() ? QStringLiteral("-- columns") : allCols.join(QStringLiteral(",\n    ")));
        QStringList clusterCols = quotedList(meta.partitionKeys);
        clusterCols.append(quotedList(meta.bucketKeys));
        if (!clusterCols.isEmpty())
            ddl += QStringLiteral("\nCLUSTER BY (%1)").arg(clusterCols.join(QStringLiteral(", ")));
        if (!meta.location.trimmed().isEmpty())
            ddl += QStringLiteral("\n-- external location: %1").arg(meta.location.trimmed());
        ddl += QLatin1Char(';');
        return ddl;
    }

    if (kind == DatabaseKind::BigQuery) {
        ddl = QStringLiteral("CREATE TABLE %1 (\n    %2\n)")
                  .arg(fqTable, allCols.isEmpty() ? QStringLiteral("-- columns") : allCols.join(QStringLiteral(",\n    ")));
        if (!meta.partitionKeys.isEmpty()) {
            const QString pk = meta.partitionKeys.first().trimmed();
            const QString expr = pk.contains(QLatin1Char('('))
                                     ? pk
                                     : QStringLiteral("DATE(%1)").arg(quoteBacktickId(pk));
            ddl += QStringLiteral("\nPARTITION BY %1").arg(expr);
        }
        const QStringList clusterCols = quotedList(meta.bucketKeys);
        if (!clusterCols.isEmpty())
            ddl += QStringLiteral("\nCLUSTER BY %1").arg(clusterCols.join(QStringLiteral(", ")));
        if (!meta.properties.isEmpty()) {
            QStringList opts;
            for (int i = 0; i < int(meta.properties.size()); ++i) {
                opts.append(QStringLiteral("%1='%2'")
                                .arg(meta.properties.at(i).first.trimmed(),
                                     escapeSqlLiteral(meta.properties.at(i).second)));
            }
            ddl += QStringLiteral("\nOPTIONS (%1)").arg(opts.join(QStringLiteral(", ")));
        }
        ddl += QLatin1Char(';');
        return ddl;
    }

    if (kind == DatabaseKind::Redshift) {
        ddl = QStringLiteral("CREATE TABLE %1 (\n    %2\n)")
                  .arg(fqTable, allCols.isEmpty() ? QStringLiteral("-- columns") : allCols.join(QStringLiteral(",\n    ")));
        const QStringList bKeys = quotedList(meta.bucketKeys);
        if (!bKeys.isEmpty())
            ddl += QStringLiteral("\nDISTSTYLE KEY\nDISTKEY (%1)").arg(bKeys.first());
        else
            ddl += QStringLiteral("\nDISTSTYLE AUTO");
        const QStringList pKeys = quotedList(meta.partitionKeys);
        if (!pKeys.isEmpty())
            ddl += QStringLiteral("\nSORTKEY (%1)").arg(pKeys.join(QStringLiteral(", ")));
        ddl += QLatin1Char(';');
        return ddl;
    }

    if (kind == DatabaseKind::SapHana) {
        ddl = QStringLiteral("CREATE COLUMN TABLE %1 (\n    %2\n)")
                  .arg(fqTable, allCols.isEmpty() ? QStringLiteral("-- columns") : allCols.join(QStringLiteral(",\n    ")));
        const QStringList bKeys = quotedList(meta.bucketKeys);
        if (!bKeys.isEmpty() && meta.buckets > 0) {
            ddl += QStringLiteral("\nPARTITION BY HASH (%1) PARTITIONS %2")
                       .arg(bKeys.join(QStringLiteral(", ")))
                       .arg(meta.buckets);
        } else if (!meta.partitionKeys.isEmpty()) {
            ddl += QStringLiteral("\nPARTITION BY RANGE (%1) (PARTITION OTHERS)")
                       .arg(quotedList(meta.partitionKeys).join(QStringLiteral(", ")));
        }
        ddl += QLatin1Char(';');
        return ddl;
    }

    if (kind == DatabaseKind::Db2) {
        ddl = QStringLiteral("CREATE TABLE %1 (\n    %2\n)")
                  .arg(fqTable, allCols.isEmpty() ? QStringLiteral("-- columns") : allCols.join(QStringLiteral(",\n    ")));
        const QStringList pKeys = quotedList(meta.partitionKeys);
        if (!pKeys.isEmpty())
            ddl += QStringLiteral("\nORGANIZE BY (%1)").arg(pKeys.join(QStringLiteral(", ")));
        else
            ddl += QStringLiteral("\nORGANIZE BY COLUMN");
        const QStringList bKeys = quotedList(meta.bucketKeys);
        if (!bKeys.isEmpty())
            ddl += QStringLiteral("\nDISTRIBUTE BY HASH (%1)").arg(bKeys.join(QStringLiteral(", ")));
        ddl += QLatin1Char(';');
        return ddl;
    }

    // Fallback generic ANSI DDL
    ddl = QStringLiteral("CREATE TABLE %1 (\n    %2\n);")
              .arg(fqTable, allCols.isEmpty() ? QStringLiteral("-- columns") : allCols.join(QStringLiteral(",\n    ")));
    return ddl;
}

QVector<OlapPartitionHealth> analyzeOlapPartitionSkew(const QVector<OlapPartitionHealth> &raw) {
    if (raw.isEmpty())
        return {};

    double totalBytes = 0.0;
    double totalRows = 0.0;
    for (int i = 0; i < int(raw.size()); ++i) {
        totalBytes += double(std::max<qint64>(0, raw.at(i).bytes));
        totalRows += double(std::max<qint64>(0, raw.at(i).rows));
    }
    const bool useBytes = (totalBytes > 0.0);
    const double avgMetric = useBytes
                                 ? (totalBytes / double(raw.size()))
                                 : (totalRows / double(raw.size()));

    QVector<OlapPartitionHealth> result;
    result.reserve(int(raw.size()));
    for (int i = 0; i < int(raw.size()); ++i) {
        OlapPartitionHealth item = raw.at(i);
        const double metric = useBytes
                                  ? double(std::max<qint64>(0, item.bytes))
                                  : double(std::max<qint64>(0, item.rows));
        item.skewRatio = (avgMetric > 0.0) ? (metric / avgMetric) : 0.0;

        OlapHealthLevel level = OlapHealthLevel::Ok;
        QStringList advice;

        if (item.skewRatio >= 3.0) {
            level = OlapHealthLevel::Critical;
            advice.append(trText(QStringLiteral("容量倾斜严重（%1x 均值），建议拆分热点分区或调整分桶键"))
                              .arg(QString::number(item.skewRatio, 'f', 2)));
        } else if (item.skewRatio >= 1.8) {
            level = std::max(level, OlapHealthLevel::Warn);
            advice.append(trText(QStringLiteral("存在轻度数据倾斜（%1x 均值），建议持续观察热点分布"))
                              .arg(QString::number(item.skewRatio, 'f', 2)));
        }

        if (item.partsOrTablets >= 500) {
            level = OlapHealthLevel::Critical;
            advice.append(trText(QStringLiteral("分片/文件数过多（%1），建议执行 OPTIMIZE TABLE 或合并写入批次"))
                              .arg(item.partsOrTablets));
        } else if (item.partsOrTablets >= 150) {
            level = std::max(level, OlapHealthLevel::Warn);
            advice.append(trText(QStringLiteral("分片数偏高（%1），建议关注后台合并速度"))
                              .arg(item.partsOrTablets));
        }

        if (item.compactionScore >= 80.0) {
            level = OlapHealthLevel::Critical;
            advice.append(trText(QStringLiteral("Compaction 评分过高（%1），建议检查后端合并队列"))
                              .arg(QString::number(item.compactionScore, 'f', 1)));
        } else if (item.compactionScore >= 40.0) {
            level = std::max(level, OlapHealthLevel::Warn);
            advice.append(trText(QStringLiteral("Compaction 评分偏高（%1），建议择机触发合并"))
                              .arg(QString::number(item.compactionScore, 'f', 1)));
        }

        item.warningLevel = level;
        item.recommendation = advice.isEmpty()
                                  ? trText(QStringLiteral("状态健康"))
                                  : advice.join(QStringLiteral("；"));
        result.append(item);
    }
    return result;
}

QString olapHealthLevelLabel(OlapHealthLevel level) {
    switch (level) {
    case OlapHealthLevel::Critical:
        return trText(QStringLiteral("严重"));
    case OlapHealthLevel::Warn:
        return trText(QStringLiteral("警告"));
    case OlapHealthLevel::Ok:
    default:
        return trText(QStringLiteral("正常"));
    }
}

QString formatOlapBytes(qint64 bytes) {
    if (bytes <= 0)
        return QStringLiteral("0 B");
    const double kb = double(bytes) / 1024.0;
    if (kb < 1024.0)
        return QStringLiteral("%1 KB").arg(QString::number(kb, 'f', 1));
    const double mb = kb / 1024.0;
    if (mb < 1024.0)
        return QStringLiteral("%1 MB").arg(QString::number(mb, 'f', 2));
    const double gb = mb / 1024.0;
    if (gb < 1024.0)
        return QStringLiteral("%1 GB").arg(QString::number(gb, 'f', 2));
    return QStringLiteral("%1 TB").arg(QString::number(gb / 1024.0, 'f', 2));
}

QString normalizeOlapJobState(const QString &rawState) {
    const QString u = rawState.trimmed().toUpper();
    if (u.contains(QStringLiteral("FAIL")) || u.contains(QStringLiteral("CANCEL"))
        || u.contains(QStringLiteral("ERROR")) || u.contains(QStringLiteral("ABORT"))) {
        return QStringLiteral("FAILED");
    }
    if (u.contains(QStringLiteral("FINISH")) || u.contains(QStringLiteral("SUCCESS"))
        || u.contains(QStringLiteral("DONE")) || u.contains(QStringLiteral("COMPLETE"))) {
        return QStringLiteral("FINISHED");
    }
    if (u.contains(QStringLiteral("RUN")) || u.contains(QStringLiteral("LOAD"))
        || u.contains(QStringLiteral("PREPARE")) || u.contains(QStringLiteral("PROGRESS"))) {
        return QStringLiteral("RUNNING");
    }
    if (u.contains(QStringLiteral("PEND")) || u.contains(QStringLiteral("QUEUE"))
        || u.contains(QStringLiteral("WAIT")) || u.contains(QStringLiteral("PAUSE"))) {
        return QStringLiteral("PENDING");
    }
    return u.isEmpty() ? QStringLiteral("OTHER") : u;
}

QVector<OlapLoadJobEntry> parseOlapLoadJobs(DatabaseKind kind,
                                            const QVector<QString> &cols,
                                            const QVector<QVector<QString>> &rows) {
    if (cols.isEmpty() || rows.isEmpty())
        return {};

    QHash<QString, int> colIdx;
    for (int i = 0; i < int(cols.size()); ++i)
        colIdx.insert(cols.at(i).trimmed().toLower(), i);

    auto getCol = [&](const QVector<QString> &row, const QStringList &candidates) -> QString {
        for (int i = 0; i < int(candidates.size()); ++i) {
            auto it = colIdx.constFind(candidates.at(i));
            if (it != colIdx.constEnd() && it.value() < int(row.size()))
                return row.at(it.value()).trimmed();
        }
        return {};
    };

    auto parseProgress = [](const QString &raw) -> double {
        QString s = raw.trimmed();
        if (s.isEmpty())
            return 0.0;
        const bool hadPct = s.endsWith(QLatin1Char('%'));
        if (hadPct)
            s.chop(1);
        // Handle "ETL:100%; LOAD:45%" format from Doris
        const int loadPos = s.lastIndexOf(QStringLiteral("LOAD:"), -1, Qt::CaseInsensitive);
        if (loadPos >= 0) {
            QString tail = s.mid(loadPos + 5).trimmed();
            const int pctPos = tail.indexOf(QLatin1Char('%'));
            if (pctPos > 0)
                tail = tail.left(pctPos);
            bool ok = false;
            const double v = tail.toDouble(&ok);
            if (ok)
                return std::max(0.0, std::min(100.0, v));
        }
        bool ok = false;
        double v = s.toDouble(&ok);
        if (!ok)
            return 0.0;
        if (!hadPct && v >= 0.0 && v <= 1.0 && s.contains(QLatin1Char('.')))
            v *= 100.0;
        return std::max(0.0, std::min(100.0, v));
    };

    const bool isClickHouse = (kind == DatabaseKind::ClickHouse);
    QVector<OlapLoadJobEntry> result;
    result.reserve(int(rows.size()));

    for (int r = 0; r < int(rows.size()); ++r) {
        const QVector<QString> &row = rows.at(r);
        OlapLoadJobEntry entry;

        if (isClickHouse) {
            const QString db = getCol(row, QStringList{QStringLiteral("database"), QStringLiteral("db")});
            const QString tbl = getCol(row, QStringList{QStringLiteral("table")});
            entry.table = db.isEmpty() ? tbl : (tbl.isEmpty() ? db : (db + QLatin1Char('.') + tbl));

            const QString mutId = getCol(row, QStringList{QStringLiteral("mutation_id")});
            if (!mutId.isEmpty() || colIdx.contains(QStringLiteral("is_done"))) {
                // system.mutations
                entry.jobId = mutId;
                entry.label = getCol(row, QStringList{QStringLiteral("command"), QStringLiteral("label")});
                entry.createdAt = getCol(row, QStringList{QStringLiteral("create_time"), QStringLiteral("created_at")});
                entry.errorMsg = getCol(row, QStringList{QStringLiteral("latest_fail_reason"), QStringLiteral("error_msg")});
                const QString isDone = getCol(row, QStringList{QStringLiteral("is_done")}).toLower();
                const int partsToDo = getCol(row, QStringList{QStringLiteral("parts_to_do")}).toInt();
                if (isDone == QStringLiteral("1") || isDone == QStringLiteral("true")) {
                    entry.state = QStringLiteral("FINISHED");
                    entry.progress = 100.0;
                } else if (!entry.errorMsg.isEmpty()) {
                    entry.state = QStringLiteral("FAILED");
                    entry.progress = 0.0;
                } else {
                    entry.state = QStringLiteral("RUNNING");
                    entry.progress = (partsToDo == 0) ? 95.0 : 50.0;
                }
                entry.loadedRows = getCol(row, QStringList{QStringLiteral("rows_read"), QStringLiteral("loaded_rows")}).toLongLong();
            } else {
                // system.merges
                entry.jobId = getCol(row, QStringList{QStringLiteral("result_part_name"), QStringLiteral("job_id")});
                const QString mergeType = getCol(row, QStringList{QStringLiteral("merge_type")});
                entry.label = mergeType.isEmpty() ? entry.jobId : mergeType;
                entry.state = QStringLiteral("RUNNING");
                entry.progress = parseProgress(getCol(row, QStringList{QStringLiteral("progress")}));
                entry.loadedRows = getCol(row, QStringList{QStringLiteral("rows_read"), QStringLiteral("total_rows_parts")}).toLongLong();
                entry.createdAt = getCol(row, QStringList{QStringLiteral("elapsed"), QStringLiteral("create_time")});
            }
        } else {
            // Doris / StarRocks / SelectDB SHOW LOAD / SHOW ROUTINE LOAD
            entry.jobId = getCol(row, QStringList{QStringLiteral("jobid"), QStringLiteral("id"), QStringLiteral("job_id")});
            entry.label = getCol(row, QStringList{QStringLiteral("label"), QStringLiteral("name")});
            const QString db = getCol(row, QStringList{QStringLiteral("dbname"), QStringLiteral("db")});
            const QString tbl = getCol(row, QStringList{QStringLiteral("tablename"), QStringLiteral("table")});
            entry.table = db.isEmpty() ? tbl : (tbl.isEmpty() ? db : (db + QLatin1Char('.') + tbl));
            entry.state = getCol(row, QStringList{QStringLiteral("state"), QStringLiteral("status")});
            entry.progress = parseProgress(getCol(row, QStringList{QStringLiteral("progress")}));
            if (normalizeOlapJobState(entry.state) == QStringLiteral("FINISHED") && entry.progress == 0.0)
                entry.progress = 100.0;

            const QString rowsStr = getCol(row, QStringList{
                QStringLiteral("numberloadedrows"),
                QStringLiteral("loadrows"),
                QStringLiteral("loaded_rows"),
                QStringLiteral("rows")
            });
            entry.loadedRows = rowsStr.toLongLong();
            if (entry.loadedRows == 0) {
                const QString detailsJson = getCol(row, QStringList{QStringLiteral("jobdetails"), QStringLiteral("statistic")});
                if (detailsJson.startsWith(QLatin1Char('{'))) {
                    const QJsonObject obj = QJsonDocument::fromJson(detailsJson.toUtf8()).object();
                    qint64 rVal = jsonValueToInt64(obj.value(QStringLiteral("ScannedRows")), -1);
                    if (rVal < 0)
                        rVal = jsonValueToInt64(obj.value(QStringLiteral("receivedRows")), -1);
                    if (rVal >= 0)
                        entry.loadedRows = rVal;
                }
            }

            const QString errMsg = getCol(row, QStringList{
                QStringLiteral("errormsg"),
                QStringLiteral("reasonofstatechanged"),
                QStringLiteral("error_msg"),
                QStringLiteral("message")
            });
            const QString errUrl = getCol(row, QStringList{
                QStringLiteral("url"),
                QStringLiteral("errorurl"),
                QStringLiteral("errorlogurls"),
                QStringLiteral("error_url")
            });
            if (!errMsg.isEmpty() && !errUrl.isEmpty() && errUrl != QStringLiteral("N/A"))
                entry.errorMsg = errMsg + QStringLiteral("\n") + errUrl;
            else if (!errMsg.isEmpty())
                entry.errorMsg = errMsg;
            else if (!errUrl.isEmpty() && errUrl != QStringLiteral("N/A"))
                entry.errorMsg = errUrl;

            entry.createdAt = getCol(row, QStringList{
                QStringLiteral("createtime"),
                QStringLiteral("loadstarttime"),
                QStringLiteral("created_at")
            });
        }

        result.append(entry);
    }
    return result;
}

QString buildClickHousePartsHealthSql() {
    return QStringLiteral(
        "SELECT database, table, partition, "
        "sum(rows) AS rows, "
        "sum(bytes_on_disk) AS bytes, "
        "count() AS active_parts "
        "FROM system.parts "
        "WHERE active = 1 "
        "GROUP BY database, table, partition "
        "ORDER BY bytes DESC "
        "LIMIT 200;");
}

QString buildClickHouseMutationsSql() {
    return QStringLiteral(
        "SELECT database, table, mutation_id, command, create_time, "
        "parts_to_do, is_done, latest_fail_reason, latest_fail_time "
        "FROM system.mutations "
        "ORDER BY create_time DESC "
        "LIMIT 200;");
}

QString buildDorisPartitionsHealthSql(const QString &db) {
    const QString trimmed = db.trimmed();
    QString sql = QStringLiteral(
        "SELECT TABLE_SCHEMA, TABLE_NAME, PARTITION_NAME, "
        "TABLE_ROWS, DATA_LENGTH, AVG_ROW_LENGTH "
        "FROM information_schema.partitions");
    if (!trimmed.isEmpty())
        sql += QStringLiteral(" WHERE TABLE_SCHEMA = '%1'").arg(escapeSqlLiteral(trimmed));
    sql += QStringLiteral(" ORDER BY DATA_LENGTH DESC LIMIT 200;");
    return sql;
}

QString buildDorisLoadJobsSql(const QString &db) {
    const QString trimmed = db.trimmed();
    if (!trimmed.isEmpty()) {
        return QStringLiteral("SHOW LOAD FROM %1 ORDER BY CreateTime DESC LIMIT 200;")
            .arg(quoteBacktickId(trimmed));
    }
    return QStringLiteral("SHOW LOAD ORDER BY CreateTime DESC LIMIT 200;");
}

QString buildLakehousePartitionsSql(DatabaseKind kind,
                                    const QString &schema,
                                    const QString &table) {
    const QString s = schema.trimmed();
    const QString t = table.trimmed().isEmpty() ? QStringLiteral("tbl") : table.trimmed();

    auto trinoPartitions = [](const QString &s, const QString &t) {
        const QString metaTable = quoteDoubleId(t + QStringLiteral("$partitions"));
        return !s.isEmpty()
                   ? QStringLiteral("SELECT * FROM %1.%2 LIMIT 200;").arg(quoteDoubleId(s), metaTable)
                   : QStringLiteral("SELECT * FROM %1 LIMIT 200;").arg(metaTable);
    };
    auto snowflakePartitions = [](const QString &s, const QString &t) {
        const QString fq = s.isEmpty() ? t : (s + QLatin1Char('.') + t);
        return QStringLiteral("SELECT SYSTEM$CLUSTERING_INFORMATION('%1');").arg(escapeSqlLiteral(fq));
    };
    auto bigQueryPartitions = [](const QString &s, const QString &t) {
        const QString prefix = s.isEmpty()
                                   ? QStringLiteral("INFORMATION_SCHEMA.PARTITIONS")
                                   : QStringLiteral("%1.INFORMATION_SCHEMA.PARTITIONS").arg(quoteBacktickId(s));
        return QStringLiteral(
                   "SELECT partition_id, total_rows, total_logical_bytes, last_modified_time "
                   "FROM %1 WHERE table_name = '%2' "
                   "ORDER BY total_logical_bytes DESC LIMIT 200;")
            .arg(prefix, escapeSqlLiteral(t));
    };
    auto redshiftPartitions = [](const QString &s, const QString &t) {
        QStringList preds;
        if (!s.isEmpty())
            preds.append(QStringLiteral("\"schema\" = '%1'").arg(escapeSqlLiteral(s)));
        preds.append(QStringLiteral("\"table\" = '%1'").arg(escapeSqlLiteral(t)));
        return QStringLiteral(
                   "SELECT \"schema\", \"table\", size, tbl_rows, unsorted, skew_rows, skew_sortkey1 "
                   "FROM SVV_TABLE_INFO WHERE %1 LIMIT 200;")
            .arg(preds.join(QStringLiteral(" AND ")));
    };
    auto sapHanaPartitions = [](const QString &s, const QString &t) {
        QStringList preds;
        if (!s.isEmpty())
            preds.append(QStringLiteral("SCHEMA_NAME = '%1'").arg(escapeSqlLiteral(s)));
        preds.append(QStringLiteral("TABLE_NAME = '%1'").arg(escapeSqlLiteral(t)));
        return QStringLiteral(
                   "SELECT SCHEMA_NAME, TABLE_NAME, PART_ID, RECORD_COUNT, MEMORY_SIZE_IN_TOTAL "
                   "FROM M_CS_PARTITIONS WHERE %1 ORDER BY PART_ID LIMIT 200;")
            .arg(preds.join(QStringLiteral(" AND ")));
    };
    auto db2Partitions = [](const QString &s, const QString &t) {
        QStringList preds;
        if (!s.isEmpty())
            preds.append(QStringLiteral("TABSCHEMA = '%1'").arg(escapeSqlLiteral(s)));
        preds.append(QStringLiteral("TABNAME = '%1'").arg(escapeSqlLiteral(t)));
        return QStringLiteral(
                   "SELECT TABSCHEMA, TABNAME, DATAPARTITIONNAME, CARD, NPAGES "
                   "FROM SYSCAT.DATAPARTITIONS WHERE %1 ORDER BY DATAPARTITIONID LIMIT 200;")
            .arg(preds.join(QStringLiteral(" AND ")));
    };
    struct PartitionSqlSpec {
        DatabaseKind kind;
        QString (*build)(const QString &, const QString &);
    };
    static constexpr PartitionSqlSpec kPartitionBuilders[] = {
        {DatabaseKind::Trino, trinoPartitions},
        {DatabaseKind::PrestoSql, trinoPartitions},
        {DatabaseKind::Snowflake, snowflakePartitions},
        {DatabaseKind::BigQuery, bigQueryPartitions},
        {DatabaseKind::Redshift, redshiftPartitions},
        {DatabaseKind::SapHana, sapHanaPartitions},
        {DatabaseKind::Db2, db2Partitions},
    };
    for (const auto &spec : kPartitionBuilders) {
        if (spec.kind == kind)
            return spec.build(s, t);
    }
    const QString fq = s.isEmpty()
                           ? quoteBacktickId(t)
                           : (quoteBacktickId(s) + QLatin1Char('.') + quoteBacktickId(t));
    return QStringLiteral("SHOW PARTITIONS %1;").arg(fq);
}

} // namespace quesail
