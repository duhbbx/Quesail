// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "database_clone_internal.hpp"

#include "quesail/i18n.hpp"

#include <QElapsedTimer>
#include <QHash>
#include <QRegularExpression>
#include <stdexcept>

namespace quesail::clone_internal {
namespace {

QueryLimits ddlLimits() {
    QueryLimits lim;
    lim.maxRows = 1000;
    lim.maxCellBytes = 1048576;
    lim.maxBytes = 64 * 1024 * 1024;
    return lim;
}

QString buildPlaceholderViewSql(DatabaseKind kind, const QString &dstScope, const QString &viewName) {
    const QString target = qualifyObject(dstScope, viewName, kind);
    const CloneFamily fam = classifyCloneFamily(kind);
    if (fam == CloneFamily::MySql || fam == CloneFamily::AnalyticalMySql ||
        fam == CloneFamily::Postgres || fam == CloneFamily::Oracle || fam == CloneFamily::Dameng) {
        return QStringLiteral("CREATE OR REPLACE VIEW %1 AS SELECT 1 AS __quesail_placeholder").arg(target);
    }
    return {};
}

} // namespace

QString extractForeignKeyReferencedTable(const QString &fkSql, DatabaseKind kind) {
    if (fkSql.trimmed().isEmpty())
        return {};
    const auto dialect = lexicalDialectFor(kind);
    const std::string utf8 = fkSql.toUtf8().toStdString();
    const auto lexed = sql::lex(utf8, dialect);
    bool seenReferences = false;
    QStringList identChain;
    for (const auto &tok : lexed.tokens) {
        if (tok.kind == sql::TokenKind::Comment)
            continue;
        const QString text = QString::fromUtf8(utf8.data() + tok.begin, int(tok.end - tok.begin));
        if (!seenReferences) {
            if (text.compare(QStringLiteral("REFERENCES"), Qt::CaseInsensitive) == 0)
                seenReferences = true;
            continue;
        }
        if (tok.kind == sql::TokenKind::Symbol && text == QStringLiteral("."))
            continue;
        if (tok.kind == sql::TokenKind::Symbol && text == QStringLiteral("("))
            break;
        if (tok.kind == sql::TokenKind::Identifier || tok.kind == sql::TokenKind::Word) {
            identChain.push_back(stripIdentifierQuotes(text));
        } else {
            break;
        }
    }
    return identChain.isEmpty() ? QString{} : identChain.last().trimmed().toLower();
}

void toggleForeignKeyChecks(Database &db, DatabaseKind kind, bool enable, const Cancellation &cancel) {
    const CloneFamily fam = classifyCloneFamily(kind);
    try {
        if (fam == CloneFamily::MySql) {
            db.execute(QStringLiteral("SET SESSION FOREIGN_KEY_CHECKS = %1").arg(enable ? 1 : 0), ddlLimits(), cancel);
            db.execute(QStringLiteral("SET SESSION UNIQUE_CHECKS = %1").arg(enable ? 1 : 0), ddlLimits(), cancel);
        } else if (fam == CloneFamily::SQLite) {
            db.execute(QStringLiteral("PRAGMA foreign_keys = %1").arg(enable ? QStringLiteral("ON") : QStringLiteral("OFF")), ddlLimits(), cancel);
        } else if (fam == CloneFamily::Postgres) {
            db.execute(QStringLiteral("SET session_replication_role = '%1'")
                           .arg(enable ? QStringLiteral("origin") : QStringLiteral("replica")),
                       ddlLimits(), cancel);
        }
    } catch (...) {
        // Non-superuser sessions may not change replication_role; deferred FKs still guarantee safety.
    }
}

void executeDeferredForeignKeys(Database &targetDb,
                                const DatabaseCloneRequest &request,
                                const QVector<QPair<QString, QString>> &fks,
                                DatabaseCloneReport &report,
                                CloneProgressTracker &progress,
                                int stageIndex,
                                int stageCount,
                                const Cancellation &cancel) {
    if (fks.isEmpty())
        return;
    const int total = int(fks.size());
    for (int i = 0; i < total; ++i) {
        throwIfCancelled(cancel);
        const QString &name = fks[i].first;
        const QString &sql = fks[i].second;
        if (!shouldIncludeObjectKey(request, DatabaseCloneObjectKind::ForeignKey, name))
            continue;
        if (request.options.stripExternalForeignKeys) {
            const QString refTable = extractForeignKeyReferencedTable(sql, request.target.driver);
            if (!refTable.isEmpty() && !request.options.allowedForeignKeyTargets.contains(refTable)) {
                recordItem(report, DatabaseCloneObjectKind::ForeignKey, name,
                           DatabaseCloneItemStatus::Skipped, 0, 0,
                           trText("已按策略剥离指向外部父表 %1 的外键约束").arg(refTable));
                continue;
            }
        }
        QElapsedTimer t;
        t.start();
        progress.setStage(stageIndex, stageCount,
                          trText("补挂外键约束 · %1 (%2/%3)").arg(name).arg(i + 1).arg(total),
                          i, total, TaskUnit::Items);
        try {
            targetDb.execute(sql, ddlLimits(), cancel);
            recordItem(report, DatabaseCloneObjectKind::ForeignKey, name,
                       DatabaseCloneItemStatus::Succeeded, 0, t.elapsed());
        } catch (const std::exception &e) {
            const QString msg = formatErrorMessage(e);
            if (request.options.continueOnError) {
                recordItem(report, DatabaseCloneObjectKind::ForeignKey, name,
                           DatabaseCloneItemStatus::Warning, 0, t.elapsed(), msg, sql);
            } else {
                recordItem(report, DatabaseCloneObjectKind::ForeignKey, name,
                           DatabaseCloneItemStatus::Failed, 0, t.elapsed(), msg, sql);
                throw;
            }
        }
    }
}

void executeViewsMultiPass(Database &targetDb,
                           const DatabaseCloneRequest &request,
                           const QVector<CloneObjectDdl> &views,
                           DatabaseCloneReport &report,
                           CloneProgressTracker &progress,
                           int stageIndex,
                           int stageCount,
                           const Cancellation &cancel) {
    if (views.isEmpty())
        return;
    const DatabaseKind kind = request.target.driver;
    const QString srcScope = request.sourceScopeName();
    const QString dstScope = request.targetScopeName();

    QVector<QPair<QString, QString>> nameAndDdl;
    QHash<QString, CloneObjectDdl> byName;
    for (const auto &v : views) {
        if (!shouldIncludeObjectKey(request, DatabaseCloneObjectKind::View, v.name))
            continue;
        QString rewritten = rewriteObjectDdlScope(
            v.ddl, kind, srcScope, dstScope, request.options.stripDefiner);
        if (!request.scope.tableRenames.isEmpty())
            rewritten = rewriteObjectDdlTableRenames(rewritten, kind, request.scope.tableRenames);
        nameAndDdl.push_back({v.name, rewritten});
        CloneObjectDdl copy = v;
        copy.ddl = rewritten;
        byName.insert(v.name, copy);
    }
    if (nameAndDdl.isEmpty())
        return;

    QStringList remaining = orderViewsByReference(nameAndDdl, kind);
    const int total = int(remaining.size());
    int completed = 0;
    QHash<QString, QString> lastErrors;
    bool placeholderCreated = false;

    const int maxPasses = qMax(3, total + 1);
    for (int pass = 0; pass < maxPasses && !remaining.isEmpty(); ++pass) {
        throwIfCancelled(cancel);
        QStringList nextRemaining;
        int progressed = 0;
        for (const QString &vname : remaining) {
            throwIfCancelled(cancel);
            const auto &obj = byName[vname];
            QElapsedTimer t;
            t.start();
            try {
                targetDb.executeDefinition(obj.ddl, ddlLimits(), cancel);
                recordItem(report, DatabaseCloneObjectKind::View, vname,
                           DatabaseCloneItemStatus::Succeeded, 0, t.elapsed());
                ++completed;
                ++progressed;
                progress.setStage(stageIndex, stageCount,
                                  trText("创建视图 · %1 (%2/%3)").arg(vname).arg(completed).arg(total),
                                  completed, total, TaskUnit::Items);
            } catch (const std::exception &e) {
                lastErrors.insert(vname, formatErrorMessage(e));
                nextRemaining.push_back(vname);
            }
        }
        remaining = nextRemaining;
        if (!remaining.isEmpty() && progressed == 0) {
            if (!placeholderCreated) {
                // Break mutual view cycles with temporary placeholder views.
                bool anyPlaceholder = false;
                for (const QString &vname : remaining) {
                    const QString ph = buildPlaceholderViewSql(kind, dstScope, vname);
                    if (ph.isEmpty() || byName[vname].isMaterializedView)
                        continue;
                    try {
                        targetDb.execute(ph, ddlLimits(), cancel);
                        anyPlaceholder = true;
                    } catch (...) {
                    }
                }
                placeholderCreated = true;
                if (anyPlaceholder)
                    continue;
            }
            break;
        }
    }

    for (const QString &vname : remaining) {
        const auto &obj = byName[vname];
        const QString err = lastErrors.value(vname, trText("视图依赖未收敛"));
        recordItem(report, DatabaseCloneObjectKind::View, vname,
                   request.options.continueOnError ? DatabaseCloneItemStatus::Warning : DatabaseCloneItemStatus::Failed,
                   0, 0, err, obj.ddl);
        if (!request.options.continueOnError)
            throw std::runtime_error(err.toUtf8().constData());
    }
}

void executeRoutinesAndTriggers(Database &targetDb,
                                const DatabaseCloneRequest &request,
                                const QVector<CloneObjectDdl> &routines,
                                const QVector<CloneObjectDdl> &triggers,
                                const QVector<CloneObjectDdl> &events,
                                DatabaseCloneReport &report,
                                CloneProgressTracker &progress,
                                int stageIndex,
                                int stageCount,
                                const Cancellation &cancel) {
    const DatabaseKind kind = request.target.driver;
    const CloneFamily fam = classifyCloneFamily(kind);
    const QString srcScope = request.sourceScopeName();
    const QString dstScope = request.targetScopeName();

    if (fam == CloneFamily::Postgres && !routines.isEmpty()) {
        try {
            targetDb.execute(QStringLiteral("SET check_function_bodies = off"), ddlLimits(), cancel);
        } catch (...) {
        }
    }

    const int total = int(routines.size()) + int(triggers.size()) + int(events.size());
    int done = 0;

    auto runList = [&](const QVector<CloneObjectDdl> &items, const QString &label) {
        for (const auto &item : items) {
            throwIfCancelled(cancel);
            if (!shouldIncludeObjectKey(request, item.kind, item.name))
                continue;
            QString sql = rewriteObjectDdlScope(
                item.ddl, kind, srcScope, dstScope, request.options.stripDefiner);
            if (!request.scope.tableRenames.isEmpty())
                sql = rewriteObjectDdlTableRenames(sql, kind, request.scope.tableRenames);
            QElapsedTimer t;
            t.start();
            progress.setStage(stageIndex, stageCount,
                              trText("创建%1 · %2 (%3/%4)").arg(label, item.name).arg(done + 1).arg(qMax(1, total)),
                              done, qMax(1, total), TaskUnit::Items);
            try {
                targetDb.executeDefinition(sql, ddlLimits(), cancel);
                recordItem(report, item.kind, item.name,
                           DatabaseCloneItemStatus::Succeeded, 0, t.elapsed());
            } catch (const std::exception &e) {
                const QString msg = formatErrorMessage(e);
                recordItem(report, item.kind, item.name,
                           request.options.continueOnError ? DatabaseCloneItemStatus::Warning : DatabaseCloneItemStatus::Failed,
                           0, t.elapsed(), msg, sql);
                if (!request.options.continueOnError)
                    throw;
            }
            ++done;
        }
    };

    runList(routines, trText("函数 / 过程"));
    runList(triggers, trText("触发器"));
    runList(events, trText("事件"));

    if (fam == CloneFamily::Postgres && !routines.isEmpty()) {
        try {
            targetDb.execute(QStringLiteral("SET check_function_bodies = on"), ddlLimits(), cancel);
        } catch (...) {
        }
    }

    // Recompile invalid objects on Oracle / Dameng.
    if ((fam == CloneFamily::Oracle || fam == CloneFamily::Dameng) && !routines.isEmpty()) {
        try {
            targetDb.execute(
                QStringLiteral("BEGIN DBMS_UTILITY.COMPILE_SCHEMA(schema => '%1', compile_all => FALSE); END;")
                    .arg(escapeSqlLiteral(dstScope.toUpper())),
                ddlLimits(), cancel);
        } catch (...) {
        }
    }
}

void syncTargetSequences(Database &targetDb,
                         const DatabaseCloneRequest &request,
                         const QVector<CloneSequenceInfo> &sequences,
                         const QVector<CloneTableInfo> &tables,
                         DatabaseCloneReport &report,
                         const Cancellation &cancel) {
    if (!request.options.syncSequences)
        return;
    const DatabaseKind kind = request.target.driver;
    const CloneFamily fam = classifyCloneFamily(kind);
    const QString dstScope = request.targetScopeName();

    if (fam == CloneFamily::Postgres) {
        for (const auto &seq : sequences) {
            throwIfCancelled(cancel);
            const QString qSeq = qualifyObject(dstScope, seq.name, kind);
            try {
                targetDb.execute(
                    QStringLiteral("SELECT setval('%1', %2, %3)")
                        .arg(escapeSqlLiteral(qSeq))
                        .arg(seq.lastValue)
                        .arg(seq.isCalled ? QStringLiteral("true") : QStringLiteral("false")),
                    ddlLimits(), cancel);
                recordItem(report, DatabaseCloneObjectKind::Sequence, seq.name,
                           DatabaseCloneItemStatus::Succeeded, 0, 0, trText("已同步序列水位"));
            } catch (const std::exception &e) {
                recordItem(report, DatabaseCloneObjectKind::Sequence, seq.name,
                           DatabaseCloneItemStatus::Warning, 0, 0, formatErrorMessage(e));
            }
        }
    } else if (fam == CloneFamily::MySql) {
        for (const auto &tbl : tables) {
            if (tbl.autoIncrement <= 1)
                continue;
            throwIfCancelled(cancel);
            try {
                const QString dstTable = resolveTargetTableName(request.scope, tbl.name);
                targetDb.execute(
                    QStringLiteral("ALTER TABLE %1 AUTO_INCREMENT = %2")
                        .arg(qualifyObject(dstScope, dstTable, kind))
                        .arg(tbl.autoIncrement),
                    ddlLimits(), cancel);
            } catch (...) {
            }
        }
    }
}

} // namespace quesail::clone_internal
