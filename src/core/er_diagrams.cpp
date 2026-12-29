// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/er_diagrams.hpp"

#include "quesail/er_model.hpp"
#include "quesail/i18n.hpp"

#include <QJsonValue>
#include <QUuid>
#include <algorithm>
#include <cmath>

namespace quesail::er {
namespace {

QString newDiagramId() {
    return QUuid::createUuid().toString(QUuid::WithoutBraces);
}

QSet<EntityId> allActiveEntityIds(const Project &project) {
    QSet<EntityId> ids;
    for (int i = 0; i < project.entities.size(); ++i) {
        const Entity &entity = project.entities.at(i);
        if (!entity.removed)
            ids.insert(entity.id);
    }
    return ids;
}

QString firstCommentLine(const QString &comment) {
    const QString trimmed = comment.trimmed();
    if (trimmed.isEmpty())
        return {};
    const int nl = trimmed.indexOf(QLatin1Char('\n'));
    return nl >= 0 ? trimmed.left(nl).trimmed() : trimmed;
}

} // namespace

QString modelLayerKey(ModelLayer layer) {
    switch (layer) {
    case ModelLayer::Logical: return QStringLiteral("logical");
    case ModelLayer::Conceptual: return QStringLiteral("conceptual");
    case ModelLayer::Physical:
    default: return QStringLiteral("physical");
    }
}

ModelLayer modelLayerFromKey(const QString &key) {
    const QString k = key.trimmed().toLower();
    if (k == QLatin1String("logical"))
        return ModelLayer::Logical;
    if (k == QLatin1String("conceptual"))
        return ModelLayer::Conceptual;
    return ModelLayer::Physical;
}

QString modelLayerDisplayName(ModelLayer layer) {
    switch (layer) {
    case ModelLayer::Logical: return quesail::trText(QStringLiteral("逻辑"));
    case ModelLayer::Conceptual: return quesail::trText(QStringLiteral("概念"));
    case ModelLayer::Physical:
    default: return quesail::trText(QStringLiteral("物理"));
    }
}

QString notationKindKey(NotationKind notation) {
    switch (notation) {
    case NotationKind::Idef1x: return QStringLiteral("idef1x");
    case NotationKind::Uml: return QStringLiteral("uml");
    case NotationKind::CrowsFoot:
    default: return QStringLiteral("crows_foot");
    }
}

NotationKind notationKindFromKey(const QString &key) {
    const QString k = key.trimmed().toLower();
    if (k == QLatin1String("idef1x"))
        return NotationKind::Idef1x;
    if (k == QLatin1String("uml"))
        return NotationKind::Uml;
    return NotationKind::CrowsFoot;
}

QString notationKindDisplayName(NotationKind notation) {
    switch (notation) {
    case NotationKind::Idef1x: return QStringLiteral("IDEF1X");
    case NotationKind::Uml: return QStringLiteral("UML");
    case NotationKind::CrowsFoot:
    default: return QStringLiteral("Crow's Foot");
    }
}

QString ensureDefaultDiagram(Project &project) {
    if (project.diagrams.isEmpty()) {
        DiagramCanvas canvas;
        canvas.id = newDiagramId();
        canvas.name = quesail::trText(QStringLiteral("主画布"));
        canvas.entityIds = allActiveEntityIds(project);
        for (int i = 0; i < project.entities.size(); ++i) {
            const Entity &e = project.entities.at(i);
            if (!e.removed && e.position.has_value())
                canvas.positions.insert(e.id, *e.position);
        }
        project.diagrams.push_back(std::move(canvas));
        project.activeDiagramId = project.diagrams.first().id;
        return project.activeDiagramId;
    }

    for (int i = 0; i < project.diagrams.size(); ++i) {
        if (project.diagrams.at(i).id == project.activeDiagramId)
            return project.activeDiagramId;
    }
    project.activeDiagramId = project.diagrams.first().id;
    return project.activeDiagramId;
}

DiagramCanvas &createDiagram(Project &project, const QString &name,
                             const QSet<EntityId> &entityIds) {
    DiagramCanvas canvas;
    canvas.id = newDiagramId();
    const QString trimmed = name.trimmed();
    canvas.name = trimmed.isEmpty()
        ? quesail::trText(QStringLiteral("画布 %1")).arg(int(project.diagrams.size()) + 1)
        : trimmed;
    canvas.entityIds = entityIds;
    project.diagrams.push_back(std::move(canvas));
    project.activeDiagramId = project.diagrams.last().id;
    return project.diagrams.last();
}

bool renameDiagram(Project &project, const QString &diagramId, const QString &newName) {
    const QString trimmed = newName.trimmed();
    if (trimmed.isEmpty())
        return false;
    for (int i = 0; i < project.diagrams.size(); ++i) {
        if (project.diagrams[i].id == diagramId) {
            project.diagrams[i].name = trimmed;
            return true;
        }
    }
    return false;
}

bool deleteDiagram(Project &project, const QString &diagramId) {
    if (int(project.diagrams.size()) <= 1)
        return false;
    int found = -1;
    for (int i = 0; i < project.diagrams.size(); ++i) {
        if (project.diagrams.at(i).id == diagramId) {
            found = i;
            break;
        }
    }
    if (found < 0)
        return false;
    project.diagrams.removeAt(found);
    if (project.activeDiagramId == diagramId) {
        const int nextIdx = std::min(found, int(project.diagrams.size()) - 1);
        project.activeDiagramId = project.diagrams.at(nextIdx).id;
    }
    return true;
}

bool assignEntitiesToDiagram(Project &project, const QString &diagramId,
                             const QSet<EntityId> &entityIds) {
    for (int i = 0; i < project.diagrams.size(); ++i) {
        if (project.diagrams[i].id == diagramId) {
            project.diagrams[i].entityIds = entityIds;
            for (auto it = project.diagrams[i].positions.begin();
                 it != project.diagrams[i].positions.end();) {
                if (!entityIds.contains(it.key()))
                    it = project.diagrams[i].positions.erase(it);
                else
                    ++it;
            }
            return true;
        }
    }
    return false;
}

const DiagramCanvas *activeDiagram(const Project &project) {
    if (project.diagrams.isEmpty())
        return nullptr;
    for (int i = 0; i < project.diagrams.size(); ++i) {
        if (project.diagrams.at(i).id == project.activeDiagramId)
            return &project.diagrams.at(i);
    }
    return &project.diagrams.first();
}

DiagramCanvas *activeDiagramMutable(Project &project) {
    if (project.diagrams.isEmpty())
        return nullptr;
    for (int i = 0; i < project.diagrams.size(); ++i) {
        if (project.diagrams[i].id == project.activeDiagramId)
            return &project.diagrams[i];
    }
    return &project.diagrams.first();
}

QVector<int> activeDiagramEntities(const Project &project, const Graph &graph) {
    const DiagramCanvas *canvas = activeDiagram(project);
    if (!canvas)
        return graph.active;
    QVector<int> subset;
    subset.reserve(graph.active.size());
    for (int i = 0; i < graph.active.size(); ++i) {
        const int idx = graph.active.at(i);
        if (idx >= 0 && idx < int(project.entities.size())) {
            const Entity &entity = project.entities.at(idx);
            if (!entity.removed && canvas->entityIds.contains(entity.id))
                subset.push_back(idx);
        }
    }
    return subset;
}

bool entityInActiveDiagram(const Project &project, EntityId entityId) {
    const DiagramCanvas *canvas = activeDiagram(project);
    if (!canvas)
        return true;
    return canvas->entityIds.contains(entityId);
}

std::optional<QPointF> canvasPosition(const Project &project, EntityId entityId) {
    if (const DiagramCanvas *canvas = activeDiagram(project)) {
        const auto it = canvas->positions.constFind(entityId);
        if (it != canvas->positions.cend())
            return it.value();
    }
    for (int i = 0; i < project.entities.size(); ++i) {
        const Entity &e = project.entities.at(i);
        if (e.id == entityId && e.position.has_value())
            return *e.position;
    }
    return std::nullopt;
}

void saveCanvasPosition(Project &project, EntityId entityId, const QPointF &position) {
    if (DiagramCanvas *canvas = activeDiagramMutable(project)) {
        canvas->positions.insert(entityId, position);
    }
    for (int i = 0; i < project.entities.size(); ++i) {
        if (project.entities[i].id == entityId) {
            project.entities[i].position = position;
            break;
        }
    }
}

void clearActiveCanvasPositions(Project &project) {
    if (DiagramCanvas *canvas = activeDiagramMutable(project)) {
        canvas->positions.clear();
        for (int i = 0; i < project.entities.size(); ++i) {
            if (canvas->entityIds.contains(project.entities[i].id))
                project.entities[i].position.reset();
        }
        return;
    }
    for (int i = 0; i < project.entities.size(); ++i)
        project.entities[i].position.reset();
}

QString conceptualDomainType(const QString &physicalType) {
    const QString t = physicalType.trimmed().toLower();
    if (t.isEmpty())
        return QStringLiteral("Value");
    if (t.contains(QLatin1String("bool")) || t == QLatin1String("bit"))
        return QStringLiteral("Boolean");
    if (t.contains(QLatin1String("json")) || t.contains(QLatin1String("xml")))
        return QStringLiteral("Document");
    if (t.contains(QLatin1String("uuid")) || t.contains(QLatin1String("guid")))
        return QStringLiteral("Identifier");
    if (t.contains(QLatin1String("blob")) || t.contains(QLatin1String("bytea")) ||
        t.contains(QLatin1String("binary")) || t.contains(QLatin1String("varbinary")))
        return QStringLiteral("Binary");
    if (t.contains(QLatin1String("timestamp")) || t.contains(QLatin1String("datetime")))
        return QStringLiteral("DateTime");
    if (t.contains(QLatin1String("date")))
        return QStringLiteral("Date");
    if (t.contains(QLatin1String("time")))
        return QStringLiteral("Time");
    if (t.contains(QLatin1String("dec")) || t.contains(QLatin1String("numeric")) ||
        t.contains(QLatin1String("money")) || t.contains(QLatin1String("number")))
        return QStringLiteral("Decimal");
    if (t.contains(QLatin1String("float")) || t.contains(QLatin1String("double")) ||
        t.contains(QLatin1String("real")))
        return QStringLiteral("Real");
    if (t.contains(QLatin1String("int")) || t.contains(QLatin1String("serial")))
        return QStringLiteral("Integer");
    if (t.contains(QLatin1String("char")) || t.contains(QLatin1String("text")) ||
        t.contains(QLatin1String("clob")) || t.contains(QLatin1String("string")))
        return QStringLiteral("Text");
    return physicalType.trimmed();
}

bool isIdentifyingForeignKey(const TableDefinition &childTable, const TableObject &foreignKey) {
    if (foreignKey.kind != TableObjectKind::ForeignKey || foreignKey.columns.isEmpty())
        return false;
    QSet<QString> pkCols;
    for (int i = 0; i < childTable.columns.size(); ++i) {
        const TableColumn &col = childTable.columns.at(i);
        if (col.primaryKey > 0)
            pkCols.insert(col.name.toCaseFolded());
    }
    if (pkCols.isEmpty())
        return false;
    for (int i = 0; i < foreignKey.columns.size(); ++i) {
        if (!pkCols.contains(foreignKey.columns.at(i).toCaseFolded()))
            return false;
    }
    return true;
}

QString formatLayerEntityTitle(const Project &project, const Entity &entity, ModelLayer layer) {
    const bool isView = entity.table.node.kind == QLatin1String("view");
    const QString viewPrefix = isView ? (quesail::trText(QStringLiteral("视图")) + QStringLiteral(" · ")) : QString();
    if (layer == ModelLayer::Physical) {
        return viewPrefix + displayName(entity.table.node, project.driver);
    }
    const auto metaIt = project.logicalMeta.constFind(entity.id);
    if (metaIt != project.logicalMeta.cend() && !metaIt->logicalTableName.trimmed().isEmpty()) {
        return viewPrefix + metaIt->logicalTableName.trimmed();
    }
    const QString cmt = firstCommentLine(entity.table.comment);
    if (!cmt.isEmpty())
        return viewPrefix + cmt;
    return viewPrefix + entity.table.node.object;
}

QString formatLayerColumnType(const Project &project, const Entity &entity,
                              const TableColumn &column, ModelLayer layer) {
    if (layer == ModelLayer::Conceptual)
        return {};
    if (layer == ModelLayer::Physical)
        return column.type;
    const auto metaIt = project.logicalMeta.constFind(entity.id);
    if (metaIt != project.logicalMeta.cend()) {
        const QString customDomain = metaIt->domainTypes.value(column.name).trimmed();
        if (!customDomain.isEmpty())
            return customDomain;
    }
    return conceptualDomainType(column.type);
}

QString formatLayerColumnLabel(const Project &project, const Entity &entity,
                               const TableColumn &column, bool isForeignKey,
                               ModelLayer layer) {
    if (layer == ModelLayer::Physical) {
        QStringList flags;
        if (column.primaryKey > 0)
            flags << QStringLiteral("PK");
        if (isForeignKey)
            flags << QStringLiteral("FK");
        if (!column.nullable)
            flags << QStringLiteral("NOT NULL");
        if (column.autoIncrement)
            flags << QStringLiteral("AUTO");
        const QString flagText = flags.isEmpty() ? QString() : (QStringLiteral(" [") + flags.join(QStringLiteral(", ")) + QLatin1Char(']'));
        return QStringLiteral("%1 : %2%3").arg(column.name, column.type, flagText);
    }

    QString logicalName;
    const auto metaIt = project.logicalMeta.constFind(entity.id);
    if (metaIt != project.logicalMeta.cend())
        logicalName = metaIt->logicalColumnNames.value(column.name).trimmed();
    if (logicalName.isEmpty())
        logicalName = firstCommentLine(column.comment);
    if (logicalName.isEmpty())
        logicalName = column.name;

    if (layer == ModelLayer::Conceptual) {
        QString role;
        if (column.primaryKey > 0)
            role = QStringLiteral(" [PK]");
        else if (isForeignKey)
            role = QStringLiteral(" [FK]");
        return logicalName + role;
    }

    QStringList roleTags;
    if (column.primaryKey > 0)
        roleTags << QStringLiteral("PK");
    if (isForeignKey)
        roleTags << QStringLiteral("FK");
    const QString domain = formatLayerColumnType(project, entity, column, ModelLayer::Logical);
    const QString prefix = roleTags.isEmpty() ? QString() : (QStringLiteral(" [") + roleTags.join(QStringLiteral(", ")) + QLatin1Char(']'));
    return QStringLiteral("%1 : %2%3").arg(logicalName, domain, prefix);
}

QString formatConceptualSummary(const Project &project, const Entity &entity,
                                int relationCount) {
    QStringList pkNames;
    for (int i = 0; i < entity.table.columns.size(); ++i) {
        const TableColumn &col = entity.table.columns.at(i);
        if (col.primaryKey > 0) {
            const auto metaIt = project.logicalMeta.constFind(entity.id);
            const QString logical = (metaIt != project.logicalMeta.cend())
                ? metaIt->logicalColumnNames.value(col.name).trimmed()
                : QString();
            pkNames << (logical.isEmpty() ? col.name : logical);
        }
    }
    const QString pkPart = pkNames.isEmpty()
        ? quesail::trText(QStringLiteral("无主键"))
        : quesail::trText(QStringLiteral("主键: %1")).arg(pkNames.join(QStringLiteral(", ")));
    return quesail::trText(QStringLiteral("%1 · %2 条关系")).arg(pkPart).arg(relationCount);
}

NotationMarkerSpec resolveNotationMarkers(NotationKind notation,
                                          bool uniqueSource,
                                          bool nullable,
                                          bool identifying) {
    NotationMarkerSpec spec;
    spec.identifying = identifying;
    switch (notation) {
    case NotationKind::Idef1x:
        spec.dashed = !identifying;
        spec.dotOnSource = true;
        spec.sourceSymbol = uniqueSource ? (nullable ? QStringLiteral("Z") : QStringLiteral("1"))
                                         : (nullable ? QStringLiteral("0..*") : QStringLiteral("P"));
        spec.targetSymbol = nullable ? QStringLiteral("diamond") : QStringLiteral("plain");
        spec.sourceLabel = uniqueSource ? (nullable ? QStringLiteral("Z") : QStringLiteral("1"))
                                        : (nullable ? QStringLiteral("0..*") : QStringLiteral("P"));
        spec.targetLabel = nullable ? QStringLiteral("0..1") : QStringLiteral("1");
        break;
    case NotationKind::Uml:
        spec.dashed = !identifying;
        spec.dotOnSource = false;
        spec.sourceSymbol = QStringLiteral("uml-end");
        spec.targetSymbol = QStringLiteral("uml-end");
        if (uniqueSource) {
            spec.sourceLabel = nullable ? QStringLiteral("0..1") : QStringLiteral("1");
        } else {
            spec.sourceLabel = nullable ? QStringLiteral("0..*") : QStringLiteral("1..*");
        }
        spec.targetLabel = nullable ? QStringLiteral("0..1") : QStringLiteral("1");
        break;
    case NotationKind::CrowsFoot:
    default:
        spec.dashed = !identifying;
        spec.dotOnSource = false;
        spec.sourceSymbol = uniqueSource
            ? (nullable ? QStringLiteral("zero-one") : QStringLiteral("one"))
            : (nullable ? QStringLiteral("zero-many") : QStringLiteral("one-many"));
        spec.targetSymbol = nullable ? QStringLiteral("zero-one") : QStringLiteral("one");
        spec.sourceLabel = uniqueSource
            ? (nullable ? QStringLiteral("0..1") : QStringLiteral("1"))
            : QStringLiteral("N");
        spec.targetLabel = nullable ? QStringLiteral("0..1") : QStringLiteral("1");
        break;
    }
    return spec;
}

QJsonArray diagramsToJson(const QVector<DiagramCanvas> &diagrams) {
    QJsonArray arr;
    for (int i = 0; i < diagrams.size(); ++i) {
        const DiagramCanvas &d = diagrams.at(i);
        QJsonArray ids;
        QList<EntityId> sortedIds = d.entityIds.values();
        std::sort(sortedIds.begin(), sortedIds.end());
        for (int j = 0; j < sortedIds.size(); ++j)
            ids.append(int(sortedIds.at(j)));

        QJsonObject positionsObj;
        QList<EntityId> sortedPosKeys = d.positions.keys();
        std::sort(sortedPosKeys.begin(), sortedPosKeys.end());
        for (int j = 0; j < sortedPosKeys.size(); ++j) {
            const EntityId eid = sortedPosKeys.at(j);
            const QPointF pt = d.positions.value(eid);
            positionsObj.insert(QString::number(eid), QJsonArray{pt.x(), pt.y()});
        }

        QJsonObject obj;
        obj.insert(QStringLiteral("id"), d.id);
        obj.insert(QStringLiteral("name"), d.name);
        obj.insert(QStringLiteral("entityIds"), ids);
        obj.insert(QStringLiteral("positions"), positionsObj);
        if (!d.note.isEmpty())
            obj.insert(QStringLiteral("note"), d.note);
        arr.append(obj);
    }
    return arr;
}

QVector<DiagramCanvas> diagramsFromJson(const QJsonArray &array) {
    QVector<DiagramCanvas> result;
    result.reserve(array.size());
    for (int i = 0; i < array.size(); ++i) {
        if (!array.at(i).isObject())
            continue;
        const QJsonObject obj = array.at(i).toObject();
        DiagramCanvas d;
        d.id = obj.value(QStringLiteral("id")).toString().trimmed();
        if (d.id.isEmpty())
            d.id = newDiagramId();
        d.name = obj.value(QStringLiteral("name")).toString().trimmed();
        if (d.name.isEmpty())
            d.name = quesail::trText(QStringLiteral("画布 %1")).arg(i + 1);
        d.note = obj.value(QStringLiteral("note")).toString();
        const QJsonArray ids = obj.value(QStringLiteral("entityIds")).toArray();
        for (int j = 0; j < ids.size(); ++j) {
            const int eid = ids.at(j).toInt();
            if (eid > 0)
                d.entityIds.insert(EntityId(eid));
        }
        const QJsonObject posObj = obj.value(QStringLiteral("positions")).toObject();
        for (auto it = posObj.constBegin(); it != posObj.constEnd(); ++it) {
            bool ok = false;
            const uint eid = it.key().toUInt(&ok);
            const QJsonArray pair = it.value().toArray();
            if (ok && eid > 0 && pair.size() == 2 && pair.at(0).isDouble() && pair.at(1).isDouble()) {
                const double x = pair.at(0).toDouble();
                const double y = pair.at(1).toDouble();
                if (std::isfinite(x) && std::isfinite(y) && std::abs(x) < 1e8 && std::abs(y) < 1e8)
                    d.positions.insert(EntityId(eid), QPointF(x, y));
            }
        }
        result.push_back(std::move(d));
    }
    return result;
}

QJsonObject logicalMetaToJson(const QHash<EntityId, LogicalEntityMeta> &meta) {
    QJsonObject root;
    QList<EntityId> keys = meta.keys();
    std::sort(keys.begin(), keys.end());
    for (int i = 0; i < keys.size(); ++i) {
        const EntityId eid = keys.at(i);
        const LogicalEntityMeta &entry = meta.value(eid);
        QJsonObject obj;
        if (!entry.logicalTableName.isEmpty())
            obj.insert(QStringLiteral("logicalTableName"), entry.logicalTableName);
        if (!entry.logicalColumnNames.isEmpty()) {
            QJsonObject colNames;
            for (auto it = entry.logicalColumnNames.constBegin(); it != entry.logicalColumnNames.constEnd(); ++it) {
                if (!it.value().isEmpty())
                    colNames.insert(it.key(), it.value());
            }
            obj.insert(QStringLiteral("logicalColumnNames"), colNames);
        }
        if (!entry.domainTypes.isEmpty()) {
            QJsonObject domains;
            for (auto it = entry.domainTypes.constBegin(); it != entry.domainTypes.constEnd(); ++it) {
                if (!it.value().isEmpty())
                    domains.insert(it.key(), it.value());
            }
            obj.insert(QStringLiteral("domainTypes"), domains);
        }
        if (!obj.isEmpty())
            root.insert(QString::number(eid), obj);
    }
    return root;
}

QHash<EntityId, LogicalEntityMeta> logicalMetaFromJson(const QJsonObject &obj) {
    QHash<EntityId, LogicalEntityMeta> result;
    for (auto it = obj.constBegin(); it != obj.constEnd(); ++it) {
        bool ok = false;
        const uint eid = it.key().toUInt(&ok);
        if (!ok || eid == 0 || !it.value().isObject())
            continue;
        const QJsonObject item = it.value().toObject();
        LogicalEntityMeta entry;
        entry.logicalTableName = item.value(QStringLiteral("logicalTableName")).toString();
        const QJsonObject colNames = item.value(QStringLiteral("logicalColumnNames")).toObject();
        for (auto cit = colNames.constBegin(); cit != colNames.constEnd(); ++cit)
            entry.logicalColumnNames.insert(cit.key(), cit.value().toString());
        const QJsonObject domains = item.value(QStringLiteral("domainTypes")).toObject();
        for (auto dit = domains.constBegin(); dit != domains.constEnd(); ++dit)
            entry.domainTypes.insert(dit.key(), dit.value().toString());
        result.insert(EntityId(eid), std::move(entry));
    }
    return result;
}

} // namespace quesail::er
