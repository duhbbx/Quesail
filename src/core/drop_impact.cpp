// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/drop_impact.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/object_management.hpp"
#include <QHash>
#include <QQueue>
#include <QRegularExpression>
#include <QSet>
#include <algorithm>
#include <stdexcept>

namespace quesail {
namespace {
using K = DatabaseKind;
constexpr int kMaxImpactItems = 500;
constexpr int kMaxImpactDepth = 8;

QString foldText(const QString &s) { return s.trimmed().toCaseFolded(); }

QString objectKey(const CatalogDependencyObject &o) {
    return foldText(o.kind) + QLatin1Char('|') +
           foldText(o.schema) + QLatin1Char('|') +
           foldText(o.container) + QLatin1Char('|') +
           foldText(o.object);
}

QString qualifiedName(const CatalogDependencyObject &o) {
    if (!o.container.isEmpty())
        return o.schema.isEmpty() ? (o.container + QLatin1Char('.') + o.object)
                                  : (o.schema + QLatin1Char('.') + o.container + QLatin1Char('.') + o.object);
    return o.schema.isEmpty() ? o.object : (o.schema + QLatin1Char('.') + o.object);
}

QString viaText(const CatalogDependencyObject &o) {
    const QString typeName = catalogObjectTypeName(o.kind);
    return typeName.isEmpty() ? qualifiedName(o) : (typeName + QLatin1Char(' ') + qualifiedName(o));
}

int roleSeverity(DropImpactRole role) {
    switch (role) {
    case DropImpactRole::CascadeDropped: return 3;
    case DropImpactRole::ConstraintRemoved: return 2;
    case DropImpactRole::ReferenceBroken: return 1;
    case DropImpactRole::ContainedInSchema: return 0;
    }
    return 0;
}

bool shouldPropagate(const CatalogDependencyObject &dep, DropImpactRole role) {
    if (role != DropImpactRole::CascadeDropped) return false;
    const QString k = foldText(dep.kind);
    return k == QLatin1String("view") || k == QLatin1String("materializedview") ||
           k == QLatin1String("trigger") || k == QLatin1String("synonym") ||
           k == QLatin1String("sequence") || k == QLatin1String("index");
}

DropImpactRole classifyDependent(const CatalogDependencyObject &referenced,
                                 const CatalogDependencyObject &dependent) {
    const QString dk = foldText(dependent.kind);
    const QString rk = foldText(referenced.kind);
    if (dk == QLatin1String("table") &&
        (rk == QLatin1String("table") || rk == QLatin1String("sequence")))
        return DropImpactRole::ConstraintRemoved;
    if (dk == QLatin1String("function") || dk == QLatin1String("procedure") ||
        dk == QLatin1String("package") || dk == QLatin1String("packagebody"))
        return DropImpactRole::ReferenceBroken;
    return DropImpactRole::CascadeDropped;
}

QString sqlTextLit(QString value) {
    value.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QLatin1Char('\'') + value + QLatin1Char('\'');
}

QString pgKindSql(const QString &relkind) {
    if (relkind == QLatin1String("v")) return QStringLiteral("view");
    if (relkind == QLatin1String("m")) return QStringLiteral("materializedView");
    if (relkind == QLatin1String("S")) return QStringLiteral("sequence");
    return QStringLiteral("table");
}

QString sqlServerKindSql(const QString &type) {
    const QString t = type.trimmed().toUpper();
    if (t == QLatin1String("V")) return QStringLiteral("view");
    if (t == QLatin1String("P")) return QStringLiteral("procedure");
    if (t == QLatin1String("FN") || t == QLatin1String("IF") || t == QLatin1String("TF"))
        return QStringLiteral("function");
    if (t == QLatin1String("TR")) return QStringLiteral("trigger");
    if (t == QLatin1String("SO")) return QStringLiteral("sequence");
    if (t == QLatin1String("SN")) return QStringLiteral("synonym");
    return QStringLiteral("table");
}

QString oracleKindSql(const QString &type) {
    const QString t = type.trimmed().toUpper();
    if (t == QLatin1String("VIEW")) return QStringLiteral("view");
    if (t == QLatin1String("MATERIALIZED VIEW")) return QStringLiteral("materializedView");
    if (t == QLatin1String("FUNCTION")) return QStringLiteral("function");
    if (t == QLatin1String("PROCEDURE")) return QStringLiteral("procedure");
    if (t == QLatin1String("PACKAGE")) return QStringLiteral("package");
    if (t == QLatin1String("PACKAGE BODY")) return QStringLiteral("packageBody");
    if (t == QLatin1String("TRIGGER")) return QStringLiteral("trigger");
    if (t == QLatin1String("SEQUENCE")) return QStringLiteral("sequence");
    if (t == QLatin1String("SYNONYM")) return QStringLiteral("synonym");
    return QStringLiteral("table");
}

void appendUniqueSchemaObject(QVector<CatalogDependencyObject> &out, QSet<QString> &seen,
                              const CatalogDependencyObject &obj, bool &truncated) {
    if (out.size() >= kMaxImpactItems) {
        truncated = true;
        return;
    }
    const QString key = objectKey(obj);
    if (seen.contains(key)) return;
    seen.insert(key);
    out.append(obj);
}

QVector<CatalogDependencyObject> loadSchemaContainedObjects(
    Database &database, const ConnectionProfile &profile, const QStringList &schemas,
    const Cancellation &cancel, bool &truncated) {
    QVector<CatalogDependencyObject> out;
    QSet<QString> seen;
    const K driver = profile.driver;
    const QueryLimits limits{kMaxImpactItems, 4 * 1024 * 1024, 32768};

    const bool pgFamily = usesPostgresCatalogDdl(driver) || usesGaussCatalog(driver) ||
                          isDistributedPostgres(driver) || driver == K::Doltgres ||
                          driver == K::Kingbase || driver == K::UxDb || driver == K::KwDb ||
                          driver == K::Redshift || driver == K::Hologres;
    const bool oracleFamily = usesOracleSql(driver) || driver == K::Dameng || driver == K::YashanDb ||
                              driver == K::Oscar || driver == K::XuguDb || driver == K::SunDb;

    for (const QString &schema : schemas) {
        if (cancel && cancel->load()) return out;
        if (schema.trimmed().isEmpty()) continue;
        const QString lit = sqlTextLit(schema);
        if (pgFamily) {
            const auto rels = database.execute(
                QStringLiteral("SELECT c.relkind, n.nspname, c.relname "
                               "FROM pg_catalog.pg_class c "
                               "JOIN pg_catalog.pg_namespace n ON n.oid = c.relnamespace "
                               "WHERE n.nspname = %1 AND c.relkind IN ('r','p','f','v','m','S') "
                               "ORDER BY c.relkind, c.relname LIMIT 501").arg(lit),
                limits, cancel);
            if (rels.error.isEmpty()) {
                for (const auto &r : rels.rows)
                    appendUniqueSchemaObject(out, seen, {pgKindSql(r.value(0).toString()), {}, r.value(1).toString(), r.value(2).toString(), {}, {}}, truncated);
            }
            const auto procs = database.execute(
                QStringLiteral("SELECT CASE WHEN p.prokind='p' THEN 'procedure' ELSE 'function' END, n.nspname, p.proname "
                               "FROM pg_catalog.pg_proc p "
                               "JOIN pg_catalog.pg_namespace n ON n.oid = p.pronamespace "
                               "WHERE n.nspname = %1 AND p.prokind IN ('f','p') "
                               "ORDER BY p.proname LIMIT 501").arg(lit),
                limits, cancel);
            if (procs.error.isEmpty()) {
                for (const auto &r : procs.rows)
                    appendUniqueSchemaObject(out, seen, {r.value(0).toString(), {}, r.value(1).toString(), r.value(2).toString(), {}, {}}, truncated);
            }
            const auto trgs = database.execute(
                QStringLiteral("SELECT n.nspname, t.tgname, c.relname "
                               "FROM pg_catalog.pg_trigger t "
                               "JOIN pg_catalog.pg_class c ON c.oid = t.tgrelid "
                               "JOIN pg_catalog.pg_namespace n ON n.oid = c.relnamespace "
                               "WHERE n.nspname = %1 AND NOT t.tgisinternal "
                               "ORDER BY c.relname, t.tgname LIMIT 501").arg(lit),
                limits, cancel);
            if (trgs.error.isEmpty()) {
                for (const auto &r : trgs.rows)
                    appendUniqueSchemaObject(out, seen, {QStringLiteral("trigger"), {}, r.value(0).toString(), r.value(1).toString(), r.value(2).toString(), {}}, truncated);
            }
        } else if (driver == K::SQLServer) {
            const auto objs = database.execute(
                QStringLiteral("SELECT TOP 501 o.type, s.name, o.name "
                               "FROM sys.objects o JOIN sys.schemas s ON s.schema_id = o.schema_id "
                               "WHERE s.name = %1 AND o.type IN ('U','V','P','FN','IF','TF','TR','SO','SN') "
                               "ORDER BY o.type, o.name").arg(lit),
                limits, cancel);
            if (objs.error.isEmpty()) {
                for (const auto &r : objs.rows)
                    appendUniqueSchemaObject(out, seen, {sqlServerKindSql(r.value(0).toString()), {}, r.value(1).toString(), r.value(2).toString(), {}, {}}, truncated);
            }
        } else if (oracleFamily) {
            const auto objs = database.execute(
                QStringLiteral("SELECT OBJECT_TYPE, OWNER, OBJECT_NAME FROM ALL_OBJECTS "
                               "WHERE OWNER = %1 AND OBJECT_TYPE IN ('TABLE','VIEW','MATERIALIZED VIEW','FUNCTION','PROCEDURE','PACKAGE','PACKAGE BODY','TRIGGER','SEQUENCE','SYNONYM') "
                               "AND ROWNUM <= 501 ORDER BY OBJECT_TYPE, OBJECT_NAME").arg(lit),
                limits, cancel);
            if (objs.error.isEmpty()) {
                for (const auto &r : objs.rows)
                    appendUniqueSchemaObject(out, seen, {oracleKindSql(r.value(0).toString()), {}, r.value(1).toString(), r.value(2).toString(), {}, {}}, truncated);
            }
        } else {
            const auto tbls = database.execute(
                QStringLiteral("SELECT TABLE_TYPE, TABLE_SCHEMA, TABLE_NAME "
                               "FROM information_schema.tables WHERE TABLE_SCHEMA = %1 "
                               "ORDER BY TABLE_NAME LIMIT 501").arg(lit),
                limits, cancel);
            if (tbls.error.isEmpty()) {
                for (const auto &r : tbls.rows) {
                    const QString tt = r.value(0).toString().toUpper();
                    const QString kind = tt.contains(QLatin1String("VIEW")) ? QStringLiteral("view") : QStringLiteral("table");
                    appendUniqueSchemaObject(out, seen, {kind, {}, r.value(1).toString(), r.value(2).toString(), {}, {}}, truncated);
                }
            }
            const auto routines = database.execute(
                QStringLiteral("SELECT ROUTINE_TYPE, ROUTINE_SCHEMA, ROUTINE_NAME "
                               "FROM information_schema.routines WHERE ROUTINE_SCHEMA = %1 "
                               "ORDER BY ROUTINE_NAME LIMIT 501").arg(lit),
                limits, cancel);
            if (routines.error.isEmpty()) {
                for (const auto &r : routines.rows) {
                    const QString rt = r.value(0).toString().toUpper();
                    const QString kind = rt.contains(QLatin1String("PROC")) ? QStringLiteral("procedure") : QStringLiteral("function");
                    appendUniqueSchemaObject(out, seen, {kind, {}, r.value(1).toString(), r.value(2).toString(), {}, {}}, truncated);
                }
            }
        }
    }
    return out;
}

CatalogDependencyObject targetToDependencyObject(const CatalogNode &node, DatabaseKind driver) {
    CatalogDependencyObject obj;
    obj.kind = node.kind;
    obj.database = node.database;
    obj.schema = node.schema;
    if ((driver == K::SQLite || usesRemoteSqliteDialect(driver)) && obj.schema.isEmpty())
        obj.schema = QStringLiteral("main");
    obj.object = node.object.isEmpty() ? node.name : node.object;
    if (node.kind == QLatin1String("trigger")) obj.container = node.key;
    return obj;
}

QString cleanupBoilerplateWarning(const QString &raw) {
    QString out = raw;
    out.remove(QStringLiteral("完整依赖图按当前数据库范围读取，系统 Schema 已排除。"));
    out.remove(QStringLiteral("当前数据库没有可读取的依赖关系。"));
    return out.trimmed();
}
} // namespace

DropImpactResult computeDropImpactFromGraph(
    DatabaseKind driver,
    const QVector<CatalogNode> &targets,
    bool /*cascade*/,
    const QVector<CatalogDependencyEdge> &edges,
    const QVector<CatalogDependencyObject> &schemaContainedObjects) {
    DropImpactResult result;
    if (targets.isEmpty()) {
        result.supported = false;
        return result;
    }

    QSet<QString> targetSchemas;
    QSet<QString> seedKeys;
    QHash<QString, int> itemIndexByKey;

    struct QueueEntry {
        CatalogDependencyObject object;
        int depth = 0;
    };
    QQueue<QueueEntry> queue;
    QSet<QString> expandedKeys;

    auto enqueueSeed = [&](const CatalogDependencyObject &obj) {
        const QString k = objectKey(obj);
        if (!seedKeys.contains(k)) {
            seedKeys.insert(k);
            queue.enqueue({obj, 0});
        }
    };

    for (const auto &target : targets) {
        if (target.kind == QLatin1String("schema")) {
            const QString s = target.schema.isEmpty() ? target.name : target.schema;
            if (!s.isEmpty()) targetSchemas.insert(foldText(s));
        } else {
            if (!target.schema.isEmpty()) targetSchemas.insert(foldText(target.schema));
            enqueueSeed(targetToDependencyObject(target, driver));
        }
    }

    for (const auto &obj : schemaContainedObjects) {
        if (result.items.size() >= kMaxImpactItems) {
            result.truncated = true;
            break;
        }
        const QString k = objectKey(obj);
        if (!itemIndexByKey.contains(k)) {
            DropImpactItem item;
            item.object = obj;
            item.role = DropImpactRole::ContainedInSchema;
            item.depth = 0;
            item.crossSchema = false;
            itemIndexByKey.insert(k, result.items.size());
            result.items.append(item);
        }
        enqueueSeed(obj);
    }

    // Build reverse adjacency map: referenced -> dependents.
    QHash<QString, QVector<CatalogDependencyObject>> reverseEdges;
    QHash<QString, QVector<CatalogDependencyObject>> reverseByObjectNoSchema;
    QHash<QString, QVector<CatalogDependencyObject>> reverseByObjectAnySchema;
    for (const auto &edge : edges) {
        const QString refKey = objectKey(edge.referenced);
        const QString depKey = objectKey(edge.dependent);
        if (refKey == depKey) continue;
        reverseEdges[refKey].append(edge.dependent);
        const QString noSchemaKey = foldText(edge.referenced.kind) + QLatin1String("||") +
                                    foldText(edge.referenced.container) + QLatin1Char('|') +
                                    foldText(edge.referenced.object);
        reverseByObjectAnySchema[noSchemaKey].append(edge.dependent);
        if (edge.referenced.schema.isEmpty())
            reverseByObjectNoSchema[noSchemaKey].append(edge.dependent);
    }

    auto recordItem = [&](const CatalogDependencyObject &dep, DropImpactRole role,
                          int depth, const QString &viaLabel) {
        const QString k = objectKey(dep);
        const bool isContained = itemIndexByKey.contains(k) &&
                                 result.items[itemIndexByKey[k]].role == DropImpactRole::ContainedInSchema;
        if (seedKeys.contains(k) && !isContained) return false;
        const bool crossSchema = !targetSchemas.isEmpty() && !dep.schema.isEmpty() &&
                                 !targetSchemas.contains(foldText(dep.schema));
        if (isContained) {
            // Contained schema object is already counted in its schema.
            return false;
        }
        const auto existing = itemIndexByKey.constFind(k);
        if (existing != itemIndexByKey.cend()) {
            auto &cur = result.items[existing.value()];
            const int oldSev = roleSeverity(cur.role);
            const int newSev = roleSeverity(role);
            if (newSev > oldSev || (newSev == oldSev && depth < cur.depth)) {
                cur.role = role;
                cur.depth = depth;
                cur.viaLabel = viaLabel;
                cur.crossSchema = crossSchema;
                return true;
            }
            return false;
        }
        if (result.items.size() >= kMaxImpactItems) {
            result.truncated = true;
            return false;
        }
        DropImpactItem item;
        item.object = dep;
        item.role = role;
        item.depth = depth;
        item.viaLabel = viaLabel;
        item.crossSchema = crossSchema;
        itemIndexByKey.insert(k, result.items.size());
        result.items.append(item);
        return true;
    };

    while (!queue.isEmpty()) {
        const QueueEntry cur = queue.dequeue();
        if (cur.depth >= kMaxImpactDepth) continue;
        const QString curKey = objectKey(cur.object);
        if (expandedKeys.contains(curKey)) continue;
        expandedKeys.insert(curKey);

        QVector<CatalogDependencyObject> dependents = reverseEdges.value(curKey);
        const QString noSchemaKey = foldText(cur.object.kind) + QLatin1String("||") +
                                    foldText(cur.object.container) + QLatin1Char('|') +
                                    foldText(cur.object.object);
        if (!cur.object.schema.isEmpty())
            dependents += reverseByObjectNoSchema.value(noSchemaKey);
        else
            dependents += reverseByObjectAnySchema.value(noSchemaKey);

        const QString curVia = viaText(cur.object);
        for (const auto &dep : dependents) {
            const int nextDepth = cur.depth + 1;
            const DropImpactRole role = classifyDependent(cur.object, dep);
            const QString via = nextDepth >= 2 ? curVia : QString{};
            recordItem(dep, role, nextDepth, via);
            if (shouldPropagate(dep, role) && nextDepth < kMaxImpactDepth) {
                const QString depKey = objectKey(dep);
                if (!expandedKeys.contains(depKey))
                    queue.enqueue({dep, nextDepth});
            }
        }
    }

    std::sort(result.items.begin(), result.items.end(), [](const DropImpactItem &a, const DropImpactItem &b) {
        const bool aContained = a.role == DropImpactRole::ContainedInSchema;
        const bool bContained = b.role == DropImpactRole::ContainedInSchema;
        if (aContained != bContained) return !aContained;
        if (!aContained && a.crossSchema != b.crossSchema) return a.crossSchema;
        const int sa = roleSeverity(a.role);
        const int sb = roleSeverity(b.role);
        if (sa != sb) return sa > sb;
        if (a.depth != b.depth) return a.depth < b.depth;
        const int sc = a.object.schema.compare(b.object.schema, Qt::CaseInsensitive);
        if (sc != 0) return sc < 0;
        const int kc = a.object.kind.compare(b.object.kind, Qt::CaseInsensitive);
        if (kc != 0) return kc < 0;
        return a.object.object.compare(b.object.object, Qt::CaseInsensitive) < 0;
    });

    return result;
}

DropImpactResult analyzeDropImpact(
    Database &database,
    const ConnectionProfile &profile,
    const QVector<CatalogNode> &targets,
    bool cascade,
    const Cancellation &cancel) {
    DropImpactResult result;
    if (targets.isEmpty() || !supportsDependencyGraph(profile.driver) ||
        std::any_of(targets.cbegin(), targets.cend(),
                    [](const CatalogNode &n) { return n.kind == QLatin1String("database"); })) {
        result.supported = false;
        return result;
    }

    QStringList targetSchemas;
    for (const auto &target : targets) {
        if (target.kind == QLatin1String("schema")) {
            const QString s = target.schema.isEmpty() ? target.name : target.schema;
            if (!s.isEmpty() && !targetSchemas.contains(s)) targetSchemas.append(s);
        }
    }

    bool schemaTruncated = false;
    QVector<CatalogDependencyObject> contained;
    if (!targetSchemas.isEmpty()) {
        contained = loadSchemaContainedObjects(database, profile, targetSchemas, cancel, schemaTruncated);
        if (cancel && cancel->load()) {
            result.cancelled = true;
            return result;
        }
    }

    const CatalogDependencyResult deps =
        readCatalogDependencies(database, profile, targets.front(), /*completeGraph=*/true, cancel);
    if (deps.cancelled || (cancel && cancel->load())) {
        result.cancelled = true;
        return result;
    }
    if (!deps.error.isEmpty()) {
        result.error = deps.error;
        result.items.reserve(contained.size());
        for (const auto &obj : contained) {
            DropImpactItem item;
            item.object = obj;
            item.role = DropImpactRole::ContainedInSchema;
            item.depth = 0;
            result.items.append(item);
        }
        return result;
    }

    result = computeDropImpactFromGraph(profile.driver, targets, cascade, deps.edges, contained);
    result.metadataBacked = deps.metadata;
    result.truncated = result.truncated || deps.truncated || schemaTruncated;
    result.warning = cleanupBoilerplateWarning(deps.warning);
    return result;
}

bool isDependencyBlockingDropError(DatabaseKind driver,
                                   const QString &error,
                                   const QString &diagnostics) {
    Q_UNUSED(driver);
    const QString combined = (error + QLatin1Char('\n') + diagnostics).trimmed();
    if (combined.isEmpty())
        return false;

    // 1. Structured SQLSTATE / vendor error codes (language-independent).
    static const QRegularExpression codePattern(
        QStringLiteral("(?i)(?:\\b(?:2BP01|ORA-02449|ORA-02303|ORA-02266|SQL0478N|42893|90107|CANNOT_DROP_2|Msg\\s*3726|Msg\\s*3729)\\b"
                       "|\\[-?(?:2665|2103)\\]"
                       "|SAP\\s+DBTech\\s+JDBC:\\s*\\[397\\])"));
    if (codePattern.match(combined).hasMatch())
        return true;

    static const QRegularExpression sqlServerFkCode(
        QStringLiteral("(?i)\\b3726\\b.*\\bFOREIGN\\s+KEY\\b|\\bFOREIGN\\s+KEY\\b.*\\b3726\\b"));
    if (sqlServerFkCode.match(combined).hasMatch())
        return true;

    // 2. Multi-language message fallback for drivers that omit SQLSTATE.
    static const QRegularExpression messagePattern(
        QStringLiteral("(?is)(?:"
                       "use\\s+drop\\b[^\\n]*\\bcascade"
                       "|because\\s+other\\s+objects\\s+depend\\s+on"
                       "|dependent\\s+objects\\s+still\\s+exist"
                       "|dependent\\s+objects\\s+exist"
                       "|other\\s+objects\\s+depend\\s+on"
                       "|cannot\\s+drop\\b[^\\n]*\\bdepends?\\s+on"
                       "|dependency\\s+error:\\s*cannot\\s+drop"
                       "|there\\s+are\\s+entries\\s+that\\s+depend\\s+on\\s+it"
                       "|is\\s+referenced\\s+by\\b"
                       "|referenced\\s+by\\s+(?:a\\s+)?foreign\\s+key"
                       "|(?:schema|database)\\b[^\\n]*\\b(?:is\\s+)?not\\s+empty"
                       "|cannot\\s+drop\\s+(?:schema|database)\\b[^\\n]*\\b(?:not\\s+empty|contains\\s+objects)"
                       "|specify\\s+cascade"
                       "|有其[它他]对象依赖于"
                       "|存在依赖对象"
                       "|存在引用对象"
                       "|(?:模式|数据库)[^\\n]*不为空"
                       "|仍包含对象"
                       "|请使用\\s*DROP[^\\n]*CASCADE"
                       "|使用\\s*CASCADE"
                       "|被外键引用"
                       ")"));
    return messagePattern.match(combined).hasMatch();
}

} // namespace quesail
