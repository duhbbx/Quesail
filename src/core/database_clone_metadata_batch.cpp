// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "database_clone_metadata_batch.hpp"

#include <algorithm>
#include <exception>

namespace quesail::clone_internal {
namespace {

constexpr int kCloneMetaChunkSize = 64;

QueryLimits cloneBatchMetaLimits() {
    QueryLimits lim;
    lim.maxRows = 100000;
    lim.maxCellBytes = 1048576;
    lim.maxBytes = 64 * 1024 * 1024;
    return lim;
}

QueryLimits cloneBatchDdlLimits() {
    QueryLimits lim;
    lim.maxRows = 1000;
    lim.maxCellBytes = 4 * 1024 * 1024;
    lim.maxBytes = 64 * 1024 * 1024;
    return lim;
}

QVector<QStringList> chunkUniqueStrings(const QStringList &input) {
    QStringList unique;
    QSet<QString> seen;
    for (const QString &item : input) {
        if (!item.isEmpty() && !seen.contains(item)) {
            seen.insert(item);
            unique.push_back(item);
        }
    }
    QVector<QStringList> chunks;
    for (int offset = 0; offset < int(unique.size()); offset += kCloneMetaChunkSize) {
        QStringList chunk;
        const int end = std::min(offset + kCloneMetaChunkSize, int(unique.size()));
        chunk.reserve(end - offset);
        for (int i = offset; i < end; ++i)
            chunk.push_back(unique.at(i));
        chunks.push_back(std::move(chunk));
    }
    return chunks;
}

QString quotedInList(const QStringList &names) {
    QStringList out;
    out.reserve(int(names.size()));
    for (const QString &name : names)
        out.push_back(QLatin1Char('\'') + escapeSqlLiteral(name) + QLatin1Char('\''));
    return out.join(QStringLiteral(", "));
}

bool completeResult(const QueryResult &r) {
    return !r.cancelled && r.error.isEmpty() && !r.truncated && !r.cellTruncated;
}

bool tryExec(Database &db, const QString &sql, QueryLimits limits,
             const Cancellation &cancel, QueryResult &out) {
    throwIfCancelled(cancel);
    try {
        out = db.execute(sql, limits, cancel);
    } catch (const std::exception &) {
        throwIfCancelled(cancel);
        return false;
    }
    throwIfCancelled(cancel);
    if (out.cancelled)
        throwIfCancelled(cancel);
    return completeResult(out);
}

} // namespace

PgCloneBatchMeta prefetchPostgresCloneTables(Database &db,
                                             const QString &escSchema,
                                             const QStringList &tableNames,
                                             const Cancellation &cancel) {
    PgCloneBatchMeta meta;
    const auto chunks = chunkUniqueStrings(tableNames);
    const QueryLimits limits = cloneBatchMetaLimits();
    for (const QStringList &chunk : chunks) {
        throwIfCancelled(cancel);
        const QString inList = quotedInList(chunk);

        QueryResult cr;
        const QString colSqlModern = QStringLiteral(
            "SELECT c.relname, a.attname, format_type(a.atttypid, a.atttypmod), "
            "a.attnotnull, pg_get_expr(ad.adbin, ad.adrelid), a.attgenerated, a.attidentity "
            "FROM pg_attribute a "
            "JOIN pg_class c ON c.oid = a.attrelid "
            "JOIN pg_namespace n ON n.oid = c.relnamespace "
            "LEFT JOIN pg_attrdef ad ON ad.adrelid = a.attrelid AND ad.adnum = a.attnum "
            "WHERE n.nspname = '%1' AND c.relname IN (%2) "
            "AND a.attnum > 0 AND NOT a.attisdropped ORDER BY c.relname, a.attnum")
            .arg(escSchema, inList);
        bool colsOk = tryExec(db, colSqlModern, limits, cancel, cr);
        if (!colsOk) {
            const QString colSqlLegacy = QStringLiteral(
                "SELECT c.relname, a.attname, format_type(a.atttypid, a.atttypmod), "
                "a.attnotnull, pg_get_expr(ad.adbin, ad.adrelid), ''::text, ''::text "
                "FROM pg_attribute a "
                "JOIN pg_class c ON c.oid = a.attrelid "
                "JOIN pg_namespace n ON n.oid = c.relnamespace "
                "LEFT JOIN pg_attrdef ad ON ad.adrelid = a.attrelid AND ad.adnum = a.attnum "
                "WHERE n.nspname = '%1' AND c.relname IN (%2) "
                "AND a.attnum > 0 AND NOT a.attisdropped ORDER BY c.relname, a.attnum")
                .arg(escSchema, inList);
            colsOk = tryExec(db, colSqlLegacy, limits, cancel, cr);
        }
        if (!colsOk)
            continue;

        QueryResult conRes;
        const QString conSql = QStringLiteral(
            "SELECT c.relname, con.conname, con.contype, pg_get_constraintdef(con.oid) "
            "FROM pg_constraint con "
            "JOIN pg_class c ON c.oid = con.conrelid "
            "JOIN pg_namespace n ON n.oid = c.relnamespace "
            "WHERE n.nspname = '%1' AND c.relname IN (%2) "
            "ORDER BY c.relname, CASE con.contype WHEN 'p' THEN 0 WHEN 'u' THEN 1 WHEN 'c' THEN 2 ELSE 3 END, con.conname")
            .arg(escSchema, inList);
        if (!tryExec(db, conSql, limits, cancel, conRes))
            continue;

        QueryResult idxRes;
        const QString idxSql = QStringLiteral(
            "SELECT c.relname, pg_get_indexdef(i.indexrelid) "
            "FROM pg_index i JOIN pg_class c ON c.oid = i.indrelid "
            "JOIN pg_namespace n ON n.oid = c.relnamespace "
            "WHERE n.nspname = '%1' AND c.relname IN (%2) AND NOT i.indisprimary "
            "AND NOT EXISTS (SELECT 1 FROM pg_constraint con WHERE con.conindid = i.indexrelid) "
            "ORDER BY c.relname")
            .arg(escSchema, inList);
        if (!tryExec(db, idxSql, limits, cancel, idxRes))
            continue;

        for (const auto &row : cr.rows) {
            if (int(row.size()) < 7)
                continue;
            const QString tname = row.at(0).toString();
            if (tname.isEmpty())
                continue;
            QVector<QVariant> stripped;
            stripped.reserve(int(row.size()) - 1);
            for (int c = 1; c < int(row.size()); ++c)
                stripped.push_back(row.at(c));
            meta.columnsByTable[tname].push_back(std::move(stripped));
        }
        for (const auto &row : conRes.rows) {
            if (int(row.size()) < 4)
                continue;
            const QString tname = row.at(0).toString();
            if (tname.isEmpty())
                continue;
            QVector<QVariant> stripped;
            stripped.reserve(int(row.size()) - 1);
            for (int c = 1; c < int(row.size()); ++c)
                stripped.push_back(row.at(c));
            meta.constraintsByTable[tname].push_back(std::move(stripped));
        }
        for (const auto &row : idxRes.rows) {
            if (int(row.size()) < 2)
                continue;
            const QString tname = row.at(0).toString();
            const QString idxDef = row.at(1).toString();
            if (!tname.isEmpty() && !idxDef.isEmpty())
                meta.extraIndexesByTable[tname].push_back(idxDef);
        }
        for (const QString &name : chunk)
            meta.loadedTables.insert(name);
    }
    return meta;
}

OracleDamengCloneBatchMeta prefetchOracleOrDamengCloneMeta(Database &db,
                                                           const QString &escScope,
                                                           const QStringList &tableNames,
                                                           const QStringList &routineNames,
                                                           const QStringList &triggerNames,
                                                           const Cancellation &cancel) {
    OracleDamengCloneBatchMeta meta;
    const QueryLimits metaLim = cloneBatchMetaLimits();
    const QueryLimits ddlLim = cloneBatchDdlLimits();

    for (const QStringList &chunk : chunkUniqueStrings(tableNames)) {
        const QString inList = quotedInList(chunk);
        QueryResult dr;
        const QString ddlSql = QStringLiteral(
            "SELECT TABLE_NAME, DBMS_METADATA.GET_DDL('TABLE', TABLE_NAME, OWNER) "
            "FROM ALL_TABLES WHERE OWNER = '%1' AND TABLE_NAME IN (%2)")
            .arg(escScope, inList);
        if (tryExec(db, ddlSql, ddlLim, cancel, dr)) {
            for (const auto &row : dr.rows) {
                const QString name = row.value(0).toString();
                const QString ddl = row.value(1).toString().trimmed();
                if (!name.isEmpty() && !ddl.isEmpty())
                    meta.tableDdl.insert(name, ddl);
            }
        }
        QueryResult cr;
        const QString colSql = QStringLiteral(
            "SELECT TABLE_NAME, COLUMN_NAME FROM ALL_TAB_COLUMNS "
            "WHERE OWNER = '%1' AND TABLE_NAME IN (%2) ORDER BY TABLE_NAME, COLUMN_ID")
            .arg(escScope, inList);
        if (tryExec(db, colSql, metaLim, cancel, cr)) {
            for (const auto &row : cr.rows) {
                const QString tbl = row.value(0).toString();
                const QString col = row.value(1).toString();
                if (!tbl.isEmpty() && !col.isEmpty())
                    meta.tableColumns[tbl].push_back(col);
            }
        }
    }

    for (const QStringList &chunk : chunkUniqueStrings(routineNames)) {
        QueryResult dr;
        const QString rSql = QStringLiteral(
            "SELECT OBJECT_NAME, OBJECT_TYPE, "
            "DBMS_METADATA.GET_DDL(CASE OBJECT_TYPE WHEN 'PACKAGE BODY' THEN 'PACKAGE_BODY' ELSE OBJECT_TYPE END, "
            "OBJECT_NAME, OWNER) FROM ALL_OBJECTS "
            "WHERE OWNER = '%1' AND OBJECT_TYPE IN ('PACKAGE','PACKAGE BODY','FUNCTION','PROCEDURE') "
            "AND OBJECT_NAME IN (%2)")
            .arg(escScope, quotedInList(chunk));
        if (tryExec(db, rSql, ddlLim, cancel, dr)) {
            for (const auto &row : dr.rows) {
                const QString name = row.value(0).toString();
                const QString type = row.value(1).toString().toUpper();
                const QString ddl = row.value(2).toString().trimmed();
                if (!name.isEmpty() && !type.isEmpty() && !ddl.isEmpty())
                    meta.routineDdl.insert(type + QLatin1Char('|') + name, ddl);
            }
        }
    }

    for (const QStringList &chunk : chunkUniqueStrings(triggerNames)) {
        QueryResult dr;
        const QString tSql = QStringLiteral(
            "SELECT TRIGGER_NAME, DBMS_METADATA.GET_DDL('TRIGGER', TRIGGER_NAME, OWNER) "
            "FROM ALL_TRIGGERS WHERE OWNER = '%1' AND TRIGGER_NAME IN (%2)")
            .arg(escScope, quotedInList(chunk));
        if (tryExec(db, tSql, ddlLim, cancel, dr)) {
            for (const auto &row : dr.rows) {
                const QString name = row.value(0).toString();
                const QString ddl = row.value(1).toString().trimmed();
                if (!name.isEmpty() && !ddl.isEmpty())
                    meta.triggerDdl.insert(name, ddl);
            }
        }
    }
    return meta;
}

SqlServerCloneBatchMeta prefetchSqlServerCloneTables(Database &db,
                                                     DatabaseKind kind,
                                                     const QString &scope,
                                                     const QString &escScope,
                                                     const QStringList &tableNames,
                                                     const Cancellation &cancel) {
    SqlServerCloneBatchMeta meta;
    const QueryLimits metaLim = cloneBatchMetaLimits();
    for (const QStringList &chunk : chunkUniqueStrings(tableNames)) {
        QStringList nList;
        nList.reserve(int(chunk.size()));
        for (const QString &n : chunk)
            nList.push_back(QStringLiteral("N'") + escapeSqlLiteral(n) + QLatin1Char('\''));
        const QString inList = nList.join(QStringLiteral(", "));

        QueryResult cr;
        const QString colSql = QStringLiteral(
            "SELECT t.name, c.name, ty.name, c.max_length, c.precision, c.scale, c.is_nullable, c.is_identity, "
            "OBJECT_DEFINITION(c.default_object_id) "
            "FROM sys.columns c "
            "JOIN sys.tables t ON t.object_id = c.object_id "
            "JOIN sys.schemas s ON s.schema_id = t.schema_id "
            "JOIN sys.types ty ON ty.user_type_id = c.user_type_id "
            "WHERE s.name = N'%1' AND t.name IN (%2) ORDER BY t.name, c.column_id")
            .arg(escScope, inList);
        if (!tryExec(db, colSql, metaLim, cancel, cr))
            continue;

        QHash<QString, QStringList> defsByTable;
        QHash<QString, CloneTableInfo> infoByTable;
        for (const auto &row : cr.rows) {
            if (int(row.size()) < 9)
                continue;
            const QString tname = row.at(0).toString();
            const QString col = row.at(1).toString();
            const QString typ = row.at(2).toString();
            const qint64 maxLen = row.at(3).toLongLong();
            const qint64 prec = row.at(4).toLongLong();
            const qint64 scale = row.at(5).toLongLong();
            const bool nullable = row.at(6).toBool();
            const bool identity = row.at(7).toBool();
            const QString def = row.at(8).toString();
            auto &ti = infoByTable[tname];
            ti.name = tname;
            ti.insertColumns.push_back(col);
            if (identity)
                ti.hasIdentityColumn = true;
            QString typeSql = typ;
            const QString lower = typ.toLower();
            if (lower == QLatin1String("varchar") || lower == QLatin1String("char") ||
                lower == QLatin1String("varbinary") || lower == QLatin1String("binary")) {
                typeSql += maxLen < 0 ? QStringLiteral("(MAX)") : QStringLiteral("(%1)").arg(maxLen);
            } else if (lower == QLatin1String("nvarchar") || lower == QLatin1String("nchar")) {
                typeSql += maxLen < 0 ? QStringLiteral("(MAX)") : QStringLiteral("(%1)").arg(maxLen / 2);
            } else if (lower == QLatin1String("decimal") || lower == QLatin1String("numeric")) {
                typeSql += QStringLiteral("(%1, %2)").arg(prec).arg(scale);
            }
            QString line = QStringLiteral("%1 %2").arg(quoteIdent(col, kind), typeSql);
            if (identity)
                line += QStringLiteral(" IDENTITY(1,1)");
            line += nullable ? QStringLiteral(" NULL") : QStringLiteral(" NOT NULL");
            if (!def.isEmpty())
                line += QStringLiteral(" DEFAULT %1").arg(def);
            defsByTable[tname].push_back(line);
        }

        QueryResult fkr;
        const QString fkSql = QStringLiteral(
            "SELECT pt.name, fk.name, "
            "STUFF((SELECT ', ' + QUOTENAME(c1.name) FROM sys.foreign_key_columns fkc1 "
            "JOIN sys.columns c1 ON c1.object_id = fkc1.parent_object_id AND c1.column_id = fkc1.parent_column_id "
            "WHERE fkc1.constraint_object_id = fk.object_id ORDER BY fkc1.constraint_column_id FOR XML PATH('')), 1, 2, ''), "
            "rs.name, rt.name, "
            "STUFF((SELECT ', ' + QUOTENAME(c2.name) FROM sys.foreign_key_columns fkc2 "
            "JOIN sys.columns c2 ON c2.object_id = fkc2.referenced_object_id AND c2.column_id = fkc2.referenced_column_id "
            "WHERE fkc2.constraint_object_id = fk.object_id ORDER BY fkc2.constraint_column_id FOR XML PATH('')), 1, 2, '') "
            "FROM sys.foreign_keys fk "
            "JOIN sys.tables pt ON pt.object_id = fk.parent_object_id "
            "JOIN sys.schemas ps ON ps.schema_id = pt.schema_id "
            "JOIN sys.tables rt ON rt.object_id = fk.referenced_object_id "
            "JOIN sys.schemas rs ON rs.schema_id = rt.schema_id "
            "WHERE ps.name = N'%1' AND pt.name IN (%2)")
            .arg(escScope, inList);
        if (tryExec(db, fkSql, metaLim, cancel, fkr)) {
            for (const auto &row : fkr.rows) {
                if (int(row.size()) < 6)
                    continue;
                const QString tname = row.at(0).toString();
                if (!defsByTable.contains(tname))
                    continue;
                defsByTable[tname].push_back(
                    QStringLiteral("CONSTRAINT %1 FOREIGN KEY (%2) REFERENCES %3(%4)")
                        .arg(quoteIdent(row.at(1).toString(), kind), row.at(2).toString(),
                             qualifyObject(row.at(3).toString(), row.at(4).toString(), kind),
                             row.at(5).toString()));
            }
        }

        for (auto it = infoByTable.begin(); it != infoByTable.end(); ++it) {
            it.value().createDdl = QStringLiteral("CREATE TABLE %1 (\n  %2\n)")
                                       .arg(qualifyObject(scope, it.key(), kind),
                                            defsByTable.value(it.key()).join(QStringLiteral(",\n  ")));
            meta.tables.insert(it.key(), it.value());
        }
    }
    return meta;
}

} // namespace quesail::clone_internal
