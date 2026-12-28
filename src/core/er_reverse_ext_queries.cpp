// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "er_reverse_ext_queries.hpp"

#include "quesail/database_sql.hpp"
#include "quesail/olap_workbench.hpp"

namespace quesail::er {
namespace {
using K = DatabaseKind;

bool isOlapMySql(K kind) {
    return hasOlapWorkbench(kind) || kind == K::SelectDb;
}
} // namespace

bool supportsExtendedBatchReverse(K kind) {
    if (isOlapMySql(kind))
        return true;
    switch (kind) {
    case K::ClickHouse:
    case K::DuckDb:
    case K::YashanDb:
    case K::Oscar:
    case K::Db2:
    case K::SapHana:
    case K::Firebird:
        return true;
    default:
        return false;
    }
}

std::optional<ExtReverseQueries> extendedBatchReverseQueries(K kind,
                                                             const QString &scope,
                                                             bool views) {
    ExtReverseQueries q;
    if (kind == K::ClickHouse) {
        q.name = QStringLiteral("t.name");
        q.objects = QStringLiteral(
                        "SELECT t.name, t.engine = 'View', t.create_table_query, t.comment "
                        "FROM system.tables t WHERE t.database = ") +
                    scope +
                    (views ? QStringLiteral(" AND t.engine <> 'Dictionary'")
                           : QStringLiteral(" AND t.engine NOT IN ('View','MaterializedView','Dictionary')"));
        q.columns = QStringLiteral(
                        "SELECT c.table, c.name, c.type, "
                        "CASE WHEN startsWith(c.type, 'Nullable(') THEN 1 ELSE 0 END, "
                        "c.default_expression, "
                        "CASE WHEN c.is_in_primary_key = 1 THEN 1 ELSE 0 END, "
                        "'', '', 0, c.comment, '', '' "
                        "FROM system.columns c WHERE c.database = ") +
                    scope +
                    QStringLiteral(" AND c.table IN ($names) ORDER BY c.table, c.position");
        return q;
    }

    if (kind == K::DuckDb) {
        q.name = QStringLiteral("t.table_name");
        if (views) {
            q.objects = QStringLiteral(
                            "SELECT t.table_name, t.is_view, t.sql, '' FROM ("
                            "SELECT table_name, 0 AS is_view, sql FROM duckdb_tables() WHERE schema_name = ") +
                        scope +
                        QStringLiteral(" UNION ALL "
                                       "SELECT view_name AS table_name, 1 AS is_view, sql FROM duckdb_views() "
                                       "WHERE schema_name = ") +
                        scope + QStringLiteral(" AND NOT internal) t WHERE 1 = 1");
        } else {
            q.objects = QStringLiteral(
                            "SELECT t.table_name, 0, t.sql, '' FROM duckdb_tables() t "
                            "WHERE t.schema_name = ") +
                        scope;
        }
        q.columns = QStringLiteral(
                        "SELECT c.table_name, c.column_name, c.data_type, "
                        "CASE WHEN c.is_nullable THEN 1 ELSE 0 END, "
                        "c.column_default, 0, '', '', 0, '', '', '' "
                        "FROM duckdb_columns() c WHERE c.schema_name = ") +
                    scope +
                    QStringLiteral(" AND c.table_name IN ($names) ORDER BY c.table_name, c.column_index");
        return q;
    }

    if (isOlapMySql(kind)) {
        q.name = QStringLiteral("t.table_name");
        q.objects = QStringLiteral(
                        "SELECT t.table_name, t.table_type = 'VIEW', '', t.table_comment "
                        "FROM information_schema.tables t WHERE t.table_schema = ") +
                    scope +
                    (views ? QStringLiteral(" AND t.table_type IN ('BASE TABLE','VIEW')")
                           : QStringLiteral(" AND t.table_type = 'BASE TABLE'"));
        q.columns = QStringLiteral(
                        "SELECT c.table_name, c.column_name, c.column_type, "
                        "c.is_nullable = 'YES', c.column_default, "
                        "CASE WHEN c.column_key = 'PRI' THEN 1 ELSE 0 END, "
                        "c.extra, '', 0, c.column_comment, c.collation_name, '' "
                        "FROM information_schema.columns c WHERE c.table_schema = ") +
                    scope +
                    QStringLiteral(" AND c.table_name IN ($names) ORDER BY c.table_name, c.ordinal_position");
        return q;
    }

    if (kind == K::YashanDb) {
        q.name = QStringLiteral("t.object_name");
        q.fetchFirst = true;
        q.objects = QStringLiteral(
                        "SELECT t.object_name, CASE WHEN t.object_type = 'VIEW' THEN 1 ELSE 0 END, NULL, c.comments "
                        "FROM SYS.ALL_OBJECTS t LEFT JOIN SYS.ALL_TAB_COMMENTS c "
                        "ON c.owner = t.owner AND c.table_name = t.object_name WHERE t.owner = ") +
                    scope +
                    (views ? QStringLiteral(" AND t.object_type IN ('TABLE','VIEW')")
                           : QStringLiteral(" AND t.object_type = 'TABLE'"));
        q.columns = QStringLiteral(
                        "SELECT a.table_name, a.column_name, "
                        "CASE WHEN a.data_type IN ('NUMBER','NUMERIC','DECIMAL') AND a.data_precision IS NOT NULL "
                        "THEN a.data_type||'('||a.data_precision||','||COALESCE(a.data_scale,0)||')' "
                        "WHEN a.data_type IN ('CHAR','VARCHAR','VARCHAR2','NCHAR','NVARCHAR2') "
                        "THEN a.data_type||'('||COALESCE(NULLIF(a.char_length,0),a.data_length)||')' "
                        "ELSE a.data_type END, "
                        "CASE WHEN a.nullable = 'Y' THEN 1 ELSE 0 END, a.data_default, p.position, '', '', 0, "
                        "b.comments, '', p.constraint_name "
                        "FROM SYS.ALL_TAB_COLUMNS a LEFT JOIN SYS.ALL_COL_COMMENTS b "
                        "ON b.owner = a.owner AND b.table_name = a.table_name AND b.column_name = a.column_name "
                        "LEFT JOIN (SELECT k.owner, k.table_name, k.column_name, k.position, k.constraint_name "
                        "FROM SYS.ALL_CONSTRAINTS c JOIN SYS.ALL_CONS_COLUMNS k "
                        "ON c.owner = k.owner AND c.constraint_name = k.constraint_name "
                        "WHERE c.constraint_type = 'P' AND c.owner = ") +
                    scope +
                    QStringLiteral(") p ON p.owner = a.owner AND p.table_name = a.table_name AND p.column_name = a.column_name "
                                   "WHERE a.owner = ") +
                    scope +
                    QStringLiteral(" AND a.table_name IN ($names) ORDER BY a.table_name, a.column_id");
        q.foreignKeys = QStringLiteral(
                            "SELECT c.table_name, c.constraint_name, k.column_name, r.owner, r.table_name, b.column_name, "
                            "c.delete_rule, 'NO ACTION', CASE WHEN c.status = 'ENABLED' THEN 1 ELSE 0 END, 0, 0 "
                            "FROM SYS.ALL_CONSTRAINTS c JOIN SYS.ALL_CONS_COLUMNS k "
                            "ON k.owner = c.owner AND k.constraint_name = c.constraint_name "
                            "JOIN SYS.ALL_CONSTRAINTS r ON r.owner = c.r_owner AND r.constraint_name = c.r_constraint_name "
                            "JOIN SYS.ALL_CONS_COLUMNS b ON b.owner = r.owner AND b.constraint_name = r.constraint_name "
                            "AND b.position = k.position WHERE c.owner = ") +
                        scope +
                        QStringLiteral(" AND c.table_name IN ($names) AND c.constraint_type = 'R' "
                                       "ORDER BY c.table_name, c.constraint_name, k.position");
        q.indexes = QStringLiteral(
                        "SELECT i.table_name, COALESCE(c.constraint_name, i.index_name), "
                        "CASE WHEN i.uniqueness = 'UNIQUE' THEN 1 ELSE 0 END, "
                        "CASE WHEN c.constraint_type = 'U' THEN 1 ELSE 0 END, k.column_name, "
                        "CASE WHEN k.descend = 'DESC' THEN 1 ELSE 0 END, 0, '' "
                        "FROM SYS.ALL_INDEXES i JOIN SYS.ALL_IND_COLUMNS k "
                        "ON k.index_owner = i.owner AND k.index_name = i.index_name "
                        "LEFT JOIN SYS.ALL_CONSTRAINTS c ON c.index_owner = i.owner AND c.index_name = i.index_name "
                        "AND c.constraint_type IN ('P','U') WHERE i.table_owner = ") +
                    scope +
                    QStringLiteral(" AND i.table_name IN ($names) AND (c.constraint_type IS NULL OR c.constraint_type <> 'P') "
                                   "ORDER BY i.table_name, i.index_name, k.column_position");
        return q;
    }

    if (kind == K::Oscar) {
        q.name = QStringLiteral("t.TABLE_NAME");
        q.fetchFirst = false;
        if (views) {
            q.objects = QStringLiteral(
                            "SELECT t.TABLE_NAME, t.IS_VIEW, NULL, c.COMMENTS FROM ("
                            "SELECT OWNER, TABLE_NAME, 0 AS IS_VIEW FROM DICTIONARY_SCHEMA.ALL_TABLES WHERE OWNER = ") +
                        scope +
                        QStringLiteral(" UNION ALL "
                                       "SELECT OWNER, VIEW_NAME AS TABLE_NAME, 1 AS IS_VIEW FROM DICTIONARY_SCHEMA.ALL_VIEWS "
                                       "WHERE OWNER = ") +
                        scope +
                        QStringLiteral(") t LEFT JOIN DICTIONARY_SCHEMA.ALL_TAB_COMMENTS c "
                                       "ON c.OWNER = t.OWNER AND c.TABLE_NAME = t.TABLE_NAME WHERE 1 = 1");
        } else {
            q.objects = QStringLiteral(
                            "SELECT t.TABLE_NAME, 0, NULL, c.COMMENTS "
                            "FROM DICTIONARY_SCHEMA.ALL_TABLES t "
                            "LEFT JOIN DICTIONARY_SCHEMA.ALL_TAB_COMMENTS c "
                            "ON c.OWNER = t.OWNER AND c.TABLE_NAME = t.TABLE_NAME WHERE t.OWNER = ") +
                        scope;
        }
        q.columns = QStringLiteral(
                        "SELECT a.TABLE_NAME, a.COLUMN_NAME, a.DATA_TYPE, "
                        "CASE WHEN a.NULLABLE = 'Y' THEN 1 ELSE 0 END, a.DATA_DEFAULT, "
                        "COALESCE(p.POSITION, 0), '', '', 0, b.COMMENTS, '', p.CONSTRAINT_NAME "
                        "FROM DICTIONARY_SCHEMA.ALL_TAB_COLUMNS a "
                        "LEFT JOIN DICTIONARY_SCHEMA.ALL_COL_COMMENTS b "
                        "ON b.OWNER = a.OWNER AND b.TABLE_NAME = a.TABLE_NAME AND b.COLUMN_NAME = a.COLUMN_NAME "
                        "LEFT JOIN (SELECT k.OWNER, k.TABLE_NAME, k.COLUMN_NAME, k.POSITION, k.CONSTRAINT_NAME "
                        "FROM DICTIONARY_SCHEMA.ALL_CONSTRAINTS c JOIN DICTIONARY_SCHEMA.ALL_CONS_COLUMNS k "
                        "ON c.OWNER = k.OWNER AND c.CONSTRAINT_NAME = k.CONSTRAINT_NAME "
                        "WHERE c.CONSTRAINT_TYPE = 'P' AND c.OWNER = ") +
                    scope +
                    QStringLiteral(") p ON p.OWNER = a.OWNER AND p.TABLE_NAME = a.TABLE_NAME AND p.COLUMN_NAME = a.COLUMN_NAME "
                                   "WHERE a.OWNER = ") +
                    scope +
                    QStringLiteral(" AND a.TABLE_NAME IN ($names) ORDER BY a.TABLE_NAME, a.COLUMN_ID");
        return q;
    }

    if (kind == K::Db2) {
        q.name = QStringLiteral("t.TABNAME");
        q.fetchFirst = true;
        q.objects = QStringLiteral(
                        "SELECT t.TABNAME, CASE WHEN t.TYPE = 'V' THEN 1 ELSE 0 END, NULL, t.REMARKS "
                        "FROM SYSCAT.TABLES t WHERE t.TABSCHEMA = ") +
                    scope +
                    (views ? QStringLiteral(" AND t.TYPE IN ('T','V')")
                           : QStringLiteral(" AND t.TYPE = 'T'"));
        q.columns = QStringLiteral(
                        "SELECT c.TABNAME, c.COLNAME, "
                        "CASE WHEN c.TYPENAME IN ('VARCHAR','CHAR','VARGRAPHIC','GRAPHIC','DECIMAL') "
                        "THEN c.TYPENAME||'('||CAST(c.LENGTH AS VARCHAR(12))||"
                        "CASE WHEN c.TYPENAME='DECIMAL' THEN ','||CAST(c.SCALE AS VARCHAR(12)) ELSE '' END||')' "
                        "ELSE c.TYPENAME END, "
                        "CASE WHEN c.NULLS = 'Y' THEN 1 ELSE 0 END, c.DEFAULT, COALESCE(c.KEYSEQ, 0), "
                        "'', '', CASE WHEN c.GENERATED <> '' THEN 1 ELSE 0 END, c.REMARKS, '', '' "
                        "FROM SYSCAT.COLUMNS c WHERE c.TABSCHEMA = ") +
                    scope +
                    QStringLiteral(" AND c.TABNAME IN ($names) ORDER BY c.TABNAME, c.COLNO");
        q.foreignKeys = QStringLiteral(
                            "SELECT r.TABNAME, r.CONSTNAME, fk.COLNAME, r.REFTABSCHEMA, r.REFTABNAME, pk.COLNAME, "
                            "CASE r.DELETERULE WHEN 'C' THEN 'CASCADE' WHEN 'N' THEN 'SET NULL' WHEN 'R' THEN 'RESTRICT' ELSE 'NO ACTION' END, "
                            "CASE r.UPDATERULE WHEN 'R' THEN 'RESTRICT' ELSE 'NO ACTION' END, 1, 0, 0 "
                            "FROM SYSCAT.REFERENCES r "
                            "JOIN SYSCAT.KEYCOLUSE fk ON fk.TABSCHEMA = r.TABSCHEMA AND fk.TABNAME = r.TABNAME AND fk.CONSTNAME = r.CONSTNAME "
                            "JOIN SYSCAT.KEYCOLUSE pk ON pk.TABSCHEMA = r.REFTABSCHEMA AND pk.TABNAME = r.REFTABNAME "
                            "AND pk.CONSTNAME = r.REFKEYNAME AND pk.COLSEQ = fk.COLSEQ "
                            "WHERE r.TABSCHEMA = ") +
                        scope +
                        QStringLiteral(" AND r.TABNAME IN ($names) ORDER BY r.TABNAME, r.CONSTNAME, fk.COLSEQ");
        q.indexes = QStringLiteral(
                        "SELECT i.TABNAME, i.INDNAME, CASE WHEN i.UNIQUERULE IN ('U','P') THEN 1 ELSE 0 END, "
                        "CASE WHEN i.UNIQUERULE = 'U' THEN 1 ELSE 0 END, c.COLNAME, "
                        "CASE WHEN c.COLORDER = 'D' THEN 1 ELSE 0 END, 0, '' "
                        "FROM SYSCAT.INDEXES i JOIN SYSCAT.INDEXCOLUSE c "
                        "ON c.INDSCHEMA = i.INDSCHEMA AND c.INDNAME = i.INDNAME "
                        "WHERE i.TABSCHEMA = ") +
                    scope +
                    QStringLiteral(" AND i.TABNAME IN ($names) AND i.UNIQUERULE <> 'P' "
                                   "ORDER BY i.TABNAME, i.INDNAME, c.COLSEQ");
        q.checks = QStringLiteral(
                       "SELECT c.TABNAME, c.CONSTNAME, CAST(c.TEXT AS VARCHAR(4000)), 1 "
                       "FROM SYSCAT.CHECKS c WHERE c.TABSCHEMA = ") +
                   scope + QStringLiteral(" AND c.TABNAME IN ($names)");
        return q;
    }

    if (kind == K::SapHana) {
        q.name = QStringLiteral("t.TABLE_NAME");
        q.fetchFirst = false;
        if (views) {
            q.objects = QStringLiteral(
                            "SELECT t.TABLE_NAME, t.IS_VIEW, NULL, t.COMMENTS FROM ("
                            "SELECT TABLE_NAME, 0 AS IS_VIEW, COMMENTS FROM SYS.TABLES WHERE SCHEMA_NAME = ") +
                        scope +
                        QStringLiteral(" UNION ALL "
                                       "SELECT VIEW_NAME AS TABLE_NAME, 1 AS IS_VIEW, COMMENTS FROM SYS.VIEWS "
                                       "WHERE SCHEMA_NAME = ") +
                        scope + QStringLiteral(") t WHERE 1 = 1");
        } else {
            q.objects = QStringLiteral(
                            "SELECT t.TABLE_NAME, 0, NULL, t.COMMENTS FROM SYS.TABLES t "
                            "WHERE t.SCHEMA_NAME = ") +
                        scope;
        }
        q.columns = QStringLiteral(
                        "SELECT c.TABLE_NAME, c.COLUMN_NAME, "
                        "CASE WHEN c.DATA_TYPE_NAME IN ('VARCHAR','NVARCHAR','CHAR','NCHAR','VARBINARY','DECIMAL') "
                        "THEN c.DATA_TYPE_NAME||'('||c.LENGTH||"
                        "CASE WHEN c.DATA_TYPE_NAME='DECIMAL' THEN ','||COALESCE(c.SCALE,0) ELSE '' END||')' "
                        "ELSE c.DATA_TYPE_NAME END, "
                        "CASE WHEN c.IS_NULLABLE = 'TRUE' THEN 1 ELSE 0 END, c.DEFAULT_VALUE, "
                        "COALESCE(p.POSITION, 0), '', '', 0, c.COMMENTS, '', p.CONSTRAINT_NAME "
                        "FROM SYS.TABLE_COLUMNS c "
                        "LEFT JOIN SYS.CONSTRAINTS p ON p.SCHEMA_NAME = c.SCHEMA_NAME "
                        "AND p.TABLE_NAME = c.TABLE_NAME AND p.COLUMN_NAME = c.COLUMN_NAME "
                        "AND p.IS_PRIMARY_KEY = 'TRUE' WHERE c.SCHEMA_NAME = ") +
                    scope +
                    QStringLiteral(" AND c.TABLE_NAME IN ($names) ORDER BY c.TABLE_NAME, c.POSITION");
        q.foreignKeys = QStringLiteral(
                            "SELECT r.TABLE_NAME, r.CONSTRAINT_NAME, r.COLUMN_NAME, "
                            "r.REFERENCED_SCHEMA_NAME, r.REFERENCED_TABLE_NAME, r.REFERENCED_COLUMN_NAME, "
                            "r.DELETE_RULE, r.UPDATE_RULE, 1, 0, 0 "
                            "FROM SYS.REFERENTIAL_CONSTRAINTS r WHERE r.SCHEMA_NAME = ") +
                        scope +
                        QStringLiteral(" AND r.TABLE_NAME IN ($names) ORDER BY r.TABLE_NAME, r.CONSTRAINT_NAME, r.POSITION");
        q.indexes = QStringLiteral(
                        "SELECT i.TABLE_NAME, i.INDEX_NAME, "
                        "CASE WHEN i.CONSTRAINT IN ('UNIQUE','PRIMARY KEY') THEN 1 ELSE 0 END, "
                        "CASE WHEN i.CONSTRAINT = 'UNIQUE' THEN 1 ELSE 0 END, "
                        "c.COLUMN_NAME, CASE WHEN c.ORDER = 'DESC' THEN 1 ELSE 0 END, 0, '' "
                        "FROM SYS.INDEXES i JOIN SYS.INDEX_COLUMNS c "
                        "ON c.SCHEMA_NAME = i.SCHEMA_NAME AND c.INDEX_NAME = i.INDEX_NAME "
                        "WHERE i.SCHEMA_NAME = ") +
                    scope +
                    QStringLiteral(" AND i.TABLE_NAME IN ($names) AND COALESCE(i.CONSTRAINT,'') <> 'PRIMARY KEY' "
                                   "ORDER BY i.TABLE_NAME, i.INDEX_NAME, c.POSITION");
        return q;
    }

    if (kind == K::Firebird) {
        q.name = QStringLiteral("TRIM(t.RDB$RELATION_NAME)");
        q.fetchFirst = true;
        q.objects = QStringLiteral(
                        "SELECT TRIM(t.RDB$RELATION_NAME), "
                        "CASE WHEN t.RDB$VIEW_BLR IS NULL THEN 0 ELSE 1 END, "
                        "t.RDB$VIEW_SOURCE, TRIM(t.RDB$DESCRIPTION) "
                        "FROM RDB$RELATIONS t WHERE COALESCE(t.RDB$SYSTEM_FLAG, 0) = 0") +
                    (views ? QString{} : QStringLiteral(" AND t.RDB$VIEW_BLR IS NULL"));
        q.columns = QStringLiteral(
                        "SELECT TRIM(rf.RDB$RELATION_NAME), TRIM(rf.RDB$FIELD_NAME), "
                        "CASE f.RDB$FIELD_TYPE WHEN 7 THEN 'SMALLINT' WHEN 8 THEN 'INTEGER' WHEN 16 THEN 'BIGINT' "
                        "WHEN 10 THEN 'FLOAT' WHEN 27 THEN 'DOUBLE PRECISION' WHEN 12 THEN 'DATE' "
                        "WHEN 13 THEN 'TIME' WHEN 35 THEN 'TIMESTAMP' WHEN 261 THEN 'BLOB' "
                        "WHEN 14 THEN 'CHAR('||COALESCE(f.RDB$CHARACTER_LENGTH, f.RDB$FIELD_LENGTH)||')' "
                        "WHEN 37 THEN 'VARCHAR('||COALESCE(f.RDB$CHARACTER_LENGTH, f.RDB$FIELD_LENGTH)||')' "
                        "ELSE 'VARCHAR(255)' END, "
                        "CASE WHEN COALESCE(rf.RDB$NULL_FLAG, 0) = 1 THEN 0 ELSE 1 END, "
                        "TRIM(rf.RDB$DEFAULT_SOURCE), COALESCE(pk.POS, 0), '', '', 0, "
                        "TRIM(rf.RDB$DESCRIPTION), '', '' "
                        "FROM RDB$RELATION_FIELDS rf "
                        "JOIN RDB$FIELDS f ON f.RDB$FIELD_NAME = rf.RDB$FIELD_SOURCE "
                        "LEFT JOIN (SELECT TRIM(rc.RDB$RELATION_NAME) AS REL, TRIM(s.RDB$FIELD_NAME) AS FLD, "
                        "s.RDB$FIELD_POSITION + 1 AS POS FROM RDB$RELATION_CONSTRAINTS rc "
                        "JOIN RDB$INDEX_SEGMENTS s ON s.RDB$INDEX_NAME = rc.RDB$INDEX_NAME "
                        "WHERE rc.RDB$CONSTRAINT_TYPE = 'PRIMARY KEY') pk "
                        "ON pk.REL = TRIM(rf.RDB$RELATION_NAME) AND pk.FLD = TRIM(rf.RDB$FIELD_NAME) "
                        "WHERE TRIM(rf.RDB$RELATION_NAME) IN ($names) "
                        "ORDER BY TRIM(rf.RDB$RELATION_NAME), rf.RDB$FIELD_POSITION");
        q.foreignKeys = QStringLiteral(
                            "SELECT TRIM(rc.RDB$RELATION_NAME), TRIM(rc.RDB$CONSTRAINT_NAME), "
                            "TRIM(fs.RDB$FIELD_NAME), '', TRIM(pc.RDB$RELATION_NAME), TRIM(ps.RDB$FIELD_NAME), "
                            "TRIM(ref.RDB$DELETE_RULE), TRIM(ref.RDB$UPDATE_RULE), 1, 0, 0 "
                            "FROM RDB$RELATION_CONSTRAINTS rc "
                            "JOIN RDB$REF_CONSTRAINTS ref ON ref.RDB$CONSTRAINT_NAME = rc.RDB$CONSTRAINT_NAME "
                            "JOIN RDB$RELATION_CONSTRAINTS pc ON pc.RDB$CONSTRAINT_NAME = ref.RDB$CONST_NAME_UQ "
                            "JOIN RDB$INDEX_SEGMENTS fs ON fs.RDB$INDEX_NAME = rc.RDB$INDEX_NAME "
                            "JOIN RDB$INDEX_SEGMENTS ps ON ps.RDB$INDEX_NAME = pc.RDB$INDEX_NAME "
                            "AND ps.RDB$FIELD_POSITION = fs.RDB$FIELD_POSITION "
                            "WHERE rc.RDB$CONSTRAINT_TYPE = 'FOREIGN KEY' "
                            "AND TRIM(rc.RDB$RELATION_NAME) IN ($names) "
                            "ORDER BY TRIM(rc.RDB$RELATION_NAME), TRIM(rc.RDB$CONSTRAINT_NAME), fs.RDB$FIELD_POSITION");
        return q;
    }

    return std::nullopt;
}

} // namespace quesail::er
