#include "data_edit_policy.hpp"

#include "quesail/cql_values.hpp"
#include "quesail/cql_views.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/database_tools.hpp"
#include "quesail/i18n.hpp"

#include <QCryptographicHash>
#include <QDataStream>
#include <QIODevice>
#include <QRegularExpression>
#include <QUuid>
#include <algorithm>

namespace quesail {
namespace {

using K = DatabaseKind;
using namespace data_edit_detail;

QString cqlDataRelationName(const CatalogNode &node, DatabaseKind kind) {
    if (node.schema.isEmpty() || node.object.isEmpty() || node.schema.contains(QChar(0)) ||
        node.object.contains(QChar(0)))
        failEdit(QStringLiteral("请选择带有完整键空间和名称的 CQL 对象。"));
    return quoteIdentifier(node.schema, kind) + '.' + quoteIdentifier(node.object, kind);
}

bool cqlDataScalar(const QString &type) {
    static const QSet<QString> types{
        "text", "varchar", "ascii", "tinyint", "smallint", "int", "bigint",
        "uuid", "timeuuid", "boolean", "float", "double", "blob",
        "date", "time", "timestamp", "inet"
    };
    return types.contains(type);
}

bool cqlDataComplexOrExtended(const QString &type) {
    const QString lower = type.trimmed().toLower();
    if (lower == QLatin1String("decimal") || lower == QLatin1String("varint") ||
        lower == QLatin1String("duration"))
        return true;
    return lower.startsWith(QLatin1String("vector<")) ||
           lower.startsWith(QLatin1String("list<")) ||
           lower.startsWith(QLatin1String("set<")) ||
           lower.startsWith(QLatin1String("map<")) ||
           lower.startsWith(QLatin1String("frozen<"));
}

bool cqlDataEditableType(const QString &type) {
    return cqlDataScalar(type) || cqlDataComplexOrExtended(type);
}

QVariant cqlDataValue(const QVariant &input, const TableColumn &column) {
    if (isNullValue(input))
        failEdit(QStringLiteral("CQL 主键条件必须填写值。"));
    const auto value = input.toString();
    if (column.type == "boolean") {
        if (value.compare("true", Qt::CaseInsensitive) == 0)
            return true;
        if (value.compare("false", Qt::CaseInsensitive) == 0)
            return false;
        failEdit(QStringLiteral("布尔条件请输入 true 或 false。"));
    }
    if (column.type == "blob" && input.userType() != QMetaType::QByteArray) {
        const auto raw = value.startsWith("0x", Qt::CaseInsensitive) ? value.mid(2) : value;
        static const QRegularExpression hex("^(?:[a-fA-F0-9]{2})*$");
        if (!hex.match(raw).hasMatch())
            failEdit(QStringLiteral("BLOB 筛选值需要完整的十六进制字节。"));
        return QByteArray::fromHex(raw.toLatin1());
    }
    const QString lowerType = column.type.trimmed().toLower();
    if (lowerType == QLatin1String("decimal") || lowerType == QLatin1String("varint")) {
        static const QRegularExpression numRe(QStringLiteral(R"(^[+-]?\d+(?:\.\d+)?(?:[eE][+-]?\d+)?$)"));
        if (!numRe.match(value.trimmed()).hasMatch())
            failEdit(QStringLiteral("decimal / varint 字段请输入合法数值。"));
        return value.trimmed();
    }
    if (lowerType == QLatin1String("duration")) {
        static const QRegularExpression durRe(QStringLiteral(R"(^[+-]?\d+mo\d+d\d+ns$)"));
        if (!durRe.match(value.trimmed()).hasMatch())
            failEdit(QStringLiteral("duration 字段格式应如 1mo2d300ns。"));
        return value.trimmed();
    }
    return input;
}

void appendCqlDataBinding(QVector<QVariant> &bindings, const QVariant &value, const TableColumn &column,
                          qint64 &bytes, bool allowNull = false) {
    const auto size = value.userType() == QMetaType::QByteArray
                          ? value.toByteArray().size()
                          : value.toString().toUtf8().size();
    bytes += size;
    if (size > 65536 || bytes > 1024 * 1024)
        failEdit(QStringLiteral("记录超过可提交大小。"));
    bindings << (allowNull && isNullValue(value) ? QVariant{} : cqlDataValue(value, column));
}

void executeCqlDataChange(Database &db, const QString &statement, const QVector<QVariant> &bindings,
                          const Cancellation &cancel, const QString &conflict, bool &submitted,
                          int responseRows = 1) {
    if (cancel->load())
        failEdit(QStringLiteral("操作已停止。"));
    submitted = true;
    const auto outcome = db.executeBound(statement, bindings, {responseRows, 4 * 1024 * 1024, 8192}, cancel);
    if (outcome.cancelled || cancel->load())
        failEdit(QStringLiteral("操作已停止。"));
    if (!outcome.error.isEmpty())
        failEdit(outcome.error);
    if (outcome.rows.isEmpty() || outcome.truncated || outcome.columns.value(0) != "[applied]")
        failEdit(QStringLiteral("服务器未返回明确的 CQL 写入结果。"));
    const bool applied = outcome.rows.front().value(0).toBool();
    for (const auto &row : outcome.rows) {
        if (row.value(0).userType() != QMetaType::Bool || row.value(0).toBool() != applied)
            failEdit(QStringLiteral("服务器未返回明确的 CQL 写入结果。"));
    }
    submitted = false;
    if (!applied)
        failEdit(conflict);
}

struct CqlRowMutation {
    QStringList statements, ttlColumns;
    QString where;
    QVector<QVariant> bindings, keyValues;
};

CqlRowMutation prepareCqlRowMutation(const TableDefinition &schema, const DataRowChange &row,
                                     K kind, const QString &relation, qint64 &bytes) {
    if (!canModifyCqlDataRow(schema, row.original))
        failEdit(QStringLiteral("无法安全核对原始记录。请检查主键，或通过查询页操作此行。"));
    const bool deleting = row.state == DataRowState::Deleted;
    if (!deleting && (row.state != DataRowState::Modified || row.touched.isEmpty() ||
                      row.values.size() != schema.columns.size()))
        failEdit(QStringLiteral("没有可提交的修改。"));
    for (const auto index : row.touched)
        if (index < 0 || index >= schema.columns.size())
            failEdit(QStringLiteral("修改包含无效字段。"));

    CqlRowMutation mutation;
    const auto staticColumns = schema.node.tableProperties.value("cqlStaticColumns").toStringList();
    QStringList assignments, keyConditions, conditions;
    QVector<QVariant> changedValues, originalValues;
    bool hasNonNullCondition = false;
    const auto bytesBefore = bytes;
    for (int index = 0; index < schema.columns.size(); ++index) {
        const auto &column = schema.columns[index];
        const auto name = quoteIdentifier(column.name, kind);
        if (!deleting && row.touched.contains(index)) {
            if (column.primaryKey || !column.protectedReason.isEmpty())
                failEdit(QStringLiteral("数据页无法修改主键、静态字段或复杂类型。"));
            mutation.ttlColumns << "TTL(" + name + ")";
            if (cqlDataComplexOrExtended(column.type)) {
                assignments << name + "=" + cqlValueSql(row.values[index], column.type);
            } else {
                assignments << name + "=?";
                appendCqlDataBinding(changedValues, row.values[index], column, bytes, true);
            }
        }
        if (column.primaryKey) {
            keyConditions << name + "=?";
            appendCqlDataBinding(mutation.keyValues, row.original[index], column, bytes);
        } else if (!staticColumns.contains(column.name)) {
            if (cqlDataComplexOrExtended(column.type)) {
                conditions << name + "=" + cqlValueSql(row.original[index], column.type);
            } else {
                conditions << name + "=?";
                appendCqlDataBinding(originalValues, row.original[index], column, bytes, true);
            }
            hasNonNullCondition |= !isNullValue(row.original[index]);
        }
    }
    mutation.where = " WHERE " + keyConditions.join(" AND ");
    QString ttlClause;
    if (!deleting && row.cqlTtlSeconds) {
        if (*row.cqlTtlSeconds <= 0 || *row.cqlTtlSeconds > 630720000)
            failEdit(QStringLiteral("CQL TTL 须在 1 至 630720000 秒之间。"));
        ttlClause = QStringLiteral(" USING TTL %1").arg(*row.cqlTtlSeconds);
    }
    const auto base = (deleting ? "DELETE FROM " + relation
                                : "UPDATE " + relation + ttlClause + " SET " + assignments.join(", ")) +
                      mutation.where;
    mutation.bindings = changedValues + mutation.keyValues;
    if (conditions.isEmpty()) {
        mutation.statements << base + " IF EXISTS";
        return mutation;
    }

    const auto condition = base + " IF " + conditions.join(" AND ");
    if (hasNonNullCondition) {
        mutation.statements << condition;
        mutation.bindings += originalValues;
        return mutation;
    }
    if (kind != K::ScyllaDb)
        failEdit(QStringLiteral("请通过查询页操作没有非空普通字段的记录。"));
    bytes += bytes - bytesBefore;
    if (bytes > 1024 * 1024)
        failEdit(QStringLiteral("记录超过可提交大小。"));
    mutation.statements << base + " IF EXISTS" << condition;
    mutation.bindings += changedValues + mutation.keyValues + originalValues;
    return mutation;
}

void verifyCqlDataUpdateTtl(Database &db, const CatalogNode &node, const QString &relation,
                            const CqlRowMutation &mutation, const Cancellation &cancel) {
    const auto tableTtl = checkBoundQuery(
        db, "SELECT default_time_to_live FROM system_schema.tables WHERE keyspace_name=? AND table_name=?",
        {node.schema, node.object}, cancel, {2, 4096, 256});
    bool ttlFound = false;
    const auto ttl = tableTtl.rows.value(0).value(0).toInt(&ttlFound);
    if (tableTtl.rows.size() != 1 || !ttlFound)
        failEdit(QStringLiteral("未能确认表的默认 TTL。"));
    if (ttl != 0)
        failEdit(QStringLiteral("表设置了默认 TTL，请在查询页保留过期规则。"));
    const auto fieldTtl = checkBoundQuery(
        db, "SELECT " + mutation.ttlColumns.join(", ") + " FROM " + relation + mutation.where,
        mutation.keyValues, cancel, {2, 64 * 1024, 256});
    if (fieldTtl.rows.size() != 1 || fieldTtl.truncated ||
        fieldTtl.rows.front().size() != mutation.ttlColumns.size())
        failEdit(QStringLiteral("记录已删除或不可读取，请重新加载。"));
    if (std::any_of(fieldTtl.rows.front().cbegin(), fieldTtl.rows.front().cend(),
                    [](const QVariant &value) { return !isNullValue(value); }))
        failEdit(QStringLiteral("字段设置了 TTL，请在查询页保留过期规则。"));
}

QVector<DataFilterTerm> cqlWhereTerms(const TableDefinition &schema, QString expression) {
    expression = dataWhereExpression(K::Cassandra, expression);
    static const QRegularExpression condition(QStringLiteral(
        "\\s*(\"(?:\"\"|[^\"])*\"|[a-zA-Z_][a-zA-Z0-9_]*)\\s*(>=|<=|=|>|<)\\s*('(?:''|[^'])*'|[a-zA-Z0-9_.:+-]+)\\s*"));
    static const QRegularExpression conjunction(R"(\bAND\s+)", QRegularExpression::CaseInsensitiveOption);
    static const QHash<QString, DataFilter> operators{
        {"=", DataFilter::Equal}, {">", DataFilter::Greater}, {">=", DataFilter::AtLeast},
        {"<", DataFilter::Less}, {"<=", DataFilter::AtMost}};
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    constexpr auto anchoredMatch = QRegularExpression::AnchorAtOffsetMatchOption;
#else
    constexpr auto anchoredMatch = QRegularExpression::AnchoredMatchOption; // qt5-compat-allow: Qt 5.15 fallback
#endif
    QVector<DataFilterTerm> terms;
    qsizetype position = 0;
    while (position < expression.size()) {
        const auto match = condition.match(expression, position, QRegularExpression::NormalMatch, anchoredMatch);
        if (!match.hasMatch() || terms.size() >= maxDataFilterTerms)
            failEdit(QStringLiteral("请输入用 AND 连接的 CQL 主键条件，例如 partition_id = 42 AND event_id >= 10。"));
        auto column = match.captured(1);
        column = column.startsWith('"') ? column.mid(1, column.size() - 2).replace("\"\"", "\"")
                                        : column.toLower();
        auto value = match.captured(3);
        if (value.startsWith('\''))
            value = value.mid(1, value.size() - 2).replace("''", "'");
        else if (value.compare("NULL", Qt::CaseInsensitive) == 0)
            failEdit(QStringLiteral("CQL 主键条件必须填写非空值。"));
        findDataColumn(schema, column);
        terms << DataFilterTerm{column, operators.value(match.captured(2)), value};
        position = match.capturedEnd();
        if (position >= expression.size())
            break;
        const auto separator = conjunction.match(expression, position, QRegularExpression::NormalMatch, anchoredMatch);
        if (!separator.hasMatch() || separator.capturedEnd() >= expression.size())
            failEdit(QStringLiteral("CQL 主键条件使用 AND 连接。"));
        position = separator.capturedEnd();
    }
    return terms;
}

} // namespace

namespace data_edit_detail {

bool canInsertCqlRow(const ConnectionProfile &profile, const TableDefinition &schema) {
    if (profile.readOnly || profile.http.enabled || schema.node.kind != "table" ||
        schema.node.tableProperties.value("scyllaCdcLog").toBool() ||
        schema.node.schema.isEmpty() || isSystemKeyspace(schema.node.schema) ||
        QUuid(schema.node.key).isNull())
        return false;
    bool primaryKey = false;
    for (const auto &column : schema.columns) {
        if (column.type == "counter")
            return false;
        if (column.primaryKey) {
            if (!cqlDataScalar(column.type))
                return false;
            primaryKey = true;
        }
    }
    return primaryKey;
}

bool canModifyCqlRow(const ConnectionProfile &profile, const TableDefinition &schema) {
    const auto staticColumns = schema.node.tableProperties.value("cqlStaticColumns").toStringList();
    return canInsertCqlRow(profile, schema) &&
           std::all_of(schema.columns.cbegin(), schema.columns.cend(), [&](const TableColumn &column) {
               return staticColumns.contains(column.name) ||
                      (column.primaryKey ? cqlDataScalar(column.type) : cqlDataEditableType(column.type));
           });
}

QString cqlDataIdentity(Database &db, const CatalogNode &node, const Cancellation &cancel) {
    if (node.kind != "table" && node.kind != "view")
        failEdit(QStringLiteral("请选择 CQL 表或物化视图"));
    cqlDataRelationName(node, K::Cassandra);
    const auto sql = node.kind == "table"
                         ? "SELECT id FROM system_schema.tables WHERE keyspace_name=? AND table_name=?"
                         : "SELECT id FROM system_schema.views WHERE keyspace_name=? AND view_name=?";
    const auto result = checkBoundQuery(db, sql, {node.schema, node.object}, cancel, {2, 4096, 256});
    const auto identity = QUuid(result.rows.value(0).value(0).toString());
    if (result.truncated || result.cellTruncated || result.rows.size() != 1 || identity.isNull() ||
        (!node.key.isEmpty() && QUuid(node.key) != identity))
        failEdit(QStringLiteral("表或物化视图已变化，请刷新目录后重新打开。"));
    return identity.toString(QUuid::WithoutBraces);
}

TableDefinition readCqlDataTable(Database &db, const ConnectionProfile &profile, CatalogNode node,
                                 const QString &identity, const Cancellation &cancel) {
    auto folder = node;
    folder.kind = QStringLiteral("columns");
    const auto result = loadCatalog(db, profile, folder, cancel);
    if (result.cancelled || cancel->load())
        failEdit(QStringLiteral("操作已停止"));
    if (!result.error.isEmpty())
        failEdit(result.error);
    if (result.truncated || result.nodes.isEmpty() || result.nodes.size() > 1024)
        failEdit(QStringLiteral("未能完整读取 CQL 字段，请确认表及其访问权限。"));
    QVector<CatalogNode> partition, clustering, remaining;
    for (const auto &column : result.nodes) {
        const auto role = column.tableProperties.value("cqlColumnKind").toString();
        if (role == "partition_key")
            partition << column;
        else if (role == "clustering")
            clustering << column;
        else
            remaining << column;
    }
    if (partition.isEmpty())
        failEdit(QStringLiteral("未能确定此对象的分区键。"));
    const auto comparePosition = [](const CatalogNode &left, const CatalogNode &right) {
        return left.tableProperties.value("cqlColumnPosition").toInt() <
               right.tableProperties.value("cqlColumnPosition").toInt();
    };
    std::sort(partition.begin(), partition.end(), comparePosition);
    std::sort(clustering.begin(), clustering.end(), comparePosition);

    TableDefinition schema;
    schema.exists = true;
    schema.node = std::move(node);
    schema.node.key = identity;
    if (isScyllaCdcLog(profile.driver, schema.node.object, result.nodes))
        schema.node.tableProperties["scyllaCdcLog"] = true;
    QStringList partitionFields, clusteringFields;
    QVariantMap keyOrder;
    for (const auto &item : partition)
        partitionFields << item.name;
    for (const auto &item : clustering) {
        clusteringFields << item.name;
        keyOrder[item.name] = item.tableProperties.value("cqlColumnOrder");
    }
    schema.node.tableProperties["cqlPartitionFields"] = partitionFields;
    schema.node.tableProperties["cqlClusteringFields"] = clusteringFields;
    schema.node.tableProperties["cqlClusteringOrder"] = keyOrder;
    auto all = partition;
    all << clustering << remaining;
    const int keyCount = int(partition.size() + clustering.size());
    QStringList staticColumns;
    for (int pos = 0; pos < all.size(); ++pos) {
        const auto &item = all.at(pos);
        TableColumn column;
        column.originalName = column.name = item.name;
        column.type = item.tableProperties.value("cqlColumnType").toString();
        if (column.name.isEmpty() || column.type.isEmpty())
            failEdit(QStringLiteral("CQL 字段目录不完整。"));
        if (item.tableProperties.value("cqlColumnKind").toString() == "static") {
            column.protectedReason = QStringLiteral("静态字段作用于整个分区，请在查询中显式编辑。");
            staticColumns << column.name;
        } else if (pos < keyCount ? !cqlDataScalar(column.type) : !cqlDataEditableType(column.type)) {
            column.protectedReason = QStringLiteral("此字段类型请通过 CQL 字面量写入。");
        }
        if (pos < keyCount) {
            column.primaryKey = pos + 1;
            column.nullable = false;
        }
        schema.columns << std::move(column);
    }
    schema.node.tableProperties["cqlStaticColumns"] = staticColumns;
    schema.node.tableProperties["cqlBatchExistenceCheck"] = profile.driver == K::ScyllaDb;
    return schema;
}

DataCommitResult insertCqlDataRow(const ConnectionProfile &profile, const TableDefinition &schema,
                                  const DataRowChange &row, const Cancellation &cancel) {
    DataCommitResult result;
    bool submitted = false;
    try {
        if (!canInsertCqlRow(profile, schema))
            failEdit(QStringLiteral("当前 CQL 表无法在数据页新增记录。"));
        if (row.values.size() != schema.columns.size())
            failEdit(QStringLiteral("新增记录的字段不完整。"));
        for (const auto index : row.touched)
            if (index < 0 || index >= schema.columns.size())
                failEdit(QStringLiteral("新增记录包含无效字段。"));
        QStringList columns, markers;
        QVector<QVariant> bindings;
        qint64 bytes = 0;
        for (int index = 0; index < schema.columns.size(); ++index) {
            const auto &column = schema.columns[index];
            const auto &value = row.values[index];
            const bool provided = row.touched.contains(index);
            if (column.primaryKey && (!provided || isNullValue(value)))
                failEdit(quesail::trText(QStringLiteral("请填写完整主键字段 %1。")).arg(column.name));
            if (!provided || isNullValue(value))
                continue;
            if (!column.protectedReason.isEmpty() ||
                (column.primaryKey ? !cqlDataScalar(column.type) : !cqlDataEditableType(column.type)))
                failEdit(quesail::trText(QStringLiteral("字段 %1 需要使用查询页写入。")).arg(column.name));
            columns << quoteIdentifier(column.name, profile.driver);
            if (!column.primaryKey && cqlDataComplexOrExtended(column.type)) {
                markers << cqlValueSql(cqlDataValue(value, column), column.type);
            } else {
                markers << "?";
                appendCqlDataBinding(bindings, value, column, bytes);
            }
        }
        if (cancel->load())
            failEdit(QStringLiteral("操作已停止。"));
        auto target = profile;
        target.database.clear();
        target.advanced.initialSql.clear();
        const auto db = connectDatabase(target);
        const auto identity = cqlDataIdentity(*db, schema.node, cancel);
        const auto current = readCqlDataTable(*db, target, schema.node, identity, cancel);
        if (current.columns != schema.columns ||
            current.node.tableProperties.value("cqlStaticColumns") !=
                schema.node.tableProperties.value("cqlStaticColumns"))
            failEdit(QStringLiteral("表结构已变化。请重新加载后新增记录。"));
        if (cancel->load())
            failEdit(QStringLiteral("操作已停止。"));
        QString ttlClause;
        if (row.cqlTtlSeconds) {
            if (*row.cqlTtlSeconds <= 0 || *row.cqlTtlSeconds > 630720000)
                failEdit(QStringLiteral("CQL TTL 须在 1 至 630720000 秒之间。"));
            ttlClause = QStringLiteral(" USING TTL %1").arg(*row.cqlTtlSeconds);
        }
        const auto statement = "INSERT INTO " + cqlDataRelationName(current.node, profile.driver) +
                               " (" + columns.join(", ") + ") VALUES (" + markers.join(", ") +
                               ") IF NOT EXISTS" + ttlClause;
        executeCqlDataChange(*db, statement, bindings, cancel,
                             QStringLiteral("此主键已存在，新增记录未写入。"), submitted);
        result.inserted = 1;
    } catch (const std::exception &error) {
        result.cancelled = cancel->load();
        result.error = QString::fromUtf8(error.what());
        result.commitUnknown = submitted;
    }
    return result;
}

DataCommitResult modifyCqlDataRows(const ConnectionProfile &profile, const TableDefinition &schema,
                                   const QVector<DataRowChange> &changes, const Cancellation &cancel) {
    DataCommitResult result;
    bool submitted = false;
    try {
        if (!canModifyCqlRow(profile, schema))
            failEdit(QStringLiteral("当前 CQL 表无法在数据页修改或删除记录。"));
        if (changes.isEmpty() || changes.size() > maxCqlDeleteRows)
            failEdit(quesail::trText(QString("每次最多提交 %1 条同分区删除记录。")).arg(maxCqlDeleteRows));
        const bool deleting = changes.front().state == DataRowState::Deleted;
        if (changes.size() > 1) {
            QVector<QVector<QVariant>> rows;
            for (const auto &change : changes) {
                if (change.state != DataRowState::Deleted)
                    failEdit(QStringLiteral("请单独提交新增或修改的 CQL 记录。"));
                rows << change.original;
            }
            if (!cqlDataRowsSharePartition(schema, rows))
                failEdit(QStringLiteral("请选择同一个分区内带有完整主键的不同记录。"));
        }
        const auto relation = cqlDataRelationName(schema.node, profile.driver);
        qint64 bytes = 0;
        QStringList statements;
        QVector<QVariant> bindings;
        CqlRowMutation latest;
        for (const auto &row : changes) {
            latest = prepareCqlRowMutation(schema, row, profile.driver, relation, bytes);
            statements += latest.statements;
            bindings += latest.bindings;
        }

        if (cancel->load())
            failEdit(QStringLiteral("操作已停止。"));
        auto target = profile;
        target.database.clear();
        target.advanced.initialSql.clear();
        const auto db = connectDatabase(target);
        const auto identity = cqlDataIdentity(*db, schema.node, cancel);
        const auto current = readCqlDataTable(*db, target, schema.node, identity, cancel);
        for (const auto *key : {"cqlStaticColumns", "cqlPartitionFields"}) {
            if (current.node.tableProperties.value(key) != schema.node.tableProperties.value(key))
                failEdit(QStringLiteral("表结构已变化，请重新加载。"));
        }
        if (current.columns != schema.columns)
            failEdit(QStringLiteral("表结构已变化，请重新加载。"));
        if (!deleting && !changes.front().cqlTtlSeconds.has_value())
            verifyCqlDataUpdateTtl(*db, current.node, relation, latest, cancel);
        const auto statement = statements.size() == 1
                                   ? statements.front()
                                   : "BEGIN BATCH " + statements.join("; ") + "; APPLY BATCH";
        executeCqlDataChange(*db, statement, bindings, cancel,
                             QStringLiteral("记录已被修改或删除，请重新加载后再提交。"), submitted,
                             int(statements.size()));
        if (deleting)
            result.deleted = int(changes.size());
        else
            result.updated = 1;
    } catch (const std::exception &error) {
        result.cancelled = cancel->load();
        result.error = QString::fromUtf8(error.what());
        result.commitUnknown = submitted;
    }
    return result;
}

CqlDataQuery cqlDataQuery(const ConnectionProfile &profile, const TableDefinition &schema,
                          const DataPageRequest &request) {
    if (!request.filters.isEmpty() && request.matchAny)
        failEdit(QStringLiteral("CQL 数据页使用 AND 组合主键条件。"));
    if (request.filters.size() > maxDataFilterTerms || request.order.size() > maxDataSortTerms)
        failEdit(QStringLiteral("筛选或排序字段数量超出上限。"));
    const auto partition = schema.node.tableProperties.value("cqlPartitionFields").toStringList();
    const auto clustering = schema.node.tableProperties.value("cqlClusteringFields").toStringList();
    const auto clusteringOrder = schema.node.tableProperties.value("cqlClusteringOrder").toMap();
    auto filters = request.filterExpression.isEmpty()
                       ? request.filters
                       : cqlWhereTerms(schema, request.filterExpression);
    if (filters.isEmpty() && request.filter != DataFilter::None) {
        if (request.filterColumn < 0 || request.filterColumn >= schema.columns.size())
            failEdit(QStringLiteral("筛选字段无效"));
        filters << DataFilterTerm{schema.columns.at(request.filterColumn).name, request.filter,
                                  request.filterValue};
    }
    auto order = request.order;
    if (order.isEmpty() && request.sortColumn >= 0) {
        if (request.sortColumn >= schema.columns.size())
            failEdit(QStringLiteral("排序字段无效"));
        order << DataSortTerm{schema.columns.at(request.sortColumn).name, request.descending};
    }
    CqlDataQuery query;
    QStringList predicates;
    QSet<QString> equalities;
    QHash<QString, int> bounds;
    for (const auto &filter : filters) {
        const auto column = schema.columns.at(findDataColumn(schema, filter.column));
        if (!column.primaryKey || !cqlDataScalar(column.type))
            failEdit(QStringLiteral("此字段的类型不支持 CQL 主键筛选。"));
        QString operation;
        int bound = 0;
        switch (filter.operation) {
        case DataFilter::Equal: operation = "="; bound = 4; break;
        case DataFilter::Greater: operation = ">"; bound = 1; break;
        case DataFilter::AtLeast: operation = ">="; bound = 1; break;
        case DataFilter::Less: operation = "<"; bound = 2; break;
        case DataFilter::AtMost: operation = "<="; bound = 2; break;
        default: failEdit(QStringLiteral("CQL 数据页可使用等于和范围条件。"));
        }
        if (partition.contains(filter.column) && bound != 4)
            failEdit(QStringLiteral("分区字段只能使用等于条件。"));
        const auto previous = bounds.value(filter.column);
        if ((previous & bound) || (previous && (bound == 4 || previous == 4)))
            failEdit(QStringLiteral("同一字段只能使用一项等于条件，或一组上下界条件。"));
        bounds[filter.column] = previous | bound;
        if (bound == 4)
            equalities.insert(filter.column);
        predicates << quoteIdentifier(filter.column, profile.driver) + " " + operation + " ?";
        query.bindings << cqlDataValue(filter.value, column);
    }
    if ((!predicates.isEmpty() || !order.isEmpty()) &&
        !std::all_of(partition.cbegin(), partition.cend(),
                     [&](const QString &column) { return equalities.contains(column); }))
        failEdit(QStringLiteral("请为每个分区字段填写等于条件。"));
    bool previousEqual = true;
    for (const auto &column : clustering) {
        if (bounds.contains(column) && !previousEqual)
            failEdit(QStringLiteral("聚簇字段筛选需按键顺序填写，范围前的字段需使用等于。"));
        previousEqual = previousEqual && equalities.contains(column);
    }
    QStringList ordering;
    if (!order.isEmpty()) {
        int position = 0;
        while (position < clustering.size() && clustering.at(position) != order.front().column &&
               equalities.contains(clustering.at(position)))
            ++position;
        const auto naturalDesc = [&](const QString &column) {
            return clusteringOrder.value(column).toString().compare("desc", Qt::CaseInsensitive) == 0;
        };
        const bool reversed = order.front().descending != naturalDesc(order.front().column);
        for (const auto &key : order) {
            if (position >= clustering.size() || key.column != clustering.at(position++))
                failEdit(QStringLiteral("请依照聚簇键顺序选择排序字段。"));
            if ((key.descending != naturalDesc(key.column)) != reversed)
                failEdit(QStringLiteral("排序方向需与表的聚簇顺序全部一致，或全部反向。"));
            ordering << quoteIdentifier(key.column, profile.driver) + (key.descending ? " DESC" : " ASC");
        }
    }
    query.sql = "SELECT " + quotedColumnNames(schema, profile.driver).join(", ") + " FROM " +
                cqlDataRelationName(schema.node, profile.driver);
    if (!predicates.isEmpty())
        query.sql += " WHERE " + predicates.join(" AND ");
    if (!ordering.isEmpty())
        query.sql += " ORDER BY " + ordering.join(", ");
    return query;
}

QByteArray cqlQueryFingerprint(const ConnectionProfile &p, const TableDefinition &schema,
                               const CqlDataQuery &query, const DataPageRequest &request) {
    QByteArray description;
    QDataStream stream(&description, QIODevice::WriteOnly);
    stream << p.id << p.host << p.port << p.user << p.database << static_cast<int>(p.driver)
           << schema.node.key << query.sql << query.bindings << request.pageSize;
    return QCryptographicHash::hash(description, QCryptographicHash::Sha256);
}

} // namespace data_edit_detail

TableDefinition readCqlDataSchema(Database &database, const ConnectionProfile &profile,
                                  const CatalogNode &node, const Cancellation &cancel) {
    if (!isCqlFamily(profile.driver))
        failEdit(QStringLiteral("此连接没有 CQL 表目录。"));
    const auto identity = cqlDataIdentity(database, node, cancel);
    return readCqlDataTable(database, profile, node, identity, cancel);
}

DataCommitResult appendCqlRows(Database &database, const ConnectionProfile &profile,
                               const TableDefinition &schema, const QVector<DataRowChange> &rows,
                               const Cancellation &cancel) {
    DataCommitResult result;
    bool submitted = false;
    try {
        if (!isCqlFamily(profile.driver) || !canInsertCqlRow(profile, schema))
            failEdit(QStringLiteral("请选择具有完整主键的 CQL 普通表。"));
        const auto relation = cqlDataRelationName(schema.node, profile.driver);
        const auto partitionFields = schema.node.tableProperties.value("cqlPartitionFields").toStringList();
        struct Insert {
            QString statement;
            QStringList partition;
        };
        QVector<Insert> inserts;
        inserts.reserve(rows.size());
        QSet<QStringList> keys;
        for (const auto &row : rows) {
            if (cancel->load())
                failEdit(QStringLiteral("操作已停止。"));
            if (row.values.size() != schema.columns.size())
                failEdit(QStringLiteral("CQL 导入行字段数量不一致。"));
            QStringList columns, values, partition, primaryKey;
            for (int index = 0; index < schema.columns.size(); ++index) {
                const auto &column = schema.columns[index];
                const bool present = row.touched.contains(index) && !isNullValue(row.values[index]);
                if (column.primaryKey && !present)
                    failEdit(quesail::trText(QStringLiteral("CQL 导入需要完整主键，缺少 %1。")).arg(column.name));
                if (!present)
                    continue;
                if (!column.protectedReason.isEmpty() ||
                    (column.primaryKey ? !cqlDataScalar(column.type) : !cqlDataEditableType(column.type)))
                    failEdit(quesail::trText(QStringLiteral("字段 %1 需要使用原生 CQL 导入。")).arg(column.name));
                const auto value = cqlValueSql(cqlDataValue(row.values[index], column), column.type);
                columns << quoteIdentifier(column.name, profile.driver);
                values << value;
                if (column.primaryKey)
                    primaryKey << value;
                if (partitionFields.contains(column.name))
                    partition << value;
            }
            if (partition.size() != partitionFields.size() || partition.isEmpty() || keys.contains(primaryKey))
                failEdit(QStringLiteral("CQL 导入文件包含不完整分区键或重复主键。"));
            keys.insert(primaryKey);
            const auto statement = "INSERT INTO " + relation + " (" + columns.join(", ") +
                                   ") VALUES (" + values.join(", ") + ") IF NOT EXISTS";
            if (statement.toUtf8().size() > 1024 * 1024)
                failEdit(QStringLiteral("单条 CQL 导入记录超过 1 MiB。"));
            inserts << Insert{statement, partition};
        }
        if (inserts.isEmpty())
            failEdit(QStringLiteral("CSV 中没有可导入的记录。"));
        const auto current = readCqlDataSchema(database, profile, schema.node, cancel);
        if (current.columns != schema.columns ||
            current.node.tableProperties.value("cqlPartitionFields") !=
                schema.node.tableProperties.value("cqlPartitionFields"))
            failEdit(QStringLiteral("CQL 表已变化，请重新读取。"));
        for (qsizetype first = 0; first < inserts.size();) {
            if (cancel->load())
                failEdit(QStringLiteral("操作已停止。"));
            cqlDataIdentity(database, schema.node, cancel);
            QStringList statements{inserts[first].statement};
            auto frameBytes = inserts[first].statement.toUtf8().size();
            auto end = first + 1;
            while (end < inserts.size() && end - first < maxCqlDeleteRows &&
                   inserts[end].partition == inserts[first].partition) {
                const auto nextBytes = inserts[end].statement.toUtf8().size() + 2;
                if (frameBytes + nextBytes > 64 * 1024)
                    break;
                statements << inserts[end].statement;
                frameBytes += nextBytes;
                ++end;
            }
            const auto statement = statements.size() == 1
                                       ? statements.front()
                                       : "BEGIN BATCH " + statements.join("; ") + "; APPLY BATCH";
            executeCqlDataChange(database, statement, {}, cancel,
                                 QStringLiteral("目标分区中已有相同主键，当前批次未写入。"), submitted,
                                 int(statements.size()));
            result.inserted += int(end - first);
            first = end;
        }
    } catch (const std::exception &error) {
        result.cancelled = cancel->load();
        result.error = QString::fromUtf8(error.what());
        result.commitUnknown = submitted;
    }
    return result;
}

bool cqlDataFilterColumn(const TableDefinition &schema, const QString &name) {
    const auto field = std::find_if(schema.columns.cbegin(), schema.columns.cend(),
                                    [&](const auto &column) { return column.name == name; });
    return field != schema.columns.cend() && field->primaryKey > 0 && cqlDataScalar(field->type);
}

bool canModifyCqlDataRow(const TableDefinition &schema, const QVector<QVariant> &values) {
    if (values.size() != schema.columns.size())
        return false;
    const auto keys = primaryKeyColumns(schema);
    if (keys.isEmpty() ||
        std::any_of(keys.cbegin(), keys.cend(), [&](int index) { return isNullValue(values[index]); }))
        return false;
    if (schema.node.tableProperties.value("cqlBatchExistenceCheck").toBool())
        return true;
    const auto staticColumns = schema.node.tableProperties.value("cqlStaticColumns").toStringList();
    bool hasRegularColumns = false;
    for (int i = 0; i < schema.columns.size(); ++i) {
        const auto &column = schema.columns[i];
        if (column.primaryKey || staticColumns.contains(column.name))
            continue;
        if (!isNullValue(values[i]))
            return true;
        hasRegularColumns = true;
    }
    return !hasRegularColumns;
}

bool cqlDataRowsSharePartition(const TableDefinition &schema, const QVector<QVector<QVariant>> &rows) {
    if (rows.isEmpty())
        return false;
    const auto partition = schema.node.tableProperties.value("cqlPartitionFields").toStringList();
    if (partition.isEmpty())
        return false;
    const auto keys = primaryKeyColumns(schema);
    QVector<int> partitionIndexes;
    for (const auto index : keys)
        if (partition.contains(schema.columns[index].name))
            partitionIndexes << index;
    if (partitionIndexes.size() != partition.size())
        return false;
    QVector<QVector<QVariant>> identities;
    for (const auto &row : rows) {
        if (!canModifyCqlDataRow(schema, row))
            return false;
        for (const auto index : partitionIndexes)
            if (row[index] != rows.front()[index])
                return false;
        QVector<QVariant> key;
        for (const auto index : keys)
            key << row[index];
        if (identities.contains(key))
            return false;
        identities << std::move(key);
    }
    return true;
}

bool cqlDataSortColumn(const TableDefinition &schema, const QString &name) {
    return schema.node.tableProperties.value("cqlClusteringFields").toStringList().contains(name);
}

} // namespace quesail
