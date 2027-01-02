// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/partition_spec.hpp"
#include "quesail/i18n.hpp"

#include <QRegularExpression>
#include <QSet>
#include <algorithm>

namespace quesail {
namespace {

bool isValidIdentLocal(const QString& s) {
    const QString t = s.trimmed();
    return !t.isEmpty() && !t.contains(QChar(0)) && !t.contains(QLatin1Char(';'));
}

QString qualifyLocal(DatabaseKind driver, const QString& schema, const QString& table) {
    const QString qTable = quoteIdentifier(table.trimmed(), driver);
    const QString s = schema.trimmed();
    return s.isEmpty() ? qTable : (quoteIdentifier(s, driver) + QLatin1Char('.') + qTable);
}

QString escapeSingle(QString s) {
    s.replace(QLatin1Char('\''), QStringLiteral("''"));
    return s;
}

void setErrLocal(QString* out, const QString& msg) {
    if (out)
        *out = msg;
}

int parseMajorVersion(const QString& raw) {
    static const QRegularExpression rx(QStringLiteral(R"((\d+))"));
    const auto m = rx.match(raw);
    return m.hasMatch() ? m.captured(1).toInt() : 0;
}

QString quoteHiveLiteral(const QString& raw) {
    const QString v = raw.trimmed();
    static const QRegularExpression numRx(QStringLiteral(R"(^-?\d+(\.\d+)?$)"));
    if (numRx.match(v).hasMatch())
        return v;
    if (v.compare(QStringLiteral("NULL"), Qt::CaseInsensitive) == 0)
        return QStringLiteral("NULL");
    return QStringLiteral("'%1'").arg(escapeSingle(v));
}

QString formatHiveSpecPairs(const QString& spec) {
    const QStringList parts = spec.trimmed().split(QLatin1Char('/'), Qt::SkipEmptyParts);
    QStringList out;
    for (const QString& part : parts) {
        const int eq = part.indexOf(QLatin1Char('='));
        if (eq <= 0)
            continue;
        const QString col = part.left(eq).trimmed();
        const QString val = part.mid(eq + 1).trimmed();
        if (!col.isEmpty())
            out.push_back(QStringLiteral("%1=%2").arg(col, quoteHiveLiteral(val)));
    }
    return out.join(QStringLiteral(", "));
}

bool isCatchAllBound(const TablePartitionItem& item) {
    return item.boundKind == PartitionBoundKind::Default ||
           item.upperBound.trimmed().compare(QStringLiteral("MAXVALUE"), Qt::CaseInsensitive) == 0;
}

QString formatMySqlItemClause(DatabaseKind driver, const TablePartitionItem& item) {
    const QString qName = quoteIdentifier(item.name.trimmed(), driver);
    if (item.boundKind == PartitionBoundKind::ListValues)
        return QStringLiteral("PARTITION %1 VALUES IN (%2)").arg(qName, item.listValues.trimmed());
    if (isCatchAllBound(item))
        return QStringLiteral("PARTITION %1 VALUES LESS THAN MAXVALUE").arg(qName);
    return QStringLiteral("PARTITION %1 VALUES LESS THAN (%2)").arg(qName, item.upperBound.trimmed());
}

} // namespace

bool isClickHousePartitionEngine(DatabaseKind d) {
    return d == DatabaseKind::ClickHouse;
}

bool isDorisStarRocksPartitionEngine(DatabaseKind d) {
    return d == DatabaseKind::Doris || d == DatabaseKind::StarRocks;
}

bool isHiveLakehousePartitionEngine(DatabaseKind d) {
    return d == DatabaseKind::Hive || d == DatabaseKind::Impala ||
           usesSparkObjectDialect(d) || isTrinoFamily(d) ||
           d == DatabaseKind::DatabricksSql || usesTranswarpWarehouse(d);
}

bool populateOlapPartitionCapabilities(DatabaseKind driver, PartitionCapabilities& caps) {
    if (isClickHousePartitionEngine(driver)) {
        caps.supportsPartitions = true;
        caps.supportsBatchDrop = true;
        caps.isOlapPartitionEngine = true;
        caps.usesPartitionIdFilter = true;
        caps.supportedStrategies = QVector<PartitionStrategy>{PartitionStrategy::CustomRaw};
        caps.supportedOps = QVector<PartitionOpKind>{
            PartitionOpKind::Drop, PartitionOpKind::Detach, PartitionOpKind::Attach,
            PartitionOpKind::Freeze, PartitionOpKind::Optimize,
            PartitionOpKind::ModifyStorage, PartitionOpKind::Exchange
        };
        return true;
    }
    if (isDorisStarRocksPartitionEngine(driver)) {
        caps.supportsPartitions = true;
        caps.supportsMultiPartitionQuery = true;
        caps.supportsBatchDrop = true;
        caps.isOlapPartitionEngine = true;
        caps.supportedStrategies = QVector<PartitionStrategy>{PartitionStrategy::Range, PartitionStrategy::List};
        caps.supportedOps = QVector<PartitionOpKind>{
            PartitionOpKind::Add, PartitionOpKind::BatchAddByTime,
            PartitionOpKind::Drop, PartitionOpKind::Truncate,
            PartitionOpKind::ModifyStorage
        };
        return true;
    }
    if (isHiveLakehousePartitionEngine(driver)) {
        caps.supportsPartitions = true;
        caps.supportsBatchDrop = true;
        caps.isOlapPartitionEngine = true;
        caps.usesKeyValueSpecFilter = true;
        caps.supportedStrategies = QVector<PartitionStrategy>{PartitionStrategy::List};
        QVector<PartitionOpKind> ops;
        if (!isTrinoFamily(driver)) {
            ops.push_back(PartitionOpKind::Add);
            ops.push_back(PartitionOpKind::Drop);
        }
        if (driver == DatabaseKind::Hive)
            ops.push_back(PartitionOpKind::Truncate);
        if (driver == DatabaseKind::Hive || usesSparkObjectDialect(driver) || driver == DatabaseKind::DatabricksSql)
            ops.push_back(PartitionOpKind::Repair);
        caps.supportedOps = ops;
        return true;
    }
    return false;
}

QString parseHivePartitionSpecToWhere(DatabaseKind driver, const QString& spec) {
    const QStringList parts = spec.trimmed().split(QLatin1Char('/'), Qt::SkipEmptyParts);
    QStringList preds;
    for (const QString& part : parts) {
        const int eq = part.indexOf(QLatin1Char('='));
        if (eq <= 0)
            continue;
        const QString col = part.left(eq).trimmed();
        const QString val = part.mid(eq + 1).trimmed();
        if (col.isEmpty())
            continue;
        const QString qCol = quoteIdentifier(col, driver);
        if (val == QLatin1String("__HIVE_DEFAULT_PARTITION__") || val.compare(QStringLiteral("NULL"), Qt::CaseInsensitive) == 0)
            preds.push_back(QStringLiteral("%1 IS NULL").arg(qCol));
        else
            preds.push_back(QStringLiteral("%1 = %2").arg(qCol, quoteHiveLiteral(val)));
    }
    return preds.join(QStringLiteral(" AND "));
}

bool buildOlapPartitionOpSql(DatabaseKind driver, const PartitionOpRequest& req, QStringList& out, QString* errorOut) {
    if (!isClickHousePartitionEngine(driver) &&
        !isDorisStarRocksPartitionEngine(driver) &&
        !isHiveLakehousePartitionEngine(driver)) {
        return false;
    }
    out.clear();
    if (!isValidIdentLocal(req.tableName)) {
        setErrLocal(errorOut, trText(QStringLiteral("表名无效或为空。")));
        return true;
    }
    const QString target = qualifyLocal(driver, req.schema, req.tableName);
    const QString pName = req.partitionName.trimmed();

    if (isClickHousePartitionEngine(driver)) {
        const QString partExpr = QStringLiteral("ID '%1'").arg(escapeSingle(pName));
        if (req.op == PartitionOpKind::Drop) {
            if (pName.isEmpty()) { setErrLocal(errorOut, trText(QStringLiteral("请选择要删除的分区。"))); return true; }
            out.push_back(QStringLiteral("ALTER TABLE %1 DROP PARTITION %2;").arg(target, partExpr));
        } else if (req.op == PartitionOpKind::Detach) {
            if (pName.isEmpty()) { setErrLocal(errorOut, trText(QStringLiteral("请选择要卸载的分区。"))); return true; }
            out.push_back(QStringLiteral("ALTER TABLE %1 DETACH PARTITION %2;").arg(target, partExpr));
        } else if (req.op == PartitionOpKind::Attach) {
            if (pName.isEmpty()) { setErrLocal(errorOut, trText(QStringLiteral("请选择要挂载的分区。"))); return true; }
            out.push_back(QStringLiteral("ALTER TABLE %1 ATTACH PARTITION %2;").arg(target, partExpr));
        } else if (req.op == PartitionOpKind::Freeze) {
            if (pName.isEmpty()) { setErrLocal(errorOut, trText(QStringLiteral("请选择要冻结的分区。"))); return true; }
            out.push_back(QStringLiteral("ALTER TABLE %1 FREEZE PARTITION %2;").arg(target, partExpr));
        } else if (req.op == PartitionOpKind::Optimize) {
            if (pName.isEmpty()) { setErrLocal(errorOut, trText(QStringLiteral("请选择要优化的分区。"))); return true; }
            out.push_back(QStringLiteral("OPTIMIZE TABLE %1 PARTITION %2 FINAL;").arg(target, partExpr));
        } else if (req.op == PartitionOpKind::ModifyStorage) {
            const QString dest = req.storageTarget.trimmed().isEmpty() ? req.tablespace.trimmed() : req.storageTarget.trimmed();
            if (pName.isEmpty() || !isValidIdentLocal(dest)) {
                setErrLocal(errorOut, trText(QStringLiteral("移动存储介质需要指定分区与目标 Disk/Volume。")));
                return true;
            }
            const bool isVolume = dest.contains(QStringLiteral("volume"), Qt::CaseInsensitive);
            out.push_back(QStringLiteral("ALTER TABLE %1 MOVE PARTITION %2 TO %3 '%4';")
                              .arg(target, partExpr, isVolume ? QStringLiteral("VOLUME") : QStringLiteral("DISK"), escapeSingle(dest)));
        } else if (req.op == PartitionOpKind::Exchange) {
            if (pName.isEmpty() || !isValidIdentLocal(req.targetTableName)) {
                setErrLocal(errorOut, trText(QStringLiteral("替换分区需要指定分区 ID 与源表名。")));
                return true;
            }
            out.push_back(QStringLiteral("ALTER TABLE %1 REPLACE PARTITION %2 FROM %3;")
                              .arg(target, partExpr, qualifyLocal(driver, req.targetSchema, req.targetTableName)));
        } else {
            setErrLocal(errorOut, trText(QStringLiteral("ClickHouse 不支持该分区操作。")));
        }
        return true;
    }

    if (isDorisStarRocksPartitionEngine(driver)) {
        if (req.op == PartitionOpKind::Add) {
            if (!isValidIdentLocal(pName)) { setErrLocal(errorOut, trText(QStringLiteral("分区名无效或为空。"))); return true; }
            QString bound;
            if (req.boundKind == PartitionBoundKind::ListValues)
                bound = QStringLiteral("VALUES IN (%1)").arg(req.listValues.trimmed());
            else if (!req.lowerBound.trimmed().isEmpty() && !req.upperBound.trimmed().isEmpty())
                bound = QStringLiteral("VALUES [(%1), (%2))").arg(req.lowerBound.trimmed(), req.upperBound.trimmed());
            else if (!req.upperBound.trimmed().isEmpty())
                bound = QStringLiteral("VALUES LESS THAN (%1)").arg(req.upperBound.trimmed());
            if (bound.isEmpty()) { setErrLocal(errorOut, trText(QStringLiteral("请填写有效的分区边界。"))); return true; }
            out.push_back(QStringLiteral("ALTER TABLE %1 ADD PARTITION %2 %3;")
                              .arg(target, quoteIdentifier(pName, driver), bound));
        } else if (req.op == PartitionOpKind::Drop) {
            if (!isValidIdentLocal(pName)) { setErrLocal(errorOut, trText(QStringLiteral("请选择要删除的分区。"))); return true; }
            out.push_back(QStringLiteral("ALTER TABLE %1 DROP PARTITION %2;").arg(target, quoteIdentifier(pName, driver)));
        } else if (req.op == PartitionOpKind::Truncate) {
            if (!isValidIdentLocal(pName)) { setErrLocal(errorOut, trText(QStringLiteral("请选择要清空的分区。"))); return true; }
            out.push_back(QStringLiteral("TRUNCATE TABLE %1 PARTITION (%2);").arg(target, quoteIdentifier(pName, driver)));
        } else if (req.op == PartitionOpKind::ModifyStorage) {
            const QString prop = req.storageTarget.trimmed().isEmpty()
                ? QStringLiteral("\"storage_medium\" = \"HDD\"")
                : req.storageTarget.trimmed();
            if (!isValidIdentLocal(pName)) { setErrLocal(errorOut, trText(QStringLiteral("请选择要调整存储的分区。"))); return true; }
            out.push_back(QStringLiteral("ALTER TABLE %1 MODIFY PARTITION (%2) SET (%3);")
                              .arg(target, quoteIdentifier(pName, driver), prop));
        } else {
            setErrLocal(errorOut, trText(QStringLiteral("Doris / StarRocks 不支持该分区操作。")));
        }
        return true;
    }

    // Hive / Spark / Impala / Trino / Databricks
    if (req.op == PartitionOpKind::Repair) {
        out.push_back(QStringLiteral("MSCK REPAIR TABLE %1;").arg(target));
        return true;
    }
    if (req.op == PartitionOpKind::Add) {
        const QString spec = formatHiveSpecPairs(pName.isEmpty() ? req.rawClause : pName);
        if (spec.isEmpty()) { setErrLocal(errorOut, trText(QStringLiteral("请填写形如 dt=2026-01-01 的分区规格。"))); return true; }
        out.push_back(QStringLiteral("ALTER TABLE %1 ADD IF NOT EXISTS PARTITION (%2);").arg(target, spec));
    } else if (req.op == PartitionOpKind::Drop) {
        const QString spec = formatHiveSpecPairs(pName);
        if (spec.isEmpty()) { setErrLocal(errorOut, trText(QStringLiteral("请选择要删除的分区。"))); return true; }
        out.push_back(QStringLiteral("ALTER TABLE %1 DROP IF EXISTS PARTITION (%2);").arg(target, spec));
    } else if (req.op == PartitionOpKind::Truncate) {
        const QString spec = formatHiveSpecPairs(pName);
        if (spec.isEmpty()) { setErrLocal(errorOut, trText(QStringLiteral("请选择要清空的分区。"))); return true; }
        out.push_back(QStringLiteral("TRUNCATE TABLE %1 PARTITION (%2);").arg(target, spec));
    } else {
        setErrLocal(errorOut, trText(QStringLiteral("当前湖仓/数仓引擎不支持该分区操作。")));
    }
    return true;
}

QStringList buildSmartMySqlMergeSql(DatabaseKind driver, const PartitionOpRequest& req, QString* errorOut) {
    QStringList names = req.partitionNames;
    if (names.isEmpty()) {
        if (!req.partitionName.trimmed().isEmpty()) names.push_back(req.partitionName.trimmed());
        if (!req.secondPartitionName.trimmed().isEmpty()) names.push_back(req.secondPartitionName.trimmed());
    }
    if (int(names.size()) < 2) {
        setErrLocal(errorOut, trText(QStringLiteral("合并分区至少需要选择 2 个分区。")));
        return {};
    }
    const QString mergedName = req.targetTableName.trimmed().isEmpty()
        ? names.last()
        : req.targetTableName.trimmed();
    const QString target = qualifyLocal(driver, req.schema, req.tableName);

    QStringList qNames;
    QVector<TablePartitionItem> matched;
    QSet<QString> nameSet;
    for (const QString& n : names) {
        const QString trimmed = n.trimmed();
        if (!trimmed.isEmpty() && !nameSet.contains(trimmed.toLower())) {
            nameSet.insert(trimmed.toLower());
            qNames.push_back(quoteIdentifier(trimmed, driver));
        }
    }
    for (const auto& item : req.currentPartitions) {
        if (nameSet.contains(item.name.trimmed().toLower()))
            matched.push_back(item);
    }

    QString targetClause;
    if (!req.rawClause.trimmed().isEmpty()) {
        targetClause = req.rawClause.trimmed();
    } else if (!matched.isEmpty() && matched.first().boundKind == PartitionBoundKind::ListValues) {
        QStringList vals;
        for (const auto& m : matched) {
            if (!m.listValues.trimmed().isEmpty())
                vals.push_back(m.listValues.trimmed());
        }
        targetClause = QStringLiteral("PARTITION %1 VALUES IN (%2)")
                           .arg(quoteIdentifier(mergedName, driver), vals.join(QStringLiteral(", ")));
    } else {
        QString upper = req.upperBound.trimmed();
        bool hasMax = false;
        if (!matched.isEmpty()) {
            std::sort(matched.begin(), matched.end(), [](const auto& a, const auto& b) {
                return a.ordinalPosition < b.ordinalPosition;
            });
            for (const auto& m : matched)
                if (isCatchAllBound(m))
                    hasMax = true;
            if (upper.isEmpty())
                upper = matched.last().upperBound.trimmed();
        }
        if (hasMax || upper.compare(QStringLiteral("MAXVALUE"), Qt::CaseInsensitive) == 0) {
            targetClause = QStringLiteral("PARTITION %1 VALUES LESS THAN MAXVALUE")
                               .arg(quoteIdentifier(mergedName, driver));
        } else if (!upper.isEmpty()) {
            targetClause = QStringLiteral("PARTITION %1 VALUES LESS THAN (%2)")
                               .arg(quoteIdentifier(mergedName, driver), upper);
        } else {
            setErrLocal(errorOut, trText(QStringLiteral("未能推导合并后的分区上界，请手动填写目标边界。")));
            return {};
        }
    }
    return QStringList{QStringLiteral("ALTER TABLE %1 REORGANIZE PARTITION %2 INTO (%3);")
                           .arg(target, qNames.join(QStringLiteral(", ")), targetClause)};
}

QStringList buildSmartMySqlSplitSql(DatabaseKind driver, const PartitionOpRequest& req, QString* errorOut) {
    const QString srcName = req.partitionName.trimmed();
    if (!isValidIdentLocal(srcName)) {
        setErrLocal(errorOut, trText(QStringLiteral("请选择要拆分的源分区。")));
        return {};
    }
    const QString target = qualifyLocal(driver, req.schema, req.tableName);
    if (!req.rawClause.trimmed().isEmpty()) {
        return QStringList{QStringLiteral("ALTER TABLE %1 REORGANIZE PARTITION %2 INTO (%3);")
                               .arg(target, quoteIdentifier(srcName, driver), req.rawClause.trimmed())};
    }

    TablePartitionItem srcItem;
    bool found = false;
    for (const auto& p : req.currentPartitions) {
        if (p.name.compare(srcName, Qt::CaseInsensitive) == 0) {
            srcItem = p;
            found = true;
            break;
        }
    }
    const QString splitVal = req.upperBound.trimmed();
    if (splitVal.isEmpty()) {
        setErrLocal(errorOut, trText(QStringLiteral("请填写拆分边界值。")));
        return {};
    }
    const QString lowName = req.targetTableName.trimmed().isEmpty() ? (srcName + QStringLiteral("_p1")) : req.targetTableName.trimmed();
    const QString highName = req.secondPartitionName.trimmed().isEmpty() ? srcName : req.secondPartitionName.trimmed();
    const bool isMax = found ? isCatchAllBound(srcItem) : true;
    const QString highClause = isMax
        ? QStringLiteral("PARTITION %1 VALUES LESS THAN MAXVALUE").arg(quoteIdentifier(highName, driver))
        : QStringLiteral("PARTITION %1 VALUES LESS THAN (%2)").arg(quoteIdentifier(highName, driver), srcItem.upperBound.trimmed());
    const QString lowClause = QStringLiteral("PARTITION %1 VALUES LESS THAN (%2)")
                                  .arg(quoteIdentifier(lowName, driver), splitVal);
    return QStringList{QStringLiteral("ALTER TABLE %1 REORGANIZE PARTITION %2 INTO (%3, %4);")
                           .arg(target, quoteIdentifier(srcName, driver), lowClause, highClause)};
}

QStringList buildSmartMySqlAddBeforeMaxValueSql(DatabaseKind driver,
                                                 const QString& schema,
                                                 const QString& tableName,
                                                 const TablePartitionItem& maxPart,
                                                 const QVector<TablePartitionItem>& newItems,
                                                 QString* errorOut) {
    if (!isValidIdentLocal(tableName) || !isValidIdentLocal(maxPart.name) || newItems.isEmpty()) {
        setErrLocal(errorOut, trText(QStringLiteral("拆分 MAXVALUE 兜底分区参数不完整。")));
        return {};
    }
    const QString target = qualifyLocal(driver, schema, tableName);
    QStringList parts;
    for (const auto& item : newItems) {
        if (!isCatchAllBound(item))
            parts.push_back(formatMySqlItemClause(driver, item));
    }
    parts.push_back(QStringLiteral("PARTITION %1 VALUES LESS THAN MAXVALUE")
                        .arg(quoteIdentifier(maxPart.name.trimmed(), driver)));
    return QStringList{QStringLiteral("ALTER TABLE %1 REORGANIZE PARTITION %2 INTO (%3);")
                           .arg(target, quoteIdentifier(maxPart.name.trimmed(), driver), parts.join(QStringLiteral(", ")))};
}

QStringList buildPgSplitOrMergeSql(DatabaseKind driver, const PartitionOpRequest& req, QString* errorOut) {
    const QString target = qualifyLocal(driver, req.schema, req.tableName);
    const int major = parseMajorVersion(req.serverVersion);
    const bool nativePg17 = (major >= 17);

    if (req.op == PartitionOpKind::Split) {
        const QString pName = req.partitionName.trimmed();
        const QString splitVal = req.upperBound.trimmed();
        const QString lowName = req.targetTableName.trimmed().isEmpty() ? (pName + QStringLiteral("_p1")) : req.targetTableName.trimmed();
        const QString highName = req.secondPartitionName.trimmed().isEmpty() ? (pName + QStringLiteral("_p2")) : req.secondPartitionName.trimmed();
        if (!isValidIdentLocal(pName) || splitVal.isEmpty()) {
            setErrLocal(errorOut, trText(QStringLiteral("拆分分区需要指定源分区与切分边界。")));
            return {};
        }
        if (nativePg17) {
            const QString qLow = qualifyLocal(driver, req.schema, lowName);
            const QString qHigh = qualifyLocal(driver, req.schema, highName);
            return QStringList{QStringLiteral(
                "ALTER TABLE %1 SPLIT PARTITION %2 INTO (\n"
                "  PARTITION %3 FOR VALUES FROM (MINVALUE) TO (%4),\n"
                "  PARTITION %5 FOR VALUES FROM (%4) TO (MAXVALUE)\n"
                ");").arg(target, qualifyLocal(driver, req.schema, pName), qLow, splitVal, qHigh)};
        }
        return QStringList{
            trText(QStringLiteral("-- 当前 PostgreSQL 版本低于 17，不支持原生 SPLIT PARTITION；请核对边界后在事务中执行：")),
            QStringLiteral("BEGIN;"),
            QStringLiteral("ALTER TABLE %1 DETACH PARTITION %2;").arg(target, qualifyLocal(driver, req.schema, pName)),
            QStringLiteral("-- CREATE TABLE %1 PARTITION OF %2 FOR VALUES FROM (<old_low>) TO (%3);").arg(qualifyLocal(driver, req.schema, lowName), target, splitVal),
            QStringLiteral("-- CREATE TABLE %1 PARTITION OF %2 FOR VALUES FROM (%3) TO (<old_high>);").arg(qualifyLocal(driver, req.schema, highName), target, splitVal),
            QStringLiteral("-- INSERT INTO %1 SELECT * FROM %2;").arg(target, qualifyLocal(driver, req.schema, pName)),
            QStringLiteral("-- DROP TABLE %1;").arg(qualifyLocal(driver, req.schema, pName)),
            QStringLiteral("COMMIT;")
        };
    }

    if (req.op == PartitionOpKind::Merge) {
        QStringList names = req.partitionNames;
        if (names.isEmpty()) {
            if (!req.partitionName.trimmed().isEmpty()) names.push_back(req.partitionName.trimmed());
            if (!req.secondPartitionName.trimmed().isEmpty()) names.push_back(req.secondPartitionName.trimmed());
        }
        if (int(names.size()) < 2) {
            setErrLocal(errorOut, trText(QStringLiteral("合并分区至少需要选择 2 个分区。")));
            return {};
        }
        const QString merged = req.targetTableName.trimmed().isEmpty() ? names.last() : req.targetTableName.trimmed();
        QStringList qualNames;
        for (const QString& n : names)
            qualNames.push_back(qualifyLocal(driver, req.schema, n));
        if (nativePg17) {
            return QStringList{QStringLiteral("ALTER TABLE %1 MERGE PARTITIONS (%2) INTO %3;")
                                   .arg(target, qualNames.join(QStringLiteral(", ")), qualifyLocal(driver, req.schema, merged))};
        }
        QStringList script;
        script.push_back(trText(QStringLiteral("-- 当前 PostgreSQL 版本低于 17，不支持原生 MERGE PARTITIONS；请核对范围后在事务中执行：")));
        script.push_back(QStringLiteral("BEGIN;"));
        for (const QString& qn : qualNames)
            script.push_back(QStringLiteral("ALTER TABLE %1 DETACH PARTITION %2;").arg(target, qn));
        script.push_back(QStringLiteral("-- CREATE TABLE %1 PARTITION OF %2 FOR VALUES FROM (<low>) TO (<high>);").arg(qualifyLocal(driver, req.schema, merged), target));
        for (const QString& qn : qualNames)
            script.push_back(QStringLiteral("-- INSERT INTO %1 SELECT * FROM %2;").arg(qualifyLocal(driver, req.schema, merged), qn));
        script.push_back(QStringLiteral("COMMIT;"));
        return script;
    }

    return {};
}

QStringList buildBatchPartitionOpSql(DatabaseKind driver, const PartitionOpRequest& req, QString* errorOut) {
    QStringList names = req.partitionNames;
    if (names.isEmpty() && !req.partitionName.trimmed().isEmpty())
        names.push_back(req.partitionName.trimmed());
    if (names.isEmpty()) {
        setErrLocal(errorOut, trText(QStringLiteral("请至少勾选 1 个分区。")));
        return {};
    }
    const bool isMySqlMulti = (isMySqlFamily(driver) || driver == DatabaseKind::GreatSql ||
                               driver == DatabaseKind::GoldenDb || driver == DatabaseKind::TdSql ||
                               driver == DatabaseKind::PolarDbMySql || driver == DatabaseKind::PolarDbX);
    if (isMySqlMulti && int(names.size()) > 1 &&
        (req.op == PartitionOpKind::Drop || req.op == PartitionOpKind::Truncate ||
         req.op == PartitionOpKind::Check || req.op == PartitionOpKind::Repair ||
         req.op == PartitionOpKind::Analyze || req.op == PartitionOpKind::Optimize ||
         req.op == PartitionOpKind::Rebuild)) {
        QStringList qNames;
        for (const QString& n : names)
            qNames.push_back(quoteIdentifier(n.trimmed(), driver));
        QString verb;
        if (req.op == PartitionOpKind::Drop) verb = QStringLiteral("DROP");
        else if (req.op == PartitionOpKind::Truncate) verb = QStringLiteral("TRUNCATE");
        else if (req.op == PartitionOpKind::Check) verb = QStringLiteral("CHECK");
        else if (req.op == PartitionOpKind::Repair) verb = QStringLiteral("REPAIR");
        else if (req.op == PartitionOpKind::Analyze) verb = QStringLiteral("ANALYZE");
        else if (req.op == PartitionOpKind::Optimize) verb = QStringLiteral("OPTIMIZE");
        else verb = QStringLiteral("REBUILD");
        return QStringList{QStringLiteral("ALTER TABLE %1 %2 PARTITION %3;")
                               .arg(qualifyLocal(driver, req.schema, req.tableName), verb, qNames.join(QStringLiteral(", ")))};
    }

    QStringList all;
    for (const QString& n : names) {
        PartitionOpRequest single = req;
        single.partitionName = n;
        single.partitionNames.clear();
        QString err;
        const auto partSql = buildPartitionOpSql(driver, single, &err);
        if (!err.isEmpty()) {
            setErrLocal(errorOut, err);
            return {};
        }
        all.append(partSql);
    }
    return all;
}

} // namespace quesail
