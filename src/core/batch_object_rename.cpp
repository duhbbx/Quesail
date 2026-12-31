// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/batch_object_rename.hpp"
#include "quesail/database_scope.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/i18n.hpp"
#include "quesail/object_management.hpp"
#include "quesail/source_design.hpp"
#include "quesail/table_actions.hpp"
#include "quesail/table_design.hpp"

#include <QHash>
#include <QRegularExpression>
#include <QSet>
#include <algorithm>
#include <exception>
#include <stdexcept>

namespace quesail {
namespace {

using K = DatabaseKind;

[[noreturn]] void fail(const QString &message) {
    throw std::runtime_error(message.toUtf8().constData());
}

bool isCaseInsensitiveRenameDialect(K driver) {
    return isMySqlFamily(driver) || driver == K::SQLite || driver == K::SQLServer ||
           driver == K::DuckDb || isH2Family(driver) || driver == K::HsqlDb;
}

bool preservesParentTableInObjectField(const QString &kind) {
    return kind == QLatin1String("index") || kind == QLatin1String("foreignKey") ||
           kind == QLatin1String("column") || kind == QLatin1String("constraint") ||
           kind == QLatin1String("checkConstraint") || kind == QLatin1String("primaryKey") ||
           kind == QLatin1String("uniqueConstraint");
}

bool usesRebuildSimulationForRename(K driver, const QString &kind) {
    if (isMySqlFamily(driver) && (isRoutineObject(kind) || kind == QLatin1String("trigger")))
        return true;
    if (driver == K::OceanBase && kind == QLatin1String("sequence"))
        return true;
    if (driver == K::SQLite && kind == QLatin1String("view"))
        return true;
    return false;
}

bool supportsAtomicMysqlTableSwap(K driver, const QString &kind) {
    return isMySqlFamily(driver) && kind == QLatin1String("table");
}

bool canDirectExecuteRenameStep(K driver, const BatchRenameStep &step) {
    if (step.isAtomicMysqlTableSwap)
        return true;
    const QString &kind = step.fromNode.kind;
    if (usesRebuildSimulationForRename(driver, kind) || driver == K::Db2 || step.sql.trimmed().isEmpty())
        return false;
    if (kind == QLatin1String("table")) {
        if (isMySqlFamily(driver) || usesOracleSql(driver))
            return true;
        if (usesPostgresCompatibleSql(driver) && driver != K::RisingWave && driver != K::Materialize)
            return true;
        static constexpr K kDirectRenameTableKinds[] = {
            K::Dameng, K::DuckDb, K::Firebird, K::YashanDb,
            K::Oscar, K::XuguDb, K::SunDb, K::GBase8a, K::GBase8s,
        };
        for (int i = 0; i < int(sizeof(kDirectRenameTableKinds) / sizeof(kDirectRenameTableKinds[0])); ++i) {
            if (kDirectRenameTableKinds[i] == driver)
                return true;
        }
        return false;
    }
    if (usesOracleSql(driver)) {
        return kind == QLatin1String("index") || kind == QLatin1String("trigger") ||
               kind == QLatin1String("constraint");
    }
    if (driver == K::Dameng || isMySqlFamily(driver)) {
        return kind == QLatin1String("view") || kind == QLatin1String("sequence") ||
               kind == QLatin1String("index") || kind == QLatin1String("trigger") ||
               kind == QLatin1String("foreignKey") || kind == QLatin1String("constraint") ||
               kind == QLatin1String("materializedView");
    }
    return false;
}

bool supportsTransactionalBatchRename(K driver, const QVector<BatchRenameStep> &steps) {
    for (const auto &step : steps) {
        if (step.isAtomicMysqlTableSwap)
            return false;
        const QString &kind = step.fromNode.kind;
        if (driver == K::SQLite && kind == QLatin1String("view"))
            return false;
        if (driver == K::SQLServer && kind == QLatin1String("view"))
            return false;
        if (driver == K::Db2 || usesRebuildSimulationForRename(driver, kind))
            return false;
    }
    if (usesNativePostgres(driver) && !isDistributedPostgres(driver))
        return true;
    if (driver == K::SQLite || driver == K::SQLServer)
        return true;
    return false;
}

CatalogNode renamedCatalogNode(const CatalogNode &node, const QString &newName, bool clearKey) {
    CatalogNode out = node;
    out.name = newName;
    if (!preservesParentTableInObjectField(node.kind))
        out.object = newName;
    if (clearKey)
        out.key.clear();
    return out;
}

QString sanitizeTempPrefix(const QString &name) {
    QString out;
    out.reserve(10);
    for (QChar ch : name) {
        if (out.size() >= 8)
            break;
        if (ch.isLetterOrNumber() && ch.unicode() < 128)
            out.append(ch.toLower());
        else if (ch == QLatin1Char('_'))
            out.append(ch);
    }
    if (out.isEmpty())
        out = QStringLiteral("obj");
    return out;
}

QString generateUniqueTempName(K driver,
                               const QString &baseName,
                               int index,
                               QSet<QString> &reservedKeys) {
    const QString prefix = sanitizeTempPrefix(baseName);
    for (int attempt = 0; attempt < 10000; ++attempt) {
        const QString candidate =
            QStringLiteral("qtmp_%1_%2_%3").arg(prefix).arg(index).arg(attempt).left(28);
        const QString key = normalizeRenameKey(driver, candidate);
        if (!reservedKeys.contains(key)) {
            reservedKeys.insert(key);
            return candidate;
        }
    }
    return QStringLiteral("qtmp_swap_%1").arg(index).left(28);
}

QString buildSingleRenameSql(const ConnectionProfile &profile,
                             const CatalogNode &node,
                             const QString &newName) {
    const auto scoped = scopeDatabase(profile, node);
    if (node.kind == QLatin1String("table") && profile.driver != K::Db2) {
        TableTask task;
        task.node = node;
        task.action = TableAction::Rename;
        task.targetName = newName;
        return tableTaskSql(scoped, task);
    }
    return catalogObjectChangeSql(scoped, node, CatalogObjectChange::Rename, newName);
}

QString qualifiedMysqlTable(const ConnectionProfile &profile, const CatalogNode &node, const QString &tableName) {
    CatalogNode target = node;
    target.object = tableName;
    target.name = tableName;
    return tableQualifiedName(profile, target);
}

QString buildAtomicMysqlRenameTableSql(const ConnectionProfile &profile,
                                       const QVector<QPair<CatalogNode, QString>> &moves) {
    QStringList clauses;
    clauses.reserve(moves.size());
    for (const auto &move : moves) {
        clauses.push_back(qualifiedMysqlTable(profile, move.first, move.first.object) +
                          QStringLiteral(" TO ") +
                          qualifiedMysqlTable(profile, move.first, move.second));
    }
    return QStringLiteral("RENAME TABLE ") + clauses.join(QStringLiteral(", "));
}

QString folderKindForTableList(const QString &kind) {
    return kind == QLatin1String("table") ? QStringLiteral("tables") : QString{};
}

QString sqlListStatement(const QString &sql) {
    const QString trimmed = sql.trimmed();
    if (trimmed.isEmpty() || trimmed.endsWith(QLatin1Char(';')))
        return trimmed;
    return trimmed + QLatin1Char(';');
}

QString buildPreviewSql(const QVector<BatchRenameStep> &steps) {
    QStringList blocks;
    blocks.reserve(steps.size());
    for (int i = 0; i < steps.size(); ++i) {
        const auto &step = steps[i];
        QString header;
        if (step.isAtomicMysqlTableSwap) {
            QStringList pairs;
            for (const auto &p : step.atomicPairs)
                pairs.push_back(p.first + QStringLiteral(" -> ") + p.second);
            header = quesail::trText(QStringLiteral("-- 步骤 %1：原子互换（%2）"))
                         .arg(i + 1)
                         .arg(pairs.join(QStringLiteral(", ")));
        } else if (step.isTempHop) {
            header = quesail::trText(QStringLiteral("-- 步骤 %1：临时名中转 %2 -> %3"))
                         .arg(i + 1)
                         .arg(step.fromName, step.toName);
        } else {
            header = quesail::trText(QStringLiteral("-- 步骤 %1：%2 -> %3"))
                         .arg(i + 1)
                         .arg(step.fromName, step.toName);
        }
        blocks.push_back(header + QLatin1Char('\n') + sqlListStatement(step.sql));
    }
    return blocks.join(QStringLiteral("\n\n"));
}

} // namespace

QString catalogNodeRenameDisplayName(const CatalogNode &node) {
    if (node.kind == QLatin1String("table"))
        return node.object.isEmpty() ? node.name : node.object;
    return node.name.isEmpty() ? node.object : node.name;
}

QString normalizeRenameKey(DatabaseKind driver, const QString &name) {
    const QString trimmed = name.trimmed();
    return isCaseInsensitiveRenameDialect(driver) ? trimmed.toLower() : trimmed;
}

bool supportsObjectBatchRename(DatabaseKind driver, const CatalogNode &node) {
    if (isSystemCatalogNode(driver, node))
        return false;
    if (node.kind == QLatin1String("table"))
        return supportsTableAction(driver, TableAction::Rename) || supportsObjectRename(driver, node);
    return supportsObjectRename(driver, node);
}

bool supportsTableDesignRename(DatabaseKind driver, const CatalogNode &node) {
    if (node.kind != QLatin1String("table") || isSystemCatalogNode(driver, node))
        return false;
    return supportsTableAction(driver, TableAction::Rename) || supportsObjectRename(driver, node);
}

QString tableDesignRenameSql(const ConnectionProfile &profile,
                             const CatalogNode &beforeNode,
                             const QString &newTableName) {
    const QString trimmed = newTableName.trimmed();
    if (trimmed.isEmpty() || trimmed.contains(QChar::Null))
        fail(quesail::trText(QStringLiteral("请输入有效的表名。")));
    if (!supportsTableDesignRename(profile.driver, beforeNode))
        fail(quesail::trText(QStringLiteral("当前数据库不支持在表设计中重命名表。")));
    return buildSingleRenameSql(profile, beforeNode, trimmed);
}

void verifyTableDesignRenameTargetAvailable(Database &db,
                                            const ConnectionProfile &profile,
                                            const CatalogNode &beforeNode,
                                            const CatalogNode &afterNode,
                                            const Cancellation &cancel) {
    const QString oldName = catalogNodeRenameDisplayName(beforeNode);
    const QString newName = catalogNodeRenameDisplayName(afterNode);
    if (oldName == newName)
        return;
    const QString oldKey = normalizeRenameKey(profile.driver, oldName);
    const QString newKey = normalizeRenameKey(profile.driver, newName);
    if (oldKey == newKey && isCaseInsensitiveRenameDialect(profile.driver))
        return;
    CatalogNode folder;
    folder.kind = folderKindForTableList(beforeNode.kind);
    folder.database = beforeNode.database;
    folder.schema = beforeNode.schema;
    if (folder.kind.isEmpty())
        return;
    const auto scoped = scopeDatabase(profile, beforeNode);
    const auto catalog = loadCatalog(db, scoped, folder, cancel);
    if (!catalog.error.isEmpty())
        return;
    for (const auto &entry : catalog.nodes) {
        if (entry.kind != QLatin1String("table"))
            continue;
        const QString entryName = catalogNodeRenameDisplayName(entry);
        const QString entryKey = normalizeRenameKey(profile.driver, entryName);
        if (entryKey == oldKey)
            continue;
        if (entryKey == newKey) {
            fail(quesail::trText(QStringLiteral("目标表名已存在：%1")).arg(newName));
        }
    }
}

BatchRenamePlan planBatchObjectRename(const ConnectionProfile &profile,
                                      const QVector<CatalogNode> &nodes,
                                      const QStringList &targetNames,
                                      const QStringList &existingSiblingNames) {
    BatchRenamePlan plan;
    const int count = nodes.size();
    plan.rows.resize(count);

    QSet<QString> selectedOldKeys;
    QSet<QString> reservedKeys;
    QHash<QString, int> oldKeyToIndex;
    for (int i = 0; i < count; ++i) {
        const QString oldName = catalogNodeRenameDisplayName(nodes[i]);
        const QString oldKey = normalizeRenameKey(profile.driver, oldName);
        selectedOldKeys.insert(oldKey);
        reservedKeys.insert(oldKey);
        oldKeyToIndex.insert(oldKey, i);
    }

    QSet<QString> externalSiblingKeys;
    for (const QString &sib : existingSiblingNames) {
        const QString key = normalizeRenameKey(profile.driver, sib);
        if (key.isEmpty())
            continue;
        reservedKeys.insert(key);
        if (!selectedOldKeys.contains(key))
            externalSiblingKeys.insert(key);
    }

    // 1. Validate individual targets and track normalized target counts.
    QHash<QString, QVector<int>> targetKeyToRows;
    for (int i = 0; i < count; ++i) {
        auto &row = plan.rows[i];
        row.index = i;
        row.oldName = catalogNodeRenameDisplayName(nodes[i]);
        row.newName = (i < targetNames.size() ? targetNames[i] : row.oldName).trimmed();
        const QString targetKey = normalizeRenameKey(profile.driver, row.newName);
        if (!targetKey.isEmpty()) {
            targetKeyToRows[targetKey].push_back(i);
            reservedKeys.insert(targetKey);
        }

        if (row.newName == row.oldName) {
            row.status = BatchRenameRowStatus::Unchanged;
            row.message = quesail::trText(QStringLiteral("未修改"));
            continue;
        }
        plan.hasChanges = true;
        if (!supportsObjectBatchRename(profile.driver, nodes[i])) {
            row.status = BatchRenameRowStatus::Invalid;
            row.message = quesail::trText(QStringLiteral("当前对象不支持重命名"));
            plan.hasBlockingErrors = true;
            plan.errors.push_back(quesail::trText(QStringLiteral("%1：不支持重命名")).arg(row.oldName));
            continue;
        }
        if (row.newName.isEmpty() || row.newName.contains(QChar::Null)) {
            row.status = BatchRenameRowStatus::Invalid;
            row.message = quesail::trText(QStringLiteral("新名称不能为空"));
            plan.hasBlockingErrors = true;
            plan.errors.push_back(quesail::trText(QStringLiteral("%1：新名称不能为空")).arg(row.oldName));
            continue;
        }
        if (row.oldName.compare(row.newName, Qt::CaseInsensitive) != 0 ||
            !isCaseInsensitiveRenameDialect(profile.driver)) {
            try {
                (void)buildSingleRenameSql(profile, nodes[i], row.newName);
            } catch (const std::exception &err) {
                row.status = BatchRenameRowStatus::Invalid;
                row.message = QString::fromUtf8(err.what());
                plan.hasBlockingErrors = true;
                plan.errors.push_back(
                    quesail::trText(QStringLiteral("%1：%2")).arg(row.oldName, row.message));
                continue;
            }
        }
        row.status = BatchRenameRowStatus::Ready;
        row.message = quesail::trText(QStringLiteral("就绪"));
    }

    // 2. Detect duplicate target names and collisions with external siblings.
    for (auto it = targetKeyToRows.cbegin(); it != targetKeyToRows.cend(); ++it) {
        if (it.value().size() < 2)
            continue;
        for (int idx : it.value()) {
            auto &row = plan.rows[idx];
            if (row.status == BatchRenameRowStatus::Unchanged)
                continue;
            row.status = BatchRenameRowStatus::Conflict;
            row.message = quesail::trText(QStringLiteral("目标名称重复"));
            plan.hasBlockingErrors = true;
            plan.errors.push_back(
                quesail::trText(QStringLiteral("%1 -> %2：目标名称与其他对象重复"))
                    .arg(row.oldName, row.newName));
        }
    }

    for (int i = 0; i < count; ++i) {
        auto &row = plan.rows[i];
        if (row.status == BatchRenameRowStatus::Unchanged ||
            row.status == BatchRenameRowStatus::Invalid ||
            row.status == BatchRenameRowStatus::Conflict) {
            continue;
        }
        const QString targetKey = normalizeRenameKey(profile.driver, row.newName);
        if (externalSiblingKeys.contains(targetKey)) {
            row.status = BatchRenameRowStatus::Conflict;
            row.message = quesail::trText(QStringLiteral("目标名称已被同目录其他对象占用"));
            plan.hasBlockingErrors = true;
            plan.errors.push_back(
                quesail::trText(QStringLiteral("%1 -> %2：目标名称已被其他对象占用"))
                    .arg(row.oldName, row.newName));
        }
    }

    if (!plan.hasChanges || plan.hasBlockingErrors)
        return plan;

    // 3. Build active dependency graph: u -> v means u wants v's current name.
    QVector<int> active;
    QHash<int, int> dep; // active index u -> active index v (or -1 if target is free)
    QHash<int, bool> activeSet;
    for (int i = 0; i < count; ++i) {
        if (plan.rows[i].status != BatchRenameRowStatus::Unchanged) {
            active.push_back(i);
            activeSet.insert(i, true);
        }
    }
    for (int u : active) {
        const QString targetKey = normalizeRenameKey(profile.driver, plan.rows[u].newName);
        const int v = oldKeyToIndex.value(targetKey, -1);
        if (v >= 0 && v != u && activeSet.contains(v)) {
            dep.insert(u, v);
        } else {
            dep.insert(u, -1);
        }
    }

    // Track whether any active row uses rebuild simulation.
    for (int u : active) {
        if (usesRebuildSimulationForRename(profile.driver, nodes[u].kind))
            plan.usesRebuildSimulation = true;
    }

    // 4. Emit case-only self-cycles on case-insensitive dialects via temp-name hop.
    QSet<int> emitted;
    for (int u : active) {
        const auto &row = plan.rows[u];
        if (isCaseInsensitiveRenameDialect(profile.driver) &&
            row.oldName != row.newName &&
            row.oldName.compare(row.newName, Qt::CaseInsensitive) == 0) {
            const QString tmp = generateUniqueTempName(profile.driver, row.oldName, u, reservedKeys);
            plan.rows[u].status = BatchRenameRowStatus::CycleTempHop;
            plan.rows[u].tempName = tmp;
            plan.rows[u].message =
                quesail::trText(QStringLiteral("仅大小写变化，将通过临时名 %1 中转")).arg(tmp);
            plan.hasCycles = true;

            BatchRenameStep s1;
            s1.fromNode = nodes[u];
            s1.fromName = row.oldName;
            s1.toName = tmp;
            s1.sql = buildSingleRenameSql(profile, nodes[u], tmp);
            s1.isTempHop = true;
            plan.steps.push_back(std::move(s1));

            BatchRenameStep s2;
            s2.fromNode = renamedCatalogNode(nodes[u], tmp, true);
            s2.fromName = tmp;
            s2.toName = row.newName;
            s2.sql = buildSingleRenameSql(profile, s2.fromNode, row.newName);
            s2.isTempHop = true;
            plan.steps.push_back(std::move(s2));

            emitted.insert(u);
        }
    }

    // 5. Peel acyclic chains (nodes whose target is free or already emitted) in reverse dep order.
    const int acyclicStart = int(plan.steps.size());
    bool progressed = true;
    while (progressed) {
        progressed = false;
        for (int u : active) {
            if (emitted.contains(u))
                continue;
            const int v = dep.value(u, -1);
            if (v >= 0 && !emitted.contains(v))
                continue;
            if (v >= 0) {
                plan.hasChainReordering = true;
                plan.rows[u].status = BatchRenameRowStatus::Reordered;
                plan.rows[u].message =
                    quesail::trText(QStringLiteral("存在名称占用，将自动按安全顺序执行"));
            }
            BatchRenameStep step;
            step.fromNode = nodes[u];
            step.fromName = plan.rows[u].oldName;
            step.toName = plan.rows[u].newName;
            step.sql = buildSingleRenameSql(profile, nodes[u], step.toName);
            plan.steps.push_back(std::move(step));
            emitted.insert(u);
            progressed = true;
        }
    }
    if (!nodes.isEmpty() && supportsAtomicMysqlTableSwap(profile.driver, nodes.front().kind)) {
        constexpr int kMysqlRenameBatchSize = 64;
        QVector<BatchRenameStep> coalesced;
        int pos = acyclicStart;
        const int end = int(plan.steps.size());
        while (pos < end) {
            const BatchRenameStep &first = plan.steps[pos];
            if (first.isTempHop || !supportsAtomicMysqlTableSwap(profile.driver, first.fromNode.kind)) {
                coalesced.push_back(first);
                ++pos;
                continue;
            }
            int chunkEnd = pos + 1;
            while (chunkEnd < end && chunkEnd - pos < kMysqlRenameBatchSize) {
                const BatchRenameStep &cand = plan.steps[chunkEnd];
                if (cand.isTempHop || !supportsAtomicMysqlTableSwap(profile.driver, cand.fromNode.kind) ||
                    cand.fromNode.database != first.fromNode.database) {
                    break;
                }
                ++chunkEnd;
            }
            if (chunkEnd - pos >= 2) {
                QVector<QPair<CatalogNode, QString>> moves;
                moves.reserve(chunkEnd - pos);
                BatchRenameStep merged;
                merged.fromNode = first.fromNode;
                merged.fromName = first.fromName;
                merged.toName = plan.steps[chunkEnd - 1].toName;
                merged.isAtomicMysqlTableSwap = true;
                for (int k = pos; k < chunkEnd; ++k) {
                    const BatchRenameStep &s = plan.steps[k];
                    moves.push_back({s.fromNode, s.toName});
                    merged.atomicPairs.push_back({s.fromName, s.toName});
                }
                merged.sql = buildAtomicMysqlRenameTableSql(scopeDatabase(profile, first.fromNode), moves);
                coalesced.push_back(std::move(merged));
            } else {
                coalesced.push_back(first);
            }
            pos = chunkEnd;
        }
        plan.steps.resize(acyclicStart);
        for (auto &step : coalesced)
            plan.steps.push_back(std::move(step));
    }

    // 6. Remaining nodes form one or more cycles (each node has out-degree 1 into remaining nodes).
    for (int start : active) {
        if (emitted.contains(start))
            continue;
        QVector<int> cycle;
        QSet<int> visited;
        int cur = start;
        while (!emitted.contains(cur) && !visited.contains(cur)) {
            visited.insert(cur);
            cycle.push_back(cur);
            const int next = dep.value(cur, -1);
            if (next < 0)
                break;
            cur = next;
        }
        if (cycle.isEmpty())
            continue;

        // Trim any non-cycle lead-in tail if somehow reached.
        const int cycleStartPos = cycle.indexOf(cur);
        if (cycleStartPos > 0)
            cycle = cycle.mid(cycleStartPos);

        const int anchor = cycle.front();
        const QString tmp = generateUniqueTempName(profile.driver, plan.rows[anchor].oldName, anchor, reservedKeys);
        plan.hasCycles = true;

        if (supportsAtomicMysqlTableSwap(profile.driver, nodes[anchor].kind) && cycle.size() >= 2) {
            plan.usesAtomicMysqlSwap = true;
            QVector<QPair<CatalogNode, QString>> moves;
            moves.push_back({nodes[anchor], tmp});
            // Move predecessors in reverse dependency order so each target was just freed.
            for (int i = cycle.size() - 1; i >= 1; --i) {
                const int idx = cycle[i];
                moves.push_back({nodes[idx], plan.rows[idx].newName});
            }
            CatalogNode tmpNode = renamedCatalogNode(nodes[anchor], tmp, true);
            moves.push_back({tmpNode, plan.rows[anchor].newName});

            BatchRenameStep step;
            step.fromNode = nodes[anchor];
            step.fromName = plan.rows[anchor].oldName;
            step.toName = plan.rows[anchor].newName;
            step.isAtomicMysqlTableSwap = true;
            for (int idx : cycle) {
                step.atomicPairs.push_back({plan.rows[idx].oldName, plan.rows[idx].newName});
                plan.rows[idx].status = BatchRenameRowStatus::AtomicSwap;
                plan.rows[idx].tempName = tmp;
                plan.rows[idx].message =
                    quesail::trText(QStringLiteral("检测到名称互换/循环，将使用原子 RENAME TABLE 一次完成"));
            }
            step.sql = buildAtomicMysqlRenameTableSql(scopeDatabase(profile, nodes[anchor]), moves);
            plan.steps.push_back(std::move(step));
        } else {
            for (int idx : cycle) {
                plan.rows[idx].status = BatchRenameRowStatus::CycleTempHop;
                plan.rows[idx].tempName = tmp;
                plan.rows[idx].message =
                    quesail::trText(QStringLiteral("检测到循环/互换，将通过临时名 %1 中转")).arg(tmp);
            }
            // Step 1: anchor -> tmp
            BatchRenameStep sOut;
            sOut.fromNode = nodes[anchor];
            sOut.fromName = plan.rows[anchor].oldName;
            sOut.toName = tmp;
            sOut.sql = buildSingleRenameSql(profile, nodes[anchor], tmp);
            sOut.isTempHop = true;
            plan.steps.push_back(std::move(sOut));

            // Steps 2..k: move predecessors in reverse dependency order (each target was just freed).
            for (int i = cycle.size() - 1; i >= 1; --i) {
                const int idx = cycle[i];
                BatchRenameStep sMid;
                sMid.fromNode = nodes[idx];
                sMid.fromName = plan.rows[idx].oldName;
                sMid.toName = plan.rows[idx].newName;
                sMid.sql = buildSingleRenameSql(profile, nodes[idx], sMid.toName);
                plan.steps.push_back(std::move(sMid));
            }

            // Step k+1: tmp -> anchor.new
            BatchRenameStep sIn;
            sIn.fromNode = renamedCatalogNode(nodes[anchor], tmp, true);
            sIn.fromName = tmp;
            sIn.toName = plan.rows[anchor].newName;
            sIn.sql = buildSingleRenameSql(profile, sIn.fromNode, sIn.toName);
            sIn.isTempHop = true;
            plan.steps.push_back(std::move(sIn));
        }

        for (int idx : cycle)
            emitted.insert(idx);
    }

    // 7. Build summary warnings and preview SQL.
    if (plan.hasChainReordering) {
        plan.warnings.push_back(
            quesail::trText(QStringLiteral("检测到链式名称占用，已自动按逆依赖顺序安排执行。")));
    }
    if (plan.usesAtomicMysqlSwap) {
        plan.warnings.push_back(
            quesail::trText(QStringLiteral("检测到名称互换/循环，MySQL 表将合并为单条原子 RENAME TABLE 语句执行。")));
    } else if (plan.hasCycles) {
        plan.warnings.push_back(
            quesail::trText(QStringLiteral("检测到名称互换/循环，将自动通过唯一临时名中转执行。")));
    }
    if (plan.usesRebuildSimulation) {
        plan.warnings.push_back(
            quesail::trText(QStringLiteral("所选对象无原生 RENAME 语法，将通过按新名重建、校验并删除旧对象的方式完成。")));
    }
    plan.warnings.push_back(
        quesail::trText(QStringLiteral("视图、触发器或存储过程源码中硬编码的旧对象引用不会自动改写。")));
    plan.previewSql = buildPreviewSql(plan.steps);
    return plan;
}

BatchRenameResult executeBatchObjectRenameImpl(Database *injectedDb,
                                               const ConnectionProfile &profile,
                                               const BatchRenamePlan &plan,
                                               const Cancellation &cancel,
                                               const TaskProgressCallback &progress) {
    BatchRenameResult result;
    if (plan.hasBlockingErrors) {
        result.error = plan.errors.join(QLatin1Char('\n'));
        result.failed = 1;
        return result;
    }
    if (plan.steps.isEmpty())
        return result;

    const int totalSteps = plan.steps.size();
    const bool useTransaction = supportsTransactionalBatchRename(profile.driver, plan.steps);

    // Map active temp name -> original name in case an error strands a temp object.
    QHash<QString, QString> activeTemps;
    auto recordTempStep = [&](const BatchRenameStep &step) {
        if (!step.isTempHop)
            return;
        if (activeTemps.contains(step.fromName))
            activeTemps.remove(step.fromName);
        else
            activeTemps.insert(step.toName, step.fromName);
    };
    auto collectDanglingTemps = [&]() {
        for (auto it = activeTemps.cbegin(); it != activeTemps.cend(); ++it) {
            result.danglingTempNotices.push_back(
                quesail::trText(QStringLiteral("原对象 %1 当前暂存为临时名 %2，请刷新目录后手动恢复或重命名。"))
                    .arg(it.value(), it.key()));
        }
    };

    if (useTransaction) {
        try {
            std::unique_ptr<Database> ownedDb;
            Database *db = injectedDb;
            if (!db) {
                auto target = scopeDatabase(profile, plan.steps.front().fromNode);
                target.advanced.initialSql.clear();
                ownedDb = connectDatabase(target);
                db = ownedDb.get();
            }
            const QString beginSql = profile.driver == K::SQLServer
                                         ? QStringLiteral("BEGIN TRANSACTION")
                                         : (profile.driver == K::SQLite
                                                ? QStringLiteral("BEGIN IMMEDIATE")
                                                : QStringLiteral("BEGIN"));
            const auto beginRes = db->execute(beginSql, {}, cancel);
            if (beginRes.cancelled) {
                result.cancelled = true;
                return result;
            }
            if (!beginRes.error.isEmpty())
                fail(beginRes.error);

            for (int i = 0; i < totalSteps; ++i) {
                if (cancel && cancel->load()) {
                    db->execute(QStringLiteral("ROLLBACK"), {}, cancellation());
                    result.cancelled = true;
                    result.rolledBack = true;
                    return result;
                }
                const auto &step = plan.steps[i];
                if (progress) {
                    progress({i, totalSteps, TaskUnit::Items,
                              quesail::trText(QStringLiteral("正在重命名 %1 -> %2"))
                                  .arg(step.fromName, step.toName)});
                }
                const auto exec = db->execute(step.sql, {}, cancel);
                if (exec.cancelled || !exec.error.isEmpty()) {
                    db->execute(QStringLiteral("ROLLBACK"), {}, cancellation());
                    result.rolledBack = true;
                    result.cancelled = exec.cancelled;
                    result.failed = exec.cancelled ? 0 : 1;
                    result.error = exec.cancelled ? QString{}
                                                  : quesail::trText(QStringLiteral("%1 -> %2 失败：%3"))
                                                        .arg(step.fromName, step.toName, exec.error);
                    return result;
                }
                ++result.succeeded;
            }
            const auto commitRes = db->execute(QStringLiteral("COMMIT"), {}, cancel);
            if (!commitRes.error.isEmpty()) {
                db->execute(QStringLiteral("ROLLBACK"), {}, cancellation());
                result.rolledBack = true;
                result.failed = 1;
                result.error = commitRes.error;
                return result;
            }
            if (progress)
                progress({totalSteps, totalSteps, TaskUnit::Items, quesail::trText(QStringLiteral("批量重命名完成"))});
        } catch (const std::exception &err) {
            result.failed = 1;
            result.error = QString::fromUtf8(err.what());
            return result;
        }
    } else {
        std::unique_ptr<Database> ownedDb;
        QString sharedDbKey;
        for (int i = 0; i < totalSteps; ++i) {
            if (cancel && cancel->load()) {
                result.cancelled = true;
                collectDanglingTemps();
                return result;
            }
            const auto &step = plan.steps[i];
            if (progress) {
                progress({i, totalSteps, TaskUnit::Items,
                          step.isAtomicMysqlTableSwap
                              ? quesail::trText(QStringLiteral("正在执行原子互换"))
                              : quesail::trText(QStringLiteral("正在重命名 %1 -> %2"))
                                    .arg(step.fromName, step.toName)});
            }
            if (canDirectExecuteRenameStep(profile.driver, step)) {
                try {
                    Database *activeDb = injectedDb;
                    if (!activeDb) {
                        auto target = scopeDatabase(profile, step.fromNode);
                        target.advanced.initialSql.clear();
                        const QString key = target.database + QLatin1Char('|') + step.fromNode.schema;
                        if (!ownedDb || !ownedDb->healthy() || sharedDbKey != key) {
                            ownedDb = connectDatabase(target);
                            sharedDbKey = key;
                        }
                        activeDb = ownedDb.get();
                    }
                    const auto exec = activeDb->execute(step.sql, {}, cancel);
                    if (exec.cancelled) {
                        result.cancelled = true;
                        collectDanglingTemps();
                        return result;
                    }
                    if (!exec.error.isEmpty()) {
                        result.failed = 1;
                        result.error = step.isAtomicMysqlTableSwap
                            ? exec.error
                            : quesail::trText(QStringLiteral("%1 -> %2 失败：%3"))
                                  .arg(step.fromName, step.toName, exec.error);
                        collectDanglingTemps();
                        return result;
                    }
                    if (!step.isAtomicMysqlTableSwap)
                        recordTempStep(step);
                    ++result.succeeded;
                } catch (const std::exception &err) {
                    result.failed = 1;
                    result.error = step.isAtomicMysqlTableSwap
                        ? QString::fromUtf8(err.what())
                        : quesail::trText(QStringLiteral("%1 -> %2 失败：%3"))
                              .arg(step.fromName, step.toName, QString::fromUtf8(err.what()));
                    collectDanglingTemps();
                    return result;
                }
            } else if (step.fromNode.kind == QLatin1String("table") && profile.driver != K::Db2) {
                TableTask task;
                task.node = step.fromNode;
                task.action = TableAction::Rename;
                task.targetName = step.toName;
                const auto res = runTableTask(scopeDatabase(profile, step.fromNode), task, cancel);
                if (res.cancelled) {
                    result.cancelled = true;
                    collectDanglingTemps();
                    return result;
                }
                if (!res.error.isEmpty()) {
                    result.failed = 1;
                    result.error = quesail::trText(QStringLiteral("%1 -> %2 失败：%3"))
                                       .arg(step.fromName, step.toName, res.error);
                    collectDanglingTemps();
                    return result;
                }
                recordTempStep(step);
                ++result.succeeded;
            } else {
                const auto res = changeCatalogObject(
                    scopeDatabase(profile, step.fromNode), step.fromNode,
                    CatalogObjectChange::Rename, cancel, step.toName);
                if (res.cancelled) {
                    result.cancelled = true;
                    collectDanglingTemps();
                    return result;
                }
                if (!res.error.isEmpty()) {
                    result.failed = 1;
                    result.error = quesail::trText(QStringLiteral("%1 -> %2 失败：%3"))
                                       .arg(step.fromName, step.toName, res.error);
                    collectDanglingTemps();
                    return result;
                }
                recordTempStep(step);
                ++result.succeeded;
            }
        }
        if (progress)
            progress({totalSteps, totalSteps, TaskUnit::Items, quesail::trText(QStringLiteral("批量重命名完成"))});
    }

    // Collect logical (oldNode, finalName) pairs for UI refresh & tab updates.
    QHash<QString, QString> finalNameByOldKey;
    for (const auto &row : plan.rows) {
        if (row.status != BatchRenameRowStatus::Unchanged)
            finalNameByOldKey.insert(normalizeRenameKey(profile.driver, row.oldName), row.newName);
    }
    QSet<QString> seen;
    for (const auto &step : plan.steps) {
        if (step.isAtomicMysqlTableSwap) {
            for (const auto &pair : step.atomicPairs) {
                CatalogNode n = step.fromNode;
                n.name = pair.first;
                if (!preservesParentTableInObjectField(n.kind))
                    n.object = pair.first;
                result.appliedRenames.push_back({n, pair.second});
            }
            continue;
        }
        const QString key = normalizeRenameKey(profile.driver, step.fromName);
        if (finalNameByOldKey.contains(key) && !seen.contains(key)) {
            seen.insert(key);
            result.appliedRenames.push_back({step.fromNode, finalNameByOldKey.value(key)});
        }
    }
    return result;
}

BatchRenameResult executeBatchObjectRename(Database &db,
                                           const ConnectionProfile &profile,
                                           const BatchRenamePlan &plan,
                                           const Cancellation &cancel,
                                           const TaskProgressCallback &progress) {
    return executeBatchObjectRenameImpl(&db, profile, plan, cancel, progress);
}

BatchRenameResult executeBatchObjectRename(const ConnectionProfile &profile,
                                           const BatchRenamePlan &plan,
                                           const Cancellation &cancel,
                                           const TaskProgressCallback &progress) {
    return executeBatchObjectRenameImpl(nullptr, profile, plan, cancel, progress);
}

} // namespace quesail
