// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "namespace_rename_internal.hpp"

#include "quesail/database_clone.hpp"
#include "quesail/i18n.hpp"

#include <QPair>
#include <QRegularExpression>
#include <QSet>
#include <QVector>
#include <algorithm>

namespace quesail::ns_rename_internal {

namespace {

void reportProgress(const TaskContext &task,
                    const QString &phase,
                    int done,
                    int total,
                    int pct) {
    if (!task.report)
        return;
    TaskProgress p;
    p.phase = phase;
    p.done = done;
    p.total = total;
    p.unit = TaskUnit::Items;
    p.percentOverride = pct;
    task.report(p);
}

QString normalizeCreateRoutineBody(const QString &ddl,
                                   const QString &oldDb,
                                   const QString &newDb,
                                   DatabaseKind kind,
                                   bool rewriteRefs,
                                   bool stripDefiner,
                                   int *rewritesOut) {
    QString out = ddl;
    if (stripDefiner)
        out = stripDefinerClause(out);
    if (rewriteRefs) {
        int hits = 0;
        out = rewriteNamespaceQualifierInSql(out, kind, oldDb, newDb, &hits);
        if (rewritesOut)
            *rewritesOut += hits;
    }
    return out;
}

QString extractMysqlCreateDatabaseClause(Database &db,
                                         DatabaseKind kind,
                                         const QString &oldDb,
                                         const QString &newDb,
                                         const Cancellation &cancel) {
    const QString qOld = quoteIdent(oldDb, kind);
    const QString qNew = quoteIdent(newDb, kind);
    const auto res = db.execute(QStringLiteral("SHOW CREATE DATABASE %1").arg(qOld), renameMetaLimits(), cancel);
    if (res.error.isEmpty() && !res.rows.isEmpty() && res.rows.front().size() >= 2) {
        QString ddl = res.rows.front().value(1).toString().trimmed();
        // Extract charset/collation options after the database name.
        static const QRegularExpression reCharset(
            QStringLiteral("DEFAULT\\s+CHARACTER\\s+SET\\s+[A-Za-z0-9_]+(?:\\s+COLLATE\\s+[A-Za-z0-9_]+)?"),
            QRegularExpression::CaseInsensitiveOption);
        static const QRegularExpression reAltCharset(
            QStringLiteral("CHARACTER\\s+SET\\s+[A-Za-z0-9_]+(?:\\s+COLLATE\\s+[A-Za-z0-9_]+)?"),
            QRegularExpression::CaseInsensitiveOption);
        auto m = reCharset.match(ddl);
        if (!m.hasMatch())
            m = reAltCharset.match(ddl);
        if (m.hasMatch())
            return QStringLiteral("CREATE DATABASE %1 %2;").arg(qNew, m.captured(0));
    }
    return QStringLiteral("CREATE DATABASE %1;").arg(qNew);
}

} // namespace

QStringList collectMysqlDatabaseGrants(Database &db,
                                       const QString &oldDb,
                                       const QString &newDb,
                                       const Cancellation &cancel) {
    QStringList out;
    const QString oldLit = escapeLiteral(oldDb);
    QSet<QString> grantees;
    const QStringList queries = QStringList{
        QStringLiteral("SELECT DISTINCT GRANTEE FROM information_schema.SCHEMA_PRIVILEGES WHERE TABLE_SCHEMA = %1").arg(oldLit),
        QStringLiteral("SELECT DISTINCT GRANTEE FROM information_schema.TABLE_PRIVILEGES WHERE TABLE_SCHEMA = %1").arg(oldLit),
        QStringLiteral("SELECT DISTINCT GRANTEE FROM information_schema.COLUMN_PRIVILEGES WHERE TABLE_SCHEMA = %1").arg(oldLit),
        QStringLiteral("SELECT DISTINCT CONCAT(QUOTE(User), '@', QUOTE(Host)) FROM mysql.procs_priv WHERE Db = %1").arg(oldLit)
    };
    for (int i = 0; i < int(queries.size()); ++i) {
        const auto res = db.execute(queries[i], renameMetaLimits(), cancel);
        if (!res.error.isEmpty())
            continue;
        for (const auto &row : res.rows) {
            if (i == 3) {
                // mysql.procs_priv has User/Host if queried differently, skip non-GRANTEE format
                const QString g = row.value(0).toString().trimmed();
                if (!g.isEmpty())
                    grantees.insert(g);
            } else {
                const QString g = row.value(0).toString().trimmed();
                if (!g.isEmpty())
                    grantees.insert(g);
            }
        }
    }

    const QString oldBacktick = QStringLiteral("`%1`.").arg(oldDb);
    const QString newBacktick = QStringLiteral("`%1`.").arg(newDb);
    const QString oldBare = oldDb + QLatin1Char('.');
    QSet<QString> seenGrants;

    for (const QString &grantee : grantees) {
        const auto showRes = db.execute(QStringLiteral("SHOW GRANTS FOR %1").arg(grantee), renameMetaLimits(), cancel);
        if (!showRes.error.isEmpty())
            continue;
        for (const auto &gRow : showRes.rows) {
            const QString line = gRow.value(0).toString();
            QString rewritten = line;
            if (rewritten.contains(oldBacktick, Qt::CaseInsensitive)) {
                rewritten.replace(oldBacktick, newBacktick, Qt::CaseInsensitive);
            } else if (rewritten.contains(QLatin1String(" ON ") + oldBare, Qt::CaseInsensitive)) {
                rewritten.replace(QLatin1String(" ON ") + oldBare,
                                  QLatin1String(" ON ") + newBacktick, Qt::CaseInsensitive);
            } else {
                continue;
            }
            if (!rewritten.endsWith(QLatin1Char(';')))
                rewritten += QLatin1Char(';');
            if (!seenGrants.contains(rewritten)) {
                seenGrants.insert(rewritten);
                out.push_back(rewritten);
            }
        }
    }
    return out;
}

QStringList collectMysqlCrossDbFkRepairSqls(Database &db,
                                            const QString &oldDb,
                                            const QString &newDb,
                                            DatabaseKind kind,
                                            const Cancellation &cancel) {
    QStringList out;
    const QString oldLit = escapeLiteral(oldDb);
    const auto res = db.execute(
        QStringLiteral(
            "SELECT k.TABLE_SCHEMA, k.TABLE_NAME, k.CONSTRAINT_NAME, "
            "GROUP_CONCAT(k.COLUMN_NAME ORDER BY k.ORDINAL_POSITION SEPARATOR ','), "
            "k.REFERENCED_TABLE_SCHEMA, k.REFERENCED_TABLE_NAME, "
            "GROUP_CONCAT(k.REFERENCED_COLUMN_NAME ORDER BY k.ORDINAL_POSITION SEPARATOR ','), "
            "rc.UPDATE_RULE, rc.DELETE_RULE "
            "FROM information_schema.KEY_COLUMN_USAGE k "
            "JOIN information_schema.REFERENTIAL_CONSTRAINTS rc "
            "ON k.CONSTRAINT_SCHEMA = rc.CONSTRAINT_SCHEMA AND k.CONSTRAINT_NAME = rc.CONSTRAINT_NAME "
            "AND k.TABLE_NAME = rc.TABLE_NAME "
            "WHERE k.REFERENCED_TABLE_SCHEMA IS NOT NULL AND ("
            "(k.TABLE_SCHEMA = %1 AND k.REFERENCED_TABLE_SCHEMA <> %1) OR "
            "(k.REFERENCED_TABLE_SCHEMA = %1 AND k.TABLE_SCHEMA <> %1)) "
            "GROUP BY k.TABLE_SCHEMA, k.TABLE_NAME, k.CONSTRAINT_NAME, "
            "k.REFERENCED_TABLE_SCHEMA, k.REFERENCED_TABLE_NAME, rc.UPDATE_RULE, rc.DELETE_RULE "
            "ORDER BY k.TABLE_SCHEMA, k.TABLE_NAME, k.CONSTRAINT_NAME").arg(oldLit),
        renameMetaLimits(), cancel);
    if (!res.error.isEmpty())
        return out;
    for (const auto &row : res.rows) {
        QString srcSchema = row.value(0).toString();
        const QString srcTbl = row.value(1).toString();
        const QString fkName = row.value(2).toString();
        const QStringList srcCols = row.value(3).toString().split(QLatin1Char(','), Qt::SkipEmptyParts);
        QString refSchema = row.value(4).toString();
        const QString refTbl = row.value(5).toString();
        const QStringList refCols = row.value(6).toString().split(QLatin1Char(','), Qt::SkipEmptyParts);
        const QString onUpdate = row.value(7).toString().trimmed();
        const QString onDelete = row.value(8).toString().trimmed();
        if (srcSchema.compare(oldDb, Qt::CaseInsensitive) == 0)
            srcSchema = newDb;
        if (refSchema.compare(oldDb, Qt::CaseInsensitive) == 0)
            refSchema = newDb;
        QStringList qSrcCols;
        for (const QString &c : srcCols)
            qSrcCols.push_back(quoteIdent(c, kind));
        QStringList qRefCols;
        for (const QString &c : refCols)
            qRefCols.push_back(quoteIdent(c, kind));
        const QString qFk = quoteIdent(fkName, kind);
        out.push_back(QStringLiteral("ALTER TABLE %1.%2 DROP FOREIGN KEY %3;")
                          .arg(quoteIdent(srcSchema, kind), quoteIdent(srcTbl, kind), qFk));
        QString addSql = QStringLiteral("ALTER TABLE %1.%2 ADD CONSTRAINT %3 FOREIGN KEY (%4) REFERENCES %5.%6 (%7)")
                             .arg(quoteIdent(srcSchema, kind), quoteIdent(srcTbl, kind), qFk,
                                  qSrcCols.join(QStringLiteral(", ")),
                                  quoteIdent(refSchema, kind), quoteIdent(refTbl, kind),
                                  qRefCols.join(QStringLiteral(", ")));
        if (!onDelete.isEmpty() && onDelete.compare(QLatin1String("NO ACTION"), Qt::CaseInsensitive) != 0)
            addSql += QStringLiteral(" ON DELETE %1").arg(onDelete);
        if (!onUpdate.isEmpty() && onUpdate.compare(QLatin1String("NO ACTION"), Qt::CaseInsensitive) != 0)
            addSql += QStringLiteral(" ON UPDATE %1").arg(onUpdate);
        out.push_back(addSql + QLatin1Char(';'));
    }
    return out;
}

NamespaceRenameReport executeMysqlFastMoveRename(const NamespaceRenameRequest &request,
                                                 const TaskContext &task) {
    NamespaceRenameReport report;
    report.strategyUsed = NamespaceRenameStrategy::MysqlFastMove;
    report.oldName = request.oldName.trimmed();
    report.newName = request.newName.trimmed();

    const DatabaseKind kind = request.profile.driver;
    const QString oldDb = report.oldName;
    const QString newDb = report.newName;
    const QString qOld = quoteIdent(oldDb, kind);
    const QString qNew = quoteIdent(newDb, kind);
    const QString oldLit = escapeLiteral(oldDb);
    const auto lim = renameMetaLimits();

    std::unique_ptr<Database> db;
    try {
        db = connectDatabase(adminProfileForNamespace(request.profile, NamespaceKind::Database, oldDb));
    } catch (const std::exception &e) {
        recordStep(report, trText("连接"), oldDb, false, false, 0, QString::fromUtf8(e.what()));
        return report;
    }

    // Step 1: Collect metadata before any mutation
    reportProgress(task, trText("读取源库元数据"), 0, 6, 10);
    const auto existsRes = db->execute(
        QStringLiteral("SELECT SCHEMA_NAME FROM information_schema.SCHEMATA WHERE SCHEMA_NAME = %1")
            .arg(escapeLiteral(newDb)), lim, task.cancel);
    if (!existsRes.error.isEmpty()) {
        recordStep(report, trText("预检"), newDb, false, false, 0, existsRes.error);
        return report;
    }
    if (!existsRes.rows.isEmpty()) {
        recordStep(report, trText("预检"), newDb, false, false, 0,
                   trText("目标数据库已存在：%1").arg(newDb));
        return report;
    }

    QStringList baseTables;
    const auto tblRes = db->execute(
        QStringLiteral("SELECT TABLE_NAME FROM information_schema.TABLES "
                       "WHERE TABLE_SCHEMA = %1 AND TABLE_TYPE = 'BASE TABLE' ORDER BY TABLE_NAME")
            .arg(oldLit), lim, task.cancel);
    if (!tblRes.error.isEmpty()) {
        recordStep(report, trText("读取表清单"), oldDb, false, false, 0, tblRes.error);
        return report;
    }
    for (const auto &row : tblRes.rows)
        baseTables.push_back(row.value(0).toString());

    struct ObjectBackup {
        QString type; // VIEW, TRIGGER, PROCEDURE, FUNCTION, EVENT
        QString name;
        QString ddl;
        QString sqlMode;
    };
    QVector<ObjectBackup> views;
    QVector<QPair<QString, QString>> viewPairs;
    const auto viewListRes = db->execute(
        QStringLiteral("SELECT TABLE_NAME FROM information_schema.VIEWS WHERE TABLE_SCHEMA = %1 ORDER BY TABLE_NAME")
            .arg(oldLit), lim, task.cancel);
    if (viewListRes.error.isEmpty()) {
        for (const auto &row : viewListRes.rows) {
            const QString vName = row.value(0).toString();
            const auto vDdlRes = db->execute(
                QStringLiteral("SHOW CREATE VIEW %1.%2").arg(qOld, quoteIdent(vName, kind)), lim, task.cancel);
            if (vDdlRes.error.isEmpty() && !vDdlRes.rows.isEmpty()) {
                const QString ddl = vDdlRes.rows.front().value(1).toString();
                views.push_back({QStringLiteral("VIEW"), vName, ddl, QString()});
                viewPairs.push_back({vName, ddl});
            }
        }
    }

    QVector<ObjectBackup> triggers;
    const auto trgListRes = db->execute(
        QStringLiteral("SELECT TRIGGER_NAME FROM information_schema.TRIGGERS WHERE TRIGGER_SCHEMA = %1 ORDER BY TRIGGER_NAME")
            .arg(oldLit), lim, task.cancel);
    if (trgListRes.error.isEmpty()) {
        for (const auto &row : trgListRes.rows) {
            const QString tName = row.value(0).toString();
            const auto tDdlRes = db->execute(
                QStringLiteral("SHOW CREATE TRIGGER %1.%2").arg(qOld, quoteIdent(tName, kind)), lim, task.cancel);
            const QString ddl = (tDdlRes.error.isEmpty() && !tDdlRes.rows.isEmpty() && tDdlRes.rows.front().size() >= 3)
                ? tDdlRes.rows.front().value(2).toString().trimmed() : QString();
            const QString sqlMode = (!tDdlRes.rows.isEmpty() && tDdlRes.rows.front().size() >= 2)
                ? tDdlRes.rows.front().value(1).toString().trimmed() : QString();
            if (ddl.isEmpty()) {
                recordStep(report, trText("触发器"), tName, true, true, 0,
                           trText("无法读取对象定义（可能缺少 SHOW_ROUTINE 或查看权限），已跳过重建。"));
            } else {
                triggers.push_back({QStringLiteral("TRIGGER"), tName, ddl, sqlMode});
            }
        }
    }

    QVector<ObjectBackup> routines;
    const auto routListRes = db->execute(
        QStringLiteral("SELECT ROUTINE_TYPE, ROUTINE_NAME FROM information_schema.ROUTINES WHERE ROUTINE_SCHEMA = %1 ORDER BY ROUTINE_TYPE, ROUTINE_NAME")
            .arg(oldLit), lim, task.cancel);
    if (routListRes.error.isEmpty()) {
        for (const auto &row : routListRes.rows) {
            const QString rType = row.value(0).toString().toUpper();
            const QString rName = row.value(1).toString();
            const auto rDdlRes = db->execute(
                QStringLiteral("SHOW CREATE %1 %2.%3").arg(rType, qOld, quoteIdent(rName, kind)), lim, task.cancel);
            const QString ddl = (rDdlRes.error.isEmpty() && !rDdlRes.rows.isEmpty() && rDdlRes.rows.front().size() >= 3)
                ? rDdlRes.rows.front().value(2).toString().trimmed() : QString();
            const QString sqlMode = (!rDdlRes.rows.isEmpty() && rDdlRes.rows.front().size() >= 2)
                ? rDdlRes.rows.front().value(1).toString().trimmed() : QString();
            if (ddl.isEmpty()) {
                recordStep(report, rType == QLatin1String("FUNCTION") ? trText("函数") : trText("存储过程"),
                           rName, true, true, 0,
                           trText("无法读取对象定义（可能缺少 SHOW_ROUTINE 或查看权限），已跳过重建。"));
            } else {
                routines.push_back({rType, rName, ddl, sqlMode});
            }
        }
    }

    QVector<ObjectBackup> events;
    const auto evtListRes = db->execute(
        QStringLiteral("SELECT EVENT_NAME FROM information_schema.EVENTS WHERE EVENT_SCHEMA = %1 ORDER BY EVENT_NAME")
            .arg(oldLit), lim, task.cancel);
    if (evtListRes.error.isEmpty()) {
        for (const auto &row : evtListRes.rows) {
            const QString eName = row.value(0).toString();
            const auto eDdlRes = db->execute(
                QStringLiteral("SHOW CREATE EVENT %1.%2").arg(qOld, quoteIdent(eName, kind)), lim, task.cancel);
            const QString ddl = (eDdlRes.error.isEmpty() && !eDdlRes.rows.isEmpty() && eDdlRes.rows.front().size() >= 4)
                ? eDdlRes.rows.front().value(3).toString().trimmed() : QString();
            const QString sqlMode = (!eDdlRes.rows.isEmpty() && eDdlRes.rows.front().size() >= 2)
                ? eDdlRes.rows.front().value(1).toString().trimmed() : QString();
            if (ddl.isEmpty()) {
                recordStep(report, trText("事件"), eName, true, true, 0,
                           trText("无法读取对象定义（可能缺少 SHOW_ROUTINE 或查看权限），已跳过重建。"));
            } else {
                events.push_back({QStringLiteral("EVENT"), eName, ddl, sqlMode});
            }
        }
    }

    const QStringList grantSqls = request.migrateGrants
        ? collectMysqlDatabaseGrants(*db, oldDb, newDb, task.cancel)
        : QStringList{};
    const QStringList fkRepairSqls = collectMysqlCrossDbFkRepairSqls(*db, oldDb, newDb, kind, task.cancel);

    QString originalSqlMode;
    const auto modeRes = db->execute(QStringLiteral("SELECT @@SESSION.sql_mode"), lim, task.cancel);
    if (modeRes.error.isEmpty() && !modeRes.rows.isEmpty())
        originalSqlMode = modeRes.rows.front().value(0).toString();
    auto execWithSqlMode = [&](const QString &sqlMode, const QString &stmt) {
        if (!sqlMode.isEmpty() && sqlMode != originalSqlMode) {
            db->execute(QStringLiteral("SET SESSION sql_mode = %1;").arg(escapeLiteral(sqlMode)), lim, nullptr);
            const auto r = db->execute(stmt, lim, task.cancel);
            db->execute(QStringLiteral("SET SESSION sql_mode = %1;").arg(escapeLiteral(originalSqlMode)), lim, nullptr);
            return r;
        }
        return db->execute(stmt, lim, task.cancel);
    };

    if (task.cancel && task.cancel->load()) {
        report.cancelled = true;
        return report;
    }

    // Step 2: Create target database with matching charset/collation
    reportProgress(task, trText("创建目标数据库"), 1, 6, 20);
    const QString createDbSql = extractMysqlCreateDatabaseClause(*db, kind, oldDb, newDb, task.cancel);
    const auto createRes = db->execute(createDbSql, lim, task.cancel);
    if (!createRes.error.isEmpty()) {
        recordStep(report, trText("创建新库"), newDb, false, false, 0, createRes.error, createDbSql);
        return report;
    }
    recordStep(report, trText("创建新库"), newDb, true, false, 0, trText("已创建"), createDbSql);

    // Apply MDL lock wait timeout guard so slow queries never hang RENAME TABLE indefinitely.
    const int lockTimeout = std::clamp(request.lockWaitTimeoutSeconds, 5, 300);
    const QString timeoutSql = QStringLiteral("SET SESSION lock_wait_timeout = %1;").arg(lockTimeout);
    const auto timeoutRes = db->execute(timeoutSql, lim, task.cancel);
    if (timeoutRes.error.isEmpty()) {
        recordStep(report, trText("锁超时保护"), newDb, true, false, lockTimeout,
                   trText("已设置会话锁等待超时：%1 秒").arg(lockTimeout), timeoutSql);
    }

    // Step 3: Temporarily drop triggers (MySQL forbids RENAME TABLE across DBs if table has triggers)
    QVector<ObjectBackup> droppedTriggers;
    for (const auto &trg : triggers) {
        const QString dropSql = QStringLiteral("DROP TRIGGER IF EXISTS %1.%2;").arg(qOld, quoteIdent(trg.name, kind));
        const auto dRes = db->execute(dropSql, lim, task.cancel);
        if (!dRes.error.isEmpty()) {
            recordStep(report, trText("备份移除触发器"), trg.name, false, false, 0, dRes.error, dropSql);
            for (const auto &prev : droppedTriggers)
                execWithSqlMode(prev.sqlMode, prev.ddl);
            db->execute(QStringLiteral("DROP DATABASE IF EXISTS %1;").arg(qNew), lim, nullptr);
            return report;
        }
        droppedTriggers.push_back(trg);
    }

    // Step 4: Single atomic RENAME TABLE statement for all base tables
    reportProgress(task, trText("原子转移数据表"), 2, 6, 40);
    if (!baseTables.isEmpty()) {
        QStringList pairs;
        QStringList rollbackPairs;
        for (const QString &t : baseTables) {
            const QString qt = quoteIdent(t, kind);
            pairs.push_back(QStringLiteral("%1.%2 TO %3.%2").arg(qOld, qt, qNew));
            rollbackPairs.push_back(QStringLiteral("%1.%2 TO %3.%2").arg(qNew, qt, qOld));
        }
        const QString renameSql = QStringLiteral("RENAME TABLE %1;").arg(pairs.join(QStringLiteral(", ")));
        const QString rollbackSql = QStringLiteral("RENAME TABLE %1;").arg(rollbackPairs.join(QStringLiteral(", ")));
        const auto renRes = db->execute(renameSql, lim, task.cancel);
        if (!renRes.error.isEmpty()) {
            recordStep(report, trText("原子移表"), newDb, false, false, 0, renRes.error, renameSql);
            for (const auto &prev : droppedTriggers)
                execWithSqlMode(prev.sqlMode, prev.ddl);
            db->execute(QStringLiteral("DROP DATABASE IF EXISTS %1;").arg(qNew), lim, nullptr);
            return report;
        }
        report.rollbackSqls.push_back(rollbackSql);
        if (!fkRepairSqls.isEmpty()) {
            report.rollbackSqls.push_back(trText("-- 跨库外键修复参考 SQL"));
            report.rollbackSqls.append(fkRepairSqls);
        }
        report.objectsMigrated += int(baseTables.size());
        report.tablesVerified = int(baseTables.size());
        recordStep(report, trText("原子移表"), trText("%1 张表").arg(baseTables.size()),
                   true, false, int(baseTables.size()), trText("零拷贝移表完成"), renameSql);
    }

    // Step 5: Recreate views (dependency ordered), routines, triggers, events inside newDb
    reportProgress(task, trText("重建视图、例程与触发器"), 3, 6, 65);
    db->execute(QStringLiteral("USE %1;").arg(qNew), lim, nullptr);

    if (!views.isEmpty()) {
        const QStringList ordered = orderViewsByReference(viewPairs, kind);
        QHash<QString, ObjectBackup> viewMap;
        for (const auto &v : views)
            viewMap.insert(v.name, v);
        for (const QString &vName : ordered) {
            const auto &vObj = viewMap.value(vName);
            int hits = 0;
            QString ddl = normalizeCreateRoutineBody(
                vObj.ddl, oldDb, newDb, kind,
                request.rewriteReferences, request.stripDefiner, &hits);
            report.referencesRewritten += hits;
            ddl.replace(QRegularExpression(QStringLiteral("^\\s*CREATE\\b"), QRegularExpression::CaseInsensitiveOption),
                        QStringLiteral("CREATE OR REPLACE"));
            const auto r = execWithSqlMode(vObj.sqlMode, ddl);
            if (r.error.isEmpty()) {
                ++report.objectsMigrated;
                recordStep(report, trText("视图"), vName, true, false, 0, trText("已重建"));
            } else {
                recordStep(report, trText("视图"), vName, false, false, 0, r.error, ddl);
            }
        }
    }

    // Recreate functions before procedures with multi-pass retry for cross-routine dependencies.
    QVector<ObjectBackup> pendingRoutines;
    for (const auto &rt : routines) {
        if (rt.type == QLatin1String("FUNCTION"))
            pendingRoutines.push_back(rt);
    }
    for (const auto &rt : routines) {
        if (rt.type != QLatin1String("FUNCTION"))
            pendingRoutines.push_back(rt);
    }
    QVector<QPair<ObjectBackup, QPair<QString, QString>>> lastFailures;
    for (int pass = 0; pass < 3 && !pendingRoutines.isEmpty(); ++pass) {
        QVector<ObjectBackup> nextPending;
        lastFailures.clear();
        int succeededThisPass = 0;
        for (const auto &rt : pendingRoutines) {
            int hits = 0;
            const QString ddl = normalizeCreateRoutineBody(
                rt.ddl, oldDb, newDb, kind,
                request.rewriteReferences, request.stripDefiner, &hits);
            const auto r = execWithSqlMode(rt.sqlMode, ddl);
            if (r.error.isEmpty()) {
                report.referencesRewritten += hits;
                ++report.objectsMigrated;
                ++succeededThisPass;
                recordStep(report, rt.type == QLatin1String("FUNCTION") ? trText("函数") : trText("存储过程"),
                           rt.name, true, false, 0, trText("已重建"));
            } else {
                nextPending.push_back(rt);
                lastFailures.push_back({rt, {r.error, ddl}});
            }
        }
        pendingRoutines = nextPending;
        if (succeededThisPass == 0)
            break;
    }
    for (const auto &fail : lastFailures) {
        recordStep(report, fail.first.type == QLatin1String("FUNCTION") ? trText("函数") : trText("存储过程"),
                   fail.first.name, false, false, 0, fail.second.first, fail.second.second);
    }

    for (const auto &trg : triggers) {
        int hits = 0;
        const QString ddl = normalizeCreateRoutineBody(
            trg.ddl, oldDb, newDb, kind,
            request.rewriteReferences, request.stripDefiner, &hits);
        report.referencesRewritten += hits;
        const auto r = execWithSqlMode(trg.sqlMode, ddl);
        if (r.error.isEmpty()) {
            ++report.objectsMigrated;
            recordStep(report, trText("触发器"), trg.name, true, false, 0, trText("已重建"));
        } else {
            recordStep(report, trText("触发器"), trg.name, false, false, 0, r.error, ddl);
        }
    }

    for (const auto &ev : events) {
        int hits = 0;
        const QString ddl = normalizeCreateRoutineBody(
            ev.ddl, oldDb, newDb, kind,
            request.rewriteReferences, request.stripDefiner, &hits);
        report.referencesRewritten += hits;
        const auto r = execWithSqlMode(ev.sqlMode, ddl);
        if (r.error.isEmpty()) {
            ++report.objectsMigrated;
            recordStep(report, trText("事件"), ev.name, true, false, 0, trText("已重建"));
        } else {
            recordStep(report, trText("事件"), ev.name, false, false, 0, r.error, ddl);
        }
    }

    // Step 6: Optional grant replay
    reportProgress(task, trText("迁移权限"), 4, 6, 85);
    for (const QString &g : grantSqls) {
        const auto r = db->execute(g, lim, task.cancel);
        if (r.error.isEmpty()) {
            ++report.grantsApplied;
            recordStep(report, trText("权限迁移"), newDb, true, false, 0, trText("已授权"), g);
        } else {
            recordStep(report, trText("权限迁移"), newDb, true, true, 0, r.error, g);
        }
    }

    // Step 7: Safely verify zero remaining base tables before dropping oldDb
    reportProgress(task, trText("核验与清理"), 5, 6, 95);
    const auto remainRes = db->execute(
        QStringLiteral("SELECT COUNT(*) FROM information_schema.TABLES "
                       "WHERE TABLE_SCHEMA = %1 AND TABLE_TYPE = 'BASE TABLE'").arg(oldLit), lim, task.cancel);
    const int remainingTables = (remainRes.error.isEmpty() && !remainRes.rows.isEmpty())
        ? remainRes.rows.front().value(0).toInt() : -1;

    if (request.dropOldAfterVerify && report.failedSteps == 0 && remainingTables == 0 && !report.cancelled) {
        const QString dropOldSql = QStringLiteral("DROP DATABASE %1;").arg(qOld);
        const auto dRes = db->execute(dropOldSql, lim, task.cancel);
        if (dRes.error.isEmpty()) {
            report.oldNamespaceDropped = true;
            recordStep(report, trText("清理原库"), oldDb, true, false, 0, trText("已删除原数据库"), dropOldSql);
        } else {
            recordStep(report, trText("清理原库"), oldDb, true, true, 0, dRes.error, dropOldSql);
        }
    } else if (request.dropOldAfterVerify && (report.failedSteps > 0 || remainingTables != 0)) {
        recordStep(report, trText("安全保护"), oldDb, true, true, remainingTables,
                   trText("存在未完成步骤或剩余表，已保留原数据库以防数据丢失。"));
    }

    if (report.failedSteps == 0 && !report.cancelled &&
        request.updateProfileReference &&
        request.profile.database.compare(oldDb, Qt::CaseInsensitive) == 0) {
        report.updatedProfileDatabase = newDb;
    }
    reportProgress(task, trText("完成"), 6, 6, 100);
    return report;
}

NamespaceRenameReport executeSqlServerSchemaTransferRename(const NamespaceRenameRequest &request,
                                                           const TaskContext &task) {
    NamespaceRenameReport report;
    report.strategyUsed = NamespaceRenameStrategy::SqlServerSchemaTransfer;
    report.oldName = request.oldName.trimmed();
    report.newName = request.newName.trimmed();

    const DatabaseKind kind = request.profile.driver;
    const QString oldSchema = report.oldName;
    const QString newSchema = report.newName;
    const QString qOld = quoteIdent(oldSchema, kind);
    const QString qNew = quoteIdent(newSchema, kind);
    const QString oldLit = escapeLiteral(oldSchema);
    const QString newLit = escapeLiteral(newSchema);
    const auto lim = renameMetaLimits();

    std::unique_ptr<Database> db;
    try {
        db = connectDatabase(request.profile);
    } catch (const std::exception &e) {
        recordStep(report, trText("连接"), oldSchema, false, false, 0, QString::fromUtf8(e.what()));
        return report;
    }

    reportProgress(task, trText("检查目标 Schema"), 0, 4, 15);
    const auto existsRes = db->execute(
        QStringLiteral("SELECT 1 FROM sys.schemas WHERE name = %1").arg(newLit), lim, task.cancel);
    if (!existsRes.error.isEmpty()) {
        recordStep(report, trText("预检"), newSchema, false, false, 0, existsRes.error);
        return report;
    }
    if (!existsRes.rows.isEmpty()) {
        recordStep(report, trText("预检"), newSchema, false, false, 0,
                   trText("目标 Schema 已存在：%1").arg(newSchema));
        return report;
    }

    const auto objRes = db->execute(
        QStringLiteral("SELECT o.name, o.type FROM sys.objects o "
                       "JOIN sys.schemas s ON o.schema_id = s.schema_id "
                       "WHERE s.name = %1 AND o.is_ms_shipped = 0 "
                       "AND o.type IN ('U','V','P','FN','IF','TF','SO','SN') "
                       "ORDER BY o.type, o.name").arg(oldLit), lim, task.cancel);
    if (!objRes.error.isEmpty()) {
        recordStep(report, trText("读取对象"), oldSchema, false, false, 0, objRes.error);
        return report;
    }

    const QString createSql = QStringLiteral("CREATE SCHEMA %1;").arg(qNew);
    const auto cRes = db->execute(createSql, lim, task.cancel);
    if (!cRes.error.isEmpty()) {
        recordStep(report, trText("创建 Schema"), newSchema, false, false, 0, cRes.error, createSql);
        return report;
    }
    recordStep(report, trText("创建 Schema"), newSchema, true, false, 0, trText("已创建"), createSql);

    const int total = int(objRes.rows.size());
    reportProgress(task, trText("转移对象"), 1, 4, 30);
    for (int i = 0; i < total; ++i) {
        if (task.cancel && task.cancel->load()) {
            report.cancelled = true;
            break;
        }
        const QString objName = objRes.rows[i].value(0).toString();
        const QString objType = objRes.rows[i].value(1).toString().trimmed();
        const QString qObj = quoteIdent(objName, kind);
        const QString transferSql = QStringLiteral("ALTER SCHEMA %1 TRANSFER %2.%3;").arg(qNew, qOld, qObj);
        const QString revSql = QStringLiteral("ALTER SCHEMA %1 TRANSFER %2.%3;").arg(qOld, qNew, qObj);
        const auto tRes = db->execute(transferSql, lim, task.cancel);
        if (tRes.error.isEmpty()) {
            report.rollbackSqls.push_back(revSql);
            ++report.objectsMigrated;
            if (objType == QLatin1String("U"))
                ++report.tablesVerified;
            recordStep(report, trText("对象转移"), objName, true, false, 0, trText("已转移"), transferSql);
        } else {
            recordStep(report, trText("对象转移"), objName, false, false, 0, tRes.error, transferSql);
        }
    }

    if (request.rewriteReferences && !report.cancelled) {
        reportProgress(task, trText("重写模块引用"), 2, 4, 70);
        const auto modRes = db->execute(
            QStringLiteral("SELECT o.name, m.definition FROM sys.sql_modules m "
                           "JOIN sys.objects o ON m.object_id = o.object_id "
                           "JOIN sys.schemas s ON o.schema_id = s.schema_id "
                           "WHERE s.name = %1 AND o.type IN ('V','P','FN','IF','TF')").arg(newLit),
            lim, task.cancel);
        if (modRes.error.isEmpty()) {
            for (const auto &row : modRes.rows) {
                const QString mName = row.value(0).toString();
                const QString before = row.value(1).toString();
                int hits = 0;
                QString after = rewriteNamespaceQualifierInSql(before, kind, oldSchema, newSchema, &hits);
                if (hits <= 0)
                    continue;
                after = rewriteSqlServerCreateToAlter(after);
                const auto uRes = db->execute(after, lim, task.cancel);
                if (uRes.error.isEmpty()) {
                    report.referencesRewritten += hits;
                    recordStep(report, trText("引用重写"), mName, true, false, 0,
                               trText("已重写 %1 处引用").arg(hits));
                } else {
                    recordStep(report, trText("引用重写"), mName, true, true, 0, uRes.error, after);
                }
            }
        }
    }

    if (request.migrateGrants && !report.cancelled) {
        const auto permRes = db->execute(
            QStringLiteral("SELECT pe.permission_name, dp.name, pe.state_desc "
                           "FROM sys.database_permissions pe "
                           "JOIN sys.schemas s ON pe.class = 3 AND pe.major_id = s.schema_id "
                           "JOIN sys.database_principals dp ON pe.grantee_principal_id = dp.principal_id "
                           "WHERE s.name = %1 AND pe.state IN ('G','W','D')").arg(oldLit),
            lim, task.cancel);
        if (permRes.error.isEmpty()) {
            for (const auto &row : permRes.rows) {
                const QString perm = row.value(0).toString().trimmed();
                const QString principal = row.value(1).toString().trimmed();
                const QString stateDesc = row.value(2).toString().trimmed().toUpper();
                if (perm.isEmpty() || principal.isEmpty())
                    continue;
                const QString verb = stateDesc.startsWith(QLatin1String("DENY"))
                    ? QStringLiteral("DENY") : QStringLiteral("GRANT");
                const QString grantOpt = stateDesc.contains(QLatin1String("GRANT_WITH_GRANT_OPTION"))
                    ? QStringLiteral(" WITH GRANT OPTION") : QString();
                const QString sql = QStringLiteral("%1 %2 ON SCHEMA::%3 TO %4%5;")
                                        .arg(verb, perm, qNew, quoteIdent(principal, kind), grantOpt);
                const auto gRes = db->execute(sql, lim, task.cancel);
                if (gRes.error.isEmpty()) {
                    ++report.grantsApplied;
                    recordStep(report, trText("权限迁移"), principal, true, false, 0, trText("已授权"), sql);
                } else {
                    recordStep(report, trText("权限迁移"), principal, true, true, 0, gRes.error, sql);
                }
            }
        }
    }

    reportProgress(task, trText("核验与清理"), 3, 4, 92);
    const auto remainRes = db->execute(
        QStringLiteral("SELECT COUNT(*) FROM sys.objects o "
                       "JOIN sys.schemas s ON o.schema_id = s.schema_id "
                       "WHERE s.name = %1 AND o.is_ms_shipped = 0").arg(oldLit), lim, task.cancel);
    const int remaining = (remainRes.error.isEmpty() && !remainRes.rows.isEmpty())
        ? remainRes.rows.front().value(0).toInt() : -1;

    if (request.dropOldAfterVerify && report.failedSteps == 0 && remaining == 0 && !report.cancelled) {
        const QString dropSql = QStringLiteral("DROP SCHEMA %1;").arg(qOld);
        const auto dRes = db->execute(dropSql, lim, task.cancel);
        if (dRes.error.isEmpty()) {
            report.oldNamespaceDropped = true;
            recordStep(report, trText("清理原 Schema"), oldSchema, true, false, 0, trText("已删除原 Schema"), dropSql);
        } else {
            recordStep(report, trText("清理原 Schema"), oldSchema, true, true, 0, dRes.error, dropSql);
        }
    }
    reportProgress(task, trText("完成"), 4, 4, 100);
    return report;
}

} // namespace quesail::ns_rename_internal

namespace quesail {

QString buildMysqlRevokeFromGrant(const QString &grantSql) {
    QString trimmed = grantSql.trimmed();
    while (trimmed.endsWith(QLatin1Char(';')))
        trimmed.chop(1);
    static const QRegularExpression reGrant(
        QStringLiteral("^GRANT\\s+(.+?)\\s+ON\\s+(.+?)\\s+TO\\s+(.+?)(?:\\s+WITH\\s+GRANT\\s+OPTION)?$"),
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::DotMatchesEverythingOption);
    const auto m = reGrant.match(trimmed);
    if (!m.hasMatch())
        return {};
    return QStringLiteral("REVOKE %1 ON %2 FROM %3;")
        .arg(m.captured(1).trimmed(), m.captured(2).trimmed(), m.captured(3).trimmed());
}

} // namespace quesail
