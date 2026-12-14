#include "quesail/fk_navigation.hpp"
#include "quesail/i18n.hpp"
#include "quesail/catalog.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/grid_analytics.hpp"

#include <QHash>
#include <QQueue>
#include <QSet>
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

RelatedDataExportPlan planRelatedDataExport(const QVector<TableDefinition> &allTables,
                                            const QString &rootTable,
                                            const QString &rootKeyColumn,
                                            const QStringList &rootKeyValues,
                                            DatabaseKind dialect,
                                            int maxDepth,
                                            int maxTables) {
    RelatedDataExportPlan plan;
    const QString root = rootTable.trimmed();
    const QString keyCol = rootKeyColumn.trimmed();
    if (root.isEmpty() || keyCol.isEmpty() || rootKeyValues.isEmpty())
        return plan;

    const int depthCap = qBound(1, maxDepth, 6);
    const int tableCap = qBound(1, maxTables, 128);

    const QString rootPred = buildMultiValueFkInPredicate(keyCol, rootKeyValues, dialect, false, 500);
    if (rootPred.isEmpty())
        return plan;

    RelatedDataExportStep rootStep;
    rootStep.depth = 0;
    rootStep.tableName = root;
    rootStep.viaRelation = QStringLiteral("root");
    rootStep.selectSql = QStringLiteral("SELECT * FROM %1 WHERE %2;")
                             .arg(quoteIdentifier(root, dialect), rootPred);
    plan.steps.append(rootStep);

    QHash<QString, QString> whereExprByTableLower;
    whereExprByTableLower.insert(root.toLower(), rootPred);

    QSet<QString> visitedLower;
    visitedLower.insert(root.toLower());

    QQueue<QPair<QString, int>> queue;
    queue.enqueue({root, 0});

    while (!queue.isEmpty()) {
        const auto current = queue.dequeue();
        const QString curTable = current.first;
        const int curDepth = current.second;
        if (curDepth >= depthCap)
            continue;

        const QVector<TableRelationEdge> rels = collectBidirectionalTableRelations(allTables, curTable);
        for (const auto &rel : rels) {
            const QString nextTable = rel.outgoing ? rel.targetTable.trimmed() : rel.sourceTable.trimmed();
            if (nextTable.isEmpty())
                continue;
            const QString nextLower = nextTable.toLower();
            if (visitedLower.contains(nextLower)) {
                plan.cycleDetected = true;
                continue;
            }
            if (plan.steps.size() >= tableCap) {
                plan.truncated = true;
                return plan;
            }

            const QString curCol = rel.outgoing
                ? rel.sourceColumns.value(0).trimmed()
                : rel.targetColumns.value(0).trimmed();
            const QString nextCol = rel.outgoing
                ? rel.targetColumns.value(0).trimmed()
                : rel.sourceColumns.value(0).trimmed();
            if (curCol.isEmpty() || nextCol.isEmpty())
                continue;

            const QString prevPred = whereExprByTableLower.value(curTable.toLower());
            const QString nextPred = QStringLiteral("%1 IN (SELECT %2 FROM %3 WHERE %4)")
                                         .arg(quoteIdentifier(nextCol, dialect),
                                              quoteIdentifier(curCol, dialect),
                                              quoteIdentifier(curTable, dialect),
                                              prevPred);
            RelatedDataExportStep step;
            step.depth = curDepth + 1;
            step.tableName = nextTable;
            step.viaRelation = rel.constraintName.isEmpty()
                ? (rel.outgoing ? QStringLiteral("FK_parent") : QStringLiteral("FK_child"))
                : rel.constraintName;
            step.selectSql = QStringLiteral("SELECT * FROM %1 WHERE %2;")
                                 .arg(quoteIdentifier(nextTable, dialect), nextPred);
            plan.steps.append(step);
            whereExprByTableLower.insert(nextLower, nextPred);
            visitedLower.insert(nextLower);
            queue.enqueue({nextTable, curDepth + 1});
        }
    }
    return plan;
}

QVector<SuggestedForeignKey> suggestMissingForeignKeys(const QVector<TableDefinition> &tables,
                                                       DatabaseKind dialect,
                                                       int minConfidence,
                                                       int maxSuggestions) {
    struct TargetPkInfo {
        QString tableName;
        QString pkColumn;
        QString pkType;
    };

    auto singularStem = [](const QString &name) -> QString {
        const QString lower = name.trimmed().toLower();
        if (lower.endsWith(QLatin1String("ies")) && lower.size() > 4)
            return lower.left(lower.size() - 3) + QLatin1Char('y');
        if (lower.endsWith(QLatin1String("s")) && !lower.endsWith(QLatin1String("ss")) && lower.size() > 3)
            return lower.left(lower.size() - 1);
        return lower;
    };

    auto typeBucket = [](const QString &rawType) -> QString {
        const QString t = rawType.trimmed().toLower();
        if (t.contains(QLatin1String("int")) || t.contains(QLatin1String("serial")) || t == QLatin1String("number"))
            return QStringLiteral("int");
        if (t.contains(QLatin1String("uuid")) || t.contains(QLatin1String("uniqueidentifier")))
            return QStringLiteral("uuid");
        if (t.contains(QLatin1String("char")) || t.contains(QLatin1String("text")))
            return QStringLiteral("text");
        return t.section(QLatin1Char('('), 0, 0).trimmed();
    };

    QVector<TargetPkInfo> targets;
    QSet<QString> declaredFkEdges;
    for (const TableDefinition &def : tables) {
        const QString tName = tableNameOf(def).trimmed();
        if (tName.isEmpty())
            continue;
        QVector<const TableColumn *> pks;
        for (const TableColumn &c : def.columns) {
            if (c.primaryKey > 0)
                pks.append(&c);
        }
        if (pks.size() == 1 && !pks.first()->name.trimmed().isEmpty())
            targets.push_back({tName, pks.first()->name.trimmed(), pks.first()->type.trimmed()});

        for (const TableObject &obj : def.objects) {
            if (obj.kind != TableObjectKind::ForeignKey || obj.columns.isEmpty() || obj.referenceTable.trimmed().isEmpty())
                continue;
            declaredFkEdges.insert(
                QStringLiteral("%1|%2|%3")
                    .arg(tName.toLower(), obj.columns.first().trimmed().toLower(), obj.referenceTable.trimmed().toLower()));
        }
    }

    const int threshold = qBound(0, minConfidence, 100);
    const int cap = qBound(1, maxSuggestions, 2000);
    QVector<SuggestedForeignKey> suggestions;

    for (const TableDefinition &src : tables) {
        const QString srcName = tableNameOf(src).trimmed();
        if (srcName.isEmpty())
            continue;
        for (const TableColumn &col : src.columns) {
            if (col.primaryKey > 0)
                continue;
            const QString colName = col.name.trimmed();
            const QString colLower = colName.toLower();
            if (colLower.isEmpty())
                continue;

            for (const auto &tgt : targets) {
                if (tgt.tableName.compare(srcName, Qt::CaseInsensitive) == 0)
                    continue;
                const QString edgeKey = QStringLiteral("%1|%2|%3")
                                            .arg(srcName.toLower(), colLower, tgt.tableName.toLower());
                if (declaredFkEdges.contains(edgeKey))
                    continue;

                const QString tgtLower = tgt.tableName.toLower();
                const QString tgtSing = singularStem(tgt.tableName);
                const QString pkLower = tgt.pkColumn.toLower();

                int conf = 0;
                QString reason;
                if (colLower == QStringLiteral("%1_%2").arg(tgtLower, pkLower) ||
                    colLower == QStringLiteral("%1_%2").arg(tgtSing, pkLower)) {
                    conf = 85;
                    reason = QStringLiteral("字段名与目标表主键后缀 `<table_pk>` 精确匹配");
                } else if (pkLower == QLatin1String("id") &&
                           (colLower == tgtLower + QLatin1String("id") ||
                            colLower == tgtSing + QLatin1String("id"))) {
                    conf = 80;
                    reason = QStringLiteral("字段名与目标表 `<tableId>` 驼峰命名匹配");
                } else {
                    continue;
                }

                const QString srcBucket = typeBucket(col.type);
                const QString tgtBucket = typeBucket(tgt.pkType);
                if (!srcBucket.isEmpty() && srcBucket == tgtBucket) {
                    conf = qMin(100, conf + 10);
                    reason += quesail::trText(QStringLiteral("且数据类型兼容（%1）")).arg(tgt.pkType);
                }
                if (conf < threshold)
                    continue;

                const QString fkName = QStringLiteral("fk_%1_%2").arg(srcName, colName);
                const QString alterSql = QStringLiteral("ALTER TABLE %1 ADD CONSTRAINT %2 FOREIGN KEY (%3) REFERENCES %4 (%5);")
                                             .arg(quoteIdentifier(srcName, dialect),
                                                  quoteIdentifier(fkName, dialect),
                                                  quoteIdentifier(colName, dialect),
                                                  quoteIdentifier(tgt.tableName, dialect),
                                                  quoteIdentifier(tgt.pkColumn, dialect));
                suggestions.push_back({srcName, colName, tgt.tableName, tgt.pkColumn, conf, reason, alterSql});
            }
        }
    }

    std::stable_sort(suggestions.begin(), suggestions.end(),
                     [](const SuggestedForeignKey &a, const SuggestedForeignKey &b) {
                         if (a.confidence != b.confidence)
                             return a.confidence > b.confidence;
                         if (a.sourceTable != b.sourceTable)
                             return a.sourceTable < b.sourceTable;
                         return a.sourceColumn < b.sourceColumn;
                     });
    if (suggestions.size() > cap)
        suggestions.resize(cap);
    return suggestions;
}

QString buildFkRelatedFieldFilterSql(DatabaseKind dialect,
                                     const QString &childAlias,
                                     const QString &childFkColumn,
                                     const QString &parentSchema,
                                     const QString &parentTable,
                                     const QString &parentPkColumn,
                                     const QString &parentFilterColumn,
                                     const QString &searchValue,
                                     bool containsMatch) {
    const QString alias = childAlias.trimmed();
    const QString childCol = childFkColumn.trimmed();
    const QString pTable = parentTable.trimmed();
    const QString pPk = parentPkColumn.trimmed();
    const QString pCol = parentFilterColumn.trimmed();
    if (alias.isEmpty() || childCol.isEmpty() || pTable.isEmpty() ||
        pPk.isEmpty() || pCol.isEmpty() || searchValue.contains(QChar::Null)) {
        throw std::runtime_error("构建关联表外键过滤条件缺少必要列或表标识。");
    }

    const QString pSchema = parentSchema.trimmed();
    const QString qualifiedParent = pSchema.isEmpty()
                                        ? quoteIdentifier(pTable, dialect)
                                        : (quoteIdentifier(pSchema, dialect) + QLatin1Char('.') +
                                           quoteIdentifier(pTable, dialect));

    QString escapedVal = searchValue;
    escapedVal.replace(QLatin1Char('\''), QStringLiteral("''"));
    QString rhsPredicate;
    if (containsMatch) {
        QString likeEsc = escapedVal;
        likeEsc.replace(QLatin1Char('\\'), QStringLiteral("\\\\"))
               .replace(QLatin1Char('%'), QStringLiteral("\\%"))
               .replace(QLatin1Char('_'), QStringLiteral("\\_"));
        rhsPredicate = QStringLiteral("LIKE '%%1%'").arg(likeEsc);
    } else {
        rhsPredicate = QStringLiteral("= '%1'").arg(escapedVal);
    }

    return QStringLiteral(
        "EXISTS (SELECT 1 FROM %1 _fk WHERE _fk.%2 = %3.%4 AND _fk.%5 %6)")
        .arg(qualifiedParent,
             quoteIdentifier(pPk, dialect),
             quoteIdentifier(alias, dialect),
             quoteIdentifier(childCol, dialect),
             quoteIdentifier(pCol, dialect),
             rhsPredicate);
}

QString formatCrossSchemaFkTargetLabel(const QString &currentSchema,
                                       const QString &targetSchema,
                                       const QString &targetTable,
                                       const QString &targetColumn) {
    const QString tgtSch = targetSchema.trimmed();
    const QString curSch = currentSchema.trimmed();
    const QString tbl = targetTable.trimmed();
    const QString col = targetColumn.trimmed();
    if (tbl.isEmpty())
        return {};
    const bool includeSchema = !tgtSch.isEmpty() &&
                               (curSch.isEmpty() || tgtSch.compare(curSch, Qt::CaseInsensitive) != 0);
    const QString qualifiedTable = includeSchema ? QStringLiteral("%1.%2").arg(tgtSch, tbl) : tbl;
    if (col.isEmpty())
        return qualifiedTable;
    return QStringLiteral("%1(%2)").arg(qualifiedTable, col);
}

} // namespace quesail
