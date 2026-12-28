// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "database_clone_internal.hpp"

#include "quesail/cassandra_dba.hpp"
#include "quesail/cql_schema_export.hpp"
#include "quesail/i18n.hpp"

#include <QElapsedTimer>
#include <QRegularExpression>
#include <QSet>
#include <algorithm>
#include <stdexcept>

namespace quesail {
namespace {

QString stripCqlIdentQuotes(const QString &raw) {
    return clone_internal::stripIdentifierQuotes(raw);
}

QString extractCqlOnTableName(const QString &statement) {
    static const QRegularExpression kOnTableRe(
        QStringLiteral(R"(\bON\s+(?:"(?:[^"]|"")*"|[A-Za-z0-9_]+)(?:\s*\.\s*("(?:[^"]|"")*"|[A-Za-z0-9_]+))?)"),
        QRegularExpression::CaseInsensitiveOption);
    const auto m = kOnTableRe.match(statement);
    if (!m.hasMatch())
        return {};
    if (!m.captured(1).isEmpty())
        return stripCqlIdentQuotes(m.captured(1));
    return {};
}

QString ensureCqlIfNotExists(const QString &ddl, const QString &objType) {
    const QString trimmed = ddl.trimmed();
    if (trimmed.isEmpty())
        return trimmed;
    if (objType == QLatin1String("function") || objType == QLatin1String("aggregate")) {
        static const QRegularExpression kOrReplace(
            QStringLiteral("^CREATE\\s+OR\\s+REPLACE\\s+"),
            QRegularExpression::CaseInsensitiveOption);
        if (kOrReplace.match(trimmed).hasMatch())
            return trimmed;
        static const QRegularExpression kCreate(
            QStringLiteral("^CREATE\\s+"),
            QRegularExpression::CaseInsensitiveOption);
        QString out = trimmed;
        out.replace(kCreate, QStringLiteral("CREATE OR REPLACE "));
        return out;
    }
    static const QRegularExpression kIfNotExists(
        QStringLiteral("\\bIF\\s+NOT\\s+EXISTS\\b"),
        QRegularExpression::CaseInsensitiveOption);
    if (kIfNotExists.match(trimmed).hasMatch())
        return trimmed;
    QString out = trimmed;
    if (objType == QLatin1String("type")) {
        static const QRegularExpression kRe(QStringLiteral("^(\\s*CREATE\\s+TYPE)\\s+"),
                                            QRegularExpression::CaseInsensitiveOption);
        out.replace(kRe, QStringLiteral("\\1 IF NOT EXISTS "));
    } else if (objType == QLatin1String("table")) {
        static const QRegularExpression kRe(QStringLiteral("^(\\s*CREATE\\s+TABLE)\\s+"),
                                            QRegularExpression::CaseInsensitiveOption);
        out.replace(kRe, QStringLiteral("\\1 IF NOT EXISTS "));
    } else if (objType == QLatin1String("materialized_view")) {
        static const QRegularExpression kRe(QStringLiteral("^(\\s*CREATE\\s+MATERIALIZED\\s+VIEW)\\s+"),
                                            QRegularExpression::CaseInsensitiveOption);
        out.replace(kRe, QStringLiteral("\\1 IF NOT EXISTS "));
    } else if (objType == QLatin1String("index")) {
        static const QRegularExpression kRe(QStringLiteral("^(\\s*CREATE\\s+(?:CUSTOM\\s+)?INDEX)\\s+"),
                                            QRegularExpression::CaseInsensitiveOption);
        out.replace(kRe, QStringLiteral("\\1 IF NOT EXISTS "));
    }
    return out;
}

QString rewriteCqlIndexRename(const QString &ddl,
                              const QString &objType,
                              const QString &dstTable,
                              const QString &srcTable,
                              bool hasRename) {
    if (!hasRename || objType != QLatin1String("index") ||
        srcTable.compare(dstTable, Qt::CaseInsensitive) == 0)
        return ddl;
    // Also prefix index name when source table was renamed to avoid name collisions if merged.
    QString out = ddl;
    static const QRegularExpression kIdxHeader(
        QStringLiteral(R"(^(\s*CREATE\s+(?:CUSTOM\s+)?INDEX\s+(?:IF\s+NOT\s+EXISTS\s+)?)(?:(?:"(?:[^"]|"")*"|[A-Za-z0-9_]+)\s*\.\s*)?("(?:[^"]|"")*"|[A-Za-z0-9_]+)(\s+ON\b))"),
        QRegularExpression::CaseInsensitiveOption);
    const auto m = kIdxHeader.match(out);
    if (m.hasMatch()) {
        const QString idxName = stripCqlIdentQuotes(m.captured(2));
        if (!idxName.contains(dstTable, Qt::CaseInsensitive)) {
            const QString newName = dstTable + QLatin1Char('_') + idxName;
            out = m.captured(1) + quoteIdentifier(newName, DatabaseKind::Cassandra) +
                  out.mid(m.capturedEnd(2));
        }
    }
    return out;
}

} // namespace

QString stripCqlTableIdOption(const QString &ddl) {
    if (ddl.trimmed().isEmpty())
        return ddl;
    QString out = ddl;
    // Form 1: "... WITH id = <uuid> AND <rest>" -> "... WITH <rest>"
    static const QRegularExpression kWithIdAnd(
        QStringLiteral(R"(\b(WITH)\s+id\s*=\s*[0-9a-fA-F]{8}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{12}\s+AND\s+)"),
        QRegularExpression::CaseInsensitiveOption);
    out.replace(kWithIdAnd, QStringLiteral("\\1 "));

    // Form 2: "... AND id = <uuid>" -> "..."
    static const QRegularExpression kAndId(
        QStringLiteral(R"(\s+AND\s+id\s*=\s*[0-9a-fA-F]{8}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{12})"),
        QRegularExpression::CaseInsensitiveOption);
    out.replace(kAndId, QString{});

    // Form 3: "... WITH id = <uuid>" (standalone) -> "..."
    static const QRegularExpression kStandaloneWithId(
        QStringLiteral(R"(\s+WITH\s+id\s*=\s*[0-9a-fA-F]{8}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{12})"),
        QRegularExpression::CaseInsensitiveOption);
    out.replace(kStandaloneWithId, QString{});

    return out;
}

QString rewriteCqlKeyspaceCreateDdl(const QString &ddl,
                                    DatabaseKind kind,
                                    const QString &sourceKeyspace,
                                    const QString &targetKeyspace) {
    Q_UNUSED(sourceKeyspace);
    const QString trimmed = ddl.trimmed();
    const QString dstQuoted = quoteIdentifier(targetKeyspace.trimmed(), kind);
    static const QRegularExpression kKsHeader(
        QStringLiteral(R"(^\s*CREATE\s+KEYSPACE\s+(?:IF\s+NOT\s+EXISTS\s+)?(?:"(?:[^"]|"")*"|[A-Za-z0-9_]+)(\s+WITH\b.*))"),
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::DotMatchesEverythingOption);
    const auto m = kKsHeader.match(trimmed);
    if (m.hasMatch())
        return QStringLiteral("CREATE KEYSPACE IF NOT EXISTS %1%2").arg(dstQuoted, m.captured(1));
    return QStringLiteral("CREATE KEYSPACE IF NOT EXISTS %1 WITH replication = {'class': 'SimpleStrategy', 'replication_factor': 1};")
        .arg(dstQuoted);
}

namespace clone_internal {
namespace {

QueryLimits cqlMetaLimits() {
    QueryLimits lim;
    lim.maxRows = 50000;
    lim.maxCellBytes = 16 * 1024 * 1024;
    lim.maxBytes = 64 * 1024 * 1024;
    return lim;
}

QueryLimits cqlDdlLimits() {
    QueryLimits lim;
    lim.maxRows = 1000;
    lim.maxCellBytes = 1024 * 1024;
    lim.maxBytes = 16 * 1024 * 1024;
    return lim;
}

QueryResult runCql(Database &db, const QString &sql, QueryLimits limits, const Cancellation &cancel) {
    throwIfCancelled(cancel);
    const auto res = db.execute(sql, limits, cancel);
    if (res.cancelled || isCancelled(cancel))
        throw std::runtime_error("__QUESAIL_CLONE_CANCELLED__");
    if (!res.error.isEmpty())
        throw std::runtime_error(res.error.toUtf8().constData());
    return res;
}

QueryResult runCqlBound(Database &db,
                        const QString &sql,
                        const QVector<QVariant> &args,
                        QueryLimits limits,
                        const Cancellation &cancel) {
    throwIfCancelled(cancel);
    const auto res = db.executeBound(sql, args, limits, cancel);
    if (res.cancelled || isCancelled(cancel))
        throw std::runtime_error("__QUESAIL_CLONE_CANCELLED__");
    if (!res.error.isEmpty())
        throw std::runtime_error(res.error.toUtf8().constData());
    return res;
}

struct CqlSchemaEntry {
    QString type; // keyspace, type, table, materialized_view, index, function, aggregate, trigger
    QString name;
    QString sql;
};

struct CqlSourceSpec {
    QString keyspaceDdl;
    QVector<CqlSchemaEntry> types;
    QVector<CqlSchemaEntry> tables;
    QVector<CqlSchemaEntry> indexes;
    QVector<CqlSchemaEntry> views;
    QVector<CqlSchemaEntry> functions;
    QVector<CqlSchemaEntry> aggregates;
    QVector<CqlSchemaEntry> triggers;
    QSet<QString> counterTables;
};

QString rewriteCqlEntrySql(const CqlSchemaEntry &entry,
                           DatabaseKind dstKind,
                           const QString &srcKs,
                           const QString &dstKs,
                           const DatabaseCloneScope &scope,
                           bool ensureIdempotent) {
    QString sql = entry.sql.trimmed();
    if (entry.type == QLatin1String("table") || entry.type == QLatin1String("materialized_view"))
        sql = stripCqlTableIdOption(sql);
    sql = rewriteObjectDdlScope(sql, dstKind, srcKs, dstKs, false);
    if (!scope.tableRenames.isEmpty()) {
        const QString srcTbl = (entry.type == QLatin1String("index") || entry.type == QLatin1String("trigger"))
            ? extractCqlOnTableName(entry.sql)
            : entry.name;
        const QString dstTbl = resolveTargetTableName(scope, srcTbl);
        sql = rewriteObjectDdlTableRenames(sql, dstKind, scope.tableRenames);
        if (entry.type == QLatin1String("index"))
            sql = rewriteCqlIndexRename(sql, entry.type, dstTbl, srcTbl, true);
    }
    if (ensureIdempotent)
        sql = ensureCqlIfNotExists(sql, entry.type);
    if (sql.endsWith(QLatin1Char(';')))
        sql.chop(1);
    return sql.trimmed();
}

CqlSourceSpec inspectCqlKeyspace(Database &sourceDb,
                                 const DatabaseCloneRequest &request,
                                 const Cancellation &cancel) {
    CqlSourceSpec spec;
    const QString srcKs = request.sourceScopeName();
    const QString qSrcKs = quoteIdentifier(srcKs, request.source.driver);

    bool described = false;
    try {
        const auto ddl = runCql(sourceDb, QStringLiteral("DESCRIBE KEYSPACE ") + qSrcKs, cqlMetaLimits(), cancel);
        const int ksCol = ddl.columns.indexOf(QStringLiteral("keyspace_name"));
        const int typeCol = ddl.columns.indexOf(QStringLiteral("type"));
        const int nameCol = ddl.columns.indexOf(QStringLiteral("name"));
        const int createCol = ddl.columns.indexOf(QStringLiteral("create_statement"));
        if (!ddl.rows.isEmpty() && ksCol >= 0 && typeCol >= 0 && nameCol >= 0 && createCol >= 0) {
            described = true;
            QSet<QString> seenTypes;
            for (const auto &row : ddl.rows) {
                throwIfCancelled(cancel);
                const QString rowKs = row.value(ksCol).toString();
                if (rowKs != srcKs && rowKs != qSrcKs)
                    continue;
                const QString objType = row.value(typeCol).toString().trimmed().toLower();
                const QString objName = stripCqlIdentQuotes(row.value(nameCol).toString());
                const QString stmt = row.value(createCol).toString().trimmed();
                if (stmt.isEmpty() || stmt.contains(QChar::Null))
                    continue;
                if (objType == QLatin1String("keyspace")) {
                    spec.keyspaceDdl = stmt;
                } else if (objType == QLatin1String("type")) {
                    seenTypes.insert(objName.toLower());
                    if (request.scope.includeTypes)
                        spec.types.push_back({objType, objName, stmt});
                } else if (objType == QLatin1String("table")) {
                    if (shouldIncludeTable(request.scope, objName))
                        spec.tables.push_back({objType, objName, stmt});
                } else if (objType == QLatin1String("materialized_view")) {
                    if (request.scope.includeViews)
                        spec.views.push_back({objType, objName, stmt});
                } else if (objType == QLatin1String("index")) {
                    const QString onTbl = extractCqlOnTableName(stmt);
                    if (onTbl.isEmpty() || shouldIncludeTable(request.scope, onTbl))
                        spec.indexes.push_back({objType, objName, stmt});
                } else if (objType == QLatin1String("function")) {
                    if (request.scope.includeRoutines)
                        spec.functions.push_back({objType, objName, stmt});
                } else if (objType == QLatin1String("aggregate")) {
                    if (request.scope.includeRoutines)
                        spec.aggregates.push_back({objType, objName, stmt});
                } else if (objType == QLatin1String("trigger")) {
                    if (request.scope.includeTriggers) {
                        const QString onTbl = extractCqlOnTableName(stmt);
                        if (onTbl.isEmpty() || shouldIncludeTable(request.scope, onTbl))
                            spec.triggers.push_back({objType, objName, stmt});
                    }
                }
            }
            if (request.scope.includeTypes) {
                QStringList warnings;
                const auto udts = readCassandraUdts(sourceDb, srcKs, cancel, warnings);
                for (const auto &udt : udts) {
                    if (!seenTypes.contains(udt.name.toLower()) && !udt.fields.isEmpty()) {
                        try {
                            spec.types.push_back({QStringLiteral("type"), udt.name,
                                                  buildCassandraCreateTypeSql(srcKs, udt.name, udt.fields)});
                        } catch (const std::exception &) {
                        }
                    }
                }
            }
        }
    } catch (const std::exception &e) {
        if (formatErrorMessage(e) == QLatin1String("__QUESAIL_CLONE_CANCELLED__"))
            throw;
        described = false;
    }

    if (!described) {
        // Fallback for older clusters without DESCRIBE KEYSPACE.
        const auto ksRes = runCqlBound(
            sourceDb,
            QStringLiteral("SELECT keyspace_name, durable_writes, replication FROM system_schema.keyspaces WHERE keyspace_name = ?"),
            {srcKs}, cqlDdlLimits(), cancel);
        if (ksRes.rows.isEmpty())
            throw std::runtime_error(trText("源键空间不存在：%1").arg(srcKs).toUtf8().constData());
        spec.keyspaceDdl = QStringLiteral("CREATE KEYSPACE %1 WITH replication = {'class': 'SimpleStrategy', 'replication_factor': 1}")
                               .arg(qSrcKs);
        if (request.scope.includeTypes) {
            QStringList warnings;
            const auto udts = readCassandraUdts(sourceDb, srcKs, cancel, warnings);
            for (const auto &udt : udts) {
                if (!udt.fields.isEmpty()) {
                    try {
                        spec.types.push_back({QStringLiteral("type"), udt.name,
                                              buildCassandraCreateTypeSql(srcKs, udt.name, udt.fields)});
                    } catch (const std::exception &) {
                    }
                }
            }
        }
        const auto tblNames = queryCqlTables(sourceDb, srcKs, cancel);
        for (const QString &tname : tblNames) {
            if (!shouldIncludeTable(request.scope, tname))
                continue;
            QString ddl;
            try {
                const auto dr = runCql(
                    sourceDb,
                    QStringLiteral("DESCRIBE TABLE %1.%2").arg(qSrcKs, quoteIdentifier(tname, request.source.driver)),
                    cqlDdlLimits(), cancel);
                const int createCol = dr.columns.indexOf(QStringLiteral("create_statement"));
                if (!dr.rows.isEmpty() && createCol >= 0)
                    ddl = dr.rows.first().value(createCol).toString().trimmed();
            } catch (const std::exception &) {
            }
            spec.tables.push_back({QStringLiteral("table"), tname, ddl});
        }
    }

    // Identify counter tables (CQL counter tables cannot be populated via INSERT).
    try {
        const auto colRes = runCqlBound(
            sourceDb,
            QStringLiteral("SELECT table_name, type FROM system_schema.columns WHERE keyspace_name = ?"),
            {srcKs}, cqlMetaLimits(), cancel);
        for (const auto &row : colRes.rows) {
            if (row.value(1).toString().trimmed().compare(QLatin1String("counter"), Qt::CaseInsensitive) == 0)
                spec.counterTables.insert(row.value(0).toString().trimmed().toLower());
        }
    } catch (const std::exception &) {
    }
    return spec;
}

void executeCqlUdtsMultiPass(Database &targetDb,
                             const DatabaseCloneRequest &request,
                             const QVector<CqlSchemaEntry> &udts,
                             DatabaseCloneReport &report,
                             const Cancellation &cancel) {
    if (udts.isEmpty())
        return;
    const QString srcKs = request.sourceScopeName();
    const QString dstKs = request.targetScopeName();
    const DatabaseKind dstKind = request.target.driver;
    const bool idempotent = (request.conflictPolicy == DatabaseCloneConflictPolicy::Merge);

    QVector<CqlSchemaEntry> remaining = udts;
    QHash<QString, QString> lastErrors;
    const int maxPasses = qMax(3, int(udts.size()) + 1);
    for (int pass = 0; pass < maxPasses && !remaining.isEmpty(); ++pass) {
        throwIfCancelled(cancel);
        QVector<CqlSchemaEntry> nextRemaining;
        int progressed = 0;
        for (const auto &entry : remaining) {
            if (!shouldIncludeObjectKey(request, DatabaseCloneObjectKind::Type, entry.name))
                continue;
            const QString sql = rewriteCqlEntrySql(entry, dstKind, srcKs, dstKs, request.scope, idempotent);
            QElapsedTimer t;
            t.start();
            try {
                runCql(targetDb, sql, cqlDdlLimits(), cancel);
                recordItem(report, DatabaseCloneObjectKind::Type, entry.name,
                           DatabaseCloneItemStatus::Succeeded, 0, t.elapsed());
                ++progressed;
            } catch (const std::exception &e) {
                const QString msg = formatErrorMessage(e);
                if (msg == QLatin1String("__QUESAIL_CLONE_CANCELLED__"))
                    throw;
                lastErrors.insert(entry.name, msg);
                nextRemaining.push_back(entry);
            }
        }
        remaining = nextRemaining;
        if (progressed == 0)
            break;
    }

    for (const auto &entry : remaining) {
        const QString sql = rewriteCqlEntrySql(entry, dstKind, srcKs, dstKs, request.scope, idempotent);
        const QString err = lastErrors.value(entry.name, trText("自定义类型依赖未收敛"));
        recordItem(report, DatabaseCloneObjectKind::Type, entry.name,
                   request.options.continueOnError ? DatabaseCloneItemStatus::Warning : DatabaseCloneItemStatus::Failed,
                   0, 0, err, sql);
        if (!request.options.continueOnError)
            throw std::runtime_error(err.toUtf8().constData());
    }
}

void executeCqlEntryList(Database &targetDb,
                         const DatabaseCloneRequest &request,
                         const QVector<CqlSchemaEntry> &entries,
                         DatabaseCloneObjectKind kind,
                         const QString &label,
                         DatabaseCloneReport &report,
                         CloneProgressTracker &progress,
                         int stageIndex,
                         int stageCount,
                         const Cancellation &cancel) {
    const QString srcKs = request.sourceScopeName();
    const QString dstKs = request.targetScopeName();
    const DatabaseKind dstKind = request.target.driver;
    const bool idempotent = (request.conflictPolicy == DatabaseCloneConflictPolicy::Merge);
    const int total = int(entries.size());
    for (int i = 0; i < total; ++i) {
        throwIfCancelled(cancel);
        const auto &entry = entries[i];
        if (!shouldIncludeObjectKey(request, kind, entry.name))
            continue;
        progress.setStage(stageIndex, stageCount,
                          trText("创建%1 · %2 (%3/%4)").arg(label, entry.name).arg(i + 1).arg(qMax(1, total)),
                          i, qMax(1, total), TaskUnit::Items);
        const QString sql = rewriteCqlEntrySql(entry, dstKind, srcKs, dstKs, request.scope, idempotent);
        QElapsedTimer t;
        t.start();
        try {
            runCql(targetDb, sql, cqlDdlLimits(), cancel);
            recordItem(report, kind, entry.name, DatabaseCloneItemStatus::Succeeded, 0, t.elapsed());
        } catch (const std::exception &e) {
            const QString msg = formatErrorMessage(e);
            if (msg == QLatin1String("__QUESAIL_CLONE_CANCELLED__"))
                throw;
            recordItem(report, kind, entry.name,
                       request.options.continueOnError ? DatabaseCloneItemStatus::Warning : DatabaseCloneItemStatus::Failed,
                       0, t.elapsed(), msg, sql);
            if (!request.options.continueOnError)
                throw;
        }
    }
}

} // namespace

bool queryCqlScopeExists(Database &db, const QString &keyspace, const Cancellation &cancel) {
    if (keyspace.trimmed().isEmpty())
        return false;
    const auto r = runCqlBound(
        db,
        QStringLiteral("SELECT keyspace_name FROM system_schema.keyspaces WHERE keyspace_name = ?"),
        {keyspace.trimmed()}, cqlDdlLimits(), cancel);
    return !r.rows.isEmpty();
}

QStringList queryCqlTables(Database &db, const QString &keyspace, const Cancellation &cancel) {
    if (keyspace.trimmed().isEmpty())
        return {};
    const auto r = runCqlBound(
        db,
        QStringLiteral("SELECT table_name FROM system_schema.tables WHERE keyspace_name = ?"),
        {keyspace.trimmed()}, cqlMetaLimits(), cancel);
    QStringList out;
    out.reserve(int(r.rows.size()));
    for (int i = 0; i < int(r.rows.size()); ++i) {
        const QString name = r.rows[i].value(0).toString().trimmed();
        if (!name.isEmpty())
            out.push_back(name);
    }
    out.sort();
    return out;
}

bool isCqlTableExistsInTarget(Database &db,
                              const QString &keyspace,
                              const QString &tableName,
                              const Cancellation &cancel) {
    if (keyspace.trimmed().isEmpty() || tableName.trimmed().isEmpty())
        return false;
    try {
        const auto r = runCqlBound(
            db,
            QStringLiteral("SELECT table_name FROM system_schema.tables WHERE keyspace_name = ? AND table_name = ?"),
            {keyspace.trimmed(), tableName.trimmed()}, cqlDdlLimits(), cancel);
        return !r.rows.isEmpty();
    } catch (...) {
        return false;
    }
}

DatabaseCloneReport executeCqlKeyspaceClone(const DatabaseCloneRequest &request,
                                            const DatabaseClonePlan &plan,
                                            const TaskContext &task) {
    DatabaseCloneReport report;
    report.strategyUsed = plan.strategy;
    CloneProgressTracker progress(request.mode, task);

    const DatabaseKind srcKind = request.source.driver;
    const DatabaseKind dstKind = request.target.driver;
    const QString srcKs = request.sourceScopeName();
    const QString dstKs = request.targetScopeName();
    const QString qSrcKs = quoteIdentifier(srcKs, srcKind);
    const QString qDstKs = quoteIdentifier(dstKs, dstKind);
    const int stageCount = (request.mode == DatabaseCloneMode::SchemaAndData) ? 5
                         : (request.mode == DatabaseCloneMode::SchemaOnly) ? 4 : 3;

    progress.setStage(1, stageCount, trText("连接源键空间并扫描对象"), 0, 1, TaskUnit::Items, 0, TaskUnit::Rows, true);

    auto srcProf = scopedProfile(request.source, {}, {}, true);
    srcProf.readOnly = false;
    auto sourceDb = connectDatabase(srcProf);

    const auto spec = inspectCqlKeyspace(*sourceDb, request, task.cancel);

    std::unique_ptr<Database> targetOwner;
    Database *targetDb = sourceDb.get();
    if (!plan.sameConnection) {
        const auto dstProf = scopedProfile(request.target, {}, {}, true);
        targetOwner = connectDatabase(dstProf);
        targetDb = targetOwner.get();
    }

    const bool dstExists = queryCqlScopeExists(*targetDb, dstKs, task.cancel);
    if (dstExists && request.conflictPolicy == DatabaseCloneConflictPolicy::Abort &&
        request.mode != DatabaseCloneMode::DataOnly) {
        recordItem(report, DatabaseCloneObjectKind::DatabaseOrSchema, dstKs,
                   DatabaseCloneItemStatus::Failed, 0, 0,
                   trText("目标已存在，已按策略中止：%1").arg(dstKs));
        return report;
    }
    if (!dstExists && request.mode == DatabaseCloneMode::DataOnly) {
        recordItem(report, DatabaseCloneObjectKind::DatabaseOrSchema, dstKs,
                   DatabaseCloneItemStatus::Failed, 0, 0,
                   trText("「仅数据」模式要求目标已存在：%1").arg(dstKs));
        return report;
    }

    if (request.mode != DatabaseCloneMode::DataOnly) {
        if (dstExists && request.conflictPolicy == DatabaseCloneConflictPolicy::DropAndRecreate) {
            runCql(*targetDb, QStringLiteral("DROP KEYSPACE IF EXISTS %1").arg(qDstKs), cqlDdlLimits(), task.cancel);
        }
        const QString ksCreateSql = rewriteCqlKeyspaceCreateDdl(spec.keyspaceDdl, dstKind, srcKs, dstKs);
        QString cleanKsSql = ksCreateSql;
        if (cleanKsSql.endsWith(QLatin1Char(';')))
            cleanKsSql.chop(1);
        QElapsedTimer ksTimer;
        ksTimer.start();
        try {
            runCql(*targetDb, cleanKsSql, cqlDdlLimits(), task.cancel);
            recordItem(report, DatabaseCloneObjectKind::DatabaseOrSchema, dstKs,
                       DatabaseCloneItemStatus::Succeeded, 0, ksTimer.elapsed());
        } catch (const std::exception &e) {
            if (request.conflictPolicy != DatabaseCloneConflictPolicy::Merge) {
                recordItem(report, DatabaseCloneObjectKind::DatabaseOrSchema, dstKs,
                           DatabaseCloneItemStatus::Failed, 0, ksTimer.elapsed(), formatErrorMessage(e), cleanKsSql);
                throw;
            }
        }
    }

    // Stage 2: UDTs and Tables
    if (request.mode != DatabaseCloneMode::DataOnly) {
        executeCqlUdtsMultiPass(*targetDb, request, spec.types, report, task.cancel);

        const int totalTables = int(spec.tables.size());
        const bool idempotent = (request.conflictPolicy == DatabaseCloneConflictPolicy::Merge);
        for (int i = 0; i < totalTables; ++i) {
            throwIfCancelled(task.cancel);
            const auto &tbl = spec.tables[i];
            if (!shouldIncludeObjectKey(request, DatabaseCloneObjectKind::Table, tbl.name))
                continue;
            const QString dstTbl = resolveTargetTableName(request.scope, tbl.name);
            const QString reportName = (dstTbl == tbl.name)
                ? tbl.name
                : QStringLiteral("%1 -> %2").arg(tbl.name, dstTbl);
            QElapsedTimer t;
            t.start();
            progress.setStage(2, stageCount,
                              trText("创建表结构 · %1 (%2/%3)").arg(reportName).arg(i + 1).arg(qMax(1, totalTables)),
                              i, qMax(1, totalTables), TaskUnit::Tables);

            if (idempotent && isCqlTableExistsInTarget(*targetDb, dstKs, dstTbl, task.cancel)) {
                recordItem(report, DatabaseCloneObjectKind::Table, reportName,
                           DatabaseCloneItemStatus::Skipped, 0, t.elapsed(), trText("目标表已存在"));
                continue;
            }
            if (tbl.sql.trimmed().isEmpty()) {
                recordItem(report, DatabaseCloneObjectKind::Table, reportName,
                           DatabaseCloneItemStatus::Warning, 0, t.elapsed(), trText("未能提取建表 DDL"));
                continue;
            }
            const QString ddl = rewriteCqlEntrySql(tbl, dstKind, srcKs, dstKs, request.scope, idempotent);
            try {
                runCql(*targetDb, ddl, cqlDdlLimits(), task.cancel);
                recordItem(report, DatabaseCloneObjectKind::Table, reportName,
                           DatabaseCloneItemStatus::Succeeded, 0, t.elapsed());
            } catch (const std::exception &e) {
                const QString msg = formatErrorMessage(e);
                if (msg == QLatin1String("__QUESAIL_CLONE_CANCELLED__"))
                    throw;
                recordItem(report, DatabaseCloneObjectKind::Table, reportName,
                           request.options.continueOnError ? DatabaseCloneItemStatus::Warning : DatabaseCloneItemStatus::Failed,
                           0, t.elapsed(), msg, ddl);
                if (!request.options.continueOnError)
                    throw;
            }
        }
    }

    // Stage 3: Paginated JSON row streaming
    if (request.mode != DatabaseCloneMode::SchemaOnly) {
        const int dataStage = (request.mode == DatabaseCloneMode::DataOnly) ? 2 : 3;
        const int totalTables = int(spec.tables.size());
        const int pageSize = qBound(50, request.options.batchSize, 500);
        qint64 totalRowsLive = 0;
        QElapsedTimer rateTimer;
        rateTimer.start();

        for (int i = 0; i < totalTables; ++i) {
            throwIfCancelled(task.cancel);
            const auto &tbl = spec.tables[i];
            if (!shouldIncludeObjectKey(request, DatabaseCloneObjectKind::Data, tbl.name))
                continue;
            const QString dstTbl = resolveTargetTableName(request.scope, tbl.name);
            const QString reportName = (dstTbl == tbl.name)
                ? tbl.name
                : QStringLiteral("%1 -> %2").arg(tbl.name, dstTbl);

            if (spec.counterTables.contains(tbl.name.toLower())) {
                recordItem(report, DatabaseCloneObjectKind::Data, reportName,
                           DatabaseCloneItemStatus::Warning, 0, 0,
                           trText("CQL counter 表不支持 INSERT，已跳过数据拷贝（表结构已保留）"));
                continue;
            }

            const QString srcRef = qSrcKs + QLatin1Char('.') + quoteIdentifier(tbl.name, srcKind);
            const QString dstRef = qDstKs + QLatin1Char('.') + quoteIdentifier(dstTbl, dstKind);
            const QString selectSql = QStringLiteral("SELECT JSON * FROM %1%2")
                .arg(srcRef, srcKind == DatabaseKind::ScyllaDb ? QStringLiteral(" BYPASS CACHE") : QString{});

            QElapsedTimer t;
            t.start();
            qint64 rowsCopied = 0;
            try {
                QByteArray cursor;
                do {
                    throwIfCancelled(task.cancel);
                    const auto page = sourceDb->readCqlPage(
                        selectSql, {}, cursor,
                        {pageSize, 32 * 1024 * 1024, 1024 * 1024}, task.cancel);
                    if (page.result.cancelled || isCancelled(task.cancel))
                        throw std::runtime_error("__QUESAIL_CLONE_CANCELLED__");
                    if (!page.result.error.isEmpty())
                        throw std::runtime_error(page.result.error.toUtf8().constData());
                    if (page.result.truncated || page.result.cellTruncated ||
                        (!page.nextState.isEmpty() && page.nextState == cursor)) {
                        throw std::runtime_error(
                            trText("CQL 数据页超出完整读取上限或游标失效：%1").arg(tbl.name).toUtf8().constData());
                    }
                    for (int r = 0; r < int(page.result.rows.size()); ++r) {
                        if ((r & 63) == 0)
                            throwIfCancelled(task.cancel);
                        const QString jsonRow = page.result.rows[r].value(0).toString();
                        QString escaped = jsonRow;
                        escaped.replace(QLatin1Char('\''), QStringLiteral("''"));
                        const QString insertSql = QStringLiteral("INSERT INTO %1 JSON '%2' DEFAULT UNSET")
                                                      .arg(dstRef, escaped);
                        runCql(*targetDb, insertSql, cqlDdlLimits(), task.cancel);
                        ++rowsCopied;
                        ++totalRowsLive;
                    }
                    const double secs = qMax(0.1, double(rateTimer.elapsed()) / 1000.0);
                    const qint64 rps = qint64(double(totalRowsLive) / secs);
                    const double frac = totalTables > 0
                        ? std::clamp(double(i) / double(totalTables), 0.0, 0.99)
                        : 1.0;
                    progress.reportFraction(
                        dataStage, stageCount, frac,
                        trText("流式拷贝 · %1 · %2 行/秒").arg(reportName).arg(rps),
                        i, qMax(1, totalTables), TaskUnit::Tables,
                        totalRowsLive, TaskUnit::Rows);
                    cursor = page.nextState;
                } while (!cursor.isEmpty());

                recordItem(report, DatabaseCloneObjectKind::Data, reportName,
                           DatabaseCloneItemStatus::Succeeded, rowsCopied, t.elapsed());
                progress.reportFraction(
                    dataStage, stageCount,
                    totalTables > 0 ? std::clamp(double(i + 1) / double(totalTables), 0.0, 1.0) : 1.0,
                    trText("流式拷贝完成 · %1 (%2/%3)").arg(reportName).arg(i + 1).arg(qMax(1, totalTables)),
                    i + 1, qMax(1, totalTables), TaskUnit::Tables,
                    totalRowsLive, TaskUnit::Rows, true);
            } catch (const std::exception &e) {
                const QString msg = formatErrorMessage(e);
                if (msg == QLatin1String("__QUESAIL_CLONE_CANCELLED__") || isCancelled(task.cancel))
                    throw;
                recordItem(report, DatabaseCloneObjectKind::Data, reportName,
                           request.options.continueOnError ? DatabaseCloneItemStatus::Warning : DatabaseCloneItemStatus::Failed,
                           rowsCopied, t.elapsed(), msg);
                if (!request.options.continueOnError)
                    throw;
            }
        }
    }

    // Stage 4/5: Secondary indexes, materialized views, UDFs, UDAs, triggers
    if (request.mode != DatabaseCloneMode::DataOnly) {
        const int idxStage = (request.mode == DatabaseCloneMode::SchemaAndData) ? 4 : 3;
        const int objStage = (request.mode == DatabaseCloneMode::SchemaOnly) ? 4 : 5;
        executeCqlEntryList(*targetDb, request, spec.indexes, DatabaseCloneObjectKind::Table,
                            trText("二级索引"), report, progress, idxStage, stageCount, task.cancel);
        executeCqlEntryList(*targetDb, request, spec.views, DatabaseCloneObjectKind::View,
                            trText("物化视图"), report, progress, objStage, stageCount, task.cancel);
        executeCqlEntryList(*targetDb, request, spec.functions, DatabaseCloneObjectKind::Routine,
                            trText("函数"), report, progress, objStage, stageCount, task.cancel);
        executeCqlEntryList(*targetDb, request, spec.aggregates, DatabaseCloneObjectKind::Routine,
                            trText("聚合"), report, progress, objStage, stageCount, task.cancel);
        executeCqlEntryList(*targetDb, request, spec.triggers, DatabaseCloneObjectKind::Trigger,
                            trText("触发器"), report, progress, objStage, stageCount, task.cancel);
        progress.setStage(objStage, stageCount, trText("已完成"), 1, 1, TaskUnit::Items,
                          report.totalRowsCopied, TaskUnit::Rows, true);
    }
    return report;
}

} // namespace clone_internal
} // namespace quesail
