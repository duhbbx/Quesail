// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/migration_partition.hpp"

#include "quesail/catalog.hpp"
#include "quesail/i18n.hpp"
#include "quesail/partition_spec.hpp"
#include "quesail/table_partition_ddl.hpp"

#include <QRegularExpression>
#include <QSet>
#include <algorithm>

namespace quesail {
namespace {

QString stripQuotes(QString s) {
    s = s.trimmed();
    if (s.size() >= 2 && ((s.startsWith(QLatin1Char('"')) && s.endsWith(QLatin1Char('"'))) ||
                          (s.startsWith(QLatin1Char('`')) && s.endsWith(QLatin1Char('`'))) ||
                          (s.startsWith(QLatin1Char('[')) && s.endsWith(QLatin1Char(']'))))) {
        return s.mid(1, int(s.size()) - 2);
    }
    return s;
}

QStringList splitTopLevelCsv(const QString &raw) {
    QStringList out;
    int depth = 0;
    bool inSingle = false;
    bool inDouble = false;
    int start = 0;
    for (int i = 0; i < int(raw.size()); ++i) {
        const QChar c = raw.at(i);
        if (c == QLatin1Char('\'') && !inDouble) {
            inSingle = !inSingle;
        } else if (c == QLatin1Char('"') && !inSingle) {
            inDouble = !inDouble;
        } else if (!inSingle && !inDouble) {
            if (c == QLatin1Char('(')) ++depth;
            else if (c == QLatin1Char(')') && depth > 0) --depth;
            else if (c == QLatin1Char(',') && depth == 0) {
                const QString part = raw.mid(start, i - start).trimmed();
                if (!part.isEmpty())
                    out.append(part);
                start = i + 1;
            }
        }
    }
    const QString tail = raw.mid(start).trimmed();
    if (!tail.isEmpty())
        out.append(tail);
    return out;
}

QString extractBalancedGroup(const QString &text, int openIdx, int *closeIdxOut = nullptr) {
    if (openIdx < 0 || openIdx >= int(text.size()) || text.at(openIdx) != QLatin1Char('(')) {
        if (closeIdxOut) *closeIdxOut = -1;
        return {};
    }
    int depth = 0;
    bool inSingle = false;
    bool inDouble = false;
    for (int i = openIdx; i < int(text.size()); ++i) {
        const QChar c = text.at(i);
        if (c == QLatin1Char('\'') && !inDouble) {
            inSingle = !inSingle;
        } else if (c == QLatin1Char('"') && !inSingle) {
            inDouble = !inDouble;
        } else if (!inSingle && !inDouble) {
            if (c == QLatin1Char('(')) ++depth;
            else if (c == QLatin1Char(')')) {
                --depth;
                if (depth == 0) {
                    if (closeIdxOut) *closeIdxOut = i;
                    return text.mid(openIdx + 1, i - openIdx - 1);
                }
            }
        }
    }
    if (closeIdxOut) *closeIdxOut = -1;
    return {};
}

bool isSimpleIdentList(const QString &expr, QStringList *colsOut) {
    const QStringList parts = splitTopLevelCsv(expr);
    if (parts.isEmpty())
        return false;
    static const QRegularExpression kIdentRe(
        QStringLiteral(R"(^(?:"[^"]+"|`[^`]+`|\[[^\]]+\]|[A-Za-z_][A-Za-z0-9_$#]*)$)"));
    QStringList cols;
    cols.reserve(int(parts.size()));
    for (const QString &p : parts) {
        if (!kIdentRe.match(p.trimmed()).hasMatch())
            return false;
        cols.append(stripQuotes(p));
    }
    if (colsOut)
        *colsOut = cols;
    return true;
}

PartitionStrategy parseStrategyKeyword(const QString &raw) {
    const QString norm = raw.simplified().toUpper();
    if (norm == QLatin1String("RANGE COLUMNS")) return PartitionStrategy::RangeColumns;
    if (norm == QLatin1String("RANGE")) return PartitionStrategy::Range;
    if (norm == QLatin1String("LIST COLUMNS")) return PartitionStrategy::ListColumns;
    if (norm == QLatin1String("LIST")) return PartitionStrategy::List;
    if (norm == QLatin1String("LINEAR HASH")) return PartitionStrategy::LinearHash;
    if (norm == QLatin1String("HASH")) return PartitionStrategy::Hash;
    if (norm == QLatin1String("LINEAR KEY")) return PartitionStrategy::LinearKey;
    if (norm == QLatin1String("KEY")) return PartitionStrategy::Key;
    if (norm == QLatin1String("SYSTEM")) return PartitionStrategy::System;
    if (norm == QLatin1String("REFERENCE")) return PartitionStrategy::Reference;
    return PartitionStrategy::CustomRaw;
}

bool isCatchAllBound(const QString &expr) {
    const QString u = expr.simplified().toUpper();
    return u == QLatin1String("MAXVALUE") || u == QLatin1String("DEFAULT");
}

QVector<TablePartitionItem> parsePartitionItemsBody(const QString &body, PartitionStrategy strategy) {
    QVector<TablePartitionItem> items;
    const QStringList entries = splitTopLevelCsv(body);
    static const QRegularExpression kLessThanRe(
        QStringLiteral(R"(^\s*PARTITION\s+("[^"]+"|`[^`]+`|\[[^\]]+\]|[A-Za-z_][A-Za-z0-9_$#]*)\s+VALUES\s+LESS\s+THAN\s*\()"),
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression kInRe(
        QStringLiteral(R"(^\s*PARTITION\s+("[^"]+"|`[^`]+`|\[[^\]]+\]|[A-Za-z_][A-Za-z0-9_$#]*)\s+VALUES\s+IN\s*\()"),
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression kBareRe(
        QStringLiteral(R"(^\s*PARTITION\s+("[^"]+"|`[^`]+`|\[[^\]]+\]|[A-Za-z_][A-Za-z0-9_$#]*)\b)"),
        QRegularExpression::CaseInsensitiveOption);

    int ordinal = 1;
    for (const QString &entry : entries) {
        const auto mLess = kLessThanRe.match(entry);
        if (mLess.hasMatch()) {
            TablePartitionItem item;
            item.name = stripQuotes(mLess.captured(1));
            item.ordinalPosition = ordinal++;
            const int openIdx = int(mLess.capturedEnd(0)) - 1;
            const QString bound = extractBalancedGroup(entry, openIdx).trimmed();
            if (isCatchAllBound(bound)) {
                item.boundKind = PartitionBoundKind::Default;
                item.upperBound = bound.toUpper();
            } else {
                item.boundKind = PartitionBoundKind::LessThan;
                item.upperBound = bound;
            }
            items.append(item);
            continue;
        }
        const auto mIn = kInRe.match(entry);
        if (mIn.hasMatch()) {
            TablePartitionItem item;
            item.name = stripQuotes(mIn.captured(1));
            item.ordinalPosition = ordinal++;
            const int openIdx = int(mIn.capturedEnd(0)) - 1;
            const QString bound = extractBalancedGroup(entry, openIdx).trimmed();
            if (bound.compare(QLatin1String("DEFAULT"), Qt::CaseInsensitive) == 0) {
                item.boundKind = PartitionBoundKind::Default;
            } else {
                item.boundKind = PartitionBoundKind::ListValues;
                item.listValues = bound;
            }
            items.append(item);
            continue;
        }
        if (strategy == PartitionStrategy::Hash || strategy == PartitionStrategy::LinearHash ||
            strategy == PartitionStrategy::Key || strategy == PartitionStrategy::LinearKey) {
            const auto mBare = kBareRe.match(entry);
            if (mBare.hasMatch()) {
                TablePartitionItem item;
                item.name = stripQuotes(mBare.captured(1));
                item.ordinalPosition = ordinal++;
                item.boundKind = PartitionBoundKind::AutoHash;
                items.append(item);
            }
        }
    }
    return items;
}

bool strategySupported(const PartitionCapabilities &caps, PartitionStrategy s) {
    return caps.supportedStrategies.contains(s);
}

QStringList collectExistingPkColumns(const QVector<TableColumn> &cols) {
    QVector<QPair<int, QString>> pkPairs;
    for (const auto &c : cols) {
        if (c.primaryKey > 0)
            pkPairs.append({c.primaryKey, c.name});
    }
    std::stable_sort(pkPairs.begin(), pkPairs.end(),
                     [](const auto &a, const auto &b) { return a.first < b.first; });
    QStringList out;
    out.reserve(int(pkPairs.size()));
    for (const auto &p : pkPairs)
        out.append(p.second);
    return out;
}

void collectLeafPartitionNames(const QVector<TablePartitionItem> &items, QStringList &out, int maxSplits) {
    for (const auto &item : items) {
        if (int(out.size()) >= maxSplits)
            return;
        if (item.isSubpartitioned && !item.subpartitions.isEmpty()) {
            collectLeafPartitionNames(item.subpartitions, out, maxSplits);
        } else if (!item.name.trimmed().isEmpty()) {
            out.append(item.name.trimmed());
        }
    }
}

} // namespace

PartitionSpecIR parseTablePartitionToIr(const TableDefinition &table, DatabaseKind sourceKind) {
    PartitionSpecIR ir;
    ir.sourceKind = sourceKind;
    if (!table.partitionSpec.enabled)
        return ir;
    ir.parsed = true;
    ir.spec = table.partitionSpec;
    ir.rawClause = table.partitionSpec.rawPartitionClause;
    return ir;
}

PartitionSpecIR parsePartitionDdlToIr(const QString &createTableDdl, DatabaseKind sourceKind) {
    PartitionSpecIR ir;
    ir.sourceKind = sourceKind;
    if (createTableDdl.trimmed().isEmpty())
        return ir;

    // Unwrap MySQL conditional comment /*!<ver> PARTITION BY ... */ when present.
    QString work = createTableDdl;
    static const QRegularExpression kCondPartRe(
        QStringLiteral(R"(/\*!\d+\s+(PARTITION\s+BY\b[\s\S]*?)\*/)"),
        QRegularExpression::CaseInsensitiveOption);
    const auto mCond = kCondPartRe.match(work);
    if (mCond.hasMatch())
        work = mCond.captured(1);

    static const QRegularExpression kHeaderRe(
        QStringLiteral(R"(\bPARTITION\s+BY\s+(RANGE\s+COLUMNS|LIST\s+COLUMNS|LINEAR\s+HASH|LINEAR\s+KEY|RANGE|LIST|HASH|KEY|SYSTEM|REFERENCE)\s*\()"),
        QRegularExpression::CaseInsensitiveOption);
    const auto mHead = kHeaderRe.match(work);
    if (!mHead.hasMatch())
        return ir;

    const int clauseStart = int(mHead.capturedStart(0));
    const int keyOpenIdx = int(mHead.capturedEnd(0)) - 1;
    int keyCloseIdx = -1;
    const QString keyExpr = extractBalancedGroup(work, keyOpenIdx, &keyCloseIdx).trimmed();
    if (keyCloseIdx < 0)
        return ir;

    ir.parsed = true;
    ir.rawClause = work.mid(clauseStart).trimmed();
    ir.spec.enabled = true;
    ir.spec.rawPartitionClause = ir.rawClause;
    ir.spec.strategy = parseStrategyKeyword(mHead.captured(1));

    QStringList keyCols;
    if (isSimpleIdentList(keyExpr, &keyCols))
        ir.spec.keyColumns = keyCols;
    else
        ir.spec.keyExpression = keyExpr;

    const QString tail = work.mid(keyCloseIdx + 1);

    static const QRegularExpression kIntervalRe(
        QStringLiteral(R"(\bINTERVAL\s*\()"),
        QRegularExpression::CaseInsensitiveOption);
    const auto mInterval = kIntervalRe.match(tail);
    if (mInterval.hasMatch()) {
        const int iOpen = int(mInterval.capturedEnd(0)) - 1;
        ir.spec.intervalExpression = extractBalancedGroup(tail, iOpen).trimmed();
    }

    static const QRegularExpression kCountRe(
        QStringLiteral(R"(\bPARTITIONS\s+(\d+)\b)"),
        QRegularExpression::CaseInsensitiveOption);
    const auto mCount = kCountRe.match(tail);
    if (mCount.hasMatch()) {
        bool ok = false;
        const int cnt = mCount.captured(1).toInt(&ok);
        if (ok && cnt > 0)
            ir.spec.hashPartitionCount = cnt;
    }

    // Locate outer partition definitions list `(...)` containing `PARTITION <name>`.
    static const QRegularExpression kPartListStartRe(
        QStringLiteral(R"(\(\s*PARTITION\s+)"),
        QRegularExpression::CaseInsensitiveOption);
    const auto mList = kPartListStartRe.match(tail);
    if (mList.hasMatch()) {
        const int listOpenIdx = int(mList.capturedStart(0));
        const QString listBody = extractBalancedGroup(tail, listOpenIdx);
        ir.spec.partitions = parsePartitionItemsBody(listBody, ir.spec.strategy);
    }

    return ir;
}

PartitionMigrationDecision evaluatePartitionMigration(
    const PartitionSpecIR &ir,
    DatabaseKind sourceKind,
    DatabaseKind targetKind,
    const QString &targetSchema,
    const QString &targetTable,
    const QVector<TableColumn> &targetColumns,
    PartitionMigrationPolicy policy) {
    PartitionMigrationDecision decision;
    decision.ir = ir;
    decision.appliedPolicy = policy;

    if (!ir.parsed || !ir.spec.enabled) {
        decision.disposition = ConversionDisposition::Equivalent;
        decision.conversionStatus = DdlConversionStatus::AutoSuccess;
        return decision;
    }

    if (policy == PartitionMigrationPolicy::DowngradeToPlainTable) {
        decision.downgradedToPlainTable = true;
        decision.disposition = ConversionDisposition::Degradable;
        decision.conversionStatus = DdlConversionStatus::Warning;
        decision.summary = quesail::trText(QStringLiteral("已按策略降级为普通表（原分区策略：%1）"))
                               .arg(partitionStrategyLabel(ir.spec.strategy));
        decision.notes.append(decision.summary);
        return decision;
    }

    if (policy == PartitionMigrationPolicy::ManualReview) {
        decision.disposition = ConversionDisposition::ManualRequired;
        decision.conversionStatus = DdlConversionStatus::ManualRequired;
        decision.summary = quesail::trText(QStringLiteral("分区表（%1）需要人工审查后迁移至 %2"))
                               .arg(partitionStrategyLabel(ir.spec.strategy), databaseKindName(targetKind));
        decision.notes.append(decision.summary);
        return decision;
    }

    const PartitionCapabilities targetCaps = partitionCapabilitiesFor(targetKind);
    if (!targetCaps.supportsPartitions) {
        decision.downgradedToPlainTable = true;
        decision.disposition = ConversionDisposition::Degradable;
        decision.conversionStatus = DdlConversionStatus::Warning;
        decision.summary = quesail::trText(QStringLiteral("目标数据库（%1）不支持原生分区表，已自动降级为普通表"))
                               .arg(databaseKindName(targetKind));
        decision.notes.append(decision.summary);
        return decision;
    }

    TablePartitionSpec dstSpec = ir.spec;
    dstSpec.enabled = true;
    bool lossy = false;
    bool manual = false;

    const PartitionStrategy srcStrat = ir.spec.strategy;
    if (!strategySupported(targetCaps, srcStrat)) {
        if (srcStrat == PartitionStrategy::RangeColumns && strategySupported(targetCaps, PartitionStrategy::Range)) {
            dstSpec.strategy = PartitionStrategy::Range;
            if (sourceKind != targetKind) {
                lossy = true;
                decision.notes.append(quesail::trText(QStringLiteral("已将 RANGE COLUMNS 等价映射为目标方言 RANGE 分区")));
            }
        } else if (srcStrat == PartitionStrategy::ListColumns && strategySupported(targetCaps, PartitionStrategy::List)) {
            if (int(dstSpec.keyColumns.size()) > 1) {
                manual = true;
                decision.notes.append(quesail::trText(QStringLiteral("源表为多列 LIST COLUMNS 分区，目标库 LIST 分区仅支持单列键，需人工调整")));
            } else {
                dstSpec.strategy = PartitionStrategy::List;
                lossy = true;
                decision.notes.append(quesail::trText(QStringLiteral("已将单列 LIST COLUMNS 分区映射为目标方言 LIST 分区")));
            }
        } else if ((srcStrat == PartitionStrategy::Key || srcStrat == PartitionStrategy::LinearKey ||
                    srcStrat == PartitionStrategy::LinearHash) &&
                   strategySupported(targetCaps, PartitionStrategy::Hash)) {
            dstSpec.strategy = PartitionStrategy::Hash;
            lossy = true;
            decision.notes.append(quesail::trText(QStringLiteral("已将 %1 分区近似转换为目标方言 HASH 分区（数据分布哈希函数可能不同）"))
                                      .arg(partitionStrategyLabel(srcStrat)));
        } else if (srcStrat == PartitionStrategy::Interval && strategySupported(targetCaps, PartitionStrategy::Range)) {
            dstSpec.strategy = PartitionStrategy::Range;
            dstSpec.intervalExpression.clear();
            lossy = true;
            decision.notes.append(quesail::trText(QStringLiteral("目标库不支持原生 INTERVAL 自动间隔分区，已转换为静态 RANGE 分区")));
        } else {
            manual = true;
            decision.notes.append(quesail::trText(QStringLiteral("目标数据库（%1）不支持源分区策略「%2」，请人工调整或选择降级为普通表"))
                                      .arg(databaseKindName(targetKind), partitionStrategyLabel(srcStrat)));
        }
    }

    if (manual) {
        decision.disposition = ConversionDisposition::ManualRequired;
        decision.conversionStatus = DdlConversionStatus::ManualRequired;
        decision.summary = decision.notes.value(0);
        return decision;
    }

    // Normalize partition bound shapes between upper-bound (MySQL/Oracle) and FROM..TO (PostgreSQL).
    if (targetCaps.usesChildTablePartitions) {
        if (dstSpec.strategy == PartitionStrategy::Range || dstSpec.strategy == PartitionStrategy::RangeColumns) {
            QString prevUpper = QStringLiteral("MINVALUE");
            for (auto &p : dstSpec.partitions) {
                if (p.boundKind == PartitionBoundKind::LessThan) {
                    p.boundKind = PartitionBoundKind::RangeFromTo;
                    p.lowerBound = prevUpper;
                    prevUpper = p.upperBound;
                } else if (p.boundKind == PartitionBoundKind::Default ||
                           isCatchAllBound(p.upperBound)) {
                    p.boundKind = PartitionBoundKind::Default;
                    p.lowerBound.clear();
                    p.upperBound.clear();
                } else if (p.boundKind == PartitionBoundKind::RangeFromTo && !p.upperBound.isEmpty()) {
                    prevUpper = p.upperBound;
                }
            }
        } else if (dstSpec.strategy == PartitionStrategy::Hash &&
                   dstSpec.partitions.isEmpty() && dstSpec.hashPartitionCount > 0) {
            for (int r = 0; r < dstSpec.hashPartitionCount; ++r) {
                TablePartitionItem p;
                p.name = QStringLiteral("%1_p%2").arg(targetTable).arg(r);
                p.boundKind = PartitionBoundKind::HashModulus;
                p.modulus = dstSpec.hashPartitionCount;
                p.remainder = r;
                p.ordinalPosition = r + 1;
                dstSpec.partitions.append(p);
            }
        }
    } else if (dstSpec.strategy == PartitionStrategy::Range || dstSpec.strategy == PartitionStrategy::RangeColumns) {
        bool hadGap = false;
        QString prevUpper;
        for (auto &p : dstSpec.partitions) {
            if (p.boundKind == PartitionBoundKind::RangeFromTo) {
                if (!prevUpper.isEmpty() && !p.lowerBound.isEmpty() &&
                    prevUpper.simplified().compare(p.lowerBound.simplified(), Qt::CaseInsensitive) != 0) {
                    hadGap = true;
                }
                p.boundKind = PartitionBoundKind::LessThan;
                prevUpper = p.upperBound;
            }
        }
        if (hadGap) {
            lossy = true;
            decision.notes.append(quesail::trText(QStringLiteral("源 PostgreSQL RANGE 分区存在非连续区间，转为 VALUES LESS THAN 后请核验空隙边界")));
        }
    }

    // Build target TableDefinition stub to reuse Phase 2 validation & DDL generator.
    TableDefinition targetDef;
    targetDef.node.kind = QStringLiteral("table");
    targetDef.node.schema = targetSchema;
    targetDef.node.object = targetDef.node.name = targetTable;
    if (isMySqlFamily(targetKind)) {
        targetDef.node.database = targetSchema;
        targetDef.node.schema.clear();
    }
    targetDef.columns = targetColumns;
    targetDef.partitionSpec = dstSpec;

    const auto issues = validateTablePartitionDesign(targetKind, targetDef);
    for (const auto &issue : issues) {
        if (!issue.missingPartitionKeyColumns.isEmpty()) {
            for (const QString &col : issue.missingPartitionKeyColumns) {
                if (!decision.missingPrimaryKeyColumns.contains(col, Qt::CaseInsensitive))
                    decision.missingPrimaryKeyColumns.append(col);
            }
            lossy = true;
            decision.notes.append(issue.message);
        }
    }
    if (!decision.missingPrimaryKeyColumns.isEmpty()) {
        decision.alignedPrimaryKeyColumns = collectExistingPkColumns(targetColumns);
        for (const QString &miss : decision.missingPrimaryKeyColumns) {
            if (!decision.alignedPrimaryKeyColumns.contains(miss, Qt::CaseInsensitive))
                decision.alignedPrimaryKeyColumns.append(miss);
        }
    }

    ConnectionProfile targetProfile;
    targetProfile.driver = targetKind;
    decision.targetSpec = dstSpec;
    decision.preTableSqls = buildPreCreateTablePartitionSql(targetProfile, targetDef);
    decision.createTablePartitionClause = buildCreateTablePartitionClause(targetProfile, targetDef);
    decision.postTableSqls = buildPostCreateTablePartitionSql(targetProfile, targetDef);

    if (lossy) {
        decision.disposition = ConversionDisposition::Compatible;
        decision.conversionStatus = DdlConversionStatus::Warning;
        decision.summary = quesail::trText(QStringLiteral("已兼容转换分区定义（%1 → %2），请留意转换提示"))
                               .arg(partitionStrategyLabel(srcStrat), partitionStrategyLabel(dstSpec.strategy));
    } else {
        decision.disposition = ConversionDisposition::Equivalent;
        decision.conversionStatus = DdlConversionStatus::AutoSuccess;
        decision.summary = quesail::trText(QStringLiteral("已等价保留分区定义（%1）"))
                               .arg(partitionStrategyLabel(dstSpec.strategy));
    }
    return decision;
}

QVector<PartitionedReadSplit> planPartitionedReadSplits(
    DatabaseKind sourceKind,
    const QString &qualifiedTable,
    const QString &selectColumnsExpr,
    const TablePartitionSpec &spec,
    int maxSplits) {
    QVector<PartitionedReadSplit> splits;
    if (!spec.enabled || qualifiedTable.trimmed().isEmpty() || maxSplits < 2)
        return splits;

    const QString cols = selectColumnsExpr.trimmed().isEmpty() ? QStringLiteral("*") : selectColumnsExpr.trimmed();
    QStringList names;
    collectLeafPartitionNames(spec.partitions, names, std::max(2, maxSplits));
    if (int(names.size()) < 2)
        return splits;

    const PartitionCapabilities caps = partitionCapabilitiesFor(sourceKind);
    if (caps.usesChildTablePartitions) {
        QString schemaPrefix;
        const int dot = qualifiedTable.lastIndexOf(QLatin1Char('.'));
        if (dot > 0)
            schemaPrefix = qualifiedTable.left(dot + 1);
        for (const QString &name : names) {
            PartitionedReadSplit s;
            s.partitionName = name;
            s.selectSql = QStringLiteral("SELECT %1 FROM %2%3")
                              .arg(cols, schemaPrefix, quoteIdentifier(name, sourceKind));
            splits.append(s);
        }
        return splits;
    }

    if (isMySqlFamily(sourceKind) || sourceKind == DatabaseKind::Oracle ||
        sourceKind == DatabaseKind::Dameng || sourceKind == DatabaseKind::OceanBaseOracle) {
        for (const QString &name : names) {
            PartitionedReadSplit s;
            s.partitionName = name;
            s.selectSql = QStringLiteral("SELECT %1 FROM %2 PARTITION (%3)")
                              .arg(cols, qualifiedTable, quoteIdentifier(name, sourceKind));
            splits.append(s);
        }
    }
    return splits;
}

void populateSplitTablePartitionDdl(const ConnectionProfile &target,
                                    const TableDefinition &workDef,
                                    TableSplitDdl &split) {
    if (!workDef.partitionSpec.enabled)
        return;
    split.preTableSqls = buildPreCreateTablePartitionSql(target, workDef);
    split.postTableSqls = buildPostCreateTablePartitionSql(target, workDef);
}

} // namespace quesail
