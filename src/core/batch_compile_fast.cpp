// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "batch_compile_fast.hpp"

#include "quesail/catalog.hpp"
#include "quesail/database_scope.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/i18n.hpp"
#include "quesail/object_management.hpp"
#include "quesail/package_design.hpp"

#include <QElapsedTimer>
#include <QHash>
#include <QSet>
#include <QStringList>
#include <algorithm>
#include <exception>

namespace quesail {
namespace {

using K = DatabaseKind;
constexpr int kCompileChunkSize = 64;

QString oraLit(QString value) {
    value.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QLatin1Char('\'') + value + QLatin1Char('\'');
}

QString oracleObjType(const QString &kind) {
    if (kind == QLatin1String("view"))
        return QStringLiteral("VIEW");
    if (kind == QLatin1String("materializedView"))
        return QStringLiteral("MATERIALIZED VIEW");
    if (kind == QLatin1String("function"))
        return QStringLiteral("FUNCTION");
    if (kind == QLatin1String("procedure"))
        return QStringLiteral("PROCEDURE");
    if (kind == QLatin1String("trigger"))
        return QStringLiteral("TRIGGER");
    if (kind == QLatin1String("package") || kind == QLatin1String("packageSpec"))
        return QStringLiteral("PACKAGE");
    if (kind == QLatin1String("packageBody"))
        return QStringLiteral("PACKAGE BODY");
    return {};
}

bool supportsCompileErrorsView(K driver) {
    return usesOracleSql(driver) || driver == K::YashanDb;
}

QString ownerForNode(K driver, const CatalogNode &node) {
    return (driver == K::GoldenDb && node.schema.isEmpty()) ? node.database : node.schema;
}

QString statusKey(const QString &owner, const QString &name, const QString &type) {
    return owner + QLatin1Char('|') + name + QLatin1Char('|') + type;
}

void applySingleFallbackStatus(Database &db,
                               K driver,
                               const QString &allObjectsTable,
                               const QString &owner,
                               BatchCompileItemResult &item,
                               const QString &execError,
                               const Cancellation &cancel) {
    const QString objType = oracleObjType(item.node.kind);
    const bool isPkg = (item.node.kind == QLatin1String("package"));
    const QString extraSub = (driver == K::Dameng) ? QString{} : QStringLiteral(" AND subobject_name IS NULL");
    if (isPkg) {
        const auto st = db.execute(
            QStringLiteral("SELECT object_type, status FROM %1 WHERE owner=%2 AND object_name=%3 "
                           "AND object_type IN ('PACKAGE','PACKAGE BODY')")
                .arg(allObjectsTable, oraLit(owner), oraLit(item.node.object)),
            {4, 16384, 1024}, cancel);
        QString specStatus = QStringLiteral("VALID");
        bool anyBodyInvalid = false;
        for (const auto &r : st.rows) {
            const QString t = r.value(0).toString().trimmed().toUpper();
            const QString s = r.value(1).toString().trimmed().toUpper();
            if (t == QLatin1String("PACKAGE"))
                specStatus = s;
            else if (t == QLatin1String("PACKAGE BODY") && s != QLatin1String("VALID"))
                anyBodyInvalid = true;
        }
        if (!execError.isEmpty()) {
            item.error = execError;
            item.succeeded = false;
            item.statusAfter = specStatus != QLatin1String("VALID")
                ? specStatus
                : (anyBodyInvalid ? QStringLiteral("BODY_INVALID") : QStringLiteral("INVALID"));
        } else if (specStatus != QLatin1String("VALID")) {
            item.error = QStringLiteral("服务器编译后包头仍处于无效状态");
            item.succeeded = false;
            item.statusAfter = specStatus;
        } else if (anyBodyInvalid) {
            item.error = QStringLiteral("服务器编译后包体仍处于无效状态");
            item.succeeded = false;
            item.statusAfter = QStringLiteral("BODY_INVALID");
        } else {
            item.succeeded = true;
            item.statusAfter = QStringLiteral("VALID");
        }
        return;
    }
    const auto st = db.execute(
        QStringLiteral("SELECT status FROM %1 WHERE owner=%2 AND object_name=%3 AND object_type=%4%5")
            .arg(allObjectsTable, oraLit(owner), oraLit(item.node.object), oraLit(objType), extraSub),
        {2, 8192, 1024}, cancel);
    const QString verified = st.rows.isEmpty() ? QString{} : st.rows.front().value(0).toString().trimmed().toUpper();
    if (!execError.isEmpty()) {
        item.error = execError;
        item.succeeded = false;
        item.statusAfter = verified.isEmpty() ? QStringLiteral("INVALID") : verified;
    } else if (!verified.isEmpty() && verified != QLatin1String("VALID")) {
        item.error = QStringLiteral("服务器编译后对象仍处于无效状态");
        item.succeeded = false;
        item.statusAfter = verified;
    } else {
        item.succeeded = true;
        item.statusAfter = QStringLiteral("VALID");
    }
}

} // namespace

void compileNativeOracleBatchPass(
    Database &db,
    const ConnectionProfile &profile,
    QVector<BatchCompileItemResult> &items,
    const QVector<int> &indices,
    const Cancellation &cancel,
    const std::function<void(int done, int total, const BatchCompileItemResult &)> &onProgress,
    int totalCount,
    bool isRetryPass,
    bool &cancelled) {
    if (indices.isEmpty())
        return;
    const K driver = profile.driver;
    const QString allObjectsTable = (driver == K::YashanDb) ? QStringLiteral("SYS.ALL_OBJECTS")
                                                            : QStringLiteral("all_objects");
    const QString allErrorsTable = (driver == K::YashanDb) ? QStringLiteral("SYS.ALL_ERRORS")
                                                           : QStringLiteral("all_errors");

    struct Pending {
        int itemIdx = -1;
        QString owner;
        QString execError;
        qint64 elapsedMs = 0;
        bool alreadyDone = false;
        bool specOnly = false;
    };
    QVector<Pending> pending;
    pending.reserve(int(indices.size()));

    const bool supportsSpecCompile = usesOracleSql(driver) || driver == K::YashanDb;
    QSet<QString> explicitBodies;
    bool hasPackageSpecs = false;
    for (int idx : indices) {
        const auto &node = items[idx].node;
        const QString ownerKey = (ownerForNode(driver, node) + QLatin1Char('|') + node.object).toLower();
        if (node.kind == QLatin1String("packageBody"))
            explicitBodies.insert(ownerKey);
        else if (node.kind == QLatin1String("package") || node.kind == QLatin1String("packageSpec"))
            hasPackageSpecs = true;
    }

    // Two-phase package compilation: compile all package specifications before
    // compiling dependent routines or package bodies so mutual package-body
    // references resolve cleanly in a single pass.
    QHash<int, Pending> specPreResults;
    if (supportsSpecCompile && hasPackageSpecs && int(indices.size()) > 1) {
        for (int idx : indices) {
            if (cancel && cancel->load()) {
                cancelled = true;
                return;
            }
            const auto &node = items[idx].node;
            if (node.kind != QLatin1String("package") && node.kind != QLatin1String("packageSpec"))
                continue;
            const QString owner = ownerForNode(driver, node);
            const QString ownerKey = (owner + QLatin1Char('|') + node.object).toLower();
            const bool isSpecOnly = (node.kind == QLatin1String("packageSpec")) || explicitBodies.contains(ownerKey);
            QElapsedTimer specTimer;
            specTimer.start();
            QString specSql;
            QString specErr;
            try {
                const auto scoped = scopeDatabase(profile, node);
                CatalogNode specNode = node;
                specNode.kind = QStringLiteral("packageSpec");
                specSql = packageCompileSql(scoped, specNode);
                const auto res = db.execute(specSql, {}, cancel);
                if (res.cancelled || (cancel && cancel->load())) {
                    cancelled = true;
                    return;
                }
                specErr = res.error;
            } catch (const std::exception &exc) {
                if (cancel && cancel->load()) {
                    cancelled = true;
                    return;
                }
                specErr = QString::fromUtf8(exc.what());
            }
            if (isSpecOnly) {
                Pending pre;
                pre.itemIdx = idx;
                pre.owner = owner;
                pre.execError = specErr;
                pre.elapsedMs = specTimer.elapsed();
                pre.specOnly = true;
                items[idx].sql = specSql;
                specPreResults.insert(idx, pre);
            }
        }
    }

    // Phase 1: execute all ALTER ... COMPILE statements on the shared session.
    for (int idx : indices) {
        if (cancel && cancel->load()) {
            cancelled = true;
            return;
        }
        auto &item = items[idx];
        item.attempted = true;
        item.error.clear();
        item.diagnostics.clear();
        item.succeeded = false;
        const auto preIt = specPreResults.constFind(idx);
        if (preIt != specPreResults.cend()) {
            item.elapsedMs = preIt.value().elapsedMs;
            pending.push_back(preIt.value());
            continue;
        }
        Pending p;
        p.itemIdx = idx;
        p.owner = ownerForNode(driver, item.node);
        const QString ownerKey = (p.owner + QLatin1Char('|') + item.node.object).toLower();
        p.specOnly = supportsSpecCompile &&
            (item.node.kind == QLatin1String("packageSpec") ||
             (item.node.kind == QLatin1String("package") && explicitBodies.contains(ownerKey)));
        QElapsedTimer timer;
        timer.start();
        try {
            const auto scoped = scopeDatabase(profile, item.node);
            if (item.node.kind == QLatin1String("packageBody") && driver == K::Dameng) {
                item.sql = quesail::trText(QStringLiteral("-- 从目录源码重新应用达梦包体 %1")).arg(item.node.object);
                const auto def = readPackageDefinition(db, scoped, item.node, cancel);
                if (def.creationContext.value(QStringLiteral("wrapped")).toBool()) {
                    item.error = QStringLiteral("达梦包体源码不可读取，无法独立重编译。");
                    item.statusAfter = QStringLiteral("INVALID");
                    item.elapsedMs = timer.elapsed();
                    p.alreadyDone = true;
                    pending.push_back(p);
                    continue;
                }
                const QString stmt = preparePackageSql(def.sql, scoped, item.node, true);
                const auto res = db.executeDefinition(stmt, {}, cancel);
                if (res.cancelled || (cancel && cancel->load())) {
                    cancelled = true;
                    return;
                }
                p.execError = res.error;
            } else if (p.specOnly) {
                CatalogNode specNode = item.node;
                specNode.kind = QStringLiteral("packageSpec");
                item.sql = packageCompileSql(scoped, specNode);
                const auto res = db.execute(item.sql, {}, cancel);
                if (res.cancelled || (cancel && cancel->load())) {
                    cancelled = true;
                    return;
                }
                p.execError = res.error;
            } else {
                item.sql = catalogObjectChangeSql(scoped, item.node, CatalogObjectChange::Compile);
                const auto res = db.execute(item.sql, {}, cancel);
                if (res.cancelled || (cancel && cancel->load())) {
                    cancelled = true;
                    return;
                }
                p.execError = res.error;
            }
        } catch (const std::exception &exc) {
            if (cancel && cancel->load()) {
                cancelled = true;
                return;
            }
            p.execError = QString::fromUtf8(exc.what());
        }
        p.elapsedMs = timer.elapsed();
        item.elapsedMs = p.elapsedMs;
        pending.push_back(p);
    }

    // Phase 2: batched status & error verification grouped by owner (64 names/chunk).
    QHash<QString, QStringList> namesByOwner;
    QHash<QString, QSet<QString>> seenByOwner;
    for (const auto &p : pending) {
        if (p.alreadyDone)
            continue;
        const QString &nm = items[p.itemIdx].node.object;
        if (nm.isEmpty() || seenByOwner[p.owner].contains(nm))
            continue;
        seenByOwner[p.owner].insert(nm);
        namesByOwner[p.owner].push_back(nm);
    }

    QHash<QString, QString> statusMap;
    QHash<QString, QStringList> errorsMap;
    QSet<QString> statusFailedOwners;
    for (auto it = namesByOwner.cbegin(); it != namesByOwner.cend(); ++it) {
        const QString &owner = it.key();
        const QStringList &names = it.value();
        const QString ownerLit = oraLit(owner);
        const QString extraSub = (driver == K::Dameng) ? QString{} : QStringLiteral(" AND subobject_name IS NULL");
        for (int off = 0; off < int(names.size()); off += kCompileChunkSize) {
            if (cancel && cancel->load()) {
                cancelled = true;
                return;
            }
            QStringList chunk;
            const int end = std::min(off + kCompileChunkSize, int(names.size()));
            for (int k = off; k < end; ++k)
                chunk.push_back(oraLit(names.at(k)));
            const QString inList = chunk.join(QStringLiteral(", "));
            try {
                const auto st = db.execute(
                    QStringLiteral("SELECT object_type, object_name, status FROM %1 "
                                   "WHERE owner=%2 AND object_name IN (%3)%4")
                        .arg(allObjectsTable, ownerLit, inList, extraSub),
                    {2048, 4 * 1024 * 1024, 65536}, cancel);
                if (st.cancelled || (cancel && cancel->load())) {
                    cancelled = true;
                    return;
                }
                if (st.error.isEmpty() && !st.truncated && !st.cellTruncated) {
                    for (const auto &r : st.rows) {
                        const QString t = r.value(0).toString().trimmed().toUpper();
                        const QString nm = r.value(1).toString();
                        const QString s = r.value(2).toString().trimmed().toUpper();
                        if (!nm.isEmpty() && !t.isEmpty())
                            statusMap.insert(statusKey(owner, nm, t), s);
                    }
                } else {
                    statusFailedOwners.insert(owner);
                }
            } catch (const std::exception &) {
                if (cancel && cancel->load()) {
                    cancelled = true;
                    return;
                }
                statusFailedOwners.insert(owner);
            }

            if (supportsCompileErrorsView(driver)) {
                try {
                    const auto er = db.execute(
                        QStringLiteral("SELECT type, name, line, position, text FROM %1 "
                                       "WHERE owner=%2 AND name IN (%3) ORDER BY name, type, sequence")
                            .arg(allErrorsTable, ownerLit, inList),
                        {4096, 4 * 1024 * 1024, 65536}, cancel);
                    if (er.cancelled || (cancel && cancel->load())) {
                        cancelled = true;
                        return;
                    }
                    if (er.error.isEmpty() && !er.truncated && !er.cellTruncated) {
                        for (const auto &r : er.rows) {
                            const QString t = r.value(0).toString().trimmed().toUpper();
                            const QString nm = r.value(1).toString();
                            const int line = r.value(2).toInt();
                            const int col = r.value(3).toInt();
                            const QString text = r.value(4).toString().trimmed();
                            if (!nm.isEmpty() && !text.isEmpty()) {
                                errorsMap[statusKey(owner, nm, t)].push_back(
                                    QStringLiteral("Line %1, Col %2: %3").arg(line).arg(col).arg(text));
                            }
                        }
                    }
                } catch (const std::exception &) {
                    if (cancel && cancel->load()) {
                        cancelled = true;
                        return;
                    }
                }
            }
        }
    }

    // Phase 3: apply verified status & diagnostics and emit progress.
    for (int i = 0; i < int(pending.size()); ++i) {
        const auto &p = pending.at(i);
        auto &item = items[p.itemIdx];
        if (!p.alreadyDone) {
            const QString objType = oracleObjType(item.node.kind);
            if (item.node.kind == QLatin1String("package") && !p.specOnly) {
                QStringList diag;
                diag << errorsMap.value(statusKey(p.owner, item.node.object, QStringLiteral("PACKAGE")));
                diag << errorsMap.value(statusKey(p.owner, item.node.object, QStringLiteral("PACKAGE BODY")));
                item.diagnostics = diag.join(QLatin1Char('\n')).trimmed();
                if (statusFailedOwners.contains(p.owner)) {
                    applySingleFallbackStatus(db, driver, allObjectsTable, p.owner, item, p.execError, cancel);
                } else {
                    const QString specStatus = statusMap.value(
                        statusKey(p.owner, item.node.object, QStringLiteral("PACKAGE")), QStringLiteral("VALID"));
                    const auto bodyIt = statusMap.constFind(
                        statusKey(p.owner, item.node.object, QStringLiteral("PACKAGE BODY")));
                    const bool anyBodyInvalid = (bodyIt != statusMap.cend() && bodyIt.value() != QLatin1String("VALID"));
                    if (!p.execError.isEmpty()) {
                        item.error = p.execError;
                        item.succeeded = false;
                        item.statusAfter = specStatus != QLatin1String("VALID")
                            ? specStatus
                            : (anyBodyInvalid ? QStringLiteral("BODY_INVALID") : QStringLiteral("INVALID"));
                    } else if (specStatus != QLatin1String("VALID")) {
                        item.error = QStringLiteral("服务器编译后包头仍处于无效状态");
                        item.succeeded = false;
                        item.statusAfter = specStatus;
                    } else if (anyBodyInvalid) {
                        item.error = QStringLiteral("服务器编译后包体仍处于无效状态");
                        item.succeeded = false;
                        item.statusAfter = QStringLiteral("BODY_INVALID");
                    } else {
                        item.succeeded = true;
                        item.statusAfter = QStringLiteral("VALID");
                    }
                }
            } else {
                if (!objType.isEmpty())
                    item.diagnostics = errorsMap.value(statusKey(p.owner, item.node.object, objType)).join(QLatin1Char('\n')).trimmed();
                if (statusFailedOwners.contains(p.owner)) {
                    applySingleFallbackStatus(db, driver, allObjectsTable, p.owner, item, p.execError, cancel);
                } else {
                    const QString verified = statusMap.value(statusKey(p.owner, item.node.object, objType));
                    if (!p.execError.isEmpty()) {
                        item.error = p.execError;
                        item.succeeded = false;
                        item.statusAfter = verified.isEmpty() ? QStringLiteral("INVALID") : verified;
                    } else if (!verified.isEmpty() && verified != QLatin1String("VALID")) {
                        item.error = QStringLiteral("服务器编译后对象仍处于无效状态");
                        item.succeeded = false;
                        item.statusAfter = verified;
                    } else {
                        item.succeeded = true;
                        item.statusAfter = QStringLiteral("VALID");
                    }
                }
            }
        }
        if (onProgress)
            onProgress(isRetryPass ? totalCount : (i + 1), totalCount, item);
    }
}

namespace {
struct ScopeNamespaceCaps {
    bool hasDatabase = false;
    bool hasSchema = false;
};

ScopeNamespaceCaps scopeNamespaceCaps(DatabaseKind driver) {
    using K = DatabaseKind;
    if (driver == K::Firebird || driver == K::Access || driver == K::SQLite)
        return {false, false};
    if (isInterSystems(driver))
        return {true, true};
    if (isMySqlFamily(driver) || isAnalyticalMySql(driver) ||
        driver == K::GoldenDb || driver == K::TdSql)
        return {true, false};
    const bool sparkCatalog = usesSparkObjectDialect(driver);
    const bool postgresDbCatalogJdbc =
        driver == K::GaussDb || driver == K::Kingbase || driver == K::UxDb;
    const bool schemaAtRoot = driver != K::Kylin && !sparkCatalog &&
        (usesSchemaAtConnection(driver) || isManualJdbc(driver) ||
         driver == K::DuckDb || driver == K::IvorySql) &&
        !hasGaussDatabaseNode(driver) &&
        driver != K::Snowflake && driver != K::DatabricksSql && !postgresDbCatalogJdbc;
    if (schemaAtRoot)
        return {false, true};
    const bool hasSchema = isSpanner(driver) || driver == K::KwDb || driver == K::Kylin ||
        sparkCatalog || usesNativePostgres(driver) || isTrinoFamily(driver) ||
        driver == K::SQLServer || hasGaussDatabaseNode(driver) || postgresDbCatalogJdbc ||
        driver == K::Snowflake || driver == K::DatabricksSql || isGenericJdbc(driver);
    return {true, hasSchema};
}

int scopeCompileOrderRank(const QString &kind) {
    if (kind == QLatin1String("package")) return 0;
    if (kind == QLatin1String("view")) return 1;
    if (kind == QLatin1String("materializedView")) return 2;
    if (kind == QLatin1String("function")) return 3;
    if (kind == QLatin1String("procedure")) return 4;
    if (kind == QLatin1String("packageBody")) return 5;
    if (kind == QLatin1String("trigger")) return 6;
    return 7;
}

QString oracleTypeToKind(const QString &objType) {
    if (objType == QLatin1String("VIEW")) return QStringLiteral("view");
    if (objType == QLatin1String("MATERIALIZED VIEW")) return QStringLiteral("materializedView");
    if (objType == QLatin1String("FUNCTION") || objType == QLatin1String("UDF")) return QStringLiteral("function");
    if (objType == QLatin1String("PROCEDURE")) return QStringLiteral("procedure");
    if (objType == QLatin1String("TRIGGER")) return QStringLiteral("trigger");
    if (objType == QLatin1String("PACKAGE")) return QStringLiteral("package");
    if (objType == QLatin1String("PACKAGE BODY")) return QStringLiteral("packageBody");
    return {};
}

QString normalizeScopeFolderLocal(const QString &folderKind) {
    if (folderKind == QLatin1String("view") || folderKind == QLatin1String("views")) return QStringLiteral("views");
    if (folderKind == QLatin1String("materializedView") || folderKind == QLatin1String("materializedViews")) return QStringLiteral("materializedViews");
    if (folderKind == QLatin1String("function") || folderKind == QLatin1String("functions")) return QStringLiteral("functions");
    if (folderKind == QLatin1String("procedure") || folderKind == QLatin1String("procedures")) return QStringLiteral("procedures");
    if (folderKind == QLatin1String("trigger") || folderKind == QLatin1String("triggers")) return QStringLiteral("triggers");
    if (folderKind == QLatin1String("package") || folderKind == QLatin1String("packages") || folderKind == QLatin1String("packageBody")) return QStringLiteral("packages");
    return {};
}

CompilableObjectListResult loadOracleFamilyAllSchemas(
    Database &db, const ConnectionProfile &profile, const QString &database,
    const QString &folderKind, bool onlyInvalid, bool includeSystem, const Cancellation &cancel) {
    CompilableObjectListResult out;
    const K driver = profile.driver;
    const QString folderFilter = normalizeScopeFolderLocal(folderKind);
    QStringList types;
    const auto addIf = [&](const QString &nodeKind, const QString &sqlType) {
        if (supportsObjectCompile(driver, nodeKind))
            types << QStringLiteral("'%1'").arg(sqlType);
    };
    if (folderFilter.isEmpty()) {
        addIf(QStringLiteral("view"), QStringLiteral("VIEW"));
        if (driver != K::Dameng)
            addIf(QStringLiteral("materializedView"), QStringLiteral("MATERIALIZED VIEW"));
        addIf(QStringLiteral("function"), QStringLiteral("FUNCTION"));
        if (driver == K::YashanDb)
            addIf(QStringLiteral("function"), QStringLiteral("UDF"));
        addIf(QStringLiteral("procedure"), QStringLiteral("PROCEDURE"));
        addIf(QStringLiteral("trigger"), QStringLiteral("TRIGGER"));
        addIf(QStringLiteral("package"), QStringLiteral("PACKAGE"));
        addIf(QStringLiteral("packageBody"), QStringLiteral("PACKAGE BODY"));
    } else if (folderFilter == QLatin1String("views")) {
        addIf(QStringLiteral("view"), QStringLiteral("VIEW"));
    } else if (folderFilter == QLatin1String("materializedViews")) {
        addIf(QStringLiteral("materializedView"),
              driver == K::Dameng ? QStringLiteral("VIEW") : QStringLiteral("MATERIALIZED VIEW"));
    } else if (folderFilter == QLatin1String("functions")) {
        addIf(QStringLiteral("function"), QStringLiteral("FUNCTION"));
        if (driver == K::YashanDb)
            addIf(QStringLiteral("function"), QStringLiteral("UDF"));
    } else if (folderFilter == QLatin1String("procedures")) {
        addIf(QStringLiteral("procedure"), QStringLiteral("PROCEDURE"));
    } else if (folderFilter == QLatin1String("triggers")) {
        addIf(QStringLiteral("trigger"), QStringLiteral("TRIGGER"));
    } else if (folderFilter == QLatin1String("packages")) {
        addIf(QStringLiteral("package"), QStringLiteral("PACKAGE"));
        addIf(QStringLiteral("packageBody"), QStringLiteral("PACKAGE BODY"));
    }
    if (types.isEmpty())
        return out;

    QString sql;
    if (driver == K::Dameng) {
        QString extraFilter;
        if (folderFilter == QLatin1String("views"))
            extraFilter = QStringLiteral(" AND NOT EXISTS (SELECT 1 FROM sys.vsysobjects mv WHERE mv.id=o.object_id AND BITAND(mv.info1,512)>0)");
        else if (folderFilter == QLatin1String("materializedViews"))
            extraFilter = QStringLiteral(" AND EXISTS (SELECT 1 FROM sys.vsysobjects mv WHERE mv.id=o.object_id AND BITAND(mv.info1,512)>0)");
        sql = QStringLiteral(
                  "SELECT o.owner, o.object_name, "
                  "CASE WHEN o.object_type='VIEW' AND EXISTS (SELECT 1 FROM sys.vsysobjects mv "
                  "WHERE mv.id=o.object_id AND BITAND(mv.info1,512)>0) "
                  "THEN 'MATERIALIZED VIEW' ELSE o.object_type END AS resolved_type, "
                  "o.status FROM sys.all_objects o "
                  "WHERE o.object_type IN (%1)%2%3 "
                  "ORDER BY o.owner, CASE o.object_type WHEN 'PACKAGE' THEN 0 WHEN 'VIEW' THEN 1 WHEN 'FUNCTION' THEN 2 "
                  "WHEN 'PROCEDURE' THEN 3 WHEN 'PACKAGE BODY' THEN 4 WHEN 'TRIGGER' THEN 5 ELSE 6 END, o.object_name")
                  .arg(types.join(QLatin1Char(',')),
                       onlyInvalid ? QStringLiteral(" AND o.status<>'VALID'") : QString{},
                       extraFilter);
    } else {
        const QString table = driver == K::YashanDb ? QStringLiteral("SYS.ALL_OBJECTS")
                                                    : QStringLiteral("all_objects");
        sql = QStringLiteral(
                  "SELECT owner, object_name, object_type, status FROM %1 "
                  "WHERE subobject_name IS NULL AND object_type IN (%2)%3 "
                  "ORDER BY owner, CASE object_type WHEN 'PACKAGE' THEN 0 WHEN 'VIEW' THEN 1 WHEN 'FUNCTION' THEN 2 "
                  "WHEN 'PROCEDURE' THEN 3 WHEN 'PACKAGE BODY' THEN 4 WHEN 'TRIGGER' THEN 5 "
                  "WHEN 'MATERIALIZED VIEW' THEN 6 ELSE 7 END, object_name")
                  .arg(table,
                       types.join(QLatin1Char(',')),
                       onlyInvalid ? QStringLiteral(" AND status<>'VALID'") : QString{});
    }
    const auto res = db.execute(sql, {8192, 8 * 1024 * 1024, 32768}, cancel);
    out.cancelled = res.cancelled || (cancel && cancel->load());
    out.truncated = res.truncated || res.cellTruncated;
    if (!res.error.isEmpty() || out.cancelled) {
        out.error = res.error;
        return out;
    }
    for (const auto &row : res.rows) {
        const QString owner = row.value(0).toString();
        const QString objName = row.value(1).toString();
        const QString objType = row.value(2).toString().trimmed().toUpper();
        const QString status = row.value(3).toString().trimmed().toUpper();
        const QString nodeKind = oracleTypeToKind(objType);
        if (owner.isEmpty() || objName.isEmpty() || nodeKind.isEmpty())
            continue;
        CatalogNode node;
        node.kind = nodeKind;
        node.name = nodeKind == QLatin1String("packageBody")
            ? QStringLiteral("%1 (BODY)").arg(objName)
            : objName;
        node.object = objName;
        node.database = database;
        node.schema = owner;
        node.expandable = (nodeKind == QLatin1String("view") || nodeKind == QLatin1String("materializedView") ||
                           nodeKind == QLatin1String("package"));
        if (!status.isEmpty())
            node.tableProperties[QStringLiteral("objectStatus")] = status;
        node.detail = formatOracleObjectStatusDetail(objType, status);
        if (!supportsObjectCompile(driver, node.kind))
            continue;
        if (!includeSystem && isSystemCatalogNode(driver, node))
            continue;
        if (onlyInvalid && catalogObjectHealth(node) == CatalogObjectHealth::Normal)
            continue;
        out.objects.push_back({std::move(node), status.isEmpty() ? QStringLiteral("VALID") : status, objType});
    }
    return out;
}

QString compilableEntryKey(const CompilableObjectEntry &entry) {
    return entry.node.database + QLatin1Char('|') + entry.node.schema + QLatin1Char('|') +
           entry.node.kind + QLatin1Char('|') + entry.node.object + QLatin1Char('|') + entry.node.key;
}
} // namespace

CompilableObjectListResult loadCompilableObjectsInScope(
    const ConnectionProfile &profile,
    const QString &database,
    const QStringList &schemas,
    const QString &folderKind,
    bool onlyInvalid,
    bool includeSystem,
    const Cancellation &cancel) {
    CompilableObjectListResult out;
    if (!supportsBatchCompile(profile.driver))
        return out;
    if (cancel && cancel->load()) {
        out.cancelled = true;
        return out;
    }

    QStringList cleanSchemas;
    QSet<QString> seenSchemaLower;
    for (const QString &raw : schemas) {
        const QString trimmed = raw.trimmed();
        const QString lower = trimmed.toLower();
        if (trimmed.isEmpty() || seenSchemaLower.contains(lower))
            continue;
        seenSchemaLower.insert(lower);
        cleanSchemas << trimmed;
    }

    const K driver = profile.driver;
    const ScopeNamespaceCaps caps = scopeNamespaceCaps(driver);
    const QString trimmedDb = database.trimmed();
    QSet<QString> seenObjects;
    constexpr int kMaxMergedObjects = 8192;

    const auto appendBatch = [&](const CompilableObjectListResult &part) {
        out.cancelled |= part.cancelled;
        out.truncated |= part.truncated;
        if (!part.error.isEmpty() && out.error.isEmpty())
            out.error = part.error;
        for (const auto &entry : part.objects) {
            if (int(out.objects.size()) >= kMaxMergedObjects) {
                out.truncated = true;
                break;
            }
            const QString key = compilableEntryKey(entry);
            if (seenObjects.contains(key))
                continue;
            seenObjects.insert(key);
            out.objects.push_back(entry);
        }
    };

    const auto loadWithinDatabase = [&](const QString &dbName) {
        auto scopedProfile = profile;
        if (!dbName.isEmpty() && !usesSchemaAtConnection(driver))
            scopedProfile.database = dbName;
        auto db = connectDatabase(scopedProfile);
        if (!caps.hasSchema) {
            appendBatch(loadCompilableObjects(*db, scopedProfile, dbName, QString{},
                                              folderKind, onlyInvalid, includeSystem, cancel));
            return;
        }
        if (cleanSchemas.size() == 1) {
            appendBatch(loadCompilableObjects(*db, scopedProfile, dbName, cleanSchemas.first(),
                                              folderKind, onlyInvalid, includeSystem, cancel));
            return;
        }
        if (cleanSchemas.isEmpty() &&
            (usesOracleSql(driver) || driver == K::Dameng || driver == K::YashanDb)) {
            appendBatch(loadOracleFamilyAllSchemas(*db, scopedProfile, dbName,
                                                   folderKind, onlyInvalid, includeSystem, cancel));
            return;
        }

        QStringList effectiveSchemas = cleanSchemas;
        if (effectiveSchemas.isEmpty()) {
            CatalogNode parent;
            parent.kind = caps.hasDatabase ? QStringLiteral("database") : QStringLiteral("connection");
            parent.name = caps.hasDatabase ? dbName : scopedProfile.name;
            parent.database = caps.hasDatabase ? dbName : QString{};
            parent.expandable = true;
            const auto cat = loadCatalog(*db, scopedProfile, parent, cancel);
            out.cancelled |= cat.cancelled || (cancel && cancel->load());
            if (!cat.error.isEmpty() && out.error.isEmpty())
                out.error = cat.error;
            if (out.cancelled)
                return;
            for (const auto &ns : cat.nodes) {
                if (ns.kind != QLatin1String("schema") || ns.name.isEmpty())
                    continue;
                if (!includeSystem && isSystemCatalogNode(driver, ns))
                    continue;
                effectiveSchemas << ns.name;
            }
        }
        for (const QString &sch : effectiveSchemas) {
            if (cancel && cancel->load()) {
                out.cancelled = true;
                return;
            }
            if (int(out.objects.size()) >= kMaxMergedObjects) {
                out.truncated = true;
                return;
            }
            appendBatch(loadCompilableObjects(*db, scopedProfile, dbName, sch,
                                              folderKind, onlyInvalid, includeSystem, cancel));
            if (out.cancelled)
                return;
        }
    };

    try {
        if (caps.hasDatabase && trimmedDb.isEmpty()) {
            QStringList targetDbs;
            {
                auto db = connectDatabase(profile);
                CatalogNode connNode;
                connNode.kind = QStringLiteral("connection");
                connNode.name = profile.name;
                connNode.expandable = true;
                const auto cat = loadCatalog(*db, profile, connNode, cancel);
                out.cancelled |= cat.cancelled || (cancel && cancel->load());
                if (!cat.error.isEmpty() && out.error.isEmpty())
                    out.error = cat.error;
                if (!out.cancelled) {
                    for (const auto &ns : cat.nodes) {
                        if (ns.kind != QLatin1String("database") || ns.name.isEmpty())
                            continue;
                        if (!includeSystem && isSystemCatalogNode(driver, ns))
                            continue;
                        targetDbs << ns.name;
                    }
                }
            }
            if (out.cancelled)
                return out;
            if (targetDbs.isEmpty() && !profile.database.isEmpty())
                targetDbs << profile.database;
            for (const QString &dbName : targetDbs) {
                if (cancel && cancel->load()) {
                    out.cancelled = true;
                    break;
                }
                if (int(out.objects.size()) >= kMaxMergedObjects) {
                    out.truncated = true;
                    break;
                }
                try {
                    loadWithinDatabase(dbName);
                } catch (const std::exception &exc) {
                    if (cancel && cancel->load()) {
                        out.cancelled = true;
                        break;
                    }
                    if (out.error.isEmpty())
                        out.error = QString::fromUtf8(exc.what());
                }
            }
        } else {
            loadWithinDatabase(trimmedDb);
        }
    } catch (const std::exception &exc) {
        if (cancel && cancel->load())
            out.cancelled = true;
        else if (out.error.isEmpty())
            out.error = QString::fromUtf8(exc.what());
    }

    std::stable_sort(out.objects.begin(), out.objects.end(),
                     [](const CompilableObjectEntry &a, const CompilableObjectEntry &b) {
                         const int dbCmp = a.node.database.compare(b.node.database, Qt::CaseInsensitive);
                         if (dbCmp != 0)
                             return dbCmp < 0;
                         const int schCmp = a.node.schema.compare(b.node.schema, Qt::CaseInsensitive);
                         if (schCmp != 0)
                             return schCmp < 0;
                         const int ra = scopeCompileOrderRank(a.node.kind);
                         const int rb = scopeCompileOrderRank(b.node.kind);
                         if (ra != rb)
                             return ra < rb;
                         return a.node.object.compare(b.node.object, Qt::CaseInsensitive) < 0;
                     });
    return out;
}

} // namespace quesail
