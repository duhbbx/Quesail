// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/schema_data_compare.hpp"
#include "quesail/database.hpp"
#include "quesail/database_scope.hpp"
#include "quesail/database_tools.hpp"
#include "quesail/er_model.hpp"
#include "quesail/i18n.hpp"
#include "quesail/sql_policy_guard.hpp"
#include "quesail/table_design.hpp"

#include <QElapsedTimer>
#include <QRegularExpression>
#include <QSet>
#include <algorithm>
#include <stdexcept>

namespace quesail {
namespace {

QString qualifiedTableKey(const CatalogNode &node) {
    if (!node.schema.isEmpty())
        return node.schema + QLatin1Char('.') + node.object;
    return node.object;
}

QString normalizeTableKey(const QString &name, bool caseInsensitive) {
    const QString trimmed = name.trimmed();
    return caseInsensitive ? trimmed.toLower() : trimmed;
}

bool wildcardMatches(const QString &pattern, const QString &text, bool caseInsensitive) {
    const QString p = pattern.trimmed();
    if (p.isEmpty())
        return false;
    if (!p.contains(QLatin1Char('*')) && !p.contains(QLatin1Char('?'))) {
        return text.compare(p, caseInsensitive ? Qt::CaseInsensitive : Qt::CaseSensitive) == 0;
    }
    QString regexStr;
    regexStr.reserve(p.size() * 2 + 2);
    regexStr.append(QLatin1Char('^'));
    for (int i = 0; i < int(p.size()); ++i) {
        const QChar ch = p.at(i);
        if (ch == QLatin1Char('*')) {
            regexStr.append(QStringLiteral(".*"));
        } else if (ch == QLatin1Char('?')) {
            regexStr.append(QLatin1Char('.'));
        } else {
            regexStr.append(QRegularExpression::escape(QString(ch)));
        }
    }
    regexStr.append(QLatin1Char('$'));
    const QRegularExpression re(regexStr, caseInsensitive ? QRegularExpression::CaseInsensitiveOption
                                                          : QRegularExpression::NoPatternOption);
    return re.match(text).hasMatch();
}

bool nodeMatchesPatternList(const CatalogNode &node, const QStringList &patterns, bool caseInsensitive) {
    const QString bare = node.object;
    const QString qualified = qualifiedTableKey(node);
    for (const QString &pat : patterns) {
        if (wildcardMatches(pat, bare, caseInsensitive) ||
            (!qualified.isEmpty() && wildcardMatches(pat, qualified, caseInsensitive))) {
            return true;
        }
    }
    return false;
}

bool shouldKeepTable(const CatalogNode &node, const SchemaDataCompareOptions &options) {
    if (node.object.trimmed().isEmpty())
        return false;
    if (!options.includedTables.isEmpty() &&
        !nodeMatchesPatternList(node, options.includedTables, options.caseInsensitiveTableNames)) {
        return false;
    }
    if (!options.excludedTables.isEmpty() &&
        nodeMatchesPatternList(node, options.excludedTables, options.caseInsensitiveTableNames)) {
        return false;
    }
    return true;
}

QStringList extractForeignKeyTargets(const TableDefinition &def) {
    QStringList targets;
    QSet<QString> seen;
    for (const auto &obj : def.objects) {
        if (obj.kind != TableObjectKind::ForeignKey)
            continue;
        const QString refTable = obj.referenceTable.trimmed();
        if (refTable.isEmpty())
            continue;
        const QString full = obj.referenceSchema.trimmed().isEmpty()
                                 ? refTable
                                 : (obj.referenceSchema.trimmed() + QLatin1Char('.') + refTable);
        const QString key = full.toLower();
        if (!seen.contains(key)) {
            seen.insert(key);
            targets.append(full);
        }
    }
    return targets;
}

qint64 estimateVariantBytes(const QVariant &v) {
    if (!v.isValid() || v.isNull())
        return 8;
    const int t = v.userType();
    if (t == QMetaType::QByteArray)
        return 16 + v.toByteArray().size();
    if (t == QMetaType::QString)
        return 16 + qint64(v.toString().size()) * 2;
    return 16;
}

qint64 estimateResultBytes(const DataCompareResult &detail) {
    qint64 bytes = 64;
    for (const auto &diff : detail.diffs) {
        bytes += 48;
        for (const auto &v : diff.keyValues)
            bytes += estimateVariantBytes(v);
        for (const auto &v : diff.sourceValues)
            bytes += estimateVariantBytes(v);
        for (const auto &v : diff.targetValues)
            bytes += estimateVariantBytes(v);
        bytes += qint64(diff.changedColumns.size()) * 4;
    }
    return bytes;
}

void appendUniqueWarning(QStringList &warnings, const QString &text) {
    const QString trimmed = text.trimmed();
    if (!trimmed.isEmpty() && !warnings.contains(trimmed))
        warnings.append(trimmed);
}

QString formatBoundedStatements(const QStringList &stmts, int maxCount) {
    if (stmts.isEmpty())
        return {};
    const int limit = (maxCount > 0) ? qMin(int(stmts.size()), maxCount) : int(stmts.size());
    QString out;
    for (int i = 0; i < limit; ++i) {
        QString s = stmts.at(i).trimmed();
        if (s.isEmpty())
            continue;
        if (!s.endsWith(QLatin1Char(';')))
            s.append(QLatin1Char(';'));
        out += s + QLatin1Char('\n');
    }
    return out.trimmed();
}

QString statusLabelText(SchemaDataTableStatus status) {
    switch (status) {
    case SchemaDataTableStatus::Identical:
        return quesail::trText(QStringLiteral("一致"));
    case SchemaDataTableStatus::Different:
        return quesail::trText(QStringLiteral("有差异"));
    case SchemaDataTableStatus::OnlyInSource:
        return quesail::trText(QStringLiteral("仅源端"));
    case SchemaDataTableStatus::OnlyInTarget:
        return quesail::trText(QStringLiteral("仅目标"));
    case SchemaDataTableStatus::NoPrimaryKey:
        return quesail::trText(QStringLiteral("无主键跳过"));
    case SchemaDataTableStatus::Truncated:
        return quesail::trText(QStringLiteral("超限截断"));
    case SchemaDataTableStatus::Error:
        return quesail::trText(QStringLiteral("出错"));
    case SchemaDataTableStatus::Skipped:
        return quesail::trText(QStringLiteral("已跳过"));
    }
    return {};
}

QString mdCell(QString text) {
    text.replace(QLatin1Char('|'), QStringLiteral("\\|"));
    text.replace(QStringLiteral("\r\n"), QStringLiteral(" "));
    text.replace(QLatin1Char('\r'), QLatin1Char(' '));
    text.replace(QLatin1Char('\n'), QLatin1Char(' '));
    return text.trimmed();
}

} // namespace

QVector<CatalogNode> collectScopeTables(Database &db,
                                        const ConnectionProfile &profile,
                                        const CatalogNode &scopeNode,
                                        const Cancellation &cancel) {
    QVector<CatalogNode> tables;
    const auto top = quesail::loadCatalog(db, profile, scopeNode, cancel);
    if (cancel && cancel->load())
        return tables;
    if (!top.error.isEmpty())
        throw std::runtime_error(top.error.toStdString());

    auto collectFromFolder = [&](const CatalogNode &folder) {
        const auto res = quesail::loadCatalog(db, profile, folder, cancel);
        if (cancel && cancel->load())
            return;
        if (!res.error.isEmpty())
            throw std::runtime_error(res.error.toStdString());
        for (const auto &item : res.nodes) {
            if (item.kind == QLatin1String("table"))
                tables.append(item);
        }
    };

    bool foundTablesFolder = false;
    QVector<CatalogNode> schemaNodes;
    for (const auto &node : top.nodes) {
        if (node.kind == QLatin1String("tables")) {
            foundTablesFolder = true;
            collectFromFolder(node);
        } else if (node.kind == QLatin1String("table")) {
            tables.append(node);
        } else if (node.kind == QLatin1String("schema") &&
                   !quesail::isSystemCatalogNode(profile.driver, node)) {
            schemaNodes.append(node);
        }
    }

    if (!foundTablesFolder && !schemaNodes.isEmpty()) {
        std::stable_sort(schemaNodes.begin(), schemaNodes.end(),
                         [](const CatalogNode &a, const CatalogNode &b) {
                             auto rank = [](const CatalogNode &n) {
                                 if (n.schema.compare(QStringLiteral("public"), Qt::CaseInsensitive) == 0 ||
                                     n.schema.compare(QStringLiteral("dbo"), Qt::CaseInsensitive) == 0) {
                                     return 0;
                                 }
                                 return 1;
                             };
                             return rank(a) < rank(b);
                         });
        for (const auto &schema : schemaNodes) {
            if (cancel && cancel->load())
                break;
            const auto schemaChildren = quesail::loadCatalog(db, profile, schema, cancel);
            if (!schemaChildren.error.isEmpty())
                continue;
            for (const auto &child : schemaChildren.nodes) {
                if (cancel && cancel->load())
                    break;
                if (child.kind == QLatin1String("tables"))
                    collectFromFolder(child);
                else if (child.kind == QLatin1String("table"))
                    tables.append(child);
            }
        }
    }

    std::sort(tables.begin(), tables.end(), [](const CatalogNode &a, const CatalogNode &b) {
        const int s = a.schema.compare(b.schema, Qt::CaseInsensitive);
        if (s != 0)
            return s < 0;
        return a.object.compare(b.object, Qt::CaseInsensitive) < 0;
    });
    return tables;
}

QVector<SchemaDataTablePair> pairSchemaTables(const QVector<CatalogNode> &sourceTables,
                                              const QVector<CatalogNode> &targetTables,
                                              const SchemaDataCompareOptions &options) {
    QVector<CatalogNode> srcList;
    srcList.reserve(sourceTables.size());
    for (const auto &n : sourceTables) {
        if (shouldKeepTable(n, options))
            srcList.append(n);
    }

    QVector<CatalogNode> dstList;
    dstList.reserve(targetTables.size());
    for (const auto &n : targetTables) {
        if (shouldKeepTable(n, options))
            dstList.append(n);
    }

    QVector<bool> srcUsed(srcList.size(), false);
    QVector<bool> dstUsed(dstList.size(), false);
    QVector<SchemaDataTablePair> pairs;

    const bool ci = options.caseInsensitiveTableNames;
    auto findNodeIndex = [&](const QVector<CatalogNode> &list, const QVector<bool> &used,
                             const QString &name) -> int {
        const QString targetKey = normalizeTableKey(name, ci);
        for (int i = 0; i < int(list.size()); ++i) {
            if (used.at(i))
                continue;
            const auto &n = list.at(i);
            if (normalizeTableKey(qualifiedTableKey(n), ci) == targetKey)
                return i;
        }
        for (int i = 0; i < int(list.size()); ++i) {
            if (used.at(i))
                continue;
            const auto &n = list.at(i);
            if (normalizeTableKey(n.object, ci) == targetKey)
                return i;
        }
        return -1;
    };

    // 1. Explicit source -> target mappings first
    for (const auto &m : options.tableMappings) {
        if (m.first.trimmed().isEmpty() || m.second.trimmed().isEmpty())
            continue;
        const int si = findNodeIndex(srcList, srcUsed, m.first);
        const int di = findNodeIndex(dstList, dstUsed, m.second);
        if (si >= 0 && di >= 0) {
            srcUsed[si] = true;
            dstUsed[di] = true;
            SchemaDataTablePair p;
            p.sourceTable = srcList.at(si);
            p.targetTable = dstList.at(di);
            const QString sName = p.sourceTable.object;
            const QString dName = p.targetTable.object;
            p.displayName = (sName.compare(dName, ci ? Qt::CaseInsensitive : Qt::CaseSensitive) == 0)
                                ? sName
                                : QStringLiteral("%1 -> %2").arg(sName, dName);
            pairs.append(std::move(p));
        }
    }

    // 2. Match remaining tables by bare object name
    QHash<QString, QVector<int>> dstByName;
    for (int j = 0; j < int(dstList.size()); ++j) {
        if (!dstUsed.at(j))
            dstByName[normalizeTableKey(dstList.at(j).object, ci)].append(j);
    }

    for (int i = 0; i < int(srcList.size()); ++i) {
        if (srcUsed.at(i))
            continue;
        const QString key = normalizeTableKey(srcList.at(i).object, ci);
        auto it = dstByName.find(key);
        if (it == dstByName.end())
            continue;
        int matchIdx = -1;
        for (int candidate : it.value()) {
            if (!dstUsed.at(candidate)) {
                matchIdx = candidate;
                break;
            }
        }
        if (matchIdx >= 0) {
            srcUsed[i] = true;
            dstUsed[matchIdx] = true;
            SchemaDataTablePair p;
            p.sourceTable = srcList.at(i);
            p.targetTable = dstList.at(matchIdx);
            p.displayName = p.targetTable.object;
            pairs.append(std::move(p));
        }
    }

    // 3. Unmatched source tables
    if (options.includeOnlyInSourceTables) {
        for (int i = 0; i < int(srcList.size()); ++i) {
            if (srcUsed.at(i))
                continue;
            SchemaDataTablePair p;
            p.sourceTable = srcList.at(i);
            p.displayName = p.sourceTable.object;
            pairs.append(std::move(p));
        }
    }

    // 4. Unmatched target tables
    if (options.includeOnlyInTargetTables) {
        for (int j = 0; j < int(dstList.size()); ++j) {
            if (dstUsed.at(j))
                continue;
            SchemaDataTablePair p;
            p.targetTable = dstList.at(j);
            p.displayName = p.targetTable.object;
            pairs.append(std::move(p));
        }
    }

    std::sort(pairs.begin(), pairs.end(), [](const SchemaDataTablePair &a, const SchemaDataTablePair &b) {
        return a.displayName.compare(b.displayName, Qt::CaseInsensitive) < 0;
    });
    return pairs;
}

QStringList orderTablesByForeignKeys(const QStringList &tableNames,
                                     const QHash<QString, QStringList> &referencesMap,
                                     QStringList *cycleTablesOut) {
    if (cycleTablesOut)
        cycleTablesOut->clear();

    QStringList unique;
    QHash<QString, int> nameToIdx;
    QHash<QString, int> bareToIdx;
    QSet<QString> ambiguousBare;

    QStringList sortedInput = tableNames;
    std::sort(sortedInput.begin(), sortedInput.end(), [](const QString &a, const QString &b) {
        return a.compare(b, Qt::CaseInsensitive) < 0;
    });
    for (const QString &raw : sortedInput) {
        const QString name = raw.trimmed();
        if (name.isEmpty())
            continue;
        const QString lower = name.toLower();
        if (nameToIdx.contains(lower))
            continue;
        const int idx = int(unique.size());
        unique.append(name);
        nameToIdx.insert(lower, idx);
        const int dot = lower.lastIndexOf(QLatin1Char('.'));
        const QString bare = (dot >= 0) ? lower.mid(dot + 1) : lower;
        if (bareToIdx.contains(bare) && bareToIdx.value(bare) != idx)
            ambiguousBare.insert(bare);
        else
            bareToIdx.insert(bare, idx);
    }

    const int n = int(unique.size());
    QVector<QSet<int>> parents(n);
    QVector<QSet<int>> children(n);

    auto resolveIdx = [&](const QString &refRaw) -> int {
        const QString ref = refRaw.trimmed().toLower();
        if (ref.isEmpty())
            return -1;
        if (nameToIdx.contains(ref))
            return nameToIdx.value(ref);
        const int dot = ref.lastIndexOf(QLatin1Char('.'));
        const QString bare = (dot >= 0) ? ref.mid(dot + 1) : ref;
        if (!ambiguousBare.contains(bare) && bareToIdx.contains(bare))
            return bareToIdx.value(bare);
        return -1;
    };

    for (auto it = referencesMap.constBegin(); it != referencesMap.constEnd(); ++it) {
        const int childIdx = resolveIdx(it.key());
        if (childIdx < 0)
            continue;
        for (const QString &refTarget : it.value()) {
            const int parentIdx = resolveIdx(refTarget);
            if (parentIdx < 0 || parentIdx == childIdx)
                continue;
            parents[childIdx].insert(parentIdx);
            children[parentIdx].insert(childIdx);
        }
    }

    QVector<int> indegree(n, 0);
    for (int i = 0; i < n; ++i)
        indegree[i] = int(parents[i].size());

    QVector<bool> emitted(n, false);
    QStringList order;
    order.reserve(n);

    while (int(order.size()) < n) {
        int pick = -1;
        for (int i = 0; i < n; ++i) {
            if (!emitted.at(i) && indegree.at(i) == 0) {
                pick = i;
                break;
            }
        }
        if (pick < 0) {
            // Remaining nodes participate in or depend on a cycle.
            QStringList remaining;
            for (int i = 0; i < n; ++i) {
                if (!emitted.at(i)) {
                    emitted[i] = true;
                    order.append(unique.at(i));
                    if (indegree.at(i) > 0)
                        remaining.append(unique.at(i));
                }
            }
            if (cycleTablesOut)
                *cycleTablesOut = remaining;
            break;
        }
        emitted[pick] = true;
        order.append(unique.at(pick));
        for (int childIdx : children[pick]) {
            if (!emitted.at(childIdx))
                --indegree[childIdx];
        }
    }

    return order;
}

SchemaDataCompareResult compareSchemaData(
    const ConnectionProfile &source, const CatalogNode &sourceScope,
    const ConnectionProfile &target, const CatalogNode &targetScope,
    const SchemaDataCompareOptions &options,
    const std::function<void(const SchemaDataCompareProgress &)> &progress,
    const Cancellation &cancel) {
    QElapsedTimer totalTimer;
    totalTimer.start();

    SchemaDataCompareResult result;
    if (cancel && cancel->load()) {
        result.cancelled = true;
        result.elapsedMs = totalTimer.elapsed();
        return result;
    }

    ConnectionProfile scopedSource = scopeDatabase(source, sourceScope);
    ConnectionProfile scopedTarget = scopeDatabase(target, targetScope);

    auto srcDb = connectDatabase(scopedSource);
    if (cancel && cancel->load()) {
        result.cancelled = true;
        result.elapsedMs = totalTimer.elapsed();
        return result;
    }
    auto dstDb = connectDatabase(scopedTarget);
    if (cancel && cancel->load()) {
        result.cancelled = true;
        result.elapsedMs = totalTimer.elapsed();
        return result;
    }

    if (progress)
        progress({0, 0, {}, quesail::trText(QStringLiteral("正在扫描源端与目标端表列表"))});

    const QVector<CatalogNode> srcTables = collectScopeTables(*srcDb, scopedSource, sourceScope, cancel);
    if (cancel && cancel->load()) {
        result.cancelled = true;
        result.elapsedMs = totalTimer.elapsed();
        return result;
    }
    const QVector<CatalogNode> dstTables = collectScopeTables(*dstDb, scopedTarget, targetScope, cancel);
    if (cancel && cancel->load()) {
        result.cancelled = true;
        result.elapsedMs = totalTimer.elapsed();
        return result;
    }

    const QVector<SchemaDataTablePair> pairs = pairSchemaTables(srcTables, dstTables, options);
    const int totalTables = int(pairs.size());
    result.tables.reserve(totalTables);

    int totalDiffRows = 0;
    qint64 accumulatedBytes = 0;
    const int maxRowsPerTable = qMax(1, options.maxRowsPerTable);
    const int maxTotalDiffRows = qMax(1, options.maxTotalDiffRows);
    const qint64 maxTotalBytes = qMax<qint64>(1024 * 1024, options.maxTotalBytes);

    QStringList matchedNames;
    QHash<QString, QStringList> fkMap;
    QHash<QString, TableDefinition> prefetchedSrcDefs;
    QHash<QString, TableDefinition> prefetchedDstDefs;
    {
        QHash<QString, QVector<CatalogNode>> srcBySchema, dstBySchema;
        for (const auto &pair : pairs) {
            if (pair.sourceTable.object.isEmpty() || pair.targetTable.object.isEmpty())
                continue;
            const QString sKey = pair.sourceTable.schema.isEmpty() ? pair.sourceTable.database : pair.sourceTable.schema;
            const QString dKey = pair.targetTable.schema.isEmpty() ? pair.targetTable.database : pair.targetTable.schema;
            srcBySchema[sKey].append(pair.sourceTable);
            dstBySchema[dKey].append(pair.targetTable);
        }
        for (auto it = srcBySchema.cbegin(); it != srcBySchema.cend(); ++it) {
            if (int(it.value().size()) < 2) continue;
            const auto batch = er::prefetchTableDefinitionsByName(*srcDb, scopedSource, it.key(), it.value(), cancel);
            for (auto bi = batch.cbegin(); bi != batch.cend(); ++bi)
                prefetchedSrcDefs.insert(it.key() + QLatin1Char('|') + bi.key(), bi.value());
        }
        for (auto it = dstBySchema.cbegin(); it != dstBySchema.cend(); ++it) {
            if (int(it.value().size()) < 2) continue;
            const auto batch = er::prefetchTableDefinitionsByName(*dstDb, scopedTarget, it.key(), it.value(), cancel);
            for (auto bi = batch.cbegin(); bi != batch.cend(); ++bi)
                prefetchedDstDefs.insert(it.key() + QLatin1Char('|') + bi.key(), bi.value());
        }
    }

    for (int i = 0; i < totalTables; ++i) {
        if (cancel && cancel->load()) {
            result.cancelled = true;
            break;
        }
        const auto &pair = pairs.at(i);
        if (progress)
            progress({i, totalTables, pair.displayName, quesail::trText(QStringLiteral("正在比对表"))});

        SchemaDataTableResult tableRes;
        tableRes.sourceTable = pair.sourceTable;
        tableRes.targetTable = pair.targetTable;
        tableRes.tableName = pair.displayName;

        const bool hasSource = !pair.sourceTable.object.isEmpty();
        const bool hasTarget = !pair.targetTable.object.isEmpty();

        if (hasSource && !hasTarget) {
            tableRes.status = SchemaDataTableStatus::OnlyInSource;
            tableRes.message = quesail::trText(QStringLiteral("仅存在于源端，目标端无此表"));
            ++result.onlyInSourceTables;
            result.tables.append(std::move(tableRes));
            continue;
        }
        if (!hasSource && hasTarget) {
            tableRes.status = SchemaDataTableStatus::OnlyInTarget;
            tableRes.message = quesail::trText(QStringLiteral("仅存在于目标端，源端无此表"));
            ++result.onlyInTargetTables;
            result.tables.append(std::move(tableRes));
            continue;
        }

        if (totalDiffRows >= maxTotalDiffRows || accumulatedBytes >= maxTotalBytes) {
            tableRes.status = SchemaDataTableStatus::Skipped;
            tableRes.message = quesail::trText(QStringLiteral("已达到全局缓存上限，跳过后续表比对"));
            result.budgetExceeded = true;
            result.truncated = true;
            ++result.skippedTables;
            result.tables.append(std::move(tableRes));
            continue;
        }

        QElapsedTimer tableTimer;
        tableTimer.start();

        DataCompareOptions tableOpts = options.tableOptions;
        tableOpts.maxRows = maxRowsPerTable;
        if (!pair.customKeyColumns.isEmpty())
            tableOpts.keyColumns = pair.customKeyColumns;

        try {
            TableDefinition targetDef;
            const QString sKey = (pair.sourceTable.schema.isEmpty() ? pair.sourceTable.database : pair.sourceTable.schema) +
                                 QLatin1Char('|') + pair.sourceTable.object;
            const QString dKey = (pair.targetTable.schema.isEmpty() ? pair.targetTable.database : pair.targetTable.schema) +
                                 QLatin1Char('|') + pair.targetTable.object;
            const auto sIt = prefetchedSrcDefs.constFind(sKey);
            const auto dIt = prefetchedDstDefs.constFind(dKey);
            DataCompareResult detail = compareTableDataWithConnections(
                *srcDb, scopedSource, pair.sourceTable,
                *dstDb, scopedTarget, pair.targetTable,
                tableOpts, cancel, &targetDef, options.skipTablesWithoutPrimaryKey,
                sIt != prefetchedSrcDefs.cend() ? &sIt.value() : nullptr,
                dIt != prefetchedDstDefs.cend() ? &dIt.value() : nullptr);

            tableRes.elapsedMs = tableTimer.elapsed();
            if (detail.cancelled || (cancel && cancel->load())) {
                result.cancelled = true;
                break;
            }
            if (detail.missingPrimaryKey) {
                tableRes.status = SchemaDataTableStatus::NoPrimaryKey;
                tableRes.message = quesail::trText(QStringLiteral("未定义主键，已跳过（如需比对请切换单表模式并指定比对键列）"));
                ++result.skippedTables;
                result.tables.append(std::move(tableRes));
                continue;
            }

            tableRes.foreignKeyTargets = extractForeignKeyTargets(targetDef);
            const QString fkKey = qualifiedTableKey(pair.targetTable);
            matchedNames.append(fkKey);
            fkMap.insert(fkKey, tableRes.foreignKeyTargets);

            tableRes.sourceRowCount = detail.identicalCount + detail.onlyInSourceCount + detail.differentCount;
            tableRes.targetRowCount = detail.identicalCount + detail.onlyInTargetCount + detail.differentCount;

            const int diffRows = detail.onlyInSourceCount + detail.onlyInTargetCount + detail.differentCount;
            totalDiffRows += diffRows;
            accumulatedBytes += estimateResultBytes(detail);

            result.totalOnlyInSourceRows += detail.onlyInSourceCount;
            result.totalOnlyInTargetRows += detail.onlyInTargetCount;
            result.totalDifferentRows += detail.differentCount;
            result.totalIdenticalRows += detail.identicalCount;

            if (detail.truncated) {
                tableRes.status = SchemaDataTableStatus::Truncated;
                result.truncated = true;
                ++result.differentTables;
            } else if (diffRows > 0) {
                tableRes.status = SchemaDataTableStatus::Different;
                ++result.differentTables;
            } else {
                tableRes.status = SchemaDataTableStatus::Identical;
                ++result.identicalTables;
            }

            if (!detail.warnings.isEmpty())
                tableRes.message = detail.warnings.join(QStringLiteral("；"));
            else if (tableRes.status == SchemaDataTableStatus::Identical)
                tableRes.message = quesail::trText(QStringLiteral("数据一致"));
            else
                tableRes.message = quesail::trText(QStringLiteral("键列：%1")).arg(detail.keyColumns.join(QStringLiteral(", ")));

            tableRes.detail = std::move(detail);
        } catch (const std::exception &e) {
            tableRes.elapsedMs = tableTimer.elapsed();
            tableRes.status = SchemaDataTableStatus::Error;
            tableRes.message = QString::fromUtf8(e.what());
            ++result.errorTables;
        }

        result.tables.append(std::move(tableRes));
    }

    if (result.budgetExceeded) {
        appendUniqueWarning(result.warnings,
                            quesail::trText(QStringLiteral("全局差异行数或内存缓存达到上限（%1 行 / %2 MB），部分表已跳过。"))
                                .arg(maxTotalDiffRows)
                                .arg(maxTotalBytes / (1024 * 1024)));
    }
    if (!matchedNames.isEmpty()) {
        QStringList cycleTables;
        orderTablesByForeignKeys(matchedNames, fkMap, &cycleTables);
        result.circularFkTables = cycleTables;
        if (!cycleTables.isEmpty()) {
            appendUniqueWarning(result.warnings,
                                quesail::trText(QStringLiteral("检测到循环外键依赖（%1），同步执行前请核对顺序或按需禁用外键约束。"))
                                    .arg(cycleTables.join(QStringLiteral(", "))));
        }
    }

    if (progress)
        progress({int(result.tables.size()), totalTables, {}, result.cancelled
                                                                ? quesail::trText(QStringLiteral("已取消"))
                                                                : quesail::trText(QStringLiteral("比对完成"))});
    result.elapsedMs = totalTimer.elapsed();
    return result;
}

SchemaDataSyncBundle generateSchemaDataSyncBundle(const ConnectionProfile &target,
                                                    const SchemaDataCompareResult &result,
                                                    const QVector<SchemaDataSyncSelection> &selections) {
    SchemaDataSyncBundle bundle;
    if (selections.isEmpty() || result.tables.isEmpty())
        return bundle;

    struct SelectedTableEntry {
        int tableIndex = -1;
        QString fkKey;
        QVector<int> insertIdxs;
        QVector<int> updateIdxs;
        QVector<int> deleteIdxs;
        QVector<int> allIdxs;
    };

    QHash<QString, SelectedTableEntry> entriesByKey;
    QStringList selectedKeys;
    QHash<QString, QStringList> fkMap;

    for (const auto &sel : selections) {
        if (sel.tableIndex < 0 || sel.tableIndex >= int(result.tables.size()))
            continue;
        const auto &tbl = result.tables.at(sel.tableIndex);
        if (tbl.targetTable.object.isEmpty() || tbl.detail.columns.isEmpty())
            continue;
        const QString fkKey = qualifiedTableKey(tbl.targetTable);
        if (entriesByKey.contains(fkKey))
            continue;

        SelectedTableEntry entry;
        entry.tableIndex = sel.tableIndex;
        entry.fkKey = fkKey;

        QVector<int> idxs = sel.diffIndexes;
        if (idxs.isEmpty()) {
            for (int i = 0; i < int(tbl.detail.diffs.size()); ++i) {
                if (tbl.detail.diffs.at(i).kind != DataRowDiffKind::Identical)
                    idxs.append(i);
            }
        }
        for (int idx : idxs) {
            if (idx < 0 || idx >= int(tbl.detail.diffs.size()))
                continue;
            const auto kind = tbl.detail.diffs.at(idx).kind;
            if (kind == DataRowDiffKind::Identical)
                continue;
            entry.allIdxs.append(idx);
            if (kind == DataRowDiffKind::OnlyInSource)
                entry.insertIdxs.append(idx);
            else if (kind == DataRowDiffKind::Different)
                entry.updateIdxs.append(idx);
            else if (kind == DataRowDiffKind::OnlyInTarget)
                entry.deleteIdxs.append(idx);
        }
        if (entry.allIdxs.isEmpty())
            continue;

        selectedKeys.append(fkKey);
        fkMap.insert(fkKey, tbl.foreignKeyTargets);
        entriesByKey.insert(fkKey, std::move(entry));
    }

    if (selectedKeys.isEmpty())
        return bundle;

    QStringList cycleTables;
    bundle.tableOrder = orderTablesByForeignKeys(selectedKeys, fkMap, &cycleTables);
    bundle.syncedTableCount = int(bundle.tableOrder.size());
    if (!cycleTables.isEmpty()) {
        appendUniqueWarning(bundle.warnings,
                            quesail::trText(QStringLiteral("所选表存在循环外键依赖（%1），批量同步时可能触发外键约束错误，请核对外键检查策略。"))
                                .arg(cycleTables.join(QStringLiteral(", "))));
    }

    // Forward phase 1: INSERT (parents before children)
    for (const QString &fkKey : bundle.tableOrder) {
        const auto &e = entriesByKey.value(fkKey);
        if (e.insertIdxs.isEmpty())
            continue;
        const auto &tbl = result.tables.at(e.tableIndex);
        const QStringList stmts = generateDataSyncSql(target, tbl.targetTable, tbl.detail, e.insertIdxs, false);
        bundle.insertCount += int(stmts.size());
        bundle.forwardStatements.append(stmts);
    }
    // Forward phase 2: UPDATE (parents before children)
    for (const QString &fkKey : bundle.tableOrder) {
        const auto &e = entriesByKey.value(fkKey);
        if (e.updateIdxs.isEmpty())
            continue;
        const auto &tbl = result.tables.at(e.tableIndex);
        const QStringList stmts = generateDataSyncSql(target, tbl.targetTable, tbl.detail, e.updateIdxs, false);
        bundle.updateCount += int(stmts.size());
        bundle.forwardStatements.append(stmts);
    }
    // Forward phase 3: DELETE (children before parents)
    for (int i = int(bundle.tableOrder.size()) - 1; i >= 0; --i) {
        const auto &e = entriesByKey.value(bundle.tableOrder.at(i));
        if (e.deleteIdxs.isEmpty())
            continue;
        const auto &tbl = result.tables.at(e.tableIndex);
        const QStringList stmts = generateDataSyncSql(target, tbl.targetTable, tbl.detail, e.deleteIdxs, false);
        bundle.deleteCount += int(stmts.size());
        bundle.forwardStatements.append(stmts);
    }

    // Pre-change snapshot backups for tables with UPDATE/DELETE
    for (const QString &fkKey : bundle.tableOrder) {
        const auto &e = entriesByKey.value(fkKey);
        if (e.updateIdxs.isEmpty() && e.deleteIdxs.isEmpty())
            continue;
        const auto &tbl = result.tables.at(e.tableIndex);
        const QString schema = tbl.targetTable.schema.trimmed().isEmpty()
                                   ? tbl.targetTable.database.trimmed()
                                   : tbl.targetTable.schema.trimmed();
        const QString qualTable = tableQualifiedName(target, tbl.targetTable);
        const auto plan = buildPreChangeRollbackPlan(
            target.driver, schema, QStringLiteral("DELETE FROM %1;").arg(qualTable));
        if (plan.supported && !plan.snapshotBackupSql.trimmed().isEmpty())
            bundle.preChangeBackupStatements.append(plan.snapshotBackupSql.trimmed());
    }

    // Rollback phase 1: re-INSERT deleted target rows (parents before children)
    for (const QString &fkKey : bundle.tableOrder) {
        const auto &e = entriesByKey.value(fkKey);
        if (e.deleteIdxs.isEmpty())
            continue;
        const auto &tbl = result.tables.at(e.tableIndex);
        bundle.rollbackStatements.append(
            generateDataSyncSql(target, tbl.targetTable, tbl.detail, e.deleteIdxs, true));
    }
    // Rollback phase 2: revert UPDATEs (parents before children)
    for (const QString &fkKey : bundle.tableOrder) {
        const auto &e = entriesByKey.value(fkKey);
        if (e.updateIdxs.isEmpty())
            continue;
        const auto &tbl = result.tables.at(e.tableIndex);
        bundle.rollbackStatements.append(
            generateDataSyncSql(target, tbl.targetTable, tbl.detail, e.updateIdxs, true));
    }
    // Rollback phase 3: DELETE newly inserted rows (children before parents)
    for (int i = int(bundle.tableOrder.size()) - 1; i >= 0; --i) {
        const auto &e = entriesByKey.value(bundle.tableOrder.at(i));
        if (e.insertIdxs.isEmpty())
            continue;
        const auto &tbl = result.tables.at(e.tableIndex);
        bundle.rollbackStatements.append(
            generateDataSyncSql(target, tbl.targetTable, tbl.detail, e.insertIdxs, true));
    }

    if (!bundle.forwardStatements.isEmpty()) {
        const QString boundedForward = formatBoundedStatements(bundle.forwardStatements, 2000);
        const auto eval = evaluateSqlPolicy(target.driver, target.environment, boundedForward,
                                            defaultEnterpriseSqlPolicyRuleSet());
        if (!eval.violations.isEmpty()) {
            appendUniqueWarning(bundle.warnings, eval.summary);
            const int limit = qMin(int(eval.violations.size()), 10);
            for (int i = 0; i < limit; ++i) {
                const auto &v = eval.violations.at(i);
                appendUniqueWarning(bundle.warnings,
                                    quesail::trText(QStringLiteral("策略预检 [%1]: %2"))
                                        .arg(v.ruleId, v.reason));
            }
        }
    }

    if (bundle.deleteCount > 0) {
        appendUniqueWarning(bundle.warnings,
                            quesail::trText(QStringLiteral("正向批量同步包含 %1 条 DELETE 语句，建议先执行变更前快照备份。"))
                                .arg(bundle.deleteCount));
    }

    QStringList scriptParts;
    scriptParts << QStringLiteral("-- ======================================================================");
    scriptParts << quesail::trText(QStringLiteral("-- Quesail 整库/整模式数据同步逆向回滚脚本"));
    scriptParts << quesail::trText(QStringLiteral("-- 涉及表数: %1 | 正向语句: %2 (INSERT %3 / UPDATE %4 / DELETE %5) | 回滚语句: %6 条"))
                       .arg(bundle.syncedTableCount)
                       .arg(bundle.forwardStatements.size())
                       .arg(bundle.insertCount)
                       .arg(bundle.updateCount)
                       .arg(bundle.deleteCount)
                       .arg(bundle.rollbackStatements.size());
    scriptParts << quesail::trText(QStringLiteral("-- 外键拓扑顺序（父->子）: %1"))
                       .arg(bundle.tableOrder.join(QStringLiteral(" -> ")));
    scriptParts << QStringLiteral("-- ======================================================================");

    if (!bundle.warnings.isEmpty()) {
        scriptParts << QStringLiteral("");
        scriptParts << quesail::trText(QStringLiteral("-- [风险提示]"));
        for (const QString &w : bundle.warnings)
            scriptParts << QStringLiteral("--   * %1").arg(w);
    }
    if (!bundle.preChangeBackupStatements.isEmpty()) {
        scriptParts << QStringLiteral("");
        scriptParts << quesail::trText(QStringLiteral("-- [阶段 1: 变更前整表快照备份 SQL]"));
        for (const QString &bk : bundle.preChangeBackupStatements)
            scriptParts << bk;
    }
    scriptParts << QStringLiteral("");
    scriptParts << quesail::trText(QStringLiteral("-- [阶段 2: 逆向回滚 DML（按外键安全顺序）]"));
    if (bundle.rollbackStatements.isEmpty()) {
        scriptParts << quesail::trText(QStringLiteral("-- (未生成可执行的逆向回滚 DML 语句)"));
    } else {
        for (const QString &stmt : bundle.rollbackStatements) {
            QString s = stmt.trimmed();
            if (!s.isEmpty()) {
                if (!s.endsWith(QLatin1Char(';')))
                    s.append(QLatin1Char(';'));
                scriptParts << s;
            }
        }
    }
    bundle.rollbackScript = scriptParts.join(QLatin1Char('\n'));
    return bundle;
}

QString formatSchemaDataCompareReportMarkdown(const SchemaDataCompareResult &result,
                                              const QString &sourceLabel,
                                              const QString &targetLabel,
                                              const SchemaDataSyncBundle *bundle) {
    QStringList md;
    md << QStringLiteral("# %1").arg(quesail::trText(QStringLiteral("整库/整模式数据比对报告")));
    md << QStringLiteral("");
    md << quesail::trText(QStringLiteral("- **源端**: %1")).arg(mdCell(sourceLabel.isEmpty() ? QStringLiteral("-") : sourceLabel));
    md << quesail::trText(QStringLiteral("- **目标端**: %1")).arg(mdCell(targetLabel.isEmpty() ? QStringLiteral("-") : targetLabel));
    md << quesail::trText(QStringLiteral("- **表汇总**: 共 %1 张表（一致 %2 · 有差异 %3 · 仅源端 %4 · 仅目标 %5 · 跳过 %6 · 出错 %7）"))
              .arg(result.tables.size())
              .arg(result.identicalTables)
              .arg(result.differentTables)
              .arg(result.onlyInSourceTables)
              .arg(result.onlyInTargetTables)
              .arg(result.skippedTables)
              .arg(result.errorTables);
    md << quesail::trText(QStringLiteral("- **行汇总**: 新增 %1 · 更新 %2 · 删除 %3 · 一致 %4"))
              .arg(result.totalOnlyInSourceRows)
              .arg(result.totalDifferentRows)
              .arg(result.totalOnlyInTargetRows)
              .arg(result.totalIdenticalRows);
    if (result.truncated || result.budgetExceeded)
        md << quesail::trText(QStringLiteral("- **提示**: 部分表数据或全局缓存达到上限，结果已截断。"));
    md << QStringLiteral("");

    if (!result.warnings.isEmpty()) {
        md << QStringLiteral("## %1").arg(quesail::trText(QStringLiteral("告警信息")));
        md << QStringLiteral("");
        for (const QString &w : result.warnings)
            md << QStringLiteral("- %1").arg(w);
        md << QStringLiteral("");
    }

    md << QStringLiteral("## %1").arg(quesail::trText(QStringLiteral("表级比对汇总")));
    md << QStringLiteral("");
    md << quesail::trText(QStringLiteral("| 表名 | 状态 | 源行数 | 目标行数 | 新增 | 更新 | 删除 | 一致 | 说明 |"));
    md << QStringLiteral("| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: | --- |");
    for (const auto &tbl : result.tables) {
        md << QStringLiteral("| %1 | %2 | %3 | %4 | %5 | %6 | %7 | %8 | %9 |")
                  .arg(mdCell(tbl.tableName),
                       statusLabelText(tbl.status))
                  .arg(tbl.sourceRowCount)
                  .arg(tbl.targetRowCount)
                  .arg(tbl.detail.onlyInSourceCount)
                  .arg(tbl.detail.differentCount)
                  .arg(tbl.detail.onlyInTargetCount)
                  .arg(tbl.detail.identicalCount)
                  .arg(mdCell(tbl.message));
    }

    if (bundle && !bundle->forwardStatements.isEmpty()) {
        md << QStringLiteral("");
        md << QStringLiteral("## %1").arg(quesail::trText(QStringLiteral("批量同步 SQL（%1 条）")).arg(bundle->forwardStatements.size()));
        md << QStringLiteral("");
        if (!bundle->tableOrder.isEmpty()) {
            md << quesail::trText(QStringLiteral("外键拓扑顺序（父->子）：`%1`"))
                      .arg(bundle->tableOrder.join(QStringLiteral(" -> ")));
            md << QStringLiteral("");
        }
        md << QStringLiteral("```sql");
        md << formatBoundedStatements(bundle->forwardStatements, 5000);
        md << QStringLiteral("```");
        if (!bundle->rollbackScript.trimmed().isEmpty()) {
            md << QStringLiteral("");
            md << QStringLiteral("## %1").arg(quesail::trText(QStringLiteral("逆向回滚 SQL（%1 条）")).arg(bundle->rollbackStatements.size()));
            md << QStringLiteral("");
            md << QStringLiteral("```sql");
            md << bundle->rollbackScript.trimmed();
            md << QStringLiteral("```");
        }
    }
    return md.join(QLatin1Char('\n')) + QLatin1Char('\n');
}

} // namespace quesail
