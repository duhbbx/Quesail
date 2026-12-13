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

} // namespace quesail
