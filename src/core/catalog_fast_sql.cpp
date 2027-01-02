// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/catalog_fast_sql.hpp"

#include <QtGlobal>

namespace quesail {
namespace {

QString quoteSqlLiteral(const QString &value, bool escapeBackslash) {
    QString escaped = value;
    if (escapeBackslash)
        escaped.replace(QLatin1Char('\\'), QStringLiteral("\\\\"));
    escaped.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QLatin1Char('\'') + escaped + QLatin1Char('\'');
}

QString escapeLikePrefix(const QString &prefix) {
    QString out;
    out.reserve(int(prefix.size()) * 2);
    for (int i = 0; i < int(prefix.size()); ++i) {
        const QChar ch = prefix.at(i);
        if (ch == QLatin1Char('\\') || ch == QLatin1Char('%') || ch == QLatin1Char('_'))
            out.append(QLatin1Char('\\'));
        out.append(ch);
    }
    return out;
}

QString appendCursorAndPrefix(const QString &columnExpr,
                              const CatalogFastSqlRequest &req,
                              bool escapeBackslash,
                              bool unicodePrefix = false) {
    QString clause;
    if (!req.cursorName.isEmpty()) {
        clause += QStringLiteral(" AND ") + columnExpr + QStringLiteral(" > ") +
                  (unicodePrefix ? QStringLiteral("N") : QString{}) +
                  quoteSqlLiteral(req.cursorName, escapeBackslash);
    }
    if (!req.prefixFilter.isEmpty()) {
        clause += QStringLiteral(" AND ") + columnExpr + QStringLiteral(" LIKE ") +
                  (unicodePrefix ? QStringLiteral("N") : QString{}) +
                  quoteSqlLiteral(escapeLikePrefix(req.prefixFilter) + QLatin1Char('%'), escapeBackslash) +
                  QStringLiteral(" ESCAPE '\\'");
    }
    return clause;
}

int fetchLimitPlusOne(int limit) {
    return qBound(1, limit, 50000) + 1;
}

} // namespace

QString buildFastMySqlTablesSql(const CatalogFastSqlRequest &req) {
    QString cols;
    if (req.lightweight) {
        cols = QStringLiteral("TABLE_NAME, TABLE_TYPE");
    } else if (req.includeTableStats) {
        const bool standardStats =
            req.driver == DatabaseKind::MySQL ||
            req.driver == DatabaseKind::MariaDB ||
            req.driver == DatabaseKind::GreatSql ||
            req.driver == DatabaseKind::PolarDbMySql ||
            req.driver == DatabaseKind::TiDB ||
            req.driver == DatabaseKind::OceanBase;
        if (standardStats) {
            cols = QStringLiteral(
                "TABLE_NAME, TABLE_TYPE, ENGINE, TABLE_ROWS, DATA_LENGTH, INDEX_LENGTH, "
                "AUTO_INCREMENT, CREATE_TIME, UPDATE_TIME, TABLE_COLLATION, ROW_FORMAT, "
                "CREATE_OPTIONS, TABLE_COMMENT");
        } else {
            // MySQL-compatible dialects vary in which information_schema.tables stat columns exist.
            cols = QStringLiteral("*");
        }
    } else {
        // Skip InnoDB stat columns (TABLE_ROWS/DATA_LENGTH/INDEX_LENGTH/AUTO_INCREMENT)
        // when row counts are not requested — exact same visible tree metadata, much faster.
        cols = QStringLiteral("TABLE_NAME, TABLE_TYPE, ENGINE, TABLE_COLLATION, TABLE_COMMENT");
    }
    QString sql = QStringLiteral("SELECT ") + cols +
                  QStringLiteral(" FROM information_schema.tables WHERE table_schema = ") +
                  req.databaseLiteral + QStringLiteral(" AND table_type = 'BASE TABLE'");
    if (!req.extraWhere.isEmpty())
        sql += req.extraWhere;
    sql += appendCursorAndPrefix(QStringLiteral("table_name"), req, true);
    sql += QStringLiteral(" ORDER BY table_name LIMIT ") + QString::number(fetchLimitPlusOne(req.limit));
    return sql;
}

QString buildFastPostgresRelationsSql(const CatalogFastSqlRequest &req) {
    const bool isTables = req.kind == QLatin1String("tables");
    const QString selectKw = req.pgDistinctHighGo ? QStringLiteral("SELECT DISTINCT ")
                                                  : QStringLiteral("SELECT ");
    const QString typeExpr = isTables
        ? QStringLiteral("CASE WHEN c.relkind='p' THEN 'PARTITIONED TABLE' ELSE 'BASE TABLE' END")
        : QStringLiteral("'VIEW'");
    const QString hypertableExpr = (!req.lightweight && isTables && req.pgTimescaleHypertable)
        ? QStringLiteral("EXISTS (SELECT 1 FROM timescaledb_information.hypertables h "
                         "WHERE h.hypertable_schema=s.nspname AND h.hypertable_name=c.relname)::int")
        : QStringLiteral("NULL");
    const QString commentExpr = req.lightweight
        ? QStringLiteral("NULL AS quesail_comment")
        : QStringLiteral("d.description AS quesail_comment");
    const QString commentJoin = req.lightweight
        ? QString{}
        : QStringLiteral(" LEFT JOIN pg_catalog.pg_description d "
                         "ON d.objoid=c.oid AND d.classoid='pg_catalog.pg_class'::regclass AND d.objsubid=0");
    const QString relkindFilter = isTables
        ? QStringLiteral("c.relkind IN ('r','p','f')")
        : QStringLiteral("c.relkind='v'");
    const QString partitionFilter = (isTables && req.pgExcludeChildPartitions)
        ? QStringLiteral(" AND NOT COALESCE((pg_catalog.to_jsonb(c)->>'relispartition')::bool, false)")
        : QString{};

    QString sql = selectKw + QStringLiteral("c.relname, ") + typeExpr + QStringLiteral(", ") +
                  hypertableExpr + QStringLiteral(", ") + commentExpr +
                  QStringLiteral(" FROM pg_catalog.pg_class c "
                                 "JOIN pg_catalog.pg_namespace s ON s.oid=c.relnamespace") +
                  commentJoin +
                  QStringLiteral(" WHERE s.nspname=") + req.schemaLiteral +
                  QStringLiteral(" AND ") + relkindFilter + partitionFilter;
    if (!req.extraWhere.isEmpty())
        sql += req.extraWhere;
    sql += appendCursorAndPrefix(QStringLiteral("c.relname"), req, false);
    sql += QStringLiteral(" ORDER BY c.relname LIMIT ") + QString::number(fetchLimitPlusOne(req.limit));
    return sql;
}

QString buildFastSqlServerTablesSql(const CatalogFastSqlRequest &req) {
    const QString top = QStringLiteral("TOP (") + QString::number(fetchLimitPlusOne(req.limit)) + QLatin1Char(')');
    const QString commentExpr = req.lightweight
        ? QStringLiteral("NULL AS quesail_comment")
        : QStringLiteral("CONVERT(nvarchar(4000), ep.value) AS quesail_comment");
    const QString commentJoin = req.lightweight
        ? QString{}
        : QStringLiteral(" LEFT JOIN sys.extended_properties ep ON "
                         "ep.class=1 AND ep.major_id=o.object_id AND ep.minor_id=0 AND ep.name=N'MS_Description'");
    QString sql = QStringLiteral("SELECT ") + top +
                  QStringLiteral(" o.name, o.type_desc, NULL AS object_key, ") + commentExpr +
                  QStringLiteral(" FROM sys.objects o") + commentJoin +
                  QStringLiteral(" WHERE o.schema_id=SCHEMA_ID(") + req.schemaLiteral +
                  QStringLiteral(") AND o.type='U'");
    if (!req.extraWhere.isEmpty())
        sql += req.extraWhere;
    sql += appendCursorAndPrefix(QStringLiteral("o.name"), req, false, true);
    sql += QStringLiteral(" ORDER BY o.name");
    return sql;
}

QString buildFastOracleRelationsSql(const CatalogFastSqlRequest &req) {
    const bool isTables = req.kind == QLatin1String("tables");
    const QString idExpr = req.oracleIncludeObjectId ? QStringLiteral("o.object_id") : QStringLiteral("NULL");
    const QString commentExpr = req.lightweight
        ? QStringLiteral("NULL AS quesail_comment")
        : QStringLiteral("cm.comments AS quesail_comment");
    const QString statusExpr = req.oracleIncludeStatus ? QStringLiteral(", o.status AS quesail_status") : QString{};
    const QString commentJoin = req.lightweight
        ? QString{}
        : QStringLiteral(" LEFT JOIN all_tab_comments cm ON cm.owner=o.owner AND cm.table_name=o.object_name");
    QString inner = QStringLiteral("SELECT o.object_name, o.object_type, ") + idExpr +
                    QStringLiteral(", ") + commentExpr + statusExpr +
                    QStringLiteral(" FROM all_objects o") + commentJoin +
                    QStringLiteral(" WHERE o.owner=") + req.schemaLiteral +
                    QStringLiteral(" AND o.object_type=") + (isTables ? QStringLiteral("'TABLE'") : QStringLiteral("'VIEW'"));
    if (!req.oracleExtraWhere.isEmpty())
        inner += req.oracleExtraWhere;
    if (!req.extraWhere.isEmpty())
        inner += req.extraWhere;
    inner += appendCursorAndPrefix(QStringLiteral("o.object_name"), req, false);
    inner += QStringLiteral(" ORDER BY o.object_name");
    return QStringLiteral("SELECT * FROM (") + inner +
           QStringLiteral(") WHERE ROWNUM <= ") + QString::number(fetchLimitPlusOne(req.limit));
}

bool supportsFastCatalogPrefixPushdown(DatabaseKind driver, const QString &folderKind) {
    if (isMySqlFamily(driver))
        return folderKind == QLatin1String("tables");
    if (usesNativePostgres(driver))
        return folderKind == QLatin1String("tables") || folderKind == QLatin1String("views");
    if (driver == DatabaseKind::SQLServer)
        return folderKind == QLatin1String("tables");
    if (usesSchemaAtConnection(driver))
        return folderKind == QLatin1String("tables") || folderKind == QLatin1String("views");
    return false;
}

} // namespace quesail
