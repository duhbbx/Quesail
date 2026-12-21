// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "metadata_constraints.hpp"
#include <QHash>
#include <stdexcept>

namespace quesail::metadata_detail {

void collectTablePrimaryKeys(MetadataSnapshot &out,
                             const ConnectionProfile &p,
                             const QString &databaseLiteral,
                             const QString &schemaLiteral,
                             const QMap<QPair<QString, QString>, int> &relations,
                             const MetadataQueryFn &query,
                             const Cancellation &cancel,
                             qint64 &totalBytes) {
    if (usesNativePostgres(p.driver) || p.driver == DatabaseKind::SQLite)
        return;

    QString primaryKeys;
    if (isMySqlFamily(p.driver)) {
        primaryKeys =
            QStringLiteral("SELECT table_schema,table_name,column_name "
                           "FROM information_schema.KEY_COLUMN_USAGE "
                           "WHERE table_schema=") + databaseLiteral +
            QStringLiteral(" AND constraint_name='PRIMARY' "
                           "ORDER BY table_schema,table_name,ordinal_position");
    } else if (p.driver == DatabaseKind::Dameng ||
               (usesOracleSql(p.driver) && p.driver != DatabaseKind::YashanDb)) {
        primaryKeys =
            QStringLiteral("SELECT c.owner,c.table_name,cc.column_name "
                           "FROM all_constraints c "
                           "JOIN all_cons_columns cc ON cc.owner=c.owner "
                           "AND cc.constraint_name=c.constraint_name "
                           "AND cc.table_name=c.table_name "
                           "WHERE c.constraint_type='P' AND c.owner=") + schemaLiteral +
            QStringLiteral(" ORDER BY c.owner,c.table_name,cc.position");
    } else if (p.driver == DatabaseKind::SQLServer) {
        primaryKeys =
            QStringLiteral("SELECT s.name,t.name,c.name "
                           "FROM sys.indexes i "
                           "JOIN sys.index_columns ic ON ic.object_id=i.object_id AND ic.index_id=i.index_id "
                           "JOIN sys.tables t ON t.object_id=i.object_id "
                           "JOIN sys.schemas s ON s.schema_id=t.schema_id "
                           "JOIN sys.columns c ON c.object_id=ic.object_id AND c.column_id=ic.column_id "
                           "WHERE i.is_primary_key=1 AND ic.key_ordinal>0 AND t.is_ms_shipped=0 "
                           "ORDER BY s.name,t.name,ic.key_ordinal");
    }
    if (primaryKeys.isEmpty())
        return;

    const auto previousBytes = totalBytes;
    try {
        const auto pkRows = query(primaryKeys, 20000);
        if (!pkRows.truncated && !pkRows.cellTruncated) {
            QHash<int, QStringList> grouped;
            for (const auto &row : pkRows.rows) {
                const auto pkSchema = row.value(0).toString();
                const auto pkTable = row.value(1).toString();
                const auto colName = row.value(2).toString();
                if (pkTable.isEmpty() || colName.isEmpty())
                    continue;
                auto owner = relations.constFind({pkSchema, pkTable});
                if (owner == relations.cend())
                    continue;
                const auto &object = out.objects[*owner];
                if (object.kind != QLatin1String("table") || !object.primaryKey.isEmpty())
                    continue;
                auto &cols = grouped[*owner];
                if (!cols.contains(colName))
                    cols.push_back(colName);
            }
            for (auto it = grouped.begin(); it != grouped.end(); ++it)
                out.objects[it.key()].primaryKey = std::move(it.value());
        }
    } catch (const std::exception &) {
        if (cancel->load())
            throw;
        totalBytes = previousBytes; // PK metadata is optional enrichment.
    }
}

void collectTableForeignKeys(MetadataSnapshot &out,
                             const ConnectionProfile &p,
                             const QString &schema,
                             const QString &databaseLiteral,
                             const QString &schemaLiteral,
                             bool includeSystemObjects,
                             const QMap<QPair<QString, QString>, int> &relations,
                             const MetadataQueryFn &query,
                             const Cancellation &cancel,
                             qint64 &totalBytes) {
    QString foreignKeys;
    if (usesNativePostgres(p.driver)) {
        const QString fkScope = schema.isEmpty()
            ? QStringLiteral("ns.nspname=ANY(current_schemas(false))")
            : (QStringLiteral("ns.nspname=") + schemaLiteral);
        foreignKeys =
            QStringLiteral("SELECT ns.nspname,cl.relname,c.conname,k.ord,a.attname,"
                           "rns.nspname,rcl.relname,ra.attname "
                           "FROM pg_catalog.pg_constraint c "
                           "JOIN pg_catalog.pg_class cl ON cl.oid=c.conrelid "
                           "JOIN pg_catalog.pg_namespace ns ON ns.oid=cl.relnamespace "
                           "JOIN pg_catalog.pg_class rcl ON rcl.oid=c.confrelid "
                           "JOIN pg_catalog.pg_namespace rns ON rns.oid=rcl.relnamespace "
                           "CROSS JOIN LATERAL pg_catalog.unnest(c.conkey,c.confkey) WITH ORDINALITY AS k(attnum,rattnum,ord) "
                           "JOIN pg_catalog.pg_attribute a ON a.attrelid=cl.oid AND a.attnum=k.attnum "
                           "JOIN pg_catalog.pg_attribute ra ON ra.attrelid=rcl.oid AND ra.attnum=k.rattnum "
                           "WHERE c.contype='f' AND ") + fkScope +
            QStringLiteral(" ORDER BY ns.nspname,cl.relname,c.conname,k.ord");
    } else if (isMySqlFamily(p.driver)) {
        foreignKeys =
            QStringLiteral("SELECT k.table_schema,k.table_name,k.constraint_name,k.ordinal_position,k.column_name,"
                           "k.referenced_table_schema,k.referenced_table_name,k.referenced_column_name "
                           "FROM information_schema.KEY_COLUMN_USAGE k "
                           "WHERE k.table_schema=") + databaseLiteral +
            QStringLiteral(" AND k.referenced_table_name IS NOT NULL "
                           "ORDER BY k.table_schema,k.table_name,k.constraint_name,k.ordinal_position");
    } else if (p.driver == DatabaseKind::SQLite) {
        const QString userTables = includeSystemObjects ? QString{} : QStringLiteral(" AND substr(lower(m.name),1,7)<>'sqlite_'");
        foreignKeys =
            QStringLiteral("SELECT 'main',m.name,CAST(fk.id AS TEXT),fk.seq,fk.\"from\","
                           "'main',fk.\"table\",COALESCE(fk.\"to\",'') "
                           "FROM main.sqlite_schema m JOIN pragma_foreign_key_list(m.name) fk "
                           "WHERE m.type='table'") + userTables +
            QStringLiteral(" ORDER BY m.name,fk.id,fk.seq");
    } else if (p.driver == DatabaseKind::SQLServer) {
        foreignKeys =
            QStringLiteral("SELECT s.name,t.name,fk.name,fkc.constraint_column_id,c.name,"
                           "rs.name,rt.name,rc.name "
                           "FROM sys.foreign_keys fk "
                           "JOIN sys.foreign_key_columns fkc ON fkc.constraint_object_id=fk.object_id "
                           "JOIN sys.tables t ON t.object_id=fk.parent_object_id "
                           "JOIN sys.schemas s ON s.schema_id=t.schema_id "
                           "JOIN sys.columns c ON c.object_id=t.object_id AND c.column_id=fkc.parent_column_id "
                           "JOIN sys.tables rt ON rt.object_id=fk.referenced_object_id "
                           "JOIN sys.schemas rs ON rs.schema_id=rt.schema_id "
                           "JOIN sys.columns rc ON rc.object_id=rt.object_id AND rc.column_id=fkc.referenced_column_id "
                           "WHERE fk.is_ms_shipped=0 ORDER BY s.name,t.name,fk.name,fkc.constraint_column_id");
    } else if (usesOracleSql(p.driver) && p.driver != DatabaseKind::Dameng &&
               p.driver != DatabaseKind::YashanDb) {
        foreignKeys =
            QStringLiteral("SELECT c.owner,c.table_name,c.constraint_name,cc.position,cc.column_name,"
                           "r.owner,r.table_name,rc.column_name "
                           "FROM all_constraints c "
                           "JOIN all_cons_columns cc ON cc.owner=c.owner AND cc.constraint_name=c.constraint_name AND cc.table_name=c.table_name "
                           "JOIN all_constraints r ON r.owner=c.r_owner AND r.constraint_name=c.r_constraint_name "
                           "JOIN all_cons_columns rc ON rc.owner=r.owner AND rc.constraint_name=r.constraint_name AND rc.table_name=r.table_name AND rc.position=cc.position "
                           "WHERE c.constraint_type='R' AND c.owner=") + schemaLiteral +
            QStringLiteral(" ORDER BY c.owner,c.table_name,c.constraint_name,cc.position");
    }
    if (foreignKeys.isEmpty())
        return;

    const auto previousBytes = totalBytes;
    try {
        const auto fkRows = query(foreignKeys, 20000);
        if (!fkRows.truncated && !fkRows.cellTruncated) {
            QHash<QString, QPair<int, int>> fkIndexByKey;
            for (const auto &row : fkRows.rows) {
                const auto fkSchema = row.value(0).toString();
                const auto fkTable = row.value(1).toString();
                const auto fkName = row.value(2).toString();
                const auto colName = row.value(4).toString();
                const auto refSchema = row.value(5).toString();
                const auto refTable = row.value(6).toString();
                const auto refCol = row.value(7).toString();
                if (fkTable.isEmpty() || colName.isEmpty() || refTable.isEmpty())
                    continue;
                auto owner = relations.constFind({fkSchema, fkTable});
                if (owner == relations.cend())
                    continue;
                auto &object = out.objects[*owner];
                if (object.kind != QLatin1String("table"))
                    continue;
                const QString key = fkSchema + QChar('\x1f') + fkTable + QChar('\x1f') + fkName;
                auto existing = fkIndexByKey.constFind(key);
                if (existing == fkIndexByKey.cend()) {
                    MetadataForeignKey fk;
                    fk.name = fkName;
                    fk.refDatabase = isMySqlFamily(p.driver) ? refSchema : p.database;
                    fk.refSchema = refSchema;
                    fk.refTable = refTable;
                    fk.columns << colName;
                    fk.refColumns << refCol;
                    fkIndexByKey.insert(key, {*owner, object.foreignKeys.size()});
                    object.foreignKeys.push_back(std::move(fk));
                } else {
                    auto &fk = out.objects[existing->first].foreignKeys[existing->second];
                    fk.columns << colName;
                    fk.refColumns << refCol;
                }
            }
            // SQLite permits REFERENCES parent without naming columns; leave incomplete FKs clean.
            for (auto it = fkIndexByKey.cbegin(); it != fkIndexByKey.cend(); ++it) {
                auto &fk = out.objects[it->first].foreignKeys[it->second];
                if (fk.refColumns.contains(QString{}))
                    fk.refColumns.clear();
            }
        }
    } catch (const std::exception &) {
        if (cancel->load())
            throw;
        totalBytes = previousBytes; // FK metadata is optional completion enrichment.
    }
}

} // namespace quesail::metadata_detail
