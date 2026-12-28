// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "batch_compile_fast.hpp"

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
    };
    QVector<Pending> pending;
    pending.reserve(int(indices.size()));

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
        Pending p;
        p.itemIdx = idx;
        p.owner = ownerForNode(driver, item.node);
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
                    {2048, 65536, 4 * 1024 * 1024}, cancel);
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
                        {4096, 65536, 4 * 1024 * 1024}, cancel);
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
            if (item.node.kind == QLatin1String("package")) {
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

} // namespace quesail
