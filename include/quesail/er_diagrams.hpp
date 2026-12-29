// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QPointF>
#include <QSet>
#include <QString>
#include <QVector>
#include <optional>

namespace quesail {
struct TableColumn;
struct TableDefinition;
struct TableObject;
} // namespace quesail

namespace quesail::er {

using EntityId = quint32;

struct Entity;
struct Graph;
struct Project;

enum class ModelLayer {
    Physical = 0,
    Logical = 1,
    Conceptual = 2
};

enum class NotationKind {
    CrowsFoot = 0,
    Idef1x = 1,
    Uml = 2
};

struct DiagramCanvas {
    QString id;
    QString name;
    QSet<EntityId> entityIds;
    QHash<EntityId, QPointF> positions;
    QString note;
};

struct LogicalEntityMeta {
    QString logicalTableName;
    QHash<QString, QString> logicalColumnNames;
    QHash<QString, QString> domainTypes;
};

struct NotationMarkerSpec {
    QString sourceSymbol;
    QString targetSymbol;
    QString sourceLabel;
    QString targetLabel;
    bool dashed = false;
    bool dotOnSource = false;
    bool identifying = false;
};

QString modelLayerKey(ModelLayer layer);
ModelLayer modelLayerFromKey(const QString &key);
QString modelLayerDisplayName(ModelLayer layer);

QString notationKindKey(NotationKind notation);
NotationKind notationKindFromKey(const QString &key);
QString notationKindDisplayName(NotationKind notation);

QString ensureDefaultDiagram(Project &project);
DiagramCanvas &createDiagram(Project &project, const QString &name,
                             const QSet<EntityId> &entityIds = {});
bool renameDiagram(Project &project, const QString &diagramId, const QString &newName);
bool deleteDiagram(Project &project, const QString &diagramId);
bool assignEntitiesToDiagram(Project &project, const QString &diagramId,
                             const QSet<EntityId> &entityIds);

const DiagramCanvas *activeDiagram(const Project &project);
DiagramCanvas *activeDiagramMutable(Project &project);
QVector<int> activeDiagramEntities(const Project &project, const Graph &graph);
bool entityInActiveDiagram(const Project &project, EntityId entityId);

std::optional<QPointF> canvasPosition(const Project &project, EntityId entityId);
void saveCanvasPosition(Project &project, EntityId entityId, const QPointF &position);
void clearActiveCanvasPositions(Project &project);

QString conceptualDomainType(const QString &physicalType);
bool isIdentifyingForeignKey(const TableDefinition &childTable, const TableObject &foreignKey);

QString formatLayerEntityTitle(const Project &project, const Entity &entity, ModelLayer layer);
QString formatLayerColumnType(const Project &project, const Entity &entity,
                              const TableColumn &column, ModelLayer layer);
QString formatLayerColumnLabel(const Project &project, const Entity &entity,
                               const TableColumn &column, bool isForeignKey,
                               ModelLayer layer);
QString formatConceptualSummary(const Project &project, const Entity &entity,
                                int relationCount);

NotationMarkerSpec resolveNotationMarkers(NotationKind notation,
                                          bool uniqueSource,
                                          bool nullable,
                                          bool identifying);

QJsonArray diagramsToJson(const QVector<DiagramCanvas> &diagrams);
QVector<DiagramCanvas> diagramsFromJson(const QJsonArray &array);

QJsonObject logicalMetaToJson(const QHash<EntityId, LogicalEntityMeta> &meta);
QHash<EntityId, LogicalEntityMeta> logicalMetaFromJson(const QJsonObject &obj);

} // namespace quesail::er
