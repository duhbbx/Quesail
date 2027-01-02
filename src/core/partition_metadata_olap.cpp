// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/partition_spec.hpp"
#include "quesail/database.hpp"
#include "quesail/i18n.hpp"

#include <QRegularExpression>

namespace quesail {
namespace {

constexpr int kOlapPartRowLimit = 4000;
constexpr qint64 kOlapPartMaxBytes = 12LL * 1024 * 1024;
constexpr int kOlapPartCellBytes = 65536;

QString singleQuoteLocal(QString s) {
    s.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QLatin1Char('\'') + s + QLatin1Char('\'');
}

qint64 parseHumanSizeToBytes(const QString& raw) {
    static const QRegularExpression rx(QStringLiteral(R"(^\s*([0-9]+(?:\.[0-9]+)?)\s*([KMGTP]?i?B?)?\s*$)"),
                                       QRegularExpression::CaseInsensitiveOption);
    const auto m = rx.match(raw.trimmed());
    if (!m.hasMatch())
        return -1;
    const double val = m.captured(1).toDouble();
    const QString unit = m.captured(2).toUpper();
    double mul = 1.0;
    if (unit.startsWith(QLatin1Char('K'))) mul = 1024.0;
    else if (unit.startsWith(QLatin1Char('M'))) mul = 1024.0 * 1024.0;
    else if (unit.startsWith(QLatin1Char('G'))) mul = 1024.0 * 1024.0 * 1024.0;
    else if (unit.startsWith(QLatin1Char('T'))) mul = 1024.0 * 1024.0 * 1024.0 * 1024.0;
    return qint64(val * mul);
}

int colIdxCi(const QStringList& cols, const QString& name) {
    for (int i = 0; i < int(cols.size()); ++i) {
        if (cols[i].compare(name, Qt::CaseInsensitive) == 0)
            return i;
    }
    return -1;
}

QueryResult execQuiet(Database& db, const QString& sql, const Cancellation& cancel) {
    try {
        return db.execute(sql, {kOlapPartRowLimit, kOlapPartMaxBytes, kOlapPartCellBytes}, cancel);
    } catch (...) {
        return {};
    }
}

TablePartitionSpec readClickHouseSpec(Database& db, const CatalogNode& tableNode, const Cancellation& cancel) {
    TablePartitionSpec spec;
    const QString dbName = tableNode.database.trimmed();
    const QString tblName = tableNode.object.trimmed();
    if (dbName.isEmpty() || tblName.isEmpty())
        return spec;
    const QString sql = QStringLiteral(
        "SELECT partition_id, partition, SUM(rows), SUM(bytes_on_disk), COUNT(), any(disk_name) "
        "FROM system.parts "
        "WHERE database = %1 AND table = %2 AND active = 1 "
        "GROUP BY partition_id, partition "
        "ORDER BY partition_id")
        .arg(singleQuoteLocal(dbName), singleQuoteLocal(tblName));
    const auto res = execQuiet(db, sql, cancel);
    if (res.cancelled || !res.error.isEmpty() || res.rows.isEmpty())
        return spec;
    spec.enabled = true;
    spec.strategy = PartitionStrategy::CustomRaw;
    spec.keyExpression = QStringLiteral("partition_id");
    for (int i = 0; i < int(res.rows.size()); ++i) {
        const auto& r = res.rows[i];
        const QString partId = r.value(0).toString();
        const QString partExpr = r.value(1).toString();
        TablePartitionItem item;
        item.name = item.originalName = partId;
        item.schema = dbName;
        item.boundKind = PartitionBoundKind::Raw;
        item.rawBoundExpr = partExpr.isEmpty() ? partId : partExpr;
        item.ordinalPosition = i + 1;
        item.estimatedRows = r.value(2).toLongLong();
        item.dataBytes = r.value(3).toLongLong();
        const qint64 partsCnt = r.value(4).toLongLong();
        item.comment = trText(QStringLiteral("%1 个 part")).arg(partsCnt);
        item.tablespace = r.value(5).toString();
        spec.partitions.push_back(item);
    }
    return spec;
}

TablePartitionSpec readDorisStarRocksSpec(Database& db, const ConnectionProfile& profile,
                                         const CatalogNode& tableNode, const Cancellation& cancel) {
    TablePartitionSpec spec;
    const QString dbName = tableNode.database.trimmed().isEmpty() ? tableNode.schema.trimmed() : tableNode.database.trimmed();
    const QString tblName = tableNode.object.trimmed();
    if (tblName.isEmpty())
        return spec;
    const QString qual = dbName.isEmpty()
        ? quoteIdentifier(tblName, profile.driver)
        : (quoteIdentifier(dbName, profile.driver) + QLatin1Char('.') + quoteIdentifier(tblName, profile.driver));
    const auto res = execQuiet(db, QStringLiteral("SHOW PARTITIONS FROM %1").arg(qual), cancel);
    if (res.cancelled || !res.error.isEmpty() || res.rows.isEmpty())
        return spec;

    const int nameIdx = colIdxCi(res.columns, QStringLiteral("PartitionName"));
    const int rangeIdx = colIdxCi(res.columns, QStringLiteral("Range"));
    const int listIdx = colIdxCi(res.columns, QStringLiteral("List"));
    const int dataIdx = colIdxCi(res.columns, QStringLiteral("DataSize"));
    const int rowsIdx = colIdxCi(res.columns, QStringLiteral("RowCount"));
    const int bucketsIdx = colIdxCi(res.columns, QStringLiteral("Buckets"));
    const int mediumIdx = colIdxCi(res.columns, QStringLiteral("StorageMedium"));
    const int keyIdx = colIdxCi(res.columns, QStringLiteral("PartitionKey"));
    if (nameIdx < 0)
        return spec;

    spec.enabled = true;
    spec.strategy = (listIdx >= 0 && rangeIdx < 0) ? PartitionStrategy::List : PartitionStrategy::Range;
    if (keyIdx >= 0 && !res.rows[0].value(keyIdx).toString().trimmed().isEmpty())
        spec.keyExpression = res.rows[0].value(keyIdx).toString().trimmed();

    for (int i = 0; i < int(res.rows.size()); ++i) {
        const auto& r = res.rows[i];
        TablePartitionItem item;
        item.name = item.originalName = r.value(nameIdx).toString().trimmed();
        item.schema = dbName;
        item.ordinalPosition = i + 1;
        item.boundKind = PartitionBoundKind::Raw;
        if (rangeIdx >= 0)
            item.rawBoundExpr = r.value(rangeIdx).toString().trimmed();
        else if (listIdx >= 0)
            item.rawBoundExpr = r.value(listIdx).toString().trimmed();
        if (rowsIdx >= 0)
            item.estimatedRows = r.value(rowsIdx).toLongLong();
        if (dataIdx >= 0)
            item.dataBytes = parseHumanSizeToBytes(r.value(dataIdx).toString());
        if (mediumIdx >= 0)
            item.tablespace = r.value(mediumIdx).toString().trimmed();
        if (bucketsIdx >= 0)
            item.comment = trText(QStringLiteral("%1 桶")).arg(r.value(bucketsIdx).toString());
        if (!item.name.isEmpty())
            spec.partitions.push_back(item);
    }
    return spec;
}

TablePartitionSpec readHiveLakehouseSpec(Database& db, const ConnectionProfile& profile,
                                         const CatalogNode& tableNode, const Cancellation& cancel) {
    TablePartitionSpec spec;
    const QString dbName = tableNode.database.trimmed();
    const QString schemaName = tableNode.schema.trimmed();
    const QString tblName = tableNode.object.trimmed();
    if (tblName.isEmpty())
        return spec;

    if (isTrinoFamily(profile.driver)) {
        const QString qCat = dbName.isEmpty() ? QString{} : quoteIdentifier(dbName, profile.driver) + QLatin1Char('.');
        const QString qSch = schemaName.isEmpty() ? QString{} : quoteIdentifier(schemaName, profile.driver) + QLatin1Char('.');
        const QString metaTable = quoteIdentifier(tblName + QStringLiteral("$partitions"), profile.driver);
        const auto res = execQuiet(db, QStringLiteral("SELECT * FROM %1%2%3 LIMIT 2000").arg(qCat, qSch, metaTable), cancel);
        if (res.cancelled || !res.error.isEmpty() || res.rows.isEmpty())
            return spec;
        const int partColIdx = colIdxCi(res.columns, QStringLiteral("partition"));
        const int rowCntIdx = colIdxCi(res.columns, QStringLiteral("row_count"));
        spec.enabled = true;
        spec.strategy = PartitionStrategy::List;
        for (int i = 0; i < int(res.rows.size()); ++i) {
            const auto& r = res.rows[i];
            TablePartitionItem item;
            QString specText;
            if (partColIdx >= 0) {
                specText = r.value(partColIdx).toString().trimmed();
            } else {
                QStringList kv;
                for (int c = 0; c < int(res.columns.size()); ++c) {
                    if (res.columns[c].compare(QStringLiteral("row_count"), Qt::CaseInsensitive) == 0 ||
                        res.columns[c].compare(QStringLiteral("file_count"), Qt::CaseInsensitive) == 0)
                        continue;
                    kv.push_back(QStringLiteral("%1=%2").arg(res.columns[c], r.value(c).toString()));
                }
                specText = kv.join(QLatin1Char('/'));
            }
            item.name = item.originalName = specText;
            item.schema = schemaName;
            item.boundKind = PartitionBoundKind::Raw;
            item.rawBoundExpr = specText;
            item.ordinalPosition = i + 1;
            if (rowCntIdx >= 0)
                item.estimatedRows = r.value(rowCntIdx).toLongLong();
            if (!item.name.isEmpty())
                spec.partitions.push_back(item);
        }
        return spec;
    }

    const QString scope = schemaName.isEmpty() ? dbName : schemaName;
    const QString qual = scope.isEmpty()
        ? quoteIdentifier(tblName, profile.driver)
        : (quoteIdentifier(scope, profile.driver) + QLatin1Char('.') + quoteIdentifier(tblName, profile.driver));
    const auto res = execQuiet(db, QStringLiteral("SHOW PARTITIONS %1").arg(qual), cancel);
    if (res.cancelled || !res.error.isEmpty() || res.rows.isEmpty())
        return spec;
    spec.enabled = true;
    spec.strategy = PartitionStrategy::List;
    for (int i = 0; i < int(res.rows.size()); ++i) {
        const QString p = res.rows[i].value(0).toString().trimmed();
        if (p.isEmpty())
            continue;
        TablePartitionItem item;
        item.name = item.originalName = p;
        item.schema = scope;
        item.boundKind = PartitionBoundKind::Raw;
        item.rawBoundExpr = p;
        item.ordinalPosition = i + 1;
        spec.partitions.push_back(item);
    }
    return spec;
}

TablePartitionSpec readDb2Spec(Database& db, const CatalogNode& tableNode, const Cancellation& cancel) {
    TablePartitionSpec spec;
    const QString schema = tableNode.schema.trimmed().isEmpty() ? tableNode.database.trimmed() : tableNode.schema.trimmed();
    const QString tblName = tableNode.object.trimmed();
    if (schema.isEmpty() || tblName.isEmpty())
        return spec;
    const QString sql = QStringLiteral(
        "SELECT DATAPARTITIONNAME, SEQNO, COALESCE(CAST(LOWVALUE AS VARCHAR(256)), ''), "
        "COALESCE(CAST(HIGHVALUE AS VARCHAR(256)), ''), COALESCE(LOWINCLUSIVE, 'Y'), COALESCE(HIGHINCLUSIVE, 'N') "
        "FROM SYSCAT.DATAPARTITIONS "
        "WHERE TABSCHEMA = %1 AND TABNAME = %2 "
        "ORDER BY SEQNO")
        .arg(singleQuoteLocal(schema), singleQuoteLocal(tblName));
    const auto res = execQuiet(db, sql, cancel);
    if (res.cancelled || !res.error.isEmpty() || res.rows.size() <= 1)
        return spec;
    spec.enabled = true;
    spec.strategy = PartitionStrategy::Range;
    for (int i = 0; i < int(res.rows.size()); ++i) {
        const auto& r = res.rows[i];
        TablePartitionItem item;
        item.name = item.originalName = r.value(0).toString().trimmed();
        item.schema = schema;
        item.ordinalPosition = r.value(1).toInt() + 1;
        item.boundKind = PartitionBoundKind::RangeFromTo;
        item.lowerBound = r.value(2).toString().trimmed();
        item.upperBound = r.value(3).toString().trimmed();
        spec.partitions.push_back(item);
    }
    return spec;
}

} // namespace

bool readOlapOrExtendedPartitionSpec(Database& db,
                                     const ConnectionProfile& profile,
                                     const CatalogNode& tableNode,
                                     const Cancellation& cancel,
                                     TablePartitionSpec& out) {
    if (isClickHousePartitionEngine(profile.driver)) {
        out = readClickHouseSpec(db, tableNode, cancel);
        return true;
    }
    if (isDorisStarRocksPartitionEngine(profile.driver)) {
        out = readDorisStarRocksSpec(db, profile, tableNode, cancel);
        return true;
    }
    if (isHiveLakehousePartitionEngine(profile.driver)) {
        out = readHiveLakehouseSpec(db, profile, tableNode, cancel);
        return true;
    }
    if (profile.driver == DatabaseKind::Db2) {
        out = readDb2Spec(db, tableNode, cancel);
        return true;
    }
    return false;
}

} // namespace quesail
