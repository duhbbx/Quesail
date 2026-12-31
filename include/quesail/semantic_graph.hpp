// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "database_types.hpp"

#include <QHash>
#include <QJsonObject>
#include <QReadWriteLock>
#include <QString>
#include <QStringList>
#include <QVector>

#include <atomic>
#include <optional>

namespace quesail {

struct MetadataSnapshot;
struct DatabaseStorageSnapshot;
struct CatalogDependencyResult;
struct ComplianceScanReport;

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
    ObjectReference,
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

enum class GovernanceSensitivity : quint8 {
    None = 0,
    Low = 1,
    Medium = 2,
    High = 3,
    Critical = 4,
};

struct GovernanceAspect {
    bool present = false;
    GovernanceSensitivity highestRisk = GovernanceSensitivity::None;
    QStringList findingKinds;
    qint64 matchedRows = 0;
    QString scannedAtIso;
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
    GovernanceAspect governance;
};

struct EntitySemanticSummary {
    std::optional<SemanticNode> node;
    QVector<SemanticEdge> upstreamSources;
    QVector<SemanticEdge> directDependents;
    quint64 graphRevision = 0;
};

struct ImpactSubgraph {
    quint64 graphRevision = 0;
    QVector<SemanticNode> nodes;
    QVector<SemanticEdge> edges;
    bool truncated = false;
};

struct SemanticGraphStats {
    quint64 revision = 0;
    int totalNodes = 0;
    int totalEdges = 0;
    int tableCount = 0;
    int viewCount = 0;
    int columnCount = 0;
    int routineCount = 0;
    int scriptCount = 0;
    int foreignKeyEdgeCount = 0;
    int viewSourceEdgeCount = 0;
    int routineEdgeCount = 0;
    int scriptEdgeCount = 0;
    int objectEdgeCount = 0;
    int storageCoveredNodes = 0;
    int governanceCoveredNodes = 0;
    quint64 lookupCount = 0;
    quint64 lookupHits = 0;
    quint64 impactQueryCount = 0;
    quint64 ragQueryCount = 0;

    QJsonObject toJson() const;
};

class SemanticGraph {
public:
    SemanticGraph() = default;

    quint64 revision() const;
    int nodeCount() const;
    int edgeCount() const;
    SemanticGraphStats stats() const;
    void recordImpactQuery() const;
    void recordRagQuery() const;

    quint64 ingestMetadataSnapshot(const MetadataSnapshot &snapshot);
    quint64 attachStorageSnapshot(const DatabaseStorageSnapshot &snapshot);
    quint64 ingestCatalogDependencies(const QString &profileId,
                                      DatabaseKind driver,
                                      const CatalogDependencyResult &deps,
                                      const QString &sourceScopeKey = {});
    quint64 ingestViewLineage(const QString &profileId,
                              DatabaseKind driver,
                              const QString &database,
                              const QString &schema,
                              const QString &viewName,
                              const QString &viewSql);
    quint64 ingestSnapshotViewLineage(const MetadataSnapshot &snapshot);
    quint64 ingestSnapshotRoutineReferences(const MetadataSnapshot &snapshot);
    quint64 ingestObjectDefinition(const QString &profileId,
                                   DatabaseKind driver,
                                   const QString &database,
                                   const QString &schema,
                                   EntityKind kind,
                                   const QString &name,
                                   const QString &sql);
    quint64 attachComplianceReport(const QString &profileId,
                                   const ComplianceScanReport &report);
    quint64 ingestSqlScript(const QString &profileId,
                            DatabaseKind driver,
                            const QString &database,
                            const QString &schema,
                            const QString &scriptId,
                            const QString &sql);
    quint64 removeSqlScript(const QString &profileId, const QString &scriptId);
    QStringList listScripts(const QString &profileId = {}) const;
    quint64 addEdge(const EntityId &from,
                    const EntityId &to,
                    SemanticEdgeKind kind,
                    const QString &label = {},
                    const QString &sourceScopeKey = {});
    quint64 evictScope(const QString &scopeKey);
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
    EntitySemanticSummary summarizeEntity(const EntityId &id) const;
    QVector<EntityId> traceViewColumnOrigins(const EntityId &viewColumnId,
                                             int maxDepth = 4) const;

private:
    void removeScopeLocked(const QString &scopeKey);
    void removeEdgeScopeLocked(const QString &scopeKey);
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
    mutable std::atomic<quint64> lookupCount_{0};
    mutable std::atomic<quint64> lookupHits_{0};
    mutable std::atomic<quint64> impactQueryCount_{0};
    mutable std::atomic<quint64> ragQueryCount_{0};
};

} // namespace quesail
