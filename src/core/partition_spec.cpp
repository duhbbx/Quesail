// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/partition_spec.hpp"
#include "quesail/database.hpp"
#include "quesail/i18n.hpp"

#include <QJsonArray>
#include <QRegularExpression>

namespace quesail {
namespace {

bool isMySqlPartitionEngine(DatabaseKind d) {
    return isMySqlFamily(d) || d == DatabaseKind::GreatSql || d == DatabaseKind::GoldenDb ||
           d == DatabaseKind::TdSql || d == DatabaseKind::PolarDbMySql || d == DatabaseKind::PolarDbX;
}

bool isGaussNativePartitionEngine(DatabaseKind d) {
    return usesGaussCatalog(d);
}

bool isPostgresPartitionEngine(DatabaseKind d) {
    return !isGaussNativePartitionEngine(d) &&
           (usesNativePostgres(d) || usesPostgresJdbcBindings(d) ||
            d == DatabaseKind::CockroachDb || d == DatabaseKind::YugabyteDb || d == DatabaseKind::TimescaleDb);
}

bool isOracleOrDamengPartitionEngine(DatabaseKind d) {
    return usesOracleSql(d) || d == DatabaseKind::Dameng || d == DatabaseKind::YashanDb;
}

void setErr(QString* out, const QString& msg) {
    if (out)
        *out = msg;
}

bool isValidIdent(const QString& s) {
    const QString t = s.trimmed();
    return !t.isEmpty() && !t.contains(QChar(0)) && !t.contains(QLatin1Char(';'));
}

QString qualifyTableName(DatabaseKind driver, const QString& schema, const QString& table) {
    const QString qTable = quoteIdentifier(table.trimmed(), driver);
    const QString s = schema.trimmed();
    if (s.isEmpty())
        return qTable;
    return quoteIdentifier(s, driver) + QLatin1Char('.') + qTable;
}

QString formatTimeLiteral(DatabaseKind driver, const QDate& date, const QString& dateFormat) {
    const QString fmt = dateFormat.trimmed().toUpper();
    if (fmt == QLatin1String("INT_YYYYMMDD"))
        return date.toString(QStringLiteral("yyyyMMdd"));
    if (fmt == QLatin1String("INT_YYYYMM"))
        return date.toString(QStringLiteral("yyyyMM"));
    const QString iso = date.toString(QStringLiteral("yyyy-MM-dd"));
    if (fmt == QLatin1String("TIMESTAMP"))
        return QStringLiteral("TIMESTAMP '%1 00:00:00'").arg(iso);
    if (fmt == QLatin1String("TO_DATE"))
        return QStringLiteral("TO_DATE('%1', 'YYYY-MM-DD')").arg(iso);
    if (fmt == QLatin1String("DATE") || (isOracleOrDamengPartitionEngine(driver) && fmt != QLatin1String("YYYY-MM-DD")))
        return QStringLiteral("DATE '%1'").arg(iso);
    return QStringLiteral("'%1'").arg(iso);
}

QString formatPgBoundClause(const PartitionOpRequest& req) {
    switch (req.boundKind) {
    case PartitionBoundKind::Default:
        return QStringLiteral("DEFAULT");
    case PartitionBoundKind::ListValues:
        return QStringLiteral("FOR VALUES IN (%1)").arg(req.listValues.trimmed());
    case PartitionBoundKind::HashModulus:
        return QStringLiteral("FOR VALUES WITH (MODULUS %1, REMAINDER %2)")
            .arg(qMax(1, req.modulus))
            .arg(qMax(0, req.remainder));
    case PartitionBoundKind::RangeFromTo:
        return QStringLiteral("FOR VALUES FROM (%1) TO (%2)")
            .arg(req.lowerBound.trimmed(), req.upperBound.trimmed());
    case PartitionBoundKind::LessThan:
        return QStringLiteral("FOR VALUES FROM (MINVALUE) TO (%1)").arg(req.upperBound.trimmed());
    case PartitionBoundKind::Raw:
        return req.rawClause.trimmed();
    default:
        return {};
    }
}

QString formatMySqlBoundClause(const PartitionOpRequest& req) {
    if (req.boundKind == PartitionBoundKind::ListValues)
        return QStringLiteral("VALUES IN (%1)").arg(req.listValues.trimmed());
    if (req.boundKind == PartitionBoundKind::Raw && !req.rawClause.trimmed().isEmpty())
        return req.rawClause.trimmed();
    const QString upper = req.upperBound.trimmed();
    if (upper.compare(QStringLiteral("MAXVALUE"), Qt::CaseInsensitive) == 0)
        return QStringLiteral("VALUES LESS THAN MAXVALUE");
    return QStringLiteral("VALUES LESS THAN (%1)").arg(upper);
}

QString formatOracleBoundClause(const PartitionOpRequest& req) {
    if (req.boundKind == PartitionBoundKind::Default)
        return QStringLiteral("VALUES (DEFAULT)");
    if (req.boundKind == PartitionBoundKind::ListValues)
        return QStringLiteral("VALUES (%1)").arg(req.listValues.trimmed());
    if (req.boundKind == PartitionBoundKind::Raw && !req.rawClause.trimmed().isEmpty())
        return req.rawClause.trimmed();
    const QString upper = req.upperBound.trimmed();
    if (upper.compare(QStringLiteral("MAXVALUE"), Qt::CaseInsensitive) == 0)
        return QStringLiteral("VALUES LESS THAN (MAXVALUE)");
    return QStringLiteral("VALUES LESS THAN (%1)").arg(upper);
}

QString escapeSingleQuoted(QString s) {
    s.replace(QLatin1Char('\''), QStringLiteral("''"));
    return s;
}

QString updateGlobalSuffix(const PartitionOpRequest& req) {
    return req.updateGlobalIndexes ? QStringLiteral(" UPDATE GLOBAL INDEXES") : QString{};
}

QJsonObject partitionItemToJson(const TablePartitionItem& item) {
    QJsonObject obj;
    obj.insert(QStringLiteral("originalName"), item.originalName);
    obj.insert(QStringLiteral("name"), item.name);
    obj.insert(QStringLiteral("schema"), item.schema);
    obj.insert(QStringLiteral("boundKind"), partitionBoundKindKey(item.boundKind));
    obj.insert(QStringLiteral("lowerBound"), item.lowerBound);
    obj.insert(QStringLiteral("upperBound"), item.upperBound);
    obj.insert(QStringLiteral("listValues"), item.listValues);
    if (item.modulus != 0)
        obj.insert(QStringLiteral("modulus"), item.modulus);
    if (item.remainder != 0)
        obj.insert(QStringLiteral("remainder"), item.remainder);
    if (!item.rawBoundExpr.isEmpty())
        obj.insert(QStringLiteral("rawBoundExpr"), item.rawBoundExpr);
    if (!item.tablespace.isEmpty())
        obj.insert(QStringLiteral("tablespace"), item.tablespace);
    if (!item.comment.isEmpty())
        obj.insert(QStringLiteral("comment"), item.comment);
    if (item.isSubpartitioned)
        obj.insert(QStringLiteral("isSubpartitioned"), true);
    if (item.ordinalPosition != 0)
        obj.insert(QStringLiteral("ordinalPosition"), item.ordinalPosition);
    if (item.estimatedRows >= 0)
        obj.insert(QStringLiteral("estimatedRows"), item.estimatedRows);
    if (item.dataBytes >= 0)
        obj.insert(QStringLiteral("dataBytes"), item.dataBytes);
    if (item.indexBytes >= 0)
        obj.insert(QStringLiteral("indexBytes"), item.indexBytes);
    if (!item.subpartitions.isEmpty()) {
        QJsonArray subs;
        for (const auto& s : item.subpartitions)
            subs.append(partitionItemToJson(s));
        obj.insert(QStringLiteral("subpartitions"), subs);
    }
    return obj;
}

TablePartitionItem partitionItemFromJson(const QJsonObject& obj) {
    TablePartitionItem item;
    item.originalName = obj.value(QStringLiteral("originalName")).toString();
    item.name = obj.value(QStringLiteral("name")).toString();
    item.schema = obj.value(QStringLiteral("schema")).toString();
    item.boundKind = partitionBoundKindFromKey(obj.value(QStringLiteral("boundKind")).toString());
    item.lowerBound = obj.value(QStringLiteral("lowerBound")).toString();
    item.upperBound = obj.value(QStringLiteral("upperBound")).toString();
    item.listValues = obj.value(QStringLiteral("listValues")).toString();
    item.modulus = obj.value(QStringLiteral("modulus")).toInt();
    item.remainder = obj.value(QStringLiteral("remainder")).toInt();
    item.rawBoundExpr = obj.value(QStringLiteral("rawBoundExpr")).toString();
    item.tablespace = obj.value(QStringLiteral("tablespace")).toString();
    item.comment = obj.value(QStringLiteral("comment")).toString();
    item.isSubpartitioned = obj.value(QStringLiteral("isSubpartitioned")).toBool();
    item.ordinalPosition = obj.value(QStringLiteral("ordinalPosition")).toInt();
    item.estimatedRows = obj.contains(QStringLiteral("estimatedRows"))
        ? obj.value(QStringLiteral("estimatedRows")).toVariant().toLongLong()
        : -1;
    item.dataBytes = obj.contains(QStringLiteral("dataBytes"))
        ? obj.value(QStringLiteral("dataBytes")).toVariant().toLongLong()
        : -1;
    item.indexBytes = obj.contains(QStringLiteral("indexBytes"))
        ? obj.value(QStringLiteral("indexBytes")).toVariant().toLongLong()
        : -1;
    const QJsonArray subs = obj.value(QStringLiteral("subpartitions")).toArray();
    for (int i = 0; i < int(subs.size()); ++i) {
        if (subs.at(i).isObject())
            item.subpartitions.append(partitionItemFromJson(subs.at(i).toObject()));
    }
    return item;
}

} // namespace

PartitionCapabilities partitionCapabilitiesFor(DatabaseKind driver) {
    PartitionCapabilities caps;
    if (isMySqlPartitionEngine(driver)) {
        caps.supportsPartitions = true;
        caps.supportsSubpartitions = true;
        caps.requiresPartitionKeyInUniqueIndexes = true;
        caps.supportsPartitionComments = true;
        caps.supportsMultiPartitionQuery = true;
        caps.supportsBatchDrop = true;
        caps.supportsSubpartitionQuery = true;
        caps.supportedStrategies = QVector<PartitionStrategy>{
            PartitionStrategy::Range, PartitionStrategy::RangeColumns,
            PartitionStrategy::List, PartitionStrategy::ListColumns,
            PartitionStrategy::Hash, PartitionStrategy::LinearHash,
            PartitionStrategy::Key, PartitionStrategy::LinearKey
        };
        caps.supportedOps = QVector<PartitionOpKind>{
            PartitionOpKind::Add, PartitionOpKind::BatchAddByTime,
            PartitionOpKind::Drop, PartitionOpKind::Truncate,
            PartitionOpKind::Split, PartitionOpKind::Merge,
            PartitionOpKind::Reorganize, PartitionOpKind::Coalesce,
            PartitionOpKind::Exchange, PartitionOpKind::Analyze,
            PartitionOpKind::Rebuild, PartitionOpKind::Check,
            PartitionOpKind::RemovePartitioning
        };
        if (driver != DatabaseKind::TiDB) {
            caps.supportedOps.push_back(PartitionOpKind::Optimize);
            caps.supportedOps.push_back(PartitionOpKind::Repair);
        }
        return caps;
    }
    if (isGaussNativePartitionEngine(driver)) {
        caps.supportsPartitions = true;
        caps.supportsSubpartitions = true;
        caps.supportsDefaultPartition = true;
        caps.supportsInterval = true;
        caps.supportsUpdateGlobalIndexes = true;
        caps.supportsBatchDrop = true;
        caps.supportsSubpartitionQuery = true;
        caps.usesChildTablePartitions = false;
        caps.supportedStrategies = QVector<PartitionStrategy>{
            PartitionStrategy::Range, PartitionStrategy::Interval,
            PartitionStrategy::List, PartitionStrategy::Hash
        };
        caps.supportedOps = QVector<PartitionOpKind>{
            PartitionOpKind::Add, PartitionOpKind::BatchAddByTime,
            PartitionOpKind::Drop, PartitionOpKind::Truncate,
            PartitionOpKind::Split, PartitionOpKind::Merge,
            PartitionOpKind::Exchange, PartitionOpKind::Analyze,
            PartitionOpKind::MoveTablespace
        };
        return caps;
    }
    if (isPostgresPartitionEngine(driver)) {
        caps.supportsPartitions = true;
        caps.supportsSubpartitions = true;
        caps.supportsDefaultPartition = true;
        caps.usesChildTablePartitions = true;
        caps.requiresPartitionKeyInUniqueIndexes = true;
        caps.supportsBatchDrop = true;
        caps.supportsSubpartitionQuery = true;
        caps.supportsDetachConcurrently =
            (driver == DatabaseKind::PostgreSQL || driver == DatabaseKind::CustomPostgres ||
             driver == DatabaseKind::PolarDbPostgres || driver == DatabaseKind::IvorySql);
        caps.supportsPartitionComments = true;
        caps.supportedStrategies = QVector<PartitionStrategy>{
            PartitionStrategy::Range, PartitionStrategy::List, PartitionStrategy::Hash
        };
        caps.supportedOps = QVector<PartitionOpKind>{
            PartitionOpKind::Add, PartitionOpKind::BatchAddByTime,
            PartitionOpKind::Drop, PartitionOpKind::Truncate,
            PartitionOpKind::Split, PartitionOpKind::Merge,
            PartitionOpKind::Attach, PartitionOpKind::Detach,
            PartitionOpKind::Analyze, PartitionOpKind::MoveTablespace
        };
        return caps;
    }
    if (isOracleOrDamengPartitionEngine(driver)) {
        caps.supportsPartitions = true;
        caps.supportsSubpartitions = true;
        caps.supportsDefaultPartition = true;
        caps.supportsInterval = true;
        caps.supportsUpdateGlobalIndexes = true;
        caps.supportsBatchDrop = true;
        caps.supportsSubpartitionQuery = true;
        caps.supportedStrategies = QVector<PartitionStrategy>{
            PartitionStrategy::Range, PartitionStrategy::List, PartitionStrategy::Hash,
            PartitionStrategy::Interval, PartitionStrategy::System, PartitionStrategy::Reference
        };
        caps.supportedOps = QVector<PartitionOpKind>{
            PartitionOpKind::Add, PartitionOpKind::BatchAddByTime,
            PartitionOpKind::Drop, PartitionOpKind::Truncate,
            PartitionOpKind::Split, PartitionOpKind::Merge,
            PartitionOpKind::Exchange, PartitionOpKind::Analyze,
            PartitionOpKind::Rebuild, PartitionOpKind::MoveTablespace
        };
        return caps;
    }
    if (driver == DatabaseKind::SQLServer) {
        caps.supportsPartitions = true;
        caps.supportsStandalonePartitionObjects = true;
        caps.supportedStrategies = QVector<PartitionStrategy>{PartitionStrategy::Range};
        caps.supportedOps = QVector<PartitionOpKind>{
            PartitionOpKind::Add, PartitionOpKind::BatchAddByTime,
            PartitionOpKind::Split, PartitionOpKind::Merge,
            PartitionOpKind::Truncate, PartitionOpKind::Exchange,
            PartitionOpKind::Rebuild
        };
        return caps;
    }
    if (driver == DatabaseKind::Db2) {
        caps.supportsPartitions = true;
        caps.supportedStrategies = QVector<PartitionStrategy>{PartitionStrategy::Range};
        caps.supportedOps = QVector<PartitionOpKind>{
            PartitionOpKind::Add, PartitionOpKind::Detach, PartitionOpKind::Attach
        };
        return caps;
    }
    if (populateOlapPartitionCapabilities(driver, caps))
        return caps;
    return caps;
}

bool supportsRelationalTablePartitions(DatabaseKind driver) {
    return partitionCapabilitiesFor(driver).supportsPartitions;
}

QString partitionStrategyKey(PartitionStrategy s) {
    switch (s) {
    case PartitionStrategy::Range: return QStringLiteral("RANGE");
    case PartitionStrategy::RangeColumns: return QStringLiteral("RANGE COLUMNS");
    case PartitionStrategy::List: return QStringLiteral("LIST");
    case PartitionStrategy::ListColumns: return QStringLiteral("LIST COLUMNS");
    case PartitionStrategy::Hash: return QStringLiteral("HASH");
    case PartitionStrategy::LinearHash: return QStringLiteral("LINEAR HASH");
    case PartitionStrategy::Key: return QStringLiteral("KEY");
    case PartitionStrategy::LinearKey: return QStringLiteral("LINEAR KEY");
    case PartitionStrategy::Interval: return QStringLiteral("INTERVAL");
    case PartitionStrategy::System: return QStringLiteral("SYSTEM");
    case PartitionStrategy::Reference: return QStringLiteral("REFERENCE");
    case PartitionStrategy::CustomRaw: return QStringLiteral("CUSTOM");
    default: return QStringLiteral("NONE");
    }
}

PartitionStrategy partitionStrategyFromKey(const QString& key) {
    const QString u = key.trimmed().toUpper();
    if (u == QLatin1String("RANGE")) return PartitionStrategy::Range;
    if (u == QLatin1String("RANGE COLUMNS")) return PartitionStrategy::RangeColumns;
    if (u == QLatin1String("LIST")) return PartitionStrategy::List;
    if (u == QLatin1String("LIST COLUMNS")) return PartitionStrategy::ListColumns;
    if (u == QLatin1String("HASH")) return PartitionStrategy::Hash;
    if (u == QLatin1String("LINEAR HASH")) return PartitionStrategy::LinearHash;
    if (u == QLatin1String("KEY")) return PartitionStrategy::Key;
    if (u == QLatin1String("LINEAR KEY")) return PartitionStrategy::LinearKey;
    if (u == QLatin1String("INTERVAL")) return PartitionStrategy::Interval;
    if (u == QLatin1String("SYSTEM")) return PartitionStrategy::System;
    if (u == QLatin1String("REFERENCE")) return PartitionStrategy::Reference;
    if (u == QLatin1String("CUSTOM")) return PartitionStrategy::CustomRaw;
    return PartitionStrategy::None;
}

QString partitionStrategyLabel(PartitionStrategy s) {
    switch (s) {
    case PartitionStrategy::Range: return QStringLiteral("RANGE");
    case PartitionStrategy::RangeColumns: return QStringLiteral("RANGE COLUMNS");
    case PartitionStrategy::List: return QStringLiteral("LIST");
    case PartitionStrategy::ListColumns: return QStringLiteral("LIST COLUMNS");
    case PartitionStrategy::Hash: return QStringLiteral("HASH");
    case PartitionStrategy::LinearHash: return QStringLiteral("LINEAR HASH");
    case PartitionStrategy::Key: return QStringLiteral("KEY");
    case PartitionStrategy::LinearKey: return QStringLiteral("LINEAR KEY");
    case PartitionStrategy::Interval: return QStringLiteral("INTERVAL");
    case PartitionStrategy::System: return QStringLiteral("SYSTEM");
    case PartitionStrategy::Reference: return QStringLiteral("REFERENCE");
    case PartitionStrategy::CustomRaw: return quesail::trText(QStringLiteral("自定义"));
    default: return quesail::trText(QStringLiteral("未分区"));
    }
}

QString partitionBoundKindKey(PartitionBoundKind kind) {
    switch (kind) {
    case PartitionBoundKind::LessThan: return QStringLiteral("lessThan");
    case PartitionBoundKind::RangeFromTo: return QStringLiteral("rangeFromTo");
    case PartitionBoundKind::ListValues: return QStringLiteral("listValues");
    case PartitionBoundKind::HashModulus: return QStringLiteral("hashModulus");
    case PartitionBoundKind::Default: return QStringLiteral("default");
    case PartitionBoundKind::AutoHash: return QStringLiteral("autoHash");
    case PartitionBoundKind::Raw: return QStringLiteral("raw");
    default: return QStringLiteral("none");
    }
}

PartitionBoundKind partitionBoundKindFromKey(const QString& key) {
    if (key == QLatin1String("lessThan")) return PartitionBoundKind::LessThan;
    if (key == QLatin1String("rangeFromTo")) return PartitionBoundKind::RangeFromTo;
    if (key == QLatin1String("listValues")) return PartitionBoundKind::ListValues;
    if (key == QLatin1String("hashModulus")) return PartitionBoundKind::HashModulus;
    if (key == QLatin1String("default")) return PartitionBoundKind::Default;
    if (key == QLatin1String("autoHash")) return PartitionBoundKind::AutoHash;
    if (key == QLatin1String("raw")) return PartitionBoundKind::Raw;
    return PartitionBoundKind::None;
}

QString partitionOpLabel(PartitionOpKind op) {
    switch (op) {
    case PartitionOpKind::Add: return quesail::trText(QStringLiteral("新增分区"));
    case PartitionOpKind::BatchAddByTime: return quesail::trText(QStringLiteral("按时间批量生成分区"));
    case PartitionOpKind::Drop: return quesail::trText(QStringLiteral("删除分区"));
    case PartitionOpKind::Truncate: return quesail::trText(QStringLiteral("清空分区数据"));
    case PartitionOpKind::Split: return quesail::trText(QStringLiteral("拆分分区"));
    case PartitionOpKind::Merge: return quesail::trText(QStringLiteral("合并分区"));
    case PartitionOpKind::Reorganize: return quesail::trText(QStringLiteral("重组分区"));
    case PartitionOpKind::Coalesce: return quesail::trText(QStringLiteral("收缩合并哈希分区"));
    case PartitionOpKind::Attach: return quesail::trText(QStringLiteral("挂载分区"));
    case PartitionOpKind::Detach: return quesail::trText(QStringLiteral("卸载分区"));
    case PartitionOpKind::Exchange: return quesail::trText(QStringLiteral("交换分区"));
    case PartitionOpKind::Analyze: return quesail::trText(QStringLiteral("分析统计信息"));
    case PartitionOpKind::Rebuild: return quesail::trText(QStringLiteral("重建分区"));
    case PartitionOpKind::Optimize: return quesail::trText(QStringLiteral("优化分区"));
    case PartitionOpKind::MoveTablespace: return quesail::trText(QStringLiteral("移动表空间"));
    case PartitionOpKind::Check: return quesail::trText(QStringLiteral("检查分区"));
    case PartitionOpKind::Repair: return quesail::trText(QStringLiteral("修复分区"));
    case PartitionOpKind::RemovePartitioning: return quesail::trText(QStringLiteral("取消分区"));
    case PartitionOpKind::Freeze: return quesail::trText(QStringLiteral("冻结快照"));
    case PartitionOpKind::ModifyStorage: return quesail::trText(QStringLiteral("调整存储介质"));
    }
    return {};
}

QString formatPartitionBoundDisplay(const TablePartitionItem& item) {
    if ((item.boundKind == PartitionBoundKind::Raw || item.boundKind == PartitionBoundKind::None) &&
        !item.rawBoundExpr.trimmed().isEmpty())
        return item.rawBoundExpr.trimmed();
    switch (item.boundKind) {
    case PartitionBoundKind::Default:
        return QStringLiteral("DEFAULT");
    case PartitionBoundKind::RangeFromTo:
        return QStringLiteral("[%1, %2)").arg(item.lowerBound, item.upperBound);
    case PartitionBoundKind::LessThan:
        return QStringLiteral("< %1").arg(item.upperBound);
    case PartitionBoundKind::ListValues:
        return QStringLiteral("IN (%1)").arg(item.listValues);
    case PartitionBoundKind::HashModulus:
        return QStringLiteral("MOD(%1) = %2").arg(item.modulus).arg(item.remainder);
    case PartitionBoundKind::AutoHash:
        return QStringLiteral("HASH");
    default:
        return item.upperBound;
    }
}

QJsonObject partitionSpecToJson(const TablePartitionSpec& spec) {
    QJsonObject obj;
    obj.insert(QStringLiteral("enabled"), spec.enabled);
    obj.insert(QStringLiteral("strategy"), partitionStrategyKey(spec.strategy));
    if (!spec.keyColumns.isEmpty())
        obj.insert(QStringLiteral("keyColumns"), QJsonArray::fromStringList(spec.keyColumns));
    if (!spec.keyExpression.isEmpty())
        obj.insert(QStringLiteral("keyExpression"), spec.keyExpression);
    if (spec.hashPartitionCount > 0)
        obj.insert(QStringLiteral("hashPartitionCount"), spec.hashPartitionCount);
    if (!spec.intervalExpression.isEmpty())
        obj.insert(QStringLiteral("intervalExpression"), spec.intervalExpression);
    if (spec.subpartitionStrategy != PartitionStrategy::None)
        obj.insert(QStringLiteral("subpartitionStrategy"), partitionStrategyKey(spec.subpartitionStrategy));
    if (!spec.subpartitionColumns.isEmpty())
        obj.insert(QStringLiteral("subpartitionColumns"), QJsonArray::fromStringList(spec.subpartitionColumns));
    if (!spec.subpartitionExpression.isEmpty())
        obj.insert(QStringLiteral("subpartitionExpression"), spec.subpartitionExpression);
    if (spec.subpartitionCount > 0)
        obj.insert(QStringLiteral("subpartitionCount"), spec.subpartitionCount);
    if (!spec.sqlServerFunctionName.isEmpty())
        obj.insert(QStringLiteral("sqlServerFunctionName"), spec.sqlServerFunctionName);
    if (!spec.sqlServerSchemeName.isEmpty())
        obj.insert(QStringLiteral("sqlServerSchemeName"), spec.sqlServerSchemeName);
    obj.insert(QStringLiteral("sqlServerRangeSide"),
               spec.sqlServerRangeSide == SqlServerRangeSide::Left ? QStringLiteral("LEFT") : QStringLiteral("RIGHT"));
    if (!spec.sqlServerBoundaryType.isEmpty())
        obj.insert(QStringLiteral("sqlServerBoundaryType"), spec.sqlServerBoundaryType);
    if (!spec.sqlServerFilegroups.isEmpty())
        obj.insert(QStringLiteral("sqlServerFilegroups"), QJsonArray::fromStringList(spec.sqlServerFilegroups));
    if (!spec.rawPartitionClause.isEmpty())
        obj.insert(QStringLiteral("rawPartitionClause"), spec.rawPartitionClause);
    QJsonArray arr;
    for (const auto& item : spec.partitions)
        arr.append(partitionItemToJson(item));
    obj.insert(QStringLiteral("partitions"), arr);
    return obj;
}

TablePartitionSpec partitionSpecFromJson(const QJsonObject& obj) {
    TablePartitionSpec spec;
    spec.enabled = obj.value(QStringLiteral("enabled")).toBool();
    spec.strategy = partitionStrategyFromKey(obj.value(QStringLiteral("strategy")).toString());
    const QJsonArray keys = obj.value(QStringLiteral("keyColumns")).toArray();
    for (int i = 0; i < int(keys.size()); ++i)
        spec.keyColumns.append(keys.at(i).toString());
    spec.keyExpression = obj.value(QStringLiteral("keyExpression")).toString();
    spec.hashPartitionCount = obj.value(QStringLiteral("hashPartitionCount")).toInt();
    spec.intervalExpression = obj.value(QStringLiteral("intervalExpression")).toString();
    spec.subpartitionStrategy = partitionStrategyFromKey(obj.value(QStringLiteral("subpartitionStrategy")).toString());
    const QJsonArray subKeys = obj.value(QStringLiteral("subpartitionColumns")).toArray();
    for (int i = 0; i < int(subKeys.size()); ++i)
        spec.subpartitionColumns.append(subKeys.at(i).toString());
    spec.subpartitionExpression = obj.value(QStringLiteral("subpartitionExpression")).toString();
    spec.subpartitionCount = obj.value(QStringLiteral("subpartitionCount")).toInt();
    spec.sqlServerFunctionName = obj.value(QStringLiteral("sqlServerFunctionName")).toString();
    spec.sqlServerSchemeName = obj.value(QStringLiteral("sqlServerSchemeName")).toString();
    spec.sqlServerRangeSide = obj.value(QStringLiteral("sqlServerRangeSide")).toString().compare(
                                  QStringLiteral("LEFT"), Qt::CaseInsensitive) == 0
        ? SqlServerRangeSide::Left
        : SqlServerRangeSide::Right;
    spec.sqlServerBoundaryType = obj.value(QStringLiteral("sqlServerBoundaryType")).toString();
    const QJsonArray fgs = obj.value(QStringLiteral("sqlServerFilegroups")).toArray();
    for (int i = 0; i < int(fgs.size()); ++i)
        spec.sqlServerFilegroups.append(fgs.at(i).toString());
    spec.rawPartitionClause = obj.value(QStringLiteral("rawPartitionClause")).toString();
    const QJsonArray arr = obj.value(QStringLiteral("partitions")).toArray();
    for (int i = 0; i < int(arr.size()); ++i) {
        if (arr.at(i).isObject())
            spec.partitions.append(partitionItemFromJson(arr.at(i).toObject()));
    }
    return spec;
}

QVector<TablePartitionItem> generateTimePartitionItems(DatabaseKind driver, const TimePartitionBatchSpec& spec) {
    QVector<TablePartitionItem> out;
    if (!spec.startDate.isValid() || spec.count <= 0)
        return out;
    const int capped = qMin(spec.count, 400);
    const QString prefix = spec.prefix.trimmed().isEmpty() ? QStringLiteral("p_") : spec.prefix.trimmed();
    QDate cursor = spec.startDate;
    if (spec.granularity == TimePartitionGranularity::Monthly)
        cursor = QDate(cursor.year(), cursor.month(), 1);
    else if (spec.granularity == TimePartitionGranularity::Yearly)
        cursor = QDate(cursor.year(), 1, 1);

    const bool pg = isPostgresPartitionEngine(driver);
    for (int i = 0; i < capped; ++i) {
        QDate next = cursor;
        QString suffix;
        if (spec.granularity == TimePartitionGranularity::Daily) {
            next = cursor.addDays(1);
            suffix = cursor.toString(QStringLiteral("yyyyMMdd"));
        } else if (spec.granularity == TimePartitionGranularity::Monthly) {
            next = cursor.addMonths(1);
            suffix = cursor.toString(QStringLiteral("yyyyMM"));
        } else {
            next = cursor.addYears(1);
            suffix = cursor.toString(QStringLiteral("yyyy"));
        }

        TablePartitionItem item;
        item.name = prefix + suffix;
        item.tablespace = spec.tablespace.trimmed();
        item.ordinalPosition = i + 1;
        if (pg) {
            item.boundKind = PartitionBoundKind::RangeFromTo;
            item.lowerBound = formatTimeLiteral(driver, cursor, spec.dateFormat);
            item.upperBound = formatTimeLiteral(driver, next, spec.dateFormat);
        } else if (driver == DatabaseKind::SQLServer) {
            item.boundKind = PartitionBoundKind::LessThan;
            item.upperBound = formatTimeLiteral(driver, cursor, spec.dateFormat);
        } else {
            item.boundKind = PartitionBoundKind::LessThan;
            item.upperBound = formatTimeLiteral(driver, next, spec.dateFormat);
        }
        out.append(item);
        cursor = next;
    }

    if (spec.includeCatchAll && driver != DatabaseKind::SQLServer) {
        TablePartitionItem catchAll;
        catchAll.tablespace = spec.tablespace.trimmed();
        catchAll.ordinalPosition = int(out.size()) + 1;
        if (pg) {
            catchAll.name = prefix + QStringLiteral("default");
            catchAll.boundKind = PartitionBoundKind::Default;
        } else {
            catchAll.name = prefix + QStringLiteral("max");
            catchAll.boundKind = PartitionBoundKind::LessThan;
            catchAll.upperBound = QStringLiteral("MAXVALUE");
        }
        out.append(catchAll);
    }
    return out;
}

QStringList buildPartitionOpSql(DatabaseKind driver, const PartitionOpRequest& req, QString* errorOut) {
    if (errorOut)
        errorOut->clear();
    const auto caps = partitionCapabilitiesFor(driver);
    if (!caps.supportsPartitions) {
        setErr(errorOut, quesail::trText(QStringLiteral("当前数据库不支持关系型表分区操作。")));
        return {};
    }
    if (!isValidIdent(req.tableName) && driver != DatabaseKind::SQLServer) {
        setErr(errorOut, quesail::trText(QStringLiteral("表名无效或为空。")));
        return {};
    }
    const QString target = isValidIdent(req.tableName)
        ? qualifyTableName(driver, req.schema, req.tableName)
        : QString{};

    QStringList olapSql;
    if (buildOlapPartitionOpSql(driver, req, olapSql, errorOut))
        return olapSql;

    if (isMySqlPartitionEngine(driver)) {
        switch (req.op) {
        case PartitionOpKind::Add: {
            if (req.boundKind == PartitionBoundKind::AutoHash) {
                return QStringList{QStringLiteral("ALTER TABLE %1 ADD PARTITION PARTITIONS %2;")
                                       .arg(target)
                                       .arg(qMax(1, req.hashCount))};
            }
            if (!isValidIdent(req.partitionName)) {
                setErr(errorOut, quesail::trText(QStringLiteral("分区名无效或为空。")));
                return {};
            }
            const QString bound = formatMySqlBoundClause(req);
            if (bound.isEmpty()) {
                setErr(errorOut, quesail::trText(QStringLiteral("请填写有效的分区边界。")));
                return {};
            }
            QString ts;
            if (!req.tablespace.trimmed().isEmpty())
                ts = QStringLiteral(" TABLESPACE = ") + quoteIdentifier(req.tablespace.trimmed(), driver);
            QString cmt;
            if (!req.comment.trimmed().isEmpty())
                cmt = QStringLiteral(" COMMENT = '%1'").arg(escapeSingleQuoted(req.comment.trimmed()));
            return QStringList{QStringLiteral("ALTER TABLE %1 ADD PARTITION (PARTITION %2 %3%4%5);")
                                   .arg(target, quoteIdentifier(req.partitionName.trimmed(), driver), bound, ts, cmt)};
        }
        case PartitionOpKind::Drop:
            if (!isValidIdent(req.partitionName)) {
                setErr(errorOut, quesail::trText(QStringLiteral("请选择要删除的分区。")));
                return {};
            }
            return QStringList{QStringLiteral("ALTER TABLE %1 DROP PARTITION %2;")
                                   .arg(target, quoteIdentifier(req.partitionName.trimmed(), driver))};
        case PartitionOpKind::Truncate:
            if (!isValidIdent(req.partitionName)) {
                setErr(errorOut, quesail::trText(QStringLiteral("请选择要清空的分区。")));
                return {};
            }
            return QStringList{QStringLiteral("ALTER TABLE %1 TRUNCATE PARTITION %2;")
                                   .arg(target, quoteIdentifier(req.partitionName.trimmed(), driver))};
        case PartitionOpKind::Reorganize:
            if (!isValidIdent(req.partitionName) || req.rawClause.trimmed().isEmpty()) {
                setErr(errorOut, quesail::trText(QStringLiteral("重组分区需要指定源分区与目标分区定义。")));
                return {};
            }
            return QStringList{QStringLiteral("ALTER TABLE %1 REORGANIZE PARTITION %2 INTO (%3);")
                                   .arg(target, quoteIdentifier(req.partitionName.trimmed(), driver), req.rawClause.trimmed())};
        case PartitionOpKind::Coalesce:
            return QStringList{QStringLiteral("ALTER TABLE %1 COALESCE PARTITION %2;")
                                   .arg(target)
                                   .arg(qMax(1, req.hashCount))};
        case PartitionOpKind::Exchange:
            if (!isValidIdent(req.partitionName) || !isValidIdent(req.targetTableName)) {
                setErr(errorOut, quesail::trText(QStringLiteral("交换分区需要指定分区名与目标表名。")));
                return {};
            }
            return QStringList{QStringLiteral("ALTER TABLE %1 EXCHANGE PARTITION %2 WITH TABLE %3%4;")
                                   .arg(target,
                                        quoteIdentifier(req.partitionName.trimmed(), driver),
                                        qualifyTableName(driver, req.targetSchema, req.targetTableName),
                                        req.withoutValidation ? QStringLiteral(" WITHOUT VALIDATION") : QString{})};
        case PartitionOpKind::Analyze:
            if (!isValidIdent(req.partitionName)) {
                setErr(errorOut, quesail::trText(QStringLiteral("请选择要分析的分区。")));
                return {};
            }
            return QStringList{QStringLiteral("ALTER TABLE %1 ANALYZE PARTITION %2;")
                                   .arg(target, quoteIdentifier(req.partitionName.trimmed(), driver))};
        case PartitionOpKind::Rebuild:
            if (!isValidIdent(req.partitionName)) {
                setErr(errorOut, quesail::trText(QStringLiteral("请选择要重建的分区。")));
                return {};
            }
            return QStringList{QStringLiteral("ALTER TABLE %1 REBUILD PARTITION %2;")
                                   .arg(target, quoteIdentifier(req.partitionName.trimmed(), driver))};
        case PartitionOpKind::Optimize:
            if (!isValidIdent(req.partitionName)) {
                setErr(errorOut, quesail::trText(QStringLiteral("请选择要优化的分区。")));
                return {};
            }
            return QStringList{QStringLiteral("ALTER TABLE %1 OPTIMIZE PARTITION %2;")
                                   .arg(target, quoteIdentifier(req.partitionName.trimmed(), driver))};
        case PartitionOpKind::Check:
            if (!isValidIdent(req.partitionName)) {
                setErr(errorOut, quesail::trText(QStringLiteral("请选择要检查的分区。")));
                return {};
            }
            return QStringList{QStringLiteral("ALTER TABLE %1 CHECK PARTITION %2;")
                                   .arg(target, quoteIdentifier(req.partitionName.trimmed(), driver))};
        case PartitionOpKind::Repair:
            if (!isValidIdent(req.partitionName)) {
                setErr(errorOut, quesail::trText(QStringLiteral("请选择要修复的分区。")));
                return {};
            }
            return QStringList{QStringLiteral("ALTER TABLE %1 REPAIR PARTITION %2;")
                                   .arg(target, quoteIdentifier(req.partitionName.trimmed(), driver))};
        case PartitionOpKind::RemovePartitioning:
            return QStringList{QStringLiteral("ALTER TABLE %1 REMOVE PARTITIONING;").arg(target)};
        case PartitionOpKind::Merge:
            return buildSmartMySqlMergeSql(driver, req, errorOut);
        case PartitionOpKind::Split:
            return buildSmartMySqlSplitSql(driver, req, errorOut);
        default:
            setErr(errorOut, quesail::trText(QStringLiteral("MySQL 系列不支持该分区操作。")));
            return {};
        }
    }

    if (isGaussNativePartitionEngine(driver)) {
        const QString pName = req.partitionName.trimmed();
        const QString qPart = isValidIdent(pName) ? quoteIdentifier(pName, driver) : QString{};
        const QString globalIdxSuffix = req.updateGlobalIndexes ? QStringLiteral(" UPDATE GLOBAL INDEX") : QString{};
        switch (req.op) {
        case PartitionOpKind::Add: {
            if (qPart.isEmpty()) {
                setErr(errorOut, quesail::trText(QStringLiteral("分区名无效或为空。")));
                return {};
            }
            const QString bound = formatOracleBoundClause(req);
            if (bound.isEmpty()) {
                setErr(errorOut, quesail::trText(QStringLiteral("请填写有效的分区边界。")));
                return {};
            }
            QString ts;
            if (!req.tablespace.trimmed().isEmpty())
                ts = QStringLiteral(" TABLESPACE ") + quoteIdentifier(req.tablespace.trimmed(), driver);
            return QStringList{QStringLiteral("ALTER TABLE %1 ADD PARTITION %2 %3%4;")
                                   .arg(target, qPart, bound, ts)};
        }
        case PartitionOpKind::Drop:
            if (qPart.isEmpty()) {
                setErr(errorOut, quesail::trText(QStringLiteral("请选择要删除的分区。")));
                return {};
            }
            return QStringList{QStringLiteral("ALTER TABLE %1 DROP PARTITION %2%3;")
                                   .arg(target, qPart, globalIdxSuffix)};
        case PartitionOpKind::Truncate:
            if (qPart.isEmpty()) {
                setErr(errorOut, quesail::trText(QStringLiteral("请选择要清空的分区。")));
                return {};
            }
            return QStringList{QStringLiteral("ALTER TABLE %1 TRUNCATE PARTITION %2%3;")
                                   .arg(target, qPart, globalIdxSuffix)};
        case PartitionOpKind::Split: {
            if (qPart.isEmpty() || req.upperBound.trimmed().isEmpty()) {
                setErr(errorOut, quesail::trText(QStringLiteral("拆分分区需要指定源分区与切分边界。")));
                return {};
            }
            const QString secondName = req.secondPartitionName.trimmed().isEmpty()
                ? (pName + QStringLiteral("_high"))
                : req.secondPartitionName.trimmed();
            const QString firstName = req.targetTableName.trimmed().isEmpty()
                ? (pName + QStringLiteral("_low"))
                : req.targetTableName.trimmed();
            const QString intoClause = !req.rawClause.trimmed().isEmpty()
                ? req.rawClause.trimmed()
                : QStringLiteral("PARTITION %1, PARTITION %2")
                      .arg(quoteIdentifier(firstName, driver), quoteIdentifier(secondName, driver));
            return QStringList{QStringLiteral("ALTER TABLE %1 SPLIT PARTITION %2 AT (%3) INTO (%4)%5;")
                                   .arg(target, qPart, req.upperBound.trimmed(), intoClause, globalIdxSuffix)};
        }
        case PartitionOpKind::Merge: {
            if (qPart.isEmpty() || !isValidIdent(req.secondPartitionName)) {
                setErr(errorOut, quesail::trText(QStringLiteral("合并分区需要指定两个源分区。")));
                return {};
            }
            const QString merged = req.targetTableName.trimmed().isEmpty()
                ? req.secondPartitionName.trimmed()
                : req.targetTableName.trimmed();
            return QStringList{QStringLiteral("ALTER TABLE %1 MERGE PARTITIONS %2, %3 INTO PARTITION %4%5;")
                                   .arg(target, qPart, quoteIdentifier(req.secondPartitionName.trimmed(), driver),
                                        quoteIdentifier(merged, driver), globalIdxSuffix)};
        }
        case PartitionOpKind::Exchange:
            if (qPart.isEmpty() || !isValidIdent(req.targetTableName)) {
                setErr(errorOut, quesail::trText(QStringLiteral("交换分区需要指定分区名与目标表名。")));
                return {};
            }
            return QStringList{QStringLiteral("ALTER TABLE %1 EXCHANGE PARTITION (%2) WITH TABLE %3%4%5;")
                                   .arg(target, qPart, qualifyTableName(driver, req.targetSchema, req.targetTableName),
                                        req.withoutValidation ? QStringLiteral(" WITHOUT VALIDATION") : QString{},
                                        globalIdxSuffix)};
        case PartitionOpKind::Analyze:
            if (qPart.isEmpty()) {
                setErr(errorOut, quesail::trText(QStringLiteral("请选择要分析的分区。")));
                return {};
            }
            return QStringList{QStringLiteral("ANALYZE %1 PARTITION (%2);").arg(target, qPart)};
        case PartitionOpKind::MoveTablespace:
            if (qPart.isEmpty() || !isValidIdent(req.tablespace)) {
                setErr(errorOut, quesail::trText(QStringLiteral("迁移分区表空间需要指定目标表空间。")));
                return {};
            }
            return QStringList{QStringLiteral("ALTER TABLE %1 MOVE PARTITION %2 TABLESPACE %3;")
                                   .arg(target, qPart, quoteIdentifier(req.tablespace.trimmed(), driver))};
        default:
            setErr(errorOut, quesail::trText(QStringLiteral("openGauss / GaussDB 不支持该分区操作。")));
            return {};
        }
    }

    if (isPostgresPartitionEngine(driver)) {
        const QString childSchema = req.targetSchema.trimmed().isEmpty() ? req.schema.trimmed() : req.targetSchema.trimmed();
        const QString childQual = isValidIdent(req.partitionName)
            ? qualifyTableName(driver, childSchema, req.partitionName)
            : QString{};
        switch (req.op) {
        case PartitionOpKind::Add: {
            if (!isValidIdent(req.partitionName)) {
                setErr(errorOut, quesail::trText(QStringLiteral("分区名无效或为空。")));
                return {};
            }
            const QString bound = formatPgBoundClause(req);
            if (bound.isEmpty()) {
                setErr(errorOut, quesail::trText(QStringLiteral("请填写有效的分区边界。")));
                return {};
            }
            QString ts;
            if (!req.tablespace.trimmed().isEmpty())
                ts = QStringLiteral(" TABLESPACE ") + quoteIdentifier(req.tablespace.trimmed(), driver);
            QStringList stmts{QStringLiteral("CREATE TABLE %1 PARTITION OF %2 %3%4;")
                                  .arg(childQual, target, bound, ts)};
            if (!req.comment.trimmed().isEmpty())
                stmts.append(QStringLiteral("COMMENT ON TABLE %1 IS '%2';")
                                 .arg(childQual, escapeSingleQuoted(req.comment.trimmed())));
            return stmts;
        }
        case PartitionOpKind::Attach: {
            const QString srcName = req.targetTableName.trimmed().isEmpty() ? req.partitionName : req.targetTableName;
            if (!isValidIdent(srcName)) {
                setErr(errorOut, quesail::trText(QStringLiteral("请指定待挂载的分区表名。")));
                return {};
            }
            const QString bound = formatPgBoundClause(req);
            if (bound.isEmpty()) {
                setErr(errorOut, quesail::trText(QStringLiteral("请填写挂载分区的边界定义。")));
                return {};
            }
            return QStringList{QStringLiteral("ALTER TABLE %1 ATTACH PARTITION %2 %3;")
                                   .arg(target, qualifyTableName(driver, childSchema, srcName), bound)};
        }
        case PartitionOpKind::Detach:
            if (!isValidIdent(req.partitionName)) {
                setErr(errorOut, quesail::trText(QStringLiteral("请选择要卸载的分区。")));
                return {};
            }
            return QStringList{QStringLiteral("ALTER TABLE %1 DETACH PARTITION %2%3;")
                                   .arg(target,
                                        childQual,
                                        (req.detachConcurrently && caps.supportsDetachConcurrently)
                                            ? QStringLiteral(" CONCURRENTLY")
                                            : QString{})};
        case PartitionOpKind::Drop:
            if (!isValidIdent(req.partitionName)) {
                setErr(errorOut, quesail::trText(QStringLiteral("请选择要删除的分区。")));
                return {};
            }
            return QStringList{QStringLiteral("DROP TABLE %1;").arg(childQual)};
        case PartitionOpKind::Truncate:
            if (!isValidIdent(req.partitionName)) {
                setErr(errorOut, quesail::trText(QStringLiteral("请选择要清空的分区。")));
                return {};
            }
            return QStringList{QStringLiteral("TRUNCATE TABLE %1;").arg(childQual)};
        case PartitionOpKind::Analyze:
            if (!isValidIdent(req.partitionName)) {
                setErr(errorOut, quesail::trText(QStringLiteral("请选择要分析的分区。")));
                return {};
            }
            return QStringList{QStringLiteral("ANALYZE %1;").arg(childQual)};
        case PartitionOpKind::MoveTablespace:
            if (!isValidIdent(req.partitionName) || !isValidIdent(req.tablespace)) {
                setErr(errorOut, quesail::trText(QStringLiteral("移动表空间需要指定分区名和目标表空间。")));
                return {};
            }
            return QStringList{QStringLiteral("ALTER TABLE %1 SET TABLESPACE %2;")
                                   .arg(childQual, quoteIdentifier(req.tablespace.trimmed(), driver))};
        case PartitionOpKind::Split:
        case PartitionOpKind::Merge:
            return buildPgSplitOrMergeSql(driver, req, errorOut);
        default:
            setErr(errorOut, quesail::trText(QStringLiteral("PostgreSQL 系列不支持该分区操作。")));
            return {};
        }
    }

    if (isOracleOrDamengPartitionEngine(driver)) {
        const QString ugi = updateGlobalSuffix(req);
        switch (req.op) {
        case PartitionOpKind::Add: {
            if (!isValidIdent(req.partitionName)) {
                setErr(errorOut, quesail::trText(QStringLiteral("分区名无效或为空。")));
                return {};
            }
            const QString bound = formatOracleBoundClause(req);
            if (bound.isEmpty()) {
                setErr(errorOut, quesail::trText(QStringLiteral("请填写有效的分区边界。")));
                return {};
            }
            QString ts;
            if (!req.tablespace.trimmed().isEmpty())
                ts = QStringLiteral(" TABLESPACE ") + quoteIdentifier(req.tablespace.trimmed(), driver);
            return QStringList{QStringLiteral("ALTER TABLE %1 ADD PARTITION %2 %3%4;")
                                   .arg(target, quoteIdentifier(req.partitionName.trimmed(), driver), bound, ts)};
        }
        case PartitionOpKind::Drop:
            if (!isValidIdent(req.partitionName)) {
                setErr(errorOut, quesail::trText(QStringLiteral("请选择要删除的分区。")));
                return {};
            }
            return QStringList{QStringLiteral("ALTER TABLE %1 DROP PARTITION %2%3;")
                                   .arg(target, quoteIdentifier(req.partitionName.trimmed(), driver), ugi)};
        case PartitionOpKind::Truncate:
            if (!isValidIdent(req.partitionName)) {
                setErr(errorOut, quesail::trText(QStringLiteral("请选择要清空的分区。")));
                return {};
            }
            return QStringList{QStringLiteral("ALTER TABLE %1 TRUNCATE PARTITION %2%3;")
                                   .arg(target, quoteIdentifier(req.partitionName.trimmed(), driver), ugi)};
        case PartitionOpKind::Split: {
            if (!isValidIdent(req.partitionName) || req.upperBound.trimmed().isEmpty() ||
                !isValidIdent(req.targetTableName) || !isValidIdent(req.secondPartitionName)) {
                setErr(errorOut, quesail::trText(QStringLiteral("拆分分区需要指定源分区、拆分边界及两个新分区名。")));
                return {};
            }
            return QStringList{QStringLiteral("ALTER TABLE %1 SPLIT PARTITION %2 AT (%3) INTO (PARTITION %4, PARTITION %5)%6;")
                                   .arg(target,
                                        quoteIdentifier(req.partitionName.trimmed(), driver),
                                        req.upperBound.trimmed(),
                                        quoteIdentifier(req.targetTableName.trimmed(), driver),
                                        quoteIdentifier(req.secondPartitionName.trimmed(), driver),
                                        ugi)};
        }
        case PartitionOpKind::Merge: {
            if (!isValidIdent(req.partitionName) || !isValidIdent(req.secondPartitionName) || !isValidIdent(req.targetTableName)) {
                setErr(errorOut, quesail::trText(QStringLiteral("合并分区需要指定两个相邻分区以及合并后的新分区名。")));
                return {};
            }
            return QStringList{QStringLiteral("ALTER TABLE %1 MERGE PARTITIONS %2, %3 INTO PARTITION %4%5;")
                                   .arg(target,
                                        quoteIdentifier(req.partitionName.trimmed(), driver),
                                        quoteIdentifier(req.secondPartitionName.trimmed(), driver),
                                        quoteIdentifier(req.targetTableName.trimmed(), driver),
                                        ugi)};
        }
        case PartitionOpKind::Exchange:
            if (!isValidIdent(req.partitionName) || !isValidIdent(req.targetTableName)) {
                setErr(errorOut, quesail::trText(QStringLiteral("交换分区需要指定分区名与目标表名。")));
                return {};
            }
            return QStringList{QStringLiteral("ALTER TABLE %1 EXCHANGE PARTITION %2 WITH TABLE %3%4%5;")
                                   .arg(target,
                                        quoteIdentifier(req.partitionName.trimmed(), driver),
                                        qualifyTableName(driver, req.targetSchema, req.targetTableName),
                                        req.withoutValidation ? QStringLiteral(" WITHOUT VALIDATION") : QString{},
                                        ugi)};
        case PartitionOpKind::Analyze: {
            if (!isValidIdent(req.partitionName)) {
                setErr(errorOut, quesail::trText(QStringLiteral("请选择要分析的分区。")));
                return {};
            }
            if (driver == DatabaseKind::Dameng) {
                return QStringList{QStringLiteral("STAT 100 ON %1;").arg(target)};
            }
            return QStringList{QStringLiteral("BEGIN DBMS_STATS.GATHER_TABLE_STATS(OWNNAME => %1, TABNAME => %2, PARTNAME => %3, GRANULARITY => 'PARTITION'); END;")
                                   .arg(QStringLiteral("'") + req.schema.trimmed().replace(QLatin1Char('\''), QStringLiteral("''")) + QLatin1Char('\''),
                                        QStringLiteral("'") + req.tableName.trimmed().replace(QLatin1Char('\''), QStringLiteral("''")) + QLatin1Char('\''),
                                        QStringLiteral("'") + req.partitionName.trimmed().replace(QLatin1Char('\''), QStringLiteral("''")) + QLatin1Char('\''))};
        }
        case PartitionOpKind::Rebuild:
            if (!isValidIdent(req.partitionName)) {
                setErr(errorOut, quesail::trText(QStringLiteral("请选择要重建的分区。")));
                return {};
            }
            return QStringList{QStringLiteral("ALTER TABLE %1 MOVE PARTITION %2%3;")
                                   .arg(target, quoteIdentifier(req.partitionName.trimmed(), driver), ugi)};
        case PartitionOpKind::MoveTablespace:
            if (!isValidIdent(req.partitionName) || !isValidIdent(req.tablespace)) {
                setErr(errorOut, quesail::trText(QStringLiteral("移动表空间需要指定分区名和目标表空间。")));
                return {};
            }
            return QStringList{QStringLiteral("ALTER TABLE %1 MOVE PARTITION %2 TABLESPACE %3%4;")
                                   .arg(target,
                                        quoteIdentifier(req.partitionName.trimmed(), driver),
                                        quoteIdentifier(req.tablespace.trimmed(), driver),
                                        ugi)};
        default:
            setErr(errorOut, quesail::trText(QStringLiteral("Oracle / 达梦不支持该分区操作。")));
            return {};
        }
    }

    if (driver == DatabaseKind::SQLServer) {
        const QString pf = req.sqlServerFunctionName.trimmed();
        const QString ps = req.sqlServerSchemeName.trimmed();
        switch (req.op) {
        case PartitionOpKind::Add:
        case PartitionOpKind::Split: {
            if (!isValidIdent(pf) || req.upperBound.trimmed().isEmpty()) {
                setErr(errorOut, quesail::trText(QStringLiteral("SQL Server 拆分边界需要指定分区函数名和边界值。")));
                return {};
            }
            QStringList stmts;
            if (isValidIdent(ps) && isValidIdent(req.sqlServerFilegroup)) {
                stmts.append(QStringLiteral("ALTER PARTITION SCHEME %1 NEXT USED %2;")
                                 .arg(quoteIdentifier(ps, driver), quoteIdentifier(req.sqlServerFilegroup.trimmed(), driver)));
            }
            stmts.append(QStringLiteral("ALTER PARTITION FUNCTION %1() SPLIT RANGE (%2);")
                             .arg(quoteIdentifier(pf, driver), req.upperBound.trimmed()));
            return stmts;
        }
        case PartitionOpKind::Merge:
            if (!isValidIdent(pf) || req.upperBound.trimmed().isEmpty()) {
                setErr(errorOut, quesail::trText(QStringLiteral("SQL Server 合并边界需要指定分区函数名和边界值。")));
                return {};
            }
            return QStringList{QStringLiteral("ALTER PARTITION FUNCTION %1() MERGE RANGE (%2);")
                                   .arg(quoteIdentifier(pf, driver), req.upperBound.trimmed())};
        case PartitionOpKind::Truncate: {
            bool ok = false;
            const int partNum = req.partitionName.trimmed().toInt(&ok);
            if (!isValidIdent(req.tableName) || !ok || partNum <= 0) {
                setErr(errorOut, quesail::trText(QStringLiteral("SQL Server 清空分区需要指定表名和正整数分区号。")));
                return {};
            }
            return QStringList{QStringLiteral("TRUNCATE TABLE %1 WITH (PARTITIONS (%2));")
                                   .arg(target)
                                   .arg(partNum)};
        }
        case PartitionOpKind::Exchange: {
            bool ok = false;
            const int partNum = req.partitionName.trimmed().toInt(&ok);
            if (!isValidIdent(req.tableName) || !isValidIdent(req.targetTableName) || !ok || partNum <= 0) {
                setErr(errorOut, quesail::trText(QStringLiteral("SQL Server 切换分区需要指定源表、分区号和目标表。")));
                return {};
            }
            return QStringList{QStringLiteral("ALTER TABLE %1 SWITCH PARTITION %2 TO %3;")
                                   .arg(target)
                                   .arg(partNum)
                                   .arg(qualifyTableName(driver, req.targetSchema, req.targetTableName))};
        }
        case PartitionOpKind::Rebuild: {
            bool ok = false;
            const int partNum = req.partitionName.trimmed().toInt(&ok);
            if (!isValidIdent(req.tableName) || !ok || partNum <= 0) {
                setErr(errorOut, quesail::trText(QStringLiteral("SQL Server 重建分区需要指定表名和正整数分区号。")));
                return {};
            }
            return QStringList{QStringLiteral("ALTER INDEX ALL ON %1 REBUILD PARTITION = %2;")
                                   .arg(target)
                                   .arg(partNum)};
        }
        default:
            setErr(errorOut, quesail::trText(QStringLiteral("SQL Server 不支持该分区操作。")));
            return {};
        }
    }

    if (driver == DatabaseKind::Db2) {
        if (!isValidIdent(req.partitionName)) {
            setErr(errorOut, quesail::trText(QStringLiteral("分区名无效或为空。")));
            return {};
        }
        switch (req.op) {
        case PartitionOpKind::Add:
            return QStringList{QStringLiteral("ALTER TABLE %1 ADD PARTITION %2 STARTING %3 ENDING %4;")
                                   .arg(target,
                                        quoteIdentifier(req.partitionName.trimmed(), driver),
                                        req.lowerBound.trimmed(),
                                        req.upperBound.trimmed())};
        case PartitionOpKind::Detach:
            if (!isValidIdent(req.targetTableName)) {
                setErr(errorOut, quesail::trText(QStringLiteral("Db2 卸载分区需要指定目标表名。")));
                return {};
            }
            return QStringList{QStringLiteral("ALTER TABLE %1 DETACH PARTITION %2 INTO %3;")
                                   .arg(target,
                                        quoteIdentifier(req.partitionName.trimmed(), driver),
                                        qualifyTableName(driver, req.targetSchema, req.targetTableName))};
        case PartitionOpKind::Attach:
            if (!isValidIdent(req.targetTableName) || req.lowerBound.trimmed().isEmpty() || req.upperBound.trimmed().isEmpty()) {
                setErr(errorOut, quesail::trText(QStringLiteral("Db2 挂载分区需要指定源表名和起止边界。")));
                return {};
            }
            return QStringList{QStringLiteral("ALTER TABLE %1 ATTACH PARTITION %2 STARTING %3 ENDING %4 FROM %5;")
                                   .arg(target,
                                        quoteIdentifier(req.partitionName.trimmed(), driver),
                                        req.lowerBound.trimmed(),
                                        req.upperBound.trimmed(),
                                        qualifyTableName(driver, req.targetSchema, req.targetTableName))};
        default:
            break;
        }
    }

    setErr(errorOut, quesail::trText(QStringLiteral("当前数据库不支持该分区操作。")));
    return {};
}

void applyPartitionScopeToDataPage(const ConnectionProfile& profile,
                                   const CatalogNode& tableNode,
                                   const QString& partitionName,
                                   const QString& partitionSchema,
                                   const QString& sqlServerPf,
                                   const QString& sqlServerKeyCol,
                                   int partitionNumber,
                                   QString& fromClause,
                                   QStringList& predicates,
                                   bool isSubpartition,
                                   const QStringList& partitionNames) {
    QStringList names;
    for (const QString& n : partitionNames)
        if (!n.trimmed().isEmpty())
            names.push_back(n.trimmed());
    const QString pName = partitionName.trimmed().isEmpty() && !names.isEmpty() ? names.first() : partitionName.trimmed();
    if (pName.isEmpty() && names.isEmpty())
        return;
    const DatabaseKind d = profile.driver;
    if (isMySqlPartitionEngine(d) || isDorisStarRocksPartitionEngine(d)) {
        if (int(names.size()) > 1) {
            QStringList qNames;
            for (const QString& n : names)
                qNames.push_back(quoteIdentifier(n, d));
            fromClause += QStringLiteral(" PARTITION (%1)").arg(qNames.join(QStringLiteral(", ")));
        } else {
            fromClause += QStringLiteral(" PARTITION (%1)").arg(quoteIdentifier(pName, d));
        }
        return;
    }
    if (isOracleOrDamengPartitionEngine(d) || isGaussNativePartitionEngine(d)) {
        const QString kw = isSubpartition ? QStringLiteral("SUBPARTITION") : QStringLiteral("PARTITION");
        fromClause += QStringLiteral(" %1 (%2)").arg(kw, quoteIdentifier(pName, d));
        return;
    }
    if (isPostgresPartitionEngine(d)) {
        const QString sch = partitionSchema.trimmed().isEmpty() ? tableNode.schema : partitionSchema.trimmed();
        fromClause = QStringLiteral(" FROM ") + qualifyTableName(d, sch, pName);
        return;
    }
    if (isClickHousePartitionEngine(d)) {
        QString esc = pName;
        esc.replace(QLatin1Char('\''), QStringLiteral("''"));
        predicates.append(QStringLiteral("_partition_id = '%1'").arg(esc));
        return;
    }
    if (isHiveLakehousePartitionEngine(d)) {
        const QString where = parseHivePartitionSpecToWhere(d, pName);
        if (!where.isEmpty())
            predicates.append(where);
        return;
    }
    if (d == DatabaseKind::SQLServer && partitionNumber > 0 &&
        isValidIdent(sqlServerPf) && isValidIdent(sqlServerKeyCol)) {
        predicates.append(QStringLiteral("$PARTITION.%1(%2) = %3")
                              .arg(quoteIdentifier(sqlServerPf.trimmed(), d),
                                   quoteIdentifier(sqlServerKeyCol.trimmed(), d))
                              .arg(partitionNumber));
    }
}

QString buildPartitionDataPreviewSql(DatabaseKind driver,
                                     const CatalogNode& tableNode,
                                     const QString& partitionName,
                                     const QString& partitionSchema,
                                     const QString& sqlServerPf,
                                     const QString& sqlServerKeyCol,
                                     int partitionNumber,
                                     int limit,
                                     bool isSubpartition,
                                     const QStringList& partitionNames) {
    QStringList names;
    for (const QString& n : partitionNames)
        if (!n.trimmed().isEmpty())
            names.push_back(n.trimmed());
    const QString pName = partitionName.trimmed().isEmpty() && !names.isEmpty() ? names.first() : partitionName.trimmed();
    if (pName.isEmpty() || tableNode.object.trimmed().isEmpty())
        return {};
    const int capped = qBound(1, limit, 10000);
    const QString schema = tableNode.schema.isEmpty() ? tableNode.database : tableNode.schema;
    const QString qualTable = qualifyTableName(driver, schema, tableNode.object);
    if (isMySqlPartitionEngine(driver) || isDorisStarRocksPartitionEngine(driver)) {
        QString partList = quoteIdentifier(pName, driver);
        if (int(names.size()) > 1) {
            QStringList qNames;
            for (const QString& n : names)
                qNames.push_back(quoteIdentifier(n, driver));
            partList = qNames.join(QStringLiteral(", "));
        }
        return QStringLiteral("SELECT * FROM %1 PARTITION (%2) LIMIT %3")
            .arg(qualTable, partList)
            .arg(capped);
    }
    if (isGaussNativePartitionEngine(driver)) {
        const QString kw = isSubpartition ? QStringLiteral("SUBPARTITION") : QStringLiteral("PARTITION");
        return QStringLiteral("SELECT * FROM %1 %2 (%3) LIMIT %4")
            .arg(qualTable, kw, quoteIdentifier(pName, driver))
            .arg(capped);
    }
    if (isOracleOrDamengPartitionEngine(driver)) {
        const QString kw = isSubpartition ? QStringLiteral("SUBPARTITION") : QStringLiteral("PARTITION");
        return QStringLiteral("SELECT * FROM %1 %2 (%3) FETCH FIRST %4 ROWS ONLY")
            .arg(qualTable, kw, quoteIdentifier(pName, driver))
            .arg(capped);
    }
    if (isPostgresPartitionEngine(driver)) {
        const QString sch = partitionSchema.trimmed().isEmpty() ? schema : partitionSchema.trimmed();
        return QStringLiteral("SELECT * FROM %1 LIMIT %2")
            .arg(qualifyTableName(driver, sch, pName))
            .arg(capped);
    }
    if (isClickHousePartitionEngine(driver)) {
        QString esc = pName;
        esc.replace(QLatin1Char('\''), QStringLiteral("''"));
        return QStringLiteral("SELECT * FROM %1 WHERE _partition_id = '%2' LIMIT %3")
            .arg(qualTable, esc)
            .arg(capped);
    }
    if (isHiveLakehousePartitionEngine(driver)) {
        const QString where = parseHivePartitionSpecToWhere(driver, pName);
        if (!where.isEmpty())
            return QStringLiteral("SELECT * FROM %1 WHERE %2 LIMIT %3").arg(qualTable, where).arg(capped);
        return QStringLiteral("SELECT * FROM %1 LIMIT %2").arg(qualTable).arg(capped);
    }
    if (driver == DatabaseKind::SQLServer && partitionNumber > 0 &&
        isValidIdent(sqlServerPf) && isValidIdent(sqlServerKeyCol)) {
        return QStringLiteral("SELECT TOP (%1) * FROM %2 WHERE $PARTITION.%3(%4) = %5")
            .arg(capped)
            .arg(qualTable,
                 quoteIdentifier(sqlServerPf.trimmed(), driver),
                 quoteIdentifier(sqlServerKeyCol.trimmed(), driver))
            .arg(partitionNumber);
    }
    return {};
}

} // namespace quesail
