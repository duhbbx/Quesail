// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "database_types.hpp"

#include <QHash>
#include <QReadWriteLock>
#include <QString>
#include <QStringList>
#include <QVector>

#include <optional>

namespace quesail {

struct MetadataSnapshot;
struct DatabaseStorageSnapshot;

enum class EntityKind : quint8 {
    Unknown = 0,
    Connection,
    Database,
    Schema,
    Table,
    View,
    MaterializedView,
    Column,
    Index,
    Routine,
    Trigger,
    Sequence,
    Script,
};

EntityKind entityKindFromMetadataString(const QString &kind);
QString entityKindKey(EntityKind kind);

struct EntityId {
    QString profileId;
    QString database;
    QString schema;
    EntityKind kind = EntityKind::Unknown;
    QString name;
    QString column;

    bool isValid() const;
    QString canonicalKey() const;
    bool operator==(const EntityId &other) const;
    bool operator!=(const EntityId &other) const { return !(*this == other); }
};

enum class SemanticEdgeKind : quint8 {
    Contains = 0,
    ForeignKey,
    ViewSource,
    RoutineReference,
    ScriptReference,
};

struct SemanticEdge {
    QString fromKey;
    QString toKey;
    SemanticEdgeKind kind = SemanticEdgeKind::Contains;
    QString label;
    QString sourceScopeKey;
};

struct StorageAspect {
    bool present = false;
    qint64 totalBytes = 0;
    qint64 dataBytes = 0;
    qint64 indexBytes = 0;
    qint64 freeBytes = 0;
    qint64 estimatedRows = -1;
    qint64 capturedAtMs = 0;
};

struct SemanticNode {
    EntityId id;
    QString canonicalKey;
    DatabaseKind driver = DatabaseKind::Unknown;
    QString displayType;
    QString comment;
    bool nullable = true;
    bool isPrimaryKey = false;
    bool placeholder = false;
    quint64 revision = 0;
    QString sourceScopeKey;
    StorageAspect storage;
};

struct ImpactSubgraph {
    quint64 graphRevision = 0;
    QVector<SemanticNode> nodes;
    QVector<SemanticEdge> edges;
    bool truncated = false;
};

class SemanticGraph {
public:
    SemanticGraph() = default;

    quint64 revision() const;
    int nodeCount() const;
    int edgeCount() const;

    quint64 ingestMetadataSnapshot(const MetadataSnapshot &snapshot);
    quint64 attachStorageSnapshot(const DatabaseStorageSnapshot &snapshot);
    quint64 addEdge(const EntityId &from,
                    const EntityId &to,
                    SemanticEdgeKind kind,
                    const QString &label = {},
                    const QString &sourceScopeKey = {});
    quint64 evictProfile(const QString &profileId);
    quint64 clear();

    std::optional<SemanticNode> findNode(const EntityId &id) const;
    std::optional<SemanticNode> findByKey(const QString &canonicalKey) const;
    QVector<SemanticNode> findColumns(const EntityId &relationId) const;
    QVector<SemanticNode> searchByName(const QString &profileId,
                                       const QString &query,
                                       int limit = 50) const;
    QVector<SemanticEdge> outgoingEdges(const EntityId &id,
                                        std::optional<SemanticEdgeKind> kindFilter = std::nullopt) const;
    QVector<SemanticEdge> incomingEdges(const EntityId &id,
                                        std::optional<SemanticEdgeKind> kindFilter = std::nullopt) const;
    ImpactSubgraph collectImpactSubgraph(const EntityId &seed,
                                         int maxDepth = 2,
                                         int maxNodes = 128) const;

private:
    void removeScopeLocked(const QString &scopeKey);
    void rebuildAdjacencyLocked();
    void ensurePlaceholderLocked(const EntityId &id, DatabaseKind driver, quint64 rev);
    void addEdgeLocked(const QString &fromKey,
                       const QString &toKey,
                       SemanticEdgeKind kind,
                       const QString &label,
                       const QString &scopeKey);

    mutable QReadWriteLock lock_;
    quint64 revision_ = 0;
    QHash<QString, SemanticNode> nodes_;
    QVector<SemanticEdge> edges_;
    QHash<QString, QVector<int>> outgoingIdx_;
    QHash<QString, QVector<int>> incomingIdx_;
};

} // namespace quesail
