// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "database_types.hpp"
#include "table_design.hpp"
#include <QMetaType>
#include <QString>
#include <QVariant>
#include <QVector>
#include <tuple>

namespace quesail {

/**
 * Describes a foreign-key navigation jump from a source table/column cell
 * to either a referenced parent table (isOutgoing = true) or a referencing child
 * table (isOutgoing = false).
 */
struct FkJumpTarget {
    QString constraintName;
    QString sourceTable;
    QString sourceColumn;
    QString targetSchema;
    QString targetTable;
    QString targetColumn;
    QString filterSql;
    bool isOutgoing = true;

    bool operator==(const FkJumpTarget &other) const {
        return std::tie(constraintName, sourceTable, sourceColumn,
                        targetSchema, targetTable, targetColumn,
                        filterSql, isOutgoing) ==
               std::tie(other.constraintName, other.sourceTable, other.sourceColumn,
                        other.targetSchema, other.targetTable, other.targetColumn,
                        other.filterSql, other.isOutgoing);
    }

    bool operator!=(const FkJumpTarget &other) const { return !(*this == other); }
};

/**
 * Inspects tableDef.objects for ForeignKey definitions matching columnName
 * (case-insensitively) inside obj.columns and builds safe, dialect-quoted
 * SELECT * FROM ... WHERE <refCol> = <literal> navigation targets.
 */
QVector<FkJumpTarget> findOutgoingFkJumps(const TableDefinition &tableDef,
                                          const QString &columnName,
                                          const QVariant &cellValue,
                                          DatabaseKind dialect);

/**
 * Inspects allTables for child tables referencing targetTableName on columnName
 * (or the target table's primary key when columnName is empty or omitted by FK
 * metadata), producing reverse-lookup WHERE predicates (e.g. "col" = 42).
 */
QVector<FkJumpTarget> findIncomingFkReferences(const QVector<TableDefinition> &allTables,
                                               const QString &targetTableName,
                                               const QString &columnName,
                                               const QVariant &cellValue,
                                               DatabaseKind dialect);

QString buildCompositeFkJumpFilterSql(const QStringList &targetColumns,
                                      const QVector<QVariant> &cellValues,
                                      DatabaseKind dialect);

QString buildTypedCompositeFkJumpFilterSql(const QStringList &targetColumns,
                                           const QStringList &columnTypes,
                                           const QVector<QVariant> &cellValues,
                                           DatabaseKind dialect);

struct TableRelationEdge {
    bool outgoing = true;
    QString constraintName;
    QString sourceTable;
    QStringList sourceColumns;
    QString targetTable;
    QStringList targetColumns;
};
QVector<TableRelationEdge> collectBidirectionalTableRelations(const QVector<TableDefinition> &allTables,
                                                              const QString &tableName);
QString buildMultiValueFkInPredicate(const QString &targetColumn,
                                     const QStringList &rawValues,
                                     DatabaseKind dialect,
                                     bool numericValues = false,
                                     int maxValues = 500);
QString formatFkCellWithDisplayLabel(const QVariant &rawKeyValue,
                                      const QString &displayLabel,
                                      int maxLabelChars = 64);

struct RelatedDataExportStep {
    int depth = 0;
    QString tableName;
    QString viaRelation;
    QString selectSql;
};
struct RelatedDataExportPlan {
    QVector<RelatedDataExportStep> steps;
    bool cycleDetected = false;
    bool truncated = false;
};
RelatedDataExportPlan planRelatedDataExport(const QVector<TableDefinition> &allTables,
                                            const QString &rootTable,
                                            const QString &rootKeyColumn,
                                            const QStringList &rootKeyValues,
                                            DatabaseKind dialect,
                                            int maxDepth = 3,
                                            int maxTables = 32);

struct SuggestedForeignKey {
    QString sourceTable;
    QString sourceColumn;
    QString targetTable;
    QString targetColumn;
    int confidence = 0; // 0..100
    QString rationale;
    QString alterAddSql;
};
QVector<SuggestedForeignKey> suggestMissingForeignKeys(const QVector<TableDefinition> &tables,
                                                       DatabaseKind dialect,
                                                       int minConfidence = 70,
                                                       int maxSuggestions = 200);

QString buildFkRelatedFieldFilterSql(DatabaseKind dialect,
                                     const QString &childAlias,
                                     const QString &childFkColumn,
                                     const QString &parentSchema,
                                     const QString &parentTable,
                                     const QString &parentPkColumn,
                                     const QString &parentFilterColumn,
                                     const QString &searchValue,
                                     bool containsMatch = true);
QString formatCrossSchemaFkTargetLabel(const QString &currentSchema,
                                       const QString &targetSchema,
                                       const QString &targetTable,
                                       const QString &targetColumn);

} // namespace quesail

Q_DECLARE_METATYPE(quesail::FkJumpTarget)
