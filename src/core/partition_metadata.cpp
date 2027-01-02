// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/partition_spec.hpp"
#include "postgres_catalog_version.hpp"
#include "quesail/database.hpp"
#include "quesail/i18n.hpp"

#include <QHash>
#include <QMap>
#include <QRegularExpression>
#include <stdexcept>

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

QString stripSimpleIdentQuote(QString s) {
    s = s.trimmed();
    if (s.size() >= 2) {
        if (s.startsWith(QLatin1Char('"')) && s.endsWith(QLatin1Char('"')))
            return s.mid(1, int(s.size()) - 2).replace(QStringLiteral("\"\""), QStringLiteral("\""));
        if (s.startsWith(QLatin1Char('`')) && s.endsWith(QLatin1Char('`')))
            return s.mid(1, int(s.size()) - 2).replace(QStringLiteral("``"), QStringLiteral("`"));
        if (s.startsWith(QLatin1Char('[')) && s.endsWith(QLatin1Char(']')))
            return s.mid(1, int(s.size()) - 2).replace(QStringLiteral("]]"), QStringLiteral("]"));
    }
    return s;
}

QString formatPartitionMeaning(const TablePartitionSpec& spec,
                               const TablePartitionItem& item,
                               const QString& prevUpperBound,
                               bool isSub) {
    QString rawKey;
    if (isSub) {
        rawKey = !spec.subpartitionExpression.trimmed().isEmpty()
            ? spec.subpartitionExpression.trimmed()
            : spec.subpartitionColumns.join(QStringLiteral(", "));
    } else {
        rawKey = !spec.keyColumns.isEmpty()
            ? spec.keyColumns.join(QStringLiteral(", "))
            : spec.keyExpression.trimmed();
    }
    const bool multiKey = rawKey.contains(QLatin1Char(','));
    const QString key = multiKey ? rawKey : stripSimpleIdentQuote(rawKey);
    const QString prev = prevUpperBound.trimmed();

    switch (item.boundKind) {
    case PartitionBoundKind::Default:
        return key.isEmpty() ? QStringLiteral("DEFAULT") : QStringLiteral("%1: DEFAULT").arg(key);
    case PartitionBoundKind::RangeFromTo:
        return key.isEmpty()
            ? QStringLiteral("[%1, %2)").arg(item.lowerBound, item.upperBound)
            : QStringLiteral("%1: [%2, %3)").arg(key, item.lowerBound, item.upperBound);
    case PartitionBoundKind::LessThan: {
        const QString upper = item.upperBound.trimmed();
        const bool isMax = upper.compare(QStringLiteral("MAXVALUE"), Qt::CaseInsensitive) == 0;
        if (!multiKey && !prev.isEmpty()) {
            if (isMax) {
                return key.isEmpty()
                    ? QStringLiteral("≥ %1 (MAXVALUE)").arg(prev)
                    : QStringLiteral("%1 ≥ %2 (MAXVALUE)").arg(key, prev);
            }
            return key.isEmpty()
                ? QStringLiteral("[%1, %2)").arg(prev, upper)
                : QStringLiteral("%1 ≤ %2 < %3").arg(prev, key, upper);
        }
        if (isMax)
            return key.isEmpty() ? QStringLiteral("MAXVALUE") : QStringLiteral("%1: MAXVALUE").arg(key);
        return key.isEmpty() ? QStringLiteral("< %1").arg(upper) : QStringLiteral("%1 < %2").arg(key, upper);
    }
    case PartitionBoundKind::ListValues:
        return key.isEmpty()
            ? QStringLiteral("IN (%1)").arg(item.listValues.trimmed())
            : QStringLiteral("%1 IN (%2)").arg(key, item.listValues.trimmed());
    case PartitionBoundKind::HashModulus:
        return key.isEmpty()
            ? QStringLiteral("MOD(%1) = %2").arg(item.modulus).arg(item.remainder)
            : QStringLiteral("HASH(%1) MOD %2 = %3").arg(key).arg(item.modulus).arg(item.remainder);
    case PartitionBoundKind::AutoHash: {
        const PartitionStrategy strat = isSub ? spec.subpartitionStrategy : spec.strategy;
        const QString tag = (strat == PartitionStrategy::Key || strat == PartitionStrategy::LinearKey)
            ? QStringLiteral("KEY")
            : QStringLiteral("HASH");
        const QString base = key.isEmpty() ? tag : QStringLiteral("%1(%2)").arg(tag, key);
        return item.ordinalPosition > 0 ? QStringLiteral("%1 #%2").arg(base).arg(item.ordinalPosition) : base;
    }
    default:
        return formatPartitionBoundDisplay(item);
    }
}

QString formatPartitionDetail(const TablePartitionItem& item, const QString& meaning) {
    QStringList parts;
    if (!meaning.isEmpty())
        parts.append(meaning);
    const QString cmt = item.comment.trimmed();
    if (!cmt.isEmpty())
        parts.append(cmt);
    if (item.estimatedRows >= 0)
        parts.append(quesail::trText(QStringLiteral("%1 行")).arg(item.estimatedRows));
    const QString sizeStr = formatBytesCompact(item.dataBytes);
    if (!sizeStr.isEmpty())
        parts.append(sizeStr);
    const QString ts = item.tablespace.trimmed();
    if (!ts.isEmpty())
        parts.append(ts);
    return parts.join(QStringLiteral(" · "));
}

bool isMySqlMeta(DatabaseKind d) {
    return isMySqlFamily(d) || d == DatabaseKind::GreatSql || d == DatabaseKind::GoldenDb ||
           d == DatabaseKind::TdSql || d == DatabaseKind::PolarDbMySql || d == DatabaseKind::PolarDbX;
}

bool isPgMeta(DatabaseKind d) {
    return !usesGaussCatalog(d) &&
           (usesNativePostgres(d) || usesPostgresJdbcBindings(d) ||
            d == DatabaseKind::CockroachDb || d == DatabaseKind::YugabyteDb || d == DatabaseKind::TimescaleDb);
}

bool isOracleOrDmMeta(DatabaseKind d) {
    return usesOracleSql(d) || d == DatabaseKind::Dameng || d == DatabaseKind::YashanDb;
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
                                "pg_catalog.pg_indexes_size(ch.oid), "
                                "COALESCE(pg_catalog.obj_description(ch.oid, 'pg_class'), '') "
                                "FROM pg_catalog.pg_inherits inh "
                                "JOIN pg_catalog.pg_class ch ON ch.oid = inh.inhrelid "
                                "JOIN pg_catalog.pg_namespace chn ON chn.oid = ch.relnamespace "
                                "LEFT JOIN pg_catalog.pg_tablespace ts ON ts.oid = ch.reltablespace "
                                "WHERE inh.inhparent = %1 AND ch.relispartition "
                                "ORDER BY chn.nspname, ch.relname")
                                .arg(oid);
    bool usedFallback = false;
    auto children = runMetaQuery(db, richSql, cancel, true);
    if (children.cancelled)
        return spec;
    if (!children.error.isEmpty()) {
        usedFallback = true;
        const QString fallbackSql = QStringLiteral(
                                        "SELECT chn.nspname, ch.relname, "
                                        "pg_catalog.pg_get_expr(ch.relpartbound, ch.oid), "
                                        "(ch.relkind = 'p')::int, "
                                        "COALESCE(ts.spcname, ''), "
                                        "GREATEST(ch.reltuples::bigint, 0), "
                                        "COALESCE(pg_catalog.obj_description(ch.oid, 'pg_class'), '') "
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
        if (usedFallback) {
            if (row.size() > 6)
                item.comment = row.value(6).toString();
        } else {
            if (row.size() > 6)
                item.dataBytes = toNonNegLong(row.value(6));
            if (row.size() > 7)
                item.indexBytes = toNonNegLong(row.value(7));
            if (row.size() > 8)
                item.comment = row.value(8).toString();
        }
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
                                "SELECT t.PARTITIONING_TYPE, t.SUBPARTITIONING_TYPE, t.PARTITION_COUNT, t.\"INTERVAL\" "
                                "FROM ALL_PART_TABLES t WHERE t.OWNER = %1 AND t.TABLE_NAME = %2")
                                .arg(sqlSingleQuote(owner), sqlSingleQuote(tbl));
    auto head = runMetaQuery(db, headSql, cancel, true);
    if (head.cancelled)
        return spec;
    if (!head.error.isEmpty()) {
        const QString headFallbackSql = QStringLiteral(
                                            "SELECT t.PARTITIONING_TYPE, t.SUBPARTITIONING_TYPE, t.PARTITION_COUNT "
                                            "FROM ALL_PART_TABLES t WHERE t.OWNER = %1 AND t.TABLE_NAME = %2")
                                            .arg(sqlSingleQuote(owner), sqlSingleQuote(tbl));
        head = runMetaQuery(db, headFallbackSql, cancel, true);
        if (head.cancelled)
            return spec;
    }
    if (head.error.isEmpty() && !head.rows.isEmpty()) {
        const auto& row0 = head.rows.at(0);
        spec.enabled = true;
        spec.strategy = partitionStrategyFromKey(row0.value(0).toString());
        const QString subType = row0.value(1).toString().trimmed();
        if (!subType.isEmpty() && subType.compare(QStringLiteral("NONE"), Qt::CaseInsensitive) != 0)
            spec.subpartitionStrategy = partitionStrategyFromKey(subType);
        if (row0.size() > 3)
            spec.intervalExpression = row0.value(3).toString().trimmed();
        if (!spec.intervalExpression.isEmpty() && spec.strategy == PartitionStrategy::Range)
            spec.strategy = PartitionStrategy::Interval;
    }

    const QString keySql = QStringLiteral(
                               "SELECT k.COLUMN_NAME FROM ALL_PART_KEY_COLUMNS k "
                               "WHERE k.OWNER = %1 AND k.NAME = %2 AND TRIM(k.OBJECT_TYPE) = 'TABLE' "
                               "ORDER BY k.COLUMN_POSITION")
                               .arg(sqlSingleQuote(owner), sqlSingleQuote(tbl));
    const auto keys = runMetaQuery(db, keySql, cancel, true);
    if (keys.cancelled)
        return spec;
    if (keys.error.isEmpty()) {
        for (int i = 0; i < int(keys.rows.size()); ++i)
            spec.keyColumns.append(keys.rows.at(i).value(0).toString());
    }

    if (spec.subpartitionStrategy != PartitionStrategy::None) {
        const QString subKeySql = QStringLiteral(
                                      "SELECT k.COLUMN_NAME FROM ALL_SUBPART_KEY_COLUMNS k "
                                      "WHERE k.OWNER = %1 AND k.NAME = %2 AND TRIM(k.OBJECT_TYPE) = 'TABLE' "
                                      "ORDER BY k.COLUMN_POSITION")
                                      .arg(sqlSingleQuote(owner), sqlSingleQuote(tbl));
        const auto subKeys = runMetaQuery(db, subKeySql, cancel, true);
        if (subKeys.cancelled)
            return spec;
        if (subKeys.error.isEmpty()) {
            for (int i = 0; i < int(subKeys.rows.size()); ++i)
                spec.subpartitionColumns.append(subKeys.rows.at(i).value(0).toString());
        }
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
                                "SELECT p.PARTITION_NAME, p.PARTITION_POSITION, p.HIGH_VALUE, p.TABLESPACE_NAME, "
                                "p.NUM_ROWS, p.SUBPARTITION_COUNT "
                                "FROM ALL_TAB_PARTITIONS p "
                                "WHERE p.TABLE_OWNER = %1 AND p.TABLE_NAME = %2 "
                                "ORDER BY p.PARTITION_POSITION, p.PARTITION_NAME")
                                .arg(sqlSingleQuote(owner), sqlSingleQuote(tbl));
    auto parts = runMetaQuery(db, partSql, cancel, true);
    if (parts.cancelled)
        return spec;
    if (!parts.error.isEmpty()) {
        const QString partFallbackSql = QStringLiteral(
                                            "SELECT p.PARTITION_NAME, p.PARTITION_POSITION, p.HIGH_VALUE, p.TABLESPACE_NAME "
                                            "FROM ALL_TAB_PARTITIONS p "
                                            "WHERE p.TABLE_OWNER = %1 AND p.TABLE_NAME = %2 "
                                            "ORDER BY p.PARTITION_POSITION, p.PARTITION_NAME")
                                            .arg(sqlSingleQuote(owner), sqlSingleQuote(tbl));
        parts = runMetaQuery(db, partFallbackSql, cancel, true);
    }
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
        if (row.size() > 4)
            item.estimatedRows = toNonNegLong(row.value(4));
        const int subCnt = row.size() > 5 ? row.value(5).toInt() : 0;
        item.isSubpartitioned = (spec.subpartitionStrategy != PartitionStrategy::None && subCnt > 0) || subCnt > 1;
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
                              const TablePartitionSpec& spec,
                              const QString& prevUpperBound = {},
                              bool isSub = false) {
    CatalogNode node;
    node.kind = kind;
    node.name = item.name;
    node.database = parent.database;
    node.schema = parent.schema;
    node.object = tableObject;
    node.key = item.name;
    node.comment = item.comment.trimmed();
    const QString meaning = formatPartitionMeaning(spec, item, prevUpperBound, isSub);
    node.detail = formatPartitionDetail(item, meaning);
    node.expandable = item.isSubpartitioned;
    node.tableProperties.insert(QStringLiteral("partitionName"), item.name);
    node.tableProperties.insert(QStringLiteral("partitionSchema"), item.schema.isEmpty() ? parent.schema : item.schema);
    node.tableProperties.insert(QStringLiteral("partitionBound"), formatPartitionBoundDisplay(item));
    node.tableProperties.insert(QStringLiteral("partitionSummary"), meaning);
    node.tableProperties.insert(QStringLiteral("isSubpartitioned"), item.isSubpartitioned);
    node.tableProperties.insert(QStringLiteral("isSubpartition"), isSub);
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

TablePartitionSpec readOpenGaussSpec(Database& db,
                                     const CatalogNode& tableNode,
                                     const Cancellation& cancel,
                                     const QString& parentPartFilter = {}) {
    TablePartitionSpec spec;
    const QString schema = tableNode.schema;
    const QString tableName = tableNode.object;
    if (schema.isEmpty() || tableName.isEmpty())
        return spec;
    const QString headSql = QStringLiteral(
                                "SELECT c.oid::text, COALESCE(c.parttype::text, 'n'), c.relkind::text "
                                "FROM pg_catalog.pg_class c "
                                "JOIN pg_catalog.pg_namespace n ON n.oid = c.relnamespace "
                                "WHERE n.nspname = %1 AND c.relname = %2")
                                .arg(sqlSingleQuote(schema), sqlSingleQuote(tableName));
    const auto head = runMetaQuery(db, headSql, cancel, true);
    if (head.cancelled || !head.error.isEmpty() || head.rows.size() != 1)
        return spec;
    const QString oid = head.rows.at(0).value(0).toString();
    const QString parttype = head.rows.at(0).value(1).toString().toLower();
    const QString relkind = head.rows.at(0).value(2).toString().toLower();
    if (!QRegularExpression(QStringLiteral(R"(\A[0-9]+\z)")).match(oid).hasMatch())
        return spec;
    if (parttype == QLatin1String("n") && relkind != QLatin1String("p"))
        return spec;

    // Preload table column names once using PG 9.2-compatible SQL (openGauss
    // lacks WITH ORDINALITY and LATERAL).
    QHash<int, QString> attNames;
    const QString attSql = QStringLiteral(
                               "SELECT a.attnum, a.attname "
                               "FROM pg_catalog.pg_attribute a "
                               "WHERE a.attrelid = %1 AND a.attnum > 0 AND NOT a.attisdropped")
                               .arg(oid);
    const auto attRes = runMetaQuery(db, attSql, cancel, true);
    if (attRes.cancelled)
        return spec;
    if (attRes.error.isEmpty()) {
        for (int i = 0; i < int(attRes.rows.size()); ++i)
            attNames.insert(attRes.rows.at(i).value(0).toInt(),
                            attRes.rows.at(i).value(1).toString());
    }
    auto resolveAttNums = [&](const QString& raw, bool quote) -> QStringList {
        QString cleaned = raw.trimmed();
        if (cleaned.startsWith(QLatin1Char('{')) && cleaned.endsWith(QLatin1Char('}')))
            cleaned = cleaned.mid(1, int(cleaned.size()) - 2).trimmed();
        QStringList cols;
        const auto parts = cleaned.split(QRegularExpression(QStringLiteral(R"([\s,]+)")),
                                         Qt::SkipEmptyParts);
        for (const auto& part : parts) {
            bool ok = false;
            const int num = part.toInt(&ok);
            if (!ok || num <= 0)
                continue;
            const auto it = attNames.constFind(num);
            if (it == attNames.constEnd() || it->isEmpty())
                continue;
            cols << (quote ? quoteIdentifier(*it, DatabaseKind::OpenGauss) : *it);
        }
        return cols;
    };

    // Optional distributed clause via pg_catalog.pgxc_class.
    const QString distSql = QStringLiteral(
                                "SELECT x.pclocatortype::text, "
                                "COALESCE(pg_catalog.array_to_string(x.pcattnum::int2[], ','), '') "
                                "FROM pg_catalog.pgxc_class x WHERE x.pcrelid = %1")
                                .arg(oid);
    const auto distRes = runMetaQuery(db, distSql, cancel, true);
    if (distRes.error.isEmpty() && distRes.rows.size() == 1) {
        const QString loc = distRes.rows.at(0).value(0).toString().toUpper();
        const QString distCols = resolveAttNums(distRes.rows.at(0).value(1).toString(), true)
                                     .join(QStringLiteral(", "));
        if (loc == QLatin1String("R"))
            spec.rawPartitionClause = QStringLiteral("DISTRIBUTE BY REPLICATION");
        else if (loc == QLatin1String("N"))
            spec.rawPartitionClause = QStringLiteral("DISTRIBUTE BY ROUNDROBIN");
        else if (loc == QLatin1String("M") && !distCols.isEmpty())
            spec.rawPartitionClause = QStringLiteral("DISTRIBUTE BY MODULO(%1)").arg(distCols);
        else if (loc == QLatin1String("H") && !distCols.isEmpty())
            spec.rawPartitionClause = QStringLiteral("DISTRIBUTE BY HASH(%1)").arg(distCols);
    }

    const QString metaSql = QStringLiteral(
                                "SELECT p.partstrategy::text, "
                                "COALESCE(p.interval::text, ''), "
                                "COALESCE(pg_catalog.array_to_string(p.partkey::int2[], ','), '') "
                                "FROM pg_catalog.pg_partition p "
                                "WHERE p.parentid = %1 AND p.parttype = 'r'")
                                .arg(oid);
    const auto meta = runMetaQuery(db, metaSql, cancel, true);
    if (meta.cancelled || !meta.error.isEmpty() || meta.rows.isEmpty())
        return spec;

    spec.enabled = true;
    const QString rawStrat = meta.rows.at(0).value(0).toString().toLower();
    if (rawStrat == QLatin1String("i")) spec.strategy = PartitionStrategy::Interval;
    else if (rawStrat == QLatin1String("l")) spec.strategy = PartitionStrategy::List;
    else if (rawStrat == QLatin1String("h")) spec.strategy = PartitionStrategy::Hash;
    else spec.strategy = PartitionStrategy::Range;
    spec.intervalExpression = meta.rows.at(0).value(1).toString().trimmed();
    spec.keyColumns = resolveAttNums(meta.rows.at(0).value(2).toString(), false);
    if (!spec.keyColumns.isEmpty())
        spec.keyExpression = spec.keyColumns.join(QStringLiteral(", "));

    QString targetParentOid = oid;
    QString targetPartType = QStringLiteral("p");
    if (!parentPartFilter.isEmpty()) {
        const QString pOidSql = QStringLiteral(
                                    "SELECT p.oid::text FROM pg_catalog.pg_partition p "
                                    "WHERE p.parentid = %1 AND p.parttype = 'p' AND p.relname = %2")
                                    .arg(oid, sqlSingleQuote(parentPartFilter));
        const auto pOidRes = runMetaQuery(db, pOidSql, cancel, true);
        if (pOidRes.cancelled || !pOidRes.error.isEmpty() || pOidRes.rows.size() != 1)
            return spec;
        const QString foundOid = pOidRes.rows.at(0).value(0).toString();
        if (!QRegularExpression(QStringLiteral(R"(\A[0-9]+\z)")).match(foundOid).hasMatch())
            return spec;
        targetParentOid = foundOid;
        targetPartType = QStringLiteral("s");
    }

    const QString richSql = QStringLiteral(
                                "SELECT p.relname, COALESCE(p.boundaries::text, ''), "
                                "COALESCE(ts.spcname, ''), GREATEST(COALESCE(p.reltuples, 0)::bigint, 0), "
                                "pg_catalog.pg_partition_size(p.parentid, p.oid), "
                                "EXISTS(SELECT 1 FROM pg_catalog.pg_partition ch WHERE ch.parentid = p.oid AND ch.parttype = 's')::int "
                                "FROM pg_catalog.pg_partition p "
                                "LEFT JOIN pg_catalog.pg_tablespace ts ON ts.oid = p.reltablespace "
                                "WHERE p.parentid = %1 AND p.parttype = '%2' "
                                "ORDER BY p.oid")
                                .arg(targetParentOid, targetPartType);
    bool fallback = false;
    auto parts = runMetaQuery(db, richSql, cancel, true);
    if (parts.cancelled)
        return spec;
    if (!parts.error.isEmpty()) {
        fallback = true;
        const QString fallbackSql = QStringLiteral(
                                        "SELECT p.relname, COALESCE(p.boundaries::text, ''), "
                                        "COALESCE(ts.spcname, ''), GREATEST(COALESCE(p.reltuples, 0)::bigint, 0) "
                                        "FROM pg_catalog.pg_partition p "
                                        "LEFT JOIN pg_catalog.pg_tablespace ts ON ts.oid = p.reltablespace "
                                        "WHERE p.parentid = %1 AND p.parttype = '%2' "
                                        "ORDER BY p.oid")
                                        .arg(targetParentOid, targetPartType);
        parts = runMetaQuery(db, fallbackSql, cancel, true);
    }
    if (parts.cancelled || !parts.error.isEmpty())
        return spec;

    for (int i = 0; i < int(parts.rows.size()); ++i) {
        const auto& row = parts.rows.at(i);
        TablePartitionItem item;
        item.schema = schema;
        item.originalName = item.name = row.value(0).toString();
        item.ordinalPosition = i + 1;
        QString rawBound = row.value(1).toString().trimmed();
        if (rawBound.startsWith(QLatin1Char('{')) && rawBound.endsWith(QLatin1Char('}')))
            rawBound = rawBound.mid(1, int(rawBound.size()) - 2).trimmed();
        if (rawBound.compare(QStringLiteral("DEFAULT"), Qt::CaseInsensitive) == 0) {
            item.boundKind = PartitionBoundKind::Default;
        } else if (spec.strategy == PartitionStrategy::List) {
            item.boundKind = PartitionBoundKind::ListValues;
            item.listValues = rawBound;
        } else if (spec.strategy == PartitionStrategy::Hash) {
            item.boundKind = PartitionBoundKind::AutoHash;
        } else {
            item.boundKind = PartitionBoundKind::LessThan;
            item.upperBound = rawBound;
        }
        item.tablespace = row.value(2).toString().trimmed();
        item.estimatedRows = toNonNegLong(row.value(3));
        if (!fallback && row.size() > 4)
            item.dataBytes = toNonNegLong(row.value(4));
        if (!fallback && row.size() > 5)
            item.isSubpartitioned = row.value(5).toInt() != 0;
        spec.partitions.append(item);
    }
    return spec;
}

} // namespace

TablePartitionSpec readTablePartitionSpec(Database& db,
                                          const ConnectionProfile& profile,
                                          const CatalogNode& tableNode,
                                          const Cancellation& cancel) {
    const DatabaseKind d = profile.driver;
    if (isMySqlMeta(d))
        return readMySqlSpec(db, tableNode, cancel);
    if (usesGaussCatalog(d))
        return readOpenGaussSpec(db, tableNode, cancel);
    if (isPgMeta(d))
        return readPgSpec(db, tableNode, cancel);
    if (isOracleOrDmMeta(d))
        return readOracleOrDmSpec(db, tableNode, cancel);
    if (d == DatabaseKind::SQLServer)
        return readSqlServerSpec(db, tableNode, cancel);
    TablePartitionSpec olapOut;
    if (readOlapOrExtendedPartitionSpec(db, profile, tableNode, cancel, olapOut))
        return olapOut;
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
        if (isSub && usesGaussCatalog(profile.driver)) {
            CatalogNode tNode = parent;
            tNode.object = tableObj;
            const TablePartitionSpec spec = readOpenGaussSpec(db, tNode, cancel, partName);
            for (const auto& item : spec.partitions)
                out.nodes.append(makePartitionNode(parent, QStringLiteral("subpartition"), tableObj, item, spec, {}, true));
            return out;
        }
        if (isSub && isPgMeta(profile.driver)) {
            const TablePartitionSpec spec = readPgSpec(db, parent, cancel, partSchema, partName);
            for (const auto& item : spec.partitions)
                out.nodes.append(makePartitionNode(parent, QStringLiteral("subpartition"), tableObj, item, spec, {}, true));
            return out;
        }
        if (isSub && isOracleOrDmMeta(profile.driver)) {
            CatalogNode tNode = parent;
            tNode.object = tableObj;
            const TablePartitionSpec spec = readOracleOrDmSpec(db, tNode, cancel, partName);
            QString prevUpper;
            for (const auto& item : spec.partitions) {
                out.nodes.append(makePartitionNode(parent, QStringLiteral("subpartition"), tableObj, item, spec, prevUpper, true));
                if (item.boundKind == PartitionBoundKind::LessThan &&
                    !item.upperBound.trimmed().isEmpty() &&
                    item.upperBound.trimmed().compare(QStringLiteral("MAXVALUE"), Qt::CaseInsensitive) != 0) {
                    prevUpper = item.upperBound.trimmed();
                }
            }
            return out;
        }
        CatalogNode tNode = parent;
        tNode.object = tableObj;
        const TablePartitionSpec spec = readTablePartitionSpec(db, profile, tNode, cancel);
        if (isSub) {
            for (const auto& p : spec.partitions) {
                if (p.name == partName) {
                    for (const auto& s : p.subpartitions)
                        out.nodes.append(makePartitionNode(parent, QStringLiteral("subpartition"), tableObj, s, spec, {}, true));
                    break;
                }
            }
            return out;
        }
        QString prevUpper;
        for (const auto& item : spec.partitions) {
            out.nodes.append(makePartitionNode(parent, QStringLiteral("partition"), tableObj, item, spec, prevUpper, false));
            if (item.boundKind == PartitionBoundKind::LessThan &&
                !item.upperBound.trimmed().isEmpty() &&
                item.upperBound.trimmed().compare(QStringLiteral("MAXVALUE"), Qt::CaseInsensitive) != 0) {
                prevUpper = item.upperBound.trimmed();
            }
        }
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
