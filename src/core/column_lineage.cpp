#include "quesail/column_lineage.hpp"
#include "quesail/i18n.hpp"

#include "quesail/database_sql.hpp"
#include "quesail/sql.hpp"
#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/optimizer/optimizer.hpp"
#include "quesail/sql/optimizer/rel_metadata.hpp"
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QSet>
#include <algorithm>
#include <cmath>
#include <utility>

namespace quesail {
namespace {

constexpr int kMaxSqlBytes = 4 * 1024 * 1024;
constexpr int kMaxPlanJsonBytes = 4 * 1024 * 1024;
constexpr int kMaxPlanNodes = 10000;
constexpr int kMaxPlanDepth = 128;
constexpr int kMaxLineageNodes = 2000;
constexpr int kMaxLineageDepth = 64;

QString joinStdNames(const std::vector<std::string> &parts) {
    QStringList list;
    list.reserve(int(parts.size()));
    for (const auto &p : parts)
        list.append(QString::fromStdString(p));
    return list.join(QLatin1Char('.'));
}

QStringList toQStringList(const std::vector<std::string> &items) {
    QStringList list;
    list.reserve(int(items.size()));
    for (const auto &s : items)
        list.append(QString::fromStdString(s));
    return list;
}

QString folded(const QString &s) { return s.trimmed().toCaseFolded(); }

// ---------------------------------------------------------------------------
// Column Lineage Analyzer (Compiler IR + Lexical Fallback)
// ---------------------------------------------------------------------------

struct ResolvedDep {
    QString fromNodeId;
    QString transform;
};

struct ResolvedProjection {
    QString columnName;
    bool isWildcard = false;
    QVector<ResolvedDep> deps;
};

struct OutputSlot {
    QString nodeId;
    QString columnName;
    bool isWildcard = false;
};

struct CteScopeEntry {
    QString name;
    sql::compiler::QueryId queryId = 0;
    QVector<OutputSlot> outputs;
};

using CteScopeMap = QHash<QString, CteScopeEntry>;

struct TableBindingInfo {
    bool isSubqueryOrCte = false;
    QString fullName;
    QString shortName;
    QString alias;
    QVector<OutputSlot> derivedOutputs;
};

class LineageBuilder {
public:
    explicit LineageBuilder(const sql::compiler::ModelProgram &program) : program_(program) {}

    ColumnLineageGraph build() {
        int processedRoots = 0;
        for (const auto rootId : program_.roots) {
            if (++processedRoots > 32) {
                addWarning(QStringLiteral("脚本语句超过 32 条，仅分析前 32 条语句的字段血缘。"));
                break;
            }
            analyzeRoot(rootId);
        }
        if (processedRoots == 1)
            enrichWithRelMetadata();
        assignLayers();
        return std::move(graph_);
    }

private:
    const sql::compiler::ModelProgram &program_;
    ColumnLineageGraph graph_;
    QHash<QString, int> nodeIndexById_;
    QSet<QString> edgeKeys_;
    QSet<QString> warningKeys_;
    int syntheticCounter_ = 0;

    void addWarning(const QString &msg) {
        if (msg.isEmpty() || warningKeys_.contains(msg))
            return;
        warningKeys_.insert(msg);
        graph_.warnings.append(msg);
    }

    QString kindKey(LineageNodeKind kind) const {
        switch (kind) {
        case LineageNodeKind::SourceTable: return QStringLiteral("src");
        case LineageNodeKind::Cte: return QStringLiteral("cte");
        case LineageNodeKind::Subquery: return QStringLiteral("sub");
        case LineageNodeKind::Output: return QStringLiteral("out");
        case LineageNodeKind::TargetTable: return QStringLiteral("tgt");
        case LineageNodeKind::Unknown: return QStringLiteral("unk");
        }
        return QStringLiteral("node");
    }

    QString ensureNode(LineageNodeKind kind, const QString &scope, const QString &col,
                       const QString &uniqueScopeTag = {}) {
        const QString cleanScope = scope.isEmpty() ? QStringLiteral("unknown") : scope;
        const QString cleanCol = col.isEmpty() ? QStringLiteral("expr") : col;
        const QString scopeKey = uniqueScopeTag.isEmpty() ? folded(cleanScope) : uniqueScopeTag;
        const QString id = kindKey(kind) + QLatin1Char(':') + scopeKey + QLatin1Char('.') + folded(cleanCol);
        if (nodeIndexById_.contains(id))
            return id;
        if (graph_.nodes.size() >= kMaxLineageNodes) {
            addWarning(quesail::trText(QStringLiteral("血缘节点数量达到上限（%1），部分字段未展开。")).arg(kMaxLineageNodes));
            return {};
        }
        ColumnLineageNode node;
        node.id = id;
        node.kind = kind;
        node.tableOrScope = cleanScope;
        node.columnName = cleanCol;
        node.layer = 0;
        nodeIndexById_.insert(id, graph_.nodes.size());
        graph_.nodes.append(std::move(node));
        return id;
    }

    void addEdge(const QString &fromId, const QString &toId, const QString &transform) {
        if (fromId.isEmpty() || toId.isEmpty() || fromId == toId)
            return;
        const QString cleanTransform = transform.isEmpty() ? QStringLiteral("direct") : transform;
        const QString key = fromId + QStringLiteral("->") + toId + QLatin1Char('|') + cleanTransform;
        if (edgeKeys_.contains(key))
            return;
        edgeKeys_.insert(key);
        graph_.edges.append({fromId, toId, cleanTransform});
    }

    const sql::compiler::ModelStatement *findQuery(sql::compiler::QueryId id) const {
        if (id == 0 || id > program_.queries.size())
            return nullptr;
        return &program_.queries[id - 1];
    }

    void analyzeRoot(sql::compiler::QueryId rootId) {
        const auto *q = findQuery(rootId);
        if (!q)
            return;

        using SK = sql::compiler::StatementKind;
        using OK = sql::compiler::ObjectKind;

        CteScopeMap rootCtes;
        materializeCtes(*q, rootCtes, 0);

        if ((q->kind == SK::Create || q->kind == SK::Alter) && q->ddl &&
            (q->ddl->object == OK::View || q->ddl->object == OK::MaterializedView) && q->source != 0) {
            const QString viewName = q->ddl->name.empty()
                ? QStringLiteral("view")
                : joinStdNames(q->ddl->name);
            const QStringList explicitCols = toQStringList(q->ddl->columns);
            materializeQuery(q->source, LineageNodeKind::TargetTable, viewName, explicitCols, rootCtes, 0,
                             QStringLiteral("tgt:") + folded(viewName));
            return;
        }

        if (q->kind == SK::Insert) {
            const QString targetName = (q->target && !q->target->name.empty())
                ? joinStdNames(q->target->name)
                : QStringLiteral("target");
            if (q->source != 0) {
                const QStringList explicitCols = toQStringList(q->columns);
                materializeQuery(q->source, LineageNodeKind::TargetTable, targetName, explicitCols, rootCtes, 0,
                                 QStringLiteral("tgt:") + folded(targetName));
            } else {
                addWarning(quesail::trText(QStringLiteral("INSERT INTO %1 未使用 SELECT 来源，无上游表字段血缘。"))
                               .arg(targetName));
            }
            return;
        }

        if (q->kind == SK::Select || q->setOperation || !q->projections.empty() || !q->tables.empty()) {
            const QString tag = QStringLiteral("out:%1").arg(++syntheticCounter_);
            materializeQuery(rootId, LineageNodeKind::Output, QStringLiteral("output"), {}, rootCtes, 0, tag);
            return;
        }

        addWarning(QStringLiteral("该 SQL 语句类型不包含 SELECT / VIEW / INSERT-SELECT 字段映射。"));
    }

    void materializeCtes(const sql::compiler::ModelStatement &q, CteScopeMap &scopeCtes, int depth) {
        for (const auto &cte : q.ctes) {
            const QString cteName = QString::fromStdString(cte.name);
            const QStringList explicitCols = toQStringList(cte.columns);
            const QString uniqueTag = QStringLiteral("cte:%1#%2").arg(folded(cteName)).arg(cte.query);
            auto outputs = materializeQuery(cte.query, LineageNodeKind::Cte, cteName, explicitCols,
                                            scopeCtes, depth + 1, uniqueTag);
            scopeCtes.insert(folded(cteName), CteScopeEntry{cteName, cte.query, outputs});
        }
    }

    QVector<OutputSlot> materializeQuery(sql::compiler::QueryId qid,
                                         LineageNodeKind outKind,
                                         const QString &outScope,
                                         const QStringList &explicitCols,
                                         const CteScopeMap &outerCtes,
                                         int depth,
                                         const QString &uniqueScopeTag) {
        QVector<OutputSlot> result;
        if (depth > kMaxLineageDepth) {
            addWarning(quesail::trText(QStringLiteral("查询嵌套深度超过限制（%1）。")).arg(kMaxLineageDepth));
            return result;
        }
        const auto projs = resolveQueryProjections(qid, outerCtes, depth);
        if (projs.isEmpty())
            return result;

        // If explicit column names are specified (e.g. INSERT INTO t(c1, c2) or VIEW v(c1, c2) or CTE(c1, c2))
        if (!explicitCols.isEmpty()) {
            const int count = explicitCols.size();
            const bool singleWildcard = projs.size() == 1 && projs.first().isWildcard;
            for (int i = 0; i < count; ++i) {
                const QString colName = explicitCols[i];
                const QString nodeId = ensureNode(outKind, outScope, colName, uniqueScopeTag);
                result.append({nodeId, colName, false});
                if (i < projs.size()) {
                    for (const auto &dep : projs[i].deps)
                        addEdge(dep.fromNodeId, nodeId, dep.transform);
                } else if (singleWildcard) {
                    for (const auto &dep : projs.first().deps)
                        addEdge(dep.fromNodeId, nodeId, dep.transform);
                } else {
                    const QString unk = ensureNode(LineageNodeKind::Unknown, QStringLiteral("unknown"), colName);
                    addEdge(unk, nodeId, QStringLiteral("unmapped"));
                    addWarning(quesail::trText(QStringLiteral("目标列 '%1.%2' 缺少对应的查询投影列。")).arg(outScope, colName));
                }
            }
            if (projs.size() > count && !singleWildcard) {
                addWarning(quesail::trText(QStringLiteral("查询输出列数（%1）多于目标指定列数（%2）。"))
                               .arg(projs.size())
                               .arg(count));
            }
            return result;
        }

        for (const auto &proj : projs) {
            const LineageNodeKind targetKind =
                (proj.isWildcard && outKind != LineageNodeKind::Output && outKind != LineageNodeKind::TargetTable)
                    ? LineageNodeKind::Unknown
                    : outKind;
            const QString nodeId = ensureNode(targetKind, outScope, proj.columnName, uniqueScopeTag);
            result.append({nodeId, proj.columnName, proj.isWildcard});
            for (const auto &dep : proj.deps)
                addEdge(dep.fromNodeId, nodeId, dep.transform);
        }
        return result;
    }

    QVector<ResolvedProjection> resolveQueryProjections(sql::compiler::QueryId qid,
                                                        const CteScopeMap &outerCtes,
                                                        int depth) {
        QVector<ResolvedProjection> result;
        if (depth > kMaxLineageDepth)
            return result;
        const auto *q = findQuery(qid);
        if (!q)
            return result;

        CteScopeMap localCtes = outerCtes;
        materializeCtes(*q, localCtes, depth);

        if (q->setOperation) {
            const auto &op = *q->setOperation;
            const QString opName = op.kind == sql::compiler::SetKind::Union
                ? QStringLiteral("UNION")
                : op.kind == sql::compiler::SetKind::Intersect ? QStringLiteral("INTERSECT")
                                                               : QStringLiteral("EXCEPT");
            const auto left = resolveQueryProjections(op.left, localCtes, depth + 1);
            const auto right = resolveQueryProjections(op.right, localCtes, depth + 1);
            const int n = std::max(left.size(), right.size());
            result.reserve(n);
            for (int i = 0; i < n; ++i) {
                ResolvedProjection merged;
                if (i < left.size()) {
                    merged.columnName = left[i].columnName;
                    merged.isWildcard = left[i].isWildcard;
                    for (const auto &d : left[i].deps) {
                        const QString t = (d.transform == QLatin1String("direct"))
                            ? opName
                            : QStringLiteral("%1 (%2)").arg(opName, d.transform);
                        merged.deps.append({d.fromNodeId, t});
                    }
                }
                if (i < right.size()) {
                    if (merged.columnName.isEmpty())
                        merged.columnName = right[i].columnName;
                    merged.isWildcard = merged.isWildcard && right[i].isWildcard;
                    for (const auto &d : right[i].deps) {
                        const QString t = (d.transform == QLatin1String("direct"))
                            ? opName
                            : QStringLiteral("%1 (%2)").arg(opName, d.transform);
                        merged.deps.append({d.fromNodeId, t});
                    }
                }
                if (merged.columnName.isEmpty())
                    merged.columnName = QStringLiteral("col_%1").arg(i + 1);
                result.append(std::move(merged));
            }
            return result;
        }

        // Build table bindings for FROM / JOIN sources
        QVector<TableBindingInfo> tableInfos;
        tableInfos.reserve(int(q->tables.size()));
        for (std::size_t ti = 0; ti < q->tables.size(); ++ti) {
            const auto &t = q->tables[ti];
            TableBindingInfo info;
            info.alias = QString::fromStdString(t.alias);
            if (!t.name.empty()) {
                info.fullName = joinStdNames(t.name);
                info.shortName = QString::fromStdString(t.name.back());
            }

            if (t.pseudo) {
                info.isSubqueryOrCte = true;
                tableInfos.append(std::move(info));
                continue;
            }

            // Check if this table refers to a CTE in scope (by name or lowered queryId)
            const QString lookupKey = !info.fullName.isEmpty() ? folded(info.fullName) : QString();
            const CteScopeEntry *matchedCte = nullptr;
            if (!lookupKey.isEmpty() && localCtes.contains(lookupKey)) {
                matchedCte = &localCtes[lookupKey];
            } else if (t.query != 0) {
                for (auto it = localCtes.cbegin(); it != localCtes.cend(); ++it) {
                    if (it.value().queryId == t.query) {
                        matchedCte = &it.value();
                        break;
                    }
                }
            }
            if (matchedCte) {
                info.isSubqueryOrCte = true;
                if (info.fullName.isEmpty())
                    info.fullName = matchedCte->name;
                info.derivedOutputs = matchedCte->outputs;
                if (!t.columnAliases.empty()) {
                    const QStringList colAliases = toQStringList(t.columnAliases);
                    for (int ci = 0; ci < info.derivedOutputs.size() && ci < colAliases.size(); ++ci)
                        info.derivedOutputs[ci].columnName = colAliases[ci];
                }
            } else if (t.query != 0) {
                // Inline derived subquery
                info.isSubqueryOrCte = true;
                const QString subScope = !info.alias.isEmpty()
                    ? info.alias
                    : QStringLiteral("subquery_%1").arg(t.query);
                const QString uniqueTag = QStringLiteral("sub:%1#%2").arg(folded(subScope)).arg(t.query);
                info.derivedOutputs = materializeQuery(t.query, LineageNodeKind::Subquery, subScope,
                                                       toQStringList(t.columnAliases), localCtes, depth + 1,
                                                       uniqueTag);
            }
            tableInfos.append(std::move(info));
        }

        // Resolve each SELECT projection
        for (int pi = 0; pi < int(q->projections.size()); ++pi) {
            const auto &proj = q->projections[pi];
            if (proj.expression == 0 || proj.expression >= q->expressions.size())
                continue;
            const auto &expr = q->expressions[proj.expression];

            if (expr.kind == sql::compiler::ExprKind::Star) {
                expandStarProjection(expr, tableInfos, result);
                continue;
            }

            ResolvedProjection resolved;
            resolved.columnName = deriveProjectionName(*q, proj, expr, pi);
            const bool isPlainName = expr.kind == sql::compiler::ExprKind::Name;
            const QString topTransform = deriveTopTransform(*q, proj, expr, resolved.columnName);

            QVector<QString> depNodes;
            QSet<QString> seenDeps;
            collectExprDeps(*q, expr, tableInfos, localCtes, depth, /*inAggregate=*/false,
                            depNodes, seenDeps);

            if (depNodes.isEmpty()) {
                // Constant literal or unresolvable call without column arguments
                if (isLiteralOrConstant(expr)) {
                    // Constant column (no upstream table column dependency)
                } else if (isAggregateStarCall(*q, expr)) {
                    // e.g. COUNT(*) without explicit column operand
                    const QString aggStarNode = resolveCountStarSource(tableInfos);
                    resolved.deps.append({aggStarNode, topTransform});
                } else {
                    const QString unk = ensureNode(LineageNodeKind::Unknown, QStringLiteral("unknown"),
                                                   resolved.columnName);
                    resolved.deps.append({unk, QStringLiteral("unresolvable")});
                    addWarning(quesail::trText(QStringLiteral("表达式 '%1' 无法解析具体源列，已标记为 Unknown。"))
                                   .arg(resolved.columnName));
                }
            } else {
                for (const auto &nodeId : depNodes) {
                    QString tr = topTransform;
                    if (isPlainName && depNodes.size() == 1) {
                        const int idx = nodeIndexById_.value(nodeId, -1);
                        if (idx >= 0) {
                            const QString &srcCol = graph_.nodes[idx].columnName;
                            tr = (folded(srcCol) == folded(resolved.columnName))
                                ? QStringLiteral("direct")
                                : QStringLiteral("alias");
                        }
                    }
                    resolved.deps.append({nodeId, tr});
                }
            }
            result.append(std::move(resolved));
        }

        return result;
    }

    int findTableByQualifier(const QString &qualifier, const QVector<TableBindingInfo> &tables) const {
        const QString key = folded(qualifier);
        for (int i = 0; i < tables.size(); ++i) {
            if (!tables[i].alias.isEmpty() && folded(tables[i].alias) == key)
                return i;
        }
        for (int i = 0; i < tables.size(); ++i) {
            if (!tables[i].fullName.isEmpty() && folded(tables[i].fullName) == key)
                return i;
            if (!tables[i].shortName.isEmpty() && folded(tables[i].shortName) == key)
                return i;
        }
        return -1;
    }

    void expandStarProjection(const sql::compiler::ModelExpression &expr,
                              const QVector<TableBindingInfo> &tables,
                              QVector<ResolvedProjection> &out) {
        QString qualifier;
        if (expr.name.size() > 1) {
            std::vector<std::string> prefix(expr.name.begin(), expr.name.end() - 1);
            qualifier = joinStdNames(prefix);
        }

        const QString starText = qualifier.isEmpty() ? QStringLiteral("*") : qualifier + QStringLiteral(".*");
        int matchedIdx = -1;
        if (!qualifier.isEmpty()) {
            matchedIdx = findTableByQualifier(qualifier, tables);
        } else if (tables.size() == 1) {
            matchedIdx = 0;
        }

        if (matchedIdx >= 0 && tables[matchedIdx].isSubqueryOrCte && !tables[matchedIdx].derivedOutputs.isEmpty()) {
            const auto &derived = tables[matchedIdx].derivedOutputs;
            bool hasConcrete = false;
            for (const auto &slot : derived) {
                if (!slot.isWildcard)
                    hasConcrete = true;
            }
            if (hasConcrete) {
                for (const auto &slot : derived) {
                    ResolvedProjection rp;
                    rp.columnName = slot.columnName;
                    rp.isWildcard = slot.isWildcard;
                    rp.deps.append({slot.nodeId, QStringLiteral("direct")});
                    out.append(std::move(rp));
                }
                return;
            }
        }

        QString unkScope = QStringLiteral("*");
        if (matchedIdx >= 0) {
            unkScope = !tables[matchedIdx].fullName.isEmpty()
                ? tables[matchedIdx].fullName
                : (!tables[matchedIdx].alias.isEmpty() ? tables[matchedIdx].alias : QStringLiteral("*"));
        } else if (!qualifier.isEmpty()) {
            unkScope = qualifier;
        }

        const QString unkId = ensureNode(LineageNodeKind::Unknown, unkScope, QStringLiteral("*"));
        ResolvedProjection rp;
        rp.columnName = starText;
        rp.isWildcard = true;
        rp.deps.append({unkId, QStringLiteral("*")});
        out.append(std::move(rp));
        addWarning(quesail::trText(QStringLiteral("检测到通配符投影 '%1'，缺少完整表结构元数据，已标记为 Unknown。"))
                       .arg(starText));
    }

    QString deriveProjectionName(const sql::compiler::ModelStatement &q,
                                 const sql::compiler::ModelProjection &proj,
                                 const sql::compiler::ModelExpression &expr,
                                 int index) const {
        if (!proj.alias.empty())
            return QString::fromStdString(proj.alias);
        using EK = sql::compiler::ExprKind;
        if (expr.kind == EK::Name && !expr.name.empty())
            return QString::fromStdString(expr.name.back());
        if (expr.kind == EK::Call) {
            QString fn = QString::fromStdString(expr.value);
            if (fn.isEmpty() && !expr.name.empty())
                fn = QString::fromStdString(expr.name.back());
            if (!fn.isEmpty())
                return fn.toLower();
        }
        if (expr.kind == EK::Window && !expr.operands.empty() && expr.operands.front() < q.expressions.size()) {
            const auto &inner = q.expressions[expr.operands.front()];
            if (inner.kind == EK::Call && !inner.value.empty())
                return QString::fromStdString(inner.value).toLower();
        }
        return QStringLiteral("col_%1").arg(index + 1);
    }

    QString deriveTopTransform(const sql::compiler::ModelStatement &q,
                               const sql::compiler::ModelProjection &proj,
                               const sql::compiler::ModelExpression &expr,
                               const QString &outName) const {
        using EK = sql::compiler::ExprKind;
        if (expr.kind == EK::Name) {
            if (!proj.alias.empty() && !expr.name.empty() &&
                folded(QString::fromStdString(proj.alias)) != folded(QString::fromStdString(expr.name.back())))
                return QStringLiteral("alias");
            return QStringLiteral("direct");
        }
        if (expr.kind == EK::Call) {
            QString fn = QString::fromStdString(expr.value);
            if (fn.isEmpty() && !expr.name.empty())
                fn = QString::fromStdString(expr.name.back());
            if (isAggregateStarCall(q, expr))
                return QStringLiteral("%1(*)").arg(fn.isEmpty() ? QStringLiteral("COUNT") : fn.toUpper());
            if (!fn.isEmpty())
                return QStringLiteral("%1(...)").arg(fn.toUpper());
        }
        if (expr.kind == EK::Window && !expr.operands.empty() && expr.operands.front() < q.expressions.size()) {
            const auto &inner = q.expressions[expr.operands.front()];
            if (inner.kind == EK::Call && !inner.value.empty())
                return QStringLiteral("%1(...) OVER").arg(QString::fromStdString(inner.value).toUpper());
            return QStringLiteral("window");
        }
        if (expr.kind == EK::Cast || expr.kind == EK::Convert)
            return QStringLiteral("CAST(...)");
        if (expr.kind == EK::Case)
            return QStringLiteral("CASE");
        if (expr.kind == EK::Subquery)
            return QStringLiteral("subquery");
        Q_UNUSED(outName);
        return QStringLiteral("expression");
    }

    bool isLiteralOrConstant(const sql::compiler::ModelExpression &expr) const {
        using EK = sql::compiler::ExprKind;
        switch (expr.kind) {
        case EK::Number:
        case EK::String:
        case EK::Null:
        case EK::Boolean:
        case EK::Parameter:
        case EK::BinaryLiteral:
        case EK::TypedLiteral:
        case EK::Default:
        case EK::Interval:
            return true;
        default:
            return false;
        }
    }

    bool isAggregateStarCall(const sql::compiler::ModelStatement &q,
                               const sql::compiler::ModelExpression &expr) const {
        if (expr.kind != sql::compiler::ExprKind::Call)
            return false;
        QString fn = QString::fromStdString(expr.value).toUpper();
        if (fn.isEmpty() && !expr.name.empty())
            fn = QString::fromStdString(expr.name.back()).toUpper();
        if (expr.operands.empty())
            return fn == QLatin1String("COUNT");
        for (const auto opId : expr.operands) {
            if (opId > 0 && opId < q.expressions.size() &&
                q.expressions[opId].kind == sql::compiler::ExprKind::Star) {
                return true;
            }
        }
        return false;
    }

    QString resolveCountStarSource(const QVector<TableBindingInfo> &tables) {
        if (tables.size() == 1) {
            const auto &t = tables.front();
            if (t.isSubqueryOrCte && !t.derivedOutputs.isEmpty())
                return t.derivedOutputs.front().nodeId;
            if (!t.fullName.isEmpty())
                return ensureNode(LineageNodeKind::SourceTable, t.fullName, QStringLiteral("*"));
        }
        return ensureNode(LineageNodeKind::Unknown, QStringLiteral("*"), QStringLiteral("*"));
    }

    void collectExprDeps(const sql::compiler::ModelStatement &q,
                         const sql::compiler::ModelExpression &expr,
                         const QVector<TableBindingInfo> &tables,
                         const CteScopeMap &localCtes,
                         int depth,
                         bool inAggregate,
                         QVector<QString> &outNodes,
                         QSet<QString> &seen) {
        if (depth > kMaxLineageDepth)
            return;

        using EK = sql::compiler::ExprKind;
        auto pushNode = [&](const QString &nodeId) {
            if (!nodeId.isEmpty() && !seen.contains(nodeId)) {
                seen.insert(nodeId);
                outNodes.append(nodeId);
            }
        };

        if (expr.kind == EK::Name && !expr.name.empty()) {
            pushNode(resolveColumnName(q, expr, tables));
            return;
        }

        if (expr.kind == EK::Star) {
            if (inAggregate) {
                if (expr.name.size() > 1) {
                    std::vector<std::string> prefix(expr.name.begin(), expr.name.end() - 1);
                    const int idx = findTableByQualifier(joinStdNames(prefix), tables);
                    if (idx >= 0 && !tables[idx].fullName.isEmpty()) {
                        pushNode(ensureNode(LineageNodeKind::SourceTable, tables[idx].fullName, QStringLiteral("*")));
                        return;
                    }
                }
                pushNode(resolveCountStarSource(tables));
            } else {
                const QString scope = expr.name.size() > 1
                    ? joinStdNames(std::vector<std::string>(expr.name.begin(), expr.name.end() - 1))
                    : QStringLiteral("*");
                pushNode(ensureNode(LineageNodeKind::Unknown, scope, QStringLiteral("*")));
            }
            return;
        }

        if (expr.kind == EK::Subquery && expr.query != 0) {
            const auto subProjs = resolveQueryProjections(expr.query, localCtes, depth + 1);
            for (const auto &sp : subProjs) {
                for (const auto &d : sp.deps)
                    pushNode(d.fromNodeId);
            }
            return;
        }

        const bool nextInAgg = inAggregate || expr.kind == EK::Call;
        for (const auto opId : expr.operands) {
            if (opId == 0 || opId >= q.expressions.size())
                continue;
            collectExprDeps(q, q.expressions[opId], tables, localCtes, depth + 1, nextInAgg, outNodes, seen);
        }
        if (expr.query != 0) {
            const auto subProjs = resolveQueryProjections(expr.query, localCtes, depth + 1);
            for (const auto &sp : subProjs) {
                for (const auto &d : sp.deps)
                    pushNode(d.fromNodeId);
            }
        }
    }

    QString resolveColumnName(const sql::compiler::ModelStatement &q,
                              const sql::compiler::ModelExpression &expr,
                              const QVector<TableBindingInfo> &tables) {
        const QString colName = QString::fromStdString(expr.name.back());

        // 1. Use compiler-bound ColumnBinding when available (e.g. CTE or subquery columns)
        if (expr.binding) {
            const auto *scopeQ = (expr.binding->scope == 0 || expr.binding->scope == q.id)
                ? &q
                : findQuery(expr.binding->scope);
            if (scopeQ && expr.binding->table < scopeQ->tables.size()) {
                if (scopeQ == &q && expr.binding->table < std::size_t(tables.size())) {
                    const auto &t = tables[int(expr.binding->table)];
                    if (t.isSubqueryOrCte && expr.binding->column < std::size_t(t.derivedOutputs.size()))
                        return t.derivedOutputs[int(expr.binding->column)].nodeId;
                    if (!t.fullName.isEmpty())
                        return ensureNode(LineageNodeKind::SourceTable, t.fullName, colName);
                } else {
                    const auto &t = scopeQ->tables[expr.binding->table];
                    if (!t.name.empty())
                        return ensureNode(LineageNodeKind::SourceTable, joinStdNames(t.name), colName);
                }
            }
        }

        // 2. Qualified column name: qualifier.col (or schema.table.col)
        if (expr.name.size() >= 2) {
            const QString directQualifier = QString::fromStdString(expr.name[expr.name.size() - 2]);
            std::vector<std::string> prefixParts(expr.name.begin(), expr.name.end() - 1);
            const QString fullQualifier = joinStdNames(prefixParts);

            int idx = findTableByQualifier(fullQualifier, tables);
            if (idx < 0)
                idx = findTableByQualifier(directQualifier, tables);

            if (idx >= 0) {
                const auto &t = tables[idx];
                if (t.isSubqueryOrCte) {
                    for (const auto &slot : t.derivedOutputs) {
                        if (folded(slot.columnName) == folded(colName))
                            return slot.nodeId;
                    }
                    for (const auto &slot : t.derivedOutputs) {
                        if (slot.isWildcard)
                            return slot.nodeId;
                    }
                    const QString scopeName = !t.fullName.isEmpty() ? t.fullName : t.alias;
                    addWarning(quesail::trText(QStringLiteral("未在子查询或 CTE '%1' 中找到列 '%2'。"))
                                   .arg(scopeName, colName));
                    return ensureNode(LineageNodeKind::Unknown, scopeName, colName);
                }
                const QString tableName = !t.fullName.isEmpty() ? t.fullName : directQualifier;
                return ensureNode(LineageNodeKind::SourceTable, tableName, colName);
            }

            addWarning(quesail::trText(QStringLiteral("无法在 FROM/JOIN 中定位表限定符 '%1'（列 '%2'）。"))
                           .arg(fullQualifier, colName));
            return ensureNode(LineageNodeKind::SourceTable, fullQualifier, colName);
        }

        // 3. Unqualified column name
        if (tables.size() == 1) {
            const auto &t = tables.front();
            if (t.isSubqueryOrCte) {
                for (const auto &slot : t.derivedOutputs) {
                    if (folded(slot.columnName) == folded(colName))
                        return slot.nodeId;
                }
                for (const auto &slot : t.derivedOutputs) {
                    if (slot.isWildcard)
                        return slot.nodeId;
                }
                const QString scopeName = !t.fullName.isEmpty() ? t.fullName : t.alias;
                return ensureNode(LineageNodeKind::Unknown, scopeName, colName);
            }
            if (!t.fullName.isEmpty())
                return ensureNode(LineageNodeKind::SourceTable, t.fullName, colName);
        }

        // Multiple tables in FROM/JOIN: check if a CTE/subquery unambiguously defines this column
        QVector<QString> matches;
        for (const auto &t : tables) {
            if (!t.isSubqueryOrCte)
                continue;
            for (const auto &slot : t.derivedOutputs) {
                if (folded(slot.columnName) == folded(colName))
                    matches.append(slot.nodeId);
            }
        }
        if (matches.size() == 1)
            return matches.front();

        addWarning(quesail::trText(QStringLiteral("未限定的列 '%1' 在多表查询中无法确定来源表（缺少表结构元数据），已标记为 Unknown。"))
                       .arg(colName));
        return ensureNode(LineageNodeKind::Unknown, QStringLiteral("ambiguous"), colName);
    }

    void enrichWithRelMetadata() {
        sql::optimizer::PlannerOptions opts;
        opts.maxNodes = 1024;
        opts.maxDepth = 32;
        opts.maxTimeMs = 100;
        const auto logical = sql::optimizer::buildLogicalPlan(program_, opts);
        if (logical.root == 0 || logical.root >= logical.nodes.size())
            return;

        QStringList outputNodeIds;
        for (const auto &node : graph_.nodes) {
            if (node.kind == LineageNodeKind::Output || node.kind == LineageNodeKind::TargetTable)
                outputNodeIds.append(node.id);
        }
        const auto &rootNode = logical.nodes[logical.root];
        const std::size_t width = std::min<std::size_t>(
            std::size_t(outputNodeIds.size()), rootNode.outputs.size());
        if (width == 0)
            return;

        sql::optimizer::RelMetadataQuery metadata(
            logical, {1024, 32, 4 * 1024 * 1024, {}});

        auto reachesSourceColumn = [&](const QString &targetId, const QString &tableName,
                                       const QString &schemaName, const QString &colName) {
            const QString targetCol = folded(colName);
            const QString bareTable = folded(tableName);
            const QString qualTable = schemaName.isEmpty()
                ? bareTable
                : folded(schemaName + QLatin1Char('.') + tableName);
            QSet<QString> visited;
            QStringList queue{targetId};
            while (!queue.isEmpty()) {
                const QString cur = queue.takeFirst();
                if (visited.contains(cur))
                    continue;
                visited.insert(cur);
                const int idx = nodeIndexById_.value(cur, -1);
                if (idx >= 0) {
                    const auto &n = graph_.nodes[idx];
                    if (n.kind == LineageNodeKind::SourceTable &&
                        folded(n.columnName) == targetCol) {
                        const QString scope = folded(n.tableOrScope);
                        if (scope == bareTable || scope == qualTable ||
                            scope.endsWith(QLatin1Char('.') + bareTable))
                            return true;
                    }
                }
                for (const auto &e : graph_.edges) {
                    if (e.toNodeId == cur && !visited.contains(e.fromNodeId))
                        queue.append(e.fromNodeId);
                }
            }
            return false;
        };

        for (std::size_t ord = 0; ord < width; ++ord) {
            const auto *lineage = metadata.columnOrigins(logical.root, ord);
            if (!lineage || !lineage->complete)
                continue;
            const QString &outId = outputNodeIds.at(int(ord));
            for (const auto &origin : lineage->origins) {
                if (origin.table.empty() || origin.column.empty())
                    continue;
                const QString table = QString::fromStdString(origin.table);
                const QString schema = QString::fromStdString(origin.schema);
                const QString col = QString::fromStdString(origin.column);
                if (reachesSourceColumn(outId, table, schema, col))
                    continue;
                const QString scope = schema.isEmpty()
                    ? table
                    : (schema + QLatin1Char('.') + table);
                const QString srcId = ensureNode(LineageNodeKind::SourceTable, scope, col);
                addEdge(srcId, outId, origin.derived ? QStringLiteral("derived") : QStringLiteral("direct"));
            }
        }
    }

    void assignLayers() {
        const int n = graph_.nodes.size();
        if (n == 0)
            return;

        QVector<QVector<int>> adj(n);
        QVector<int> inDegree(n, 0);
        for (const auto &edge : graph_.edges) {
            const int u = nodeIndexById_.value(edge.fromNodeId, -1);
            const int v = nodeIndexById_.value(edge.toNodeId, -1);
            if (u < 0 || v < 0 || u == v)
                continue;
            adj[u].append(v);
            inDegree[v]++;
        }

        QVector<int> queue;
        queue.reserve(n);
        for (int i = 0; i < n; ++i) {
            if (inDegree[i] == 0)
                queue.append(i);
        }

        for (int head = 0; head < queue.size(); ++head) {
            const int u = queue[head];
            for (const int v : adj[u]) {
                graph_.nodes[v].layer = std::max(graph_.nodes[v].layer, graph_.nodes[u].layer + 1);
                if (--inDegree[v] == 0)
                    queue.append(v);
            }
        }

        int maxLayer = 0;
        for (const auto &node : graph_.nodes)
            maxLayer = std::max(maxLayer, node.layer);

        // Align terminal Output / TargetTable nodes on the rightmost layer
        for (int i = 0; i < n; ++i) {
            auto &node = graph_.nodes[i];
            if ((node.kind == LineageNodeKind::Output || node.kind == LineageNodeKind::TargetTable) &&
                adj[i].isEmpty()) {
                node.layer = std::max(1, maxLayer);
            }
        }
    }
};

// Lightweight lexical fallback when compiler cannot parse a vendor-specific construct.
ColumnLineageGraph analyzeLexicalFallback(const QString &sql, DatabaseKind dialect, const QString &compilerHint) {
    ColumnLineageGraph graph;
    graph.warnings.append(compilerHint.isEmpty()
        ? QStringLiteral("SQL 语法未能通过完整编译器解析，已使用词法级降级分析。")
        : quesail::trText(QStringLiteral("SQL 编译器提示：%1；已使用词法级降级分析。")).arg(compilerHint));

    const std::string utf8 = sql.toStdString();
    const auto lexed = sql::lex(utf8, scriptDialect(dialect));
    QStringList tokens;
    tokens.reserve(int(lexed.tokens.size()));
    for (const auto &tok : lexed.tokens) {
        if (tok.kind == sql::TokenKind::Comment)
            continue;
        tokens.append(QString::fromUtf8(utf8.data() + tok.begin, int(tok.end - tok.begin)));
    }
    if (tokens.isEmpty())
        return graph;

    auto unquote = [](QString s) {
        if (s.size() >= 2 && ((s.front() == QLatin1Char('"') && s.back() == QLatin1Char('"')) ||
                              (s.front() == QLatin1Char('`') && s.back() == QLatin1Char('`')) ||
                              (s.front() == QLatin1Char('[') && s.back() == QLatin1Char(']')))) {
            return s.mid(1, s.size() - 2);
        }
        return s;
    };

    LineageNodeKind outKind = LineageNodeKind::Output;
    QString outScope = QStringLiteral("output");
    QStringList explicitCols;
    int pos = 0;

    auto upperAt = [&](int i) {
        return (i >= 0 && i < tokens.size()) ? tokens[i].toUpper() : QString();
    };

    // Detect CREATE [OR REPLACE] VIEW name [(cols)] AS
    if (upperAt(0) == QLatin1String("CREATE")) {
        int i = 1;
        if (upperAt(i) == QLatin1String("OR") && upperAt(i + 1) == QLatin1String("REPLACE"))
            i += 2;
        if (upperAt(i) == QLatin1String("MATERIALIZED"))
            ++i;
        if (upperAt(i) == QLatin1String("VIEW") && i + 1 < tokens.size()) {
            ++i;
            outKind = LineageNodeKind::TargetTable;
            outScope = unquote(tokens[i++]);
            while (i + 1 < tokens.size() && tokens[i] == QLatin1String(".")) {
                outScope += QLatin1Char('.') + unquote(tokens[i + 1]);
                i += 2;
            }
            if (i < tokens.size() && tokens[i] == QLatin1String("(")) {
                ++i;
                while (i < tokens.size() && tokens[i] != QLatin1String(")")) {
                    if (tokens[i] != QLatin1String(","))
                        explicitCols.append(unquote(tokens[i]));
                    ++i;
                }
                if (i < tokens.size())
                    ++i;
            }
            if (upperAt(i) == QLatin1String("AS"))
                pos = i + 1;
        }
    } else if (upperAt(0) == QLatin1String("INSERT") && upperAt(1) == QLatin1String("INTO") && tokens.size() > 2) {
        int i = 2;
        outKind = LineageNodeKind::TargetTable;
        outScope = unquote(tokens[i++]);
        while (i + 1 < tokens.size() && tokens[i] == QLatin1String(".")) {
            outScope += QLatin1Char('.') + unquote(tokens[i + 1]);
            i += 2;
        }
        if (i < tokens.size() && tokens[i] == QLatin1String("(")) {
            ++i;
            while (i < tokens.size() && tokens[i] != QLatin1String(")")) {
                if (tokens[i] != QLatin1String(","))
                    explicitCols.append(unquote(tokens[i]));
                ++i;
            }
            if (i < tokens.size())
                ++i;
        }
        pos = i;
    }

    // Find top-level SELECT ... FROM ...
    int selectIdx = -1;
    int fromIdx = -1;
    int depth = 0;
    for (int i = pos; i < tokens.size(); ++i) {
        if (tokens[i] == QLatin1String("(")) {
            ++depth;
        } else if (tokens[i] == QLatin1String(")")) {
            depth = std::max(0, depth - 1);
        } else if (depth == 0) {
            const QString u = tokens[i].toUpper();
            if (selectIdx < 0 && u == QLatin1String("SELECT"))
                selectIdx = i;
            else if (selectIdx >= 0 && fromIdx < 0 && u == QLatin1String("FROM")) {
                fromIdx = i;
                break;
            }
        }
    }

    if (selectIdx < 0)
        return graph;

    // Collect source tables after FROM
    QHash<QString, QString> aliasToTable;
    QStringList baseTables;
    if (fromIdx >= 0) {
        int i = fromIdx + 1;
        int fDepth = 0;
        while (i < tokens.size()) {
            if (tokens[i] == QLatin1String("(")) {
                ++fDepth;
                ++i;
                continue;
            }
            if (tokens[i] == QLatin1String(")")) {
                fDepth = std::max(0, fDepth - 1);
                ++i;
                continue;
            }
            if (fDepth > 0) {
                ++i;
                continue;
            }
            const QString u = tokens[i].toUpper();
            if (u == QLatin1String("WHERE") || u == QLatin1String("GROUP") ||
                u == QLatin1String("HAVING") || u == QLatin1String("ORDER") ||
                u == QLatin1String("LIMIT") || u == QLatin1String("UNION") ||
                tokens[i] == QLatin1String(";")) {
                break;
            }
            if (u == QLatin1String("JOIN") || u == QLatin1String(",") || i == fromIdx + 1) {
                if (u == QLatin1String("JOIN") || u == QLatin1String(","))
                    ++i;
                if (i < tokens.size() && tokens[i] != QLatin1String("(")) {
                    QString tbl = unquote(tokens[i++]);
                    while (i + 1 < tokens.size() && tokens[i] == QLatin1String(".")) {
                        tbl += QLatin1Char('.') + unquote(tokens[i + 1]);
                        i += 2;
                    }
                    baseTables.append(tbl);
                    aliasToTable.insert(folded(tbl), tbl);
                    aliasToTable.insert(folded(tbl.section(QLatin1Char('.'), -1)), tbl);
                    if (i < tokens.size()) {
                        const QString nextU = tokens[i].toUpper();
                        if (nextU == QLatin1String("AS") && i + 1 < tokens.size()) {
                            aliasToTable.insert(folded(unquote(tokens[i + 1])), tbl);
                            i += 2;
                        } else if (nextU != QLatin1String("ON") && nextU != QLatin1String("JOIN") &&
                                   nextU != QLatin1String("LEFT") && nextU != QLatin1String("RIGHT") &&
                                   nextU != QLatin1String("INNER") && nextU != QLatin1String("CROSS") &&
                                   nextU != QLatin1String("FULL") && nextU != QLatin1String("WHERE") &&
                                   nextU != QLatin1String(",") && tokens[i] != QLatin1String(";")) {
                            aliasToTable.insert(folded(unquote(tokens[i])), tbl);
                            ++i;
                        }
                    }
                    continue;
                }
            }
            ++i;
        }
    }

    // Split SELECT projection items
    const int projEnd = fromIdx >= 0 ? fromIdx : tokens.size();
    QVector<QStringList> items;
    QStringList current;
    int pDepth = 0;
    for (int i = selectIdx + 1; i < projEnd; ++i) {
        if (tokens[i] == QLatin1String("("))
            ++pDepth;
        else if (tokens[i] == QLatin1String(")"))
            pDepth = std::max(0, pDepth - 1);
        if (pDepth == 0 && tokens[i] == QLatin1String(",")) {
            if (!current.isEmpty())
                items.append(current);
            current.clear();
        } else {
            current.append(tokens[i]);
        }
    }
    if (!current.isEmpty())
        items.append(current);

    QSet<QString> seenNodes;
    auto addNode = [&](LineageNodeKind kind, const QString &scope, const QString &col, int layer) {
        const QString id = QStringLiteral("%1:%2.%3").arg(int(kind)).arg(folded(scope), folded(col));
        if (!seenNodes.contains(id)) {
            seenNodes.insert(id);
            graph.nodes.append({id, kind, scope, col, layer});
        }
        return id;
    };

    for (int idx = 0; idx < items.size(); ++idx) {
        const auto &item = items[idx];
        if (item.isEmpty())
            continue;
        QString outCol;
        int exprEnd = item.size();
        if (item.size() >= 3 && item[item.size() - 2].compare(QLatin1String("AS"), Qt::CaseInsensitive) == 0) {
            outCol = unquote(item.last());
            exprEnd = item.size() - 2;
        } else if (idx < explicitCols.size()) {
            outCol = explicitCols[idx];
        } else {
            outCol = unquote(item.last());
        }
        if (idx < explicitCols.size())
            outCol = explicitCols[idx];

        if (exprEnd == 1 && item.first() == QLatin1String("*")) {
            const QString unk = addNode(LineageNodeKind::Unknown, QStringLiteral("*"), QStringLiteral("*"), 0);
            const QString out = addNode(outKind, outScope, QStringLiteral("*"), 1);
            graph.edges.append({unk, out, QStringLiteral("*")});
            graph.warnings.append(QStringLiteral("检测到通配符投影 '*'，无法展开未知表字段。"));
            continue;
        }

        const QString outId = addNode(outKind, outScope, outCol, 1);
        bool linked = false;
        for (int ti = 0; ti + 2 < exprEnd; ++ti) {
            if (item[ti + 1] == QLatin1String(".")) {
                const QString qual = unquote(item[ti]);
                const QString col = unquote(item[ti + 2]);
                const QString tbl = aliasToTable.value(folded(qual), qual);
                const QString srcId = addNode(LineageNodeKind::SourceTable, tbl, col, 0);
                const QString tr = (exprEnd <= 3)
                    ? (folded(col) == folded(outCol) ? QStringLiteral("direct") : QStringLiteral("alias"))
                    : QStringLiteral("expression");
                graph.edges.append({srcId, outId, tr});
                linked = true;
            }
        }
        if (!linked && exprEnd == 1 && baseTables.size() == 1) {
            const QString col = unquote(item.first());
            const QString srcId = addNode(LineageNodeKind::SourceTable, baseTables.first(), col, 0);
            const QString tr = folded(col) == folded(outCol) ? QStringLiteral("direct") : QStringLiteral("alias");
            graph.edges.append({srcId, outId, tr});
        } else if (!linked) {
            const QString unk = addNode(LineageNodeKind::Unknown, QStringLiteral("unknown"), outCol, 0);
            graph.edges.append({unk, outId, QStringLiteral("expression")});
        }
    }

    return graph;
}

// ---------------------------------------------------------------------------
// Estimated Plan JSON Parser & Plan Diff Engine
// ---------------------------------------------------------------------------

std::optional<double> optNumber(const QJsonValue &v) {
    if (v.isUndefined() || v.isNull())
        return {};
    bool ok = v.isDouble();
    double n = ok ? v.toDouble() : v.toString().toDouble(&ok);
    if (!ok || !std::isfinite(n) || n < 0.0)
        return {};
    return n;
}

int parsePostgresPlanNode(const QJsonObject &obj, EstimatedPlan &plan, int parent, int depth) {
    if (plan.nodes.size() >= kMaxPlanNodes || depth > kMaxPlanDepth)
        return -1;
    const QString op = obj.value(QStringLiteral("Node Type")).toString().trimmed();
    if (op.isEmpty())
        return -1;

    EstimatedPlanNode node;
    node.operation = op;
    const QString schema = obj.value(QStringLiteral("Schema")).toString();
    node.object = obj.value(QStringLiteral("Relation Name")).toString();
    if (!schema.isEmpty() && !node.object.isEmpty())
        node.object = schema + QLatin1Char('.') + node.object;
    node.index = obj.value(QStringLiteral("Index Name")).toString();
    node.alias = obj.value(QStringLiteral("Alias")).toString();
    node.rows = optNumber(obj.value(QStringLiteral("Plan Rows")));
    node.startupCost = optNumber(obj.value(QStringLiteral("Startup Cost")));
    node.totalCost = optNumber(obj.value(QStringLiteral("Total Cost")));
    node.rowBytes = optNumber(obj.value(QStringLiteral("Plan Width")));

    for (auto it = obj.begin(); it != obj.end(); ++it) {
        if (it.key() != QLatin1String("Plans") && !it.value().isObject() && !it.value().isArray())
            node.properties.insert(it.key(), it.value().toVariant().toString().left(2048));
    }

    const int id = int(plan.nodes.size());
    plan.nodes.append(std::move(node));
    if (parent >= 0)
        plan.nodes[parent].children.append(id);
    else
        plan.roots.append(id);

    const auto plans = obj.value(QStringLiteral("Plans")).toArray();
    for (const auto &childVal : plans) {
        if (childVal.isObject())
            parsePostgresPlanNode(childVal.toObject(), plan, id, depth + 1);
    }
    return id;
}

void parseMySqlPlanValue(const QJsonValue &val, EstimatedPlan &plan, int parent, int depth, const QString &label) {
    if (plan.nodes.size() >= kMaxPlanNodes || depth > kMaxPlanDepth)
        return;
    if (val.isArray()) {
        int id = parent;
        if (label == QLatin1String("nested_loop")) {
            EstimatedPlanNode n;
            n.operation = QStringLiteral("Nested Loop");
            id = int(plan.nodes.size());
            plan.nodes.append(std::move(n));
            if (parent >= 0)
                plan.nodes[parent].children.append(id);
            else
                plan.roots.append(id);
        }
        for (const auto &entry : val.toArray())
            parseMySqlPlanValue(entry, plan, id, depth + 1, {});
        return;
    }
    if (!val.isObject())
        return;

    const auto obj = val.toObject();
    int id = parent;
    const bool hasOp = !label.isEmpty() || obj.contains(QStringLiteral("operation"));
    if (hasOp) {
        EstimatedPlanNode node;
        node.operation = obj.value(QStringLiteral("operation")).toString();
        if (node.operation.isEmpty())
            node.operation = label;
        if (label == QLatin1String("table"))
            node.operation = QStringLiteral("Table Access · ") + obj.value(QStringLiteral("access_type")).toString();
        node.object = obj.value(QStringLiteral("table_name")).toString();
        node.index = obj.value(QStringLiteral("key")).toString();
        if (node.index.isEmpty())
            node.index = obj.value(QStringLiteral("index_name")).toString();
        node.alias = obj.value(QStringLiteral("alias")).toString();
        node.rows = optNumber(obj.value(QStringLiteral("rows_produced_per_join")));
        if (!node.rows)
            node.rows = optNumber(obj.value(QStringLiteral("rows_examined_per_scan")));
        if (!node.rows)
            node.rows = optNumber(obj.value(QStringLiteral("rows")));
        if (!node.rows)
            node.rows = optNumber(obj.value(QStringLiteral("estimated_rows")));

        const auto costs = obj.value(QStringLiteral("cost_info")).toObject();
        node.totalCost = optNumber(costs.value(QStringLiteral("query_cost")));
        if (!node.totalCost)
            node.totalCost = optNumber(costs.value(QStringLiteral("prefix_cost")));
        if (!node.totalCost)
            node.totalCost = optNumber(obj.value(QStringLiteral("estimated_total_cost")));
        if (!node.totalCost)
            node.totalCost = optNumber(obj.value(QStringLiteral("cost")));

        id = int(plan.nodes.size());
        plan.nodes.append(std::move(node));
        if (parent >= 0)
            plan.nodes[parent].children.append(id);
        else
            plan.roots.append(id);
    }

    static const QSet<QString> childKeys = {
        QStringLiteral("query_plan"), QStringLiteral("query_block"), QStringLiteral("nested_loop"),
        QStringLiteral("table"), QStringLiteral("ordering_operation"), QStringLiteral("grouping_operation"),
        QStringLiteral("duplicates_removal"), QStringLiteral("buffer_result"),
        QStringLiteral("materialized_from_subquery"), QStringLiteral("attached_subqueries"),
        QStringLiteral("optimized_away_subqueries"), QStringLiteral("union_result"),
        QStringLiteral("query_specifications"), QStringLiteral("windowing"), QStringLiteral("windows"),
        QStringLiteral("inputs"), QStringLiteral("subqueries"), QStringLiteral("input"),
        QStringLiteral("filesort"), QStringLiteral("temporary_table"), QStringLiteral("read_sorted_file")
    };
    for (auto it = obj.begin(); it != obj.end(); ++it) {
        if (childKeys.contains(it.key()))
            parseMySqlPlanValue(it.value(), plan, id, depth + 1, it.key());
    }
}

struct FlatPlanNode {
    int nodeIndex = 0;
    int depth = 0;
    QString key;
    QString path;
    const EstimatedPlanNode *node = nullptr;
};

QVector<FlatPlanNode> flattenPlanPreOrder(const EstimatedPlan &plan) {
    QVector<FlatPlanNode> flat;
    if (plan.nodes.isEmpty())
        return flat;

    QVector<int> roots = plan.roots;
    if (roots.isEmpty())
        roots.append(0);

    QSet<int> visited;
    auto dfs = [&](auto &self, int idx, int depth, const QString &parentPath, int siblingOrd) -> void {
        if (idx < 0 || idx >= plan.nodes.size() || visited.contains(idx) ||
            flat.size() >= kMaxPlanNodes || depth > kMaxPlanDepth) {
            return;
        }
        visited.insert(idx);
        const auto &n = plan.nodes[idx];
        const QString key = folded(n.operation) + QLatin1Char('|') + folded(n.object) +
            QLatin1Char('|') + folded(n.index);
        const QString seg = QStringLiteral("%1#%2").arg(n.operation, QString::number(siblingOrd));
        const QString path = parentPath.isEmpty() ? seg : (parentPath + QLatin1Char('/') + seg);
        flat.append({idx, depth, key, path, &n});
        for (int c = 0; c < n.children.size(); ++c)
            self(self, n.children[c], depth + 1, path, c);
    };

    for (int r = 0; r < roots.size(); ++r)
        dfs(dfs, roots[r], 0, QString(), r);

    return flat;
}

std::optional<double> rootTotalCost(const EstimatedPlan &plan) {
    if (plan.nodes.isEmpty())
        return {};
    QVector<int> roots = plan.roots;
    if (roots.isEmpty())
        roots.append(0);
    double sum = 0.0;
    bool any = false;
    for (const int r : roots) {
        if (r >= 0 && r < plan.nodes.size() && plan.nodes[r].totalCost) {
            sum += *plan.nodes[r].totalCost;
            any = true;
        }
    }
    if (any)
        return sum;
    // Fallback: max totalCost across nodes
    double maxCost = 0.0;
    for (const auto &n : plan.nodes) {
        if (n.totalCost) {
            maxCost = std::max(maxCost, *n.totalCost);
            any = true;
        }
    }
    return any ? std::optional<double>(maxCost) : std::nullopt;
}

QString formatNum(const std::optional<double> &v) {
    return v ? QString::number(*v, 'g', 8) : QStringLiteral("—");
}

} // namespace

ColumnLineageGraph analyzeColumnLineage(const QString &sql, DatabaseKind dialect) {
    if (sql.trimmed().isEmpty()) {
        ColumnLineageGraph empty;
        empty.warnings.append(QStringLiteral("SQL 为空，请输入 SELECT、WITH、CREATE VIEW 或 INSERT INTO ... SELECT 语句。"));
        return empty;
    }
    if (sql.toUtf8().size() > kMaxSqlBytes) {
        ColumnLineageGraph empty;
        empty.warnings.append(QStringLiteral("SQL 文本超过 4 MiB 解析上限。"));
        return empty;
    }

    const auto profile = compilerProfileFor(dialect).value_or(
        sql::compiler::DialectProfile{sql::compiler::Dialect::PostgreSQL, sql::compiler::SqlExtension::None});
    sql::compiler::LanguageOptions options;
    options.extension = profile.extension;

    const auto compiled = sql::compiler::compile(profile.dialect, sql.toStdString(), options);
    if (!compiled || !compiled->syntaxValid || compiled->model.empty()) {
        QString hint;
        if (compiled && !compiled->diagnostics.empty())
            hint = QString::fromStdString(compiled->diagnostics.front().message);
        return analyzeLexicalFallback(sql, dialect, hint);
    }

    LineageBuilder builder(compiled->model);
    return builder.build();
}

EstimatedPlan parseEstimatedPlanJson(const QByteArray &json) {
    EstimatedPlan plan;
    if (json.trimmed().isEmpty()) {
        plan.warning = QStringLiteral("执行计划 JSON 为空。");
        return plan;
    }
    if (json.size() > kMaxPlanJsonBytes) {
        plan.warning = QStringLiteral("执行计划 JSON 超过 4 MiB 限制。");
        return plan;
    }
    plan.raw = json;

    QJsonParseError err;
    const auto doc = QJsonDocument::fromJson(json, &err);
    if (err.error != QJsonParseError::NoError) {
        plan.warning = quesail::trText(QStringLiteral("JSON 解析失败：%1")).arg(err.errorString());
        return plan;
    }

    // Format 1: PostgreSQL native EXPLAIN (FORMAT JSON) array: [{"Plan": {...}}]
    if (doc.isArray()) {
        const auto arr = doc.array();
        if (!arr.isEmpty() && arr.first().isObject() && arr.first().toObject().value(QStringLiteral("Plan")).isObject()) {
            plan.driver = DatabaseKind::PostgreSQL;
            plan.format = QStringLiteral("postgresql-json");
            parsePostgresPlanNode(arr.first().toObject().value(QStringLiteral("Plan")).toObject(), plan, -1, 0);
            plan.complete = !plan.nodes.isEmpty();
            if (!plan.complete)
                plan.warning = QStringLiteral("PostgreSQL JSON 计划未包含有效算子节点。");
            return plan;
        }
        plan.warning = QStringLiteral("无法识别的执行计划 JSON 数组格式。");
        return plan;
    }

    if (!doc.isObject()) {
        plan.warning = QStringLiteral("执行计划 JSON 顶层必须是对象或数组。");
        return plan;
    }

    const auto root = doc.object();

    // Format 2: Single PostgreSQL Plan wrapper {"Plan": {...}}
    if (root.value(QStringLiteral("Plan")).isObject()) {
        plan.driver = DatabaseKind::PostgreSQL;
        plan.format = QStringLiteral("postgresql-json");
        parsePostgresPlanNode(root.value(QStringLiteral("Plan")).toObject(), plan, -1, 0);
        plan.complete = !plan.nodes.isEmpty();
        return plan;
    }

    // Format 3: Quesail estimatedPlanJson format {"version": 1, "nodes": [...], "roots": [...]}
    if (root.value(QStringLiteral("nodes")).isArray()) {
        const QString driverKey = root.value(QStringLiteral("driver")).toString();
        plan.driver = driverKey.isEmpty() ? DatabaseKind::Unknown : databaseKindFromKey(driverKey);
        plan.format = root.value(QStringLiteral("format")).toString();
        plan.warning = root.value(QStringLiteral("warning")).toString();

        const auto reqVal = root.value(QStringLiteral("request"));
        if (reqVal.isObject()) {
            const auto req = reqVal.toObject();
            plan.request.issued = req.value(QStringLiteral("issued")).toBool();
            plan.request.received = req.value(QStringLiteral("received")).toBool();
            plan.request.isolated = req.value(QStringLiteral("isolatedSession")).toBool(true);
            plan.request.genericParameters = req.value(QStringLiteral("genericParameters")).toBool();
            plan.request.connectionName = req.value(QStringLiteral("connection")).toString();
            plan.request.database = req.value(QStringLiteral("database")).toString();
            plan.request.schema = req.value(QStringLiteral("schema")).toString();
            plan.request.serverVersion = req.value(QStringLiteral("serverVersion")).toString();
            plan.request.requestedAtUtc = req.value(QStringLiteral("requestedAtUtc")).toString();
            plan.request.elapsedMs = static_cast<qint64>(req.value(QStringLiteral("elapsedMs")).toDouble());
            for (const auto &cmd : req.value(QStringLiteral("commands")).toArray())
                plan.request.commands.append(cmd.toString());
        }

        const auto nodesArr = root.value(QStringLiteral("nodes")).toArray();
        if (nodesArr.size() > kMaxPlanNodes) {
            plan.warning = quesail::trText(QStringLiteral("计划节点数量超过上限（%1）。")).arg(kMaxPlanNodes);
            return plan;
        }
        plan.nodes.reserve(nodesArr.size());
        for (const auto &item : nodesArr) {
            if (!item.isObject())
                continue;
            const auto obj = item.toObject();
            EstimatedPlanNode n;
            n.operation = obj.value(QStringLiteral("operation")).toString();
            n.object = obj.value(QStringLiteral("object")).toString();
            n.index = obj.value(QStringLiteral("index")).toString();
            n.alias = obj.value(QStringLiteral("alias")).toString();
            n.rows = optNumber(obj.value(QStringLiteral("estimatedRows")));
            if (!n.rows)
                n.rows = optNumber(obj.value(QStringLiteral("rows")));
            n.totalCost = optNumber(obj.value(QStringLiteral("totalCost")));
            n.startupCost = optNumber(obj.value(QStringLiteral("startupCost")));
            n.rowBytes = optNumber(obj.value(QStringLiteral("averageRowBytes")));
            if (!n.rowBytes)
                n.rowBytes = optNumber(obj.value(QStringLiteral("rowBytes")));
            n.estimatedTimeUs = optNumber(obj.value(QStringLiteral("estimatedTimeUs")));

            const auto props = obj.value(QStringLiteral("properties")).toObject();
            for (auto it = props.begin(); it != props.end(); ++it)
                n.properties.insert(it.key(), it.value().toVariant().toString().left(2048));

            for (const auto &cid : obj.value(QStringLiteral("children")).toArray()) {
                const int childIdx = cid.toInt(-1);
                if (childIdx >= 0 && childIdx < nodesArr.size())
                    n.children.append(childIdx);
            }
            plan.nodes.append(std::move(n));
        }

        for (const auto &rid : root.value(QStringLiteral("roots")).toArray()) {
            const int rootIdx = rid.toInt(-1);
            if (rootIdx >= 0 && rootIdx < plan.nodes.size())
                plan.roots.append(rootIdx);
        }
        if (plan.roots.isEmpty() && !plan.nodes.isEmpty())
            plan.roots.append(0);

        const bool hasCompleteFlag = root.contains(QStringLiteral("complete"));
        plan.complete = hasCompleteFlag ? root.value(QStringLiteral("complete")).toBool() : !plan.nodes.isEmpty();
        if (plan.nodes.isEmpty() && plan.warning.isEmpty())
            plan.warning = QStringLiteral("计划 JSON 中不包含节点。");
        return plan;
    }

    // Format 4: MySQL EXPLAIN FORMAT=JSON {"query_block": {...}} or {"query_plan": {...}}
    if (root.contains(QStringLiteral("query_block")) || root.contains(QStringLiteral("query_plan"))) {
        plan.driver = DatabaseKind::MySQL;
        plan.format = QStringLiteral("mysql-json");
        parseMySqlPlanValue(root, plan, -1, 0, {});
        plan.complete = !plan.nodes.isEmpty();
        if (!plan.complete)
            plan.warning = QStringLiteral("MySQL JSON 计划未包含有效算子节点。");
        return plan;
    }

    plan.warning = QStringLiteral("未识别的执行计划 JSON 格式（支持 Quesail 导出 JSON、PostgreSQL JSON、MySQL JSON）。");
    return plan;
}

PlanDiffResult compareEstimatedPlans(const EstimatedPlan &before, const EstimatedPlan &after) {
    PlanDiffResult result;
    result.beforeTotalCost = rootTotalCost(before);
    result.afterTotalCost = rootTotalCost(after);

    const auto bFlat = flattenPlanPreOrder(before);
    const auto aFlat = flattenPlanPreOrder(after);

    const int m = bFlat.size();
    const int n = aFlat.size();

    QVector<QPair<int, int>> alignedPairs;
    if (m > 0 && n > 0 && qint64(m) * qint64(n) <= 250000) {
        // Pre-order LCS alignment by (operation, object, index)
        QVector<int> dp((m + 1) * (n + 1), 0);
        const int stride = n + 1;
        for (int i = m - 1; i >= 0; --i) {
            for (int j = n - 1; j >= 0; --j) {
                if (bFlat[i].key == aFlat[j].key)
                    dp[i * stride + j] = 1 + dp[(i + 1) * stride + (j + 1)];
                else
                    dp[i * stride + j] = std::max(dp[(i + 1) * stride + j], dp[i * stride + (j + 1)]);
            }
        }
        int i = 0, j = 0;
        while (i < m && j < n) {
            if (bFlat[i].key == aFlat[j].key) {
                alignedPairs.append({i, j});
                ++i;
                ++j;
            } else if (dp[(i + 1) * stride + j] >= dp[i * stride + (j + 1)]) {
                alignedPairs.append({i, -1});
                ++i;
            } else {
                alignedPairs.append({-1, j});
                ++j;
            }
        }
        while (i < m)
            alignedPairs.append({i++, -1});
        while (j < n)
            alignedPairs.append({-1, j++});
    } else {
        // Greedy fallback for very large plans
        int i = 0, j = 0;
        while (i < m && j < n) {
            if (bFlat[i].key == aFlat[j].key) {
                alignedPairs.append({i++, j++});
            } else {
                int matchA = -1;
                for (int k = j + 1; k < std::min(n, j + 16); ++k) {
                    if (bFlat[i].key == aFlat[k].key) {
                        matchA = k;
                        break;
                    }
                }
                if (matchA >= 0) {
                    while (j < matchA)
                        alignedPairs.append({-1, j++});
                } else {
                    alignedPairs.append({i++, -1});
                }
            }
        }
        while (i < m)
            alignedPairs.append({i++, -1});
        while (j < n)
            alignedPairs.append({-1, j++});
    }

    int outIdx = 0;
    for (const auto &pair : alignedPairs) {
        const int bi = pair.first;
        const int ai = pair.second;
        PlanNodeDiff diff;
        diff.index = outIdx++;

        if (bi >= 0 && ai < 0) {
            const auto &bn = *bFlat[bi].node;
            diff.depth = bFlat[bi].depth;
            diff.status = PlanDiffStatus::Removed;
            diff.operation = bn.operation;
            diff.objectName = bn.object;
            if (!bn.index.isEmpty())
                diff.objectName += (diff.objectName.isEmpty() ? QString() : QStringLiteral(" / ")) + bn.index;
            diff.beforeCost = bn.totalCost;
            diff.beforeRows = bn.rows;
            diff.detail = QStringLiteral("旧计划存在此算子，新计划已移除");
            result.removedCount++;
        } else if (bi < 0 && ai >= 0) {
            const auto &an = *aFlat[ai].node;
            diff.depth = aFlat[ai].depth;
            diff.status = PlanDiffStatus::Added;
            diff.operation = an.operation;
            diff.objectName = an.object;
            if (!an.index.isEmpty())
                diff.objectName += (diff.objectName.isEmpty() ? QString() : QStringLiteral(" / ")) + an.index;
            diff.afterCost = an.totalCost;
            diff.afterRows = an.rows;
            diff.detail = QStringLiteral("新计划新增算子");
            result.addedCount++;
        } else if (bi >= 0 && ai >= 0) {
            const auto &bn = *bFlat[bi].node;
            const auto &an = *aFlat[ai].node;
            diff.depth = aFlat[ai].depth;
            diff.operation = an.operation;
            diff.objectName = an.object;
            if (!an.index.isEmpty())
                diff.objectName += (diff.objectName.isEmpty() ? QString() : QStringLiteral(" / ")) + an.index;
            diff.beforeCost = bn.totalCost;
            diff.afterCost = an.totalCost;
            diff.beforeRows = bn.rows;
            diff.afterRows = an.rows;

            if (bn.totalCost && an.totalCost) {
                if (*bn.totalCost > 0.0)
                    diff.costDeltaPct = ((*an.totalCost - *bn.totalCost) / *bn.totalCost) * 100.0;
                else if (*an.totalCost > 0.0)
                    diff.costDeltaPct = 100.0;
                else
                    diff.costDeltaPct = 0.0;
            }

            std::optional<double> rowsDeltaPct;
            if (bn.rows && an.rows) {
                if (*bn.rows > 0.0)
                    rowsDeltaPct = ((*an.rows - *bn.rows) / *bn.rows) * 100.0;
                else if (*an.rows > 0.0)
                    rowsDeltaPct = 100.0;
                else
                    rowsDeltaPct = 0.0;
            }

            const bool costImproved = diff.costDeltaPct && *diff.costDeltaPct < -5.0;
            const bool costRegressed = diff.costDeltaPct && *diff.costDeltaPct > 5.0;
            const bool rowsImproved = rowsDeltaPct && *rowsDeltaPct < -5.0;
            const bool rowsRegressed = rowsDeltaPct && *rowsDeltaPct > 5.0;

            if (costImproved || (!costRegressed && rowsImproved)) {
                diff.status = PlanDiffStatus::Improved;
                result.improvedCount++;
            } else if (costRegressed || (!costImproved && rowsRegressed)) {
                diff.status = PlanDiffStatus::Regressed;
                result.regressedCount++;
            } else {
                diff.status = PlanDiffStatus::Unchanged;
            }

            QStringList parts;
            if (diff.costDeltaPct) {
                parts.append(QStringLiteral("Cost %1 -> %2 (%3%4%)")
                                 .arg(formatNum(diff.beforeCost), formatNum(diff.afterCost),
                                      *diff.costDeltaPct >= 0.0 ? QStringLiteral("+") : QString(),
                                      QString::number(*diff.costDeltaPct, 'f', 1)));
            }
            if (rowsDeltaPct) {
                parts.append(QStringLiteral("Rows %1 -> %2 (%3%4%)")
                                 .arg(formatNum(diff.beforeRows), formatNum(diff.afterRows),
                                      *rowsDeltaPct >= 0.0 ? QStringLiteral("+") : QString(),
                                      QString::number(*rowsDeltaPct, 'f', 1)));
            }
            diff.detail = parts.isEmpty() ? QStringLiteral("无显著变化") : parts.join(QStringLiteral("；"));
        }

        result.diffs.append(std::move(diff));
    }

    QString summary = quesail::trText(QStringLiteral("改善 %1 项 · 退化 %2 项 · 新增 %3 项 · 移除 %4 项"))
                          .arg(result.improvedCount)
                          .arg(result.regressedCount)
                          .arg(result.addedCount)
                          .arg(result.removedCount);
    if (result.beforeTotalCost && result.afterTotalCost) {
        double pct = 0.0;
        if (*result.beforeTotalCost > 0.0)
            pct = ((*result.afterTotalCost - *result.beforeTotalCost) / *result.beforeTotalCost) * 100.0;
        summary += quesail::trText(QStringLiteral(" · 总成本 %1 -> %2 (%3%4%)"))
                       .arg(formatNum(result.beforeTotalCost), formatNum(result.afterTotalCost),
                            pct >= 0.0 ? QStringLiteral("+") : QString(),
                            QString::number(pct, 'f', 1));
    }
    result.summary = summary;
    return result;
}

} // namespace quesail
