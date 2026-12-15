#include "quesail/graph_workbench.hpp"
#include "quesail/i18n.hpp"
#include "quesail/neo4j.hpp"

#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonValue>
#include <QQueue>
#include <QRegularExpression>
#include <QSet>
#include <QXmlStreamWriter>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>

namespace quesail {
namespace {

constexpr double kPi = 3.14159265358979323846;

uint32_t fnv1aHash(const QString &text) {
    uint32_t hash = 2166136261u;
    const QByteArray utf8 = text.toUtf8();
    for (unsigned char ch : utf8) {
        hash ^= ch;
        hash *= 16777619u;
    }
    return hash;
}

QString scalarPreview(const QVariant &value) {
    if (!value.isValid() || value.isNull())
        return QString();
    const int type = value.userType();
    if (type == QMetaType::Bool)
        return value.toBool() ? QStringLiteral("true") : QStringLiteral("false");
    if (type == QMetaType::QVariantMap || type == QMetaType::QVariantList)
        return QString::fromUtf8(QJsonDocument::fromVariant(value).toJson(QJsonDocument::Compact));
    return value.toString();
}

void collectFlatProperties(const QVariantMap &raw,
                           const QStringList &labels,
                           DatabaseKind kind,
                           QVariantMap &flatOut,
                           QVariantMap &captionCandidates) {
    for (auto it = raw.constBegin(); it != raw.constEnd(); ++it) {
        const QString &key = it.key();
        const QVariant &val = it.value();
        if (val.userType() == QMetaType::QVariantMap &&
            (kind == DatabaseKind::NebulaGraph || labels.contains(key))) {
            const QVariantMap nested = val.toMap();
            for (auto nit = nested.constBegin(); nit != nested.constEnd(); ++nit) {
                const QString qualified = key + QLatin1Char('.') + nit.key();
                flatOut.insert(qualified, nit.value());
                if (!captionCandidates.contains(nit.key()))
                    captionCandidates.insert(nit.key(), nit.value());
            }
            if (nested.isEmpty() && !flatOut.contains(key))
                flatOut.insert(key, val);
        } else {
            flatOut.insert(key, val);
            captionCandidates.insert(key, val);
        }
    }
}

QString chooseNodeCaption(const QString &id,
                          const QStringList &labels,
                          const QVariantMap &properties,
                          const QVariantMap &captionCandidates) {
    static const QStringList preferredKeys{
        QStringLiteral("name"),
        QStringLiteral("title"),
        QStringLiteral("label"),
        QStringLiteral("caption"),
        QStringLiteral("displayName"),
        QStringLiteral("display_name"),
        QStringLiteral("username"),
        QStringLiteral("nick"),
        QStringLiteral("email"),
        QStringLiteral("code"),
        QStringLiteral("key"),
        QStringLiteral("id")
    };
    const QVariantMap &source = captionCandidates.isEmpty() ? properties : captionCandidates;
    for (const QString &pref : preferredKeys) {
        for (auto it = source.constBegin(); it != source.constEnd(); ++it) {
            if (it.key().compare(pref, Qt::CaseInsensitive) == 0) {
                const QString preview = scalarPreview(it.value()).trimmed();
                if (!preview.isEmpty())
                    return preview.left(64);
            }
        }
    }
    for (auto it = source.constBegin(); it != source.constEnd(); ++it) {
        if (it.value().userType() == QMetaType::QVariantMap ||
            it.value().userType() == QMetaType::QVariantList) {
            continue;
        }
        const QString preview = scalarPreview(it.value()).trimmed();
        if (!preview.isEmpty())
            return preview.left(64);
    }
    if (!labels.isEmpty()) {
        if (!id.isEmpty())
            return QStringLiteral("%1 (%2)").arg(labels.front(), id.left(18));
        return labels.front();
    }
    return id.isEmpty() ? QStringLiteral("Node") : id.left(24);
}

QString chooseEdgeCaption(const QString &type, const QVariantMap &properties) {
    if (!type.isEmpty())
        return type;
    const QString fallback = chooseNodeCaption(QString(), QStringList(), properties, properties);
    return fallback.isEmpty() ? QStringLiteral("REL") : fallback;
}

QStringList extractStringList(const QJsonValue &val) {
    QStringList out;
    if (val.isArray()) {
        const QJsonArray arr = val.toArray();
        for (const QJsonValue &item : arr) {
            const QString s = item.toString().trimmed();
            if (!s.isEmpty() && !out.contains(s))
                out.append(s);
        }
    } else if (val.isString()) {
        const QString s = val.toString().trimmed();
        if (!s.isEmpty())
            out.append(s);
    }
    return out;
}

QString jsonValueAsId(const QJsonValue &val) {
    if (val.isString())
        return val.toString().trimmed();
    if (val.isDouble()) {
        const double d = val.toDouble();
        if (std::isfinite(d) && std::floor(d) == d)
            return QString::number(static_cast<qint64>(d));
        return QString::number(d);
    }
    return QString();
}

struct ExtractorState {
    GraphDocument doc;
    DatabaseKind kind = DatabaseKind::Neo4j;
    QHash<QString, int> nodeIndexById;
    QHash<QString, int> edgeIndexById;

    int upsertNode(const QString &rawId,
                   const QStringList &rawLabels,
                   const QVariantMap &rawProps,
                   bool countAsRaw) {
        const QString id = rawId.trimmed();
        if (id.isEmpty())
            return -1;
        if (countAsRaw)
            ++doc.rawNodeCount;

        QVariantMap flatProps;
        QVariantMap captionCandidates;
        collectFlatProperties(rawProps, rawLabels, kind, flatProps, captionCandidates);

        const auto existing = nodeIndexById.constFind(id);
        if (existing != nodeIndexById.cend()) {
            GraphNode &node = doc.nodes[existing.value()];
            for (const QString &lbl : rawLabels) {
                if (!lbl.isEmpty() && !node.labels.contains(lbl))
                    node.labels.append(lbl);
            }
            for (auto it = flatProps.constBegin(); it != flatProps.constEnd(); ++it)
                node.properties.insert(it.key(), it.value());
            if (!node.properties.isEmpty() || !node.labels.isEmpty()) {
                QVariantMap mergedCandidates = node.properties;
                for (auto it = captionCandidates.constBegin(); it != captionCandidates.constEnd(); ++it)
                    mergedCandidates.insert(it.key(), it.value());
                node.caption = chooseNodeCaption(node.id, node.labels, node.properties, mergedCandidates);
            }
            return existing.value();
        }

        if (doc.nodes.size() >= kMaxGraphNodes) {
            doc.truncated = true;
            return -1;
        }

        GraphNode node;
        node.id = id;
        node.labels = rawLabels;
        node.properties = flatProps;
        node.caption = chooseNodeCaption(id, rawLabels, flatProps, captionCandidates);
        const int idx = doc.nodes.size();
        doc.nodes.append(node);
        nodeIndexById.insert(id, idx);
        return idx;
    }

    void addEdge(const QString &rawId,
                 const QString &rawSource,
                 const QString &rawTarget,
                 const QString &rawType,
                 const QVariantMap &rawProps) {
        const QString sourceId = rawSource.trimmed();
        const QString targetId = rawTarget.trimmed();
        if (sourceId.isEmpty() || targetId.isEmpty())
            return;
        ++doc.rawEdgeCount;

        const QString type = rawType.trimmed();
        QString id = rawId.trimmed();
        if (id.isEmpty()) {
            id = sourceId + QChar(0x1f) + type + QChar(0x1f) + targetId;
        }

        if (edgeIndexById.contains(id)) {
            const int existingIdx = edgeIndexById.value(id);
            GraphEdge &existingEdge = doc.edges[existingIdx];
            if (existingEdge.type.isEmpty() && !type.isEmpty())
                existingEdge.type = type;
            for (auto it = rawProps.constBegin(); it != rawProps.constEnd(); ++it)
                existingEdge.properties.insert(it.key(), it.value());
            existingEdge.caption = chooseEdgeCaption(existingEdge.type, existingEdge.properties);
            return;
        }

        if (doc.edges.size() >= kMaxGraphEdges) {
            doc.truncated = true;
            return;
        }

        // Ensure endpoints exist (creating stub nodes only if within the 500-node cap).
        const int srcIdx = upsertNode(sourceId, QStringList(), QVariantMap(), false);
        const int dstIdx = upsertNode(targetId, QStringList(), QVariantMap(), false);
        if (srcIdx < 0 || dstIdx < 0) {
            doc.truncated = true;
            return;
        }

        GraphEdge edge;
        edge.id = id;
        edge.sourceId = sourceId;
        edge.targetId = targetId;
        edge.type = type;
        edge.properties = rawProps;
        edge.caption = chooseEdgeCaption(type, rawProps);
        const int idx = doc.edges.size();
        doc.edges.append(edge);
        edgeIndexById.insert(id, idx);
    }

    void inspectJsonObject(const QJsonObject &obj, int depth) {
        if (depth > 12 || obj.isEmpty())
            return;

        const QString objKind = obj.value(QStringLiteral("kind")).toString().trimmed().toLower();
        if (objKind == QLatin1String("node") ||
            (objKind.isEmpty() && (obj.contains(QStringLiteral("labels")) || obj.contains(QStringLiteral("tags"))) &&
             (obj.contains(QStringLiteral("id")) || obj.contains(QStringLiteral("elementId")) ||
              obj.contains(QStringLiteral("identity"))))) {
            QString id = jsonValueAsId(obj.value(QStringLiteral("id")));
            if (id.isEmpty())
                id = jsonValueAsId(obj.value(QStringLiteral("elementId")));
            if (id.isEmpty())
                id = jsonValueAsId(obj.value(QStringLiteral("identity")));
            QStringList labels = extractStringList(obj.value(QStringLiteral("labels")));
            if (labels.isEmpty())
                labels = extractStringList(obj.value(QStringLiteral("tags")));
            QVariantMap props = obj.value(QStringLiteral("properties")).toObject().toVariantMap();
            if (props.isEmpty() && obj.value(QStringLiteral("data")).isObject())
                props = obj.value(QStringLiteral("data")).toObject().toVariantMap();
            upsertNode(id, labels, props, true);
            return;
        }

        if (objKind == QLatin1String("relationship") || objKind == QLatin1String("edge") ||
            (objKind.isEmpty() &&
             (obj.contains(QStringLiteral("source")) || obj.contains(QStringLiteral("startNodeElementId")) ||
              obj.contains(QStringLiteral("start")) || obj.contains(QStringLiteral("src"))) &&
             (obj.contains(QStringLiteral("target")) || obj.contains(QStringLiteral("endNodeElementId")) ||
              obj.contains(QStringLiteral("end")) || obj.contains(QStringLiteral("dst"))))) {
            QString id = jsonValueAsId(obj.value(QStringLiteral("id")));
            if (id.isEmpty())
                id = jsonValueAsId(obj.value(QStringLiteral("elementId")));
            QString source = jsonValueAsId(obj.value(QStringLiteral("source")));
            if (source.isEmpty())
                source = jsonValueAsId(obj.value(QStringLiteral("startNodeElementId")));
            if (source.isEmpty())
                source = jsonValueAsId(obj.value(QStringLiteral("start")));
            if (source.isEmpty())
                source = jsonValueAsId(obj.value(QStringLiteral("src")));
            QString target = jsonValueAsId(obj.value(QStringLiteral("target")));
            if (target.isEmpty())
                target = jsonValueAsId(obj.value(QStringLiteral("endNodeElementId")));
            if (target.isEmpty())
                target = jsonValueAsId(obj.value(QStringLiteral("end")));
            if (target.isEmpty())
                target = jsonValueAsId(obj.value(QStringLiteral("dst")));
            QString type = obj.value(QStringLiteral("type")).toString();
            if (type.isEmpty())
                type = obj.value(QStringLiteral("edgeName")).toString();
            if (type.isEmpty())
                type = obj.value(QStringLiteral("label")).toString();
            const QVariantMap props = obj.value(QStringLiteral("properties")).toObject().toVariantMap();
            addEdge(id, source, target, type, props);
            return;
        }

        if (objKind == QLatin1String("path") ||
            (obj.contains(QStringLiteral("nodes")) &&
             (obj.contains(QStringLiteral("relationships")) || obj.contains(QStringLiteral("edges"))))) {
            const QJsonArray nodesArr = obj.value(QStringLiteral("nodes")).toArray();
            for (const QJsonValue &nv : nodesArr)
                inspectJsonValue(nv, depth + 1);
            const QJsonArray relsArr = obj.contains(QStringLiteral("relationships"))
                ? obj.value(QStringLiteral("relationships")).toArray()
                : obj.value(QStringLiteral("edges")).toArray();
            for (const QJsonValue &rv : relsArr)
                inspectJsonValue(rv, depth + 1);
            return;
        }

        for (auto it = obj.constBegin(); it != obj.constEnd(); ++it)
            inspectJsonValue(it.value(), depth + 1);
    }

    void inspectJsonValue(const QJsonValue &val, int depth) {
        if (depth > 12)
            return;
        if (val.isObject()) {
            inspectJsonObject(val.toObject(), depth);
        } else if (val.isArray()) {
            const QJsonArray arr = val.toArray();
            for (const QJsonValue &item : arr)
                inspectJsonValue(item, depth + 1);
        }
    }

    void inspectCell(const QVariant &cell) {
        if (!cell.isValid() || cell.isNull())
            return;
        const int type = cell.userType();
        if (type == QMetaType::QVariantMap || type == QMetaType::QVariantList) {
            inspectJsonValue(QJsonValue::fromVariant(cell), 0);
            return;
        }
        const QString text = cell.toString().trimmed();
        if (text.size() < 2)
            return;
        const QChar first = text.at(0);
        if (first != QLatin1Char('{') && first != QLatin1Char('['))
            return;
        QJsonParseError err{};
        const QJsonDocument parsed = QJsonDocument::fromJson(text.toUtf8(), &err);
        if (err.error != QJsonParseError::NoError)
            return;
        if (parsed.isObject())
            inspectJsonObject(parsed.object(), 0);
        else if (parsed.isArray())
            inspectJsonValue(parsed.array(), 0);
    }

    void finalizeMetadata() {
        for (GraphNode &node : doc.nodes)
            node.degree = 0;
        QSet<QString> labelsSet;
        for (const GraphNode &node : std::as_const(doc.nodes)) {
            for (const QString &lbl : node.labels)
                labelsSet.insert(lbl);
        }
        QSet<QString> edgeTypesSet;
        for (const GraphEdge &edge : std::as_const(doc.edges)) {
            if (!edge.type.isEmpty())
                edgeTypesSet.insert(edge.type);
            const int s = nodeIndexById.value(edge.sourceId, -1);
            const int t = nodeIndexById.value(edge.targetId, -1);
            if (s >= 0)
                ++doc.nodes[s].degree;
            if (t >= 0 && t != s)
                ++doc.nodes[t].degree;
        }
        doc.availableLabels = labelsSet.values();
        doc.availableLabels.sort(Qt::CaseInsensitive);
        doc.availableEdgeTypes = edgeTypesSet.values();
        doc.availableEdgeTypes.sort(Qt::CaseInsensitive);
    }
};

void computeCircularLayout(GraphDocument &doc) {
    const int n = doc.nodes.size();
    if (n == 0)
        return;
    if (n == 1) {
        doc.nodes[0].x = 0.0;
        doc.nodes[0].y = 0.0;
        return;
    }

    QVector<int> order(n);
    for (int i = 0; i < n; ++i)
        order[i] = i;
    std::stable_sort(order.begin(), order.end(), [&](int a, int b) {
        const QString la = doc.nodes[a].labels.isEmpty() ? QString() : doc.nodes[a].labels.front();
        const QString lb = doc.nodes[b].labels.isEmpty() ? QString() : doc.nodes[b].labels.front();
        if (la != lb)
            return la < lb;
        return doc.nodes[a].id < doc.nodes[b].id;
    });

    if (n <= 48) {
        const double radius = std::max(140.0, (n * 86.0) / (2.0 * kPi));
        for (int idx = 0; idx < n; ++idx) {
            const double angle = (2.0 * kPi * idx) / n - kPi / 2.0;
            doc.nodes[order[idx]].x = radius * std::cos(angle);
            doc.nodes[order[idx]].y = radius * std::sin(angle);
        }
        return;
    }

    // Concentric rings for large graphs so nodes stay readable without overlapping.
    int placed = 0;
    int ring = 0;
    while (placed < n) {
        const int cap = std::min(n - placed, 18 + ring * 14);
        const double radius = 140.0 + ring * 135.0;
        for (int k = 0; k < cap; ++k) {
            const double angle = (2.0 * kPi * k) / cap - kPi / 2.0 + (ring * 0.25);
            const int nodeIdx = order[placed + k];
            doc.nodes[nodeIdx].x = radius * std::cos(angle);
            doc.nodes[nodeIdx].y = radius * std::sin(angle);
        }
        placed += cap;
        ++ring;
    }
}

void computeHierarchicalLayout(GraphDocument &doc) {
    const int n = doc.nodes.size();
    if (n == 0)
        return;
    if (n == 1) {
        doc.nodes[0].x = 0.0;
        doc.nodes[0].y = 0.0;
        return;
    }

    QHash<QString, int> idxById;
    idxById.reserve(n);
    for (int i = 0; i < n; ++i)
        idxById.insert(doc.nodes[i].id, i);

    QVector<QVector<int>> adj(n);
    QVector<int> inDegree(n, 0);
    for (const GraphEdge &edge : std::as_const(doc.edges)) {
        const int u = idxById.value(edge.sourceId, -1);
        const int v = idxById.value(edge.targetId, -1);
        if (u < 0 || v < 0 || u == v)
            continue;
        adj[u].append(v);
        ++inDegree[v];
    }

    // Break cycles deterministically via DFS back-edge removal.
    QVector<int> color(n, 0); // 0=unvisited, 1=visiting, 2=done
    QVector<QVector<int>> dag(n);
    QVector<int> dagIn(n, 0);

    std::function<void(int)> dfs = [&](int u) {
        color[u] = 1;
        for (int v : std::as_const(adj[u])) {
            if (color[v] == 1)
                continue; // skip back edge
            dag[u].append(v);
            ++dagIn[v];
            if (color[v] == 0)
                dfs(v);
        }
        color[u] = 2;
    };

    // Start from zero-in-degree roots first, then remaining nodes in deterministic order.
    QVector<int> starts;
    for (int i = 0; i < n; ++i) {
        if (inDegree[i] == 0)
            starts.append(i);
    }
    for (int i = 0; i < n; ++i) {
        if (inDegree[i] != 0)
            starts.append(i);
    }
    for (int u : starts) {
        if (color[u] == 0)
            dfs(u);
    }

    // Longest-path layering on the DAG via topological Kahn pass.
    QVector<int> layer(n, 0);
    QVector<int> remIn = dagIn;
    QQueue<int> q;
    for (int i = 0; i < n; ++i) {
        if (remIn[i] == 0)
            q.enqueue(i);
    }
    while (!q.isEmpty()) {
        const int u = q.dequeue();
        for (int v : std::as_const(dag[u])) {
            layer[v] = std::max(layer[v], layer[u] + 1);
            if (--remIn[v] == 0)
                q.enqueue(v);
        }
    }

    int maxLayer = 0;
    for (int l : layer)
        maxLayer = std::max(maxLayer, l);

    QVector<QVector<int>> layers(maxLayer + 1);
    for (int i = 0; i < n; ++i)
        layers[layer[i]].append(i);

    for (auto &row : layers) {
        std::stable_sort(row.begin(), row.end(), [&](int a, int b) {
            return doc.nodes[a].id < doc.nodes[b].id;
        });
    }

    // Simple 2-sweep barycenter ordering to reduce crossings.
    QVector<QVector<int>> revDag(n);
    for (int u = 0; u < n; ++u) {
        for (int v : std::as_const(dag[u]))
            revDag[v].append(u);
    }
    QVector<double> posInLayer(n, 0.0);
    for (int sweep = 0; sweep < 2; ++sweep) {
        for (int l = 0; l <= maxLayer; ++l) {
            for (int k = 0; k < layers[l].size(); ++k)
                posInLayer[layers[l][k]] = k;
            if (l + 1 <= maxLayer) {
                auto &nextRow = layers[l + 1];
                QVector<double> bary(nextRow.size(), 0.0);
                for (int k = 0; k < nextRow.size(); ++k) {
                    const int v = nextRow[k];
                    if (revDag[v].isEmpty()) {
                        bary[k] = k;
                    } else {
                        double sum = 0.0;
                        for (int u : std::as_const(revDag[v]))
                            sum += posInLayer[u];
                        bary[k] = sum / revDag[v].size();
                    }
                }
                QVector<int> perm(nextRow.size());
                for (int k = 0; k < nextRow.size(); ++k)
                    perm[k] = k;
                std::stable_sort(perm.begin(), perm.end(), [&](int a, int b) {
                    return bary[a] < bary[b];
                });
                QVector<int> reordered;
                reordered.reserve(nextRow.size());
                for (int p : perm)
                    reordered.append(nextRow[p]);
                nextRow = std::move(reordered);
            }
        }
    }

    constexpr double kHorizontalSpacing = 128.0;
    constexpr double kVerticalSpacing = 136.0;
    const double totalHeight = maxLayer * kVerticalSpacing;
    for (int l = 0; l <= maxLayer; ++l) {
        const auto &row = layers[l];
        const double rowWidth = std::max(0, static_cast<int>(row.size()) - 1) * kHorizontalSpacing;
        const double y = l * kVerticalSpacing - totalHeight / 2.0;
        for (int k = 0; k < row.size(); ++k) {
            const int nodeIdx = row[k];
            doc.nodes[nodeIdx].x = k * kHorizontalSpacing - rowWidth / 2.0;
            doc.nodes[nodeIdx].y = y;
        }
    }
}

void computeForceDirectedLayout(GraphDocument &doc) {
    const int n = doc.nodes.size();
    if (n == 0)
        return;
    if (n == 1) {
        doc.nodes[0].x = 0.0;
        doc.nodes[0].y = 0.0;
        return;
    }

    QHash<QString, int> idxById;
    idxById.reserve(n);
    for (int i = 0; i < n; ++i)
        idxById.insert(doc.nodes[i].id, i);

    QVector<QPair<int, int>> edgePairs;
    edgePairs.reserve(doc.edges.size());
    for (const GraphEdge &edge : std::as_const(doc.edges)) {
        const int u = idxById.value(edge.sourceId, -1);
        const int v = idxById.value(edge.targetId, -1);
        if (u >= 0 && v >= 0 && u != v)
            edgePairs.append({u, v});
    }

    // Deterministic phyllotaxis / golden-angle spiral initial placement.
    constexpr double kGoldenAngle = 2.399963229728653;
    const double initSpread = 48.0 * std::sqrt(static_cast<double>(n));
    for (int i = 0; i < n; ++i) {
        const double r = initSpread * std::sqrt(static_cast<double>(i + 1) / static_cast<double>(n));
        const double theta = (i + 1) * kGoldenAngle + (fnv1aHash(doc.nodes[i].id) % 100) * 0.001;
        doc.nodes[i].x = r * std::cos(theta);
        doc.nodes[i].y = r * std::sin(theta);
    }

    const double k = std::max(85.0, 120.0 * std::sqrt(1.0 + 16.0 / std::max(1, n)));
    const double k2 = k * k;
    const int iterations = n <= 80 ? 120 : (n <= 220 ? 75 : 42);
    double temp = std::max(120.0, initSpread * 0.45);
    const double cool = temp / static_cast<double>(iterations + 1);

    QVector<double> dispX(n, 0.0);
    QVector<double> dispY(n, 0.0);

    for (int iter = 0; iter < iterations; ++iter) {
        std::fill(dispX.begin(), dispX.end(), 0.0);
        std::fill(dispY.begin(), dispY.end(), 0.0);

        // Repulsive pairwise forces.
        for (int i = 0; i < n; ++i) {
            for (int j = i + 1; j < n; ++j) {
                double dx = doc.nodes[i].x - doc.nodes[j].x;
                double dy = doc.nodes[i].y - doc.nodes[j].y;
                double dist2 = dx * dx + dy * dy;
                if (dist2 < 1e-4) {
                    const double angle = ((i * 7 + j * 13) % 360) * (kPi / 180.0);
                    dx = 0.5 * std::cos(angle);
                    dy = 0.5 * std::sin(angle);
                    dist2 = 0.25;
                }
                if (dist2 > k2 * 36.0)
                    continue;
                const double dist = std::sqrt(dist2);
                const double force = k2 / dist;
                const double fx = (dx / dist) * force;
                const double fy = (dy / dist) * force;
                dispX[i] += fx;
                dispY[i] += fy;
                dispX[j] -= fx;
                dispY[j] -= fy;
            }
        }

        // Attractive edge springs.
        for (const auto &pair : std::as_const(edgePairs)) {
            const int u = pair.first;
            const int v = pair.second;
            const double dx = doc.nodes[u].x - doc.nodes[v].x;
            const double dy = doc.nodes[u].y - doc.nodes[v].y;
            const double dist = std::sqrt(dx * dx + dy * dy);
            if (dist < 1e-4)
                continue;
            const double force = (dist * dist) / k;
            const double fx = (dx / dist) * force;
            const double fy = (dy / dist) * force;
            dispX[u] -= fx;
            dispY[u] -= fy;
            dispX[v] += fx;
            dispY[v] += fy;
        }

        // Gentle central gravity keeps disconnected components together.
        for (int i = 0; i < n; ++i) {
            dispX[i] -= doc.nodes[i].x * 0.06;
            dispY[i] -= doc.nodes[i].y * 0.06;
        }

        for (int i = 0; i < n; ++i) {
            const double mag = std::sqrt(dispX[i] * dispX[i] + dispY[i] * dispY[i]);
            if (mag > 1e-6) {
                const double step = std::min(mag, temp);
                doc.nodes[i].x += (dispX[i] / mag) * step;
                doc.nodes[i].y += (dispY[i] / mag) * step;
            }
        }

        temp = std::max(2.0, temp - cool);
    }

    // Center coordinates around (0, 0).
    double avgX = 0.0;
    double avgY = 0.0;
    for (const GraphNode &node : std::as_const(doc.nodes)) {
        avgX += node.x;
        avgY += node.y;
    }
    avgX /= n;
    avgY /= n;
    for (GraphNode &node : doc.nodes) {
        node.x -= avgX;
        node.y -= avgY;
        if (!std::isfinite(node.x))
            node.x = 0.0;
        if (!std::isfinite(node.y))
            node.y = 0.0;
    }
}

QString escapeCypherString(const QString &value) {
    QString out;
    out.reserve(value.size() + 4);
    for (const QChar ch : value) {
        if (ch == QLatin1Char('\\'))
            out += QStringLiteral("\\\\");
        else if (ch == QLatin1Char('\''))
            out += QStringLiteral("\\'");
        else if (ch == QLatin1Char('\n'))
            out += QStringLiteral("\\n");
        else if (ch == QLatin1Char('\r'))
            out += QStringLiteral("\\r");
        else
            out += ch;
    }
    return out;
}

QString formatNebulaVid(const QString &nodeId) {
    const QString trimmed = nodeId.trimmed();
    static const QRegularExpression intRe(QStringLiteral(R"(^-?[0-9]{1,18}$)"));
    if (intRe.match(trimmed).hasMatch())
        return trimmed;
    QString escaped;
    escaped.reserve(trimmed.size() + 4);
    for (const QChar ch : trimmed) {
        if (ch == QLatin1Char('\\'))
            escaped += QStringLiteral("\\\\");
        else if (ch == QLatin1Char('"'))
            escaped += QStringLiteral("\\\"");
        else if (ch == QLatin1Char('\n'))
            escaped += QStringLiteral("\\n");
        else if (ch == QLatin1Char('\r'))
            escaped += QStringLiteral("\\r");
        else
            escaped += ch;
    }
    return QLatin1Char('"') + escaped + QLatin1Char('"');
}

QString xmlSafe(const QString &input) {
    QString out;
    out.reserve(input.size());
    for (const QChar ch : input) {
        const ushort code = ch.unicode();
        if (code == 0x9 || code == 0xA || code == 0xD || (code >= 0x20 && code <= 0xD7FF) ||
            (code >= 0xE000 && code <= 0xFFFD)) {
            out.append(ch);
        } else {
            out.append(QLatin1Char(' '));
        }
    }
    return out;
}

QString svgNum(double v) {
    if (!std::isfinite(v))
        return QStringLiteral("0.0");
    return QString::number(v, 'f', 1);
}

QString pickSvgOption(const QString &candidate, const char *fallback) {
    return candidate.trimmed().isEmpty() ? QString::fromLatin1(fallback) : candidate.trimmed();
}

} // namespace

QString graphLayoutModeKey(GraphLayoutMode mode) {
    switch (mode) {
    case GraphLayoutMode::ForceDirected: return QStringLiteral("force");
    case GraphLayoutMode::Circular: return QStringLiteral("circular");
    case GraphLayoutMode::Hierarchical: return QStringLiteral("hierarchical");
    }
    return QStringLiteral("force");
}

GraphLayoutMode graphLayoutModeFromKey(const QString &key) {
    const QString lower = key.trimmed().toLower();
    if (lower == QLatin1String("circular"))
        return GraphLayoutMode::Circular;
    if (lower == QLatin1String("hierarchical"))
        return GraphLayoutMode::Hierarchical;
    return GraphLayoutMode::ForceDirected;
}

QString graphLayoutModeLabel(GraphLayoutMode mode) {
    switch (mode) {
    case GraphLayoutMode::ForceDirected: return quesail::trText(QStringLiteral("力导向"));
    case GraphLayoutMode::Circular: return quesail::trText(QStringLiteral("环形"));
    case GraphLayoutMode::Hierarchical: return quesail::trText(QStringLiteral("层级"));
    }
    return quesail::trText(QStringLiteral("力导向"));
}

bool supportsGraphWorkbench(DatabaseKind kind) {
    return isGraphDatabase(kind);
}

int GraphDocument::findNodeIndex(const QString &id) const {
    for (int i = 0; i < nodes.size(); ++i) {
        if (nodes[i].id == id)
            return i;
    }
    return -1;
}

int GraphDocument::findEdgeIndex(const QString &id) const {
    for (int i = 0; i < edges.size(); ++i) {
        if (edges[i].id == id)
            return i;
    }
    return -1;
}

QJsonObject GraphDocument::toJson() const {
    QJsonArray nodesArr;
    for (const GraphNode &node : nodes) {
        QJsonArray labelsArr;
        for (const QString &lbl : node.labels)
            labelsArr.append(lbl);
        nodesArr.append(QJsonObject{
            {QStringLiteral("id"), node.id},
            {QStringLiteral("labels"), labelsArr},
            {QStringLiteral("caption"), node.caption},
            {QStringLiteral("degree"), node.degree},
            {QStringLiteral("x"), node.x},
            {QStringLiteral("y"), node.y},
            {QStringLiteral("properties"), QJsonObject::fromVariantMap(node.properties)}
        });
    }
    QJsonArray edgesArr;
    for (const GraphEdge &edge : edges) {
        edgesArr.append(QJsonObject{
            {QStringLiteral("id"), edge.id},
            {QStringLiteral("source"), edge.sourceId},
            {QStringLiteral("target"), edge.targetId},
            {QStringLiteral("type"), edge.type},
            {QStringLiteral("caption"), edge.caption},
            {QStringLiteral("properties"), QJsonObject::fromVariantMap(edge.properties)}
        });
    }
    return QJsonObject{
        {QStringLiteral("nodeCount"), nodes.size()},
        {QStringLiteral("edgeCount"), edges.size()},
        {QStringLiteral("truncated"), truncated},
        {QStringLiteral("labels"), QJsonArray::fromStringList(availableLabels)},
        {QStringLiteral("edgeTypes"), QJsonArray::fromStringList(availableEdgeTypes)},
        {QStringLiteral("nodes"), nodesArr},
        {QStringLiteral("edges"), edgesArr}
    };
}

GraphDocument extractGraphFromQueryResult(const QueryResult &result, DatabaseKind kind) {
    ExtractorState state;
    state.kind = kind;
    state.doc.truncated = result.truncated || result.cellTruncated;

    for (const auto &row : result.rows) {
        for (const QVariant &cell : row)
            state.inspectCell(cell);
    }

    state.finalizeMetadata();
    return std::move(state.doc);
}

void mergeGraphDocuments(GraphDocument &target, const GraphDocument &addition) {
    ExtractorState state;
    state.doc = std::move(target);
    for (int i = 0; i < state.doc.nodes.size(); ++i)
        state.nodeIndexById.insert(state.doc.nodes[i].id, i);
    for (int i = 0; i < state.doc.edges.size(); ++i)
        state.edgeIndexById.insert(state.doc.edges[i].id, i);

    if (addition.truncated)
        state.doc.truncated = true;

    for (const GraphNode &node : addition.nodes)
        state.upsertNode(node.id, node.labels, node.properties, true);
    for (const GraphEdge &edge : addition.edges)
        state.addEdge(edge.id, edge.sourceId, edge.targetId, edge.type, edge.properties);

    state.finalizeMetadata();
    target = std::move(state.doc);
}

void computeGraphLayout(GraphDocument &doc, GraphLayoutMode mode) {
    switch (mode) {
    case GraphLayoutMode::ForceDirected:
        computeForceDirectedLayout(doc);
        break;
    case GraphLayoutMode::Circular:
        computeCircularLayout(doc);
        break;
    case GraphLayoutMode::Hierarchical:
        computeHierarchicalLayout(doc);
        break;
    }
}

QVector<GraphQueryTemplate> graphQueryTemplates(DatabaseKind kind, const QString &database) {
    Q_UNUSED(database);
    if (kind == DatabaseKind::NebulaGraph) {
        return {
            {
                QStringLiteral("sample"),
                quesail::trText(QStringLiteral("节点采样")),
                quesail::trText(QStringLiteral("采样图空间中的点与关系子图（最多 50 条）")),
                QStringLiteral("MATCH (v)-[e]->(m)\nRETURN v, e, m\nLIMIT 50")
            },
            {
                QStringLiteral("paths"),
                quesail::trText(QStringLiteral("路径探索")),
                quesail::trText(QStringLiteral("探索 1 至 2 跳连通路径")),
                QStringLiteral("MATCH p = (a)-[e*1..2]->(b)\nRETURN p\nLIMIT 30")
            },
            {
                QStringLiteral("degree"),
                quesail::trText(QStringLiteral("度中心性 Top 20")),
                quesail::trText(QStringLiteral("统计连通度最高的 Top 20 顶点")),
                QStringLiteral("MATCH (n)-[e]-()\nRETURN n, count(e) AS degree\nORDER BY degree DESC\nLIMIT 20")
            },
            {
                QStringLiteral("schema"),
                quesail::trText(QStringLiteral("Schema 概览")),
                quesail::trText(QStringLiteral("查看当前图空间的所有标签定义")),
                QStringLiteral("SHOW TAGS")
            }
        };
    }

    return {
        {
            QStringLiteral("sample"),
            quesail::trText(QStringLiteral("节点采样")),
            quesail::trText(QStringLiteral("采样节点及邻接关系子图（最多 50 条）")),
            QStringLiteral("MATCH (n)\nOPTIONAL MATCH (n)-[r]->(m)\nRETURN n, r, m\nLIMIT 50")
        },
        {
            QStringLiteral("paths"),
            quesail::trText(QStringLiteral("路径探索")),
            quesail::trText(QStringLiteral("探索 1 至 2 跳连通路径")),
            QStringLiteral("MATCH p = (a)-[r*1..2]-(b)\nRETURN p\nLIMIT 30")
        },
        {
            QStringLiteral("degree"),
            quesail::trText(QStringLiteral("度中心性 Top 20")),
            quesail::trText(QStringLiteral("统计连通度最高的 Top 20 节点")),
            QStringLiteral("MATCH (n)-[r]-()\nRETURN n, count(r) AS degree\nORDER BY degree DESC\nLIMIT 20")
        },
        {
            QStringLiteral("schema"),
            quesail::trText(QStringLiteral("Schema 概览")),
            quesail::trText(QStringLiteral("可视化展示标签与关系类型拓扑")),
            QStringLiteral("CALL db.schema.visualization()")
        }
    };
}

QString buildExpandNeighborsQuery(DatabaseKind kind,
                                  const QString &nodeId,
                                  const QStringList &nodeLabels,
                                  int limit) {
    Q_UNUSED(nodeLabels);
    const int capped = qBound(1, limit, 200);
    const QString trimmed = nodeId.trimmed();
    if (trimmed.isEmpty())
        return QString();

    if (kind == DatabaseKind::NebulaGraph) {
        return QStringLiteral("GO 1 STEPS FROM %1 OVER * BIDIRECT YIELD $^ AS src, edge AS e, $$ AS dst | LIMIT %2")
            .arg(formatNebulaVid(trimmed))
            .arg(capped);
    }

    return QStringLiteral("MATCH (n)-[r]-(m) WHERE elementId(n) = '%1' RETURN n, r, m LIMIT %2")
        .arg(escapeCypherString(trimmed))
        .arg(capped);
}

QString buildShortestPathQuery(DatabaseKind kind,
                               const QString &fromId,
                               const QString &toId,
                               int maxHops) {
    const int hops = qBound(1, maxHops, 8);
    const QString src = fromId.trimmed();
    const QString dst = toId.trimmed();
    if (src.isEmpty() || dst.isEmpty())
        return QString();

    if (kind == DatabaseKind::NebulaGraph) {
        return QStringLiteral("FIND SHORTEST PATH FROM %1 TO %2 OVER * UPTO %3 STEPS YIELD path AS p")
            .arg(formatNebulaVid(src), formatNebulaVid(dst))
            .arg(hops);
    }

    return QStringLiteral(
               "MATCH (a), (b) WHERE elementId(a) = '%1' AND elementId(b) = '%2' "
               "MATCH p = shortestPath((a)-[*..%3]-(b)) RETURN p LIMIT 20")
        .arg(escapeCypherString(src), escapeCypherString(dst))
        .arg(hops);
}

QString formatGraphQuery(DatabaseKind kind, const QString &query) {
    Q_UNUSED(kind);
    const QString trimmed = query.trimmed();
    if (trimmed.isEmpty())
        return QString();

    static const QStringList clauses{
        QStringLiteral("OPTIONAL MATCH"),
        QStringLiteral("DETACH DELETE"),
        QStringLiteral("FIND SHORTEST PATH"),
        QStringLiteral("ORDER BY"),
        QStringLiteral("GROUP BY"),
        QStringLiteral("MATCH"),
        QStringLiteral("WHERE"),
        QStringLiteral("RETURN"),
        QStringLiteral("WITH"),
        QStringLiteral("UNWIND"),
        QStringLiteral("CREATE"),
        QStringLiteral("MERGE"),
        QStringLiteral("DELETE"),
        QStringLiteral("SET"),
        QStringLiteral("REMOVE"),
        QStringLiteral("LIMIT"),
        QStringLiteral("SKIP"),
        QStringLiteral("CALL"),
        QStringLiteral("YIELD"),
        QStringLiteral("GO "),
        QStringLiteral("OVER "),
        QStringLiteral("FETCH "),
        QStringLiteral("LOOKUP ")
    };

    // Tokenize conservatively outside quotes to avoid mutating string literals.
    QString out;
    out.reserve(trimmed.size() + 16);
    bool inSingle = false;
    bool inDouble = false;
    bool inBacktick = false;
    bool escape = false;
    bool lastSpace = false;

    for (int i = 0; i < trimmed.size(); ++i) {
        const QChar ch = trimmed.at(i);
        if (escape) {
            out.append(ch);
            escape = false;
            lastSpace = false;
            continue;
        }
        if ((inSingle || inDouble) && ch == QLatin1Char('\\')) {
            out.append(ch);
            escape = true;
            lastSpace = false;
            continue;
        }
        if (!inDouble && !inBacktick && ch == QLatin1Char('\'')) {
            inSingle = !inSingle;
            out.append(ch);
            lastSpace = false;
            continue;
        }
        if (!inSingle && !inBacktick && ch == QLatin1Char('"')) {
            inDouble = !inDouble;
            out.append(ch);
            lastSpace = false;
            continue;
        }
        if (!inSingle && !inDouble && ch == QLatin1Char('`')) {
            inBacktick = !inBacktick;
            out.append(ch);
            lastSpace = false;
            continue;
        }

        if (!inSingle && !inDouble && !inBacktick) {
            if (ch.isSpace()) {
                if (!lastSpace && !out.isEmpty()) {
                    out.append(QLatin1Char(' '));
                    lastSpace = true;
                }
                continue;
            }
            const QString rest = trimmed.mid(i);
            bool matchedClause = false;
            if (i == 0 || trimmed.at(i - 1).isSpace() || trimmed.at(i - 1) == QLatin1Char('|')) {
                for (const QString &kw : clauses) {
                    if (rest.startsWith(kw, Qt::CaseInsensitive)) {
                        const int afterIdx = i + kw.size();
                        const bool boundary = kw.endsWith(QLatin1Char(' ')) ||
                            afterIdx >= trimmed.size() ||
                            trimmed.at(afterIdx).isSpace() ||
                            trimmed.at(afterIdx) == QLatin1Char('(');
                        if (boundary) {
                            if (!out.isEmpty()) {
                                while (out.endsWith(QLatin1Char(' ')))
                                    out.chop(1);
                                if (!out.endsWith(QLatin1Char('\n')))
                                    out.append(QLatin1Char('\n'));
                            }
                            out.append(kw.trimmed().toUpper());
                            if (kw.endsWith(QLatin1Char(' ')))
                                out.append(QLatin1Char(' '));
                            i += kw.size() - 1;
                            lastSpace = kw.endsWith(QLatin1Char(' '));
                            matchedClause = true;
                            break;
                        }
                    }
                }
            }
            if (matchedClause)
                continue;
        }
        out.append(ch);
        lastSpace = false;
    }
    return out.trimmed();
}

QByteArray renderGraphSvg(const GraphDocument &doc, const GraphSvgOptions &options) {
    const QString bg = pickSvgOption(options.bgColor, "#f8fafc");
    const QString surface = pickSvgOption(options.surfaceColor, "#ffffff");
    const QString border = pickSvgOption(options.borderColor, "#cbd5e1");
    const QString textPrimary = pickSvgOption(options.textPrimary, "#1e293b");
    const QString textSecondary = pickSvgOption(options.textSecondary, "#64748b");
    const QString edgeColor = pickSvgOption(options.edgeColor, "#94a3b8");
    const QString accentColor = pickSvgOption(options.accentColor, "#0e8790");
    const QStringList palette = options.accentPalette.isEmpty()
        ? QStringList{accentColor, QStringLiteral("#2563eb"), QStringLiteral("#d97706"),
                      QStringLiteral("#059669"), QStringLiteral("#7c3aed"), QStringLiteral("#db2777")}
        : options.accentPalette;

    QSet<QString> hiddenSet;
    for (const QString &lbl : options.hiddenLabels)
        hiddenSet.insert(lbl);

    auto nodeVisible = [&](const GraphNode &node) {
        if (hiddenSet.isEmpty())
            return true;
        if (node.labels.isEmpty())
            return !hiddenSet.contains(QStringLiteral("(unlabeled)"));
        for (const QString &lbl : node.labels) {
            if (!hiddenSet.contains(lbl))
                return true;
        }
        return false;
    };

    QVector<const GraphNode *> visibleNodes;
    QHash<QString, const GraphNode *> nodeMap;
    for (const GraphNode &node : doc.nodes) {
        if (nodeVisible(node)) {
            visibleNodes.append(&node);
            nodeMap.insert(node.id, &node);
        }
    }

    const int pad = std::max(24, options.padding);
    double minX = 0.0, maxX = 0.0, minY = 0.0, maxY = 0.0;
    if (!visibleNodes.isEmpty()) {
        minX = maxX = visibleNodes.front()->x;
        minY = maxY = visibleNodes.front()->y;
        for (const GraphNode *node : visibleNodes) {
            minX = std::min(minX, node->x);
            maxX = std::max(maxX, node->x);
            minY = std::min(minY, node->y);
            maxY = std::max(maxY, node->y);
        }
    }

    constexpr double kNodeRadius = 24.0;
    const double width = std::max(320.0, (maxX - minX) + 2.0 * (pad + kNodeRadius + 32.0));
    const double height = std::max(240.0, (maxY - minY) + 2.0 * (pad + kNodeRadius + 24.0));
    const double offsetX = (width - (maxX - minX)) / 2.0 - minX;
    const double offsetY = (height - (maxY - minY)) / 2.0 - minY;

    QByteArray out;
    QXmlStreamWriter xml(&out);
    xml.setAutoFormatting(true);
    xml.setAutoFormattingIndent(2);
    xml.writeStartDocument(QStringLiteral("1.0"));
    xml.writeStartElement(QStringLiteral("svg"));
    xml.writeDefaultNamespace(QStringLiteral("http://www.w3.org/2000/svg"));
    xml.writeAttribute(QStringLiteral("version"), QStringLiteral("1.1"));
    xml.writeAttribute(QStringLiteral("width"), svgNum(width));
    xml.writeAttribute(QStringLiteral("height"), svgNum(height));
    xml.writeAttribute(QStringLiteral("viewBox"),
                       QStringLiteral("0 0 %1 %2").arg(svgNum(width), svgNum(height)));

    // Arrowhead marker definition.
    xml.writeStartElement(QStringLiteral("defs"));
    xml.writeStartElement(QStringLiteral("marker"));
    xml.writeAttribute(QStringLiteral("id"), QStringLiteral("graph-arrow"));
    xml.writeAttribute(QStringLiteral("viewBox"), QStringLiteral("0 0 10 10"));
    xml.writeAttribute(QStringLiteral("refX"), QStringLiteral("9"));
    xml.writeAttribute(QStringLiteral("refY"), QStringLiteral("5"));
    xml.writeAttribute(QStringLiteral("markerWidth"), QStringLiteral("6"));
    xml.writeAttribute(QStringLiteral("markerHeight"), QStringLiteral("6"));
    xml.writeAttribute(QStringLiteral("orient"), QStringLiteral("auto-start-reverse"));
    xml.writeStartElement(QStringLiteral("path"));
    xml.writeAttribute(QStringLiteral("d"), QStringLiteral("M 0 1.5 L 10 5 L 0 8.5 z"));
    xml.writeAttribute(QStringLiteral("fill"), edgeColor);
    xml.writeEndElement();
    xml.writeEndElement();
    xml.writeEndElement();

    xml.writeStartElement(QStringLiteral("rect"));
    xml.writeAttribute(QStringLiteral("x"), QStringLiteral("0"));
    xml.writeAttribute(QStringLiteral("y"), QStringLiteral("0"));
    xml.writeAttribute(QStringLiteral("width"), svgNum(width));
    xml.writeAttribute(QStringLiteral("height"), svgNum(height));
    xml.writeAttribute(QStringLiteral("fill"), bg);
    xml.writeEndElement();

    // Edges.
    for (const GraphEdge &edge : doc.edges) {
        const GraphNode *src = nodeMap.value(edge.sourceId, nullptr);
        const GraphNode *dst = nodeMap.value(edge.targetId, nullptr);
        if (!src || !dst)
            continue;
        const double x1 = src->x + offsetX;
        const double y1 = src->y + offsetY;
        const double x2 = dst->x + offsetX;
        const double y2 = dst->y + offsetY;
        const bool selected = (!options.selectedEdgeId.isEmpty() && edge.id == options.selectedEdgeId);
        const QString stroke = selected ? accentColor : edgeColor;

        if (src == dst) {
            xml.writeStartElement(QStringLiteral("path"));
            xml.writeAttribute(QStringLiteral("d"),
                               QStringLiteral("M %1 %2 C %3 %4, %5 %6, %7 %8")
                                   .arg(svgNum(x1 + kNodeRadius * 0.6), svgNum(y1 - kNodeRadius * 0.8),
                                        svgNum(x1 + 52.0), svgNum(y1 - 66.0),
                                        svgNum(x1 - 52.0), svgNum(y1 - 66.0),
                                        svgNum(x1 - kNodeRadius * 0.6), svgNum(y1 - kNodeRadius * 0.8)));
            xml.writeAttribute(QStringLiteral("fill"), QStringLiteral("none"));
            xml.writeAttribute(QStringLiteral("stroke"), stroke);
            xml.writeAttribute(QStringLiteral("stroke-width"), selected ? QStringLiteral("2.4") : QStringLiteral("1.4"));
            xml.writeAttribute(QStringLiteral("marker-end"), QStringLiteral("url(#graph-arrow)"));
            xml.writeEndElement();
        } else {
            const double dx = x2 - x1;
            const double dy = y2 - y1;
            const double dist = std::sqrt(dx * dx + dy * dy);
            if (dist > 1.0) {
                const double ux = dx / dist;
                const double uy = dy / dist;
                const double sx = x1 + ux * kNodeRadius;
                const double sy = y1 + uy * kNodeRadius;
                const double ex = x2 - ux * (kNodeRadius + 4.0);
                const double ey = y2 - uy * (kNodeRadius + 4.0);
                xml.writeStartElement(QStringLiteral("line"));
                xml.writeAttribute(QStringLiteral("x1"), svgNum(sx));
                xml.writeAttribute(QStringLiteral("y1"), svgNum(sy));
                xml.writeAttribute(QStringLiteral("x2"), svgNum(ex));
                xml.writeAttribute(QStringLiteral("y2"), svgNum(ey));
                xml.writeAttribute(QStringLiteral("stroke"), stroke);
                xml.writeAttribute(QStringLiteral("stroke-width"), selected ? QStringLiteral("2.4") : QStringLiteral("1.4"));
                xml.writeAttribute(QStringLiteral("marker-end"), QStringLiteral("url(#graph-arrow)"));
                xml.writeEndElement();

                if (!edge.caption.isEmpty()) {
                    xml.writeStartElement(QStringLiteral("text"));
                    xml.writeAttribute(QStringLiteral("x"), svgNum((x1 + x2) / 2.0));
                    xml.writeAttribute(QStringLiteral("y"), svgNum((y1 + y2) / 2.0 - 4.0));
                    xml.writeAttribute(QStringLiteral("fill"), textSecondary);
                    xml.writeAttribute(QStringLiteral("font-size"), QStringLiteral("10"));
                    xml.writeAttribute(QStringLiteral("font-family"), QStringLiteral("sans-serif"));
                    xml.writeAttribute(QStringLiteral("text-anchor"), QStringLiteral("middle"));
                    xml.writeCharacters(xmlSafe(edge.caption.left(28)));
                    xml.writeEndElement();
                }
            }
        }
    }

    // Nodes.
    for (const GraphNode *node : visibleNodes) {
        const double cx = node->x + offsetX;
        const double cy = node->y + offsetY;
        const QString primaryLabel = node->labels.isEmpty() ? QString() : node->labels.front();
        const QString nodeAccent = primaryLabel.isEmpty()
            ? accentColor
            : palette.at(static_cast<int>(fnv1aHash(primaryLabel) % static_cast<uint32_t>(palette.size())));
        const bool selected = (!options.selectedNodeId.isEmpty() && node->id == options.selectedNodeId);

        xml.writeStartElement(QStringLiteral("circle"));
        xml.writeAttribute(QStringLiteral("cx"), svgNum(cx));
        xml.writeAttribute(QStringLiteral("cy"), svgNum(cy));
        xml.writeAttribute(QStringLiteral("r"), svgNum(kNodeRadius));
        xml.writeAttribute(QStringLiteral("fill"), surface);
        xml.writeAttribute(QStringLiteral("stroke"), selected ? accentColor : nodeAccent);
        xml.writeAttribute(QStringLiteral("stroke-width"), selected ? QStringLiteral("3.2") : QStringLiteral("2.0"));
        xml.writeEndElement();

        xml.writeStartElement(QStringLiteral("text"));
        xml.writeAttribute(QStringLiteral("x"), svgNum(cx));
        xml.writeAttribute(QStringLiteral("y"), svgNum(cy + 4.0));
        xml.writeAttribute(QStringLiteral("fill"), textPrimary);
        xml.writeAttribute(QStringLiteral("font-size"), QStringLiteral("11"));
        xml.writeAttribute(QStringLiteral("font-weight"), QStringLiteral("600"));
        xml.writeAttribute(QStringLiteral("font-family"), QStringLiteral("sans-serif"));
        xml.writeAttribute(QStringLiteral("text-anchor"), QStringLiteral("middle"));
        xml.writeCharacters(xmlSafe(node->caption.left(14)));
        xml.writeEndElement();

        if (!primaryLabel.isEmpty()) {
            xml.writeStartElement(QStringLiteral("text"));
            xml.writeAttribute(QStringLiteral("x"), svgNum(cx));
            xml.writeAttribute(QStringLiteral("y"), svgNum(cy + kNodeRadius + 14.0));
            xml.writeAttribute(QStringLiteral("fill"), textSecondary);
            xml.writeAttribute(QStringLiteral("font-size"), QStringLiteral("10"));
            xml.writeAttribute(QStringLiteral("font-family"), QStringLiteral("sans-serif"));
            xml.writeAttribute(QStringLiteral("text-anchor"), QStringLiteral("middle"));
            xml.writeCharacters(xmlSafe(primaryLabel.left(24)));
            xml.writeEndElement();
        }
    }

    xml.writeEndElement();
    xml.writeEndDocument();
    return out;
}

} // namespace quesail
