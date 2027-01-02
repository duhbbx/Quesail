// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "database_clone_internal.hpp"

#include "quesail/i18n.hpp"

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QTemporaryFile>
#include <QThread>
#include <algorithm>
#include <sqlite3.h>
#include <stdexcept>

namespace quesail::clone_internal {
namespace {

QueryLimits execLimits() {
    QueryLimits lim;
    lim.maxRows = 10000;
    lim.maxCellBytes = 1048576;
    lim.maxBytes = 64 * 1024 * 1024;
    return lim;
}

bool isPgActiveSessionError(const QString &msg) {
    const QString lower = msg.toLower();
    return lower.contains(QStringLiteral("55006")) ||
           lower.contains(QStringLiteral("being accessed by other users")) ||
           lower.contains(QStringLiteral("is being accessed")) ||
           lower.contains(QStringLiteral("source database"));
}

DatabaseCloneReport executeSqliteFileBackup(const DatabaseCloneRequest &request,
                                            const TaskContext &task) {
    DatabaseCloneReport report;
    report.strategyUsed = DatabaseCloneStrategy::LocalFileBackup;
    CloneProgressTracker progress(request.mode, task);

    const QString srcPath = request.sourceScopeName();
    const QString dstPath = request.targetScopeName();
    if (!QFileInfo(srcPath).isFile()) {
        recordItem(report, DatabaseCloneObjectKind::DatabaseOrSchema, dstPath,
                   DatabaseCloneItemStatus::Failed, 0, 0,
                   trText("源 SQLite 数据库文件不存在：%1").arg(srcPath));
        return report;
    }

    const bool dstExists = QFileInfo::exists(dstPath);
    if (dstExists && request.conflictPolicy == DatabaseCloneConflictPolicy::Abort) {
        recordItem(report, DatabaseCloneObjectKind::DatabaseOrSchema, dstPath,
                   DatabaseCloneItemStatus::Failed, 0, 0,
                   trText("目标文件已存在，已按策略中止：%1").arg(dstPath));
        return report;
    }

    QElapsedTimer timer;
    timer.start();
    const QFileInfo output(dstPath);
    QDir().mkpath(output.absolutePath());
    QTemporaryFile temporary(QDir(output.absolutePath()).filePath(QStringLiteral(".quesail-clone-XXXXXX")));
    if (!temporary.open()) {
        recordItem(report, DatabaseCloneObjectKind::DatabaseOrSchema, dstPath,
                   DatabaseCloneItemStatus::Failed, 0, timer.elapsed(), temporary.errorString());
        return report;
    }
    temporary.close();

    using Handle = std::unique_ptr<sqlite3, decltype(&sqlite3_close)>;
    sqlite3 *raw = nullptr;
    if (sqlite3_open_v2(srcPath.toUtf8().constData(), &raw, SQLITE_OPEN_READONLY, nullptr) != SQLITE_OK) {
        const QString err = raw ? QString::fromUtf8(sqlite3_errmsg(raw)) : trText("无法打开源 SQLite 文件");
        Handle cleanup(raw, &sqlite3_close);
        recordItem(report, DatabaseCloneObjectKind::DatabaseOrSchema, dstPath,
                   DatabaseCloneItemStatus::Failed, 0, timer.elapsed(), err);
        return report;
    }
    Handle input(raw, &sqlite3_close);

    raw = nullptr;
    if (sqlite3_open_v2(temporary.fileName().toUtf8().constData(), &raw, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr) != SQLITE_OK) {
        const QString err = raw ? QString::fromUtf8(sqlite3_errmsg(raw)) : trText("无法创建目标 SQLite 文件");
        Handle cleanup(raw, &sqlite3_close);
        recordItem(report, DatabaseCloneObjectKind::DatabaseOrSchema, dstPath,
                   DatabaseCloneItemStatus::Failed, 0, timer.elapsed(), err);
        return report;
    }
    Handle target(raw, &sqlite3_close);

    auto *backup = sqlite3_backup_init(target.get(), "main", input.get(), "main");
    if (!backup) {
        recordItem(report, DatabaseCloneObjectKind::DatabaseOrSchema, dstPath,
                   DatabaseCloneItemStatus::Failed, 0, timer.elapsed(),
                   QString::fromUtf8(sqlite3_errmsg(target.get())));
        return report;
    }

    QElapsedTimer busy;
    int rc = SQLITE_OK;
    while (rc == SQLITE_OK || rc == SQLITE_BUSY || rc == SQLITE_LOCKED) {
        if (isCancelled(task.cancel)) {
            sqlite3_backup_finish(backup);
            report.cancelled = true;
            return report;
        }
        rc = sqlite3_backup_step(backup, 128);
        const qint64 pages = sqlite3_backup_pagecount(backup);
        const qint64 done = pages - sqlite3_backup_remaining(backup);
        progress.setStage(3, 5, trText("SQLite 在线热备复制数据页"),
                          done, qMax<qint64>(1, pages), TaskUnit::Pages,
                          0, TaskUnit::Rows, rc == SQLITE_DONE);
        if (rc == SQLITE_BUSY || rc == SQLITE_LOCKED) {
            if (!busy.isValid())
                busy.start();
            if (busy.elapsed() >= 5000)
                break;
            QThread::msleep(30);
        } else {
            busy.invalidate();
        }
    }
    const int finishRc = sqlite3_backup_finish(backup);
    target.reset();
    input.reset();
    if (rc != SQLITE_DONE || finishRc != SQLITE_OK) {
        recordItem(report, DatabaseCloneObjectKind::DatabaseOrSchema, dstPath,
                   DatabaseCloneItemStatus::Failed, 0, timer.elapsed(),
                   QString::fromUtf8(sqlite3_errstr(rc != SQLITE_DONE ? rc : finishRc)));
        return report;
    }

    if (dstExists && request.conflictPolicy == DatabaseCloneConflictPolicy::DropAndRecreate) {
        if (!QFile::remove(output.absoluteFilePath())) {
            recordItem(report, DatabaseCloneObjectKind::DatabaseOrSchema, dstPath,
                       DatabaseCloneItemStatus::Failed, 0, timer.elapsed(),
                       trText("无法移除已存在的目标文件：%1").arg(dstPath));
            return report;
        }
    }
    if (!temporary.rename(output.absoluteFilePath())) {
        recordItem(report, DatabaseCloneObjectKind::DatabaseOrSchema, dstPath,
                   DatabaseCloneItemStatus::Failed, 0, timer.elapsed(),
                   trText("无法保存目标 SQLite 文件：%1").arg(dstPath));
        return report;
    }
    temporary.setAutoRemove(false);
    recordItem(report, DatabaseCloneObjectKind::DatabaseOrSchema, dstPath,
               DatabaseCloneItemStatus::Succeeded, 0, timer.elapsed(),
               trText("在线热备完成"));
    progress.setStage(5, 5, trText("已完成"), 1, 1, TaskUnit::Items, 0, TaskUnit::Rows, true);
    return report;
}

DatabaseCloneReport executeSqliteLogicalClone(const DatabaseCloneRequest &request,
                                              const TaskContext &task) {
    DatabaseCloneReport report;
    report.strategyUsed = DatabaseCloneStrategy::LocalFileBackup;
    CloneProgressTracker progress(request.mode, task);

    const QString srcPath = request.sourceScopeName();
    const QString dstPath = request.targetScopeName();
    if (!QFileInfo(srcPath).isFile()) {
        recordItem(report, DatabaseCloneObjectKind::DatabaseOrSchema, dstPath,
                   DatabaseCloneItemStatus::Failed, 0, 0,
                   trText("源 SQLite 数据库文件不存在：%1").arg(srcPath));
        return report;
    }
    const bool dstExists = QFileInfo::exists(dstPath);
    if (dstExists && request.conflictPolicy == DatabaseCloneConflictPolicy::Abort) {
        recordItem(report, DatabaseCloneObjectKind::DatabaseOrSchema, dstPath,
                   DatabaseCloneItemStatus::Failed, 0, 0,
                   trText("目标文件已存在，已按策略中止：%1").arg(dstPath));
        return report;
    }
    if (!dstExists && request.mode == DatabaseCloneMode::DataOnly) {
        recordItem(report, DatabaseCloneObjectKind::DatabaseOrSchema, dstPath,
                   DatabaseCloneItemStatus::Failed, 0, 0,
                   trText("「仅数据」模式要求目标数据库文件已存在：%1").arg(dstPath));
        return report;
    }
    if (dstExists && request.conflictPolicy == DatabaseCloneConflictPolicy::DropAndRecreate) {
        QFile::remove(dstPath);
    }
    QDir().mkpath(QFileInfo(dstPath).absolutePath());

    ConnectionProfile srcProfile = request.source;
    srcProfile.database = srcPath;
    auto srcDb = connectDatabase(srcProfile);

    const int stageCount = (request.mode == DatabaseCloneMode::SchemaAndData) ? 5
                         : (request.mode == DatabaseCloneMode::SchemaOnly) ? 4 : 3;

    progress.setStage(1, stageCount, trText("扫描 SQLite 源库对象"), 0, 1, TaskUnit::Items, 0, TaskUnit::Rows, true);
    const auto bundle = inspectSourceBundle(*srcDb, request, task.cancel);
    srcDb.reset();

    if (!QFileInfo::exists(dstPath)) {
        QFile emptyFile(dstPath);
        if (!emptyFile.open(QIODevice::WriteOnly)) {
            recordItem(report, DatabaseCloneObjectKind::DatabaseOrSchema, dstPath,
                       DatabaseCloneItemStatus::Failed, 0, 0, emptyFile.errorString());
            return report;
        }
        emptyFile.close();
    }

    ConnectionProfile dstProfile = request.target;
    dstProfile.database = dstPath;
    auto dstDb = connectDatabase(dstProfile);
    dstDb->execute(QStringLiteral("PRAGMA foreign_keys = OFF"), execLimits(), task.cancel);

    const QString srcAlias = QStringLiteral("__quesail_src");
    bool srcAttached = false;
    auto detachSource = [&]() {
        if (!srcAttached)
            return;
        try {
            dstDb->execute(QStringLiteral("DETACH DATABASE %1").arg(srcAlias), execLimits(), cancellation());
        } catch (...) {
        }
        srcAttached = false;
    };

    try {
        // Stage 2: create tables directly in target main schema (native sqlite_master DDL)
        if (request.mode != DatabaseCloneMode::DataOnly) {
            const int totalTables = int(bundle.tables.size());
            for (int i = 0; i < totalTables; ++i) {
                throwIfCancelled(task.cancel);
                const auto &tbl = bundle.tables[i];
                if (!shouldIncludeObjectKey(request, DatabaseCloneObjectKind::Table, tbl.name))
                    continue;
                const QString dstTable = resolveTargetTableName(request.scope, tbl.name);
                const QString reportName = (dstTable == tbl.name)
                    ? tbl.name
                    : QStringLiteral("%1 -> %2").arg(tbl.name, dstTable);
                QElapsedTimer t;
                t.start();
                progress.setStage(2, stageCount,
                                  trText("创建表结构 · %1 (%2/%3)").arg(reportName).arg(i + 1).arg(qMax(1, totalTables)),
                                  i, qMax(1, totalTables), TaskUnit::Tables);
                QString ddl = tbl.createDdl;
                if (!request.scope.tableRenames.isEmpty())
                    ddl = rewriteObjectDdlTableRenames(ddl, DatabaseKind::SQLite, request.scope.tableRenames);
                if (request.conflictPolicy == DatabaseCloneConflictPolicy::Merge) {
                    ddl.replace(QRegularExpression(QStringLiteral("^(\\s*CREATE\\s+TABLE\\s+)(?!IF\\s+NOT\\s+EXISTS)"),
                                                   QRegularExpression::CaseInsensitiveOption),
                                QStringLiteral("\\1IF NOT EXISTS "));
                }
                try {
                    dstDb->execute(ddl, execLimits(), task.cancel);
                    recordItem(report, DatabaseCloneObjectKind::Table, reportName,
                               DatabaseCloneItemStatus::Succeeded, 0, t.elapsed());
                } catch (const std::exception &e) {
                    const QString msg = formatErrorMessage(e);
                    if (request.conflictPolicy == DatabaseCloneConflictPolicy::Merge &&
                        msg.contains(QStringLiteral("already exists"), Qt::CaseInsensitive)) {
                        recordItem(report, DatabaseCloneObjectKind::Table, reportName,
                                   DatabaseCloneItemStatus::Skipped, 0, t.elapsed(), trText("目标表已存在"));
                    } else {
                        recordItem(report, DatabaseCloneObjectKind::Table, reportName,
                                   request.options.continueOnError ? DatabaseCloneItemStatus::Warning : DatabaseCloneItemStatus::Failed,
                                   0, t.elapsed(), msg, ddl);
                        if (!request.options.continueOnError)
                            throw;
                    }
                }
            }
        }

        // Data copy via ATTACH source -> INSERT INTO main."t" SELECT ... FROM __quesail_src."t"
        if (request.mode != DatabaseCloneMode::SchemaOnly) {
            dstDb->execute(QStringLiteral("ATTACH DATABASE '%1' AS %2").arg(escapeSqlLiteral(srcPath), srcAlias),
                           execLimits(), task.cancel);
            srcAttached = true;

            const int dataStage = (request.mode == DatabaseCloneMode::DataOnly) ? 2 : 3;
            const qint64 totalEst = qMax<qint64>(1, bundle.totalEstimatedRows());
            qint64 copiedSoFar = 0;
            const int totalTables = int(bundle.tables.size());
            for (int i = 0; i < totalTables; ++i) {
                throwIfCancelled(task.cancel);
                const auto &tbl = bundle.tables[i];
                if (!shouldIncludeObjectKey(request, DatabaseCloneObjectKind::Data, tbl.name))
                    continue;
                QElapsedTimer t;
                t.start();
                QString colList;
                if (!tbl.insertColumns.isEmpty()) {
                    QStringList quoted;
                    for (const QString &c : tbl.insertColumns)
                        quoted.push_back(quoteIdent(c, DatabaseKind::SQLite));
                    colList = QStringLiteral("(%1)").arg(quoted.join(QStringLiteral(", ")));
                }
                const QString dstTable = resolveTargetTableName(request.scope, tbl.name);
                const QString reportName = (dstTable == tbl.name)
                    ? tbl.name
                    : QStringLiteral("%1 -> %2").arg(tbl.name, dstTable);
                const QString qSrcTable = quoteIdent(tbl.name, DatabaseKind::SQLite);
                const QString qDstTable = quoteIdent(dstTable, DatabaseKind::SQLite);
                const QString insertSql = colList.isEmpty()
                    ? QStringLiteral("INSERT INTO main.%1 SELECT * FROM %2.%3").arg(qDstTable, srcAlias, qSrcTable)
                    : QStringLiteral("INSERT INTO main.%1 %2 SELECT %3 FROM %4.%5")
                          .arg(qDstTable, colList, colList.mid(1, colList.size() - 2), srcAlias, qSrcTable);
                try {
                    dstDb->execute(insertSql, execLimits(), task.cancel);
                    qint64 actualRows = tbl.estimatedRows;
                    try {
                        const auto cnt = dstDb->execute(
                            QStringLiteral("SELECT COUNT(*) FROM main.%1").arg(qDstTable),
                            execLimits(), task.cancel);
                        if (!cnt.rows.isEmpty() && !cnt.rows[0].isEmpty())
                            actualRows = cnt.rows[0][0].toLongLong();
                    } catch (...) {
                    }
                    copiedSoFar += tbl.estimatedRows;
                    recordItem(report, DatabaseCloneObjectKind::Data, reportName,
                               DatabaseCloneItemStatus::Succeeded, actualRows, t.elapsed());
                    progress.reportFraction(dataStage, stageCount,
                                            std::clamp(double(copiedSoFar) / double(totalEst), 0.0, 1.0),
                                            trText("拷贝数据 · %1 (%2/%3)").arg(reportName).arg(i + 1).arg(qMax(1, totalTables)),
                                            i + 1, qMax(1, totalTables), TaskUnit::Tables,
                                            report.totalRowsCopied, TaskUnit::Rows, true);
                } catch (const std::exception &e) {
                    const QString msg = formatErrorMessage(e);
                    recordItem(report, DatabaseCloneObjectKind::Data, reportName,
                               request.options.continueOnError ? DatabaseCloneItemStatus::Warning : DatabaseCloneItemStatus::Failed,
                               0, t.elapsed(), msg, insertSql);
                    if (!request.options.continueOnError)
                        throw;
                }
            }
            detachSource();
        }

        // Indexes, views, triggers directly on target main schema
        if (request.mode != DatabaseCloneMode::DataOnly) {
            const int idxStage = (request.mode == DatabaseCloneMode::SchemaOnly) ? 3 : 4;
            const int objStage = (request.mode == DatabaseCloneMode::SchemaOnly) ? 4 : 5;
            for (const QString &idxDdl : bundle.extraIndexes) {
                throwIfCancelled(task.cancel);
                QString ddl = request.scope.tableRenames.isEmpty()
                    ? idxDdl
                    : rewriteObjectDdlTableRenames(idxDdl, DatabaseKind::SQLite, request.scope.tableRenames);
                ddl.replace(QRegularExpression(QStringLiteral("^(\\s*CREATE\\s+(?:UNIQUE\\s+)?INDEX\\s+)(?!IF\\s+NOT\\s+EXISTS)"),
                                               QRegularExpression::CaseInsensitiveOption),
                            QStringLiteral("\\1IF NOT EXISTS "));
                try {
                    dstDb->execute(ddl, execLimits(), task.cancel);
                } catch (...) {
                }
            }

            // Multi-pass views
            QVector<QPair<QString, QString>> viewPairs;
            QHash<QString, QString> viewSqlMap;
            for (const auto &v : bundle.views) {
                const QString vSql = request.scope.tableRenames.isEmpty()
                    ? v.ddl
                    : rewriteObjectDdlTableRenames(v.ddl, DatabaseKind::SQLite, request.scope.tableRenames);
                viewPairs.push_back({v.name, vSql});
                viewSqlMap.insert(v.name, vSql);
            }
            QStringList remainingViews = orderViewsByReference(viewPairs, DatabaseKind::SQLite);
            for (int pass = 0; pass < qMax(3, int(remainingViews.size()) + 1) && !remainingViews.isEmpty(); ++pass) {
                QStringList next;
                int progressed = 0;
                for (const QString &vn : remainingViews) {
                    const QString sql = viewSqlMap.value(vn);
                    try {
                        dstDb->execute(sql, execLimits(), task.cancel);
                        recordItem(report, DatabaseCloneObjectKind::View, vn,
                                   DatabaseCloneItemStatus::Succeeded, 0, 0);
                        ++progressed;
                    } catch (...) {
                        next.push_back(vn);
                    }
                }
                remainingViews = next;
                if (progressed == 0)
                    break;
            }
            for (const QString &vn : remainingViews) {
                recordItem(report, DatabaseCloneObjectKind::View, vn,
                           request.options.continueOnError ? DatabaseCloneItemStatus::Warning : DatabaseCloneItemStatus::Failed,
                           0, 0, trText("视图依赖未收敛"), viewSqlMap.value(vn));
            }

            // Triggers
            for (const auto &tg : bundle.triggers) {
                throwIfCancelled(task.cancel);
                const QString tgSql = request.scope.tableRenames.isEmpty()
                    ? tg.ddl
                    : rewriteObjectDdlTableRenames(tg.ddl, DatabaseKind::SQLite, request.scope.tableRenames);
                try {
                    dstDb->executeDefinition(tgSql, execLimits(), task.cancel);
                    recordItem(report, DatabaseCloneObjectKind::Trigger, tg.name,
                               DatabaseCloneItemStatus::Succeeded, 0, 0);
                } catch (const std::exception &e) {
                    recordItem(report, DatabaseCloneObjectKind::Trigger, tg.name,
                               request.options.continueOnError ? DatabaseCloneItemStatus::Warning : DatabaseCloneItemStatus::Failed,
                               0, 0, formatErrorMessage(e), tgSql);
                }
            }

            // Foreign key integrity check on target
            try {
                const auto fkc = dstDb->execute(QStringLiteral("PRAGMA foreign_key_check"),
                                                execLimits(), task.cancel);
                if (!fkc.rows.isEmpty()) {
                    recordItem(report, DatabaseCloneObjectKind::ForeignKey, dstPath,
                               DatabaseCloneItemStatus::Warning, 0, 0,
                               trText("检测到 %1 条外键一致性告警").arg(int(fkc.rows.size())));
                }
            } catch (...) {
            }
            progress.setStage(idxStage, stageCount, trText("索引与约束检查完成"), 1, 1, TaskUnit::Items);
            progress.setStage(objStage, stageCount, trText("已完成"), 1, 1, TaskUnit::Items, 0, TaskUnit::Rows, true);
        }
    } catch (...) {
        detachSource();
        throw;
    }

    detachSource();
    return report;
}

DatabaseCloneReport executeSameConnectionSqlClone(const DatabaseCloneRequest &request,
                                                  const DatabaseClonePlan &plan,
                                                  const TaskContext &task) {
    DatabaseCloneReport report;
    report.strategyUsed = plan.strategy;
    CloneProgressTracker progress(request.mode, task);

    const DatabaseKind kind = request.source.driver;
    const CloneFamily fam = classifyCloneFamily(kind);
    const QString srcScope = request.sourceScopeName();
    const QString dstScope = request.targetScopeName();

    // Try PG WITH TEMPLATE first when planned.
    if (plan.strategy == DatabaseCloneStrategy::SameConnectionPgTemplate) {
        progress.setStage(1, 2, trText("尝试 PostgreSQL 物理模板克隆 %1").arg(dstScope),
                          0, 2, TaskUnit::Items, 0, TaskUnit::Rows, true);
        try {
            auto adminDb = connectPgAdminDatabase(request.source, QStringList{srcScope, dstScope});
            const bool exists = queryScopeExistsOnDb(*adminDb, kind, dstScope, {}, false, task.cancel);
            if (exists && request.conflictPolicy == DatabaseCloneConflictPolicy::Abort) {
                recordItem(report, DatabaseCloneObjectKind::DatabaseOrSchema, dstScope,
                           DatabaseCloneItemStatus::Failed, 0, 0,
                           trText("目标数据库已存在，已按策略中止：%1").arg(dstScope));
                return report;
            }
            if (exists && request.conflictPolicy == DatabaseCloneConflictPolicy::DropAndRecreate) {
                dropPostgresDatabaseIfExists(*adminDb, kind, dstScope, task.cancel);
            }
            QElapsedTimer t;
            t.start();
            adminDb->execute(QStringLiteral("CREATE DATABASE %1 WITH TEMPLATE %2")
                                 .arg(quoteIdent(dstScope, kind), quoteIdent(srcScope, kind)),
                             execLimits(), task.cancel);
            recordItem(report, DatabaseCloneObjectKind::DatabaseOrSchema, dstScope,
                       DatabaseCloneItemStatus::Succeeded, 0, t.elapsed(),
                       trText("物理模板克隆完成"));
            progress.setStage(2, 2, trText("已完成"), 2, 2, TaskUnit::Items, 0, TaskUnit::Rows, true);
            return report;
        } catch (const std::exception &e) {
            const QString msg = formatErrorMessage(e);
            if (!isPgActiveSessionError(msg))
                throw;
            report.fellBackFromPgTemplate = true;
            report.fallbackNote = trText("源库存在活跃会话，已自动降级为多 Schema 逻辑直拷。");
            progress.setStage(1, 5, report.fallbackNote, 0, 1, TaskUnit::Items, 0, TaskUnit::Rows, true);
            // Fall back to full multi-schema logical clone across separate src/dst sessions.
            DatabaseCloneRequest fallbackReq = request;
            fallbackReq.sourceDatabase = srcScope;
            fallbackReq.targetDatabase = dstScope;
            fallbackReq.sourceSchema.clear();
            fallbackReq.targetSchema.clear();
            fallbackReq.isSchemaScope = false;
            fallbackReq.options.tryPgTemplateFirst = false;
            DatabaseCloneReport sub = executePostgresDatabaseClone(fallbackReq, plan, task);
            sub.fellBackFromPgTemplate = true;
            sub.fallbackNote = report.fallbackNote;
            return sub;
        }
    }

    // For PG database-level without template, run full multi-schema logical clone.
    if (fam == CloneFamily::Postgres && !request.isSchemaScope) {
        return executePostgresDatabaseClone(request, plan, task);
    }

    const int stageCount = (request.mode == DatabaseCloneMode::SchemaAndData) ? 5
                         : (request.mode == DatabaseCloneMode::SchemaOnly) ? 4 : 3;

    const auto srcProf = scopedProfile(request.source, request.sourceDatabase, request.sourceSchema, request.isSchemaScope);
    auto db = connectDatabase(srcProf);

    // Stage 1: inspect source & target existence
    progress.setStage(1, stageCount, trText("扫描源库对象与元数据"), 0, 1, TaskUnit::Items, 0, TaskUnit::Rows, true);
    const bool dstExists = queryScopeExistsOnDb(*db, kind, request.targetDatabase, request.targetSchema, request.isSchemaScope, task.cancel);
    if (!request.options.preserveTargetScopeOnDrop) {
        if (dstExists && request.conflictPolicy == DatabaseCloneConflictPolicy::Abort &&
            request.mode != DatabaseCloneMode::DataOnly) {
            recordItem(report, DatabaseCloneObjectKind::DatabaseOrSchema, dstScope,
                       DatabaseCloneItemStatus::Failed, 0, 0,
                       trText("目标已存在，已按策略中止：%1").arg(dstScope));
            return report;
        }
        if (!dstExists && request.mode == DatabaseCloneMode::DataOnly) {
            recordItem(report, DatabaseCloneObjectKind::DatabaseOrSchema, dstScope,
                       DatabaseCloneItemStatus::Failed, 0, 0,
                       trText("「仅数据」模式要求目标已存在：%1").arg(dstScope));
            return report;
        }
    }

    const auto bundle = inspectSourceBundle(*db, request, task.cancel,
                                            [&](const QString &name, int done, int tot) {
                                                progress.setStage(1, stageCount,
                                                                  trText("扫描源库对象 · %1 (%2/%3)").arg(name).arg(done).arg(tot),
                                                                  done, tot, TaskUnit::Items);
                                            });

    // Drop & recreate target scope if requested (never drop scope for table-level drag-drop copy).
    if (request.mode != DatabaseCloneMode::DataOnly && !request.options.preserveTargetScopeOnDrop) {
        if (dstExists && request.conflictPolicy == DatabaseCloneConflictPolicy::DropAndRecreate) {
            if (fam == CloneFamily::MySql || fam == CloneFamily::AnalyticalMySql || fam == CloneFamily::ClickHouse) {
                db->execute(QStringLiteral("DROP DATABASE IF EXISTS %1").arg(quoteIdent(dstScope, kind)), execLimits(), task.cancel);
            } else if (fam == CloneFamily::Postgres && request.isSchemaScope) {
                db->execute(QStringLiteral("DROP SCHEMA IF EXISTS %1 CASCADE").arg(quoteIdent(dstScope, kind)), execLimits(), task.cancel);
            } else if (fam == CloneFamily::Oracle || fam == CloneFamily::Dameng) {
                db->execute(QStringLiteral("DROP USER %1 CASCADE").arg(quoteIdent(dstScope, kind)), execLimits(), task.cancel);
            }
        }
        const QString createScope = createTargetScopeSql(request, bundle, false);
        if (!createScope.isEmpty()) {
            try {
                db->execute(createScope, execLimits(), task.cancel);
                recordItem(report, DatabaseCloneObjectKind::DatabaseOrSchema, dstScope,
                           DatabaseCloneItemStatus::Succeeded, 0, 0);
            } catch (const std::exception &e) {
                const QString msg = formatErrorMessage(e);
                if (request.conflictPolicy != DatabaseCloneConflictPolicy::Merge) {
                    recordItem(report, DatabaseCloneObjectKind::DatabaseOrSchema, dstScope,
                               DatabaseCloneItemStatus::Failed, 0, 0, msg, createScope);
                    throw;
                }
            }
        }
    } else if (request.mode != DatabaseCloneMode::DataOnly &&
               request.options.preserveTargetScopeOnDrop &&
               request.conflictPolicy == DatabaseCloneConflictPolicy::DropAndRecreate) {
        toggleForeignKeyChecks(*db, kind, false, task.cancel);
        for (int i = int(bundle.tables.size()) - 1; i >= 0; --i) {
            throwIfCancelled(task.cancel);
            const auto &tbl = bundle.tables[i];
            if (!shouldIncludeObjectKey(request, DatabaseCloneObjectKind::Table, tbl.name))
                continue;
            const QString dstTable = resolveTargetTableName(request.scope, tbl.name);
            const QString dstRef = qualifyObject(dstScope, dstTable, kind);
            try {
                const QString dropSql = (fam == CloneFamily::Postgres)
                    ? QStringLiteral("DROP TABLE IF EXISTS %1 CASCADE").arg(dstRef)
                    : QStringLiteral("DROP TABLE IF EXISTS %1").arg(dstRef);
                db->execute(dropSql, execLimits(), task.cancel);
            } catch (...) {
            }
        }
        toggleForeignKeyChecks(*db, kind, true, cancellation());
    }

    // Create pre-table partition objects (SQL Server PF/PS), custom types & sequences first
    if (request.mode != DatabaseCloneMode::DataOnly) {
        executeClonePreTableDdls(*db, request, bundle.preTableDdls, report, task.cancel);
        for (const auto &tp : bundle.types) {
            throwIfCancelled(task.cancel);
            try {
                db->execute(tp.ddl, execLimits(), task.cancel);
                recordItem(report, DatabaseCloneObjectKind::Type, tp.name, DatabaseCloneItemStatus::Succeeded, 0, 0);
            } catch (const std::exception &e) {
                recordItem(report, DatabaseCloneObjectKind::Type, tp.name,
                           DatabaseCloneItemStatus::Warning, 0, 0, formatErrorMessage(e), tp.ddl);
            }
        }
        for (const auto &seq : bundle.sequences) {
            throwIfCancelled(task.cancel);
            try {
                db->execute(seq.createDdl, execLimits(), task.cancel);
                recordItem(report, DatabaseCloneObjectKind::Sequence, seq.name, DatabaseCloneItemStatus::Succeeded, 0, 0);
            } catch (const std::exception &e) {
                recordItem(report, DatabaseCloneObjectKind::Sequence, seq.name,
                           DatabaseCloneItemStatus::Warning, 0, 0, formatErrorMessage(e), seq.createDdl);
            }
        }
    }

    // Stage 2: Create table skeletons (split out FKs for cycle safety)
    QVector<QPair<QString, QString>> deferredFks;
    if (request.mode != DatabaseCloneMode::DataOnly) {
        const int totalTables = int(bundle.tables.size());
        for (int i = 0; i < totalTables; ++i) {
            throwIfCancelled(task.cancel);
            const auto &tbl = bundle.tables[i];
            if (!shouldIncludeObjectKey(request, DatabaseCloneObjectKind::Table, tbl.name))
                continue;
            const QString dstTable = resolveTargetTableName(request.scope, tbl.name);
            const QString reportName = (dstTable == tbl.name)
                ? tbl.name
                : QStringLiteral("%1 -> %2").arg(tbl.name, dstTable);
            QElapsedTimer t;
            t.start();
            progress.setStage(2, stageCount,
                              trText("创建表骨架 · %1 (%2/%3)").arg(reportName).arg(i + 1).arg(qMax(1, totalTables)),
                              i, qMax(1, totalTables), TaskUnit::Tables);

            if (request.conflictPolicy == DatabaseCloneConflictPolicy::Merge &&
                isTableExistsInTarget(*db, kind, dstScope, dstTable, task.cancel)) {
                recordItem(report, DatabaseCloneObjectKind::Table, reportName,
                           DatabaseCloneItemStatus::Skipped, 0, t.elapsed(), trText("目标表已存在"));
                continue;
            }

            QString rawDdl = tbl.createDdl;
            if (rawDdl.trimmed().isEmpty()) {
                // Fast fallback via CREATE TABLE ... LIKE on MySQL family
                if (fam == CloneFamily::MySql || fam == CloneFamily::AnalyticalMySql) {
                    rawDdl = QStringLiteral("CREATE TABLE %1 LIKE %2")
                                 .arg(qualifyObject(dstScope, dstTable, kind),
                                      qualifyObject(srcScope, tbl.name, kind));
                } else {
                    recordItem(report, DatabaseCloneObjectKind::Table, reportName,
                               DatabaseCloneItemStatus::Warning, 0, t.elapsed(), trText("未能提取建表 DDL"));
                    continue;
                }
            } else {
                const auto split = splitTableForeignKeysFromDdl(rawDdl, kind, srcScope, dstScope, dstTable);
                rawDdl = rewriteObjectDdlScope(split.skeletonDdl, kind, srcScope, dstScope, request.options.stripDefiner);
                // Ensure table header targets dstScope even if SHOW CREATE TABLE omitted schema qualifier
                if (fam == CloneFamily::MySql || fam == CloneFamily::AnalyticalMySql || fam == CloneFamily::ClickHouse) {
                    const QString unqualified = QRegularExpression::escape(quoteIdent(tbl.name, kind));
                    QRegularExpression headerRe(QStringLiteral("^(CREATE\\s+(?:TEMPORARY\\s+)?TABLE\\s+(?:IF\\s+NOT\\s+EXISTS\\s+)?)%1(?=\\s*\\()").arg(unqualified),
                                                QRegularExpression::CaseInsensitiveOption);
                    if (headerRe.match(rawDdl).hasMatch()) {
                        rawDdl.replace(headerRe, QStringLiteral("\\1%1").arg(qualifyObject(dstScope, dstTable, kind)));
                    }
                }
                if (!request.scope.tableRenames.isEmpty())
                    rawDdl = rewriteObjectDdlTableRenames(rawDdl, kind, request.scope.tableRenames);
                for (int fi = 0; fi < int(split.deferredForeignKeySqls.size()); ++fi) {
                    const QString fkSql = request.scope.tableRenames.isEmpty()
                        ? split.deferredForeignKeySqls[fi]
                        : rewriteObjectDdlTableRenames(split.deferredForeignKeySqls[fi], kind, request.scope.tableRenames);
                    deferredFks.push_back({QStringLiteral("%1#fk%2").arg(dstTable).arg(fi + 1), fkSql});
                }
            }

            try {
                db->execute(rawDdl, execLimits(), task.cancel);
                if (!tbl.postCreatePartitionDdls.isEmpty()) {
                    executeClonePostCreatePartitions(
                        *db, kind, request, srcScope, dstScope, tbl.name, dstTable,
                        tbl.postCreatePartitionDdls, report, task.cancel);
                }
                recordItem(report, DatabaseCloneObjectKind::Table, reportName,
                           DatabaseCloneItemStatus::Succeeded, 0, t.elapsed());
            } catch (const std::exception &e) {
                const QString msg = formatErrorMessage(e);
                recordItem(report, DatabaseCloneObjectKind::Table, reportName,
                           request.options.continueOnError ? DatabaseCloneItemStatus::Warning : DatabaseCloneItemStatus::Failed,
                           0, t.elapsed(), msg, rawDdl);
                if (!request.options.continueOnError)
                    throw;
            }
        }
        // Extra secondary indexes (PG)
        for (const QString &idxDdl : bundle.extraIndexes) {
            throwIfCancelled(task.cancel);
            const QString rewritten = rewriteObjectDdlScope(idxDdl, kind, srcScope, dstScope, false);
            try {
                db->execute(rewritten, execLimits(), task.cancel);
            } catch (...) {
            }
        }
    }

    // Stage 3: Server-side zero-roundtrip INSERT ... SELECT data copy
    if (request.mode != DatabaseCloneMode::SchemaOnly) {
        const int dataStage = (request.mode == DatabaseCloneMode::DataOnly) ? 2 : 3;
        toggleForeignKeyChecks(*db, kind, false, task.cancel);

        const qint64 totalEst = qMax<qint64>(1, bundle.totalEstimatedRows());
        qint64 estDone = 0;
        const int totalTables = int(bundle.tables.size());

        for (int i = 0; i < totalTables; ++i) {
            throwIfCancelled(task.cancel);
            const auto &tbl = bundle.tables[i];
            if (!shouldIncludeObjectKey(request, DatabaseCloneObjectKind::Data, tbl.name))
                continue;
            QElapsedTimer t;
            t.start();
            progress.reportFraction(dataStage, stageCount,
                                    std::clamp(double(estDone) / double(totalEst), 0.0, 1.0),
                                    trText("服务端直拷数据 · %1 (%2/%3)").arg(tbl.name).arg(i + 1).arg(qMax(1, totalTables)),
                                    i, qMax(1, totalTables), TaskUnit::Tables,
                                    report.totalRowsCopied, TaskUnit::Rows);

            const QString dstTable = resolveTargetTableName(request.scope, tbl.name);
            const QString reportName = (dstTable == tbl.name)
                ? tbl.name
                : QStringLiteral("%1 -> %2").arg(tbl.name, dstTable);
            const QString srcRef = qualifyObject(srcScope, tbl.name, kind);
            const QString dstRef = qualifyObject(dstScope, dstTable, kind);
            QString colExpr;
            if (!tbl.insertColumns.isEmpty()) {
                QStringList qcols;
                for (const QString &c : tbl.insertColumns)
                    qcols.push_back(quoteIdent(c, kind));
                colExpr = qcols.join(QStringLiteral(", "));
            }
            const QString insertSql = colExpr.isEmpty()
                ? QStringLiteral("INSERT INTO %1 SELECT * FROM %2").arg(dstRef, srcRef)
                : (fam == CloneFamily::Postgres && tbl.hasIdentityColumn)
                    ? QStringLiteral("INSERT INTO %1 (%2) OVERRIDING SYSTEM VALUE SELECT %2 FROM %3").arg(dstRef, colExpr, srcRef)
                    : QStringLiteral("INSERT INTO %1 (%2) SELECT %2 FROM %3").arg(dstRef, colExpr, srcRef);

            try {
                if (request.options.truncateTargetBeforeDataCopy) {
                    try {
                        db->execute(QStringLiteral("DELETE FROM %1").arg(dstRef), execLimits(), task.cancel);
                    } catch (...) {
                    }
                }
                if (fam == CloneFamily::SqlServer && tbl.hasIdentityColumn)
                    db->execute(QStringLiteral("SET IDENTITY_INSERT %1 ON").arg(dstRef), execLimits(), task.cancel);
                const auto res = db->execute(insertSql, execLimits(), task.cancel);
                if (fam == CloneFamily::SqlServer && tbl.hasIdentityColumn)
                    db->execute(QStringLiteral("SET IDENTITY_INSERT %1 OFF").arg(dstRef), execLimits(), task.cancel);
                const qint64 copied = res.affectedRows >= 0 ? res.affectedRows : tbl.estimatedRows;
                estDone += qMax<qint64>(0, tbl.estimatedRows);
                recordItem(report, DatabaseCloneObjectKind::Data, reportName,
                           DatabaseCloneItemStatus::Succeeded, copied, t.elapsed());
                progress.reportFraction(dataStage, stageCount,
                                        std::clamp(double(estDone) / double(totalEst), 0.0, 1.0),
                                        trText("服务端直拷数据 · %1 (%2/%3)").arg(reportName).arg(i + 1).arg(qMax(1, totalTables)),
                                        i + 1, qMax(1, totalTables), TaskUnit::Tables,
                                        report.totalRowsCopied, TaskUnit::Rows, true);
            } catch (const std::exception &e) {
                if (fam == CloneFamily::SqlServer && tbl.hasIdentityColumn) {
                    try {
                        db->execute(QStringLiteral("SET IDENTITY_INSERT %1 OFF").arg(dstRef), execLimits(), cancellation());
                    } catch (...) {
                    }
                }
                const QString msg = formatErrorMessage(e);
                recordItem(report, DatabaseCloneObjectKind::Data, reportName,
                           request.options.continueOnError ? DatabaseCloneItemStatus::Warning : DatabaseCloneItemStatus::Failed,
                           0, t.elapsed(), msg, insertSql);
                if (!request.options.continueOnError) {
                    toggleForeignKeyChecks(*db, kind, true, cancellation());
                    throw;
                }
            }
        }
        toggleForeignKeyChecks(*db, kind, true, task.cancel);
    }

    // Stage 4: Sequences & Deferred Foreign Keys
    const int fkStage = (request.mode == DatabaseCloneMode::SchemaAndData) ? 4 : 3;
    syncTargetSequences(*db, request, bundle.sequences, bundle.tables, report, task.cancel);
    if (request.mode != DatabaseCloneMode::DataOnly) {
        executeDeferredForeignKeys(*db, request, deferredFks, report, progress, fkStage, stageCount, task.cancel);
    }

    // Stage 5: Views, Routines, Triggers, Events
    if (request.mode != DatabaseCloneMode::DataOnly) {
        const int objStage = (request.mode == DatabaseCloneMode::SchemaOnly) ? 4 : 5;
        executeViewsMultiPass(*db, request, bundle.views, report, progress, objStage, stageCount, task.cancel);
        executeRoutinesAndTriggers(*db, request, bundle.routines, bundle.triggers, bundle.events,
                                   report, progress, objStage, stageCount, task.cancel);
        progress.setStage(objStage, stageCount, trText("已完成"), 1, 1, TaskUnit::Items,
                          report.totalRowsCopied, TaskUnit::Rows, true);
    }
    return report;
}

} // namespace

DatabaseCloneReport executeLocalFileCopy(const DatabaseCloneRequest &request,
                                          const TaskContext &task) {
    DatabaseCloneReport report;
    report.strategyUsed = DatabaseCloneStrategy::LocalFileBackup;
    CloneProgressTracker progress(request.mode, task);
    QElapsedTimer timer;
    timer.start();

    const QString srcPath = request.sourceScopeName();
    const QString dstPath = request.targetScopeName();
    if (!QFileInfo(srcPath).isFile()) {
        recordItem(report, DatabaseCloneObjectKind::DatabaseOrSchema, dstPath,
                   DatabaseCloneItemStatus::Failed, 0, 0,
                   trText("源 SQLite 数据库文件不存在：%1").arg(srcPath));
        return report;
    }
    const bool dstExists = QFileInfo::exists(dstPath);
    if (dstExists && request.conflictPolicy == DatabaseCloneConflictPolicy::Abort) {
        recordItem(report, DatabaseCloneObjectKind::DatabaseOrSchema, dstPath,
                   DatabaseCloneItemStatus::Failed, 0, 0,
                   trText("目标文件已存在，已按策略中止：%1").arg(dstPath));
        return report;
    }
    if (isCancelled(task.cancel)) {
        report.cancelled = true;
        return report;
    }

    const QFileInfo output(dstPath);
    QDir().mkpath(output.absolutePath());
    QTemporaryFile temporary(QDir(output.absolutePath()).filePath(QStringLiteral(".quesail-clone-XXXXXX")));
    if (!temporary.open()) {
        recordItem(report, DatabaseCloneObjectKind::DatabaseOrSchema, dstPath,
                   DatabaseCloneItemStatus::Failed, 0, timer.elapsed(), temporary.errorString());
        return report;
    }
    const QString tmpPath = temporary.fileName();
    temporary.close();
    QFile::remove(tmpPath);

    progress.setStage(2, 5, trText("正在执行拷贝"), 0, 1, TaskUnit::Items, 0, TaskUnit::Rows, true);
    if (!QFile::copy(srcPath, tmpPath)) {
        recordItem(report, DatabaseCloneObjectKind::DatabaseOrSchema, dstPath,
                   DatabaseCloneItemStatus::Failed, 0, timer.elapsed(),
                   trText("无法保存目标 SQLite 文件：%1").arg(dstPath));
        return report;
    }
    if (dstExists && request.conflictPolicy == DatabaseCloneConflictPolicy::DropAndRecreate) {
        if (!QFile::remove(output.absoluteFilePath())) {
            QFile::remove(tmpPath);
            recordItem(report, DatabaseCloneObjectKind::DatabaseOrSchema, dstPath,
                       DatabaseCloneItemStatus::Failed, 0, timer.elapsed(),
                       trText("无法移除已存在的目标文件：%1").arg(dstPath));
            return report;
        }
    }
    if (!QFile::rename(tmpPath, output.absoluteFilePath())) {
        QFile::remove(tmpPath);
        recordItem(report, DatabaseCloneObjectKind::DatabaseOrSchema, dstPath,
                   DatabaseCloneItemStatus::Failed, 0, timer.elapsed(),
                   trText("无法保存目标 SQLite 文件：%1").arg(dstPath));
        return report;
    }
    recordItem(report, DatabaseCloneObjectKind::DatabaseOrSchema, dstPath,
               DatabaseCloneItemStatus::Succeeded, 0, timer.elapsed(),
               trText("在线热备完成"));
    progress.setStage(5, 5, trText("已完成"), 1, 1, TaskUnit::Items, 0, TaskUnit::Rows, true);
    return report;
}

DatabaseCloneReport executeSameConnectionClone(const DatabaseCloneRequest &request,
                                               const DatabaseClonePlan &plan,
                                               const TaskContext &task) {
    if (plan.strategy == DatabaseCloneStrategy::LocalFileBackup) {
        const auto fam = classifyCloneFamily(request.source.driver);
        if (fam == CloneFamily::AccessFile ||
            (fam == CloneFamily::Firebird && request.source.firebirdEmbedded)) {
            return executeLocalFileCopy(request, task);
        }
        const bool canUseHotBackup = (request.mode == DatabaseCloneMode::SchemaAndData &&
                                      request.conflictPolicy != DatabaseCloneConflictPolicy::Merge &&
                                      request.scope.isFullScope() &&
                                      request.retryObjectKeys.isEmpty());
        if (canUseHotBackup)
            return executeSqliteFileBackup(request, task);
        return executeSqliteLogicalClone(request, task);
    }
    return executeSameConnectionSqlClone(request, plan, task);
}

} // namespace quesail::clone_internal
