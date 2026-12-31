// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/semantic_graph.hpp"

#include "quesail/column_lineage.hpp"
#include "quesail/metadata_cache.hpp"
#include "quesail/object_dependencies.hpp"
#include "quesail/pii_compliance_scanner.hpp"

#include <QQueue>
#include <QReadLocker>
#include <QSet>
#include <QWriteLocker>

#include <algorithm>

namespace quesail {

namespace {

bool isLayerDependencyEdge(SemanticEdgeKind kind) {
    return kind == SemanticEdgeKind::ForeignKey ||
           kind == SemanticEdgeKind::ViewSource ||
           kind == SemanticEdgeKind::RoutineReference ||
           kind == SemanticEdgeKind::ScriptReference ||
           kind == SemanticEdgeKind::ObjectReference;
}

GovernanceSensitivity toSensitivity(ComplianceRiskLevel risk) {
    if (risk == ComplianceRiskLevel::Critical)
        return GovernanceSensitivity::Critical;
    if (risk == ComplianceRiskLevel::High)
        return GovernanceSensitivity::High;
    if (risk == ComplianceRiskLevel::Medium)
        return GovernanceSensitivity::Medium;
    return GovernanceSensitivity::Low;
}

void mergeGovernance(SemanticNode &node,
                     GovernanceSensitivity risk,
                     const QString &kindKey,
                     qint64 matchedRows,
                     const QString &scannedAtIso) {
    node.governance.present = true;
    if (int(risk) > int(node.governance.highestRisk))
        node.governance.highestRisk = risk;
    if (!kindKey.isEmpty() && !node.governance.findingKinds.contains(kindKey))
        node.governance.findingKinds.append(kindKey);
    node.governance.matchedRows = std::max<qint64>(0, node.governance.matchedRows) + std::max<qint64>(0, matchedRows);
    if (!scannedAtIso.isEmpty())
        node.governance.scannedAtIso = scannedAtIso;
}

QString stripIdentQuotes(QString part) {
    part = part.trimmed();
    if (part.size() >= 2) {
        const QChar first = part.at(0);
        const QChar last = part.at(part.size() - 1);
        if ((first == QLatin1Char('"') && last == QLatin1Char('"')) ||
            (first == QLatin1Char('`') && last == QLatin1Char('`')) ||
            (first == QLatin1Char('[') && last == QLatin1Char(']'))) {
            part = part.mid(1, part.size() - 2).trimmed();
        }
    }
    return part;
}

void splitQualifiedTable(const QString &raw,
                         const QString &defaultDb,
                         const QString &defaultSchema,
                         QString *dbOut,
                         QString *schemaOut,
                         QString *tableOut) {
    const QStringList rawParts = raw.split(QLatin1Char('.'), Qt::SkipEmptyParts);
    QStringList parts;
    parts.reserve(int(rawParts.size()));
    for (int i = 0; i < int(rawParts.size()); ++i) {
        const QString clean = stripIdentQuotes(rawParts.at(i));
        if (!clean.isEmpty())
            parts.append(clean);
    }
    if (parts.size() >= 3) {
        *dbOut = parts.at(parts.size() - 3);
        *schemaOut = parts.at(parts.size() - 2);
        *tableOut = parts.at(parts.size() - 1);
    } else if (parts.size() == 2) {
        *dbOut = defaultDb;
        *schemaOut = parts.at(0);
        *tableOut = parts.at(1);
    } else if (parts.size() == 1) {
        *dbOut = defaultDb;
        *schemaOut = defaultSchema;
        *tableOut = parts.at(0);
    } else {
        *dbOut = defaultDb;
        *schemaOut = defaultSchema;
        *tableOut = QString{};
    }
}

EntityId resolveExistingRelationId(const QHash<QString, SemanticNode> &nodes,
                                   const QString &profileId,
                                   const QString &database,
                                   const QString &schema,
                                   const QString &name) {
    const EntityKind candidates[] = {
        EntityKind::View,
        EntityKind::MaterializedView,
        EntityKind::Table,
    };
    for (int i = 0; i < 3; ++i) {
        EntityId id;
        id.profileId = profileId;
        id.database = database;
        id.schema = schema;
        id.kind = candidates[i];
        id.name = name;
        if (nodes.contains(id.canonicalKey()))
            return id;
    }
    EntityId fallback;
    fallback.profileId = profileId;
    fallback.database = database;
    fallback.schema = schema;
    fallback.kind = EntityKind::Table;
    fallback.name = name;
    return fallback;
}

QSet<QString> extractSqlIdentifierTokens(const QString &sql) {
    QSet<QString> tokens;
    const int maxLen = std::min(int(sql.size()), 256 * 1024);
    int i = 0;
    auto isIdentStart = [](QChar ch) {
        return ch.isLetter() || ch == QLatin1Char('_');
    };
    auto isIdentChar = [](QChar ch) {
        return ch.isLetterOrNumber() || ch == QLatin1Char('_') || ch == QLatin1Char('$');
    };
    while (i < maxLen) {
        const QChar ch = sql.at(i);
        if (ch == QLatin1Char('-') && i + 1 < maxLen && sql.at(i + 1) == QLatin1Char('-')) {
            i += 2;
            while (i < maxLen && sql.at(i) != QLatin1Char('\n'))
                ++i;
            continue;
        }
        if (ch == QLatin1Char('/') && i + 1 < maxLen && sql.at(i + 1) == QLatin1Char('*')) {
            i += 2;
            while (i + 1 < maxLen && !(sql.at(i) == QLatin1Char('*') && sql.at(i + 1) == QLatin1Char('/')))
                ++i;
            i += 2;
            continue;
        }
        if (ch == QLatin1Char('\'')) {
            ++i;
            while (i < maxLen) {
                if (sql.at(i) == QLatin1Char('\'')) {
                    if (i + 1 < maxLen && sql.at(i + 1) == QLatin1Char('\'')) {
                        i += 2;
                        continue;
                    }
                    ++i;
                    break;
                }
                ++i;
            }
            continue;
        }
        if (ch == QLatin1Char('"') || ch == QLatin1Char('`') || ch == QLatin1Char('[')) {
            const QChar close = (ch == QLatin1Char('[')) ? QLatin1Char(']') : ch;
            const int start = ++i;
            while (i < maxLen && sql.at(i) != close)
                ++i;
            if (i > start)
                tokens.insert(sql.mid(start, i - start).trimmed().toLower());
            ++i;
            continue;
        }
        if (isIdentStart(ch)) {
            const int start = i++;
            while (i < maxLen && isIdentChar(sql.at(i)))
                ++i;
            const QString word = sql.mid(start, i - start).toLower();
            if (word.size() >= 1)
                tokens.insert(word);
            continue;
        }
        ++i;
    }

    static const QSet<QString> kStructuralKeywords{
        QStringLiteral("select"), QStringLiteral("from"), QStringLiteral("where"),
        QStringLiteral("join"), QStringLiteral("inner"), QStringLiteral("left"),
        QStringLiteral("right"), QStringLiteral("outer"), QStringLiteral("full"),
        QStringLiteral("cross"), QStringLiteral("on"), QStringLiteral("and"),
        QStringLiteral("or"), QStringLiteral("as"), QStringLiteral("union"),
        QStringLiteral("all"), QStringLiteral("distinct"), QStringLiteral("having"),
        QStringLiteral("limit"), QStringLiteral("offset"), QStringLiteral("into"),
        QStringLiteral("values"), QStringLiteral("update"), QStringLiteral("delete"),
        QStringLiteral("insert"), QStringLiteral("create"), QStringLiteral("alter"),
        QStringLiteral("drop"), QStringLiteral("begin"), QStringLiteral("end"),
        QStringLiteral("null"), QStringLiteral("true"), QStringLiteral("false"),
    };
    for (auto it = kStructuralKeywords.constBegin(); it != kStructuralKeywords.constEnd(); ++it)
        tokens.remove(*it);
    return tokens;
}

EntityId mapDependencyObject(const QString &profileId, const CatalogDependencyObject &obj) {
    EntityId id;
    id.profileId = profileId;
    id.database = obj.database.trimmed();
    id.schema = obj.schema.trimmed();
    EntityKind k = entityKindFromMetadataString(obj.kind);
    if (k == EntityKind::Unknown)
        k = EntityKind::Table;
    id.kind = k;
    id.name = obj.object.trimmed();
    return id;
}

} // namespace

quint64 SemanticGraph::ingestCatalogDependencies(const QString &profileId,
                                                 DatabaseKind driver,
                                                 const CatalogDependencyResult &deps,
                                                 const QString &sourceScopeKey) {
    const QString pid = profileId.trimmed();
    if (pid.isEmpty())
        return revision();

    QWriteLocker locker(&lock_);
    const QString scope = sourceScopeKey.trimmed().isEmpty()
                              ? QStringLiteral("deps:") + pid
                              : sourceScopeKey.trimmed();
    removeEdgeScopeLocked(scope);
    ++revision_;

    for (int i = 0; i < int(deps.edges.size()); ++i) {
        const CatalogDependencyEdge &edge = deps.edges.at(i);
        const EntityId depId = mapDependencyObject(pid, edge.dependent);
        const EntityId refId = mapDependencyObject(pid, edge.referenced);
        if (!depId.isValid() || !refId.isValid())
            continue;

        SemanticEdgeKind edgeKind = SemanticEdgeKind::ObjectReference;
        if (depId.kind == EntityKind::View || depId.kind == EntityKind::MaterializedView)
            edgeKind = SemanticEdgeKind::ViewSource;
        else if (depId.kind == EntityKind::Routine || depId.kind == EntityKind::Trigger)
            edgeKind = SemanticEdgeKind::RoutineReference;

        ensurePlaceholderLocked(depId, driver, revision_);
        ensurePlaceholderLocked(refId, driver, revision_);
        addEdgeLocked(depId.canonicalKey(), refId.canonicalKey(), edgeKind, edge.dependent.detail, scope);
    }
    return revision_;
}

quint64 SemanticGraph::ingestViewLineage(const QString &profileId,
                                         DatabaseKind driver,
                                         const QString &database,
                                         const QString &schema,
                                         const QString &viewName,
                                         const QString &viewSql) {
    const QString pid = profileId.trimmed();
    const QString vName = viewName.trimmed();
    if (pid.isEmpty() || vName.isEmpty() || viewSql.trimmed().isEmpty())
        return revision();

    // Run SQL lineage analysis outside the graph lock.
    const ColumnLineageGraph lg = analyzeColumnLineage(viewSql, driver);
    QHash<QString, ColumnLineageNode> nodeById;
    nodeById.reserve(int(lg.nodes.size()));
    for (int i = 0; i < int(lg.nodes.size()); ++i)
        nodeById.insert(lg.nodes.at(i).id, lg.nodes.at(i));

    struct ReverseEdge {
        QString fromId;
        QString transform;
    };
    QHash<QString, QVector<ReverseEdge>> reverseAdj;
    for (int i = 0; i < int(lg.edges.size()); ++i) {
        const ColumnLineageEdge &e = lg.edges.at(i);
        reverseAdj[e.toNodeId].append(ReverseEdge{e.fromNodeId, e.transform});
    }

    struct ResolvedLink {
        QString outCol;
        QString srcDb;
        QString srcSchema;
        QString srcTable;
        QString srcCol;
        QString transform;
    };
    QVector<ResolvedLink> links;
    const QString dbClean = database.trimmed();
    const QString schClean = schema.trimmed();

    for (int i = 0; i < int(lg.nodes.size()); ++i) {
        const ColumnLineageNode &outNode = lg.nodes.at(i);
        if (outNode.kind != LineageNodeKind::Output)
            continue;
        const QString outCol = outNode.columnName.trimmed();
        if (outCol.isEmpty() || outCol == QLatin1String("*"))
            continue;

        struct Step {
            QString id;
            QString transform;
            int depth = 0;
        };
        QQueue<Step> queue;
        QSet<QString> visited;
        visited.insert(outNode.id);
        queue.enqueue(Step{outNode.id, QStringLiteral("direct"), 0});

        while (!queue.isEmpty()) {
            const Step cur = queue.dequeue();
            if (cur.depth >= 64)
                continue;
            const auto adjIt = reverseAdj.constFind(cur.id);
            if (adjIt == reverseAdj.constEnd())
                continue;
            const auto &revList = adjIt.value();
            for (int r = 0; r < int(revList.size()); ++r) {
                const ReverseEdge &re = revList.at(r);
                if (visited.contains(re.fromId))
                    continue;
                visited.insert(re.fromId);
                const auto srcIt = nodeById.constFind(re.fromId);
                if (srcIt == nodeById.constEnd())
                    continue;
                const ColumnLineageNode &srcNode = srcIt.value();
                const QString tx = (!re.transform.isEmpty() && re.transform != QLatin1String("direct"))
                                       ? re.transform
                                       : cur.transform;
                if (srcNode.kind == LineageNodeKind::SourceTable) {
                    const QString srcCol = srcNode.columnName.trimmed();
                    if (srcNode.tableOrScope.trimmed().isEmpty() || srcCol.isEmpty())
                        continue;
                    QString srcDb;
                    QString srcSchema;
                    QString srcTable;
                    splitQualifiedTable(srcNode.tableOrScope, dbClean, schClean,
                                        &srcDb, &srcSchema, &srcTable);
                    if (!srcTable.isEmpty())
                        links.append(ResolvedLink{outCol, srcDb, srcSchema, srcTable, srcCol, tx});
                } else {
                    queue.enqueue(Step{re.fromId, tx, cur.depth + 1});
                }
            }
        }
    }

    QWriteLocker locker(&lock_);
    EntityId viewId;
    viewId.profileId = pid;
    viewId.database = dbClean;
    viewId.schema = schClean;
    viewId.kind = EntityKind::View;
    viewId.name = vName;

    EntityId matViewId = viewId;
    matViewId.kind = EntityKind::MaterializedView;
    if (nodes_.contains(matViewId.canonicalKey()) && !nodes_.contains(viewId.canonicalKey()))
        viewId = matViewId;

    const QString viewKey = viewId.canonicalKey();
    const QString scopeKey = QStringLiteral("view-lineage:") + viewKey;
    removeEdgeScopeLocked(scopeKey);
    ++revision_;

    ensurePlaceholderLocked(viewId, driver, revision_);

    for (int i = 0; i < int(links.size()); ++i) {
        const ResolvedLink &lk = links.at(i);
        const EntityId srcRelId = resolveExistingRelationId(nodes_, pid, lk.srcDb, lk.srcSchema, lk.srcTable);
        ensurePlaceholderLocked(srcRelId, driver, revision_);
        addEdgeLocked(viewKey, srcRelId.canonicalKey(), SemanticEdgeKind::ViewSource, {}, scopeKey);

        EntityId viewColId;
        viewColId.profileId = pid;
        viewColId.database = dbClean;
        viewColId.schema = schClean;
        viewColId.kind = EntityKind::Column;
        viewColId.name = vName;
        viewColId.column = lk.outCol;
        ensurePlaceholderLocked(viewColId, driver, revision_);
        addEdgeLocked(viewKey, viewColId.canonicalKey(), SemanticEdgeKind::Contains, {}, scopeKey);

        EntityId srcColId;
        srcColId.profileId = pid;
        srcColId.database = lk.srcDb;
        srcColId.schema = lk.srcSchema;
        srcColId.kind = EntityKind::Column;
        srcColId.name = lk.srcTable;
        srcColId.column = lk.srcCol;
        ensurePlaceholderLocked(srcColId, driver, revision_);
        addEdgeLocked(viewColId.canonicalKey(),
                      srcColId.canonicalKey(),
                      SemanticEdgeKind::ViewSource,
                      lk.transform,
                      scopeKey);
    }

    return revision_;
}

quint64 SemanticGraph::ingestSnapshotViewLineage(const MetadataSnapshot &snapshot) {
    if (snapshot.profileId.trimmed().isEmpty())
        return revision();
    for (int i = 0; i < int(snapshot.objects.size()); ++i) {
        const MetadataObject &obj = snapshot.objects.at(i);
        const EntityKind kind = entityKindFromMetadataString(obj.kind);
        if (kind != EntityKind::View && kind != EntityKind::MaterializedView)
            continue;
        if (obj.definition.trimmed().isEmpty())
            continue;
        const QString db = obj.database.trimmed().isEmpty() ? snapshot.database.trimmed() : obj.database.trimmed();
        const QString sch = obj.schema.trimmed().isEmpty() ? snapshot.schema.trimmed() : obj.schema.trimmed();
        ingestViewLineage(snapshot.profileId, snapshot.driver, db, sch, obj.name, obj.definition);
    }
    return revision();
}

quint64 SemanticGraph::ingestSnapshotRoutineReferences(const MetadataSnapshot &snapshot) {
    const QString pid = snapshot.profileId.trimmed();
    if (pid.isEmpty())
        return revision();

    struct PendingRoutine {
        EntityId id;
        QVector<CatalogDependencyReference> refs;
        QString db;
        QString sch;
    };
    QVector<PendingRoutine> pending;
    for (int i = 0; i < int(snapshot.objects.size()); ++i) {
        const MetadataObject &obj = snapshot.objects.at(i);
        const EntityKind kind = entityKindFromMetadataString(obj.kind);
        if (kind != EntityKind::Routine && kind != EntityKind::Trigger)
            continue;
        if (obj.definition.trimmed().isEmpty())
            continue;
        const QString db = obj.database.trimmed().isEmpty() ? snapshot.database.trimmed() : obj.database.trimmed();
        const QString sch = obj.schema.trimmed().isEmpty() ? snapshot.schema.trimmed() : obj.schema.trimmed();
        EntityId id;
        id.profileId = pid;
        id.database = db;
        id.schema = sch;
        id.kind = kind;
        id.name = obj.name.trimmed();
        if (!id.isValid())
            continue;
        PendingRoutine pr;
        pr.id = std::move(id);
        pr.refs = extractCatalogDependencyReferences(obj.definition, snapshot.driver, sch);
        pr.db = db;
        pr.sch = sch;
        pending.append(std::move(pr));
    }

    if (pending.isEmpty())
        return revision();

    QWriteLocker locker(&lock_);
    bool changed = false;
    const quint64 nextRev = revision_ + 1;
    for (int i = 0; i < int(pending.size()); ++i) {
        const PendingRoutine &pr = pending.at(i);
        const QString srcKey = pr.id.canonicalKey();
        const QString scopeKey = QStringLiteral("routine-refs:") + srcKey;
        removeEdgeScopeLocked(scopeKey);
        ensurePlaceholderLocked(pr.id, snapshot.driver, nextRev);
        changed = true;

        for (int r = 0; r < int(pr.refs.size()); ++r) {
            const CatalogDependencyReference &ref = pr.refs.at(r);
            const QString objName = ref.object.trimmed();
            if (objName.isEmpty())
                continue;
            const QString targetDb = ref.database.trimmed().isEmpty() ? pr.db : ref.database.trimmed();
            const QString targetSch = ref.schema.trimmed().isEmpty() ? pr.sch : ref.schema.trimmed();
            EntityId targetId;
            if (ref.functionCall || ref.procedureCall) {
                targetId.profileId = pid;
                targetId.database = targetDb;
                targetId.schema = targetSch;
                targetId.kind = EntityKind::Routine;
                targetId.name = objName;
            } else {
                targetId = resolveExistingRelationId(nodes_, pid, targetDb, targetSch, objName);
            }
            if (!targetId.isValid() || targetId.canonicalKey() == srcKey)
                continue;
            ensurePlaceholderLocked(targetId, snapshot.driver, nextRev);
            addEdgeLocked(srcKey, targetId.canonicalKey(), SemanticEdgeKind::RoutineReference, {}, scopeKey);
        }
    }
    if (changed)
        ++revision_;
    return revision_;
}

quint64 SemanticGraph::ingestObjectDefinition(const QString &profileId,
                                              DatabaseKind driver,
                                              const QString &database,
                                              const QString &schema,
                                              EntityKind kind,
                                              const QString &name,
                                              const QString &sql) {
    const QString pid = profileId.trimmed();
    const QString objName = name.trimmed();
    if (pid.isEmpty() || objName.isEmpty() || sql.trimmed().isEmpty())
        return revision();
    if (kind == EntityKind::View || kind == EntityKind::MaterializedView)
        return ingestViewLineage(pid, driver, database, schema, objName, sql);
    if (kind != EntityKind::Routine && kind != EntityKind::Trigger)
        return revision();

    const QString db = database.trimmed();
    const QString sch = schema.trimmed();
    const auto refs = extractCatalogDependencyReferences(sql, driver, sch);
    EntityId srcId;
    srcId.profileId = pid;
    srcId.database = db;
    srcId.schema = sch;
    srcId.kind = kind;
    srcId.name = objName;
    if (!srcId.isValid())
        return revision();

    QWriteLocker locker(&lock_);
    const QString srcKey = srcId.canonicalKey();
    const QString scopeKey = QStringLiteral("routine-refs:") + srcKey;
    removeEdgeScopeLocked(scopeKey);
    ++revision_;
    ensurePlaceholderLocked(srcId, driver, revision_);
    for (int r = 0; r < int(refs.size()); ++r) {
        const CatalogDependencyReference &ref = refs.at(r);
        const QString refName = ref.object.trimmed();
        if (refName.isEmpty())
            continue;
        const QString targetDb = ref.database.trimmed().isEmpty() ? db : ref.database.trimmed();
        const QString targetSch = ref.schema.trimmed().isEmpty() ? sch : ref.schema.trimmed();
        EntityId targetId;
        if (ref.functionCall || ref.procedureCall) {
            targetId.profileId = pid;
            targetId.database = targetDb;
            targetId.schema = targetSch;
            targetId.kind = EntityKind::Routine;
            targetId.name = refName;
        } else {
            targetId = resolveExistingRelationId(nodes_, pid, targetDb, targetSch, refName);
        }
        if (!targetId.isValid() || targetId.canonicalKey() == srcKey)
            continue;
        ensurePlaceholderLocked(targetId, driver, revision_);
        addEdgeLocked(srcKey, targetId.canonicalKey(), SemanticEdgeKind::RoutineReference, {}, scopeKey);
    }
    return revision_;
}

quint64 SemanticGraph::attachComplianceReport(const QString &profileId,
                                              const ComplianceScanReport &report) {
    const QString pid = profileId.trimmed();
    if (pid.isEmpty())
        return revision();

    QWriteLocker locker(&lock_);
    bool attachedAny = false;
    const quint64 nextRev = revision_ + 1;

    for (int i = 0; i < int(report.findings.size()); ++i) {
        const ComplianceFinding &f = report.findings.at(i);
        if (f.table.trimmed().isEmpty())
            continue;
        const QString sch = f.schema.trimmed().isEmpty() ? report.schema.trimmed() : f.schema.trimmed();
        const QString db = report.database.trimmed();
        const GovernanceSensitivity risk = toSensitivity(f.risk);
        const QString kindKey = complianceFindingKindKey(f.kind);

        EntityId tableId;
        tableId.profileId = pid;
        tableId.database = db;
        tableId.schema = sch;
        tableId.kind = EntityKind::Table;
        tableId.name = f.table.trimmed();

        QString tableKey = tableId.canonicalKey();
        if (!nodes_.contains(tableKey) && !db.isEmpty()) {
            EntityId fallback = tableId;
            fallback.database.clear();
            if (nodes_.contains(fallback.canonicalKey())) {
                tableId = fallback;
                tableKey = fallback.canonicalKey();
            }
        }
        ensurePlaceholderLocked(tableId, DatabaseKind::Unknown, nextRev);
        mergeGovernance(nodes_[tableKey], risk, kindKey, f.matchedRows, report.generatedAtIso);
        attachedAny = true;

        if (!f.column.trimmed().isEmpty()) {
            EntityId colId = tableId;
            colId.kind = EntityKind::Column;
            colId.column = f.column.trimmed();
            const QString colKey = colId.canonicalKey();
            ensurePlaceholderLocked(colId, DatabaseKind::Unknown, nextRev);
            mergeGovernance(nodes_[colKey], risk, kindKey, f.matchedRows, report.generatedAtIso);
        }
    }

    if (attachedAny)
        ++revision_;
    return revision_;
}

quint64 SemanticGraph::ingestSqlScript(const QString &profileId,
                                       DatabaseKind driver,
                                       const QString &database,
                                       const QString &schema,
                                       const QString &scriptId,
                                       const QString &sql) {
    const QString pid = profileId.trimmed();
    const QString sid = scriptId.trimmed();
    if (pid.isEmpty() || sid.isEmpty())
        return revision();

    // Parse script references outside the graph lock.
    const auto refs = extractCatalogDependencyReferences(sql, driver, schema);
    const QSet<QString> identTokens = extractSqlIdentifierTokens(sql);

    QWriteLocker locker(&lock_);
    const QString scopeKey = QStringLiteral("script:") + pid + QLatin1Char(':') + sid.toLower();
    removeScopeLocked(scopeKey);
    rebuildAdjacencyLocked();
    ++revision_;

    EntityId scriptEntity;
    scriptEntity.profileId = pid;
    scriptEntity.database = database.trimmed();
    scriptEntity.kind = EntityKind::Script;
    scriptEntity.name = sid;
    const QString scriptKey = scriptEntity.canonicalKey();

    SemanticNode scriptNode;
    scriptNode.id = scriptEntity;
    scriptNode.canonicalKey = scriptKey;
    scriptNode.driver = driver;
    scriptNode.placeholder = false;
    scriptNode.revision = revision_;
    scriptNode.sourceScopeKey = scopeKey;
    nodes_.insert(scriptKey, std::move(scriptNode));

    QSet<QString> referencedRelKeys;
    for (int i = 0; i < int(refs.size()); ++i) {
        const CatalogDependencyReference &ref = refs.at(i);
        const QString objName = ref.object.trimmed();
        if (objName.isEmpty())
            continue;
        const QString targetDb = ref.database.trimmed().isEmpty() ? database.trimmed() : ref.database.trimmed();
        const QString targetSch = ref.schema.trimmed().isEmpty() ? schema.trimmed() : ref.schema.trimmed();

        EntityId targetId;
        if (ref.functionCall || ref.procedureCall) {
            targetId.profileId = pid;
            targetId.database = targetDb;
            targetId.schema = targetSch;
            targetId.kind = EntityKind::Routine;
            targetId.name = objName;
        } else {
            targetId = resolveExistingRelationId(nodes_, pid, targetDb, targetSch, objName);
            if (!targetId.isValid() && !targetDb.isEmpty()) {
                EntityId noDb = resolveExistingRelationId(nodes_, pid, QString{}, targetSch, objName);
                if (nodes_.contains(noDb.canonicalKey()))
                    targetId = noDb;
            }
            if (targetId.isValid() && !nodes_.contains(targetId.canonicalKey()) && !targetDb.isEmpty()) {
                EntityId noDb = resolveExistingRelationId(nodes_, pid, QString{}, targetSch, objName);
                if (nodes_.contains(noDb.canonicalKey()))
                    targetId = noDb;
            }
        }
        if (!targetId.isValid())
            continue;
        const QString targetKey = targetId.canonicalKey();
        ensurePlaceholderLocked(targetId, driver, revision_);
        addEdgeLocked(scriptKey, targetKey, SemanticEdgeKind::ScriptReference, {}, scopeKey);
        if (targetId.kind == EntityKind::Table ||
            targetId.kind == EntityKind::View ||
            targetId.kind == EntityKind::MaterializedView) {
            referencedRelKeys.insert(targetKey);
        }
    }

    // Column-level Layer 4 script reference edges for known columns of referenced relations.
    if (!identTokens.isEmpty() && !referencedRelKeys.isEmpty()) {
        for (auto relIt = referencedRelKeys.constBegin(); relIt != referencedRelKeys.constEnd(); ++relIt) {
            const auto outIt = outgoingIdx_.constFind(*relIt);
            if (outIt == outgoingIdx_.constEnd())
                continue;
            const QVector<int> outIndices = outIt.value();
            for (int c = 0; c < int(outIndices.size()); ++c) {
                const SemanticEdge &ce = edges_.at(outIndices.at(c));
                if (ce.kind != SemanticEdgeKind::Contains)
                    continue;
                const auto colIt = nodes_.constFind(ce.toKey);
                if (colIt == nodes_.constEnd() || colIt.value().id.kind != EntityKind::Column)
                    continue;
                const QString colLower = colIt.value().id.column.trimmed().toLower();
                if (!colLower.isEmpty() && identTokens.contains(colLower))
                    addEdgeLocked(scriptKey, colIt.key(), SemanticEdgeKind::ScriptReference, {}, scopeKey);
            }
        }
    }

    return revision_;
}

quint64 SemanticGraph::removeSqlScript(const QString &profileId, const QString &scriptId) {
    const QString pid = profileId.trimmed();
    const QString sid = scriptId.trimmed();
    if (pid.isEmpty() || sid.isEmpty())
        return revision();

    QWriteLocker locker(&lock_);
    const QString scopeKey = QStringLiteral("script:") + pid + QLatin1Char(':') + sid.toLower();
    removeScopeLocked(scopeKey);
    rebuildAdjacencyLocked();
    ++revision_;
    return revision_;
}

EntitySemanticSummary SemanticGraph::summarizeEntity(const EntityId &id) const {
    lookupCount_.fetch_add(1, std::memory_order_relaxed);
    QReadLocker locker(&lock_);
    EntitySemanticSummary summary;
    summary.graphRevision = revision_;
    const QString key = id.canonicalKey();
    const auto nodeIt = nodes_.constFind(key);
    if (nodeIt != nodes_.constEnd()) {
        summary.node = nodeIt.value();
        lookupHits_.fetch_add(1, std::memory_order_relaxed);
    }

    const auto outIt = outgoingIdx_.constFind(key);
    if (outIt != outgoingIdx_.constEnd()) {
        const auto &indices = outIt.value();
        for (int i = 0; i < int(indices.size()); ++i) {
            const SemanticEdge &e = edges_.at(indices.at(i));
            if (isLayerDependencyEdge(e.kind))
                summary.upstreamSources.append(e);
        }
    }

    const auto inIt = incomingIdx_.constFind(key);
    if (inIt != incomingIdx_.constEnd()) {
        const auto &indices = inIt.value();
        for (int i = 0; i < int(indices.size()); ++i) {
            const SemanticEdge &e = edges_.at(indices.at(i));
            if (isLayerDependencyEdge(e.kind))
                summary.directDependents.append(e);
        }
    }
    return summary;
}

QVector<EntityId> SemanticGraph::traceViewColumnOrigins(const EntityId &viewColumnId,
                                                        int maxDepth) const {
    QReadLocker locker(&lock_);
    QVector<EntityId> origins;
    if (!viewColumnId.isValid() || maxDepth <= 0)
        return origins;

    struct QueueItem {
        QString key;
        int depth = 0;
    };
    const QString startKey = viewColumnId.canonicalKey();
    QQueue<QueueItem> queue;
    QSet<QString> visited;
    visited.insert(startKey);
    queue.enqueue(QueueItem{startKey, 0});

    while (!queue.isEmpty()) {
        const QueueItem cur = queue.dequeue();
        QVector<QString> nextKeys;
        if (cur.depth < maxDepth) {
            const auto outIt = outgoingIdx_.constFind(cur.key);
            if (outIt != outgoingIdx_.constEnd()) {
                const auto &indices = outIt.value();
                for (int i = 0; i < int(indices.size()); ++i) {
                    const SemanticEdge &e = edges_.at(indices.at(i));
                    if (e.kind == SemanticEdgeKind::ViewSource)
                        nextKeys.append(e.toKey);
                }
            }
        }
        if (nextKeys.isEmpty()) {
            if (cur.key != startKey) {
                const auto nodeIt = nodes_.constFind(cur.key);
                if (nodeIt != nodes_.constEnd())
                    origins.append(nodeIt.value().id);
            }
            continue;
        }
        for (int i = 0; i < int(nextKeys.size()); ++i) {
            const QString &nk = nextKeys.at(i);
            if (visited.contains(nk))
                continue;
            visited.insert(nk);
            queue.enqueue(QueueItem{nk, cur.depth + 1});
        }
    }

    return origins;
}

} // namespace quesail
