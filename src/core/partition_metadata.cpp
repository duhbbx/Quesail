// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/partition_spec.hpp"
#include "postgres_catalog_version.hpp"
#include "quesail/database.hpp"
#include "quesail/i18n.hpp"

#include <QMap>
#include <QRegularExpression>

namespace quesail {
namespace {

constexpr int kPartitionCatalogLimit = 4000;
constexpr qint64 kPartitionCatalogBytes = 12LL * 1024 * 1024;
constexpr int kPartitionCellBytes = 65536;

QString sqlSingleQuote(QString s) {
    s.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QLatin1Char('\'') + s + QLatin1Char('\'');
}

QString formatBytesCompact(qint64 bytes) {
    if (bytes < 0)
        return {};
    if (bytes < 1024)
        return QStringLiteral("%1 B").arg(bytes);
    if (bytes < 1024LL * 1024)
        return QStringLiteral("%1 KB").arg(double(bytes) / 1024.0, 0, 'f', 1);
    if (bytes < 1024LL * 1024 * 1024)
        return QStringLiteral("%1 MB").arg(double(bytes) / (1024.0 * 1024.0), 0, 'f', 1);
    return QStringLiteral("%1 GB").arg(double(bytes) / (1024.0 * 1024.0 * 1024.0), 0, 'f', 2);
}

QString formatPartitionDetail(const TablePartitionItem& item) {
    QStringList parts;
    const QString bound = formatPartitionBoundDisplay(item);
    if (!bound.isEmpty())
        parts.append(bound);
    if (item.estimatedRows >= 0)
        parts.append(quesail::trText(QStringLiteral("%1 行")).arg(item.estimatedRows));
    const QString sizeStr = formatBytesCompact(item.dataBytes);
    if (!sizeStr.isEmpty())
        parts.append(sizeStr);
    return parts.join(QStringLiteral(" · "));
}

bool isMySqlMeta(DatabaseKind d) {
    return isMySqlFamily(d) || d == DatabaseKind::GreatSql || d == DatabaseKind::GoldenDb ||
           d == DatabaseKind::TdSql || d == DatabaseKind::PolarDbMySql || d == DatabaseKind::PolarDbX;
}

bool isPgMeta(DatabaseKind d) {
    return usesNativePostgres(d) || usesPostgresJdbcBindings(d) || usesGaussCatalog(d) ||
           d == DatabaseKind::CockroachDb || d == DatabaseKind::YugabyteDb || d == DatabaseKind::TimescaleDb;
}

bool isOracleOrDmMeta(DatabaseKind d) {
    return usesOracleSql(d) || d == DatabaseKind::Dameng;
}

QueryResult runMetaQuery(Database& db, const QString& sql, const Cancellation& cancel, bool tolerateError = false) {
    const auto res = db.execute(sql, {kPartitionCatalogLimit, kPartitionCatalogBytes, kPartitionCellBytes}, cancel);
    if (res.cancelled)
        return res;
    if (!res.error.isEmpty() && !tolerateError)
        throw std::runtime_error(res.error.toStdString());
    return res;
}

qint64 toNonNegLong(const QVariant& v) {
    if (v.isNull())
        return -1;
    bool ok = false;
    const qint64 n = v.toLongLong(&ok);
    return (ok && n >= 0) ? n : -1;
}

void parsePgPartKeyDef(const QString& def, TablePartitionSpec& spec) {
    const QString trimmed = def.trimmed();
    static const QRegularExpression rx(QStringLiteral(R"(^(RANGE|LIST|HASH)\s*\((.*)\)\s*$)"),
                                       QRegularExpression::CaseInsensitiveOption | QRegularExpression::DotMatchesEverythingOption);
    const auto m = rx.match(trimmed);
    if (!m.hasMatch()) {
        spec.strategy = PartitionStrategy::CustomRaw;
        spec.keyExpression = trimmed;
        return;
    }
    spec.strategy = partitionStrategyFromKey(m.captured(1));
    spec.keyExpression = m.captured(2).trimmed();
    const QStringList parts = spec.keyExpression.split(QLatin1Char(','), Qt::SkipEmptyParts);
    for (QString col : parts) {
        col = col.trimmed();
        if (col.startsWith(QLatin1Char('"')) && col.endsWith(QLatin1Char('"')) && col.size() >= 2)
            col = col.mid(1, int(col.size()) - 2).replace(QStringLiteral("\"\""), QStringLiteral("\""));
        if (!col.isEmpty())
            spec.keyColumns.append(col);
    }
}

void populatePgBoundFromExpr(const QString& expr, TablePartitionItem& item) {
    const QString t = expr.trimmed();
    item.rawBoundExpr = t;
    if (t.compare(QStringLiteral("DEFAULT"), Qt::CaseInsensitive) == 0) {
        item.boundKind = PartitionBoundKind::Default;
        return;
    }
    static const QRegularExpression rangeRx(
        QStringLiteral(R"(FOR\s+VALUES\s+FROM\s*\((.*)\)\s+TO\s*\((.*)\))"),
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::DotMatchesEverythingOption);
    if (const auto m = rangeRx.match(t); m.hasMatch()) {
        item.boundKind = PartitionBoundKind::RangeFromTo;
        item.lowerBound = m.captured(1).trimmed();
        item.upperBound = m.captured(2).trimmed();
        return;
    }
    static const QRegularExpression listRx(
        QStringLiteral(R"(FOR\s+VALUES\s+IN\s*\((.*)\))"),
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::DotMatchesEverythingOption);
    if (const auto m = listRx.match(t); m.hasMatch()) {
        item.boundKind = PartitionBoundKind::ListValues;
        item.listValues = m.captured(1).trimmed();
        return;
    }
    static const QRegularExpression hashRx(
        QStringLiteral(R"(FOR\s+VALUES\s+WITH\s*\(\s*modulus\s+(\d+)\s*,\s*remainder\s+(\d+)\s*\))"),
        QRegularExpression::CaseInsensitiveOption);
    if (const auto m = hashRx.match(t); m.hasMatch()) {
        item.boundKind = PartitionBoundKind::HashModulus;
        item.modulus = m.captured(1).toInt();
        item.remainder = m.captured(2).toInt();
        return;
    }
    item.boundKind = PartitionBoundKind::Raw;
}

TablePartitionSpec readMySqlSpec(Database& db, const CatalogNode& tableNode, const Cancellation& cancel) {
    TablePartitionSpec spec;
    const QString schema = tableNode.database.isEmpty() ? tableNode.schema : tableNode.database;
    const QString sql = QStringLiteral(
                            "SELECT PARTITION_NAME, SUBPARTITION_NAME, PARTITION_ORDINAL_POSITION, "
                            "SUBPARTITION_ORDINAL_POSITION, PARTITION_METHOD, SUBPARTITION_METHOD, "
                            "PARTITION_EXPRESSION, SUBPARTITION_EXPRESSION, PARTITION_DESCRIPTION, "
                            "TABLE_ROWS, DATA_LENGTH, INDEX_LENGTH, TABLESPACE_NAME, PARTITION_COMMENT "
                            "FROM information_schema.PARTITIONS "
                            "WHERE TABLE_SCHEMA = %1 AND TABLE_NAME = %2 AND PARTITION_NAME IS NOT NULL "
                            "ORDER BY PARTITION_ORDINAL_POSITION, SUBPARTITION_ORDINAL_POSITION, PARTITION_NAME")
                            .arg(sqlSingleQuote(schema), sqlSingleQuote(tableNode.object));
    const auto res = runMetaQuery(db, sql, cancel);
    if (res.cancelled || res.rows.isEmpty())
        return spec;

    QMap<QString, int> topIndexByName;
    for (int r = 0; r < int(res.rows.size()); ++r) {
        const auto& row = res.rows.at(r);
        const QString pName = row.value(0).toString();
        const QString subName = row.value(1).toString();
        const int pPos = row.value(2).toInt();
        const int subPos = row.value(3).toInt();
        const QString pMethod = row.value(4).toString().trimmed();
        const QString subMethod = row.value(5).toString().trimmed();
        const QString pExpr = row.value(6).toString().trimmed();
        const QString subExpr = row.value(7).toString().trimmed();
        const QString pDesc = row.value(8).toString().trimmed();
        const qint64 rows = toNonNegLong(row.value(9));
        const qint64 dataBytes = toNonNegLong(row.value(10));
        const qint64 indexBytes = toNonNegLong(row.value(11));
        const QString ts = row.value(12).toString().trimmed();
        const QString comment = row.value(13).toString();

        if (!spec.enabled) {
            spec.enabled = true;
            spec.strategy = partitionStrategyFromKey(pMethod);
            spec.keyExpression = pExpr;
            if (!subMethod.isEmpty()) {
                spec.subpartitionStrategy = partitionStrategyFromKey(subMethod);
                spec.subpartitionExpression = subExpr;
            }
        }

        if (!topIndexByName.contains(pName)) {
            TablePartitionItem item;
            item.originalName = item.name = pName;
            item.schema = schema;
            item.ordinalPosition = pPos;
            item.tablespace = ts;
            item.comment = comment;
            if (spec.strategy == PartitionStrategy::List || spec.strategy == PartitionStrategy::ListColumns) {
                item.boundKind = PartitionBoundKind::ListValues;
                item.listValues = pDesc;
            } else if (spec.strategy == PartitionStrategy::Hash || spec.strategy == PartitionStrategy::LinearHash ||
                       spec.strategy == PartitionStrategy::Key || spec.strategy == PartitionStrategy::LinearKey) {
                item.boundKind = PartitionBoundKind::AutoHash;
            } else {
                item.boundKind = PartitionBoundKind::LessThan;
                item.upperBound = pDesc;
            }
            item.estimatedRows = rows;
            item.dataBytes = dataBytes;
            item.indexBytes = indexBytes;
            topIndexByName.insert(pName, int(spec.partitions.size()));
            spec.partitions.append(item);
        }

        if (!subName.isEmpty()) {
            TablePartitionItem& parent = spec.partitions[topIndexByName.value(pName)];
            parent.isSubpartitioned = true;
            TablePartitionItem sub;
            sub.originalName = sub.name = subName;
            sub.schema = schema;
            sub.ordinalPosition = subPos;
            sub.boundKind = PartitionBoundKind::AutoHash;
            sub.tablespace = ts;
            sub.comment = comment;
            sub.estimatedRows = rows;
            sub.dataBytes = dataBytes;
            sub.indexBytes = indexBytes;
            parent.subpartitions.append(sub);
            if (int(parent.subpartitions.size()) > 1) {
                if (rows >= 0)
                    parent.estimatedRows = (parent.estimatedRows < 0 ? 0 : parent.estimatedRows) + rows;
                if (dataBytes >= 0)
                    parent.dataBytes = (parent.dataBytes < 0 ? 0 : parent.dataBytes) + dataBytes;
                if (indexBytes >= 0)
                    parent.indexBytes = (parent.indexBytes < 0 ? 0 : parent.indexBytes) + indexBytes;
            }
        }
    }
    if (spec.strategy == PartitionStrategy::Hash || spec.strategy == PartitionStrategy::LinearHash ||
        spec.strategy == PartitionStrategy::Key || spec.strategy == PartitionStrategy::LinearKey) {
        spec.hashPartitionCount = int(spec.partitions.size());
    }
    return spec;
}

TablePartitionSpec readPgSpec(Database& db, const CatalogNode& tableNode, const Cancellation& cancel,
                              const QString& parentSchemaOverride = {}, const QString& parentNameOverride = {}) {
    TablePartitionSpec spec;
    const QVersionNumber pgVer = design::postgresCatalogVersion(db.serverVersion());
    if (!pgVer.isNull() && pgVer < QVersionNumber(10))
        return spec;
    const QString schema = parentSchemaOverride.isEmpty() ? tableNode.schema : parentSchemaOverride;
    const QString tableName = parentNameOverride.isEmpty() ? tableNode.object : parentNameOverride;
    const QString headSql = QStringLiteral(
                                "SELECT c.oid::text, c.relkind::text, "
                                "CASE WHEN c.relkind = 'p' THEN pg_catalog.pg_get_partkeydef(c.oid) ELSE '' END "
                                "FROM pg_catalog.pg_class c "
                                "JOIN pg_catalog.pg_namespace n ON n.oid = c.relnamespace "
                                "WHERE n.nspname = %1 AND c.relname = %2")
                                .arg(sqlSingleQuote(schema), sqlSingleQuote(tableName));
    const auto head = runMetaQuery(db, headSql, cancel);
    if (head.cancelled || head.rows.size() != 1)
        return spec;
    const QString oid = head.rows.at(0).value(0).toString();
    const QString relkind = head.rows.at(0).value(1).toString();
    if (relkind != QLatin1String("p") || !QRegularExpression(QStringLiteral(R"(\A[0-9]+\z)")).match(oid).hasMatch())
        return spec;
    spec.enabled = true;
    parsePgPartKeyDef(head.rows.at(0).value(2).toString(), spec);

    const QString richSql = QStringLiteral(
                                "SELECT chn.nspname, ch.relname, "
                                "pg_catalog.pg_get_expr(ch.relpartbound, ch.oid), "
                                "(ch.relkind = 'p')::int, "
                                "COALESCE(ts.spcname, ''), "
                                "GREATEST(ch.reltuples::bigint, 0), "
                                "pg_catalog.pg_relation_size(ch.oid), "
                                "pg_catalog.pg_indexes_size(ch.oid) "
                                "FROM pg_catalog.pg_inherits inh "
                                "JOIN pg_catalog.pg_class ch ON ch.oid = inh.inhrelid "
                                "JOIN pg_catalog.pg_namespace chn ON chn.oid = ch.relnamespace "
                                "LEFT JOIN pg_catalog.pg_tablespace ts ON ts.oid = ch.reltablespace "
                                "WHERE inh.inhparent = %1 AND ch.relispartition "
                                "ORDER BY chn.nspname, ch.relname")
                                .arg(oid);
    auto children = runMetaQuery(db, richSql, cancel, true);
    if (children.cancelled)
        return spec;
    if (!children.error.isEmpty()) {
        const QString fallbackSql = QStringLiteral(
                                        "SELECT chn.nspname, ch.relname, "
                                        "pg_catalog.pg_get_expr(ch.relpartbound, ch.oid), "
                                        "(ch.relkind = 'p')::int, "
                                        "COALESCE(ts.spcname, ''), "
                                        "GREATEST(ch.reltuples::bigint, 0) "
                                        "FROM pg_catalog.pg_inherits inh "
                                        "JOIN pg_catalog.pg_class ch ON ch.oid = inh.inhrelid "
                                        "JOIN pg_catalog.pg_namespace chn ON chn.oid = ch.relnamespace "
                                        "LEFT JOIN pg_catalog.pg_tablespace ts ON ts.oid = ch.reltablespace "
                                        "WHERE inh.inhparent = %1 AND ch.relispartition "
                                        "ORDER BY chn.nspname, ch.relname")
                                        .arg(oid);
        children = runMetaQuery(db, fallbackSql, cancel, true);
    }
    if (children.cancelled || !children.error.isEmpty())
        return spec;

    for (int i = 0; i < int(children.rows.size()); ++i) {
        const auto& row = children.rows.at(i);
        TablePartitionItem item;
        item.schema = row.value(0).toString();
        item.originalName = item.name = row.value(1).toString();
        item.ordinalPosition = i + 1;
        populatePgBoundFromExpr(row.value(2).toString(), item);
        item.isSubpartitioned = row.value(3).toInt() != 0;
        item.tablespace = row.value(4).toString();
        item.estimatedRows = toNonNegLong(row.value(5));
        if (row.size() > 6)
            item.dataBytes = toNonNegLong(row.value(6));
        if (row.size() > 7)
            item.indexBytes = toNonNegLong(row.value(7));
        spec.partitions.append(item);
    }
    if (spec.strategy == PartitionStrategy::Hash)
        spec.hashPartitionCount = int(spec.partitions.size());
    return spec;
}

TablePartitionSpec readOracleOrDmSpec(Database& db, const CatalogNode& tableNode, const Cancellation& cancel,
                                      const QString& parentPartFilter = {}) {
    TablePartitionSpec spec;
    const QString owner = tableNode.schema.trimmed();
    const QString tbl = tableNode.object.trimmed();
    const QString headSql = QStringLiteral(
                                "SELECT PARTITIONING_TYPE, SUBPARTITIONING_TYPE, PARTITION_COUNT, INTERVAL "
                                "FROM ALL_PART_TABLES WHERE OWNER = %1 AND TABLE_NAME = %2")
                                .arg(sqlSingleQuote(owner), sqlSingleQuote(tbl));
    const auto head = runMetaQuery(db, headSql, cancel, true);
    if (head.cancelled)
        return spec;
    if (head.error.isEmpty() && !head.rows.isEmpty()) {
        spec.enabled = true;
        spec.strategy = partitionStrategyFromKey(head.rows.at(0).value(0).toString());
        const QString subType = head.rows.at(0).value(1).toString().trimmed();
        if (!subType.isEmpty() && subType.compare(QStringLiteral("NONE"), Qt::CaseInsensitive) != 0)
            spec.subpartitionStrategy = partitionStrategyFromKey(subType);
        spec.intervalExpression = head.rows.at(0).value(3).toString().trimmed();
    }

    const QString keySql = QStringLiteral(
                               "SELECT COLUMN_NAME FROM ALL_PART_KEY_COLUMNS "
                               "WHERE OWNER = %1 AND NAME = %2 ORDER BY COLUMN_POSITION")
                               .arg(sqlSingleQuote(owner), sqlSingleQuote(tbl));
    const auto keys = runMetaQuery(db, keySql, cancel, true);
    if (keys.error.isEmpty()) {
        for (int i = 0; i < int(keys.rows.size()); ++i)
            spec.keyColumns.append(keys.rows.at(i).value(0).toString());
        spec.keyExpression = spec.keyColumns.join(QStringLiteral(", "));
    }

    if (!parentPartFilter.isEmpty()) {
        const QString subSql = QStringLiteral(
                                   "SELECT SUBPARTITION_NAME, SUBPARTITION_POSITION, HIGH_VALUE, TABLESPACE_NAME, NUM_ROWS "
                                   "FROM ALL_TAB_SUBPARTITIONS "
                                   "WHERE TABLE_OWNER = %1 AND TABLE_NAME = %2 AND PARTITION_NAME = %3 "
                                   "ORDER BY SUBPARTITION_POSITION, SUBPARTITION_NAME")
                                   .arg(sqlSingleQuote(owner), sqlSingleQuote(tbl), sqlSingleQuote(parentPartFilter));
        const auto subs = runMetaQuery(db, subSql, cancel, true);
        if (subs.error.isEmpty()) {
            for (int i = 0; i < int(subs.rows.size()); ++i) {
                const auto& row = subs.rows.at(i);
                TablePartitionItem item;
                item.schema = owner;
                item.originalName = item.name = row.value(0).toString();
                item.ordinalPosition = row.value(1).toInt();
                item.upperBound = row.value(2).toString().trimmed();
                item.boundKind = spec.subpartitionStrategy == PartitionStrategy::List
                    ? PartitionBoundKind::ListValues
                    : (spec.subpartitionStrategy == PartitionStrategy::Hash ? PartitionBoundKind::AutoHash : PartitionBoundKind::LessThan);
                item.tablespace = row.value(3).toString().trimmed();
                item.estimatedRows = toNonNegLong(row.value(4));
                spec.partitions.append(item);
            }
        }
        return spec;
    }

    const QString partSql = QStringLiteral(
                                "SELECT PARTITION_NAME, PARTITION_POSITION, HIGH_VALUE, TABLESPACE_NAME, "
                                "NUM_ROWS, SUBPARTITION_COUNT "
                                "FROM ALL_TAB_PARTITIONS "
                                "WHERE TABLE_OWNER = %1 AND TABLE_NAME = %2 "
                                "ORDER BY PARTITION_POSITION, PARTITION_NAME")
                                .arg(sqlSingleQuote(owner), sqlSingleQuote(tbl));
    const auto parts = runMetaQuery(db, partSql, cancel, true);
    if (parts.cancelled || !parts.error.isEmpty())
        return spec;
    for (int i = 0; i < int(parts.rows.size()); ++i) {
        const auto& row = parts.rows.at(i);
        TablePartitionItem item;
        item.schema = owner;
        item.originalName = item.name = row.value(0).toString();
        item.ordinalPosition = row.value(1).toInt();
        item.upperBound = row.value(2).toString().trimmed();
        if (spec.strategy == PartitionStrategy::List) {
            item.boundKind = PartitionBoundKind::ListValues;
            item.listValues = item.upperBound;
        } else if (spec.strategy == PartitionStrategy::Hash) {
            item.boundKind = PartitionBoundKind::AutoHash;
        } else {
            item.boundKind = PartitionBoundKind::LessThan;
        }
        item.tablespace = row.value(3).toString().trimmed();
        item.estimatedRows = toNonNegLong(row.value(4));
        item.isSubpartitioned = row.value(5).toInt() > 1;
        spec.enabled = true;
        spec.partitions.append(item);
    }
    return spec;
}

TablePartitionSpec readSqlServerSpec(Database& db, const CatalogNode& tableNode, const Cancellation& cancel) {
    TablePartitionSpec spec;
    const QString fullObj = quoteIdentifier(tableNode.schema, DatabaseKind::SQLServer) + QLatin1Char('.') +
                            quoteIdentifier(tableNode.object, DatabaseKind::SQLServer);
    const QString metaSql = QStringLiteral(
                                "SELECT pf.name, ps.name, pf.boundary_value_on_right, t.name, c.name "
                                "FROM sys.indexes i "
                                "JOIN sys.partition_schemes ps ON ps.data_space_id = i.data_space_id "
                                "JOIN sys.partition_functions pf ON pf.function_id = ps.function_id "
                                "JOIN sys.partition_parameters pp ON pp.function_id = pf.function_id AND pp.parameter_id = 1 "
                                "JOIN sys.types t ON t.user_type_id = pp.user_type_id "
                                "LEFT JOIN sys.index_columns ic ON ic.object_id = i.object_id AND ic.index_id = i.index_id AND ic.partition_ordinal = 1 "
                                "LEFT JOIN sys.columns c ON c.object_id = ic.object_id AND c.column_id = ic.column_id "
                                "WHERE i.object_id = OBJECT_ID(N%1) AND i.index_id IN (0, 1)")
                                .arg(sqlSingleQuote(fullObj));
    const auto meta = runMetaQuery(db, metaSql, cancel, true);
    if (meta.cancelled || !meta.error.isEmpty() || meta.rows.isEmpty())
        return spec;

    spec.enabled = true;
    spec.strategy = PartitionStrategy::Range;
    spec.sqlServerFunctionName = meta.rows.at(0).value(0).toString();
    spec.sqlServerSchemeName = meta.rows.at(0).value(1).toString();
    spec.sqlServerRangeSide = meta.rows.at(0).value(2).toBool() ? SqlServerRangeSide::Right : SqlServerRangeSide::Left;
    spec.sqlServerBoundaryType = meta.rows.at(0).value(3).toString();
    const QString keyCol = meta.rows.at(0).value(4).toString();
    if (!keyCol.isEmpty()) {
        spec.keyColumns = QStringList{keyCol};
        spec.keyExpression = keyCol;
    }

    const QString partSql = QStringLiteral(
                                "SELECT p.partition_number, CONVERT(nvarchar(256), prv.value), "
                                "COALESCE(fg.name, ''), p.rows, "
                                "SUM(CASE WHEN au.type = 1 THEN au.used_pages * 8192 ELSE 0 END) "
                                "FROM sys.partitions p "
                                "JOIN sys.indexes i ON i.object_id = p.object_id AND i.index_id = p.index_id "
                                "JOIN sys.partition_schemes ps ON ps.data_space_id = i.data_space_id "
                                "JOIN sys.destination_data_spaces dds ON dds.partition_scheme_id = ps.data_space_id AND dds.destination_id = p.partition_number "
                                "LEFT JOIN sys.filegroups fg ON fg.data_space_id = dds.data_space_id "
                                "LEFT JOIN sys.partition_range_values prv ON prv.function_id = ps.function_id AND prv.boundary_id = p.partition_number "
                                "LEFT JOIN sys.allocation_units au ON au.container_id = p.hobt_id "
                                "WHERE p.object_id = OBJECT_ID(N%1) AND p.index_id IN (0, 1) "
                                "GROUP BY p.partition_number, prv.value, fg.name, p.rows "
                                "ORDER BY p.partition_number")
                                .arg(sqlSingleQuote(fullObj));
    const auto parts = runMetaQuery(db, partSql, cancel, true);
    if (parts.cancelled || !parts.error.isEmpty())
        return spec;

    for (int i = 0; i < int(parts.rows.size()); ++i) {
        const auto& row = parts.rows.at(i);
        TablePartitionItem item;
        const int num = row.value(0).toInt();
        item.ordinalPosition = num;
        item.originalName = item.name = QString::number(num);
        item.schema = tableNode.schema;
        const QString bound = row.value(1).toString().trimmed();
        item.boundKind = PartitionBoundKind::LessThan;
        item.upperBound = bound.isEmpty() ? QStringLiteral("MAXVALUE") : bound;
        item.tablespace = row.value(2).toString();
        item.estimatedRows = toNonNegLong(row.value(3));
        item.dataBytes = toNonNegLong(row.value(4));
        spec.partitions.append(item);
        if (!item.tablespace.isEmpty() && !spec.sqlServerFilegroups.contains(item.tablespace))
            spec.sqlServerFilegroups.append(item.tablespace);
    }
    return spec;
}

CatalogNode makePartitionNode(const CatalogNode& parent,
                              const QString& kind,
                              const QString& tableObject,
                              const TablePartitionItem& item,
                              const TablePartitionSpec& spec) {
    CatalogNode node;
    node.kind = kind;
    node.name = item.name;
    node.database = parent.database;
    node.schema = parent.schema;
    node.object = tableObject;
    node.key = item.name;
    node.detail = formatPartitionDetail(item);
    node.expandable = item.isSubpartitioned;
    node.tableProperties.insert(QStringLiteral("partitionName"), item.name);
    node.tableProperties.insert(QStringLiteral("partitionSchema"), item.schema.isEmpty() ? parent.schema : item.schema);
    node.tableProperties.insert(QStringLiteral("partitionBound"), formatPartitionBoundDisplay(item));
    node.tableProperties.insert(QStringLiteral("isSubpartitioned"), item.isSubpartitioned);
    node.tableProperties.insert(QStringLiteral("parentTable"), tableObject);
    node.tableProperties.insert(QStringLiteral("partitionStrategy"), partitionStrategyKey(spec.strategy));
    if (!spec.sqlServerFunctionName.isEmpty())
        node.tableProperties.insert(QStringLiteral("sqlServerPartitionFunction"), spec.sqlServerFunctionName);
    if (!spec.sqlServerSchemeName.isEmpty())
        node.tableProperties.insert(QStringLiteral("sqlServerPartitionScheme"), spec.sqlServerSchemeName);
    if (!spec.keyColumns.isEmpty())
        node.tableProperties.insert(QStringLiteral("sqlServerPartitionKey"), spec.keyColumns.first());
    if (item.ordinalPosition > 0)
        node.tableProperties.insert(QStringLiteral("partitionNumber"), item.ordinalPosition);
    if (item.estimatedRows >= 0)
        node.tableProperties.insert(QStringLiteral("estimatedRows"), item.estimatedRows);
    if (item.dataBytes >= 0)
        node.tableProperties.insert(QStringLiteral("dataBytes"), item.dataBytes);
    if (item.indexBytes >= 0)
        node.tableProperties.insert(QStringLiteral("indexBytes"), item.indexBytes);
    if (!item.tablespace.isEmpty())
        node.tableProperties.insert(QStringLiteral("tablespace"), item.tablespace);
    return node;
}

} // namespace

TablePartitionSpec readTablePartitionSpec(Database& db,
                                          const ConnectionProfile& profile,
                                          const CatalogNode& tableNode,
                                          const Cancellation& cancel) {
    const DatabaseKind d = profile.driver;
    if (isMySqlMeta(d))
        return readMySqlSpec(db, tableNode, cancel);
    if (isPgMeta(d))
        return readPgSpec(db, tableNode, cancel);
    if (isOracleOrDmMeta(d))
        return readOracleOrDmSpec(db, tableNode, cancel);
    if (d == DatabaseKind::SQLServer)
        return readSqlServerSpec(db, tableNode, cancel);
    return {};
}

CatalogResult loadRelationalTablePartitions(Database& db,
                                            const ConnectionProfile& profile,
                                            const CatalogNode& parent,
                                            const Cancellation& cancel) {
    CatalogResult out;
    const bool isSub = (parent.kind == QLatin1String("subpartitions"));
    const QString tableObj = isSub
        ? parent.tableProperties.value(QStringLiteral("parentTable"), parent.object).toString()
        : parent.object;
    const QString partName = isSub
        ? parent.tableProperties.value(QStringLiteral("partitionName")).toString()
        : QString{};
    const QString partSchema = isSub
        ? parent.tableProperties.value(QStringLiteral("partitionSchema"), parent.schema).toString()
        : parent.schema;

    try {
        if (isSub && isPgMeta(profile.driver)) {
            const TablePartitionSpec spec = readPgSpec(db, parent, cancel, partSchema, partName);
            for (const auto& item : spec.partitions)
                out.nodes.append(makePartitionNode(parent, QStringLiteral("subpartition"), tableObj, item, spec));
            return out;
        }
        if (isSub && isOracleOrDmMeta(profile.driver)) {
            CatalogNode tNode = parent;
            tNode.object = tableObj;
            const TablePartitionSpec spec = readOracleOrDmSpec(db, tNode, cancel, partName);
            for (const auto& item : spec.partitions)
                out.nodes.append(makePartitionNode(parent, QStringLiteral("subpartition"), tableObj, item, spec));
            return out;
        }
        CatalogNode tNode = parent;
        tNode.object = tableObj;
        const TablePartitionSpec spec = readTablePartitionSpec(db, profile, tNode, cancel);
        if (isSub) {
            for (const auto& p : spec.partitions) {
                if (p.name == partName) {
                    for (const auto& s : p.subpartitions)
                        out.nodes.append(makePartitionNode(parent, QStringLiteral("subpartition"), tableObj, s, spec));
                    break;
                }
            }
            return out;
        }
        for (const auto& item : spec.partitions)
            out.nodes.append(makePartitionNode(parent, QStringLiteral("partition"), tableObj, item, spec));
    } catch (const std::exception& ex) {
        out.error = QString::fromUtf8(ex.what());
    }
    out.cancelled = cancel && cancel->load();
    return out;
}

CatalogResult loadSqlServerPartitionObjects(Database& db,
                                            const ConnectionProfile& profile,
                                            const CatalogNode& parent,
                                            const Cancellation& cancel) {
    Q_UNUSED(profile);
    CatalogResult out;
    try {
        if (parent.kind == QLatin1String("partitionFunctions")) {
            const QString sql = QStringLiteral(
                "SELECT pf.name, t.name, CASE WHEN pf.boundary_value_on_right = 1 THEN 'RIGHT' ELSE 'LEFT' END, pf.fanout "
                "FROM sys.partition_functions pf "
                "JOIN sys.partition_parameters pp ON pp.function_id = pf.function_id AND pp.parameter_id = 1 "
                "JOIN sys.types t ON t.user_type_id = pp.user_type_id "
                "ORDER BY pf.name");
            const auto res = runMetaQuery(db, sql, cancel);
            out.cancelled = res.cancelled;
            out.truncated = res.truncated;
            for (int i = 0; i < int(res.rows.size()); ++i) {
                const auto& r = res.rows.at(i);
                CatalogNode node;
                node.kind = QStringLiteral("partitionFunction");
                node.name = node.object = r.value(0).toString();
                node.database = parent.database;
                node.detail = QStringLiteral("RANGE %1 (%2) · %3").arg(r.value(2).toString(), r.value(1).toString()).arg(r.value(3).toInt());
                node.expandable = false;
                node.tableProperties.insert(QStringLiteral("sqlServerPartitionFunction"), node.name);
                out.nodes.append(node);
            }
        } else if (parent.kind == QLatin1String("partitionSchemes")) {
            const QString sql = QStringLiteral(
                "SELECT ps.name, pf.name FROM sys.partition_schemes ps "
                "JOIN sys.partition_functions pf ON pf.function_id = ps.function_id "
                "ORDER BY ps.name");
            const auto res = runMetaQuery(db, sql, cancel);
            out.cancelled = res.cancelled;
            out.truncated = res.truncated;
            for (int i = 0; i < int(res.rows.size()); ++i) {
                const auto& r = res.rows.at(i);
                CatalogNode node;
                node.kind = QStringLiteral("partitionScheme");
                node.name = node.object = r.value(0).toString();
                node.database = parent.database;
                node.detail = QStringLiteral("PF: %1").arg(r.value(1).toString());
                node.expandable = false;
                node.tableProperties.insert(QStringLiteral("sqlServerPartitionScheme"), node.name);
                node.tableProperties.insert(QStringLiteral("sqlServerPartitionFunction"), r.value(1).toString());
                out.nodes.append(node);
            }
        }
    } catch (const std::exception& ex) {
        out.error = QString::fromUtf8(ex.what());
    }
    return out;
}

bool tryLoadPartitionCatalogNode(Database& db,
                                 const ConnectionProfile& profile,
                                 const CatalogNode& node,
                                 const Cancellation& cancel,
                                 CatalogResult& out) {
    if (node.kind == QLatin1String("partitions") || node.kind == QLatin1String("subpartitions")) {
        out = loadRelationalTablePartitions(db, profile, node, cancel);
        return true;
    }
    if (profile.driver == DatabaseKind::SQLServer &&
        (node.kind == QLatin1String("partitionFunctions") || node.kind == QLatin1String("partitionSchemes"))) {
        out = loadSqlServerPartitionObjects(db, profile, node, cancel);
        return true;
    }
    return false;
}

} // namespace quesail
