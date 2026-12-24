// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sqlserver_dba_ops.hpp"

#include "quesail/i18n.hpp"
#include "quesail/sqlserver_dba.hpp"

#include <QSet>
#include <QStringList>
#include <QVariant>

#include <algorithm>
#include <stdexcept>

namespace quesail {
namespace {

constexpr int kMinRows = 1;
constexpr int kMaxRows = 500;
constexpr int kOpsMaxBytes = 4 * 1024 * 1024;
constexpr int kOpsMaxCellBytes = 32768;

QueryLimits opsQueryLimits(int limit) {
    const int bounded = std::clamp(limit, kMinRows, kMaxRows);
    return QueryLimits{bounded, kOpsMaxBytes, kOpsMaxCellBytes};
}

bool hasControlChars(const QString &value, bool allowNewlines) {
    for (int i = 0; i < int(value.size()); ++i) {
        const ushort ch = value.at(i).unicode();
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

QString validateSingleLine(const QString &raw, const QString &label, bool required = true) {
    const QString trimmed = raw.trimmed();
    if (required && trimmed.isEmpty()) {
        throw std::runtime_error(trText(QStringLiteral("%1不能为空")).arg(label).toStdString());
    }
    if (hasControlChars(trimmed, false)) {
        throw std::runtime_error(trText(QStringLiteral("%1包含非法控制字符")).arg(label).toStdString());
    }
    return trimmed;
}

QString quoteNString(const QString &raw, const QString &label, bool required = true) {
    QString val = validateSingleLine(raw, label, required);
    val.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QStringLiteral("N'") + val + QLatin1Char('\'');
}

int findCol(const QueryResult &result, const QStringList &candidates, int fallback = -1) {
    for (int i = 0; i < int(candidates.size()); ++i) {
        const QString &cand = candidates.at(i);
        for (int c = 0; c < int(result.columns.size()); ++c) {
            if (result.columns.at(c).trimmed().compare(cand, Qt::CaseInsensitive) == 0)
                return c;
        }
    }
    return fallback;
}

QString cellStr(const QVector<QVariant> &row, int idx) {
    if (idx < 0 || idx >= int(row.size()))
        return {};
    const QVariant &v = row.at(idx);
    if (!v.isValid() || v.isNull())
        return {};
    return v.toString().trimmed();
}

qint64 cellInt64(const QVector<QVariant> &row, int idx) {
    if (idx < 0 || idx >= int(row.size()))
        return 0;
    const QVariant &v = row.at(idx);
    if (!v.isValid() || v.isNull())
        return 0;
    bool ok = false;
    const qint64 n = v.toLongLong(&ok);
    return ok ? n : static_cast<qint64>(v.toDouble());
}

int cellInt(const QVector<QVariant> &row, int idx) {
    return static_cast<int>(cellInt64(row, idx));
}

bool cellBool(const QVector<QVariant> &row, int idx) {
    if (idx < 0 || idx >= int(row.size()))
        return false;
    const QVariant &v = row.at(idx);
    if (!v.isValid() || v.isNull())
        return false;
    if (v.userType() == QMetaType::Bool)
        return v.toBool();
    const QString s = v.toString().trimmed().toLower();
    if (s == QLatin1String("true") || s == QLatin1String("yes") || s == QLatin1String("1"))
        return true;
    return cellInt64(row, idx) != 0;
}

QString mapRunStatusCode(const QString &raw) {
    bool ok = false;
    const int code = raw.toInt(&ok);
    if (!ok)
        return raw.isEmpty() ? QStringLiteral("UNKNOWN") : raw.toUpper();
    switch (code) {
    case 0:
        return QStringLiteral("FAILED");
    case 1:
        return QStringLiteral("SUCCEEDED");
    case 2:
        return QStringLiteral("RETRY");
    case 3:
        return QStringLiteral("CANCELED");
    case 4:
        return QStringLiteral("IN_PROGRESS");
    default:
        return QStringLiteral("UNKNOWN");
    }
}

} // namespace

// ---------------------------------------------------------------------------
// 1. SQL Server Agent Jobs
// ---------------------------------------------------------------------------

QString buildSqlServerAgentJobsSql(int limit) {
    const int topN = std::clamp(limit, kMinRows, kMaxRows);
    return QStringLiteral(
               "SELECT TOP (%1)\n"
               "    CAST(j.job_id AS NVARCHAR(64)) AS job_id,\n"
               "    j.name AS job_name,\n"
               "    j.enabled,\n"
               "    COALESCE(c.name, N'') AS category_name,\n"
               "    COALESCE(j.description, N'') AS description,\n"
               "    COALESCE(h.run_status, -1) AS last_run_status,\n"
               "    CASE WHEN h.run_date IS NULL THEN N''\n"
               "         ELSE CONVERT(NVARCHAR(19), msdb.dbo.agent_datetime(h.run_date, h.run_time), 120) END AS last_run_time,\n"
               "    COALESCE((h.run_duration / 10000) * 3600 + ((h.run_duration % 10000) / 100) * 60 + (h.run_duration % 100), 0) AS last_run_duration_sec\n"
               "FROM msdb.dbo.sysjobs AS j\n"
               "LEFT JOIN msdb.dbo.syscategories AS c ON c.category_id = j.category_id\n"
               "OUTER APPLY (\n"
               "    SELECT TOP (1) sh.run_status, sh.run_date, sh.run_time, sh.run_duration\n"
               "    FROM msdb.dbo.sysjobhistory AS sh\n"
               "    WHERE sh.job_id = j.job_id AND sh.step_id = 0\n"
               "    ORDER BY sh.instance_id DESC\n"
               ") AS h\n"
               "ORDER BY j.name ASC;")
        .arg(topN);
}

QVector<SqlServerAgentJobEntry> parseSqlServerAgentJobs(const QueryResult &result) {
    QVector<SqlServerAgentJobEntry> out;
    const int idCol = findCol(result, QStringList{QStringLiteral("job_id")}, 0);
    const int nameCol = findCol(result, QStringList{QStringLiteral("job_name"), QStringLiteral("name")}, 1);
    const int enabledCol = findCol(result, QStringList{QStringLiteral("enabled")}, 2);
    const int catCol = findCol(result, QStringList{QStringLiteral("category_name"), QStringLiteral("category")}, 3);
    const int descCol = findCol(result, QStringList{QStringLiteral("description")}, 4);
    const int statusCol = findCol(result, QStringList{QStringLiteral("last_run_status"), QStringLiteral("run_status")}, 5);
    const int timeCol = findCol(result, QStringList{QStringLiteral("last_run_time"), QStringLiteral("run_time")}, 6);
    const int durCol = findCol(result, QStringList{QStringLiteral("last_run_duration_sec"), QStringLiteral("duration_sec")}, 7);

    out.reserve(int(result.rows.size()));
    for (int i = 0; i < int(result.rows.size()); ++i) {
        const auto &row = result.rows.at(i);
        SqlServerAgentJobEntry entry;
        entry.jobId = cellStr(row, idCol);
        entry.name = cellStr(row, nameCol);
        entry.enabled = cellBool(row, enabledCol);
        entry.category = cellStr(row, catCol);
        entry.description = cellStr(row, descCol);
        entry.lastRunStatus = mapRunStatusCode(cellStr(row, statusCol));
        entry.lastRunTime = cellStr(row, timeCol);
        entry.lastRunDurationSec = std::max(0, cellInt(row, durCol));
        if (!entry.name.isEmpty())
            out.append(entry);
    }
    return out;
}

QString buildSqlServerStartAgentJobSql(const QString &jobName, const QString &stepName) {
    const QString quotedJob = quoteNString(jobName, trText(QStringLiteral("Agent 作业名")), true);
    QString sql = QStringLiteral("EXEC msdb.dbo.sp_start_job @job_name = %1").arg(quotedJob);
    if (!stepName.trimmed().isEmpty()) {
        const QString quotedStep = quoteNString(stepName, trText(QStringLiteral("作业步骤名")), true);
        sql += QStringLiteral(", @step_name = %1").arg(quotedStep);
    }
    sql += QLatin1Char(';');
    return sql;
}

QString buildSqlServerStopAgentJobSql(const QString &jobName) {
    const QString quotedJob = quoteNString(jobName, trText(QStringLiteral("Agent 作业名")), true);
    return QStringLiteral("EXEC msdb.dbo.sp_stop_job @job_name = %1;").arg(quotedJob);
}

// ---------------------------------------------------------------------------
// 2. Always On Availability Groups (AG)
// ---------------------------------------------------------------------------

QString buildSqlServerAlwaysOnAgSql() {
    return QStringLiteral(
        "SELECT TOP (200)\n"
        "    ag.name AS group_name,\n"
        "    ar.replica_server_name,\n"
        "    rs.is_local,\n"
        "    COALESCE(rs.role_desc, N'UNKNOWN') AS role_desc,\n"
        "    COALESCE(rs.operational_state_desc, N'UNKNOWN') AS operational_state_desc,\n"
        "    COALESCE(rs.connected_state_desc, N'UNKNOWN') AS connected_state_desc,\n"
        "    COALESCE(rs.synchronization_health_desc, N'UNKNOWN') AS synchronization_health_desc,\n"
        "    COALESCE(CONVERT(NVARCHAR(19), MAX(drs.last_commit_time), 120), N'') AS last_commit_time,\n"
        "    COALESCE(ar.availability_mode_desc, N'') AS availability_mode_desc,\n"
        "    COALESCE(ar.failover_mode_desc, N'') AS failover_mode_desc\n"
        "FROM sys.dm_hadr_availability_replica_states AS rs\n"
        "INNER JOIN sys.availability_replicas AS ar ON ar.replica_id = rs.replica_id\n"
        "INNER JOIN sys.availability_groups AS ag ON ag.group_id = rs.group_id\n"
        "LEFT JOIN sys.dm_hadr_database_replica_states AS drs\n"
        "    ON drs.group_id = rs.group_id AND drs.replica_id = rs.replica_id\n"
        "GROUP BY\n"
        "    ag.name, ar.replica_server_name, rs.is_local, rs.role_desc,\n"
        "    rs.operational_state_desc, rs.connected_state_desc,\n"
        "    rs.synchronization_health_desc, ar.availability_mode_desc, ar.failover_mode_desc\n"
        "ORDER BY ag.name ASC, ar.replica_server_name ASC;");
}

QVector<SqlServerAgReplicaStatus> parseSqlServerAlwaysOnAg(const QueryResult &result) {
    QVector<SqlServerAgReplicaStatus> out;
    const int agCol = findCol(result, QStringList{QStringLiteral("group_name"), QStringLiteral("ag_name")}, 0);
    const int srvCol = findCol(result, QStringList{QStringLiteral("replica_server_name"), QStringLiteral("server_name")}, 1);
    const int localCol = findCol(result, QStringList{QStringLiteral("is_local")}, 2);
    const int roleCol = findCol(result, QStringList{QStringLiteral("role_desc"), QStringLiteral("role")}, 3);
    const int opCol = findCol(result, QStringList{QStringLiteral("operational_state_desc"), QStringLiteral("operational_state")}, 4);
    const int connCol = findCol(result, QStringList{QStringLiteral("connected_state_desc"), QStringLiteral("connected_state")}, 5);
    const int syncCol = findCol(result, QStringList{QStringLiteral("synchronization_health_desc"), QStringLiteral("sync_health")}, 6);
    const int commitCol = findCol(result, QStringList{QStringLiteral("last_commit_time")}, 7);
    const int modeCol = findCol(result, QStringList{QStringLiteral("availability_mode_desc"), QStringLiteral("availability_mode")}, 8);
    const int failCol = findCol(result, QStringList{QStringLiteral("failover_mode_desc"), QStringLiteral("failover_mode")}, 9);

    out.reserve(int(result.rows.size()));
    for (int i = 0; i < int(result.rows.size()); ++i) {
        const auto &row = result.rows.at(i);
        SqlServerAgReplicaStatus entry;
        entry.groupName = cellStr(row, agCol);
        entry.replicaServerName = cellStr(row, srvCol);
        entry.isLocal = cellBool(row, localCol);
        entry.role = cellStr(row, roleCol);
        entry.operationalState = cellStr(row, opCol);
        entry.connectedState = cellStr(row, connCol);
        entry.syncHealth = cellStr(row, syncCol);
        entry.lastCommitTime = cellStr(row, commitCol);
        entry.availabilityMode = cellStr(row, modeCol);
        entry.failoverMode = cellStr(row, failCol);
        if (!entry.groupName.isEmpty() || !entry.replicaServerName.isEmpty())
            out.append(entry);
    }
    return out;
}

// ---------------------------------------------------------------------------
// 3. Live Blocking Chain
// ---------------------------------------------------------------------------

QString buildSqlServerBlockingChainSql(int limit) {
    const int topN = std::clamp(limit, kMinRows, kMaxRows);
    return QStringLiteral(
               "SELECT TOP (%1)\n"
               "    s.session_id,\n"
               "    COALESCE(r.blocking_session_id, 0) AS blocking_session_id,\n"
               "    COALESCE(s.login_name, N'') AS login_name,\n"
               "    COALESCE(s.host_name, N'') AS host_name,\n"
               "    COALESCE(DB_NAME(r.database_id), DB_NAME(s.database_id), N'') AS database_name,\n"
               "    COALESCE(r.wait_type, N'') AS wait_type,\n"
               "    COALESCE(r.wait_time, 0) AS wait_time_ms,\n"
               "    COALESCE(r.status, s.status, N'') AS status,\n"
               "    COALESCE(r.command, N'') AS command,\n"
               "    COALESCE(SUBSTRING(t.text, 1, 2000), N'') AS sql_text\n"
               "FROM sys.dm_exec_sessions AS s\n"
               "LEFT JOIN sys.dm_exec_requests AS r ON r.session_id = s.session_id\n"
               "OUTER APPLY sys.dm_exec_sql_text(r.sql_handle) AS t\n"
               "WHERE s.is_user_process = 1\n"
               "  AND (\n"
               "      COALESCE(r.blocking_session_id, 0) > 0\n"
               "      OR EXISTS (\n"
               "          SELECT 1 FROM sys.dm_exec_requests AS w\n"
               "          WHERE w.blocking_session_id = s.session_id\n"
               "      )\n"
               "  )\n"
               "ORDER BY\n"
               "    CASE WHEN COALESCE(r.blocking_session_id, 0) = 0 THEN 0 ELSE 1 END,\n"
               "    COALESCE(r.wait_time, 0) DESC;")
        .arg(topN);
}

QVector<SqlServerBlockingSessionEntry> parseSqlServerBlockingChain(const QueryResult &result) {
    QVector<SqlServerBlockingSessionEntry> out;
    const int sidCol = findCol(result, QStringList{QStringLiteral("session_id"), QStringLiteral("spid")}, 0);
    const int blkCol = findCol(result, QStringList{QStringLiteral("blocking_session_id"), QStringLiteral("blocked_by")}, 1);
    const int loginCol = findCol(result, QStringList{QStringLiteral("login_name"), QStringLiteral("login")}, 2);
    const int hostCol = findCol(result, QStringList{QStringLiteral("host_name"), QStringLiteral("host")}, 3);
    const int dbCol = findCol(result, QStringList{QStringLiteral("database_name"), QStringLiteral("db_name")}, 4);
    const int waitCol = findCol(result, QStringList{QStringLiteral("wait_type")}, 5);
    const int waitMsCol = findCol(result, QStringList{QStringLiteral("wait_time_ms"), QStringLiteral("wait_time")}, 6);
    const int statusCol = findCol(result, QStringList{QStringLiteral("status")}, 7);
    const int cmdCol = findCol(result, QStringList{QStringLiteral("command")}, 8);
    const int sqlCol = findCol(result, QStringList{QStringLiteral("sql_text"), QStringLiteral("text")}, 9);

    QSet<int> blockedByIds;
    out.reserve(int(result.rows.size()));
    for (int i = 0; i < int(result.rows.size()); ++i) {
        const auto &row = result.rows.at(i);
        SqlServerBlockingSessionEntry entry;
        entry.sessionId = cellInt(row, sidCol);
        entry.blockingSessionId = cellInt(row, blkCol);
        entry.loginName = cellStr(row, loginCol);
        entry.hostName = cellStr(row, hostCol);
        entry.databaseName = cellStr(row, dbCol);
        entry.waitType = cellStr(row, waitCol);
        entry.waitTimeMs = std::max<qint64>(0, cellInt64(row, waitMsCol));
        entry.status = cellStr(row, statusCol);
        entry.command = cellStr(row, cmdCol);
        entry.sqlText = cellStr(row, sqlCol);
        if (entry.sessionId > 0) {
            if (entry.blockingSessionId > 0)
                blockedByIds.insert(entry.blockingSessionId);
            out.append(entry);
        }
    }
    for (int i = 0; i < int(out.size()); ++i) {
        auto &entry = out[i];
        entry.isHeadBlocker = (entry.blockingSessionId == 0 && blockedByIds.contains(entry.sessionId));
    }
    return out;
}

QString buildSqlServerKillSessionSql(int spid) {
    if (spid <= 0 || spid > 32767) {
        throw std::runtime_error(
            trText(QStringLiteral("SPID 必须是 1 到 32767 之间的正整数")).toStdString());
    }
    return QStringLiteral("KILL %1;").arg(spid);
}

// ---------------------------------------------------------------------------
// 4. Bounded live fetch helpers
// ---------------------------------------------------------------------------

QVector<SqlServerAgentJobEntry> fetchSqlServerAgentJobs(const ConnectionProfile &profile,
                                                        int limit,
                                                        const Cancellation &cancel,
                                                        QString *errorOut) {
    const QueryResult res = executeSqlServerDbaSql(
        profile, buildSqlServerAgentJobsSql(limit), cancel, opsQueryLimits(limit));
    if (res.cancelled) {
        if (errorOut)
            *errorOut = trText(QStringLiteral("操作已取消"));
        return {};
    }
    if (!res.error.isEmpty()) {
        if (errorOut)
            *errorOut = res.error;
        return {};
    }
    return parseSqlServerAgentJobs(res);
}

QVector<SqlServerAgReplicaStatus> fetchSqlServerAlwaysOnAg(const ConnectionProfile &profile,
                                                           const Cancellation &cancel,
                                                           QString *errorOut) {
    const QueryResult res = executeSqlServerDbaSql(
        profile, buildSqlServerAlwaysOnAgSql(), cancel, opsQueryLimits(200));
    if (res.cancelled) {
        if (errorOut)
            *errorOut = trText(QStringLiteral("操作已取消"));
        return {};
    }
    if (!res.error.isEmpty()) {
        if (errorOut)
            *errorOut = res.error;
        return {};
    }
    return parseSqlServerAlwaysOnAg(res);
}

QVector<SqlServerBlockingSessionEntry> fetchSqlServerBlockingChain(const ConnectionProfile &profile,
                                                                   int limit,
                                                                   const Cancellation &cancel,
                                                                   QString *errorOut) {
    const QueryResult res = executeSqlServerDbaSql(
        profile, buildSqlServerBlockingChainSql(limit), cancel, opsQueryLimits(limit));
    if (res.cancelled) {
        if (errorOut)
            *errorOut = trText(QStringLiteral("操作已取消"));
        return {};
    }
    if (!res.error.isEmpty()) {
        if (errorOut)
            *errorOut = res.error;
        return {};
    }
    return parseSqlServerBlockingChain(res);
}

} // namespace quesail
