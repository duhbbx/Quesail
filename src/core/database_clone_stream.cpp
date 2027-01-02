// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "database_clone_internal.hpp"

#include "quesail/i18n.hpp"
#include "quesail/sql_file_task.hpp"

#include <QDateTime>
#include <QElapsedTimer>
#include <QMutex>
#include <QRegularExpression>
#include <QThread>
#include <algorithm>
#include <atomic>
#include <memory>
#include <stdexcept>
#include <vector>

namespace quesail::clone_internal {
namespace {

QueryLimits execLimits() {
    QueryLimits lim;
    lim.maxRows = 10000;
    lim.maxCellBytes = 1048576;
    lim.maxBytes = 64 * 1024 * 1024;
    return lim;
}

QueryLimits streamReadLimits(int batchRows) {
    QueryLimits lim;
    lim.maxRows = qMax(100, qMin(2000, batchRows));
    lim.maxCellBytes = 1048576;
    lim.maxBytes = 32 * 1024 * 1024;
    return lim;
}

QString formatSqlValueLiteral(const QVariant &v, DatabaseKind kind) {
    if (!v.isValid() || v.isNull())
        return QStringLiteral("NULL");
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    const int typeId = v.typeId();
#else
    const int typeId = v.userType();
#endif
    if (typeId == QMetaType::Bool) {
        const CloneFamily fam = classifyCloneFamily(kind);
        if (fam == CloneFamily::Postgres || fam == CloneFamily::DuckDb)
            return v.toBool() ? QStringLiteral("TRUE") : QStringLiteral("FALSE");
        return v.toBool() ? QStringLiteral("1") : QStringLiteral("0");
    }
    if (typeId == QMetaType::Int || typeId == QMetaType::UInt ||
        typeId == QMetaType::LongLong || typeId == QMetaType::ULongLong ||
        typeId == QMetaType::Short || typeId == QMetaType::UShort) {
        return v.toString();
    }
    if (typeId == QMetaType::Double || typeId == QMetaType::Float) {
        return QString::number(v.toDouble(), 'g', 17);
    }
    if (typeId == QMetaType::QByteArray) {
        const QByteArray bytes = v.toByteArray();
        const QString hex = QString::fromLatin1(bytes.toHex());
        const CloneFamily fam = classifyCloneFamily(kind);
        if (fam == CloneFamily::Postgres)
            return QStringLiteral("'\\x%1'::bytea").arg(hex);
        if (fam == CloneFamily::SqlServer)
            return QStringLiteral("0x%1").arg(hex);
        return QStringLiteral("X'%1'").arg(hex);
    }
    if (typeId == QMetaType::QDateTime) {
        return QStringLiteral("'%1'").arg(v.toDateTime().toString(QStringLiteral("yyyy-MM-dd HH:mm:ss.zzz")));
    }
    if (typeId == QMetaType::QDate) {
        return QStringLiteral("'%1'").arg(v.toDate().toString(QStringLiteral("yyyy-MM-dd")));
    }
    if (typeId == QMetaType::QTime) {
        return QStringLiteral("'%1'").arg(v.toTime().toString(QStringLiteral("HH:mm:ss.zzz")));
    }
    QString s = v.toString();
    s.replace(QLatin1Char('\''), QStringLiteral("''"));
    if (classifyCloneFamily(kind) == CloneFamily::MySql) {
        s.replace(QLatin1Char('\\'), QStringLiteral("\\\\"));
    }
    return QStringLiteral("'%1'").arg(s);
}

QString buildPlaceholderList(int count, DatabaseKind kind) {
    const CloneFamily fam = classifyCloneFamily(kind);
    QStringList parts;
    parts.reserve(count);
    for (int i = 0; i < count; ++i) {
        if (fam == CloneFamily::Postgres)
            parts.push_back(QStringLiteral("$%1").arg(i + 1));
        else if (fam == CloneFamily::Oracle || fam == CloneFamily::Dameng)
            parts.push_back(QStringLiteral(":%1").arg(i + 1));
        else
            parts.push_back(QStringLiteral("?"));
    }
    return parts.join(QStringLiteral(", "));
}

QString buildPagedSelectSql(const QString &baseSelect,
                            DatabaseKind kind,
                            qint64 limit,
                            qint64 offset) {
    const CloneFamily fam = classifyCloneFamily(kind);
    if (fam == CloneFamily::Oracle || fam == CloneFamily::Dameng || fam == CloneFamily::SqlServer) {
        return QStringLiteral("%1 ORDER BY 1 OFFSET %2 ROWS FETCH NEXT %3 ROWS ONLY")
            .arg(baseSelect)
            .arg(offset)
            .arg(limit);
    }
    return QStringLiteral("%1 LIMIT %2 OFFSET %3").arg(baseSelect).arg(limit).arg(offset);
}

qint64 writeBatchRows(Database &targetDb,
                      DatabaseKind kind,
                      const QString &dstRef,
                      const QStringList &columns,
                      const QVector<QVector<QVariant>> &rows,
                      const Cancellation &cancel,
                      bool overridingSystemValue = false) {
    if (rows.isEmpty())
        return 0;
    const int colCount = int(columns.size());
    QString colExpr;
    if (colCount > 0) {
        QStringList quoted;
        quoted.reserve(colCount);
        for (const QString &c : columns)
            quoted.push_back(quoteIdent(c, kind));
        colExpr = QStringLiteral("(%1)").arg(quoted.join(QStringLiteral(", ")));
    }
    const QString overrideClause = (overridingSystemValue && classifyCloneFamily(kind) == CloneFamily::Postgres)
        ? QStringLiteral(" OVERRIDING SYSTEM VALUE")
        : QString{};

    // Prefer native prepared batch insert when driver supports it.
    if (colCount > 0) {
        const QString preparedSql = QStringLiteral("INSERT INTO %1 %2%3 VALUES (%4)")
                                        .arg(dstRef, colExpr, overrideClause, buildPlaceholderList(colCount, kind));
        const auto batchRes = targetDb.executePreparedBatch(preparedSql, rows, cancel);
        if (batchRes.supported) {
            if (batchRes.cancelled)
                throw std::runtime_error("__QUESAIL_CLONE_CANCELLED__");
            if (batchRes.failedIndex >= 0 || !batchRes.error.isEmpty())
                throw std::runtime_error(batchRes.error.toUtf8().constData());
            return qint64(rows.size());
        }
    }

    // Fallback: multi-row VALUES insert (bounded chunk) or single-row inserts.
    if (supportsMultiRowValuesInsert(kind)) {
        const int maxPerStmt = 200;
        for (int start = 0; start < int(rows.size()); start += maxPerStmt) {
            throwIfCancelled(cancel);
            const int end = qMin(int(rows.size()), start + maxPerStmt);
            QStringList tuples;
            tuples.reserve(end - start);
            for (int r = start; r < end; ++r) {
                QStringList vals;
                vals.reserve(int(rows[r].size()));
                for (const auto &v : rows[r])
                    vals.push_back(formatSqlValueLiteral(v, kind));
                tuples.push_back(QStringLiteral("(%1)").arg(vals.join(QStringLiteral(", "))));
            }
            const QString sql = colExpr.isEmpty()
                ? QStringLiteral("INSERT INTO %1%2 VALUES %3").arg(dstRef, overrideClause, tuples.join(QStringLiteral(", ")))
                : QStringLiteral("INSERT INTO %1 %2%3 VALUES %4").arg(dstRef, colExpr, overrideClause, tuples.join(QStringLiteral(", ")));
            targetDb.execute(sql, execLimits(), cancel);
        }
        return qint64(rows.size());
    }

    for (const auto &row : rows) {
        throwIfCancelled(cancel);
        QStringList vals;
        vals.reserve(int(row.size()));
        for (const auto &v : row)
            vals.push_back(formatSqlValueLiteral(v, kind));
        const QString sql = colExpr.isEmpty()
            ? QStringLiteral("INSERT INTO %1%2 VALUES (%3)").arg(dstRef, overrideClause, vals.join(QStringLiteral(", ")))
            : QStringLiteral("INSERT INTO %1 %2%3 VALUES (%4)").arg(dstRef, colExpr, overrideClause, vals.join(QStringLiteral(", ")));
        targetDb.execute(sql, execLimits(), cancel);
    }
    return qint64(rows.size());
}

} // namespace

qint64 streamQualifiedTableRows(Database &sourceDb,
                                Database &targetDb,
                                DatabaseKind srcKind,
                                DatabaseKind dstKind,
                                const QString &srcRef,
                                const QString &dstRef,
                                const CloneTableInfo &tbl,
                                int batchSize,
                                const Cancellation &cancel,
                                const std::function<void(qint64)> &onRowsChunk) {
    const CloneFamily dstFam = classifyCloneFamily(dstKind);

    QString selectCols = QStringLiteral("*");
    QStringList cols = tbl.insertColumns;
    if (!cols.isEmpty()) {
        QStringList quoted;
        for (const QString &c : cols)
            quoted.push_back(quoteIdent(c, srcKind));
        selectCols = quoted.join(QStringLiteral(", "));
    }
    const QString baseSelect = QStringLiteral("SELECT %1 FROM %2").arg(selectCols, srcRef);

    if (dstFam == CloneFamily::SqlServer && tbl.hasIdentityColumn)
        targetDb.execute(QStringLiteral("SET IDENTITY_INSERT %1 ON").arg(dstRef), execLimits(), cancel);

    qint64 totalRows = 0;
    qint64 uncommitted = 0;
    bool inTx = false;
    auto commitTx = [&]() {
        if (!inTx)
            return;
        try {
            targetDb.transaction(TransactionAction::Commit, cancel);
        } catch (...) {
        }
        inTx = false;
        uncommitted = 0;
    };

    try {
        qint64 offset = 0;
        const qint64 safeBatch = qBound(50, batchSize, 2000);
        while (true) {
            throwIfCancelled(cancel);
            const QString pageSql = buildPagedSelectSql(baseSelect, srcKind, safeBatch, offset);
            const auto page = sourceDb.execute(pageSql, streamReadLimits(int(safeBatch)), cancel);
            if (page.rows.isEmpty())
                break;
            if (cols.isEmpty() && !page.columns.isEmpty()) {
                for (const auto &c : page.columns)
                    cols.push_back(c);
            }

            if (!inTx && dstFam != CloneFamily::ClickHouse) {
                try {
                    targetDb.transaction(TransactionAction::Begin, cancel);
                    inTx = true;
                } catch (...) {
                }
            }
            const qint64 wrote = writeBatchRows(targetDb, dstKind, dstRef, cols, page.rows, cancel, tbl.hasIdentityColumn);
            totalRows += wrote;
            uncommitted += wrote;
            offset += qint64(page.rows.size());
            if (uncommitted >= 5000)
                commitTx();
            if (onRowsChunk)
                onRowsChunk(wrote);
            if (qint64(page.rows.size()) < safeBatch)
                break;
        }
        commitTx();
    } catch (...) {
        if (inTx) {
            try {
                targetDb.transaction(TransactionAction::Rollback, cancellation());
            } catch (...) {
            }
        }
        if (dstFam == CloneFamily::SqlServer && tbl.hasIdentityColumn) {
            try {
                targetDb.execute(QStringLiteral("SET IDENTITY_INSERT %1 OFF").arg(dstRef), execLimits(), cancellation());
            } catch (...) {
            }
        }
        throw;
    }

    if (dstFam == CloneFamily::SqlServer && tbl.hasIdentityColumn)
        targetDb.execute(QStringLiteral("SET IDENTITY_INSERT %1 OFF").arg(dstRef), execLimits(), cancel);
    return totalRows;
}

namespace {

qint64 streamSingleTable(Database &sourceDb,
                         Database &targetDb,
                         const DatabaseCloneRequest &request,
                         const CloneTableInfo &tbl,
                         int batchSize,
                         const Cancellation &cancel,
                         const std::function<void(qint64)> &onRowsChunk) {
    const DatabaseKind srcKind = request.source.driver;
    const DatabaseKind dstKind = request.target.driver;
    const QString srcRef = qualifyObject(request.sourceScopeName(), tbl.name, srcKind);
    const QString dstTable = resolveTargetTableName(request.scope, tbl.name);
    const QString dstRef = qualifyObject(request.targetScopeName(), dstTable, dstKind);
    if (request.options.truncateTargetBeforeDataCopy) {
        try {
            targetDb.execute(QStringLiteral("DELETE FROM %1").arg(dstRef), execLimits(), cancel);
        } catch (...) {
        }
    }
    return streamQualifiedTableRows(sourceDb, targetDb, srcKind, dstKind, srcRef, dstRef,
                                    tbl, batchSize, cancel, onRowsChunk);
}

} // namespace

DatabaseCloneReport executeCrossConnectionStreamClone(const DatabaseCloneRequest &request,
                                                      const DatabaseClonePlan &plan,
                                                      const TaskContext &task) {
    DatabaseCloneReport report;
    report.strategyUsed = plan.strategy;
    CloneProgressTracker progress(request.mode, task);

    const DatabaseKind kind = request.target.driver;
    const CloneFamily fam = classifyCloneFamily(kind);
    if (fam == CloneFamily::Postgres && !request.isSchemaScope) {
        return executePostgresDatabaseClone(request, plan, task);
    }
    const QString srcScope = request.sourceScopeName();
    const QString dstScope = request.targetScopeName();

    const int stageCount = (request.mode == DatabaseCloneMode::SchemaAndData) ? 5
                         : (request.mode == DatabaseCloneMode::SchemaOnly) ? 4 : 3;

    progress.setStage(1, stageCount, trText("连接源库与目标库"), 0, 1, TaskUnit::Items, 0, TaskUnit::Rows, true);

    const auto srcProf = scopedProfile(request.source, request.sourceDatabase, request.sourceSchema, request.isSchemaScope);
    auto sourceDb = connectDatabase(srcProf);

    // Ensure target DB exists before scoping to target database for MySQL/PG/ClickHouse.
    ConnectionProfile targetBootstrap = request.target;
    if (fam == CloneFamily::Postgres && request.isSchemaScope && !request.targetDatabase.trimmed().isEmpty()) {
        // Connect to postgres DB first if target DB may not exist yet, then scope bootstrap to target DB.
        targetBootstrap.database = request.targetDatabase.trimmed();
        targetBootstrap.advanced.initialSql.clear();
        ConnectionProfile pgAdmin = request.target;
        pgAdmin.database = QStringLiteral("postgres");
        pgAdmin.advanced.initialSql.clear();
        try {
            auto adminDb = connectDatabase(pgAdmin);
            const bool dbExists = queryScopeExistsOnDb(*adminDb, kind, request.targetDatabase, {}, false, task.cancel);
            if (!dbExists && request.mode != DatabaseCloneMode::DataOnly) {
                adminDb->execute(QStringLiteral("CREATE DATABASE %1").arg(quoteIdent(request.targetDatabase, kind)),
                                 execLimits(), task.cancel);
            }
        } catch (...) {
        }
    } else if ((fam == CloneFamily::MySql || fam == CloneFamily::AnalyticalMySql || fam == CloneFamily::ClickHouse) &&
               request.mode != DatabaseCloneMode::DataOnly) {
        targetBootstrap.database.clear();
    }

    const auto bundle = inspectSourceBundle(*sourceDb, request, task.cancel,
                                            [&](const QString &name, int done, int tot) {
                                                progress.setStage(1, stageCount,
                                                                  trText("扫描源库对象 · %1 (%2/%3)").arg(name).arg(done).arg(tot),
                                                                  done, tot, TaskUnit::Items);
                                            });

    auto targetAdminDb = connectDatabase(targetBootstrap);
    const bool dstExists = queryScopeExistsOnDb(*targetAdminDb, kind, request.targetDatabase, request.targetSchema, request.isSchemaScope, task.cancel);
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

    if (request.mode != DatabaseCloneMode::DataOnly && !request.options.preserveTargetScopeOnDrop) {
        if (dstExists && request.conflictPolicy == DatabaseCloneConflictPolicy::DropAndRecreate) {
            if (fam == CloneFamily::MySql || fam == CloneFamily::AnalyticalMySql || fam == CloneFamily::ClickHouse) {
                targetAdminDb->execute(QStringLiteral("DROP DATABASE IF EXISTS %1").arg(quoteIdent(dstScope, kind)), execLimits(), task.cancel);
            } else if (fam == CloneFamily::Postgres && request.isSchemaScope) {
                targetAdminDb->execute(QStringLiteral("DROP SCHEMA IF EXISTS %1 CASCADE").arg(quoteIdent(dstScope, kind)), execLimits(), task.cancel);
            }
        }
        const QString createScope = createTargetScopeSql(request, bundle, false);
        if (!createScope.isEmpty()) {
            try {
                targetAdminDb->execute(createScope, execLimits(), task.cancel);
                recordItem(report, DatabaseCloneObjectKind::DatabaseOrSchema, dstScope,
                           DatabaseCloneItemStatus::Succeeded, 0, 0);
            } catch (const std::exception &e) {
                if (request.conflictPolicy != DatabaseCloneConflictPolicy::Merge) {
                    recordItem(report, DatabaseCloneObjectKind::DatabaseOrSchema, dstScope,
                               DatabaseCloneItemStatus::Failed, 0, 0, formatErrorMessage(e), createScope);
                    throw;
                }
            }
        }
    }
    targetAdminDb.reset();

    const auto dstProf = scopedProfile(request.target, request.targetDatabase, request.targetSchema, request.isSchemaScope);
    auto targetDb = connectDatabase(dstProf);

    if (request.mode != DatabaseCloneMode::DataOnly &&
        request.options.preserveTargetScopeOnDrop &&
        request.conflictPolicy == DatabaseCloneConflictPolicy::DropAndRecreate) {
        toggleForeignKeyChecks(*targetDb, kind, false, task.cancel);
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
                targetDb->execute(dropSql, execLimits(), task.cancel);
            } catch (...) {
            }
        }
        toggleForeignKeyChecks(*targetDb, kind, true, cancellation());
    }

    // Stage 2: pre-table partition objects, types, sequences, table skeletons
    QVector<QPair<QString, QString>> deferredFks;
    if (request.mode != DatabaseCloneMode::DataOnly) {
        executeClonePreTableDdls(*targetDb, request, bundle.preTableDdls, report, task.cancel);
        for (const auto &tp : bundle.types) {
            throwIfCancelled(task.cancel);
            try {
                targetDb->execute(tp.ddl, execLimits(), task.cancel);
                recordItem(report, DatabaseCloneObjectKind::Type, tp.name, DatabaseCloneItemStatus::Succeeded, 0, 0);
            } catch (const std::exception &e) {
                recordItem(report, DatabaseCloneObjectKind::Type, tp.name,
                           DatabaseCloneItemStatus::Warning, 0, 0, formatErrorMessage(e), tp.ddl);
            }
        }
        for (const auto &seq : bundle.sequences) {
            throwIfCancelled(task.cancel);
            try {
                targetDb->execute(seq.createDdl, execLimits(), task.cancel);
                recordItem(report, DatabaseCloneObjectKind::Sequence, seq.name, DatabaseCloneItemStatus::Succeeded, 0, 0);
            } catch (const std::exception &e) {
                recordItem(report, DatabaseCloneObjectKind::Sequence, seq.name,
                           DatabaseCloneItemStatus::Warning, 0, 0, formatErrorMessage(e), seq.createDdl);
            }
        }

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
                isTableExistsInTarget(*targetDb, kind, dstScope, dstTable, task.cancel)) {
                recordItem(report, DatabaseCloneObjectKind::Table, reportName,
                           DatabaseCloneItemStatus::Skipped, 0, t.elapsed(), trText("目标表已存在"));
                continue;
            }
            if (tbl.createDdl.trimmed().isEmpty()) {
                recordItem(report, DatabaseCloneObjectKind::Table, reportName,
                           DatabaseCloneItemStatus::Warning, 0, t.elapsed(), trText("未能提取建表 DDL"));
                continue;
            }
            const auto split = splitTableForeignKeysFromDdl(tbl.createDdl, kind, srcScope, dstScope, dstTable);
            QString ddl = rewriteObjectDdlScope(split.skeletonDdl, kind, srcScope, dstScope, request.options.stripDefiner);
            if (fam == CloneFamily::MySql || fam == CloneFamily::AnalyticalMySql || fam == CloneFamily::ClickHouse) {
                const QString unqualified = QRegularExpression::escape(quoteIdent(tbl.name, kind));
                QRegularExpression headerRe(QStringLiteral("^(CREATE\\s+(?:TEMPORARY\\s+)?TABLE\\s+(?:IF\\s+NOT\\s+EXISTS\\s+)?)%1(?=\\s*\\()").arg(unqualified),
                                            QRegularExpression::CaseInsensitiveOption);
                if (headerRe.match(ddl).hasMatch()) {
                    ddl.replace(headerRe, QStringLiteral("\\1%1").arg(qualifyObject(dstScope, dstTable, kind)));
                }
            }
            if (!request.scope.tableRenames.isEmpty())
                ddl = rewriteObjectDdlTableRenames(ddl, kind, request.scope.tableRenames);
            for (int fi = 0; fi < int(split.deferredForeignKeySqls.size()); ++fi) {
                const QString fkSql = request.scope.tableRenames.isEmpty()
                    ? split.deferredForeignKeySqls[fi]
                    : rewriteObjectDdlTableRenames(split.deferredForeignKeySqls[fi], kind, request.scope.tableRenames);
                deferredFks.push_back({QStringLiteral("%1#fk%2").arg(dstTable).arg(fi + 1), fkSql});
            }
            try {
                targetDb->execute(ddl, execLimits(), task.cancel);
                if (!tbl.postCreatePartitionDdls.isEmpty()) {
                    executeClonePostCreatePartitions(
                        *targetDb, kind, request, srcScope, dstScope, tbl.name, dstTable,
                        tbl.postCreatePartitionDdls, report, task.cancel);
                }
                recordItem(report, DatabaseCloneObjectKind::Table, reportName,
                           DatabaseCloneItemStatus::Succeeded, 0, t.elapsed());
            } catch (const std::exception &e) {
                const QString msg = formatErrorMessage(e);
                recordItem(report, DatabaseCloneObjectKind::Table, reportName,
                           request.options.continueOnError ? DatabaseCloneItemStatus::Warning : DatabaseCloneItemStatus::Failed,
                           0, t.elapsed(), msg, ddl);
                if (!request.options.continueOnError)
                    throw;
            }
        }
        for (const QString &idxDdl : bundle.extraIndexes) {
            throwIfCancelled(task.cancel);
            const QString rewritten = rewriteObjectDdlScope(idxDdl, kind, srcScope, dstScope, false);
            try {
                targetDb->execute(rewritten, execLimits(), task.cancel);
            } catch (...) {
            }
        }
    }

    // Stage 3: Stream table data in bounded-memory batches (optional worker pool 1..4)
    if (request.mode != DatabaseCloneMode::SchemaOnly) {
        const int dataStage = (request.mode == DatabaseCloneMode::DataOnly) ? 2 : 3;
        const int totalTables = int(bundle.tables.size());
        const qint64 totalEst = qMax<qint64>(1, bundle.totalEstimatedRows());
        const int workers = qBound(1, qMin(request.options.concurrency, qMax(1, totalTables)), 4);

        QMutex reportMutex;
        std::atomic<int> nextIdx{0};
        std::atomic<int> tablesDone{0};
        std::atomic<qint64> totalRowsLive{0};
        std::atomic<bool> failedFatal{false};
        QString fatalError;
        QElapsedTimer rateTimer;
        rateTimer.start();

        auto workerBody = [&](Database *sDb, Database *tDb) {
            toggleForeignKeyChecks(*tDb, kind, false, task.cancel);
            while (!failedFatal.load() && !isCancelled(task.cancel)) {
                const int idx = nextIdx.fetch_add(1);
                if (idx >= totalTables)
                    break;
                const auto &tbl = bundle.tables[idx];
                if (!shouldIncludeObjectKey(request, DatabaseCloneObjectKind::Data, tbl.name))
                    continue;
                QElapsedTimer t;
                t.start();
                try {
                    const qint64 rows = streamSingleTable(
                        *sDb, *tDb, request, tbl, request.options.batchSize, task.cancel,
                        [&](qint64 chunk) {
                            const qint64 totalLive = totalRowsLive.fetch_add(chunk) + chunk;
                            const double secs = qMax(0.1, double(rateTimer.elapsed()) / 1000.0);
                            const qint64 rps = qint64(double(totalLive) / secs);
                            QMutexLocker locker(&reportMutex);
                            const double frac = totalEst > 0
                                ? std::clamp(double(totalLive) / double(totalEst), 0.0, 0.99)
                                : (double(tablesDone.load()) / double(qMax(1, totalTables)));
                            progress.reportFraction(
                                dataStage, stageCount, frac,
                                trText("流式拷贝 · %1 · %2 行/秒").arg(tbl.name).arg(rps),
                                tablesDone.load(), qMax(1, totalTables), TaskUnit::Tables,
                                totalLive, TaskUnit::Rows);
                        });
                    const int doneNow = tablesDone.fetch_add(1) + 1;
                    const QString dstTable = resolveTargetTableName(request.scope, tbl.name);
                    const QString reportName = (dstTable == tbl.name)
                        ? tbl.name
                        : QStringLiteral("%1 -> %2").arg(tbl.name, dstTable);
                    QMutexLocker locker(&reportMutex);
                    recordItem(report, DatabaseCloneObjectKind::Data, reportName,
                               DatabaseCloneItemStatus::Succeeded, rows, t.elapsed());
                    progress.reportFraction(
                        dataStage, stageCount,
                        std::clamp(double(doneNow) / double(qMax(1, totalTables)), 0.0, 1.0),
                        trText("流式拷贝完成 · %1 (%2/%3)").arg(reportName).arg(doneNow).arg(qMax(1, totalTables)),
                        doneNow, qMax(1, totalTables), TaskUnit::Tables,
                        totalRowsLive.load(), TaskUnit::Rows, true);
                } catch (const std::exception &e) {
                    const QString msg = formatErrorMessage(e);
                    if (msg == QLatin1String("__QUESAIL_CLONE_CANCELLED__") || isCancelled(task.cancel))
                        break;
                    QMutexLocker locker(&reportMutex);
                    recordItem(report, DatabaseCloneObjectKind::Data, tbl.name,
                               request.options.continueOnError ? DatabaseCloneItemStatus::Warning : DatabaseCloneItemStatus::Failed,
                               0, t.elapsed(), msg);
                    if (!request.options.continueOnError) {
                        failedFatal.store(true);
                        fatalError = msg;
                        break;
                    }
                }
            }
            toggleForeignKeyChecks(*tDb, kind, true, cancellation());
        };

        if (workers <= 1) {
            workerBody(sourceDb.get(), targetDb.get());
        } else {
            struct WorkerThread final : QThread {
                std::function<void()> fn;
                void run() override { fn(); }
            };
            std::vector<std::unique_ptr<WorkerThread>> threads;
            threads.reserve(size_t(workers));
            for (int w = 0; w < workers; ++w) {
                auto th = std::make_unique<WorkerThread>();
                th->fn = [&, w]() {
                    if (w == 0) {
                        workerBody(sourceDb.get(), targetDb.get());
                    } else {
                        try {
                            auto s2 = connectDatabase(srcProf);
                            auto t2 = connectDatabase(dstProf);
                            workerBody(s2.get(), t2.get());
                        } catch (const std::exception &e) {
                            QMutexLocker locker(&reportMutex);
                            if (!request.options.continueOnError && !failedFatal.exchange(true))
                                fatalError = formatErrorMessage(e);
                        }
                    }
                };
                th->start();
                threads.push_back(std::move(th));
            }
            for (auto &th : threads)
                th->wait();
        }

        if (isCancelled(task.cancel)) {
            report.cancelled = true;
            return report;
        }
        if (failedFatal.load())
            throw std::runtime_error(fatalError.toUtf8().constData());
    }

    // Stage 4: Sequences & Deferred Foreign Keys
    const int fkStage = (request.mode == DatabaseCloneMode::SchemaAndData) ? 4 : 3;
    syncTargetSequences(*targetDb, request, bundle.sequences, bundle.tables, report, task.cancel);
    if (request.mode != DatabaseCloneMode::DataOnly) {
        executeDeferredForeignKeys(*targetDb, request, deferredFks, report, progress, fkStage, stageCount, task.cancel);
    }

    // Stage 5: Views, Routines, Triggers, Events
    if (request.mode != DatabaseCloneMode::DataOnly) {
        const int objStage = (request.mode == DatabaseCloneMode::SchemaOnly) ? 4 : 5;
        executeViewsMultiPass(*targetDb, request, bundle.views, report, progress, objStage, stageCount, task.cancel);
        executeRoutinesAndTriggers(*targetDb, request, bundle.routines, bundle.triggers, bundle.events,
                                   report, progress, objStage, stageCount, task.cancel);
        progress.setStage(objStage, stageCount, trText("已完成"), 1, 1, TaskUnit::Items,
                          report.totalRowsCopied, TaskUnit::Rows, true);
    }
    return report;
}

} // namespace quesail::clone_internal
