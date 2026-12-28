// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "namespace_rename_internal.hpp"

#include "quesail/database_clone.hpp"
#include "quesail/i18n.hpp"

#include <QPair>
#include <QRegularExpression>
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
    const auto usersRes = db.execute(
        QStringLiteral("SELECT DISTINCT GRANTEE FROM information_schema.SCHEMA_PRIVILEGES WHERE TABLE_SCHEMA = %1")
            .arg(escapeLiteral(oldDb)),
        renameMetaLimits(), cancel);
    if (!usersRes.error.isEmpty())
        return out;

    const QString oldBacktick = QStringLiteral("`%1`").arg(oldDb);
    const QString newBacktick = QStringLiteral("`%1`").arg(newDb);

    for (const auto &row : usersRes.rows) {
        const QString grantee = row.value(0).toString().trimmed();
        if (grantee.isEmpty())
            continue;
        const auto showRes = db.execute(QStringLiteral("SHOW GRANTS FOR %1").arg(grantee), renameMetaLimits(), cancel);
        if (!showRes.error.isEmpty())
            continue;
        for (const auto &gRow : showRes.rows) {
            const QString line = gRow.value(0).toString();
            if (line.contains(oldBacktick + QLatin1Char('.'), Qt::CaseInsensitive)) {
                QString rewritten = line;
                rewritten.replace(oldBacktick + QLatin1Char('.'), newBacktick + QLatin1Char('.'), Qt::CaseInsensitive);
                if (!rewritten.endsWith(QLatin1Char(';')))
                    rewritten += QLatin1Char(';');
                out.push_back(rewritten);
            }
        }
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

    QVector<QPair<QString, QString>> views;
    const auto viewListRes = db->execute(
        QStringLiteral("SELECT TABLE_NAME FROM information_schema.VIEWS WHERE TABLE_SCHEMA = %1 ORDER BY TABLE_NAME")
            .arg(oldLit), lim, task.cancel);
    if (viewListRes.error.isEmpty()) {
        for (const auto &row : viewListRes.rows) {
            const QString vName = row.value(0).toString();
            const auto vDdlRes = db->execute(
                QStringLiteral("SHOW CREATE VIEW %1.%2").arg(qOld, quoteIdent(vName, kind)), lim, task.cancel);
            if (vDdlRes.error.isEmpty() && !vDdlRes.rows.isEmpty())
                views.push_back({vName, vDdlRes.rows.front().value(1).toString()});
        }
    }

    QVector<QPair<QString, QString>> triggers;
    const auto trgListRes = db->execute(
        QStringLiteral("SELECT TRIGGER_NAME FROM information_schema.TRIGGERS WHERE TRIGGER_SCHEMA = %1 ORDER BY TRIGGER_NAME")
            .arg(oldLit), lim, task.cancel);
    if (trgListRes.error.isEmpty()) {
        for (const auto &row : trgListRes.rows) {
            const QString tName = row.value(0).toString();
            const auto tDdlRes = db->execute(
                QStringLiteral("SHOW CREATE TRIGGER %1.%2").arg(qOld, quoteIdent(tName, kind)), lim, task.cancel);
            if (tDdlRes.error.isEmpty() && !tDdlRes.rows.isEmpty() && tDdlRes.rows.front().size() >= 3)
                triggers.push_back({tName, tDdlRes.rows.front().value(2).toString()});
        }
    }

    struct RoutineBackup {
        QString type; // PROCEDURE or FUNCTION
        QString name;
        QString ddl;
    };
    QVector<RoutineBackup> routines;
    const auto routListRes = db->execute(
        QStringLiteral("SELECT ROUTINE_TYPE, ROUTINE_NAME FROM information_schema.ROUTINES WHERE ROUTINE_SCHEMA = %1 ORDER BY ROUTINE_TYPE, ROUTINE_NAME")
            .arg(oldLit), lim, task.cancel);
    if (routListRes.error.isEmpty()) {
        for (const auto &row : routListRes.rows) {
            const QString rType = row.value(0).toString().toUpper();
            const QString rName = row.value(1).toString();
            const auto rDdlRes = db->execute(
                QStringLiteral("SHOW CREATE %1 %2.%3").arg(rType, qOld, quoteIdent(rName, kind)), lim, task.cancel);
            if (rDdlRes.error.isEmpty() && !rDdlRes.rows.isEmpty() && rDdlRes.rows.front().size() >= 3)
                routines.push_back({rType, rName, rDdlRes.rows.front().value(2).toString()});
        }
    }

    QVector<QPair<QString, QString>> events;
    const auto evtListRes = db->execute(
        QStringLiteral("SELECT EVENT_NAME FROM information_schema.EVENTS WHERE EVENT_SCHEMA = %1 ORDER BY EVENT_NAME")
            .arg(oldLit), lim, task.cancel);
    if (evtListRes.error.isEmpty()) {
        for (const auto &row : evtListRes.rows) {
            const QString eName = row.value(0).toString();
            const auto eDdlRes = db->execute(
                QStringLiteral("SHOW CREATE EVENT %1.%2").arg(qOld, quoteIdent(eName, kind)), lim, task.cancel);
            if (eDdlRes.error.isEmpty() && !eDdlRes.rows.isEmpty() && eDdlRes.rows.front().size() >= 4)
                events.push_back({eName, eDdlRes.rows.front().value(3).toString()});
        }
    }

    const QStringList grantSqls = request.migrateGrants
        ? collectMysqlDatabaseGrants(*db, oldDb, newDb, task.cancel)
        : QStringList{};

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

    // Step 3: Temporarily drop triggers (MySQL forbids RENAME TABLE across DBs if table has triggers)
    QVector<QPair<QString, QString>> droppedTriggers;
    for (const auto &trg : triggers) {
        const QString dropSql = QStringLiteral("DROP TRIGGER IF EXISTS %1.%2;").arg(qOld, quoteIdent(trg.first, kind));
        const auto dRes = db->execute(dropSql, lim, task.cancel);
        if (!dRes.error.isEmpty()) {
            recordStep(report, trText("备份移除触发器"), trg.first, false, false, 0, dRes.error, dropSql);
            // Restore already dropped triggers and drop empty new DB
            for (const auto &prev : droppedTriggers)
                db->execute(prev.second, lim, nullptr);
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
                db->execute(prev.second, lim, nullptr);
            db->execute(QStringLiteral("DROP DATABASE IF EXISTS %1;").arg(qNew), lim, nullptr);
            return report;
        }
        report.rollbackSqls.push_back(rollbackSql);
        report.objectsMigrated += int(baseTables.size());
        report.tablesVerified = int(baseTables.size());
        recordStep(report, trText("原子移表"), trText("%1 张表").arg(baseTables.size()),
                   true, false, int(baseTables.size()), trText("零拷贝移表完成"), renameSql);
    }

    // Step 5: Recreate views (dependency ordered), routines, triggers, events inside newDb
    reportProgress(task, trText("重建视图、例程与触发器"), 3, 6, 65);
    db->execute(QStringLiteral("USE %1;").arg(qNew), lim, nullptr);

    if (!views.isEmpty()) {
        const QStringList ordered = orderViewsByReference(views, kind);
        QHash<QString, QString> viewMap;
        for (const auto &v : views)
            viewMap.insert(v.first, v.second);
        for (const QString &vName : ordered) {
            int hits = 0;
            QString ddl = normalizeCreateRoutineBody(
                viewMap.value(vName), oldDb, newDb, kind,
                request.rewriteReferences, request.stripDefiner, &hits);
            report.referencesRewritten += hits;
            ddl.replace(QRegularExpression(QStringLiteral("^\\s*CREATE\\b"), QRegularExpression::CaseInsensitiveOption),
                        QStringLiteral("CREATE OR REPLACE"));
            const auto r = db->execute(ddl, lim, task.cancel);
            if (r.error.isEmpty()) {
                ++report.objectsMigrated;
                recordStep(report, trText("视图"), vName, true, false, 0, trText("已重建"));
            } else {
                recordStep(report, trText("视图"), vName, false, false, 0, r.error, ddl);
            }
        }
    }

    for (const auto &rt : routines) {
        int hits = 0;
        const QString ddl = normalizeCreateRoutineBody(
            rt.ddl, oldDb, newDb, kind,
            request.rewriteReferences, request.stripDefiner, &hits);
        report.referencesRewritten += hits;
        const auto r = db->execute(ddl, lim, task.cancel);
        if (r.error.isEmpty()) {
            ++report.objectsMigrated;
            recordStep(report, rt.type == QLatin1String("FUNCTION") ? trText("函数") : trText("存储过程"),
                       rt.name, true, false, 0, trText("已重建"));
        } else {
            recordStep(report, rt.type == QLatin1String("FUNCTION") ? trText("函数") : trText("存储过程"),
                       rt.name, false, false, 0, r.error, ddl);
        }
    }

    for (const auto &trg : triggers) {
        int hits = 0;
        const QString ddl = normalizeCreateRoutineBody(
            trg.second, oldDb, newDb, kind,
            request.rewriteReferences, request.stripDefiner, &hits);
        report.referencesRewritten += hits;
        const auto r = db->execute(ddl, lim, task.cancel);
        if (r.error.isEmpty()) {
            ++report.objectsMigrated;
            recordStep(report, trText("触发器"), trg.first, true, false, 0, trText("已重建"));
        } else {
            recordStep(report, trText("触发器"), trg.first, false, false, 0, r.error, ddl);
        }
    }

    for (const auto &ev : events) {
        int hits = 0;
        const QString ddl = normalizeCreateRoutineBody(
            ev.second, oldDb, newDb, kind,
            request.rewriteReferences, request.stripDefiner, &hits);
        report.referencesRewritten += hits;
        const auto r = db->execute(ddl, lim, task.cancel);
        if (r.error.isEmpty()) {
            ++report.objectsMigrated;
            recordStep(report, trText("事件"), ev.first, true, false, 0, trText("已重建"));
        } else {
            recordStep(report, trText("事件"), ev.first, false, false, 0, r.error, ddl);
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
                after.replace(QRegularExpression(QStringLiteral("^\\s*CREATE\\b"), QRegularExpression::CaseInsensitiveOption),
                              QStringLiteral("ALTER"));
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
