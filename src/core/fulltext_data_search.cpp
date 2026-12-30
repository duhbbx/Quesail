// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/fulltext_data_search.hpp"
#include "quesail/data_edit.hpp"
#include "quesail/database.hpp"
#include "quesail/database_scope.hpp"
#include "quesail/i18n.hpp"
#include "quesail/schema_data_compare.hpp"
#include "quesail/types.hpp"

#include <QHash>
#include <QSet>
#include <QUuid>
#include <algorithm>

namespace quesail {
namespace {

bool isBinaryOrSpatialType(const QString &typeLower) {
    return typeLower.contains(QLatin1String("blob")) ||
           typeLower.contains(QLatin1String("bytea")) ||
           typeLower.contains(QLatin1String("binary")) ||
           typeLower.contains(QLatin1String("image")) ||
           typeLower.contains(QLatin1String("geometry")) ||
           typeLower.contains(QLatin1String("geography")) ||
           typeLower.contains(QLatin1String("point")) ||
           typeLower.contains(QLatin1String("polygon")) ||
           typeLower.contains(QLatin1String("linestring")) ||
           typeLower.contains(QLatin1String("raw")) ||
           typeLower.contains(QLatin1String("bit varying"));
}

bool isTextType(const QString &typeLower) {
    return typeLower.contains(QLatin1String("char")) ||
           typeLower.contains(QLatin1String("text")) ||
           typeLower.contains(QLatin1String("clob")) ||
           typeLower.contains(QLatin1String("string")) ||
           typeLower.contains(QLatin1String("json")) ||
           typeLower.contains(QLatin1String("xml")) ||
           typeLower.contains(QLatin1String("uuid")) ||
           typeLower.contains(QLatin1String("enum")) ||
           typeLower.contains(QLatin1String("citext"));
}

bool isNumericType(const QString &typeLower) {
    return typeLower.contains(QLatin1String("int")) ||
           typeLower.contains(QLatin1String("num")) ||
           typeLower.contains(QLatin1String("dec")) ||
           typeLower.contains(QLatin1String("float")) ||
           typeLower.contains(QLatin1String("double")) ||
           typeLower.contains(QLatin1String("real")) ||
           typeLower.contains(QLatin1String("money")) ||
           typeLower.contains(QLatin1String("serial")) ||
           typeLower.contains(QLatin1String("bigint")) ||
           typeLower.contains(QLatin1String("smallint"));
}

QString escapeSqlLikePattern(QString text) {
    text.replace(QLatin1Char('\\'), QStringLiteral("\\\\"));
    text.replace(QLatin1Char('%'), QStringLiteral("\\%"));
    text.replace(QLatin1Char('_'), QStringLiteral("\\_"));
    return text;
}

QString escapeSqlLiteral(QString text, DatabaseKind dialect) {
    if (isMySqlFamily(dialect) || dialect == DatabaseKind::ClickHouse)
        text.replace(QLatin1Char('\\'), QStringLiteral("\\\\"));
    text.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QLatin1Char('\'') + text + QLatin1Char('\'');
}

QString castToTextExpr(const QString &quotedCol, DatabaseKind dialect) {
    if (isMySqlFamily(dialect))
        return QStringLiteral("CAST(%1 AS CHAR)").arg(quotedCol);
    if (usesOracleSql(dialect))
        return QStringLiteral("TO_CHAR(%1)").arg(quotedCol);
    if (dialect == DatabaseKind::SQLServer)
        return QStringLiteral("CAST(%1 AS NVARCHAR(MAX))").arg(quotedCol);
    return QStringLiteral("CAST(%1 AS TEXT)").arg(quotedCol);
}

QString buildPreviewSqlForRow(DatabaseKind dialect,
                              const CatalogNode &table,
                              const QString &column,
                              const QString &valueText,
                              bool caseSensitive,
                              DatabaseSearchMode mode) {
    const QString qualified = formatQualifiedPreviewTableName(dialect, table);
    const QString colSql = quoteIdentifier(column, dialect);
    QString cond;
    if (mode == DatabaseSearchMode::Exact) {
        if (caseSensitive)
            cond = QStringLiteral("%1 = %2").arg(castToTextExpr(colSql, dialect), escapeSqlLiteral(valueText, dialect));
        else
            cond = QStringLiteral("LOWER(%1) = LOWER(%2)").arg(castToTextExpr(colSql, dialect), escapeSqlLiteral(valueText, dialect));
    } else {
        const QString pattern = mode == DatabaseSearchMode::StartsWith
                                    ? valueText + QLatin1Char('%')
                                    : QLatin1Char('%') + valueText + QLatin1Char('%');
        const QString expr = caseSensitive ? castToTextExpr(colSql, dialect)
                                           : QStringLiteral("LOWER(%1)").arg(castToTextExpr(colSql, dialect));
        const QString rhs = caseSensitive ? escapeSqlLiteral(pattern, dialect)
                                          : QStringLiteral("LOWER(%1)").arg(escapeSqlLiteral(pattern, dialect));
        cond = QStringLiteral("%1 LIKE %2").arg(expr, rhs);
    }
    if (dialect == DatabaseKind::SQLServer)
        return QStringLiteral("SELECT TOP 100 * FROM %1 WHERE %2;").arg(qualified, cond);
    if (usesOracleSql(dialect) || dialect == DatabaseKind::Db2)
        return QStringLiteral("SELECT * FROM %1 WHERE %2 FETCH FIRST 100 ROWS ONLY;").arg(qualified, cond);
    return QStringLiteral("SELECT * FROM %1 WHERE %2 LIMIT 100;").arg(qualified, cond);
}

bool valueMatchesQuery(const QString &text,
                       const QString &query,
                       DatabaseSearchMode mode,
                       bool caseSensitive) {
    const Qt::CaseSensitivity cs = caseSensitive ? Qt::CaseSensitive : Qt::CaseInsensitive;
    switch (mode) {
    case DatabaseSearchMode::Exact:
        return text.compare(query, cs) == 0;
    case DatabaseSearchMode::StartsWith:
        return text.startsWith(query, cs);
    case DatabaseSearchMode::Contains:
    case DatabaseSearchMode::WholeWord:
    case DatabaseSearchMode::Regex:
        return text.contains(query, cs);
    }
    return text.contains(query, cs);
}

QString compactCellText(const QVariant &v) {
    if (!v.isValid() || v.isNull())
        return QStringLiteral("NULL");
    if (v.userType() == QMetaType::QByteArray)
        return QStringLiteral("<BLOB>");
    QString s = v.toString().simplified();
    if (s.size() > 120)
        s = s.left(120) + QStringLiteral(" …");
    return s;
}

} // namespace

QStringList filterSearchableColumns(const QVector<TableColumn> &columns,
                                    FullTextColumnScope scope,
                                    int maxColumns) {
    QStringList out;
    const int cap = qMax(1, maxColumns);
    for (int i = 0; i < columns.size() && out.size() < cap; ++i) {
        const auto &col = columns.at(i);
        const QString name = col.name.trimmed();
        if (name.isEmpty())
            continue;
        const QString typeLower = col.type.trimmed().toLower();
        if (isBinaryOrSpatialType(typeLower))
            continue;
        if (scope == FullTextColumnScope::TextOnly) {
            if (!typeLower.isEmpty() && !isTextType(typeLower))
                continue;
        } else if (scope == FullTextColumnScope::TextAndNumeric) {
            if (!typeLower.isEmpty() && !isTextType(typeLower) && !isNumericType(typeLower))
                continue;
        }
        out.append(name);
    }
    return out;
}

QString buildFullTextTableScanSql(DatabaseKind dialect,
                                  const CatalogNode &table,
                                  const QStringList &columns,
                                  const FullTextDataSearchOptions &options,
                                  QVector<QVariant> &bindParams) {
    bindParams.clear();
    if (columns.isEmpty())
        return {};

    const QString qualified = formatQualifiedPreviewTableName(dialect, table);
    QStringList selectCols;
    QStringList predicates;
    const int limitRows = qBound(1, options.maxMatchesPerTable, 500);
    const QString rawQuery = options.query;
    const QString likeLiteral = (options.mode == DatabaseSearchMode::StartsWith)
                                    ? escapeSqlLikePattern(rawQuery) + QLatin1Char('%')
                                    : QLatin1Char('%') + escapeSqlLikePattern(rawQuery) + QLatin1Char('%');

    for (int i = 0; i < columns.size(); ++i) {
        const QString qCol = quoteIdentifier(columns.at(i), dialect);
        selectCols.append(qCol);
        const QString textExpr = castToTextExpr(qCol, dialect);
        if (options.mode == DatabaseSearchMode::Exact) {
            if (options.caseSensitive) {
                predicates.append(QStringLiteral("%1 = %2").arg(textExpr, escapeSqlLiteral(rawQuery, dialect)));
            } else {
                predicates.append(QStringLiteral("LOWER(%1) = LOWER(%2)")
                                      .arg(textExpr, escapeSqlLiteral(rawQuery, dialect)));
            }
        } else {
            const QString lhs = options.caseSensitive ? textExpr : QStringLiteral("LOWER(%1)").arg(textExpr);
            const QString rhsBase = escapeSqlLiteral(likeLiteral, dialect);
            const QString rhs = options.caseSensitive ? rhsBase : QStringLiteral("LOWER(%1)").arg(rhsBase);
            if (dialect == DatabaseKind::SQLServer)
                predicates.append(QStringLiteral("%1 LIKE %2 ESCAPE '\\'").arg(lhs, rhs));
            else if (usesPostgresCompatibleSql(dialect) || isDistributedPostgres(dialect) ||
                     dialect == DatabaseKind::SQLite || dialect == DatabaseKind::DuckDb)
                predicates.append(QStringLiteral("%1 LIKE %2 ESCAPE '\\'").arg(lhs, rhs));
            else
                predicates.append(QStringLiteral("%1 LIKE %2").arg(lhs, rhs));
        }
    }

    const QString proj = selectCols.join(QStringLiteral(", "));
    const QString whereSql = predicates.join(QStringLiteral(" OR "));
    if (dialect == DatabaseKind::SQLServer)
        return QStringLiteral("SELECT TOP %1 %2 FROM %3 WHERE %4").arg(limitRows).arg(proj, qualified, whereSql);
    if (usesOracleSql(dialect) || dialect == DatabaseKind::Db2)
        return QStringLiteral("SELECT %1 FROM %2 WHERE %3 FETCH FIRST %4 ROWS ONLY").arg(proj, qualified, whereSql).arg(limitRows);
    return QStringLiteral("SELECT %1 FROM %2 WHERE %3 LIMIT %4").arg(proj, qualified, whereSql).arg(limitRows);
}

FullTextDataSearchResult runFullTextDataSearch(
    const ConnectionProfile &profile,
    const FullTextDataSearchOptions &options,
    const Cancellation &cancel,
    const std::function<void(int done, int total, const QString &tableName)> &onProgress,
    const std::function<void(const FullTextDataMatch &)> &onMatch) {
    FullTextDataSearchResult result;
    const QString query = options.query.trimmed();
    if (query.isEmpty())
        return result;

    try {
        ConnectionProfile effectiveProfile = profile;
        if (!options.database.trimmed().isEmpty())
            effectiveProfile.database = options.database.trimmed();
        const QString requestedSchema = options.schema.trimmed();
        CatalogNode scopeNode;
        scopeNode.database = effectiveProfile.database;
        scopeNode.schema = requestedSchema;
        if (!requestedSchema.isEmpty()) {
            scopeNode.kind = QStringLiteral("schema");
            scopeNode.name = requestedSchema;
        } else if (!effectiveProfile.database.isEmpty()) {
            scopeNode.kind = QStringLiteral("database");
            scopeNode.name = effectiveProfile.database;
        } else {
            scopeNode.kind = QStringLiteral("connection");
            scopeNode.name = effectiveProfile.name;
        }
        effectiveProfile = scopeDatabase(std::move(effectiveProfile), scopeNode);
        auto db = connectDatabase(effectiveProfile);
        if (!db) {
            result.warnings.append(quesail::trText(QStringLiteral("无法建立数据库连接")));
            return result;
        }

        QVector<CatalogNode> targetNodes;
        if (!options.targetNodes.isEmpty()) {
            targetNodes.reserve(options.targetNodes.size());
            for (int i = 0; i < int(options.targetNodes.size()); ++i) {
                CatalogNode node = options.targetNodes.at(i);
                node.kind = QStringLiteral("table");
                if (node.database.isEmpty())
                    node.database = effectiveProfile.database;
                if (node.schema.isEmpty())
                    node.schema = requestedSchema;
                if (node.object.isEmpty())
                    node.object = node.name;
                if (node.name.isEmpty())
                    node.name = node.object;
                if (!node.object.trimmed().isEmpty())
                    targetNodes.append(node);
            }
        } else if (!options.tables.isEmpty()) {
            targetNodes.reserve(options.tables.size());
            for (int i = 0; i < int(options.tables.size()); ++i) {
                const QString tableName = options.tables.at(i).trimmed();
                if (tableName.isEmpty())
                    continue;
                CatalogNode node;
                node.kind = QStringLiteral("table");
                node.database = effectiveProfile.database;
                node.schema = requestedSchema;
                node.object = tableName;
                node.name = tableName;
                targetNodes.append(node);
            }
        } else {
            try {
                targetNodes = collectScopeTables(*db, effectiveProfile, scopeNode, cancel);
            } catch (const std::exception &) {
                if (cancel && cancel->load()) {
                    result.cancelled = true;
                    return result;
                }
            }
            if (targetNodes.isEmpty()) {
                const QStringList fallbackTables = db->tables();
                targetNodes.reserve(fallbackTables.size());
                for (int i = 0; i < int(fallbackTables.size()); ++i) {
                    const QString tableName = fallbackTables.at(i).trimmed();
                    if (tableName.isEmpty())
                        continue;
                    CatalogNode node;
                    node.kind = QStringLiteral("table");
                    node.database = effectiveProfile.database;
                    node.schema = requestedSchema;
                    node.object = tableName;
                    node.name = tableName;
                    targetNodes.append(node);
                }
            }
        }

        const int total = int(targetNodes.size());
        const int totalCap = qBound(1, options.maxTotalMatches, 5000);
        QueryLimits limits;
        limits.maxRows = qBound(1, options.maxMatchesPerTable, 500);
        limits.maxCellBytes = 65536;
        limits.maxBytes = 8 * 1024 * 1024;

        QHash<QString, QVector<TableColumn>> prefetchedCols;
        auto nodeCacheKey = [](const QString &sch, const QString &obj) {
            return sch.trimmed() + QLatin1Char('\n') + obj.trimmed();
        };
        if (total >= 2) {
            const auto k = effectiveProfile.driver;
            const bool canBatch = isMySqlFamily(k) || usesNativePostgres(k) ||
                                  usesOracleSql(k) || k == DatabaseKind::Dameng || k == DatabaseKind::SQLServer;
            if (canBatch) {
                auto litVal = [k](QString s) {
                    if (isMySqlFamily(k))
                        return s.isEmpty() ? QStringLiteral("''")
                            : QStringLiteral("CONVERT(X'") + QString::fromLatin1(s.toUtf8().toHex()) + QStringLiteral("' USING utf8mb4)");
                    if (usesNativePostgres(k)) s.replace(QLatin1Char('\\'), QStringLiteral("\\\\"));
                    s.replace(QLatin1Char('\''), QStringLiteral("''"));
                    return (usesNativePostgres(k) ? QStringLiteral("E'") : k == DatabaseKind::SQLServer ? QStringLiteral("N'") : QStringLiteral("'")) + s + QLatin1Char('\'');
                };
                QHash<QString, QStringList> tablesByScope;
                for (int i = 0; i < total; ++i) {
                    const auto &node = targetNodes.at(i);
                    const QString nodeSchema = node.schema.trimmed();
                    const QString scopeVal = isMySqlFamily(k)
                        ? (node.database.trimmed().isEmpty() ? effectiveProfile.database : node.database.trimmed())
                        : (nodeSchema.isEmpty() && k == DatabaseKind::SQLServer ? QStringLiteral("dbo")
                           : nodeSchema.isEmpty() && usesNativePostgres(k) ? QStringLiteral("public") : nodeSchema);
                    if (!scopeVal.isEmpty() && !node.object.trimmed().isEmpty())
                        tablesByScope[scopeVal].append(node.object.trimmed());
                }
                for (auto sit = tablesByScope.cbegin(); sit != tablesByScope.cend(); ++sit) {
                    const QString scopeVal = sit.key();
                    const QStringList &scopeTables = sit.value();
                    const QString scopeLit = litVal(scopeVal);
                    for (int off = 0; off < int(scopeTables.size()); off += 64) {
                        if (cancel && cancel->load()) break;
                        QStringList chunk;
                        const int end = std::min(off + 64, int(scopeTables.size()));
                        for (int i = off; i < end; ++i)
                            chunk.append(litVal(scopeTables.at(i)));
                        if (chunk.isEmpty()) continue;
                        const QString inList = chunk.join(QStringLiteral(", "));
                        QString sql;
                        if (isMySqlFamily(k)) {
                            sql = QStringLiteral("SELECT table_name, column_name, column_type FROM information_schema.columns "
                                                 "WHERE table_schema = %1 AND table_name IN (%2) ORDER BY table_name, ordinal_position").arg(scopeLit, inList);
                        } else if (usesNativePostgres(k)) {
                            sql = QStringLiteral("SELECT t.relname, a.attname, format_type(a.atttypid, a.atttypmod) "
                                                 "FROM pg_catalog.pg_attribute a JOIN pg_catalog.pg_class t ON t.oid = a.attrelid "
                                                 "JOIN pg_catalog.pg_namespace s ON s.oid = t.relnamespace "
                                                 "WHERE s.nspname = %1 AND t.relname IN (%2) AND a.attnum > 0 AND NOT a.attisdropped ORDER BY t.relname, a.attnum").arg(scopeLit, inList);
                        } else if (k == DatabaseKind::SQLServer) {
                            sql = QStringLiteral("SELECT t.name, c.name, TYPE_NAME(c.user_type_id) FROM sys.tables t "
                                                 "JOIN sys.schemas s ON s.schema_id = t.schema_id JOIN sys.columns c ON c.object_id = t.object_id "
                                                 "WHERE s.name = %1 AND t.name IN (%2) ORDER BY t.name, c.column_id").arg(scopeLit, inList);
                        } else if (k == DatabaseKind::Dameng) {
                            sql = QStringLiteral("SELECT table_name, column_name, data_type FROM SYS.ALL_TAB_COLUMNS "
                                                 "WHERE owner = %1 AND table_name IN (%2) ORDER BY table_name, column_id").arg(scopeLit, inList);
                        } else {
                            sql = QStringLiteral("SELECT table_name, column_name, data_type FROM all_tab_cols "
                                                 "WHERE owner = %1 AND table_name IN (%2) AND hidden_column = 'NO' ORDER BY table_name, column_id").arg(scopeLit, inList);
                        }
                        try {
                            const auto qr = db->execute(sql, {16384, 4 * 1024 * 1024, 16 * 1024 * 1024}, cancel);
                            if (!qr.cancelled && qr.error.isEmpty() && !qr.truncated && !qr.cellTruncated) {
                                for (const auto &row : qr.rows) {
                                    const QString tbl = row.value(0).toString();
                                    if (tbl.isEmpty()) continue;
                                    TableColumn col;
                                    col.name = col.originalName = row.value(1).toString();
                                    col.type = row.value(2).toString();
                                    prefetchedCols[nodeCacheKey(scopeVal, tbl)].append(col);
                                }
                            }
                        } catch (const std::exception &) {
                            if (cancel && cancel->load()) break;
                        }
                    }
                }
            }
        }

        for (int t = 0; t < total; ++t) {
            if (cancel && cancel->load()) {
                result.cancelled = true;
                break;
            }
            if (result.matches.size() >= totalCap) {
                result.truncated = true;
                break;
            }
            const CatalogNode node = targetNodes.at(t);
            const QString tableName = node.object.trimmed();
            if (tableName.isEmpty())
                continue;
            const QString displayTable = node.schema.trimmed().isEmpty()
                                             ? tableName
                                             : (node.schema.trimmed() + QLatin1Char('.') + tableName);
            if (onProgress)
                onProgress(t, total, displayTable);

            const auto k = effectiveProfile.driver;
            const QString nodeSchema = node.schema.trimmed();
            const QString scopeVal = isMySqlFamily(k)
                ? (node.database.trimmed().isEmpty() ? effectiveProfile.database : node.database.trimmed())
                : (nodeSchema.isEmpty() && k == DatabaseKind::SQLServer ? QStringLiteral("dbo")
                   : nodeSchema.isEmpty() && usesNativePostgres(k) ? QStringLiteral("public") : nodeSchema);

            QStringList columns;
            const auto pfIt = prefetchedCols.constFind(nodeCacheKey(scopeVal, tableName));
            if (pfIt != prefetchedCols.cend() && !pfIt.value().isEmpty()) {
                columns = filterSearchableColumns(pfIt.value(), options.columnScope, options.maxColumnsPerTable);
            } else try {
                const TableDefinition def = readTableDefinition(*db, effectiveProfile, node, cancel, false);
                columns = filterSearchableColumns(def.columns, options.columnScope, options.maxColumnsPerTable);
            } catch (const std::exception &ex) {
                result.warnings.append(quesail::trText(QStringLiteral("%1 读取列失败：%2"))
                                           .arg(displayTable, QString::fromUtf8(ex.what())));
                continue;
            }
            if (columns.isEmpty())
                continue;

            QVector<QVariant> binds;
            const QString sql = buildFullTextTableScanSql(effectiveProfile.driver, node, columns, options, binds);
            if (sql.isEmpty())
                continue;

            ++result.tablesScanned;
            QueryResult qr;
            try {
                qr = db->execute(sql, limits, cancel);
            } catch (const std::exception &ex) {
                if (cancel && cancel->load()) {
                    result.cancelled = true;
                    break;
                }
                result.warnings.append(quesail::trText(QStringLiteral("%1 扫描失败：%2"))
                                           .arg(displayTable, QString::fromUtf8(ex.what())));
                continue;
            }
            if (!qr.error.isEmpty()) {
                result.warnings.append(quesail::trText(QStringLiteral("%1 扫描出错：%2")).arg(displayTable, qr.error));
                continue;
            }
            if (qr.rows.isEmpty())
                continue;

            bool tableHadMatch = false;
            for (int r = 0; r < qr.rows.size(); ++r) {
                if (result.matches.size() >= totalCap) {
                    result.truncated = true;
                    break;
                }
                const auto &row = qr.rows.at(r);
                QString matchedCol;
                QString matchedVal;
                QVariant filterVal;
                QStringList summaryParts;
                for (int c = 0; c < qr.columns.size() && c < row.size(); ++c) {
                    const QString colName = qr.columns.at(c);
                    const QString text = compactCellText(row.at(c));
                    if (summaryParts.size() < 4 && !row.at(c).isNull())
                        summaryParts.append(colName + QLatin1Char('=') + text.left(40));
                    if (matchedCol.isEmpty() && valueMatchesQuery(row.at(c).toString(), query, options.mode, options.caseSensitive)) {
                        matchedCol = colName;
                        matchedVal = text;
                        filterVal = row.at(c);
                    }
                }
                if (matchedCol.isEmpty() && !qr.columns.isEmpty() && !row.isEmpty()) {
                    matchedCol = qr.columns.at(0);
                    matchedVal = compactCellText(row.at(0));
                    filterVal = row.at(0);
                }

                FullTextDataMatch hit;
                hit.table = node;
                hit.matchedColumn = matchedCol;
                hit.matchedValue = matchedVal;
                hit.rowSummary = summaryParts.join(QStringLiteral(" · "));
                hit.filterValue = filterVal;
                hit.previewSql = buildPreviewSqlForRow(
                    effectiveProfile.driver, node, matchedCol, query, options.caseSensitive, options.mode);
                result.matches.append(hit);
                tableHadMatch = true;
                if (onMatch)
                    onMatch(hit);
            }
            if (tableHadMatch)
                ++result.tablesMatched;
        }
        if (onProgress)
            onProgress(total, total, QString{});
    } catch (const std::exception &ex) {
        result.warnings.append(QString::fromUtf8(ex.what()));
    }
    return result;
}

} // namespace quesail
