// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/referential_subset.hpp"

#include "quesail/catalog.hpp"
#include "quesail/database.hpp"
#include "quesail/i18n.hpp"
#include "quesail/pii_masking.hpp"

#include <QCryptographicHash>
#include <QDate>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QQueue>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QTime>

#include <algorithm>
#include <stdexcept>

namespace quesail {
namespace {

constexpr int kMinSeedRows = 1;
constexpr int kMaxSeedRows = 50000;
constexpr int kMinRowsPerTable = 1;
constexpr int kMaxRowsPerTable = 100000;
constexpr int kMinDepth = 0;
constexpr int kMaxDepth = 10;
constexpr int kSingleKeyBatchSize = 200;
constexpr int kCompositeKeyBatchSize = 50;
constexpr qint64 kMaxPreviewSqlBytes = 2 * 1024 * 1024;
constexpr qint64 kMaxQueryBytes = 32 * 1024 * 1024;

QString tableObjectName(const TableDefinition &def) {
    return def.node.object.isEmpty() ? def.node.name : def.node.object;
}

QString tableSchemaName(const TableDefinition &def) {
    return def.node.schema.trimmed();
}

QString qualifiedDisplayName(const QString &schema, const QString &table) {
    return schema.isEmpty() ? table : (schema + QLatin1Char('.') + table);
}

QString normalizedTableKey(const QString &schema, const QString &table) {
    const QString s = schema.trimmed().toLower();
    const QString t = table.trimmed().toLower();
    return s.isEmpty() ? t : (s + QLatin1Char('.') + t);
}

QString normalizedRuleKey(const QString &schema, const QString &table, const QString &column) {
    return normalizedTableKey(schema, table) + QLatin1Char('\x1f') + column.trimmed().toLower();
}

QByteArray hashBytes(const QString &salt, SubsetMaskStrategy strategy, const QString &raw) {
    QCryptographicHash hasher(QCryptographicHash::Sha256);
    hasher.addData(salt.toUtf8());
    hasher.addData(QByteArray(1, '\0'));
    hasher.addData(subsetMaskStrategyKey(strategy).toUtf8());
    hasher.addData(QByteArray(1, '\0'));
    hasher.addData(raw.toUtf8());
    return hasher.result();
}

unsigned char digestByte(const QByteArray &digest, int index) {
    if (digest.isEmpty())
        return 0;
    return static_cast<unsigned char>(digest.at(index % digest.size()));
}

QString generateDeterministicPhone(const QByteArray &digest) {
    static const char *const kPrefixes[] = {
        "130", "131", "132", "133", "135", "136", "137", "138", "139",
        "150", "151", "152", "155", "156", "157", "158", "159",
        "186", "187", "188", "189"
    };
    constexpr int kPrefixCount = int(sizeof(kPrefixes) / sizeof(kPrefixes[0]));
    QString phone = QString::fromLatin1(kPrefixes[digestByte(digest, 0) % kPrefixCount]);
    for (int i = 0; i < 8; ++i)
        phone.append(QLatin1Char('0' + (digestByte(digest, 1 + i) % 10)));
    return phone;
}

QString generateDeterministicIdCard(const QByteArray &digest) {
    static const char *const kAreas[] = {
        "110101", "120101", "310101", "320102", "330102",
        "420102", "440103", "440304", "510104", "610102"
    };
    static const int kWeights[17] = {7, 9, 10, 5, 8, 4, 2, 1, 6, 3, 7, 9, 10, 5, 8, 4, 2};
    static const char kCheckMap[12] = "10X98765432";
    constexpr int kAreaCount = int(sizeof(kAreas) / sizeof(kAreas[0]));

    const QString area = QString::fromLatin1(kAreas[digestByte(digest, 0) % kAreaCount]);
    const int year = 1970 + (digestByte(digest, 1) % 36);
    const int month = 1 + (digestByte(digest, 2) % 12);
    const int day = 1 + (digestByte(digest, 3) % 28);
    const int seq = ((int(digestByte(digest, 4)) * 256) + int(digestByte(digest, 5))) % 1000;

    const QString body = area
                         + QStringLiteral("%1%2%3%4")
                               .arg(year, 4, 10, QLatin1Char('0'))
                               .arg(month, 2, 10, QLatin1Char('0'))
                               .arg(day, 2, 10, QLatin1Char('0'))
                               .arg(seq, 3, 10, QLatin1Char('0'));
    int sum = 0;
    for (int i = 0; i < 17; ++i)
        sum += (body.at(i).unicode() - '0') * kWeights[i];
    return body + QLatin1Char(kCheckMap[sum % 11]);
}

QString generateDeterministicBankCard(const QByteArray &digest) {
    static const char *const kBins[] = {"6222", "6228", "6225", "6217"};
    constexpr int kBinCount = int(sizeof(kBins) / sizeof(kBins[0]));
    QString prefix = QString::fromLatin1(kBins[digestByte(digest, 0) % kBinCount]);
    for (int i = 0; i < 11; ++i)
        prefix.append(QLatin1Char('0' + (digestByte(digest, 1 + i) % 10)));

    int sum = 0;
    for (int i = 0; i < 15; ++i) {
        int digit = prefix.at(14 - i).unicode() - '0';
        if ((i % 2) == 0) {
            digit *= 2;
            if (digit > 9)
                digit -= 9;
        }
        sum += digit;
    }
    const int checkDigit = (10 - (sum % 10)) % 10;
    return prefix + QLatin1Char('0' + checkDigit);
}

QString generateDeterministicName(const QByteArray &digest) {
    static const QStringList kSurnames = {
        QStringLiteral("张"), QStringLiteral("王"), QStringLiteral("李"), QStringLiteral("赵"),
        QStringLiteral("陈"), QStringLiteral("刘"), QStringLiteral("杨"), QStringLiteral("黄"),
        QStringLiteral("周"), QStringLiteral("吴"), QStringLiteral("徐"), QStringLiteral("孙"),
        QStringLiteral("朱"), QStringLiteral("马"), QStringLiteral("胡"), QStringLiteral("郭"),
        QStringLiteral("林"), QStringLiteral("何"), QStringLiteral("高"), QStringLiteral("罗"),
        QStringLiteral("郑"), QStringLiteral("梁"), QStringLiteral("谢"), QStringLiteral("宋")
    };
    static const QStringList kGiven = {
        QStringLiteral("明"), QStringLiteral("远"), QStringLiteral("安"), QStringLiteral("宁"),
        QStringLiteral("轩"), QStringLiteral("宇"), QStringLiteral("辰"), QStringLiteral("溪"),
        QStringLiteral("林"), QStringLiteral("清"), QStringLiteral("晴"), QStringLiteral("阳"),
        QStringLiteral("帆"), QStringLiteral("哲"), QStringLiteral("然"), QStringLiteral("知"),
        QStringLiteral("行"), QStringLiteral("文"), QStringLiteral("博"), QStringLiteral("嘉"),
        QStringLiteral("悦"), QStringLiteral("思"), QStringLiteral("景"), QStringLiteral("言"),
        QStringLiteral("恒"), QStringLiteral("致"), QStringLiteral("朗"), QStringLiteral("舒"),
        QStringLiteral("岚"), QStringLiteral("川"), QStringLiteral("泽"), QStringLiteral("谦")
    };
    const QString surname = kSurnames.at(int(digestByte(digest, 0)) % kSurnames.size());
    const bool twoCharGiven = (digestByte(digest, 1) % 3) != 0;
    QString given = kGiven.at(int(digestByte(digest, 2)) % kGiven.size());
    if (twoCharGiven)
        given += kGiven.at(int(digestByte(digest, 3)) % kGiven.size());
    return surname + given;
}

SubsetMaskStrategy mapPiiRuleKind(PiiRuleKind kind) {
    switch (kind) {
    case PiiRuleKind::MobilePhone:
        return SubsetMaskStrategy::DeterministicPhone;
    case PiiRuleKind::IdCard:
        return SubsetMaskStrategy::DeterministicIdCard;
    case PiiRuleKind::Email:
        return SubsetMaskStrategy::DeterministicEmail;
    case PiiRuleKind::BankCard:
        return SubsetMaskStrategy::DeterministicBankCard;
    case PiiRuleKind::SecretToken:
        return SubsetMaskStrategy::DeterministicSecret;
    case PiiRuleKind::CustomRegex:
        break;
    }
    return SubsetMaskStrategy::HashToken;
}

struct FkEdge {
    int childIdx = -1;
    int parentIdx = -1;
    QString constraintName;
    QStringList childCols;
    QStringList parentCols;
};

struct TableLookup {
    QHash<QString, int> byQualifiedLower;
    QHash<QString, QVector<int>> byNameLower;

    int resolve(const QString &schema, const QString &table, const QString &fallbackSchema) const {
        const QString t = table.trimmed().toLower();
        if (t.isEmpty())
            return -1;
        const QString s = schema.trimmed().toLower();
        if (!s.isEmpty()) {
            const auto it = byQualifiedLower.constFind(s + QLatin1Char('.') + t);
            if (it != byQualifiedLower.constEnd())
                return it.value();
        }
        const QString fs = fallbackSchema.trimmed().toLower();
        if (!fs.isEmpty()) {
            const auto it = byQualifiedLower.constFind(fs + QLatin1Char('.') + t);
            if (it != byQualifiedLower.constEnd())
                return it.value();
        }
        const auto exactBare = byQualifiedLower.constFind(t);
        if (exactBare != byQualifiedLower.constEnd())
            return exactBare.value();
        const auto byName = byNameLower.constFind(t);
        if (byName != byNameLower.constEnd() && byName.value().size() == 1)
            return byName.value().first();
        return -1;
    }
};

TableLookup buildTableLookup(const QVector<TableDefinition> &tables) {
    TableLookup lookup;
    for (int i = 0; i < tables.size(); ++i) {
        const QString schema = tableSchemaName(tables.at(i));
        const QString name = tableObjectName(tables.at(i));
        const QString qualified = normalizedTableKey(schema, name);
        if (!qualified.isEmpty() && !lookup.byQualifiedLower.contains(qualified))
            lookup.byQualifiedLower.insert(qualified, i);
        const QString nameLower = name.trimmed().toLower();
        if (!nameLower.isEmpty())
            lookup.byNameLower[nameLower].append(i);
    }
    return lookup;
}

struct GraphData {
    TableLookup lookup;
    QVector<FkEdge> edges;
    QVector<QVector<int>> outgoing; // tableIdx -> edge indices (to parent)
    QVector<QVector<int>> incoming; // tableIdx -> edge indices (from child)
};

GraphData buildGraph(const QVector<TableDefinition> &tables) {
    GraphData g;
    g.lookup = buildTableLookup(tables);
    g.outgoing.resize(tables.size());
    g.incoming.resize(tables.size());
    for (int i = 0; i < tables.size(); ++i) {
        const TableDefinition &t = tables.at(i);
        const QString srcSchema = tableSchemaName(t);
        for (const TableObject &obj : t.objects) {
            if (obj.kind != TableObjectKind::ForeignKey)
                continue;
            if (obj.columns.isEmpty() || obj.referenceColumns.isEmpty())
                continue;
            if (obj.columns.size() != obj.referenceColumns.size())
                continue;
            const int parentIdx = g.lookup.resolve(obj.referenceSchema, obj.referenceTable, srcSchema);
            if (parentIdx < 0)
                continue;
            FkEdge edge;
            edge.childIdx = i;
            edge.parentIdx = parentIdx;
            edge.constraintName = obj.name;
            edge.childCols = obj.columns;
            edge.parentCols = obj.referenceColumns;
            const int edgeIdx = g.edges.size();
            g.edges.append(edge);
            g.outgoing[i].append(edgeIdx);
            g.incoming[parentIdx].append(edgeIdx);
        }
    }
    return g;
}

struct PlanComputation {
    SubsetPlan plan;
    QVector<int> orderedIndices;
    QVector<SubsetDirection> directions;
    QVector<int> hopDepths;
    QVector<bool> inPlan;
    QVector<bool> expandChildren;
};

PlanComputation computePlanInternal(const QVector<TableDefinition> &tables,
                                    const SubsetExtractionConfig &config) {
    PlanComputation out;
    const int n = tables.size();
    out.directions.fill(SubsetDirection::Parent, n);
    out.hopDepths.fill(-1, n);
    out.inPlan.fill(false, n);
    out.expandChildren.fill(false, n);

    if (n == 0 || config.seedTable.trimmed().isEmpty()) {
        out.plan.warnings.append(quesail::trText(QStringLiteral("未指定有效的种子表")));
        return out;
    }

    const int maxDepth = qBound(kMinDepth, config.maxDepth, kMaxDepth);
    const GraphData graph = buildGraph(tables);
    const int seedIdx = graph.lookup.resolve(config.seedSchema, config.seedTable, config.seedSchema);
    if (seedIdx < 0) {
        out.plan.warnings.append(
            quesail::trText(QStringLiteral("在表结构元数据中未找到种子表：%1"))
                .arg(qualifiedDisplayName(config.seedSchema, config.seedTable)));
        return out;
    }

    // Step 1: Bidirectional BFS from seed.
    // - Seed expands upward (parents) and downward (children).
    // - Child expands downward (children) and upward (transitive parents).
    // - Parent expands only upward (parents) to prevent pulling unrelated sibling subtrees.
    struct QueueItem {
        int idx = -1;
        int depth = 0;
        SubsetDirection dir = SubsetDirection::Seed;
    };

    QQueue<QueueItem> bfs;
    out.inPlan[seedIdx] = true;
    out.directions[seedIdx] = SubsetDirection::Seed;
    out.hopDepths[seedIdx] = 0;
    out.expandChildren[seedIdx] = true;
    bfs.enqueue(QueueItem{seedIdx, 0, SubsetDirection::Seed});

    while (!bfs.isEmpty()) {
        const QueueItem cur = bfs.dequeue();
        const bool canExpandParents = config.pullParents &&
                                      (cur.dir == SubsetDirection::Child || cur.depth < maxDepth);
        const bool canExpandChildren = config.pullChildren &&
                                       (cur.dir == SubsetDirection::Seed || cur.dir == SubsetDirection::Child) &&
                                       cur.depth < maxDepth;

        if (canExpandParents) {
            for (const int edgeIdx : graph.outgoing.at(cur.idx)) {
                const int pIdx = graph.edges.at(edgeIdx).parentIdx;
                if (pIdx < 0 || pIdx == cur.idx)
                    continue;
                if (!out.inPlan[pIdx]) {
                    out.inPlan[pIdx] = true;
                    out.directions[pIdx] = SubsetDirection::Parent;
                    out.hopDepths[pIdx] = cur.depth + 1;
                    bfs.enqueue(QueueItem{pIdx, cur.depth + 1, SubsetDirection::Parent});
                }
            }
        }

        if (canExpandChildren) {
            for (const int edgeIdx : graph.incoming.at(cur.idx)) {
                const int cIdx = graph.edges.at(edgeIdx).childIdx;
                if (cIdx < 0 || cIdx == cur.idx)
                    continue;
                if (!out.inPlan[cIdx]) {
                    out.inPlan[cIdx] = true;
                    out.directions[cIdx] = SubsetDirection::Child;
                    out.hopDepths[cIdx] = cur.depth + 1;
                    out.expandChildren[cIdx] = true;
                    bfs.enqueue(QueueItem{cIdx, cur.depth + 1, SubsetDirection::Child});
                }
            }
        }
    }

    // Ensure full transitive parent closure for any included table when pullParents is enabled.
    if (config.pullParents) {
        QQueue<int> parentQueue;
        for (int i = 0; i < n; ++i) {
            if (out.inPlan[i])
                parentQueue.enqueue(i);
        }
        while (!parentQueue.isEmpty()) {
            const int cur = parentQueue.dequeue();
            for (const int edgeIdx : graph.outgoing.at(cur)) {
                const int pIdx = graph.edges.at(edgeIdx).parentIdx;
                if (pIdx < 0 || pIdx == cur || out.inPlan[pIdx])
                    continue;
                out.inPlan[pIdx] = true;
                out.directions[pIdx] = SubsetDirection::Parent;
                out.hopDepths[pIdx] = out.hopDepths[cur] + 1;
                parentQueue.enqueue(pIdx);
            }
        }
    }

    // Step 2: Kahn topological sort (parents before children).
    QVector<int> included;
    for (int i = 0; i < n; ++i) {
        if (out.inPlan[i])
            included.append(i);
    }

    QHash<int, QSet<int>> parentDeps;
    QHash<int, QSet<int>> childDeps;
    QHash<int, int> inDegree;
    for (const int idx : included) {
        parentDeps.insert(idx, {});
        childDeps.insert(idx, {});
        inDegree.insert(idx, 0);
    }

    for (const FkEdge &edge : graph.edges) {
        if (edge.childIdx == edge.parentIdx)
            continue;
        if (!out.inPlan[edge.childIdx] || !out.inPlan[edge.parentIdx])
            continue;
        if (!parentDeps[edge.childIdx].contains(edge.parentIdx)) {
            parentDeps[edge.childIdx].insert(edge.parentIdx);
            childDeps[edge.parentIdx].insert(edge.childIdx);
            inDegree[edge.childIdx] = inDegree[edge.childIdx] + 1;
        }
    }

    auto lessForOrder = [&](int a, int b) {
        if (out.hopDepths[a] != out.hopDepths[b])
            return out.hopDepths[a] < out.hopDepths[b];
        const QString na = qualifiedDisplayName(tableSchemaName(tables.at(a)), tableObjectName(tables.at(a)));
        const QString nb = qualifiedDisplayName(tableSchemaName(tables.at(b)), tableObjectName(tables.at(b)));
        return na.compare(nb, Qt::CaseInsensitive) < 0;
    };

    QVector<int> ready;
    for (const int idx : included) {
        if (inDegree.value(idx) == 0)
            ready.append(idx);
    }
    std::sort(ready.begin(), ready.end(), lessForOrder);

    while (!ready.isEmpty()) {
        const int u = ready.takeFirst();
        out.orderedIndices.append(u);
        for (const int v : childDeps.value(u)) {
            const int deg = inDegree.value(v) - 1;
            inDegree[v] = deg;
            if (deg == 0) {
                ready.append(v);
                std::sort(ready.begin(), ready.end(), lessForOrder);
            }
        }
    }

    if (out.orderedIndices.size() < included.size()) {
        QSet<int> placed;
        for (const int idx : out.orderedIndices)
            placed.insert(idx);
        QVector<int> cyclic;
        for (const int idx : included) {
            if (!placed.contains(idx))
                cyclic.append(idx);
        }
        std::sort(cyclic.begin(), cyclic.end(), lessForOrder);
        for (const int idx : cyclic) {
            out.orderedIndices.append(idx);
            out.plan.cyclicTables.append(
                qualifiedDisplayName(tableSchemaName(tables.at(idx)), tableObjectName(tables.at(idx))));
        }
        out.plan.warnings.append(
            quesail::trText(QStringLiteral("检测到循环外键依赖（%1），导入目标库时需临时关闭外键约束检查"))
                .arg(out.plan.cyclicTables.join(QStringLiteral("、"))));
    }

    // Build disabled set
    QSet<QString> disabledKeys;
    for (const QString &d : config.disabledTables) {
        const QString key = d.trimmed().toLower();
        if (!key.isEmpty())
            disabledKeys.insert(key);
    }

    QVector<TableDefinition> includedDefs;
    includedDefs.reserve(out.orderedIndices.size());
    out.plan.orderedEntries.reserve(out.orderedIndices.size());

    for (int order = 0; order < out.orderedIndices.size(); ++order) {
        const int idx = out.orderedIndices.at(order);
        const TableDefinition &t = tables.at(idx);
        const QString schema = tableSchemaName(t);
        const QString table = tableObjectName(t);
        const QString qualKey = normalizedTableKey(schema, table);
        const QString bareKey = table.trimmed().toLower();

        SubsetTablePlanEntry entry;
        entry.schema = schema;
        entry.table = table;
        entry.direction = out.directions.at(idx);
        entry.hopDepth = out.hopDepths.at(idx);
        entry.estimatedOrder = order + 1;
        entry.enabled = !disabledKeys.contains(qualKey) && !disabledKeys.contains(bareKey);

        for (const int edgeIdx : graph.outgoing.at(idx)) {
            const FkEdge &edge = graph.edges.at(edgeIdx);
            if (!out.inPlan[edge.parentIdx])
                continue;
            const QString pName = qualifiedDisplayName(
                tableSchemaName(tables.at(edge.parentIdx)),
                tableObjectName(tables.at(edge.parentIdx)));
            const QString ref = QStringLiteral("%1 -> %2(%3)")
                                    .arg(edge.childCols.join(QStringLiteral(",")),
                                         pName,
                                         edge.parentCols.join(QStringLiteral(",")));
            if (!entry.parentRefs.contains(ref))
                entry.parentRefs.append(ref);
        }
        for (const int edgeIdx : graph.incoming.at(idx)) {
            const FkEdge &edge = graph.edges.at(edgeIdx);
            if (!out.inPlan[edge.childIdx])
                continue;
            const QString cName = qualifiedDisplayName(
                tableSchemaName(tables.at(edge.childIdx)),
                tableObjectName(tables.at(edge.childIdx)));
            const QString ref = QStringLiteral("%1(%2) -> %3")
                                    .arg(cName,
                                         edge.childCols.join(QStringLiteral(",")),
                                         edge.parentCols.join(QStringLiteral(",")));
            if (!entry.childRefs.contains(ref))
                entry.childRefs.append(ref);
        }

        out.plan.orderedEntries.append(entry);
        includedDefs.append(t);
    }

    out.plan.autoDetectedMasks = detectDefaultSubsetMaskRules(includedDefs);
    return out;
}

QString sanitizeWhereClause(const QString &rawWhere, QString *errorOut) {
    QString w = rawWhere.trimmed();
    if (w.isEmpty())
        return {};
    if (w.contains(QLatin1Char(';'))) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("WHERE 条件不能包含分号"));
        return {};
    }
    static const QRegularExpression leadingWhere(
        QStringLiteral("^\\s*WHERE\\s+"),
        QRegularExpression::CaseInsensitiveOption);
    w.remove(leadingWhere);
    return w.trimmed();
}

QString quoteQualifiedTable(const QString &schema, const QString &table, DatabaseKind kind) {
    const QString qt = quoteIdentifier(table, kind);
    if (schema.isEmpty())
        return qt;
    if (kind == DatabaseKind::SQLite && schema.compare(QStringLiteral("main"), Qt::CaseInsensitive) == 0)
        return qt;
    return quoteIdentifier(schema, kind) + QLatin1Char('.') + qt;
}

QString sqlLiteral(const QVariant &value, DatabaseKind kind) {
    if (!value.isValid() || value.isNull())
        return QStringLiteral("NULL");
    const int type = value.userType();
    if (type == QMetaType::Bool) {
        if (kind == DatabaseKind::SQLite || kind == DatabaseKind::MySQL || kind == DatabaseKind::MariaDB)
            return value.toBool() ? QStringLiteral("1") : QStringLiteral("0");
        return value.toBool() ? QStringLiteral("TRUE") : QStringLiteral("FALSE");
    }
    if (type == QMetaType::Int || type == QMetaType::LongLong ||
        type == QMetaType::UInt || type == QMetaType::ULongLong ||
        type == QMetaType::Short || type == QMetaType::UShort) {
        return value.toString();
    }
    if (type == QMetaType::Double || type == QMetaType::Float) {
        return QString::number(value.toDouble(), 'g', 15);
    }
    if (type == QMetaType::QByteArray) {
        const QByteArray bytes = value.toByteArray();
        const QString hex = QString::fromLatin1(bytes.toHex()).toUpper();
        if (kind == DatabaseKind::PostgreSQL)
            return QStringLiteral("'\\x") + hex + QStringLiteral("'::bytea");
        if (kind == DatabaseKind::SQLServer)
            return QStringLiteral("0x") + hex;
        return QStringLiteral("X'") + hex + QLatin1Char('\'');
    }
    if (type == QMetaType::QDate) {
        return QLatin1Char('\'') + value.toDate().toString(Qt::ISODate) + QLatin1Char('\'');
    }
    if (type == QMetaType::QTime) {
        return QLatin1Char('\'') + value.toTime().toString(Qt::ISODateWithMs) + QLatin1Char('\'');
    }
    if (type == QMetaType::QDateTime) {
        return QLatin1Char('\'') + value.toDateTime().toString(Qt::ISODateWithMs) + QLatin1Char('\'');
    }
    QString text = value.toString();
    text.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QLatin1Char('\'') + text + QLatin1Char('\'');
}

QString tupleKey(const QVector<QVariant> &vals) {
    QString key;
    for (int i = 0; i < vals.size(); ++i) {
        if (i > 0)
            key.append(QLatin1Char('\x1f'));
        const QVariant &v = vals.at(i);
        if (!v.isValid() || v.isNull()) {
            key.append(QStringLiteral("\x01N"));
        } else if (v.userType() == QMetaType::QByteArray) {
            key.append(QStringLiteral("\x01B"));
            key.append(QString::fromLatin1(v.toByteArray().toHex()));
        } else {
            key.append(QStringLiteral("\x01S"));
            key.append(v.toString());
        }
    }
    return key;
}

bool isAllNullTuple(const QVector<QVariant> &vals) {
    for (const QVariant &v : vals) {
        if (v.isValid() && !v.isNull())
            return false;
    }
    return true;
}

bool isCancelled(const Cancellation &cancel) {
    return cancel && cancel->load();
}

QStringList primaryKeyColumns(const TableDefinition &def) {
    QVector<QPair<int, QString>> pks;
    for (const TableColumn &col : def.columns) {
        if (col.primaryKey > 0)
            pks.append(qMakePair(col.primaryKey, col.name));
    }
    std::sort(pks.begin(), pks.end(), [](const QPair<int, QString> &a, const QPair<int, QString> &b) {
        return a.first < b.first;
    });
    QStringList names;
    names.reserve(pks.size());
    for (const auto &pk : pks)
        names.append(pk.second);
    return names;
}

struct ExtractedTable {
    QStringList columns;
    QStringList pkCols;
    QHash<QString, int> colIndexLower;
    QVector<QVector<QVariant>> rows;
    QSet<QString> seenRowKeys;
    bool hitLimit = false;
};

int columnIndexOf(const ExtractedTable &table, const QString &name) {
    const auto it = table.colIndexLower.constFind(name.trimmed().toLower());
    return it == table.colIndexLower.constEnd() ? -1 : it.value();
}

void initExtractedColumns(ExtractedTable &ext, const TableDefinition &def, const QStringList &resultCols) {
    if (!ext.columns.isEmpty())
        return;
    ext.columns = resultCols;
    ext.colIndexLower.clear();
    for (int i = 0; i < resultCols.size(); ++i)
        ext.colIndexLower.insert(resultCols.at(i).trimmed().toLower(), i);
    ext.pkCols = primaryKeyColumns(def);
}

QString rowDedupKey(const ExtractedTable &ext, const QVector<QVariant> &row) {
    if (!ext.pkCols.isEmpty()) {
        QVector<QVariant> pkVals;
        pkVals.reserve(ext.pkCols.size());
        bool valid = true;
        for (const QString &pk : ext.pkCols) {
            const int ci = columnIndexOf(ext, pk);
            if (ci < 0 || ci >= row.size()) {
                valid = false;
                break;
            }
            pkVals.append(row.at(ci));
        }
        if (valid)
            return QStringLiteral("P:") + tupleKey(pkVals);
    }
    return QStringLiteral("R:") + tupleKey(row);
}

QString buildSelectLimitSql(DatabaseKind kind,
                            const QString &qualifiedTable,
                            const QString &whereClause,
                            int limit) {
    const QString wherePart = whereClause.isEmpty() ? QString() : (QStringLiteral(" WHERE ") + whereClause);
    if (kind == DatabaseKind::SQLServer) {
        return QStringLiteral("SELECT TOP %1 * FROM %2%3").arg(limit).arg(qualifiedTable, wherePart);
    }
    if (usesOracleSql(kind)) {
        if (whereClause.isEmpty())
            return QStringLiteral("SELECT * FROM %1 WHERE ROWNUM <= %2").arg(qualifiedTable).arg(limit);
        return QStringLiteral("SELECT * FROM %1 WHERE (%2) AND ROWNUM <= %3")
            .arg(qualifiedTable, whereClause)
            .arg(limit);
    }
    return QStringLiteral("SELECT * FROM %1%2 LIMIT %3").arg(qualifiedTable, wherePart).arg(limit);
}

QString buildBatchWhereClause(DatabaseKind kind,
                              const QStringList &cols,
                              const QVector<QVector<QVariant>> &tuples) {
    if (cols.isEmpty() || tuples.isEmpty())
        return {};
    if (cols.size() == 1) {
        const QString qcol = quoteIdentifier(cols.first(), kind);
        QStringList lits;
        lits.reserve(tuples.size());
        for (const auto &t : tuples) {
            if (!t.isEmpty())
                lits.append(sqlLiteral(t.first(), kind));
        }
        return lits.isEmpty() ? QString()
                              : QStringLiteral("%1 IN (%2)").arg(qcol, lits.join(QStringLiteral(", ")));
    }
    QStringList parts;
    parts.reserve(tuples.size());
    for (const auto &t : tuples) {
        if (t.size() != cols.size())
            continue;
        QStringList conds;
        for (int c = 0; c < cols.size(); ++c) {
            const QString qcol = quoteIdentifier(cols.at(c), kind);
            if (!t.at(c).isValid() || t.at(c).isNull())
                conds.append(QStringLiteral("%1 IS NULL").arg(qcol));
            else
                conds.append(QStringLiteral("%1 = %2").arg(qcol, sqlLiteral(t.at(c), kind)));
        }
        parts.append(QLatin1Char('(') + conds.join(QStringLiteral(" AND ")) + QLatin1Char(')'));
    }
    return parts.join(QStringLiteral(" OR "));
}

QString buildSqliteCreateTableSql(const TableDefinition &def,
                                  const QStringList &extractedCols,
                                  const QVector<FkEdge> &outgoingEdges,
                                  const QVector<TableDefinition> &allTables,
                                  const QVector<bool> &enabledMap) {
    const QString tableName = tableObjectName(def);
    QStringList colDefs;
    QSet<QString> emittedCols;

    if (!def.columns.isEmpty()) {
        for (const TableColumn &col : def.columns) {
            QString type = col.type.trimmed();
            if (type.isEmpty())
                type = QStringLiteral("TEXT");
            QString line = quoteIdentifier(col.name, DatabaseKind::SQLite) + QLatin1Char(' ') + type;
            if (!col.nullable && col.primaryKey == 0)
                line += QStringLiteral(" NOT NULL");
            colDefs.append(line);
            emittedCols.insert(col.name.trimmed().toLower());
        }
    }
    // Include any extra columns returned by SELECT * that weren't in metadata.
    for (const QString &colName : extractedCols) {
        if (!emittedCols.contains(colName.trimmed().toLower())) {
            colDefs.append(quoteIdentifier(colName, DatabaseKind::SQLite) + QStringLiteral(" TEXT"));
            emittedCols.insert(colName.trimmed().toLower());
        }
    }

    const QStringList pkCols = primaryKeyColumns(def);
    if (!pkCols.isEmpty()) {
        QStringList quotedPk;
        quotedPk.reserve(pkCols.size());
        for (const QString &pk : pkCols)
            quotedPk.append(quoteIdentifier(pk, DatabaseKind::SQLite));
        colDefs.append(QStringLiteral("PRIMARY KEY (%1)").arg(quotedPk.join(QStringLiteral(", "))));
    }

    for (const FkEdge &edge : outgoingEdges) {
        if (edge.parentIdx < 0 || edge.parentIdx >= allTables.size())
            continue;
        if (!enabledMap.at(edge.parentIdx))
            continue;
        QStringList qChild;
        for (const QString &c : edge.childCols)
            qChild.append(quoteIdentifier(c, DatabaseKind::SQLite));
        QStringList qParent;
        for (const QString &p : edge.parentCols)
            qParent.append(quoteIdentifier(p, DatabaseKind::SQLite));
        const QString pTable = quoteIdentifier(tableObjectName(allTables.at(edge.parentIdx)), DatabaseKind::SQLite);
        colDefs.append(QStringLiteral("FOREIGN KEY (%1) REFERENCES %2 (%3)")
                           .arg(qChild.join(QStringLiteral(", ")),
                                pTable,
                                qParent.join(QStringLiteral(", "))));
    }

    return QStringLiteral("CREATE TABLE IF NOT EXISTS %1 (\n    %2\n);")
        .arg(quoteIdentifier(tableName, DatabaseKind::SQLite),
             colDefs.join(QStringLiteral(",\n    ")));
}

QString buildInsertSql(const QString &qualifiedTable,
                       const QStringList &columns,
                       const QVector<QVariant> &row,
                       DatabaseKind kind) {
    QStringList qCols;
    qCols.reserve(columns.size());
    for (const QString &c : columns)
        qCols.append(quoteIdentifier(c, kind));
    QStringList vals;
    vals.reserve(columns.size());
    for (int i = 0; i < columns.size(); ++i) {
        const QVariant v = (i < row.size()) ? row.at(i) : QVariant();
        vals.append(sqlLiteral(v, kind));
    }
    return QStringLiteral("INSERT INTO %1 (%2) VALUES (%3);")
        .arg(qualifiedTable, qCols.join(QStringLiteral(", ")), vals.join(QStringLiteral(", ")));
}

void appendBoundedPreview(QString &preview, qint64 &previewBytes, bool &truncated, const QString &line) {
    if (truncated)
        return;
    const QByteArray utf8 = line.toUtf8();
    if (previewBytes + utf8.size() + 1 > kMaxPreviewSqlBytes) {
        preview.append(QStringLiteral("-- "));
        preview.append(quesail::trText(QStringLiteral("SQL 预览已达上限，完整脚本请通过文件路径导出")));
        preview.append(QLatin1Char('\n'));
        truncated = true;
        return;
    }
    preview.append(line);
    preview.append(QLatin1Char('\n'));
    previewBytes += utf8.size() + 1;
}

} // namespace

QString subsetDirectionLabel(SubsetDirection direction) {
    switch (direction) {
    case SubsetDirection::Seed: return quesail::trText(QStringLiteral("种子表"));
    case SubsetDirection::Parent: return quesail::trText(QStringLiteral("上游父表"));
    case SubsetDirection::Child: return quesail::trText(QStringLiteral("下游子表"));
    }
    return {};
}

QString subsetMaskStrategyKey(SubsetMaskStrategy strategy) {
    switch (strategy) {
    case SubsetMaskStrategy::None: return QStringLiteral("none");
    case SubsetMaskStrategy::DeterministicPhone: return QStringLiteral("deterministic_phone");
    case SubsetMaskStrategy::DeterministicIdCard: return QStringLiteral("deterministic_id_card");
    case SubsetMaskStrategy::DeterministicEmail: return QStringLiteral("deterministic_email");
    case SubsetMaskStrategy::DeterministicBankCard: return QStringLiteral("deterministic_bank_card");
    case SubsetMaskStrategy::DeterministicName: return QStringLiteral("deterministic_name");
    case SubsetMaskStrategy::DeterministicSecret: return QStringLiteral("deterministic_secret");
    case SubsetMaskStrategy::HashToken: return QStringLiteral("hash_token");
    }
    return QStringLiteral("none");
}

SubsetMaskStrategy subsetMaskStrategyFromKey(const QString &key) {
    const QString k = key.trimmed().toLower();
    if (k == QLatin1String("deterministic_phone") || k == QLatin1String("phone")) return SubsetMaskStrategy::DeterministicPhone;
    if (k == QLatin1String("deterministic_id_card") || k == QLatin1String("id_card")) return SubsetMaskStrategy::DeterministicIdCard;
    if (k == QLatin1String("deterministic_email") || k == QLatin1String("email")) return SubsetMaskStrategy::DeterministicEmail;
    if (k == QLatin1String("deterministic_bank_card") || k == QLatin1String("bank_card")) return SubsetMaskStrategy::DeterministicBankCard;
    if (k == QLatin1String("deterministic_name") || k == QLatin1String("name")) return SubsetMaskStrategy::DeterministicName;
    if (k == QLatin1String("deterministic_secret") || k == QLatin1String("secret")) return SubsetMaskStrategy::DeterministicSecret;
    if (k == QLatin1String("hash_token") || k == QLatin1String("token")) return SubsetMaskStrategy::HashToken;
    return SubsetMaskStrategy::None;
}

QString subsetMaskStrategyLabel(SubsetMaskStrategy strategy) {
    switch (strategy) {
    case SubsetMaskStrategy::None: return quesail::trText(QStringLiteral("不脱敏"));
    case SubsetMaskStrategy::DeterministicPhone: return quesail::trText(QStringLiteral("确定性手机号"));
    case SubsetMaskStrategy::DeterministicIdCard: return quesail::trText(QStringLiteral("确定性身份证"));
    case SubsetMaskStrategy::DeterministicEmail: return quesail::trText(QStringLiteral("确定性邮箱"));
    case SubsetMaskStrategy::DeterministicBankCard: return quesail::trText(QStringLiteral("确定性银行卡"));
    case SubsetMaskStrategy::DeterministicName: return quesail::trText(QStringLiteral("确定性姓名"));
    case SubsetMaskStrategy::DeterministicSecret: return quesail::trText(QStringLiteral("确定性密钥"));
    case SubsetMaskStrategy::HashToken: return quesail::trText(QStringLiteral("哈希令牌"));
    }
    return {};
}

QVector<SubsetMaskStrategy> allSubsetMaskStrategies() {
    return QVector<SubsetMaskStrategy>{
        SubsetMaskStrategy::None, SubsetMaskStrategy::DeterministicPhone,
        SubsetMaskStrategy::DeterministicIdCard, SubsetMaskStrategy::DeterministicEmail,
        SubsetMaskStrategy::DeterministicBankCard, SubsetMaskStrategy::DeterministicName,
        SubsetMaskStrategy::DeterministicSecret, SubsetMaskStrategy::HashToken
    };
}

QVariant deterministicMaskValue(const QVariant &value,
                                SubsetMaskStrategy strategy,
                                const QString &salt) {
    if (strategy == SubsetMaskStrategy::None || !value.isValid() || value.isNull())
        return value;
    const QString raw = value.toString();
    if (raw.isEmpty())
        return value;

    const QByteArray digest = hashBytes(salt, strategy, raw);
    switch (strategy) {
    case SubsetMaskStrategy::None:
        return value;
    case SubsetMaskStrategy::DeterministicPhone:
        return QVariant(generateDeterministicPhone(digest));
    case SubsetMaskStrategy::DeterministicIdCard:
        return QVariant(generateDeterministicIdCard(digest));
    case SubsetMaskStrategy::DeterministicEmail:
        return QVariant(QStringLiteral("user_%1@masked.example")
                            .arg(QString::fromLatin1(digest.left(4).toHex())));
    case SubsetMaskStrategy::DeterministicBankCard:
        return QVariant(generateDeterministicBankCard(digest));
    case SubsetMaskStrategy::DeterministicName:
        return QVariant(generateDeterministicName(digest));
    case SubsetMaskStrategy::DeterministicSecret:
        return QVariant(QStringLiteral("redacted_%1")
                            .arg(QString::fromLatin1(digest.left(6).toHex())));
    case SubsetMaskStrategy::HashToken:
        return QVariant(QStringLiteral("tok_%1")
                            .arg(QString::fromLatin1(digest.left(6).toHex())));
    }
    return value;
}

QVector<SubsetColumnMaskRule> detectDefaultSubsetMaskRules(
    const QVector<TableDefinition> &tables) {
    struct CompiledPattern {
        QRegularExpression regex;
        SubsetMaskStrategy strategy = SubsetMaskStrategy::None;
    };

    const PiiMaskingConfig piiConfig = defaultPiiMaskingConfig();
    QVector<CompiledPattern> patterns;
    patterns.reserve(piiConfig.rules.size() + 1);
    for (const PiiMaskRule &rule : piiConfig.rules) {
        if (!rule.enabled || rule.columnNamePattern.trimmed().isEmpty())
            continue;
        QRegularExpression rx(rule.columnNamePattern, QRegularExpression::CaseInsensitiveOption);
        if (rx.isValid())
            patterns.append(CompiledPattern{rx, mapPiiRuleKind(rule.kind)});
    }
    patterns.append(CompiledPattern{
        QRegularExpression(
            QStringLiteral("(?:real_?name|full_?name|person_?name|contact_?name|holder_?name|recipient_?name|姓名|真实姓名|收件人|联系人)"),
            QRegularExpression::CaseInsensitiveOption),
        SubsetMaskStrategy::DeterministicName
    });

    QVector<SubsetColumnMaskRule> rules;
    for (const TableDefinition &table : tables) {
        const QString schema = tableSchemaName(table);
        const QString tblName = tableObjectName(table);
        for (const TableColumn &col : table.columns) {
            for (const CompiledPattern &pat : patterns) {
                if (pat.regex.match(col.name).hasMatch()) {
                    SubsetColumnMaskRule r;
                    r.schema = schema;
                    r.table = tblName;
                    r.column = col.name;
                    r.strategy = pat.strategy;
                    rules.append(r);
                    break;
                }
            }
        }
    }
    return rules;
}

SubsetPlan planReferentialSubset(const QVector<TableDefinition> &tables,
                                 const SubsetExtractionConfig &config) {
    return computePlanInternal(tables, config).plan;
}

SubsetExecutionReport runReferentialSubset(
    Database &sourceDb,
    const ConnectionProfile &sourceProfile,
    const QVector<TableDefinition> &tables,
    const SubsetExtractionConfig &config,
    const Cancellation &cancel,
    std::function<void(int, int, const QString &)> progress) {
    QElapsedTimer timer;
    timer.start();

    SubsetExecutionReport report;
    auto finish = [&]() {
        report.elapsedMs = timer.elapsed();
        return report;
    };

    const int maxSeedRows = qBound(kMinSeedRows, config.maxSeedRows, kMaxSeedRows);
    const int maxRowsPerTable = qBound(kMinRowsPerTable, config.maxRowsPerTable, kMaxRowsPerTable);

    QString whereError;
    const QString cleanWhere = sanitizeWhereClause(config.seedWhere, &whereError);
    if (!whereError.isEmpty()) {
        report.error = whereError;
        return finish();
    }

    const PlanComputation planComp = computePlanInternal(tables, config);
    report.warnings.append(planComp.plan.warnings);
    if (planComp.orderedIndices.isEmpty()) {
        report.error = report.warnings.isEmpty()
                           ? quesail::trText(QStringLiteral("抽取计划为空"))
                           : report.warnings.first();
        return finish();
    }

    const GraphData graph = buildGraph(tables);
    QVector<bool> enabledMap(tables.size(), false);
    for (int i = 0; i < planComp.orderedIndices.size(); ++i) {
        const int tblIdx = planComp.orderedIndices.at(i);
        enabledMap[tblIdx] = planComp.plan.orderedEntries.at(i).enabled;
    }

    const int seedIdx = graph.lookup.resolve(config.seedSchema, config.seedTable, config.seedSchema);
    if (seedIdx < 0 || !enabledMap.at(seedIdx)) {
        report.error = quesail::trText(QStringLiteral("种子表未启用或不存在"));
        return finish();
    }

    if (isCancelled(cancel)) {
        report.cancelled = true;
        return finish();
    }

    const int totalSteps = planComp.orderedIndices.size() + 2;
    auto reportProgress = [&](int step, const QString &message) {
        if (progress)
            progress(step, totalSteps, message);
    };

    QVector<ExtractedTable> extracted(tables.size());
    QVector<QVector<QVector<QVariant>>> pendingRows(tables.size());
    QHash<QString, QSet<QString>> queriedParentKeys;
    QHash<QString, QSet<QString>> queriedChildKeys;

    auto appendRowsToTable = [&](int tblIdx, const QueryResult &res, int rowCap) -> int {
        if (!res.error.isEmpty())
            throw std::runtime_error(res.error.toStdString());
        ExtractedTable &ext = extracted[tblIdx];
        initExtractedColumns(ext, tables.at(tblIdx), res.columns);
        int added = 0;
        for (const auto &row : res.rows) {
            if (ext.rows.size() >= rowCap) {
                ext.hitLimit = true;
                break;
            }
            const QString key = rowDedupKey(ext, row);
            if (ext.seenRowKeys.contains(key))
                continue;
            ext.seenRowKeys.insert(key);
            ext.rows.append(row);
            pendingRows[tblIdx].append(row);
            ++added;
        }
        return added;
    };

    auto queryTableBySql = [&](const QString &sql, int rowLimit) -> QueryResult {
        QueryLimits lim;
        lim.maxRows = qBound(1, rowLimit, QueryLimits::kMaxRows);
        lim.maxBytes = kMaxQueryBytes;
        return sourceDb.execute(sql, lim, cancel);
    };

    try {
        // 1. Seed extraction
        const TableDefinition &seedDef = tables.at(seedIdx);
        const QString seedQual = quoteQualifiedTable(
            tableSchemaName(seedDef), tableObjectName(seedDef), sourceProfile.driver);
        reportProgress(0, quesail::trText(QStringLiteral("正在抽取种子表 %1"))
                              .arg(qualifiedDisplayName(tableSchemaName(seedDef), tableObjectName(seedDef))));
        const int seedCap = qMin(maxSeedRows, maxRowsPerTable);
        const QString seedSql = buildSelectLimitSql(sourceProfile.driver, seedQual, cleanWhere, seedCap);
        appendRowsToTable(seedIdx, queryTableBySql(seedSql, seedCap), seedCap);
        if (extracted.at(seedIdx).rows.size() >= seedCap && seedCap == maxSeedRows)
            report.warnings.append(quesail::trText(QStringLiteral("种子表已达到最大行数上限（%1）")).arg(seedCap));

        // 2. Iterative worklist propagation following exact FK edges
        QQueue<int> worklist;
        if (!pendingRows.at(seedIdx).isEmpty())
            worklist.enqueue(seedIdx);

        auto fetchRelatedRowsByFk = [&](int curIdx,
                                        const ExtractedTable &curExt,
                                        const QVector<QVector<QVariant>> &batchSourceRows,
                                        const FkEdge &edge,
                                        int edgeIdx,
                                        bool upward) -> bool {
            const int targetIdx = upward ? edge.parentIdx : edge.childIdx;
            if (!enabledMap.at(targetIdx) || targetIdx == curIdx)
                return true;
            if (extracted.at(targetIdx).rows.size() >= maxRowsPerTable)
                return true;

            const QStringList &srcCols = upward ? edge.childCols : edge.parentCols;
            const QStringList &dstCols = upward ? edge.parentCols : edge.childCols;
            QVector<int> srcPositions;
            srcPositions.reserve(srcCols.size());
            for (const QString &col : srcCols) {
                const int pos = columnIndexOf(curExt, col);
                if (pos < 0)
                    return true;
                srcPositions.append(pos);
            }

            QHash<QString, QSet<QString>> &seenMap = upward ? queriedParentKeys : queriedChildKeys;
            QSet<QString> &seenKeys = seenMap[QString::number(edgeIdx)];
            QVector<QVector<QVariant>> toFetch;
            for (const auto &row : batchSourceRows) {
                QVector<QVariant> keyTuple;
                keyTuple.reserve(srcPositions.size());
                for (const int pos : srcPositions)
                    keyTuple.append(pos < row.size() ? row.at(pos) : QVariant());
                if (isAllNullTuple(keyTuple))
                    continue;
                const QString tk = tupleKey(keyTuple);
                if (seenKeys.contains(tk))
                    continue;
                seenKeys.insert(tk);
                toFetch.append(keyTuple);
            }
            if (toFetch.isEmpty())
                return true;

            const TableDefinition &targetDef = tables.at(targetIdx);
            const QString targetQual = quoteQualifiedTable(
                tableSchemaName(targetDef), tableObjectName(targetDef), sourceProfile.driver);
            const int batchSize = (dstCols.size() == 1) ? kSingleKeyBatchSize : kCompositeKeyBatchSize;
            int addedTotal = 0;
            for (int offset = 0; offset < toFetch.size(); offset += batchSize) {
                if (isCancelled(cancel)) {
                    report.cancelled = true;
                    return false;
                }
                const int remaining = maxRowsPerTable - extracted.at(targetIdx).rows.size();
                if (remaining <= 0)
                    break;
                QVector<QVector<QVariant>> chunk;
                const int end = qMin(offset + batchSize, toFetch.size());
                chunk.reserve(end - offset);
                for (int k = offset; k < end; ++k)
                    chunk.append(toFetch.at(k));
                const QString where = buildBatchWhereClause(sourceProfile.driver, dstCols, chunk);
                if (where.isEmpty())
                    continue;
                const QString sql = buildSelectLimitSql(sourceProfile.driver, targetQual, where, remaining);
                addedTotal += appendRowsToTable(targetIdx, queryTableBySql(sql, remaining), maxRowsPerTable);
            }
            if (addedTotal > 0 && !pendingRows.at(targetIdx).isEmpty())
                worklist.enqueue(targetIdx);
            return true;
        };

        int completedWork = 1;
        while (!worklist.isEmpty()) {
            if (isCancelled(cancel)) {
                report.cancelled = true;
                return finish();
            }
            const int curIdx = worklist.dequeue();
            QVector<QVector<QVariant>> batchSourceRows = pendingRows.at(curIdx);
            pendingRows[curIdx].clear();
            if (batchSourceRows.isEmpty())
                continue;

            const ExtractedTable &curExt = extracted.at(curIdx);

            // Upward parent lookup (applies to ALL included tables so zero dangling FKs!)
            if (config.pullParents) {
                for (const int edgeIdx : graph.outgoing.at(curIdx)) {
                    if (!fetchRelatedRowsByFk(curIdx, curExt, batchSourceRows,
                                              graph.edges.at(edgeIdx), edgeIdx, true))
                        return finish();
                }
            }

            // Downward child lookup (ONLY from Seed and Child subtree nodes!)
            if (config.pullChildren && planComp.expandChildren.at(curIdx)) {
                for (const int edgeIdx : graph.incoming.at(curIdx)) {
                    if (!fetchRelatedRowsByFk(curIdx, curExt, batchSourceRows,
                                              graph.edges.at(edgeIdx), edgeIdx, false))
                        return finish();
                }
            }

            if (completedWork < totalSteps - 2) {
                ++completedWork;
                reportProgress(completedWork, quesail::trText(QStringLiteral("正在按外键关系抽取关联表数据")));
            }
        }

        // Record row-limit warnings
        for (const int tblIdx : planComp.orderedIndices) {
            if (extracted.at(tblIdx).hitLimit) {
                report.warnings.append(
                    quesail::trText(QStringLiteral("表 %1 已达到单表最大行数上限（%2），可能存在部分关联数据截断"))
                        .arg(qualifiedDisplayName(tableSchemaName(tables.at(tblIdx)),
                                                  tableObjectName(tables.at(tblIdx))))
                        .arg(maxRowsPerTable));
            }
        }

        // 3. Apply deterministic masking rules consistently across all extracted tables
        QHash<QString, SubsetMaskStrategy> ruleMap;
        QHash<QString, SubsetMaskStrategy> bareRuleMap;
        for (const SubsetColumnMaskRule &rule : config.maskRules) {
            if (rule.strategy == SubsetMaskStrategy::None || rule.column.trimmed().isEmpty())
                continue;
            ruleMap.insert(normalizedRuleKey(rule.schema, rule.table, rule.column), rule.strategy);
            bareRuleMap.insert(normalizedRuleKey(QString(), rule.table, rule.column), rule.strategy);
        }

        for (const int tblIdx : planComp.orderedIndices) {
            if (!enabledMap.at(tblIdx))
                continue;
            const TableDefinition &def = tables.at(tblIdx);
            const QString schema = tableSchemaName(def);
            const QString tblName = tableObjectName(def);
            ExtractedTable &ext = extracted[tblIdx];

            qint64 tableMasked = 0;
            QVector<SubsetMaskStrategy> colStrategies(ext.columns.size(), SubsetMaskStrategy::None);
            bool anyMaskedCol = false;
            for (int c = 0; c < ext.columns.size(); ++c) {
                const QString fullKey = normalizedRuleKey(schema, tblName, ext.columns.at(c));
                const QString bareKey = normalizedRuleKey(QString(), tblName, ext.columns.at(c));
                auto it = ruleMap.constFind(fullKey);
                if (it == ruleMap.constEnd())
                    it = bareRuleMap.constFind(bareKey);
                if (it != ruleMap.constEnd()) {
                    colStrategies[c] = it.value();
                    anyMaskedCol = true;
                }
            }

            if (anyMaskedCol) {
                for (auto &row : ext.rows) {
                    const int limit = qMin(row.size(), colStrategies.size());
                    for (int c = 0; c < limit; ++c) {
                        const SubsetMaskStrategy st = colStrategies.at(c);
                        if (st == SubsetMaskStrategy::None)
                            continue;
                        const QVariant &orig = row.at(c);
                        if (!orig.isValid() || orig.isNull() || orig.toString().isEmpty())
                            continue;
                        row[c] = deterministicMaskValue(orig, st, config.deterministicSalt);
                        ++tableMasked;
                    }
                }
            }

            SubsetTableStat stat;
            stat.schema = schema;
            stat.table = tblName;
            stat.direction = planComp.directions.at(tblIdx);
            stat.extractedRows = ext.rows.size();
            stat.maskedCells = tableMasked;
            report.tableStats.append(stat);
            report.totalRowsExtracted += stat.extractedRows;
            report.maskedCells += stat.maskedCells;
        }

        // 4. Build SQL script (bounded preview + optional full file export)
        const DatabaseKind scriptKind = !config.targetSqlitePath.isEmpty()
                                            ? DatabaseKind::SQLite
                                            : (config.targetProfile.has_value()
                                                   ? config.targetProfile->driver
                                                   : sourceProfile.driver);
        QString previewSql;
        qint64 previewBytes = 0;
        bool previewTruncated = false;

        std::unique_ptr<QSaveFile> exportFile;
        if (!config.exportSqlPath.trimmed().isEmpty()) {
            const QFileInfo fi(config.exportSqlPath);
            QDir().mkpath(fi.absolutePath());
            exportFile = std::make_unique<QSaveFile>(config.exportSqlPath);
            if (!exportFile->open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                report.error = quesail::trText(QStringLiteral("无法写入导出 SQL 文件：%1"))
                                   .arg(exportFile->errorString());
                return finish();
            }
        }

        auto emitSqlLine = [&](const QString &line) {
            appendBoundedPreview(previewSql, previewBytes, previewTruncated, line);
            if (exportFile) {
                const QByteArray bytes = line.toUtf8() + '\n';
                exportFile->write(bytes);
            }
        };

        emitSqlLine(QStringLiteral("-- ") + quesail::trText(QStringLiteral("Quesail 参照完整脱敏子集导出脚本")));
        if (scriptKind == DatabaseKind::SQLite)
            emitSqlLine(QStringLiteral("PRAGMA foreign_keys = OFF;"));
        emitSqlLine(QStringLiteral("BEGIN TRANSACTION;"));

        QStringList createDdlStatements;
        for (const int tblIdx : planComp.orderedIndices) {
            if (!enabledMap.at(tblIdx))
                continue;
            const TableDefinition &def = tables.at(tblIdx);
            const ExtractedTable &ext = extracted.at(tblIdx);
            QStringList cols = ext.columns;
            if (cols.isEmpty()) {
                for (const TableColumn &tc : def.columns)
                    cols.append(tc.name);
            }
            if (scriptKind == DatabaseKind::SQLite) {
                QVector<FkEdge> tableEdges;
                for (const int eIdx : graph.outgoing.at(tblIdx))
                    tableEdges.append(graph.edges.at(eIdx));
                const QString ddl = buildSqliteCreateTableSql(def, cols, tableEdges, tables, enabledMap);
                createDdlStatements.append(ddl);
                emitSqlLine(ddl);
            }
        }

        for (const int tblIdx : planComp.orderedIndices) {
            if (!enabledMap.at(tblIdx))
                continue;
            const TableDefinition &def = tables.at(tblIdx);
            const ExtractedTable &ext = extracted.at(tblIdx);
            if (ext.rows.isEmpty())
                continue;
            const QString targetQual = scriptKind == DatabaseKind::SQLite
                                           ? quoteIdentifier(tableObjectName(def), DatabaseKind::SQLite)
                                           : quoteQualifiedTable(tableSchemaName(def), tableObjectName(def), scriptKind);
            for (const auto &row : ext.rows)
                emitSqlLine(buildInsertSql(targetQual, ext.columns, row, scriptKind));
        }

        emitSqlLine(QStringLiteral("COMMIT;"));
        if (scriptKind == DatabaseKind::SQLite)
            emitSqlLine(QStringLiteral("PRAGMA foreign_keys = ON;"));
        report.exportedSql = previewSql;

        if (exportFile && !exportFile->commit()) {
            report.error = quesail::trText(QStringLiteral("提交导出 SQL 文件失败：%1"))
                               .arg(exportFile->errorString());
            return finish();
        }

        // 5. Optional write to target SQLite database + PRAGMA foreign_key_check
        if (!config.targetSqlitePath.trimmed().isEmpty()) {
            reportProgress(totalSteps - 1, quesail::trText(QStringLiteral("正在写入目标 SQLite 数据库并校验外键")));
            const QFileInfo fi(config.targetSqlitePath);
            QDir().mkpath(fi.absolutePath());
            if (!QFileInfo::exists(config.targetSqlitePath)) {
                QFile createFile(config.targetSqlitePath);
                if (!createFile.open(QIODevice::WriteOnly)) {
                    report.error = quesail::trText(QStringLiteral("无法创建目标 SQLite 文件：%1"))
                                       .arg(createFile.errorString());
                    return finish();
                }
                createFile.close();
            }
            ConnectionProfile targetProf;
            targetProf.driver = DatabaseKind::SQLite;
            targetProf.database = config.targetSqlitePath;
            targetProf.name = QStringLiteral("subset-target");
            auto targetDb = connectDatabase(targetProf);
            if (!targetDb) {
                report.error = quesail::trText(QStringLiteral("无法创建或打开目标 SQLite 数据库"));
                return finish();
            }

            auto execChecked = [&](const QString &sql) -> QueryResult {
                const QueryResult r = targetDb->execute(sql, QueryLimits::forDdl(), cancel);
                if (!r.error.isEmpty())
                    throw std::runtime_error(r.error.toStdString());
                return r;
            };

            execChecked(QStringLiteral("PRAGMA foreign_keys = OFF;"));
            for (const QString &ddl : createDdlStatements) {
                if (isCancelled(cancel)) {
                    report.cancelled = true;
                    return finish();
                }
                execChecked(ddl);
            }

            execChecked(QStringLiteral("BEGIN TRANSACTION;"));
            try {
                for (const int tblIdx : planComp.orderedIndices) {
                    if (!enabledMap.at(tblIdx))
                        continue;
                    const TableDefinition &def = tables.at(tblIdx);
                    const ExtractedTable &ext = extracted.at(tblIdx);
                    if (ext.rows.isEmpty())
                        continue;
                    const QString targetQual = quoteIdentifier(tableObjectName(def), DatabaseKind::SQLite);
                    for (const auto &row : ext.rows) {
                        if (isCancelled(cancel)) {
                            targetDb->execute(QStringLiteral("ROLLBACK;"), QueryLimits::forDdl(), cancellation());
                            report.cancelled = true;
                            return finish();
                        }
                        execChecked(buildInsertSql(targetQual, ext.columns, row, DatabaseKind::SQLite));
                    }
                }
                execChecked(QStringLiteral("COMMIT;"));
            } catch (...) {
                targetDb->execute(QStringLiteral("ROLLBACK;"), QueryLimits::forDdl(), cancellation());
                throw;
            }

            execChecked(QStringLiteral("PRAGMA foreign_keys = ON;"));
            const QueryResult fkRes = targetDb->execute(
                QStringLiteral("PRAGMA foreign_key_check;"), QueryLimits::forMetadata(1000), cancel);
            if (!fkRes.error.isEmpty()) {
                report.warnings.append(
                    quesail::trText(QStringLiteral("执行外键校验失败：%1")).arg(fkRes.error));
            } else if (!fkRes.rows.isEmpty()) {
                report.fkCheckPassed = false;
                for (const auto &vrow : fkRes.rows) {
                    const QString tbl = vrow.size() > 0 ? vrow.at(0).toString() : QString();
                    const QString rowid = vrow.size() > 1 ? vrow.at(1).toString() : QString();
                    const QString parent = vrow.size() > 2 ? vrow.at(2).toString() : QString();
                    const QString fkid = vrow.size() > 3 ? vrow.at(3).toString() : QString();
                    report.fkViolations.append(
                        quesail::trText(QStringLiteral("表 %1 (rowid=%2) 引用 %3 (fkid=%4) 失败"))
                            .arg(tbl, rowid, parent, fkid));
                }
            } else {
                report.fkCheckPassed = true;
            }
        } else if (config.targetProfile.has_value()) {
            // 6. Optional write to target connection profile in topological order
            const ConnectionProfile &targetProf = *config.targetProfile;
            reportProgress(totalSteps - 1, quesail::trText(QStringLiteral("正在写入目标连接：%1")).arg(targetProf.name));
            auto targetDb = connectDatabase(targetProf);
            if (!targetDb) {
                report.error = quesail::trText(QStringLiteral("无法连接到目标数据库"));
                return finish();
            }
            bool inTx = false;
            const QueryResult beginRes = targetDb->execute(
                QStringLiteral("BEGIN"), QueryLimits::forDdl(), cancel);
            if (beginRes.error.isEmpty())
                inTx = true;
            try {
                for (const int tblIdx : planComp.orderedIndices) {
                    if (!enabledMap.at(tblIdx))
                        continue;
                    const TableDefinition &def = tables.at(tblIdx);
                    const ExtractedTable &ext = extracted.at(tblIdx);
                    if (ext.rows.isEmpty())
                        continue;
                    const QString targetQual = quoteQualifiedTable(
                        tableSchemaName(def), tableObjectName(def), targetProf.driver);
                    for (const auto &row : ext.rows) {
                        if (isCancelled(cancel)) {
                            if (inTx)
                                targetDb->execute(QStringLiteral("ROLLBACK"), QueryLimits::forDdl(), cancellation());
                            report.cancelled = true;
                            return finish();
                        }
                        const QueryResult r = targetDb->execute(
                            buildInsertSql(targetQual, ext.columns, row, targetProf.driver),
                            QueryLimits::forDdl(), cancel);
                        if (!r.error.isEmpty())
                            throw std::runtime_error(r.error.toStdString());
                    }
                }
                if (inTx) {
                    const QueryResult commitRes = targetDb->execute(
                        QStringLiteral("COMMIT"), QueryLimits::forDdl(), cancel);
                    if (!commitRes.error.isEmpty())
                        throw std::runtime_error(commitRes.error.toStdString());
                }
            } catch (...) {
                if (inTx)
                    targetDb->execute(QStringLiteral("ROLLBACK"), QueryLimits::forDdl(), cancellation());
                throw;
            }
        }

        reportProgress(totalSteps, quesail::trText(QStringLiteral("抽取完成")));
    } catch (const std::exception &ex) {
        report.error = QString::fromUtf8(ex.what());
    }

    return finish();
}

} // namespace quesail
