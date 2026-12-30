// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/dba_health_report.hpp"

#include "quesail/database.hpp"
#include "quesail/i18n.hpp"

#include <QDateTime>
#include <QRegularExpression>
#include <QStringList>
#include <QVariant>

#include <algorithm>
#include <stdexcept>

namespace quesail {
namespace {

constexpr int kHealthMaxRows = 50;
constexpr qint64 kHealthMaxBytes = 512 * 1024;
constexpr int kHealthMaxCellBytes = 8192;
constexpr int kWarnPenalty = 8;
constexpr int kCriticalPenalty = 22;

QueryLimits healthQueryLimits() {
    return QueryLimits{kHealthMaxRows, kHealthMaxBytes, kHealthMaxCellBytes};
}

QString nowIsoUtc() {
    return QDateTime::currentDateTimeUtc().toString(QStringLiteral("yyyy-MM-ddTHH:mm:ssZ"));
}

QString htmlEsc(const QString &raw) {
    return raw.toHtmlEscaped();
}

QString mdCellEsc(const QString &raw) {
    QString out = raw;
    out.replace(QLatin1Char('\r'), QString{});
    out.replace(QLatin1Char('\n'), QStringLiteral(" "));
    out.replace(QLatin1Char('|'), QStringLiteral("\\|"));
    return out;
}

QString severityBadgeColor(DbaCheckSeverity severity) {
    switch (severity) {
    case DbaCheckSeverity::Pass: return QStringLiteral("#1f7a4c");
    case DbaCheckSeverity::Info: return QStringLiteral("#2563eb");
    case DbaCheckSeverity::Warn: return QStringLiteral("#b45309");
    case DbaCheckSeverity::Critical: return QStringLiteral("#b91c1c");
    }
    return QStringLiteral("#475569");
}

QString severityBadgeBg(DbaCheckSeverity severity) {
    switch (severity) {
    case DbaCheckSeverity::Pass: return QStringLiteral("#e8f6ee");
    case DbaCheckSeverity::Info: return QStringLiteral("#eaf2ff");
    case DbaCheckSeverity::Warn: return QStringLiteral("#fef3e2");
    case DbaCheckSeverity::Critical: return QStringLiteral("#fdecec");
    }
    return QStringLiteral("#f1f5f9");
}

QString scoreBandColor(int score) {
    if (score >= 80)
        return QStringLiteral("#1f7a4c");
    if (score >= 50)
        return QStringLiteral("#b45309");
    return QStringLiteral("#b91c1c");
}

QString scoreBandLabel(int score) {
    if (score >= 85)
        return trText(QStringLiteral("健康"));
    if (score >= 65)
        return trText(QStringLiteral("良好"));
    if (score >= 45)
        return trText(QStringLiteral("需关注"));
    return trText(QStringLiteral("高风险"));
}

QString summarizeQueryResult(const QueryResult &result, int &outRows) {
    outRows = int(result.rows.size());
    if (result.rows.isEmpty())
        return trText(QStringLiteral("返回 0 行"));
    const QVector<QVariant> &first = result.rows.at(0);
    QStringList parts;
    const int maxCols = std::min(int(first.size()), 4);
    for (int i = 0; i < maxCols; ++i) {
        const QString col = i < int(result.columns.size())
                                ? result.columns.at(i).trimmed()
                                : QStringLiteral("col%1").arg(i + 1);
        const QString val = first.at(i).isNull()
                                ? QStringLiteral("NULL")
                                : first.at(i).toString().trimmed();
        parts.append(QStringLiteral("%1=%2").arg(col, val.left(48)));
    }
    return parts.join(QStringLiteral(", "));
}

bool isPermissionOrMissingObjectError(const QString &error) {
    const QString low = error.toLower();
    const QStringList tokens = QStringList{
        QStringLiteral("permission denied"),
        QStringLiteral("access denied"),
        QStringLiteral("privilege"),
        QStringLiteral("not authorized"),
        QStringLiteral("insufficient"),
        QStringLiteral("does not exist"),
        QStringLiteral("unknown table"),
        QStringLiteral("unknown column"),
        QStringLiteral("invalid object name"),
        QStringLiteral("ora-00942"),
        QStringLiteral("ora-01031"),
        QStringLiteral("sqlstate 42501"),
        QStringLiteral("sqlstate 42p01"),
        QStringLiteral("extension"),
        QStringLiteral("not enabled"),
        QStringLiteral("unsupported"),
        QStringLiteral("syntax error"),
        QStringLiteral("view server state")
    };
    for (int i = 0; i < int(tokens.size()); ++i) {
        if (low.contains(tokens.at(i)))
            return true;
    }
    return false;
}

DbaCheckSeverity evaluateCheckResult(const DbaHealthCheckSpec &spec,
                                     const QueryResult &result,
                                     QString &detailOut) {
    const int rows = int(result.rows.size());
    if (spec.category == DbaCheckCategory::Connectivity) {
        detailOut = trText(QStringLiteral("会话连通正常，执行耗时 %1 ms")).arg(result.elapsedMs);
        return DbaCheckSeverity::Pass;
    }
    if (spec.category == DbaCheckCategory::Locks) {
        if (rows >= 5) {
            detailOut = trText(QStringLiteral("检测到 %1 条锁等待或阻塞会话，建议排查长事务与热点行。")).arg(rows);
            return DbaCheckSeverity::Critical;
        }
        if (rows > 0) {
            detailOut = trText(QStringLiteral("检测到 %1 条活跃等待或锁定记录，建议持续观察。")).arg(rows);
            return DbaCheckSeverity::Warn;
        }
        detailOut = trText(QStringLiteral("当前未发现显著锁等待或阻塞链。"));
        return DbaCheckSeverity::Pass;
    }
    if (spec.category == DbaCheckCategory::Performance) {
        if (rows >= 10) {
            detailOut = trText(QStringLiteral("采样到 %1 条高耗时或活跃查询记录，建议核查执行计划与索引。")).arg(rows);
            return DbaCheckSeverity::Warn;
        }
        detailOut = trText(QStringLiteral("性能指标采样完成（共 %1 行，耗时 %2 ms）。")).arg(rows).arg(result.elapsedMs);
        return DbaCheckSeverity::Pass;
    }
    if (spec.category == DbaCheckCategory::Storage) {
        detailOut = trText(QStringLiteral("存储与对象容量采样完成（共 %1 行）。")).arg(rows);
        return rows > 0 ? DbaCheckSeverity::Info : DbaCheckSeverity::Pass;
    }
    if (spec.category == DbaCheckCategory::ReplicationBackup) {
        detailOut = rows > 0
                        ? trText(QStringLiteral("已采集 %1 条复制或备份状态记录。")).arg(rows)
                        : trText(QStringLiteral("未查询到活跃复制节点或近期备份记录，请确认高可用与备份策略。"));
        return rows > 0 ? DbaCheckSeverity::Pass : DbaCheckSeverity::Warn;
    }
    detailOut = trText(QStringLiteral("已采集 %1 项安全与核心参数配置。")).arg(rows);
    return DbaCheckSeverity::Info;
}

DbaHealthCheckSpec makeSpec(DbaCheckCategory cat,
                            const QString &title,
                            const QString &sql,
                            const QString &remediationSql) {
    DbaHealthCheckSpec spec;
    spec.category = cat;
    spec.title = title;
    spec.sql = sql;
    spec.remediationSql = remediationSql;
    return spec;
}

QVector<DbaHealthCheckSpec> postgresPlan(bool gaussStyle) {
    QVector<DbaHealthCheckSpec> plan;
    plan.append(makeSpec(
        DbaCheckCategory::Connectivity,
        trText(QStringLiteral("实例版本与活跃连接数")),
        QStringLiteral("SELECT current_database() AS db, count(*) AS total_conns, "
                       "sum(CASE WHEN state = 'active' THEN 1 ELSE 0 END) AS active_conns "
                       "FROM pg_stat_activity LIMIT 1;"),
        QStringLiteral("SHOW max_connections;\nSELECT state, count(*) FROM pg_stat_activity GROUP BY state;")));
    plan.append(makeSpec(
        DbaCheckCategory::Performance,
        trText(QStringLiteral("缓存命中率与慢会话采样")),
        QStringLiteral("SELECT datname, "
                       "CASE WHEN (blks_hit + blks_read) > 0 THEN round(100.0 * blks_hit / (blks_hit + blks_read), 2) ELSE 100 END AS cache_hit_pct, "
                       "xact_commit, xact_rollback "
                       "FROM pg_stat_database WHERE datname = current_database() LIMIT 1;"),
        QStringLiteral("ALTER SYSTEM SET shared_buffers = '4GB';\nALTER SYSTEM SET work_mem = '32MB';\nSELECT pg_reload_conf();")));
    plan.append(makeSpec(
        DbaCheckCategory::Locks,
        trText(QStringLiteral("锁等待与阻塞会话检测")),
        gaussStyle
            ? QStringLiteral("SELECT pid, usename, state, "
                             "CASE WHEN waiting THEN 'Lock' ELSE '' END AS wait_event_type, "
                             "CASE WHEN waiting THEN 'waiting' ELSE '' END AS wait_event, "
                             "left(query, 120) AS query_snippet "
                             "FROM pg_stat_activity WHERE waiting LIMIT 20;")
            : QStringLiteral("SELECT pid, usename, state, wait_event_type, wait_event, left(query, 120) AS query_snippet "
                             "FROM pg_stat_activity WHERE wait_event_type = 'Lock' LIMIT 20;"),
        QStringLiteral("-- 定位后谨慎终止异常阻塞会话\nSELECT pg_terminate_backend(<PID>);")));
    plan.append(makeSpec(
        DbaCheckCategory::Storage,
        trText(QStringLiteral("表体积与死元组膨胀评估")),
        QStringLiteral("SELECT schemaname, relname, n_dead_tup, pg_total_relation_size(relid) AS total_bytes "
                       "FROM pg_stat_user_tables ORDER BY n_dead_tup DESC LIMIT 10;"),
        QStringLiteral("VACUUM (ANALYZE) <schema>.<table>;")));
    plan.append(makeSpec(
        DbaCheckCategory::ReplicationBackup,
        trText(QStringLiteral("流复制与归档状态")),
        gaussStyle
            ? QStringLiteral("SELECT application_name, state, sync_state, client_addr FROM pg_stat_replication LIMIT 10;")
            : QStringLiteral("SELECT application_name, state, sync_state, pg_wal_lsn_diff(sent_lsn, replay_lsn) AS lag_bytes "
                             "FROM pg_stat_replication LIMIT 10;"),
        QStringLiteral("SELECT archived_count, failed_count, last_failed_wal FROM pg_stat_archiver;")));
    plan.append(makeSpec(
        DbaCheckCategory::SecurityParams,
        trText(QStringLiteral("TLS 与关键安全参数")),
        QStringLiteral("SELECT name, setting FROM pg_settings "
                       "WHERE name IN ('ssl', 'password_encryption', 'log_connections', 'statement_timeout') LIMIT 20;"),
        QStringLiteral("ALTER SYSTEM SET password_encryption = 'scram-sha-256';\n"
                       "ALTER SYSTEM SET log_connections = 'on';\n"
                       "ALTER ROLE <ROLE_NAME> WITH PASSWORD '<PASSWORD>';")));
    return plan;
}

QVector<DbaHealthCheckSpec> mysqlPlan(bool isTidbOrOb) {
    QVector<DbaHealthCheckSpec> plan;
    plan.append(makeSpec(
        DbaCheckCategory::Connectivity,
        trText(QStringLiteral("实例版本与连接线程")),
        QStringLiteral("SHOW GLOBAL STATUS WHERE Variable_name IN ('Threads_connected', 'Threads_running', 'Max_used_connections');"),
        QStringLiteral("SET GLOBAL max_connections = 1000;\nSHOW FULL PROCESSLIST;")));
    plan.append(makeSpec(
        DbaCheckCategory::Performance,
        trText(QStringLiteral("慢查询与缓冲池状态")),
        QStringLiteral("SHOW GLOBAL STATUS WHERE Variable_name IN ('Slow_queries', 'Innodb_buffer_pool_reads', 'Innodb_buffer_pool_read_requests');"),
        QStringLiteral("SET GLOBAL slow_query_log = ON;\nSET GLOBAL long_query_time = 1;")));
    plan.append(makeSpec(
        DbaCheckCategory::Locks,
        trText(QStringLiteral("长事务与锁等待检测")),
        isTidbOrOb
            ? QStringLiteral("SELECT id, user, host, db, time, state FROM information_schema.PROCESSLIST WHERE command <> 'Sleep' AND time >= 5 LIMIT 20;")
            : QStringLiteral("SELECT trx_id, trx_state, trx_mysql_thread_id, trx_started, trx_rows_locked "
                             "FROM information_schema.innodb_trx ORDER BY trx_started ASC LIMIT 20;"),
        QStringLiteral("-- 确认无业务影响后终止阻塞线程\nKILL <THREAD_ID>;")));
    plan.append(makeSpec(
        DbaCheckCategory::Storage,
        trText(QStringLiteral("Top 10 大表与碎片率")),
        QStringLiteral("SELECT table_schema, table_name, table_rows, data_length, index_length, data_free "
                       "FROM information_schema.tables "
                       "WHERE table_schema NOT IN ('mysql', 'information_schema', 'performance_schema', 'sys') "
                       "ORDER BY (data_length + index_length) DESC LIMIT 10;"),
        QStringLiteral("OPTIMIZE TABLE <schema>.<table>;")));
    plan.append(makeSpec(
        DbaCheckCategory::ReplicationBackup,
        trText(QStringLiteral("主从复制与 Binlog 配置")),
        QStringLiteral("SHOW GLOBAL VARIABLES WHERE Variable_name IN ('log_bin', 'binlog_format', 'gtid_mode', 'sync_binlog');"),
        QStringLiteral("SHOW SLAVE STATUS;\nSHOW MASTER STATUS;")));
    plan.append(makeSpec(
        DbaCheckCategory::SecurityParams,
        trText(QStringLiteral("安全与密码策略参数")),
        QStringLiteral("SHOW GLOBAL VARIABLES WHERE Variable_name IN ('require_secure_transport', 'innodb_flush_log_at_trx_commit', 'local_infile');"),
        QStringLiteral("ALTER USER '<USER>'@'%' IDENTIFIED BY '<PASSWORD>';\nSET GLOBAL local_infile = OFF;")));
    return plan;
}

QVector<DbaHealthCheckSpec> sqlServerPlan() {
    QVector<DbaHealthCheckSpec> plan;
    plan.append(makeSpec(
        DbaCheckCategory::Connectivity,
        trText(QStringLiteral("实例版本与会话统计")),
        QStringLiteral("SELECT @@SERVERNAME AS server_name, COUNT(*) AS user_sessions "
                       "FROM sys.dm_exec_sessions WHERE is_user_process = 1;"),
        QStringLiteral("EXEC sp_who2 'active';")));
    plan.append(makeSpec(
        DbaCheckCategory::Performance,
        trText(QStringLiteral("Top 等待类型统计")),
        QStringLiteral("SELECT TOP (10) wait_type, waiting_tasks_count, wait_time_ms "
                       "FROM sys.dm_os_wait_stats WHERE wait_time_ms > 0 ORDER BY wait_time_ms DESC;"),
        QStringLiteral("SELECT TOP (10) total_worker_time, execution_count FROM sys.dm_exec_query_stats ORDER BY total_worker_time DESC;")));
    plan.append(makeSpec(
        DbaCheckCategory::Locks,
        trText(QStringLiteral("阻塞会话与锁等待链")),
        QStringLiteral("SELECT TOP (20) session_id, blocking_session_id, wait_type, wait_time, status "
                       "FROM sys.dm_exec_requests WHERE blocking_session_id <> 0;"),
        QStringLiteral("-- 定位根阻塞源后谨慎终止\nKILL <SPID>;")));
    plan.append(makeSpec(
        DbaCheckCategory::Storage,
        trText(QStringLiteral("数据文件与日志空间使用")),
        QStringLiteral("SELECT TOP (20) name, type_desc, size * 8 / 1024 AS size_mb, max_size "
                       "FROM sys.database_files;"),
        QStringLiteral("ALTER INDEX ALL ON [dbo].[<Table>] REORGANIZE;\nUPDATE STATISTICS [dbo].[<Table>];")));
    plan.append(makeSpec(
        DbaCheckCategory::ReplicationBackup,
        trText(QStringLiteral("近期数据库备份记录")),
        QStringLiteral("SELECT TOP (10) database_name, type, backup_finish_date, backup_size "
                       "FROM msdb.dbo.backupset ORDER BY backup_finish_date DESC;"),
        QStringLiteral("BACKUP DATABASE [<DbName>] TO DISK = N'/var/opt/mssql/backup/<DbName>.bak' WITH COMPRESSION, CHECKSUM;")));
    plan.append(makeSpec(
        DbaCheckCategory::SecurityParams,
        trText(QStringLiteral("核心安全与内存配置")),
        QStringLiteral("SELECT TOP (20) name, value_in_use FROM sys.configurations "
                       "WHERE name IN ('max server memory (MB)', 'cost threshold for parallelism', 'xp_cmdshell', 'remote admin connections');"),
        QStringLiteral("EXEC sp_configure 'xp_cmdshell', 0;\nRECONFIGURE;\nALTER LOGIN [<Login>] WITH PASSWORD = '<PASSWORD>';")));
    return plan;
}

QVector<DbaHealthCheckSpec> oracleStylePlan(bool isDameng) {
    QVector<DbaHealthCheckSpec> plan;
    plan.append(makeSpec(
        DbaCheckCategory::Connectivity,
        trText(QStringLiteral("实例状态与活跃会话")),
        isDameng
            ? QStringLiteral("SELECT COUNT(*) AS active_sessions FROM V$SESSIONS WHERE STATE = 'ACTIVE' AND ROWNUM <= 50;")
            : QStringLiteral("SELECT INSTANCE_NAME, STATUS, DATABASE_STATUS FROM V$INSTANCE WHERE ROWNUM <= 5;"),
        QStringLiteral("SELECT STATUS, COUNT(*) FROM V$SESSION GROUP BY STATUS;")));
    plan.append(makeSpec(
        DbaCheckCategory::Performance,
        trText(QStringLiteral("Top 等待事件与长查询")),
        isDameng
            ? QStringLiteral("SELECT SESS_ID, USER_NAME, STATE, LEFT(SQL_TEXT, 100) AS SQL_TEXT FROM V$SESSIONS WHERE STATE = 'ACTIVE' AND ROWNUM <= 10;")
            : QStringLiteral("SELECT EVENT, TOTAL_WAITS, TIME_WAITED FROM V$SYSTEM_EVENT WHERE WAIT_CLASS <> 'Idle' AND ROWNUM <= 10 ORDER BY TIME_WAITED DESC;"),
        isDameng
            ? QStringLiteral("SP_SET_PARA_VALUE(1, 'COMPATIBLE_MODE', 2);")
            : QStringLiteral("ALTER SYSTEM SET sga_target = 8G SCOPE = SPFILE;")));
    plan.append(makeSpec(
        DbaCheckCategory::Locks,
        trText(QStringLiteral("阻塞锁与等待会话")),
        isDameng
            ? QStringLiteral("SELECT TRX_ID, LTYPE, LMODE, BLOCKED FROM V$LOCK WHERE BLOCKED = 1 AND ROWNUM <= 20;")
            : QStringLiteral("SELECT SID, SERIAL#, USERNAME, BLOCKING_SESSION, EVENT FROM V$SESSION WHERE BLOCKING_SESSION IS NOT NULL AND ROWNUM <= 20;"),
        isDameng
            ? QStringLiteral("SP_CLOSE_SESSION(<SESS_ID>);")
            : QStringLiteral("ALTER SYSTEM KILL SESSION '<SID>,<SERIAL#>' IMMEDIATE;")));
    plan.append(makeSpec(
        DbaCheckCategory::Storage,
        trText(QStringLiteral("表空间容量使用率")),
        isDameng
            ? QStringLiteral("SELECT TABLESPACE_NAME, TOTAL_SIZE, USED_SIZE FROM V$TABLESPACE WHERE ROWNUM <= 20;")
            : QStringLiteral("SELECT TABLESPACE_NAME, STATUS, CONTENTS FROM DBA_TABLESPACES WHERE ROWNUM <= 20;"),
        QStringLiteral("ALTER TABLESPACE <TS_NAME> ADD DATAFILE '<PATH>' SIZE 1G AUTOEXTEND ON;")));
    plan.append(makeSpec(
        DbaCheckCategory::ReplicationBackup,
        trText(QStringLiteral("归档日志与备份状态")),
        isDameng
            ? QStringLiteral("SELECT ARCH_NAME, ARCH_TYPE, ARCH_DEST FROM V$DM_ARCH_INI WHERE ROWNUM <= 10;")
            : QStringLiteral("SELECT DEST_NAME, STATUS, TARGET FROM V$ARCHIVE_DEST WHERE STATUS <> 'INACTIVE' AND ROWNUM <= 10;"),
        isDameng
            ? QStringLiteral("BACKUP DATABASE FULL TO \"full_bak\" BACKUPSET '/opt/dm/bak/full_bak';")
            : QStringLiteral("-- RMAN 校验\n-- BACKUP DATABASE PLUS ARCHIVELOG;")));
    plan.append(makeSpec(
        DbaCheckCategory::SecurityParams,
        trText(QStringLiteral("审计与密码生命周期策略")),
        isDameng
            ? QStringLiteral("SELECT PARA_NAME, PARA_VALUE FROM V$DM_INI WHERE PARA_NAME IN ('ENABLE_AUDIT', 'PWD_POLICY', 'MAX_SESSIONS') AND ROWNUM <= 10;")
            : QStringLiteral("SELECT NAME, VALUE FROM V$PARAMETER WHERE NAME IN ('audit_trail', 'open_cursors', 'processes') AND ROWNUM <= 10;"),
        QStringLiteral("ALTER USER <USER_NAME> IDENTIFIED BY \"<PASSWORD>\";")));
    return plan;
}

QVector<DbaHealthCheckSpec> clickHousePlan() {
    QVector<DbaHealthCheckSpec> plan;
    plan.append(makeSpec(
        DbaCheckCategory::Connectivity,
        trText(QStringLiteral("版本与运行时长")),
        QStringLiteral("SELECT version() AS ver, uptime() AS uptime_sec;"),
        QStringLiteral("SELECT metric, value FROM system.metrics LIMIT 20;")));
    plan.append(makeSpec(
        DbaCheckCategory::Performance,
        trText(QStringLiteral("活跃查询与内存占用")),
        QStringLiteral("SELECT query_id, user, elapsed, read_rows, memory_usage FROM system.processes ORDER BY elapsed DESC LIMIT 15;"),
        QStringLiteral("KILL QUERY WHERE query_id = '<QUERY_ID>';")));
    plan.append(makeSpec(
        DbaCheckCategory::Locks,
        trText(QStringLiteral("正在执行的 Mutation 队列")),
        QStringLiteral("SELECT database, table, mutation_id, parts_to_do, latest_fail_reason "
                       "FROM system.mutations WHERE is_done = 0 LIMIT 20;"),
        QStringLiteral("KILL MUTATION WHERE table = '<table>' AND mutation_id = '<ID>';")));
    plan.append(makeSpec(
        DbaCheckCategory::Storage,
        trText(QStringLiteral("分片与压缩空间分布")),
        QStringLiteral("SELECT database, table, count() AS parts, sum(rows) AS total_rows, sum(bytes_on_disk) AS disk_bytes "
                       "FROM system.parts WHERE active = 1 GROUP BY database, table ORDER BY disk_bytes DESC LIMIT 10;"),
        QStringLiteral("OPTIMIZE TABLE <database>.<table>;")));
    plan.append(makeSpec(
        DbaCheckCategory::ReplicationBackup,
        trText(QStringLiteral("副本队列延迟")),
        QStringLiteral("SELECT database, table, num_tries, last_exception FROM system.replication_queue LIMIT 20;"),
        QStringLiteral("SYSTEM SYNC REPLICA <database>.<table>;")));
    plan.append(makeSpec(
        DbaCheckCategory::SecurityParams,
        trText(QStringLiteral("磁盘可用空间与配额")),
        QStringLiteral("SELECT name, path, free_space, total_space FROM system.disks LIMIT 10;"),
        QStringLiteral("SELECT name, value, changed FROM system.settings WHERE changed = 1 LIMIT 20;")));
    return plan;
}

QVector<DbaHealthCheckSpec> dorisStarRocksPlan() {
    QVector<DbaHealthCheckSpec> plan;
    plan.append(makeSpec(
        DbaCheckCategory::Connectivity,
        trText(QStringLiteral("FE 节点状态")),
        QStringLiteral("SHOW FRONTENDS;"),
        QStringLiteral("SHOW PROC '/frontends';")));
    plan.append(makeSpec(
        DbaCheckCategory::Performance,
        trText(QStringLiteral("BE 计算节点负载")),
        QStringLiteral("SHOW BACKENDS;"),
        QStringLiteral("SHOW FULL PROCESSLIST;")));
    plan.append(makeSpec(
        DbaCheckCategory::Locks,
        trText(QStringLiteral("未完成导入与事务")),
        QStringLiteral("SHOW LOAD ORDER BY CreateTime DESC LIMIT 15;"),
        QStringLiteral("CANCEL LOAD FROM <database> WHERE LABEL = '<LABEL>';")));
    plan.append(makeSpec(
        DbaCheckCategory::Storage,
        trText(QStringLiteral("库表存储容量分布")),
        QStringLiteral("SHOW DATA;"),
        QStringLiteral("ALTER TABLE <database>.<table> SET ('replication_num' = '3');")));
    plan.append(makeSpec(
        DbaCheckCategory::ReplicationBackup,
        trText(QStringLiteral("副本健康与快照配置")),
        QStringLiteral("SHOW BACKUP;"),
        QStringLiteral("SHOW SNAPSHOT ON <repo_name>;")));
    plan.append(makeSpec(
        DbaCheckCategory::SecurityParams,
        trText(QStringLiteral("安全与查询超时参数")),
        QStringLiteral("SHOW VARIABLES LIKE '%timeout%';"),
        QStringLiteral("SET GLOBAL query_timeout = 300;\nALTER USER '<USER>'@'%' IDENTIFIED BY '<PASSWORD>';")));
    return plan;
}

QVector<DbaHealthCheckSpec> db2Plan() {
    QVector<DbaHealthCheckSpec> plan;
    plan.append(makeSpec(
        DbaCheckCategory::Connectivity,
        trText(QStringLiteral("实例连接与数据库状态")),
        QStringLiteral("SELECT CURRENT SERVER AS db_name, CURRENT DATE AS today FROM SYSIBM.SYSDUMMY1 FETCH FIRST 1 ROWS ONLY;"),
        QStringLiteral("SELECT APPLICATION_HANDLE, SESSION_AUTH_ID FROM TABLE(MON_GET_CONNECTION(NULL, -1)) FETCH FIRST 20 ROWS ONLY;")));
    plan.append(makeSpec(
        DbaCheckCategory::Performance,
        trText(QStringLiteral("缓冲池命中率评估")),
        QStringLiteral("SELECT BP_NAME, POOL_DATA_L_READS, POOL_DATA_P_READS FROM TABLE(MON_GET_BUFFERPOOL('', -1)) FETCH FIRST 10 ROWS ONLY;"),
        QStringLiteral("ALTER BUFFERPOOL IBMDEFAULTBP SIZE AUTOMATIC;")));
    plan.append(makeSpec(
        DbaCheckCategory::Locks,
        trText(QStringLiteral("锁等待与死锁检测")),
        QStringLiteral("SELECT LOCK_NAME, LOCK_OBJECT_TYPE, LOCK_STATUS FROM TABLE(MON_GET_LOCKS(NULL, -1)) WHERE LOCK_STATUS = 'W' FETCH FIRST 20 ROWS ONLY;"),
        QStringLiteral("CALL SYSPROC.ADMIN_CMD('FORCE APPLICATION (<HANDLE>)');")));
    plan.append(makeSpec(
        DbaCheckCategory::Storage,
        trText(QStringLiteral("表空间容量概况")),
        QStringLiteral("SELECT TBSP_NAME, TBSP_TYPE, TBSP_TOTAL_PAGES, TBSP_USED_PAGES FROM TABLE(MON_GET_TABLESPACE('', -1)) FETCH FIRST 15 ROWS ONLY;"),
        QStringLiteral("CALL SYSPROC.ADMIN_CMD('REORG TABLE <SCHEMA>.<TABLE>');")));
    plan.append(makeSpec(
        DbaCheckCategory::ReplicationBackup,
        trText(QStringLiteral("HADR 与近期备份检查")),
        QStringLiteral("SELECT START_TIME, END_TIME, OPERATION, SQLCODE FROM SYSIBMADM.DB_HISTORY ORDER BY START_TIME DESC FETCH FIRST 10 ROWS ONLY;"),
        QStringLiteral("CALL SYSPROC.ADMIN_CMD('BACKUP DB <DB_NAME> ONLINE TO /backup');")));
    plan.append(makeSpec(
        DbaCheckCategory::SecurityParams,
        trText(QStringLiteral("核心数据库配置参数")),
        QStringLiteral("SELECT NAME, VALUE FROM SYSIBMADM.DBCFG WHERE NAME IN ('logfilsiz', 'logprimary', 'locktimeout') FETCH FIRST 10 ROWS ONLY;"),
        QStringLiteral("UPDATE DB CFG FOR <DB_NAME> USING LOCKTIMEOUT 30;")));
    return plan;
}

QVector<DbaHealthCheckSpec> sapHanaPlan() {
    QVector<DbaHealthCheckSpec> plan;
    plan.append(makeSpec(
        DbaCheckCategory::Connectivity,
        trText(QStringLiteral("服务状态与连接概览")),
        QStringLiteral("SELECT HOST, SERVICE_NAME, ACTIVE_STATUS FROM M_SERVICES LIMIT 20;"),
        QStringLiteral("SELECT CONNECTION_ID, USER_NAME, CONNECTION_STATUS FROM M_CONNECTIONS LIMIT 20;")));
    plan.append(makeSpec(
        DbaCheckCategory::Performance,
        trText(QStringLiteral("内存分配与峰值")),
        QStringLiteral("SELECT HOST, TOTAL_MEMORY_USED_SIZE, EFFECTIVE_ALLOCATION_LIMIT FROM M_HOST_RESOURCE_UTILIZATION LIMIT 10;"),
        QStringLiteral("ALTER SYSTEM ALTER CONFIGURATION ('global.ini', 'SYSTEM') SET ('memorymanager', 'global_allocation_limit') = '<MB>' WITH RECONFIGURE;")));
    plan.append(makeSpec(
        DbaCheckCategory::Locks,
        trText(QStringLiteral("阻塞事务检测")),
        QStringLiteral("SELECT BLOCKED_CONNECTION_ID, LOCK_OWNER_CONNECTION_ID, WAITING_SCHEMA_NAME, WAITING_OBJECT_NAME "
                       "FROM M_BLOCKED_TRANSACTIONS LIMIT 20;"),
        QStringLiteral("ALTER SYSTEM CANCEL SESSION '<CONNECTION_ID>';")));
    plan.append(makeSpec(
        DbaCheckCategory::Storage,
        trText(QStringLiteral("列存表内存占用 Top 10")),
        QStringLiteral("SELECT SCHEMA_NAME, TABLE_NAME, RECORD_COUNT, MEMORY_SIZE_IN_TOTAL "
                       "FROM M_CS_TABLES ORDER BY MEMORY_SIZE_IN_TOTAL DESC LIMIT 10;"),
        QStringLiteral("MERGE DELTA OF <SCHEMA>.<TABLE>;")));
    plan.append(makeSpec(
        DbaCheckCategory::ReplicationBackup,
        trText(QStringLiteral("近期备份记录")),
        QStringLiteral("SELECT ENTRY_TYPE_NAME, STATE_NAME, SYS_START_TIME FROM M_BACKUP_CATALOG ORDER BY SYS_START_TIME DESC LIMIT 10;"),
        QStringLiteral("BACKUP DATA USING FILE ('COMPLETE_DATA_BACKUP');")));
    plan.append(makeSpec(
        DbaCheckCategory::SecurityParams,
        trText(QStringLiteral("安全与密码策略参数")),
        QStringLiteral("SELECT KEY, VALUE FROM M_PASSWORD_POLICY LIMIT 20;"),
        QStringLiteral("ALTER USER <USER_NAME> PASSWORD '<PASSWORD>';")));
    return plan;
}

QVector<DbaHealthCheckSpec> cockroachYugabytePlan(DatabaseKind kind) {
    QVector<DbaHealthCheckSpec> plan = postgresPlan(false);
    if (kind == DatabaseKind::CockroachDb) {
        plan[0] = makeSpec(
            DbaCheckCategory::Connectivity,
            trText(QStringLiteral("集群节点存活状态")),
            QStringLiteral("SELECT node_id, address, is_live, replicas_leaders FROM crdb_internal.gossip_nodes LIMIT 20;"),
            QStringLiteral("SHOW CLUSTER SETTING version;"));
        plan[4] = makeSpec(
            DbaCheckCategory::ReplicationBackup,
            trText(QStringLiteral("不可用与欠副本 Range")),
            QStringLiteral("SELECT count(*) AS under_replicated FROM crdb_internal.ranges_no_leases WHERE voting_replicas < 3 LIMIT 1;"),
            QStringLiteral("SHOW BACKUPS IN 'nodelocal://1/backups';"));
    }
    return plan;
}

QVector<DbaHealthCheckSpec> genericPlan() {
    QVector<DbaHealthCheckSpec> plan;
    plan.append(makeSpec(
        DbaCheckCategory::Connectivity,
        trText(QStringLiteral("基础连通性校验")),
        QStringLiteral("SELECT 1 AS ok;"),
        QStringLiteral("-- 检查网络连通性与凭据配置（密码请使用安全凭据存储，勿硬编码）")));
    plan.append(makeSpec(
        DbaCheckCategory::Performance,
        trText(QStringLiteral("执行响应延迟采样")),
        QStringLiteral("SELECT 1 AS latency_probe;"),
        QStringLiteral("-- 结合数据库慢查询日志与 EXPLAIN 分析瓶颈 SQL")));
    plan.append(makeSpec(
        DbaCheckCategory::Locks,
        trText(QStringLiteral("并发锁定与事务状态")),
        QStringLiteral("SELECT 1 AS lock_probe;"),
        QStringLiteral("-- 保持事务短小，避免在事务中执行远程 RPC")));
    plan.append(makeSpec(
        DbaCheckCategory::Storage,
        trText(QStringLiteral("存储与索引健康检查")),
        QStringLiteral("SELECT 1 AS storage_probe;"),
        QStringLiteral("-- 定期清理历史归档数据并重建碎片索引")));
    plan.append(makeSpec(
        DbaCheckCategory::ReplicationBackup,
        trText(QStringLiteral("备份与恢复演练建议")),
        QStringLiteral("SELECT 1 AS backup_probe;"),
        QStringLiteral("-- 建议配置每日增量 + 每周全量备份并定期演练恢复")));
    plan.append(makeSpec(
        DbaCheckCategory::SecurityParams,
        trText(QStringLiteral("账号与传输安全检查")),
        QStringLiteral("SELECT 1 AS security_probe;"),
        QStringLiteral("-- 启用 TLS，遵循最小权限原则，凭据使用 <PASSWORD> 占位符管理")));
    return plan;
}

} // namespace

QString dbaCheckSeverityKey(DbaCheckSeverity severity) {
    switch (severity) {
    case DbaCheckSeverity::Pass: return QStringLiteral("pass");
    case DbaCheckSeverity::Info: return QStringLiteral("info");
    case DbaCheckSeverity::Warn: return QStringLiteral("warn");
    case DbaCheckSeverity::Critical: return QStringLiteral("critical");
    }
    return QStringLiteral("info");
}

QString dbaCheckSeverityLabel(DbaCheckSeverity severity) {
    switch (severity) {
    case DbaCheckSeverity::Pass: return trText(QStringLiteral("通过"));
    case DbaCheckSeverity::Info: return trText(QStringLiteral("提示"));
    case DbaCheckSeverity::Warn: return trText(QStringLiteral("警告"));
    case DbaCheckSeverity::Critical: return trText(QStringLiteral("严重"));
    }
    return trText(QStringLiteral("提示"));
}

QString dbaCheckCategoryKey(DbaCheckCategory category) {
    switch (category) {
    case DbaCheckCategory::Connectivity: return QStringLiteral("connectivity");
    case DbaCheckCategory::Performance: return QStringLiteral("performance");
    case DbaCheckCategory::Locks: return QStringLiteral("locks");
    case DbaCheckCategory::Storage: return QStringLiteral("storage");
    case DbaCheckCategory::ReplicationBackup: return QStringLiteral("replication_backup");
    case DbaCheckCategory::SecurityParams: return QStringLiteral("security_params");
    }
    return QStringLiteral("connectivity");
}

QString dbaCheckCategoryLabel(DbaCheckCategory category) {
    switch (category) {
    case DbaCheckCategory::Connectivity: return trText(QStringLiteral("连通与实例"));
    case DbaCheckCategory::Performance: return trText(QStringLiteral("性能与资源"));
    case DbaCheckCategory::Locks: return trText(QStringLiteral("锁与阻塞"));
    case DbaCheckCategory::Storage: return trText(QStringLiteral("存储与膨胀"));
    case DbaCheckCategory::ReplicationBackup: return trText(QStringLiteral("复制与备份"));
    case DbaCheckCategory::SecurityParams: return trText(QStringLiteral("安全与参数"));
    }
    return trText(QStringLiteral("连通与实例"));
}

QString redactSensitiveText(const QString &input, const QString &secret) {
    QString out = input;
    if (!secret.isEmpty() && int(secret.size()) >= 3)
        out.replace(secret, QStringLiteral("<PASSWORD>"));
    static const QRegularExpression kPwdAssignRe(
        QStringLiteral(R"((?i)\b(password|passwd|pwd|identified\s+by)\s*(=|\s)\s*'([^']*)')"));
    out.replace(kPwdAssignRe, QStringLiteral("\\1\\2'<PASSWORD>'"));
    static const QRegularExpression kPwdDoubleRe(
        QStringLiteral(R"re((?i)\b(password|passwd|pwd|identified\s+by)\s*(=|\s)\s*"([^"]*)")re"));
    out.replace(kPwdDoubleRe, QStringLiteral("\\1\\2\"<PASSWORD>\""));
    return out;
}

QString sanitizeHealthConnectionLabel(const ConnectionProfile &profile) {
    const QString host = profile.host.trimmed().isEmpty() ? QStringLiteral("localhost") : profile.host.trimmed();
    const QString name = profile.name.trimmed().isEmpty() ? host : profile.name.trimmed();
    const QString db = profile.database.trimmed().isEmpty() ? QStringLiteral("(default)") : profile.database.trimmed();
    const QString user = profile.user.trimmed().isEmpty() ? QStringLiteral("(anonymous)") : profile.user.trimmed();
    const QString raw = QStringLiteral("%1 · %2@%3:%4/%5")
                            .arg(name, user, host)
                            .arg(profile.port)
                            .arg(db);
    return redactSensitiveText(raw, profile.password);
}

int computeDbaHealthScore(const QVector<DbaCheckItem> &items) {
    int score = 100;
    for (int i = 0; i < int(items.size()); ++i) {
        const DbaCheckSeverity sev = items.at(i).severity;
        if (sev == DbaCheckSeverity::Warn)
            score -= kWarnPenalty;
        else if (sev == DbaCheckSeverity::Critical)
            score -= kCriticalPenalty;
    }
    return std::clamp(score, 0, 100);
}

void finalizeDbaHealthReportCounts(DbaHealthReport &report) {
    report.passCount = 0;
    report.infoCount = 0;
    report.warnCount = 0;
    report.criticalCount = 0;
    for (int i = 0; i < int(report.items.size()); ++i) {
        switch (report.items.at(i).severity) {
        case DbaCheckSeverity::Pass: ++report.passCount; break;
        case DbaCheckSeverity::Info: ++report.infoCount; break;
        case DbaCheckSeverity::Warn: ++report.warnCount; break;
        case DbaCheckSeverity::Critical: ++report.criticalCount; break;
        }
    }
    report.healthScore = computeDbaHealthScore(report.items);
}

QVector<DbaHealthCheckSpec> buildDbaHealthCheckPlan(DatabaseKind kind) {
    if (isDistributedPostgres(kind))
        return cockroachYugabytePlan(kind);
    if (usesGaussCatalog(kind))
        return postgresPlan(true);
    if (usesPostgresCompatibleSql(kind) || usesRenamedPostgresCatalog(kind) ||
        usesPostgresCatalogDdl(kind)) {
        return postgresPlan(false);
    }
    if (isAnalyticalMySql(kind))
        return dorisStarRocksPlan();
    if (isMySqlFamily(kind))
        return mysqlPlan(kind == DatabaseKind::TiDB || kind == DatabaseKind::OceanBase);
    if (kind == DatabaseKind::SQLServer)
        return sqlServerPlan();
    if (usesOracleSql(kind))
        return oracleStylePlan(false);
    if (kind == DatabaseKind::Dameng)
        return oracleStylePlan(true);
    if (kind == DatabaseKind::ClickHouse)
        return clickHousePlan();
    if (kind == DatabaseKind::Db2)
        return db2Plan();
    if (kind == DatabaseKind::SapHana)
        return sapHanaPlan();
    return genericPlan();
}

DbaHealthReport runDbaHealthInspection(const ConnectionProfile &profile,
                                       const Cancellation &cancel) {
    DbaHealthReport report;
    report.engineName = databaseKindName(profile.driver);
    report.connectionLabel = sanitizeHealthConnectionLabel(profile);
    report.generatedAtIso = nowIsoUtc();

    if (cancel && cancel->load()) {
        DbaCheckItem item;
        item.category = DbaCheckCategory::Connectivity;
        item.title = trText(QStringLiteral("实机体检已取消"));
        item.severity = DbaCheckSeverity::Info;
        item.metricSummary = trText(QStringLiteral("已取消"));
        item.detail = trText(QStringLiteral("在建立连接前收到取消请求。"));
        report.items.append(item);
        finalizeDbaHealthReportCounts(report);
        return report;
    }

    const QVector<DbaHealthCheckSpec> plan = buildDbaHealthCheckPlan(profile.driver);
    std::unique_ptr<Database> db;
    try {
        db = connectDatabase(profile);
    } catch (const std::exception &e) {
        DbaCheckItem item;
        item.category = DbaCheckCategory::Connectivity;
        item.title = trText(QStringLiteral("数据库连接失败"));
        item.severity = DbaCheckSeverity::Critical;
        item.metricSummary = trText(QStringLiteral("连接异常"));
        item.detail = redactSensitiveText(QString::fromUtf8(e.what()), profile.password);
        item.remediationSql = QStringLiteral("-- 请核查主机端口、网络防火墙与账号凭据（使用 <PASSWORD> 占位符）");
        report.items.append(item);
        finalizeDbaHealthReportCounts(report);
        return report;
    } catch (...) {
        DbaCheckItem item;
        item.category = DbaCheckCategory::Connectivity;
        item.title = trText(QStringLiteral("数据库连接失败"));
        item.severity = DbaCheckSeverity::Critical;
        item.metricSummary = trText(QStringLiteral("未知异常"));
        item.detail = trText(QStringLiteral("建立数据库连接时发生未知错误。"));
        report.items.append(item);
        finalizeDbaHealthReportCounts(report);
        return report;
    }

    if (!db) {
        DbaCheckItem item;
        item.category = DbaCheckCategory::Connectivity;
        item.title = trText(QStringLiteral("驱动未返回有效会话"));
        item.severity = DbaCheckSeverity::Critical;
        item.metricSummary = trText(QStringLiteral("会话为空"));
        item.detail = trText(QStringLiteral("当前驱动暂不可用或未能初始化连接。"));
        report.items.append(item);
        finalizeDbaHealthReportCounts(report);
        return report;
    }

    const QueryLimits limits = healthQueryLimits();
    for (int i = 0; i < int(plan.size()); ++i) {
        if (cancel && cancel->load()) {
            DbaCheckItem cancelledItem;
            cancelledItem.category = DbaCheckCategory::Connectivity;
            cancelledItem.title = trText(QStringLiteral("后续检查已取消"));
            cancelledItem.severity = DbaCheckSeverity::Info;
            cancelledItem.metricSummary = trText(QStringLiteral("已中断"));
            cancelledItem.detail = trText(QStringLiteral("已完成 %1 / %2 项检查。"))
                                       .arg(i)
                                       .arg(int(plan.size()));
            report.items.append(cancelledItem);
            break;
        }

        const DbaHealthCheckSpec &spec = plan.at(i);
        DbaCheckItem item;
        item.category = spec.category;
        item.title = spec.title;
        item.remediationSql = redactSensitiveText(spec.remediationSql, profile.password);

        try {
            const QueryResult res = db->execute(spec.sql, limits, cancel ? cancel : cancellation());
            if (res.cancelled) {
                item.severity = DbaCheckSeverity::Info;
                item.metricSummary = trText(QStringLiteral("已取消"));
                item.detail = trText(QStringLiteral("执行该检查项时被用户取消。"));
            } else if (!res.error.isEmpty()) {
                const QString safeErr = redactSensitiveText(res.error, profile.password);
                item.severity = isPermissionOrMissingObjectError(safeErr)
                                    ? DbaCheckSeverity::Info
                                    : DbaCheckSeverity::Warn;
                item.metricSummary = isPermissionOrMissingObjectError(safeErr)
                                         ? trText(QStringLiteral("权限或视图不可用"))
                                         : trText(QStringLiteral("采样异常"));
                item.detail = safeErr;
            } else {
                int rowCount = 0;
                item.metricSummary = redactSensitiveText(summarizeQueryResult(res, rowCount), profile.password);
                QString detail;
                item.severity = evaluateCheckResult(spec, res, detail);
                item.detail = redactSensitiveText(detail, profile.password);
            }
        } catch (const std::exception &e) {
            const QString safeErr = redactSensitiveText(QString::fromUtf8(e.what()), profile.password);
            item.severity = DbaCheckSeverity::Info;
            item.metricSummary = trText(QStringLiteral("跳过检查"));
            item.detail = safeErr;
        } catch (...) {
            item.severity = DbaCheckSeverity::Info;
            item.metricSummary = trText(QStringLiteral("跳过检查"));
            item.detail = trText(QStringLiteral("执行只读采样时发生未知异常，已安全跳过。"));
        }

        report.items.append(item);
    }

    finalizeDbaHealthReportCounts(report);
    return report;
}

DbaHealthReport buildDemoDbaHealthReport(const ConnectionProfile &profile) {
    DbaHealthReport report;
    report.engineName = profile.driver == DatabaseKind::Unknown
                            ? QStringLiteral("PostgreSQL")
                            : databaseKindName(profile.driver);
    report.connectionLabel = sanitizeHealthConnectionLabel(profile);
    report.generatedAtIso = nowIsoUtc();

    const QVector<DbaHealthCheckSpec> plan = buildDbaHealthCheckPlan(profile.driver);
    const QString connRem = !plan.isEmpty() ? plan.at(0).remediationSql : QStringLiteral("SELECT 1;");
    const QString perfRem = int(plan.size()) > 1 ? plan.at(1).remediationSql : QStringLiteral("SELECT 1;");
    const QString lockRem = int(plan.size()) > 2 ? plan.at(2).remediationSql : QStringLiteral("SELECT 1;");
    const QString storRem = int(plan.size()) > 3 ? plan.at(3).remediationSql : QStringLiteral("SELECT 1;");
    const QString replRem = int(plan.size()) > 4 ? plan.at(4).remediationSql : QStringLiteral("SELECT 1;");
    const QString secRem = int(plan.size()) > 5 ? plan.at(5).remediationSql : QStringLiteral("SELECT 1;");

    auto addItem = [&](DbaCheckCategory cat,
                       const QString &title,
                       DbaCheckSeverity sev,
                       const QString &metric,
                       const QString &detail,
                       const QString &remSql) {
        DbaCheckItem item;
        item.category = cat;
        item.title = title;
        item.severity = sev;
        item.metricSummary = redactSensitiveText(metric, profile.password);
        item.detail = redactSensitiveText(detail, profile.password);
        item.remediationSql = redactSensitiveText(remSql, profile.password);
        report.items.append(item);
    };

    addItem(DbaCheckCategory::Connectivity,
            trText(QStringLiteral("实例连通与延迟探针")),
            DbaCheckSeverity::Pass,
            QStringLiteral("RTT 4 ms / 活跃会话 18"),
            trText(QStringLiteral("演示采样显示实例响应稳定，连接池利用率处于健康区间（36%）。")),
            connRem);
    addItem(DbaCheckCategory::Connectivity,
            trText(QStringLiteral("最大连接数余量")),
            DbaCheckSeverity::Pass,
            QStringLiteral("36 / 200 (18%)"),
            trText(QStringLiteral("当前并发连接远低于上限，可从容应对业务高峰突增。")),
            connRem);
    addItem(DbaCheckCategory::Performance,
            trText(QStringLiteral("缓冲池 / 共享缓存命中率")),
            DbaCheckSeverity::Pass,
            QStringLiteral("99.42%"),
            trText(QStringLiteral("热数据主要驻留内存，物理磁盘随机读压力较低。")),
            perfRem);
    addItem(DbaCheckCategory::Performance,
            trText(QStringLiteral("慢查询与全表扫描热点")),
            DbaCheckSeverity::Warn,
            QStringLiteral("23 条 > 1s SQL"),
            trText(QStringLiteral("订单检索与报表聚合 SQL 在近 1 小时内出现多次高耗时全表扫描，建议补充联合索引。")),
            perfRem);
    addItem(DbaCheckCategory::Locks,
            trText(QStringLiteral("阻塞锁与长事务等待链")),
            DbaCheckSeverity::Critical,
            QStringLiteral("7 条锁等待 / 最长 48s"),
            trText(QStringLiteral("检测到批处理事务长期持有排他锁导致写入请求排队，存在接口超时与连接打满风险。")),
            lockRem);
    addItem(DbaCheckCategory::Storage,
            trText(QStringLiteral("表空间容量与膨胀评估")),
            DbaCheckSeverity::Warn,
            QStringLiteral("死元组 1.8M / 空间 78%"),
            trText(QStringLiteral("核心流水表近期批量删除后尚未回收空间，建议在低峰窗口执行统计更新与空间整理。")),
            storRem);
    addItem(DbaCheckCategory::Storage,
            trText(QStringLiteral("索引覆盖与冗余度分析")),
            DbaCheckSeverity::Info,
            QStringLiteral("发现 3 个低频二级索引"),
            trText(QStringLiteral("部分历史索引 30 天内未命中扫描，可评估是否合并以降低写入放大。")),
            storRem);
    addItem(DbaCheckCategory::ReplicationBackup,
            trText(QStringLiteral("主备复制延迟状态")),
            DbaCheckSeverity::Pass,
            QStringLiteral("延迟 0.3s (同步正常)"),
            trText(QStringLiteral("备节点日志应用紧跟主库，当前具备秒级故障切换条件。")),
            replRem);
    addItem(DbaCheckCategory::ReplicationBackup,
            trText(QStringLiteral("近期备份校验状态")),
            DbaCheckSeverity::Info,
            QStringLiteral("最近全备 14 小时前"),
            trText(QStringLiteral("备份任务正常完成，建议每月至少执行一次隔离环境恢复演练。")),
            replRem);
    addItem(DbaCheckCategory::SecurityParams,
            trText(QStringLiteral("TLS 传输加密与账号策略")),
            DbaCheckSeverity::Pass,
            QStringLiteral("TLS 已启用 / 最小权限合规"),
            trText(QStringLiteral("未发现明文口令或空密码高危账号，密码变更示例已使用 <PASSWORD> 占位符脱敏。")),
            secRem);

    finalizeDbaHealthReportCounts(report);
    return report;
}

QString renderDbaHealthReportMarkdown(const DbaHealthReport &report) {
    QStringList lines;
    lines.append(trText(QStringLiteral("# DBA 健康体检报告")));
    lines.append(QString{});
    lines.append(QStringLiteral("| %1 | %2 |")
                     .arg(trText(QStringLiteral("项目")), trText(QStringLiteral("值"))));
    lines.append(QStringLiteral("| --- | --- |"));
    lines.append(QStringLiteral("| %1 | %2 |")
                     .arg(trText(QStringLiteral("数据库引擎")), mdCellEsc(report.engineName)));
    lines.append(QStringLiteral("| %1 | %2 |")
                     .arg(trText(QStringLiteral("目标连接")), mdCellEsc(redactSensitiveText(report.connectionLabel))));
    lines.append(QStringLiteral("| %1 | %2 |")
                     .arg(trText(QStringLiteral("生成时间")), mdCellEsc(report.generatedAtIso)));
    lines.append(QStringLiteral("| %1 | **%2 / 100** (%3) |")
                     .arg(trText(QStringLiteral("健康评分")))
                     .arg(report.healthScore)
                     .arg(scoreBandLabel(report.healthScore)));
    lines.append(QStringLiteral("| %1 | %2 |")
                     .arg(trText(QStringLiteral("结果统计")))
                     .arg(trText(QStringLiteral("通过 %1 · 提示 %2 · 警告 %3 · 严重 %4"))
                              .arg(report.passCount)
                              .arg(report.infoCount)
                              .arg(report.warnCount)
                              .arg(report.criticalCount)));
    lines.append(QString{});
    lines.append(trText(QStringLiteral("## 明细检查项")));
    lines.append(QString{});
    lines.append(QStringLiteral("| %1 | %2 | %3 | %4 | %5 |")
                     .arg(trText(QStringLiteral("严重度")),
                          trText(QStringLiteral("类别")),
                          trText(QStringLiteral("检查项")),
                          trText(QStringLiteral("指标摘要")),
                          trText(QStringLiteral("说明"))));
    lines.append(QStringLiteral("| --- | --- | --- | --- | --- |"));

    for (int i = 0; i < int(report.items.size()); ++i) {
        const DbaCheckItem &item = report.items.at(i);
        lines.append(QStringLiteral("| %1 | %2 | %3 | %4 | %5 |")
                         .arg(mdCellEsc(dbaCheckSeverityLabel(item.severity)),
                              mdCellEsc(dbaCheckCategoryLabel(item.category)),
                              mdCellEsc(redactSensitiveText(item.title)),
                              mdCellEsc(redactSensitiveText(item.metricSummary)),
                              mdCellEsc(redactSensitiveText(item.detail))));
    }

    lines.append(QString{});
    lines.append(trText(QStringLiteral("## 修复建议与参考 SQL")));
    lines.append(QString{});
    int remCount = 0;
    for (int i = 0; i < int(report.items.size()); ++i) {
        const DbaCheckItem &item = report.items.at(i);
        const QString safeSql = redactSensitiveText(item.remediationSql.trimmed());
        if (safeSql.isEmpty())
            continue;
        ++remCount;
        lines.append(QStringLiteral("### %1. [%2] %3")
                         .arg(remCount)
                         .arg(dbaCheckSeverityLabel(item.severity),
                              redactSensitiveText(item.title)));
        lines.append(QStringLiteral("```sql"));
        lines.append(safeSql);
        lines.append(QStringLiteral("```"));
        lines.append(QString{});
    }
    return lines.join(QLatin1Char('\n'));
}

QString renderDbaHealthReportHtml(const DbaHealthReport &report) {
    const QString scoreColor = scoreBandColor(report.healthScore);
    QString html;
    html.reserve(4096);
    html += QStringLiteral(
        "<!DOCTYPE html><html lang=\"zh-CN\"><head><meta charset=\"utf-8\">"
        "<title>%1</title>"
        "<style>"
        "body{font-family:-apple-system,'PingFang SC','Microsoft YaHei',sans-serif;color:#1e293b;background:#ffffff;margin:0;padding:24px;line-height:1.5;}"
        ".banner{border:1px solid #cbd5e1;border-radius:10px;padding:18px 20px;margin-bottom:18px;background:#f8fafc;}"
        ".title{font-size:20px;font-weight:700;margin:0 0 6px 0;color:#0f172a;}"
        ".meta{font-size:12px;color:#475569;margin:0;}"
        ".score{font-size:28px;font-weight:800;color:%2;margin-top:8px;}"
        ".pills{margin-top:12px;}"
        ".pill{display:inline-block;padding:3px 10px;margin-right:8px;border-radius:12px;font-size:12px;font-weight:600;}"
        "h2{font-size:15px;font-weight:700;color:#0f172a;border-bottom:1px solid #e2e8f0;padding-bottom:6px;margin:20px 0 10px 0;}"
        "table{width:100%;border-collapse:collapse;font-size:12px;margin-bottom:16px;}"
        "th,td{border:1px solid #e2e8f0;padding:7px 9px;text-align:left;vertical-align:top;}"
        "th{background:#f1f5f9;font-weight:700;color:#334155;}"
        ".sql-card{border:1px solid #cbd5e1;border-radius:8px;padding:10px 12px;margin-bottom:10px;background:#f8fafc;}"
        ".sql-title{font-size:12px;font-weight:700;margin:0 0 6px 0;color:#0f172a;}"
        "pre{margin:0;font-family:'SF Mono','Menlo','Consolas',monospace;font-size:11px;white-space:pre-wrap;color:#0f172a;}"
        "</style></head><body>")
                .arg(htmlEsc(trText(QStringLiteral("DBA 健康体检报告"))), scoreColor);

    html += QStringLiteral(
                "<div class=\"banner\">"
                "<p class=\"title\">%1</p>"
                "<p class=\"meta\">%2: %3 &nbsp;|&nbsp; %4: %5 &nbsp;|&nbsp; %6: %7</p>"
                "<div class=\"score\">%8 / 100 &nbsp;<span style=\"font-size:14px;\">(%9)</span></div>"
                "<div class=\"pills\">"
                "<span class=\"pill\" style=\"background:#e8f6ee;color:#1f7a4c;\">&nbsp;%10: %11&nbsp;</span>&nbsp;&nbsp;&nbsp;"
                "<span class=\"pill\" style=\"background:#eaf2ff;color:#2563eb;\">&nbsp;%12: %13&nbsp;</span>&nbsp;&nbsp;&nbsp;"
                "<span class=\"pill\" style=\"background:#fef3e2;color:#b45309;\">&nbsp;%14: %15&nbsp;</span>&nbsp;&nbsp;&nbsp;"
                "<span class=\"pill\" style=\"background:#fdecec;color:#b91c1c;\">&nbsp;%16: %17&nbsp;</span>"
                "</div></div>")
                .arg(htmlEsc(trText(QStringLiteral("DBA 健康体检报告"))),
                     htmlEsc(trText(QStringLiteral("数据库引擎"))),
                     htmlEsc(report.engineName),
                     htmlEsc(trText(QStringLiteral("目标连接"))),
                     htmlEsc(redactSensitiveText(report.connectionLabel)),
                     htmlEsc(trText(QStringLiteral("生成时间"))),
                     htmlEsc(report.generatedAtIso))
                .arg(report.healthScore)
                .arg(htmlEsc(scoreBandLabel(report.healthScore)),
                     htmlEsc(trText(QStringLiteral("通过"))))
                .arg(report.passCount)
                .arg(htmlEsc(trText(QStringLiteral("提示"))))
                .arg(report.infoCount)
                .arg(htmlEsc(trText(QStringLiteral("警告"))))
                .arg(report.warnCount)
                .arg(htmlEsc(trText(QStringLiteral("严重"))))
                .arg(report.criticalCount);

    html += QStringLiteral("<h2>%1</h2><table><thead><tr><th>%2</th><th>%3</th><th>%4</th><th>%5</th><th>%6</th></tr></thead><tbody>")
                .arg(htmlEsc(trText(QStringLiteral("明细检查项"))),
                     htmlEsc(trText(QStringLiteral("严重度"))),
                     htmlEsc(trText(QStringLiteral("类别"))),
                     htmlEsc(trText(QStringLiteral("检查项"))),
                     htmlEsc(trText(QStringLiteral("指标摘要"))),
                     htmlEsc(trText(QStringLiteral("说明"))));

    for (int i = 0; i < int(report.items.size()); ++i) {
        const DbaCheckItem &item = report.items.at(i);
        html += QStringLiteral(
                    "<tr>"
                    "<td><span class=\"pill\" style=\"background:%1;color:%2;margin:0;\">%3</span></td>"
                    "<td>%4</td><td>%5</td><td>%6</td><td>%7</td></tr>")
                    .arg(severityBadgeBg(item.severity),
                         severityBadgeColor(item.severity),
                         htmlEsc(dbaCheckSeverityLabel(item.severity)),
                         htmlEsc(dbaCheckCategoryLabel(item.category)),
                         htmlEsc(redactSensitiveText(item.title)),
                         htmlEsc(redactSensitiveText(item.metricSummary)),
                         htmlEsc(redactSensitiveText(item.detail)));
    }
    html += QStringLiteral("</tbody></table>");

    html += QStringLiteral("<h2>%1</h2>").arg(htmlEsc(trText(QStringLiteral("修复建议与参考 SQL"))));
    for (int i = 0; i < int(report.items.size()); ++i) {
        const DbaCheckItem &item = report.items.at(i);
        const QString safeSql = redactSensitiveText(item.remediationSql.trimmed());
        if (safeSql.isEmpty())
            continue;
        html += QStringLiteral(
                    "<div class=\"sql-card\">"
                    "<p class=\"sql-title\">[%1] %2</p>"
                    "<pre><code>%3</code></pre></div>")
                    .arg(htmlEsc(dbaCheckSeverityLabel(item.severity)),
                         htmlEsc(redactSensitiveText(item.title)),
                         htmlEsc(safeSql));
    }

    html += QStringLiteral("</body></html>");
    return html;
}

} // namespace quesail
