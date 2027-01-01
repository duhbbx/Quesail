// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "batch_compile_scheduler.hpp"

#include "batch_compile_fast.hpp"
#include "quesail/database_scope.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/i18n.hpp"
#include "quesail/informix.hpp"
#include "quesail/object_management.hpp"

#include <QElapsedTimer>
#include <QHash>
#include <QSet>
#include <QStringList>
#include <algorithm>
#include <exception>
#include <memory>
#include <queue>
#include <stack>
#include <vector>

namespace quesail {
namespace {

using K = DatabaseKind;
constexpr int kMaxFixedPointPasses = 6;
constexpr int kSchemaChunkSize = 64;
constexpr int kMaxCyclePeersShown = 6;

QString effectiveSchema(const CatalogNode &node) {
    return node.schema.isEmpty() ? node.database : node.schema;
}

int scheduleCompileRank(const QString &kind) {
    if (kind == QLatin1String("package") || kind == QLatin1String("packageSpec"))
        return 0;
    if (kind == QLatin1String("view"))
        return 1;
    if (kind == QLatin1String("function"))
        return 2;
    if (kind == QLatin1String("procedure"))
        return 3;
    if (kind == QLatin1String("packageBody"))
        return 4;
    if (kind == QLatin1String("trigger"))
        return 5;
    if (kind == QLatin1String("materializedView"))
        return 6;
    return 7;
}

QString statusStringForScheduledNode(const CatalogNode &node) {
    const QString status = node.tableProperties.value(QStringLiteral("objectStatus")).toString().trimmed().toUpper();
    if (!status.isEmpty())
        return status;
    return catalogObjectHealth(node) == CatalogObjectHealth::Normal
        ? QStringLiteral("VALID")
        : QStringLiteral("INVALID");
}

QString schemaKindNameKey(const QString &schema, const QString &name, const QString &kind) {
    return schema.toLower() + QLatin1Char('|') + name.toLower() + QLatin1Char('|') + kind;
}

QString schemaNameKey(const QString &schema, const QString &name) {
    return schema.toLower() + QLatin1Char('|') + name.toLower();
}

QString normalizeKindForGraph(const QString &kind) {
    if (kind == QLatin1String("packageSpec"))
        return QStringLiteral("package");
    return kind;
}

QString oracleDepTypeToKind(const QString &rawType) {
    const QString t = rawType.trimmed().toUpper();
    if (t == QLatin1String("VIEW"))
        return QStringLiteral("view");
    if (t == QLatin1String("MATERIALIZED VIEW"))
        return QStringLiteral("materializedView");
    if (t == QLatin1String("FUNCTION") || t == QLatin1String("UDF"))
        return QStringLiteral("function");
    if (t == QLatin1String("PROCEDURE"))
        return QStringLiteral("procedure");
    if (t == QLatin1String("TRIGGER"))
        return QStringLiteral("trigger");
    if (t == QLatin1String("PACKAGE"))
        return QStringLiteral("package");
    if (t == QLatin1String("PACKAGE BODY"))
        return QStringLiteral("packageBody");
    return {};
}

QString sqlServerDepTypeToKind(const QString &rawType) {
    const QString t = rawType.trimmed().toUpper();
    if (t == QLatin1String("V"))
        return QStringLiteral("view");
    if (t == QLatin1String("P"))
        return QStringLiteral("procedure");
    if (t == QLatin1String("FN") || t == QLatin1String("IF") || t == QLatin1String("TF"))
        return QStringLiteral("function");
    if (t == QLatin1String("TR"))
        return QStringLiteral("trigger");
    return {};
}

QString db2DepTypeToKind(const QString &rawType) {
    const QString t = rawType.trimmed().toUpper();
    if (t == QLatin1String("V") || t == QLatin1String("W"))
        return QStringLiteral("view");
    if (t == QLatin1String("F"))
        return QStringLiteral("function");
    if (t == QLatin1String("P"))
        return QStringLiteral("procedure");
    if (t == QLatin1String("M"))
        return QStringLiteral("package");
    if (t == QLatin1String("T"))
        return QStringLiteral("trigger");
    return {};
}

QString quoteSqlLit(QString value, K driver) {
    if (usesNativePostgres(driver))
        value.replace(QLatin1Char('\\'), QStringLiteral("\\\\"));
    value.replace(QLatin1Char('\''), QStringLiteral("''"));
    return (driver == K::SQLServer ? QStringLiteral("N'") : QStringLiteral("'")) + value + QLatin1Char('\'');
}

QStringList uniqueSchemasFromNodes(const QVector<CatalogNode> &nodes) {
    QStringList out;
    QSet<QString> seen;
    for (const auto &node : nodes) {
        const QString s = effectiveSchema(node).trimmed();
        if (s.isEmpty())
            continue;
        const QString lower = s.toLower();
        if (seen.contains(lower))
            continue;
        seen.insert(lower);
        out.push_back(s);
    }
    return out;
}

QString makeInList(const QStringList &values, int start, int end, K driver) {
    QStringList lits;
    lits.reserve(end - start);
    for (int i = start; i < end; ++i)
        lits.push_back(quoteSqlLit(values.at(i), driver));
    return lits.join(QStringLiteral(", "));
}

bool needsCleanDdlSession(K driver) {
    return driver == K::SQLServer ||
           usesPostgresCatalogDdl(driver) ||
           driver == K::YugabyteDb ||
           driver == K::PolarDbPostgres ||
           driver == K::IvorySql ||
           usesGaussWireCatalog(driver) ||
           usesPostgresCoordinator(driver) ||
           usesPostgresJdbcBindings(driver) ||
           isDistributedPostgres(driver) ||
           driver == K::GoldenDb ||
           driver == K::Db2 ||
           driver == K::Trino ||
           driver == K::Redshift ||
           isInterSystems(driver);
}

bool canReuseBatchCompileSession(K driver) {
    return !usesInformixObjectCatalog(driver) &&
           !usesTranswarpWarehouse(driver) &&
           driver != K::Firebird &&
           driver != K::Dolt;
}

struct NodeRankKey {
    int rank = 7;
    QString db;
    QString schema;
    QString name;
    int index = -1;
};

bool nodeRankLess(const NodeRankKey &a, const NodeRankKey &b) {
    if (a.rank != b.rank)
        return a.rank < b.rank;
    const int dbCmp = a.db.compare(b.db, Qt::CaseInsensitive);
    if (dbCmp != 0)
        return dbCmp < 0;
    const int schCmp = a.schema.compare(b.schema, Qt::CaseInsensitive);
    if (schCmp != 0)
        return schCmp < 0;
    const int nmCmp = a.name.compare(b.name, Qt::CaseInsensitive);
    if (nmCmp != 0)
        return nmCmp < 0;
    return a.index < b.index;
}

struct MinHeapCompare {
    bool operator()(const NodeRankKey &a, const NodeRankKey &b) const {
        return nodeRankLess(b, a);
    }
};

QString formatPeerDisplay(const CatalogNode &node, bool multiSchema) {
    QString base = node.object;
    if (multiSchema) {
        const QString sch = effectiveSchema(node);
        if (!sch.isEmpty())
            base = sch + QLatin1Char('.') + base;
    }
    if (node.kind == QLatin1String("packageBody"))
        base += QStringLiteral(" (BODY)");
    return base;
}

QVector<QVector<int>> tarjanScc(const QVector<int> &remainingNodes,
                                const QVector<QVector<int>> &adj,
                                const QVector<bool> &inRemaining) {
    const int total = int(adj.size());
    QVector<int> index(total, -1);
    QVector<int> lowlink(total, 0);
    QVector<bool> onStack(total, false);
    std::stack<int> stk;
    QVector<QVector<int>> sccs;
    int nextIndex = 0;

    std::function<void(int)> strongConnect = [&](int v) {
        index[v] = nextIndex;
        lowlink[v] = nextIndex;
        ++nextIndex;
        stk.push(v);
        onStack[v] = true;

        for (int w : adj[v]) {
            if (!inRemaining[w])
                continue;
            if (index[w] == -1) {
                strongConnect(w);
                lowlink[v] = std::min(lowlink[v], lowlink[w]);
            } else if (onStack[w]) {
                lowlink[v] = std::min(lowlink[v], index[w]);
            }
        }

        if (lowlink[v] == index[v]) {
            QVector<int> scc;
            while (true) {
                const int w = stk.top();
                stk.pop();
                onStack[w] = false;
                scc.push_back(w);
                if (w == v)
                    break;
            }
            sccs.push_back(std::move(scc));
        }
    };

    for (int v : remainingNodes) {
        if (index[v] == -1)
            strongConnect(v);
    }
    return sccs;
}

} // namespace

BatchCompileSchedulePlan planBatchCompileOrder(
    const QVector<CatalogNode> &nodes,
    const QVector<BatchCompileDependencyEdge> &edges) {
    BatchCompileSchedulePlan plan;
    const int n = int(nodes.size());
    if (n == 0)
        return plan;

    QVector<NodeRankKey> keys;
    keys.reserve(n);
    QHash<QString, QVector<int>> bySchemaNameKind;
    QHash<QString, QVector<int>> bySchemaName;
    QHash<QString, QVector<int>> specsBySchemaName;
    QHash<QString, QVector<int>> bodiesBySchemaName;

    for (int i = 0; i < n; ++i) {
        const auto &node = nodes[i];
        const QString sch = effectiveSchema(node);
        const QString normKind = normalizeKindForGraph(node.kind);
        NodeRankKey rk;
        rk.rank = scheduleCompileRank(node.kind);
        rk.db = node.database.toLower();
        rk.schema = sch.toLower();
        rk.name = node.object.toLower();
        rk.index = i;
        keys.push_back(rk);

        bySchemaNameKind[schemaKindNameKey(sch, node.object, normKind)].push_back(i);
        bySchemaName[schemaNameKey(sch, node.object)].push_back(i);
        if (normKind == QLatin1String("package"))
            specsBySchemaName[schemaNameKey(sch, node.object)].push_back(i);
        else if (node.kind == QLatin1String("packageBody"))
            bodiesBySchemaName[schemaNameKey(sch, node.object)].push_back(i);
    }

    QVector<QVector<int>> adj(n);
    QVector<int> inDegree(n, 0);
    QVector<QSet<int>> edgeSet(n);

    const auto addDirectedEdge = [&](int upstream, int downstream) {
        if (upstream == downstream || upstream < 0 || downstream < 0 || upstream >= n || downstream >= n)
            return;
        if (edgeSet[upstream].contains(downstream))
            return;
        edgeSet[upstream].insert(downstream);
        adj[upstream].push_back(downstream);
        ++inDegree[downstream];
    };

    // Implicit ordering: package specification always compiles before its body.
    for (auto it = specsBySchemaName.cbegin(); it != specsBySchemaName.cend(); ++it) {
        const auto bodyIt = bodiesBySchemaName.constFind(it.key());
        if (bodyIt == bodiesBySchemaName.cend())
            continue;
        for (int specIdx : it.value()) {
            for (int bodyIdx : bodyIt.value())
                addDirectedEdge(specIdx, bodyIdx);
        }
    }

    const auto matchTargets = [&](const QString &schema, const QString &name, const QString &rawKind, bool isReferenced) -> QVector<int> {
        const QString normKind = normalizeKindForGraph(rawKind);
        if (isReferenced && normKind == QLatin1String("package"))
            return specsBySchemaName.value(schemaNameKey(schema, name));
        if (!normKind.isEmpty())
            return bySchemaNameKind.value(schemaKindNameKey(schema, name, normKind));
        return bySchemaName.value(schemaNameKey(schema, name));
    };

    for (const auto &edge : edges) {
        if (edge.dependentName.isEmpty() || edge.referencedName.isEmpty())
            continue;
        const QVector<int> upstreamList = matchTargets(edge.referencedSchema, edge.referencedName, edge.referencedKind, true);
        const QVector<int> downstreamList = matchTargets(edge.dependentSchema, edge.dependentName, edge.dependentKind, false);
        for (int u : upstreamList) {
            for (int v : downstreamList)
                addDirectedEdge(u, v);
        }
    }

    // Kahn's topological sort with deterministic priority tie-breaking.
    std::priority_queue<NodeRankKey, std::vector<NodeRankKey>, MinHeapCompare> ready;
    for (int i = 0; i < n; ++i) {
        if (inDegree[i] == 0)
            ready.push(keys[i]);
    }

    QVector<bool> emitted(n, false);
    plan.orderedIndices.reserve(n);
    while (!ready.empty()) {
        const NodeRankKey cur = ready.top();
        ready.pop();
        emitted[cur.index] = true;
        plan.orderedIndices.push_back(cur.index);
        for (int next : adj[cur.index]) {
            --inDegree[next];
            if (inDegree[next] == 0)
                ready.push(keys[next]);
        }
    }

    if (int(plan.orderedIndices.size()) < n) {
        QVector<int> remaining;
        QVector<bool> inRemaining(n, false);
        for (int i = 0; i < n; ++i) {
            if (!emitted[i]) {
                remaining.push_back(i);
                inRemaining[i] = true;
            }
        }
        const QVector<QVector<int>> sccs = tarjanScc(remaining, adj, inRemaining);
        // Tarjan emits SCCs in reverse topological order of the condensed DAG.
        // Walk in reverse so upstream cycles come before downstream dependents.
        for (int s = int(sccs.size()) - 1; s >= 0; --s) {
            QVector<int> group = sccs[s];
            std::sort(group.begin(), group.end(), [&](int a, int b) {
                return nodeRankLess(keys[a], keys[b]);
            });
            if (int(group.size()) >= 2) {
                QSet<QString> schemas;
                for (int idx : group)
                    schemas.insert(effectiveSchema(nodes[idx]).toLower());
                const bool multiSchema = int(schemas.size()) > 1;
                for (int idx : group) {
                    QStringList peers;
                    for (int other : group) {
                        if (other != idx)
                            peers.push_back(formatPeerDisplay(nodes[other], multiSchema));
                    }
                    peers.sort(Qt::CaseInsensitive);
                    if (int(peers.size()) > kMaxCyclePeersShown) {
                        QStringList truncated;
                        for (int k = 0; k < kMaxCyclePeersShown; ++k)
                            truncated.push_back(peers.at(k));
                        truncated.push_back(QStringLiteral("..."));
                        peers = truncated;
                    }
                    plan.cyclePeers.insert(idx, peers);
                }
            }
            for (int idx : group)
                plan.orderedIndices.push_back(idx);
        }
    }

    return plan;
}

int runBatchCompileFixedPoint(
    int itemCount,
    int maxPasses,
    const std::function<QVector<int>(const QVector<int> &indices, int passIndex)> &compilePass,
    const Cancellation &cancel) {
    if (itemCount <= 0 || maxPasses <= 0 || !compilePass)
        return 0;
    QVector<int> pending;
    pending.reserve(itemCount);
    for (int i = 0; i < itemCount; ++i)
        pending.push_back(i);

    int passesRun = 0;
    for (int pass = 0; pass < maxPasses && !pending.isEmpty(); ++pass) {
        if (cancel && cancel->load())
            break;
        ++passesRun;
        QVector<int> stillFailed = compilePass(pending, pass);
        const int newlySucceeded = int(pending.size()) - int(stillFailed.size());
        pending = std::move(stillFailed);
        if (newlySucceeded <= 0)
            break;
    }
    return passesRun;
}

QVector<BatchCompileDependencyEdge> loadBatchCompileDependencies(
    Database &db,
    const ConnectionProfile &profile,
    const QVector<CatalogNode> &nodes,
    const Cancellation &cancel) {
    QVector<BatchCompileDependencyEdge> edges;
    if (int(nodes.size()) < 2)
        return edges;
    if (cancel && cancel->load())
        return edges;

    const K driver = profile.driver;
    const QStringList schemas = uniqueSchemasFromNodes(nodes);
    if (schemas.isEmpty())
        return edges;

    const QueryLimits limits{8192, 4 * 1024 * 1024, 65536};

    if (usesOracleSql(driver) || driver == K::Dameng || driver == K::YashanDb) {
        const QString table = (driver == K::YashanDb)
            ? QStringLiteral("SYS.ALL_DEPENDENCIES")
            : (driver == K::Dameng ? QStringLiteral("sys.all_dependencies")
                                   : QStringLiteral("all_dependencies"));
        const QString linkFilter = (driver == K::Dameng)
            ? QString{}
            : QStringLiteral(" AND referenced_link_name IS NULL");
        for (int off = 0; off < int(schemas.size()); off += kSchemaChunkSize) {
            if (cancel && cancel->load())
                break;
            const int end = std::min(off + kSchemaChunkSize, int(schemas.size()));
            const QString inList = makeInList(schemas, off, end, driver);
            try {
                const QString sql = QStringLiteral(
                    "SELECT owner, name, type, referenced_owner, referenced_name, referenced_type "
                    "FROM %1 "
                    "WHERE owner IN (%2) AND referenced_owner IN (%2)%3 "
                    "AND type IN ('VIEW','MATERIALIZED VIEW','FUNCTION','UDF','PROCEDURE','TRIGGER','PACKAGE','PACKAGE BODY') "
                    "AND referenced_type IN ('VIEW','MATERIALIZED VIEW','FUNCTION','UDF','PROCEDURE','TRIGGER','PACKAGE','PACKAGE BODY')")
                    .arg(table, inList, linkFilter);
                const auto res = db.execute(sql, limits, cancel);
                if (res.cancelled || (cancel && cancel->load()))
                    break;
                if (!res.error.isEmpty())
                    continue;
                for (const auto &row : res.rows) {
                    const QString depKind = oracleDepTypeToKind(row.value(2).toString());
                    const QString refKind = oracleDepTypeToKind(row.value(5).toString());
                    if (depKind.isEmpty() || refKind.isEmpty())
                        continue;
                    BatchCompileDependencyEdge edge;
                    edge.dependentSchema = row.value(0).toString();
                    edge.dependentName = row.value(1).toString();
                    edge.dependentKind = depKind;
                    edge.referencedSchema = row.value(3).toString();
                    edge.referencedName = row.value(4).toString();
                    edge.referencedKind = refKind;
                    edges.push_back(edge);
                }
            } catch (const std::exception &) {
                // Gracefully fall back to static ordering if catalog view is inaccessible.
            }
        }
        return edges;
    }

    if (driver == K::Db2) {
        for (int off = 0; off < int(schemas.size()); off += kSchemaChunkSize) {
            if (cancel && cancel->load())
                break;
            const int end = std::min(off + kSchemaChunkSize, int(schemas.size()));
            const QString inList = makeInList(schemas, off, end, driver);
            try {
                const QString sql = QStringLiteral(
                    "SELECT VIEWSCHEMA, VIEWNAME, BSCHEMA, BNAME, BTYPE "
                    "FROM SYSCAT.VIEWDEP "
                    "WHERE VIEWSCHEMA IN (%1) AND BSCHEMA IN (%1) AND BTYPE IN ('V','W')")
                    .arg(inList);
                const auto res = db.execute(sql, limits, cancel);
                if (!res.cancelled && res.error.isEmpty()) {
                    for (const auto &row : res.rows) {
                        BatchCompileDependencyEdge edge;
                        edge.dependentSchema = row.value(0).toString().trimmed();
                        edge.dependentName = row.value(1).toString().trimmed();
                        edge.dependentKind = QStringLiteral("view");
                        edge.referencedSchema = row.value(2).toString().trimmed();
                        edge.referencedName = row.value(3).toString().trimmed();
                        edge.referencedKind = db2DepTypeToKind(row.value(4).toString());
                        edges.push_back(edge);
                    }
                }
            } catch (const std::exception &) {
            }
            if (cancel && cancel->load())
                break;
            try {
                const QString sql = QStringLiteral(
                    "SELECT r.ROUTINESCHEMA, r.ROUTINENAME, r.ROUTINETYPE, d.BSCHEMA, d.BNAME, d.BTYPE "
                    "FROM SYSCAT.ROUTINEDEP d "
                    "JOIN SYSCAT.ROUTINES r ON r.ROUTINESCHEMA = d.ROUTINESCHEMA AND r.SPECIFICNAME = d.ROUTINENAME "
                    "WHERE r.ROUTINESCHEMA IN (%1) AND d.BSCHEMA IN (%1) "
                    "AND d.BTYPE IN ('V','W','F','P','M')")
                    .arg(inList);
                const auto res = db.execute(sql, limits, cancel);
                if (!res.cancelled && res.error.isEmpty()) {
                    for (const auto &row : res.rows) {
                        const QString depKind = db2DepTypeToKind(row.value(2).toString());
                        const QString refKind = db2DepTypeToKind(row.value(5).toString());
                        if (depKind.isEmpty() || refKind.isEmpty())
                            continue;
                        BatchCompileDependencyEdge edge;
                        edge.dependentSchema = row.value(0).toString().trimmed();
                        edge.dependentName = row.value(1).toString().trimmed();
                        edge.dependentKind = depKind;
                        edge.referencedSchema = row.value(3).toString().trimmed();
                        edge.referencedName = row.value(4).toString().trimmed();
                        edge.referencedKind = refKind;
                        edges.push_back(edge);
                    }
                }
            } catch (const std::exception &) {
            }
        }
        return edges;
    }

    if (driver == K::SQLServer) {
        for (int off = 0; off < int(schemas.size()); off += kSchemaChunkSize) {
            if (cancel && cancel->load())
                break;
            const int end = std::min(off + kSchemaChunkSize, int(schemas.size()));
            const QString inList = makeInList(schemas, off, end, driver);
            try {
                const QString sql = QStringLiteral(
                    "SELECT s.name, o.name, o.type, rs.name, ro.name, ro.type "
                    "FROM sys.sql_expression_dependencies d "
                    "JOIN sys.objects o ON o.object_id = d.referencing_id "
                    "JOIN sys.schemas s ON s.schema_id = o.schema_id "
                    "JOIN sys.objects ro ON ro.object_id = d.referenced_id "
                    "JOIN sys.schemas rs ON rs.schema_id = ro.schema_id "
                    "WHERE o.is_ms_shipped = 0 AND d.referenced_database_name IS NULL "
                    "AND d.referenced_minor_id = 0 "
                    "AND s.name IN (%1) AND rs.name IN (%1) "
                    "AND o.type IN ('V','P','FN','IF','TF','TR') "
                    "AND ro.type IN ('V','P','FN','IF','TF','TR')")
                    .arg(inList);
                const auto res = db.execute(sql, limits, cancel);
                if (!res.cancelled && res.error.isEmpty()) {
                    for (const auto &row : res.rows) {
                        const QString depKind = sqlServerDepTypeToKind(row.value(2).toString());
                        const QString refKind = sqlServerDepTypeToKind(row.value(5).toString());
                        if (depKind.isEmpty() || refKind.isEmpty())
                            continue;
                        BatchCompileDependencyEdge edge;
                        edge.dependentSchema = row.value(0).toString();
                        edge.dependentName = row.value(1).toString();
                        edge.dependentKind = depKind;
                        edge.referencedSchema = row.value(3).toString();
                        edge.referencedName = row.value(4).toString();
                        edge.referencedKind = refKind;
                        edges.push_back(edge);
                    }
                }
            } catch (const std::exception &) {
            }
        }
        return edges;
    }

    const bool pgFamily = usesPostgresCatalogDdl(driver) ||
                          driver == K::YugabyteDb ||
                          driver == K::Doltgres ||
                          usesPostgresJdbcBindings(driver);
    if (pgFamily) {
        for (int off = 0; off < int(schemas.size()); off += kSchemaChunkSize) {
            if (cancel && cancel->load())
                break;
            const int end = std::min(off + kSchemaChunkSize, int(schemas.size()));
            const QString inList = makeInList(schemas, off, end, driver);
            try {
                const QString viewSql = QStringLiteral(
                    "SELECT n.nspname, v.relname, CASE WHEN v.relkind='m' THEN 'materializedView' ELSE 'view' END, "
                    "rn.nspname, rc.relname, CASE WHEN rc.relkind='m' THEN 'materializedView' ELSE 'view' END "
                    "FROM pg_catalog.pg_rewrite rw "
                    "JOIN pg_catalog.pg_class v ON v.oid = rw.ev_class "
                    "JOIN pg_catalog.pg_namespace n ON n.oid = v.relnamespace "
                    "JOIN pg_catalog.pg_depend d ON d.classid = 'pg_catalog.pg_rewrite'::pg_catalog.regclass "
                    "AND d.objid = rw.oid AND d.refclassid = 'pg_catalog.pg_class'::pg_catalog.regclass "
                    "JOIN pg_catalog.pg_class rc ON rc.oid = d.refobjid "
                    "JOIN pg_catalog.pg_namespace rn ON rn.oid = rc.relnamespace "
                    "WHERE v.relkind IN ('v','m') AND rc.relkind IN ('v','m') AND rc.oid <> v.oid "
                    "AND n.nspname IN (%1) AND rn.nspname IN (%1)")
                    .arg(inList);
                const auto res = db.execute(viewSql, limits, cancel);
                if (!res.cancelled && res.error.isEmpty()) {
                    for (const auto &row : res.rows) {
                        BatchCompileDependencyEdge edge;
                        edge.dependentSchema = row.value(0).toString();
                        edge.dependentName = row.value(1).toString();
                        edge.dependentKind = row.value(2).toString();
                        edge.referencedSchema = row.value(3).toString();
                        edge.referencedName = row.value(4).toString();
                        edge.referencedKind = row.value(5).toString();
                        edges.push_back(edge);
                    }
                }
            } catch (const std::exception &) {
            }
            if (cancel && cancel->load())
                break;
            try {
                const QString trigSql = QStringLiteral(
                    "SELECT tn.nspname, t.tgname, pn.nspname, p.proname "
                    "FROM pg_catalog.pg_trigger t "
                    "JOIN pg_catalog.pg_class tc ON tc.oid = t.tgrelid "
                    "JOIN pg_catalog.pg_namespace tn ON tn.oid = tc.relnamespace "
                    "JOIN pg_catalog.pg_proc p ON p.oid = t.tgfoid "
                    "JOIN pg_catalog.pg_namespace pn ON pn.oid = p.pronamespace "
                    "WHERE NOT t.tgisinternal AND tn.nspname IN (%1) AND pn.nspname IN (%1)")
                    .arg(inList);
                const auto res = db.execute(trigSql, limits, cancel);
                if (!res.cancelled && res.error.isEmpty()) {
                    for (const auto &row : res.rows) {
                        BatchCompileDependencyEdge edge;
                        edge.dependentSchema = row.value(0).toString();
                        edge.dependentName = row.value(1).toString();
                        edge.dependentKind = QStringLiteral("trigger");
                        edge.referencedSchema = row.value(2).toString();
                        edge.referencedName = row.value(3).toString();
                        edge.referencedKind = QStringLiteral("function");
                        edges.push_back(edge);
                    }
                }
            } catch (const std::exception &) {
            }
            if (cancel && cancel->load())
                break;
            try {
                const QString procSql = QStringLiteral(
                    "SELECT dn.nspname, dp.proname, CASE WHEN dp.prokind = 'p' THEN 'procedure' ELSE 'function' END, "
                    "rn.nspname, rp.proname, CASE WHEN rp.prokind = 'p' THEN 'procedure' ELSE 'function' END "
                    "FROM pg_catalog.pg_depend d "
                    "JOIN pg_catalog.pg_proc dp ON dp.oid = d.objid "
                    "JOIN pg_catalog.pg_namespace dn ON dn.oid = dp.pronamespace "
                    "JOIN pg_catalog.pg_proc rp ON rp.oid = d.refobjid "
                    "JOIN pg_catalog.pg_namespace rn ON rn.oid = rp.pronamespace "
                    "WHERE d.classid = 'pg_catalog.pg_proc'::pg_catalog.regclass "
                    "AND d.refclassid = 'pg_catalog.pg_proc'::pg_catalog.regclass "
                    "AND dp.oid <> rp.oid "
                    "AND dn.nspname IN (%1) AND rn.nspname IN (%1)")
                    .arg(inList);
                const auto res = db.execute(procSql, limits, cancel);
                if (!res.cancelled && res.error.isEmpty()) {
                    for (const auto &row : res.rows) {
                        BatchCompileDependencyEdge edge;
                        edge.dependentSchema = row.value(0).toString();
                        edge.dependentName = row.value(1).toString();
                        edge.dependentKind = row.value(2).toString();
                        edge.referencedSchema = row.value(3).toString();
                        edge.referencedName = row.value(4).toString();
                        edge.referencedKind = row.value(5).toString();
                        edges.push_back(edge);
                    }
                }
            } catch (const std::exception &) {
            }
        }
    }

    return edges;
}

BatchCompileObjectsResult compileCatalogObjectsScheduled(
    const ConnectionProfile &profile,
    const QVector<CatalogNode> &nodes,
    const Cancellation &cancel,
    const std::function<void(int done, int total, const BatchCompileItemResult &)> &onProgress,
    bool retryFailedPass) {
    BatchCompileObjectsResult out;
    if (nodes.isEmpty())
        return out;

    const K driver = profile.driver;
    const bool nativeOracleBatch = usesOracleSql(driver) || driver == K::Dameng || driver == K::YashanDb;
    const bool reuseSession = canReuseBatchCompileSession(driver);
    const int total = int(nodes.size());

    // Partition nodes by effective database while preserving first-seen DB order.
    struct DbGroup {
        QString dbKey;
        QVector<CatalogNode> nodes;
        int startPos = 0;
        std::unique_ptr<Database> sharedDb;
        ConnectionProfile sessionProfile;
    };
    std::vector<DbGroup> groups;
    QHash<QString, int> groupIndexByDb;
    for (const auto &node : nodes) {
        const QString dbKey = usesSchemaAtConnection(driver) ? QString{} : node.database;
        const auto it = groupIndexByDb.constFind(dbKey);
        if (it == groupIndexByDb.cend()) {
            const int gIdx = int(groups.size());
            groupIndexByDb.insert(dbKey, gIdx);
            DbGroup g;
            g.dbKey = dbKey;
            g.sessionProfile = scopeDatabase(profile, node);
            if (needsCleanDdlSession(driver))
                g.sessionProfile.advanced.initialSql.clear();
            g.nodes.push_back(node);
            groups.push_back(std::move(g));
        } else {
            groups[it.value()].nodes.push_back(node);
        }
    }

    // Plan topological order per database group (querying dependencies once per DB).
    out.items.reserve(total);
    QHash<int, QStringList> cyclePeersByItemPos;
    for (auto &group : groups) {
        if (cancel && cancel->load()) {
            out.cancelled = true;
            break;
        }
        group.startPos = int(out.items.size());
        QVector<BatchCompileDependencyEdge> edges;
        if (reuseSession && int(group.nodes.size()) > 1) {
            try {
                group.sharedDb = connectDatabase(group.sessionProfile);
                if (group.sharedDb && group.sharedDb->healthy()) {
                    edges = loadBatchCompileDependencies(
                        *group.sharedDb, group.sessionProfile, group.nodes, cancel);
                }
            } catch (const std::exception &) {
                group.sharedDb.reset();
            }
        }
        const BatchCompileSchedulePlan plan = planBatchCompileOrder(group.nodes, edges);
        for (int localPos = 0; localPos < int(plan.orderedIndices.size()); ++localPos) {
            const int srcIdx = plan.orderedIndices.at(localPos);
            BatchCompileItemResult item;
            item.node = group.nodes.at(srcIdx);
            item.statusBefore = statusStringForScheduledNode(item.node);
            const int globalPos = int(out.items.size());
            out.items.push_back(std::move(item));
            const auto cycIt = plan.cyclePeers.constFind(srcIdx);
            if (cycIt != plan.cyclePeers.cend())
                cyclePeersByItemPos.insert(globalPos, cycIt.value());
        }
    }

    if (out.cancelled)
        return out;

    const int maxPasses = retryFailedPass ? kMaxFixedPointPasses : 1;
    int globalDoneBase = 0;

    for (auto &group : groups) {
        if (cancel && cancel->load()) {
            out.cancelled = true;
            break;
        }
        const int groupSize = int(group.nodes.size());
        const int startPos = group.startPos;

        const auto ensureSession = [&]() -> bool {
            if (group.sharedDb && group.sharedDb->healthy())
                return true;
            group.sharedDb = connectDatabase(group.sessionProfile);
            return static_cast<bool>(group.sharedDb);
        };

        const auto compileSingle = [&](BatchCompileItemResult &item) {
            QElapsedTimer timer;
            timer.start();
            item.attempted = true;
            item.error.clear();
            item.diagnostics.clear();
            item.succeeded = false;
            auto scoped = scopeDatabase(profile, item.node);
            try {
                if (item.node.kind == QLatin1String("packageBody") && driver == K::Dameng) {
                    item.sql = quesail::trText(QStringLiteral("-- 从目录源码重新应用达梦包体 %1"))
                                   .arg(item.node.object);
                } else {
                    item.sql = catalogObjectChangeSql(scoped, item.node, CatalogObjectChange::Compile);
                }
                CatalogObjectChangeResult single;
                if (reuseSession) {
                    if (needsCleanDdlSession(driver))
                        scoped.advanced.initialSql.clear();
                    ensureSession();
                    single = changeCatalogObject(
                        *group.sharedDb, scoped, item.node, CatalogObjectChange::Compile, cancel);
                    if (group.sharedDb && !group.sharedDb->healthy())
                        group.sharedDb.reset();
                } else {
                    single = changeCatalogObject(
                        scoped, item.node, CatalogObjectChange::Compile, cancel);
                }
                item.elapsedMs = timer.elapsed();
                if (single.cancelled || (cancel && cancel->load())) {
                    out.cancelled = true;
                    return;
                }
                item.diagnostics = single.diagnostics;
                item.error = single.error;
                item.succeeded = single.applied && single.error.isEmpty();
                item.statusAfter = item.succeeded ? QStringLiteral("VALID") : QStringLiteral("INVALID");
            } catch (const std::exception &exc) {
                item.elapsedMs = timer.elapsed();
                if (cancel && cancel->load()) {
                    out.cancelled = true;
                    return;
                }
                item.error = QString::fromUtf8(exc.what());
                item.succeeded = false;
                item.statusAfter = QStringLiteral("INVALID");
                if (group.sharedDb && !group.sharedDb->healthy())
                    group.sharedDb.reset();
            }
        };

        runBatchCompileFixedPoint(
            groupSize,
            maxPasses,
            [&](const QVector<int> &localIndices, int passIndex) -> QVector<int> {
                const bool isRetryPass = (passIndex > 0);
                const auto progressAdapter = [&](int done, int, const BatchCompileItemResult &item) {
                    if (!onProgress)
                        return;
                    const int reportedDone = isRetryPass ? total : std::min(globalDoneBase + done, total);
                    onProgress(reportedDone, total, item);
                };

                if (nativeOracleBatch) {
                    QVector<int> batchIdx;
                    QVector<int> singleIdx;
                    for (int li : localIndices) {
                        const int gi = startPos + li;
                        if (driver == K::Dameng && out.items[gi].node.kind == QLatin1String("materializedView"))
                            singleIdx.push_back(gi);
                        else
                            batchIdx.push_back(gi);
                    }
                    if (!batchIdx.isEmpty()) {
                        try {
                            ensureSession();
                            compileNativeOracleBatchPass(
                                *group.sharedDb, profile, out.items, batchIdx,
                                cancel, progressAdapter, total, isRetryPass, out.cancelled);
                        } catch (const std::exception &exc) {
                            if (cancel && cancel->load()) {
                                out.cancelled = true;
                            } else {
                                const QString err = QString::fromUtf8(exc.what());
                                for (int k = 0; k < int(batchIdx.size()); ++k) {
                                    auto &item = out.items[batchIdx.at(k)];
                                    item.attempted = true;
                                    item.succeeded = false;
                                    item.error = err;
                                    item.statusAfter = QStringLiteral("INVALID");
                                    progressAdapter(k + 1, total, item);
                                }
                                group.sharedDb.reset();
                            }
                        }
                    }
                    for (int k = 0; k < int(singleIdx.size()) && !out.cancelled; ++k) {
                        compileSingle(out.items[singleIdx.at(k)]);
                        if (!out.cancelled)
                            progressAdapter(int(batchIdx.size()) + k + 1, total, out.items[singleIdx.at(k)]);
                    }
                } else {
                    for (int k = 0; k < int(localIndices.size()); ++k) {
                        if (cancel && cancel->load()) {
                            out.cancelled = true;
                            break;
                        }
                        const int gi = startPos + localIndices.at(k);
                        compileSingle(out.items[gi]);
                        if (out.cancelled)
                            break;
                        progressAdapter(k + 1, total, out.items[gi]);
                    }
                }

                QVector<int> stillFailed;
                if (!out.cancelled) {
                    for (int li : localIndices) {
                        const int gi = startPos + li;
                        if (out.items[gi].attempted && !out.items[gi].succeeded)
                            stillFailed.push_back(li);
                    }
                }
                return stillFailed;
            },
            cancel);

        globalDoneBase += groupSize;
        if (out.cancelled)
            break;
    }

    // Annotate any unresolved cyclic nodes with actionable SCC diagnostics.
    if (!out.cancelled) {
        for (int pos = 0; pos < int(out.items.size()); ++pos) {
            auto &item = out.items[pos];
            if (!item.attempted || item.succeeded)
                continue;
            const auto cycIt = cyclePeersByItemPos.constFind(pos);
            if (cycIt == cyclePeersByItemPos.cend() || cycIt.value().isEmpty())
                continue;
            const QString cycleHint = quesail::trText(
                QStringLiteral("检测到循环依赖（与 %1 相互引用），多轮重编译后仍无法自动收敛，请通过包头解耦或调整相互引用关系后重试。"))
                .arg(cycIt.value().join(QStringLiteral("、")));
            if (item.diagnostics.isEmpty())
                item.diagnostics = cycleHint;
            else if (!item.diagnostics.contains(cycleHint))
                item.diagnostics += QLatin1Char('\n') + cycleHint;
            if (item.error.isEmpty())
                item.error = cycleHint;
            if (onProgress)
                onProgress(total, total, item);
        }
    }

    for (const auto &item : out.items) {
        if (!item.attempted)
            continue;
        ++out.attempted;
        if (item.succeeded)
            ++out.succeeded;
        else
            ++out.failed;
    }
    return out;
}

} // namespace quesail
