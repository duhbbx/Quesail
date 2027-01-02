// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "database_clone_internal.hpp"

#include "quesail/i18n.hpp"

#include <QElapsedTimer>
#include <QHash>
#include <QMutex>
#include <QRegularExpression>
#include <QThread>
#include <algorithm>
#include <atomic>
#include <memory>
#include <stdexcept>
#include <vector>

namespace quesail {

bool supportsPostgresTemplateClone(DatabaseKind kind) {
    if (clone_internal::classifyCloneFamily(kind) != clone_internal::CloneFamily::Postgres)
        return false;
    if (isStreamingSql(kind))
        return false;
    switch (kind) {
    case DatabaseKind::CockroachDb:
    case DatabaseKind::Redshift:
    case DatabaseKind::SpannerPostgres:
    case DatabaseKind::Hologres:
    case DatabaseKind::KwDb:
        return false;
    default:
        return true;
    }
}

QString selectPostgresAdminDatabase(const QString &configuredDatabase,
                                    const QStringList &avoidDatabases) {
    const auto isAvoided = [&](const QString &candidate) {
        const QString c = candidate.trimmed();
        if (c.isEmpty())
            return true;
        for (const QString &a : avoidDatabases) {
            if (c.compare(a.trimmed(), Qt::CaseInsensitive) == 0)
                return true;
        }
        return false;
    };

    const QString cfg = configuredDatabase.trimmed();
    if (!cfg.isEmpty() &&
        cfg.compare(QStringLiteral("template0"), Qt::CaseInsensitive) != 0 &&
        !isAvoided(cfg)) {
        return cfg;
    }
    if (!isAvoided(QStringLiteral("postgres")))
        return QStringLiteral("postgres");
    if (!isAvoided(QStringLiteral("template1")))
        return QStringLiteral("template1");
    return QStringLiteral("postgres");
}

namespace clone_internal {
namespace {

QueryLimits execLimits() {
    QueryLimits lim;
    lim.maxRows = 10000;
    lim.maxCellBytes = 1048576;
    lim.maxBytes = 64 * 1024 * 1024;
    return lim;
}

QueryLimits metaLimits() {
    QueryLimits lim;
    lim.maxRows = 10000;
    lim.maxCellBytes = 1048576;
    lim.maxBytes = 64 * 1024 * 1024;
    return lim;
}

QString firstCell(const QueryResult &r, int row, int col) {
    if (row < 0 || row >= int(r.rows.size()))
        return {};
    if (col < 0 || col >= int(r.rows[row].size()))
        return {};
    return r.rows[row][col].toString();
}

bool isPgDropForceUnsupportedError(const QString &msg) {
    const QString lower = msg.toLower();
    return lower.contains(QStringLiteral("syntax error")) ||
           lower.contains(QStringLiteral("force")) ||
           lower.contains(QStringLiteral("not supported")) ||
           lower.contains(QStringLiteral("unrecognized"));
}

bool isPgEncodingMismatchError(const QString &msg) {
    const QString lower = msg.toLower();
    return lower.contains(QStringLiteral("encoding")) &&
           (lower.contains(QStringLiteral("match")) || lower.contains(QStringLiteral("template")));
}

QString unqualifiedTableName(const QString &raw) {
    const QString trimmed = raw.trimmed();
    const int dot = trimmed.lastIndexOf(QLatin1Char('.'));
    return dot >= 0 ? trimmed.mid(dot + 1).trimmed() : trimmed;
}

QString formatQualifiedKey(const QString &schema, const QString &name) {
    const QString s = schema.trimmed();
    if (s.isEmpty())
        return name;
    return QStringLiteral("%1.%2").arg(s, name);
}

QStringList discoverPostgresUserSchemas(Database &sourceDb, const Cancellation &cancel) {
    QStringList schemas;
    try {
        const auto r = sourceDb.execute(
            QStringLiteral("SELECT nspname FROM pg_namespace "
                           "WHERE nspname NOT LIKE 'pg_%' AND nspname <> 'information_schema' "
                           "ORDER BY CASE WHEN nspname = 'public' THEN 0 ELSE 1 END, nspname"),
            metaLimits(), cancel);
        for (int i = 0; i < int(r.rows.size()); ++i) {
            const QString s = firstCell(r, i, 0).trimmed();
            if (!s.isEmpty())
                schemas.push_back(s);
        }
    } catch (...) {
    }
    if (schemas.isEmpty())
        schemas.push_back(QStringLiteral("public"));
    return schemas;
}

QString queryPostgresDatabaseEncoding(Database &db,
                                      const QString &databaseName,
                                      const Cancellation &cancel) {
    try {
        const auto r = db.execute(
            QStringLiteral("SELECT pg_encoding_to_char(encoding) FROM pg_database WHERE datname = '%1' LIMIT 1")
                .arg(escapeSqlLiteral(databaseName)),
            metaLimits(), cancel);
        if (!r.rows.isEmpty())
            return firstCell(r, 0, 0).trimmed();
    } catch (...) {
    }
    return {};
}

QString injectCreateIndexIfNotExists(const QString &indexDdl) {
    QString out = indexDdl;
    static const QRegularExpression re(
        QStringLiteral("^(\\s*CREATE\\s+(?:UNIQUE\\s+)?INDEX\\s+(?:CONCURRENTLY\\s+)?)(?!IF\\s+NOT\\s+EXISTS\\b)"),
        QRegularExpression::CaseInsensitiveOption);
    out.replace(re, QStringLiteral("\\1IF NOT EXISTS "));
    return out;
}

struct PgSchemaPlan {
    QString schema;
    CloneSourceBundle bundle;
};

struct PgTableTask {
    QString schema;
    CloneTableInfo tbl;
};

void executePgViewsMultiPass(Database &targetDb,
                             const DatabaseCloneRequest &request,
                             const QVector<PgSchemaPlan> &schemaPlans,
                             DatabaseCloneReport &report,
                             CloneProgressTracker &progress,
                             int stageIndex,
                             int stageCount,
                             const Cancellation &cancel) {
    const DatabaseKind kind = request.target.driver;
    QVector<QPair<QString, QString>> nameAndDdl;
    QHash<QString, CloneObjectDdl> byKey;
    QHash<QString, QString> displayNames;

    for (const auto &sp : schemaPlans) {
        const auto renames = pgSchemaTableRenames(request.scope, sp.schema);
        for (const auto &v : sp.bundle.views) {
            const QString key = formatQualifiedKey(sp.schema, v.name);
            if (!shouldIncludeObjectKey(request, DatabaseCloneObjectKind::View, key) &&
                !shouldIncludeObjectKey(request, DatabaseCloneObjectKind::View, v.name)) {
                continue;
            }
            QString ddl = v.ddl;
            if (!renames.isEmpty())
                ddl = rewriteObjectDdlTableRenames(ddl, kind, renames);
            nameAndDdl.push_back({key, ddl});
            CloneObjectDdl copy = v;
            copy.name = key;
            copy.ddl = ddl;
            byKey.insert(key, copy);
            displayNames.insert(key, key);
        }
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
        for (const QString &vkey : remaining) {
            throwIfCancelled(cancel);
            const auto &obj = byKey[vkey];
            QElapsedTimer t;
            t.start();
            try {
                targetDb.executeDefinition(obj.ddl, execLimits(), cancel);
                recordItem(report, DatabaseCloneObjectKind::View, displayNames.value(vkey, vkey),
                           DatabaseCloneItemStatus::Succeeded, 0, t.elapsed());
                ++completed;
                ++progressed;
                progress.setStage(stageIndex, stageCount,
                                  trText("创建视图 · %1 (%2/%3)").arg(vkey).arg(completed).arg(total),
                                  completed, total, TaskUnit::Items);
            } catch (const std::exception &e) {
                lastErrors.insert(vkey, formatErrorMessage(e));
                nextRemaining.push_back(vkey);
            }
        }
        remaining = nextRemaining;
        if (!remaining.isEmpty() && progressed == 0) {
            if (!placeholderCreated) {
                bool anyPlaceholder = false;
                for (const QString &vkey : remaining) {
                    if (byKey[vkey].isMaterializedView)
                        continue;
                    const int dot = vkey.indexOf(QLatin1Char('.'));
                    const QString schema = dot > 0 ? vkey.left(dot) : QStringLiteral("public");
                    const QString vname = dot > 0 ? vkey.mid(dot + 1) : vkey;
                    const QString ph = QStringLiteral("CREATE OR REPLACE VIEW %1 AS SELECT 1 AS __quesail_placeholder")
                                           .arg(qualifyObject(schema, vname, kind));
                    try {
                        targetDb.execute(ph, execLimits(), cancel);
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

    for (const QString &vkey : remaining) {
        const auto &obj = byKey[vkey];
        const QString err = lastErrors.value(vkey, trText("视图依赖未收敛"));
        recordItem(report, DatabaseCloneObjectKind::View, displayNames.value(vkey, vkey),
                   request.options.continueOnError ? DatabaseCloneItemStatus::Warning : DatabaseCloneItemStatus::Failed,
                   0, 0, err, obj.ddl);
        if (!request.options.continueOnError)
            throw std::runtime_error(err.toUtf8().constData());
    }
}

void executePgRoutinesAndTriggers(Database &targetDb,
                                  const DatabaseCloneRequest &request,
                                  const QVector<PgSchemaPlan> &schemaPlans,
                                  DatabaseCloneReport &report,
                                  CloneProgressTracker &progress,
                                  int stageIndex,
                                  int stageCount,
                                  const Cancellation &cancel) {
    const DatabaseKind kind = request.target.driver;
    int total = 0;
    for (const auto &sp : schemaPlans)
        total += int(sp.bundle.routines.size()) + int(sp.bundle.triggers.size());
    if (total == 0)
        return;

    bool hasRoutines = false;
    for (const auto &sp : schemaPlans) {
        if (!sp.bundle.routines.isEmpty()) {
            hasRoutines = true;
            break;
        }
    }
    if (hasRoutines) {
        try {
            targetDb.execute(QStringLiteral("SET check_function_bodies = off"), execLimits(), cancel);
        } catch (...) {
        }
    }

    int done = 0;
    for (const auto &sp : schemaPlans) {
        const auto renames = pgSchemaTableRenames(request.scope, sp.schema);
        for (const auto &item : sp.bundle.routines) {
            throwIfCancelled(cancel);
            const QString key = formatQualifiedKey(sp.schema, item.name);
            if (!shouldIncludeObjectKey(request, item.kind, key) &&
                !shouldIncludeObjectKey(request, item.kind, item.name)) {
                continue;
            }
            QString sql = item.ddl;
            if (!renames.isEmpty())
                sql = rewriteObjectDdlTableRenames(sql, kind, renames);
            QElapsedTimer t;
            t.start();
            progress.setStage(stageIndex, stageCount,
                              trText("创建%1 · %2 (%3/%4)").arg(trText("函数 / 过程"), key).arg(done + 1).arg(qMax(1, total)),
                              done, qMax(1, total), TaskUnit::Items);
            try {
                targetDb.executeDefinition(sql, execLimits(), cancel);
                recordItem(report, item.kind, key, DatabaseCloneItemStatus::Succeeded, 0, t.elapsed());
            } catch (const std::exception &e) {
                const QString msg = formatErrorMessage(e);
                recordItem(report, item.kind, key,
                           request.options.continueOnError ? DatabaseCloneItemStatus::Warning : DatabaseCloneItemStatus::Failed,
                           0, t.elapsed(), msg, sql);
                if (!request.options.continueOnError)
                    throw;
            }
            ++done;
        }
    }

    for (const auto &sp : schemaPlans) {
        const auto renames = pgSchemaTableRenames(request.scope, sp.schema);
        for (const auto &item : sp.bundle.triggers) {
            throwIfCancelled(cancel);
            const QString key = formatQualifiedKey(sp.schema, item.name);
            if (!shouldIncludeObjectKey(request, item.kind, key) &&
                !shouldIncludeObjectKey(request, item.kind, item.name)) {
                continue;
            }
            QString sql = item.ddl;
            if (!renames.isEmpty())
                sql = rewriteObjectDdlTableRenames(sql, kind, renames);
            QElapsedTimer t;
            t.start();
            progress.setStage(stageIndex, stageCount,
                              trText("创建%1 · %2 (%3/%4)").arg(trText("触发器"), key).arg(done + 1).arg(qMax(1, total)),
                              done, qMax(1, total), TaskUnit::Items);
            try {
                targetDb.executeDefinition(sql, execLimits(), cancel);
                recordItem(report, item.kind, key, DatabaseCloneItemStatus::Succeeded, 0, t.elapsed());
            } catch (const std::exception &e) {
                const QString msg = formatErrorMessage(e);
                recordItem(report, item.kind, key,
                           request.options.continueOnError ? DatabaseCloneItemStatus::Warning : DatabaseCloneItemStatus::Failed,
                           0, t.elapsed(), msg, sql);
                if (!request.options.continueOnError)
                    throw;
            }
            ++done;
        }
    }

    if (hasRoutines) {
        try {
            targetDb.execute(QStringLiteral("SET check_function_bodies = on"), execLimits(), cancel);
        } catch (...) {
        }
    }
}

} // namespace

ConnectionProfile pgAdminProfile(const ConnectionProfile &base,
                                   const QStringList &avoidDatabases) {
    ConnectionProfile p = base;
    p.database = selectPostgresAdminDatabase(base.database, avoidDatabases);
    p.advanced.initialSql.clear();
    return p;
}

std::unique_ptr<Database> connectPgAdminDatabase(const ConnectionProfile &base,
                                                 const QStringList &avoidDatabases) {
    ConnectionProfile p = pgAdminProfile(base, avoidDatabases);
    try {
        return connectDatabase(p);
    } catch (...) {
        bool avoidsTemplate1 = false;
        for (const QString &a : avoidDatabases) {
            if (a.trimmed().compare(QStringLiteral("template1"), Qt::CaseInsensitive) == 0) {
                avoidsTemplate1 = true;
                break;
            }
        }
        if (p.database.compare(QStringLiteral("template1"), Qt::CaseInsensitive) != 0 && !avoidsTemplate1) {
            p.database = QStringLiteral("template1");
            return connectDatabase(p);
        }
        throw;
    }
}

void dropPostgresDatabaseIfExists(Database &adminDb,
                                  DatabaseKind kind,
                                  const QString &dstDatabase,
                                  const Cancellation &cancel) {
    const QString qDst = quoteIdent(dstDatabase, kind);
    try {
        adminDb.execute(QStringLiteral("DROP DATABASE IF EXISTS %1 WITH (FORCE)").arg(qDst),
                        execLimits(), cancel);
    } catch (const std::exception &e) {
        if (!isPgDropForceUnsupportedError(formatErrorMessage(e)))
            throw;
        adminDb.execute(QStringLiteral("DROP DATABASE IF EXISTS %1").arg(qDst),
                        execLimits(), cancel);
    }
}

bool matchPgDatabaseTableFilter(const DatabaseCloneScope &scope,
                                const QString &schema,
                                const QString &table) {
    if (!scope.includeTables)
        return false;
    if (scope.tableFilter.isEmpty())
        return true;
    const QString qual = formatQualifiedKey(schema, table);
    const bool isPublic = schema.trimmed().compare(QStringLiteral("public"), Qt::CaseInsensitive) == 0;
    for (const QString &f : scope.tableFilter) {
        const QString ft = f.trimmed();
        if (ft.compare(qual, Qt::CaseInsensitive) == 0)
            return true;
        if (isPublic && !ft.contains(QLatin1Char('.')) &&
            ft.compare(table.trimmed(), Qt::CaseInsensitive) == 0) {
            return true;
        }
    }
    return false;
}

QString resolvePgDatabaseTargetTable(const DatabaseCloneScope &scope,
                                     const QString &schema,
                                     const QString &table) {
    if (scope.tableRenames.isEmpty())
        return table;
    const QString qual = formatQualifiedKey(schema, table);
    const bool isPublic = schema.trimmed().compare(QStringLiteral("public"), Qt::CaseInsensitive) == 0;
    for (auto it = scope.tableRenames.cbegin(); it != scope.tableRenames.cend(); ++it) {
        const QString k = it.key().trimmed();
        if (k.compare(qual, Qt::CaseInsensitive) == 0) {
            const QString v = unqualifiedTableName(it.value());
            return v.isEmpty() ? table : v;
        }
    }
    if (isPublic) {
        for (auto it = scope.tableRenames.cbegin(); it != scope.tableRenames.cend(); ++it) {
            const QString k = it.key().trimmed();
            if (!k.contains(QLatin1Char('.')) &&
                k.compare(table.trimmed(), Qt::CaseInsensitive) == 0) {
                const QString v = unqualifiedTableName(it.value());
                return v.isEmpty() ? table : v;
            }
        }
    }
    return table;
}

QHash<QString, QString> pgSchemaTableRenames(const DatabaseCloneScope &scope,
                                             const QString &schema) {
    QHash<QString, QString> out;
    if (scope.tableRenames.isEmpty())
        return out;
    const QString sTrim = schema.trimmed();
    const bool isPublic = sTrim.compare(QStringLiteral("public"), Qt::CaseInsensitive) == 0;
    for (auto it = scope.tableRenames.cbegin(); it != scope.tableRenames.cend(); ++it) {
        const QString k = it.key().trimmed();
        const int dot = k.indexOf(QLatin1Char('.'));
        if (dot > 0) {
            if (k.left(dot).trimmed().compare(sTrim, Qt::CaseInsensitive) == 0) {
                const QString oldTbl = k.mid(dot + 1).trimmed();
                const QString newTbl = unqualifiedTableName(it.value());
                if (!oldTbl.isEmpty() && !newTbl.isEmpty() &&
                    oldTbl.compare(newTbl, Qt::CaseInsensitive) != 0) {
                    out.insert(oldTbl, newTbl);
                }
            }
        } else if (isPublic && !k.isEmpty()) {
            const QString newTbl = unqualifiedTableName(it.value());
            if (!newTbl.isEmpty() && k.compare(newTbl, Qt::CaseInsensitive) != 0)
                out.insert(k, newTbl);
        }
    }
    return out;
}

DatabaseCloneReport executePostgresDatabaseClone(const DatabaseCloneRequest &request,
                                                 const DatabaseClonePlan &plan,
                                                 const TaskContext &task) {
    DatabaseCloneReport report;
    report.strategyUsed = plan.strategy;
    CloneProgressTracker progress(request.mode, task);

    const DatabaseKind srcKind = request.source.driver;
    const DatabaseKind dstKind = request.target.driver;
    const QString srcDb = request.sourceScopeName();
    const QString dstDb = request.targetScopeName();

    const int stageCount = (request.mode == DatabaseCloneMode::SchemaAndData) ? 5
                         : (request.mode == DatabaseCloneMode::SchemaOnly) ? 4 : 3;

    progress.setStage(1, stageCount, trText("连接源库与目标维护库"), 0, 1, TaskUnit::Items, 0, TaskUnit::Rows, true);

    const auto srcProf = scopedProfile(request.source, srcDb, {}, false);
    auto sourceDb = connectDatabase(srcProf);

    // Step A: Admin DB check and target database creation/drop
    const QStringList avoidDbs = plan.sameConnection
        ? QStringList{srcDb, dstDb}
        : QStringList{dstDb};
    auto adminDb = connectPgAdminDatabase(request.target, avoidDbs);
    const bool dstExists = queryScopeExistsOnDb(*adminDb, dstKind, dstDb, {}, false, task.cancel);

    if (dstExists && request.conflictPolicy == DatabaseCloneConflictPolicy::Abort &&
        request.mode != DatabaseCloneMode::DataOnly) {
        recordItem(report, DatabaseCloneObjectKind::DatabaseOrSchema, dstDb,
                   DatabaseCloneItemStatus::Failed, 0, 0,
                   trText("目标数据库已存在，已按策略中止：%1").arg(dstDb));
        return report;
    }
    if (!dstExists && request.mode == DatabaseCloneMode::DataOnly) {
        recordItem(report, DatabaseCloneObjectKind::DatabaseOrSchema, dstDb,
                   DatabaseCloneItemStatus::Failed, 0, 0,
                   trText("「仅数据」模式要求目标数据库已存在：%1").arg(dstDb));
        return report;
    }

    if (request.mode != DatabaseCloneMode::DataOnly) {
        if (dstExists && request.conflictPolicy == DatabaseCloneConflictPolicy::DropAndRecreate) {
            dropPostgresDatabaseIfExists(*adminDb, dstKind, dstDb, task.cancel);
        }
        if (!dstExists || request.conflictPolicy == DatabaseCloneConflictPolicy::DropAndRecreate) {
            QString encoding = request.options.charset.trimmed();
            if (encoding.isEmpty())
                encoding = queryPostgresDatabaseEncoding(*sourceDb, srcDb, task.cancel);
            const QString qDstDb = quoteIdent(dstDb, dstKind);
            const QString plainSql = QStringLiteral("CREATE DATABASE %1").arg(qDstDb);
            const QString encSql = encoding.isEmpty()
                ? plainSql
                : QStringLiteral("CREATE DATABASE %1 TEMPLATE template0 ENCODING '%2'")
                      .arg(qDstDb, escapeSqlLiteral(encoding));
            try {
                if (!request.options.charset.trimmed().isEmpty()) {
                    adminDb->execute(encSql, execLimits(), task.cancel);
                } else {
                    try {
                        adminDb->execute(plainSql, execLimits(), task.cancel);
                    } catch (const std::exception &e) {
                        if (!encoding.isEmpty() && isPgEncodingMismatchError(formatErrorMessage(e))) {
                            adminDb->execute(encSql, execLimits(), task.cancel);
                        } else {
                            throw;
                        }
                    }
                }
                recordItem(report, DatabaseCloneObjectKind::DatabaseOrSchema, dstDb,
                           DatabaseCloneItemStatus::Succeeded, 0, 0);
            } catch (const std::exception &e) {
                const QString msg = formatErrorMessage(e);
                if (request.conflictPolicy != DatabaseCloneConflictPolicy::Merge) {
                    recordItem(report, DatabaseCloneObjectKind::DatabaseOrSchema, dstDb,
                               DatabaseCloneItemStatus::Failed, 0, 0, msg, plainSql);
                    throw;
                }
            }
        }
    }
    adminDb.reset();

    // Step B: Discover all non-system schemas and inspect each schema bundle
    const QStringList schemas = discoverPostgresUserSchemas(*sourceDb, task.cancel);
    QVector<PgSchemaPlan> schemaPlans;
    schemaPlans.reserve(int(schemas.size()));
    const bool hasTableFilter = !request.scope.tableFilter.isEmpty();

    for (int si = 0; si < int(schemas.size()); ++si) {
        throwIfCancelled(task.cancel);
        const QString &schema = schemas[si];
        progress.setStage(1, stageCount,
                          trText("扫描源库 Schema · %1 (%2/%3)").arg(schema).arg(si + 1).arg(qMax(1, int(schemas.size()))),
                          si, qMax(1, int(schemas.size())), TaskUnit::Items);
        PgSchemaPlan sp;
        sp.schema = schema;
        inspectPostgresSchemaBundle(
            *sourceDb, request, schema, schema, sp.bundle, task.cancel,
            [&](const QString &tblName, int done, int tot) {
                progress.setStage(1, stageCount,
                                  trText("扫描源库对象 · %1.%2 (%3/%4)").arg(schema, tblName).arg(done).arg(tot),
                                  si, qMax(1, int(schemas.size())), TaskUnit::Items);
            });
        const bool hasAnyObject = !sp.bundle.tables.isEmpty() || !sp.bundle.types.isEmpty() ||
                                  !sp.bundle.sequences.isEmpty() || !sp.bundle.views.isEmpty() ||
                                  !sp.bundle.routines.isEmpty() || !sp.bundle.triggers.isEmpty();
        if (!hasTableFilter || hasAnyObject)
            schemaPlans.push_back(std::move(sp));
    }

    const auto dstProf = scopedProfile(request.target, dstDb, {}, false);
    auto targetDb = connectDatabase(dstProf);

    // Step C: Stage 2 — Create schemas, types, sequences, table skeletons, extra indexes
    QVector<QPair<QString, QString>> deferredFks;
    if (request.mode != DatabaseCloneMode::DataOnly) {
        int totalTables = 0;
        for (const auto &sp : schemaPlans)
            totalTables += int(sp.bundle.tables.size());

        for (const auto &sp : schemaPlans) {
            throwIfCancelled(task.cancel);
            const QString createSchemaSql = QStringLiteral("CREATE SCHEMA IF NOT EXISTS %1")
                                                .arg(quoteIdent(sp.schema, dstKind));
            try {
                targetDb->execute(createSchemaSql, execLimits(), task.cancel);
            } catch (const std::exception &e) {
                const QString msg = formatErrorMessage(e);
                if (!msg.contains(QStringLiteral("already exists"), Qt::CaseInsensitive)) {
                    recordItem(report, DatabaseCloneObjectKind::DatabaseOrSchema, sp.schema,
                               request.options.continueOnError ? DatabaseCloneItemStatus::Warning : DatabaseCloneItemStatus::Failed,
                               0, 0, msg, createSchemaSql);
                    if (!request.options.continueOnError)
                        throw;
                }
            }
        }

        // Types across all schemas
        for (const auto &sp : schemaPlans) {
            for (const auto &tp : sp.bundle.types) {
                throwIfCancelled(task.cancel);
                const QString key = formatQualifiedKey(sp.schema, tp.name);
                try {
                    targetDb->execute(tp.ddl, execLimits(), task.cancel);
                    recordItem(report, DatabaseCloneObjectKind::Type, key, DatabaseCloneItemStatus::Succeeded, 0, 0);
                } catch (const std::exception &e) {
                    recordItem(report, DatabaseCloneObjectKind::Type, key,
                               DatabaseCloneItemStatus::Warning, 0, 0, formatErrorMessage(e), tp.ddl);
                }
            }
        }

        // Sequences across all schemas (must exist before tables with DEFAULT nextval(...))
        for (const auto &sp : schemaPlans) {
            for (const auto &seq : sp.bundle.sequences) {
                throwIfCancelled(task.cancel);
                const QString key = formatQualifiedKey(sp.schema, seq.name);
                try {
                    targetDb->execute(seq.createDdl, execLimits(), task.cancel);
                    recordItem(report, DatabaseCloneObjectKind::Sequence, key, DatabaseCloneItemStatus::Succeeded, 0, 0);
                } catch (const std::exception &e) {
                    recordItem(report, DatabaseCloneObjectKind::Sequence, key,
                               DatabaseCloneItemStatus::Warning, 0, 0, formatErrorMessage(e), seq.createDdl);
                }
            }
        }

        // Table skeletons across all schemas
        int tableIndex = 0;
        for (const auto &sp : schemaPlans) {
            const auto renames = pgSchemaTableRenames(request.scope, sp.schema);
            for (const auto &tbl : sp.bundle.tables) {
                throwIfCancelled(task.cancel);
                const QString qualSrc = formatQualifiedKey(sp.schema, tbl.name);
                if (!shouldIncludeObjectKey(request, DatabaseCloneObjectKind::Table, qualSrc) &&
                    !shouldIncludeObjectKey(request, DatabaseCloneObjectKind::Table, tbl.name)) {
                    continue;
                }
                const QString dstTable = resolvePgDatabaseTargetTable(request.scope, sp.schema, tbl.name);
                const QString qualDst = formatQualifiedKey(sp.schema, dstTable);
                const QString reportName = (dstTable == tbl.name)
                    ? qualSrc
                    : QStringLiteral("%1 -> %2").arg(qualSrc, qualDst);
                QElapsedTimer t;
                t.start();
                progress.setStage(2, stageCount,
                                  trText("创建表骨架 · %1 (%2/%3)").arg(reportName).arg(tableIndex + 1).arg(qMax(1, totalTables)),
                                  tableIndex, qMax(1, totalTables), TaskUnit::Tables);
                ++tableIndex;

                if (request.conflictPolicy == DatabaseCloneConflictPolicy::Merge &&
                    isTableExistsInTarget(*targetDb, dstKind, sp.schema, dstTable, task.cancel)) {
                    recordItem(report, DatabaseCloneObjectKind::Table, reportName,
                               DatabaseCloneItemStatus::Skipped, 0, t.elapsed(), trText("目标表已存在"));
                    continue;
                }
                if (tbl.createDdl.trimmed().isEmpty()) {
                    recordItem(report, DatabaseCloneObjectKind::Table, reportName,
                               DatabaseCloneItemStatus::Warning, 0, t.elapsed(), trText("未能提取建表 DDL"));
                    continue;
                }

                const auto split = splitTableForeignKeysFromDdl(tbl.createDdl, dstKind, sp.schema, sp.schema, dstTable);
                QString ddl = split.skeletonDdl;
                if (!renames.isEmpty())
                    ddl = rewriteObjectDdlTableRenames(ddl, dstKind, renames);
                for (int fi = 0; fi < int(split.deferredForeignKeySqls.size()); ++fi) {
                    const QString fkSql = renames.isEmpty()
                        ? split.deferredForeignKeySqls[fi]
                        : rewriteObjectDdlTableRenames(split.deferredForeignKeySqls[fi], dstKind, renames);
                    deferredFks.push_back({QStringLiteral("%1#fk%2").arg(qualDst).arg(fi + 1), fkSql});
                }
                try {
                    targetDb->execute(ddl, execLimits(), task.cancel);
                    if (!tbl.postCreatePartitionDdls.isEmpty()) {
                        executeClonePostCreatePartitions(
                            *targetDb, dstKind, request, sp.schema, sp.schema, tbl.name, dstTable,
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
        }

        // Extra secondary indexes across all schemas
        for (const auto &sp : schemaPlans) {
            const auto renames = pgSchemaTableRenames(request.scope, sp.schema);
            for (const QString &idxDdl : sp.bundle.extraIndexes) {
                throwIfCancelled(task.cancel);
                QString ddl = renames.isEmpty() ? idxDdl : rewriteObjectDdlTableRenames(idxDdl, dstKind, renames);
                if (request.conflictPolicy == DatabaseCloneConflictPolicy::Merge)
                    ddl = injectCreateIndexIfNotExists(ddl);
                try {
                    targetDb->execute(ddl, execLimits(), task.cancel);
                } catch (...) {
                }
            }
        }
    }

    // Step D: Stage 3 — Stream table data across all schemas (1..4 workers)
    if (request.mode != DatabaseCloneMode::SchemaOnly) {
        QVector<PgTableTask> tasks;
        qint64 totalEst = 0;
        for (const auto &sp : schemaPlans) {
            for (const auto &tbl : sp.bundle.tables) {
                PgTableTask tt;
                tt.schema = sp.schema;
                tt.tbl = tbl;
                totalEst += qMax<qint64>(0, tbl.estimatedRows);
                tasks.push_back(std::move(tt));
            }
        }
        totalEst = qMax<qint64>(1, totalEst);

        const int dataStage = (request.mode == DatabaseCloneMode::DataOnly) ? 2 : 3;
        const int totalTables = int(tasks.size());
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
            toggleForeignKeyChecks(*tDb, dstKind, false, task.cancel);
            while (!failedFatal.load() && !isCancelled(task.cancel)) {
                const int idx = nextIdx.fetch_add(1);
                if (idx >= totalTables)
                    break;
                const auto &item = tasks[idx];
                const QString qualSrc = formatQualifiedKey(item.schema, item.tbl.name);
                if (!shouldIncludeObjectKey(request, DatabaseCloneObjectKind::Data, qualSrc) &&
                    !shouldIncludeObjectKey(request, DatabaseCloneObjectKind::Data, item.tbl.name)) {
                    continue;
                }
                const QString dstTable = resolvePgDatabaseTargetTable(request.scope, item.schema, item.tbl.name);
                const QString qualDst = formatQualifiedKey(item.schema, dstTable);
                const QString reportName = (dstTable == item.tbl.name)
                    ? qualSrc
                    : QStringLiteral("%1 -> %2").arg(qualSrc, qualDst);
                const QString srcRef = qualifyObject(item.schema, item.tbl.name, srcKind);
                const QString dstRef = qualifyObject(item.schema, dstTable, dstKind);

                QElapsedTimer t;
                t.start();
                try {
                    if (request.options.truncateTargetBeforeDataCopy) {
                        try {
                            tDb->execute(QStringLiteral("DELETE FROM %1").arg(dstRef), execLimits(), task.cancel);
                        } catch (...) {
                        }
                    }
                    const qint64 rows = streamQualifiedTableRows(
                        *sDb, *tDb, srcKind, dstKind, srcRef, dstRef, item.tbl,
                        request.options.batchSize, task.cancel,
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
                                trText("流式拷贝 · %1 · %2 行/秒").arg(qualSrc).arg(rps),
                                tablesDone.load(), qMax(1, totalTables), TaskUnit::Tables,
                                totalLive, TaskUnit::Rows);
                        });
                    const int doneNow = tablesDone.fetch_add(1) + 1;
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
                    recordItem(report, DatabaseCloneObjectKind::Data, reportName,
                               request.options.continueOnError ? DatabaseCloneItemStatus::Warning : DatabaseCloneItemStatus::Failed,
                               0, t.elapsed(), msg);
                    if (!request.options.continueOnError) {
                        failedFatal.store(true);
                        fatalError = msg;
                        break;
                    }
                }
            }
            toggleForeignKeyChecks(*tDb, dstKind, true, cancellation());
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

    // Step E: Stage 4 — Sequence watermarks & deferred foreign keys across all schemas
    const int fkStage = (request.mode == DatabaseCloneMode::SchemaAndData) ? 4 : 3;
    if (request.options.syncSequences) {
        for (const auto &sp : schemaPlans) {
            for (const auto &seq : sp.bundle.sequences) {
                throwIfCancelled(task.cancel);
                const QString key = formatQualifiedKey(sp.schema, seq.name);
                const QString qSeq = qualifyObject(sp.schema, seq.name, dstKind);
                try {
                    targetDb->execute(
                        QStringLiteral("SELECT setval('%1', %2, %3)")
                            .arg(escapeSqlLiteral(qSeq))
                            .arg(seq.lastValue)
                            .arg(seq.isCalled ? QStringLiteral("true") : QStringLiteral("false")),
                        execLimits(), task.cancel);
                    recordItem(report, DatabaseCloneObjectKind::Sequence, key,
                               DatabaseCloneItemStatus::Succeeded, 0, 0, trText("已同步序列水位"));
                } catch (const std::exception &e) {
                    recordItem(report, DatabaseCloneObjectKind::Sequence, key,
                               DatabaseCloneItemStatus::Warning, 0, 0, formatErrorMessage(e));
                }
            }
        }
    }
    if (request.mode != DatabaseCloneMode::DataOnly) {
        executeDeferredForeignKeys(*targetDb, request, deferredFks, report, progress, fkStage, stageCount, task.cancel);
    }

    // Step F: Stage 5 — Views/MVs multi-pass, routines, triggers across all schemas
    if (request.mode != DatabaseCloneMode::DataOnly) {
        const int objStage = (request.mode == DatabaseCloneMode::SchemaOnly) ? 4 : 5;
        executePgViewsMultiPass(*targetDb, request, schemaPlans, report, progress, objStage, stageCount, task.cancel);
        executePgRoutinesAndTriggers(*targetDb, request, schemaPlans, report, progress, objStage, stageCount, task.cancel);
        progress.setStage(objStage, stageCount, trText("已完成"), 1, 1, TaskUnit::Items,
                          report.totalRowsCopied, TaskUnit::Rows, true);
    }

    return report;
}

} // namespace clone_internal
} // namespace quesail
