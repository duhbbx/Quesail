// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "er_diagrams.hpp"
#include "table_design.hpp"
#include <QJsonArray>
#include <QPair>
#include <QPointF>
#include <QRectF>
#include <QSet>
#include <QHash>
#include <QVector>
#include <optional>

namespace quesail::er {
constexpr int maxEntities = 100000;
constexpr qint64 maxProjectBytes = 512LL * 1024 * 1024;

enum class LayoutKind { GravityGrid, Grid, DependencyLayers };
enum class GroupKind { Prefix, Schema, Custom };

struct Entity {
    EntityId id = 0;
    TableDefinition table;
    std::optional<TableDefinition> baseline;
    QString group;
    std::optional<QPointF> position;
    bool removed = false;
};

struct Project {
    QString title = "ER 模型";
    QString profileId, database, schema;
    DatabaseKind driver = DatabaseKind::SQLite;
    DatabaseVersion version = DatabaseVersion::Auto;
    LayoutKind layout = LayoutKind::GravityGrid;
    GroupKind grouping = GroupKind::Prefix;
    ModelLayer activeLayer = ModelLayer::Physical;
    NotationKind notation = NotationKind::CrowsFoot;
    QVector<DiagramCanvas> diagrams;
    QString activeDiagramId;
    QHash<EntityId, LogicalEntityMeta> logicalMeta;
    QVector<Entity> entities;
    EntityId nextId = 1;
    EntityId add(TableDefinition definition, bool imported = false);
};

struct Edge {
    int from, to, constraint;
    bool uniqueSource = false;
};

struct Graph {
    QVector<int> active;
    QVector<Edge> edges;
    QVector<QVector<int>> incidents;
    QHash<EntityId, int> byId;
    QHash<QString, int> byName;
};

struct StructureDifference { QString object, property, modelValue, databaseValue; };
QVector<StructureDifference> compare(const Project&,const Project&,const Cancellation& cancel = {});
QString nameKey(const CatalogNode&, DatabaseKind);
QString displayName(const CatalogNode&, DatabaseKind);
QString groupName(const Project&, const Entity&);
Graph makeGraph(const Project&);
void replaceEntity(Project&, int index, TableDefinition, QHash<QString,QString> renames = {});
QStringList validate(const Project&, const Graph&, int limit = 50);
QStringList ddl(const Project&, bool changesOnly, const Cancellation& cancel = {});
QString viewBody(const QString& definition, DatabaseKind);
void save(const Project&, const QString& path);
Project open(const QString& path);

struct Group {
    QString name;
    QVector<int> members;
    QRectF bounds;
};
struct Arrangement {
    QVector<QRectF> boxes;
    QVector<Group> groups;
    QRectF bounds;
};

constexpr qreal cardWidth = 440;
constexpr qreal cardHeight = 128;
Arrangement arrange(const Project&, const Graph&);

class SpatialIndex {
public:
    void reset(const Arrangement&);
    void move(int index, const QRectF& before, const QRectF& after);
    QVector<int> intersecting(const QRectF&, const Arrangement&) const;
private:
    QHash<quint64, QVector<int>> buckets_;
};

struct ImportOptions {
    QString schema;
    QString nameContains;
    QStringList exactNames;
    bool includeViews = true;
};

struct ImportResult {
    Project project;
    QStringList notices;
};
bool supportsReverse(DatabaseKind);
ImportResult reverse(Database&, const ConnectionProfile&, const ImportOptions&,
                     const Cancellation&, const std::function<void(int)>& progress = {});
QHash<QString, TableDefinition> prefetchTableDefinitionsByName(
    Database& db,
    const ConnectionProfile& scopedProfile,
    const QString& schema,
    const QVector<CatalogNode>& targets,
    const Cancellation& cancel);
QVector<TableDefinition> readBatchTableDefinitions(
    Database& db,
    const ConnectionProfile& scopedProfile,
    const QString& schema,
    const QVector<CatalogNode>& targets,
    const Cancellation& cancel,
    QStringList* warnings = nullptr);

using LayoutSnapshot = QHash<EntityId, QPointF>;
LayoutSnapshot captureLayoutSnapshot(const Project& project);
void applyLayoutSnapshot(Project& project, const LayoutSnapshot& snapshot);

class LayoutUndoStack {
public:
    explicit LayoutUndoStack(int maxDepth = 50);
    void pushSnapshot(const LayoutSnapshot& beforeState);
    bool canUndo() const { return !undo_.isEmpty(); }
    bool canRedo() const { return !redo_.isEmpty(); }
    std::optional<LayoutSnapshot> undo(const LayoutSnapshot& currentState);
    std::optional<LayoutSnapshot> redo(const LayoutSnapshot& currentState);
    void clear();
private:
    int maxDepth_ = 50;
    QVector<LayoutSnapshot> undo_;
    QVector<LayoutSnapshot> redo_;
};

QString formatErColumnTypeForDiagram(const QString& rawType, int maxChars = 32);
QString formatErPartitionBadge(const TablePartitionSpec& spec);
QStringList extractSqliteTableLevelPrimaryKeys(const QString& createTableSql);

struct ErFkArrowStyle {
    QString sourceEndMarker;
    QString targetEndMarker;
    bool dashed = false;
};

ErFkArrowStyle resolveErFkArrowStyle(bool sourceColumnUnique,
                                     bool sourceColumnNullable,
                                     bool identifying = false);

int mergeCommentsIntoErProject(Project& project,
                               const QHash<QString, QString>& tableCommentsByName,
                               const QHash<QString, QHash<QString, QString>>& columnCommentsByTable);

QString buildPostgresTableInheritsClause(const QStringList& parentTableNames,
                                         const QString& childTableName,
                                         QString* error = nullptr);
QString generateErJoinSelectSql(const Project& project,
                                const QVector<EntityId>& selectedEntityIds,
                                bool uppercaseKeywords = true);
int resolveErRelationTargetEntityIndex(const Project& project,
                                       const QString& referenceSchema,
                                       const QString& referenceTable);

struct ErSearchNavigationState {
    QString query;
    QVector<EntityId> matchedEntityIds;
    int activeMatchIndex = -1;
    bool shouldFocusViewport = false;
};

ErSearchNavigationState updateErDiagramSearchState(const Project& project,
                                                   const QString& query,
                                                   bool searchConfirmed = false);

bool isOneToOneForeignKeyRelationship(const TableDefinition& childTable,
                                      const TableObject& foreignKey);
QString sanitizeErSvgExportXmlText(const QString& rawText);
enum class CrowsFootMultiplicity { ZeroOrOne = 0, ExactlyOne, ZeroOrMore, OneOrMore };
CrowsFootMultiplicity resolveFkChildMultiplicity(bool fkColumnNullable, bool fkColumnUnique);
bool erForeignKeyTargetsTable(const QString &fkTargetSchema,
                              const QString &fkTargetTable,
                              const QString &candidateSchema,
                              const QString &candidateTable,
                              const QString &defaultSchema = QStringLiteral("public"));
QStringList filterErDiagramSourceSchemas(const QStringList &allSchemas,
                                         DatabaseKind kind,
                                         bool includeSystemSchemas = false);
QJsonArray serializeHiddenErRelationships(const QSet<QString> &hiddenEdgeIds);
QSet<QString> parseHiddenErRelationships(const QJsonArray &arr);
int resolveLiveErSchemaColorSlot(const QString &schemaName,
                                 const QString &primarySchema,
                                 bool colorizeOtherSchemas,
                                 int paletteSlotCount = 6);
struct ErCustomDataType {
    QString schema;
    QString name;
    QString baseDefinition;
};
QVector<ErCustomDataType> upsertErCustomDataType(QVector<ErCustomDataType> types,
                                                 const ErCustomDataType &type);
bool validateErDiagramBuildInputs(const QStringList &tableNames,
                                  const QVector<QPair<QString, QString>> &foreignKeyPairs,
                                  QStringList *warningsOut = nullptr);
}
