#include "quesail/fk_navigation.hpp"
#include "quesail/catalog.hpp"
#include "quesail/grid_analytics.hpp"

#include <algorithm>
#include <utility>

namespace quesail {
namespace {

QString tableNameOf(const TableDefinition &def) {
    return !def.node.object.isEmpty() ? def.node.object : def.node.name;
}

QString tableSchemaOf(const TableDefinition &def, DatabaseKind dialect) {
    if (!def.node.schema.isEmpty())
        return def.node.schema;
    if (isMySqlFamily(dialect) || isAnalyticalMySql(dialect))
        return def.node.database;
    return {};
}

QString qualifiedTableName(const QString &schema, const QString &table, DatabaseKind dialect) {
    const QString quotedTable = quoteIdentifier(table, dialect);
    if (schema.isEmpty())
        return quotedTable;
    return quoteIdentifier(schema, dialect) + QLatin1Char('.') + quotedTable;
}

int findColumnIndexCaseInsensitive(const QStringList &columns, const QString &columnName) {
    for (int i = 0; i < columns.size(); ++i) {
        if (columns.at(i).compare(columnName, Qt::CaseInsensitive) == 0)
            return i;
    }
    return -1;
}

QStringList primaryKeyColumnNames(const TableDefinition &def) {
    struct PkEntry {
        int order = 0;
        QString name;
    };
    QVector<PkEntry> pks;
    for (const auto &col : def.columns) {
        if (col.primaryKey > 0 && !col.name.isEmpty())
            pks.push_back({col.primaryKey, col.name});
    }
    std::stable_sort(pks.begin(), pks.end(), [](const PkEntry &a, const PkEntry &b) {
        return a.order < b.order;
    });
    QStringList names;
    names.reserve(pks.size());
    for (const auto &pk : pks)
        names.append(pk.name);
    return names;
}

const TableDefinition *findTargetTableDefinition(const QVector<TableDefinition> &allTables,
                                                 const QString &expectedSchema,
                                                 const QString &expectedTable,
                                                 const QString &rawTargetTableName) {
    const TableDefinition *fallback = nullptr;
    for (const auto &def : allTables) {
        const QString name = tableNameOf(def);
        if (name.isEmpty())
            continue;
        if (!expectedSchema.isEmpty()) {
            if (name.compare(expectedTable, Qt::CaseInsensitive) == 0) {
                if (def.node.schema.compare(expectedSchema, Qt::CaseInsensitive) == 0 ||
                    def.node.database.compare(expectedSchema, Qt::CaseInsensitive) == 0) {
                    return &def;
                }
                if (!fallback)
                    fallback = &def;
            }
        } else if (name.compare(rawTargetTableName, Qt::CaseInsensitive) == 0) {
            return &def;
        }
    }
    return fallback;
}

} // namespace

QVector<FkJumpTarget> findOutgoingFkJumps(const TableDefinition &tableDef,
                                          const QString &columnName,
                                          const QVariant &cellValue,
                                          DatabaseKind dialect) {
    QVector<FkJumpTarget> targets;
    if (columnName.trimmed().isEmpty())
        return targets;

    const QString sourceTable = tableNameOf(tableDef);
    for (const auto &obj : tableDef.objects) {
        if (obj.kind != TableObjectKind::ForeignKey || obj.referenceTable.isEmpty())
            continue;

        const int colIdx = findColumnIndexCaseInsensitive(obj.columns, columnName);
        if (colIdx < 0)
            continue;

        QString targetColumn;
        if (colIdx < obj.referenceColumns.size() && !obj.referenceColumns.at(colIdx).isEmpty()) {
            targetColumn = obj.referenceColumns.at(colIdx);
        } else if (obj.referenceColumns.size() == 1 && !obj.referenceColumns.at(0).isEmpty()) {
            targetColumn = obj.referenceColumns.at(0);
        } else {
            targetColumn = obj.columns.at(colIdx);
        }

        const QString targetSchema =
            !obj.referenceSchema.isEmpty() ? obj.referenceSchema : obj.referenceDatabase;
        const QString qualifiedTarget =
            qualifiedTableName(targetSchema, obj.referenceTable, dialect);
        const QString predicate =
            buildQuickFilterSql(targetColumn, cellValue, QuickFilterOp::Equals, dialect);

        FkJumpTarget jump;
        jump.constraintName = !obj.name.isEmpty() ? obj.name : obj.originalName;
        jump.sourceTable = sourceTable;
        jump.sourceColumn = obj.columns.at(colIdx);
        jump.targetSchema = targetSchema;
        jump.targetTable = obj.referenceTable;
        jump.targetColumn = targetColumn;
        jump.filterSql =
            QStringLiteral("SELECT * FROM ") + qualifiedTarget + QStringLiteral(" WHERE ") + predicate;
        jump.isOutgoing = true;
        targets.append(std::move(jump));
    }
    return targets;
}

QVector<FkJumpTarget> findIncomingFkReferences(const QVector<TableDefinition> &allTables,
                                               const QString &targetTableName,
                                               const QString &columnName,
                                               const QVariant &cellValue,
                                               DatabaseKind dialect) {
    QVector<FkJumpTarget> targets;
    const QString trimmedTarget = targetTableName.trimmed();
    if (trimmedTarget.isEmpty())
        return targets;

    QString expectedSchema;
    QString expectedTable = trimmedTarget;
    const int dotIdx = trimmedTarget.lastIndexOf(QLatin1Char('.'));
    if (dotIdx > 0 && dotIdx + 1 < trimmedTarget.size()) {
        expectedSchema = trimmedTarget.left(dotIdx);
        expectedTable = trimmedTarget.mid(dotIdx + 1);
    }

    const TableDefinition *targetDef =
        findTargetTableDefinition(allTables, expectedSchema, expectedTable, trimmedTarget);
    const QStringList targetPks = targetDef ? primaryKeyColumnNames(*targetDef) : QStringList{};

    for (const auto &childDef : allTables) {
        const QString childTable = tableNameOf(childDef);
        const QString childSchema = tableSchemaOf(childDef, dialect);

        for (const auto &obj : childDef.objects) {
            if (obj.kind != TableObjectKind::ForeignKey || obj.referenceTable.isEmpty() ||
                obj.columns.isEmpty()) {
                continue;
            }

            bool tableMatches =
                obj.referenceTable.compare(trimmedTarget, Qt::CaseInsensitive) == 0;
            if (!tableMatches && !expectedSchema.isEmpty() &&
                obj.referenceTable.compare(expectedTable, Qt::CaseInsensitive) == 0) {
                tableMatches = obj.referenceSchema.isEmpty() ||
                               obj.referenceSchema.compare(expectedSchema, Qt::CaseInsensitive) == 0 ||
                               obj.referenceDatabase.compare(expectedSchema, Qt::CaseInsensitive) == 0;
            }
            if (!tableMatches)
                continue;

            int refIdx = -1;
            QString resolvedTargetColumn = columnName;

            if (!columnName.trimmed().isEmpty()) {
                refIdx = findColumnIndexCaseInsensitive(obj.referenceColumns, columnName);
                if (refIdx < 0 && obj.referenceColumns.isEmpty()) {
                    const int pkIdx = findColumnIndexCaseInsensitive(targetPks, columnName);
                    if (pkIdx >= 0 && pkIdx < obj.columns.size()) {
                        refIdx = pkIdx;
                        resolvedTargetColumn = targetPks.at(pkIdx);
                    }
                } else if (refIdx >= 0) {
                    resolvedTargetColumn = obj.referenceColumns.at(refIdx);
                }
            } else if (!targetPks.isEmpty()) {
                for (int pkIdx = 0; pkIdx < targetPks.size(); ++pkIdx) {
                    const int found =
                        findColumnIndexCaseInsensitive(obj.referenceColumns, targetPks.at(pkIdx));
                    if (found >= 0) {
                        refIdx = found;
                        resolvedTargetColumn = obj.referenceColumns.at(found);
                        break;
                    }
                }
                if (refIdx < 0 && obj.referenceColumns.isEmpty()) {
                    refIdx = 0;
                    resolvedTargetColumn = targetPks.first();
                }
            } else if (obj.referenceColumns.size() == 1 && obj.columns.size() == 1) {
                refIdx = 0;
                resolvedTargetColumn = obj.referenceColumns.first();
            }

            if (refIdx < 0 || refIdx >= obj.columns.size())
                continue;

            const QString childColumn = obj.columns.at(refIdx);
            FkJumpTarget jump;
            jump.constraintName = !obj.name.isEmpty() ? obj.name : obj.originalName;
            jump.sourceTable = !expectedSchema.isEmpty() ? expectedTable : trimmedTarget;
            jump.sourceColumn = resolvedTargetColumn;
            jump.targetSchema = childSchema;
            jump.targetTable = childTable;
            jump.targetColumn = childColumn;
            jump.filterSql =
                buildQuickFilterSql(childColumn, cellValue, QuickFilterOp::Equals, dialect);
            jump.isOutgoing = false;
            targets.append(std::move(jump));
        }
    }

    return targets;
}

QString buildCompositeFkJumpFilterSql(const QStringList &targetColumns,
                                      const QVector<QVariant> &cellValues,
                                      DatabaseKind dialect) {
    if (targetColumns.isEmpty() || targetColumns.size() != cellValues.size())
        return {};
    QStringList predicates;
    predicates.reserve(targetColumns.size());
    for (int i = 0; i < targetColumns.size(); ++i) {
        const QString col = targetColumns.at(i).trimmed();
        if (col.isEmpty())
            continue;
        const QVariant &val = cellValues.at(i);
        const QuickFilterOp op = (!val.isValid() || val.isNull())
            ? QuickFilterOp::IsNull
            : QuickFilterOp::Equals;
        const QString clause = buildQuickFilterSql(col, val, op, dialect);
        if (!clause.isEmpty())
            predicates.append(clause);
    }
    return predicates.join(QStringLiteral(" AND "));
}

QString buildTypedCompositeFkJumpFilterSql(const QStringList &targetColumns,
                                           const QStringList &columnTypes,
                                           const QVector<QVariant> &cellValues,
                                           DatabaseKind dialect) {
    const int count = qMin(targetColumns.size(), cellValues.size());
    QStringList predicates;
    predicates.reserve(count);
    for (int i = 0; i < count; ++i) {
        const QString col = targetColumns.at(i).trimmed();
        if (col.isEmpty())
            continue;
        const QVariant &val = cellValues.at(i);
        const QString colType = i < columnTypes.size() ? columnTypes.at(i).trimmed() : QString();
        if (val.isValid() && !val.isNull() && usesPostgresCompatibleSql(dialect) &&
            colType.contains(QLatin1String("UUID"), Qt::CaseInsensitive)) {
            const QString escaped = val.toString().trimmed().replace(QLatin1Char('\''), QStringLiteral("''"));
            predicates.append(QStringLiteral("%1 = '%2'::uuid").arg(quoteIdentifier(col, dialect), escaped));
            continue;
        }
        const QuickFilterOp op = (!val.isValid() || val.isNull())
            ? QuickFilterOp::IsNull
            : QuickFilterOp::Equals;
        const QString clause = buildQuickFilterSql(col, val, op, dialect);
        if (!clause.isEmpty())
            predicates.append(clause);
    }
    return predicates.join(QStringLiteral(" AND "));
}

QVector<TableRelationEdge> collectBidirectionalTableRelations(const QVector<TableDefinition> &allTables,
                                                              const QString &tableName) {
    QVector<TableRelationEdge> edges;
    const QString target = tableName.trimmed();
    if (target.isEmpty())
        return edges;

    for (const TableDefinition &tbl : allTables) {
        const QString srcName = tbl.node.object.trimmed();
        const bool isSelfTable = srcName.compare(target, Qt::CaseInsensitive) == 0;
        for (const TableObject &obj : tbl.objects) {
            if (obj.kind != TableObjectKind::ForeignKey || !obj.enabled || obj.referenceTable.trimmed().isEmpty())
                continue;
            const QString refName = obj.referenceTable.trimmed();
            if (isSelfTable) {
                edges.push_back({true, obj.name, srcName, obj.columns, refName, obj.referenceColumns});
            } else if (refName.compare(target, Qt::CaseInsensitive) == 0) {
                edges.push_back({false, obj.name, srcName, obj.columns, refName, obj.referenceColumns});
            }
        }
    }
    return edges;
}

QString buildMultiValueFkInPredicate(const QString &targetColumn,
                                     const QStringList &rawValues,
                                     DatabaseKind dialect,
                                     bool numericValues,
                                     int maxValues) {
    const QString col = targetColumn.trimmed();
    if (col.isEmpty() || rawValues.isEmpty())
        return {};
    const int cap = qBound(1, maxValues, 2000);
    static const QRegularExpression numRe(QStringLiteral("\\A[+-]?\\d+(?:\\.\\d+)?\\z"));

    QStringList formatted;
    QSet<QString> seen;
    for (const QString &raw : rawValues) {
        if (formatted.size() >= cap)
            break;
        const QString val = raw.trimmed();
        if (val.isEmpty() || seen.contains(val))
            continue;
        seen.insert(val);
        if (numericValues && numRe.match(val).hasMatch()) {
            formatted.append(val);
        } else {
            const QString escaped = QString(val).replace(QLatin1Char('\''), QStringLiteral("''"));
            formatted.append(QLatin1Char('\'') + escaped + QLatin1Char('\''));
        }
    }
    if (formatted.isEmpty())
        return {};
    const QString quotedCol = quoteIdentifier(col, dialect);
    if (formatted.size() == 1)
        return QStringLiteral("%1 = %2").arg(quotedCol, formatted.first());
    return QStringLiteral("%1 IN (%2)").arg(quotedCol, formatted.join(QStringLiteral(", ")));
}

QString formatFkCellWithDisplayLabel(const QVariant &rawKeyValue,
                                      const QString &displayLabel,
                                      int maxLabelChars) {
    if (!rawKeyValue.isValid() || rawKeyValue.isNull())
        return {};
    const QString keyText = rawKeyValue.toString();
    QString label = displayLabel.trimmed();
    if (label.isEmpty())
        return keyText;
    const int cap = qBound(8, maxLabelChars, 256);
    if (label.size() > cap)
        label = label.left(cap - 3) + QStringLiteral("...");
    return QStringLiteral("%1 (%2)").arg(keyText, label);
}

} // namespace quesail
