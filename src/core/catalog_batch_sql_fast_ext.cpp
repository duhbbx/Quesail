// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "catalog_batch_sql_fast_ext.hpp"

#include "quesail/database_sql.hpp"
#include "quesail/statement_templates.hpp"
#include "quesail/table_ddl_comments.hpp"

#include <QHash>
#include <QMap>
#include <QSet>
#include <QStringList>
#include <algorithm>
#include <stdexcept>

namespace quesail {
namespace {

using K = DatabaseKind;
constexpr int kExtChunkSize = 64;

[[noreturn]] void throwCancelled() {
    throw std::runtime_error("已停止");
}

void checkCancelled(const TaskContext& task) {
    if (task.cancel && task.cancel->load())
        throwCancelled();
}

QString extSqlLit(QString value, K driver) {
    if (isMySqlFamily(driver)) {
        return value.isEmpty()
            ? QStringLiteral("''")
            : QStringLiteral("CONVERT(X'") + QString::fromLatin1(value.toUtf8().toHex()) +
                  QStringLiteral("' USING utf8mb4)");
    }
    if (usesNativePostgres(driver))
        value.replace(QLatin1Char('\\'), QStringLiteral("\\\\"));
    value.replace(QLatin1Char('\''), QStringLiteral("''"));
    if (usesNativePostgres(driver))
        return QStringLiteral("E'") + value + QLatin1Char('\'');
    if (driver == K::SQLServer)
        return QStringLiteral("N'") + value + QLatin1Char('\'');
    return QLatin1Char('\'') + value + QLatin1Char('\'');
}

QString extInList(const QStringList& names, K driver) {
    QStringList items;
    items.reserve(int(names.size()));
    for (const QString& name : names)
        items.append(extSqlLit(name, driver));
    return items.join(QStringLiteral(", "));
}

std::optional<QueryResult> runExtBatch(Database& db,
                                       const QString& sql,
                                       const TaskContext& task,
                                       int maxRows = 16384) {
    checkCancelled(task);
    QueryLimits limits;
    limits.maxRows = maxRows;
    limits.maxCellBytes = 4 * 1024 * 1024;
    limits.maxBytes = 32 * 1024 * 1024;
    QueryResult res;
    try {
        res = db.execute(sql, limits, task.cancel);
    } catch (const std::exception&) {
        checkCancelled(task);
        return std::nullopt;
    }
    if (res.cancelled || (task.cancel && task.cancel->load()))
        throwCancelled();
    if (!res.error.isEmpty() || res.truncated || res.cellTruncated)
        return std::nullopt;
    return res;
}

QString tryRenderExtTemplate(const ConnectionProfile& profile,
                             const TableDefinition& def,
                             StatementTemplate statement) {
    if (def.columns.isEmpty())
        return {};
    try {
        return statementTemplate(profile, def, statement).trimmed();
    } catch (const std::exception&) {
        return {};
    }
}

struct ExtSchemaGroup {
    QString schema;
    QVector<int> indices;
};

QVector<ExtSchemaGroup> groupNodesByScope(const QVector<CatalogNode>& nodes,
                                          bool useDatabase,
                                          const QString& fallback = {}) {
    QVector<ExtSchemaGroup> groups;
    QHash<QString, int> pos;
    for (int i = 0; i < int(nodes.size()); ++i) {
        const auto& node = nodes.at(i);
        if (node.object.isEmpty())
            continue;
        QString key = useDatabase
            ? (node.database.isEmpty() ? node.schema : node.database)
            : node.schema;
        if (key.isEmpty())
            key = fallback;
        if (key.isEmpty())
            continue;
        const auto it = pos.constFind(key);
        if (it == pos.cend()) {
            pos.insert(key, int(groups.size()));
            ExtSchemaGroup g;
            g.schema = key;
            g.indices.append(i);
            groups.append(g);
        } else {
            groups[it.value()].indices.append(i);
        }
    }
    return groups;
}

QVector<QStringList> chunkExtNames(const QVector<CatalogNode>& nodes,
                                   const QVector<int>& indices) {
    QStringList unique;
    QSet<QString> seen;
    for (int idx : indices) {
        const QString& name = nodes.at(idx).object;
        if (!name.isEmpty() && !seen.contains(name)) {
            seen.insert(name);
            unique.append(name);
        }
    }
    QVector<QStringList> chunks;
    for (int offset = 0; offset < int(unique.size()); offset += kExtChunkSize) {
        QStringList chunk;
        const int end = std::min(offset + kExtChunkSize, int(unique.size()));
        chunk.reserve(end - offset);
        for (int j = offset; j < end; ++j)
            chunk.append(unique.at(j));
        chunks.append(chunk);
    }
    return chunks;
}

QString formatSqlServerColType(const QString& baseType, qint64 maxLen, int precision, int scale) {
    QString t = baseType;
    const QString lower = t.toLower();
    if (lower == QLatin1String("varchar") || lower == QLatin1String("nvarchar") ||
        lower == QLatin1String("char") || lower == QLatin1String("nchar") ||
        lower == QLatin1String("binary") || lower == QLatin1String("varbinary")) {
        const int div = lower.startsWith(QLatin1Char('n')) ? 2 : 1;
        t += QLatin1Char('(') + (maxLen == -1 ? QStringLiteral("MAX") : QString::number(maxLen / div)) +
             QLatin1Char(')');
    } else if (lower == QLatin1String("decimal") || lower == QLatin1String("numeric")) {
        t += QLatin1Char('(') + QString::number(precision) + QLatin1Char(',') + QString::number(scale) +
             QLatin1Char(')');
    }
    return t;
}

void prefetchSqlServerTableTemplates(Database& db,
                                     const ConnectionProfile& profile,
                                     const QVector<CatalogNode>& nodes,
                                     StatementTemplate statement,
                                     const TaskContext& task,
                                     QVector<QString>& out) {
    const auto groups = groupNodesByScope(nodes, false, QStringLiteral("dbo"));
    for (const auto& group : groups) {
        const QString schemaLit = extSqlLit(group.schema, K::SQLServer);
        QHash<QString, QVector<TableColumn>> colsByTable;
        for (const QStringList& chunk : chunkExtNames(nodes, group.indices)) {
            const auto res = runExtBatch(
                db,
                QStringLiteral(
                    "SELECT t.name, c.name, TYPE_NAME(c.user_type_id), c.is_nullable, d.definition, "
                    "c.max_length, c.precision, c.scale, c.is_identity, c.is_computed, "
                    "COALESCE(ic.key_ordinal, 0), c.system_type_id "
                    "FROM sys.tables t "
                    "JOIN sys.schemas s ON s.schema_id = t.schema_id "
                    "JOIN sys.columns c ON c.object_id = t.object_id "
                    "LEFT JOIN sys.default_constraints d ON d.object_id = c.default_object_id "
                    "LEFT JOIN sys.indexes i ON i.object_id = c.object_id AND i.is_primary_key = 1 "
                    "LEFT JOIN sys.index_columns ic ON ic.object_id = c.object_id "
                    "  AND ic.index_id = i.index_id AND ic.column_id = c.column_id "
                    "WHERE s.name = %1 AND t.name IN (%2) "
                    "ORDER BY t.name, c.column_id")
                    .arg(schemaLit, extInList(chunk, K::SQLServer)),
                task, 16384);
            if (!res)
                continue;
            for (const auto& row : res->rows) {
                const QString tbl = row.value(0).toString();
                if (tbl.isEmpty())
                    continue;
                TableColumn col;
                col.originalName = col.name = row.value(1).toString();
                col.type = formatSqlServerColType(row.value(2).toString(), row.value(5).toLongLong(),
                                                  row.value(6).toInt(), row.value(7).toInt());
                col.nullable = row.value(3).toBool();
                col.defaultExpression = row.value(4).toString();
                col.primaryKey = row.value(10).toInt();
                col.autoIncrement = row.value(8).toBool();
                const bool isComputed = row.value(9).toBool();
                const bool isRowVersion = (row.value(11).toInt() == 189);
                if (col.autoIncrement || isComputed || isRowVersion)
                    col.protectedReason = QStringLiteral("标识、计算或系统生成字段");
                colsByTable[tbl].append(col);
            }
        }
        for (int idx : group.indices) {
            const auto& node = nodes.at(idx);
            const auto it = colsByTable.constFind(node.object);
            if (it == colsByTable.cend() || it.value().isEmpty())
                continue;
            TableDefinition def;
            def.node = node;
            def.columns = it.value();
            out[idx] = tryRenderExtTemplate(profile, def, statement);
        }
    }
}

void prefetchSqlServerTableDdl(Database& db,
                               const ConnectionProfile& profile,
                               const QVector<CatalogNode>& nodes,
                               const TaskContext& task,
                               QVector<QString>& out) {
    const auto groups = groupNodesByScope(nodes, false, QStringLiteral("dbo"));
    ConnectionProfile syntax = profile;
    syntax.readOnly = false;
    for (const auto& group : groups) {
        const QString schemaLit = extSqlLit(group.schema, K::SQLServer);
        struct SsMeta {
            QString comment;
            QString primaryKeyName;
            bool skip = false;
            QVector<TableColumn> columns;
            QVector<TableObject> objects;
        };
        QHash<QString, SsMeta> tables;

        for (const QStringList& chunk : chunkExtNames(nodes, group.indices)) {
            const QString inList = extInList(chunk, K::SQLServer);
            // 1. Tables + table MS_Description
            const auto tRes = runExtBatch(
                db,
                QStringLiteral(
                    "SELECT t.name, COALESCE(CONVERT(nvarchar(max), ep.value), N'') "
                    "FROM sys.tables t "
                    "JOIN sys.schemas s ON s.schema_id = t.schema_id "
                    "LEFT JOIN sys.extended_properties ep ON ep.class = 1 AND ep.major_id = t.object_id "
                    "  AND ep.minor_id = 0 AND ep.name = N'MS_Description' "
                    "WHERE s.name = %1 AND t.name IN (%2)")
                    .arg(schemaLit, inList),
                task, 512);
            if (!tRes)
                continue;
            QStringList loaded;
            for (const auto& row : tRes->rows) {
                const QString name = row.value(0).toString();
                if (name.isEmpty())
                    continue;
                SsMeta meta;
                meta.comment = row.value(1).toString();
                tables.insert(name, meta);
                loaded.append(name);
            }
            if (loaded.isEmpty())
                continue;
            const QString loadedIn = extInList(loaded, K::SQLServer);

            // 2. Columns + defaults + PK + column MS_Description
            const auto cRes = runExtBatch(
                db,
                QStringLiteral(
                    "SELECT t.name, c.name, TYPE_NAME(c.user_type_id), c.is_nullable, d.definition, "
                    "c.max_length, c.precision, c.scale, c.is_identity, c.is_computed, "
                    "COALESCE(ic.key_ordinal, 0), COALESCE(CONVERT(nvarchar(max), ep.value), N''), "
                    "cc.definition, COALESCE(cc.is_persisted, 0), COALESCE(i.name, N'') "
                    "FROM sys.tables t "
                    "JOIN sys.schemas s ON s.schema_id = t.schema_id "
                    "JOIN sys.columns c ON c.object_id = t.object_id "
                    "LEFT JOIN sys.computed_columns cc ON cc.object_id = c.object_id AND cc.column_id = c.column_id "
                    "LEFT JOIN sys.default_constraints d ON d.object_id = c.default_object_id "
                    "LEFT JOIN sys.indexes i ON i.object_id = c.object_id AND i.is_primary_key = 1 "
                    "LEFT JOIN sys.index_columns ic ON ic.object_id = c.object_id "
                    "  AND ic.index_id = i.index_id AND ic.column_id = c.column_id "
                    "LEFT JOIN sys.extended_properties ep ON ep.class = 1 AND ep.major_id = c.object_id "
                    "  AND ep.minor_id = c.column_id AND ep.name = N'MS_Description' "
                    "WHERE s.name = %1 AND t.name IN (%2) "
                    "ORDER BY t.name, c.column_id")
                    .arg(schemaLit, loadedIn),
                task, 16384);
            if (!cRes) {
                for (const QString& n : loaded)
                    tables.remove(n);
                continue;
            }
            for (const auto& row : cRes->rows) {
                const QString tbl = row.value(0).toString();
                auto it = tables.find(tbl);
                if (it == tables.end())
                    continue;
                TableColumn col;
                col.originalName = col.name = row.value(1).toString();
                col.type = formatSqlServerColType(row.value(2).toString(), row.value(5).toLongLong(),
                                                  row.value(6).toInt(), row.value(7).toInt());
                col.nullable = row.value(3).toBool();
                col.defaultExpression = row.value(4).toString();
                col.autoIncrement = row.value(8).toBool();
                col.primaryKey = row.value(10).toInt();
                col.comment = row.value(11).toString();
                if (col.primaryKey > 0 && it->primaryKeyName.isEmpty())
                    it->primaryKeyName = row.value(14).toString();
                if (row.value(9).toBool()) {
                    col.generatedExpression = row.value(12).toString().trimmed();
                    col.generation = row.value(13).toBool() ? QStringLiteral("STORED") : QStringLiteral("VIRTUAL");
                    if (col.generatedExpression.isEmpty())
                        it->skip = true;
                }
                it->columns.append(col);
            }

            // 3. Foreign keys
            const auto fkRes = runExtBatch(
                db,
                QStringLiteral(
                    "SELECT pt.name, f.name, c.name, rs.name, rt.name, rc.name, "
                    "f.delete_referential_action_desc, f.update_referential_action_desc, f.is_disabled "
                    "FROM sys.foreign_keys f "
                    "JOIN sys.tables pt ON pt.object_id = f.parent_object_id "
                    "JOIN sys.schemas ps ON ps.schema_id = pt.schema_id "
                    "JOIN sys.foreign_key_columns fc ON fc.constraint_object_id = f.object_id "
                    "JOIN sys.columns c ON c.object_id = fc.parent_object_id AND c.column_id = fc.parent_column_id "
                    "JOIN sys.tables rt ON rt.object_id = fc.referenced_object_id "
                    "JOIN sys.schemas rs ON rs.schema_id = rt.schema_id "
                    "JOIN sys.columns rc ON rc.object_id = fc.referenced_object_id AND rc.column_id = fc.referenced_column_id "
                    "WHERE ps.name = %1 AND pt.name IN (%2) "
                    "ORDER BY pt.name, f.name, fc.constraint_column_id")
                    .arg(schemaLit, loadedIn),
                task, 8192);
            if (!fkRes) {
                for (const QString& n : loaded)
                    tables.remove(n);
                continue;
            }
            QMap<QPair<QString, QString>, int> fkPos;
            for (const auto& row : fkRes->rows) {
                const QString tbl = row.value(0).toString();
                auto it = tables.find(tbl);
                if (it == tables.end())
                    continue;
                const QString fkName = row.value(1).toString();
                const auto key = qMakePair(tbl, fkName);
                if (!fkPos.contains(key)) {
                    TableObject obj;
                    obj.kind = TableObjectKind::ForeignKey;
                    obj.name = obj.originalName = fkName;
                    obj.referenceSchema = row.value(3).toString();
                    obj.referenceTable = row.value(4).toString();
                    obj.onDelete = row.value(6).toString().replace(QLatin1Char('_'), QLatin1Char(' '));
                    obj.onUpdate = row.value(7).toString().replace(QLatin1Char('_'), QLatin1Char(' '));
                    obj.enabled = !row.value(8).toBool();
                    fkPos.insert(key, int(it->objects.size()));
                    it->objects.append(obj);
                }
                auto& obj = it->objects[fkPos.value(key)];
                obj.columns.append(row.value(2).toString());
                obj.referenceColumns.append(row.value(5).toString());
            }

            // 4. Checks + non-PK indexes
            const auto ckIdxRes = runExtBatch(
                db,
                QStringLiteral(
                    "SELECT t.name, 'C', ck.name, 0, 0, ck.definition, ck.is_disabled, N'', 0, 0, N'' "
                    "FROM sys.check_constraints ck "
                    "JOIN sys.tables t ON t.object_id = ck.parent_object_id "
                    "JOIN sys.schemas s ON s.schema_id = t.schema_id "
                    "WHERE s.name = %1 AND t.name IN (%2) "
                    "UNION ALL "
                    "SELECT t.name, 'I', i.name, i.is_unique, i.is_unique_constraint, "
                    "COALESCE(i.filter_definition, N''), i.is_disabled, i.type_desc, "
                    "ic.is_descending_key, ic.is_included_column, c.name "
                    "FROM sys.indexes i "
                    "JOIN sys.tables t ON t.object_id = i.object_id "
                    "JOIN sys.schemas s ON s.schema_id = t.schema_id "
                    "JOIN sys.index_columns ic ON ic.object_id = i.object_id AND ic.index_id = i.index_id "
                    "JOIN sys.columns c ON c.object_id = ic.object_id AND c.column_id = ic.column_id "
                    "WHERE s.name = %1 AND t.name IN (%2) AND i.name IS NOT NULL AND i.is_primary_key = 0")
                    .arg(schemaLit, loadedIn),
                task, 16384);
            if (!ckIdxRes) {
                for (const QString& n : loaded)
                    tables.remove(n);
                continue;
            }
            QMap<QPair<QString, QString>, int> idxPos;
            for (const auto& row : ckIdxRes->rows) {
                const QString tbl = row.value(0).toString();
                auto it = tables.find(tbl);
                if (it == tables.end())
                    continue;
                if (row.value(1).toString() == QLatin1String("C")) {
                    TableObject obj;
                    obj.kind = TableObjectKind::Check;
                    obj.name = obj.originalName = row.value(2).toString();
                    obj.expression = row.value(5).toString();
                    obj.enabled = !row.value(6).toBool();
                    it->objects.append(obj);
                } else {
                    const QString method = row.value(7).toString();
                    const bool included = row.value(9).toBool();
                    if (included || method.contains(QStringLiteral("COLUMNSTORE"), Qt::CaseInsensitive)) {
                        it->skip = true;
                        continue;
                    }
                    const QString idxName = row.value(2).toString();
                    const auto key = qMakePair(tbl, idxName);
                    if (!idxPos.contains(key)) {
                        TableObject obj;
                        obj.kind = TableObjectKind::Index;
                        obj.name = obj.originalName = idxName;
                        obj.unique = row.value(3).toBool();
                        obj.constraint = row.value(4).toBool();
                        obj.predicate = row.value(5).toString();
                        obj.enabled = !row.value(6).toBool();
                        obj.method = method;
                        idxPos.insert(key, int(it->objects.size()));
                        it->objects.append(obj);
                    }
                    auto& obj = it->objects[idxPos.value(key)];
                    const QString colName = row.value(10).toString();
                    obj.columns.append(colName);
                    if (!obj.expression.isEmpty())
                        obj.expression += QStringLiteral(", ");
                    obj.expression += quoteIdentifier(colName, K::SQLServer) +
                                      (row.value(8).toBool() ? QStringLiteral(" DESC") : QString());
                }
            }
        }

        for (int idx : group.indices) {
            const auto& node = nodes.at(idx);
            const auto it = tables.constFind(node.object);
            if (it == tables.cend() || it->skip || it->columns.isEmpty())
                continue;
            TableDefinition def;
            def.node = node;
            def.comment = it->comment;
            def.primaryKeyName = it->primaryKeyName;
            def.columns = it->columns;
            def.objects = it->objects;
            try {
                out[idx] = composeTableStructureDdl(syntax, def);
            } catch (const std::exception&) {
                continue;
            }
        }
    }
}

void prefetchSqlServerObjectDdl(Database& db,
                                const QVector<CatalogNode>& nodes,
                                const QString& kind,
                                const TaskContext& task,
                                QVector<QString>& out) {
    const auto groups = groupNodesByScope(nodes, false, QStringLiteral("dbo"));
    QString typeFilter;
    if (kind == QLatin1String("view"))
        typeFilter = QStringLiteral("'V'");
    else if (kind == QLatin1String("procedure"))
        typeFilter = QStringLiteral("'P'");
    else if (kind == QLatin1String("function"))
        typeFilter = QStringLiteral("'FN','IF','TF'");
    else if (kind == QLatin1String("trigger"))
        typeFilter.clear();
    else
        return;

    for (const auto& group : groups) {
        const QString schemaLit = extSqlLit(group.schema, K::SQLServer);
        QHash<QString, QString> ddls;
        QSet<QString> ambiguous;
        for (const QStringList& chunk : chunkExtNames(nodes, group.indices)) {
            const QString inList = extInList(chunk, K::SQLServer);
            const QString sql = (kind == QLatin1String("trigger"))
                ? QStringLiteral(
                      "SELECT tr.name, m.definition "
                      "FROM sys.triggers tr "
                      "JOIN sys.tables t ON t.object_id = tr.parent_id "
                      "JOIN sys.schemas s ON s.schema_id = t.schema_id "
                      "JOIN sys.sql_modules m ON m.object_id = tr.object_id "
                      "WHERE s.name = %1 AND tr.name IN (%2)")
                      .arg(schemaLit, inList)
                : QStringLiteral(
                      "SELECT o.name, m.definition "
                      "FROM sys.objects o "
                      "JOIN sys.schemas s ON s.schema_id = o.schema_id "
                      "JOIN sys.sql_modules m ON m.object_id = o.object_id "
                      "WHERE s.name = %1 AND o.type IN (%2) AND o.name IN (%3)")
                      .arg(schemaLit, typeFilter, inList);
            const auto res = runExtBatch(db, sql, task, 2048);
            if (!res)
                continue;
            for (const auto& row : res->rows) {
                const QString name = row.value(0).toString();
                const QString def = row.value(1).toString().trimmed();
                if (name.isEmpty() || def.isEmpty())
                    continue;
                if (ddls.contains(name))
                    ambiguous.insert(name);
                else
                    ddls.insert(name, def);
            }
        }
        for (int idx : group.indices) {
            const QString& name = nodes.at(idx).object;
            if (!ambiguous.contains(name) && ddls.contains(name))
                out[idx] = ddls.value(name);
        }
    }
}

void prefetchClickHouseBatch(Database& db,
                             const ConnectionProfile& profile,
                             const QVector<CatalogNode>& nodes,
                             const QString& kind,
                             std::optional<StatementTemplate> statement,
                             const TaskContext& task,
                             QVector<QString>& out) {
    if (!statement && (kind == QLatin1String("table") || kind == QLatin1String("view"))) {
        const auto groups = groupNodesByScope(nodes, true, profile.database);
        for (const auto& group : groups) {
            const QString dbLit = extSqlLit(group.schema, K::ClickHouse);
            QHash<QString, QString> ddls;
            for (const QStringList& chunk : chunkExtNames(nodes, group.indices)) {
                const auto res = runExtBatch(
                    db,
                    QStringLiteral("SELECT name, create_table_query FROM system.tables "
                                   "WHERE database = %1 AND name IN (%2)")
                        .arg(dbLit, extInList(chunk, K::ClickHouse)),
                    task, 2048);
                if (!res)
                    continue;
                for (const auto& row : res->rows) {
                    const QString name = row.value(0).toString();
                    const QString ddl = row.value(1).toString().trimmed();
                    if (!name.isEmpty() && !ddl.isEmpty())
                        ddls.insert(name, ddl);
                }
            }
            for (int idx : group.indices) {
                const auto it = ddls.constFind(nodes.at(idx).object);
                if (it != ddls.cend())
                    out[idx] = it.value();
            }
        }
        return;
    }

    if (statement && kind == QLatin1String("table")) {
        const auto groups = groupNodesByScope(nodes, true, profile.database);
        for (const auto& group : groups) {
            const QString dbLit = extSqlLit(group.schema, K::ClickHouse);
            QHash<QString, QVector<TableColumn>> colsByTable;
            for (const QStringList& chunk : chunkExtNames(nodes, group.indices)) {
                const auto res = runExtBatch(
                    db,
                    QStringLiteral("SELECT table, name, type, default_kind FROM system.columns "
                                   "WHERE database = %1 AND table IN (%2) ORDER BY table, position")
                        .arg(dbLit, extInList(chunk, K::ClickHouse)),
                    task, 16384);
                if (!res)
                    continue;
                for (const auto& row : res->rows) {
                    const QString tbl = row.value(0).toString();
                    if (tbl.isEmpty())
                        continue;
                    TableColumn col;
                    col.originalName = col.name = row.value(1).toString();
                    col.type = row.value(2).toString();
                    const QString defKind = row.value(3).toString().toUpper();
                    if (defKind == QLatin1String("MATERIALIZED") || defKind == QLatin1String("ALIAS"))
                        col.protectedReason = defKind;
                    colsByTable[tbl].append(col);
                }
            }
            for (int idx : group.indices) {
                const auto& node = nodes.at(idx);
                const auto it = colsByTable.constFind(node.object);
                if (it == colsByTable.cend() || it.value().isEmpty())
                    continue;
                TableDefinition def;
                def.node = node;
                def.columns = it.value();
                out[idx] = tryRenderExtTemplate(profile, def, *statement);
            }
        }
    }
}

void prefetchDuckDbBatch(Database& db,
                         const ConnectionProfile& profile,
                         const QVector<CatalogNode>& nodes,
                         const QString& kind,
                         std::optional<StatementTemplate> statement,
                         const TaskContext& task,
                         QVector<QString>& out) {
    if (kind != QLatin1String("table"))
        return;
    const auto groups = groupNodesByScope(nodes, false, QStringLiteral("main"));
    if (!statement) {
        for (const auto& group : groups) {
            const QString schemaLit = extSqlLit(group.schema, K::DuckDb);
            QHash<QString, QString> ddls;
            for (const QStringList& chunk : chunkExtNames(nodes, group.indices)) {
                const auto res = runExtBatch(
                    db,
                    QStringLiteral("SELECT table_name, sql FROM duckdb_tables() "
                                   "WHERE schema_name = %1 AND table_name IN (%2)")
                        .arg(schemaLit, extInList(chunk, K::DuckDb)),
                    task, 2048);
                if (!res)
                    continue;
                for (const auto& row : res->rows) {
                    const QString name = row.value(0).toString();
                    const QString ddl = row.value(1).toString().trimmed();
                    if (!name.isEmpty() && !ddl.isEmpty())
                        ddls.insert(name, ddl);
                }
            }
            for (int idx : group.indices) {
                const auto it = ddls.constFind(nodes.at(idx).object);
                if (it != ddls.cend())
                    out[idx] = it.value();
            }
        }
        return;
    }

    for (const auto& group : groups) {
        const QString schemaLit = extSqlLit(group.schema, K::DuckDb);
        QHash<QString, QVector<TableColumn>> colsByTable;
        for (const QStringList& chunk : chunkExtNames(nodes, group.indices)) {
            const auto res = runExtBatch(
                db,
                QStringLiteral("SELECT table_name, column_name, data_type, is_nullable, column_default "
                               "FROM duckdb_columns() WHERE schema_name = %1 AND table_name IN (%2) "
                               "ORDER BY table_name, column_index")
                    .arg(schemaLit, extInList(chunk, K::DuckDb)),
                task, 16384);
            if (!res)
                continue;
            for (const auto& row : res->rows) {
                const QString tbl = row.value(0).toString();
                if (tbl.isEmpty())
                    continue;
                TableColumn col;
                col.originalName = col.name = row.value(1).toString();
                col.type = row.value(2).toString();
                col.nullable = row.value(3).toBool();
                col.defaultExpression = row.value(4).toString();
                colsByTable[tbl].append(col);
            }
        }
        for (int idx : group.indices) {
            const auto& node = nodes.at(idx);
            const auto it = colsByTable.constFind(node.object);
            if (it == colsByTable.cend() || it.value().isEmpty())
                continue;
            TableDefinition def;
            def.node = node;
            def.columns = it.value();
            out[idx] = tryRenderExtTemplate(profile, def, *statement);
        }
    }
}

void prefetchOracleFamilyObjectDdl(Database& db,
                                   const ConnectionProfile& profile,
                                   const QVector<CatalogNode>& nodes,
                                   const QString& kind,
                                   const TaskContext& task,
                                   QVector<QString>& out) {
    const K driver = profile.driver;
    const bool isDameng = (driver == K::Dameng);
    if (isDameng && profile.readOnly)
        return;
    const QString prefix = isDameng ? QStringLiteral("SYS.") : QString();
    QString metaType;
    if (kind == QLatin1String("view"))
        metaType = QStringLiteral("VIEW");
    else if (kind == QLatin1String("sequence"))
        metaType = QStringLiteral("SEQUENCE");
    else if (kind == QLatin1String("function"))
        metaType = QStringLiteral("FUNCTION");
    else if (kind == QLatin1String("procedure"))
        metaType = QStringLiteral("PROCEDURE");
    else if (kind == QLatin1String("trigger"))
        metaType = QStringLiteral("TRIGGER");
    else if (kind == QLatin1String("package"))
        metaType = QStringLiteral("PACKAGE");
    else
        return;

    const auto groups = groupNodesByScope(nodes, false);
    for (const auto& group : groups) {
        const QString ownerLit = extSqlLit(group.schema, driver);
        QHash<QString, QString> ddls;
        for (const QStringList& chunk : chunkExtNames(nodes, group.indices)) {
            const QString inList = extInList(chunk, driver);
            QString sql;
            if (kind == QLatin1String("view")) {
                sql = QStringLiteral("SELECT VIEW_NAME, %1DBMS_METADATA.GET_DDL('VIEW', VIEW_NAME, OWNER) "
                                     "FROM %2all_views WHERE OWNER = %3 AND VIEW_NAME IN (%4)")
                          .arg(prefix, prefix, ownerLit, inList);
            } else if (kind == QLatin1String("sequence")) {
                sql = QStringLiteral("SELECT SEQUENCE_NAME, %1DBMS_METADATA.GET_DDL('SEQUENCE', SEQUENCE_NAME, SEQUENCE_OWNER) "
                                     "FROM %2all_sequences WHERE SEQUENCE_OWNER = %3 AND SEQUENCE_NAME IN (%4)")
                          .arg(prefix, prefix, ownerLit, inList);
            } else {
                sql = QStringLiteral("SELECT OBJECT_NAME, %1DBMS_METADATA.GET_DDL('%2', OBJECT_NAME, OWNER) "
                                     "FROM %3all_objects WHERE OWNER = %4 AND OBJECT_TYPE = '%2' AND OBJECT_NAME IN (%5)")
                          .arg(prefix, metaType, prefix, ownerLit, inList);
            }
            const auto res = runExtBatch(db, sql, task, 2048);
            if (!res)
                continue;
            for (const auto& row : res->rows) {
                const QString name = row.value(0).toString();
                const QString ddl = row.value(1).toString().trimmed();
                if (!name.isEmpty() && !ddl.isEmpty())
                    ddls.insert(name, ddl);
            }
        }
        for (int idx : group.indices) {
            const auto it = ddls.constFind(nodes.at(idx).object);
            if (it != ddls.cend())
                out[idx] = it.value();
        }
    }
}

void prefetchPostgresObjectDdl(Database& db,
                               const ConnectionProfile& profile,
                               const QVector<CatalogNode>& nodes,
                               const QString& kind,
                               const TaskContext& task,
                               QVector<QString>& out) {
    const K driver = profile.driver;
    if (kind != QLatin1String("view") && kind != QLatin1String("function") &&
        kind != QLatin1String("procedure") && kind != QLatin1String("trigger")) {
        return;
    }
    const auto groups = groupNodesByScope(nodes, false, QStringLiteral("public"));
    for (const auto& group : groups) {
        const QString schemaLit = extSqlLit(group.schema, driver);
        QHash<QString, QString> ddls;
        QSet<QString> ambiguous;
        for (const QStringList& chunk : chunkExtNames(nodes, group.indices)) {
            const QString inList = extInList(chunk, driver);
            QString sql;
            if (kind == QLatin1String("view")) {
                sql = QStringLiteral(
                          "SELECT c.relname, pg_catalog.pg_get_viewdef(c.oid, true) "
                          "FROM pg_catalog.pg_class c "
                          "JOIN pg_catalog.pg_namespace n ON n.oid = c.relnamespace "
                          "WHERE n.nspname = %1 AND c.relname IN (%2) AND c.relkind = 'v'")
                          .arg(schemaLit, inList);
            } else if (kind == QLatin1String("function") || kind == QLatin1String("procedure")) {
                const QString prokind = (kind == QLatin1String("procedure")) ? QStringLiteral("p") : QStringLiteral("f");
                sql = QStringLiteral(
                          "SELECT p.proname, pg_catalog.pg_get_functiondef(p.oid) "
                          "FROM pg_catalog.pg_proc p "
                          "JOIN pg_catalog.pg_namespace n ON n.oid = p.pronamespace "
                          "WHERE n.nspname = %1 AND p.proname IN (%2) AND p.prokind = '%3'")
                          .arg(schemaLit, inList, prokind);
            } else {
                sql = QStringLiteral(
                          "SELECT t.tgname, pg_catalog.pg_get_triggerdef(t.oid, true) "
                          "FROM pg_catalog.pg_trigger t "
                          "JOIN pg_catalog.pg_class c ON c.oid = t.tgrelid "
                          "JOIN pg_catalog.pg_namespace n ON n.oid = c.relnamespace "
                          "WHERE n.nspname = %1 AND NOT t.tgisinternal AND t.tgname IN (%2)")
                          .arg(schemaLit, inList);
            }
            const auto res = runExtBatch(db, sql, task, 2048);
            if (!res)
                continue;
            for (const auto& row : res->rows) {
                const QString name = row.value(0).toString();
                QString def = row.value(1).toString().trimmed();
                if (name.isEmpty() || def.isEmpty())
                    continue;
                if (kind == QLatin1String("view")) {
                    const QString qual = quoteIdentifier(group.schema, driver) + QLatin1Char('.') +
                                         quoteIdentifier(name, driver);
                    def = QStringLiteral("CREATE OR REPLACE VIEW %1 AS\n%2").arg(qual, def);
                }
                if (ddls.contains(name))
                    ambiguous.insert(name);
                else
                    ddls.insert(name, def);
            }
        }
        for (int idx : group.indices) {
            const QString& name = nodes.at(idx).object;
            if (!ambiguous.contains(name) && ddls.contains(name))
                out[idx] = ddls.value(name);
        }
    }
}

void prefetchMySqlViewDdl(Database& db,
                          const ConnectionProfile& profile,
                          const QVector<CatalogNode>& nodes,
                          const TaskContext& task,
                          QVector<QString>& out) {
    const K driver = profile.driver;
    const auto groups = groupNodesByScope(nodes, true, profile.database);
    for (const auto& group : groups) {
        const QString dbLit = extSqlLit(group.schema, driver);
        QHash<QString, QString> ddls;
        for (const QStringList& chunk : chunkExtNames(nodes, group.indices)) {
            const auto res = runExtBatch(
                db,
                QStringLiteral("SELECT table_name, view_definition FROM information_schema.views "
                               "WHERE table_schema = %1 AND table_name IN (%2)")
                    .arg(dbLit, extInList(chunk, driver)),
                task, 2048);
            if (!res)
                continue;
            for (const auto& row : res->rows) {
                const QString name = row.value(0).toString();
                const QString def = row.value(1).toString().trimmed();
                if (name.isEmpty() || def.isEmpty())
                    continue;
                const QString qual = quoteIdentifier(group.schema, driver) + QLatin1Char('.') +
                                     quoteIdentifier(name, driver);
                ddls.insert(name, QStringLiteral("CREATE OR REPLACE VIEW %1 AS %2").arg(qual, def));
            }
        }
        for (int idx : group.indices) {
            const auto it = ddls.constFind(nodes.at(idx).object);
            if (it != ddls.cend())
                out[idx] = it.value();
        }
    }
}

} // namespace

void tryPrefetchCatalogBatchSqlExt(
    Database& db,
    const ConnectionProfile& profile,
    const QVector<CatalogNode>& nodes,
    const QString& kind,
    std::optional<StatementTemplate> statement,
    const TaskContext& task,
    QVector<QString>& results) {
    const K driver = profile.driver;
    if (driver == K::SQLServer) {
        if (kind == QLatin1String("table")) {
            if (statement)
                prefetchSqlServerTableTemplates(db, profile, nodes, *statement, task, results);
            else
                prefetchSqlServerTableDdl(db, profile, nodes, task, results);
        } else if (!statement) {
            prefetchSqlServerObjectDdl(db, nodes, kind, task, results);
        }
        return;
    }
    if (driver == K::ClickHouse) {
        prefetchClickHouseBatch(db, profile, nodes, kind, statement, task, results);
        return;
    }
    if (driver == K::DuckDb) {
        prefetchDuckDbBatch(db, profile, nodes, kind, statement, task, results);
        return;
    }
    if (!statement && (driver == K::Dameng || usesOracleSql(driver)) && kind != QLatin1String("table")) {
        prefetchOracleFamilyObjectDdl(db, profile, nodes, kind, task, results);
        return;
    }
    if (!statement && usesNativePostgres(driver) && kind != QLatin1String("table")) {
        prefetchPostgresObjectDdl(db, profile, nodes, kind, task, results);
        return;
    }
    if (!statement && isMySqlFamily(driver) && kind == QLatin1String("view")) {
        prefetchMySqlViewDdl(db, profile, nodes, task, results);
    }
}

} // namespace quesail
