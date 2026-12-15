#include "data_edit_policy.hpp"

#include "dremio.hpp"
#include "jdbc_catalog.hpp"
#include "quesail/access.hpp"
#include "quesail/bigquery.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/database_tools.hpp"
#include "quesail/manticore.hpp"
#include "quesail/warehouse_data_edit.hpp"

#include <QRegularExpression>
#include <algorithm>

namespace quesail {
namespace {

using K = DatabaseKind;
using namespace data_edit_detail;

QStringList appendTrinoInsertValues(const DataRowChange &row, const TableDefinition &schema,
                                    K kind, QVector<QVariant> &args, QStringList &targets) {
    if (row.values.size() != schema.columns.size() ||
        std::any_of(row.touched.cbegin(), row.touched.cend(),
                    [&](int i) { return i < 0 || i >= row.values.size(); }))
        failEdit(QStringLiteral("新增记录字段与原始结构不一致。"));
    QStringList markers;
    for (int i = 0; i < row.values.size(); ++i) {
        if (!row.touched.contains(i) || row.defaulted.contains(i))
            continue;
        targets << quoteIdentifier(schema.columns[i].name, kind);
        markers << bindTypedColumn(args, row.values[i], kind, schema.columns[i]);
    }
    if (markers.isEmpty())
        failEdit(QStringLiteral("请至少填写一个字段。"));
    return markers;
}

QString trinoOriginalPredicate(const DataRowChange &row, const TableDefinition &schema, K kind,
                               const QString &qualifier, QVector<QVariant> &args) {
    if (row.original.size() != schema.columns.size() || row.version.isEmpty())
        failEdit(QStringLiteral("缺少用于核对的原始记录及文件路径。"));
    QStringList terms{qualifier + quoteIdentifier("$path", kind) + " = " + bindParam(args, row.version, kind)};
    for (int i = 0; i < schema.columns.size(); ++i)
        terms << qualifier + quoteIdentifier(schema.columns[i].name, kind) + " IS NOT DISTINCT FROM " +
                     bindTypedColumn(args, row.original[i], kind, schema.columns[i]);
    return terms.join(" AND ");
}

} // namespace

namespace data_edit_detail {

bool prestoAcidTable(const QString &ddl) {
    static const QRegularExpression transactional(
        R"((?:^|\s)transactional\s*=\s*true(?:\s*[,)]))",
        QRegularExpression::CaseInsensitiveOption);
    return transactional.match(ddl).hasMatch();
}

QString prestoSqlWriteDefinition(Database &db, const ConnectionProfile &profile,
                                 const TableDefinition &table, const Cancellation &cancel) {
    const auto &node = table.node;
    if (profile.driver != K::PrestoSql || profile.readOnly || profile.http.enabled ||
        node.kind != "table" || node.database.isEmpty() || node.schema.isEmpty() ||
        node.object.isEmpty() || isSystemCatalogNode(profile.driver, node) ||
        isPrestoSqlMaterializedStorage(node.object) || table.columns.isEmpty() ||
        table.columns.size() > 64 ||
        !std::all_of(table.columns.cbegin(), table.columns.cend(), [](const auto &c) {
            return trinoScalarType(c.type) && c.name.compare("$path", Qt::CaseInsensitive) != 0;
        }))
        return {};
    const auto result = db.execute(definitionSql(profile, node), {2, 4 * 1024 * 1024, 1048576}, cancel);
    if (result.cancelled || cancel->load())
        failEdit(QStringLiteral("操作已停止。"));
    if (!result.error.isEmpty() || result.truncated || result.cellTruncated || result.rows.size() != 1)
        return {};
    const auto ddl = result.rows.front().value(0).toString();
    static const QRegularExpression fileFormat(
        R"((?:^|\s)format\s*=\s*'(?:ORC|PARQUET)'(?:\s*[,)]))",
        QRegularExpression::CaseInsensitiveOption);
    if (!ddl.startsWith("CREATE TABLE ", Qt::CaseInsensitive) || !fileFormat.match(ddl).hasMatch())
        return {};
    return ddl;
}

QString trinoIcebergWriteVersion(Database &db, const ConnectionProfile &profile,
                                 const TableDefinition &table, const Cancellation &cancel) {
    const auto &node = table.node;
    if (profile.driver != K::Trino || profile.readOnly || profile.http.enabled ||
        node.kind != "table" || node.database.isEmpty() || node.schema.isEmpty() ||
        node.object.isEmpty() || node.schema.compare("system", Qt::CaseInsensitive) == 0 ||
        isSystemCatalogNode(profile.driver, node) || table.columns.isEmpty() ||
        table.columns.size() > 256 ||
        !std::all_of(table.columns.cbegin(), table.columns.cend(), [](const auto &c) {
            return trinoScalarType(c.type) && c.name.compare("$path", Qt::CaseInsensitive) != 0;
        }))
        return {};
    const auto connector = db.executeBound(
        "SELECT connector_name FROM system.metadata.catalogs WHERE catalog_name=?",
        {node.database}, {2, 8192, 1024}, cancel);
    if (connector.cancelled || cancel->load())
        failEdit(QStringLiteral("操作已停止。"));
    if (!connector.error.isEmpty() || connector.truncated || connector.rows.size() != 1 ||
        connector.rows.front().value(0).toString() != "iceberg")
        return {};
    const auto ddl = db.execute(definitionSql(profile, node), {2, 4 * 1024 * 1024, 1048576}, cancel);
    if (ddl.cancelled || cancel->load())
        failEdit(QStringLiteral("操作已停止。"));
    static const QRegularExpression format(
        R"((?:^|\s)format_version\s*=\s*[23](?:\s*[,)]))",
        QRegularExpression::CaseInsensitiveOption);
    if (!ddl.error.isEmpty() || ddl.truncated || ddl.cellTruncated || ddl.rows.size() != 1 ||
        !format.match(ddl.rows.front().value(0).toString()).hasMatch())
        return {};
    auto metadata = node;
    metadata.object += "$metadata_log_entries";
    const auto latest = db.execute("SELECT file FROM " + tableQualifiedName(profile, metadata) +
                                       " ORDER BY timestamp DESC LIMIT 2",
                                   {2, 65536, 32768}, cancel);
    if (latest.cancelled || cancel->load())
        failEdit(QStringLiteral("操作已停止。"));
    if (!latest.error.isEmpty() || latest.truncated || latest.cellTruncated)
        return {};
    return latest.rows.value(0).value(0).toString();
}

QString analyticalDataName(const CatalogNode &node, DatabaseKind kind) {
    QStringList parts;
    if (!node.database.isEmpty())
        parts << dataIdentifier(node.database, kind);
    if (isTrinoFamily(kind) && !node.schema.isEmpty())
        parts << dataIdentifier(node.schema, kind);
    parts << dataIdentifier(node.object, kind);
    return parts.join('.');
}

TableDefinition readAnalyticalDataTable(Database &db, const ConnectionProfile &profile,
                                        CatalogNode node, const Cancellation &cancel) {
    const auto kind = profile.driver;
    if (node.database.isEmpty())
        node.database = profile.database;
    if (kind == K::ClickHouse && node.database.isEmpty())
        node.database = "default";
    const auto target = analyticalDataName(node, kind);
    if (kind == K::PrestoSql && node.kind == "materializedView") {
        const auto projection = checkBoundQuery(db, "SELECT * FROM " + target + " LIMIT 0",
                                                {}, cancel, {1, 1024 * 1024, 16384});
        if (projection.columns.isEmpty() || projection.columnTypes.size() != projection.columns.size() ||
            projection.truncated || projection.cellTruncated)
            failEdit(QStringLiteral("未读取到完整的物化视图字段。"));
        TableDefinition view;
        view.node = std::move(node);
        view.exists = true;
        for (int i = 0; i < projection.columns.size(); ++i) {
            TableColumn col;
            col.name = col.originalName = projection.columns[i];
            col.type = projection.columnTypes[i];
            if (col.name.isEmpty() || col.type.isEmpty())
                failEdit(QStringLiteral("物化视图字段目录缺少类型或名称。"));
            view.columns << col;
        }
        return view;
    }
    const auto metadata = checkBoundQuery(
        db, (kind == K::ClickHouse ? "DESCRIBE TABLE " : "SHOW COLUMNS FROM ") + target,
        {}, cancel, {4096, 4 * 1024 * 1024, 16384});
    TableDefinition definition;
    definition.exists = true;
    definition.node = std::move(node);
    if (metadata.truncated || metadata.cellTruncated || metadata.rows.isEmpty())
        failEdit(QStringLiteral("未完整读取到表字段，请确认表存在且账号具有查看权限"));
    for (const auto &row : metadata.rows) {
        TableColumn column;
        column.name = column.originalName = row.value(0).toString();
        column.type = row.value(1).toString();
        column.nullable = kind != K::ClickHouse || column.type.contains("Nullable(");
        if (column.name.isEmpty() || column.name.contains(QChar(0)) || column.type.isEmpty())
            failEdit(QStringLiteral("字段目录包含无效名称或类型"));
        definition.columns << column;
    }
    return definition;
}

DataCommitResult writeDremioRows(Database &db, const TableDefinition &schema,
                                 const QVector<DataRowChange> &changes, const Cancellation &cancel) {
    DataCommitResult out;
    if (changes.isEmpty() || changes.size() > 10 || !schema.node.tableProperties.value("dremioIceberg").toBool())
        failEdit(QStringLiteral("请选择可写 Iceberg 表。每次可新增或修改一行，或删除最多 10 行。"));
    const auto current = readDremioTable(db, schema.node, cancel, false);
    if (!dremioIcebergTable(db, schema.node, cancel) || !sameTableStructure(schema, current))
        failEdit(QStringLiteral("Dremio 表结构已变化或目标不可写，请刷新后重试。"));
    const auto state = changes.front().state;
    const auto name = dremioObjectName(schema.node);
    QString statement;
    if (state == DataRowState::Inserted) {
        if (changes.size() != 1)
            failEdit(QStringLiteral("请单次新增一行。"));
        QStringList targets;
        QVector<QVariant> bindValues;
        const auto values = appendTrinoInsertValues(changes.front(), schema, K::Dremio, bindValues, targets);
        statement = "INSERT INTO " + name + " (" + targets.join(", ") + ") VALUES (" + values.join(", ") + ")";
    } else {
        if (!(state == DataRowState::Deleted || (state == DataRowState::Modified && changes.size() == 1)))
            failEdit(QStringLiteral("请单次提交一次更新或选中行删除。"));
        const auto snapshot = schema.node.tableProperties.value("dremioSnapshot").toString();
        if (snapshot.isEmpty() || dremioIcebergSnapshot(db, schema.node, cancel) != snapshot)
            failEdit(QStringLiteral("Iceberg 快照已变化，请刷新后重试。"));
        QStringList matches, checks;
        for (const auto &row : changes) {
            if (row.state != state || row.original.size() != schema.columns.size())
                failEdit(QStringLiteral("Dremio 缺少完整原记录。"));
            QStringList columns;
            for (int i = 0; i < row.original.size(); ++i) {
                const auto &field = schema.columns[i];
                const auto column = quoteIdentifier(field.name, K::Dremio);
                columns << column + (isNullValue(row.original[i])
                                         ? QStringLiteral(" IS NULL")
                                         : QStringLiteral(" = ") + dremioScalarSql(row.original[i], field.type));
            }
            const auto predicate = "(" + columns.join(" AND ") + ")";
            if (matches.contains(predicate))
                failEdit(QStringLiteral("选中的原始行重复。"));
            matches << predicate;
            checks << "(SELECT count(*) FROM " + name + " WHERE " + predicate + ")=1";
        }
        const auto where = " WHERE (" + matches.join(" OR ") + ") AND " + checks.join(" AND ");
        if (state == DataRowState::Deleted) {
            statement = "DELETE FROM " + name + where;
        } else {
            const auto &row = changes.front();
            if (row.values.size() != schema.columns.size() || row.touched.isEmpty() ||
                !row.defaulted.isEmpty())
                failEdit(QStringLiteral("Dremio 更新需要完整值，默认值请使用 SQL。"));
            QStringList setters;
            for (const auto i : row.touched) {
                if (i < 0 || i >= row.values.size())
                    failEdit(QStringLiteral("Dremio 字段已变化。"));
                const auto &field = schema.columns[i];
                setters << quoteIdentifier(field.name, K::Dremio) + " = " +
                               dremioScalarSql(row.values[i], field.type);
            }
            statement = "UPDATE " + name + " SET " + setters.join(", ") + where;
        }
    }
    if (statement.toUtf8().size() > 4 * 1024 * 1024)
        failEdit(QStringLiteral("单次提交超过 4 MiB。"));
    if (cancel->load()) {
        out.cancelled = true;
        return out;
    }
    const auto write = db.execute(statement, {2, 8192, 1024}, cancel);
    out.error = write.error;
    out.cancelled = write.cancelled;
    out.commitUnknown = write.executionUnknown || out.cancelled;
    if (!out.error.isEmpty() || out.commitUnknown)
        return out;
    const auto count = write.affectedRows > 0
                           ? write.affectedRows
                           : write.rows.size() == 1 && write.columns.size() == 1
                                 ? write.rows.front().value(0).toLongLong()
                                 : 0;
    if (count != changes.size()) {
        out.commitUnknown = count != 0 || state == DataRowState::Inserted || write.rows.isEmpty();
        out.error = QStringLiteral("Dremio 返回的修改行数与预期不同，请刷新后核对。");
        return out;
    }
    if (state == DataRowState::Inserted)
        out.inserted = int(count);
    else if (state == DataRowState::Deleted)
        out.deleted = int(count);
    else
        out.updated = int(count);
    return out;
}

DataCommitResult writePrestoSqlRows(Database &db, const ConnectionProfile &profile,
                                    const TableDefinition &schema, const QVector<DataRowChange> &changes,
                                    const Cancellation &cancel) {
    DataCommitResult out;
    if (changes.isEmpty() || changes.size() > 10)
        failEdit(QStringLiteral("PrestoSQL 每次最多删除 10 行，或新增一行。"));
    const auto current = readAnalyticalDataTable(db, profile, schema.node, cancel);
    const auto ddl = prestoSqlWriteDefinition(db, profile, current, cancel);
    if (ddl.isEmpty() || ddl != schema.node.tableProperties.value("prestoDataDdl").toString() ||
        !sameTableStructure(schema, current))
        failEdit(QStringLiteral("表定义已变化或连接器不可写，请刷新后重试。"));
    const auto name = tableQualifiedName(profile, schema.node);
    const bool insert = changes.size() == 1 && changes.front().state == DataRowState::Inserted;
    QString statement;
    QVector<QVariant> values;
    if (insert) {
        QStringList targets;
        const auto markers = appendTrinoInsertValues(changes.front(), schema, profile.driver, values, targets);
        statement = "INSERT INTO " + name + " (" + targets.join(", ") + ") VALUES (" + markers.join(", ") + ")";
    } else {
        if (!prestoAcidTable(ddl) || !schema.node.tableProperties.value("prestoAcidDelete").toBool())
            failEdit(QStringLiteral("只有经过验证的 Hive ACID 表支持从数据页删除记录。"));
        QStringList matches, checks;
        QVector<DataRowChange> original;
        for (const auto &row : changes) {
            if (row.state != DataRowState::Deleted ||
                std::any_of(original.cbegin(), original.cend(), [&](const auto &prior) {
                    return prior.version == row.version && prior.original == row.original;
                }))
                failEdit(QStringLiteral("请仅选择不同的原始记录。"));
            original << row;
            matches << "(" + trinoOriginalPredicate(row, schema, profile.driver, {}, values) + ")";
        }
        for (const auto &row : changes)
            checks << "(SELECT count(*) FROM " + name + " WHERE " +
                          trinoOriginalPredicate(row, schema, profile.driver, {}, values) + ")=1";
        statement = "DELETE FROM " + name + " WHERE (" + matches.join(" OR ") + ") AND " + checks.join(" AND ");
    }
    if (cancel->load()) {
        out.cancelled = true;
        return out;
    }
    const auto result = db.executeBound(statement, values, {}, cancel);
    out.error = result.error;
    out.cancelled = result.cancelled;
    out.commitUnknown = result.executionUnknown || result.cancelled;
    if (!out.error.isEmpty() || out.cancelled || out.commitUnknown)
        return out;
    if (result.affectedRows != changes.size()) {
        out.commitUnknown = result.affectedRows != 0 || insert;
        out.error = QStringLiteral("服务器未确认全部记录，请刷新核对后再提交。");
        return out;
    }
    if (insert)
        out.inserted = 1;
    else
        out.deleted = changes.size();
    return out;
}

DataCommitResult writeTrinoIcebergRow(Database &database, const ConnectionProfile &profile,
                                      const TableDefinition &schema, const QVector<DataRowChange> &changes,
                                      const Cancellation &cancel) {
    DataCommitResult out;
    const auto node = schema.node;
    if (changes.size() != 1)
        failEdit(QStringLiteral("Iceberg 数据页每次只能提交一行。"));
    const auto current = readAnalyticalDataTable(database, profile, node, cancel);
    const auto liveVersion = trinoIcebergWriteVersion(database, profile, current, cancel);
    const auto baseline = schema.node.tableProperties.value("trinoIcebergVersion").toString();
    if (liveVersion.isEmpty() || liveVersion != baseline || !sameTableStructure(schema, current))
        failEdit(QStringLiteral("表身份、结构或快照已变化，请刷新后核对。"));
    const auto &change = changes.front();
    const auto table = tableQualifiedName(profile, node);
    const auto fields = quotedColumnNames(schema, profile.driver);
    QString statement;
    QVector<QVariant> args;
    if (change.state == DataRowState::Inserted) {
        QStringList targets;
        const auto values = appendTrinoInsertValues(change, schema, profile.driver, args, targets);
        statement = "INSERT INTO " + table + " (" + targets.join(", ") + ") VALUES (" + values.join(", ") + ")";
    } else if (change.state == DataRowState::Modified || change.state == DataRowState::Deleted) {
        if (change.original.size() != fields.size() || change.values.size() != fields.size() ||
            change.version.isEmpty())
            failEdit(QStringLiteral("缺少用于核对的 Iceberg 原始记录。"));
        const auto sourceMatch = trinoOriginalPredicate(change, schema, profile.driver, {}, args);
        const auto targetMatch = trinoOriginalPredicate(change, schema, profile.driver, "t.", args);
        statement = "MERGE INTO " + table + " AS t USING (SELECT count(*) AS n FROM " + table +
                    " WHERE " + sourceMatch + ") AS s ON s.n=1 AND " + targetMatch;
        if (change.state == DataRowState::Deleted)
            statement += " WHEN MATCHED THEN DELETE";
        else {
            QStringList assignments;
            for (const auto i : change.touched) {
                if (i < 0 || i >= fields.size() || change.defaulted.contains(i))
                    failEdit(QStringLiteral("Iceberg 仅支持明确填写的更新值。"));
                assignments << fields[i] + " = " +
                                   bindTypedColumn(args, change.values[i], profile.driver, schema.columns[i]);
            }
            if (assignments.isEmpty())
                failEdit(QStringLiteral("请选择需要修改的字段。"));
            statement += " WHEN MATCHED THEN UPDATE SET " + assignments.join(", ");
        }
    } else {
        failEdit(QStringLiteral("未找到可提交的修改。"));
    }
    if (cancel->load()) {
        out.cancelled = true;
        return out;
    }
    const auto result = database.executeBound(statement, args, {}, cancel);
    out.cancelled = result.cancelled;
    out.commitUnknown = result.executionUnknown || result.cancelled || result.affectedRows > 1;
    out.error = result.error;
    if (out.cancelled || out.commitUnknown || !out.error.isEmpty())
        return out;
    if (result.affectedRows != 1) {
        out.error = QStringLiteral("没有唯一匹配的原记录，或服务器未确认写入一条记录。请重新加载。");
        return out;
    }
    if (change.state == DataRowState::Inserted)
        out.inserted = 1;
    else if (change.state == DataRowState::Modified)
        out.updated = 1;
    else
        out.deleted = 1;
    return out;
}

} // namespace data_edit_detail

std::optional<EditableQuerySnapshot> trinoEditableQuerySnapshot(
    Database &db, const ConnectionProfile &profile, const CatalogNode &node, const QString &filter,
    const QueryResult &snapshot, const Cancellation &cancel) {
    if (snapshot.rows.size() > 100 || snapshot.truncated || snapshot.cellTruncated ||
        snapshot.cancelled || !snapshot.error.isEmpty())
        return {};
    auto table = readAnalyticalDataTable(db, profile, node, cancel);
    const bool presto = profile.driver == K::PrestoSql;
    const auto version = presto ? prestoSqlWriteDefinition(db, profile, table, cancel)
                                : trinoIcebergWriteVersion(db, profile, table, cancel);
    if (version.isEmpty())
        return {};
    QStringList expected;
    for (const auto &field : table.columns)
        expected << field.name;
    if (snapshot.columns != expected)
        return {};
    if (presto && !prestoAcidTable(version)) {
        table.node.tableProperties["prestoDataDdl"] = version;
        return EditableQuerySnapshot{std::move(table), {}};
    }
    const auto projection = quotedColumnNames(table, profile.driver);
    const auto condition = filter.isEmpty() ? QString{}
                                            : " WHERE (" + dataWhereExpression(profile.driver, filter) + ")";
    const auto rows = checkBoundQuery(
        db,
        "SELECT " + projection.join(", ") + ", \"$path\" FROM " + tableQualifiedName(profile, table.node) +
            condition + " LIMIT " + QString::number(snapshot.rows.size() + 1),
        {}, cancel, {int(snapshot.rows.size() + 1), 8 * 1024 * 1024, 65536});
    if (rows.rows.size() != snapshot.rows.size() || rows.truncated || rows.cellTruncated ||
        rows.columns.size() != expected.size() + 1)
        return {};
    QVector<QString> paths;
    for (const auto &original : snapshot.rows) {
        QString path;
        for (auto row : rows.rows) {
            const auto candidate = row.takeLast().toString();
            if (row != original)
                continue;
            if (!path.isEmpty() || candidate.isEmpty())
                return {};
            path = candidate;
        }
        if (path.isEmpty())
            return {};
        paths << std::move(path);
    }
    if (presto) {
        table.node.tableProperties["prestoDataDdl"] = version;
        table.node.tableProperties["prestoAcidDelete"] = true;
    } else {
        table.node.tableProperties["trinoIcebergVersion"] = version;
    }
    return EditableQuerySnapshot{std::move(table), std::move(paths)};
}

QString bigQueryDataPageSql(const ConnectionProfile &profile, const TableDefinition &schema,
                            const DataPageRequest &request, QVector<QVariant> &bindings) {
    const auto columns = quotedColumnNames(schema, K::BigQuery);
    if (columns.isEmpty() || request.pageSize < 1 || request.pageSize > 1000 || request.offset < 0 ||
        request.offset > 1000000000 || request.filters.size() > maxDataFilterTerms)
        failEdit(QStringLiteral("BigQuery 数据页范围或字段无效。"));
    const auto apply = [&](int field, DataFilter operation, const QVariant &value) {
        if (field < 0 || field >= columns.size())
            failEdit(QStringLiteral("请选择有效的 BigQuery 筛选字段。"));
        const auto &column = schema.columns[field];
        if (operation == DataFilter::Contains || operation == DataFilter::StartsWith) {
            if (column.type.section('(', 0, 0) == "BYTES")
                failEdit(QStringLiteral("BigQuery BYTES 字段仅支持精确比较。"));
        }
        if (operation != DataFilter::IsNull && operation != DataFilter::IsNotNull &&
            !bigQueryScalarColumn(column))
            failEdit(QStringLiteral("请选择 BigQuery 标量字段做条件比较。"));
        return filterPredicate(columns[field], column, operation, value, bindings, K::BigQuery);
    };
    QStringList conditions, order;
    if (!request.filterExpression.isEmpty())
        conditions << dataWhereExpression(K::BigQuery, request.filterExpression);
    else if (!request.filters.isEmpty())
        for (const auto &item : request.filters)
            conditions << apply(findDataColumn(schema, item.column), item.operation, item.value);
    else if (request.filter != DataFilter::None)
        conditions << apply(request.filterColumn, request.filter, request.filterValue);
    for (const auto &[field, descending] : resolveOrder(schema, request, primaryKeyColumns(schema))) {
        if (!bigQueryScalarColumn(schema.columns[field]))
            failEdit(QStringLiteral("请选择 BigQuery 标量字段排序。"));
        order << columns[field] + (descending ? " DESC" : " ASC");
    }
    auto sql = "SELECT " + columns.join(", ") + " FROM " + bigQueryRelationName(profile, schema.node);
    if (!conditions.isEmpty())
        sql += " WHERE (" + conditions.join(request.matchAny ? " OR " : " AND ") + ")";
    if (!order.isEmpty())
        sql += " ORDER BY " + order.join(", ");
    return sql + QString(" LIMIT %1 OFFSET %2").arg(request.pageSize + 1).arg(request.offset);
}

DataCommitResult writeBigQueryRows(Database &db, const ConnectionProfile &profile,
                                   const TableDefinition &snapshot,
                                   const QVector<DataRowChange> &changes,
                                   const Cancellation &cancel) {
    DataCommitResult result;
    try {
        if (profile.readOnly || snapshot.node.kind != "table" || snapshot.node.detail != "TABLE" ||
            snapshot.node.key.isEmpty() || changes.size() > 1000 || primaryKeyColumns(snapshot).isEmpty() ||
            !std::all_of(snapshot.columns.cbegin(), snapshot.columns.cend(), bigQueryScalarColumn))
            failEdit(QStringLiteral("BigQuery 编辑需要原生表、完整标量字段、主键与至多 1000 行的变更。"));
        if (changes.isEmpty())
            return result;
        const auto current = readBigQueryTable(db, profile, snapshot.node, cancel, false);
        if (current.node.key != snapshot.node.key || current.node.detail != "TABLE" ||
            !sameTableStructure(snapshot, current))
            failEdit(QStringLiteral("BigQuery 表身份或结构已变化，请刷新数据。"));
        const auto table = bigQueryRelationName(profile, current.node);
        const auto columns = quotedColumnNames(current, K::BigQuery);
        const auto keys = primaryKeyColumns(current);
        QVector<QVariant> bindings;
        QStringList statements{"BEGIN TRANSACTION;"};
        int inserted = 0, updated = 0, deleted = 0;
        qint64 bytes = 0;
        const auto param = [&](int field, const QVariant &value) {
            if (field < 0 || field >= columns.size())
                failEdit(QStringLiteral("BigQuery 数据字段位置无效。"));
            const auto size = value.userType() == QMetaType::QByteArray ? value.toByteArray().size()
                                                                        : value.toString().size() * 3;
            bytes += size;
            if (bindings.size() >= 10000 || size > 1024 * 1024 || bytes > 4 * 1024 * 1024)
                failEdit(QStringLiteral("BigQuery 变更超过单次作业的参数上限。请分批提交。"));
            bindings << value;
            return bigQueryDataValue(current.columns[field]);
        };
        const auto byKey = [&](const QVector<QVariant> &row) {
            QStringList conditions;
            for (const auto field : keys) {
                if (row.value(field).isNull())
                    failEdit(QStringLiteral("BigQuery 主键值不能为空。"));
                conditions << columns[field] + " = " + param(field, row[field]);
            }
            return conditions.join(" AND ");
        };
        for (const auto &change : changes) {
            if (cancel->load())
                failEdit(QStringLiteral("BigQuery 编辑已停止。"));
            if (change.state == DataRowState::Clean)
                continue;
            const bool insert = change.state == DataRowState::Inserted;
            const bool remove = change.state == DataRowState::Deleted;
            if (change.values.size() != columns.size() || (!insert && change.original.size() != columns.size()))
                failEdit(QStringLiteral("BigQuery 数据行已变化，请刷新后重试。"));
            if (insert) {
                for (const auto field : keys)
                    if (!change.touched.contains(field) || change.defaulted.contains(field))
                        failEdit(QStringLiteral("新增 BigQuery 记录需要显式填写全部主键。"));
                statements << "ASSERT (SELECT COUNT(*) FROM " + table + " WHERE " + byKey(change.values) +
                                  ") = 0 AS 'Primary key already exists';";
                QStringList values;
                for (int i = 0; i < columns.size(); ++i)
                    values << (change.touched.contains(i) && !change.defaulted.contains(i)
                                   ? param(i, change.values[i])
                                   : QStringLiteral("DEFAULT"));
                statements << "INSERT INTO " + table + " (" + columns.join(", ") + ") VALUES (" +
                                  values.join(", ") + ");";
                ++inserted;
            } else {
                if (!remove && change.touched.isEmpty())
                    continue;
                statements << "ASSERT (SELECT COUNT(*) FROM " + table + " WHERE " + byKey(change.original) +
                                  ") = 1 AS 'Primary key is missing or ambiguous';";
                QStringList assignments, originals;
                if (!remove) {
                    auto touched = change.touched.values();
                    std::sort(touched.begin(), touched.end());
                    for (const auto field : touched) {
                        if (field < 0 || field >= columns.size() || keys.contains(field))
                            failEdit(QStringLiteral("请保留 BigQuery 原有主键。"));
                        assignments << columns[field] + " = " +
                                           (change.defaulted.contains(field)
                                                ? QStringLiteral("DEFAULT")
                                                : param(field, change.values[field]));
                    }
                }
                for (int i = 0; i < columns.size(); ++i)
                    originals << columns[i] + " IS NOT DISTINCT FROM " + param(i, change.original[i]);
                statements << (remove ? "DELETE FROM " + table
                                      : "UPDATE " + table + " SET " + assignments.join(", ")) +
                                  " WHERE " + originals.join(" AND ") + ";";
                if (remove)
                    ++deleted;
                else
                    ++updated;
            }
            statements << "ASSERT @@row_count = 1 AS 'Modified row count or snapshot changed';";
        }
        if (inserted + updated + deleted == 0)
            return result;
        statements << "COMMIT TRANSACTION;";
        const auto script = statements.join('\n');
        if (script.toUtf8().size() > 900000)
            failEdit(QStringLiteral("BigQuery 变更脚本过长，请分批提交。"));
        db.setQuerySchema(current.node.schema, cancel);
        if (cancel->load())
            failEdit(QStringLiteral("BigQuery 编辑已停止。"));
        const auto response = db.executeDefinition(script, {1}, cancel, bindings);
        if (!response.error.isEmpty() || response.cancelled) {
            result.error = response.error.isEmpty() ? QStringLiteral("BigQuery 编辑已停止。") : response.error;
            result.cancelled = response.cancelled;
            result.commitUnknown = response.executionUnknown;
            result.rolledBack = !result.commitUnknown;
            return result;
        }
        result.inserted = inserted;
        result.updated = updated;
        result.deleted = deleted;
    } catch (const std::exception &error) {
        result.error = QString::fromUtf8(error.what());
        result.cancelled = cancel->load();
    }
    return result;
}

DataCommitResult appendBigQueryRows(Database &db, const ConnectionProfile &profile,
                                    const TableDefinition &schema, const QVector<int> &fields,
                                    const QVector<QVector<QVariant>> &rows,
                                    const Cancellation &cancel) {
    DataCommitResult output;
    try {
        if (profile.readOnly || schema.node.detail != "TABLE" || schema.node.key.isEmpty() ||
            fields.isEmpty() || rows.isEmpty() || rows.size() > 1000 || rows.size() * fields.size() > 10000)
            failEdit(QStringLiteral("请选择 BigQuery 原生表和明确的字段。每次最多导入 1000 行或 10000 个值。"));
        const auto live = readBigQueryTable(db, profile, schema.node, cancel, false);
        if (live.node.key != schema.node.key || live.node.detail != "TABLE" ||
            !sameTableStructure(schema, live))
            failEdit(QStringLiteral("BigQuery 表身份或结构已变化，请刷新后重试。"));
        QStringList columns, markers, values;
        QSet<int> seen;
        for (const auto field : fields) {
            if (field < 0 || field >= schema.columns.size() || seen.contains(field))
                failEdit(QStringLiteral("BigQuery 写入字段无效或重复。"));
            seen.insert(field);
            columns << bigQueryIdentifier(schema.columns[field].name);
            markers << bigQueryDataValue(schema.columns[field]);
        }
        QVector<QVariant> bindings;
        const auto tuple = "(" + markers.join(", ") + ")";
        qint64 bytes = 0;
        for (const auto &row : rows) {
            if (cancel->load())
                failEdit(QStringLiteral("BigQuery 导入已停止。"));
            if (row.size() != fields.size())
                failEdit(QStringLiteral("BigQuery 数据行字段数量不一致。"));
            for (const auto &value : row) {
                const auto size = value.userType() == QMetaType::QByteArray ? value.toByteArray().size()
                                                                            : value.toString().size() * 3;
                bytes += size;
                if (size > 1024 * 1024 || bytes > 4 * 1024 * 1024)
                    failEdit(QStringLiteral("BigQuery 导入数据超出单作业上限，请分批提交。"));
                bindings << value;
            }
            values << tuple;
        }
        const auto script = "BEGIN TRANSACTION;\nINSERT INTO " +
                            bigQueryRelationName(profile, schema.node) + " (" + columns.join(", ") +
                            ") VALUES " + values.join(", ") + ";\nASSERT @@row_count = " +
                            QString::number(rows.size()) +
                            " AS 'Unexpected imported row count';\nCOMMIT TRANSACTION;";
        if (script.toUtf8().size() > 900000)
            failEdit(QStringLiteral("BigQuery 导入脚本过长，请分批提交。"));
        db.setQuerySchema(schema.node.schema, cancel);
        const auto response = db.executeDefinition(script, {1}, cancel, bindings);
        output.cancelled = response.cancelled;
        output.error = response.error;
        output.commitUnknown = response.executionUnknown;
        output.rolledBack = !response.error.isEmpty() && !output.commitUnknown;
        if (response.error.isEmpty() && !response.cancelled)
            output.inserted = int(rows.size());
    } catch (const std::exception &error) {
        output.error = QString::fromUtf8(error.what());
        output.cancelled = cancel->load();
    }
    return output;
}

QString accessDataPageSql(const TableDefinition &table, const DataPageRequest &request,
                          QVector<QVariant> &bindings) {
    if (table.columns.isEmpty() || request.pageSize < 1 || request.pageSize > 1000 ||
        request.offset < 0 || request.offset > 1000000000 || request.filters.size() > maxDataFilterTerms)
        failEdit(QStringLiteral("Access 数据页范围或字段无效。"));
    const auto columns = quotedColumnNames(table, K::Access);
    QStringList predicates, order;
    const auto apply = [&](int field, DataFilter operation, const QVariant &value) {
        if (field < 0 || field >= columns.size())
            failEdit(QStringLiteral("Access 筛选字段无效。"));
        if (!accessWritableColumn(table.columns[field]) && operation != DataFilter::IsNull &&
            operation != DataFilter::IsNotNull)
            failEdit(QStringLiteral("此 Access 字段不支持条件比较。"));
        return filterPredicate(columns[field], table.columns[field], operation, value, bindings, K::Access);
    };
    if (!request.filterExpression.isEmpty())
        predicates << dataWhereExpression(K::Access, request.filterExpression);
    else if (!request.filters.isEmpty()) {
        for (const auto &filter : request.filters)
            predicates << apply(findDataColumn(table, filter.column), filter.operation, filter.value);
    } else if (request.filter != DataFilter::None) {
        predicates << apply(request.filterColumn, request.filter, request.filterValue);
    }
    for (const auto &[index, descending] : resolveOrder(table, request, primaryKeyColumns(table))) {
        const auto &column = table.columns[index];
        const auto type = column.type.toUpper();
        if (!accessWritableColumn(column) || type.contains("BLOB") || type.contains("OLE") ||
            type.contains("MEMO") || type.contains("CLOB"))
            failEdit(QStringLiteral("请选择 Access 可排序的标量字段。"));
        order << columns[index] + (descending ? " DESC" : " ASC");
    }
    QString sql = "SELECT " + columns.join(", ") + " FROM " + accessTableName(table.node);
    if (!predicates.isEmpty())
        sql += " WHERE (" + predicates.join(request.matchAny ? " OR " : " AND ") + ")";
    if (!order.isEmpty())
        sql += " ORDER BY " + order.join(", ");
    return sql + QString(" OFFSET %1 ROWS FETCH NEXT %2 ROWS ONLY").arg(request.offset).arg(request.pageSize + 1);
}

DataCommitResult writeAccessRows(Database &db, const TableDefinition &snapshot,
                                 const QVector<DataRowChange> &changes,
                                 const Cancellation &cancel) {
    DataCommitResult result;
    bool active = false, committing = false;
    try {
        if (!accessLocalTable(snapshot.node) || changes.size() > 1000 ||
            primaryKeyColumns(snapshot).isEmpty() ||
            !std::all_of(snapshot.columns.cbegin(), snapshot.columns.cend(), accessWritableColumn))
            failEdit(QStringLiteral("Access 数据编辑需要当前文件的普通表、主键和可写字段。"));
        if (changes.isEmpty())
            return result;
        driverEditTransaction(db, TransactionAction::Begin, cancel);
        active = true;
        const auto current = readAccessTable(db, snapshot.node, cancel, false);
        if (current.columns != snapshot.columns || !accessLocalTable(current.node))
            failEdit(QStringLiteral("Access 文件或表结构已变化，请刷新数据后重试。"));
        const auto table = accessTableName(current.node);
        const auto columns = quotedColumnNames(current, K::Access);
        const auto keys = primaryKeyColumns(current);
        qsizetype batchBytes = 0;
        for (const auto &change : changes) {
            if (cancel->load())
                failEdit(QStringLiteral("操作已停止。"));
            if (change.state == DataRowState::Clean)
                continue;
            const auto insert = change.state == DataRowState::Inserted;
            const auto remove = change.state == DataRowState::Deleted;
            if (change.values.size() != columns.size() || (!insert && change.original.size() != columns.size()))
                failEdit(QStringLiteral("Access 数据行的字段不完整。"));
            for (const auto &value : change.values) {
                const auto size = value.userType() == QMetaType::QByteArray ? value.toByteArray().size()
                                                                            : value.toString().size() * 2;
                batchBytes += size;
                if (size > 1024 * 1024 || batchBytes > 32 * 1024 * 1024)
                    failEdit(QStringLiteral("Access 编辑内容超过提交上限。"));
            }
            QVector<QVariant> bindings;
            auto touched = change.touched.values();
            std::sort(touched.begin(), touched.end());
            QStringList fields, values, assignments;
            for (const auto index : touched) {
                if (index < 0 || index >= columns.size() || current.columns[index].autoIncrement ||
                    !current.columns[index].protectedReason.isEmpty() || (!insert && keys.contains(index)))
                    failEdit(QStringLiteral("请保留已有主键及生成字段。"));
                if (remove)
                    continue;
                if (!insert && change.defaulted.contains(index)) {
                    const auto nativeDefault = current.columns[index].defaultExpression.trimmed();
                    if (nativeDefault.isEmpty())
                        failEdit(QStringLiteral("当前字段没有可使用的默认值。"));
                    assignments << columns[index] + " = DEFAULT";
                    continue;
                }
                if (insert && change.defaulted.contains(index))
                    continue;
                fields << columns[index];
                const auto parameter = bindTypedColumn(bindings, change.values[index], K::Access, current.columns[index]);
                values << parameter;
                assignments << columns[index] + " = " + parameter;
            }
            QString statement;
            if (insert) {
                statement = "INSERT INTO " + table +
                            (fields.isEmpty() ? QStringLiteral(" DEFAULT VALUES")
                                              : " (" + fields.join(", ") + ") VALUES (" + values.join(", ") + ")");
            } else {
                QVector<QVariant> inputs;
                const auto condition = keyWhere(current, change.original, inputs, K::Access);
                const auto found = checkBoundQuery(
                    db, "SELECT " + columns.join(", ") + " FROM " + table + " WHERE " + condition,
                    inputs, cancel, {2});
                if (found.truncated || found.cellTruncated || found.rows.size() != 1 ||
                    found.rows.front().size() != change.original.size() ||
                    !std::equal(found.rows.front().cbegin(), found.rows.front().cend(),
                                change.original.cbegin(), equalValue))
                    failEdit(QStringLiteral("Access 记录已变化或无法唯一定位，请刷新后重试。"));
                if (!remove && assignments.isEmpty())
                    continue;
                statement = (remove ? "DELETE FROM " + table : "UPDATE " + table + " SET " + assignments.join(", ")) +
                            " WHERE " + condition;
                bindings << inputs;
            }
            if (checkBoundQuery(db, statement, bindings, cancel).affectedRows != 1)
                failEdit(QStringLiteral("Access 写入影响行数异常，已停止提交。"));
            if (insert)
                ++result.inserted;
            else if (remove)
                ++result.deleted;
            else
                ++result.updated;
        }
        if (cancel->load())
            failEdit(QStringLiteral("操作已停止。"));
        committing = true;
        driverEditTransaction(db, TransactionAction::Commit, cancel);
        return result;
    } catch (const std::exception &error) {
        result.error = QString::fromUtf8(error.what());
        result.cancelled = cancel->load();
        result.inserted = result.updated = result.deleted = 0;
        if (active) {
            if (committing && (!db.healthy() || result.cancelled))
                result.commitUnknown = true;
            else {
                try {
                    driverEditTransaction(db, TransactionAction::Rollback, cancellation());
                    result.rolledBack = true;
                } catch (const std::exception &) {
                }
            }
        }
        return result;
    }
}

QString manticoreDataPageSql(const TableDefinition &schema, const DataPageRequest &request) {
    QStringList selected, predicates, sortItems, filters;
    for (const auto &column : schema.columns)
        selected << manticoreName(column.name, true);
    if (selected.isEmpty() || request.pageSize < 1 || request.pageSize > 1000 || request.offset < 0 ||
        request.offset > 1000000 - request.pageSize - 1 || request.filters.size() > maxDataFilterTerms)
        failEdit(QStringLiteral("Manticore 分页范围或字段无效。"));
    const auto table = manticoreTableName(schema.node);
    const auto keys = primaryKeyColumns(schema);
    auto filter = [&](const TableColumn &column, DataFilter operation, const QVariant &value) {
        const auto name = manticoreName(column.name, true);
        if (operation == DataFilter::IsNull)
            return name + " IS NULL";
        if (operation == DataFilter::IsNotNull)
            return name + " IS NOT NULL";
        if (column.type == "TEXT") {
            if (operation != DataFilter::Contains || column.attributes == "stored")
                failEdit(QStringLiteral("全文字段请使用包含词语筛选，或在 WHERE 中使用原生 MATCH。"));
            const auto literal = value.toString();
            auto query = QString("@(%1) \"").arg(column.name);
            const QString special = QStringLiteral("!\"$'()-/<@\\^|~*=");
            for (const auto character : literal) {
                if (special.contains(character))
                    query += '\\';
                query += character;
            }
            return "MATCH(" + manticoreText(query + '"') + ")";
        }
        if (operation == DataFilter::Contains || operation == DataFilter::StartsWith) {
            if (column.type != "STRING")
                failEdit(QStringLiteral("此筛选需要 Manticore 字符串属性。"));
            auto alias = QString("quesail_regex_%1").arg(selected.size());
            while (std::any_of(schema.columns.cbegin(), schema.columns.cend(),
                               [&](const auto &field) { return field.name == alias; }))
                alias += '_';
            QString escaped = operation == DataFilter::StartsWith ? QStringLiteral("^") : QString{};
            for (const auto character : value.toString()) {
                if (QStringLiteral("\\.^$|()[]{}*+?").contains(character))
                    escaped += '\\';
                escaped += character;
            }
            selected << "REGEX(" + name + ", " + manticoreText(escaped) + ") AS " + manticoreName(alias, true);
            return manticoreName(alias, true) + " = 1";
        }
        static const QMap<DataFilter, QString> operators{
            {DataFilter::Equal, " = "}, {DataFilter::NotEqual, " <> "}, {DataFilter::Less, " < "},
            {DataFilter::Greater, " > "}, {DataFilter::AtMost, " <= "}, {DataFilter::AtLeast, " >= "}};
        if (!operators.contains(operation))
            failEdit(QStringLiteral("请选择 Manticore 筛选运算符。"));
        return name + operators.value(operation) + manticoreValue(value, column, true);
    };
    if (!request.filterExpression.isEmpty())
        predicates << "(" + dataWhereExpression(K::ManticoreSearch, request.filterExpression) + ")";
    else if (!request.filters.isEmpty()) {
        for (const auto &term : request.filters)
            filters << filter(schema.columns[findDataColumn(schema, term.column)], term.operation, term.value);
        predicates << "(" + filters.join(request.matchAny ? " OR " : " AND ") + ")";
    } else if (request.filter != DataFilter::None) {
        if (request.filterColumn < 0 || request.filterColumn >= schema.columns.size())
            failEdit(QStringLiteral("筛选字段无效。"));
        predicates << filter(schema.columns[request.filterColumn], request.filter, request.filterValue);
    }
    for (const auto &[index, descending] : resolveOrder(schema, request, keys)) {
        const auto &column = schema.columns[index];
        if (QStringList{"TEXT", "JSON", "MULTI", "MULTI64", "FLOAT_VECTOR"}.contains(column.type))
            failEdit(QStringLiteral("请选择可排序的 Manticore 标量属性。"));
        sortItems << manticoreName(column.name, true) + (descending ? " DESC" : " ASC");
    }
    auto sql = "SELECT " + selected.join(", ") + " FROM " + table;
    if (!predicates.isEmpty())
        sql += " WHERE " + predicates.join(" AND ");
    if (!sortItems.isEmpty())
        sql += " ORDER BY " + sortItems.join(", ");
    return sql + QString(" LIMIT %1,%2 OPTION max_matches=%3")
                     .arg(request.offset)
                     .arg(request.pageSize + 1)
                     .arg(qMax<qint64>(1000, request.offset + request.pageSize + 1));
}

DataCommitResult writeManticoreRows(Database &db, const TableDefinition &schema,
                                    const QVector<DataRowChange> &changes,
                                    const Cancellation &cancel) {
    DataCommitResult result;
    bool transaction = false, committing = false;
    try {
        if (!manticoreLocalRt(schema.node) || schema.rawSql.isEmpty() || changes.size() > 1000 ||
            std::any_of(schema.columns.cbegin(), schema.columns.cend(),
                        [](const auto &field) { return !manticoreWritableColumn(field); }))
            failEdit(QStringLiteral("Manticore 写入需要本地实时表的完整存储字段和建表定义。"));
        if (changes.isEmpty())
            return result;
        const auto current = readManticoreTable(db, schema.node, cancel, false);
        if (!manticoreLocalRt(current.node) || !sameTableStructure(current, schema))
            failEdit(QStringLiteral("Manticore 表结构已变化，请刷新数据页。"));
        const auto id = findDataColumn(schema, QStringLiteral("id"));
        const auto &idField = schema.columns[id];
        const auto target = manticoreTableName(schema.node);
        const auto columns = quotedColumnNames(schema, K::ManticoreSearch);
        QStringList statements;
        QSet<QString> touchedIds;
        for (const auto &change : changes) {
            if (cancel->load())
                failEdit(QStringLiteral("操作已停止"));
            if (change.state == DataRowState::Clean)
                continue;
            const bool insert = change.state == DataRowState::Inserted;
            const bool erase = change.state == DataRowState::Deleted;
            if (change.values.size() != schema.columns.size() || (!insert && change.original.size() != schema.columns.size()))
                failEdit(QStringLiteral("Manticore 缓存行字段数已变化。"));
            const auto idValue = insert ? change.values[id] : change.original[id];
            const bool explicitId = !insert || (change.touched.contains(id) && !change.defaulted.contains(id));
            QString condition;
            if (explicitId) {
                const auto key = manticoreValue(idValue, idField, true);
                if (touchedIds.contains(key))
                    failEdit(QStringLiteral("同一个文档 ID 在此次更改中出现多次。"));
                touchedIds.insert(key);
                condition = " WHERE `id` = " + key;
                const auto found = checkBoundQuery(
                    db, "SELECT " + columns.join(", ") + " FROM " + target + condition + " LIMIT 2",
                    {}, cancel, {2});
                if (found.truncated || found.cellTruncated || (insert && !found.rows.isEmpty()) ||
                    (!insert && (found.rows.size() != 1 || found.rows.front().size() != change.original.size() ||
                                 !std::equal(found.rows.front().cbegin(), found.rows.front().cend(),
                                             change.original.cbegin(), equalValue))))
                    failEdit(QStringLiteral("Manticore 文档已变化或 ID 已存在，请刷新数据后重试。"));
            }
            if (erase) {
                statements << "DELETE FROM " + target + condition;
                ++result.deleted;
                continue;
            }
            if (!insert && (change.defaulted.contains(id) || !equalValue(idValue, change.values[id])))
                failEdit(QStringLiteral("Manticore 已有文档的 ID 不能修改。"));
            QStringList fields, values;
            for (int i = 0; i < schema.columns.size(); ++i) {
                if (change.defaulted.contains(i) || (insert && !change.touched.contains(i)))
                    continue;
                if (!insert && schema.columns[i].type == "JSON" && !change.touched.contains(i) &&
                    isNullValue(change.values[i]))
                    continue;
                fields << columns[i];
                values << manticoreValue(change.values[i], schema.columns[i]);
            }
            if (fields.isEmpty())
                failEdit(QStringLiteral("请至少填写一个文档字段。"));
            const auto verb = insert ? QStringLiteral("INSERT") : QStringLiteral("REPLACE");
            statements << verb + " INTO " + target + " (" + fields.join(", ") + ") VALUES (" +
                              values.join(", ") + ")";
            if (insert)
                ++result.inserted;
            else
                ++result.updated;
        }
        if (statements.isEmpty())
            return result;
        checkBoundQuery(db, QStringLiteral("BEGIN"), {}, cancel);
        transaction = true;
        for (const auto &statement : statements)
            checkBoundQuery(db, statement, {}, cancel);
        if (cancel->load())
            failEdit(QStringLiteral("操作已停止"));
        committing = true;
        checkBoundQuery(db, QStringLiteral("COMMIT"), {}, cancel);
        return result;
    } catch (const std::exception &error) {
        result.error = QString::fromUtf8(error.what());
        result.cancelled = cancel->load();
        result.inserted = result.updated = result.deleted = 0;
        if (transaction) {
            if (committing && (!db.healthy() || result.cancelled))
                result.commitUnknown = true;
            else {
                try {
                    checkBoundQuery(db, QStringLiteral("ROLLBACK"), {}, cancellation());
                    result.rolledBack = true;
                } catch (...) {
                }
            }
        }
        return result;
    }
}

} // namespace quesail
