// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "database_clone_internal.hpp"

#include "quesail/catalog.hpp"
#include "quesail/i18n.hpp"
#include "quesail/namespace_design.hpp"
#include "quesail/sql.hpp"

#include <QElapsedTimer>
#include <QFileInfo>
#include <QHash>
#include <QQueue>
#include <QRegularExpression>
#include <QSet>
#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace quesail {

QString DatabaseCloneObjectReport::objectKey() const {
    return QStringLiteral("%1:%2").arg(int(kind)).arg(name);
}

namespace clone_internal {

CloneFamily classifyCloneFamily(DatabaseKind kind) {
    if (isMySqlFamily(kind) || kind == DatabaseKind::SingleStore || kind == DatabaseKind::GBase8a)
        return CloneFamily::MySql;
    if (isAnalyticalMySql(kind))
        return CloneFamily::AnalyticalMySql;
    if (usesPostgresCompatibleSql(kind) || isDistributedPostgres(kind) ||
        usesPostgresCatalogDdl(kind) || kind == DatabaseKind::Doltgres ||
        kind == DatabaseKind::Hologres || kind == DatabaseKind::Redshift ||
        kind == DatabaseKind::KwDb || kind == DatabaseKind::SpannerPostgres ||
        isStreamingSql(kind))
        return CloneFamily::Postgres;
    if (kind == DatabaseKind::SQLite)
        return CloneFamily::SQLite;
    if (usesRemoteSqliteDialect(kind))
        return CloneFamily::RemoteSqlite;
    if (kind == DatabaseKind::DuckDb)
        return CloneFamily::DuckDb;
    if (kind == DatabaseKind::Access)
        return CloneFamily::AccessFile;
    if (isCqlFamily(kind))
        return CloneFamily::Cql;
    if (usesOracleSql(kind) || kind == DatabaseKind::YashanDb)
        return CloneFamily::Oracle;
    if (kind == DatabaseKind::Dameng)
        return CloneFamily::Dameng;
    if (kind == DatabaseKind::SQLServer)
        return CloneFamily::SqlServer;
    if (kind == DatabaseKind::ClickHouse)
        return CloneFamily::ClickHouse;
    if (kind == DatabaseKind::Db2)
        return CloneFamily::Db2;
    if (kind == DatabaseKind::Firebird)
        return CloneFamily::Firebird;
    if (kind == DatabaseKind::SapHana)
        return CloneFamily::SapHana;
    if (isH2Family(kind) || kind == DatabaseKind::HsqlDb || kind == DatabaseKind::Derby)
        return CloneFamily::H2Family;
    static constexpr DatabaseKind kAnsiSqlKinds[] = {
        DatabaseKind::Informix, DatabaseKind::GBase8s, DatabaseKind::Teradata,
        DatabaseKind::Oscar, DatabaseKind::SunDb, DatabaseKind::XuguDb,
        DatabaseKind::Snowflake, DatabaseKind::Databend, DatabaseKind::Vertica,
        DatabaseKind::Exasol, DatabaseKind::Trino, DatabaseKind::PrestoSql,
        DatabaseKind::Hive, DatabaseKind::SparkSql, DatabaseKind::Impala,
        DatabaseKind::Kyuubi, DatabaseKind::Dremio, DatabaseKind::BigQuery,
        DatabaseKind::DatabricksSql, DatabaseKind::Ignite2, DatabaseKind::Ignite3,
        DatabaseKind::Iris, DatabaseKind::Cache, DatabaseKind::Spanner,
        DatabaseKind::Phoenix, DatabaseKind::Inceptor, DatabaseKind::ArgoDb,
        DatabaseKind::CustomJdbc, DatabaseKind::JdbcX,
    };
    for (const auto k : kAnsiSqlKinds) {
        if (k == kind)
            return CloneFamily::AnsiSql;
    }
    return CloneFamily::Other;
}

sql::Dialect lexicalDialectFor(DatabaseKind kind) {
    const CloneFamily family = classifyCloneFamily(kind);
    static constexpr struct { CloneFamily family; sql::Dialect dialect; } kFamilyDialects[] = {
        {CloneFamily::MySql, sql::Dialect::MySQL},
        {CloneFamily::AnalyticalMySql, sql::Dialect::MySQL},
        {CloneFamily::Postgres, sql::Dialect::PostgreSQL},
        {CloneFamily::DuckDb, sql::Dialect::PostgreSQL},
        {CloneFamily::SQLite, sql::Dialect::SQLite},
        {CloneFamily::RemoteSqlite, sql::Dialect::SQLite},
        {CloneFamily::AccessFile, sql::Dialect::SQLite},
        {CloneFamily::Oracle, sql::Dialect::Oracle},
        {CloneFamily::Dameng, sql::Dialect::Oracle},
        {CloneFamily::SqlServer, sql::Dialect::SQLServer},
        {CloneFamily::ClickHouse, sql::Dialect::ClickHouse},
        {CloneFamily::Firebird, sql::Dialect::Firebird},
        {CloneFamily::SapHana, sql::Dialect::SapHana},
        {CloneFamily::H2Family, sql::Dialect::H2},
        {CloneFamily::Cql, sql::Dialect::Cassandra},
    };
    for (const auto &entry : kFamilyDialects) {
        if (entry.family == family)
            return entry.dialect;
    }
    if (family == CloneFamily::AnsiSql) {
        if (isTrinoFamily(kind))
            return sql::Dialect::Trino;
        if (isHiveThrift(kind) || kind == DatabaseKind::Kyuubi)
            return sql::Dialect::SparkSql;
        if (kind == DatabaseKind::Snowflake)
            return sql::Dialect::Snowflake;
        if (kind == DatabaseKind::Databend)
            return sql::Dialect::Databend;
        if (kind == DatabaseKind::Impala)
            return sql::Dialect::Impala;
        if (kind == DatabaseKind::Dremio)
            return sql::Dialect::Dremio;
        if (kind == DatabaseKind::Informix)
            return sql::Dialect::Informix;
        if (kind == DatabaseKind::Vertica)
            return sql::Dialect::Vertica;
        if (kind == DatabaseKind::Teradata)
            return sql::Dialect::Teradata;
        if (kind == DatabaseKind::Exasol)
            return sql::Dialect::Exasol;
        if (kind == DatabaseKind::Phoenix)
            return sql::Dialect::Phoenix;
        if (isInterSystems(kind))
            return sql::Dialect::InterSystems;
        if (kind == DatabaseKind::BigQuery || kind == DatabaseKind::Spanner)
            return sql::Dialect::GoogleSql;
        return sql::Dialect::PostgreSQL;
    }
    return sql::Dialect::PostgreSQL;
}

QString stripIdentifierQuotes(const QString &raw) {
    const QString t = raw.trimmed();
    if (t.size() >= 2) {
        if (t.front() == QLatin1Char('`') && t.back() == QLatin1Char('`')) {
            QString inner = t.mid(1, t.size() - 2);
            inner.replace(QStringLiteral("``"), QStringLiteral("`"));
            return inner;
        }
        if (t.front() == QLatin1Char('"') && t.back() == QLatin1Char('"')) {
            QString inner = t.mid(1, t.size() - 2);
            inner.replace(QStringLiteral("\"\""), QStringLiteral("\""));
            return inner;
        }
        if (t.front() == QLatin1Char('[') && t.back() == QLatin1Char(']')) {
            QString inner = t.mid(1, t.size() - 2);
            inner.replace(QStringLiteral("]]"), QStringLiteral("]"));
            return inner;
        }
    }
    return t;
}

QString quoteIdent(const QString &ident, DatabaseKind kind) {
    return quoteIdentifier(ident, kind);
}

QString qualifyObject(const QString &scope, const QString &name, DatabaseKind kind) {
    const QString s = scope.trimmed();
    if (s.isEmpty() || classifyCloneFamily(kind) == CloneFamily::SQLite)
        return quoteIdent(name, kind);
    return quoteIdent(s, kind) + QLatin1Char('.') + quoteIdent(name, kind);
}

QString escapeSqlLiteral(const QString &raw) {
    QString out = raw;
    out.replace(QLatin1Char('\''), QStringLiteral("''"));
    return out;
}

bool isCancelled(const Cancellation &cancel) {
    return cancel && cancel->load();
}

void throwIfCancelled(const Cancellation &cancel) {
    if (isCancelled(cancel))
        throw std::runtime_error("__QUESAIL_CLONE_CANCELLED__");
}

bool shouldIncludeTable(const DatabaseCloneScope &scope, const QString &tableName) {
    if (!scope.includeTables)
        return false;
    if (scope.tableFilter.isEmpty())
        return true;
    for (const QString &f : scope.tableFilter) {
        if (f.trimmed().compare(tableName.trimmed(), Qt::CaseInsensitive) == 0)
            return true;
    }
    return false;
}

bool shouldIncludeObjectKey(const DatabaseCloneRequest &request,
                            DatabaseCloneObjectKind kind,
                            const QString &name) {
    if (request.retryObjectKeys.isEmpty())
        return true;
    const QString key = QStringLiteral("%1:%2").arg(int(kind)).arg(name);
    for (const QString &k : request.retryObjectKeys) {
        if (k.compare(key, Qt::CaseInsensitive) == 0)
            return true;
    }
    return false;
}

ConnectionProfile scopedProfile(const ConnectionProfile &base,
                                const QString &database,
                                const QString &schema,
                                bool isSchemaScope) {
    ConnectionProfile p = base;
    const CloneFamily fam = classifyCloneFamily(p.driver);
    if (fam == CloneFamily::MySql || fam == CloneFamily::AnalyticalMySql ||
        fam == CloneFamily::ClickHouse) {
        if (!database.trimmed().isEmpty())
            p.database = database.trimmed();
    } else if (fam == CloneFamily::Postgres || fam == CloneFamily::SqlServer) {
        if (!isSchemaScope && !database.trimmed().isEmpty())
            p.database = database.trimmed();
        else if (isSchemaScope && !database.trimmed().isEmpty())
            p.database = database.trimmed();
    } else if (fam == CloneFamily::Cql) {
        p.database.clear();
    }
    Q_UNUSED(schema);
    p.advanced.initialSql.clear();
    return p;
}

QString formatErrorMessage(const std::exception &e) {
    return QString::fromUtf8(e.what());
}

CloneProgressTracker::CloneProgressTracker(DatabaseCloneMode mode, const TaskContext &task)
    : mode_(mode), task_(task) {
    throttle_.start();
}

void CloneProgressTracker::setStage(int stageIndex,
                                    int stageCount,
                                    const QString &phase,
                                    qint64 done,
                                    qint64 total,
                                    TaskUnit unit,
                                    qint64 secondaryDone,
                                    TaskUnit secondaryUnit,
                                    bool force) {
    const double frac = total > 0 ? std::clamp(double(done) / double(total), 0.0, 1.0) : 0.0;
    reportFraction(stageIndex, stageCount, frac, phase, done, total, unit,
                   secondaryDone, secondaryUnit, force);
}

void CloneProgressTracker::reportFraction(int stageIndex,
                                          int stageCount,
                                          double stageFraction,
                                          const QString &phase,
                                          qint64 done,
                                          qint64 total,
                                          TaskUnit unit,
                                          qint64 secondaryDone,
                                          TaskUnit secondaryUnit,
                                          bool force) {
    if (!task_.report)
        return;
    const bool stageChanged = (stageIndex != lastStage_);
    if (!force && !stageChanged && throttle_.elapsed() < 150)
        return;
    int pct = computeWeightedClonePercent(mode_, stageIndex, stageFraction);
    if (pct < lastPercent_)
        pct = lastPercent_;
    lastPercent_ = pct;
    lastStage_ = stageIndex;
    throttle_.restart();
    TaskProgress tp;
    tp.done = done;
    tp.total = total;
    tp.unit = unit;
    tp.phase = phase;
    tp.stageIndex = stageIndex;
    tp.stageCount = stageCount;
    tp.secondaryDone = secondaryDone;
    tp.secondaryUnit = secondaryUnit;
    tp.percentOverride = pct;
    task_.report(tp);
}

void CloneProgressTracker::reportRaw(const TaskProgress &tp, bool force) {
    if (!task_.report)
        return;
    if (!force && throttle_.elapsed() < 150)
        return;
    TaskProgress copy = tp;
    if (copy.percentOverride >= 0 && copy.percentOverride < lastPercent_)
        copy.percentOverride = lastPercent_;
    else if (copy.percentOverride >= 0)
        lastPercent_ = copy.percentOverride;
    throttle_.restart();
    task_.report(copy);
}

void recordItem(DatabaseCloneReport &report,
                DatabaseCloneObjectKind kind,
                const QString &name,
                DatabaseCloneItemStatus status,
                qint64 rowsCopied,
                qint64 elapsedMs,
                const QString &message,
                const QString &failedSql) {
    DatabaseCloneObjectReport item;
    item.kind = kind;
    item.name = name;
    item.status = status;
    item.rowsCopied = rowsCopied;
    item.elapsedMs = elapsedMs;
    item.message = message;
    item.failedSql = failedSql;
    report.items.push_back(item);
    switch (status) {
    case DatabaseCloneItemStatus::Succeeded:
        ++report.objectsSucceeded;
        break;
    case DatabaseCloneItemStatus::Skipped:
        ++report.objectsSkipped;
        break;
    case DatabaseCloneItemStatus::Warning:
        ++report.objectsWarned;
        break;
    case DatabaseCloneItemStatus::Failed:
        ++report.objectsFailed;
        break;
    }
    if (kind == DatabaseCloneObjectKind::Data && status == DatabaseCloneItemStatus::Succeeded) {
        report.totalRowsCopied += rowsCopied;
        ++report.tablesCopied;
    }
}

void finalizeReport(DatabaseCloneReport &report,
                    const DatabaseCloneRequest &request,
                    qint64 elapsedMs) {
    report.totalElapsedMs = elapsedMs;
    QStringList failedSqlParts;
    for (const auto &item : report.items) {
        if ((item.status == DatabaseCloneItemStatus::Failed ||
             item.status == DatabaseCloneItemStatus::Warning) &&
            !item.failedSql.trimmed().isEmpty()) {
            failedSqlParts.push_back(QStringLiteral("-- [%1] %2: %3\n%4")
                                         .arg(databaseCloneObjectKindLabel(item.kind),
                                              item.name,
                                              item.message,
                                              item.failedSql.trimmed()));
        }
    }
    if (!failedSqlParts.isEmpty())
        report.failedSqlExport = failedSqlParts.join(QStringLiteral("\n\n"));

    if (report.cancelled) {
        report.succeeded = false;
        report.partial = (report.objectsSucceeded > 0 || report.totalRowsCopied > 0);
        report.summary = trText("拷贝已取消，目标库保留已完成的对象（成功 %1 项，已拷贝 %2 行）。")
                             .arg(report.objectsSucceeded)
                             .arg(report.totalRowsCopied);
        return;
    }

    if (report.objectsFailed == 0) {
        report.succeeded = true;
        report.partial = (report.objectsWarned > 0);
        if (report.partial) {
            report.summary = trText("拷贝完成（含 %1 项警告）：成功 %2 项，跳过 %3 项，共 %4 行，耗时 %5。")
                                 .arg(report.objectsWarned)
                                 .arg(report.objectsSucceeded)
                                 .arg(report.objectsSkipped)
                                 .arg(report.totalRowsCopied)
                                 .arg(formatElapsedDuration(elapsedMs));
        } else {
            report.summary = trText("拷贝完成：%1 -> %2，成功 %3 项，跳过 %4 项，共 %5 行，耗时 %6。")
                                 .arg(request.sourceScopeName(),
                                      request.targetScopeName())
                                 .arg(report.objectsSucceeded)
                                 .arg(report.objectsSkipped)
                                 .arg(report.totalRowsCopied)
                                 .arg(formatElapsedDuration(elapsedMs));
        }
    } else if (report.objectsSucceeded > 0) {
        report.succeeded = false;
        report.partial = true;
        report.summary = trText("部分完成：成功 %1 项，失败 %2 项，警告 %3 项，共 %4 行，耗时 %5。")
                             .arg(report.objectsSucceeded)
                             .arg(report.objectsFailed)
                             .arg(report.objectsWarned)
                             .arg(report.totalRowsCopied)
                             .arg(formatElapsedDuration(elapsedMs));
    } else {
        report.succeeded = false;
        report.partial = false;
        report.summary = trText("拷贝失败：共 %1 项错误，耗时 %2。")
                             .arg(report.objectsFailed)
                             .arg(formatElapsedDuration(elapsedMs));
    }
    if (report.fellBackFromPgTemplate && !report.fallbackNote.isEmpty())
        report.summary += QLatin1Char(' ') + report.fallbackNote;
}

qint64 CloneSourceBundle::totalEstimatedRows() const {
    qint64 total = 0;
    for (const auto &t : tables)
        total += qMax<qint64>(0, t.estimatedRows);
    return total;
}

static bool isIdentLikeToken(sql::TokenKind k) {
    return k == sql::TokenKind::Word || k == sql::TokenKind::Identifier;
}

static QString tokenSliceUtf8(const std::string &utf8, const sql::Token &t) {
    return QString::fromUtf8(utf8.data() + t.begin, int(t.end - t.begin));
}

static QVector<int> significantTokenIndices(const std::vector<sql::Token> &tokens) {
    QVector<int> out;
    out.reserve(int(tokens.size()));
    for (int i = 0; i < int(tokens.size()); ++i) {
        if (tokens[size_t(i)].kind != sql::TokenKind::Comment)
            out.push_back(i);
    }
    return out;
}

} // namespace clone_internal

bool areSameCloneEngineFamily(DatabaseKind source, DatabaseKind target) {
    if (source == DatabaseKind::Unknown || target == DatabaseKind::Unknown)
        return false;
    if (isNonDatabaseConnection(source) || isNonDatabaseConnection(target) ||
        isCommandDatabase(source) || isCommandDatabase(target))
        return false;
    const auto sf = clone_internal::classifyCloneFamily(source);
    const auto tf = clone_internal::classifyCloneFamily(target);
    // Unclassified engines must NEVER claim direct-clone support.
    if (sf == clone_internal::CloneFamily::Other || tf == clone_internal::CloneFamily::Other)
        return false;
    if (sf != tf)
        return false;
    // Heterogeneous JDBC/ANSI engines share metadata fallback only; require exact match.
    if (sf == clone_internal::CloneFamily::AnsiSql || sf == clone_internal::CloneFamily::RemoteSqlite)
        return source == target;
    // Within H2Family, H2/H2Legacy are compatible; HSQLDB and Derby match only themselves.
    if (sf == clone_internal::CloneFamily::H2Family) {
        if (isH2Family(source) && isH2Family(target))
            return true;
        return source == target;
    }
    return true;
}

QString databaseCloneStrategyLabel(DatabaseCloneStrategy strategy) {
    switch (strategy) {
    case DatabaseCloneStrategy::SameConnectionNative:
        return trText("同连接服务端直拷");
    case DatabaseCloneStrategy::SameConnectionPgTemplate:
        return trText("PostgreSQL 物理模板克隆");
    case DatabaseCloneStrategy::LocalFileBackup:
        return trText("SQLite 在线热备直拷");
    case DatabaseCloneStrategy::CrossConnectionNativeStream:
        return trText("跨连接原生流式直拷");
    case DatabaseCloneStrategy::FallbackCrossDialectMigration:
        return trText("异构跨库迁移");
    }
    return trText("同连接服务端直拷");
}

QString databaseCloneObjectKindLabel(DatabaseCloneObjectKind kind) {
    switch (kind) {
    case DatabaseCloneObjectKind::DatabaseOrSchema:
        return trText("库 / Schema");
    case DatabaseCloneObjectKind::Type:
        return trText("类型");
    case DatabaseCloneObjectKind::Sequence:
        return trText("序列");
    case DatabaseCloneObjectKind::Table:
        return trText("表结构");
    case DatabaseCloneObjectKind::Data:
        return trText("表数据");
    case DatabaseCloneObjectKind::ForeignKey:
        return trText("外键");
    case DatabaseCloneObjectKind::View:
        return trText("视图");
    case DatabaseCloneObjectKind::Routine:
        return trText("函数 / 过程");
    case DatabaseCloneObjectKind::Trigger:
        return trText("触发器");
    case DatabaseCloneObjectKind::Event:
        return trText("事件");
    }
    return trText("对象");
}

QString databaseCloneItemStatusLabel(DatabaseCloneItemStatus status) {
    switch (status) {
    case DatabaseCloneItemStatus::Succeeded:
        return trText("成功");
    case DatabaseCloneItemStatus::Skipped:
        return trText("跳过");
    case DatabaseCloneItemStatus::Warning:
        return trText("警告");
    case DatabaseCloneItemStatus::Failed:
        return trText("失败");
    }
    return trText("成功");
}

DatabaseClonePlan planDatabaseClone(const DatabaseCloneRequest &request) {
    DatabaseClonePlan plan;
    const QString srcScope = request.sourceScopeName();
    const QString dstScope = request.targetScopeName();

    if (request.source.id.trimmed().isEmpty()) {
        plan.error = trText("请选择源连接。");
        return plan;
    }
    if (request.target.id.trimmed().isEmpty()) {
        plan.error = trText("请选择目标连接。");
        return plan;
    }
    if (srcScope.isEmpty()) {
        plan.error = trText("请选择要拷贝的源数据库或 Schema。");
        return plan;
    }
    if (dstScope.isEmpty()) {
        plan.error = trText("请填写目标数据库或 Schema 名称。");
        return plan;
    }
    if (request.target.readOnly) {
        plan.error = trText("目标连接为只读模式，无法执行拷贝写入。");
        return plan;
    }
    if (request.mode == DatabaseCloneMode::DataOnly &&
        request.conflictPolicy == DatabaseCloneConflictPolicy::DropAndRecreate) {
        plan.error = trText("「仅数据」模式不支持清空重建目标库，请改用「合并写入」或切换为「结构与数据」。");
        return plan;
    }

    const auto srcFam = clone_internal::classifyCloneFamily(request.source.driver);
    if (srcFam == clone_internal::CloneFamily::Cql) {
        if (request.source.http.enabled || request.target.http.enabled) {
            plan.error = trText("HTTP 模式下暂不支持 CQL 键空间直拷。");
            return plan;
        }
        if (isSystemKeyspace(srcScope)) {
            plan.error = trText("不支持拷贝系统键空间。");
            return plan;
        }
        if (isSystemKeyspace(dstScope)) {
            plan.error = trText("不能将目标设为系统键空间。");
            return plan;
        }
        const int maxLen = (request.target.driver == DatabaseKind::ScyllaDb ||
                            request.source.driver == DatabaseKind::ScyllaDb) ? 192 : 48;
        static const QRegularExpression kCqlIdent(QStringLiteral("\\A[A-Za-z0-9_]+\\z"));
        if (dstScope.contains(QChar::Null) || dstScope.toUtf8().size() > maxLen ||
            !kCqlIdent.match(dstScope).hasMatch()) {
            plan.error = trText("目标键空间名称无效（仅支持字母、数字与下划线，且不超过长度限制）。");
            return plan;
        }
    }

    if (srcFam == clone_internal::CloneFamily::Postgres && !request.isSchemaScope) {
        if (srcScope.compare(QStringLiteral("template0"), Qt::CaseInsensitive) == 0) {
            plan.error = trText("不支持拷贝 PostgreSQL 系统模板库 template0。");
            return plan;
        }
        if (dstScope.compare(QStringLiteral("template0"), Qt::CaseInsensitive) == 0 ||
            dstScope.compare(QStringLiteral("template1"), Qt::CaseInsensitive) == 0) {
            plan.error = trText("不能将目标设为 PostgreSQL 系统模板库。");
            return plan;
        }
    }

    // Validate custom table rename mappings (no blank/NUL, no duplicate targets).
    if (!request.scope.tableRenames.isEmpty()) {
        QSet<QString> seenTargets;
        for (auto it = request.scope.tableRenames.cbegin(); it != request.scope.tableRenames.cend(); ++it) {
            const QString src = it.key().trimmed();
            const QString dst = it.value().trimmed();
            if (src.isEmpty())
                continue;
            if (!clone_internal::shouldIncludeTable(request.scope, src))
                continue;
            if (dst.isEmpty() || dst.contains(QChar::Null)) {
                plan.error = trText("目标表名不能为空：%1").arg(src);
                return plan;
            }
            const QString dstLower = dst.toLower();
            if (seenTargets.contains(dstLower)) {
                plan.error = trText("存在重复的目标表名：%1").arg(dst);
                return plan;
            }
            seenTargets.insert(dstLower);
        }
        // Also detect collision between a renamed table and an unchanged selected table.
        for (const QString &filterTbl : request.scope.tableFilter) {
            const QString src = filterTbl.trimmed();
            if (src.isEmpty())
                continue;
            const QString resolved = resolveTargetTableName(request.scope, src);
            if (resolved.compare(src, Qt::CaseInsensitive) == 0) {
                const QString dstLower = resolved.toLower();
                if (seenTargets.contains(dstLower)) {
                    plan.error = trText("存在重复的目标表名：%1").arg(resolved);
                    return plan;
                }
                seenTargets.insert(dstLower);
            }
        }
    }

    plan.sameConnection = (request.source.id == request.target.id);
    if (plan.sameConnection &&
        request.sourceDatabase.trimmed().compare(request.targetDatabase.trimmed(), Qt::CaseInsensitive) == 0 &&
        request.sourceSchema.trimmed().compare(request.targetSchema.trimmed(), Qt::CaseInsensitive) == 0 &&
        srcScope.compare(dstScope, Qt::CaseInsensitive) == 0 &&
        !(request.options.preserveTargetScopeOnDrop && !request.scope.tableRenames.isEmpty())) {
        plan.error = trText("源与目标位置完全相同，请指定不同的目标连接、数据库或 Schema。");
        return plan;
    }

    plan.sameEngineFamily = areSameCloneEngineFamily(request.source.driver, request.target.driver);
    plan.valid = true;

    if (!plan.sameEngineFamily) {
        plan.canRunDirectClone = false;
        plan.strategy = DatabaseCloneStrategy::FallbackCrossDialectMigration;
        plan.strategyLabel = databaseCloneStrategyLabel(plan.strategy);
        plan.strategyDetail = trText("源与目标引擎不同族，需要通过跨库迁移完成方言转换与字段映射。");
        return plan;
    }

    plan.canRunDirectClone = true;
    const auto fam = clone_internal::classifyCloneFamily(request.source.driver);
    if ((fam == clone_internal::CloneFamily::SQLite ||
         fam == clone_internal::CloneFamily::AccessFile ||
         (fam == clone_internal::CloneFamily::Firebird && request.source.firebirdEmbedded)) &&
        !request.isSchemaScope) {
        plan.strategy = DatabaseCloneStrategy::LocalFileBackup;
        plan.strategyLabel = databaseCloneStrategyLabel(plan.strategy);
        plan.strategyDetail = (fam == clone_internal::CloneFamily::SQLite)
            ? ((request.mode == DatabaseCloneMode::SchemaAndData &&
                request.conflictPolicy != DatabaseCloneConflictPolicy::Merge &&
                request.scope.isFullScope())
                   ? trText("使用 SQLite 原生在线热备 API 直接复制数据文件，毫秒级完成。")
                   : trText("使用 SQLite ATTACH 逻辑直拷，自动处理循环外键、视图与触发器。"))
            : trText("零网络回传，直接在数据库服务端执行原生 DDL 与 INSERT ... SELECT 拷贝。");
        return plan;
    }

    const bool crossDbSchemaOnSameConn =
        plan.sameConnection && request.isSchemaScope &&
        !request.sourceDatabase.trimmed().isEmpty() &&
        !request.targetDatabase.trimmed().isEmpty() &&
        request.sourceDatabase.trimmed().compare(request.targetDatabase.trimmed(), Qt::CaseInsensitive) != 0;

    if (plan.sameConnection && !crossDbSchemaOnSameConn) {
        if (fam == clone_internal::CloneFamily::Cql) {
            plan.strategy = DatabaseCloneStrategy::SameConnectionNative;
            plan.strategyLabel = databaseCloneStrategyLabel(plan.strategy);
            plan.strategyDetail = trText("在同一集群内通过 CQL 原生 DDL 与分页 JSON 流拷贝键空间结构与数据。");
        } else if (fam == clone_internal::CloneFamily::Postgres && !request.isSchemaScope &&
            supportsPostgresTemplateClone(request.source.driver) &&
            request.options.tryPgTemplateFirst &&
            request.mode == DatabaseCloneMode::SchemaAndData &&
            request.conflictPolicy != DatabaseCloneConflictPolicy::Merge &&
            request.scope.isFullScope()) {
            plan.strategy = DatabaseCloneStrategy::SameConnectionPgTemplate;
            plan.strategyLabel = databaseCloneStrategyLabel(plan.strategy);
            plan.strategyDetail = trText("优先尝试 CREATE DATABASE ... WITH TEMPLATE 物理克隆；若源库有活跃会话，将自动无缝降级为多 Schema 逻辑直拷。");
        } else if (fam == clone_internal::CloneFamily::Postgres && !request.isSchemaScope) {
            plan.strategy = DatabaseCloneStrategy::SameConnectionNative;
            plan.strategyLabel = databaseCloneStrategyLabel(plan.strategy);
            plan.strategyDetail = trText("在同一 PostgreSQL 实例内执行多 Schema 原生逻辑拷贝（包含类型、序列、表、数据、外键、视图、函数与触发器）。");
        } else {
            plan.strategy = DatabaseCloneStrategy::SameConnectionNative;
            plan.strategyLabel = databaseCloneStrategyLabel(plan.strategy);
            plan.strategyDetail = trText("零网络回传，直接在数据库服务端执行原生 DDL 与 INSERT ... SELECT 拷贝。");
        }
        return plan;
    }

    plan.strategy = DatabaseCloneStrategy::CrossConnectionNativeStream;
    plan.strategyLabel = databaseCloneStrategyLabel(plan.strategy);
    plan.strategyDetail = (fam == clone_internal::CloneFamily::Cql)
        ? trText("跨集群原生 CQL 流式拷贝：复制键空间、UDT、表、索引、物化视图、函数/聚合与分页数据（支持 SSH 隧道）。")
        : (fam == clone_internal::CloneFamily::Postgres && !request.isSchemaScope)
            ? trText("跨连接多 Schema 流式拷贝：自动在维护库创建目标数据库，并完整复制全部用户 Schema 的对象与数据（支持 SSH 隧道）。")
            : trText("跳过跨库 IR 转换，使用有界内存管道流式传输原生 DDL 与批量数据（支持 SSH 隧道）。");
    return plan;
}

QString rewriteObjectDdlScope(const QString &ddl,
                              DatabaseKind kind,
                              const QString &sourceScope,
                              const QString &targetScope,
                              bool stripDefiner) {
    if (ddl.trimmed().isEmpty())
        return ddl;
    const auto fam = clone_internal::classifyCloneFamily(kind);
    const auto dialect = clone_internal::lexicalDialectFor(kind);
    const std::string utf8 = ddl.toUtf8().toStdString();
    const auto lexed = sql::lex(utf8, dialect);
    const auto sig = clone_internal::significantTokenIndices(lexed.tokens);

    struct Replacement {
        std::size_t begin;
        std::size_t end;
        std::string text;
    };
    std::vector<Replacement> edits;

    const QString srcClean = clone_internal::stripIdentifierQuotes(sourceScope);
    const QString dstClean = clone_internal::stripIdentifierQuotes(targetScope);
    const QString dstQuoted = clone_internal::quoteIdent(dstClean, kind);

    // Strip MySQL DEFINER = `user`@`host` or DEFINER = CURRENT_USER
    if (stripDefiner && (fam == clone_internal::CloneFamily::MySql ||
                         fam == clone_internal::CloneFamily::AnalyticalMySql)) {
        for (int p = 0; p < int(sig.size()); ++p) {
            const auto &tok = lexed.tokens[size_t(sig[p])];
            if (tok.kind == sql::TokenKind::Word) {
                const QString w = clone_internal::tokenSliceUtf8(utf8, tok).toUpper();
                if (w == QLatin1String("DEFINER") && p + 2 < int(sig.size())) {
                    const auto &eqTok = lexed.tokens[size_t(sig[p + 1])];
                    if (eqTok.kind == sql::TokenKind::Symbol &&
                        clone_internal::tokenSliceUtf8(utf8, eqTok) == QLatin1String("=")) {
                        int endIdx = p + 2;
                        const auto &valTok = lexed.tokens[size_t(sig[endIdx])];
                        const QString valUpper = clone_internal::tokenSliceUtf8(utf8, valTok).toUpper();
                        if (valUpper == QLatin1String("CURRENT_USER")) {
                            if (endIdx + 2 < int(sig.size()) &&
                                clone_internal::tokenSliceUtf8(utf8, lexed.tokens[size_t(sig[endIdx + 1])]) == QLatin1String("(") &&
                                clone_internal::tokenSliceUtf8(utf8, lexed.tokens[size_t(sig[endIdx + 2])]) == QLatin1String(")")) {
                                endIdx += 2;
                            }
                        } else if (endIdx + 2 < int(sig.size()) &&
                                   clone_internal::tokenSliceUtf8(utf8, lexed.tokens[size_t(sig[endIdx + 1])]) == QLatin1String("@")) {
                            endIdx += 2;
                        }
                        std::size_t removeEnd = lexed.tokens[size_t(sig[endIdx])].end;
                        while (removeEnd < utf8.size() && (utf8[removeEnd] == ' ' || utf8[removeEnd] == '\t'))
                            ++removeEnd;
                        edits.push_back({tok.begin, removeEnd, ""});
                        p = endIdx;
                        continue;
                    }
                }
            }
        }
    }

    // Rewrite <sourceScope>.<ident> -> <targetScope>.<ident> (lexical tokens only).
    if (!srcClean.isEmpty() && !dstClean.isEmpty() &&
        srcClean.compare(dstClean, Qt::CaseInsensitive) != 0) {
        const std::string dstUtf8 = dstQuoted.toUtf8().toStdString();
        for (int p = 0; p + 2 < int(sig.size()); ++p) {
            const auto &t0 = lexed.tokens[size_t(sig[p])];
            const auto &t1 = lexed.tokens[size_t(sig[p + 1])];
            const auto &t2 = lexed.tokens[size_t(sig[p + 2])];
            if (!clone_internal::isIdentLikeToken(t0.kind))
                continue;
            if (t1.kind != sql::TokenKind::Symbol ||
                clone_internal::tokenSliceUtf8(utf8, t1) != QLatin1String("."))
                continue;
            if (!clone_internal::isIdentLikeToken(t2.kind))
                continue;
            // Do not rewrite if already preceded by a dot (e.g. catalog.schema.table).
            if (p > 0) {
                const auto &prev = lexed.tokens[size_t(sig[p - 1])];
                if (prev.kind == sql::TokenKind::Symbol &&
                    clone_internal::tokenSliceUtf8(utf8, prev) == QLatin1String("."))
                    continue;
            }
            const QString rawIdent = clone_internal::stripIdentifierQuotes(
                clone_internal::tokenSliceUtf8(utf8, t0));
            if (rawIdent.compare(srcClean, Qt::CaseInsensitive) == 0) {
                // Avoid double-editing overlapping spans.
                bool overlap = false;
                for (const auto &e : edits) {
                    if (t0.begin < e.end && t0.end > e.begin) {
                        overlap = true;
                        break;
                    }
                }
                if (!overlap)
                    edits.push_back({t0.begin, t0.end, dstUtf8});
            }
        }
    }

    if (edits.empty())
        return ddl;
    std::sort(edits.begin(), edits.end(), [](const Replacement &a, const Replacement &b) {
        return a.begin < b.begin;
    });
    std::string out;
    out.reserve(utf8.size() + 64);
    std::size_t cursor = 0;
    for (const auto &e : edits) {
        if (e.begin < cursor)
            continue;
        out.append(utf8, cursor, e.begin - cursor);
        out.append(e.text);
        cursor = e.end;
    }
    out.append(utf8, cursor, utf8.size() - cursor);
    return QString::fromUtf8(out.data(), int(out.size()));
}

QString resolveTargetTableName(const DatabaseCloneScope &scope,
                               const QString &sourceTable) {
    const QString src = sourceTable.trimmed();
    if (src.isEmpty() || scope.tableRenames.isEmpty())
        return src;
    const auto exact = scope.tableRenames.constFind(src);
    if (exact != scope.tableRenames.cend()) {
        const QString dst = exact.value().trimmed();
        if (!dst.isEmpty())
            return dst;
    }
    for (auto it = scope.tableRenames.cbegin(); it != scope.tableRenames.cend(); ++it) {
        if (it.key().trimmed().compare(src, Qt::CaseInsensitive) == 0) {
            const QString dst = it.value().trimmed();
            if (!dst.isEmpty())
                return dst;
        }
    }
    return src;
}

QString rewriteObjectDdlTableRenames(const QString &ddl,
                                     DatabaseKind kind,
                                     const QHash<QString, QString> &tableRenames) {
    if (ddl.trimmed().isEmpty() || tableRenames.isEmpty())
        return ddl;
    QHash<QString, QString> renameLower;
    for (auto it = tableRenames.cbegin(); it != tableRenames.cend(); ++it) {
        const QString src = clone_internal::stripIdentifierQuotes(it.key()).trimmed();
        const QString dst = clone_internal::stripIdentifierQuotes(it.value()).trimmed();
        if (!src.isEmpty() && !dst.isEmpty() && src.compare(dst, Qt::CaseInsensitive) != 0)
            renameLower.insert(src.toLower(), dst);
    }
    if (renameLower.isEmpty())
        return ddl;

    const auto dialect = clone_internal::lexicalDialectFor(kind);
    const std::string utf8 = ddl.toUtf8().toStdString();
    const auto lexed = sql::lex(utf8, dialect);
    const auto sig = clone_internal::significantTokenIndices(lexed.tokens);

    struct Replacement {
        std::size_t begin;
        std::size_t end;
        std::string text;
    };
    std::vector<Replacement> edits;

    for (int p = 0; p < int(sig.size()); ++p) {
        const auto &tok = lexed.tokens[size_t(sig[p])];
        if (!clone_internal::isIdentLikeToken(tok.kind))
            continue;
        // Skip identifiers followed by '.' (those are schema/db qualifiers, not table names).
        if (p + 1 < int(sig.size())) {
            const auto &next = lexed.tokens[size_t(sig[p + 1])];
            if (next.kind == sql::TokenKind::Symbol &&
                clone_internal::tokenSliceUtf8(utf8, next) == QLatin1String("."))
                continue;
        }
        const QString rawSlice = clone_internal::tokenSliceUtf8(utf8, tok);
        const QString clean = clone_internal::stripIdentifierQuotes(rawSlice);
        const auto it = renameLower.constFind(clean.toLower());
        if (it == renameLower.cend())
            continue;
        const bool wasQuoted = (rawSlice.size() >= 2 &&
                                (rawSlice.front() == QLatin1Char('`') ||
                                 rawSlice.front() == QLatin1Char('"') ||
                                 rawSlice.front() == QLatin1Char('[')));
        const QString replacement = wasQuoted
            ? clone_internal::quoteIdent(it.value(), kind)
            : it.value();
        edits.push_back({tok.begin, tok.end, replacement.toUtf8().toStdString()});
    }

    if (edits.empty())
        return ddl;
    std::string out;
    out.reserve(utf8.size() + 64);
    std::size_t cursor = 0;
    for (const auto &e : edits) {
        if (e.begin < cursor)
            continue;
        out.append(utf8, cursor, e.begin - cursor);
        out.append(e.text);
        cursor = e.end;
    }
    out.append(utf8, cursor, utf8.size() - cursor);
    return QString::fromUtf8(out.data(), int(out.size()));
}

static QString rewriteForeignKeyReferencesScope(const QString &fkClause,
                                                DatabaseKind kind,
                                                const QString &sourceScope,
                                                const QString &targetScope) {
    const QString srcClean = clone_internal::stripIdentifierQuotes(sourceScope);
    const QString dstClean = clone_internal::stripIdentifierQuotes(targetScope);
    if (srcClean.isEmpty() || dstClean.isEmpty() ||
        srcClean.compare(dstClean, Qt::CaseInsensitive) == 0)
        return fkClause;

    // Rewrite only REFERENCES <scope>.<table> when <scope> matches sourceScope.
    // Third-party cross-database FKs (e.g. REFERENCES other_db.tbl) stay untouched.
    const auto dialect = clone_internal::lexicalDialectFor(kind);
    const std::string utf8 = fkClause.toUtf8().toStdString();
    const auto lexed = sql::lex(utf8, dialect);
    const auto sig = clone_internal::significantTokenIndices(lexed.tokens);
    for (int p = 0; p + 1 < int(sig.size()); ++p) {
        const auto &tok = lexed.tokens[size_t(sig[p])];
        if (tok.kind == sql::TokenKind::Word &&
            clone_internal::tokenSliceUtf8(utf8, tok).toUpper() == QLatin1String("REFERENCES")) {
            const auto &t1 = lexed.tokens[size_t(sig[p + 1])];
            if (p + 3 < int(sig.size()) &&
                lexed.tokens[size_t(sig[p + 2])].kind == sql::TokenKind::Symbol &&
                clone_internal::tokenSliceUtf8(utf8, lexed.tokens[size_t(sig[p + 2])]) == QLatin1String(".")) {
                const QString refScope = clone_internal::stripIdentifierQuotes(
                    clone_internal::tokenSliceUtf8(utf8, t1));
                if (refScope.compare(srcClean, Qt::CaseInsensitive) == 0) {
                    const QString dstQuoted = clone_internal::quoteIdent(dstClean, kind);
                    std::string out = utf8;
                    out.replace(t1.begin, t1.end - t1.begin, dstQuoted.toUtf8().toStdString());
                    return QString::fromUtf8(out.data(), int(out.size()));
                }
            }
        }
    }
    return fkClause;
}

static bool isTableLevelForeignKeyClause(const QString &item, sql::Dialect dialect) {
    const std::string utf8 = item.toUtf8().toStdString();
    const auto lexed = sql::lex(utf8, dialect);
    const auto sig = clone_internal::significantTokenIndices(lexed.tokens);
    if (sig.size() < 2)
        return false;
    auto wordAt = [&](int i) -> QString {
        if (i < 0 || i >= int(sig.size()))
            return {};
        const auto &t = lexed.tokens[size_t(sig[i])];
        return t.kind == sql::TokenKind::Word
            ? clone_internal::tokenSliceUtf8(utf8, t).toUpper()
            : QString{};
    };
    if (wordAt(0) == QLatin1String("FOREIGN") && wordAt(1) == QLatin1String("KEY"))
        return true;
    if (wordAt(0) == QLatin1String("CONSTRAINT") && sig.size() >= 4 &&
        wordAt(2) == QLatin1String("FOREIGN") && wordAt(3) == QLatin1String("KEY"))
        return true;
    return false;
}

SplitTableForeignKeysResult splitTableForeignKeysFromDdl(
    const QString &createTableSql,
    DatabaseKind kind,
    const QString &sourceScope,
    const QString &targetScope,
    const QString &tableName) {
    SplitTableForeignKeysResult res;
    res.skeletonDdl = createTableSql;
    if (createTableSql.trimmed().isEmpty())
        return res;

    const auto dialect = clone_internal::lexicalDialectFor(kind);
    const std::string utf8 = createTableSql.toUtf8().toStdString();
    const auto lexed = sql::lex(utf8, dialect);
    const auto sig = clone_internal::significantTokenIndices(lexed.tokens);

    // Find top-level '(' ... ')' of CREATE TABLE (...) body.
    int openSigIdx = -1;
    int closeSigIdx = -1;
    int depth = 0;
    for (int i = 0; i < int(sig.size()); ++i) {
        const auto &tok = lexed.tokens[size_t(sig[i])];
        if (tok.kind == sql::TokenKind::Symbol) {
            const QString s = clone_internal::tokenSliceUtf8(utf8, tok);
            if (s == QLatin1String("(")) {
                if (depth == 0)
                    openSigIdx = i;
                ++depth;
            } else if (s == QLatin1String(")")) {
                --depth;
                if (depth == 0 && openSigIdx >= 0) {
                    closeSigIdx = i;
                    break;
                }
            }
        }
    }
    if (openSigIdx < 0 || closeSigIdx <= openSigIdx)
        return res;

    // Infer table name from header if not provided.
    QString resolvedTable = clone_internal::stripIdentifierQuotes(tableName);
    if (resolvedTable.isEmpty()) {
        int nameIdx = openSigIdx - 1;
        if (nameIdx >= 0 && clone_internal::isIdentLikeToken(lexed.tokens[size_t(sig[nameIdx])].kind))
            resolvedTable = clone_internal::stripIdentifierQuotes(
                clone_internal::tokenSliceUtf8(utf8, lexed.tokens[size_t(sig[nameIdx])]));
    }

    const std::size_t bodyBegin = lexed.tokens[size_t(sig[openSigIdx])].end;
    const std::size_t bodyEnd = lexed.tokens[size_t(sig[closeSigIdx])].begin;

    // Split top-level comma-separated items inside body.
    struct ItemSpan {
        std::size_t begin;
        std::size_t end;
    };
    std::vector<ItemSpan> items;
    std::size_t itemStart = bodyBegin;
    depth = 0;
    for (int i = openSigIdx + 1; i < closeSigIdx; ++i) {
        const auto &tok = lexed.tokens[size_t(sig[i])];
        if (tok.kind == sql::TokenKind::Symbol) {
            const QString s = clone_internal::tokenSliceUtf8(utf8, tok);
            if (s == QLatin1String("("))
                ++depth;
            else if (s == QLatin1String(")"))
                --depth;
            else if (s == QLatin1String(",") && depth == 0) {
                items.push_back({itemStart, tok.begin});
                itemStart = tok.end;
            }
        }
    }
    items.push_back({itemStart, bodyEnd});

    const QString effectiveTarget = targetScope.trimmed().isEmpty() ? sourceScope : targetScope;
    const QString targetTableRef = clone_internal::qualifyObject(effectiveTarget, resolvedTable, kind);

    QStringList keptItems;
    for (const auto &span : items) {
        const QString rawItem = QString::fromUtf8(utf8.data() + span.begin, int(span.end - span.begin)).trimmed();
        if (rawItem.isEmpty())
            continue;
        if (isTableLevelForeignKeyClause(rawItem, dialect)) {
            const QString rewrittenFk = rewriteForeignKeyReferencesScope(
                rawItem, kind, sourceScope, effectiveTarget);
            if (!resolvedTable.isEmpty() && kind != DatabaseKind::SQLite) {
                res.deferredForeignKeySqls.push_back(
                    QStringLiteral("ALTER TABLE %1 ADD %2;").arg(targetTableRef, rewrittenFk));
            } else {
                res.deferredForeignKeySqls.push_back(rewrittenFk);
            }
        } else {
            keptItems.push_back(rawItem);
        }
    }

    if (res.deferredForeignKeySqls.isEmpty()) {
        res.skeletonDdl = createTableSql;
        return res;
    }

    const std::string prefix = utf8.substr(0, bodyBegin);
    const std::string suffix = utf8.substr(bodyEnd);
    res.skeletonDdl = QString::fromUtf8(prefix.data(), int(prefix.size())) +
                      QLatin1Char('\n') +
                      QStringLiteral("  ") + keptItems.join(QStringLiteral(",\n  ")) +
                      QLatin1Char('\n') +
                      QString::fromUtf8(suffix.data(), int(suffix.size()));
    return res;
}

QStringList orderViewsByReference(const QVector<QPair<QString, QString>> &viewNameAndDdl,
                                  DatabaseKind kind) {
    const int n = int(viewNameAndDdl.size());
    if (n <= 1) {
        QStringList single;
        for (const auto &p : viewNameAndDdl)
            single.push_back(p.first);
        return single;
    }

    QHash<QString, int> lowerToIdx;
    for (int i = 0; i < n; ++i)
        lowerToIdx.insert(viewNameAndDdl[i].first.toLower(), i);

    const auto dialect = clone_internal::lexicalDialectFor(kind);
    QVector<QSet<int>> deps(n);
    QVector<QSet<int>> revDeps(n);

    for (int i = 0; i < n; ++i) {
        const std::string utf8 = viewNameAndDdl[i].second.toUtf8().toStdString();
        const auto lexed = sql::lex(utf8, dialect);
        for (const auto &tok : lexed.tokens) {
            if (tok.kind == sql::TokenKind::Comment || tok.kind == sql::TokenKind::String)
                continue;
            if (!clone_internal::isIdentLikeToken(tok.kind))
                continue;
            const QString id = clone_internal::stripIdentifierQuotes(
                clone_internal::tokenSliceUtf8(utf8, tok)).toLower();
            const auto it = lowerToIdx.constFind(id);
            if (it != lowerToIdx.cend() && it.value() != i) {
                deps[i].insert(it.value());
                revDeps[it.value()].insert(i);
            }
        }
    }

    QVector<int> inDegree(n, 0);
    QQueue<int> queue;
    for (int i = 0; i < n; ++i) {
        inDegree[i] = int(deps[i].size());
        if (inDegree[i] == 0)
            queue.enqueue(i);
    }

    QVector<bool> emitted(n, false);
    QStringList ordered;
    ordered.reserve(n);
    while (!queue.isEmpty()) {
        const int u = queue.dequeue();
        emitted[u] = true;
        ordered.push_back(viewNameAndDdl[u].first);
        for (const int v : revDeps[u]) {
            --inDegree[v];
            if (inDegree[v] == 0)
                queue.enqueue(v);
        }
    }
    // Append cyclic remainder deterministically for multi-pass / placeholder handling.
    for (int i = 0; i < n; ++i) {
        if (!emitted[i])
            ordered.push_back(viewNameAndDdl[i].first);
    }
    return ordered;
}

int computeWeightedClonePercent(DatabaseCloneMode mode,
                                int stageIndex,
                                double stageFraction) {
    const double f = std::clamp(stageFraction, 0.0, 1.0);
    QVector<double> weights;
    if (mode == DatabaseCloneMode::SchemaOnly) {
        weights = QVector<double>{15.0, 45.0, 15.0, 25.0};
    } else if (mode == DatabaseCloneMode::DataOnly) {
        weights = QVector<double>{5.0, 90.0, 5.0};
    } else {
        weights = QVector<double>{5.0, 15.0, 65.0, 7.0, 8.0};
    }
    if (stageIndex <= 0)
        return 0;
    if (stageIndex > int(weights.size()))
        return 100;
    double sum = 0.0;
    for (int i = 0; i < stageIndex - 1; ++i)
        sum += weights[i];
    sum += weights[stageIndex - 1] * f;
    return std::clamp(int(std::lround(sum)), 0, 100);
}

bool checkTargetScopeExists(const ConnectionProfile &target,
                            const QString &database,
                            const QString &schema,
                            bool isSchemaScope,
                            const Cancellation &cancel,
                            QString *errorOut) {
    try {
        if ((target.driver == DatabaseKind::SQLite ||
             target.driver == DatabaseKind::Access ||
             (target.driver == DatabaseKind::Firebird && target.firebirdEmbedded)) &&
            !isSchemaScope) {
            return QFileInfo::exists(database.trimmed());
        }
        if (clone_internal::classifyCloneFamily(target.driver) == clone_internal::CloneFamily::Postgres &&
            !isSchemaScope) {
            auto db = clone_internal::connectPgAdminDatabase(target, QStringList{database.trimmed()});
            return clone_internal::queryScopeExistsOnDb(*db, target.driver, database, schema, false, cancel);
        }
        const auto scoped = clone_internal::scopedProfile(target, database, schema, isSchemaScope);
        auto db = connectDatabase(scoped);
        return clone_internal::queryScopeExistsOnDb(*db, target.driver, database, schema, isSchemaScope, cancel);
    } catch (const std::exception &e) {
        if (errorOut)
            *errorOut = clone_internal::formatErrorMessage(e);
        return false;
    }
}

QStringList listCloneableSourceTables(const ConnectionProfile &source,
                                      const QString &database,
                                      const QString &schema,
                                      bool isSchemaScope,
                                      const Cancellation &cancel,
                                      QString *errorOut) {
    try {
        const auto scoped = clone_internal::scopedProfile(source, database, schema, isSchemaScope);
        auto db = connectDatabase(scoped);
        return clone_internal::queryTablesOnDb(*db, source.driver, database, schema, isSchemaScope, cancel);
    } catch (const std::exception &e) {
        if (errorOut)
            *errorOut = clone_internal::formatErrorMessage(e);
        return {};
    }
}

DatabaseCloneReport executeDatabaseClone(const DatabaseCloneRequest &request,
                                         const TaskContext &task) {
    QElapsedTimer totalTimer;
    totalTimer.start();

    DatabaseCloneReport report;
    const auto plan = planDatabaseClone(request);
    if (!plan.valid) {
        report.strategyUsed = plan.strategy;
        clone_internal::recordItem(report, DatabaseCloneObjectKind::DatabaseOrSchema,
                                   request.targetScopeName(),
                                   DatabaseCloneItemStatus::Failed, 0, 0, plan.error);
        clone_internal::finalizeReport(report, request, totalTimer.elapsed());
        return report;
    }
    if (!plan.canRunDirectClone) {
        report.strategyUsed = DatabaseCloneStrategy::FallbackCrossDialectMigration;
        clone_internal::recordItem(report, DatabaseCloneObjectKind::DatabaseOrSchema,
                                   request.targetScopeName(),
                                   DatabaseCloneItemStatus::Failed, 0, 0,
                                   trText("源与目标属于不同数据库引擎族，请使用跨库迁移。"));
        clone_internal::finalizeReport(report, request, totalTimer.elapsed());
        return report;
    }

    report.strategyUsed = plan.strategy;
    try {
        if (clone_internal::classifyCloneFamily(request.source.driver) == clone_internal::CloneFamily::Cql) {
            report = clone_internal::executeCqlKeyspaceClone(request, plan, task);
        } else if (plan.sameConnection || plan.strategy == DatabaseCloneStrategy::LocalFileBackup) {
            report = clone_internal::executeSameConnectionClone(request, plan, task);
        } else {
            report = clone_internal::executeCrossConnectionStreamClone(request, plan, task);
        }
    } catch (const std::exception &e) {
        const QString msg = clone_internal::formatErrorMessage(e);
        if (msg == QLatin1String("__QUESAIL_CLONE_CANCELLED__") || clone_internal::isCancelled(task.cancel)) {
            report.cancelled = true;
        } else {
            clone_internal::recordItem(report, DatabaseCloneObjectKind::DatabaseOrSchema,
                                       request.targetScopeName(),
                                       DatabaseCloneItemStatus::Failed, 0, totalTimer.elapsed(), msg);
        }
    }
    clone_internal::finalizeReport(report, request, totalTimer.elapsed());
    return report;
}

} // namespace quesail
