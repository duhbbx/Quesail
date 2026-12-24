// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/dba_live_monitor.hpp"

#include "quesail/database.hpp"
#include "quesail/i18n.hpp"

#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStringList>
#include <QtGlobal>

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace quesail {
namespace {

constexpr double kPi = 3.14159265358979323846;

QueryLimits telemetryQueryLimits() {
    QueryLimits limits;
    limits.maxRows = 200;
    limits.maxBytes = 256 * 1024;
    limits.maxCellBytes = 4096;
    return limits;
}

bool isPgTelemetryFamily(DatabaseKind kind) {
    switch (kind) {
    case DatabaseKind::PostgreSQL:
    case DatabaseKind::CustomPostgres:
    case DatabaseKind::TimescaleDb:
    case DatabaseKind::PolarDbPostgres:
    case DatabaseKind::Kingbase:
    case DatabaseKind::OpenGauss:
    case DatabaseKind::GaussDb:
    case DatabaseKind::MogDb:
    case DatabaseKind::CockroachDb:
    case DatabaseKind::YugabyteDb:
        return true;
    default:
        return false;
    }
}

bool isMySqlTelemetryFamily(DatabaseKind kind) {
    switch (kind) {
    case DatabaseKind::MySQL:
    case DatabaseKind::CustomMySql:
    case DatabaseKind::MariaDB:
    case DatabaseKind::TiDB:
    case DatabaseKind::OceanBase:
    case DatabaseKind::PolarDbMySql:
    case DatabaseKind::GreatSql:
    case DatabaseKind::GoldenDb:
    case DatabaseKind::TdSql:
    case DatabaseKind::Doris:
    case DatabaseKind::StarRocks:
    case DatabaseKind::SelectDb:
        return true;
    default:
        return false;
    }
}

bool isOlapMySqlProbe(DatabaseKind kind) {
    return kind == DatabaseKind::Doris || kind == DatabaseKind::StarRocks || kind == DatabaseKind::SelectDb;
}

bool parseDoubleVariant(const QVariant &v, double &out) {
    if (!v.isValid() || v.isNull())
        return false;
    bool ok = false;
    const double d = v.toString().trimmed().toDouble(&ok);
    if (!ok || !std::isfinite(d))
        return false;
    out = d;
    return true;
}

bool parseInt64Variant(const QVariant &v, qint64 &out) {
    if (!v.isValid() || v.isNull())
        return false;
    bool ok = false;
    const qlonglong direct = v.toLongLong(&ok);
    if (ok) {
        out = qint64(direct);
        return true;
    }
    double d = 0.0;
    if (!parseDoubleVariant(v, d))
        return false;
    out = qint64(std::llround(d));
    return true;
}

int findColumnIndex(const QStringList &columns, const QStringList &candidates) {
    for (int i = 0; i < int(columns.size()); ++i) {
        const QString col = columns[i].trimmed().toLower();
        for (int j = 0; j < int(candidates.size()); ++j) {
            if (col == candidates[j])
                return i;
        }
    }
    return -1;
}

bool parseKeyValueMetric(const QueryResult &result, const QStringList &keys, qint64 &out) {
    if (!result.error.isEmpty() || result.rows.isEmpty())
        return false;
    const QVector<QVariant> &firstRow = result.rows[0];
    if (int(firstRow.size()) == 1)
        return parseInt64Variant(firstRow[0], out);

    // Search two-column name/value result sets (e.g. MySQL SHOW GLOBAL STATUS).
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const QVector<QVariant> &row = result.rows[r];
        if (int(row.size()) < 2)
            continue;
        const QString name = row[0].toString().trimmed().toLower();
        for (int k = 0; k < int(keys.size()); ++k) {
            if (name == keys[k])
                return parseInt64Variant(row[1], out);
        }
    }
    return false;
}

QString csvEscapeField(const QString &value) {
    bool needsQuote = false;
    for (int i = 0; i < int(value.size()); ++i) {
        const QChar ch = value[i];
        if (ch == QLatin1Char(',') || ch == QLatin1Char('"') ||
            ch == QLatin1Char('\n') || ch == QLatin1Char('\r')) {
            needsQuote = true;
            break;
        }
    }
    if (!needsQuote)
        return value;
    QString escaped = value;
    escaped.replace(QLatin1Char('"'), QStringLiteral("\"\""));
    return QStringLiteral("\"%1\"").arg(escaped);
}

QString redactSecrets(const QString &text, const QString &secret) {
    if (text.isEmpty() || secret.isEmpty())
        return text;
    QString out = text;
    out.replace(secret, QStringLiteral("***"));
    return out;
}

double clampPct(double value) {
    if (!std::isfinite(value))
        return 0.0;
    return qBound(0.0, value, 100.0);
}

QString fmtNumber(double val, int decimals) {
    return QString::number(val, 'f', decimals);
}

void appendNote(QString &note, const QString &item) {
    if (item.trimmed().isEmpty())
        return;
    if (!note.isEmpty())
        note.append(QStringLiteral("; "));
    note.append(item.trimmed());
}

} // namespace

QString dbaAlertSeverityKey(DbaAlertSeverity severity) {
    switch (severity) {
    case DbaAlertSeverity::Ok: return QStringLiteral("ok");
    case DbaAlertSeverity::Warn: return QStringLiteral("warn");
    case DbaAlertSeverity::Critical: return QStringLiteral("critical");
    }
    return QStringLiteral("ok");
}

QString dbaAlertSeverityLabel(DbaAlertSeverity severity) {
    switch (severity) {
    case DbaAlertSeverity::Ok: return trText(QStringLiteral("正常"));
    case DbaAlertSeverity::Warn: return trText(QStringLiteral("警告"));
    case DbaAlertSeverity::Critical: return trText(QStringLiteral("严重"));
    }
    return trText(QStringLiteral("正常"));
}

double DbaTelemetrySample::connectionUtilizationPct() const {
    if (maxConnections <= 0 || activeConnections <= 0)
        return 0.0;
    return clampPct(double(activeConnections) * 100.0 / double(maxConnections));
}

void DbaTelemetryCounters::reset() {
    hasPrevious = false;
    lastTimestampMs = 0;
    lastQueryCount = 0;
}

double DbaTelemetryCounters::computeQps(qint64 currentQueryCount, qint64 currentTimestampMs) {
    if (currentQueryCount < 0)
        currentQueryCount = 0;
    if (!hasPrevious || currentTimestampMs <= lastTimestampMs || currentQueryCount < lastQueryCount) {
        hasPrevious = true;
        lastTimestampMs = currentTimestampMs;
        lastQueryCount = currentQueryCount;
        return 0.0;
    }
    const double deltaSec = double(currentTimestampMs - lastTimestampMs) / 1000.0;
    const double deltaQueries = double(currentQueryCount - lastQueryCount);
    lastTimestampMs = currentTimestampMs;
    lastQueryCount = currentQueryCount;
    if (deltaSec <= 0.0)
        return 0.0;
    const double qps = deltaQueries / deltaSec;
    return std::isfinite(qps) && qps >= 0.0 ? qps : 0.0;
}

bool DbaTelemetryProbeSql::isValid() const {
    return !connectionsSql.trimmed().isEmpty() && !queryCountSql.trimmed().isEmpty();
}

bool supportsDbaTelemetry(DatabaseKind kind) {
    if (isPgTelemetryFamily(kind) || isMySqlTelemetryFamily(kind))
        return true;
    switch (kind) {
    case DatabaseKind::OceanBaseOracle:
    case DatabaseKind::SQLServer:
    case DatabaseKind::Oracle:
    case DatabaseKind::Dameng:
    case DatabaseKind::ClickHouse:
    case DatabaseKind::Db2:
    case DatabaseKind::SapHana:
        return true;
    default:
        return false;
    }
}

QString dbaTelemetryFamilyKey(DatabaseKind kind) {
    if (isPgTelemetryFamily(kind))
        return QStringLiteral("postgresql");
    if (kind == DatabaseKind::OceanBaseOracle)
        return QStringLiteral("oceanbase_oracle");
    if (isMySqlTelemetryFamily(kind))
        return QStringLiteral("mysql");
    switch (kind) {
    case DatabaseKind::SQLServer: return QStringLiteral("sqlserver");
    case DatabaseKind::Oracle: return QStringLiteral("oracle");
    case DatabaseKind::Dameng: return QStringLiteral("dameng");
    case DatabaseKind::ClickHouse: return QStringLiteral("clickhouse");
    case DatabaseKind::Db2: return QStringLiteral("db2");
    case DatabaseKind::SapHana: return QStringLiteral("saphana");
    default: return QStringLiteral("generic");
    }
}

QString dbaTelemetryFamilyLabel(DatabaseKind kind) {
    if (isPgTelemetryFamily(kind))
        return QStringLiteral("PostgreSQL");
    if (kind == DatabaseKind::OceanBaseOracle)
        return QStringLiteral("OceanBase Oracle");
    if (isMySqlTelemetryFamily(kind))
        return isOlapMySqlProbe(kind) ? QStringLiteral("OLAP MySQL") : QStringLiteral("MySQL");
    switch (kind) {
    case DatabaseKind::SQLServer: return QStringLiteral("SQL Server");
    case DatabaseKind::Oracle: return QStringLiteral("Oracle");
    case DatabaseKind::Dameng: return QStringLiteral("Dameng DM8");
    case DatabaseKind::ClickHouse: return QStringLiteral("ClickHouse");
    case DatabaseKind::Db2: return QStringLiteral("IBM Db2");
    case DatabaseKind::SapHana: return QStringLiteral("SAP HANA");
    default: return databaseKindName(kind);
    }
}

DbaTelemetryProbeSql buildDbaTelemetryProbes(DatabaseKind kind) {
    DbaTelemetryProbeSql probe;
    if (isPgTelemetryFamily(kind)) {
        if (kind == DatabaseKind::CockroachDb) {
            probe.connectionsSql = QStringLiteral(
                "SELECT COUNT(*) AS active_connections, 1000 AS max_connections "
                "FROM [SHOW CLUSTER SESSIONS]");
            probe.queryCountSql = QStringLiteral(
                "SELECT COUNT(*) AS query_count FROM crdb_internal.cluster_queries");
            probe.lockWaitsSql = QStringLiteral(
                "SELECT COUNT(*) AS lock_waits FROM crdb_internal.cluster_locks WHERE granted = false");
            probe.cacheHitSql = QStringLiteral(
                "SELECT 99.0 AS cache_hit_pct");
            probe.replicationLagSql = QStringLiteral(
                "SELECT 0.0 AS replication_lag_sec");
            return probe;
        }
        probe.connectionsSql = QStringLiteral(
            "SELECT (SELECT COUNT(*) FROM pg_stat_activity) AS active_connections, "
            "COALESCE(current_setting('max_connections')::bigint, 100) AS max_connections");
        probe.queryCountSql = QStringLiteral(
            "SELECT COALESCE(SUM(xact_commit + xact_rollback), 0) AS query_count "
            "FROM pg_stat_database");
        probe.lockWaitsSql = QStringLiteral(
            "SELECT COUNT(*) AS lock_waits FROM pg_locks WHERE NOT granted");
        probe.cacheHitSql = QStringLiteral(
            "SELECT CASE WHEN SUM(blks_hit + blks_read) > 0 "
            "THEN ROUND(SUM(blks_hit)::numeric * 100.0 / SUM(blks_hit + blks_read), 2) "
            "ELSE 100.0 END AS cache_hit_pct FROM pg_stat_database");
        probe.replicationLagSql = QStringLiteral(
            "SELECT COALESCE(EXTRACT(EPOCH FROM (now() - pg_last_xact_replay_timestamp())), 0.0) "
            "AS replication_lag_sec");
        return probe;
    }

    if (kind == DatabaseKind::OceanBaseOracle) {
        probe.connectionsSql = QStringLiteral(
            "SELECT (SELECT COUNT(*) FROM GV$OB_PROCESSLIST) AS active_connections, "
            "COALESCE((SELECT TO_NUMBER(VALUE) FROM GV$OB_PARAMETERS WHERE NAME = 'max_user_connections' "
            "AND ROWNUM = 1), 1000) AS max_connections FROM DUAL");
        probe.queryCountSql = QStringLiteral(
            "SELECT COALESCE(SUM(VALUE), 0) AS query_count FROM GV$SYSSTAT "
            "WHERE NAME IN ('sql select count', 'sql insert count', 'sql update count', 'sql delete count')");
        probe.lockWaitsSql = QStringLiteral(
            "SELECT COUNT(*) AS lock_waits FROM GV$OB_LOCKS WHERE BLOCK = 1");
        probe.cacheHitSql = QStringLiteral(
            "SELECT ROUND(COALESCE((SELECT AVG(HIT_RATIO) * 100 FROM GV$OB_PLAN_CACHE_STAT), 99.0), 2) "
            "AS cache_hit_pct FROM DUAL");
        probe.replicationLagSql = QStringLiteral(
            "SELECT 0.0 AS replication_lag_sec FROM DUAL");
        return probe;
    }

    if (isMySqlTelemetryFamily(kind)) {
        if (isOlapMySqlProbe(kind)) {
            probe.connectionsSql = QStringLiteral(
                "SHOW GLOBAL STATUS WHERE Variable_name IN ('Threads_connected', 'Max_used_connections')");
            probe.queryCountSql = QStringLiteral(
                "SHOW GLOBAL STATUS WHERE Variable_name = 'Queries'");
            probe.lockWaitsSql = QStringLiteral("SELECT 0 AS lock_waits");
            probe.cacheHitSql = QStringLiteral("SELECT 98.0 AS cache_hit_pct");
            probe.replicationLagSql = QStringLiteral("SELECT 0.0 AS replication_lag_sec");
            return probe;
        }
        probe.connectionsSql = QStringLiteral(
            "SELECT (SELECT CAST(VARIABLE_VALUE AS UNSIGNED) FROM information_schema.GLOBAL_STATUS "
            "WHERE VARIABLE_NAME = 'Threads_connected') AS active_connections, "
            "(SELECT CAST(VARIABLE_VALUE AS UNSIGNED) FROM information_schema.GLOBAL_VARIABLES "
            "WHERE VARIABLE_NAME = 'max_connections') AS max_connections");
        probe.queryCountSql = QStringLiteral(
            "SELECT CAST(VARIABLE_VALUE AS UNSIGNED) AS query_count "
            "FROM information_schema.GLOBAL_STATUS WHERE VARIABLE_NAME = 'Queries'");
        probe.lockWaitsSql = QStringLiteral(
            "SELECT COUNT(*) AS lock_waits FROM information_schema.PROCESSLIST "
            "WHERE STATE LIKE '%lock%'");
        probe.cacheHitSql = QStringLiteral(
            "SELECT CASE WHEN (r.val + rd.val) > 0 "
            "THEN ROUND((1.0 - (rd.val / (r.val + rd.val))) * 100.0, 2) ELSE 100.0 END AS cache_hit_pct "
            "FROM (SELECT CAST(VARIABLE_VALUE AS DECIMAL(30,2)) AS val FROM information_schema.GLOBAL_STATUS "
            "WHERE VARIABLE_NAME = 'Innodb_buffer_pool_read_requests') r, "
            "(SELECT CAST(VARIABLE_VALUE AS DECIMAL(30,2)) AS val FROM information_schema.GLOBAL_STATUS "
            "WHERE VARIABLE_NAME = 'Innodb_buffer_pool_reads') rd");
        probe.replicationLagSql = QStringLiteral(
            "SELECT COALESCE(MAX(SECONDS_BEHIND_MASTER), 0.0) AS replication_lag_sec "
            "FROM information_schema.PROCESSLIST WHERE COMMAND = 'Binlog Dump'");
        return probe;
    }

    switch (kind) {
    case DatabaseKind::SQLServer:
        probe.connectionsSql = QStringLiteral(
            "SELECT (SELECT COUNT(*) FROM sys.dm_exec_sessions WHERE is_user_process = 1) AS active_connections, "
            "COALESCE((SELECT CAST(value_in_use AS bigint) FROM sys.configurations "
            "WHERE name = 'user connections' AND CAST(value_in_use AS bigint) > 0), 32767) AS max_connections");
        probe.queryCountSql = QStringLiteral(
            "SELECT COALESCE(SUM(cntr_value), 0) AS query_count FROM sys.dm_os_performance_counters "
            "WHERE counter_name = 'Batch Requests/sec'");
        probe.lockWaitsSql = QStringLiteral(
            "SELECT COUNT(*) AS lock_waits FROM sys.dm_exec_requests WHERE blocking_session_id <> 0");
        probe.cacheHitSql = QStringLiteral(
            "SELECT COALESCE((SELECT TOP 1 CAST(a.cntr_value AS float) * 100.0 / NULLIF(b.cntr_value, 0) "
            "FROM sys.dm_os_performance_counters a JOIN sys.dm_os_performance_counters b "
            "ON a.object_name = b.object_name "
            "WHERE a.counter_name = 'Buffer cache hit ratio' "
            "AND b.counter_name = 'Buffer cache hit ratio base'), 100.0) AS cache_hit_pct");
        probe.replicationLagSql = QStringLiteral(
            "SELECT COALESCE(MAX(DATEDIFF(second, last_commit_time, GETUTCDATE())), 0.0) "
            "AS replication_lag_sec FROM sys.dm_hadr_database_replica_states");
        return probe;

    case DatabaseKind::Oracle:
        probe.connectionsSql = QStringLiteral(
            "SELECT (SELECT COUNT(*) FROM V$SESSION WHERE TYPE = 'USER') AS active_connections, "
            "COALESCE((SELECT TO_NUMBER(VALUE) FROM V$PARAMETER WHERE NAME = 'sessions'), 500) AS max_connections "
            "FROM DUAL");
        probe.queryCountSql = QStringLiteral(
            "SELECT COALESCE(SUM(VALUE), 0) AS query_count FROM V$SYSSTAT WHERE NAME = 'execute count'");
        probe.lockWaitsSql = QStringLiteral(
            "SELECT COUNT(*) AS lock_waits FROM V$SESSION WHERE BLOCKING_SESSION IS NOT NULL");
        probe.cacheHitSql = QStringLiteral(
            "SELECT ROUND(COALESCE((SELECT (1 - (phys.value / NULLIF(db.value + cons.value, 0))) * 100 "
            "FROM V$SYSSTAT phys, V$SYSSTAT db, V$SYSSTAT cons "
            "WHERE phys.name = 'physical reads' AND db.name = 'db block gets' "
            "AND cons.name = 'consistent gets'), 99.0), 2) AS cache_hit_pct FROM DUAL");
        probe.replicationLagSql = QStringLiteral(
            "SELECT COALESCE((SELECT EXTRACT(SECOND FROM NUMTODSINTERVAL(0, 'SECOND')) FROM DUAL), 0.0) "
            "AS replication_lag_sec FROM DUAL");
        return probe;

    case DatabaseKind::Dameng:
        probe.connectionsSql = QStringLiteral(
            "SELECT (SELECT COUNT(*) FROM V$SESSIONS) AS active_connections, "
            "COALESCE((SELECT TO_NUMBER(PARA_VALUE) FROM V$DM_INI WHERE PARA_NAME = 'MAX_SESSIONS'), 500) "
            "AS max_connections FROM DUAL");
        probe.queryCountSql = QStringLiteral(
            "SELECT COALESCE(SUM(EXEC_CNT), 0) AS query_count FROM V$SQL_HISTORY");
        probe.lockWaitsSql = QStringLiteral(
            "SELECT COUNT(*) AS lock_waits FROM V$TRXWAIT");
        probe.cacheHitSql = QStringLiteral(
            "SELECT ROUND(COALESCE((SELECT AVG(RAT_HIT) * 100 FROM V$BUFFERPOOL), 99.0), 2) "
            "AS cache_hit_pct FROM DUAL");
        probe.replicationLagSql = QStringLiteral(
            "SELECT 0.0 AS replication_lag_sec FROM DUAL");
        return probe;

    case DatabaseKind::ClickHouse:
        probe.connectionsSql = QStringLiteral(
            "SELECT (SELECT count() FROM system.processes) AS active_connections, "
            "COALESCE((SELECT toInt64OrZero(value) FROM system.settings "
            "WHERE name = 'max_concurrent_queries'), 100) AS max_connections");
        probe.queryCountSql = QStringLiteral(
            "SELECT COALESCE(sum(value), 0) AS query_count FROM system.events WHERE event = 'Query'");
        probe.lockWaitsSql = QStringLiteral(
            "SELECT COALESCE(sum(value), 0) AS lock_waits FROM system.metrics "
            "WHERE metric = 'LockWait'");
        probe.cacheHitSql = QStringLiteral(
            "SELECT if((h + m) > 0, round(h * 100.0 / (h + m), 2), 100.0) AS cache_hit_pct FROM ("
            "SELECT sumIf(value, event = 'MarkCacheHits') AS h, "
            "sumIf(value, event = 'MarkCacheMisses') AS m FROM system.events)");
        probe.replicationLagSql = QStringLiteral(
            "SELECT COALESCE(max(absolute_delay), 0.0) AS replication_lag_sec FROM system.replicas");
        return probe;

    case DatabaseKind::Db2:
        probe.connectionsSql = QStringLiteral(
            "SELECT COALESCE(APPLS_CUR_CONS, 0) AS active_connections, "
            "COALESCE(MAX_APPLS, 100) AS max_connections "
            "FROM TABLE(MON_GET_DATABASE(-2)) AS T");
        probe.queryCountSql = QStringLiteral(
            "SELECT COALESCE(SUM(TOTAL_APP_COMMITS + TOTAL_APP_ROLLBACKS), 0) AS query_count "
            "FROM TABLE(MON_GET_DATABASE(-2)) AS T");
        probe.lockWaitsSql = QStringLiteral(
            "SELECT COALESCE(SUM(NUM_LOCKS_WAITING), 0) AS lock_waits "
            "FROM TABLE(MON_GET_DATABASE(-2)) AS T");
        probe.cacheHitSql = QStringLiteral(
            "SELECT CASE WHEN (POOL_DATA_L_READS + POOL_INDEX_L_READS) > 0 "
            "THEN ROUND((1.0 - DOUBLE(POOL_DATA_P_READS + POOL_INDEX_P_READS) / "
            "(POOL_DATA_L_READS + POOL_INDEX_L_READS)) * 100.0, 2) ELSE 100.0 END AS cache_hit_pct "
            "FROM TABLE(MON_GET_BUFFERPOOL('', -2)) AS T FETCH FIRST 1 ROW ONLY");
        probe.replicationLagSql = QStringLiteral(
            "SELECT 0.0 AS replication_lag_sec FROM SYSIBM.SYSDUMMY1");
        return probe;

    case DatabaseKind::SapHana:
        probe.connectionsSql = QStringLiteral(
            "SELECT (SELECT COUNT(*) FROM M_CONNECTIONS WHERE CONNECTION_STATUS = 'RUNNING') "
            "AS active_connections, "
            "COALESCE((SELECT TO_BIGINT(VALUE) FROM M_INIFILE_CONTENTS "
            "WHERE SECTION = 'session' AND KEY = 'maximum_connections' LIMIT 1), 1000) "
            "AS max_connections FROM DUMMY");
        probe.queryCountSql = QStringLiteral(
            "SELECT COALESCE(SUM(EXECUTION_COUNT), 0) AS query_count FROM M_SQL_PLAN_CACHE");
        probe.lockWaitsSql = QStringLiteral(
            "SELECT COUNT(*) AS lock_waits FROM M_BLOCKED_TRANSACTIONS");
        probe.cacheHitSql = QStringLiteral(
            "SELECT COALESCE(ROUND((SELECT AVG(CASE WHEN ACCESS_COUNT > 0 "
            "THEN HIT_COUNT * 100.0 / ACCESS_COUNT ELSE 100.0 END) "
            "FROM M_BUFFER_CACHE_STATISTICS), 2), 100.0) AS cache_hit_pct FROM DUMMY");
        probe.replicationLagSql = QStringLiteral(
            "SELECT COALESCE((SELECT MAX(SECONDS_BETWEEN(LAST_LOG_POSITION_TIME, CURRENT_UTCTIMESTAMP)) "
            "FROM M_SERVICE_REPLICATION), 0.0) AS replication_lag_sec FROM DUMMY");
        return probe;

    default:
        break;
    }

    return probe;
}

bool parseDbaTelemetryConnections(const QueryResult &result, qint64 &activeOut, qint64 &maxOut) {
    if (!result.error.isEmpty() || result.rows.isEmpty())
        return false;
    const int activeCol = findColumnIndex(
        result.columns,
        QStringList{QStringLiteral("active_connections"), QStringLiteral("active"), QStringLiteral("connected")});
    const int maxCol = findColumnIndex(
        result.columns,
        QStringList{QStringLiteral("max_connections"), QStringLiteral("max")});

    if (activeCol >= 0) {
        const QVector<QVariant> &row = result.rows[0];
        if (activeCol >= int(row.size()) || !parseInt64Variant(row[activeCol], activeOut))
            return false;
        if (maxCol >= 0 && maxCol < int(row.size()))
            parseInt64Variant(row[maxCol], maxOut);
        else
            maxOut = 0;
        activeOut = qMax<qint64>(0, activeOut);
        maxOut = qMax<qint64>(0, maxOut);
        return true;
    }

    // Fallback for SHOW GLOBAL STATUS style rows.
    if (int(result.rows[0].size()) >= 2 && result.rows.size() >= 1) {
        qint64 act = 0;
        qint64 mx = 0;
        const bool hasAct = parseKeyValueMetric(
            result,
            QStringList{QStringLiteral("threads_connected"), QStringLiteral("active_connections")},
            act);
        const bool hasMx = parseKeyValueMetric(
            result,
            QStringList{QStringLiteral("max_connections"), QStringLiteral("max_used_connections")},
            mx);
        if (hasAct) {
            activeOut = qMax<qint64>(0, act);
            maxOut = hasMx ? qMax<qint64>(0, mx) : 0;
            return true;
        }
        // Generic two-column single row fallback (col 0 = active, col 1 = max).
        if (parseInt64Variant(result.rows[0][0], act) && parseInt64Variant(result.rows[0][1], mx)) {
            activeOut = qMax<qint64>(0, act);
            maxOut = qMax<qint64>(0, mx);
            return true;
        }
    }

    if (!result.rows[0].isEmpty() && parseInt64Variant(result.rows[0][0], activeOut)) {
        activeOut = qMax<qint64>(0, activeOut);
        maxOut = 0;
        return true;
    }
    return false;
}

bool parseDbaTelemetryQueryCount(const QueryResult &result, qint64 &countOut) {
    if (!result.error.isEmpty() || result.rows.isEmpty())
        return false;
    const int col = findColumnIndex(
        result.columns,
        QStringList{QStringLiteral("query_count"), QStringLiteral("queries"), QStringLiteral("count")});
    if (col >= 0 && col < int(result.rows[0].size())) {
        qint64 v = 0;
        if (parseInt64Variant(result.rows[0][col], v)) {
            countOut = qMax<qint64>(0, v);
            return true;
        }
    }
    qint64 kv = 0;
    if (parseKeyValueMetric(result, QStringList{QStringLiteral("queries"), QStringLiteral("questions")}, kv)) {
        countOut = qMax<qint64>(0, kv);
        return true;
    }
    return false;
}

bool parseDbaTelemetryLockWaits(const QueryResult &result, qint64 &waitsOut) {
    if (!result.error.isEmpty() || result.rows.isEmpty())
        return false;
    const int col = findColumnIndex(
        result.columns,
        QStringList{QStringLiteral("lock_waits"), QStringLiteral("waits"), QStringLiteral("blocked")});
    const int idx = (col >= 0 && col < int(result.rows[0].size())) ? col : 0;
    if (idx < int(result.rows[0].size()) && parseInt64Variant(result.rows[0][idx], waitsOut)) {
        waitsOut = qMax<qint64>(0, waitsOut);
        return true;
    }
    return false;
}

bool parseDbaTelemetryCacheHit(const QueryResult &result, double &ratioPctOut) {
    if (!result.error.isEmpty() || result.rows.isEmpty())
        return false;
    const int col = findColumnIndex(
        result.columns,
        QStringList{QStringLiteral("cache_hit_pct"), QStringLiteral("hit_ratio"), QStringLiteral("ratio")});
    const int idx = (col >= 0 && col < int(result.rows[0].size())) ? col : 0;
    double val = 0.0;
    if (idx < int(result.rows[0].size()) && parseDoubleVariant(result.rows[0][idx], val)) {
        ratioPctOut = clampPct(val);
        return true;
    }
    return false;
}

bool parseDbaTelemetryReplicationLag(const QueryResult &result, double &lagSecOut) {
    if (!result.error.isEmpty() || result.rows.isEmpty())
        return false;
    const int col = findColumnIndex(
        result.columns,
        QStringList{QStringLiteral("replication_lag_sec"), QStringLiteral("lag_sec"), QStringLiteral("lag")});
    const int idx = (col >= 0 && col < int(result.rows[0].size())) ? col : 0;
    double val = 0.0;
    if (idx < int(result.rows[0].size()) && parseDoubleVariant(result.rows[0][idx], val)) {
        lagSecOut = val < 0.0 ? 0.0 : val;
        return true;
    }
    return false;
}

QVector<DbaAlertEvent> evaluateDbaAlerts(const DbaTelemetrySample &sample,
                                         const DbaAlertThresholds &thresholds) {
    QVector<DbaAlertEvent> events;
    const qint64 ts = sample.timestampMs > 0 ? sample.timestampMs : QDateTime::currentMSecsSinceEpoch();

    // 1. Connection utilization (%)
    if (sample.maxConnections > 0) {
        const double util = sample.connectionUtilizationPct();
        if (util >= thresholds.connectionCritPct) {
            DbaAlertEvent ev;
            ev.timestampMs = ts;
            ev.severity = DbaAlertSeverity::Critical;
            ev.metricKey = QStringLiteral("connections");
            ev.metricLabel = trText(QStringLiteral("活跃连接率"));
            ev.value = util;
            ev.threshold = thresholds.connectionCritPct;
            ev.message = trText(QStringLiteral("连接池占用 %1% 超过严重阈值 %2%"))
                             .arg(fmtNumber(util, 1), fmtNumber(thresholds.connectionCritPct, 1));
            events.append(ev);
        } else if (util >= thresholds.connectionWarnPct) {
            DbaAlertEvent ev;
            ev.timestampMs = ts;
            ev.severity = DbaAlertSeverity::Warn;
            ev.metricKey = QStringLiteral("connections");
            ev.metricLabel = trText(QStringLiteral("活跃连接率"));
            ev.value = util;
            ev.threshold = thresholds.connectionWarnPct;
            ev.message = trText(QStringLiteral("连接池占用 %1% 超过警告阈值 %2%"))
                             .arg(fmtNumber(util, 1), fmtNumber(thresholds.connectionWarnPct, 1));
            events.append(ev);
        }
    }

    // 2. Lock waits
    if (sample.lockWaits >= thresholds.lockWaitCrit) {
        DbaAlertEvent ev;
        ev.timestampMs = ts;
        ev.severity = DbaAlertSeverity::Critical;
        ev.metricKey = QStringLiteral("lock_waits");
        ev.metricLabel = trText(QStringLiteral("锁等待"));
        ev.value = double(sample.lockWaits);
        ev.threshold = double(thresholds.lockWaitCrit);
        ev.message = trText(QStringLiteral("当前锁等待 %1 个超过严重阈值 %2 个"))
                         .arg(sample.lockWaits)
                         .arg(thresholds.lockWaitCrit);
        events.append(ev);
    } else if (sample.lockWaits >= thresholds.lockWaitWarn) {
        DbaAlertEvent ev;
        ev.timestampMs = ts;
        ev.severity = DbaAlertSeverity::Warn;
        ev.metricKey = QStringLiteral("lock_waits");
        ev.metricLabel = trText(QStringLiteral("锁等待"));
        ev.value = double(sample.lockWaits);
        ev.threshold = double(thresholds.lockWaitWarn);
        ev.message = trText(QStringLiteral("当前锁等待 %1 个超过警告阈值 %2 个"))
                         .arg(sample.lockWaits)
                         .arg(thresholds.lockWaitWarn);
        events.append(ev);
    }

    // 3. Cache hit ratio (%)
    if (sample.cacheHitRatioPct >= 0.0) {
        if (sample.cacheHitRatioPct <= thresholds.cacheHitCritMinPct) {
            DbaAlertEvent ev;
            ev.timestampMs = ts;
            ev.severity = DbaAlertSeverity::Critical;
            ev.metricKey = QStringLiteral("cache_hit");
            ev.metricLabel = trText(QStringLiteral("缓存命中率"));
            ev.value = sample.cacheHitRatioPct;
            ev.threshold = thresholds.cacheHitCritMinPct;
            ev.message = trText(QStringLiteral("缓存命中率 %1% 低于严重下限 %2%"))
                             .arg(fmtNumber(sample.cacheHitRatioPct, 2),
                                  fmtNumber(thresholds.cacheHitCritMinPct, 1));
            events.append(ev);
        } else if (sample.cacheHitRatioPct <= thresholds.cacheHitWarnMinPct) {
            DbaAlertEvent ev;
            ev.timestampMs = ts;
            ev.severity = DbaAlertSeverity::Warn;
            ev.metricKey = QStringLiteral("cache_hit");
            ev.metricLabel = trText(QStringLiteral("缓存命中率"));
            ev.value = sample.cacheHitRatioPct;
            ev.threshold = thresholds.cacheHitWarnMinPct;
            ev.message = trText(QStringLiteral("缓存命中率 %1% 低于警告下限 %2%"))
                             .arg(fmtNumber(sample.cacheHitRatioPct, 2),
                                  fmtNumber(thresholds.cacheHitWarnMinPct, 1));
            events.append(ev);
        }
    }

    // 4. Replication lag (sec)
    if (sample.replicationLagSec >= 0.0) {
        if (sample.replicationLagSec >= thresholds.replicationLagCritSec) {
            DbaAlertEvent ev;
            ev.timestampMs = ts;
            ev.severity = DbaAlertSeverity::Critical;
            ev.metricKey = QStringLiteral("replication_lag");
            ev.metricLabel = trText(QStringLiteral("复制延迟"));
            ev.value = sample.replicationLagSec;
            ev.threshold = thresholds.replicationLagCritSec;
            ev.message = trText(QStringLiteral("复制延迟 %1 秒超过严重阈值 %2 秒"))
                             .arg(fmtNumber(sample.replicationLagSec, 1),
                                  fmtNumber(thresholds.replicationLagCritSec, 1));
            events.append(ev);
        } else if (sample.replicationLagSec >= thresholds.replicationLagWarnSec) {
            DbaAlertEvent ev;
            ev.timestampMs = ts;
            ev.severity = DbaAlertSeverity::Warn;
            ev.metricKey = QStringLiteral("replication_lag");
            ev.metricLabel = trText(QStringLiteral("复制延迟"));
            ev.value = sample.replicationLagSec;
            ev.threshold = thresholds.replicationLagWarnSec;
            ev.message = trText(QStringLiteral("复制延迟 %1 秒超过警告阈值 %2 秒"))
                             .arg(fmtNumber(sample.replicationLagSec, 1),
                                  fmtNumber(thresholds.replicationLagWarnSec, 1));
            events.append(ev);
        }
    }

    return events;
}

DbaAlertSeverity highestDbaAlertSeverity(const QVector<DbaAlertEvent> &events) {
    DbaAlertSeverity highest = DbaAlertSeverity::Ok;
    for (int i = 0; i < int(events.size()); ++i) {
        if (events[i].severity == DbaAlertSeverity::Critical)
            return DbaAlertSeverity::Critical;
        if (events[i].severity == DbaAlertSeverity::Warn)
            highest = DbaAlertSeverity::Warn;
    }
    return highest;
}

DbaTelemetrySample sampleDbaTelemetry(const ConnectionProfile &profile,
                                      DbaTelemetryCounters &ioCounters,
                                      const Cancellation &cancel) {
    DbaTelemetrySample sample;
    sample.timestampMs = QDateTime::currentMSecsSinceEpoch();

    if (cancel && cancel->load()) {
        sample.note = trText(QStringLiteral("已取消采样"));
        return sample;
    }

    if (!supportsDbaTelemetry(profile.driver)) {
        sample.note = trText(QStringLiteral("当前引擎暂不支持实时遥测探针"));
        return sample;
    }

    const DbaTelemetryProbeSql probe = buildDbaTelemetryProbes(profile.driver);
    if (!probe.isValid()) {
        sample.note = trText(QStringLiteral("未找到有效的遥测 SQL 探针"));
        return sample;
    }

    const QueryLimits limits = telemetryQueryLimits();
    try {
        auto db = connectDatabase(profile);
        if (!db) {
            sample.note = trText(QStringLiteral("无法建立数据库连接"));
            return sample;
        }

        if (cancel && cancel->load()) {
            sample.note = trText(QStringLiteral("已取消采样"));
            return sample;
        }

        const QueryResult connRes = db->execute(probe.connectionsSql, limits, cancel);
        if (connRes.cancelled) {
            sample.note = trText(QStringLiteral("已取消采样"));
            return sample;
        }
        if (!parseDbaTelemetryConnections(connRes, sample.activeConnections, sample.maxConnections)) {
            if (!connRes.error.isEmpty())
                appendNote(sample.note, redactSecrets(connRes.error, profile.password));
        }

        if (cancel && cancel->load()) {
            sample.note = trText(QStringLiteral("已取消采样"));
            return sample;
        }

        const QueryResult qRes = db->execute(probe.queryCountSql, limits, cancel);
        qint64 queryCount = 0;
        if (!qRes.cancelled && parseDbaTelemetryQueryCount(qRes, queryCount)) {
            sample.qps = ioCounters.computeQps(queryCount, sample.timestampMs);
        } else if (!qRes.error.isEmpty()) {
            appendNote(sample.note, redactSecrets(qRes.error, profile.password));
        }

        if (!probe.lockWaitsSql.isEmpty() && (!cancel || !cancel->load())) {
            const QueryResult lRes = db->execute(probe.lockWaitsSql, limits, cancel);
            if (!lRes.cancelled)
                parseDbaTelemetryLockWaits(lRes, sample.lockWaits);
        }

        if (!probe.cacheHitSql.isEmpty() && (!cancel || !cancel->load())) {
            const QueryResult cRes = db->execute(probe.cacheHitSql, limits, cancel);
            if (!cRes.cancelled) {
                double ratio = -1.0;
                if (parseDbaTelemetryCacheHit(cRes, ratio))
                    sample.cacheHitRatioPct = ratio;
            }
        }

        if (!probe.replicationLagSql.isEmpty() && (!cancel || !cancel->load())) {
            const QueryResult rRes = db->execute(probe.replicationLagSql, limits, cancel);
            if (!rRes.cancelled) {
                double lag = -1.0;
                if (parseDbaTelemetryReplicationLag(rRes, lag))
                    sample.replicationLagSec = lag;
            }
        }
    } catch (const std::exception &e) {
        appendNote(sample.note, redactSecrets(QString::fromUtf8(e.what()), profile.password));
    } catch (...) {
        appendNote(sample.note, trText(QStringLiteral("采样过程中发生未知错误")));
    }

    return sample;
}

DbaTelemetrySample buildDemoDbaTelemetrySample(DatabaseKind kind, int tick, qint64 timestampMs) {
    DbaTelemetrySample sample;
    const qint64 baseNow = timestampMs > 0 ? timestampMs : QDateTime::currentMSecsSinceEpoch();
    sample.timestampMs = baseNow;

    const int engineOffset = int(static_cast<int>(kind) % 7);
    const double phase = double(tick + engineOffset) * 0.42;
    const double fastPhase = double(tick) * 0.95;

    sample.maxConnections = 200;
    double connRatio = 0.46 + 0.16 * std::sin(phase) + 0.06 * std::cos(fastPhase);
    if (tick % 20 == 16 || tick % 20 == 17)
        connRatio = 0.76 + 0.05 * double(tick % 2); // Warn range
    else if (tick % 20 == 18)
        connRatio = 0.93; // Critical range
    sample.activeConnections = qBound<qint64>(8, qint64(std::llround(connRatio * double(sample.maxConnections))),
                                              sample.maxConnections);

    const double baseQps = isPgTelemetryFamily(kind) ? 1450.0
                         : isMySqlTelemetryFamily(kind) ? 1820.0
                         : (kind == DatabaseKind::ClickHouse ? 680.0 : 1240.0);
    double qps = baseQps + 420.0 * std::sin(phase * 1.1) + 190.0 * std::cos(fastPhase * 0.8);
    if (tick % 12 == 8 || tick % 12 == 9)
        qps += 650.0; // Correlated load burst
    sample.qps = qMax(45.0, std::round(qps * 10.0) / 10.0);

    // Occasional realistic lock wait spikes so alerts and sparklines demonstrate transitions.
    if (tick % 12 == 8)
        sample.lockWaits = 12;
    else if (tick % 12 == 9)
        sample.lockWaits = 15;
    else if (tick % 12 == 7)
        sample.lockWaits = 4;
    else if (tick % 12 == 10)
        sample.lockWaits = 3;
    else
        sample.lockWaits = qMax<qint64>(0, qint64(std::llround(0.8 + 0.9 * std::sin(fastPhase))));

    // Occasional cache hit ratio dips.
    double hit = 98.4 + 0.9 * std::cos(phase * 0.7) - 0.3 * std::sin(fastPhase);
    if (tick % 15 == 10)
        hit = 82.6; // Critical dip
    else if (tick % 15 == 11)
        hit = 91.4; // Warn dip
    sample.cacheHitRatioPct = clampPct(std::round(hit * 100.0) / 100.0);

    // Periodic replication lag pulse.
    double lag = 0.25 + 0.35 * std::abs(std::sin(phase * 0.6));
    if (tick % 18 == 12)
        lag = 7.8; // Warn spike
    else if (tick % 18 == 13)
        lag = 34.5; // Critical spike
    sample.replicationLagSec = std::round(lag * 100.0) / 100.0;

    sample.note = trText(QStringLiteral("模拟演示数据 #%1 (%2)"))
                      .arg(tick + 1)
                      .arg(dbaTelemetryFamilyLabel(kind));
    return sample;
}

QString exportDbaTelemetryCsv(const QVector<DbaTelemetrySample> &samples) {
    QStringList lines;
    lines.reserve(int(samples.size()) + 1);
    lines.append(QStringLiteral(
        "timestamp_ms,timestamp_iso,active_connections,max_connections,"
        "connection_util_pct,qps,lock_waits,cache_hit_ratio_pct,replication_lag_sec,note"));
    for (int i = 0; i < int(samples.size()); ++i) {
        const DbaTelemetrySample &s = samples[i];
        const QString iso = s.timestampMs > 0
                                ? QDateTime::fromMSecsSinceEpoch(s.timestampMs, Qt::UTC).toString(Qt::ISODateWithMs)
                                : QString();
        const QStringList fields = QStringList{
            QString::number(s.timestampMs),
            csvEscapeField(iso),
            QString::number(s.activeConnections),
            QString::number(s.maxConnections),
            fmtNumber(s.connectionUtilizationPct(), 2),
            fmtNumber(s.qps, 2),
            QString::number(s.lockWaits),
            s.cacheHitRatioPct >= 0.0 ? fmtNumber(s.cacheHitRatioPct, 2) : QString(),
            s.replicationLagSec >= 0.0 ? fmtNumber(s.replicationLagSec, 2) : QString(),
            csvEscapeField(s.note)
        };
        lines.append(fields.join(QLatin1Char(',')));
    }
    return lines.join(QLatin1Char('\n')) + QLatin1Char('\n');
}

QString exportDbaTelemetryJson(const QVector<DbaTelemetrySample> &samples) {
    QJsonArray arr;
    for (int i = 0; i < int(samples.size()); ++i) {
        const DbaTelemetrySample &s = samples[i];
        QJsonObject obj;
        obj.insert(QStringLiteral("timestampMs"), s.timestampMs);
        obj.insert(QStringLiteral("timestampIso"),
                   s.timestampMs > 0
                       ? QDateTime::fromMSecsSinceEpoch(s.timestampMs, Qt::UTC).toString(Qt::ISODateWithMs)
                       : QString());
        obj.insert(QStringLiteral("activeConnections"), s.activeConnections);
        obj.insert(QStringLiteral("maxConnections"), s.maxConnections);
        obj.insert(QStringLiteral("connectionUtilPct"), s.connectionUtilizationPct());
        obj.insert(QStringLiteral("qps"), s.qps);
        obj.insert(QStringLiteral("lockWaits"), s.lockWaits);
        if (s.cacheHitRatioPct >= 0.0)
            obj.insert(QStringLiteral("cacheHitRatioPct"), s.cacheHitRatioPct);
        else
            obj.insert(QStringLiteral("cacheHitRatioPct"), QJsonValue::Null);
        if (s.replicationLagSec >= 0.0)
            obj.insert(QStringLiteral("replicationLagSec"), s.replicationLagSec);
        else
            obj.insert(QStringLiteral("replicationLagSec"), QJsonValue::Null);
        obj.insert(QStringLiteral("note"), s.note);
        arr.append(obj);
    }

    QJsonObject root;
    root.insert(QStringLiteral("schemaVersion"), 1);
    root.insert(QStringLiteral("exportedAtMs"), QDateTime::currentMSecsSinceEpoch());
    root.insert(QStringLiteral("sampleCount"), int(samples.size()));
    root.insert(QStringLiteral("samples"), arr);
    return QString::fromUtf8(QJsonDocument(root).toJson(QJsonDocument::Indented));
}

} // namespace quesail
