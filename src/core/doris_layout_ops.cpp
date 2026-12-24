// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/doris_layout_ops.hpp"

#include "quesail/doris_dba.hpp"
#include "quesail/i18n.hpp"

#include <QVariant>

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace quesail {
namespace {

bool containsControlChars(const QString &text) {
    for (int i = 0; i < int(text.size()); ++i) {
        const ushort ch = text.at(i).unicode();
        if (ch == 0 || ch < 0x20 || ch == 0x7f)
            return true;
    }
    return false;
}

void ensureSingleLine(const QString &value, const QString &label, bool required) {
    if (required && value.trimmed().isEmpty()) {
        throw std::runtime_error(
            trText(QStringLiteral("%1不能为空")).arg(label).toStdString());
    }
    if (containsControlChars(value)) {
        throw std::runtime_error(
            trText(QStringLiteral("%1包含非法控制字符")).arg(label).toStdString());
    }
}

QString quoteDoubleProperty(const QString &value, const QString &label) {
    ensureSingleLine(value, label, false);
    QString escaped = value;
    escaped.replace(QLatin1Char('\\'), QStringLiteral("\\\\"));
    escaped.replace(QLatin1Char('"'), QStringLiteral("\\\""));
    return QLatin1Char('"') + escaped + QLatin1Char('"');
}

QString quoteSingleLiteral(const QString &value, const QString &label) {
    ensureSingleLine(value, label, false);
    QString escaped = value;
    escaped.replace(QLatin1Char('\\'), QStringLiteral("\\\\"));
    escaped.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QLatin1Char('\'') + escaped + QLatin1Char('\'');
}

QString formatPartitionBound(const QString &raw, const QString &label) {
    ensureSingleLine(raw, label, true);
    QString trimmed = raw.trimmed();
    if (trimmed.compare(QLatin1String("MAXVALUE"), Qt::CaseInsensitive) == 0)
        return QStringLiteral("MAXVALUE");
    if (int(trimmed.size()) >= 2 &&
        trimmed.at(0) == QLatin1Char('\'') &&
        trimmed.at(int(trimmed.size()) - 1) == QLatin1Char('\'')) {
        trimmed = trimmed.mid(1, int(trimmed.size()) - 2);
    }
    return quoteSingleLiteral(trimmed, label);
}

bool isValidTimeUnit(const QString &unit) {
    return unit == QLatin1String("HOUR") ||
           unit == QLatin1String("DAY") ||
           unit == QLatin1String("WEEK") ||
           unit == QLatin1String("MONTH");
}

bool isValidParserToken(const QString &token) {
    for (int i = 0; i < int(token.size()); ++i) {
        const QChar ch = token.at(i);
        const bool ok = (ch >= QLatin1Char('a') && ch <= QLatin1Char('z')) ||
                        (ch >= QLatin1Char('A') && ch <= QLatin1Char('Z')) ||
                        (ch >= QLatin1Char('0') && ch <= QLatin1Char('9')) ||
                        ch == QLatin1Char('_') || ch == QLatin1Char('-');
        if (!ok)
            return false;
    }
    return true;
}

int clampLimit(int value, int minVal, int maxVal) {
    return std::max(minVal, std::min(value, maxVal));
}

int findColumnIndex(const QueryResult &result, const QStringList &candidates) {
    for (int c = 0; c < int(candidates.size()); ++c) {
        const QString &candidate = candidates.at(c);
        for (int i = 0; i < int(result.columns.size()); ++i) {
            if (result.columns.at(i).trimmed().compare(candidate, Qt::CaseInsensitive) == 0)
                return i;
        }
    }
    return -1;
}

QVariant cellAt(const QVector<QVariant> &row, int index) {
    if (index < 0 || index >= int(row.size()))
        return {};
    return row.at(index);
}

QString stringCell(const QVector<QVariant> &row, int index) {
    const QVariant v = cellAt(row, index);
    if (!v.isValid() || v.isNull())
        return {};
    return v.toString();
}

qint64 int64Cell(const QVector<QVariant> &row, int index, qint64 fallback = 0) {
    const QVariant v = cellAt(row, index);
    if (!v.isValid() || v.isNull())
        return fallback;
    bool ok = false;
    const qint64 n = v.toLongLong(&ok);
    if (ok)
        return n;
    const double d = v.toDouble(&ok);
    if (ok && std::isfinite(d))
        return static_cast<qint64>(d);
    return fallback;
}

int intCell(const QVector<QVariant> &row, int index, int fallback = 0) {
    return static_cast<int>(int64Cell(row, index, fallback));
}

bool boolCell(const QVector<QVariant> &row, int index) {
    const QVariant v = cellAt(row, index);
    if (!v.isValid() || v.isNull())
        return false;
    if (v.userType() == QMetaType::Bool)
        return v.toBool();
    bool ok = false;
    const qint64 n = v.toLongLong(&ok);
    if (ok)
        return n != 0;
    const QString s = v.toString().trimmed().toLower();
    return s == QLatin1String("true") || s == QLatin1String("yes") ||
           s == QLatin1String("1") || s == QLatin1String("on");
}

} // namespace

// ---------------------------------------------------------------------------
// 1. Dynamic Partition
// ---------------------------------------------------------------------------

QString buildDorisShowDynamicPartitionTablesSql(const QString &dbName) {
    const QString trimmed = dbName.trimmed();
    if (trimmed.isEmpty())
        return QStringLiteral("SHOW DYNAMIC PARTITION TABLES;");
    return QStringLiteral("SHOW DYNAMIC PARTITION TABLES FROM %1;")
        .arg(quoteDorisIdentifier(trimmed, trText(QStringLiteral("数据库名称"))));
}

QVector<DorisDynamicPartitionTableInfo> parseDorisDynamicPartitionTables(const QueryResult &result) {
    QVector<DorisDynamicPartitionTableInfo> out;
    const int iTable = findColumnIndex(result, QStringList{QStringLiteral("tablename")});
    const int iEnable = findColumnIndex(result, QStringList{QStringLiteral("enable")});
    const int iTimeUnit = findColumnIndex(result, QStringList{QStringLiteral("timeunit")});
    const int iStart = findColumnIndex(result, QStringList{QStringLiteral("start")});
    const int iEnd = findColumnIndex(result, QStringList{QStringLiteral("end")});
    const int iPrefix = findColumnIndex(result, QStringList{QStringLiteral("prefix")});
    const int iBuckets = findColumnIndex(result, QStringList{QStringLiteral("buckets")});
    const int iRepl = findColumnIndex(result, QStringList{QStringLiteral("replicationnum"), QStringLiteral("replicationallocation")});
    const int iStartOf = findColumnIndex(result, QStringList{QStringLiteral("startof")});
    const int iLastUpdate = findColumnIndex(result, QStringList{QStringLiteral("lastupdatetime")});
    const int iLastSched = findColumnIndex(result, QStringList{QStringLiteral("lastschedulertime")});
    const int iState = findColumnIndex(result, QStringList{QStringLiteral("state")});
    const int iCreateMsg = findColumnIndex(result, QStringList{QStringLiteral("lastcreatepartitionmsg")});
    const int iDropMsg = findColumnIndex(result, QStringList{QStringLiteral("lastdroppartitionmsg")});

    out.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        DorisDynamicPartitionTableInfo info;
        info.tableName = stringCell(row, iTable);
        info.enable = boolCell(row, iEnable);
        info.timeUnit = stringCell(row, iTimeUnit);
        info.start = stringCell(row, iStart);
        info.end = stringCell(row, iEnd);
        info.prefix = stringCell(row, iPrefix);
        info.buckets = stringCell(row, iBuckets);
        info.replicationNum = stringCell(row, iRepl);
        info.startOf = stringCell(row, iStartOf);
        info.lastUpdateTime = stringCell(row, iLastUpdate);
        info.lastSchedulerTime = stringCell(row, iLastSched);
        info.state = stringCell(row, iState);
        info.lastCreatePartitionMsg = stringCell(row, iCreateMsg);
        info.lastDropPartitionMsg = stringCell(row, iDropMsg);
        out.append(info);
    }
    return out;
}

QString buildDorisAlterDynamicPartitionSql(const QString &dbName,
                                           const QString &tableName,
                                           const DorisDynamicPartitionConfig &cfg) {
    const QString qualified = formatDorisQualifiedName(
        dbName, tableName, trText(QStringLiteral("表名")));
    const QString unit = cfg.timeUnit.trimmed().toUpper();
    if (!isValidTimeUnit(unit)) {
        throw std::runtime_error(
            trText(QStringLiteral("动态分区时间单位仅支持 HOUR / DAY / WEEK / MONTH"))
                .toStdString());
    }
    if (cfg.buckets <= 0) {
        throw std::runtime_error(
            trText(QStringLiteral("动态分区桶数必须大于 0")).toStdString());
    }
    if (cfg.replicationNum <= 0) {
        throw std::runtime_error(
            trText(QStringLiteral("动态分区副本数必须大于 0")).toStdString());
    }
    if (cfg.historyPartitionNum < 0) {
        throw std::runtime_error(
            trText(QStringLiteral("历史分区数量不能为负数")).toStdString());
    }
    const QString prefix = cfg.prefix.trimmed();
    ensureSingleLine(prefix, trText(QStringLiteral("分区前缀")), true);

    QStringList props;
    props.append(QStringLiteral("    \"dynamic_partition.enable\" = %1")
                     .arg(quoteDoubleProperty(cfg.enable ? QStringLiteral("true") : QStringLiteral("false"),
                                              trText(QStringLiteral("启用状态")))));
    props.append(QStringLiteral("    \"dynamic_partition.time_unit\" = %1")
                     .arg(quoteDoubleProperty(unit, trText(QStringLiteral("时间单位")))));
    props.append(QStringLiteral("    \"dynamic_partition.start\" = %1")
                     .arg(quoteDoubleProperty(QString::number(cfg.start), trText(QStringLiteral("起始偏移")))));
    props.append(QStringLiteral("    \"dynamic_partition.end\" = %1")
                     .arg(quoteDoubleProperty(QString::number(cfg.end), trText(QStringLiteral("结束偏移")))));
    props.append(QStringLiteral("    \"dynamic_partition.prefix\" = %1")
                     .arg(quoteDoubleProperty(prefix, trText(QStringLiteral("分区前缀")))));
    props.append(QStringLiteral("    \"dynamic_partition.buckets\" = %1")
                     .arg(quoteDoubleProperty(QString::number(cfg.buckets), trText(QStringLiteral("桶数")))));
    props.append(QStringLiteral("    \"dynamic_partition.replication_num\" = %1")
                     .arg(quoteDoubleProperty(QString::number(cfg.replicationNum), trText(QStringLiteral("副本数")))));
    props.append(QStringLiteral("    \"dynamic_partition.create_history_partition\" = %1")
                     .arg(quoteDoubleProperty(cfg.createHistoryPartition ? QStringLiteral("true") : QStringLiteral("false"),
                                              trText(QStringLiteral("创建历史分区")))));
    if (cfg.createHistoryPartition && cfg.historyPartitionNum > 0) {
        props.append(QStringLiteral("    \"dynamic_partition.history_partition_num\" = %1")
                         .arg(quoteDoubleProperty(QString::number(cfg.historyPartitionNum),
                                                  trText(QStringLiteral("历史分区数量")))));
    }

    return QStringLiteral("ALTER TABLE %1 SET (\n%2\n);")
        .arg(qualified, props.join(QStringLiteral(",\n")));
}

// ---------------------------------------------------------------------------
// 2. Partitions
// ---------------------------------------------------------------------------

QString buildDorisShowPartitionsSql(const QString &dbName,
                                    const QString &tableName,
                                    int limit) {
    const QString qualified = formatDorisQualifiedName(
        dbName, tableName, trText(QStringLiteral("表名")));
    const int bounded = clampLimit(limit, 1, 10000);
    return QStringLiteral("SHOW PARTITIONS FROM %1 LIMIT %2;")
        .arg(qualified)
        .arg(bounded);
}

QVector<DorisPartitionInfo> parseDorisPartitions(const QueryResult &result) {
    QVector<DorisPartitionInfo> out;
    const int iId = findColumnIndex(result, QStringList{QStringLiteral("partitionid")});
    const int iName = findColumnIndex(result, QStringList{QStringLiteral("partitionname")});
    const int iVer = findColumnIndex(result, QStringList{QStringLiteral("visibleversion")});
    const int iState = findColumnIndex(result, QStringList{QStringLiteral("state")});
    const int iPartKey = findColumnIndex(result, QStringList{QStringLiteral("partitionkey")});
    const int iRange = findColumnIndex(result, QStringList{QStringLiteral("range")});
    const int iDistKey = findColumnIndex(result, QStringList{QStringLiteral("distributionkey")});
    const int iBuckets = findColumnIndex(result, QStringList{QStringLiteral("buckets")});
    const int iRepl = findColumnIndex(result, QStringList{QStringLiteral("replicationnum")});
    const int iMedium = findColumnIndex(result, QStringList{QStringLiteral("storagemedium")});
    const int iCooldown = findColumnIndex(result, QStringList{QStringLiteral("cooldowntime")});
    const int iSize = findColumnIndex(result, QStringList{QStringLiteral("datasize")});
    const int iRows = findColumnIndex(result, QStringList{QStringLiteral("rowcount")});

    out.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        DorisPartitionInfo info;
        info.partitionId = int64Cell(row, iId);
        info.partitionName = stringCell(row, iName);
        info.visibleVersion = int64Cell(row, iVer);
        info.state = stringCell(row, iState);
        info.partitionKey = stringCell(row, iPartKey);
        info.range = stringCell(row, iRange);
        info.distributionKey = stringCell(row, iDistKey);
        info.buckets = intCell(row, iBuckets);
        info.replicationNum = intCell(row, iRepl);
        info.storageMedium = stringCell(row, iMedium);
        info.cooldownTime = stringCell(row, iCooldown);
        info.dataSize = stringCell(row, iSize);
        info.rowCount = int64Cell(row, iRows);
        out.append(info);
    }
    return out;
}

QString buildDorisAddRangePartitionSql(const QString &dbName,
                                       const QString &tableName,
                                       const QString &partName,
                                       const QString &lowerOrLessThan,
                                       const QString &upper,
                                       bool isFixedRange,
                                       int buckets) {
    const QString qualified = formatDorisQualifiedName(
        dbName, tableName, trText(QStringLiteral("表名")));
    const QString partIdent = quoteDorisIdentifier(
        partName, trText(QStringLiteral("分区名")));
    if (buckets < 0) {
        throw std::runtime_error(
            trText(QStringLiteral("分区桶数不能为负数")).toStdString());
    }

    QString rangeClause;
    if (isFixedRange) {
        const QString lowerVal = formatPartitionBound(
            lowerOrLessThan, trText(QStringLiteral("分区下界")));
        const QString upperVal = formatPartitionBound(
            upper, trText(QStringLiteral("分区上界")));
        rangeClause = QStringLiteral("VALUES [(%1), (%2))").arg(lowerVal, upperVal);
    } else {
        const QString lessVal = formatPartitionBound(
            lowerOrLessThan, trText(QStringLiteral("分区上界")));
        if (lessVal == QLatin1String("MAXVALUE"))
            rangeClause = QStringLiteral("VALUES LESS THAN MAXVALUE");
        else
            rangeClause = QStringLiteral("VALUES LESS THAN (%1)").arg(lessVal);
    }

    QString sql = QStringLiteral("ALTER TABLE %1 ADD PARTITION %2 %3")
                      .arg(qualified, partIdent, rangeClause);
    if (buckets > 0)
        sql += QStringLiteral(" BUCKETS %1").arg(buckets);
    sql += QLatin1Char(';');
    return sql;
}

QString buildDorisDropPartitionSql(const QString &dbName,
                                   const QString &tableName,
                                   const QString &partName,
                                   bool force) {
    const QString qualified = formatDorisQualifiedName(
        dbName, tableName, trText(QStringLiteral("表名")));
    const QString partIdent = quoteDorisIdentifier(
        partName, trText(QStringLiteral("分区名")));
    if (force) {
        return QStringLiteral("ALTER TABLE %1 DROP PARTITION %2 FORCE;")
            .arg(qualified, partIdent);
    }
    return QStringLiteral("ALTER TABLE %1 DROP PARTITION %2;")
        .arg(qualified, partIdent);
}

QString buildDorisTruncatePartitionSql(const QString &dbName,
                                       const QString &tableName,
                                       const QString &partName) {
    const QString qualified = formatDorisQualifiedName(
        dbName, tableName, trText(QStringLiteral("表名")));
    const QString partIdent = quoteDorisIdentifier(
        partName, trText(QStringLiteral("分区名")));
    return QStringLiteral("TRUNCATE TABLE %1 PARTITION %2;")
        .arg(qualified, partIdent);
}

// ---------------------------------------------------------------------------
// 3. Indexes & Alter Jobs
// ---------------------------------------------------------------------------

QString buildDorisCreateIndexSql(const QString &dbName,
                                 const QString &tableName,
                                 const DorisIndexSpec &spec) {
    const QString qualified = formatDorisQualifiedName(
        dbName, tableName, trText(QStringLiteral("表名")));
    const QString indexIdent = quoteDorisIdentifier(
        spec.indexName, trText(QStringLiteral("索引名")));
    const QString columnIdent = quoteDorisIdentifier(
        spec.columnName, trText(QStringLiteral("列名")));

    QString sql = QStringLiteral("ALTER TABLE %1 ADD INDEX %2 (%3)")
                      .arg(qualified, indexIdent, columnIdent);

    switch (spec.type) {
    case DorisIndexType::Inverted: {
        sql += QStringLiteral(" USING INVERTED");
        QStringList props;
        const QString parser = spec.parser.trimmed().toLower();
        if (!parser.isEmpty()) {
            ensureSingleLine(parser, trText(QStringLiteral("分词器")), false);
            if (!isValidParserToken(parser)) {
                throw std::runtime_error(
                    trText(QStringLiteral("分词器名称包含非法字符")).toStdString());
            }
            props.append(QStringLiteral("\"parser\" = %1")
                             .arg(quoteDoubleProperty(parser, trText(QStringLiteral("分词器")))));
        }
        if (spec.supportPhrase)
            props.append(QStringLiteral("\"support_phrase\" = \"true\""));
        if (!props.isEmpty())
            sql += QStringLiteral(" PROPERTIES(%1)").arg(props.join(QStringLiteral(", ")));
        break;
    }
    case DorisIndexType::NGramBf: {
        if (spec.gramSize <= 0) {
            throw std::runtime_error(
                trText(QStringLiteral("N-Gram 大小必须大于 0")).toStdString());
        }
        if (spec.bfSize <= 0) {
            throw std::runtime_error(
                trText(QStringLiteral("BloomFilter 大小必须大于 0")).toStdString());
        }
        sql += QStringLiteral(" USING NGRAM_BF PROPERTIES(\"gram_size\" = \"%1\", \"bf_size\" = \"%2\")")
                   .arg(spec.gramSize)
                   .arg(spec.bfSize);
        break;
    }
    case DorisIndexType::Bitmap:
        sql += QStringLiteral(" USING BITMAP");
        break;
    }

    const QString comment = spec.comment.trimmed();
    if (!comment.isEmpty()) {
        sql += QStringLiteral(" COMMENT %1")
                   .arg(quoteSingleLiteral(comment, trText(QStringLiteral("索引注释"))));
    }
    sql += QLatin1Char(';');
    return sql;
}

QString buildDorisDropIndexSql(const QString &dbName,
                               const QString &tableName,
                               const QString &indexName) {
    const QString qualified = formatDorisQualifiedName(
        dbName, tableName, trText(QStringLiteral("表名")));
    const QString indexIdent = quoteDorisIdentifier(
        indexName, trText(QStringLiteral("索引名")));
    return QStringLiteral("ALTER TABLE %1 DROP INDEX %2;")
        .arg(qualified, indexIdent);
}

QString buildDorisBuildIndexSql(const QString &dbName,
                                const QString &tableName,
                                const QString &indexName,
                                const QStringList &partitions) {
    const QString indexIdent = quoteDorisIdentifier(
        indexName, trText(QStringLiteral("索引名")));
    const QString qualified = formatDorisQualifiedName(
        dbName, tableName, trText(QStringLiteral("表名")));

    QStringList quotedParts;
    for (int i = 0; i < int(partitions.size()); ++i) {
        const QString p = partitions.at(i).trimmed();
        if (p.isEmpty())
            continue;
        quotedParts.append(quoteDorisIdentifier(p, trText(QStringLiteral("分区名"))));
    }
    if (quotedParts.isEmpty()) {
        return QStringLiteral("BUILD INDEX %1 ON %2;")
            .arg(indexIdent, qualified);
    }
    return QStringLiteral("BUILD INDEX %1 ON %2 PARTITION (%3);")
        .arg(indexIdent, qualified, quotedParts.join(QStringLiteral(", ")));
}

QString buildDorisShowAlterTableSql(const QString &dbName, bool rollup) {
    const QString kind = rollup ? QStringLiteral("ROLLUP") : QStringLiteral("COLUMN");
    const QString trimmed = dbName.trimmed();
    if (trimmed.isEmpty())
        return QStringLiteral("SHOW ALTER TABLE %1;").arg(kind);
    return QStringLiteral("SHOW ALTER TABLE %1 FROM %2;")
        .arg(kind, quoteDorisIdentifier(trimmed, trText(QStringLiteral("数据库名称"))));
}

QVector<DorisAlterJobInfo> parseDorisAlterJobs(const QueryResult &result) {
    QVector<DorisAlterJobInfo> out;
    const int iJobId = findColumnIndex(result, QStringList{QStringLiteral("jobid")});
    const int iTable = findColumnIndex(result, QStringList{QStringLiteral("tablename")});
    const int iCreate = findColumnIndex(result, QStringList{QStringLiteral("createtime")});
    const int iFinish = findColumnIndex(result, QStringList{QStringLiteral("finishtime")});
    const int iIndex = findColumnIndex(
        result, QStringList{QStringLiteral("indexname"), QStringLiteral("newrollupindexname"), QStringLiteral("rollupindexname")});
    const int iTxn = findColumnIndex(result, QStringList{QStringLiteral("transactionid")});
    const int iState = findColumnIndex(result, QStringList{QStringLiteral("state")});
    const int iMsg = findColumnIndex(result, QStringList{QStringLiteral("msg")});
    const int iProgress = findColumnIndex(result, QStringList{QStringLiteral("progress")});
    const int iTimeout = findColumnIndex(result, QStringList{QStringLiteral("timeout")});

    out.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        DorisAlterJobInfo info;
        info.jobId = stringCell(row, iJobId);
        info.tableName = stringCell(row, iTable);
        info.createTime = stringCell(row, iCreate);
        info.finishTime = stringCell(row, iFinish);
        info.indexName = stringCell(row, iIndex);
        info.transactionId = stringCell(row, iTxn);
        info.state = stringCell(row, iState);
        info.msg = stringCell(row, iMsg);
        info.progress = stringCell(row, iProgress);
        info.timeout = stringCell(row, iTimeout);
        out.append(info);
    }
    return out;
}

QString buildDorisCancelAlterTableSql(const QString &dbName,
                                      const QString &tableName,
                                      bool rollup) {
    const QString kind = rollup ? QStringLiteral("ROLLUP") : QStringLiteral("COLUMN");
    const QString qualified = formatDorisQualifiedName(
        dbName, tableName, trText(QStringLiteral("表名")));
    return QStringLiteral("CANCEL ALTER TABLE %1 FROM %2;")
        .arg(kind, qualified);
}

// ---------------------------------------------------------------------------
// 4. Colocate Groups
// ---------------------------------------------------------------------------

QString buildDorisShowColocateGroupsSql() {
    return QStringLiteral("SHOW PROC '/colocation_group';");
}

QVector<DorisColocateGroupInfo> parseDorisColocateGroups(const QueryResult &result) {
    QVector<DorisColocateGroupInfo> out;
    const int iGroupId = findColumnIndex(result, QStringList{QStringLiteral("groupid")});
    const int iGroupName = findColumnIndex(result, QStringList{QStringLiteral("groupname")});
    const int iTableIds = findColumnIndex(result, QStringList{QStringLiteral("tableids")});
    const int iBuckets = findColumnIndex(result, QStringList{QStringLiteral("bucketsnum")});
    const int iRepl = findColumnIndex(
        result, QStringList{QStringLiteral("replicationnum"), QStringLiteral("replicationallocation")});
    const int iDistCols = findColumnIndex(result, QStringList{QStringLiteral("distcols")});
    const int iStable = findColumnIndex(result, QStringList{QStringLiteral("isstable")});
    const int iErrMsg = findColumnIndex(result, QStringList{QStringLiteral("errmsg")});

    out.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        DorisColocateGroupInfo info;
        info.groupId = stringCell(row, iGroupId);
        info.groupName = stringCell(row, iGroupName);
        info.tableIds = stringCell(row, iTableIds);
        info.bucketsNum = intCell(row, iBuckets);
        info.replicationNum = intCell(row, iRepl);
        info.distCols = stringCell(row, iDistCols);
        info.isStable = boolCell(row, iStable);
        info.errMsg = stringCell(row, iErrMsg);
        out.append(info);
    }
    return out;
}

QString buildDorisSetColocateGroupSql(const QString &dbName,
                                      const QString &tableName,
                                      const QString &groupName) {
    const QString qualified = formatDorisQualifiedName(
        dbName, tableName, trText(QStringLiteral("表名")));
    const QString trimmedGroup = groupName.trimmed();
    ensureSingleLine(trimmedGroup, trText(QStringLiteral("Colocate 分组名")), false);
    return QStringLiteral("ALTER TABLE %1 SET (\"colocate_with\" = %2);")
        .arg(qualified, quoteDoubleProperty(trimmedGroup, trText(QStringLiteral("Colocate 分组名"))));
}

} // namespace quesail
