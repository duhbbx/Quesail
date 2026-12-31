// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/semantic_graph_queries.hpp"

#include "quesail/database_storage_usage.hpp"
#include "quesail/object_dependencies.hpp"

#include <QHash>
#include <QJsonArray>
#include <QQueue>
#include <QSet>

#include <algorithm>

namespace quesail {

namespace {

QString edgeKindKey(SemanticEdgeKind kind) {
    if (kind == SemanticEdgeKind::Contains)
        return QStringLiteral("contains");
    if (kind == SemanticEdgeKind::ForeignKey)
        return QStringLiteral("foreign_key");
    if (kind == SemanticEdgeKind::ViewSource)
        return QStringLiteral("view_source");
    if (kind == SemanticEdgeKind::RoutineReference)
        return QStringLiteral("routine_reference");
    if (kind == SemanticEdgeKind::ScriptReference)
        return QStringLiteral("script_reference");
    return QStringLiteral("object_reference");
}

QString sensitivityKey(GovernanceSensitivity level) {
    if (level == GovernanceSensitivity::Critical)
        return QStringLiteral("critical");
    if (level == GovernanceSensitivity::High)
        return QStringLiteral("high");
    if (level == GovernanceSensitivity::Medium)
        return QStringLiteral("medium");
    if (level == GovernanceSensitivity::Low)
        return QStringLiteral("low");
    return QStringLiteral("none");
}

bool isSemanticLinkEdge(SemanticEdgeKind kind) {
    return kind != SemanticEdgeKind::Contains;
}

QString edgeDedupKey(const SemanticEdge &e) {
    return e.fromKey + QChar(0x1e) + e.toKey + QChar(0x1e) +
           QString::number(int(e.kind)) + QChar(0x1e) + e.label;
}

std::optional<SemanticNode> findMatchingSeed(const SemanticGraph &graph,
                                             const QString &profileId,
                                             const QString &database,
                                             const QString &schema,
                                             const CatalogDependencyReference &ref) {
    const QString objName = ref.object.trimmed();
    if (objName.isEmpty())
        return std::nullopt;
    const QString db = ref.database.trimmed().isEmpty() ? database.trimmed() : ref.database.trimmed();
    const QString sch = ref.schema.trimmed().isEmpty() ? schema.trimmed() : ref.schema.trimmed();

    QVector<EntityKind> candidates;
    if (ref.functionCall || ref.procedureCall) {
        candidates.append(EntityKind::Routine);
    } else {
        candidates.append(EntityKind::Table);
        candidates.append(EntityKind::View);
        candidates.append(EntityKind::MaterializedView);
    }

    for (int i = 0; i < int(candidates.size()); ++i) {
        EntityId id;
        id.profileId = profileId;
        id.database = db;
        id.schema = sch;
        id.kind = candidates.at(i);
        id.name = objName;
        if (auto found = graph.findNode(id))
            return found;
        if (!db.isEmpty()) {
            EntityId noDb = id;
            noDb.database.clear();
            if (auto found = graph.findNode(noDb))
                return found;
        }
    }
    return std::nullopt;
}

} // namespace

QJsonObject SemanticRagContext::toJson(const SemanticGraph &graph) const {
    QJsonObject root;
    root.insert(QStringLiteral("graphRevision"), double(graphRevision));
    root.insert(QStringLiteral("truncated"), truncated);
    root.insert(QStringLiteral("seedCount"), int(seedEntities.size()));

    QJsonArray nodesArr;
    for (int i = 0; i < int(contextNodes.size()); ++i) {
        const SemanticNode &n = contextNodes.at(i);
        QJsonObject obj;
        obj.insert(QStringLiteral("key"), n.canonicalKey);
        obj.insert(QStringLiteral("kind"), entityKindKey(n.id.kind));
        obj.insert(QStringLiteral("database"), n.id.database);
        obj.insert(QStringLiteral("schema"), n.id.schema);
        obj.insert(QStringLiteral("name"), n.id.name);
        if (!n.comment.isEmpty())
            obj.insert(QStringLiteral("comment"), n.comment);

        if (n.id.kind == EntityKind::Table ||
            n.id.kind == EntityKind::View ||
            n.id.kind == EntityKind::MaterializedView) {
            const QVector<SemanticNode> cols = graph.findColumns(n.id);
            if (!cols.isEmpty()) {
                QJsonArray colsArr;
                const int colCap = std::min(32, int(cols.size()));
                for (int c = 0; c < colCap; ++c) {
                    const SemanticNode &col = cols.at(c);
                    QJsonObject cObj;
                    cObj.insert(QStringLiteral("name"), col.id.column);
                    cObj.insert(QStringLiteral("type"), col.displayType);
                    cObj.insert(QStringLiteral("nullable"), col.nullable);
                    cObj.insert(QStringLiteral("primaryKey"), col.isPrimaryKey);
                    if (!col.comment.isEmpty())
                        cObj.insert(QStringLiteral("comment"), col.comment);
                    colsArr.append(cObj);
                }
                obj.insert(QStringLiteral("columns"), colsArr);
            }
        }

        if (n.storage.present) {
            QJsonObject st;
            st.insert(QStringLiteral("totalBytes"), double(n.storage.totalBytes));
            st.insert(QStringLiteral("totalLabel"), formatUsageBytes(n.storage.totalBytes));
            if (n.storage.estimatedRows >= 0)
                st.insert(QStringLiteral("estimatedRows"), double(n.storage.estimatedRows));
            obj.insert(QStringLiteral("storage"), st);
        }

        if (n.governance.present) {
            QJsonObject gov;
            gov.insert(QStringLiteral("highestRisk"), sensitivityKey(n.governance.highestRisk));
            gov.insert(QStringLiteral("findingKinds"), QJsonArray::fromStringList(n.governance.findingKinds));
            gov.insert(QStringLiteral("matchedRows"), double(n.governance.matchedRows));
            obj.insert(QStringLiteral("governance"), gov);
        }
        nodesArr.append(obj);
    }
    root.insert(QStringLiteral("nodes"), nodesArr);

    QJsonArray edgesArr;
    for (int i = 0; i < int(contextEdges.size()); ++i) {
        const SemanticEdge &e = contextEdges.at(i);
        QJsonObject eObj;
        eObj.insert(QStringLiteral("from"), e.fromKey);
        eObj.insert(QStringLiteral("to"), e.toKey);
        eObj.insert(QStringLiteral("kind"), edgeKindKey(e.kind));
        if (!e.label.isEmpty())
            eObj.insert(QStringLiteral("label"), e.label);
        edgesArr.append(eObj);
    }
    root.insert(QStringLiteral("edges"), edgesArr);
    return root;
}

SemanticImpactReport computeSemanticDropImpact(const SemanticGraph &graph,
                                                 const EntityId &target,
                                                 int maxDepth,
                                                 int maxNodes) {
    graph.recordImpactQuery();
    SemanticImpactReport report;
    if (const auto targetNode = graph.findNode(target)) {
        report.targetStorage = targetNode->storage;
        report.targetGovernance = targetNode->governance;
    }
    if (target.kind == EntityKind::Column &&
        (!report.targetStorage.present || !report.targetGovernance.present)) {
        EntityId parentId = target;
        parentId.column.clear();
        EntityKind parentKinds[] = {
            EntityKind::Table,
            EntityKind::View,
            EntityKind::MaterializedView,
        };
        for (int i = 0; i < 3; ++i) {
            parentId.kind = parentKinds[i];
            if (const auto pNode = graph.findNode(parentId)) {
                if (!report.targetStorage.present && pNode->storage.present)
                    report.targetStorage = pNode->storage;
                if (!report.targetGovernance.present && pNode->governance.present)
                    report.targetGovernance = pNode->governance;
                break;
            }
        }
    }

    const ImpactSubgraph sub = graph.collectImpactSubgraph(target, maxDepth, maxNodes);
    report.graphRevision = sub.graphRevision;
    report.truncated = sub.truncated;

    const QString targetKey = target.canonicalKey();
    QHash<QString, SemanticNode> nodeMap;
    nodeMap.reserve(int(sub.nodes.size()));
    for (int i = 0; i < int(sub.nodes.size()); ++i)
        nodeMap.insert(sub.nodes.at(i).canonicalKey, sub.nodes.at(i));

    QHash<QString, QVector<SemanticEdge>> incoming;
    for (int i = 0; i < int(sub.edges.size()); ++i) {
        const SemanticEdge &e = sub.edges.at(i);
        incoming[e.toKey].append(e);
    }

    QQueue<QString> queue;
    QHash<QString, int> depths;
    QHash<QString, SemanticEdge> viaEdge;

    depths.insert(targetKey, 0);
    queue.enqueue(targetKey);
    if (target.kind == EntityKind::Table ||
        target.kind == EntityKind::View ||
        target.kind == EntityKind::MaterializedView) {
        const QVector<SemanticNode> cols = graph.findColumns(target);
        for (int i = 0; i < int(cols.size()); ++i) {
            const QString ck = cols.at(i).canonicalKey;
            if (!depths.contains(ck)) {
                depths.insert(ck, 0);
                queue.enqueue(ck);
            }
        }
    }

    while (!queue.isEmpty()) {
        const QString curKey = queue.dequeue();
        const int curDepth = depths.value(curKey);
        const auto curNodeIt = nodeMap.constFind(curKey);
        const bool curIsDependentCol = (curKey != targetKey &&
                                        curNodeIt != nodeMap.constEnd() &&
                                        curNodeIt.value().id.kind == EntityKind::Column);
        const auto inIt = incoming.constFind(curKey);
        if (inIt == incoming.constEnd())
            continue;
        const auto &inEdges = inIt.value();
        for (int i = 0; i < int(inEdges.size()); ++i) {
            const SemanticEdge &e = inEdges.at(i);
            if (e.kind == SemanticEdgeKind::Contains) {
                if (!curIsDependentCol)
                    continue;
                if (!depths.contains(e.fromKey)) {
                    SemanticEdge lifted = viaEdge.value(curKey);
                    lifted.fromKey = e.fromKey;
                    lifted.toKey = curKey;
                    if (lifted.label.isEmpty() && curNodeIt != nodeMap.constEnd())
                        lifted.label = curNodeIt.value().id.column;
                    depths.insert(e.fromKey, curDepth);
                    viaEdge.insert(e.fromKey, lifted);
                    queue.enqueue(e.fromKey);
                }
                continue;
            }
            if (!depths.contains(e.fromKey)) {
                depths.insert(e.fromKey, curDepth + 1);
                viaEdge.insert(e.fromKey, e);
                queue.enqueue(e.fromKey);
            }
        }
    }

    QSet<QString> presentRelKeys;
    for (auto it = depths.constBegin(); it != depths.constEnd(); ++it) {
        if (it.value() <= 0)
            continue;
        const auto nIt = nodeMap.constFind(it.key());
        if (nIt == nodeMap.constEnd())
            continue;
        const EntityId &id = nIt.value().id;
        if (id.kind == EntityKind::Table || id.kind == EntityKind::View ||
            id.kind == EntityKind::MaterializedView) {
            presentRelKeys.insert(id.profileId.trimmed() + QChar(0x1f) +
                                  id.database.trimmed().toLower() + QChar(0x1f) +
                                  id.schema.trimmed().toLower() + QChar(0x1f) +
                                  id.name.trimmed().toLower());
        }
    }

    for (auto it = depths.constBegin(); it != depths.constEnd(); ++it) {
        if (it.key() == targetKey || it.value() <= 0)
            continue;
        const auto nIt = nodeMap.constFind(it.key());
        if (nIt == nodeMap.constEnd())
            continue;
        const SemanticEdge edge = viaEdge.value(it.key());
        SemanticImpactEntry entry;
        entry.entity = nIt.value().id;
        entry.relationKind = edge.kind;
        entry.depth = it.value();
        entry.label = edge.label;

        bool skipCountForOwnedColumn = false;
        if (entry.entity.kind == EntityKind::Column) {
            const QString ownerKey = entry.entity.profileId.trimmed() + QChar(0x1f) +
                                     entry.entity.database.trimmed().toLower() + QChar(0x1f) +
                                     entry.entity.schema.trimmed().toLower() + QChar(0x1f) +
                                     entry.entity.name.trimmed().toLower();
            skipCountForOwnedColumn = presentRelKeys.contains(ownerKey);
        }

        if (!skipCountForOwnedColumn) {
            if (entry.relationKind == SemanticEdgeKind::ForeignKey)
                ++report.foreignKeyCount;
            else if (entry.relationKind == SemanticEdgeKind::ScriptReference || entry.entity.kind == EntityKind::Script)
                ++report.scriptCount;
            else if (entry.entity.kind == EntityKind::View || entry.entity.kind == EntityKind::MaterializedView)
                ++report.viewCount;
            else if (entry.entity.kind == EntityKind::Routine || entry.entity.kind == EntityKind::Trigger)
                ++report.routineCount;
        }

        report.affected.append(std::move(entry));
    }

    std::sort(report.affected.begin(), report.affected.end(),
              [](const SemanticImpactEntry &a, const SemanticImpactEntry &b) {
                  if (a.depth != b.depth)
                      return a.depth < b.depth;
                  if (int(a.entity.kind) != int(b.entity.kind))
                      return int(a.entity.kind) < int(b.entity.kind);
                  return a.entity.name.compare(b.entity.name, Qt::CaseInsensitive) < 0;
              });
    return report;
}

SemanticRagContext buildSemanticRagContextForSql(const SemanticGraph &graph,
                                                 const QString &profileId,
                                                 DatabaseKind driver,
                                                 const QString &database,
                                                 const QString &schema,
                                                 const QString &sql,
                                                 int maxHops,
                                                 int maxNodes) {
    graph.recordRagQuery();
    SemanticRagContext ctx;
    ctx.graphRevision = graph.revision();
    const QString pid = profileId.trimmed();
    if (pid.isEmpty() || sql.trimmed().isEmpty() || maxNodes <= 0)
        return ctx;

    const auto refs = extractCatalogDependencyReferences(sql, driver, schema);
    QQueue<QPair<EntityId, int>> queue;
    QSet<QString> visitedNodes;
    QSet<QString> visitedEdges;

    for (int i = 0; i < int(refs.size()); ++i) {
        const auto seed = findMatchingSeed(graph, pid, database, schema, refs.at(i));
        if (!seed.has_value() || visitedNodes.contains(seed->canonicalKey))
            continue;
        if (int(ctx.contextNodes.size()) >= maxNodes) {
            ctx.truncated = true;
            return ctx;
        }
        visitedNodes.insert(seed->canonicalKey);
        ctx.seedEntities.append(seed->id);
        ctx.contextNodes.append(*seed);
        queue.enqueue(qMakePair(seed->id, 0));
    }

    while (!queue.isEmpty()) {
        const auto cur = queue.dequeue();
        if (cur.second >= maxHops)
            continue;

        auto expandEdges = [&](const QVector<SemanticEdge> &edges, bool followOutgoing) {
            for (int i = 0; i < int(edges.size()); ++i) {
                const SemanticEdge &e = edges.at(i);
                if (!isSemanticLinkEdge(e.kind))
                    continue;
                const QString dKey = edgeDedupKey(e);
                if (!visitedEdges.contains(dKey)) {
                    visitedEdges.insert(dKey);
                    ctx.contextEdges.append(e);
                }
                const QString nextKey = followOutgoing ? e.toKey : e.fromKey;
                if (visitedNodes.contains(nextKey))
                    continue;
                if (int(ctx.contextNodes.size()) >= maxNodes) {
                    ctx.truncated = true;
                    return;
                }
                const auto nextNode = graph.findByKey(nextKey);
                if (!nextNode.has_value())
                    continue;
                visitedNodes.insert(nextKey);
                ctx.contextNodes.append(*nextNode);
                queue.enqueue(qMakePair(nextNode->id, cur.second + 1));
            }
        };

        expandEdges(graph.outgoingEdges(cur.first), true);
        if (ctx.truncated)
            break;
        expandEdges(graph.incomingEdges(cur.first), false);
        if (ctx.truncated)
            break;
    }

    return ctx;
}

} // namespace quesail
