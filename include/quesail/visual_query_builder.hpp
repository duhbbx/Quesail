// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "database_types.hpp"
#include "table_design.hpp"

#include <QPointF>
#include <QString>
#include <QVector>

namespace quesail {

enum class VisualJoinKind { Inner, Left, Right, Full, Cross };

struct VisualTableNode {
    QString tableId;
    QString schema;
    QString tableName;
    QString alias;
    QPointF canvasPos;
    QVector<TableColumn> columns;
    QVector<TableObject> objects;
};

struct VisualJoinEdge {
    QString leftTableId;
    QString leftColumn;
    QString rightTableId;
    QString rightColumn;
    VisualJoinKind joinKind = VisualJoinKind::Inner;
};

struct VisualSelectColumn {
    QString tableId;
    QString columnName;
    QString aggregate;
    QString outputAlias;
};

struct VisualFilterClause {
    QString tableId;
    QString columnName;
    QString op;
    QString valueSql;
    bool conjunctionOr = false;
};

struct VisualOrderClause {
    QString tableId;
    QString columnName;
    bool descending = false;
};

struct VisualQueryModel {
    QVector<VisualTableNode> tables;
    QVector<VisualJoinEdge> joins;
    QVector<VisualSelectColumn> columns;
    QVector<VisualFilterClause> filters;
    QVector<VisualOrderClause> orders;
    bool distinct = false;
    int limit = 200;
};

/**
 * @brief Infers candidate JOIN edges from foreign-key constraints present on tables in the canvas.
 */
QVector<VisualJoinEdge> inferForeignKeyJoins(const QVector<VisualTableNode> &tables);

/**
 * @brief Generates a dialect-aware SQL SELECT query from a visual query model.
 */
QString buildVisualQuerySql(const VisualQueryModel &model, DatabaseKind dialect);
QString buildVisualJoinClauseSql(DatabaseKind kind,
                                 const QString &joinType,
                                 const QString &rightTableSql,
                                 const QString &rightAlias,
                                 const QString &onCondition,
                                 const QString &sqlServerJoinHint = {});

} // namespace quesail
