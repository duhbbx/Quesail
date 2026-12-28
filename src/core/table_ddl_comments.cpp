// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/table_ddl_comments.hpp"

#include "quesail/database_sql.hpp"
#include "quesail/oscar.hpp"

#include <QHash>
#include <QRegularExpression>
#include <algorithm>
#include <stdexcept>

namespace quesail {
namespace {
using K = DatabaseKind;

QString commentLiteral(QString value, K kind) {
    if (usesNativePostgres(kind)) {
        value.replace(QLatin1Char('\\'), QStringLiteral("\\\\"));
        value.replace(QLatin1Char('\''), QStringLiteral("''"));
        return QStringLiteral("E'") + value + QLatin1Char('\'');
    }
    value.replace(QLatin1Char('\''), QStringLiteral("''"));
    if (kind == K::SQLServer)
        return QStringLiteral("N'") + value + QLatin1Char('\'');
    return QLatin1Char('\'') + value + QLatin1Char('\'');
}

QString stripTrailingSemicolon(QString sql) {
    sql = sql.trimmed();
    while (sql.endsWith(QLatin1Char(';'))) {
        sql.chop(1);
        sql = sql.trimmed();
    }
    return sql;
}

QString ensureSingleSemicolon(QString sql) {
    sql = sql.trimmed();
    if (sql.isEmpty())
        return {};
    while (sql.endsWith(QStringLiteral(";;")))
        sql.chop(1);
    if (!sql.endsWith(QLatin1Char(';')))
        sql += QLatin1Char(';');
    return sql;
}

bool isCommentOnStatement(const QString& statement) {
    return statement.trimmed().startsWith(QStringLiteral("COMMENT ON "), Qt::CaseInsensitive);
}

bool isSqlServerExtendedPropertyStatement(const QString& statement) {
    return statement.contains(QStringLiteral("sp_addextendedproperty"), Qt::CaseInsensitive);
}

bool hasExistingTableComment(const QString& existingDdl, K kind) {
    if (kind == K::SQLServer) {
        const QStringList parts = existingDdl.split(QLatin1Char(';'));
        for (const QString& part : parts) {
            if (part.contains(QStringLiteral("sp_addextendedproperty"), Qt::CaseInsensitive) &&
                part.contains(QStringLiteral("@level1name"), Qt::CaseInsensitive) &&
                !part.contains(QStringLiteral("@level2name"), Qt::CaseInsensitive)) {
                return true;
            }
        }
        return false;
    }
    static const QRegularExpression tableCommentRx(
        QStringLiteral("(?:^|[;\\r\\n])\\s*COMMENT\\s+ON\\s+TABLE\\b"),
        QRegularExpression::CaseInsensitiveOption);
    return tableCommentRx.match(existingDdl).hasMatch();
}

bool hasExistingColumnComment(const QString& existingDdl, K kind, const QString& columnName) {
    if (columnName.isEmpty())
        return false;
    if (kind == K::SQLServer) {
        QString escapedValue = columnName;
        escapedValue.replace(QLatin1Char('\''), QStringLiteral("''"));
        const QRegularExpression propRx(
            QStringLiteral("sp_addextendedproperty[^\\r\\n;]*@level2name\\s*=\\s*N?'%1'")
                .arg(QRegularExpression::escape(escapedValue)),
            QRegularExpression::CaseInsensitiveOption);
        return propRx.match(existingDdl).hasMatch();
    }
    QString quotedEscaped = columnName;
    quotedEscaped.replace(QLatin1Char('"'), QStringLiteral("\"\""));
    const QString exactQuoted = quoteIdentifier(columnName, kind);
    const QString pattern = QStringLiteral(
                                "(?:^|[;\\r\\n])\\s*COMMENT\\s+ON\\s+COLUMN\\b[^\\r\\n;]*\\.(?:%1|U&\"%2\"|\"%2\"|%3)\\s+IS\\b")
                                .arg(QRegularExpression::escape(exactQuoted),
                                     QRegularExpression::escape(quotedEscaped),
                                     QRegularExpression::escape(columnName));
    const QRegularExpression colRx(pattern, QRegularExpression::CaseInsensitiveOption);
    return colRx.match(existingDdl).hasMatch();
}

QStringList missingCommentStatements(const QString& existingDdl,
                                     const ConnectionProfile& profile,
                                     const TableDefinition& definition) {
    const K kind = profile.driver;
    const bool standalone = supportsStandaloneCommentOnDdl(kind);
    const bool sqlServer = (kind == K::SQLServer);
    if (!standalone && !sqlServer)
        return {};
    if (definition.node.object.isEmpty())
        return {};

    QStringList missing;
    if (standalone) {
        const QString relation = tableQualifiedName(profile, definition.node);
        if (!definition.comment.isEmpty() && !hasExistingTableComment(existingDdl, kind)) {
            missing << QStringLiteral("COMMENT ON TABLE %1 IS %2")
                           .arg(relation, commentLiteral(definition.comment, kind));
        }
        for (const auto& column : definition.columns) {
            if (column.name.isEmpty() || column.comment.isEmpty())
                continue;
            if (!hasExistingColumnComment(existingDdl, kind, column.name)) {
                missing << QStringLiteral("COMMENT ON COLUMN %1.%2 IS %3")
                               .arg(relation,
                                    quoteIdentifier(column.name, kind),
                                    commentLiteral(column.comment, kind));
            }
        }
        return missing;
    }

    const QString schema = definition.node.schema.isEmpty()
                               ? QStringLiteral("dbo")
                               : definition.node.schema;
    const QString table = definition.node.object;
    const QString prefix = QStringLiteral(
                               "EXEC sys.sp_addextendedproperty @name=N'MS_Description', @value=%1, "
                               "@level0type=N'SCHEMA', @level0name=%2, @level1type=N'TABLE', @level1name=%3");
    if (!definition.comment.isEmpty() && !hasExistingTableComment(existingDdl, kind)) {
        missing << prefix.arg(commentLiteral(definition.comment, kind),
                              commentLiteral(schema, kind),
                              commentLiteral(table, kind));
    }
    for (const auto& column : definition.columns) {
        if (column.name.isEmpty() || column.comment.isEmpty())
            continue;
        if (!hasExistingColumnComment(existingDdl, kind, column.name)) {
            missing << (prefix.arg(commentLiteral(column.comment, kind),
                                   commentLiteral(schema, kind),
                                   commentLiteral(table, kind)) +
                        QStringLiteral(", @level2type=N'COLUMN', @level2name=%1")
                            .arg(commentLiteral(column.name, kind)));
        }
    }
    return missing;
}

bool completeQueryResult(const QueryResult& result) {
    return !result.cancelled && result.error.isEmpty() && !result.truncated && !result.cellTruncated;
}

void applyColumnComments(TableDefinition& table, const QHash<QString, QString>& commentsByColumn) {
    if (commentsByColumn.isEmpty())
        return;
    for (auto& column : table.columns) {
        if (!column.comment.isEmpty())
            continue;
        const auto exact = commentsByColumn.constFind(column.name);
        if (exact != commentsByColumn.cend() && !exact.value().isEmpty())
            column.comment = exact.value();
    }
}

bool hasMissingColumnComment(const TableDefinition& table) {
    return std::any_of(table.columns.cbegin(), table.columns.cend(),
                       [](const auto& col) { return col.comment.isEmpty(); });
}

void enrichFromTableAndColumnQueries(Database& db,
                                     TableDefinition& table,
                                     const Cancellation& cancel,
                                     const QString& tableSql,
                                     const QVector<QVariant>& tableArgs,
                                     const QString& columnSql,
                                     const QVector<QVariant>& columnArgs) {
    const QueryLimits tableLimits{2, 262144, 65536};
    const QueryLimits columnLimits{2048, 4 * 1024 * 1024, 65536};
    if (table.comment.isEmpty() && !tableSql.isEmpty()) {
        try {
            const auto res = db.executeBound(tableSql, tableArgs, tableLimits, cancel);
            if (cancel && cancel->load())
                throw std::runtime_error("操作已停止");
            if (completeQueryResult(res) && !res.rows.isEmpty()) {
                const QString value = res.rows.front().value(0).toString();
                if (!value.isEmpty())
                    table.comment = value;
            }
        } catch (const std::exception&) {
            if (cancel && cancel->load())
                throw;
        }
    }
    if (hasMissingColumnComment(table) && !columnSql.isEmpty()) {
        try {
            const auto res = db.executeBound(columnSql, columnArgs, columnLimits, cancel);
            if (cancel && cancel->load())
                throw std::runtime_error("操作已停止");
            if (completeQueryResult(res)) {
                QHash<QString, QString> byCol;
                for (const auto& row : res.rows) {
                    const QString colName = row.value(0).toString();
                    const QString colComment = row.value(1).toString();
                    if (!colName.isEmpty() && !colComment.isEmpty())
                        byCol.insert(colName, colComment);
                }
                applyColumnComments(table, byCol);
            }
        } catch (const std::exception&) {
            if (cancel && cancel->load())
                throw;
        }
    }
}

} // namespace

bool supportsStandaloneCommentOnDdl(DatabaseKind kind) {
    if ((usesNativePostgres(kind) && kind != K::Doltgres) ||
        usesPostgresJdbcBindings(kind) ||
        usesOracleSql(kind) ||
        usesSchemaOnlyJdbc(kind)) {
        return true;
    }
    switch (kind) {
    case K::Oscar:
    case K::SunDb:
    case K::XuguDb:
    case K::Redshift:
    case K::GBase8s:
    case K::Db2:
    case K::Firebird:
    case K::DuckDb:
    case K::SapHana:
    case K::H2:
    case K::H2Legacy:
    case K::HsqlDb:
    case K::KwDb:
    case K::RisingWave:
    case K::Materialize:
    case K::Vertica:
    case K::Exasol:
        return true;
    default:
        return false;
    }
}

QStringList tableCommentStatements(const ConnectionProfile& profile, const TableDefinition& definition) {
    return missingCommentStatements({}, profile, definition);
}

QString appendMissingTableCommentDdl(const QString& existingDdl,
                                     const ConnectionProfile& profile,
                                     const TableDefinition& definition) {
    const QString trimmed = existingDdl.trimmed();
    if (trimmed.isEmpty())
        return {};
    const QStringList missing = missingCommentStatements(trimmed, profile, definition);
    if (missing.isEmpty())
        return existingDdl;
    QString out = ensureSingleSemicolon(trimmed);
    for (const QString& stmt : missing)
        out += QLatin1Char('\n') + ensureSingleSemicolon(stmt);
    return out;
}

QStringList composeTableStructureStatements(const ConnectionProfile& profile,
                                            const TableDefinition& definition,
                                            bool includeObjects) {
    ConnectionProfile syntax = profile;
    syntax.readOnly = false;
    QStringList statements;
    const QString raw = definition.rawSql.trimmed();
    if (raw.isEmpty()) {
        const QString created = stripTrailingSemicolon(createTableSql(syntax, definition));
        if (!created.isEmpty())
            statements << created;
        if (includeObjects) {
            TableDefinition empty;
            for (const QString& objStmt : tableObjectCreates(syntax, empty, definition)) {
                const QString clean = stripTrailingSemicolon(objStmt);
                if (!clean.isEmpty())
                    statements << clean;
            }
        }
        statements << tableCommentStatements(syntax, definition);
        return statements;
    }
    statements << stripTrailingSemicolon(raw);
    const QStringList missing = missingCommentStatements(raw, syntax, definition);
    for (const QString& stmt : missing)
        statements << stripTrailingSemicolon(stmt);
    return statements;
}

QString composeTableStructureDdl(const ConnectionProfile& profile,
                                 const TableDefinition& definition,
                                 bool includeObjects) {
    const QStringList statements = composeTableStructureStatements(profile, definition, includeObjects);
    if (statements.isEmpty())
        return {};
    QString out;
    bool prevComment = false;
    for (int i = 0; i < statements.size(); ++i) {
        const QString entry = ensureSingleSemicolon(statements.at(i));
        if (entry.isEmpty())
            continue;
        const bool curComment = isCommentOnStatement(entry) || isSqlServerExtendedPropertyStatement(entry);
        if (!out.isEmpty())
            out += (prevComment && curComment) ? QStringLiteral("\n") : QStringLiteral("\n\n");
        out += entry;
        prevComment = curComment;
    }
    return out;
}

void enrichVerifiedJdbcTableComments(Database& db,
                                     DatabaseKind kind,
                                     TableDefinition& table,
                                     const Cancellation& cancel) {
    if (table.node.schema.isEmpty() || table.node.object.isEmpty())
        return;
    if (kind == K::Oscar) {
        enrichOscarTableComments(db, table, cancel);
        return;
    }
    const QVector<QVariant> args{table.node.schema, table.node.object};
    if (kind == K::XuguDb) {
        enrichFromTableAndColumnQueries(
            db, table, cancel,
            QStringLiteral("SELECT t.COMMENTS FROM ALL_TABLES t "
                           "JOIN ALL_SCHEMAS s ON s.DB_ID=t.DB_ID AND s.SCHEMA_ID=t.SCHEMA_ID "
                           "WHERE t.DB_ID=CURRENT_DB_ID AND s.SCHEMA_NAME=? AND t.TABLE_NAME=?"),
            args,
            QStringLiteral("SELECT c.COL_NAME, c.COMMENTS FROM ALL_COLUMNS c "
                           "JOIN ALL_TABLES t ON t.DB_ID=c.DB_ID AND t.TABLE_ID=c.TABLE_ID "
                           "JOIN ALL_SCHEMAS s ON s.DB_ID=t.DB_ID AND s.SCHEMA_ID=t.SCHEMA_ID "
                           "WHERE t.DB_ID=CURRENT_DB_ID AND s.SCHEMA_NAME=? AND t.TABLE_NAME=?"),
            args);
        return;
    }
    if (kind == K::Redshift) {
        enrichFromTableAndColumnQueries(
            db, table, cancel,
            QStringLiteral("SELECT pg_catalog.obj_description(c.oid,'pg_class') "
                           "FROM pg_catalog.pg_class c "
                           "JOIN pg_catalog.pg_namespace n ON n.oid=c.relnamespace "
                           "WHERE n.nspname=? AND c.relname=?"),
            args,
            QStringLiteral("SELECT a.attname, pg_catalog.col_description(c.oid,a.attnum) "
                           "FROM pg_catalog.pg_class c "
                           "JOIN pg_catalog.pg_namespace n ON n.oid=c.relnamespace "
                           "JOIN pg_catalog.pg_attribute a ON a.attrelid=c.oid "
                           "WHERE n.nspname=? AND c.relname=? AND a.attnum>0 AND NOT a.attisdropped"),
            args);
        return;
    }
    if (kind == K::SunDb) {
        enrichFromTableAndColumnQueries(
            db, table, cancel,
            QStringLiteral("SELECT COMMENTS FROM DICTIONARY_SCHEMA.ALL_TAB_COMMENTS "
                           "WHERE SCHEMA_NAME=? AND TABLE_NAME=?"),
            args,
            QStringLiteral("SELECT COLUMN_NAME, COMMENTS FROM DICTIONARY_SCHEMA.ALL_COL_COMMENTS "
                           "WHERE SCHEMA_NAME=? AND TABLE_NAME=?"),
            args);
    }
}

void appendOracleTableCommentStatements(Database& db,
                                        const ConnectionProfile& profile,
                                        const CatalogNode& node,
                                        QStringList& statements,
                                        const Cancellation& cancel) {
    if (!usesOracleSql(profile.driver) || node.schema.isEmpty() || node.object.isEmpty())
        return;
    const K kind = profile.driver;
    const QString relation = tableQualifiedName(profile, node);
    const QString where = QStringLiteral(" WHERE owner=%1 AND table_name=%2 AND comments IS NOT NULL")
                              .arg(commentLiteral(node.schema, kind), commentLiteral(node.object, kind));
    const QueryLimits limits{5000, 16 * 1024 * 1024, 1024 * 1024};

    if (cancel && cancel->load())
        throw std::runtime_error("操作已停止");
    const auto tabRes = db.execute(QStringLiteral("SELECT comments FROM all_tab_comments") + where, limits, cancel);
    if (tabRes.cancelled || (cancel && cancel->load()))
        throw std::runtime_error("操作已停止");
    if (!tabRes.error.isEmpty())
        throw std::runtime_error(tabRes.error.toStdString());
    if (tabRes.truncated || tabRes.cellTruncated)
        throw std::runtime_error("结果超过安全读取上限，操作未使用不完整数据");
    if (!tabRes.rows.isEmpty()) {
        const QString comment = tabRes.rows.front().value(0).toString();
        if (!comment.isEmpty())
            statements << QStringLiteral("COMMENT ON TABLE %1 IS %2").arg(relation, commentLiteral(comment, kind));
    }

    if (cancel && cancel->load())
        throw std::runtime_error("操作已停止");
    const auto colRes = db.execute(
        QStringLiteral("SELECT column_name,comments FROM all_col_comments") + where +
            QStringLiteral(" ORDER BY column_name"),
        limits, cancel);
    if (colRes.cancelled || (cancel && cancel->load()))
        throw std::runtime_error("操作已停止");
    if (!colRes.error.isEmpty())
        throw std::runtime_error(colRes.error.toStdString());
    if (colRes.truncated || colRes.cellTruncated)
        throw std::runtime_error("结果超过安全读取上限，操作未使用不完整数据");
    for (const auto& row : colRes.rows) {
        const QString colName = row.value(0).toString();
        const QString comment = row.value(1).toString();
        if (!colName.isEmpty() && !comment.isEmpty()) {
            statements << QStringLiteral("COMMENT ON COLUMN %1.%2 IS %3")
                              .arg(relation, quoteIdentifier(colName, kind), commentLiteral(comment, kind));
        }
    }
}

} // namespace quesail
