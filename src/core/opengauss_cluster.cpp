// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/opengauss_cluster.hpp"

#include "quesail/cluster_broadcast.hpp"
#include "quesail/cluster_endpoints.hpp"
#include "quesail/connection_options.hpp"
#include "quesail/i18n.hpp"

#include <QRegularExpression>
#include <algorithm>
#include <exception>

namespace quesail {
namespace {

QueryLimits clusterLimits() {
    return {500, 4 * 1024 * 1024, 16384};
}

int colIndex(const QueryResult &result, const QString &name) {
    for (int i = 0; i < int(result.columns.size()); ++i) {
        if (result.columns.at(i).compare(name, Qt::CaseInsensitive) == 0)
            return i;
    }
    return -1;
}

QString cellStr(const QVector<QVariant> &row, int idx) {
    if (idx < 0 || idx >= int(row.size()) || row.at(idx).isNull())
        return {};
    return row.at(idx).toString().trimmed();
}

qint64 cellLong(const QVector<QVariant> &row, int idx, qint64 fallback = 0) {
    if (idx < 0 || idx >= int(row.size()) || row.at(idx).isNull())
        return fallback;
    bool ok = false;
    const qint64 v = row.at(idx).toLongLong(&ok);
    return ok ? v : qint64(row.at(idx).toDouble(&ok));
}

double cellDouble(const QVector<QVariant> &row, int idx, double fallback = 0.0) {
    if (idx < 0 || idx >= int(row.size()) || row.at(idx).isNull())
        return fallback;
    bool ok = false;
    const double v = row.at(idx).toDouble(&ok);
    return ok ? v : fallback;
}

QString formatBytesHuman(qint64 bytes) {
    if (bytes < 0) return {};
    if (bytes < 1024) return QStringLiteral("%1 B").arg(bytes);
    if (bytes < 1024LL * 1024) return QStringLiteral("%1 KB").arg(double(bytes) / 1024.0, 0, 'f', 1);
    if (bytes < 1024LL * 1024 * 1024) return QStringLiteral("%1 MB").arg(double(bytes) / (1024.0 * 1024.0), 0, 'f', 1);
    return QStringLiteral("%1 GB").arg(double(bytes) / (1024.0 * 1024.0 * 1024.0), 0, 'f', 2);
}

QueryResult runSingle(const ConnectionProfile &profile, const QString &sql, const Cancellation &cancel, QString *errOut) {
    try {
        auto scoped = profile;
        scoped.advanced.initialSql.clear();
        auto db = connectDatabase(scoped);
        auto res = db->execute(sql, clusterLimits(), cancel);
        if (errOut && !res.error.isEmpty()) *errOut = res.error;
        return res;
    } catch (const std::exception &ex) {
        QueryResult res;
        res.error = QString::fromUtf8(ex.what());
        if (errOut) *errOut = res.error;
        return res;
    }
}

} // namespace

// ---------------------------------------------------------------------------
// SQL Builders
// ---------------------------------------------------------------------------

QString buildOpenGaussNodeRoleSql() {
    return QStringLiteral(
        "SELECT pg_catalog.pg_is_in_recovery() AS in_recovery, "
        "pg_catalog.current_database() AS current_db, "
        "COALESCE(current_setting('sql_compatibility'), '') AS sql_compatibility, "
        "COALESCE(pg_catalog.inet_server_addr()::text, '') AS server_addr, "
        "COALESCE(pg_catalog.inet_server_port(), 0) AS server_port, "
        "COALESCE(current_setting('pgxc_node_name'), '') AS node_name;");
}

QString buildOpenGaussClusterTopologySql() {
    return QStringLiteral(
        "SELECT local_role, static_connections, db_state, detail_information, "
        "peer_role, peer_state, sync_percent, sync_state, "
        "COALESCE(sender_sent_location::text, '') AS sender_lsn, "
        "COALESCE(receiver_replay_location::text, '') AS replay_lsn, "
        "COALESCE(local_ip || ':' || local_port::text, '') AS local_addr, "
        "COALESCE(peer_ip || ':' || peer_port::text, '') AS peer_addr "
        "FROM pg_catalog.pg_stat_get_stream_replications();");
}

QString buildOpenGaussClusterReplicationFallbackSql() {
    return QStringLiteral(
        "SELECT COALESCE(application_name, '') AS node_name, "
        "'Standby' AS local_role, "
        "COALESCE(state, '') AS db_state, "
        "COALESCE(sync_state, '') AS sync_state, "
        "COALESCE(host(client_addr), '') AS peer_addr, "
        "COALESCE(sender_sent_location::text, '') AS sender_lsn, "
        "COALESCE(receiver_replay_location::text, '') AS replay_lsn "
        "FROM pg_catalog.pg_stat_replication ORDER BY pid LIMIT 100;");
}

QString buildOpenGaussPgxcNodesSql() {
    return QStringLiteral(
        "SELECT node_name, node_type, node_port, node_host, "
        "nodeis_preferred, node_id "
        "FROM pg_catalog.pgxc_node ORDER BY node_type, node_name LIMIT 200;");
}

QString buildOpenGaussOsRuntimeSql() {
    return QStringLiteral("SELECT name, value, COALESCE(comments, '') AS comments FROM dbe_perf.os_runtime ORDER BY name;");
}

QString buildOpenGaussOsRuntimeFallbackSql() {
    return QStringLiteral("SELECT name, value, COALESCE(comments, '') AS comments FROM pg_catalog.gs_os_run_info ORDER BY name;");
}

QString buildOpenGaussFileIoStatSql(int limit) {
    const int n = qBound(1, limit, 1000);
    return QStringLiteral(
        "SELECT COALESCE(filename, filenum::text) AS file_name, "
        "COALESCE(phyrds, 0) AS phyrds, COALESCE(phywrts, 0) AS phywrts, "
        "COALESCE(readtim, 0) AS read_time_ms, COALESCE(writetim, 0) AS write_time_ms, "
        "COALESCE(avgiotim, 0) AS avg_io_ms, "
        "COALESCE(phyblkrd, 0) * 8192 AS read_bytes, "
        "COALESCE(phyblkwrt, 0) * 8192 AS write_bytes "
        "FROM dbe_perf.file_iostat "
        "ORDER BY (COALESCE(phyrds, 0) + COALESCE(phywrts, 0)) DESC LIMIT %1;").arg(n);
}

QString buildOpenGaussFileIoFallbackSql(int limit) {
    const int n = qBound(1, limit, 1000);
    return QStringLiteral(
        "SELECT schemaname || '.' || relname AS file_name, "
        "COALESCE(heap_blks_read, 0) + COALESCE(idx_blks_read, 0) AS phyrds, "
        "0 AS phywrts, 0 AS read_time_ms, 0 AS write_time_ms, "
        "COALESCE(heap_blks_read, 0) * 8192 AS read_bytes, 0 AS write_bytes "
        "FROM pg_catalog.pg_statio_user_tables "
        "ORDER BY (COALESCE(heap_blks_read, 0) + COALESCE(idx_blks_read, 0)) DESC LIMIT %1;").arg(n);
}

QString buildOpenGaussStorageUsageSql() {
    return QStringLiteral(
        "SELECT datname AS name, 'Database' AS kind, '' AS location, "
        "pg_catalog.pg_database_size(oid) AS size_bytes, "
        "pg_catalog.pg_size_pretty(pg_catalog.pg_database_size(oid)) AS size_pretty "
        "FROM pg_catalog.pg_database WHERE NOT datistemplate "
        "UNION ALL "
        "SELECT spcname AS name, 'Tablespace' AS kind, "
        "COALESCE(pg_catalog.pg_tablespace_location(oid), '') AS location, "
        "pg_catalog.pg_tablespace_size(oid) AS size_bytes, "
        "pg_catalog.pg_size_pretty(pg_catalog.pg_tablespace_size(oid)) AS size_pretty "
        "FROM pg_catalog.pg_tablespace "
        "ORDER BY kind, size_bytes DESC LIMIT 200;");
}

QString buildOpenGaussPartitionSummarySql(int limit) {
    const int n = qBound(1, limit, 1000);
    return QStringLiteral(
        "SELECT n.nspname AS schema_name, c.relname AS table_name, "
        "COALESCE(p.partstrategy::text, '') AS strategy, "
        "(SELECT COUNT(*) FROM pg_catalog.pg_partition ch WHERE ch.parentid = c.oid AND ch.parttype = 'p') AS partition_count, "
        "pg_catalog.pg_size_pretty(pg_catalog.pg_table_size(c.oid)) AS size_pretty "
        "FROM pg_catalog.pg_class c "
        "JOIN pg_catalog.pg_namespace n ON n.oid = c.relnamespace "
        "LEFT JOIN pg_catalog.pg_partition p ON p.parentid = c.oid AND p.parttype = 'r' "
        "WHERE c.parttype IN ('p', 's') AND n.nspname NOT IN ('pg_catalog', 'information_schema') "
        "ORDER BY n.nspname, c.relname LIMIT %1;").arg(n);
}

// ---------------------------------------------------------------------------
// Parsers
// ---------------------------------------------------------------------------

OpenGaussNodeRoleInfo parseOpenGaussNodeRole(const QueryResult &result) {
    OpenGaussNodeRoleInfo info;
    info.role = QStringLiteral("Unknown");
    if (result.rows.isEmpty())
        return info;
    const auto &row = result.rows.first();
    const int recIdx = colIndex(result, QStringLiteral("in_recovery"));
    const int dbIdx = colIndex(result, QStringLiteral("current_db"));
    const int compatIdx = colIndex(result, QStringLiteral("sql_compatibility"));
    const int addrIdx = colIndex(result, QStringLiteral("server_addr"));
    const int portIdx = colIndex(result, QStringLiteral("server_port"));
    const int nameIdx = colIndex(result, QStringLiteral("node_name"));
    const int localRoleIdx = colIndex(result, QStringLiteral("local_role"));
    const int dbStateIdx = colIndex(result, QStringLiteral("db_state"));

    const QString recStr = cellStr(row, recIdx).toLower();
    info.inRecovery = (recStr == QLatin1String("t") || recStr == QLatin1String("true") || recStr == QLatin1String("1"));
    info.database = cellStr(row, dbIdx);
    info.sqlCompatibility = cellStr(row, compatIdx);
    info.serverAddr = cellStr(row, addrIdx);
    info.serverPort = int(cellLong(row, portIdx, 0));
    info.nodeName = cellStr(row, nameIdx);
    info.dbState = cellStr(row, dbStateIdx);

    const QString localRole = cellStr(row, localRoleIdx);
    if (!localRole.isEmpty()) {
        info.role = localRole;
    } else if (info.nodeName.startsWith(QLatin1String("cn_"), Qt::CaseInsensitive)) {
        info.role = QStringLiteral("Coordinator");
        info.isDistributed = true;
    } else if (info.nodeName.startsWith(QLatin1String("dn_"), Qt::CaseInsensitive)) {
        info.role = QStringLiteral("DataNode");
        info.isDistributed = true;
    } else {
        info.role = info.inRecovery ? QStringLiteral("Standby") : QStringLiteral("Primary");
    }
    return info;
}

QVector<OpenGaussClusterMember> parseOpenGaussClusterMembers(const QueryResult &result) {
    QVector<OpenGaussClusterMember> out;
    const int nameIdx = colIndex(result, QStringLiteral("node_name"));
    const int roleIdx = colIndex(result, QStringLiteral("local_role"));
    const int typeIdx = colIndex(result, QStringLiteral("node_type"));
    const int stateIdx = colIndex(result, QStringLiteral("db_state"));
    const int syncIdx = colIndex(result, QStringLiteral("sync_state"));
    const int localIdx = colIndex(result, QStringLiteral("local_addr"));
    const int peerIdx = colIndex(result, QStringLiteral("peer_addr"));
    const int hostIdx = colIndex(result, QStringLiteral("node_host"));
    const int portIdx = colIndex(result, QStringLiteral("node_port"));
    const int sentIdx = colIndex(result, QStringLiteral("sender_lsn"));
    const int replayIdx = colIndex(result, QStringLiteral("replay_lsn"));
    const int detailIdx = colIndex(result, QStringLiteral("detail_information"));
    const int lagIdx = colIndex(result, QStringLiteral("replay_lag_bytes"));

    for (const auto &row : result.rows) {
        OpenGaussClusterMember m;
        m.nodeName = cellStr(row, nameIdx);
        m.role = cellStr(row, roleIdx);
        if (m.role.isEmpty() && typeIdx >= 0) {
            const QString nt = cellStr(row, typeIdx).toUpper();
            m.role = (nt == QLatin1String("C")) ? QStringLiteral("Coordinator")
                   : (nt == QLatin1String("D")) ? QStringLiteral("DataNode") : nt;
        }
        m.dbState = cellStr(row, stateIdx);
        m.syncState = cellStr(row, syncIdx);
        m.localAddr = cellStr(row, localIdx);
        m.peerAddr = cellStr(row, peerIdx);
        if (m.peerAddr.isEmpty() && hostIdx >= 0) {
            const QString h = cellStr(row, hostIdx);
            const int p = int(cellLong(row, portIdx, 0));
            m.peerAddr = (p > 0 && !h.isEmpty()) ? (h + QLatin1Char(':') + QString::number(p)) : h;
        }
        m.senderLsn = cellStr(row, sentIdx);
        m.replayLsn = cellStr(row, replayIdx);
        m.replayLagBytes = lagIdx >= 0 ? cellLong(row, lagIdx, -1) : -1;
        m.detail = cellStr(row, detailIdx);
        if (m.nodeName.isEmpty())
            m.nodeName = !m.localAddr.isEmpty() ? m.localAddr : m.peerAddr;
        out.push_back(std::move(m));
    }
    return out;
}

OpenGaussOsSummary parseOpenGaussOsRuntime(const QueryResult &result) {
    OpenGaussOsSummary summary;
    const int nameIdx = colIndex(result, QStringLiteral("name"));
    const int valIdx = colIndex(result, QStringLiteral("value"));
    const int cmtIdx = colIndex(result, QStringLiteral("comments"));
    double userT = -1.0, sysT = -1.0, ioT = -1.0, idleT = -1.0;

    for (const auto &row : result.rows) {
        OpenGaussOsMetric m;
        m.name = cellStr(row, nameIdx >= 0 ? nameIdx : 0);
        m.value = cellStr(row, valIdx >= 0 ? valIdx : 1);
        m.comments = cellStr(row, cmtIdx >= 0 ? cmtIdx : 2);
        const QString upper = m.name.toUpper();
        if (upper.contains(QLatin1String("CPU")) || upper.contains(QLatin1String("TIME")) || upper == QLatin1String("LOAD"))
            m.category = QStringLiteral("CPU");
        else if (upper.contains(QLatin1String("MEMORY")) || upper.contains(QLatin1String("SWAP")))
            m.category = QStringLiteral("Memory");
        else if (upper.contains(QLatin1String("VM_PAGE")))
            m.category = QStringLiteral("IO");
        else
            m.category = QStringLiteral("System");

        bool ok = false;
        const double num = m.value.toDouble(&ok);
        if (ok) {
            if (upper == QLatin1String("NUM_CPUS")) summary.cpuCount = int(num);
            else if (upper == QLatin1String("LOAD")) summary.loadAvg = num;
            else if (upper == QLatin1String("USER_TIME")) userT = num;
            else if (upper == QLatin1String("SYS_TIME")) sysT = num;
            else if (upper == QLatin1String("IOWAIT_TIME")) ioT = num;
            else if (upper == QLatin1String("IDLE_TIME")) idleT = num;
            else if (upper == QLatin1String("PHYSICAL_MEMORY_BYTES")) {
                summary.physicalMemGb = num / (1024.0 * 1024.0 * 1024.0);
                m.unit = QStringLiteral("bytes");
            }
        }
        summary.metrics.push_back(std::move(m));
    }

    if (userT >= 0.0 && sysT >= 0.0 && idleT >= 0.0) {
        const double io = ioT >= 0.0 ? ioT : 0.0;
        const double total = userT + sysT + io + idleT;
        if (total > 0.0) {
            summary.cpuBusyPct = std::clamp(((userT + sysT + io) / total) * 100.0, 0.0, 100.0);
            if (ioT >= 0.0)
                summary.ioWaitPct = std::clamp((io / total) * 100.0, 0.0, 100.0);
        }
    }
    return summary;
}

QVector<OpenGaussFileIoStat> parseOpenGaussFileIoStats(const QueryResult &result) {
    QVector<OpenGaussFileIoStat> out;
    const int nameIdx = colIndex(result, QStringLiteral("file_name"));
    const int rdsIdx = colIndex(result, QStringLiteral("phyrds"));
    const int wrtsIdx = colIndex(result, QStringLiteral("phywrts"));
    const int rTimeIdx = colIndex(result, QStringLiteral("read_time_ms"));
    const int wTimeIdx = colIndex(result, QStringLiteral("write_time_ms"));
    const int rBytesIdx = colIndex(result, QStringLiteral("read_bytes"));
    const int wBytesIdx = colIndex(result, QStringLiteral("write_bytes"));
    for (const auto &row : result.rows) {
        OpenGaussFileIoStat s;
        s.fileName = cellStr(row, nameIdx >= 0 ? nameIdx : 0);
        s.phyrds = cellLong(row, rdsIdx, 0);
        s.phywrts = cellLong(row, wrtsIdx, 0);
        s.readTimeMs = cellDouble(row, rTimeIdx, 0.0);
        s.writeTimeMs = cellDouble(row, wTimeIdx, 0.0);
        s.avgReadMs = s.phyrds > 0 ? s.readTimeMs / double(s.phyrds) : 0.0;
        s.avgWriteMs = s.phywrts > 0 ? s.writeTimeMs / double(s.phywrts) : 0.0;
        s.readBytes = cellLong(row, rBytesIdx, 0);
        s.writeBytes = cellLong(row, wBytesIdx, 0);
        out.push_back(std::move(s));
    }
    return out;
}

QVector<OpenGaussStorageEntry> parseOpenGaussStorageUsage(const QueryResult &result) {
    QVector<OpenGaussStorageEntry> out;
    const int nameIdx = colIndex(result, QStringLiteral("name"));
    const int kindIdx = colIndex(result, QStringLiteral("kind"));
    const int locIdx = colIndex(result, QStringLiteral("location"));
    const int bytesIdx = colIndex(result, QStringLiteral("size_bytes"));
    const int prettyIdx = colIndex(result, QStringLiteral("size_pretty"));
    for (const auto &row : result.rows) {
        OpenGaussStorageEntry e;
        e.name = cellStr(row, nameIdx >= 0 ? nameIdx : 0);
        e.kind = cellStr(row, kindIdx >= 0 ? kindIdx : 1);
        e.location = cellStr(row, locIdx);
        e.sizeBytes = cellLong(row, bytesIdx, 0);
        e.sizePretty = cellStr(row, prettyIdx);
        if (e.sizePretty.isEmpty()) e.sizePretty = formatBytesHuman(e.sizeBytes);
        out.push_back(std::move(e));
    }
    return out;
}

QVector<OpenGaussPartitionTableSummary> parseOpenGaussPartitionSummary(const QueryResult &result) {
    QVector<OpenGaussPartitionTableSummary> out;
    const int schIdx = colIndex(result, QStringLiteral("schema_name"));
    const int tblIdx = colIndex(result, QStringLiteral("table_name"));
    const int stratIdx = colIndex(result, QStringLiteral("strategy"));
    const int cntIdx = colIndex(result, QStringLiteral("partition_count"));
    const int distTypeIdx = colIndex(result, QStringLiteral("distribution_type"));
    const int distColIdx = colIndex(result, QStringLiteral("distribution_columns"));
    const int szIdx = colIndex(result, QStringLiteral("size_pretty"));
    for (const auto &row : result.rows) {
        OpenGaussPartitionTableSummary s;
        s.schema = cellStr(row, schIdx >= 0 ? schIdx : 0);
        s.tableName = cellStr(row, tblIdx >= 0 ? tblIdx : 1);
        const QString rawStrat = cellStr(row, stratIdx).toLower();
        s.strategy = (rawStrat == QLatin1String("r")) ? QStringLiteral("RANGE")
                   : (rawStrat == QLatin1String("i")) ? QStringLiteral("INTERVAL")
                   : (rawStrat == QLatin1String("l")) ? QStringLiteral("LIST")
                   : (rawStrat == QLatin1String("h")) ? QStringLiteral("HASH")
                   : rawStrat.toUpper();
        s.partitionCount = int(cellLong(row, cntIdx, 0));
        s.distributionType = cellStr(row, distTypeIdx);
        s.distributionColumns = cellStr(row, distColIdx);
        s.sizePretty = cellStr(row, szIdx);
        out.push_back(std::move(s));
    }
    return out;
}

// ---------------------------------------------------------------------------
// Live Fetchers
// ---------------------------------------------------------------------------

OpenGaussNodeRoleInfo fetchOpenGaussNodeRole(const ConnectionProfile &profile,
                                             const Cancellation &cancel,
                                             QString *errorOut) {
    QString err;
    auto res = runSingle(profile, buildOpenGaussNodeRoleSql(), cancel, &err);
    if (!res.error.isEmpty()) {
        // Fallback without pgxc_node_name on non-distributed deployments.
        res = runSingle(profile, QStringLiteral(
            "SELECT pg_catalog.pg_is_in_recovery() AS in_recovery, "
            "pg_catalog.current_database() AS current_db, "
            "COALESCE(current_setting('sql_compatibility'), '') AS sql_compatibility, "
            "COALESCE(pg_catalog.inet_server_addr()::text, '') AS server_addr, "
            "COALESCE(pg_catalog.inet_server_port(), 0) AS server_port;"), cancel, &err);
    }
    if (!res.error.isEmpty()) {
        if (errorOut) *errorOut = res.error;
        return {};
    }
    return parseOpenGaussNodeRole(res);
}

QVector<OpenGaussClusterMember> fetchOpenGaussClusterMembers(const ConnectionProfile &profile,
                                                             const Cancellation &cancel,
                                                             QString *errorOut) {
    QString err;
    auto res = runSingle(profile, buildOpenGaussClusterTopologySql(), cancel, &err);
    if (res.error.isEmpty() && !res.rows.isEmpty())
        return parseOpenGaussClusterMembers(res);
    auto pgxc = runSingle(profile, buildOpenGaussPgxcNodesSql(), cancel, &err);
    if (pgxc.error.isEmpty() && !pgxc.rows.isEmpty())
        return parseOpenGaussClusterMembers(pgxc);
    auto repl = runSingle(profile, buildOpenGaussClusterReplicationFallbackSql(), cancel, &err);
    if (repl.error.isEmpty())
        return parseOpenGaussClusterMembers(repl);
    if (errorOut) *errorOut = err;
    return {};
}

OpenGaussOsSummary fetchOpenGaussOsSummary(const ConnectionProfile &profile,
                                           const Cancellation &cancel,
                                           QString *errorOut) {
    QString err;
    auto res = runSingle(profile, buildOpenGaussOsRuntimeSql(), cancel, &err);
    if (!res.error.isEmpty())
        res = runSingle(profile, buildOpenGaussOsRuntimeFallbackSql(), cancel, &err);
    if (!res.error.isEmpty()) {
        if (errorOut) *errorOut = res.error;
        return {};
    }
    return parseOpenGaussOsRuntime(res);
}

QVector<OpenGaussFileIoStat> fetchOpenGaussFileIoStats(const ConnectionProfile &profile,
                                                       int limit,
                                                       const Cancellation &cancel,
                                                       QString *errorOut) {
    QString err;
    auto res = runSingle(profile, buildOpenGaussFileIoStatSql(limit), cancel, &err);
    if (!res.error.isEmpty())
        res = runSingle(profile, buildOpenGaussFileIoFallbackSql(limit), cancel, &err);
    if (!res.error.isEmpty()) {
        if (errorOut) *errorOut = res.error;
        return {};
    }
    return parseOpenGaussFileIoStats(res);
}

QVector<OpenGaussStorageEntry> fetchOpenGaussStorageUsage(const ConnectionProfile &profile,
                                                          const Cancellation &cancel,
                                                          QString *errorOut) {
    QString err;
    const auto res = runSingle(profile, buildOpenGaussStorageUsageSql(), cancel, &err);
    if (!res.error.isEmpty()) {
        if (errorOut) *errorOut = res.error;
        return {};
    }
    return parseOpenGaussStorageUsage(res);
}

QVector<OpenGaussPartitionTableSummary> fetchOpenGaussPartitionSummary(
    const ConnectionProfile &profile,
    int limit,
    const Cancellation &cancel,
    QString *errorOut) {
    QString err;
    const auto res = runSingle(profile, buildOpenGaussPartitionSummarySql(limit), cancel, &err);
    if (!res.error.isEmpty()) {
        if (errorOut) *errorOut = res.error;
        return {};
    }
    return parseOpenGaussPartitionSummary(res);
}

// ---------------------------------------------------------------------------
// Cluster Targets & Broadcast SQL Runner
// ---------------------------------------------------------------------------

QVector<ClusterSqlTarget> resolveClusterTargetsFromProfile(
    const ConnectionProfile &profile,
    const QVector<OpenGaussClusterMember> &discovered) {
    QVector<ClusterMemberEndpoint> endpoints;
    const int defPort = profile.port > 0 ? profile.port : 5432;
    for (const auto &m : discovered) {
        for (const QString &addr : {m.peerAddr, m.localAddr}) {
            if (addr.trimmed().isEmpty())
                continue;
            const auto parsed = parseClusterEndpoints(addr, defPort);
            if (!parsed.isEmpty()) {
                const auto &ep = parsed.first();
                endpoints.push_back(ClusterMemberEndpoint{m.nodeName, ep.host, ep.port > 0 ? ep.port : defPort, m.role});
            }
        }
    }
    return resolveGenericClusterTargets(profile, endpoints);
}

} // namespace quesail
