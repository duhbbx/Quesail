// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/table_drag_copy.hpp"

#include "database_clone_internal.hpp"
#include "quesail/database.hpp"
#include "quesail/database_clone.hpp"
#include "quesail/i18n.hpp"
#include "quesail/migration_assessment.hpp"
#include "quesail/migration_engine.hpp"
#include "quesail/navigation_menu_spec.hpp"
#include "quesail/sql.hpp"
#include "quesail/table_actions.hpp"
#include "quesail/table_design.hpp"

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QQueue>
#include <QRegularExpression>
#include <QSet>
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <stdexcept>

namespace quesail {
namespace {

QueryLimits metaLimits() {
    QueryLimits lim;
    lim.maxRows = 5000;
    lim.maxCellBytes = 1048576;
    lim.maxBytes = 32 * 1024 * 1024;
    return lim;
}

bool isCancelled(const Cancellation &cancel) {
    return cancel && cancel->load();
}

void throwIfCancelled(const Cancellation &cancel) {
    if (isCancelled(cancel))
        throw std::runtime_error("__QUESAIL_TABLE_COPY_CANCELLED__");
}

bool isSqliteLike(DatabaseKind kind) {
    return clone_internal::classifyCloneFamily(kind) == clone_internal::CloneFamily::SQLite;
}

bool usesSchemaScope(const ConnectionProfile &profile, const QString &database, const QString &schema) {
    if (isSqliteLike(profile.driver))
        return false;
    if (schema.trimmed().isEmpty())
        return false;
    if (usesSchemaAtConnection(profile.driver))
        return true;
    return !database.trimmed().isEmpty();
}

QString effectiveScopeName(const ConnectionProfile &profile, const QString &database, const QString &schema) {
    if (isSqliteLike(profile.driver)) {
        const QString db = database.trimmed();
        return db.isEmpty() ? profile.database.trimmed() : db;
    }
    if (usesSchemaScope(profile, database, schema))
        return schema.trimmed();
    const QString db = database.trimmed();
    if (!db.isEmpty())
        return db;
    const QString sc = schema.trimmed();
    return sc.isEmpty() ? profile.database.trimmed() : sc;
}

ConnectionProfile scopedProfileForTableCopy(const ConnectionProfile &base,
                                            const QString &database,
                                            const QString &schema) {
    ConnectionProfile scoped = base;
    scoped.advanced.initialSql.clear();
    const QString db = database.trimmed();
    if (!db.isEmpty()) {
        scoped.database = db;
    }
    if (!schema.trimmed().isEmpty() && !isSqliteLike(base.driver)) {
        if (usesSchemaAtConnection(base.driver) && !db.isEmpty())
            scoped.database = db;
        else if (!usesSchemaAtConnection(base.driver) && db.isEmpty())
            scoped.database = schema.trimmed();
    }
    return scoped;
}

CatalogNode tableNodeFor(const QString &database, const QString &schema, const QString &tableName) {
    CatalogNode n;
    n.kind = QStringLiteral("table");
    n.name = tableName;
    n.object = tableName;
    n.database = database;
    n.schema = schema;
    return n;
}

bool isTopLevelTableForeignKeyClause(const QString &clause, sql::Dialect dialect) {
    const std::string utf8 = clause.toUtf8().toStdString();
    const auto lexed = sql::lex(utf8, dialect);
    QStringList words;
    for (const auto &tok : lexed.tokens) {
        if (tok.kind == sql::TokenKind::Comment)
            continue;
        if (tok.kind == sql::TokenKind::Word || tok.kind == sql::TokenKind::Identifier) {
            words.push_back(QString::fromUtf8(utf8.data() + tok.begin, int(tok.end - tok.begin)).toUpper());
            if (int(words.size()) >= 4)
                break;
        } else {
            break;
        }
    }
    if (int(words.size()) >= 2 && words[0] == QLatin1String("FOREIGN") && words[1] == QLatin1String("KEY"))
        return true;
    if (int(words.size()) >= 4 && words[0] == QLatin1String("CONSTRAINT") &&
        words[2] == QLatin1String("FOREIGN") && words[3] == QLatin1String("KEY"))
        return true;
    return false;
}

QString stripInlineColumnReferencesClause(const QString &colClause,
                                          const QSet<QString> &allowedTargetsLower,
                                          bool stripExternal,
                                          const QHash<QString, QString> &tableRenamesLower,
                                          int *strippedCountOut) {
    const std::string utf8 = colClause.toUtf8().toStdString();
    const auto lexed = sql::lex(utf8, sql::Dialect::SQLite);
    struct TokInfo {
        sql::TokenKind kind;
        std::size_t begin;
        std::size_t end;
        QString text;
    };
    std::vector<TokInfo> sig;
    for (const auto &tok : lexed.tokens) {
        if (tok.kind == sql::TokenKind::Comment)
            continue;
        sig.push_back({tok.kind, tok.begin, tok.end,
                       QString::fromUtf8(utf8.data() + tok.begin, int(tok.end - tok.begin))});
    }
    for (int i = 0; i < int(sig.size()); ++i) {
        if (sig[i].text.compare(QStringLiteral("REFERENCES"), Qt::CaseInsensitive) != 0)
            continue;
        if (i + 1 >= int(sig.size()))
            break;
        const QString rawRef = clone_internal::stripIdentifierQuotes(sig[i + 1].text);
        const QString refLower = rawRef.toLower();
        int cutStart = i;
        if (i >= 2 && sig[i - 2].text.compare(QStringLiteral("CONSTRAINT"), Qt::CaseInsensitive) == 0)
            cutStart = i - 2;
        if (stripExternal && !refLower.isEmpty() && !allowedTargetsLower.contains(refLower)) {
            if (strippedCountOut)
                ++(*strippedCountOut);
            // Cut from CONSTRAINT/REFERENCES to end of clause (SQLite column FK actions trail REFERENCES).
            int cutEnd = int(sig.size());
            // Keep trailing COLLATE/NOT NULL/DEFAULT/CHECK if encountered after optional (...) and ON DELETE/UPDATE.
            int p = i + 2;
            if (p < int(sig.size()) && sig[p].text == QLatin1String("(")) {
                int d = 0;
                while (p < int(sig.size())) {
                    if (sig[p].text == QLatin1String("("))
                        ++d;
                    else if (sig[p].text == QLatin1String(")")) {
                        --d;
                        if (d == 0) {
                            ++p;
                            break;
                        }
                    }
                    ++p;
                }
            }
            while (p < int(sig.size())) {
                const QString u = sig[p].text.toUpper();
                if (u == QLatin1String("ON") && p + 2 < int(sig.size())) {
                    p += 3;
                    if (p < int(sig.size()) && sig[p].text.compare(QStringLiteral("ACTION"), Qt::CaseInsensitive) == 0)
                        ++p;
                    else if (p < int(sig.size()) && sig[p].text.compare(QStringLiteral("NULL"), Qt::CaseInsensitive) == 0)
                        ++p;
                    else if (p < int(sig.size()) && sig[p].text.compare(QStringLiteral("DEFAULT"), Qt::CaseInsensitive) == 0)
                        ++p;
                } else if (u == QLatin1String("MATCH") && p + 1 < int(sig.size())) {
                    p += 2;
                } else if (u == QLatin1String("NOT") && p + 1 < int(sig.size()) &&
                           sig[p + 1].text.compare(QStringLiteral("DEFERRABLE"), Qt::CaseInsensitive) == 0) {
                    p += 2;
                } else if (u == QLatin1String("DEFERRABLE")) {
                    ++p;
                } else if (u == QLatin1String("INITIALLY") && p + 1 < int(sig.size())) {
                    p += 2;
                } else {
                    break;
                }
            }
            cutEnd = p;
            const std::size_t remBegin = sig[cutStart].begin;
            const std::size_t remEnd = (cutEnd < int(sig.size())) ? sig[cutEnd].begin : utf8.size();
            const std::string out = utf8.substr(0, remBegin) + utf8.substr(remEnd);
            return QString::fromUtf8(out.data(), int(out.size())).simplified();
        }
        if (tableRenamesLower.contains(refLower)) {
            const QString renamed = clone_internal::quoteIdent(tableRenamesLower.value(refLower), DatabaseKind::SQLite);
            const std::string out = utf8.substr(0, sig[i + 1].begin) + renamed.toUtf8().toStdString() + utf8.substr(sig[i + 1].end);
            return QString::fromUtf8(out.data(), int(out.size())).trimmed();
        }
        break;
    }
    return colClause;
}

QString rewriteCreateTableHeaderName(const QString &createSql,
                                     DatabaseKind kind,
                                     const QString &targetTableName,
                                     bool ifNotExists) {
    QString out = createSql.trimmed();
    const QString quotedTarget = clone_internal::quoteIdent(targetTableName, kind);
    QRegularExpression headerRe(
        QStringLiteral("^((?:CREATE\\s+(?:TEMP(?:ORARY)?\\s+)?TABLE\\s+))(?:IF\\s+NOT\\s+EXISTS\\s+)?(?:(?:\"[^\"]+\"|`[^`]+`|\\[[^\\]]+\\]|[A-Za-z0-9_]+)\\.)?(?:\"[^\"]+\"|`[^`]+`|\\[[^\\]]+\\]|[A-Za-z0-9_]+)"),
        QRegularExpression::CaseInsensitiveOption);
    const auto m = headerRe.match(out);
    if (m.hasMatch()) {
        const QString prefix = m.captured(1);
        const QString ine = ifNotExists ? QStringLiteral("IF NOT EXISTS ") : QString{};
        out.replace(m.capturedStart(0), m.capturedLength(0), prefix + ine + quotedTarget);
    }
    return out;
}

QStringList listTargetExistingTablesInternal(Database &db,
                                             const ConnectionProfile &profile,
                                             const QString &database,
                                             const QString &schema,
                                             const Cancellation &cancel) {
    try {
        const bool isSchema = usesSchemaScope(profile, database, schema);
        QStringList listed = clone_internal::queryTablesOnDb(db, profile.driver, database, schema, isSchema, cancel);
        if (!listed.isEmpty())
            return listed;
    } catch (...) {
    }
    try {
        return db.tables();
    } catch (...) {
        return {};
    }
}

QStringList orderTablesTopologically(const QStringList &tables,
                                     const QHash<QString, QSet<QString>> &depsLowerToParentsLower) {
    QHash<QString, QString> canonByLower;
    QStringList lowers;
    for (const QString &t : tables) {
        const QString l = t.toLower();
        if (!canonByLower.contains(l)) {
            canonByLower.insert(l, t);
            lowers.push_back(l);
        }
    }
    QHash<QString, int> inDegree;
    QHash<QString, QStringList> children;
    for (const QString &l : lowers) {
        inDegree.insert(l, 0);
    }
    for (const QString &child : lowers) {
        const QSet<QString> parents = depsLowerToParentsLower.value(child);
        for (const QString &parent : parents) {
            if (parent == child || !canonByLower.contains(parent))
                continue;
            children[parent].push_back(child);
            inDegree[child] = inDegree.value(child) + 1;
        }
    }
    QQueue<QString> q;
    for (const QString &l : lowers) {
        if (inDegree.value(l) == 0)
            q.enqueue(l);
    }
    QStringList result;
    QSet<QString> emitted;
    while (!q.isEmpty()) {
        const QString u = q.dequeue();
        if (emitted.contains(u))
            continue;
        emitted.insert(u);
        result.push_back(canonByLower.value(u));
        const QStringList nexts = children.value(u);
        for (const QString &v : nexts) {
            const int deg = inDegree.value(v) - 1;
            inDegree[v] = deg;
            if (deg == 0)
                q.enqueue(v);
        }
    }
    for (const QString &l : lowers) {
        if (!emitted.contains(l))
            result.push_back(canonByLower.value(l));
    }
    return result;
}

bool containsTableInSet(const QSet<QString> &setLower, const QString &name) {
    return setLower.contains(clone_internal::stripIdentifierQuotes(name).trimmed().toLower());
}

void computeTargetRenamesForEntries(QVector<TableCopyTableEntry> &entries,
                                    const QStringList &targetExistingTables,
                                    TableCopyConflictPolicy conflictPolicy,
                                    bool forceRenameSameScope) {
    QSet<QString> occupiedLower;
    for (const QString &existing : targetExistingTables) {
        const QString clean = existing.trimmed().toLower();
        if (!clean.isEmpty())
            occupiedLower.insert(clean);
    }
    for (auto &e : entries) {
        if (!e.include)
            continue;
        const QString desired = e.targetTable.trimmed().isEmpty() ? e.sourceTable : e.targetTable.trimmed();
        const QString desiredLower = desired.toLower();
        const bool collides = occupiedLower.contains(desiredLower);
        e.targetExists = collides;
        if ((conflictPolicy == TableCopyConflictPolicy::AutoRename || forceRenameSameScope) && collides) {
            e.targetTable = suggestCopiedTableName(e.sourceTable, occupiedLower);
        } else {
            e.targetTable = desired;
        }
        occupiedLower.insert(e.targetTable.trimmed().toLower());
    }
}

TableCopyReport executeSqliteTableCopy(const TableCopyRequest &request,
                                       const QVector<TableCopyTableEntry> &effectiveEntries,
                                       const QStringList &targetExistingTables,
                                       const TaskContext &rawTask) {
    TaskContext task = rawTask;
    if (!task.cancel)
        task.cancel = cancellation();
    TableCopyReport report;
    report.usedHomogeneousClone = true;
    QElapsedTimer timer;
    timer.start();

    const QString srcPath = effectiveScopeName(request.source, request.sourceDatabase, request.sourceSchema);
    const QString dstPath = effectiveScopeName(request.target, request.targetDatabase, request.targetSchema);
    const bool sameFile = (QFileInfo(srcPath).canonicalFilePath().compare(QFileInfo(dstPath).canonicalFilePath(), Qt::CaseSensitive) == 0 &&
                           !QFileInfo(srcPath).canonicalFilePath().isEmpty()) ||
                          (srcPath.compare(dstPath, Qt::CaseInsensitive) == 0);

    if (!QFileInfo(srcPath).isFile()) {
        report.errors.push_back(trText("源 SQLite 数据库文件不存在：%1").arg(srcPath));
        report.summary = report.errors.first();
        report.elapsedMs = timer.elapsed();
        return report;
    }

    ConnectionProfile srcProf = request.source;
    srcProf.database = srcPath;
    auto srcDb = connectDatabase(srcProf);

    QHash<QString, QString> createDdls;
    QHash<QString, QStringList> tableColumns;
    QHash<QString, QStringList> tableTriggers;
    QHash<QString, QStringList> tableIndexes;
    QHash<QString, QString> renames;
    QSet<QString> allowedTargetsLower;
    for (const QString &ex : targetExistingTables)
        allowedTargetsLower.insert(ex.trimmed().toLower());
    for (const auto &entry : effectiveEntries) {
        allowedTargetsLower.insert(entry.targetTable.trimmed().toLower());
        if (entry.sourceTable.compare(entry.targetTable, Qt::CaseInsensitive) != 0)
            renames.insert(entry.sourceTable, entry.targetTable);
    }
    if (request.conflictPolicy == TableCopyConflictPolicy::DropAndRecreate) {
        for (const auto &entry : effectiveEntries) {
            if (entry.targetExists && !targetExistingTables.contains(entry.targetTable, Qt::CaseInsensitive))
                allowedTargetsLower.insert(entry.targetTable.trimmed().toLower());
        }
    }

    for (const auto &entry : effectiveEntries) {
        throwIfCancelled(task.cancel);
        const QString escName = entry.sourceTable.trimmed().replace(QLatin1Char('\''), QStringLiteral("''"));
        try {
            const auto res = srcDb->execute(
                QStringLiteral("SELECT sql FROM sqlite_master WHERE type='table' AND lower(name)=lower('%1') LIMIT 1").arg(escName),
                metaLimits(), task.cancel);
            if (!res.rows.isEmpty() && !res.rows[0].isEmpty())
                createDdls.insert(entry.sourceTable, res.rows[0][0].toString());
        } catch (const std::exception &e) {
            report.warnings.push_back(QString::fromUtf8(e.what()));
        }
        try {
            const auto colRes = srcDb->execute(
                QStringLiteral("PRAGMA table_info(%1)").arg(clone_internal::quoteIdent(entry.sourceTable, DatabaseKind::SQLite)),
                metaLimits(), task.cancel);
            QStringList cols;
            for (const auto &row : colRes.rows) {
                if (int(row.size()) >= 2)
                    cols.push_back(row[1].toString());
            }
            tableColumns.insert(entry.sourceTable, cols);
        } catch (...) {
        }
        if (request.includeTriggers) {
            try {
                const auto tgRes = srcDb->execute(
                    QStringLiteral("SELECT sql FROM sqlite_master WHERE type='trigger' AND lower(tbl_name)=lower('%1') AND sql IS NOT NULL").arg(escName),
                    metaLimits(), task.cancel);
                QStringList tgs;
                for (const auto &row : tgRes.rows)
                    if (!row.isEmpty())
                        tgs.push_back(row[0].toString());
                tableTriggers.insert(entry.sourceTable, tgs);
            } catch (...) {
            }
        }
        try {
            const auto idxRes = srcDb->execute(
                QStringLiteral("SELECT sql FROM sqlite_master WHERE type='index' AND lower(tbl_name)=lower('%1') AND sql IS NOT NULL").arg(escName),
                metaLimits(), task.cancel);
            QStringList idxs;
            for (const auto &row : idxRes.rows)
                if (!row.isEmpty())
                    idxs.push_back(row[0].toString());
            tableIndexes.insert(entry.sourceTable, idxs);
        } catch (...) {
        }
    }
    if (!sameFile)
        srcDb.reset();

    if (!sameFile && !QFileInfo::exists(dstPath)) {
        QDir().mkpath(QFileInfo(dstPath).absolutePath());
        QFile emptyFile(dstPath);
        if (!emptyFile.open(QIODevice::WriteOnly)) {
            report.errors.push_back(emptyFile.errorString());
            report.summary = report.errors.first();
            report.elapsedMs = timer.elapsed();
            return report;
        }
        emptyFile.close();
    }

    ConnectionProfile dstProf = request.target;
    dstProf.database = dstPath;
    auto dstDb = sameFile ? std::move(srcDb) : connectDatabase(dstProf);
    dstDb->execute(QStringLiteral("PRAGMA foreign_keys = OFF"), metaLimits(), task.cancel);

    const QString srcAlias = QStringLiteral("__quesail_tblcopy_src");
    bool attached = false;
    auto detach = [&]() {
        if (!attached)
            return;
        try {
            dstDb->execute(QStringLiteral("DETACH DATABASE %1").arg(srcAlias), metaLimits(), cancellation());
        } catch (...) {
        }
        attached = false;
    };

    const bool stripExternal = (request.externalFkPolicy == TableCopyExternalFkPolicy::StripExternalForeignKeys);
    const int total = int(effectiveEntries.size());
    QSet<QString> skippedLower;
    QSet<QString> existingLower;
    for (const QString &ex : targetExistingTables)
        existingLower.insert(ex.trimmed().toLower());

    try {
        if (request.mode != TableCopyMode::DataOnly &&
            request.conflictPolicy == TableCopyConflictPolicy::DropAndRecreate) {
            for (int i = total - 1; i >= 0; --i) {
                throwIfCancelled(task.cancel);
                const auto &entry = effectiveEntries[i];
                const QString qDst = clone_internal::quoteIdent(entry.targetTable, DatabaseKind::SQLite);
                try {
                    dstDb->execute(QStringLiteral("DROP TABLE IF EXISTS main.%1").arg(qDst), metaLimits(), task.cancel);
                    existingLower.remove(entry.targetTable.trimmed().toLower());
                } catch (...) {
                }
            }
        }

        if (request.mode != TableCopyMode::DataOnly) {
            for (int i = 0; i < total; ++i) {
                throwIfCancelled(task.cancel);
                const auto &entry = effectiveEntries[i];
                if (task.report) {
                    TaskProgress tp;
                    tp.percentOverride = total > 0 ? int((i * 40) / total) : 0;
                    tp.phase = trText("创建表结构 · %1 (%2/%3)").arg(entry.targetTable).arg(i + 1).arg(total);
                    tp.done = i;
                    tp.total = total;
                    tp.unit = TaskUnit::Tables;
                    task.report(tp);
                }
                const QString dstLower = entry.targetTable.trimmed().toLower();
                if (existingLower.contains(dstLower) &&
                    (request.conflictPolicy == TableCopyConflictPolicy::SkipExisting ||
                     request.conflictPolicy == TableCopyConflictPolicy::TruncateAndOverwrite)) {
                    if (request.conflictPolicy == TableCopyConflictPolicy::SkipExisting) {
                        skippedLower.insert(dstLower);
                        ++report.tablesSkipped;
                    }
                    continue;
                }
                QString ddl = createDdls.value(entry.sourceTable);
                if (ddl.trimmed().isEmpty()) {
                    report.errors.push_back(trText("未能读取表 %1 的建表 DDL").arg(entry.sourceTable));
                    ++report.tablesFailed;
                    if (!request.continueOnError)
                        throw std::runtime_error(report.errors.last().toUtf8().toStdString());
                    continue;
                }
                int strippedHere = 0;
                ddl = stripSqliteExternalForeignKeys(ddl, allowedTargetsLower, stripExternal, renames, &strippedHere);
                report.foreignKeysStripped += strippedHere;
                ddl = rewriteCreateTableHeaderName(ddl, DatabaseKind::SQLite, entry.targetTable,
                                                   request.conflictPolicy == TableCopyConflictPolicy::SkipExisting);
                try {
                    dstDb->execute(ddl, metaLimits(), task.cancel);
                    existingLower.insert(dstLower);
                } catch (const std::exception &e) {
                    const QString msg = QString::fromUtf8(e.what());
                    report.errors.push_back(trText("表 %1 建表失败：%2").arg(entry.targetTable, msg));
                    ++report.tablesFailed;
                    if (!request.continueOnError)
                        throw;
                }
            }
        }

        if (request.mode != TableCopyMode::SchemaOnly) {
            if (!sameFile) {
                dstDb->execute(QStringLiteral("ATTACH DATABASE '%1' AS %2")
                                   .arg(clone_internal::escapeSqlLiteral(srcPath), srcAlias),
                               metaLimits(), task.cancel);
                attached = true;
            }
            const QString srcPrefix = sameFile ? QStringLiteral("main") : srcAlias;
            if (request.conflictPolicy == TableCopyConflictPolicy::TruncateAndOverwrite) {
                for (int i = total - 1; i >= 0; --i) {
                    throwIfCancelled(task.cancel);
                    const auto &entry = effectiveEntries[i];
                    if (entry.schemaOnlyOverride)
                        continue;
                    const QString qDst = clone_internal::quoteIdent(entry.targetTable, DatabaseKind::SQLite);
                    try {
                        dstDb->execute(QStringLiteral("DELETE FROM main.%1").arg(qDst), metaLimits(), task.cancel);
                    } catch (...) {
                    }
                }
            }
            for (int i = 0; i < total; ++i) {
                throwIfCancelled(task.cancel);
                const auto &entry = effectiveEntries[i];
                const QString dstLower = entry.targetTable.trimmed().toLower();
                if (skippedLower.contains(dstLower))
                    continue;
                if (entry.schemaOnlyOverride) {
                    ++report.tablesCopied;
                    continue;
                }
                if (task.report) {
                    TaskProgress tp;
                    tp.percentOverride = 40 + (total > 0 ? int((i * 50) / total) : 0);
                    tp.phase = trText("复制表数据 · %1 (%2/%3)").arg(entry.targetTable).arg(i + 1).arg(total);
                    tp.done = i;
                    tp.total = total;
                    tp.unit = TaskUnit::Tables;
                    tp.secondaryDone = report.totalRowsCopied;
                    tp.secondaryUnit = TaskUnit::Rows;
                    task.report(tp);
                }
                const QString qSrc = clone_internal::quoteIdent(entry.sourceTable, DatabaseKind::SQLite);
                const QString qDst = clone_internal::quoteIdent(entry.targetTable, DatabaseKind::SQLite);
                const QStringList cols = tableColumns.value(entry.sourceTable);
                QString insertSql;
                if (!cols.isEmpty()) {
                    QStringList qCols;
                    for (const QString &c : cols)
                        qCols.push_back(clone_internal::quoteIdent(c, DatabaseKind::SQLite));
                    const QString joined = qCols.join(QStringLiteral(", "));
                    insertSql = QStringLiteral("INSERT INTO main.%1 (%2) SELECT %2 FROM %3.%4")
                                    .arg(qDst, joined, srcPrefix, qSrc);
                } else {
                    insertSql = QStringLiteral("INSERT INTO main.%1 SELECT * FROM %2.%3")
                                    .arg(qDst, srcPrefix, qSrc);
                }
                try {
                    const auto res = dstDb->execute(insertSql, metaLimits(), task.cancel);
                    qint64 copiedRows = res.affectedRows >= 0 ? res.affectedRows : 0;
                    if (copiedRows == 0) {
                        try {
                            const auto cnt = dstDb->execute(QStringLiteral("SELECT COUNT(*) FROM %1.%2").arg(srcPrefix, qSrc), metaLimits(), task.cancel);
                            if (!cnt.rows.isEmpty() && !cnt.rows[0].isEmpty())
                                copiedRows = cnt.rows[0][0].toLongLong();
                        } catch (...) {
                        }
                    }
                    report.totalRowsCopied += copiedRows;
                    ++report.tablesCopied;
                } catch (const std::exception &e) {
                    const QString msg = QString::fromUtf8(e.what());
                    report.errors.push_back(trText("表 %1 数据复制失败：%2").arg(entry.targetTable, msg));
                    ++report.tablesFailed;
                    if (!request.continueOnError)
                        throw;
                }
            }
            detach();
        } else {
            for (const auto &entry : effectiveEntries) {
                if (!skippedLower.contains(entry.targetTable.trimmed().toLower()))
                    ++report.tablesCopied;
            }
        }

        if (request.mode != TableCopyMode::DataOnly) {
            for (const auto &entry : effectiveEntries) {
                throwIfCancelled(task.cancel);
                if (skippedLower.contains(entry.targetTable.trimmed().toLower()))
                    continue;
                const QStringList idxs = tableIndexes.value(entry.sourceTable);
                for (QString idxSql : idxs) {
                    if (!renames.isEmpty())
                        idxSql = rewriteObjectDdlTableRenames(idxSql, DatabaseKind::SQLite, renames);
                    if (entry.sourceTable.compare(entry.targetTable, Qt::CaseInsensitive) != 0) {
                        QRegularExpression idxNameRe(
                            QStringLiteral("^(CREATE\\s+(?:UNIQUE\\s+)?INDEX\\s+(?:IF\\s+NOT\\s+EXISTS\\s+)?)(?:\"([^\"]+)\"|`([^`]+)`|([A-Za-z0-9_]+))"),
                            QRegularExpression::CaseInsensitiveOption);
                        const auto m = idxNameRe.match(idxSql.trimmed());
                        if (m.hasMatch()) {
                            const QString oldName = !m.captured(2).isEmpty() ? m.captured(2)
                                                  : (!m.captured(3).isEmpty() ? m.captured(3) : m.captured(4));
                            const QString newName = entry.targetTable + QStringLiteral("_") + oldName;
                            idxSql = idxSql.trimmed();
                            idxSql.replace(m.capturedStart(0), m.capturedLength(0),
                                           m.captured(1) + clone_internal::quoteIdent(newName, DatabaseKind::SQLite));
                        }
                    }
                    try {
                        dstDb->execute(idxSql, metaLimits(), task.cancel);
                    } catch (const std::exception &e) {
                        report.warnings.push_back(QString::fromUtf8(e.what()));
                    }
                }
                if (request.includeTriggers) {
                    const QStringList tgs = tableTriggers.value(entry.sourceTable);
                    for (QString tgSql : tgs) {
                        if (!renames.isEmpty())
                            tgSql = rewriteObjectDdlTableRenames(tgSql, DatabaseKind::SQLite, renames);
                        try {
                            dstDb->executeDefinition(tgSql, metaLimits(), task.cancel);
                        } catch (const std::exception &e) {
                            report.warnings.push_back(QString::fromUtf8(e.what()));
                        }
                    }
                }
            }
        }
    } catch (const std::exception &e) {
        detach();
        const QString msg = QString::fromUtf8(e.what());
        if (msg == QLatin1String("__QUESAIL_TABLE_COPY_CANCELLED__") || isCancelled(task.cancel)) {
            report.cancelled = true;
        } else if (report.errors.isEmpty()) {
            report.errors.push_back(msg);
        }
    }

    try {
        dstDb->execute(QStringLiteral("PRAGMA foreign_keys = ON"), metaLimits(), cancellation());
    } catch (...) {
    }

    report.elapsedMs = timer.elapsed();
    if (report.cancelled) {
        report.succeeded = false;
        report.summary = trText("已取消表复制（已完成 %1 张表）").arg(report.tablesCopied);
    } else if (report.tablesFailed == 0) {
        report.succeeded = true;
        report.summary = trText("已完成 %1 张表复制，共 %2 行").arg(report.tablesCopied).arg(report.totalRowsCopied);
    } else if (report.tablesCopied > 0) {
        report.partial = true;
        report.summary = trText("部分完成：成功 %1 张，跳过 %2 张，失败 %3 张")
                             .arg(report.tablesCopied)
                             .arg(report.tablesSkipped)
                             .arg(report.tablesFailed);
    } else {
        report.summary = report.errors.isEmpty() ? trText("表复制失败") : report.errors.first();
    }
    if (task.report && !report.cancelled) {
        TaskProgress tp;
        tp.percentOverride = 100;
        tp.phase = report.summary;
        tp.done = report.tablesCopied;
        tp.total = total;
        tp.unit = TaskUnit::Tables;
        tp.secondaryDone = report.totalRowsCopied;
        tp.secondaryUnit = TaskUnit::Rows;
        task.report(tp);
    }
    return report;
}

} // namespace

bool canUseTableDragCopySource(DatabaseKind kind) {
    if (kind == DatabaseKind::Unknown || isCommandDatabase(kind) ||
        isMongoFamily(kind) || isRedisFamily(kind) || isGraphDatabase(kind))
        return false;
    return isSqlTabularNavigationDriver(kind) || supportsTableAction(kind, TableAction::CopyData);
}

bool canUseTableDragCopyTarget(DatabaseKind kind) {
    return canUseTableDragCopySource(kind);
}

QString suggestCopiedTableName(const QString &sourceName, const QSet<QString> &existingLower) {
    const QString base = sourceName.trimmed();
    if (base.isEmpty())
        return QStringLiteral("table_copy");
    QString candidate = base + QStringLiteral("_copy");
    if (!existingLower.contains(candidate.toLower()))
        return candidate;
    for (int i = 2; i < 10000; ++i) {
        candidate = QStringLiteral("%1_copy_%2").arg(base).arg(i);
        if (!existingLower.contains(candidate.toLower()))
            return candidate;
    }
    return QStringLiteral("%1_copy_x").arg(base);
}

QString stripSqliteExternalForeignKeys(const QString &createTableSql,
                                       const QSet<QString> &allowedTargetsLower,
                                       bool stripExternal,
                                       const QHash<QString, QString> &tableRenames,
                                       int *strippedCountOut) {
    if (strippedCountOut)
        *strippedCountOut = 0;
    if (createTableSql.trimmed().isEmpty())
        return createTableSql;

    QHash<QString, QString> renamesLower;
    for (auto it = tableRenames.cbegin(); it != tableRenames.cend(); ++it) {
        const QString s = clone_internal::stripIdentifierQuotes(it.key()).trimmed().toLower();
        const QString d = clone_internal::stripIdentifierQuotes(it.value()).trimmed();
        if (!s.isEmpty() && !d.isEmpty())
            renamesLower.insert(s, d);
    }

    const std::string utf8 = createTableSql.toUtf8().toStdString();
    const auto lexed = sql::lex(utf8, sql::Dialect::SQLite);
    struct SigTok {
        sql::TokenKind kind;
        std::size_t begin;
        std::size_t end;
    };
    std::vector<SigTok> sig;
    for (const auto &tok : lexed.tokens) {
        if (tok.kind == sql::TokenKind::Comment)
            continue;
        sig.push_back({tok.kind, tok.begin, tok.end});
    }

    int openIdx = -1;
    int closeIdx = -1;
    int depth = 0;
    for (int i = 0; i < int(sig.size()); ++i) {
        if (sig[i].kind != sql::TokenKind::Symbol)
            continue;
        const QString s = QString::fromUtf8(utf8.data() + sig[i].begin, int(sig[i].end - sig[i].begin));
        if (s == QLatin1String("(")) {
            if (depth == 0)
                openIdx = i;
            ++depth;
        } else if (s == QLatin1String(")")) {
            --depth;
            if (depth == 0 && openIdx >= 0) {
                closeIdx = i;
                break;
            }
        }
    }
    if (openIdx < 0 || closeIdx <= openIdx)
        return createTableSql;

    const std::size_t bodyBegin = sig[openIdx].end;
    const std::size_t bodyEnd = sig[closeIdx].begin;
    struct Span {
        std::size_t begin;
        std::size_t end;
    };
    std::vector<Span> items;
    std::size_t itemStart = bodyBegin;
    depth = 0;
    for (int i = openIdx + 1; i < closeIdx; ++i) {
        if (sig[i].kind != sql::TokenKind::Symbol)
            continue;
        const QString s = QString::fromUtf8(utf8.data() + sig[i].begin, int(sig[i].end - sig[i].begin));
        if (s == QLatin1String("("))
            ++depth;
        else if (s == QLatin1String(")"))
            --depth;
        else if (s == QLatin1String(",") && depth == 0) {
            items.push_back({itemStart, sig[i].begin});
            itemStart = sig[i].end;
        }
    }
    items.push_back({itemStart, bodyEnd});

    QStringList kept;
    int stripped = 0;
    for (const auto &sp : items) {
        QString raw = QString::fromUtf8(utf8.data() + sp.begin, int(sp.end - sp.begin)).trimmed();
        if (raw.isEmpty())
            continue;
        if (isTopLevelTableForeignKeyClause(raw, sql::Dialect::SQLite)) {
            const QString refTable = clone_internal::extractForeignKeyReferencedTable(raw, DatabaseKind::SQLite);
            if (stripExternal && !refTable.isEmpty() && !allowedTargetsLower.contains(refTable)) {
                ++stripped;
                continue;
            }
            if (!renamesLower.isEmpty())
                raw = rewriteObjectDdlTableRenames(raw, DatabaseKind::SQLite, tableRenames);
            kept.push_back(raw);
        } else {
            kept.push_back(stripInlineColumnReferencesClause(raw, allowedTargetsLower, stripExternal, renamesLower, &stripped));
        }
    }
    if (strippedCountOut)
        *strippedCountOut = stripped;

    const std::string prefix = utf8.substr(0, bodyBegin);
    const std::string suffix = utf8.substr(bodyEnd);
    return QString::fromUtf8(prefix.data(), int(prefix.size())) +
           QLatin1Char('\n') + QStringLiteral("  ") + kept.join(QStringLiteral(",\n  ")) +
           QLatin1Char('\n') + QString::fromUtf8(suffix.data(), int(suffix.size()));
}

TableCopyDependencyReport analyzeTableCopyDependenciesFromDefinitions(
    const QHash<QString, TableDefinition> &definitionsByTableLower,
    const QStringList &selectedTables,
    const QStringList &targetExistingTables,
    bool sameScope,
    DatabaseKind sourceKind,
    DatabaseKind targetKind,
    const QHash<QString, qint64> &estimatedRowsByLower) {
    TableCopyDependencyReport report;
    report.sameEngineFamily = areSameCloneEngineFamily(sourceKind, targetKind);
    report.sameScope = sameScope;
    report.targetExistingTables = targetExistingTables;
    report.strategyLabel = report.sameEngineFamily
        ? trText("同引擎快速复制")
        : trText("异构方言转换");
    report.strategyDetail = report.sameEngineFamily
        ? trText("源与目标属于同一数据库引擎族，直接复用原生 DDL 与批量数据通道。")
        : trText("源与目标属于不同数据库引擎族，将通过跨库迁移引擎完成方言转换与数据类型映射。");

    QStringList uniqueSelected;
    QSet<QString> selectedLower;
    for (const QString &t : selectedTables) {
        const QString clean = t.trimmed();
        if (clean.isEmpty())
            continue;
        const QString l = clean.toLower();
        if (!selectedLower.contains(l)) {
            selectedLower.insert(l);
            uniqueSelected.push_back(clean);
        }
    }
    if (uniqueSelected.isEmpty()) {
        report.error = trText("未选择任何可复制的数据表。");
        return report;
    }

    QSet<QString> targetExistingLower;
    for (const QString &t : targetExistingTables) {
        const QString l = t.trimmed().toLower();
        if (!l.isEmpty())
            targetExistingLower.insert(l);
    }

    // BFS transitive FK closure starting from selected tables.
    QQueue<QPair<QString, int>> queue;
    QSet<QString> visitedLower;
    QHash<QString, QSet<QString>> depsLower;
    QHash<QString, QSet<QString>> missingRefsByChildLower;
    QHash<QString, TableCopyMissingParent> missingMap;
    QVector<TableDefinition> cycleCheckDefs;
    QSet<QString> cycleDefLower;

    for (const QString &sel : uniqueSelected) {
        const QString l = sel.toLower();
        visitedLower.insert(l);
        queue.enqueue({sel, 0});
    }

    while (!queue.isEmpty()) {
        const auto cur = queue.dequeue();
        const QString curName = cur.first;
        const int curDepth = cur.second;
        const QString curLower = curName.toLower();
        if (!definitionsByTableLower.contains(curLower))
            continue;
        const TableDefinition &def = definitionsByTableLower.value(curLower);
        if (!cycleDefLower.contains(curLower)) {
            cycleDefLower.insert(curLower);
            cycleCheckDefs.push_back(def);
        }
        for (const auto &obj : def.objects) {
            if (obj.kind != TableObjectKind::ForeignKey)
                continue;
            const QString parentName = clone_internal::stripIdentifierQuotes(obj.referenceTable).trimmed();
            if (parentName.isEmpty())
                continue;
            const QString parentLower = parentName.toLower();
            const bool isSelf = (parentLower == curLower);
            const bool inSel = selectedLower.contains(parentLower);
            const bool inTarget = !sameScope ? targetExistingLower.contains(parentLower)
                                             : targetExistingLower.contains(parentLower);

            if (curDepth == 0) {
                TableCopyForeignKeyEdge edge;
                edge.constraintName = obj.name;
                edge.childTable = curName;
                edge.parentSchema = obj.referenceSchema;
                edge.parentTable = parentName;
                edge.childColumns = obj.columns;
                edge.parentColumns = obj.referenceColumns;
                edge.isSelfReference = isSelf;
                edge.parentInSelection = inSel;
                edge.parentExistsInTarget = inTarget;
                report.foreignKeys.push_back(edge);
            }

            if (!isSelf)
                depsLower[curLower].insert(parentLower);

            if (!isSelf && !inSel && !inTarget) {
                if (curDepth == 0)
                    missingRefsByChildLower[curLower].insert(parentName);
                auto it = missingMap.find(parentLower);
                if (it == missingMap.end()) {
                    TableCopyMissingParent mp;
                    mp.schema = obj.referenceSchema;
                    mp.tableName = parentName;
                    mp.referencedByTables.push_back(curName);
                    mp.depth = qMax(1, curDepth + 1);
                    if (estimatedRowsByLower.contains(parentLower))
                        mp.estimatedRows = estimatedRowsByLower.value(parentLower);
                    missingMap.insert(parentLower, mp);
                } else {
                    if (!it->referencedByTables.contains(curName, Qt::CaseInsensitive))
                        it->referencedByTables.push_back(curName);
                    it->depth = qMin(it->depth, qMax(1, curDepth + 1));
                }
                if (!visitedLower.contains(parentLower) && curDepth < 16) {
                    visitedLower.insert(parentLower);
                    queue.enqueue({parentName, curDepth + 1});
                }
            }
        }
    }

    // Topological order for selected tables.
    report.topologicalOrder = orderTablesTopologically(uniqueSelected, depsLower);

    // Build table entries in topological order.
    QSet<QString> occupiedLower = targetExistingLower;
    for (const QString &tableName : report.topologicalOrder) {
        const QString l = tableName.toLower();
        TableCopyTableEntry entry;
        entry.sourceTable = tableName;
        entry.targetExists = targetExistingLower.contains(l);
        if (sameScope && entry.targetExists)
            entry.targetTable = suggestCopiedTableName(tableName, occupiedLower);
        else
            entry.targetTable = tableName;
        occupiedLower.insert(entry.targetTable.toLower());
        if (estimatedRowsByLower.contains(l))
            entry.estimatedRows = estimatedRowsByLower.value(l);
        const QSet<QString> parents = depsLower.value(l);
        for (const QString &p : parents) {
            if (selectedLower.contains(p))
                entry.dependsOnTables.push_back(p);
        }
        entry.dependsOnTables.sort(Qt::CaseInsensitive);
        const QSet<QString> miss = missingRefsByChildLower.value(l);
        for (const QString &m : miss)
            entry.missingExternalParents.push_back(m);
        entry.missingExternalParents.sort(Qt::CaseInsensitive);
        report.entries.push_back(entry);
    }

    // Order missing external parents topologically (ancestors before direct parents).
    QStringList missingNames;
    for (auto it = missingMap.cbegin(); it != missingMap.cend(); ++it)
        missingNames.push_back(it->tableName);
    const QStringList orderedMissing = orderTablesTopologically(missingNames, depsLower);
    for (const QString &name : orderedMissing)
        report.missingExternalParents.push_back(missingMap.value(name.toLower()));

    // Detect circular FK cycles across visited definitions.
    const auto cycles = detectCircularForeignKeys(cycleCheckDefs);
    for (const auto &cycle : cycles) {
        if (!cycle.tables.isEmpty())
            report.circularForeignKeyCycles.push_back(cycle.tables);
    }
    if (!report.circularForeignKeyCycles.isEmpty()) {
        report.warnings.push_back(trText("检测到 %1 组循环外键依赖，执行时将自动延后挂载外键约束。")
                                      .arg(int(report.circularForeignKeyCycles.size())));
    }
    if (!report.missingExternalParents.isEmpty()) {
        report.warnings.push_back(trText("检测到 %1 张未选中的外部关联父表在目标库中不存在，默认剥离对应外键，可按需勾选级联带入。")
                                      .arg(int(report.missingExternalParents.size())));
    }
    report.valid = true;
    return report;
}

TableCopyDependencyReport analyzeTableCopyDependencies(
    const ConnectionProfile &source,
    const QString &sourceDatabase,
    const QString &sourceSchema,
    const QStringList &sourceTables,
    const ConnectionProfile &target,
    const QString &targetDatabase,
    const QString &targetSchema,
    const Cancellation &cancel) {
    TableCopyDependencyReport empty;
    const QString srcScope = effectiveScopeName(source, sourceDatabase, sourceSchema);
    const QString dstScope = effectiveScopeName(target, targetDatabase, targetSchema);
    const bool sameScope = (source.id == target.id && !source.id.isEmpty()) &&
                           (srcScope.compare(dstScope, Qt::CaseInsensitive) == 0) &&
                           (sourceDatabase.trimmed().compare(targetDatabase.trimmed(), Qt::CaseInsensitive) == 0) &&
                           (sourceSchema.trimmed().compare(targetSchema.trimmed(), Qt::CaseInsensitive) == 0);

    QHash<QString, TableDefinition> defs;
    QHash<QString, qint64> rowEstimates;
    QStringList targetExisting;

    try {
        const auto srcProf = scopedProfileForTableCopy(source, sourceDatabase, sourceSchema);
        auto srcDb = connectDatabase(srcProf);
        QQueue<QPair<QString, int>> pending;
        QSet<QString> seen;
        for (const QString &t : sourceTables) {
            const QString clean = t.trimmed();
            if (!clean.isEmpty() && !seen.contains(clean.toLower())) {
                seen.insert(clean.toLower());
                pending.enqueue({clean, 0});
            }
        }
        while (!pending.isEmpty()) {
            throwIfCancelled(cancel);
            const auto cur = pending.dequeue();
            try {
                const auto node = tableNodeFor(sourceDatabase, sourceSchema, cur.first);
                TableDefinition def = readTableDefinition(*srcDb, srcProf, node, cancel, true);
                defs.insert(cur.first.toLower(), def);
                if (cur.second < 8) {
                    for (const auto &obj : def.objects) {
                        if (obj.kind != TableObjectKind::ForeignKey)
                            continue;
                        const QString parent = clone_internal::stripIdentifierQuotes(obj.referenceTable).trimmed();
                        if (!parent.isEmpty() && !seen.contains(parent.toLower())) {
                            seen.insert(parent.toLower());
                            pending.enqueue({parent, cur.second + 1});
                        }
                    }
                }
            } catch (...) {
                // Keep going if a single referenced parent table is inaccessible.
            }
        }
    } catch (const std::exception &e) {
        const QString msg = QString::fromUtf8(e.what());
        if (msg == QLatin1String("__QUESAIL_TABLE_COPY_CANCELLED__") || isCancelled(cancel)) {
            empty.error = trText("已取消依赖分析。");
            return empty;
        }
        empty.error = trText("读取源表结构失败：%1").arg(msg);
        return empty;
    }

    try {
        const auto dstProf = scopedProfileForTableCopy(target, targetDatabase, targetSchema);
        auto dstDb = connectDatabase(dstProf);
        targetExisting = listTargetExistingTablesInternal(*dstDb, target, targetDatabase, targetSchema, cancel);
    } catch (const std::exception &e) {
        empty.warnings.push_back(trText("未能读取目标库现有表清单：%1").arg(QString::fromUtf8(e.what())));
    }

    return analyzeTableCopyDependenciesFromDefinitions(
        defs, sourceTables, targetExisting, sameScope, source.driver, target.driver, rowEstimates);
}

TableCopyReport executeTableCopy(const TableCopyRequest &request, const TaskContext &rawTask) {
    TaskContext task = rawTask;
    if (!task.cancel)
        task.cancel = cancellation();
    TableCopyReport report;
    QElapsedTimer totalTimer;
    totalTimer.start();

    QVector<TableCopyTableEntry> effective;
    for (const auto &entry : request.tables) {
        if (!entry.include || entry.sourceTable.trimmed().isEmpty())
            continue;
        TableCopyTableEntry copy = entry;
        if (copy.targetTable.trimmed().isEmpty())
            copy.targetTable = copy.sourceTable;
        effective.push_back(copy);
    }
    if (effective.isEmpty()) {
        report.errors.push_back(trText("未勾选任何需要复制的数据表。"));
        report.summary = report.errors.first();
        return report;
    }

    // Refresh target existing table list to handle AutoRename/Skip accurately.
    QStringList targetExisting;
    try {
        const auto dstProf = scopedProfileForTableCopy(request.target, request.targetDatabase, request.targetSchema);
        auto dstDb = connectDatabase(dstProf);
        targetExisting = listTargetExistingTablesInternal(*dstDb, request.target, request.targetDatabase, request.targetSchema, task.cancel);
    } catch (...) {
    }
    const QString srcScope = effectiveScopeName(request.source, request.sourceDatabase, request.sourceSchema);
    const QString dstScope = effectiveScopeName(request.target, request.targetDatabase, request.targetSchema);
    const bool sameScope = (request.source.id == request.target.id && !request.source.id.isEmpty()) &&
                           (srcScope.compare(dstScope, Qt::CaseInsensitive) == 0);
    computeTargetRenamesForEntries(effective, targetExisting, request.conflictPolicy, sameScope);

    // SQLite direct table copy path (supports same-file & cross-file, external FK stripping, schema-only cascade parents).
    if (isSqliteLike(request.source.driver) && isSqliteLike(request.target.driver)) {
        return executeSqliteTableCopy(request, effective, targetExisting, task);
    }

    // Build allowed FK targets set (copied targets + existing target tables not being dropped).
    QSet<QString> allowedTargetsLower;
    for (const QString &ex : targetExisting)
        allowedTargetsLower.insert(ex.trimmed().toLower());
    for (const auto &entry : effective)
        allowedTargetsLower.insert(entry.targetTable.trimmed().toLower());

    // Homogeneous path: reuse executeDatabaseClone with preserveTargetScopeOnDrop=true.
    if (areSameCloneEngineFamily(request.source.driver, request.target.driver)) {
        report.usedHomogeneousClone = true;
        DatabaseCloneRequest cloneReq;
        cloneReq.source = request.source;
        cloneReq.target = request.target;
        cloneReq.sourceDatabase = request.sourceDatabase;
        cloneReq.sourceSchema = request.sourceSchema;
        cloneReq.targetDatabase = request.targetDatabase;
        cloneReq.targetSchema = request.targetSchema;
        cloneReq.isSchemaScope = usesSchemaScope(request.source, request.sourceDatabase, request.sourceSchema) ||
                                 usesSchemaScope(request.target, request.targetDatabase, request.targetSchema);
        if (request.mode == TableCopyMode::SchemaOnly)
            cloneReq.mode = DatabaseCloneMode::SchemaOnly;
        else if (request.mode == TableCopyMode::DataOnly)
            cloneReq.mode = DatabaseCloneMode::DataOnly;
        else
            cloneReq.mode = DatabaseCloneMode::SchemaAndData;

        if (request.conflictPolicy == TableCopyConflictPolicy::DropAndRecreate)
            cloneReq.conflictPolicy = DatabaseCloneConflictPolicy::DropAndRecreate;
        else
            cloneReq.conflictPolicy = DatabaseCloneConflictPolicy::Merge;

        cloneReq.scope.includeTables = true;
        cloneReq.scope.includeViews = false;
        cloneReq.scope.includeRoutines = false;
        cloneReq.scope.includeTriggers = request.includeTriggers;
        cloneReq.scope.includeEvents = false;
        cloneReq.scope.includeSequences = false;
        cloneReq.scope.includeTypes = false;
        for (const auto &entry : effective) {
            cloneReq.scope.tableFilter.push_back(entry.sourceTable);
            if (entry.sourceTable.compare(entry.targetTable, Qt::CaseInsensitive) != 0)
                cloneReq.scope.tableRenames.insert(entry.sourceTable, entry.targetTable);
        }

        cloneReq.options.preserveTargetScopeOnDrop = true;
        cloneReq.options.stripExternalForeignKeys = (request.externalFkPolicy == TableCopyExternalFkPolicy::StripExternalForeignKeys);
        cloneReq.options.allowedForeignKeyTargets = allowedTargetsLower;
        cloneReq.options.truncateTargetBeforeDataCopy = (request.conflictPolicy == TableCopyConflictPolicy::TruncateAndOverwrite);
        cloneReq.options.continueOnError = request.continueOnError;
        cloneReq.options.batchSize = qBound(100, request.batchSize, 10000);
        cloneReq.options.concurrency = qBound(1, request.concurrency, 4);

        const bool hasMixedSchemaOnly = (request.mode == TableCopyMode::SchemaAndData) &&
            std::any_of(effective.cbegin(), effective.cend(), [](const auto &e) { return e.schemaOnlyOverride; });

        DatabaseCloneReport cloneRep;
        if (hasMixedSchemaOnly) {
            DatabaseCloneRequest schemaReq = cloneReq;
            schemaReq.mode = DatabaseCloneMode::SchemaOnly;
            cloneRep = executeDatabaseClone(schemaReq, task);
            if (!cloneRep.cancelled && (cloneRep.succeeded || cloneRep.partial)) {
                DatabaseCloneRequest dataReq = cloneReq;
                dataReq.mode = DatabaseCloneMode::DataOnly;
                dataReq.scope.tableFilter.clear();
                for (const auto &entry : effective) {
                    if (!entry.schemaOnlyOverride)
                        dataReq.scope.tableFilter.push_back(entry.sourceTable);
                }
                if (!dataReq.scope.tableFilter.isEmpty()) {
                    const auto dataRep = executeDatabaseClone(dataReq, task);
                    cloneRep.totalRowsCopied += dataRep.totalRowsCopied;
                    cloneRep.items.append(dataRep.items);
                    cloneRep.objectsFailed += dataRep.objectsFailed;
                    cloneRep.objectsWarned += dataRep.objectsWarned;
                    cloneRep.cancelled = dataRep.cancelled;
                    cloneRep.succeeded = dataRep.succeeded && cloneRep.succeeded;
                    cloneRep.partial = cloneRep.partial || dataRep.partial;
                }
            }
        } else {
            cloneRep = executeDatabaseClone(cloneReq, task);
        }

        report.succeeded = cloneRep.succeeded;
        report.partial = cloneRep.partial;
        report.cancelled = cloneRep.cancelled;
        report.totalRowsCopied = cloneRep.totalRowsCopied;
        report.elapsedMs = totalTimer.elapsed();
        for (const auto &it : cloneRep.items) {
            if (it.kind == DatabaseCloneObjectKind::Table) {
                if (it.status == DatabaseCloneItemStatus::Succeeded)
                    ++report.tablesCopied;
                else if (it.status == DatabaseCloneItemStatus::Skipped)
                    ++report.tablesSkipped;
                else if (it.status == DatabaseCloneItemStatus::Failed) {
                    ++report.tablesFailed;
                    if (!it.message.isEmpty())
                        report.errors.push_back(it.message);
                }
            } else if (it.kind == DatabaseCloneObjectKind::ForeignKey) {
                if (it.status == DatabaseCloneItemStatus::Succeeded)
                    ++report.foreignKeysApplied;
                else if (it.status == DatabaseCloneItemStatus::Skipped)
                    ++report.foreignKeysStripped;
            }
            if (it.status == DatabaseCloneItemStatus::Warning && !it.message.isEmpty())
                report.warnings.push_back(it.message);
        }
        report.summary = cloneRep.summary;
        return report;
    }

    // Heterogeneous path: reuse planMigrationTask + runMigrationTask.
    report.usedHomogeneousClone = false;
    const QString srcSchemaArg = srcScope;
    const QString dstSchemaArg = dstScope;
    ObjectConflictPolicy objConflict = ObjectConflictPolicy::Skip;
    if (request.conflictPolicy == TableCopyConflictPolicy::DropAndRecreate)
        objConflict = ObjectConflictPolicy::Overwrite;
    else if (request.conflictPolicy == TableCopyConflictPolicy::AutoRename)
        objConflict = ObjectConflictPolicy::Rename;
    const DataConflictPolicy dataConflict = (request.conflictPolicy == TableCopyConflictPolicy::TruncateAndOverwrite)
        ? DataConflictPolicy::TruncateAndInsert
        : DataConflictPolicy::Append;

    auto plan = planMigrationTask(request.source, QStringList{srcSchemaArg},
                                  request.target, dstSchemaArg,
                                  ObjectSelectionMode::Custom,
                                  objConflict, dataConflict, task.cancel);
    if (plan.cancelled || isCancelled(task.cancel)) {
        report.cancelled = true;
        report.summary = trText("已取消表复制");
        return report;
    }

    QHash<QString, TableCopyTableEntry> entryByLower;
    QHash<QString, QString> renames;
    for (const auto &entry : effective) {
        entryByLower.insert(entry.sourceTable.toLower(), entry);
        if (entry.sourceTable.compare(entry.targetTable, Qt::CaseInsensitive) != 0)
            renames.insert(entry.sourceTable, entry.targetTable);
    }
    const bool stripExt = (request.externalFkPolicy == TableCopyExternalFkPolicy::StripExternalForeignKeys);
    for (auto &obj : plan.objects) {
        if (obj.kind != MigrationObjectKind::Table) {
            obj.selected = false;
            continue;
        }
        const auto it = entryByLower.constFind(obj.name.toLower());
        if (it == entryByLower.cend()) {
            obj.selected = false;
            continue;
        }
        obj.selected = true;
        obj.targetName = it->targetTable;
        obj.migrateData = (request.mode != TableCopyMode::SchemaOnly && !it->schemaOnlyOverride);
        if (stripExt) {
            QStringList keptFks;
            for (const QString &fkSql : obj.splitDdl.foreignKeySqls) {
                const QString refTbl = clone_internal::extractForeignKeyReferencedTable(fkSql, request.target.driver);
                if (!refTbl.isEmpty() && !allowedTargetsLower.contains(refTbl)) {
                    ++report.foreignKeysStripped;
                    continue;
                }
                keptFks.push_back(renames.isEmpty() ? fkSql : rewriteObjectDdlTableRenames(fkSql, request.target.driver, renames));
            }
            obj.splitDdl.foreignKeySqls = keptFks;
            for (auto &sub : obj.subObjects) {
                if (sub.kind != MigrationObjectKind::ForeignKey)
                    continue;
                const QString refTbl = clone_internal::extractForeignKeyReferencedTable(sub.activeTargetDdl(), request.target.driver);
                if (!refTbl.isEmpty() && !allowedTargetsLower.contains(refTbl)) {
                    sub.selected = false;
                    ++report.foreignKeysStripped;
                } else if (!renames.isEmpty()) {
                    sub.convertedDdl = rewriteObjectDdlTableRenames(sub.convertedDdl, request.target.driver, renames);
                }
            }
        }
    }

    MigrationExecutionOptions opts;
    opts.batchSize = qBound(100, request.batchSize, 10000);
    opts.workerThreads = qBound(1, request.concurrency, 4);
    opts.continueOnError = request.continueOnError;
    opts.splitTableConstraints = true;
    opts.autoCreateTargetSchema = false;

    const auto migRep = runMigrationTask(
        request.source, request.target, plan, opts, nullptr, task.cancel, {},
        [&](const MigrationProgressUpdate &upd) {
            if (!task.report)
                return;
            TaskProgress tp;
            tp.percentOverride = upd.overallWeightedPercent;
            tp.phase = upd.currentStep;
            tp.done = upd.completedTables;
            tp.total = upd.totalTables;
            tp.unit = TaskUnit::Tables;
            tp.secondaryDone = upd.migratedRows;
            tp.secondaryUnit = TaskUnit::Rows;
            task.report(tp);
        });

    report.cancelled = migRep.cancelled;
    report.totalRowsCopied = migRep.totalMigratedRows;
    report.elapsedMs = totalTimer.elapsed();
    for (const auto &obj : migRep.objects) {
        if (obj.kind != MigrationObjectKind::Table)
            continue;
        if (obj.status == QLatin1String("success") || obj.status == QLatin1String("warning"))
            ++report.tablesCopied;
        else if (obj.status == QLatin1String("skipped"))
            ++report.tablesSkipped;
        else if (obj.status == QLatin1String("failed")) {
            ++report.tablesFailed;
            if (!obj.errorSummary.isEmpty())
                report.errors.push_back(obj.errorSummary);
        }
    }
    report.succeeded = !report.cancelled && report.tablesFailed == 0;
    report.partial = !report.cancelled && report.tablesFailed > 0 && report.tablesCopied > 0;
    if (report.cancelled)
        report.summary = trText("已取消跨库表复制");
    else if (report.succeeded)
        report.summary = trText("已完成 %1 张表跨库复制，共 %2 行").arg(report.tablesCopied).arg(report.totalRowsCopied);
    else if (report.partial)
        report.summary = trText("部分完成：成功 %1 张，跳过 %2 张，失败 %3 张")
                             .arg(report.tablesCopied)
                             .arg(report.tablesSkipped)
                             .arg(report.tablesFailed);
    else
        report.summary = report.errors.isEmpty() ? trText("跨库表复制失败") : report.errors.first();
    return report;
}

QString tableCopyModeLabel(TableCopyMode mode) {
    switch (mode) {
    case TableCopyMode::SchemaAndData: return trText("结构和数据");
    case TableCopyMode::SchemaOnly: return trText("仅结构");
    case TableCopyMode::DataOnly: return trText("仅数据");
    }
    return trText("结构和数据");
}

QString tableCopyConflictPolicyLabel(TableCopyConflictPolicy policy) {
    switch (policy) {
    case TableCopyConflictPolicy::AutoRename: return trText("自动重命名");
    case TableCopyConflictPolicy::SkipExisting: return trText("跳过已存在");
    case TableCopyConflictPolicy::DropAndRecreate: return trText("覆盖重建");
    case TableCopyConflictPolicy::TruncateAndOverwrite: return trText("清空并覆写数据");
    }
    return trText("跳过已存在");
}

QString tableCopyExternalFkPolicyLabel(TableCopyExternalFkPolicy policy) {
    switch (policy) {
    case TableCopyExternalFkPolicy::StripExternalForeignKeys:
        return trText("剥离外部外键（默认）");
    case TableCopyExternalFkPolicy::IncludeMissingParentsSchemaAndData:
        return trText("级联带入父表（结构和数据）");
    case TableCopyExternalFkPolicy::IncludeMissingParentsSchemaOnly:
        return trText("级联带入父表（仅结构）");
    case TableCopyExternalFkPolicy::KeepExternalForeignKeys:
        return trText("保留原外键定义");
    }
    return trText("剥离外部外键（默认）");
}

} // namespace quesail
