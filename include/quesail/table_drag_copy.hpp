// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/background_tasks.hpp"
#include "quesail/cancellation.hpp"
#include "quesail/table_design.hpp"
#include "quesail/types.hpp"

#include <QHash>
#include <QMetaType>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QVector>

namespace quesail {

struct TableCopySeed {
    QString sourceProfileId;
    QString sourceDatabase;
    QString sourceSchema;
    QStringList sourceTables;
    QString targetProfileId;
    QString targetDatabase;
    QString targetSchema;
    bool fromClipboard = false;
};

enum class TableCopyMode {
    SchemaAndData = 0,
    SchemaOnly = 1,
    DataOnly = 2
};

enum class TableCopyConflictPolicy {
    AutoRename = 0,
    SkipExisting = 1,
    DropAndRecreate = 2,
    TruncateAndOverwrite = 3
};

enum class TableCopyExternalFkPolicy {
    StripExternalForeignKeys = 0,
    IncludeMissingParentsSchemaAndData = 1,
    IncludeMissingParentsSchemaOnly = 2,
    KeepExternalForeignKeys = 3
};

struct TableCopyForeignKeyEdge {
    QString constraintName;
    QString childTable;
    QString parentSchema;
    QString parentTable;
    QStringList childColumns;
    QStringList parentColumns;
    bool isSelfReference = false;
    bool parentInSelection = false;
    bool parentExistsInTarget = false;
};

struct TableCopyMissingParent {
    QString schema;
    QString tableName;
    QStringList referencedByTables;
    int depth = 1; // 1 = direct parent, 2+ = transitive ancestor
    qint64 estimatedRows = -1;
    bool selectedForCascade = false;
};

struct TableCopyTableEntry {
    QString sourceTable;
    QString targetTable;
    bool include = true;
    bool cascadeParent = false;
    bool schemaOnlyOverride = false;
    bool targetExists = false;
    qint64 estimatedRows = -1;
    QStringList dependsOnTables;
    QStringList missingExternalParents;
};

struct TableCopyDependencyReport {
    bool valid = false;
    bool sameEngineFamily = false;
    bool sameScope = false;
    QString strategyLabel;
    QString strategyDetail;
    QVector<TableCopyTableEntry> entries;
    QVector<TableCopyForeignKeyEdge> foreignKeys;
    QVector<TableCopyMissingParent> missingExternalParents;
    QStringList topologicalOrder;
    QVector<QStringList> circularForeignKeyCycles;
    QStringList targetExistingTables;
    QStringList warnings;
    QString error;
};

struct TableCopyRequest {
    ConnectionProfile source;
    ConnectionProfile target;
    QString sourceDatabase;
    QString sourceSchema;
    QString targetDatabase;
    QString targetSchema;
    QVector<TableCopyTableEntry> tables;
    TableCopyMode mode = TableCopyMode::SchemaAndData;
    TableCopyConflictPolicy conflictPolicy = TableCopyConflictPolicy::SkipExisting;
    TableCopyExternalFkPolicy externalFkPolicy = TableCopyExternalFkPolicy::StripExternalForeignKeys;
    bool includeTriggers = false;
    bool continueOnError = true;
    int batchSize = 2000;
    int concurrency = 1;
};

struct TableCopyReport {
    bool succeeded = false;
    bool partial = false;
    bool cancelled = false;
    bool usedHomogeneousClone = true;
    int tablesCopied = 0;
    int tablesSkipped = 0;
    int tablesFailed = 0;
    int foreignKeysApplied = 0;
    int foreignKeysStripped = 0;
    qint64 totalRowsCopied = 0;
    qint64 elapsedMs = 0;
    QString summary;
    QStringList warnings;
    QStringList errors;
};

/** Capability-driven check for whether a database kind can act as drag-copy / cross-DB paste source. */
bool canUseTableDragCopySource(DatabaseKind kind);

/** Capability-driven check for whether a database kind can act as drag-copy / cross-DB paste target. */
bool canUseTableDragCopyTarget(DatabaseKind kind);

/** Returns a collision-free copy name such as orders_copy, orders_copy_2, ... (case-insensitive check). */
QString suggestCopiedTableName(const QString &sourceName, const QSet<QString> &existingLower);

/** Strips inline SQLite FOREIGN KEY clauses referencing tables not in allowedTargetsLower, and rewrites table renames. */
QString stripSqliteExternalForeignKeys(const QString &createTableSql,
                                       const QSet<QString> &allowedTargetsLower,
                                       bool stripExternal,
                                       const QHash<QString, QString> &tableRenames = {},
                                       int *strippedCountOut = nullptr);

/** Pure in-memory FK dependency graph, cycle detection, topological ordering, and missing-parent closure analyzer. */
TableCopyDependencyReport analyzeTableCopyDependenciesFromDefinitions(
    const QHash<QString, TableDefinition> &definitionsByTableLower,
    const QStringList &selectedTables,
    const QStringList &targetExistingTables,
    bool sameScope,
    DatabaseKind sourceKind,
    DatabaseKind targetKind,
    const QHash<QString, qint64> &estimatedRowsByLower = {});

/** Connects to source & target scopes to inspect FK dependencies, target collisions, and missing external parents. */
TableCopyDependencyReport analyzeTableCopyDependencies(
    const ConnectionProfile &source,
    const QString &sourceDatabase,
    const QString &sourceSchema,
    const QStringList &sourceTables,
    const ConnectionProfile &target,
    const QString &targetDatabase,
    const QString &targetSchema,
    const Cancellation &cancel = cancellation());

/** Executes single/multi-table copy across homogeneous or heterogeneous databases with FK & conflict handling. */
TableCopyReport executeTableCopy(const TableCopyRequest &request,
                                 const TaskContext &task = {});

QString tableCopyModeLabel(TableCopyMode mode);
QString tableCopyConflictPolicyLabel(TableCopyConflictPolicy policy);
QString tableCopyExternalFkPolicyLabel(TableCopyExternalFkPolicy policy);

} // namespace quesail

Q_DECLARE_METATYPE(quesail::TableCopySeed)
Q_DECLARE_METATYPE(quesail::TableCopyDependencyReport)
Q_DECLARE_METATYPE(quesail::TableCopyReport)
