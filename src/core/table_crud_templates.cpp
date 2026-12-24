// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/table_crud_templates.hpp"

#include "quesail/i18n.hpp"
#include "quesail/query_snippets.hpp"

#include <QSet>
#include <algorithm>

namespace quesail {
namespace {

enum class QuoteStyle {
    DoubleQuote,
    Backtick,
    Brackets
};

enum class UpsertDialect {
    MysqlDuplicateKey,
    PostgresOnConflict,
    SqlMerge,
    FallbackInsert
};

bool isBacktickDialect(DatabaseKind kind) {
    return isMySqlFamily(kind) || isAnalyticalMySql(kind) ||
           kind == DatabaseKind::CustomMySql ||
           kind == DatabaseKind::Dolt ||
           kind == DatabaseKind::SingleStore ||
           kind == DatabaseKind::GBase8a ||
           kind == DatabaseKind::Hive ||
           kind == DatabaseKind::SparkSql ||
           kind == DatabaseKind::DatabricksSql ||
           kind == DatabaseKind::BigQuery;
}

QuoteStyle quoteStyleFor(DatabaseKind kind) {
    if (isBacktickDialect(kind))
        return QuoteStyle::Backtick;
    if (kind == DatabaseKind::SQLServer || kind == DatabaseKind::Access)
        return QuoteStyle::Brackets;
    return QuoteStyle::DoubleQuote;
}

QString quoteCrudIdent(const QString &identifier, DatabaseKind kind) {
    const QuoteStyle style = quoteStyleFor(kind);
    QString escaped = identifier;
    if (style == QuoteStyle::Backtick) {
        escaped.replace(QLatin1Char('`'), QStringLiteral("``"));
        return QStringLiteral("`") + escaped + QStringLiteral("`");
    }
    if (style == QuoteStyle::Brackets) {
        escaped.replace(QLatin1Char(']'), QStringLiteral("]]"));
        return QStringLiteral("[") + escaped + QStringLiteral("]");
    }
    escaped.replace(QLatin1Char('"'), QStringLiteral("\"\""));
    return QStringLiteral("\"") + escaped + QStringLiteral("\"");
}

QString qualifiedTableName(const TableDefinition &def, DatabaseKind kind) {
    const QString table = def.node.name.trimmed().isEmpty()
                              ? QStringLiteral("table_name")
                              : def.node.name.trimmed();
    QString schema = def.node.schema.trimmed();
    if (schema.isEmpty() && isBacktickDialect(kind))
        schema = def.node.database.trimmed();
    if (!schema.isEmpty())
        return quoteCrudIdent(schema, kind) + QLatin1Char('.') + quoteCrudIdent(table, kind);
    return quoteCrudIdent(table, kind);
}

UpsertDialect upsertDialectFor(DatabaseKind kind) {
    switch (kind) {
    case DatabaseKind::MySQL:
    case DatabaseKind::CustomMySql:
    case DatabaseKind::MariaDB:
    case DatabaseKind::TiDB:
    case DatabaseKind::OceanBase:
    case DatabaseKind::PolarDbMySql:
    case DatabaseKind::PolarDbX:
    case DatabaseKind::PolarDbXStandard:
    case DatabaseKind::GoldenDb:
    case DatabaseKind::TdSql:
    case DatabaseKind::GreatSql:
    case DatabaseKind::Dolt:
        return UpsertDialect::MysqlDuplicateKey;

    case DatabaseKind::PostgreSQL:
    case DatabaseKind::CustomPostgres:
    case DatabaseKind::TimescaleDb:
    case DatabaseKind::SQLite:
    case DatabaseKind::Turso:
    case DatabaseKind::CloudflareD1:
    case DatabaseKind::Rqlite:
    case DatabaseKind::DuckDb:
    case DatabaseKind::CockroachDb:
    case DatabaseKind::YugabyteDb:
    case DatabaseKind::Kingbase:
    case DatabaseKind::OpenGauss:
    case DatabaseKind::GaussDb:
    case DatabaseKind::MogDb:
    case DatabaseKind::HighGo:
    case DatabaseKind::Vastbase:
    case DatabaseKind::UxDb:
    case DatabaseKind::IvorySql:
    case DatabaseKind::Doltgres:
    case DatabaseKind::PolarDbPostgres:
    case DatabaseKind::OpenTenBase:
    case DatabaseKind::Cloudberry:
    case DatabaseKind::GBase8c:
    case DatabaseKind::RisingWave:
        return UpsertDialect::PostgresOnConflict;

    case DatabaseKind::Oracle:
    case DatabaseKind::OceanBaseOracle:
    case DatabaseKind::SQLServer:
    case DatabaseKind::Dameng:
    case DatabaseKind::YashanDb:
    case DatabaseKind::Db2:
    case DatabaseKind::Firebird:
    case DatabaseKind::SapHana:
        return UpsertDialect::SqlMerge;

    default:
        return UpsertDialect::FallbackInsert;
    }
}

bool usesTopLimitClause(DatabaseKind kind) {
    return kind == DatabaseKind::SQLServer || kind == DatabaseKind::Access;
}

bool usesFetchFirstClause(DatabaseKind kind) {
    return kind == DatabaseKind::Oracle ||
           kind == DatabaseKind::OceanBaseOracle ||
           kind == DatabaseKind::Dameng ||
           kind == DatabaseKind::YashanDb ||
           kind == DatabaseKind::Db2 ||
           kind == DatabaseKind::Firebird ||
           kind == DatabaseKind::SapHana;
}

QString mergeDummyFromClause(DatabaseKind kind) {
    switch (kind) {
    case DatabaseKind::Oracle:
    case DatabaseKind::OceanBaseOracle:
    case DatabaseKind::Dameng:
    case DatabaseKind::YashanDb:
        return QStringLiteral(" FROM DUAL");
    case DatabaseKind::Db2:
        return QStringLiteral(" FROM SYSIBM.SYSDUMMY1");
    case DatabaseKind::Firebird:
        return QStringLiteral(" FROM RDB$DATABASE");
    case DatabaseKind::SapHana:
        return QStringLiteral(" FROM DUMMY");
    default:
        return QString();
    }
}

QString makePlaceholderName(const QString &columnName) {
    QString out;
    out.reserve(columnName.size());
    for (int i = 0; i < columnName.size(); ++i) {
        const QChar ch = columnName.at(i);
        if (ch.isLetterOrNumber() || ch == QLatin1Char('_'))
            out.append(ch);
        else
            out.append(QLatin1Char('_'));
    }
    if (out.isEmpty() || out.at(0).isDigit())
        out.prepend(QStringLiteral("p_"));
    return out;
}

QString placeholderFor(const QString &columnName) {
    return QLatin1Char(':') + makePlaceholderName(columnName);
}

QStringList extractAllColumnNames(const TableDefinition &def) {
    QStringList names;
    names.reserve(int(def.columns.size()));
    for (int i = 0; i < int(def.columns.size()); ++i) {
        const QString name = def.columns.at(i).name.trimmed();
        if (!name.isEmpty())
            names.append(name);
    }
    return names;
}

QStringList extractWritableColumnNames(const TableDefinition &def) {
    QStringList names;
    names.reserve(int(def.columns.size()));
    for (int i = 0; i < int(def.columns.size()); ++i) {
        const TableColumn &col = def.columns.at(i);
        const QString name = col.name.trimmed();
        if (name.isEmpty())
            continue;
        if (!col.generatedExpression.trimmed().isEmpty())
            continue;
        names.append(name);
    }
    return names;
}

QStringList extractPrimaryKeyColumns(const TableDefinition &def) {
    struct IndexedPk {
        int order = 0;
        QString name;
    };
    QVector<IndexedPk> pkItems;
    for (int i = 0; i < int(def.columns.size()); ++i) {
        const TableColumn &col = def.columns.at(i);
        if (col.primaryKey > 0 && !col.name.trimmed().isEmpty())
            pkItems.append(IndexedPk{col.primaryKey, col.name.trimmed()});
    }
    if (!pkItems.isEmpty()) {
        std::stable_sort(pkItems.begin(), pkItems.end(),
                         [](const IndexedPk &a, const IndexedPk &b) {
                             return a.order < b.order;
                         });
        QStringList result;
        QSet<QString> seen;
        for (int i = 0; i < int(pkItems.size()); ++i) {
            const QString key = pkItems.at(i).name.toLower();
            if (!seen.contains(key)) {
                seen.insert(key);
                result.append(pkItems.at(i).name);
            }
        }
        return result;
    }

    const QString pkName = def.primaryKeyName.trimmed();
    for (int i = 0; i < int(def.objects.size()); ++i) {
        const TableObject &obj = def.objects.at(i);
        if (obj.kind != TableObjectKind::Index || obj.columns.isEmpty())
            continue;
        const QString objName = obj.name.trimmed();
        const bool explicitPkMatch = !pkName.isEmpty() &&
                                     objName.compare(pkName, Qt::CaseInsensitive) == 0;
        const bool namedPrimary = obj.unique &&
                                  (objName.compare(QStringLiteral("PRIMARY"), Qt::CaseInsensitive) == 0 ||
                                   objName.compare(QStringLiteral("PRIMARY KEY"), Qt::CaseInsensitive) == 0 ||
                                   (obj.constraint &&
                                    (objName.startsWith(QStringLiteral("pk_"), Qt::CaseInsensitive) ||
                                     objName.endsWith(QStringLiteral("_pkey"), Qt::CaseInsensitive))));
        if (explicitPkMatch || namedPrimary) {
            QStringList result;
            QSet<QString> seen;
            for (int j = 0; j < int(obj.columns.size()); ++j) {
                const QString col = obj.columns.at(j).trimmed();
                if (!col.isEmpty() && !seen.contains(col.toLower())) {
                    seen.insert(col.toLower());
                    result.append(col);
                }
            }
            if (!result.isEmpty())
                return result;
        }
    }
    return {};
}

QString noPkWarningComment() {
    return QStringLiteral("-- 未检测到主键，请核对 WHERE 条件\n");
}

QStringList filterOutColumns(const QStringList &allCols, const QStringList &excluded) {
    QSet<QString> excludedSet;
    for (int i = 0; i < int(excluded.size()); ++i)
        excludedSet.insert(excluded.at(i).toLower());
    QStringList out;
    for (int i = 0; i < int(allCols.size()); ++i) {
        if (!excludedSet.contains(allCols.at(i).toLower()))
            out.append(allCols.at(i));
    }
    return out;
}

QString formatIndentedList(const QStringList &items) {
    QStringList lines;
    lines.reserve(int(items.size()));
    for (int i = 0; i < int(items.size()); ++i)
        lines.append(QStringLiteral("    ") + items.at(i));
    return lines.join(QStringLiteral(",\n"));
}

QString buildWhereClauseByPk(const QStringList &pkCols, DatabaseKind kind) {
    if (pkCols.isEmpty())
        return QStringLiteral("WHERE /* 请补充定位条件 */ 1 = 0");
    QStringList parts;
    parts.reserve(int(pkCols.size()));
    for (int i = 0; i < int(pkCols.size()); ++i) {
        const QString col = pkCols.at(i);
        parts.append(quoteCrudIdent(col, kind) + QStringLiteral(" = ") + placeholderFor(col));
    }
    return QStringLiteral("WHERE ") + parts.join(QStringLiteral("\n  AND "));
}

QString buildInsertStatement(const QString &tableSql,
                             const QStringList &cols,
                             DatabaseKind kind) {
    QStringList quotedCols;
    QStringList values;
    quotedCols.reserve(int(cols.size()));
    values.reserve(int(cols.size()));
    for (int i = 0; i < int(cols.size()); ++i) {
        quotedCols.append(quoteCrudIdent(cols.at(i), kind));
        values.append(placeholderFor(cols.at(i)));
    }
    return QStringLiteral("INSERT INTO ") + tableSql + QStringLiteral(" (\n") +
           formatIndentedList(quotedCols) +
           QStringLiteral("\n) VALUES (\n") +
           formatIndentedList(values) +
           QStringLiteral("\n);");
}

bool isSqlIdentChar(QChar ch) {
    return ch.isLetterOrNumber() || ch == QLatin1Char('_') || ch == QLatin1Char('$');
}

bool isParamStartChar(QChar ch) {
    return ch.isLetter() || ch == QLatin1Char('_');
}

bool isParamBodyChar(QChar ch) {
    return ch.isLetterOrNumber() || ch == QLatin1Char('_');
}

// Advances `i` past a single-quoted string literal starting at `i` (where text[i] == '\'').
// Returns the index immediately after the closing quote (or text.size() if unterminated).
int skipSingleQuotedString(const QString &text, int i) {
    const int n = int(text.size());
    ++i; // skip opening '\''
    while (i < n) {
        const QChar ch = text.at(i);
        if (ch == QLatin1Char('\\')) {
            i += 2;
            continue;
        }
        if (ch == QLatin1Char('\'')) {
            if (i + 1 < n && text.at(i + 1) == QLatin1Char('\'')) {
                i += 2; // escaped doubled quote
                continue;
            }
            return i + 1;
        }
        ++i;
    }
    return n;
}

int skipLineComment(const QString &text, int i) {
    const int n = int(text.size());
    while (i < n && text.at(i) != QLatin1Char('\n'))
        ++i;
    return i;
}

int skipBlockComment(const QString &text, int i) {
    const int n = int(text.size());
    i += 2; // skip "/*"
    while (i + 1 < n) {
        if (text.at(i) == QLatin1Char('*') && text.at(i + 1) == QLatin1Char('/'))
            return i + 2;
        ++i;
    }
    return n;
}

} // namespace

QString tableCrudTemplateLabel(TableCrudTemplateKind kind) {
    switch (kind) {
    case TableCrudTemplateKind::SelectExplicit:
        return quesail::trText(QStringLiteral("SELECT 显式列查询"));
    case TableCrudTemplateKind::InsertNamed:
        return quesail::trText(QStringLiteral("INSERT 命名插入"));
    case TableCrudTemplateKind::UpdateByPk:
        return quesail::trText(QStringLiteral("UPDATE 按主键更新"));
    case TableCrudTemplateKind::DeleteByPk:
        return quesail::trText(QStringLiteral("DELETE 按主键删除"));
    case TableCrudTemplateKind::UpsertMerge:
        return quesail::trText(QStringLiteral("UPSERT / MERGE 写入或更新"));
    case TableCrudTemplateKind::SelectCountGroupBy:
        return quesail::trText(QStringLiteral("SELECT COUNT 分组统计"));
    }
    return QString();
}

QString buildTableCrudTemplateSql(const TableDefinition &def,
                                  DatabaseKind kind,
                                  TableCrudTemplateKind templateKind) {
    const QString tableSql = qualifiedTableName(def, kind);
    const QStringList allCols = extractAllColumnNames(def);
    const QStringList writableCols = extractWritableColumnNames(def);
    const QStringList effectiveInsertCols = writableCols.isEmpty() ? allCols : writableCols;
    const QStringList pkCols = extractPrimaryKeyColumns(def);
    const QStringList nonPkCols = filterOutColumns(effectiveInsertCols, pkCols);

    switch (templateKind) {
    case TableCrudTemplateKind::SelectExplicit: {
        QStringList quoted;
        if (allCols.isEmpty()) {
            quoted.append(QStringLiteral("*"));
        } else {
            quoted.reserve(int(allCols.size()));
            for (int i = 0; i < int(allCols.size()); ++i)
                quoted.append(quoteCrudIdent(allCols.at(i), kind));
        }
        QString sql = usesTopLimitClause(kind)
                          ? QStringLiteral("SELECT TOP (100)\n")
                          : QStringLiteral("SELECT\n");
        sql += formatIndentedList(quoted);
        sql += QStringLiteral("\nFROM ") + tableSql;
        if (usesFetchFirstClause(kind))
            sql += QStringLiteral("\nFETCH FIRST 100 ROWS ONLY");
        else if (!usesTopLimitClause(kind))
            sql += QStringLiteral("\nLIMIT 100");
        sql += QLatin1Char(';');
        return sql;
    }

    case TableCrudTemplateKind::InsertNamed: {
        if (effectiveInsertCols.isEmpty()) {
            QString out = quesail::trText(QStringLiteral("-- 表结构中未检测到可插入列\nINSERT INTO "));
            out += tableSql;
            out += QStringLiteral(" () VALUES ();");
            return out;
        }
        return buildInsertStatement(tableSql, effectiveInsertCols, kind);
    }

    case TableCrudTemplateKind::UpdateByPk: {
        const QStringList updateCols = nonPkCols.isEmpty() ? effectiveInsertCols : nonPkCols;
        QString prefix;
        if (pkCols.isEmpty())
            prefix = noPkWarningComment();
        QStringList assignments;
        if (updateCols.isEmpty()) {
            assignments.append(QStringLiteral("/* col */ = :val"));
        } else {
            assignments.reserve(int(updateCols.size()));
            for (int i = 0; i < int(updateCols.size()); ++i) {
                const QString col = updateCols.at(i);
                assignments.append(quoteCrudIdent(col, kind) + QStringLiteral(" = ") + placeholderFor(col));
            }
        }
        return prefix + QStringLiteral("UPDATE ") + tableSql + QStringLiteral("\nSET\n") +
               formatIndentedList(assignments) + QLatin1Char('\n') +
               buildWhereClauseByPk(pkCols, kind) + QLatin1Char(';');
    }

    case TableCrudTemplateKind::DeleteByPk: {
        QString prefix;
        if (pkCols.isEmpty())
            prefix = noPkWarningComment();
        return prefix + QStringLiteral("DELETE FROM ") + tableSql + QLatin1Char('\n') +
               buildWhereClauseByPk(pkCols, kind) + QLatin1Char(';');
    }

    case TableCrudTemplateKind::UpsertMerge: {
        const QStringList cols = effectiveInsertCols.isEmpty() ? pkCols : effectiveInsertCols;
        if (cols.isEmpty()) {
            return noPkWarningComment() + QStringLiteral("INSERT INTO ") + tableSql +
                   QStringLiteral(" () VALUES ();");
        }
        const QString prefix = pkCols.isEmpty() ? noPkWarningComment() : QString();
        const UpsertDialect mode = upsertDialectFor(kind);

        if (mode == UpsertDialect::MysqlDuplicateKey) {
            QString sql = prefix + buildInsertStatement(tableSql, cols, kind);
            sql.chop(1); // remove trailing ';'
            const QStringList updateTargets = nonPkCols.isEmpty() ? cols : nonPkCols;
            QStringList assignments;
            assignments.reserve(int(updateTargets.size()));
            for (int i = 0; i < int(updateTargets.size()); ++i) {
                const QString q = quoteCrudIdent(updateTargets.at(i), kind);
                assignments.append(q + QStringLiteral(" = VALUES(") + q + QLatin1Char(')'));
            }
            sql += QStringLiteral("\nON DUPLICATE KEY UPDATE\n") +
                   formatIndentedList(assignments) + QLatin1Char(';');
            return sql;
        }

        if (mode == UpsertDialect::PostgresOnConflict) {
            QString sql = prefix + buildInsertStatement(tableSql, cols, kind);
            sql.chop(1); // remove trailing ';'
            QStringList quotedPk;
            if (pkCols.isEmpty()) {
                quotedPk.append(QStringLiteral("/* 请补充冲突列 */"));
            } else {
                quotedPk.reserve(int(pkCols.size()));
                for (int i = 0; i < int(pkCols.size()); ++i)
                    quotedPk.append(quoteCrudIdent(pkCols.at(i), kind));
            }
            sql += QStringLiteral("\nON CONFLICT (") + quotedPk.join(QStringLiteral(", ")) + QLatin1Char(')');
            if (nonPkCols.isEmpty()) {
                sql += QStringLiteral(" DO NOTHING;");
            } else {
                QStringList assignments;
                assignments.reserve(int(nonPkCols.size()));
                for (int i = 0; i < int(nonPkCols.size()); ++i) {
                    const QString q = quoteCrudIdent(nonPkCols.at(i), kind);
                    assignments.append(q + QStringLiteral(" = EXCLUDED.") + q);
                }
                sql += QStringLiteral(" DO UPDATE SET\n") +
                       formatIndentedList(assignments) + QLatin1Char(';');
            }
            return sql;
        }

        if (mode == UpsertDialect::SqlMerge) {
            QStringList selectItems;
            QStringList insertCols;
            QStringList insertVals;
            selectItems.reserve(int(cols.size()));
            insertCols.reserve(int(cols.size()));
            insertVals.reserve(int(cols.size()));
            for (int i = 0; i < int(cols.size()); ++i) {
                const QString col = cols.at(i);
                const QString q = quoteCrudIdent(col, kind);
                selectItems.append(placeholderFor(col) + QStringLiteral(" AS ") + q);
                insertCols.append(q);
                insertVals.append(QStringLiteral("src.") + q);
            }
            QString onCond;
            if (pkCols.isEmpty()) {
                onCond = QStringLiteral("1 = 0 /* 请补充匹配键条件 */");
            } else {
                QStringList conds;
                conds.reserve(int(pkCols.size()));
                for (int i = 0; i < int(pkCols.size()); ++i) {
                    const QString q = quoteCrudIdent(pkCols.at(i), kind);
                    conds.append(QStringLiteral("tgt.") + q + QStringLiteral(" = src.") + q);
                }
                onCond = conds.join(QStringLiteral(" AND "));
            }
            QString sql = prefix +
                          QStringLiteral("MERGE INTO ") + tableSql + QStringLiteral(" tgt\n") +
                          QStringLiteral("USING (\n    SELECT ") +
                          selectItems.join(QStringLiteral(", ")) +
                          mergeDummyFromClause(kind) +
                          QStringLiteral("\n) src\nON (") + onCond + QLatin1Char(')');
            if (!nonPkCols.isEmpty()) {
                QStringList updates;
                updates.reserve(int(nonPkCols.size()));
                for (int i = 0; i < int(nonPkCols.size()); ++i) {
                    const QString q = quoteCrudIdent(nonPkCols.at(i), kind);
                    updates.append(QStringLiteral("tgt.") + q + QStringLiteral(" = src.") + q);
                }
                sql += QStringLiteral("\nWHEN MATCHED THEN\n    UPDATE SET\n") +
                       formatIndentedList(updates);
            }
            sql += QStringLiteral("\nWHEN NOT MATCHED THEN\n    INSERT (") +
                   insertCols.join(QStringLiteral(", ")) +
                   QStringLiteral(")\n    VALUES (") +
                   insertVals.join(QStringLiteral(", ")) +
                   QStringLiteral(");");
            return sql;
        }

        QString out = prefix;
        out += quesail::trText(QStringLiteral("-- 当前数据库方言暂不支持原生 UPSERT/MERGE，已回退为 INSERT\n"));
        out += buildInsertStatement(tableSql, cols, kind);
        return out;
    }

    case TableCrudTemplateKind::SelectCountGroupBy: {
        const QStringList candidates = nonPkCols.isEmpty() ? allCols : nonPkCols;
        const QString groupCol = candidates.isEmpty()
                                     ? QStringLiteral("/* group_column */")
                                     : quoteCrudIdent(candidates.at(0), kind);
        return QStringLiteral("SELECT\n    ") + groupCol +
               QStringLiteral(",\n    COUNT(*) AS row_count\nFROM ") + tableSql +
               QStringLiteral("\nGROUP BY ") + groupCol +
               QStringLiteral("\nORDER BY row_count DESC;");
    }
    }
    return QString();
}

QString extractWordAtSqlCursor(const QString &text,
                               int cursorPos,
                               int *wordStartOut) {
    if (wordStartOut)
        *wordStartOut = -1;
    const int n = int(text.size());
    if (n == 0)
        return QString();

    int pos = cursorPos;
    if (pos < 0)
        pos = 0;
    if (pos > n)
        pos = n;

    if (pos < n && isSqlIdentChar(text.at(pos))) {
        // cursor sits on a word character
    } else if (pos > 0 && isSqlIdentChar(text.at(pos - 1))) {
        --pos;
    } else {
        return QString();
    }

    int start = pos;
    while (start > 0 && isSqlIdentChar(text.at(start - 1)))
        --start;
    int end = pos + 1;
    while (end < n && isSqlIdentChar(text.at(end)))
        ++end;

    if (wordStartOut)
        *wordStartOut = start;
    return text.mid(start, end - start);
}

QVector<SqlWordOccurrence> findAllWordOccurrencesInSql(const QString &text,
                                                       const QString &targetWord,
                                                       bool caseSensitive) {
    QVector<SqlWordOccurrence> results;
    const int targetLen = int(targetWord.size());
    if (targetLen == 0 || text.isEmpty())
        return results;

    const Qt::CaseSensitivity cs = caseSensitive ? Qt::CaseSensitive : Qt::CaseInsensitive;
    const int n = int(text.size());
    int i = 0;
    while (i < n) {
        const QChar ch = text.at(i);
        if (ch == QLatin1Char('\'')) {
            i = skipSingleQuotedString(text, i);
            continue;
        }
        if (ch == QLatin1Char('-') && i + 1 < n && text.at(i + 1) == QLatin1Char('-')) {
            i = skipLineComment(text, i + 2);
            continue;
        }
        if (ch == QLatin1Char('/') && i + 1 < n && text.at(i + 1) == QLatin1Char('*')) {
            i = skipBlockComment(text, i);
            continue;
        }
        if (isSqlIdentChar(ch)) {
            const int start = i;
            ++i;
            while (i < n && isSqlIdentChar(text.at(i)))
                ++i;
            const int len = i - start;
            if (len == targetLen &&
                text.mid(start, len).compare(targetWord, cs) == 0) {
                results.append(SqlWordOccurrence{start, len});
            }
            continue;
        }
        ++i;
    }
    return results;
}

QStringList extractFavoriteQueryParams(const QString &sql) {
    QStringList params;
    QSet<QString> seen;
    const int n = int(sql.size());
    int i = 0;

    auto recordParam = [&](const QString &name) {
        if (!name.isEmpty() && !seen.contains(name)) {
            seen.insert(name);
            params.append(name);
        }
    };

    while (i < n) {
        const QChar ch = sql.at(i);
        if (ch == QLatin1Char('\'')) {
            i = skipSingleQuotedString(sql, i);
            continue;
        }
        if (ch == QLatin1Char('-') && i + 1 < n && sql.at(i + 1) == QLatin1Char('-')) {
            i = skipLineComment(sql, i + 2);
            continue;
        }
        if (ch == QLatin1Char('/') && i + 1 < n && sql.at(i + 1) == QLatin1Char('*')) {
            i = skipBlockComment(sql, i);
            continue;
        }
        if (ch == QLatin1Char('{') && i + 1 < n && sql.at(i + 1) == QLatin1Char('{')) {
            const int close = sql.indexOf(QStringLiteral("}}"), i + 2);
            if (close > i + 2) {
                const QString body = sql.mid(i + 2, close - (i + 2)).trimmed();
                if (!body.isEmpty() &&
                    !body.contains(QLatin1Char('\n')) &&
                    !body.contains(QLatin1Char('{')) &&
                    !body.contains(QLatin1Char('}'))) {
                    const int colon = body.indexOf(QLatin1Char(':'));
                    if (colon < 0) {
                        recordParam(body);
                    }
                }
                i = close + 2;
                continue;
            }
        }
        if (ch == QLatin1Char(':')) {
            // Skip PostgreSQL type cast `::`.
            if (i + 1 < n && sql.at(i + 1) == QLatin1Char(':')) {
                i += 2;
                continue;
            }
            // Skip `:param` when glued to a preceding identifier char or colon (e.g. `foo:bar`, `12:30`).
            const bool validPrev = (i == 0) ||
                                   (!isSqlIdentChar(sql.at(i - 1)) && sql.at(i - 1) != QLatin1Char(':'));
            if (validPrev && i + 1 < n && isParamStartChar(sql.at(i + 1))) {
                const int start = i + 1;
                int end = start + 1;
                while (end < n && isParamBodyChar(sql.at(end)))
                    ++end;
                recordParam(sql.mid(start, end - start));
                i = end;
                continue;
            }
        }
        ++i;
    }
    return params;
}

QString applyFavoriteQueryParams(const QString &sql,
                                 const QHash<QString, QString> &values) {
    if (sql.isEmpty() || values.isEmpty())
        return sql;

    QString out;
    out.reserve(int(sql.size()));
    const int n = int(sql.size());
    int i = 0;

    while (i < n) {
        const QChar ch = sql.at(i);
        if (ch == QLatin1Char('\'')) {
            const int end = skipSingleQuotedString(sql, i);
            out.append(sql.mid(i, end - i));
            i = end;
            continue;
        }
        if (ch == QLatin1Char('-') && i + 1 < n && sql.at(i + 1) == QLatin1Char('-')) {
            const int end = skipLineComment(sql, i + 2);
            out.append(sql.mid(i, end - i));
            i = end;
            continue;
        }
        if (ch == QLatin1Char('/') && i + 1 < n && sql.at(i + 1) == QLatin1Char('*')) {
            const int end = skipBlockComment(sql, i);
            out.append(sql.mid(i, end - i));
            i = end;
            continue;
        }
        if (ch == QLatin1Char('{') && i + 1 < n && sql.at(i + 1) == QLatin1Char('{')) {
            const int close = sql.indexOf(QStringLiteral("}}"), i + 2);
            if (close > i + 2) {
                const QString body = sql.mid(i + 2, close - (i + 2)).trimmed();
                if (!body.contains(QLatin1Char(':')) && values.contains(body)) {
                    out.append(values.value(body));
                    i = close + 2;
                    continue;
                }
            }
        }
        if (ch == QLatin1Char('$') && i + 1 < n && sql.at(i + 1) == QLatin1Char('{')) {
            const int close = sql.indexOf(QLatin1Char('}'), i + 2);
            if (close > i + 2) {
                const QString snippetToken = sql.mid(i, close - i + 1);
                out.append(replaceSnippetPlaceholdersSafely(snippetToken, values));
                i = close + 1;
                continue;
            }
        }
        if (ch == QLatin1Char(':')) {
            if (i + 1 < n && sql.at(i + 1) == QLatin1Char(':')) {
                out.append(QStringLiteral("::"));
                i += 2;
                continue;
            }
            const bool validPrev = (i == 0) ||
                                   (!isSqlIdentChar(sql.at(i - 1)) && sql.at(i - 1) != QLatin1Char(':'));
            if (validPrev && i + 1 < n && isParamStartChar(sql.at(i + 1))) {
                const int start = i + 1;
                int end = start + 1;
                while (end < n && isParamBodyChar(sql.at(end)))
                    ++end;
                const QString name = sql.mid(start, end - start);
                if (values.contains(name)) {
                    out.append(values.value(name));
                    i = end;
                    continue;
                }
            }
        }
        out.append(ch);
        ++i;
    }
    return out;
}

} // namespace quesail
