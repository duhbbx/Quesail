// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "semantic_graph.hpp"

#include <QJsonObject>
#include <QString>
#include <QVector>

namespace quesail {

struct SemanticImpactEntry {
    EntityId entity;
    SemanticEdgeKind relationKind = SemanticEdgeKind::ObjectReference;
    int depth = 1;
    QString label;
};

struct SemanticImpactReport {
    quint64 graphRevision = 0;
    QVector<SemanticImpactEntry> affected;
    int foreignKeyCount = 0;
    int viewCount = 0;
    int routineCount = 0;
    int scriptCount = 0;
    bool truncated = false;
    StorageAspect targetStorage;
    GovernanceAspect targetGovernance;

    int totalAffected() const { return int(affected.size()); }
};

struct SemanticRagContext {
    quint64 graphRevision = 0;
    QVector<EntityId> seedEntities;
    QVector<SemanticNode> contextNodes;
    QVector<SemanticEdge> contextEdges;
    bool truncated = false;

    QJsonObject toJson(const SemanticGraph &graph) const;
};

SemanticImpactReport computeSemanticDropImpact(const SemanticGraph &graph,
                                                 const EntityId &target,
                                                 int maxDepth = 3,
                                                 int maxNodes = 128);

SemanticRagContext buildSemanticRagContextForSql(const SemanticGraph &graph,
                                                 const QString &profileId,
                                                 DatabaseKind driver,
                                                 const QString &database,
                                                 const QString &schema,
                                                 const QString &sql,
                                                 int maxHops = 2,
                                                 int maxNodes = 48);

} // namespace quesail
