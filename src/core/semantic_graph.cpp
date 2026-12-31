// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/semantic_graph.hpp"

#include "quesail/database_storage_usage.hpp"
#include "quesail/metadata_cache.hpp"

#include <QQueue>
#include <QReadLocker>
#include <QSet>
#include <QWriteLocker>

#include <algorithm>

namespace quesail {

namespace {

constexpr QChar kKeySep(0x1f);

bool isDependencyEdge(SemanticEdgeKind kind) {
    return kind == SemanticEdgeKind::ForeignKey ||
           kind == SemanticEdgeKind::ViewSource ||
           kind == SemanticEdgeKind::RoutineReference ||
           kind == SemanticEdgeKind::ScriptReference ||
           kind == SemanticEdgeKind::ObjectReference;
}

QString deriveScopeKey(const MetadataSnapshot &snapshot) {
    const QString explicitKey = snapshot.key.trimmed();
    if (!explicitKey.isEmpty())
        return explicitKey;
    return snapshot.profileId.trimmed() + QLatin1Char('|') +
           snapshot.database.trimmed().toLower() + QLatin1Char('|') +
           snapshot.schema.trimmed().toLower();
}

} // namespace

EntityKind entityKindFromMetadataString(const QString &kind) {
    const QString k = kind.trimmed().toLower();
    if (k == QLatin1String("table"))
        return EntityKind::Table;
    if (k == QLatin1String("view"))
        return EntityKind::View;
    if (k == QLatin1String("materializedview") || k == QLatin1String("materialized_view"))
        return EntityKind::MaterializedView;
    if (k == QLatin1String("function") || k == QLatin1String("procedure") ||
        k == QLatin1String("package") || k == QLatin1String("packagebody") ||
        k == QLatin1String("routine")) {
        return EntityKind::Routine;
    }
    if (k == QLatin1String("trigger"))
        return EntityKind::Trigger;
    if (k == QLatin1String("sequence"))
        return EntityKind::Sequence;
    if (k == QLatin1String("index"))
        return EntityKind::Index;
    if (k == QLatin1String("schema"))
        return EntityKind::Schema;
    if (k == QLatin1String("database"))
        return EntityKind::Database;
    if (k == QLatin1String("column"))
        return EntityKind::Column;
    if (k == QLatin1String("script"))
        return EntityKind::Script;
    return EntityKind::Unknown;
}

QString entityKindKey(EntityKind kind) {
    static constexpr const char *kKeys[] = {
        "unknown",
        "connection",
        "database",
        "schema",
        "table",
        "view",
        "materialized_view",
        "column",
        "index",
        "routine",
        "trigger",
        "sequence",
        "script",
    };
    const int idx = int(kind);
    constexpr int kCount = int(sizeof(kKeys) / sizeof(kKeys[0]));
    if (idx < 0 || idx >= kCount)
        return QStringLiteral("unknown");
    return QString::fromLatin1(kKeys[idx]);
}

bool EntityId::isValid() const {
    if (profileId.trimmed().isEmpty() || kind == EntityKind::Unknown)
        return false;
    if (kind == EntityKind::Connection)
        return true;
    if (name.trimmed().isEmpty())
        return false;
    if (kind == EntityKind::Column && column.trimmed().isEmpty())
        return false;
    return true;
}

QString EntityId::canonicalKey() const {
    QString key;
    key.reserve(profileId.size() + database.size() + schema.size() + name.size() + column.size() + 24);
    key += profileId.trimmed();
    key += kKeySep;
    key += database.trimmed().toLower();
    key += kKeySep;
    key += schema.trimmed().toLower();
    key += kKeySep;
    key += entityKindKey(kind);
    key += kKeySep;
    key += name.trimmed().toLower();
    key += kKeySep;
    key += column.trimmed().toLower();
    return key;
}

bool EntityId::operator==(const EntityId &other) const {
    return canonicalKey() == other.canonicalKey();
}

quint64 SemanticGraph::revision() const {
    QReadLocker locker(&lock_);
    return revision_;
}

int SemanticGraph::nodeCount() const {
    QReadLocker locker(&lock_);
    return int(nodes_.size());
}

int SemanticGraph::edgeCount() const {
    QReadLocker locker(&lock_);
    return int(edges_.size());
}

QJsonObject SemanticGraphStats::toJson() const {
    QJsonObject obj;
    obj.insert(QStringLiteral("revision"), static_cast<double>(revision));
    obj.insert(QStringLiteral("totalNodes"), totalNodes);
    obj.insert(QStringLiteral("totalEdges"), totalEdges);
    obj.insert(QStringLiteral("tableCount"), tableCount);
    obj.insert(QStringLiteral("viewCount"), viewCount);
    obj.insert(QStringLiteral("columnCount"), columnCount);
    obj.insert(QStringLiteral("routineCount"), routineCount);
    obj.insert(QStringLiteral("scriptCount"), scriptCount);
    obj.insert(QStringLiteral("foreignKeyEdgeCount"), foreignKeyEdgeCount);
    obj.insert(QStringLiteral("viewSourceEdgeCount"), viewSourceEdgeCount);
    obj.insert(QStringLiteral("routineEdgeCount"), routineEdgeCount);
    obj.insert(QStringLiteral("scriptEdgeCount"), scriptEdgeCount);
    obj.insert(QStringLiteral("objectEdgeCount"), objectEdgeCount);
    obj.insert(QStringLiteral("storageCoveredNodes"), storageCoveredNodes);
    obj.insert(QStringLiteral("governanceCoveredNodes"), governanceCoveredNodes);
    obj.insert(QStringLiteral("lookupCount"), static_cast<double>(lookupCount));
    obj.insert(QStringLiteral("lookupHits"), static_cast<double>(lookupHits));
    obj.insert(QStringLiteral("impactQueryCount"), static_cast<double>(impactQueryCount));
    obj.insert(QStringLiteral("ragQueryCount"), static_cast<double>(ragQueryCount));
    return obj;
}

SemanticGraphStats SemanticGraph::stats() const {
    SemanticGraphStats s;
    {
        QReadLocker locker(&lock_);
        s.revision = revision_;
        s.totalNodes = int(nodes_.size());
        s.totalEdges = int(edges_.size());
        for (auto it = nodes_.constBegin(); it != nodes_.constEnd(); ++it) {
            const SemanticNode &n = it.value();
            const EntityKind k = n.id.kind;
            if (k == EntityKind::Table)
                ++s.tableCount;
            else if (k == EntityKind::View || k == EntityKind::MaterializedView)
                ++s.viewCount;
            else if (k == EntityKind::Column)
                ++s.columnCount;
            else if (k == EntityKind::Routine || k == EntityKind::Trigger)
                ++s.routineCount;
            else if (k == EntityKind::Script)
                ++s.scriptCount;
            if (n.storage.present)
                ++s.storageCoveredNodes;
            if (n.governance.present)
                ++s.governanceCoveredNodes;
        }
        for (int i = 0; i < int(edges_.size()); ++i) {
            const SemanticEdgeKind ek = edges_.at(i).kind;
            if (ek == SemanticEdgeKind::ForeignKey)
                ++s.foreignKeyEdgeCount;
            else if (ek == SemanticEdgeKind::ViewSource)
                ++s.viewSourceEdgeCount;
            else if (ek == SemanticEdgeKind::RoutineReference)
                ++s.routineEdgeCount;
            else if (ek == SemanticEdgeKind::ScriptReference)
                ++s.scriptEdgeCount;
            else if (ek == SemanticEdgeKind::ObjectReference)
                ++s.objectEdgeCount;
        }
    }
    s.lookupCount = lookupCount_.load(std::memory_order_relaxed);
    s.lookupHits = lookupHits_.load(std::memory_order_relaxed);
    s.impactQueryCount = impactQueryCount_.load(std::memory_order_relaxed);
    s.ragQueryCount = ragQueryCount_.load(std::memory_order_relaxed);
    return s;
}

void SemanticGraph::recordImpactQuery() const {
    impactQueryCount_.fetch_add(1, std::memory_order_relaxed);
}

void SemanticGraph::recordRagQuery() const {
    ragQueryCount_.fetch_add(1, std::memory_order_relaxed);
}

void SemanticGraph::removeScopeLocked(const QString &scopeKey) {
    QSet<QString> removedNodes;
    for (auto it = nodes_.begin(); it != nodes_.end();) {
        if (it.value().sourceScopeKey == scopeKey) {
            removedNodes.insert(it.key());
            it = nodes_.erase(it);
        } else {
            ++it;
        }
    }

    QVector<SemanticEdge> kept;
    kept.reserve(int(edges_.size()));
    for (int i = 0; i < int(edges_.size()); ++i) {
        const SemanticEdge &e = edges_.at(i);
        if (e.sourceScopeKey == scopeKey)
            continue;
        if (removedNodes.contains(e.fromKey) || removedNodes.contains(e.toKey))
            continue;
        kept.append(e);
    }
    edges_ = std::move(kept);
}

void SemanticGraph::removeEdgeScopeLocked(const QString &scopeKey) {
    QVector<SemanticEdge> kept;
    kept.reserve(int(edges_.size()));
    for (int i = 0; i < int(edges_.size()); ++i) {
        const SemanticEdge &e = edges_.at(i);
        if (e.sourceScopeKey == scopeKey)
            continue;
        kept.append(e);
    }
    edges_ = std::move(kept);
    rebuildAdjacencyLocked();
}

void SemanticGraph::rebuildAdjacencyLocked() {
    outgoingIdx_.clear();
    incomingIdx_.clear();
    for (int i = 0; i < int(edges_.size()); ++i) {
        const SemanticEdge &e = edges_.at(i);
        outgoingIdx_[e.fromKey].append(i);
        incomingIdx_[e.toKey].append(i);
    }
}

void SemanticGraph::ensurePlaceholderLocked(const EntityId &id, DatabaseKind driver, quint64 rev) {
    const QString key = id.canonicalKey();
    if (nodes_.contains(key))
        return;
    SemanticNode node;
    node.id = id;
    node.canonicalKey = key;
    node.driver = driver;
    node.placeholder = true;
    node.revision = rev;
    nodes_.insert(key, node);
}

void SemanticGraph::addEdgeLocked(const QString &fromKey,
                                  const QString &toKey,
                                  SemanticEdgeKind kind,
                                  const QString &label,
                                  const QString &scopeKey) {
    const auto existingOut = outgoingIdx_.constFind(fromKey);
    if (existingOut != outgoingIdx_.constEnd()) {
        const auto &indices = existingOut.value();
        for (int i = 0; i < int(indices.size()); ++i) {
            const SemanticEdge &e = edges_.at(indices.at(i));
            if (e.toKey == toKey && e.kind == kind && e.label == label)
                return;
        }
    }
    SemanticEdge edge;
    edge.fromKey = fromKey;
    edge.toKey = toKey;
    edge.kind = kind;
    edge.label = label;
    edge.sourceScopeKey = scopeKey;
    const int idx = int(edges_.size());
    edges_.append(std::move(edge));
    outgoingIdx_[fromKey].append(idx);
    incomingIdx_[toKey].append(idx);
}

quint64 SemanticGraph::ingestMetadataSnapshot(const MetadataSnapshot &snapshot) {
    if (snapshot.profileId.trimmed().isEmpty())
        return revision();

    bool hasViewDefs = false;
    bool hasRoutineDefs = false;
    quint64 rev = 0;
    {
        QWriteLocker locker(&lock_);
        const QString scopeKey = deriveScopeKey(snapshot);

        QHash<QString, StorageAspect> preservedStorage;
        QHash<QString, GovernanceAspect> preservedGovernance;
        for (auto it = nodes_.constBegin(); it != nodes_.constEnd(); ++it) {
            if (it.value().sourceScopeKey != scopeKey)
                continue;
            if (it.value().storage.present)
                preservedStorage.insert(it.key(), it.value().storage);
            if (it.value().governance.present)
                preservedGovernance.insert(it.key(), it.value().governance);
        }

        removeScopeLocked(scopeKey);
        rebuildAdjacencyLocked();
        ++revision_;

        for (int i = 0; i < int(snapshot.objects.size()); ++i) {
            const MetadataObject &obj = snapshot.objects.at(i);
            const EntityKind kind = entityKindFromMetadataString(obj.kind);
            if (kind == EntityKind::Unknown)
                continue;
            if ((kind == EntityKind::View || kind == EntityKind::MaterializedView) &&
                !obj.definition.trimmed().isEmpty()) {
                hasViewDefs = true;
            }
            if ((kind == EntityKind::Routine || kind == EntityKind::Trigger) &&
                !obj.definition.trimmed().isEmpty()) {
                hasRoutineDefs = true;
            }

        EntityId objId;
        objId.profileId = snapshot.profileId.trimmed();
        objId.database = obj.database.trimmed().isEmpty() ? snapshot.database.trimmed() : obj.database.trimmed();
        objId.schema = obj.schema.trimmed().isEmpty() ? snapshot.schema.trimmed() : obj.schema.trimmed();
        objId.kind = kind;
        objId.name = obj.name.trimmed();
        if (!objId.isValid())
            continue;

        const QString objKey = objId.canonicalKey();
        SemanticNode objNode;
        objNode.id = objId;
        objNode.canonicalKey = objKey;
        objNode.driver = snapshot.driver;
        objNode.displayType = obj.type;
        objNode.comment = obj.comments;
        objNode.placeholder = false;
        objNode.revision = revision_;
        objNode.sourceScopeKey = scopeKey;
        if (preservedStorage.contains(objKey))
            objNode.storage = preservedStorage.value(objKey);
        else if (nodes_.contains(objKey) && nodes_.value(objKey).storage.present)
            objNode.storage = nodes_.value(objKey).storage;
        if (preservedGovernance.contains(objKey))
            objNode.governance = preservedGovernance.value(objKey);
        else if (nodes_.contains(objKey) && nodes_.value(objKey).governance.present)
            objNode.governance = nodes_.value(objKey).governance;
        nodes_.insert(objKey, std::move(objNode));

        QSet<QString> pkCols;
        for (int p = 0; p < int(obj.primaryKey.size()); ++p)
            pkCols.insert(obj.primaryKey.at(p).trimmed().toLower());

        for (int c = 0; c < int(obj.columns.size()); ++c) {
            const MetadataColumn &col = obj.columns.at(c);
            EntityId colId;
            colId.profileId = objId.profileId;
            colId.database = objId.database;
            colId.schema = objId.schema;
            colId.kind = EntityKind::Column;
            colId.name = objId.name;
            colId.column = col.name.trimmed();
            if (!colId.isValid())
                continue;

            const QString colKey = colId.canonicalKey();
            SemanticNode colNode;
            colNode.id = colId;
            colNode.canonicalKey = colKey;
            colNode.driver = snapshot.driver;
            colNode.displayType = col.type;
            colNode.comment = col.comments;
            colNode.nullable = (col.nullability != ColumnNullability::NotNull && !col.nonNullKnown);
            colNode.isPrimaryKey = pkCols.contains(col.name.trimmed().toLower());
            colNode.placeholder = false;
            colNode.revision = revision_;
            colNode.sourceScopeKey = scopeKey;
            if (preservedGovernance.contains(colKey))
                colNode.governance = preservedGovernance.value(colKey);
            else if (nodes_.contains(colKey) && nodes_.value(colKey).governance.present)
                colNode.governance = nodes_.value(colKey).governance;
            nodes_.insert(colKey, std::move(colNode));

            addEdgeLocked(objKey, colKey, SemanticEdgeKind::Contains, {}, scopeKey);
        }

        for (int f = 0; f < int(obj.foreignKeys.size()); ++f) {
            const MetadataForeignKey &fk = obj.foreignKeys.at(f);
            if (fk.refTable.trimmed().isEmpty())
                continue;

            EntityId refTableId;
            refTableId.profileId = objId.profileId;
            refTableId.database = fk.refDatabase.trimmed().isEmpty() ? objId.database : fk.refDatabase.trimmed();
            refTableId.schema = fk.refSchema.trimmed().isEmpty() ? objId.schema : fk.refSchema.trimmed();
            refTableId.kind = EntityKind::Table;
            refTableId.name = fk.refTable.trimmed();
            if (!refTableId.isValid())
                continue;

            ensurePlaceholderLocked(refTableId, snapshot.driver, revision_);
            addEdgeLocked(objKey, refTableId.canonicalKey(), SemanticEdgeKind::ForeignKey, fk.name, scopeKey);

            if (!fk.columns.isEmpty() && fk.columns.size() == fk.refColumns.size()) {
                for (int k = 0; k < int(fk.columns.size()); ++k) {
                    EntityId fromColId;
                    fromColId.profileId = objId.profileId;
                    fromColId.database = objId.database;
                    fromColId.schema = objId.schema;
                    fromColId.kind = EntityKind::Column;
                    fromColId.name = objId.name;
                    fromColId.column = fk.columns.at(k).trimmed();

                    EntityId toColId;
                    toColId.profileId = refTableId.profileId;
                    toColId.database = refTableId.database;
                    toColId.schema = refTableId.schema;
                    toColId.kind = EntityKind::Column;
                    toColId.name = refTableId.name;
                    toColId.column = fk.refColumns.at(k).trimmed();

                    if (!fromColId.isValid() || !toColId.isValid())
                        continue;

                    ensurePlaceholderLocked(fromColId, snapshot.driver, revision_);
                    ensurePlaceholderLocked(toColId, snapshot.driver, revision_);
                    addEdgeLocked(fromColId.canonicalKey(),
                                  toColId.canonicalKey(),
                                  SemanticEdgeKind::ForeignKey,
                                  fk.name,
                                  scopeKey);
                }
            }
        }
    }

        rev = revision_;
    }

    if (hasViewDefs)
        rev = ingestSnapshotViewLineage(snapshot);
    if (hasRoutineDefs)
        rev = ingestSnapshotRoutineReferences(snapshot);
    return rev;
}

quint64 SemanticGraph::attachStorageSnapshot(const DatabaseStorageSnapshot &snapshot) {
    if (snapshot.profileId.trimmed().isEmpty())
        return revision();

    QWriteLocker locker(&lock_);
    bool updatedAny = false;
    const QString pid = snapshot.profileId.trimmed();
    const quint64 nextRev = revision_ + 1;

    for (int i = 0; i < int(snapshot.databases.size()); ++i) {
        const StorageUsageItem &item = snapshot.databases.at(i);
        const QString dbName = item.name.trimmed().isEmpty() ? item.database.trimmed() : item.name.trimmed();
        if (dbName.isEmpty())
            continue;
        EntityId dbId;
        dbId.profileId = pid;
        dbId.database = dbName;
        dbId.kind = EntityKind::Database;
        dbId.name = dbName;
        const QString dbKey = dbId.canonicalKey();
        ensurePlaceholderLocked(dbId, snapshot.driver, nextRev);
        StorageAspect aspect;
        aspect.present = true;
        aspect.totalBytes = item.totalBytes;
        aspect.dataBytes = item.dataBytes;
        aspect.indexBytes = item.indexBytes;
        aspect.freeBytes = item.freeBytes;
        aspect.estimatedRows = item.estimatedRows;
        aspect.capturedAtMs = snapshot.capturedAtMs;
        nodes_[dbKey].storage = aspect;
        updatedAny = true;
    }

    if (snapshot.databases.isEmpty() && snapshot.totalBytes > 0 && !snapshot.databaseScope.trimmed().isEmpty()) {
        const QString dbName = snapshot.databaseScope.trimmed();
        EntityId dbId;
        dbId.profileId = pid;
        dbId.database = dbName;
        dbId.kind = EntityKind::Database;
        dbId.name = dbName;
        const QString dbKey = dbId.canonicalKey();
        ensurePlaceholderLocked(dbId, snapshot.driver, nextRev);
        StorageAspect aspect;
        aspect.present = true;
        aspect.totalBytes = snapshot.totalBytes;
        aspect.dataBytes = snapshot.dataBytes;
        aspect.indexBytes = snapshot.indexBytes;
        aspect.freeBytes = snapshot.freeBytes;
        aspect.estimatedRows = -1;
        aspect.capturedAtMs = snapshot.capturedAtMs;
        nodes_[dbKey].storage = aspect;
        updatedAny = true;
    }

    for (int i = 0; i < int(snapshot.tables.size()); ++i) {
        const StorageUsageItem &item = snapshot.tables.at(i);
        if (item.name.trimmed().isEmpty())
            continue;

        EntityId id;
        id.profileId = pid;
        id.database = item.database.trimmed().isEmpty() ? snapshot.databaseScope.trimmed() : item.database.trimmed();
        id.schema = item.schema.trimmed().isEmpty() ? snapshot.schemaScope.trimmed() : item.schema.trimmed();
        id.kind = EntityKind::Table;
        id.name = item.name.trimmed();

        auto it = nodes_.find(id.canonicalKey());
        if (it == nodes_.end() && !id.database.isEmpty()) {
            EntityId fallback = id;
            fallback.database.clear();
            it = nodes_.find(fallback.canonicalKey());
        }
        if (it == nodes_.end())
            continue;

        StorageAspect aspect;
        aspect.present = true;
        aspect.totalBytes = item.totalBytes;
        aspect.dataBytes = item.dataBytes;
        aspect.indexBytes = item.indexBytes;
        aspect.freeBytes = item.freeBytes;
        aspect.estimatedRows = item.estimatedRows;
        aspect.capturedAtMs = snapshot.capturedAtMs;
        it.value().storage = aspect;
        updatedAny = true;
    }

    if (updatedAny)
        ++revision_;
    return revision_;
}

quint64 SemanticGraph::addEdge(const EntityId &from,
                               const EntityId &to,
                               SemanticEdgeKind kind,
                               const QString &label,
                               const QString &sourceScopeKey) {
    if (!from.isValid() || !to.isValid())
        return revision();

    QWriteLocker locker(&lock_);
    ++revision_;
    ensurePlaceholderLocked(from, DatabaseKind::Unknown, revision_);
    ensurePlaceholderLocked(to, DatabaseKind::Unknown, revision_);
    addEdgeLocked(from.canonicalKey(), to.canonicalKey(), kind, label, sourceScopeKey);
    return revision_;
}

quint64 SemanticGraph::evictScope(const QString &scopeKey) {
    const QString target = scopeKey.trimmed();
    if (target.isEmpty())
        return revision();

    QWriteLocker locker(&lock_);
    const int beforeNodes = int(nodes_.size());
    const int beforeEdges = int(edges_.size());
    removeScopeLocked(target);
    if (int(nodes_.size()) == beforeNodes && int(edges_.size()) == beforeEdges)
        return revision_;
    rebuildAdjacencyLocked();
    ++revision_;
    return revision_;
}

QStringList SemanticGraph::listScripts(const QString &profileId) const {
    const QString pid = profileId.trimmed();
    QStringList scripts;
    QReadLocker locker(&lock_);
    for (auto it = nodes_.constBegin(); it != nodes_.constEnd(); ++it) {
        const SemanticNode &n = it.value();
        if (n.id.kind != EntityKind::Script)
            continue;
        if (!pid.isEmpty() && n.id.profileId != pid)
            continue;
        scripts.append(n.id.name);
    }
    scripts.sort(Qt::CaseInsensitive);
    return scripts;
}

quint64 SemanticGraph::evictProfile(const QString &profileId) {
    const QString target = profileId.trimmed();
    if (target.isEmpty())
        return revision();

    QWriteLocker locker(&lock_);
    bool removedAny = false;
    for (auto it = nodes_.begin(); it != nodes_.end();) {
        if (it.value().id.profileId == target) {
            it = nodes_.erase(it);
            removedAny = true;
        } else {
            ++it;
        }
    }
    if (!removedAny)
        return revision_;

    QVector<SemanticEdge> kept;
    kept.reserve(int(edges_.size()));
    for (int i = 0; i < int(edges_.size()); ++i) {
        const SemanticEdge &e = edges_.at(i);
        if (nodes_.contains(e.fromKey) && nodes_.contains(e.toKey))
            kept.append(e);
    }
    edges_ = std::move(kept);
    rebuildAdjacencyLocked();
    ++revision_;
    return revision_;
}

quint64 SemanticGraph::clear() {
    QWriteLocker locker(&lock_);
    nodes_.clear();
    edges_.clear();
    outgoingIdx_.clear();
    incomingIdx_.clear();
    ++revision_;
    return revision_;
}

std::optional<SemanticNode> SemanticGraph::findNode(const EntityId &id) const {
    return findByKey(id.canonicalKey());
}

std::optional<SemanticNode> SemanticGraph::findByKey(const QString &canonicalKey) const {
    lookupCount_.fetch_add(1, std::memory_order_relaxed);
    QReadLocker locker(&lock_);
    const auto it = nodes_.constFind(canonicalKey);
    if (it == nodes_.constEnd())
        return std::nullopt;
    lookupHits_.fetch_add(1, std::memory_order_relaxed);
    return it.value();
}

QVector<SemanticNode> SemanticGraph::findColumns(const EntityId &relationId) const {
    QReadLocker locker(&lock_);
    QVector<SemanticNode> cols;
    const QString relKey = relationId.canonicalKey();
    const auto outIt = outgoingIdx_.constFind(relKey);
    if (outIt == outgoingIdx_.constEnd())
        return cols;
    const auto &indices = outIt.value();
    for (int i = 0; i < int(indices.size()); ++i) {
        const SemanticEdge &e = edges_.at(indices.at(i));
        if (e.kind != SemanticEdgeKind::Contains)
            continue;
        const auto nodeIt = nodes_.constFind(e.toKey);
        if (nodeIt != nodes_.constEnd() && nodeIt.value().id.kind == EntityKind::Column)
            cols.append(nodeIt.value());
    }
    return cols;
}

QVector<SemanticNode> SemanticGraph::searchByName(const QString &profileId,
                                                  const QString &query,
                                                  int limit) const {
    QReadLocker locker(&lock_);
    QVector<SemanticNode> matches;
    const QString pid = profileId.trimmed();
    const QString q = query.trimmed().toLower();
    const int cap = qMax(1, limit);
    for (auto it = nodes_.constBegin(); it != nodes_.constEnd(); ++it) {
        const SemanticNode &n = it.value();
        if (!pid.isEmpty() && n.id.profileId != pid)
            continue;
        if (!q.isEmpty()) {
            const bool nameHit = n.id.name.toLower().contains(q);
            const bool colHit = !n.id.column.isEmpty() && n.id.column.toLower().contains(q);
            if (!nameHit && !colHit)
                continue;
        }
        matches.append(n);
        if (int(matches.size()) >= cap)
            break;
    }
    return matches;
}

QVector<SemanticEdge> SemanticGraph::outgoingEdges(const EntityId &id,
                                                   std::optional<SemanticEdgeKind> kindFilter) const {
    QReadLocker locker(&lock_);
    QVector<SemanticEdge> out;
    const auto it = outgoingIdx_.constFind(id.canonicalKey());
    if (it == outgoingIdx_.constEnd())
        return out;
    const auto &indices = it.value();
    for (int i = 0; i < int(indices.size()); ++i) {
        const SemanticEdge &e = edges_.at(indices.at(i));
        if (!kindFilter || e.kind == *kindFilter)
            out.append(e);
    }
    return out;
}

QVector<SemanticEdge> SemanticGraph::incomingEdges(const EntityId &id,
                                                   std::optional<SemanticEdgeKind> kindFilter) const {
    QReadLocker locker(&lock_);
    QVector<SemanticEdge> out;
    const auto it = incomingIdx_.constFind(id.canonicalKey());
    if (it == incomingIdx_.constEnd())
        return out;
    const auto &indices = it.value();
    for (int i = 0; i < int(indices.size()); ++i) {
        const SemanticEdge &e = edges_.at(indices.at(i));
        if (!kindFilter || e.kind == *kindFilter)
            out.append(e);
    }
    return out;
}

ImpactSubgraph SemanticGraph::collectImpactSubgraph(const EntityId &seed,
                                                    int maxDepth,
                                                    int maxNodes) const {
    QReadLocker locker(&lock_);
    ImpactSubgraph result;
    result.graphRevision = revision_;
    const QString seedKey = seed.canonicalKey();
    const auto seedIt = nodes_.constFind(seedKey);
    if (seedIt == nodes_.constEnd() || maxNodes <= 0)
        return result;

    struct QueueItem {
        QString key;
        int depth = 0;
    };

    QQueue<QueueItem> queue;
    QSet<QString> visited;
    QSet<int> collectedEdgeIdx;

    visited.insert(seedKey);
    result.nodes.append(seedIt.value());
    queue.enqueue(QueueItem{seedKey, 0});

    while (!queue.isEmpty()) {
        const QueueItem cur = queue.dequeue();
        if (cur.depth >= maxDepth)
            continue;

        QStringList sourceKeys;
        sourceKeys.append(cur.key);
        const auto curNodeIt = nodes_.constFind(cur.key);
        if (curNodeIt != nodes_.constEnd() &&
            (curNodeIt.value().id.kind == EntityKind::Table ||
             curNodeIt.value().id.kind == EntityKind::View ||
             curNodeIt.value().id.kind == EntityKind::MaterializedView)) {
            const auto outIt = outgoingIdx_.constFind(cur.key);
            if (outIt != outgoingIdx_.constEnd()) {
                const auto &outIndices = outIt.value();
                for (int i = 0; i < int(outIndices.size()); ++i) {
                    const SemanticEdge &ce = edges_.at(outIndices.at(i));
                    if (ce.kind == SemanticEdgeKind::Contains)
                        sourceKeys.append(ce.toKey);
                }
            }
        }

        // Lift impacted dependent columns up to their owning relation so transitive
        // dependents on the owning view/table (views, routines, scripts) are found.
        if (cur.key != seedKey && curNodeIt != nodes_.constEnd() &&
            curNodeIt.value().id.kind == EntityKind::Column) {
            const auto ownerInIt = incomingIdx_.constFind(cur.key);
            if (ownerInIt != incomingIdx_.constEnd()) {
                const auto &ownerInIndices = ownerInIt.value();
                for (int i = 0; i < int(ownerInIndices.size()); ++i) {
                    const int edgeIdx = ownerInIndices.at(i);
                    const SemanticEdge &ce = edges_.at(edgeIdx);
                    if (ce.kind != SemanticEdgeKind::Contains)
                        continue;
                    if (!collectedEdgeIdx.contains(edgeIdx)) {
                        collectedEdgeIdx.insert(edgeIdx);
                        result.edges.append(ce);
                    }
                    if (visited.contains(ce.fromKey))
                        continue;
                    if (int(result.nodes.size()) >= maxNodes) {
                        result.truncated = true;
                        return result;
                    }
                    const auto ownerNodeIt = nodes_.constFind(ce.fromKey);
                    if (ownerNodeIt == nodes_.constEnd())
                        continue;
                    visited.insert(ce.fromKey);
                    result.nodes.append(ownerNodeIt.value());
                    queue.enqueue(QueueItem{ce.fromKey, cur.depth});
                }
            }
        }

        for (int s = 0; s < int(sourceKeys.size()); ++s) {
            const auto inIt = incomingIdx_.constFind(sourceKeys.at(s));
            if (inIt == incomingIdx_.constEnd())
                continue;
            const auto &inIndices = inIt.value();
            for (int i = 0; i < int(inIndices.size()); ++i) {
                const int edgeIdx = inIndices.at(i);
                const SemanticEdge &e = edges_.at(edgeIdx);
                if (!isDependencyEdge(e.kind))
                    continue;
                if (!collectedEdgeIdx.contains(edgeIdx)) {
                    collectedEdgeIdx.insert(edgeIdx);
                    result.edges.append(e);
                }
                if (visited.contains(e.fromKey))
                    continue;
                if (int(result.nodes.size()) >= maxNodes) {
                    result.truncated = true;
                    return result;
                }
                const auto depIt = nodes_.constFind(e.fromKey);
                if (depIt == nodes_.constEnd())
                    continue;
                visited.insert(e.fromKey);
                result.nodes.append(depIt.value());
                queue.enqueue(QueueItem{e.fromKey, cur.depth + 1});
            }
        }
    }

    return result;
}

} // namespace quesail
