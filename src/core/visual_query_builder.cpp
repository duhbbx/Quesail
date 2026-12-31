#include "quesail/visual_query_builder.hpp"
#include "quesail/i18n.hpp"
#include "quesail/catalog.hpp"

#include <QHash>
#include <QSet>
#include <QStringList>
#include <algorithm>

namespace quesail {
namespace {

struct ResolvedTable {
    QString tableId;
    QString fromSql;
    QString qualifierSql;
};

QString joinKeyword(VisualJoinKind kind) {
    static constexpr struct { VisualJoinKind kind; const char *kw; } kTable[] = {
        {VisualJoinKind::Inner, "INNER JOIN"},
        {VisualJoinKind::Left, "LEFT JOIN"},
        {VisualJoinKind::Right, "RIGHT JOIN"},
        {VisualJoinKind::Full, "FULL OUTER JOIN"},
        {VisualJoinKind::Cross, "CROSS JOIN"},
    };
    for (int i = 0; i < int(sizeof(kTable) / sizeof(kTable[0])); ++i) {
        if (kTable[i].kind == kind)
            return QString::fromLatin1(kTable[i].kw);
    }
    return QStringLiteral("INNER JOIN");
}

VisualJoinKind flipJoinKind(VisualJoinKind kind) {
    if (kind == VisualJoinKind::Left)
        return VisualJoinKind::Right;
    if (kind == VisualJoinKind::Right)
        return VisualJoinKind::Left;
    return kind;
}

QString qualifiedTableName(const VisualTableNode &node, DatabaseKind dialect) {
    const auto tablePart = quoteIdentifier(node.tableName.trimmed(), dialect);
    const auto schema = node.schema.trimmed();
    if (schema.isEmpty())
        return tablePart;
    return quoteIdentifier(schema, dialect) + QLatin1Char('.') + tablePart;
}

QString qualifyColumnRef(const QHash<QString, ResolvedTable> &tableMap, const QString &tableId,
                         const QString &columnName, DatabaseKind dialect) {
    const auto trimmedCol = columnName.trimmed();
    if (trimmedCol.isEmpty())
        return {};
    const auto it = tableMap.constFind(tableId);
    const QString qualifier = it != tableMap.cend() ? it->qualifierSql : QString();
    if (trimmedCol == QLatin1String("*")) {
        return qualifier.isEmpty() ? QStringLiteral("*") : qualifier + QStringLiteral(".*");
    }
    const QString quotedCol = quoteIdentifier(trimmedCol, dialect);
    return qualifier.isEmpty() ? quotedCol : qualifier + QLatin1Char('.') + quotedCol;
}

QString normalizedAggregate(const QString &aggregate) {
    const auto upper = aggregate.trimmed().toUpper();
    if (upper == QLatin1String("COUNT") || upper == QLatin1String("SUM") ||
        upper == QLatin1String("AVG") || upper == QLatin1String("MIN") ||
        upper == QLatin1String("MAX")) {
        return upper;
    }
    return {};
}

QString canonicalEdgeKey(const QString &leftTableId, const QString &leftColumn,
                         const QString &rightTableId, const QString &rightColumn) {
    const QString a = leftTableId + QLatin1Char(':') + leftColumn.toCaseFolded();
    const QString b = rightTableId + QLatin1Char(':') + rightColumn.toCaseFolded();
    return a <= b ? (a + QLatin1Char('|') + b) : (b + QLatin1Char('|') + a);
}

int findTargetTableIndex(const QVector<VisualTableNode> &tables, int sourceIndex,
                         const TableObject &fk) {
    const QString targetTable = fk.referenceTable.trimmed();
    if (targetTable.isEmpty())
        return -1;
    const QString targetSchema = !fk.referenceSchema.trimmed().isEmpty()
                                     ? fk.referenceSchema.trimmed()
                                     : fk.referenceDatabase.trimmed();
    const QString sourceId = tables[sourceIndex].tableId;
    const QString sourceSchema = tables[sourceIndex].schema.trimmed();

    if (!targetSchema.isEmpty()) {
        for (int i = 0; i < tables.size(); ++i) {
            if (tables[i].tableId == sourceId)
                continue;
            if (tables[i].tableName.compare(targetTable, Qt::CaseInsensitive) == 0 &&
                tables[i].schema.trimmed().compare(targetSchema, Qt::CaseInsensitive) == 0) {
                return i;
            }
        }
    } else if (!sourceSchema.isEmpty()) {
        for (int i = 0; i < tables.size(); ++i) {
            if (tables[i].tableId == sourceId)
                continue;
            if (tables[i].tableName.compare(targetTable, Qt::CaseInsensitive) == 0 &&
                tables[i].schema.trimmed().compare(sourceSchema, Qt::CaseInsensitive) == 0) {
                return i;
            }
        }
    }

    for (int i = 0; i < tables.size(); ++i) {
        if (tables[i].tableId == sourceId)
            continue;
        if (tables[i].tableName.compare(targetTable, Qt::CaseInsensitive) == 0)
            return i;
    }
    return -1;
}

QString buildFilterCondition(const VisualFilterClause &filter,
                             const QHash<QString, ResolvedTable> &tableMap,
                             DatabaseKind dialect) {
    const QString colSql = qualifyColumnRef(tableMap, filter.tableId, filter.columnName, dialect);
    if (colSql.isEmpty())
        return {};
    QString op = filter.op.trimmed().toUpper();
    if (op.isEmpty())
        op = QStringLiteral("=");

    if (op == QLatin1String("IS NULL") || op == QLatin1String("IS NOT NULL"))
        return colSql + QLatin1Char(' ') + op;

    QString value = filter.valueSql.trimmed();
    if (value.isEmpty())
        return {};

    if ((op == QLatin1String("IN") || op == QLatin1String("NOT IN")) &&
        !value.startsWith(QLatin1Char('('))) {
        value = QLatin1Char('(') + value + QLatin1Char(')');
    }
    return colSql + QLatin1Char(' ') + op + QLatin1Char(' ') + value;
}

} // namespace

QVector<VisualJoinEdge> inferForeignKeyJoins(const QVector<VisualTableNode> &tables) {
    QVector<VisualJoinEdge> edges;
    QSet<QString> seenEdges;

    for (int i = 0; i < tables.size(); ++i) {
        const auto &source = tables[i];
        if (source.tableId.isEmpty())
            continue;

        for (const auto &obj : source.objects) {
            if (obj.kind != TableObjectKind::ForeignKey || !obj.enabled)
                continue;
            const int targetIdx = findTargetTableIndex(tables, i, obj);
            if (targetIdx < 0)
                continue;

            const auto &target = tables[targetIdx];
            if (target.tableId.isEmpty())
                continue;

            const int pairCount = std::min(obj.columns.size(), obj.referenceColumns.size());
            for (int k = 0; k < pairCount; ++k) {
                const QString leftCol = obj.columns[k].trimmed();
                const QString rightCol = obj.referenceColumns[k].trimmed();
                if (leftCol.isEmpty() || rightCol.isEmpty())
                    continue;

                const QString key = canonicalEdgeKey(source.tableId, leftCol, target.tableId, rightCol);
                if (seenEdges.contains(key))
                    continue;
                seenEdges.insert(key);

                VisualJoinEdge edge;
                edge.leftTableId = source.tableId;
                edge.leftColumn = leftCol;
                edge.rightTableId = target.tableId;
                edge.rightColumn = rightCol;
                edge.joinKind = VisualJoinKind::Inner;
                edges.push_back(std::move(edge));
            }
        }
    }

    return edges;
}

QString buildVisualQuerySql(const VisualQueryModel &model, DatabaseKind dialect) {
    if (model.tables.isEmpty())
        return quesail::trText(QStringLiteral("-- 请先拖入或添加数据表"));

    // Detect duplicate unaliased table names so every column qualifier remains unambiguous.
    QHash<QString, int> nameCounts;
    for (const auto &table : model.tables) {
        if (table.alias.trimmed().isEmpty())
            nameCounts[table.tableName.trimmed().toCaseFolded()] += 1;
    }

    QVector<ResolvedTable> resolvedTables;
    resolvedTables.reserve(model.tables.size());
    QHash<QString, ResolvedTable> tableMap;
    tableMap.reserve(model.tables.size());
    QSet<QString> usedQualifiers;

    int autoAliasIndex = 1;
    for (const auto &node : model.tables) {
        const QString baseFrom = qualifiedTableName(node, dialect);
        QString effectiveAlias = node.alias.trimmed();
        if (effectiveAlias.isEmpty() && nameCounts.value(node.tableName.trimmed().toCaseFolded()) > 1) {
            do {
                effectiveAlias = QStringLiteral("t%1").arg(autoAliasIndex++);
            } while (usedQualifiers.contains(effectiveAlias.toCaseFolded()));
        }

        ResolvedTable resolved;
        resolved.tableId = node.tableId;
        if (!effectiveAlias.isEmpty()) {
            const QString quotedAlias = quoteIdentifier(effectiveAlias, dialect);
            resolved.qualifierSql = quotedAlias;
            resolved.fromSql = usesOracleSql(dialect)
                                   ? (baseFrom + QLatin1Char(' ') + quotedAlias)
                                   : (baseFrom + QStringLiteral(" AS ") + quotedAlias);
            usedQualifiers.insert(effectiveAlias.toCaseFolded());
        } else {
            resolved.qualifierSql = quoteIdentifier(node.tableName.trimmed(), dialect);
            resolved.fromSql = baseFrom;
            usedQualifiers.insert(node.tableName.trimmed().toCaseFolded());
        }

        resolvedTables.push_back(resolved);
        tableMap.insert(node.tableId, resolved);
    }

    // Build SELECT projection and auto GROUP BY tracking.
    QStringList selectItems;
    QStringList groupByCols;
    QSet<QString> groupBySeen;
    bool hasAggregate = false;

    for (const auto &col : model.columns) {
        const QString colName = col.columnName.trimmed();
        if (colName.isEmpty())
            continue;

        const QString baseExpr = qualifyColumnRef(tableMap, col.tableId, colName, dialect);
        const QString agg = normalizedAggregate(col.aggregate);
        QString expr;
        if (!agg.isEmpty()) {
            hasAggregate = true;
            if (agg == QLatin1String("COUNT") && colName == QLatin1String("*"))
                expr = QStringLiteral("COUNT(*)");
            else
                expr = agg + QLatin1Char('(') + baseExpr + QLatin1Char(')');
        } else {
            expr = baseExpr;
            if (!groupBySeen.contains(baseExpr)) {
                groupBySeen.insert(baseExpr);
                groupByCols << baseExpr;
            }
        }

        const QString outAlias = col.outputAlias.trimmed();
        if (!outAlias.isEmpty())
            expr += QStringLiteral(" AS ") + quoteIdentifier(outAlias, dialect);

        selectItems << expr;
    }

    if (selectItems.isEmpty())
        selectItems << QStringLiteral("*");

    // Build FROM + JOIN clauses.
    QStringList fromLines;
    fromLines << (QStringLiteral("FROM ") + resolvedTables.first().fromSql);

    QSet<QString> joinedIds{resolvedTables.first().tableId};
    QVector<bool> joinConsumed(model.joins.size(), false);
    QStringList extraWhereFromJoins;

    const auto buildOnPredicate = [&](const VisualJoinEdge &edge) -> QString {
        if (edge.joinKind == VisualJoinKind::Cross)
            return {};
        const QString leftSql = qualifyColumnRef(tableMap, edge.leftTableId, edge.leftColumn, dialect);
        const QString rightSql = qualifyColumnRef(tableMap, edge.rightTableId, edge.rightColumn, dialect);
        if (leftSql.isEmpty() || rightSql.isEmpty())
            return {};
        return leftSql + QStringLiteral(" = ") + rightSql;
    };

    bool progress = true;
    while (progress) {
        progress = false;
        for (int i = 0; i < model.joins.size(); ++i) {
            if (joinConsumed[i])
                continue;
            const auto &edge = model.joins[i];
            if (!tableMap.contains(edge.leftTableId) || !tableMap.contains(edge.rightTableId)) {
                joinConsumed[i] = true;
                continue;
            }

            const bool leftIn = joinedIds.contains(edge.leftTableId);
            const bool rightIn = joinedIds.contains(edge.rightTableId);
            if (!leftIn && !rightIn)
                continue;
            if (leftIn && rightIn)
                continue;

            const QString nextTableId = leftIn ? edge.rightTableId : edge.leftTableId;
            const VisualJoinKind effectiveKind = leftIn ? edge.joinKind : flipJoinKind(edge.joinKind);

            QStringList onParts;
            if (effectiveKind != VisualJoinKind::Cross) {
                const QString pred = buildOnPredicate(edge);
                if (!pred.isEmpty())
                    onParts << pred;
            }
            joinConsumed[i] = true;

            // Merge any additional join edges that directly connect nextTableId with already-joined tables.
            for (int j = i + 1; j < model.joins.size(); ++j) {
                if (joinConsumed[j])
                    continue;
                const auto &other = model.joins[j];
                const bool connectsNext =
                    (other.leftTableId == nextTableId && joinedIds.contains(other.rightTableId)) ||
                    (other.rightTableId == nextTableId && joinedIds.contains(other.leftTableId));
                if (connectsNext && other.joinKind != VisualJoinKind::Cross) {
                    const QString extraPred = buildOnPredicate(other);
                    if (!extraPred.isEmpty())
                        onParts << extraPred;
                    joinConsumed[j] = true;
                }
            }

            const auto &targetTable = tableMap.value(nextTableId);
            QString joinLine = joinKeyword(effectiveKind) + QLatin1Char(' ') + targetTable.fromSql;
            if (effectiveKind != VisualJoinKind::Cross && !onParts.isEmpty())
                joinLine += QStringLiteral(" ON ") + onParts.join(QStringLiteral(" AND "));
            fromLines << joinLine;
            joinedIds.insert(nextTableId);
            progress = true;
            break;
        }
    }

    // Append any remaining tables not connected via explicit JOIN edges.
    for (const auto &rt : resolvedTables) {
        if (!joinedIds.contains(rt.tableId)) {
            fromLines << (QStringLiteral("CROSS JOIN ") + rt.fromSql);
            joinedIds.insert(rt.tableId);
        }
    }

    // Any remaining unconsumed joins (e.g. cycle edges between already-joined tables) move to WHERE.
    for (int i = 0; i < model.joins.size(); ++i) {
        if (joinConsumed[i])
            continue;
        const auto &edge = model.joins[i];
        if (edge.joinKind != VisualJoinKind::Cross &&
            tableMap.contains(edge.leftTableId) &&
            tableMap.contains(edge.rightTableId)) {
            const QString pred = buildOnPredicate(edge);
            if (!pred.isEmpty())
                extraWhereFromJoins << pred;
        }
    }

    // Build WHERE clause.
    QString whereExpr;
    QStringList filterParts;
    for (const auto &filter : model.filters) {
        const QString cond = buildFilterCondition(filter, tableMap, dialect);
        if (cond.isEmpty())
            continue;
        if (filterParts.isEmpty()) {
            filterParts << cond;
        } else {
            filterParts << ((filter.conjunctionOr ? QStringLiteral(" OR ") : QStringLiteral(" AND ")) + cond);
        }
    }
    if (!filterParts.isEmpty())
        whereExpr = filterParts.join(QString());

    if (!extraWhereFromJoins.isEmpty()) {
        const QString joinPreds = extraWhereFromJoins.join(QStringLiteral(" AND "));
        whereExpr = whereExpr.isEmpty()
                        ? joinPreds
                        : (QStringLiteral("(") + whereExpr + QStringLiteral(") AND ") + joinPreds);
    }

    // Build ORDER BY clause.
    QStringList orderParts;
    for (const auto &order : model.orders) {
        const QString colSql = qualifyColumnRef(tableMap, order.tableId, order.columnName, dialect);
        if (colSql.isEmpty())
            continue;
        orderParts << (colSql + (order.descending ? QStringLiteral(" DESC") : QStringLiteral(" ASC")));
    }

    // Assemble SQL statement.
    QStringList lines;
    QString selectHead = QStringLiteral("SELECT");
    if (model.distinct)
        selectHead += QStringLiteral(" DISTINCT");
    if (dialect == DatabaseKind::SQLServer && model.limit > 0)
        selectHead += QStringLiteral(" TOP %1").arg(model.limit);

    if (selectItems.size() == 1) {
        lines << (selectHead + QLatin1Char(' ') + selectItems.first());
    } else {
        lines << selectHead;
        for (int i = 0; i < selectItems.size(); ++i) {
            const QString suffix = (i + 1 < selectItems.size()) ? QStringLiteral(",") : QString();
            lines << (QStringLiteral("    ") + selectItems[i] + suffix);
        }
    }

    lines << fromLines;

    if (!whereExpr.isEmpty())
        lines << (QStringLiteral("WHERE ") + whereExpr);

    if (hasAggregate && !groupByCols.isEmpty())
        lines << (QStringLiteral("GROUP BY ") + groupByCols.join(QStringLiteral(", ")));

    if (!orderParts.isEmpty())
        lines << (QStringLiteral("ORDER BY ") + orderParts.join(QStringLiteral(", ")));

    if (model.limit > 0 && dialect != DatabaseKind::SQLServer) {
        if (usesOracleSql(dialect))
            lines << QStringLiteral("FETCH FIRST %1 ROWS ONLY").arg(model.limit);
        else
            lines << QStringLiteral("LIMIT %1").arg(model.limit);
    }

    return lines.join(QLatin1Char('\n'));
}

QString buildVisualJoinClauseSql(DatabaseKind kind,
                                 const QString &joinType,
                                 const QString &rightTableSql,
                                 const QString &rightAlias,
                                 const QString &onCondition,
                                 const QString &sqlServerJoinHint) {
    const QString tbl = rightTableSql.trimmed();
    const QString on = onCondition.trimmed();
    if (tbl.isEmpty() || on.isEmpty())
        return {};
    const QString jt = joinType.trimmed().isEmpty() ? QStringLiteral("INNER") : joinType.trimmed().toUpper();
    QString hintClause;
    const QString hint = sqlServerJoinHint.trimmed().toUpper();
    if (kind == DatabaseKind::SQLServer &&
        (hint == QLatin1String("HASH") || hint == QLatin1String("LOOP") ||
         hint == QLatin1String("MERGE") || hint == QLatin1String("REMOTE"))) {
        hintClause = hint + QLatin1Char(' ');
    }
    const QString aliasPart = rightAlias.trimmed().isEmpty()
        ? tbl
        : QStringLiteral("%1 %2").arg(tbl, rightAlias.trimmed());
    return QStringLiteral("%1 %2JOIN %3 ON %4").arg(jt, hintClause, aliasPart, on);
}

} // namespace quesail
