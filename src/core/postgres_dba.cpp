// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/postgres_dba.hpp"

#include "quesail/database.hpp"
#include "quesail/i18n.hpp"

#include <QMetaType>
#include <QStringList>
#include <QVariant>

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>

namespace quesail {
namespace {

constexpr int kDefaultDbaMaxRows = 200;
constexpr qint64 kDefaultDbaMaxBytes = 4 * 1024 * 1024;
constexpr int kDefaultDbaMaxCellBytes = 32768;

QueryLimits defaultDbaLimits() {
    return QueryLimits{kDefaultDbaMaxRows, kDefaultDbaMaxBytes, kDefaultDbaMaxCellBytes};
}

bool containsControlChars(const QString &text, bool allowNewlines) {
    for (int i = 0; i < int(text.size()); ++i) {
        const ushort ch = text.at(i).unicode();
        if (ch == 0)
            return true;
        if (ch < 0x20 || ch == 0x7f) {
            if (allowNewlines && (ch == '\n' || ch == '\r' || ch == '\t'))
                continue;
            return true;
        }
    }
    return false;
}

void ensureValidSingleLine(const QString &value, const QString &label, bool required = true) {
    if (required && value.trimmed().isEmpty()) {
        throw std::runtime_error(
            trText(QStringLiteral("%1不能为空")).arg(label).toStdString());
    }
    if (containsControlChars(value, false)) {
        throw std::runtime_error(
            trText(QStringLiteral("%1包含非法控制字符")).arg(label).toStdString());
    }
}

bool containsSqlCommentOrSeparator(const QString &text) {
    return text.contains(QLatin1Char(';')) ||
           text.contains(QStringLiteral("--")) ||
           text.contains(QStringLiteral("/*")) ||
           text.contains(QStringLiteral("*/"));
}

bool hasInternalSemicolon(const QString &sql) {
    bool inSingleQuote = false;
    bool inDoubleQuote = false;
    for (int i = 0; i < int(sql.size()); ++i) {
        const QChar ch = sql.at(i);
        if (ch == QLatin1Char('\'') && !inDoubleQuote) {
            if (inSingleQuote && i + 1 < int(sql.size()) && sql.at(i + 1) == QLatin1Char('\'')) {
                ++i;
                continue;
            }
            inSingleQuote = !inSingleQuote;
        } else if (ch == QLatin1Char('"') && !inSingleQuote) {
            if (inDoubleQuote && i + 1 < int(sql.size()) && sql.at(i + 1) == QLatin1Char('"')) {
                ++i;
                continue;
            }
            inDoubleQuote = !inDoubleQuote;
        } else if (ch == QLatin1Char(';') && !inSingleQuote && !inDoubleQuote) {
            return true;
        }
    }
    return false;
}

QString quotePgLiteral(const QString &value, const QString &label, bool allowNewlines = false) {
    if (containsControlChars(value, allowNewlines)) {
        throw std::runtime_error(
            trText(QStringLiteral("%1包含非法控制字符")).arg(label).toStdString());
    }
    QString escaped = value;
    escaped.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QLatin1Char('\'') + escaped + QLatin1Char('\'');
}

QString quotePgQualifiedTable(const QString &schemaName, const QString &tableName) {
    const QString tableIdent = quotePostgresIdent(tableName, trText(QStringLiteral("表名称")));
    if (schemaName.trimmed().isEmpty())
        return tableIdent;
    const QString schemaIdent = quotePostgresIdent(schemaName, trText(QStringLiteral("架构名称")));
    return schemaIdent + QLatin1Char('.') + tableIdent;
}

QString quoteShellArg(const QString &raw, const QString &label) {
    ensureValidSingleLine(raw, label, true);
    QString escaped = raw.trimmed();
    escaped.replace(QLatin1Char('\''), QStringLiteral("'\\''"));
    return QLatin1Char('\'') + escaped + QLatin1Char('\'');
}

void validateBackendPid(qint64 pid) {
    if (pid <= 0 || pid > std::numeric_limits<int>::max()) {
        throw std::runtime_error(
            trText(QStringLiteral("后端进程 PID 必须为正整数")).toStdString());
    }
}

int clampLimit(int limit, int maxVal = 500) {
    return std::max(1, std::min(limit, maxVal));
}

int findColumnIndex(const QueryResult &result, const QStringList &candidates) {
    for (int c = 0; c < int(candidates.size()); ++c) {
        const QString &candidate = candidates.at(c);
        for (int i = 0; i < int(result.columns.size()); ++i) {
            if (result.columns.at(i).trimmed().compare(candidate, Qt::CaseInsensitive) == 0)
                return i;
        }
    }
    return -1;
}

QVariant cellAt(const QVector<QVariant> &row, int index) {
    if (index < 0 || index >= int(row.size()))
        return {};
    return row.at(index);
}

QString stringCell(const QVector<QVariant> &row, int index) {
    const QVariant v = cellAt(row, index);
    if (!v.isValid() || v.isNull())
        return {};
    return v.toString();
}

qint64 int64Cell(const QVector<QVariant> &row, int index) {
    const QVariant v = cellAt(row, index);
    if (!v.isValid() || v.isNull())
        return 0;
    bool ok = false;
    const qint64 n = v.toLongLong(&ok);
    if (ok)
        return n;
    return static_cast<qint64>(v.toDouble());
}

double doubleCell(const QVector<QVariant> &row, int index) {
    const QVariant v = cellAt(row, index);
    if (!v.isValid() || v.isNull())
        return 0.0;
    bool ok = false;
    const double d = v.toDouble(&ok);
    if (ok && std::isfinite(d))
        return d;
    return 0.0;
}

bool boolCell(const QVector<QVariant> &row, int index) {
    const QVariant v = cellAt(row, index);
    if (!v.isValid() || v.isNull())
        return false;
    if (v.userType() == QMetaType::Bool)
        return v.toBool();
    bool ok = false;
    const qint64 n = v.toLongLong(&ok);
    if (ok)
        return n != 0;
    const QString s = v.toString().trimmed().toLower();
    return s == QLatin1String("true") || s == QLatin1String("t") ||
           s == QLatin1String("yes") || s == QLatin1String("1") ||
           s == QLatin1String("on");
}

bool isCancelled(const Cancellation &cancel) {
    return cancel && cancel->load();
}

QueryResult runBoundedQuery(const ConnectionProfile &profile,
                            const QString &sql,
                            const Cancellation &cancel,
                            QueryLimits limits,
                            QString *errorOut) {
    if (isCancelled(cancel)) {
        QueryResult cancelled;
        cancelled.cancelled = true;
        if (errorOut)
            *errorOut = trText(QStringLiteral("操作已取消"));
        return cancelled;
    }
    try {
        auto db = connectDatabase(profile);
        if (!db) {
            QueryResult err;
            err.error = trText(QStringLiteral("无法创建 PostgreSQL 数据库会话"));
            if (errorOut)
                *errorOut = err.error;
            return err;
        }
        QueryResult res = db->execute(sql, limits, cancel);
        if (res.cancelled && errorOut && res.error.isEmpty()) {
            *errorOut = trText(QStringLiteral("操作已取消"));
        } else if (!res.error.isEmpty() && errorOut) {
            *errorOut = res.error;
        }
        return res;
    } catch (const std::exception &e) {
        QueryResult err;
        err.error = QString::fromUtf8(e.what());
        if (errorOut)
            *errorOut = err.error;
        return err;
    } catch (...) {
        QueryResult err;
        err.error = trText(QStringLiteral("执行 PostgreSQL DBA 命令时发生未知错误"));
        if (errorOut)
            *errorOut = err.error;
        return err;
    }
}

QString recommendBloatAction(double deadPct, qint64 deadTuples, const QString &lastAnalyze) {
    if (deadPct >= 50.0 && deadTuples >= 10000)
        return QStringLiteral("VACUUM FULL");
    if (deadPct >= 10.0 || deadTuples >= 1000)
        return QStringLiteral("VACUUM ANALYZE");
    if (lastAnalyze.trimmed().isEmpty())
        return QStringLiteral("ANALYZE");
    return trText(QStringLiteral("正常"));
}

QString formatFlag(PostgresBackupFormat format) {
    switch (format) {
    case PostgresBackupFormat::Plain:
        return QStringLiteral("p");
    case PostgresBackupFormat::Directory:
        return QStringLiteral("d");
    case PostgresBackupFormat::Custom:
    default:
        return QStringLiteral("c");
    }
}

} // namespace

// ---------------------------------------------------------------------------
// Identifier Validation & Quoting
// ---------------------------------------------------------------------------

QString quotePostgresIdent(const QString &identifier, const QString &label) {
    const QString fieldLabel = label.isEmpty() ? trText(QStringLiteral("标识符")) : label;
    ensureValidSingleLine(identifier, fieldLabel, true);
    QString trimmed = identifier.trimmed();
    if (containsSqlCommentOrSeparator(trimmed)) {
        throw std::runtime_error(
            trText(QStringLiteral("%1包含非法 SQL 字符")).arg(fieldLabel).toStdString());
    }
    trimmed.replace(QLatin1Char('"'), QStringLiteral("\"\""));
    return QLatin1Char('"') + trimmed + QLatin1Char('"');
}

// ---------------------------------------------------------------------------
// 1. Slow SQL & pg_stat_statements / EXPLAIN
// ---------------------------------------------------------------------------

QString buildPostgresVersionCheckSql() {
    return QStringLiteral(
        "SELECT current_setting('server_version_num')::int AS server_version_num, "
        "current_setting('server_version') AS server_version, "
        "EXISTS (SELECT 1 FROM pg_extension WHERE extname = 'pg_stat_statements') AS installed, "
        "COALESCE((SELECT extversion FROM pg_extension WHERE extname = 'pg_stat_statements'), '') AS extversion;");
}

PostgresStatStatementsStatus parsePostgresStatStatementsStatus(const QueryResult &result) {
    PostgresStatStatementsStatus status;
    if (result.rows.isEmpty()) {
        status.note = trText(QStringLiteral("未返回版本与扩展状态"));
        return status;
    }

    const int idxVerNum = findColumnIndex(result, QStringList{QStringLiteral("server_version_num")});
    const int idxVer = findColumnIndex(result, QStringList{QStringLiteral("server_version")});
    const int idxInstalled = findColumnIndex(result, QStringList{QStringLiteral("installed")});
    const int idxExtVer = findColumnIndex(result, QStringList{QStringLiteral("extversion")});

    const auto &row = result.rows.at(0);
    status.serverVersionNum = int(int64Cell(row, idxVerNum));
    status.serverVersion = stringCell(row, idxVer);
    status.installed = boolCell(row, idxInstalled);
    status.extensionVersion = stringCell(row, idxExtVer);
    status.usesExecTimeColumns = (status.serverVersionNum == 0 || status.serverVersionNum >= 130000);

    if (!status.installed) {
        status.note = trText(QStringLiteral("未安装 pg_stat_statements，可执行 CREATE EXTENSION pg_stat_statements; 并配置 shared_preload_libraries"));
    } else if (!status.usesExecTimeColumns) {
        status.note = trText(QStringLiteral("当前版本为 PG %1（< 13），查询已自动回退使用 total_time / mean_time 列")).arg(status.serverVersion);
    } else {
        status.note = trText(QStringLiteral("pg_stat_statements %1 已启用（PG %2，使用 total_exec_time / mean_exec_time）"))
                          .arg(status.extensionVersion, status.serverVersion);
    }
    return status;
}

QString buildPostgresStatStatementsSql(int limit, const QString &sortBy, bool legacyColumns) {
    const int safeLimit = clampLimit(limit, 500);
    const QString key = sortBy.trimmed().toLower();

    QString orderBy = QStringLiteral("total_exec_time DESC");
    if (key == QLatin1String("mean"))
        orderBy = QStringLiteral("mean_exec_time DESC");
    else if (key == QLatin1String("calls"))
        orderBy = QStringLiteral("calls DESC");
    else if (key == QLatin1String("reads"))
        orderBy = QStringLiteral("shared_blks_read DESC");
    else if (key == QLatin1String("rows"))
        orderBy = QStringLiteral("rows DESC");

    const QString totalExpr = legacyColumns
                                  ? QStringLiteral("total_time AS total_exec_time")
                                  : QStringLiteral("total_exec_time");
    const QString meanExpr = legacyColumns
                                 ? QStringLiteral("mean_time AS mean_exec_time")
                                 : QStringLiteral("mean_exec_time");
    const QString headerComment = legacyColumns
                                      ? trText(QStringLiteral("-- 注意：PostgreSQL < 13 使用 total_time / mean_time 兼容别名\n"))
                                      : QString{};

    return headerComment + QStringLiteral(
               "SELECT queryid::text AS queryid, query, calls, %1, %2, rows, "
               "shared_blks_hit, shared_blks_read, "
               "CASE WHEN (shared_blks_hit + shared_blks_read) > 0 "
               "THEN ROUND(100.0 * shared_blks_hit / (shared_blks_hit + shared_blks_read), 2) "
               "ELSE 100.0 END AS cache_hit_ratio "
               "FROM pg_stat_statements "
               "ORDER BY %3 "
               "LIMIT %4;")
        .arg(totalExpr, meanExpr, orderBy)
        .arg(safeLimit);
}

QVector<PostgresSlowSqlEntry> parsePostgresSlowSqlRows(const QueryResult &result) {
    QVector<PostgresSlowSqlEntry> out;
    const int idxQueryId = findColumnIndex(result, QStringList{QStringLiteral("queryid")});
    const int idxQuery = findColumnIndex(result, QStringList{QStringLiteral("query")});
    const int idxCalls = findColumnIndex(result, QStringList{QStringLiteral("calls")});
    const int idxTotal = findColumnIndex(result, QStringList{QStringLiteral("total_exec_time"), QStringLiteral("total_time")});
    const int idxMean = findColumnIndex(result, QStringList{QStringLiteral("mean_exec_time"), QStringLiteral("mean_time")});
    const int idxRows = findColumnIndex(result, QStringList{QStringLiteral("rows")});
    const int idxHit = findColumnIndex(result, QStringList{QStringLiteral("shared_blks_hit")});
    const int idxRead = findColumnIndex(result, QStringList{QStringLiteral("shared_blks_read")});
    const int idxRatio = findColumnIndex(result, QStringList{QStringLiteral("cache_hit_ratio")});

    out.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        PostgresSlowSqlEntry entry;
        entry.queryId = stringCell(row, idxQueryId);
        entry.query = stringCell(row, idxQuery);
        entry.calls = int64Cell(row, idxCalls);
        entry.totalExecTimeMs = doubleCell(row, idxTotal);
        entry.meanExecTimeMs = doubleCell(row, idxMean);
        entry.rows = int64Cell(row, idxRows);
        entry.sharedBlksHit = int64Cell(row, idxHit);
        entry.sharedBlksRead = int64Cell(row, idxRead);
        if (idxRatio >= 0) {
            entry.cacheHitRatio = doubleCell(row, idxRatio);
        } else {
            const qint64 totalBlks = entry.sharedBlksHit + entry.sharedBlksRead;
            entry.cacheHitRatio = totalBlks > 0
                                      ? (100.0 * double(entry.sharedBlksHit) / double(totalBlks))
                                      : 100.0;
        }
        out.append(entry);
    }
    return out;
}

QString buildPostgresExplainSql(const QString &querySql,
                                bool analyze,
                                bool buffers,
                                bool costs,
                                bool timing,
                                bool jsonFormat) {
    QString trimmed = querySql.trimmed();
    if (trimmed.isEmpty()) {
        throw std::runtime_error(
            trText(QStringLiteral("EXPLAIN 目标 SQL 不能为空")).toStdString());
    }
    if (containsControlChars(trimmed, true)) {
        throw std::runtime_error(
            trText(QStringLiteral("EXPLAIN 目标 SQL 包含非法控制字符")).toStdString());
    }
    while (trimmed.endsWith(QLatin1Char(';')))
        trimmed.chop(1);
    trimmed = trimmed.trimmed();
    if (trimmed.isEmpty()) {
        throw std::runtime_error(
            trText(QStringLiteral("EXPLAIN 目标 SQL 不能为空")).toStdString());
    }
    if (hasInternalSemicolon(trimmed)) {
        throw std::runtime_error(
            trText(QStringLiteral("EXPLAIN 仅支持单条 SQL 语句")).toStdString());
    }

    QStringList opts;
    if (analyze)
        opts.append(QStringLiteral("ANALYZE"));
    if (buffers)
        opts.append(QStringLiteral("BUFFERS"));
    if (!costs)
        opts.append(QStringLiteral("COSTS FALSE"));
    if (analyze && !timing)
        opts.append(QStringLiteral("TIMING FALSE"));
    if (jsonFormat)
        opts.append(QStringLiteral("FORMAT JSON"));

    if (opts.isEmpty())
        return QStringLiteral("EXPLAIN ") + trimmed + QLatin1Char(';');
    return QStringLiteral("EXPLAIN (%1) %2;").arg(opts.join(QStringLiteral(", ")), trimmed);
}

// ---------------------------------------------------------------------------
// 2. Maintenance & Table Bloat Diagnostics
// ---------------------------------------------------------------------------

QString buildPostgresTableBloatSql(qint64 minDeadTuples, int limit, const QString &schemaFilter) {
    const qint64 safeMin = std::max<qint64>(0, minDeadTuples);
    const int safeLimit = clampLimit(limit, 500);

    QString whereClause = QStringLiteral("WHERE n_dead_tup >= %1").arg(safeMin);
    if (!schemaFilter.trimmed().isEmpty()) {
        whereClause += QStringLiteral(" AND schemaname = %1")
                           .arg(quotePgLiteral(schemaFilter.trimmed(), trText(QStringLiteral("架构名称"))));
    }

    return QStringLiteral(
               "SELECT schemaname, relname, n_live_tup, n_dead_tup, "
               "CASE WHEN (n_live_tup + n_dead_tup) > 0 "
               "THEN ROUND(100.0 * n_dead_tup / (n_live_tup + n_dead_tup), 2) "
               "ELSE 0.0 END AS dead_pct, "
               "pg_total_relation_size(relid) AS total_size_bytes, "
               "COALESCE(to_char(last_vacuum, 'YYYY-MM-DD HH24:MI:SS'), '') AS last_vacuum, "
               "COALESCE(to_char(last_autovacuum, 'YYYY-MM-DD HH24:MI:SS'), '') AS last_autovacuum, "
               "COALESCE(to_char(last_analyze, 'YYYY-MM-DD HH24:MI:SS'), '') AS last_analyze "
               "FROM pg_stat_user_tables "
               "%1 "
               "ORDER BY n_dead_tup DESC, total_size_bytes DESC "
               "LIMIT %2;")
        .arg(whereClause)
        .arg(safeLimit);
}

QVector<PostgresTableBloatEntry> parsePostgresTableBloatRows(const QueryResult &result) {
    QVector<PostgresTableBloatEntry> out;
    const int idxSchema = findColumnIndex(result, QStringList{QStringLiteral("schemaname"), QStringLiteral("schema_name")});
    const int idxTable = findColumnIndex(result, QStringList{QStringLiteral("relname"), QStringLiteral("table_name")});
    const int idxLive = findColumnIndex(result, QStringList{QStringLiteral("n_live_tup")});
    const int idxDead = findColumnIndex(result, QStringList{QStringLiteral("n_dead_tup")});
    const int idxDeadPct = findColumnIndex(result, QStringList{QStringLiteral("dead_pct")});
    const int idxSize = findColumnIndex(result, QStringList{QStringLiteral("total_size_bytes")});
    const int idxLastVac = findColumnIndex(result, QStringList{QStringLiteral("last_vacuum")});
    const int idxLastAuto = findColumnIndex(result, QStringList{QStringLiteral("last_autovacuum")});
    const int idxLastAnz = findColumnIndex(result, QStringList{QStringLiteral("last_analyze")});

    out.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        PostgresTableBloatEntry entry;
        entry.schemaName = stringCell(row, idxSchema);
        entry.tableName = stringCell(row, idxTable);
        entry.liveTuples = int64Cell(row, idxLive);
        entry.deadTuples = int64Cell(row, idxDead);
        if (idxDeadPct >= 0) {
            entry.deadTuplePercent = doubleCell(row, idxDeadPct);
        } else {
            const qint64 total = entry.liveTuples + entry.deadTuples;
            entry.deadTuplePercent = total > 0 ? (100.0 * double(entry.deadTuples) / double(total)) : 0.0;
        }
        entry.totalSizeBytes = int64Cell(row, idxSize);
        entry.lastVacuum = stringCell(row, idxLastVac);
        entry.lastAutovacuum = stringCell(row, idxLastAuto);
        entry.lastAnalyze = stringCell(row, idxLastAnz);
        entry.recommendedAction = recommendBloatAction(
            entry.deadTuplePercent, entry.deadTuples, entry.lastAnalyze);
        out.append(entry);
    }
    return out;
}

QString buildPostgresMaintenanceSql(const QString &schemaName,
                                    const QString &tableName,
                                    PostgresMaintenanceAction action) {
    const QString target = quotePgQualifiedTable(schemaName, tableName);
    switch (action) {
    case PostgresMaintenanceAction::Vacuum:
        return QStringLiteral("VACUUM %1;").arg(target);
    case PostgresMaintenanceAction::VacuumAnalyze:
        return QStringLiteral("VACUUM (ANALYZE) %1;").arg(target);
    case PostgresMaintenanceAction::VacuumFull:
        return QStringLiteral("VACUUM (FULL, ANALYZE) %1;").arg(target);
    case PostgresMaintenanceAction::Analyze:
        return QStringLiteral("ANALYZE %1;").arg(target);
    case PostgresMaintenanceAction::ReindexTable:
        return QStringLiteral("REINDEX TABLE %1;").arg(target);
    }
    return QStringLiteral("VACUUM (ANALYZE) %1;").arg(target);
}

// ---------------------------------------------------------------------------
// 3. Lock Waits & Session Control
// ---------------------------------------------------------------------------

QString buildPostgresLockWaitsSql(int limit) {
    const int safeLimit = clampLimit(limit, 500);
    return QStringLiteral(
               "SELECT blocked_activity.pid AS blocked_pid, "
               "blocked_activity.usename AS blocked_user, "
               "blocking_activity.pid AS blocking_pid, "
               "blocking_activity.usename AS blocking_user, "
               "COALESCE(blocked_activity.wait_event_type, '') AS wait_event_type, "
               "COALESCE(blocked_activity.wait_event, '') AS wait_event, "
               "COALESCE(blocked_activity.state, '') AS state, "
               "ROUND(EXTRACT(EPOCH FROM (now() - blocked_activity.query_start)) * 1000.0, 1) AS duration_ms, "
               "blocked_activity.query AS blocked_query, "
               "blocking_activity.query AS blocking_query "
               "FROM pg_catalog.pg_locks blocked_locks "
               "JOIN pg_catalog.pg_stat_activity blocked_activity ON blocked_activity.pid = blocked_locks.pid "
               "JOIN pg_catalog.pg_locks blocking_locks ON "
               "blocking_locks.locktype = blocked_locks.locktype "
               "AND blocking_locks.database IS NOT DISTINCT FROM blocked_locks.database "
               "AND blocking_locks.relation IS NOT DISTINCT FROM blocked_locks.relation "
               "AND blocking_locks.page IS NOT DISTINCT FROM blocked_locks.page "
               "AND blocking_locks.tuple IS NOT DISTINCT FROM blocked_locks.tuple "
               "AND blocking_locks.virtualxid IS NOT DISTINCT FROM blocked_locks.virtualxid "
               "AND blocking_locks.transactionid IS NOT DISTINCT FROM blocked_locks.transactionid "
               "AND blocking_locks.classid IS NOT DISTINCT FROM blocked_locks.classid "
               "AND blocking_locks.objid IS NOT DISTINCT FROM blocked_locks.objid "
               "AND blocking_locks.objsubid IS NOT DISTINCT FROM blocked_locks.objsubid "
               "AND blocking_locks.pid <> blocked_locks.pid "
               "JOIN pg_catalog.pg_stat_activity blocking_activity ON blocking_activity.pid = blocking_locks.pid "
               "WHERE NOT blocked_locks.granted AND blocking_locks.granted "
               "ORDER BY duration_ms DESC "
               "LIMIT %1;")
        .arg(safeLimit);
}

QVector<PostgresLockWaitEntry> parsePostgresLockWaits(const QueryResult &result) {
    QVector<PostgresLockWaitEntry> out;
    const int idxBlockedPid = findColumnIndex(result, QStringList{QStringLiteral("blocked_pid")});
    const int idxBlockedUser = findColumnIndex(result, QStringList{QStringLiteral("blocked_user")});
    const int idxBlockingPid = findColumnIndex(result, QStringList{QStringLiteral("blocking_pid")});
    const int idxBlockingUser = findColumnIndex(result, QStringList{QStringLiteral("blocking_user")});
    const int idxWaitType = findColumnIndex(result, QStringList{QStringLiteral("wait_event_type")});
    const int idxWaitEvent = findColumnIndex(result, QStringList{QStringLiteral("wait_event")});
    const int idxState = findColumnIndex(result, QStringList{QStringLiteral("state")});
    const int idxDuration = findColumnIndex(result, QStringList{QStringLiteral("duration_ms")});
    const int idxBlockedQuery = findColumnIndex(result, QStringList{QStringLiteral("blocked_query")});
    const int idxBlockingQuery = findColumnIndex(result, QStringList{QStringLiteral("blocking_query")});

    out.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        PostgresLockWaitEntry entry;
        entry.blockedPid = int64Cell(row, idxBlockedPid);
        entry.blockedUser = stringCell(row, idxBlockedUser);
        entry.blockingPid = int64Cell(row, idxBlockingPid);
        entry.blockingUser = stringCell(row, idxBlockingUser);
        entry.waitEventType = stringCell(row, idxWaitType);
        entry.waitEvent = stringCell(row, idxWaitEvent);
        entry.state = stringCell(row, idxState);
        entry.durationMs = doubleCell(row, idxDuration);
        entry.blockedQuery = stringCell(row, idxBlockedQuery);
        entry.blockingQuery = stringCell(row, idxBlockingQuery);
        out.append(entry);
    }
    return out;
}

QString buildPostgresIdleInTxSql(int limit) {
    const int safeLimit = clampLimit(limit, 500);
    return QStringLiteral(
               "SELECT pid, usename, COALESCE(application_name, '') AS application_name, "
               "COALESCE(client_addr::text, '') AS client_addr, state, "
               "ROUND(EXTRACT(EPOCH FROM (now() - state_change)) * 1000.0, 1) AS duration_ms, "
               "query "
               "FROM pg_catalog.pg_stat_activity "
               "WHERE state = 'idle in transaction' AND pid <> pg_backend_pid() "
               "ORDER BY duration_ms DESC "
               "LIMIT %1;")
        .arg(safeLimit);
}

QVector<PostgresIdleTxEntry> parsePostgresIdleInTx(const QueryResult &result) {
    QVector<PostgresIdleTxEntry> out;
    const int idxPid = findColumnIndex(result, QStringList{QStringLiteral("pid")});
    const int idxUser = findColumnIndex(result, QStringList{QStringLiteral("usename"), QStringLiteral("user_name")});
    const int idxApp = findColumnIndex(result, QStringList{QStringLiteral("application_name")});
    const int idxClient = findColumnIndex(result, QStringList{QStringLiteral("client_addr")});
    const int idxState = findColumnIndex(result, QStringList{QStringLiteral("state")});
    const int idxDuration = findColumnIndex(result, QStringList{QStringLiteral("duration_ms")});
    const int idxQuery = findColumnIndex(result, QStringList{QStringLiteral("query")});

    out.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        PostgresIdleTxEntry entry;
        entry.pid = int64Cell(row, idxPid);
        entry.userName = stringCell(row, idxUser);
        entry.applicationName = stringCell(row, idxApp);
        entry.clientAddr = stringCell(row, idxClient);
        entry.state = stringCell(row, idxState);
        entry.durationMs = doubleCell(row, idxDuration);
        entry.query = stringCell(row, idxQuery);
        out.append(entry);
    }
    return out;
}

QString buildPostgresCancelBackendSql(qint64 pid) {
    validateBackendPid(pid);
    return QStringLiteral("SELECT pg_cancel_backend(%1);").arg(pid);
}

QString buildPostgresTerminateBackendSql(qint64 pid) {
    validateBackendPid(pid);
    return QStringLiteral("SELECT pg_terminate_backend(%1);").arg(pid);
}

// ---------------------------------------------------------------------------
// 4. Replication, Extensions & Redacted Backup CLI
// ---------------------------------------------------------------------------

QString buildPostgresReplicationSql(int limit) {
    const int safeLimit = clampLimit(limit, 500);
    return QStringLiteral(
               "SELECT pid, COALESCE(application_name, '') AS application_name, "
               "COALESCE(usename, '') AS usename, COALESCE(client_addr::text, '') AS client_addr, "
               "COALESCE(state, '') AS state, COALESCE(sync_state, '') AS sync_state, "
               "COALESCE(write_lag::text, '') AS write_lag, "
               "COALESCE(flush_lag::text, '') AS flush_lag, "
               "COALESCE(replay_lag::text, '') AS replay_lag "
               "FROM pg_stat_replication "
               "ORDER BY application_name, pid "
               "LIMIT %1;")
        .arg(safeLimit);
}

QVector<PostgresReplicationEntry> parsePostgresReplication(const QueryResult &result) {
    QVector<PostgresReplicationEntry> out;
    const int idxPid = findColumnIndex(result, QStringList{QStringLiteral("pid")});
    const int idxApp = findColumnIndex(result, QStringList{QStringLiteral("application_name")});
    const int idxUser = findColumnIndex(result, QStringList{QStringLiteral("usename")});
    const int idxClient = findColumnIndex(result, QStringList{QStringLiteral("client_addr")});
    const int idxState = findColumnIndex(result, QStringList{QStringLiteral("state")});
    const int idxSync = findColumnIndex(result, QStringList{QStringLiteral("sync_state")});
    const int idxWrite = findColumnIndex(result, QStringList{QStringLiteral("write_lag")});
    const int idxFlush = findColumnIndex(result, QStringList{QStringLiteral("flush_lag")});
    const int idxReplay = findColumnIndex(result, QStringList{QStringLiteral("replay_lag")});

    out.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        PostgresReplicationEntry entry;
        entry.pid = int64Cell(row, idxPid);
        entry.applicationName = stringCell(row, idxApp);
        entry.userName = stringCell(row, idxUser);
        entry.clientAddr = stringCell(row, idxClient);
        entry.state = stringCell(row, idxState);
        entry.syncState = stringCell(row, idxSync);
        entry.writeLag = stringCell(row, idxWrite);
        entry.flushLag = stringCell(row, idxFlush);
        entry.replayLag = stringCell(row, idxReplay);
        out.append(entry);
    }
    return out;
}

QString buildPostgresPublicationsSql(int limit) {
    const int safeLimit = clampLimit(limit, 500);
    return QStringLiteral(
               "SELECT pubname AS name, pg_get_userbyid(pubowner) AS owner, "
               "true AS enabled, "
               "CONCAT('alltables=', puballtables, ', ins=', pubinsert, ', upd=', pubupdate, ', del=', pubdelete) AS details "
               "FROM pg_publication "
               "ORDER BY pubname "
               "LIMIT %1;")
        .arg(safeLimit);
}

QString buildPostgresSubscriptionsSql(int limit) {
    const int safeLimit = clampLimit(limit, 500);
    return QStringLiteral(
               "SELECT subname AS name, pg_get_userbyid(subowner) AS owner, "
               "subenabled AS enabled, "
               "COALESCE(subslotname, '') AS details "
               "FROM pg_subscription "
               "ORDER BY subname "
               "LIMIT %1;")
        .arg(safeLimit);
}

QVector<PostgresPubSubEntry> parsePostgresPubSub(const QueryResult &result, const QString &kind) {
    QVector<PostgresPubSubEntry> out;
    const int idxName = findColumnIndex(result, QStringList{QStringLiteral("name"), QStringLiteral("pubname"), QStringLiteral("subname")});
    const int idxOwner = findColumnIndex(result, QStringList{QStringLiteral("owner")});
    const int idxEnabled = findColumnIndex(result, QStringList{QStringLiteral("enabled"), QStringLiteral("subenabled")});
    const int idxDetails = findColumnIndex(result, QStringList{QStringLiteral("details"), QStringLiteral("subslotname")});

    out.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        PostgresPubSubEntry entry;
        entry.kind = kind;
        entry.name = stringCell(row, idxName);
        entry.owner = stringCell(row, idxOwner);
        entry.enabled = idxEnabled >= 0 ? boolCell(row, idxEnabled) : true;
        entry.details = stringCell(row, idxDetails);
        out.append(entry);
    }
    return out;
}

QString buildPostgresReplicationSlotsSql(int limit) {
    const int safeLimit = clampLimit(limit, 500);
    return QStringLiteral(
               "SELECT slot_name, slot_type, COALESCE(database, '') AS database, "
               "active, COALESCE(active_pid, 0) AS active_pid, "
               "COALESCE(restart_lsn::text, '') AS restart_lsn "
               "FROM pg_replication_slots "
               "ORDER BY slot_name "
               "LIMIT %1;")
        .arg(safeLimit);
}

QVector<PostgresReplicationSlotEntry> parsePostgresReplicationSlots(const QueryResult &result) {
    QVector<PostgresReplicationSlotEntry> out;
    const int idxName = findColumnIndex(result, QStringList{QStringLiteral("slot_name")});
    const int idxType = findColumnIndex(result, QStringList{QStringLiteral("slot_type")});
    const int idxDb = findColumnIndex(result, QStringList{QStringLiteral("database")});
    const int idxActive = findColumnIndex(result, QStringList{QStringLiteral("active")});
    const int idxPid = findColumnIndex(result, QStringList{QStringLiteral("active_pid")});
    const int idxLsn = findColumnIndex(result, QStringList{QStringLiteral("restart_lsn")});

    out.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        PostgresReplicationSlotEntry entry;
        entry.slotName = stringCell(row, idxName);
        entry.slotType = stringCell(row, idxType);
        entry.database = stringCell(row, idxDb);
        entry.active = boolCell(row, idxActive);
        entry.activePid = int64Cell(row, idxPid);
        entry.restartLsn = stringCell(row, idxLsn);
        out.append(entry);
    }
    return out;
}

QString buildPostgresExtensionsSql(int limit) {
    const int safeLimit = clampLimit(limit, 500);
    return QStringLiteral(
               "SELECT e.extname AS name, e.extversion AS version, "
               "n.nspname AS schema_name, "
               "COALESCE(d.description, '') AS description "
               "FROM pg_extension e "
               "LEFT JOIN pg_namespace n ON n.oid = e.extnamespace "
               "LEFT JOIN pg_description d ON d.objoid = e.oid AND d.classoid = 'pg_extension'::regclass "
               "ORDER BY e.extname "
               "LIMIT %1;")
        .arg(safeLimit);
}

QVector<PostgresExtensionEntry> parsePostgresExtensions(const QueryResult &result) {
    QVector<PostgresExtensionEntry> out;
    const int idxName = findColumnIndex(result, QStringList{QStringLiteral("name"), QStringLiteral("extname")});
    const int idxVer = findColumnIndex(result, QStringList{QStringLiteral("version"), QStringLiteral("extversion")});
    const int idxSchema = findColumnIndex(result, QStringList{QStringLiteral("schema_name"), QStringLiteral("nspname")});
    const int idxDesc = findColumnIndex(result, QStringList{QStringLiteral("description")});

    out.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        PostgresExtensionEntry entry;
        entry.name = stringCell(row, idxName);
        entry.version = stringCell(row, idxVer);
        entry.schemaName = stringCell(row, idxSchema);
        entry.description = stringCell(row, idxDesc);
        out.append(entry);
    }
    return out;
}

QString buildPostgresCreateExtensionSql(const QString &name,
                                        const QString &schemaName,
                                        bool ifNotExists) {
    const QString extIdent = quotePostgresIdent(name, trText(QStringLiteral("扩展名称")));
    QString sql = ifNotExists
                      ? QStringLiteral("CREATE EXTENSION IF NOT EXISTS %1").arg(extIdent)
                      : QStringLiteral("CREATE EXTENSION %1").arg(extIdent);
    if (!schemaName.trimmed().isEmpty()) {
        sql += QStringLiteral(" SCHEMA %1")
                   .arg(quotePostgresIdent(schemaName, trText(QStringLiteral("架构名称"))));
    }
    sql += QLatin1Char(';');
    return sql;
}

QString buildPostgresDropExtensionSql(const QString &name, bool ifExists, bool cascade) {
    const QString extIdent = quotePostgresIdent(name, trText(QStringLiteral("扩展名称")));
    QString sql = ifExists
                      ? QStringLiteral("DROP EXTENSION IF EXISTS %1").arg(extIdent)
                      : QStringLiteral("DROP EXTENSION %1").arg(extIdent);
    if (cascade)
        sql += QStringLiteral(" CASCADE");
    sql += QLatin1Char(';');
    return sql;
}

QString buildPostgresDumpCommand(const PostgresDumpOptions &opt) {
    ensureValidSingleLine(opt.database, trText(QStringLiteral("数据库名称")), true);
    ensureValidSingleLine(opt.outputPath, trText(QStringLiteral("输出路径")), true);
    if (opt.schemaOnly && opt.dataOnly) {
        throw std::runtime_error(
            trText(QStringLiteral("仅结构与仅数据选项不能同时启用")).toStdString());
    }
    if (opt.port < 1 || opt.port > 65535) {
        throw std::runtime_error(
            trText(QStringLiteral("端口必须在 1 到 65535 之间")).toStdString());
    }
    const int safeJobs = std::max(1, std::min(opt.jobs, 64));

    QStringList parts;
    if (!opt.interactivePasswordPrompt)
        parts.append(QStringLiteral("PGPASSWORD='<PASSWORD>'"));
    parts.append(QStringLiteral("pg_dump"));

    if (!opt.host.trimmed().isEmpty())
        parts.append(QStringLiteral("-h ") + quoteShellArg(opt.host, trText(QStringLiteral("主机地址"))));
    parts.append(QStringLiteral("-p %1").arg(opt.port));
    if (!opt.username.trimmed().isEmpty())
        parts.append(QStringLiteral("-U ") + quoteShellArg(opt.username, trText(QStringLiteral("用户名"))));
    parts.append(QStringLiteral("-d ") + quoteShellArg(opt.database, trText(QStringLiteral("数据库名称"))));
    if (opt.interactivePasswordPrompt)
        parts.append(QStringLiteral("-W"));

    parts.append(QStringLiteral("-F ") + formatFlag(opt.format));
    if (opt.schemaOnly)
        parts.append(QStringLiteral("--schema-only"));
    if (opt.dataOnly)
        parts.append(QStringLiteral("--data-only"));
    if (opt.format == PostgresBackupFormat::Directory && safeJobs > 1)
        parts.append(QStringLiteral("-j %1").arg(safeJobs));
    if (!opt.schemaFilter.trimmed().isEmpty())
        parts.append(QStringLiteral("-n ") + quoteShellArg(opt.schemaFilter, trText(QStringLiteral("架构过滤"))));
    if (!opt.tableFilter.trimmed().isEmpty())
        parts.append(QStringLiteral("-t ") + quoteShellArg(opt.tableFilter, trText(QStringLiteral("表过滤"))));
    parts.append(QStringLiteral("-f ") + quoteShellArg(opt.outputPath, trText(QStringLiteral("输出路径"))));

    const QString hint = trText(QStringLiteral("# 密码已脱敏：请使用 -W 交互输入，或在运行前通过环境变量 PGPASSWORD='<PASSWORD>' 提供密码\n"));
    return hint + parts.join(QLatin1Char(' '));
}

QString buildPostgresRestoreCommand(const PostgresRestoreOptions &opt) {
    ensureValidSingleLine(opt.database, trText(QStringLiteral("数据库名称")), true);
    ensureValidSingleLine(opt.inputPath, trText(QStringLiteral("备份路径")), true);
    if (opt.schemaOnly && opt.dataOnly) {
        throw std::runtime_error(
            trText(QStringLiteral("仅结构与仅数据选项不能同时启用")).toStdString());
    }
    if (opt.port < 1 || opt.port > 65535) {
        throw std::runtime_error(
            trText(QStringLiteral("端口必须在 1 到 65535 之间")).toStdString());
    }
    const int safeJobs = std::max(1, std::min(opt.jobs, 64));

    QStringList parts;
    if (!opt.interactivePasswordPrompt)
        parts.append(QStringLiteral("PGPASSWORD='<PASSWORD>'"));

    if (opt.format == PostgresBackupFormat::Plain) {
        parts.append(QStringLiteral("psql"));
        if (!opt.host.trimmed().isEmpty())
            parts.append(QStringLiteral("-h ") + quoteShellArg(opt.host, trText(QStringLiteral("主机地址"))));
        parts.append(QStringLiteral("-p %1").arg(opt.port));
        if (!opt.username.trimmed().isEmpty())
            parts.append(QStringLiteral("-U ") + quoteShellArg(opt.username, trText(QStringLiteral("用户名"))));
        parts.append(QStringLiteral("-d ") + quoteShellArg(opt.database, trText(QStringLiteral("数据库名称"))));
        if (opt.interactivePasswordPrompt)
            parts.append(QStringLiteral("-W"));
        parts.append(QStringLiteral("-v ON_ERROR_STOP=1"));
        parts.append(QStringLiteral("-f ") + quoteShellArg(opt.inputPath, trText(QStringLiteral("备份路径"))));
        const QString hint = trText(QStringLiteral("# Plain SQL 格式请使用 psql 还原；密码已脱敏，可使用 -W 或 PGPASSWORD='<PASSWORD>'\n"));
        return hint + parts.join(QLatin1Char(' '));
    }

    parts.append(QStringLiteral("pg_restore"));
    if (!opt.host.trimmed().isEmpty())
        parts.append(QStringLiteral("-h ") + quoteShellArg(opt.host, trText(QStringLiteral("主机地址"))));
    parts.append(QStringLiteral("-p %1").arg(opt.port));
    if (!opt.username.trimmed().isEmpty())
        parts.append(QStringLiteral("-U ") + quoteShellArg(opt.username, trText(QStringLiteral("用户名"))));
    parts.append(QStringLiteral("-d ") + quoteShellArg(opt.database, trText(QStringLiteral("数据库名称"))));
    if (opt.interactivePasswordPrompt)
        parts.append(QStringLiteral("-W"));
    if (opt.clean)
        parts.append(QStringLiteral("--clean --if-exists"));
    if (opt.noOwner)
        parts.append(QStringLiteral("--no-owner"));
    if (opt.schemaOnly)
        parts.append(QStringLiteral("--schema-only"));
    if (opt.dataOnly)
        parts.append(QStringLiteral("--data-only"));
    if (safeJobs > 1)
        parts.append(QStringLiteral("-j %1").arg(safeJobs));
    parts.append(quoteShellArg(opt.inputPath, trText(QStringLiteral("备份路径"))));

    const QString hint = trText(QStringLiteral("# 密码已脱敏：请使用 -W 交互输入，或在运行前通过环境变量 PGPASSWORD='<PASSWORD>' 提供密码\n"));
    return hint + parts.join(QLatin1Char(' '));
}

// ---------------------------------------------------------------------------
// 5. Bounded live query helpers
// ---------------------------------------------------------------------------

PostgresStatStatementsStatus fetchPostgresStatStatementsStatus(
    const ConnectionProfile &profile,
    const Cancellation &cancel,
    QString *errorOut) {
    const QueryResult res = runBoundedQuery(
        profile, buildPostgresVersionCheckSql(), cancel, defaultDbaLimits(), errorOut);
    if (!res.error.isEmpty() || res.cancelled)
        return {};
    return parsePostgresStatStatementsStatus(res);
}

QVector<PostgresSlowSqlEntry> fetchPostgresSlowSql(
    const ConnectionProfile &profile,
    int limit,
    const QString &sortBy,
    bool legacyColumns,
    const Cancellation &cancel,
    QString *errorOut) {
    const QString sql = buildPostgresStatStatementsSql(limit, sortBy, legacyColumns);
    const QueryResult res = runBoundedQuery(profile, sql, cancel, defaultDbaLimits(), errorOut);
    if (!res.error.isEmpty() || res.cancelled)
        return {};
    return parsePostgresSlowSqlRows(res);
}

QVector<PostgresTableBloatEntry> fetchPostgresTableBloat(
    const ConnectionProfile &profile,
    qint64 minDeadTuples,
    int limit,
    const QString &schemaFilter,
    const Cancellation &cancel,
    QString *errorOut) {
    try {
        const QString sql = buildPostgresTableBloatSql(minDeadTuples, limit, schemaFilter);
        const QueryResult res = runBoundedQuery(profile, sql, cancel, defaultDbaLimits(), errorOut);
        if (!res.error.isEmpty() || res.cancelled)
            return {};
        return parsePostgresTableBloatRows(res);
    } catch (const std::exception &e) {
        if (errorOut)
            *errorOut = QString::fromUtf8(e.what());
        return {};
    }
}

QVector<PostgresLockWaitEntry> fetchPostgresLockWaits(
    const ConnectionProfile &profile,
    int limit,
    const Cancellation &cancel,
    QString *errorOut) {
    const QueryResult res = runBoundedQuery(
        profile, buildPostgresLockWaitsSql(limit), cancel, defaultDbaLimits(), errorOut);
    if (!res.error.isEmpty() || res.cancelled)
        return {};
    return parsePostgresLockWaits(res);
}

QVector<PostgresIdleTxEntry> fetchPostgresIdleInTx(
    const ConnectionProfile &profile,
    int limit,
    const Cancellation &cancel,
    QString *errorOut) {
    const QueryResult res = runBoundedQuery(
        profile, buildPostgresIdleInTxSql(limit), cancel, defaultDbaLimits(), errorOut);
    if (!res.error.isEmpty() || res.cancelled)
        return {};
    return parsePostgresIdleInTx(res);
}

QVector<PostgresReplicationEntry> fetchPostgresReplication(
    const ConnectionProfile &profile,
    int limit,
    const Cancellation &cancel,
    QString *errorOut) {
    const QueryResult res = runBoundedQuery(
        profile, buildPostgresReplicationSql(limit), cancel, defaultDbaLimits(), errorOut);
    if (!res.error.isEmpty() || res.cancelled)
        return {};
    return parsePostgresReplication(res);
}

QVector<PostgresPubSubEntry> fetchPostgresPublications(
    const ConnectionProfile &profile,
    int limit,
    const Cancellation &cancel,
    QString *errorOut) {
    const QueryResult res = runBoundedQuery(
        profile, buildPostgresPublicationsSql(limit), cancel, defaultDbaLimits(), errorOut);
    if (!res.error.isEmpty() || res.cancelled)
        return {};
    return parsePostgresPubSub(res, QStringLiteral("PUBLICATION"));
}

QVector<PostgresPubSubEntry> fetchPostgresSubscriptions(
    const ConnectionProfile &profile,
    int limit,
    const Cancellation &cancel,
    QString *errorOut) {
    const QueryResult res = runBoundedQuery(
        profile, buildPostgresSubscriptionsSql(limit), cancel, defaultDbaLimits(), errorOut);
    if (!res.error.isEmpty() || res.cancelled)
        return {};
    return parsePostgresPubSub(res, QStringLiteral("SUBSCRIPTION"));
}

QVector<PostgresReplicationSlotEntry> fetchPostgresReplicationSlots(
    const ConnectionProfile &profile,
    int limit,
    const Cancellation &cancel,
    QString *errorOut) {
    const QueryResult res = runBoundedQuery(
        profile, buildPostgresReplicationSlotsSql(limit), cancel, defaultDbaLimits(), errorOut);
    if (!res.error.isEmpty() || res.cancelled)
        return {};
    return parsePostgresReplicationSlots(res);
}

QVector<PostgresExtensionEntry> fetchPostgresExtensions(
    const ConnectionProfile &profile,
    int limit,
    const Cancellation &cancel,
    QString *errorOut) {
    const QueryResult res = runBoundedQuery(
        profile, buildPostgresExtensionsSql(limit), cancel, defaultDbaLimits(), errorOut);
    if (!res.error.isEmpty() || res.cancelled)
        return {};
    return parsePostgresExtensions(res);
}

QueryResult executePostgresDbaSql(
    const ConnectionProfile &profile,
    const QString &sql,
    const Cancellation &cancel,
    QueryLimits limits) {
    if (sql.trimmed().isEmpty()) {
        QueryResult err;
        err.error = trText(QStringLiteral("SQL 语句不能为空"));
        return err;
    }
    return runBoundedQuery(profile, sql, cancel, limits, nullptr);
}

} // namespace quesail
