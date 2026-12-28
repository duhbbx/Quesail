// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/schema_compare.hpp"
#include "quesail/i18n.hpp"
#include "quesail/partition_spec.hpp"
#include "quesail/table_partition_ddl.hpp"

#include <QHash>
#include <QSet>

namespace quesail {
namespace {

QString normIdent(const QString &name, bool caseInsensitive) {
    return caseInsensitive ? name.trimmed().toLower() : name.trimmed();
}

QString normList(const QStringList &list, bool caseInsensitive) {
    QStringList out;
    out.reserve(int(list.size()));
    for (const QString &item : list)
        out.append(normIdent(item, caseInsensitive));
    return out.join(QStringLiteral(", "));
}

QString formatPartitionKeySummary(const TablePartitionSpec &spec) {
    if (!spec.keyExpression.trimmed().isEmpty())
        return spec.keyExpression.trimmed();
    return spec.keyColumns.join(QStringLiteral(", "));
}

QString formatPartitionOverview(const TablePartitionSpec &spec) {
    if (!spec.enabled)
        return quesail::trText(QStringLiteral("未分区"));
    const QString key = formatPartitionKeySummary(spec);
    if (key.isEmpty())
        return partitionStrategyLabel(spec.strategy);
    return QStringLiteral("%1 (%2)").arg(partitionStrategyLabel(spec.strategy), key);
}

QString formatPartitionItemSignature(const TablePartitionItem &p, bool caseInsensitive) {
    QString bound = formatPartitionBoundDisplay(p).simplified();
    if (caseInsensitive)
        bound = bound.toLower();
    return bound;
}

} // namespace

void appendTablePartitionDiffs(const TableDefinition &src, const TableDefinition &dst,
                               DatabaseKind srcDialect, DatabaseKind dstDialect,
                               const SchemaCompareOptions &options,
                               QVector<SchemaPropertyDiff> &out) {
    Q_UNUSED(srcDialect);
    Q_UNUSED(dstDialect);
    if (!options.comparePartitions)
        return;

    const auto &sp = src.partitionSpec;
    const auto &dp = dst.partitionSpec;
    if (!sp.enabled && !dp.enabled)
        return;
    if (sp.enabled != dp.enabled) {
        out.push_back({quesail::trText(QStringLiteral("分区状态")),
                       formatPartitionOverview(sp),
                       formatPartitionOverview(dp)});
        return;
    }

    if (sp.strategy != dp.strategy) {
        out.push_back({quesail::trText(QStringLiteral("分区策略")),
                       partitionStrategyLabel(sp.strategy),
                       partitionStrategyLabel(dp.strategy)});
    }
    const QString sKey = sp.keyExpression.trimmed().isEmpty()
        ? normList(sp.keyColumns, options.caseInsensitiveNames)
        : sp.keyExpression.simplified();
    const QString dKey = dp.keyExpression.trimmed().isEmpty()
        ? normList(dp.keyColumns, options.caseInsensitiveNames)
        : dp.keyExpression.simplified();
    if (sKey.compare(dKey, options.caseInsensitiveNames ? Qt::CaseInsensitive : Qt::CaseSensitive) != 0) {
        out.push_back({quesail::trText(QStringLiteral("分区键")),
                       formatPartitionKeySummary(sp),
                       formatPartitionKeySummary(dp)});
    }
    if (sp.intervalExpression.simplified().compare(dp.intervalExpression.simplified(), Qt::CaseInsensitive) != 0) {
        out.push_back({quesail::trText(QStringLiteral("分区间隔")),
                       sp.intervalExpression.trimmed(),
                       dp.intervalExpression.trimmed()});
    }
    if (sp.subpartitionStrategy != dp.subpartitionStrategy) {
        out.push_back({quesail::trText(QStringLiteral("子分区策略")),
                       partitionStrategyLabel(sp.subpartitionStrategy),
                       partitionStrategyLabel(dp.subpartitionStrategy)});
    }
    if (normIdent(sp.sqlServerFunctionName, options.caseInsensitiveNames) !=
        normIdent(dp.sqlServerFunctionName, options.caseInsensitiveNames)) {
        out.push_back({quesail::trText(QStringLiteral("分区函数")),
                       sp.sqlServerFunctionName,
                       dp.sqlServerFunctionName});
    }
    if (normIdent(sp.sqlServerSchemeName, options.caseInsensitiveNames) !=
        normIdent(dp.sqlServerSchemeName, options.caseInsensitiveNames)) {
        out.push_back({quesail::trText(QStringLiteral("分区方案")),
                       sp.sqlServerSchemeName,
                       dp.sqlServerSchemeName});
    }

    QHash<QString, int> dstIndex;
    for (int i = 0; i < int(dp.partitions.size()); ++i)
        dstIndex.insert(normIdent(dp.partitions.at(i).name, options.caseInsensitiveNames), i);

    QSet<QString> matched;
    for (const auto &sItem : sp.partitions) {
        const QString key = normIdent(sItem.name, options.caseInsensitiveNames);
        const auto it = dstIndex.constFind(key);
        const QString label = quesail::trText(QStringLiteral("分区 %1")).arg(sItem.name);
        if (it == dstIndex.cend()) {
            out.push_back({label, formatPartitionBoundDisplay(sItem), QStringLiteral("(不存在)")});
            continue;
        }
        matched.insert(key);
        const auto &dItem = dp.partitions.at(it.value());
        if (sItem.boundKind != dItem.boundKind ||
            formatPartitionItemSignature(sItem, options.caseInsensitiveNames) !=
                formatPartitionItemSignature(dItem, options.caseInsensitiveNames)) {
            out.push_back({quesail::trText(QStringLiteral("%1.边界")).arg(label),
                           formatPartitionBoundDisplay(sItem),
                           formatPartitionBoundDisplay(dItem)});
        }
        if (!options.ignoreTableOptions && sItem.tablespace != dItem.tablespace) {
            out.push_back({quesail::trText(QStringLiteral("%1.表空间")).arg(label),
                           sItem.tablespace,
                           dItem.tablespace});
        }
        if (!options.ignoreComments && sItem.comment != dItem.comment) {
            out.push_back({quesail::trText(QStringLiteral("%1.注释")).arg(label),
                           sItem.comment,
                           dItem.comment});
        }
    }

    for (const auto &dItem : dp.partitions) {
        const QString key = normIdent(dItem.name, options.caseInsensitiveNames);
        if (!matched.contains(key)) {
            out.push_back({quesail::trText(QStringLiteral("分区 %1")).arg(dItem.name),
                           QStringLiteral("(不存在)"),
                           formatPartitionBoundDisplay(dItem)});
        }
    }
}

QStringList generateTablePartitionCreateExtras(const ConnectionProfile &target,
                                               const TableDefinition &tbl,
                                               bool preTable,
                                               const SchemaCompareOptions &options) {
    if (!options.comparePartitions || !tbl.partitionSpec.enabled)
        return {};
    return preTable
        ? buildPreCreateTablePartitionSql(target, tbl)
        : buildPostCreateTablePartitionSql(target, tbl);
}

} // namespace quesail
