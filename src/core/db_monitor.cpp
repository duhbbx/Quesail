#include "cassandra_monitor.hpp"
#include "quesail/db_monitor.hpp"
#include "quesail/i18n.hpp"
#include "quesail/mariadb_table_features.hpp"
#include "quesail/metadata_capabilities.hpp"

#include <QDateTime>
#include <QHash>
#include <QPair>
#include <QRegularExpression>
#include <QSet>

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace quesail {
namespace {

constexpr int kMaxMonitorRows = 500;
constexpr qint64 kMaxMonitorBytes = 8 * 1024 * 1024;
constexpr int kMaxMonitorCellBytes = 16 * 1024;
constexpr int kMaxSqlChars = 16384;
constexpr int kMaxTreeDepth = 256;

enum class MonitorFamily {
    Unsupported,
    MySql,
    Postgres,
    SqlServer,
    Oracle,
    Firebird,
    Sqlite,
    Cassandra,
};

MonitorFamily monitorFamily(DatabaseKind kind) {
    if (isMySqlFamily(kind))
        return MonitorFamily::MySql;
    if (usesPostgresCompatibleSql(kind) || kind == DatabaseKind::CustomPostgres ||
        isDistributedPostgres(kind) || isStreamingSql(kind) ||
        kind == DatabaseKind::Hologres || kind == DatabaseKind::Redshift) {
        return MonitorFamily::Postgres;
    }
    if (kind == DatabaseKind::SQLServer)
        return MonitorFamily::SqlServer;
    if (usesOracleSql(kind) || kind == DatabaseKind::Dameng)
        return MonitorFamily::Oracle;
    if (kind == DatabaseKind::Firebird)
        return MonitorFamily::Firebird;
    if (kind == DatabaseKind::SQLite || usesRemoteSqliteDialect(kind))
        return MonitorFamily::Sqlite;
    if (isCqlFamily(kind))
        return MonitorFamily::Cassandra;
    return MonitorFamily::Unsupported;
}

QueryLimits monitorQueryLimits() {
    QueryLimits limits;
    limits.maxRows = kMaxMonitorRows;
    limits.maxBytes = kMaxMonitorBytes;
    limits.maxCellBytes = kMaxMonitorCellBytes;
    return limits;
}

QString boundSql(const QString &text) {
    if (text.size() <= kMaxSqlChars)
        return text;
    return text.left(kMaxSqlChars);
}

int findColumn(const QueryResult &result, const QString &name, int fallback = -1) {
    for (int i = 0; i < result.columns.size(); ++i) {
        if (result.columns[i].compare(name, Qt::CaseInsensitive) == 0)
            return i;
    }
    return (fallback >= 0 && fallback < result.columns.size()) ? fallback : -1;
}

QString cellText(const QVector<QVariant> &row, int index) {
    if (index < 0 || index >= row.size())
        return {};
    const QVariant &value = row[index];
    if (!value.isValid() || value.isNull())
        return {};
    return value.toString();
}

qint64 cellInt64(const QVector<QVariant> &row, int index, qint64 fallback = 0) {
    if (index < 0 || index >= row.size())
        return fallback;
    const QVariant &value = row[index];
    if (!value.isValid() || value.isNull())
        return fallback;
    bool ok = false;
    const qint64 asInt = value.toLongLong(&ok);
    if (ok)
        return asInt;
    const double asDouble = value.toDouble(&ok);
    if (ok)
        return qRound64(asDouble);
    return fallback;
}

double cellDouble(const QVector<QVariant> &row, int index, double fallback = 0.0) {
    if (index < 0 || index >= row.size())
        return fallback;
    const QVariant &value = row[index];
    if (!value.isValid() || value.isNull())
        return fallback;
    bool ok = false;
    const double d = value.toDouble(&ok);
    return ok ? d : fallback;
}

bool checkCancelled(const Cancellation &cancel) {
    return cancel && cancel->load();
}

QueryResult runMonitorQuery(Database &db, const QString &sql, const Cancellation &cancel,
                            const QString &section, QStringList &warnings, bool *cancelledOut) {
    if (sql.isEmpty())
        return {};
    if (checkCancelled(cancel)) {
        if (cancelledOut)
            *cancelledOut = true;
        return {};
    }
    try {
        QueryResult res = db.execute(sql, monitorQueryLimits(), cancel);
        if (res.cancelled || checkCancelled(cancel)) {
            if (cancelledOut)
                *cancelledOut = true;
            return {};
        }
        if (!res.error.isEmpty()) {
            warnings.append(QStringLiteral("%1: %2").arg(section, res.error));
            return {};
        }
        return res;
    } catch (const std::exception &ex) {
        if (checkCancelled(cancel)) {
            if (cancelledOut)
                *cancelledOut = true;
            return {};
        }
        warnings.append(QStringLiteral("%1: %2").arg(section, QString::fromUtf8(ex.what())));
        return {};
    }
}

void parseSessionsResult(const QueryResult &res, QVector<DbSessionInfo> &out) {
    const int cId = findColumn(res, QStringLiteral("session_id"), 0);
    const int cUser = findColumn(res, QStringLiteral("user_name"), 1);
    const int cHost = findColumn(res, QStringLiteral("host"), 2);
    const int cDb = findColumn(res, QStringLiteral("database_name"), 3);
    const int cCmd = findColumn(res, QStringLiteral("command"), 4);
    const int cState = findColumn(res, QStringLiteral("state"), 5);
    const int cDur = findColumn(res, QStringLiteral("duration_ms"), 6);
    const int cWait = findColumn(res, QStringLiteral("wait_event"), 7);
    const int cBlk = findColumn(res, QStringLiteral("blocking_session_id"), 8);
    const int cSql = findColumn(res, QStringLiteral("sql_text"), 9);

    out.reserve(res.rows.size());
    for (const auto &row : res.rows) {
        DbSessionInfo info;
        info.sessionId = cellText(row, cId).trimmed();
        info.user = cellText(row, cUser).trimmed();
        info.host = cellText(row, cHost).trimmed();
        info.database = cellText(row, cDb).trimmed();
        info.command = cellText(row, cCmd).trimmed();
        info.state = cellText(row, cState).trimmed();
        info.durationMs = qMax<qint64>(0, cellInt64(row, cDur, 0));
        info.waitEvent = cellText(row, cWait).trimmed();
        info.blockingSessionId = cellText(row, cBlk).trimmed();
        info.sqlText = boundSql(cellText(row, cSql));
        out.append(std::move(info));
    }
}

void parseLocksResult(const QueryResult &res, QVector<DbLockEdge> &out) {
    const int cBlocked = findColumn(res, QStringLiteral("blocked_session_id"), 0);
    const int cBlocking = findColumn(res, QStringLiteral("blocking_session_id"), 1);
    const int cRes = findColumn(res, QStringLiteral("wait_resource"), 2);
    const int cType = findColumn(res, QStringLiteral("wait_type"), 3);
    const int cMs = findColumn(res, QStringLiteral("wait_ms"), 4);
    const int cBlockedSql = findColumn(res, QStringLiteral("blocked_sql"), 5);
    const int cBlockingSql = findColumn(res, QStringLiteral("blocking_sql"), 6);

    out.reserve(res.rows.size());
    for (const auto &row : res.rows) {
        DbLockEdge edge;
        edge.blockedSessionId = cellText(row, cBlocked).trimmed();
        edge.blockingSessionId = cellText(row, cBlocking).trimmed();
        edge.waitResource = cellText(row, cRes).trimmed();
        edge.waitType = cellText(row, cType).trimmed();
        edge.waitMs = qMax<qint64>(0, cellInt64(row, cMs, 0));
        edge.blockedSql = boundSql(cellText(row, cBlockedSql));
        edge.blockingSql = boundSql(cellText(row, cBlockingSql));
        if (!edge.blockedSessionId.isEmpty() && !edge.blockingSessionId.isEmpty())
            out.append(std::move(edge));
    }
}

void parseSlowQueriesResult(const QueryResult &res, QVector<DbSlowQueryEntry> &out) {
    const int cDigest = findColumn(res, QStringLiteral("sql_digest"), 0);
    const int cCount = findColumn(res, QStringLiteral("exec_count"), 1);
    const int cTotal = findColumn(res, QStringLiteral("total_time_ms"), 2);
    const int cMax = findColumn(res, QStringLiteral("max_time_ms"), 3);
    const int cRows = findColumn(res, QStringLiteral("rows_examined"), 4);

    out.reserve(res.rows.size());
    for (const auto &row : res.rows) {
        DbSlowQueryEntry entry;
        entry.sqlDigest = boundSql(cellText(row, cDigest));
        entry.execCount = qMax<qint64>(0, cellInt64(row, cCount, 0));
        entry.totalTimeMs = qMax(0.0, cellDouble(row, cTotal, 0.0));
        entry.maxTimeMs = qMax(0.0, cellDouble(row, cMax, 0.0));
        entry.rowsExamined = qMax<qint64>(0, cellInt64(row, cRows, 0));
        out.append(std::move(entry));
    }
}

void parseMetricsResult(MonitorFamily family, const QueryResult &res, DbMetricSnapshot &metrics) {
    if (res.rows.isEmpty())
        return;

    if (family == MonitorFamily::MySql) {
        const int cName = findColumn(res, QStringLiteral("Variable_name"), 0);
        const int cValue = findColumn(res, QStringLiteral("Value"), 1);
        qint64 questions = -1;
        qint64 uptime = -1;
        qint64 reads = -1;
        qint64 readRequests = -1;
        qint64 lockWaits = 0;

        for (const auto &row : res.rows) {
            const QString key = cellText(row, cName).trimmed();
            const qint64 val = cellInt64(row, cValue, 0);
            if (key.compare(QLatin1String("Threads_connected"), Qt::CaseInsensitive) == 0) {
                metrics.activeConnections = val;
            } else if (key.compare(QLatin1String("Threads_running"), Qt::CaseInsensitive) == 0) {
                metrics.activeQueries = val;
            } else if (key.compare(QLatin1String("Questions"), Qt::CaseInsensitive) == 0) {
                questions = val;
            } else if (key.compare(QLatin1String("Uptime"), Qt::CaseInsensitive) == 0) {
                uptime = val;
            } else if (key.compare(QLatin1String("Innodb_buffer_pool_reads"), Qt::CaseInsensitive) == 0) {
                reads = val;
            } else if (key.compare(QLatin1String("Innodb_buffer_pool_read_requests"), Qt::CaseInsensitive) == 0) {
                readRequests = val;
            } else if (key.compare(QLatin1String("Innodb_row_lock_current_waits"), Qt::CaseInsensitive) == 0) {
                lockWaits = val;
            }
        }
        if (uptime > 0 && questions >= 0)
            metrics.qpsEstimate = static_cast<double>(questions) / static_cast<double>(uptime);
        if (readRequests > 0 && reads >= 0) {
            const double pct = (1.0 - static_cast<double>(reads) / static_cast<double>(readRequests)) * 100.0;
            metrics.bufferHitRatio = qBound(0.0, pct, 100.0);
        }
        if (metrics.blockedSessions == 0 && lockWaits > 0)
            metrics.blockedSessions = lockWaits;
        return;
    }

    const auto &row = res.rows.first();
    if (family == MonitorFamily::Postgres) {
        metrics.activeConnections = cellInt64(row, findColumn(res, QStringLiteral("active_connections"), 0), 0);
        const qint64 blksHit = cellInt64(row, findColumn(res, QStringLiteral("blks_hit"), 2), 0);
        const qint64 blksRead = cellInt64(row, findColumn(res, QStringLiteral("blks_read"), 3), 0);
        if (blksHit + blksRead > 0) {
            const double pct = (static_cast<double>(blksHit) * 100.0) / static_cast<double>(blksHit + blksRead);
            metrics.bufferHitRatio = qBound(0.0, pct, 100.0);
        }
        return;
    }

    if (family == MonitorFamily::SqlServer) {
        metrics.activeConnections = cellInt64(row, findColumn(res, QStringLiteral("active_connections"), 0), 0);
        metrics.activeQueries = cellInt64(row, findColumn(res, QStringLiteral("active_queries"), 1), 0);
        metrics.blockedSessions = cellInt64(row, findColumn(res, QStringLiteral("blocked_sessions"), 2), 0);
        const double num = cellDouble(row, findColumn(res, QStringLiteral("hit_ratio_num"), 3), -1.0);
        const double den = cellDouble(row, findColumn(res, QStringLiteral("hit_ratio_den"), 4), 0.0);
        if (num >= 0.0 && den > 0.0)
            metrics.bufferHitRatio = qBound(0.0, (num / den) * 100.0, 100.0);
        return;
    }

    if (family == MonitorFamily::Oracle) {
        metrics.activeConnections = cellInt64(row, findColumn(res, QStringLiteral("active_connections"), 0), 0);
        metrics.activeQueries = cellInt64(row, findColumn(res, QStringLiteral("active_queries"), 1), 0);
        metrics.blockedSessions = cellInt64(row, findColumn(res, QStringLiteral("blocked_sessions"), 2), 0);
        const qint64 logicalReads = cellInt64(row, findColumn(res, QStringLiteral("logical_reads"), 3), 0);
        const qint64 physicalReads = cellInt64(row, findColumn(res, QStringLiteral("physical_reads"), 4), 0);
        if (logicalReads > 0) {
            const double pct = (1.0 - static_cast<double>(physicalReads) / static_cast<double>(logicalReads)) * 100.0;
            metrics.bufferHitRatio = qBound(0.0, pct, 100.0);
        }
    }
}

bool isSessionRunning(const DbSessionInfo &session) {
    const QString cmd = session.command.trimmed().toLower();
    const QString st = session.state.trimmed().toLower();
    if (st == QLatin1String("active") || st == QLatin1String("running"))
        return true;
    if (cmd == QLatin1String("sleep") || cmd == QLatin1String("sleeping") ||
        cmd == QLatin1String("daemon") || st == QLatin1String("idle") ||
        st == QLatin1String("inactive")) {
        return false;
    }
    return !session.sqlText.trimmed().isEmpty();
}

void buildNodeChildren(const QString &sessionId,
                       const QHash<QString, QVector<DbLockEdge>> &childrenMap,
                       const QHash<QString, QString> &sessionSql,
                       QSet<QString> &ancestors,
                       QSet<QString> &visitedGlobal,
                       DbBlockingNode &node,
                       int depth) {
    visitedGlobal.insert(sessionId);
    if (depth >= kMaxTreeDepth)
        return;

    const auto it = childrenMap.constFind(sessionId);
    if (it == childrenMap.constEnd())
        return;

    for (const auto &edge : it.value()) {
        DbBlockingNode child;
        child.sessionId = edge.blockedSessionId;
        child.waitResource = edge.waitResource;
        child.waitType = edge.waitType;
        child.waitMs = edge.waitMs;
        child.sqlText = !edge.blockedSql.isEmpty() ? edge.blockedSql : sessionSql.value(edge.blockedSessionId);

        if (ancestors.contains(edge.blockedSessionId)) {
            child.cycleDetected = true;
            node.children.append(std::move(child));
            continue;
        }

        ancestors.insert(edge.blockedSessionId);
        buildNodeChildren(edge.blockedSessionId, childrenMap, sessionSql, ancestors, visitedGlobal, child, depth + 1);
        ancestors.remove(edge.blockedSessionId);
        node.children.append(std::move(child));
    }
}

void collectSqliteSnapshot(Database &db, const Cancellation &cancel, DbMonitorSnapshot &snapshot) {
    const QueryResult dbList = runMonitorQuery(db, QStringLiteral("PRAGMA database_list"), cancel,
                                               QStringLiteral("SQLite 数据库列表"), snapshot.warnings,
                                               &snapshot.cancelled);
    if (snapshot.cancelled)
        return;

    const int cSeq = findColumn(dbList, QStringLiteral("seq"), 0);
    const int cName = findColumn(dbList, QStringLiteral("name"), 1);
    const int cFile = findColumn(dbList, QStringLiteral("file"), 2);
    for (const auto &row : dbList.rows) {
        DbSessionInfo info;
        info.sessionId = cellText(row, cSeq).trimmed();
        if (info.sessionId.isEmpty())
            info.sessionId = QString::number(snapshot.sessions.size());
        info.user = QStringLiteral("sqlite");
        const QString file = cellText(row, cFile).trimmed();
        info.host = file.isEmpty() ? QStringLiteral(":memory:") : file;
        info.database = cellText(row, cName).trimmed();
        info.command = QStringLiteral("ATTACHED");
        info.state = QStringLiteral("open");
        info.sqlText = QStringLiteral("PRAGMA database_list");
        snapshot.sessions.append(std::move(info));
    }

    const QueryResult pageCountRes = runMonitorQuery(db, QStringLiteral("PRAGMA page_count"), cancel,
                                                     QStringLiteral("SQLite 页统计"), snapshot.warnings,
                                                     &snapshot.cancelled);
    if (snapshot.cancelled)
        return;

    const QueryResult cacheSizeRes = runMonitorQuery(db, QStringLiteral("PRAGMA cache_size"), cancel,
                                                     QStringLiteral("SQLite 缓存配置"), snapshot.warnings,
                                                     &snapshot.cancelled);
    if (snapshot.cancelled)
        return;

    qint64 pageCount = 0;
    if (!pageCountRes.rows.isEmpty())
        pageCount = cellInt64(pageCountRes.rows.first(), 0, 0);
    qint64 cacheSize = 0;
    if (!cacheSizeRes.rows.isEmpty())
        cacheSize = cellInt64(cacheSizeRes.rows.first(), 0, 0);
    Q_UNUSED(pageCount);
    Q_UNUSED(cacheSize);

    snapshot.metrics.activeConnections = qMax<qint64>(1, snapshot.sessions.size());
    snapshot.metrics.activeQueries = 0;
    snapshot.metrics.blockedSessions = 0;
    snapshot.metrics.bufferHitRatio = -1.0;
}

} // namespace

namespace {

struct MonitorFamilySpec {
    MonitorFamily family;
    bool supportsKill;
    const char *sessionsSql;
    const char *sessionsGaussSql;
    const char *locksSql;
    const char *locksGaussSql;
    const char *metricsSql;
    const char *slowSql;
    const char *slowGaussSql;
};

constexpr MonitorFamilySpec kMonitorFamilySpecs[] = {
    {
        MonitorFamily::MySql, true,
        "SELECT CAST(ID AS CHAR) AS session_id, COALESCE(USER, '') AS user_name, COALESCE(HOST, '') AS host, "
        "COALESCE(DB, '') AS database_name, COALESCE(COMMAND, '') AS command, COALESCE(STATE, '') AS state, "
        "COALESCE(TIME, 0) * 1000 AS duration_ms, '' AS wait_event, '' AS blocking_session_id, "
        "COALESCE(INFO, '') AS sql_text FROM information_schema.PROCESSLIST ORDER BY TIME DESC LIMIT 500",
        nullptr,
        "SELECT CAST(r.trx_mysql_thread_id AS CHAR) AS blocked_session_id, "
        "CAST(b.trx_mysql_thread_id AS CHAR) AS blocking_session_id, "
        "COALESCE(CONCAT(dl.OBJECT_SCHEMA, '.', dl.OBJECT_NAME, ' ', dl.LOCK_MODE), 'InnoDB Lock') AS wait_resource, "
        "COALESCE(dl.LOCK_TYPE, 'RECORD') AS wait_type, "
        "GREATEST(0, COALESCE(TIMESTAMPDIFF(SECOND, r.trx_wait_started, NOW()), 0) * 1000) AS wait_ms, "
        "COALESCE(r.trx_query, '') AS blocked_sql, COALESCE(b.trx_query, p.INFO, '') AS blocking_sql "
        "FROM performance_schema.data_lock_waits w "
        "JOIN information_schema.INNODB_TRX r ON r.trx_id = w.REQUESTING_ENGINE_TRANSACTION_ID "
        "JOIN information_schema.INNODB_TRX b ON b.trx_id = w.BLOCKING_ENGINE_TRANSACTION_ID "
        "LEFT JOIN performance_schema.data_locks dl ON dl.ENGINE_LOCK_ID = w.REQUESTING_ENGINE_LOCK_ID "
        "LEFT JOIN information_schema.PROCESSLIST p ON p.ID = b.trx_mysql_thread_id LIMIT 500",
        nullptr,
        "SHOW GLOBAL STATUS WHERE Variable_name IN ("
        "'Threads_connected', 'Threads_running', 'Questions', 'Uptime', "
        "'Innodb_buffer_pool_reads', 'Innodb_buffer_pool_read_requests', 'Innodb_row_lock_current_waits')",
        "SELECT COALESCE(DIGEST_TEXT, '') AS sql_digest, COUNT_STAR AS exec_count, "
        "ROUND(SUM_TIMER_WAIT / 1000000000.0, 2) AS total_time_ms, "
        "ROUND(MAX_TIMER_WAIT / 1000000000.0, 2) AS max_time_ms, SUM_ROWS_EXAMINED AS rows_examined "
        "FROM performance_schema.events_statements_summary_by_digest "
        "WHERE DIGEST_TEXT IS NOT NULL ORDER BY SUM_TIMER_WAIT DESC LIMIT 50",
        nullptr,
    },
    {
        MonitorFamily::Postgres, true,
        "SELECT CAST(pid AS TEXT) AS session_id, COALESCE(usename, '') AS user_name, "
        "COALESCE(host(client_addr), 'local') AS host, COALESCE(datname, '') AS database_name, "
        "COALESCE(backend_type, '') AS command, COALESCE(state, '') AS state, "
        "CASE WHEN state = 'active' AND query_start IS NOT NULL "
        "THEN GREATEST(0, CAST(EXTRACT(EPOCH FROM (clock_timestamp() - query_start)) * 1000 AS BIGINT)) "
        "ELSE 0 END AS duration_ms, "
        "COALESCE(NULLIF(CONCAT_WS(':', wait_event_type, wait_event), ''), '') AS wait_event, "
        "COALESCE(CAST((pg_blocking_pids(pid))[1] AS TEXT), '') AS blocking_session_id, "
        "COALESCE(query, '') AS sql_text FROM pg_stat_activity ORDER BY duration_ms DESC, pid ASC LIMIT 500",
        "SELECT CAST(pid AS TEXT) AS session_id, COALESCE(usename, '') AS user_name, "
        "COALESCE(host(client_addr), 'local') AS host, COALESCE(datname, '') AS database_name, "
        "COALESCE(application_name, '') AS command, COALESCE(state, '') AS state, "
        "CASE WHEN state = 'active' AND query_start IS NOT NULL "
        "THEN GREATEST(0, CAST(EXTRACT(EPOCH FROM (clock_timestamp() - query_start)) * 1000 AS BIGINT)) "
        "ELSE 0 END AS duration_ms, CASE WHEN waiting THEN 'Lock' ELSE '' END AS wait_event, "
        "'' AS blocking_session_id, COALESCE(query, '') AS sql_text "
        "FROM pg_stat_activity ORDER BY duration_ms DESC, pid ASC LIMIT 500",
        "SELECT CAST(blocked.pid AS TEXT) AS blocked_session_id, CAST(blocker_pid AS TEXT) AS blocking_session_id, "
        "COALESCE(l.locktype || COALESCE(':' || l.relation::regclass::text, ''), 'lock') AS wait_resource, "
        "COALESCE(l.mode, COALESCE(blocked.wait_event, 'Lock')) AS wait_type, "
        "CASE WHEN blocked.state_change IS NOT NULL "
        "THEN GREATEST(0, CAST(EXTRACT(EPOCH FROM (clock_timestamp() - blocked.state_change)) * 1000 AS BIGINT)) "
        "ELSE 0 END AS wait_ms, COALESCE(blocked.query, '') AS blocked_sql, "
        "COALESCE(blocker.query, '') AS blocking_sql "
        "FROM pg_stat_activity blocked "
        "CROSS JOIN LATERAL unnest(pg_blocking_pids(blocked.pid)) AS blocker_pid "
        "LEFT JOIN pg_stat_activity blocker ON blocker.pid = blocker_pid "
        "LEFT JOIN LATERAL (SELECT locktype, mode, relation FROM pg_locks "
        "WHERE pid = blocked.pid AND NOT granted LIMIT 1) l ON true LIMIT 500",
        "SELECT CAST(bl.pid AS TEXT) AS blocked_session_id, CAST(kl.pid AS TEXT) AS blocking_session_id, "
        "COALESCE(bl.locktype || COALESCE(':' || c.relname, ''), 'lock') AS wait_resource, "
        "COALESCE(bl.mode, 'Lock') AS wait_type, "
        "CASE WHEN ba.state_change IS NOT NULL "
        "THEN GREATEST(0, CAST(EXTRACT(EPOCH FROM (clock_timestamp() - ba.state_change)) * 1000 AS BIGINT)) "
        "ELSE 0 END AS wait_ms, COALESCE(ba.query, '') AS blocked_sql, COALESCE(ka.query, '') AS blocking_sql "
        "FROM pg_locks bl JOIN pg_stat_activity ba ON ba.pid = bl.pid "
        "JOIN pg_locks kl ON kl.locktype = bl.locktype "
        "AND kl.database IS NOT DISTINCT FROM bl.database "
        "AND kl.relation IS NOT DISTINCT FROM bl.relation "
        "AND kl.page IS NOT DISTINCT FROM bl.page "
        "AND kl.tuple IS NOT DISTINCT FROM bl.tuple "
        "AND kl.virtualxid IS NOT DISTINCT FROM bl.virtualxid "
        "AND kl.transactionid IS NOT DISTINCT FROM bl.transactionid "
        "AND kl.classid IS NOT DISTINCT FROM bl.classid "
        "AND kl.objid IS NOT DISTINCT FROM bl.objid "
        "AND kl.objsubid IS NOT DISTINCT FROM bl.objsubid "
        "AND kl.pid <> bl.pid AND kl.granted "
        "JOIN pg_stat_activity ka ON ka.pid = kl.pid "
        "LEFT JOIN pg_class c ON c.oid = bl.relation WHERE NOT bl.granted LIMIT 500",
        "SELECT COALESCE(SUM(numbackends), 0) AS active_connections, "
        "COALESCE(SUM(xact_commit + xact_rollback), 0) AS total_xacts, "
        "COALESCE(SUM(blks_hit), 0) AS blks_hit, COALESCE(SUM(blks_read), 0) AS blks_read "
        "FROM pg_stat_database",
        "SELECT COALESCE(query, '') AS sql_digest, calls AS exec_count, "
        "ROUND(CAST(total_exec_time AS NUMERIC), 2) AS total_time_ms, "
        "ROUND(CAST(max_exec_time AS NUMERIC), 2) AS max_time_ms, COALESCE(rows, 0) AS rows_examined "
        "FROM pg_stat_statements ORDER BY total_exec_time DESC LIMIT 50",
        "SELECT COALESCE(query, '') AS sql_digest, n_calls AS exec_count, "
        "ROUND(CAST(total_elapse_time / 1000.0 AS NUMERIC), 2) AS total_time_ms, "
        "ROUND(CAST(CASE WHEN n_calls > 0 THEN (total_elapse_time / 1000.0) / n_calls ELSE 0 END AS NUMERIC), 2) AS max_time_ms, "
        "COALESCE(n_returned_rows, 0) AS rows_examined "
        "FROM dbe_perf.statement WHERE n_calls > 0 ORDER BY total_elapse_time DESC LIMIT 50",
    },
    {
        MonitorFamily::SqlServer, true,
        "SELECT TOP 500 CAST(s.session_id AS NVARCHAR(32)) AS session_id, COALESCE(s.login_name, N'') AS user_name, "
        "COALESCE(s.host_name, N'') AS host, COALESCE(DB_NAME(COALESCE(r.database_id, s.database_id)), N'') AS database_name, "
        "COALESCE(r.command, N'SLEEPING') AS command, COALESCE(r.status, s.status, N'') AS state, "
        "CAST(COALESCE(r.total_elapsed_time, 0) AS BIGINT) AS duration_ms, COALESCE(r.wait_type, N'') AS wait_event, "
        "CASE WHEN COALESCE(r.blocking_session_id, 0) > 0 "
        "THEN CAST(r.blocking_session_id AS NVARCHAR(32)) ELSE N'' END AS blocking_session_id, "
        "COALESCE(t.text, N'') AS sql_text FROM sys.dm_exec_sessions s "
        "LEFT JOIN sys.dm_exec_requests r ON s.session_id = r.session_id "
        "OUTER APPLY sys.dm_exec_sql_text(r.sql_handle) t "
        "WHERE s.is_user_process = 1 ORDER BY duration_ms DESC, s.session_id ASC",
        nullptr,
        "SELECT TOP 500 CAST(r.session_id AS NVARCHAR(32)) AS blocked_session_id, "
        "CAST(r.blocking_session_id AS NVARCHAR(32)) AS blocking_session_id, "
        "COALESCE(wt.resource_description, N'') AS wait_resource, "
        "COALESCE(r.wait_type, wt.wait_type, N'') AS wait_type, "
        "CAST(COALESCE(wt.wait_duration_ms, r.wait_time, 0) AS BIGINT) AS wait_ms, "
        "COALESCE(bt.text, N'') AS blocked_sql, COALESCE(lt.text, N'') AS blocking_sql "
        "FROM sys.dm_exec_requests r "
        "LEFT JOIN sys.dm_os_waiting_tasks wt ON wt.session_id = r.session_id "
        "LEFT JOIN sys.dm_exec_requests lr ON lr.session_id = r.blocking_session_id "
        "OUTER APPLY sys.dm_exec_sql_text(r.sql_handle) bt "
        "OUTER APPLY sys.dm_exec_sql_text(lr.sql_handle) lt WHERE r.blocking_session_id > 0",
        nullptr,
        "SELECT (SELECT COUNT(*) FROM sys.dm_exec_sessions WHERE is_user_process = 1) AS active_connections, "
        "(SELECT COUNT(*) FROM sys.dm_exec_requests WHERE session_id > 50 AND status <> N'background') AS active_queries, "
        "(SELECT COUNT(*) FROM sys.dm_exec_requests WHERE blocking_session_id > 0) AS blocked_sessions, "
        "(SELECT TOP 1 CAST(cntr_value AS FLOAT) FROM sys.dm_os_performance_counters "
        "WHERE counter_name = N'Buffer cache hit ratio') AS hit_ratio_num, "
        "(SELECT TOP 1 CAST(cntr_value AS FLOAT) FROM sys.dm_os_performance_counters "
        "WHERE counter_name = N'Buffer cache hit ratio base') AS hit_ratio_den",
        "SELECT TOP 50 COALESCE(SUBSTRING(t.text, (qs.statement_start_offset / 2) + 1, "
        "((CASE qs.statement_end_offset WHEN -1 THEN DATALENGTH(t.text) "
        "ELSE qs.statement_end_offset END - qs.statement_start_offset) / 2) + 1), t.text, N'') AS sql_digest, "
        "qs.execution_count AS exec_count, CAST(qs.total_elapsed_time / 1000.0 AS FLOAT) AS total_time_ms, "
        "CAST(qs.max_elapsed_time / 1000.0 AS FLOAT) AS max_time_ms, qs.total_logical_reads AS rows_examined "
        "FROM sys.dm_exec_query_stats qs CROSS APPLY sys.dm_exec_sql_text(qs.sql_handle) t "
        "ORDER BY qs.total_elapsed_time DESC",
        nullptr,
    },
    {
        MonitorFamily::Oracle, true,
        "SELECT * FROM (SELECT TO_CHAR(s.sid) || ',' || TO_CHAR(s.serial#) AS session_id, "
        "NVL(s.username, '') AS user_name, NVL(s.machine, '') AS host, NVL(s.schemaname, '') AS database_name, "
        "NVL(TO_CHAR(s.command), '') AS command, NVL(s.status, '') AS state, "
        "NVL(s.last_call_et, 0) * 1000 AS duration_ms, NVL(s.event, '') AS wait_event, "
        "CASE WHEN s.blocking_session IS NOT NULL THEN TO_CHAR(s.blocking_session) ELSE '' END AS blocking_session_id, "
        "NVL(q.sql_text, '') AS sql_text FROM v$session s "
        "LEFT JOIN v$sql q ON s.sql_id = q.sql_id AND s.sql_child_number = q.child_number "
        "WHERE s.type = 'USER' ORDER BY NVL(s.last_call_et, 0) DESC) WHERE ROWNUM <= 500",
        nullptr,
        "SELECT * FROM (SELECT TO_CHAR(w.sid) || ',' || TO_CHAR(w.serial#) AS blocked_session_id, "
        "TO_CHAR(b.sid) || ',' || TO_CHAR(b.serial#) AS blocking_session_id, "
        "NVL(w.event, 'Lock') AS wait_resource, NVL(w.wait_class, 'Application') AS wait_type, "
        "NVL(w.seconds_in_wait, 0) * 1000 AS wait_ms, NVL(wq.sql_text, '') AS blocked_sql, "
        "NVL(bq.sql_text, '') AS blocking_sql FROM v$session w JOIN v$session b ON w.blocking_session = b.sid "
        "LEFT JOIN v$sql wq ON w.sql_id = wq.sql_id AND w.sql_child_number = wq.child_number "
        "LEFT JOIN v$sql bq ON b.sql_id = bq.sql_id AND b.sql_child_number = bq.child_number "
        "WHERE w.blocking_session IS NOT NULL) WHERE ROWNUM <= 500",
        nullptr,
        "SELECT (SELECT COUNT(*) FROM v$session WHERE type = 'USER') AS active_connections, "
        "(SELECT COUNT(*) FROM v$session WHERE type = 'USER' AND status = 'ACTIVE') AS active_queries, "
        "(SELECT COUNT(*) FROM v$session WHERE blocking_session IS NOT NULL) AS blocked_sessions, "
        "(SELECT NVL(SUM(value), 0) FROM v$sysstat WHERE name IN ('db block gets', 'consistent gets')) AS logical_reads, "
        "(SELECT NVL(SUM(value), 0) FROM v$sysstat WHERE name = 'physical reads') AS physical_reads FROM dual",
        "SELECT * FROM (SELECT NVL(sql_text, '') AS sql_digest, NVL(executions, 0) AS exec_count, "
        "ROUND(NVL(elapsed_time, 0) / 1000.0, 2) AS total_time_ms, "
        "ROUND(NVL(elapsed_time, 0) / GREATEST(NVL(executions, 1), 1) / 1000.0, 2) AS max_time_ms, "
        "NVL(rows_processed, 0) AS rows_examined FROM v$sql WHERE executions > 0 ORDER BY elapsed_time DESC) WHERE ROWNUM <= 50",
        nullptr,
    },
    {
        MonitorFamily::Firebird, true,
        "SELECT FIRST 500 CAST(a.MON$ATTACHMENT_ID AS VARCHAR(32)) AS session_id, "
        "COALESCE(TRIM(TRAILING FROM a.MON$USER), '') AS user_name, "
        "COALESCE(TRIM(TRAILING FROM a.MON$REMOTE_ADDRESS), '') AS host, "
        "COALESCE(TRIM(TRAILING FROM a.MON$ROLE), '') AS database_name, "
        "COALESCE(TRIM(TRAILING FROM a.MON$REMOTE_PROCESS), '') AS command, "
        "CASE WHEN a.MON$STATE = 1 THEN 'ACTIVE' ELSE 'IDLE' END AS state, "
        "0 AS duration_ms, '' AS wait_event, '' AS blocking_session_id, "
        "COALESCE(TRIM(TRAILING FROM CAST(SUBSTRING(s.MON$SQL_TEXT FROM 1 FOR 4000) AS VARCHAR(4000))), '') AS sql_text "
        "FROM MON$ATTACHMENTS a "
        "LEFT JOIN MON$STATEMENTS s ON s.MON$ATTACHMENT_ID = a.MON$ATTACHMENT_ID AND s.MON$STATE = 1 "
        "ORDER BY a.MON$STATE DESC, a.MON$ATTACHMENT_ID ASC",
        nullptr,
        "SELECT FIRST 500 CAST(t.MON$ATTACHMENT_ID AS VARCHAR(32)) AS blocked_session_id, "
        "'' AS blocking_session_id, 'TX #' || CAST(t.MON$TRANSACTION_ID AS VARCHAR(32)) AS wait_resource, "
        "CASE t.MON$ISOLATION_MODE WHEN 0 THEN 'CONSISTENCY' WHEN 1 THEN 'CONCURRENCY' "
        "WHEN 2 THEN 'READ COMMITTED REC_VER' WHEN 3 THEN 'READ COMMITTED NO_REC_VER' "
        "ELSE 'TRANSACTION' END AS wait_type, 0 AS wait_ms, '' AS blocked_sql, '' AS blocking_sql "
        "FROM MON$TRANSACTIONS t WHERE t.MON$STATE = 1 ORDER BY t.MON$TRANSACTION_ID ASC",
        nullptr,
        "SELECT (SELECT COUNT(*) FROM MON$ATTACHMENTS) AS active_connections, "
        "(SELECT COUNT(*) FROM MON$ATTACHMENTS WHERE MON$STATE = 1) AS active_queries, "
        "(SELECT COUNT(*) FROM MON$TRANSACTIONS WHERE MON$STATE = 1) AS blocked_sessions, "
        "(SELECT COALESCE(MON$PAGE_FETCHES, 0) FROM MON$IO_STATS WHERE MON$STAT_GROUP = 0) AS logical_reads, "
        "(SELECT COALESCE(MON$PAGE_READS, 0) FROM MON$IO_STATS WHERE MON$STAT_GROUP = 0) AS physical_reads FROM RDB$DATABASE",
        "SELECT FIRST 50 COALESCE(TRIM(TRAILING FROM CAST(SUBSTRING(s.MON$SQL_TEXT FROM 1 FOR 4000) AS VARCHAR(4000))), '') AS sql_digest, "
        "1 AS exec_count, 0 AS total_time_ms, 0 AS max_time_ms, 0 AS rows_examined "
        "FROM MON$STATEMENTS s WHERE s.MON$SQL_TEXT IS NOT NULL ORDER BY s.MON$TIMESTAMP DESC",
        nullptr,
    },
    {
        MonitorFamily::Sqlite, false,
        "PRAGMA database_list",
        nullptr,
        nullptr,
        nullptr,
        "SELECT (SELECT page_count FROM pragma_page_count) AS page_count, "
        "(SELECT cache_size FROM pragma_cache_size) AS cache_size",
        nullptr,
        nullptr,
    },
    {
        MonitorFamily::Cassandra, false,
        "SELECT JSON address,port,username,driver_name,driver_version,connection_stage,request_count,ssl_enabled FROM system_views.clients",
        nullptr,
        nullptr,
        nullptr,
        "SELECT JSON p99th_ms FROM system_views.coordinator_read_latency",
        nullptr,
        nullptr,
    },
};

const MonitorFamilySpec *findMonitorFamilySpec(DatabaseKind kind) {
    const MonitorFamily fam = monitorFamily(kind);
    for (const auto &spec : kMonitorFamilySpecs) {
        if (spec.family == fam)
            return &spec;
    }
    return nullptr;
}

QString pickMonitorSql(DatabaseKind kind, const char *baseSql, const char *gaussSql) {
    const char *chosen = (gaussSql && usesGaussCatalog(kind)) ? gaussSql : baseSql;
    return chosen ? QString::fromUtf8(chosen) : QString{};
}

} // namespace

bool supportsDbMonitor(DatabaseKind kind) {
    return monitorFamily(kind) != MonitorFamily::Unsupported;
}

bool supportsSessionTermination(DatabaseKind kind) {
    const auto *spec = findMonitorFamilySpec(kind);
    return spec && spec->supportsKill;
}

QString sessionsQuerySql(DatabaseKind kind, const QString &serverVersion) {
    if (kind == DatabaseKind::PostgreSQL && !serverVersion.trimmed().isEmpty()) {
        static const VersionedSqlVariant kPgSessionsVariants[] = {
            {0, 0, 0, 9, 5, 99,
             "SELECT CAST(pid AS TEXT) AS session_id, COALESCE(usename, '') AS user_name, "
             "COALESCE(host(client_addr), 'local') AS host, COALESCE(datname, '') AS database_name, "
             "COALESCE(application_name, '') AS command, COALESCE(state, '') AS state, "
             "CASE WHEN state = 'active' AND query_start IS NOT NULL "
             "THEN GREATEST(0, CAST(EXTRACT(EPOCH FROM (clock_timestamp() - query_start)) * 1000 AS BIGINT)) "
             "ELSE 0 END AS duration_ms, CASE WHEN waiting THEN 'Lock' ELSE '' END AS wait_event, "
             "'' AS blocking_session_id, COALESCE(query, '') AS sql_text "
             "FROM pg_stat_activity ORDER BY duration_ms DESC, pid ASC LIMIT 500"},
            {9, 6, 0, 9, 99, 99,
             "SELECT CAST(pid AS TEXT) AS session_id, COALESCE(usename, '') AS user_name, "
             "COALESCE(host(client_addr), 'local') AS host, COALESCE(datname, '') AS database_name, "
             "COALESCE(application_name, '') AS command, COALESCE(state, '') AS state, "
             "CASE WHEN state = 'active' AND query_start IS NOT NULL "
             "THEN GREATEST(0, CAST(EXTRACT(EPOCH FROM (clock_timestamp() - query_start)) * 1000 AS BIGINT)) "
             "ELSE 0 END AS duration_ms, "
             "COALESCE(NULLIF(CONCAT_WS(':', wait_event_type, wait_event), ''), '') AS wait_event, "
             "COALESCE(CAST((pg_blocking_pids(pid))[1] AS TEXT), '') AS blocking_session_id, "
             "COALESCE(query, '') AS sql_text FROM pg_stat_activity ORDER BY duration_ms DESC, pid ASC LIMIT 500"},
            {10, 0, 0, -1, -1, -1,
             "SELECT CAST(pid AS TEXT) AS session_id, COALESCE(usename, '') AS user_name, "
             "COALESCE(host(client_addr), 'local') AS host, COALESCE(datname, '') AS database_name, "
             "COALESCE(backend_type, '') AS command, COALESCE(state, '') AS state, "
             "CASE WHEN state = 'active' AND query_start IS NOT NULL "
             "THEN GREATEST(0, CAST(EXTRACT(EPOCH FROM (clock_timestamp() - query_start)) * 1000 AS BIGINT)) "
             "ELSE 0 END AS duration_ms, "
             "COALESCE(NULLIF(CONCAT_WS(':', wait_event_type, wait_event), ''), '') AS wait_event, "
             "COALESCE(CAST((pg_blocking_pids(pid))[1] AS TEXT), '') AS blocking_session_id, "
             "COALESCE(query, '') AS sql_text FROM pg_stat_activity ORDER BY duration_ms DESC, pid ASC LIMIT 500"},
        };
        const ParsedServerVersion ver = parseServerVersion(kind, serverVersion);
        return selectVersionedMetadataSql(ver, kPgSessionsVariants,
                                          int(sizeof(kPgSessionsVariants) / sizeof(kPgSessionsVariants[0])));
    }
    return sessionsQuerySql(kind);
}

QString sessionsQuerySql(DatabaseKind kind) {
    if (kind == DatabaseKind::Dameng) {
        return QStringLiteral(
            "SELECT * FROM (SELECT CAST(S.SESS_ID AS VARCHAR(64)) AS session_id, "
            "COALESCE(S.USER_NAME, '') AS user_name, COALESCE(S.CLNT_IP, '') AS host, "
            "COALESCE(S.CURR_SCH, '') AS database_name, COALESCE(S.STATE, '') AS command, "
            "COALESCE(S.STATE, '') AS state, 0 AS duration_ms, '' AS wait_event, "
            "'' AS blocking_session_id, COALESCE(S.SQL_TEXT, '') AS sql_text "
            "FROM V$SESSIONS S ORDER BY S.STATE DESC) WHERE ROWNUM <= 500");
    }
    const auto *spec = findMonitorFamilySpec(kind);
    return spec ? pickMonitorSql(kind, spec->sessionsSql, spec->sessionsGaussSql) : QString{};
}

QString locksQuerySql(DatabaseKind kind) {
    if (kind == DatabaseKind::Dameng) {
        return QStringLiteral(
            "SELECT * FROM (SELECT CAST(S1.SESS_ID AS VARCHAR(64)) AS blocked_session_id, "
            "CAST(S2.SESS_ID AS VARCHAR(64)) AS blocking_session_id, "
            "CAST(W.ID AS VARCHAR(64)) AS wait_resource, 'TRXWAIT' AS wait_type, "
            "COALESCE(W.WAIT_TIME, 0) AS wait_ms, COALESCE(S1.SQL_TEXT, '') AS blocked_sql, "
            "COALESCE(S2.SQL_TEXT, '') AS blocking_sql FROM V$TRXWAIT W "
            "LEFT JOIN V$SESSIONS S1 ON S1.TRX_ID = W.ID "
            "LEFT JOIN V$SESSIONS S2 ON S2.TRX_ID = W.WAIT_FOR_ID) WHERE ROWNUM <= 500");
    }
    const auto *spec = findMonitorFamilySpec(kind);
    return spec ? pickMonitorSql(kind, spec->locksSql, spec->locksGaussSql) : QString{};
}

QString metricsQuerySql(DatabaseKind kind) {
    if (kind == DatabaseKind::Dameng) {
        return QStringLiteral(
            "SELECT (SELECT COUNT(*) FROM V$SESSIONS) AS active_connections, "
            "(SELECT COUNT(*) FROM V$SESSIONS WHERE UPPER(STATE) = 'ACTIVE') AS active_queries, "
            "(SELECT COUNT(*) FROM V$TRXWAIT) AS blocked_sessions, "
            "0 AS logical_reads, 0 AS physical_reads FROM DUAL");
    }
    const auto *spec = findMonitorFamilySpec(kind);
    return spec && spec->metricsSql ? QString::fromUtf8(spec->metricsSql) : QString{};
}

QString slowQueriesSql(DatabaseKind kind) {
    if (kind == DatabaseKind::Dameng) {
        return QStringLiteral(
            "SELECT * FROM (SELECT COALESCE(SQL_TEXT, '') AS sql_digest, 1 AS exec_count, "
            "COALESCE(TIME_USED, 0) / 1000.0 AS total_time_ms, "
            "COALESCE(TIME_USED, 0) / 1000.0 AS max_time_ms, 0 AS rows_examined "
            "FROM V$SQL_HISTORY ORDER BY TIME_USED DESC) WHERE ROWNUM <= 50");
    }
    const auto *spec = findMonitorFamilySpec(kind);
    return spec ? pickMonitorSql(kind, spec->slowSql, spec->slowGaussSql) : QString{};
}

QString killSessionSql(DatabaseKind kind, const QString &sessionId, bool queryOnly) {
    const QString trimmed = sessionId.trimmed();
    const MonitorFamily family = monitorFamily(kind);

    if (kind == DatabaseKind::Dameng) {
        static const QRegularExpression digitsRe(QStringLiteral("^[0-9]{1,19}$"));
        if (!digitsRe.match(trimmed).hasMatch())
            throw std::invalid_argument("Invalid Dameng session ID");
        bool ok = false;
        const quint64 numericId = trimmed.toULongLong(&ok);
        if (!ok || numericId == 0)
            throw std::invalid_argument("Invalid Dameng session ID");
        return QStringLiteral("CALL SP_CLOSE_SESSION(%1)").arg(trimmed);
    }

    if (family == MonitorFamily::Oracle) {
        static const QRegularExpression oracleRe(QStringLiteral("^[0-9]{1,10},[0-9]{1,10}$"));
        if (!oracleRe.match(trimmed).hasMatch())
            throw std::invalid_argument("Invalid Oracle session ID (expected sid,serial#)");
        const int comma = trimmed.indexOf(QLatin1Char(','));
        bool sidOk = false;
        bool serOk = false;
        const quint64 sid = trimmed.left(comma).toULongLong(&sidOk);
        trimmed.mid(comma + 1).toULongLong(&serOk);
        if (!sidOk || !serOk || sid == 0)
            throw std::invalid_argument("Invalid Oracle session ID");
        return queryOnly ? QStringLiteral("ALTER SYSTEM CANCEL SQL '%1'").arg(trimmed)
                         : QStringLiteral("ALTER SYSTEM KILL SESSION '%1' IMMEDIATE").arg(trimmed);
    }

    static const QRegularExpression digitsRe(QStringLiteral("^[0-9]{1,19}$"));
    if (!digitsRe.match(trimmed).hasMatch())
        throw std::invalid_argument("Invalid session ID");
    bool ok = false;
    const quint64 numericId = trimmed.toULongLong(&ok);
    if (!ok || numericId == 0)
        throw std::invalid_argument("Invalid session ID");

    switch (family) {
    case MonitorFamily::MySql:
        return queryOnly ? QStringLiteral("KILL QUERY %1").arg(trimmed)
                         : QStringLiteral("KILL CONNECTION %1").arg(trimmed);
    case MonitorFamily::Postgres:
        return queryOnly ? QStringLiteral("SELECT pg_cancel_backend(%1)").arg(trimmed)
                         : QStringLiteral("SELECT pg_terminate_backend(%1)").arg(trimmed);
    case MonitorFamily::SqlServer:
        return QStringLiteral("KILL %1").arg(trimmed);
    case MonitorFamily::Firebird:
        return queryOnly ? QStringLiteral("DELETE FROM MON$STATEMENTS WHERE MON$ATTACHMENT_ID = %1").arg(trimmed)
                         : QStringLiteral("DELETE FROM MON$ATTACHMENTS WHERE MON$ATTACHMENT_ID = %1").arg(trimmed);
    case MonitorFamily::Oracle:
        break;
    case MonitorFamily::Sqlite:
    case MonitorFamily::Cassandra:
    case MonitorFamily::Unsupported:
        throw std::invalid_argument("Session termination is not supported for this database kind");
    }
    throw std::invalid_argument("Session termination is not supported for this database kind");
}

QVector<DbBlockingNode> buildBlockingTree(const QVector<DbLockEdge> &edges) {
    QVector<DbBlockingNode> roots;
    if (edges.isEmpty())
        return roots;

    QSet<QString> allBlockers;
    QSet<QString> allBlocked;
    QStringList orderedBlockers;
    QHash<QString, QVector<DbLockEdge>> childrenMap;
    QHash<QString, QString> sessionSql;
    QSet<QPair<QString, QString>> seenEdges;

    for (const auto &rawEdge : edges) {
        const QString blocked = rawEdge.blockedSessionId.trimmed();
        const QString blocking = rawEdge.blockingSessionId.trimmed();
        if (blocked.isEmpty() || blocking.isEmpty())
            continue;

        if (!rawEdge.blockingSql.isEmpty() && !sessionSql.contains(blocking))
            sessionSql.insert(blocking, rawEdge.blockingSql);
        if (!rawEdge.blockedSql.isEmpty() && !sessionSql.contains(blocked))
            sessionSql.insert(blocked, rawEdge.blockedSql);

        const QPair<QString, QString> pair(blocking, blocked);
        if (seenEdges.contains(pair))
            continue;
        seenEdges.insert(pair);

        if (!allBlockers.contains(blocking)) {
            allBlockers.insert(blocking);
            orderedBlockers.append(blocking);
        }
        allBlocked.insert(blocked);

        DbLockEdge normalized = rawEdge;
        normalized.blockedSessionId = blocked;
        normalized.blockingSessionId = blocking;
        childrenMap[blocking].append(std::move(normalized));
    }

    QSet<QString> visitedGlobal;

    // 1. True root blockers: blockers not blocked by any other session.
    for (const QString &blocker : orderedBlockers) {
        if (allBlocked.contains(blocker))
            continue;
        DbBlockingNode root;
        root.sessionId = blocker;
        root.sqlText = sessionSql.value(blocker);
        QSet<QString> ancestors{blocker};
        buildNodeChildren(blocker, childrenMap, sessionSql, ancestors, visitedGlobal, root, 0);
        roots.append(std::move(root));
    }

    // 2. Remaining unvisited blockers are deadlock cycle entry points.
    for (const QString &blocker : orderedBlockers) {
        if (visitedGlobal.contains(blocker))
            continue;
        DbBlockingNode root;
        root.sessionId = blocker;
        root.sqlText = sessionSql.value(blocker);
        root.cycleDetected = true;
        QSet<QString> ancestors{blocker};
        buildNodeChildren(blocker, childrenMap, sessionSql, ancestors, visitedGlobal, root, 0);
        roots.append(std::move(root));
    }

    return roots;
}

DbMonitorSnapshot collectDbMonitorSnapshot(const ConnectionProfile &profile, const Cancellation &cancel) {
    DbMonitorSnapshot snapshot;
    snapshot.metrics.capturedAtUtcMs = QDateTime::currentMSecsSinceEpoch();

    if (checkCancelled(cancel)) {
        snapshot.cancelled = true;
        return snapshot;
    }

    const MonitorFamily family = monitorFamily(profile.driver);
    if (family == MonitorFamily::Unsupported) {
        snapshot.warnings.append(
            quesail::trText(QStringLiteral("当前数据库类型暂不支持实时监控: %1")).arg(databaseKindName(profile.driver)));
        return snapshot;
    }

    auto db = connectDatabase(profile);
    if (checkCancelled(cancel)) {
        snapshot.cancelled = true;
        return snapshot;
    }

    if (family == MonitorFamily::Sqlite) {
        collectSqliteSnapshot(*db, cancel, snapshot);
        return snapshot;
    }
    if (family == MonitorFamily::Cassandra) {
        collectCassandraMonitorSnapshot(*db, profile, cancel, snapshot);
        return snapshot;
    }

    QString serverVer;
    try {
        serverVer = db->serverVersion();
    } catch (const std::exception &) {
    }
    const QueryResult sessionsRes = runMonitorQuery(*db, sessionsQuerySql(profile.driver, serverVer), cancel,
                                                    QStringLiteral("活动会话"), snapshot.warnings,
                                                    &snapshot.cancelled);
    if (snapshot.cancelled)
        return snapshot;
    if (!sessionsRes.rows.isEmpty())
        parseSessionsResult(sessionsRes, snapshot.sessions);

    const QueryResult locksRes = runMonitorQuery(*db, locksQuerySql(profile.driver), cancel,
                                                 QStringLiteral("锁等待"), snapshot.warnings,
                                                 &snapshot.cancelled);
    if (snapshot.cancelled)
        return snapshot;
    if (!locksRes.rows.isEmpty())
        parseLocksResult(locksRes, snapshot.locks);
    if (profile.driver == DatabaseKind::MariaDB) {
        QStringList mdlWarnings;
        bool mdlCancelled = false;
        const QueryResult mdlRes = runMonitorQuery(*db, buildMariaDbMdlLocksQuerySql(), cancel,
                                                   QStringLiteral("MariaDB MDL 元锁"), mdlWarnings,
                                                   &mdlCancelled);
        if (mdlCancelled) {
            snapshot.cancelled = true;
            return snapshot;
        }
        if (mdlRes.error.isEmpty() && !mdlRes.rows.isEmpty())
            parseLocksResult(mdlRes, snapshot.locks);
    }

    const QueryResult metricsRes = runMonitorQuery(*db, metricsQuerySql(profile.driver), cancel,
                                                   QStringLiteral("性能指标"), snapshot.warnings,
                                                   &snapshot.cancelled);
    if (snapshot.cancelled)
        return snapshot;
    if (!metricsRes.rows.isEmpty())
        parseMetricsResult(family, metricsRes, snapshot.metrics);

    const QueryResult slowRes = runMonitorQuery(*db, slowQueriesSql(profile.driver), cancel,
                                                QStringLiteral("慢查询统计"), snapshot.warnings,
                                                &snapshot.cancelled);
    if (snapshot.cancelled)
        return snapshot;
    if (!slowRes.rows.isEmpty())
        parseSlowQueriesResult(slowRes, snapshot.slowQueries);

    snapshot.blockingTree = buildBlockingTree(snapshot.locks);

    // Fill / reconcile summary metrics from session & lock observations when needed.
    if (snapshot.metrics.activeConnections == 0 && !snapshot.sessions.isEmpty())
        snapshot.metrics.activeConnections = snapshot.sessions.size();

    if (snapshot.metrics.activeQueries == 0 && !snapshot.sessions.isEmpty()) {
        qint64 running = 0;
        for (const auto &s : snapshot.sessions) {
            if (isSessionRunning(s))
                ++running;
        }
        snapshot.metrics.activeQueries = running;
    }

    if (!snapshot.locks.isEmpty()) {
        QSet<QString> blockedIds;
        for (const auto &edge : snapshot.locks)
            blockedIds.insert(edge.blockedSessionId);
        snapshot.metrics.blockedSessions = qMax<qint64>(snapshot.metrics.blockedSessions, blockedIds.size());
    } else if (snapshot.metrics.blockedSessions == 0 && !snapshot.sessions.isEmpty()) {
        qint64 blocked = 0;
        for (const auto &s : snapshot.sessions) {
            if (!s.blockingSessionId.isEmpty())
                ++blocked;
        }
        snapshot.metrics.blockedSessions = blocked;
    }

    snapshot.metrics.capturedAtUtcMs = QDateTime::currentMSecsSinceEpoch();
    return snapshot;
}

QString terminateDbSession(const ConnectionProfile &profile, const QString &sessionId,
                           bool queryOnly, const Cancellation &cancel) {
    const QString sql = killSessionSql(profile.driver, sessionId, queryOnly);
    if (checkCancelled(cancel))
        return QStringLiteral("操作已取消");

    auto db = connectDatabase(profile);
    if (checkCancelled(cancel))
        return QStringLiteral("操作已取消");

    const QueryResult res = db->execute(sql, monitorQueryLimits(), cancel);
    if (res.cancelled || checkCancelled(cancel))
        return QStringLiteral("操作已取消");
    if (!res.error.isEmpty())
        return res.error;
    return {};
}

QVector<AutoRefreshPreset> autoRefreshIntervalPresets() {
    return {
        {0, QStringLiteral("关闭")},
        {2000, QStringLiteral("2 秒")},
        {5000, QStringLiteral("5 秒")},
        {10000, QStringLiteral("10 秒")},
        {30000, QStringLiteral("30 秒")},
        {60000, QStringLiteral("1 分钟")},
        {300000, QStringLiteral("5 分钟")}
    };
}

int clampAutoRefreshIntervalMs(int requestedMs, int minActiveMs, int maxMs) {
    if (requestedMs <= 0)
        return 0;
    const int effectiveMin = std::max(500, minActiveMs);
    const int effectiveMax = std::max(effectiveMin, maxMs);
    return std::clamp(requestedMs, effectiveMin, effectiveMax);
}

QString buildCancelQuerySql(DatabaseKind kind, const QString &sessionId, bool queryOnly) {
    const QString sid = sessionId.trimmed();
    if (sid.isEmpty())
        return {};
    auto allDigits = [](const QString &s) {
        if (s.isEmpty()) return false;
        for (const QChar ch : s) {
            if (!ch.isDigit()) return false;
        }
        return true;
    };

    if (usesOracleSql(kind)) {
        const QStringList parts = sid.split(QLatin1Char(','));
        if (parts.size() != 2 || !allDigits(parts.at(0).trimmed()) || !allDigits(parts.at(1).trimmed()))
            return {};
        const QString cleanPair = parts.at(0).trimmed() + QLatin1Char(',') + parts.at(1).trimmed();
        return queryOnly
            ? QStringLiteral("ALTER SYSTEM CANCEL SQL '%1'").arg(cleanPair)
            : QStringLiteral("ALTER SYSTEM KILL SESSION '%1' IMMEDIATE").arg(cleanPair);
    }

    if (!allDigits(sid))
        return {};
    if (isMySqlFamily(kind)) {
        return QStringLiteral("%1 %2").arg(queryOnly ? QStringLiteral("KILL QUERY") : QStringLiteral("KILL CONNECTION"), sid);
    }
    if (usesPostgresCompatibleSql(kind)) {
        return QStringLiteral("SELECT %1(%2)").arg(
            queryOnly ? QStringLiteral("pg_cancel_backend") : QStringLiteral("pg_terminate_backend"), sid);
    }
    if (kind == DatabaseKind::SQLServer) {
        return QStringLiteral("KILL %1").arg(sid);
    }
    return {};
}

bool isAuthenticationFailureError(const QString &error) {
    const QString text = error.trimmed();
    if (text.isEmpty())
        return false;
    static const QStringList kPatterns{
        QStringLiteral("access denied"),
        QStringLiteral("authentication failed"),
        QStringLiteral("password authentication failed"),
        QStringLiteral("login failed"),
        QStringLiteral("invalid credentials"),
        QStringLiteral("invalid username/password"),
        QStringLiteral("account is locked"),
        QStringLiteral("account locked"),
        QStringLiteral("28p01"),
        QStringLiteral("28000"),
        QStringLiteral("ora-01017"),
        QStringLiteral("ora-28000"),
        QStringLiteral("ora-28001"),
        QStringLiteral("18456"),
        QStringLiteral("认证失败"),
        QStringLiteral("身份验证失败"),
        QStringLiteral("密码错误"),
        QStringLiteral("账号已锁定"),
        QStringLiteral("密码已过期"),
    };
    for (const QString &pattern : kPatterns) {
        if (text.contains(pattern, Qt::CaseInsensitive))
            return true;
    }
    static const QRegularExpression kMysqlAuthCode(QStringLiteral(R"(\b(?:1044|1045|1698|1820)\b)"));
    return kMysqlAuthCode.match(text).hasMatch();
}

bool shouldPauseMonitorAutoRefresh(bool connectionOpen,
                                   const QString &lastError,
                                   int consecutiveErrors,
                                   int maxConsecutiveErrors) {
    if (!connectionOpen)
        return true;
    if (isAuthenticationFailureError(lastError))
        return true;
    const int errCap = std::max(1, maxConsecutiveErrors);
    if (consecutiveErrors >= errCap)
        return true;
    const QString trimmed = lastError.trimmed();
    return trimmed.contains(QStringLiteral("connection is closed"), Qt::CaseInsensitive) ||
           trimmed.contains(QStringLiteral("not connected"), Qt::CaseInsensitive) ||
           trimmed.contains(QStringLiteral("server closed"), Qt::CaseInsensitive) ||
           trimmed.contains(QStringLiteral("gone away"), Qt::CaseInsensitive) ||
           trimmed.contains(QStringLiteral("ORA-03114"), Qt::CaseInsensitive);
}

bool isRedshiftServerlessHost(const QString &host) {
    const QString h = host.trimmed().toLower();
    return h.endsWith(QLatin1String(".redshift-serverless.amazonaws.com")) ||
           h.endsWith(QLatin1String(".redshift-serverless.amazonaws.com.cn"));
}

QString buildRedshiftActiveQueriesSql(bool serverless, int maxRows) {
    const int cap = qBound(1, maxRows, 5000);
    if (serverless) {
        return QStringLiteral(
                   "SELECT query_id, session_id, user_id, database_name, status, "
                   "start_time, elapsed_time, LEFT(query_text, 4000) AS query_text "
                   "FROM sys_query_history "
                   "WHERE status IN ('running', 'queued') "
                   "ORDER BY start_time DESC "
                   "LIMIT %1;")
            .arg(cap);
    }
    return QStringLiteral(
               "SELECT pid, user_name, db_name, status, starttime, duration, "
               "LEFT(query, 4000) AS query_text "
               "FROM stv_recents "
               "WHERE status = 'Running' "
               "ORDER BY starttime DESC "
               "LIMIT %1;")
        .arg(cap);
}

IdleInTransactionSummary detectIdleInTransactionSessions(const QVector<DbSessionInfo> &sessions,
                                                           qint64 thresholdMs) {
    IdleInTransactionSummary summary;
    const qint64 effectiveThreshold = qMax<qint64>(0, thresholdMs);
    for (const DbSessionInfo &s : sessions) {
        if (!s.state.toLower().contains(QLatin1String("idle in transaction")))
            continue;
        ++summary.totalIdleInTxn;
        summary.maxIdleMs = qMax(summary.maxIdleMs, s.durationMs);
        if (s.durationMs >= effectiveThreshold) {
            summary.exceedsThreshold = true;
            if (!s.sessionId.trimmed().isEmpty())
                summary.offendingSessionIds.append(s.sessionId.trimmed());
        }
    }
    return summary;
}

QString buildPostgresIdleInTransactionTimeoutSql(int timeoutMs, bool sessionScope) {
    const int boundedMs = qBound(0, timeoutMs, 86400000);
    return QStringLiteral("SET %1 idle_in_transaction_session_timeout = %2;")
        .arg(sessionScope ? QStringLiteral("SESSION") : QStringLiteral("LOCAL"))
        .arg(boundedMs);
}

DashboardChartZoomBounds clampDashboardChartZoom(double requestedZoom,
                                                 int baseWindowSeconds,
                                                 double minZoom,
                                                 double maxZoom) {
    DashboardChartZoomBounds bounds;
    const double lo = (std::isfinite(minZoom) && minZoom > 0.01) ? minZoom : 0.25;
    const double hi = (std::isfinite(maxZoom) && maxZoom >= lo) ? maxZoom : 16.0;
    const int baseSec = qBound(10, baseWindowSeconds, 86400);

    if (!std::isfinite(requestedZoom) || requestedZoom <= 0.0) {
        bounds.zoomFactor = 1.0;
        bounds.visibleWindowSeconds = baseSec;
        bounds.clamped = true;
        return bounds;
    }

    const double clampedZoom = qBound(lo, requestedZoom, hi);
    bounds.zoomFactor = clampedZoom;
    bounds.clamped = (clampedZoom != requestedZoom);
    bounds.visibleWindowSeconds = qBound(10, int(std::llround(double(baseSec) / clampedZoom)), 86400);
    return bounds;
}

QString formatSessionsAsTsvForClipboard(const QVector<DbSessionInfo> &sessions,
                                        bool includeHeader) {
    auto cleanField = [](QString v) {
        v.replace(QLatin1Char('\t'), QLatin1Char(' '));
        v.replace(QLatin1Char('\r'), QLatin1Char(' '));
        v.replace(QLatin1Char('\n'), QLatin1Char(' '));
        return v;
    };

    QStringList lines;
    if (includeHeader) {
        lines.append(QStringLiteral("session_id\tuser\thost\tdatabase\tstate\tduration_ms\tsql"));
    }
    for (const DbSessionInfo &s : sessions) {
        const QStringList cols{
            cleanField(s.sessionId),
            cleanField(s.user),
            cleanField(s.host),
            cleanField(s.database),
            cleanField(s.state),
            QString::number(s.durationMs),
            cleanField(s.sqlText)
        };
        lines.append(cols.join(QLatin1Char('\t')));
    }
    return lines.join(QLatin1Char('\n'));
}

QString buildOracleLocksAndSessionsCatalogSql() {
    return QStringLiteral(
        "SELECT s.SID, s.SERIAL#, s.USERNAME, s.STATUS, o.OBJECT_NAME, l.LOCKED_MODE, s.OSUSER, s.MACHINE "
        "FROM V$LOCKED_OBJECT l "
        "JOIN V$SESSION s ON s.SID = l.SESSION_ID "
        "LEFT JOIN ALL_OBJECTS o ON o.OBJECT_ID = l.OBJECT_ID "
        "ORDER BY s.SID");
}

QStringList extractPostgresRaiseNoticeMessages(const QStringList &serverOutputLines) {
    QStringList out;
    for (const QString &raw : serverOutputLines) {
        const QString t = raw.trimmed();
        if (t.startsWith(QLatin1String("NOTICE:"), Qt::CaseInsensitive) ||
            t.startsWith(QLatin1String("INFO:"), Qt::CaseInsensitive) ||
            t.startsWith(QLatin1String("WARNING:"), Qt::CaseInsensitive)) {
            out.append(t);
        }
    }
    return out;
}

double computeSafeNonNegativeCounterDelta(double previousValue, double currentValue) {
    if (!std::isfinite(previousValue) || !std::isfinite(currentValue))
        return 0.0;
    if (currentValue < previousValue)
        return 0.0;
    return currentValue - previousValue;
}

QString buildOracleBlockingSessionsCatalogSql(bool includeIdleSessions) {
    QString sql = QStringLiteral(
        "SELECT INST_ID, SID, SERIAL#, USERNAME, STATUS, BLOCKING_SESSION, EVENT, SQL_ID "
        "FROM GV$SESSION "
        "WHERE USERNAME IS NOT NULL ");
    if (!includeIdleSessions)
        sql += QStringLiteral("AND (STATUS = 'ACTIVE' OR BLOCKING_SESSION IS NOT NULL) ");
    sql += QStringLiteral("ORDER BY BLOCKING_SESSION NULLS LAST, INST_ID, SID");
    return sql;
}

QString formatRunningQueryElapsedTime(qint64 elapsedMs) {
    const qint64 ms = qMax<qint64>(0, elapsedMs);
    if (ms < 1000)
        return QStringLiteral("%1 ms").arg(ms);
    if (ms < 60000)
        return QStringLiteral("%1 s").arg(QString::number(static_cast<double>(ms) / 1000.0, 'f', 1));
    const qint64 totalSec = ms / 1000;
    const qint64 hrs = totalSec / 3600;
    const qint64 mins = (totalSec % 3600) / 60;
    const qint64 secs = totalSec % 60;
    if (hrs > 0) {
        return QStringLiteral("%1h %2m %3s")
            .arg(hrs)
            .arg(mins, 2, 10, QLatin1Char('0'))
            .arg(secs, 2, 10, QLatin1Char('0'));
    }
    return QStringLiteral("%1:%2")
        .arg(mins, 2, 10, QLatin1Char('0'))
        .arg(secs, 2, 10, QLatin1Char('0'));
}

QString buildSafeSessionProcessListSql(DatabaseKind kind) {
    if (kind == DatabaseKind::MySQL || kind == DatabaseKind::MariaDB ||
        kind == DatabaseKind::PolarDbMySql || kind == DatabaseKind::PolarDbX ||
        kind == DatabaseKind::OceanBase) {
        return QStringLiteral("SHOW FULL PROCESSLIST;");
    }
    if (usesGaussCatalog(kind)) {
        return QStringLiteral(
            "SELECT pid, usename, datname, state, "
            "CASE WHEN waiting THEN 'Lock' ELSE '' END AS wait_event_type, "
            "EXTRACT(EPOCH FROM (now() - query_start))::bigint AS elapsed_s, query "
            "FROM pg_catalog.pg_stat_activity "
            "WHERE pid <> pg_catalog.pg_backend_pid() "
            "ORDER BY query_start NULLS LAST LIMIT 500;");
    }
    if (kind == DatabaseKind::PostgreSQL || kind == DatabaseKind::Kingbase ||
        kind == DatabaseKind::PolarDbPostgres || kind == DatabaseKind::TimescaleDb) {
        return QStringLiteral(
            "SELECT pid, usename, datname, state, wait_event_type, "
            "EXTRACT(EPOCH FROM (now() - query_start))::bigint AS elapsed_s, query "
            "FROM pg_catalog.pg_stat_activity "
            "WHERE pid <> pg_catalog.pg_backend_pid() "
            "ORDER BY query_start NULLS LAST LIMIT 500;");
    }
    if (kind == DatabaseKind::SQLServer) {
        return QStringLiteral(
            "SELECT TOP 500 s.session_id, s.login_name, s.status, r.wait_type, "
            "r.total_elapsed_time AS elapsed_ms, DB_NAME(s.database_id) AS db_name "
            "FROM sys.dm_exec_sessions s "
            "LEFT JOIN sys.dm_exec_requests r ON r.session_id = s.session_id "
            "WHERE s.is_user_process = 1 ORDER BY s.session_id;");
    }
    if (kind == DatabaseKind::Oracle || kind == DatabaseKind::OceanBaseOracle ||
        kind == DatabaseKind::Dameng) {
        return QStringLiteral(
            "SELECT INST_ID, SID, SERIAL#, USERNAME, STATUS, EVENT, SQL_ID "
            "FROM GV$SESSION WHERE TYPE = 'USER' ORDER BY INST_ID, SID");
    }
    return {};
}

bool shouldAbortSessionManagerRefresh(const Cancellation &cancel) {
    return cancel && cancel->load();
}

} // namespace quesail
