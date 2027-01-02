// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "catalog_batch_sql_fast.hpp"
#include "catalog_batch_sql_fast_ext.hpp"

#include "postgres_catalog_version.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/metadata_capabilities.hpp"
#include "quesail/statement_templates.hpp"
#include "quesail/table_ddl_comments.hpp"

#include <QHash>
#include <QSet>
#include <QStringList>
#include <QVersionNumber>
#include <algorithm>
#include <stdexcept>

namespace quesail {
namespace {

using K = DatabaseKind;
constexpr int kBatchChunkSize = 64;

[[noreturn]] void throwCancelled() {
    throw std::runtime_error("已停止");
}

void checkCancelled(const TaskContext& task) {
    if (task.cancel && task.cancel->load())
        throwCancelled();
}

bool isCancelled(const TaskContext& task, const QueryResult& result) {
    return result.cancelled || (task.cancel && task.cancel->load());
}

QString sqlLit(QString value, K driver) {
    if (isMySqlFamily(driver)) {
        return value.isEmpty()
            ? QStringLiteral("''")
            : QStringLiteral("CONVERT(X'") + QString::fromLatin1(value.toUtf8().toHex()) + QStringLiteral("' USING utf8mb4)");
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

QString sqlInList(const QStringList& names, K driver) {
    QStringList items;
    items.reserve(names.size());
    for (const QString& name : names)
        items.append(sqlLit(name, driver));
    return items.join(QStringLiteral(", "));
}

std::optional<QueryResult> executeBatchQuery(Database& db,
                                             const QString& sql,
                                             const TaskContext& task,
                                             int maxRows = 16384) {
    checkCancelled(task);
    QueryLimits limits = QueryLimits::forMetadata(maxRows, 32 * 1024 * 1024);
    QueryResult result;
    try {
        result = db.execute(sql, limits, task.cancel);
    } catch (const std::exception&) {
        checkCancelled(task);
        return std::nullopt;
    }
    if (isCancelled(task, result))
        throwCancelled();
    if (!result.error.isEmpty() || result.truncated || result.cellTruncated)
        return std::nullopt;
    return result;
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

QString tryRenderTemplate(const ConnectionProfile& profile,
                          const TableDefinition& def,
                          StatementTemplate kind) {
    if (def.columns.isEmpty())
        return {};
    try {
        return statementTemplate(profile, def, kind).trimmed();
    } catch (const std::exception&) {
        return {};
    }
}

struct SchemaGroup {
    QString schema;
    QVector<int> nodeIndices;
};

QVector<SchemaGroup> groupBySchema(const QVector<CatalogNode>& nodes, bool useDatabaseAsSchema) {
    QVector<SchemaGroup> groups;
    QHash<QString, int> groupPos;
    for (int i = 0; i < int(nodes.size()); ++i) {
        const auto& node = nodes.at(i);
        if (node.object.isEmpty())
            continue;
        const QString key = useDatabaseAsSchema
            ? (node.database.isEmpty() ? node.schema : node.database)
            : node.schema;
        if (key.isEmpty())
            continue;
        const auto it = groupPos.constFind(key);
        if (it == groupPos.cend()) {
            groupPos.insert(key, int(groups.size()));
            SchemaGroup g;
            g.schema = key;
            g.nodeIndices.append(i);
            groups.append(g);
        } else {
            groups[it.value()].nodeIndices.append(i);
        }
    }
    return groups;
}

QVector<QStringList> chunkUniqueNames(const QVector<CatalogNode>& nodes,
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
    for (int offset = 0; offset < int(unique.size()); offset += kBatchChunkSize) {
        QStringList chunk;
        const int end = std::min(offset + kBatchChunkSize, int(unique.size()));
        chunk.reserve(end - offset);
        for (int j = offset; j < end; ++j)
            chunk.append(unique.at(j));
        chunks.append(chunk);
    }
    return chunks;
}

bool supportsPgFastDdl(K kind) {
    switch (kind) {
    case K::PostgreSQL:
    case K::CustomPostgres:
    case K::PolarDbPostgres:
    case K::IvorySql:
    case K::HighGo:
    case K::Vastbase:
    case K::GBase8c:
        return true;
    default:
        return false;
    }
}

QString formatOracleColumnType(const QVector<QVariant>& row) {
    QString type = row.value(2).toString();
    if (type == QLatin1String("NUMBER") && !row.value(5).isNull() && row.value(5).isValid()) {
        type += QLatin1Char('(') + row.value(5).toString() + QLatin1Char(',') +
                QString::number(row.value(6).toInt()) + QLatin1Char(')');
    } else if (type == QLatin1String("VARCHAR2") || type == QLatin1String("CHAR") ||
               type == QLatin1String("NVARCHAR2") || type == QLatin1String("NCHAR")) {
        const QString suffix = (type == QLatin1String("VARCHAR2") || type == QLatin1String("CHAR"))
            ? (row.value(8).toString() == QLatin1String("C") ? QStringLiteral(" CHAR") : QStringLiteral(" BYTE"))
            : QString();
        type += QLatin1Char('(') + row.value(7).toString() + suffix + QLatin1Char(')');
    }
    return type;
}

void prefetchDamengTableDdl(Database& db,
                            const ConnectionProfile& profile,
                            const QVector<CatalogNode>& nodes,
                            const TaskContext& task,
                            QVector<QString>& out) {
    if (profile.readOnly)
        return;
    const auto groups = groupBySchema(nodes, false);
    for (const auto& group : groups) {
        const QString ownerLit = sqlLit(group.schema, K::Dameng);
        const auto chunks = chunkUniqueNames(nodes, group.nodeIndices);
        QHash<QString, QString> tableDdl;
        QHash<QString, QString> tableComments;
        QHash<QString, QVector<QPair<QString, QString>>> colComments;

        for (const QStringList& chunk : chunks) {
            const QString inList = sqlInList(chunk, K::Dameng);
            const auto ddlRes = executeBatchQuery(
                db,
                QStringLiteral("SELECT TABLE_NAME, SYS.DBMS_METADATA.GET_DDL('TABLE', TABLE_NAME, OWNER) "
                               "FROM SYS.ALL_TABLES WHERE OWNER = %1 AND TABLE_NAME IN (%2)")
                    .arg(ownerLit, inList),
                task, 512);
            if (!ddlRes)
                continue;
            QStringList loadedNames;
            for (const auto& row : ddlRes->rows) {
                const QString name = row.value(0).toString();
                const QString ddl = row.value(1).toString().trimmed();
                if (!name.isEmpty() && !ddl.isEmpty()) {
                    tableDdl.insert(name, ddl);
                    loadedNames.append(name);
                }
            }
            if (loadedNames.isEmpty())
                continue;
            const QString loadedIn = sqlInList(loadedNames, K::Dameng);

            const auto tabComRes = executeBatchQuery(
                db,
                QStringLiteral("SELECT TABLE_NAME, COMMENTS FROM SYS.ALL_TAB_COMMENTS "
                               "WHERE OWNER = %1 AND TABLE_NAME IN (%2)")
                    .arg(ownerLit, loadedIn),
                task, 2048);
            if (tabComRes) {
                for (const auto& row : tabComRes->rows) {
                    const QString name = row.value(0).toString();
                    const QString comment = row.value(1).toString();
                    if (!name.isEmpty() && !comment.isEmpty())
                        tableComments.insert(name, comment);
                }
            }

            auto colComRes = executeBatchQuery(
                db,
                QStringLiteral("SELECT TVNAME, COLNAME, COMMENT$ FROM SYS.VSYSCOLUMNCOMMENTS "
                               "WHERE SCHNAME = %1 AND TVNAME IN (%2)")
                    .arg(ownerLit, loadedIn),
                task, 16384);
            if (!colComRes) {
                colComRes = executeBatchQuery(
                    db,
                    QStringLiteral("SELECT TABLE_NAME, COLUMN_NAME, COMMENTS FROM SYS.ALL_COL_COMMENTS "
                                   "WHERE OWNER = %1 AND TABLE_NAME IN (%2)")
                        .arg(ownerLit, loadedIn),
                    task, 16384);
            }
            if (colComRes) {
                for (const auto& row : colComRes->rows) {
                    const QString tbl = row.value(0).toString();
                    const QString col = row.value(1).toString();
                    const QString comment = row.value(2).toString();
                    if (!tbl.isEmpty() && !col.isEmpty() && !comment.isEmpty())
                        colComments[tbl].append(qMakePair(col, comment));
                }
            }
        }

        for (int idx : group.nodeIndices) {
            const auto& node = nodes.at(idx);
            const auto it = tableDdl.constFind(node.object);
            if (it == tableDdl.cend())
                continue;
            TableDefinition def;
            def.node = node;
            def.comment = tableComments.value(node.object);
            const auto ccIt = colComments.constFind(node.object);
            if (ccIt != colComments.cend()) {
                def.columns.reserve(ccIt.value().size());
                for (const auto& pair : ccIt.value()) {
                    TableColumn col;
                    col.name = pair.first;
                    col.originalName = pair.first;
                    col.comment = pair.second;
                    def.columns.append(col);
                }
            }
            out[idx] = appendMissingTableCommentDdl(it.value(), profile, def);
        }
    }
}

void prefetchDamengTableTemplates(Database& db,
                                  const ConnectionProfile& profile,
                                  const QVector<CatalogNode>& nodes,
                                  StatementTemplate statement,
                                  const TaskContext& task,
                                  QVector<QString>& out) {
    const auto groups = groupBySchema(nodes, false);
    for (const auto& group : groups) {
        const QString ownerLit = sqlLit(group.schema, K::Dameng);
        const auto chunks = chunkUniqueNames(nodes, group.nodeIndices);
        QHash<QString, QVector<TableColumn>> columnsByTable;
        QHash<QString, QSet<QString>> identityByTable;

        for (const QStringList& chunk : chunks) {
            const QString inList = sqlInList(chunk, K::Dameng);
            const auto colRes = executeBatchQuery(
                db,
                QStringLiteral(
                    "SELECT c.TABLE_NAME, c.COLUMN_NAME, c.DATA_TYPE, c.NULLABLE, c.DATA_DEFAULT, "
                    "c.DATA_PRECISION, c.DATA_SCALE, c.CHAR_LENGTH, c.CHAR_USED, COALESCE(pk.POSITION, 0) "
                    "FROM SYS.ALL_TAB_COLUMNS c "
                    "LEFT JOIN ("
                    "  SELECT cc.OWNER, cc.TABLE_NAME, cc.COLUMN_NAME, cc.POSITION "
                    "  FROM SYS.ALL_CONS_COLUMNS cc "
                    "  JOIN SYS.ALL_CONSTRAINTS ac ON ac.OWNER = cc.OWNER AND ac.CONSTRAINT_NAME = cc.CONSTRAINT_NAME "
                    "  WHERE ac.CONSTRAINT_TYPE = 'P'"
                    ") pk ON pk.OWNER = c.OWNER AND pk.TABLE_NAME = c.TABLE_NAME AND pk.COLUMN_NAME = c.COLUMN_NAME "
                    "WHERE c.OWNER = %1 AND c.TABLE_NAME IN (%2) "
                    "ORDER BY c.TABLE_NAME, c.COLUMN_ID")
                    .arg(ownerLit, inList),
                task, 16384);
            if (!colRes)
                continue;
            for (const auto& row : colRes->rows) {
                const QString tbl = row.value(0).toString();
                if (tbl.isEmpty())
                    continue;
                TableColumn col;
                col.originalName = col.name = row.value(1).toString();
                col.type = formatOracleColumnType(row);
                col.nullable = row.value(3).toString() == QLatin1String("Y");
                col.defaultExpression = row.value(4).toString().trimmed();
                col.primaryKey = row.value(9).toInt();
                columnsByTable[tbl].append(col);
            }

            if (statement != StatementTemplate::Select) {
                const auto idRes = executeBatchQuery(
                    db,
                    QStringLiteral(
                        "SELECT t.NAME, c.NAME "
                        "FROM SYS.SYSCOLUMNS c "
                        "JOIN SYS.SYSOBJECTS t ON t.ID = c.ID "
                        "JOIN SYS.SYSOBJECTS s ON s.ID = t.SCHID "
                        "WHERE s.TYPE$ = 'SCH' AND s.NAME = %1 "
                        "AND t.TYPE$ = 'SCHOBJ' AND t.SUBTYPE$ = 'UTAB' AND t.NAME IN (%2) "
                        "AND BITAND(c.INFO2, 1) = 1")
                        .arg(ownerLit, inList),
                    task, 4096);
                if (idRes) {
                    for (const auto& row : idRes->rows) {
                        const QString tbl = row.value(0).toString();
                        const QString col = row.value(1).toString();
                        if (!tbl.isEmpty() && !col.isEmpty())
                            identityByTable[tbl].insert(col);
                    }
                }
            }
        }

        for (int idx : group.nodeIndices) {
            const auto& node = nodes.at(idx);
            const auto it = columnsByTable.constFind(node.object);
            if (it == columnsByTable.cend() || it.value().isEmpty())
                continue;
            TableDefinition def;
            def.node = node;
            def.columns = it.value();
            const auto idIt = identityByTable.constFind(node.object);
            if (idIt != identityByTable.cend()) {
                for (auto& col : def.columns) {
                    if (idIt.value().contains(col.name))
                        col.autoIncrement = true;
                }
            }
            out[idx] = tryRenderTemplate(profile, def, statement);
        }
    }
}

void prefetchDamengObjectDdl(Database& db,
                             const ConnectionProfile& profile,
                             const QVector<CatalogNode>& nodes,
                             const QString& kind,
                             const TaskContext& task,
                             QVector<QString>& out) {
    if (profile.readOnly)
        return;
    const bool isView = (kind == QLatin1String("view"));
    const QString ddlType = isView ? QStringLiteral("VIEW") : QStringLiteral("SEQUENCE");
    const QString catalogTable = isView ? QStringLiteral("SYS.ALL_VIEWS") : QStringLiteral("SYS.ALL_SEQUENCES");
    const QString ownerCol = isView ? QStringLiteral("OWNER") : QStringLiteral("SEQUENCE_OWNER");
    const QString nameCol = isView ? QStringLiteral("VIEW_NAME") : QStringLiteral("SEQUENCE_NAME");

    const auto groups = groupBySchema(nodes, false);
    for (const auto& group : groups) {
        const QString ownerLit = sqlLit(group.schema, K::Dameng);
        const auto chunks = chunkUniqueNames(nodes, group.nodeIndices);
        QHash<QString, QString> ddls;
        for (const QStringList& chunk : chunks) {
            const auto res = executeBatchQuery(
                db,
                QStringLiteral("SELECT %1, SYS.DBMS_METADATA.GET_DDL('%2', %1, %3) "
                               "FROM %4 WHERE %3 = %5 AND %1 IN (%6)")
                    .arg(nameCol, ddlType, ownerCol, catalogTable, ownerLit, sqlInList(chunk, K::Dameng)),
                task, 512);
            if (!res)
                continue;
            for (const auto& row : res->rows) {
                const QString name = row.value(0).toString();
                const QString ddl = row.value(1).toString().trimmed();
                if (!name.isEmpty() && !ddl.isEmpty())
                    ddls.insert(name, ddl);
            }
        }
        for (int idx : group.nodeIndices) {
            const auto it = ddls.constFind(nodes.at(idx).object);
            if (it != ddls.cend())
                out[idx] = it.value();
        }
    }
}

void prefetchOracleTableDdl(Database& db,
                            const ConnectionProfile& profile,
                            const QVector<CatalogNode>& nodes,
                            const TaskContext& task,
                            QVector<QString>& out) {
    const K kind = profile.driver;
    const auto groups = groupBySchema(nodes, false);
    for (const auto& group : groups) {
        const QString ownerLit = sqlLit(group.schema, kind);
        const auto chunks = chunkUniqueNames(nodes, group.nodeIndices);
        QHash<QString, QString> tableDdl;
        QHash<QString, QStringList> indexDdls;
        QHash<QString, QString> tableComments;
        QHash<QString, QVector<QPair<QString, QString>>> colComments;

        for (const QStringList& chunk : chunks) {
            const QString inList = sqlInList(chunk, kind);
            const auto ddlRes = executeBatchQuery(
                db,
                QStringLiteral("SELECT TABLE_NAME, DBMS_METADATA.GET_DDL('TABLE', TABLE_NAME, OWNER) "
                               "FROM all_tables WHERE owner = %1 AND table_name IN (%2)")
                    .arg(ownerLit, inList),
                task, 512);
            if (!ddlRes)
                continue;
            QStringList loadedNames;
            for (const auto& row : ddlRes->rows) {
                const QString name = row.value(0).toString();
                const QString ddl = row.value(1).toString().trimmed();
                if (!name.isEmpty() && !ddl.isEmpty()) {
                    tableDdl.insert(name, ddl);
                    loadedNames.append(name);
                }
            }
            if (loadedNames.isEmpty())
                continue;
            const QString loadedIn = sqlInList(loadedNames, kind);

            const auto idxRes = executeBatchQuery(
                db,
                QStringLiteral(
                    "SELECT i.table_name, DBMS_METADATA.GET_DDL('INDEX', i.index_name, i.owner) "
                    "FROM all_indexes i "
                    "WHERE i.table_owner = %1 AND i.table_name IN (%2) AND i.index_type <> 'LOB' "
                    "AND NOT EXISTS ("
                    "  SELECT 1 FROM all_constraints c "
                    "  WHERE c.index_owner = i.owner AND c.index_name = i.index_name "
                    "  AND c.constraint_type IN ('P', 'U')"
                    ") ORDER BY i.table_name, i.owner, i.index_name")
                    .arg(ownerLit, loadedIn),
                task, 4096);
            if (idxRes) {
                for (const auto& row : idxRes->rows) {
                    const QString tbl = row.value(0).toString();
                    const QString ddl = row.value(1).toString().trimmed();
                    if (!tbl.isEmpty() && !ddl.isEmpty())
                        indexDdls[tbl].append(ddl);
                }
            }

            const auto tabComRes = executeBatchQuery(
                db,
                QStringLiteral("SELECT table_name, comments FROM all_tab_comments "
                               "WHERE owner = %1 AND table_name IN (%2)")
                    .arg(ownerLit, loadedIn),
                task, 2048);
            if (tabComRes) {
                for (const auto& row : tabComRes->rows) {
                    const QString name = row.value(0).toString();
                    const QString comment = row.value(1).toString();
                    if (!name.isEmpty() && !comment.isEmpty())
                        tableComments.insert(name, comment);
                }
            }

            const auto colComRes = executeBatchQuery(
                db,
                QStringLiteral("SELECT table_name, column_name, comments FROM all_col_comments "
                               "WHERE owner = %1 AND table_name IN (%2) AND comments IS NOT NULL "
                               "ORDER BY table_name, column_name")
                    .arg(ownerLit, loadedIn),
                task, 16384);
            if (colComRes) {
                for (const auto& row : colComRes->rows) {
                    const QString tbl = row.value(0).toString();
                    const QString col = row.value(1).toString();
                    const QString comment = row.value(2).toString();
                    if (!tbl.isEmpty() && !col.isEmpty() && !comment.isEmpty())
                        colComments[tbl].append(qMakePair(col, comment));
                }
            }
        }

        for (int idx : group.nodeIndices) {
            const auto& node = nodes.at(idx);
            const auto it = tableDdl.constFind(node.object);
            if (it == tableDdl.cend())
                continue;
            QStringList parts;
            parts.append(ensureSingleSemicolon(it.value()));
            const auto idxIt = indexDdls.constFind(node.object);
            if (idxIt != indexDdls.cend()) {
                for (const QString& idxDdl : idxIt.value()) {
                    const QString clean = ensureSingleSemicolon(idxDdl);
                    if (!clean.isEmpty())
                        parts.append(clean);
                }
            }
            TableDefinition def;
            def.node = node;
            def.comment = tableComments.value(node.object);
            const auto ccIt = colComments.constFind(node.object);
            if (ccIt != colComments.cend()) {
                def.columns.reserve(ccIt.value().size());
                for (const auto& pair : ccIt.value()) {
                    TableColumn col;
                    col.name = pair.first;
                    col.originalName = pair.first;
                    col.comment = pair.second;
                    def.columns.append(col);
                }
            }
            out[idx] = appendMissingTableCommentDdl(parts.join(QStringLiteral("\n\n")), profile, def);
        }
    }
}

void prefetchOracleTableTemplates(Database& db,
                                  const ConnectionProfile& profile,
                                  const QVector<CatalogNode>& nodes,
                                  StatementTemplate statement,
                                  const TaskContext& task,
                                  QVector<QString>& out) {
    const K kind = profile.driver;
    const auto groups = groupBySchema(nodes, false);
    for (const auto& group : groups) {
        const QString ownerLit = sqlLit(group.schema, kind);
        const auto chunks = chunkUniqueNames(nodes, group.nodeIndices);
        QHash<QString, QVector<TableColumn>> columnsByTable;

        for (const QStringList& chunk : chunks) {
            const auto colRes = executeBatchQuery(
                db,
                QStringLiteral(
                    "SELECT c.table_name, c.column_name, c.data_type, c.nullable, c.data_default, "
                    "c.data_precision, c.data_scale, c.char_length, c.char_used, "
                    "COALESCE(pk.position, 0), c.virtual_column "
                    "FROM all_tab_cols c "
                    "LEFT JOIN ("
                    "  SELECT cc.owner, cc.table_name, cc.column_name, cc.position "
                    "  FROM all_cons_columns cc "
                    "  JOIN all_constraints ac ON ac.owner = cc.owner AND ac.constraint_name = cc.constraint_name "
                    "  WHERE ac.constraint_type = 'P'"
                    ") pk ON pk.owner = c.owner AND pk.table_name = c.table_name AND pk.column_name = c.column_name "
                    "WHERE c.owner = %1 AND c.table_name IN (%2) AND c.hidden_column = 'NO' "
                    "ORDER BY c.table_name, c.column_id")
                    .arg(ownerLit, sqlInList(chunk, kind)),
                task, 16384);
            if (!colRes)
                continue;
            for (const auto& row : colRes->rows) {
                const QString tbl = row.value(0).toString();
                if (tbl.isEmpty())
                    continue;
                TableColumn col;
                col.originalName = col.name = row.value(1).toString();
                col.type = formatOracleColumnType(row);
                col.nullable = row.value(3).toString() == QLatin1String("Y");
                col.defaultExpression = row.value(4).toString().trimmed();
                col.primaryKey = row.value(9).toInt();
                if (row.value(10).toString() == QLatin1String("YES") ||
                    col.defaultExpression.contains(QStringLiteral("NEXTVAL"), Qt::CaseInsensitive)) {
                    col.protectedReason = QStringLiteral("标识 / 生成字段请使用 SQL 修改");
                }
                columnsByTable[tbl].append(col);
            }
        }

        for (int idx : group.nodeIndices) {
            const auto& node = nodes.at(idx);
            const auto it = columnsByTable.constFind(node.object);
            if (it == columnsByTable.cend() || it.value().isEmpty())
                continue;
            TableDefinition def;
            def.node = node;
            def.columns = it.value();
            out[idx] = tryRenderTemplate(profile, def, statement);
        }
    }
}

void prefetchMySqlTableDdl(Database& db,
                           const ConnectionProfile& profile,
                           const QVector<CatalogNode>& nodes,
                           const TaskContext& task,
                           QVector<QString>& out) {
    for (int i = 0; i < int(nodes.size()); ++i) {
        checkCancelled(task);
        const auto& node = nodes.at(i);
        if (node.object.isEmpty())
            continue;
        const QString qualified = tableQualifiedName(profile, node);
        const auto res = executeBatchQuery(db, QStringLiteral("SHOW CREATE TABLE ") + qualified, task, 4);
        if (!res || res->rows.isEmpty() || res->rows.front().size() < 2)
            continue;
        const QString ddl = res->rows.front().value(1).toString().trimmed();
        if (!ddl.isEmpty())
            out[i] = ddl;
    }
}

void prefetchMySqlTableTemplates(Database& db,
                                 const ConnectionProfile& profile,
                                 const QVector<CatalogNode>& nodes,
                                 StatementTemplate statement,
                                 const TaskContext& task,
                                 QVector<QString>& out) {
    const K kind = profile.driver;
    const auto groups = groupBySchema(nodes, true);
    for (const auto& group : groups) {
        const QString schemaLit = sqlLit(group.schema, kind);
        const auto chunks = chunkUniqueNames(nodes, group.nodeIndices);
        QHash<QString, QVector<TableColumn>> columnsByTable;
        QHash<QString, int> pkOrdinal;

        for (const QStringList& chunk : chunks) {
            const auto colRes = executeBatchQuery(
                db,
                QStringLiteral(
                    "SELECT table_name, column_name, column_type, is_nullable, column_default, "
                    "column_key, extra, collation_name, column_comment, generation_expression "
                    "FROM information_schema.columns "
                    "WHERE table_schema = %1 AND table_name IN (%2) "
                    "ORDER BY table_name, ordinal_position")
                    .arg(schemaLit, sqlInList(chunk, kind)),
                task, 16384);
            if (!colRes)
                continue;
            for (const auto& row : colRes->rows) {
                const QString tbl = row.value(0).toString();
                if (tbl.isEmpty())
                    continue;
                TableColumn col;
                col.originalName = col.name = row.value(1).toString();
                col.type = row.value(2).toString();
                col.nullable = row.value(3).toString() == QLatin1String("YES");
                if (row.value(5).toString() == QLatin1String("PRI"))
                    col.primaryKey = ++pkOrdinal[tbl];
                const QString extra = row.value(6).toString();
                col.collation = row.value(7).toString();
                col.comment = row.value(8).toString();
                col.autoIncrement = extra.contains(QStringLiteral("auto_increment"), Qt::CaseInsensitive);
                if (extra.contains(QStringLiteral("GENERATED"), Qt::CaseInsensitive)) {
                    col.generatedExpression = row.value(9).toString();
                    col.generation = extra.contains(QStringLiteral("STORED"), Qt::CaseInsensitive)
                        ? QStringLiteral("STORED")
                        : QStringLiteral("VIRTUAL");
                    if (col.generatedExpression.isEmpty())
                        col.protectedReason = QStringLiteral("生成字段定义不可见");
                }
                columnsByTable[tbl].append(col);
            }
        }

        for (int idx : group.nodeIndices) {
            const auto& node = nodes.at(idx);
            const auto it = columnsByTable.constFind(node.object);
            if (it == columnsByTable.cend() || it.value().isEmpty())
                continue;
            TableDefinition def;
            def.node = node;
            def.columns = it.value();
            out[idx] = tryRenderTemplate(profile, def, statement);
        }
    }
}

void prefetchPostgresTableTemplates(Database& db,
                                    const ConnectionProfile& profile,
                                    const QVector<CatalogNode>& nodes,
                                    StatementTemplate statement,
                                    const TaskContext& task,
                                    QVector<QString>& out) {
    const K kind = profile.driver;
    const auto pgCaps = resolveMetadataCapabilities(kind, db.serverVersion());
    const QVersionNumber pgVersion = (kind == K::PostgreSQL)
        ? design::postgresCatalogVersion(db.serverVersion())
        : QVersionNumber{};
    const bool oldIdentity = pgCaps.version.valid && pgCaps.version.below(10) && kind == K::PostgreSQL;
    const bool oldGenerated = pgCaps.version.valid && !pgCaps.supports(MetadataFeature::PgGeneratedColumns) && kind == K::PostgreSQL;
    const QString identityExpr = oldIdentity
        ? QStringLiteral("''")
        : (kind == K::HighGo || usesGaussWireCatalog(kind))
            ? QStringLiteral("COALESCE(pg_catalog.to_jsonb(a)->>'attidentity','')")
            : QStringLiteral("a.attidentity::text");
    const QString generatedExpr = oldGenerated
        ? QStringLiteral("''")
        : (kind == K::HighGo || kind == K::PolarDbPostgres || kind == K::YugabyteDb ||
           kind == K::OpenTenBase || usesGaussWireCatalog(kind))
            ? QStringLiteral("COALESCE(pg_catalog.to_jsonb(a)->>'attgenerated','')")
            : QStringLiteral("a.attgenerated::text");
    const QString keyOrdinalExpr = design::postgresKeyOrdinal(pgVersion);

    const auto groups = groupBySchema(nodes, false);
    for (const auto& group : groups) {
        const QString schemaLit = sqlLit(group.schema, kind);
        const auto chunks = chunkUniqueNames(nodes, group.nodeIndices);
        QHash<QString, QVector<TableColumn>> columnsByTable;

        for (const QStringList& chunk : chunks) {
            const auto colRes = executeBatchQuery(
                db,
                QStringLiteral(
                    "SELECT t.relname, a.attname, format_type(a.atttypid, a.atttypmod), a.attnotnull::int, "
                    "pg_get_expr(d.adbin, d.adrelid), %1, %2, %3 "
                    "FROM pg_catalog.pg_attribute a "
                    "JOIN pg_catalog.pg_class t ON t.oid = a.attrelid "
                    "JOIN pg_catalog.pg_namespace s ON s.oid = t.relnamespace "
                    "LEFT JOIN pg_catalog.pg_attrdef d ON d.adrelid = t.oid AND d.adnum = a.attnum "
                    "LEFT JOIN pg_catalog.pg_index i ON i.indrelid = t.oid AND i.indisprimary "
                    "WHERE s.nspname = %4 AND t.relname IN (%5) AND a.attnum > 0 AND NOT a.attisdropped "
                    "ORDER BY t.relname, a.attnum")
                    .arg(keyOrdinalExpr, identityExpr, generatedExpr, schemaLit, sqlInList(chunk, kind)),
                task, 16384);
            if (!colRes)
                continue;
            for (const auto& row : colRes->rows) {
                const QString tbl = row.value(0).toString();
                if (tbl.isEmpty())
                    continue;
                TableColumn col;
                col.originalName = col.name = row.value(1).toString();
                col.type = row.value(2).toString();
                col.nullable = !row.value(3).toBool();
                col.defaultExpression = row.value(4).toString();
                col.primaryKey = row.value(5).toInt();
                const QString identity = row.value(6).toString();
                if (!identity.isEmpty()) {
                    col.autoIncrement = true;
                    col.generation = (identity == QLatin1String("a")) ? QStringLiteral("ALWAYS") : QStringLiteral("BY DEFAULT");
                }
                if (!row.value(7).toString().isEmpty()) {
                    col.generatedExpression = col.defaultExpression;
                    col.defaultExpression.clear();
                    col.generation = QStringLiteral("STORED");
                }
                columnsByTable[tbl].append(col);
            }
        }

        for (int idx : group.nodeIndices) {
            const auto& node = nodes.at(idx);
            const auto it = columnsByTable.constFind(node.object);
            if (it == columnsByTable.cend() || it.value().isEmpty())
                continue;
            TableDefinition def;
            def.node = node;
            def.columns = it.value();
            out[idx] = tryRenderTemplate(profile, def, statement);
        }
    }
}

void prefetchPostgresTableDdl(Database& db,
                              const ConnectionProfile& profile,
                              const QVector<CatalogNode>& nodes,
                              const TaskContext& task,
                              QVector<QString>& out) {
    const K kind = profile.driver;
    if (!supportsPgFastDdl(kind))
        return;

    const auto pgCaps = resolveMetadataCapabilities(kind, db.serverVersion());
    const QVersionNumber pgVersion = (kind == K::PostgreSQL)
        ? design::postgresCatalogVersion(db.serverVersion())
        : QVersionNumber{};
    const bool oldIdentity = pgCaps.version.valid && pgCaps.version.below(10) && kind == K::PostgreSQL;
    const bool oldGenerated = pgCaps.version.valid && !pgCaps.supports(MetadataFeature::PgGeneratedColumns) && kind == K::PostgreSQL;
    const QString identityExpr = oldIdentity
        ? QStringLiteral("''")
        : (kind == K::HighGo || usesGaussWireCatalog(kind))
            ? QStringLiteral("COALESCE(pg_catalog.to_jsonb(a)->>'attidentity','')")
            : QStringLiteral("a.attidentity::text");
    const QString generatedExpr = oldGenerated
        ? QStringLiteral("''")
        : (kind == K::HighGo || kind == K::PolarDbPostgres || kind == K::YugabyteDb ||
           kind == K::OpenTenBase || usesGaussWireCatalog(kind))
            ? QStringLiteral("COALESCE(pg_catalog.to_jsonb(a)->>'attgenerated','')")
            : QStringLiteral("a.attgenerated::text");
    const QString keyOrdinalExpr = design::postgresKeyOrdinal(pgVersion);

    const auto groups = groupBySchema(nodes, false);
    for (const auto& group : groups) {
        const QString schemaLit = sqlLit(group.schema, kind);
        const auto chunks = chunkUniqueNames(nodes, group.nodeIndices);

        struct PgTableMeta {
            QString comment;
            QString tablespace;
            QString relkind;
            QString primaryKeyName;
            QVector<TableColumn> columns;
            QStringList constraintStatements;
            QStringList indexStatements;
        };
        QHash<QString, PgTableMeta> tables;

        for (const QStringList& chunk : chunks) {
            const QString inList = sqlInList(chunk, kind);
            const auto tblRes = executeBatchQuery(
                db,
                QStringLiteral(
                    "SELECT c.relname, COALESCE(d.description, ''), COALESCE(ts.spcname, ''), c.relkind::text "
                    "FROM pg_catalog.pg_class c "
                    "JOIN pg_catalog.pg_namespace n ON n.oid = c.relnamespace "
                    "LEFT JOIN pg_catalog.pg_description d ON d.objoid = c.oid "
                    "  AND d.classoid = 'pg_catalog.pg_class'::regclass AND d.objsubid = 0 "
                    "LEFT JOIN pg_catalog.pg_tablespace ts ON ts.oid = c.reltablespace "
                    "WHERE n.nspname = %1 AND c.relname IN (%2) AND c.relkind IN ('r', 'p')")
                    .arg(schemaLit, inList),
                task, 512);
            if (!tblRes)
                continue;

            QStringList eligibleNames;
            for (const auto& row : tblRes->rows) {
                const QString name = row.value(0).toString();
                const QString relkind = row.value(3).toString();
                if (name.isEmpty() || relkind != QLatin1String("r"))
                    continue; // Skip partitioned tables (relkind='p') so fallback emits full partition DDL.
                PgTableMeta meta;
                meta.comment = row.value(1).toString();
                meta.tablespace = row.value(2).toString();
                meta.relkind = relkind;
                tables.insert(name, meta);
                eligibleNames.append(name);
            }
            if (eligibleNames.isEmpty())
                continue;
            const QString eligibleIn = sqlInList(eligibleNames, kind);

            const auto colRes = executeBatchQuery(
                db,
                QStringLiteral(
                    "SELECT t.relname, a.attname, format_type(a.atttypid, a.atttypmod), a.attnotnull::int, "
                    "pg_get_expr(d.adbin, d.adrelid), %1, %2, %3, COALESCE(cd.description, '') "
                    "FROM pg_catalog.pg_attribute a "
                    "JOIN pg_catalog.pg_class t ON t.oid = a.attrelid "
                    "JOIN pg_catalog.pg_namespace s ON s.oid = t.relnamespace "
                    "LEFT JOIN pg_catalog.pg_attrdef d ON d.adrelid = t.oid AND d.adnum = a.attnum "
                    "LEFT JOIN pg_catalog.pg_index i ON i.indrelid = t.oid AND i.indisprimary "
                    "LEFT JOIN pg_catalog.pg_description cd ON cd.objoid = a.attrelid "
                    "  AND cd.classoid = 'pg_catalog.pg_class'::regclass AND cd.objsubid = a.attnum "
                    "WHERE s.nspname = %4 AND t.relname IN (%5) AND a.attnum > 0 AND NOT a.attisdropped "
                    "ORDER BY t.relname, a.attnum")
                    .arg(keyOrdinalExpr, identityExpr, generatedExpr, schemaLit, eligibleIn),
                task, 16384);
            if (!colRes) {
                for (const QString& name : eligibleNames)
                    tables.remove(name);
                continue;
            }
            for (const auto& row : colRes->rows) {
                const QString tbl = row.value(0).toString();
                auto it = tables.find(tbl);
                if (it == tables.end())
                    continue;
                TableColumn col;
                col.originalName = col.name = row.value(1).toString();
                col.type = row.value(2).toString();
                col.nullable = !row.value(3).toBool();
                col.defaultExpression = row.value(4).toString();
                col.primaryKey = row.value(5).toInt();
                const QString identity = row.value(6).toString();
                if (!identity.isEmpty()) {
                    col.autoIncrement = true;
                    col.generation = (identity == QLatin1String("a")) ? QStringLiteral("ALWAYS") : QStringLiteral("BY DEFAULT");
                }
                if (!row.value(7).toString().isEmpty()) {
                    col.generatedExpression = col.defaultExpression;
                    col.defaultExpression.clear();
                    col.generation = QStringLiteral("STORED");
                }
                col.comment = row.value(8).toString();
                it->columns.append(col);
            }

            const auto conRes = executeBatchQuery(
                db,
                QStringLiteral(
                    "SELECT t.relname, c.conname, c.contype::text, pg_catalog.pg_get_constraintdef(c.oid, true) "
                    "FROM pg_catalog.pg_constraint c "
                    "JOIN pg_catalog.pg_class t ON t.oid = c.conrelid "
                    "JOIN pg_catalog.pg_namespace s ON s.oid = t.relnamespace "
                    "WHERE s.nspname = %1 AND t.relname IN (%2) "
                    "ORDER BY t.relname, c.conname")
                    .arg(schemaLit, eligibleIn),
                task, 8192);
            if (!conRes) {
                for (const QString& name : eligibleNames)
                    tables.remove(name);
                continue;
            }
            for (const auto& row : conRes->rows) {
                const QString tbl = row.value(0).toString();
                auto it = tables.find(tbl);
                if (it == tables.end())
                    continue;
                const QString conName = row.value(1).toString();
                const QString conType = row.value(2).toString();
                const QString conDef = row.value(3).toString().trimmed();
                if (conType == QLatin1String("p")) {
                    it->primaryKeyName = conName;
                    continue;
                }
                if (conName.isEmpty() || conDef.isEmpty())
                    continue;
                if (conType == QLatin1String("u") || conType == QLatin1String("f") ||
                    conType == QLatin1String("c") || conType == QLatin1String("x")) {
                    CatalogNode target;
                    target.schema = group.schema;
                    target.object = tbl;
                    it->constraintStatements.append(
                        QStringLiteral("ALTER TABLE %1 ADD CONSTRAINT %2 %3")
                            .arg(tableQualifiedName(profile, target),
                                 quoteIdentifier(conName, kind),
                                 conDef));
                }
            }

            const auto idxRes = executeBatchQuery(
                db,
                QStringLiteral(
                    "SELECT t.relname, c.relname, pg_catalog.pg_get_indexdef(i.indexrelid), "
                    "COALESCE(d.description, '') "
                    "FROM pg_catalog.pg_index i "
                    "JOIN pg_catalog.pg_class t ON t.oid = i.indrelid "
                    "JOIN pg_catalog.pg_namespace s ON s.oid = t.relnamespace "
                    "JOIN pg_catalog.pg_class c ON c.oid = i.indexrelid "
                    "LEFT JOIN pg_catalog.pg_description d ON d.objoid = c.oid "
                    "  AND d.classoid = 'pg_catalog.pg_class'::regclass AND d.objsubid = 0 "
                    "WHERE s.nspname = %1 AND t.relname IN (%2) AND NOT i.indisprimary "
                    "AND NOT EXISTS ("
                    "  SELECT 1 FROM pg_catalog.pg_constraint con "
                    "  WHERE con.conindid = i.indexrelid AND con.conrelid = i.indrelid "
                    "  AND con.contype IN ('p', 'u', 'x')"
                    ") ORDER BY t.relname, c.relname")
                    .arg(schemaLit, eligibleIn),
                task, 8192);
            if (!idxRes) {
                for (const QString& name : eligibleNames)
                    tables.remove(name);
                continue;
            }
            for (const auto& row : idxRes->rows) {
                const QString tbl = row.value(0).toString();
                auto it = tables.find(tbl);
                if (it == tables.end())
                    continue;
                const QString idxName = row.value(1).toString();
                const QString idxDef = row.value(2).toString().trimmed();
                const QString idxComment = row.value(3).toString();
                if (!idxDef.isEmpty())
                    it->indexStatements.append(idxDef);
                if (!idxName.isEmpty() && !idxComment.isEmpty()) {
                    const QString qualIdx = quoteIdentifier(group.schema, kind) + QLatin1Char('.') +
                                            quoteIdentifier(idxName, kind);
                    it->indexStatements.append(
                        QStringLiteral("COMMENT ON INDEX %1 IS %2").arg(qualIdx, sqlLit(idxComment, kind)));
                }
            }
        }

        ConnectionProfile syntax = profile;
        syntax.readOnly = false;
        for (int idx : group.nodeIndices) {
            const auto& node = nodes.at(idx);
            const auto it = tables.constFind(node.object);
            if (it == tables.cend() || it.value().columns.isEmpty())
                continue;
            TableDefinition def;
            def.node = node;
            def.comment = it.value().comment;
            def.tablespace = it.value().tablespace;
            def.primaryKeyName = it.value().primaryKeyName;
            def.columns = it.value().columns;
            QString base;
            try {
                base = composeTableStructureDdl(syntax, def, false).trimmed();
            } catch (const std::exception&) {
                continue;
            }
            if (base.isEmpty())
                continue;
            QStringList extras;
            for (const QString& stmt : it.value().constraintStatements) {
                const QString clean = ensureSingleSemicolon(stmt);
                if (!clean.isEmpty())
                    extras.append(clean);
            }
            for (const QString& stmt : it.value().indexStatements) {
                const QString clean = ensureSingleSemicolon(stmt);
                if (!clean.isEmpty())
                    extras.append(clean);
            }
            if (!extras.isEmpty())
                base += QStringLiteral("\n\n") + extras.join(QStringLiteral("\n\n"));
            out[idx] = base;
        }
    }
}

} // namespace

QVector<QString> tryPrefetchCatalogBatchSql(
    Database& db,
    const ConnectionProfile& profile,
    const QVector<CatalogNode>& nodes,
    std::optional<StatementTemplate> statement,
    const TaskContext& task) {
    QVector<QString> results(int(nodes.size()));
    if (nodes.isEmpty())
        return results;
    checkCancelled(task);

    const QString kind = nodes.front().kind;
    for (const auto& node : nodes) {
        if (node.kind != kind)
            return results;
    }

    const K driver = profile.driver;
    if (driver == K::Dameng) {
        if (kind == QLatin1String("table")) {
            if (statement)
                prefetchDamengTableTemplates(db, profile, nodes, *statement, task, results);
            else
                prefetchDamengTableDdl(db, profile, nodes, task, results);
        } else if (!statement && (kind == QLatin1String("view") || kind == QLatin1String("sequence"))) {
            prefetchDamengObjectDdl(db, profile, nodes, kind, task, results);
        } else if (!statement) {
            tryPrefetchCatalogBatchSqlExt(db, profile, nodes, kind, statement, task, results);
        }
        return results;
    }

    if (usesOracleSql(driver)) {
        if (kind == QLatin1String("table")) {
            if (statement)
                prefetchOracleTableTemplates(db, profile, nodes, *statement, task, results);
            else
                prefetchOracleTableDdl(db, profile, nodes, task, results);
        } else if (!statement) {
            tryPrefetchCatalogBatchSqlExt(db, profile, nodes, kind, statement, task, results);
        }
        return results;
    }

    if (isMySqlFamily(driver)) {
        if (kind == QLatin1String("table")) {
            if (statement)
                prefetchMySqlTableTemplates(db, profile, nodes, *statement, task, results);
            else
                prefetchMySqlTableDdl(db, profile, nodes, task, results);
        } else if (!statement) {
            tryPrefetchCatalogBatchSqlExt(db, profile, nodes, kind, statement, task, results);
        }
        return results;
    }

    if (usesNativePostgres(driver)) {
        if (kind == QLatin1String("table")) {
            if (statement)
                prefetchPostgresTableTemplates(db, profile, nodes, *statement, task, results);
            else
                prefetchPostgresTableDdl(db, profile, nodes, task, results);
        } else if (!statement) {
            tryPrefetchCatalogBatchSqlExt(db, profile, nodes, kind, statement, task, results);
        }
        return results;
    }

    tryPrefetchCatalogBatchSqlExt(db, profile, nodes, kind, statement, task, results);
    return results;
}

} // namespace quesail
