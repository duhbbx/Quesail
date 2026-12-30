// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/cluster_monitors.hpp"

#include "quesail/cluster_endpoints.hpp"
#include "quesail/i18n.hpp"

#include <QSet>
#include <exception>

namespace quesail {
namespace {

QueryLimits monitorLimits() {
    return {300, 2 * 1024 * 1024, 8192};
}

int findCol(const QueryResult &res, const QString &name) {
    for (int i = 0; i < int(res.columns.size()); ++i) {
        if (res.columns.at(i).compare(name, Qt::CaseInsensitive) == 0)
            return i;
    }
    return -1;
}

QString cellAt(const QVector<QVariant> &row, int idx) {
    if (idx < 0 || idx >= int(row.size()) || row.at(idx).isNull())
        return {};
    return row.at(idx).toString().trimmed();
}

QStringList rowStrings(const QVector<QVariant> &row, int colCount) {
    QStringList out;
    out.reserve(colCount);
    for (int c = 0; c < colCount; ++c)
        out.append(cellAt(row, c));
    return out;
}

ClusterMonitorDetailTab resultToDetailTab(const QString &title, const QueryResult &res) {
    ClusterMonitorDetailTab tab;
    tab.title = title;
    tab.columns = res.columns;
    const int n = int(res.columns.size());
    tab.rows.reserve(int(res.rows.size()));
    for (const auto &row : res.rows)
        tab.rows.push_back(rowStrings(row, n));
    return tab;
}

void addEndpointIfValid(QVector<ClusterMemberEndpoint> &list,
                        QSet<QString> &seen,
                        const QString &name,
                        const QString &rawHost,
                        int defaultPort,
                        const QString &role) {
    const auto parsed = parseClusterEndpoints(rawHost, defaultPort);
    if (parsed.isEmpty())
        return;
    const auto &ep = parsed.first();
    const int port = ep.port > 0 ? ep.port : defaultPort;
    const QString key = ep.host.toLower() + QLatin1Char(':') + QString::number(port);
    if (seen.contains(key))
        return;
    seen.insert(key);
    list.push_back(ClusterMemberEndpoint{name.isEmpty() ? key : name, ep.host, port, role});
}

QueryResult runQuerySafe(Database *db, const QString &sql, const Cancellation &cancel, QString *errOut = nullptr) {
    if (!db || (cancel && cancel->load())) {
        QueryResult r;
        r.cancelled = cancel && cancel->load();
        return r;
    }
    try {
        auto r = db->execute(sql, monitorLimits(), cancel);
        if (errOut && !r.error.isEmpty())
            *errOut = r.error;
        return r;
    } catch (const std::exception &ex) {
        QueryResult r;
        r.error = QString::fromUtf8(ex.what());
        if (errOut)
            *errOut = r.error;
        return r;
    }
}

bool isTruthy(const QString &v) {
    const QString lower = v.trimmed().toLower();
    return lower == QLatin1String("t") || lower == QLatin1String("true") ||
           lower == QLatin1String("1") || lower == QLatin1String("yes") ||
           lower == QLatin1String("on");
}

} // namespace

std::optional<ClusterMonitorFamily> clusterMonitorFamilyFor(DatabaseKind kind) {
    switch (kind) {
    case DatabaseKind::PostgreSQL:
    case DatabaseKind::CustomPostgres:
    case DatabaseKind::TimescaleDb:
    case DatabaseKind::PolarDbPostgres:
    case DatabaseKind::Kingbase:
    case DatabaseKind::Vastbase:
    case DatabaseKind::HighGo:
    case DatabaseKind::UxDb:
    case DatabaseKind::IvorySql:
    case DatabaseKind::Cloudberry:
    case DatabaseKind::OpenTenBase:
    case DatabaseKind::GBase8c:
        return ClusterMonitorFamily::PostgresReplication;
    case DatabaseKind::MySQL:
    case DatabaseKind::CustomMySql:
    case DatabaseKind::MariaDB:
    case DatabaseKind::PolarDbMySql:
    case DatabaseKind::PolarDbX:
    case DatabaseKind::PolarDbXStandard:
    case DatabaseKind::GreatSql:
    case DatabaseKind::GoldenDb:
    case DatabaseKind::TdSql:
        return ClusterMonitorFamily::MySqlMgrGalera;
    case DatabaseKind::Oracle:
        return ClusterMonitorFamily::OracleRacDg;
    case DatabaseKind::Dameng:
        return ClusterMonitorFamily::DamengDwDsc;
    case DatabaseKind::SQLServer:
        return ClusterMonitorFamily::SqlServerAg;
    case DatabaseKind::OceanBase:
    case DatabaseKind::OceanBaseOracle:
        return ClusterMonitorFamily::OceanBaseCluster;
    case DatabaseKind::TiDB:
        return ClusterMonitorFamily::TidbCluster;
    case DatabaseKind::Doris:
    case DatabaseKind::StarRocks:
    case DatabaseKind::SelectDb:
        return ClusterMonitorFamily::DorisCluster;
    case DatabaseKind::ClickHouse:
        return ClusterMonitorFamily::ClickHouseCluster;
    case DatabaseKind::CockroachDb:
    case DatabaseKind::YugabyteDb:
        return ClusterMonitorFamily::NewSqlCluster;
    case DatabaseKind::YashanDb:
        return ClusterMonitorFamily::YashanCluster;
    case DatabaseKind::Db2:
        return ClusterMonitorFamily::Db2Hadr;
    case DatabaseKind::SapHana:
        return ClusterMonitorFamily::SapHanaReplication;
    case DatabaseKind::Tdengine:
        return ClusterMonitorFamily::TdengineCluster;
    case DatabaseKind::Trino:
    case DatabaseKind::PrestoSql:
        return ClusterMonitorFamily::TrinoCluster;
    case DatabaseKind::RisingWave:
        return ClusterMonitorFamily::RisingWaveCluster;
    case DatabaseKind::Redis:
    case DatabaseKind::Valkey:
    case DatabaseKind::AliyunTair:
        return ClusterMonitorFamily::RedisCluster;
    default:
        return std::nullopt;
    }
}

QString buildClusterMonitorPreviewSql(ClusterMonitorFamily family, DatabaseKind kind) {
    switch (family) {
    case ClusterMonitorFamily::PostgresReplication:
        return QStringLiteral(
            "-- Role\nSELECT pg_is_in_recovery() AS in_recovery, current_database() AS current_db, "
            "COALESCE(inet_server_addr()::text, '') AS server_addr, COALESCE(inet_server_port(), 0) AS server_port, "
            "version() AS server_version;\n"
            "-- Replicas (PG 10+)\nSELECT application_name, client_addr, state, sync_state, "
            "pg_wal_lsn_diff(sent_lsn, replay_lsn) AS replay_lag_bytes FROM pg_stat_replication;\n"
            "-- WAL Receiver\nSELECT status, conninfo, received_lsn, latest_end_lsn FROM pg_stat_wal_receiver;\n"
            "-- Storage\nSELECT datname, pg_size_pretty(pg_database_size(datname)) AS size_pretty FROM pg_database WHERE NOT datistemplate;");
    case ClusterMonitorFamily::MySqlMgrGalera:
        return QStringLiteral(
            "-- Identity\nSELECT @@hostname AS host_name, @@port AS port, @@server_id AS server_id, "
            "@@read_only AS read_only, @@super_read_only AS super_read_only, @@version AS version;\n"
            "-- Group Replication (MGR)\nSELECT CHANNEL_NAME, MEMBER_ID, MEMBER_HOST, MEMBER_PORT, MEMBER_STATE, MEMBER_ROLE "
            "FROM performance_schema.replication_group_members;\n"
            "-- MGR Stats\nSELECT MEMBER_ID, COUNT_TRANSACTIONS_IN_QUEUE, COUNT_TRANSACTIONS_CHECKED, COUNT_CONFLICTS_DETECTED "
            "FROM performance_schema.replication_group_member_stats;\n"
            "-- Galera\nSHOW GLOBAL STATUS LIKE 'wsrep_%';\n"
            "-- Classic Replica\nSHOW REPLICA STATUS;");
    case ClusterMonitorFamily::OracleRacDg:
        return QStringLiteral(
            "-- RAC Instances\nSELECT INST_ID, INSTANCE_NAME, HOST_NAME, STATUS, DATABASE_STATUS, INSTANCE_ROLE FROM GV$INSTANCE ORDER BY INST_ID;\n"
            "-- Data Guard Stats\nSELECT NAME, VALUE, UNIT, TIME_COMPUTED FROM V$DATAGUARD_STATS;\n"
            "-- OS Stats\nSELECT INST_ID, STAT_NAME, VALUE, COMMENTS FROM GV$OSSTAT WHERE STAT_NAME IN ('NUM_CPUS','LOAD','PHYSICAL_MEMORY_BYTES','BUSY_TIME','IDLE_TIME');\n"
            "-- Archive Dest\nSELECT DEST_ID, STATUS, TARGET, DESTINATION, GAP_STATUS, ERROR FROM V$ARCHIVE_DEST_STATUS WHERE STATUS <> 'INACTIVE';");
    case ClusterMonitorFamily::DamengDwDsc:
        return QStringLiteral(
            "-- Instance\nSELECT NAME, INSTANCE_NAME, STATUS$, MODE$, ROLE$, HOST_NAME FROM V$INSTANCE;\n"
            "-- MAL Nodes\nSELECT MAL_INST_NAME, MAL_HOST, MAL_PORT, MAL_INST_HOST, MAL_INST_PORT FROM V$MAL_INI;\n"
            "-- Archive Status\nSELECT ARCH_NAME, ARCH_TYPE, ARCH_DEST, ARCH_STATUS, ARCH_SEND_TIME, ARCH_LSN FROM V$ARCH_STATUS;\n"
            "-- Redo Log\nSELECT CUR_FILE, CUR_OFFSET, FREE_SPACE, TOTAL_SPACE FROM V$RLOG;");
    case ClusterMonitorFamily::SqlServerAg:
        return QStringLiteral(
            "-- Instance\nSELECT @@SERVERNAME AS server_name, SERVERPROPERTY('IsHadrEnabled') AS hadr_enabled, SERVERPROPERTY('ProductVersion') AS version;\n"
            "-- AG Replicas\nSELECT ar.replica_server_name, ar.availability_mode_desc, ar.failover_mode_desc, rs.role_desc, rs.connected_state_desc, rs.synchronization_health_desc "
            "FROM sys.availability_replicas ar LEFT JOIN sys.dm_hadr_availability_replica_states rs ON ar.replica_id = rs.replica_id;\n"
            "-- DB Replica States\nSELECT DB_NAME(database_id) AS db_name, synchronization_state_desc, synchronization_health_desc, log_send_queue_size, redo_queue_size "
            "FROM sys.dm_hadr_database_replica_states;\n"
            "-- AG Listeners\nSELECT dns_name, port, ip_configuration_string_from_cluster FROM sys.availability_group_listeners;");
    case ClusterMonitorFamily::OceanBaseCluster:
        return QStringLiteral(
            "-- OBServers\nSELECT ZONE, SVR_IP, SVR_PORT, STATUS, BUILD_VERSION FROM oceanbase.DBA_OB_SERVERS ORDER BY ZONE, SVR_IP;\n"
            "-- Tenants\nSELECT TENANT_ID, TENANT_NAME, TENANT_TYPE, STATUS FROM oceanbase.DBA_OB_TENANTS ORDER BY TENANT_ID;");
    case ClusterMonitorFamily::TidbCluster:
        return QStringLiteral(
            "-- Cluster Info\nSELECT TYPE, INSTANCE, STATUS_ADDRESS, VERSION, START_TIME FROM INFORMATION_SCHEMA.CLUSTER_INFO ORDER BY TYPE, INSTANCE;\n"
            "-- Cluster Load\nSELECT TYPE, INSTANCE, DEVICE_TYPE, DEVICE_NAME, NAME, VALUE FROM INFORMATION_SCHEMA.CLUSTER_LOAD LIMIT 200;");
    case ClusterMonitorFamily::DorisCluster:
        return QStringLiteral("-- Frontends\nSHOW FRONTENDS;\n-- Backends\nSHOW BACKENDS;");
    case ClusterMonitorFamily::ClickHouseCluster:
        return QStringLiteral(
            "-- Clusters\nSELECT cluster, shard_num, replica_num, host_name, port, is_local, errors_count FROM system.clusters ORDER BY cluster, shard_num, replica_num LIMIT 200;\n"
            "-- Replicas\nSELECT database, table, is_leader, total_replicas, active_replicas, queue_size, absolute_delay FROM system.replicas LIMIT 200;");
    case ClusterMonitorFamily::NewSqlCluster:
        return (kind == DatabaseKind::CockroachDb)
            ? QStringLiteral("-- Nodes\nSELECT node_id, address, sql_address, locality, is_live FROM crdb_internal.gossip_nodes ORDER BY node_id;")
            : QStringLiteral("-- Servers\nSELECT host, port, num_connections, node_type, cloud, region, zone FROM yb_servers();");
    case ClusterMonitorFamily::YashanCluster:
        return QStringLiteral(
            "-- Instance\nSELECT INSTANCE_NAME, HOST_NAME, STATUS, DATABASE_ROLE FROM V$INSTANCE;\n"
            "-- Archive Dest\nSELECT DEST_ID, STATUS, DESTINATION FROM V$ARCHIVE_DEST_STATUS;");
    case ClusterMonitorFamily::Db2Hadr:
        return QStringLiteral(
            "-- HADR\nSELECT HADR_ROLE, HADR_STATE, PRIMARY_MEMBER_HOST, STANDBY_MEMBER_HOST, HADR_LOG_GAP FROM TABLE(MON_GET_HADR(NULL));\n"
            "-- System Resources\nSELECT HOST_NAME, OS_NAME, TOTAL_CPUS, TOTAL_MEMORY FROM TABLE(ENV_GET_SYSTEM_RESOURCES());");
    case ClusterMonitorFamily::SapHanaReplication:
        return QStringLiteral(
            "-- System Replication\nSELECT SITE_NAME, SECONDARY_HOST, REPLICATION_MODE, REPLICATION_STATUS FROM M_SERVICE_REPLICATION;\n"
            "-- Landscape Hosts\nSELECT HOST, HOST_ACTIVE, HOST_STATUS, INDEXSERVER_ACTUAL_ROLE FROM M_LANDSCAPE_HOST_CONFIGURATION;");
    case ClusterMonitorFamily::TdengineCluster:
        return QStringLiteral("-- DNodes\nSHOW DNODES;\n-- MNodes\nSHOW MNODES;\n-- VGroups\nSHOW VGROUPS;");
    case ClusterMonitorFamily::TrinoCluster:
        return QStringLiteral(
            "-- Nodes\nSELECT node_id, http_uri, node_version, coordinator, state FROM system.runtime.nodes;\n"
            "-- Queries\nSELECT state, COUNT(*) AS cnt FROM system.runtime.queries GROUP BY state;");
    case ClusterMonitorFamily::RisingWaveCluster:
        return QStringLiteral(
            "-- Worker Nodes\nSELECT id, host, state, type, is_streaming, is_serving FROM rw_catalog.rw_worker_nodes;\n"
            "-- Materialized Views\nSELECT name FROM rw_catalog.rw_materialized_views LIMIT 100;");
    case ClusterMonitorFamily::RedisCluster:
        return QStringLiteral("-- Replication\nINFO replication\n-- Cluster Nodes\nCLUSTER NODES\n-- Memory\nINFO memory");
    }
    return {};
}

QString buildClusterNodeOpsPreviewSql(ClusterMonitorFamily family, DatabaseKind kind, const QString &nodeEndpoint) {
    const QString header = QStringLiteral("-- Node: %1\n").arg(nodeEndpoint.isEmpty() ? QStringLiteral("(selected)") : nodeEndpoint);
    switch (family) {
    case ClusterMonitorFamily::PostgresReplication:
        return header + QStringLiteral(
            "SELECT slot_name, slot_type, active, restart_lsn FROM pg_replication_slots;\n"
            "SELECT pid, usename, application_name, state, query FROM pg_stat_activity WHERE state <> 'idle' LIMIT 50;\n"
            "-- (Standby control) SELECT pg_wal_replay_pause();\n"
            "-- (Standby control) SELECT pg_wal_replay_resume();");
    case ClusterMonitorFamily::MySqlMgrGalera:
        return header + QStringLiteral(
            "SHOW REPLICA STATUS;\n"
            "SHOW FULL PROCESSLIST;\n"
            "-- (Replica control) STOP REPLICA; START REPLICA;");
    case ClusterMonitorFamily::OracleRacDg:
        return header + QStringLiteral(
            "SELECT DEST_ID, STATUS, ERROR, GAP_STATUS FROM V$ARCHIVE_DEST_STATUS WHERE STATUS <> 'INACTIVE';\n"
            "SELECT PROCESS, STATUS, THREAD#, SEQUENCE# FROM V$MANAGED_STANDBY;");
    case ClusterMonitorFamily::DamengDwDsc:
        return header + QStringLiteral(
            "SELECT * FROM V$ARCH_STATUS;\n"
            "SELECT SESS_ID, STATE, USER_NAME, CLNT_IP, SQL_TEXT FROM V$SESSIONS WHERE STATE = 'ACTIVE';");
    case ClusterMonitorFamily::SqlServerAg:
        return header + QStringLiteral(
            "SELECT replica_server_name, role_desc, connected_state_desc, synchronization_health_desc FROM sys.dm_hadr_availability_replica_states;\n"
            "SELECT DB_NAME(database_id) AS db_name, log_send_queue_size, redo_queue_size FROM sys.dm_hadr_database_replica_states;");
    case ClusterMonitorFamily::Db2Hadr:
        return header + QStringLiteral("SELECT HADR_ROLE, HADR_STATE, HADR_LOG_GAP FROM TABLE(MON_GET_HADR(NULL));");
    case ClusterMonitorFamily::SapHanaReplication:
        return header + QStringLiteral("SELECT SITE_NAME, SECONDARY_HOST, REPLICATION_STATUS, SHIPPED_LOG_POSITION, REPLAYED_LOG_POSITION FROM M_SERVICE_REPLICATION;");
    case ClusterMonitorFamily::RedisCluster:
        return header + QStringLiteral("INFO replication\nCLUSTER INFO\nSLOWLOG GET 20");
    default:
        return header + buildClusterMonitorPreviewSql(family, kind);
    }
}

// ---------------------------------------------------------------------------
// Pure Parsers
// ---------------------------------------------------------------------------

ClusterMonitorSnapshot parsePostgresClusterSnapshot(const QueryResult &roleRes,
                                                    const QueryResult &replRes,
                                                    const QueryResult &walRecvRes,
                                                    const QueryResult &storageRes) {
    ClusterMonitorSnapshot snap;
    snap.clusterMode = QStringLiteral("Streaming Replication");
    snap.nodeRole = QStringLiteral("Unknown");
    snap.roleBadgeKind = QStringLiteral("default");

    QString currentDb;
    int serverPort = 5432;
    QString serverAddr;
    if (!roleRes.rows.isEmpty()) {
        const auto &row = roleRes.rows.first();
        const bool inRec = isTruthy(cellAt(row, findCol(roleRes, QStringLiteral("in_recovery"))));
        currentDb = cellAt(row, findCol(roleRes, QStringLiteral("current_db")));
        serverAddr = cellAt(row, findCol(roleRes, QStringLiteral("server_addr")));
        const int p = cellAt(row, findCol(roleRes, QStringLiteral("server_port"))).toInt();
        if (p > 0)
            serverPort = p;
        snap.nodeRole = inRec ? QStringLiteral("Standby") : QStringLiteral("Primary");
        snap.roleBadgeKind = inRec ? QStringLiteral("warning") : QStringLiteral("success");
    }

    QSet<QString> seenEp;
    if (!serverAddr.isEmpty())
        addEndpointIfValid(snap.discoveredEndpoints, seenEp, snap.nodeRole, serverAddr, serverPort, snap.nodeRole);

    snap.topologyColumns = QStringList{
        trText(QStringLiteral("应用名")), trText(QStringLiteral("客户端地址")),
        trText(QStringLiteral("状态")), trText(QStringLiteral("同步模式")),
        trText(QStringLiteral("回放延迟(B)"))};
    for (const auto &row : replRes.rows) {
        const QString app = cellAt(row, findCol(replRes, QStringLiteral("application_name")));
        const QString addr = cellAt(row, findCol(replRes, QStringLiteral("client_addr")));
        const QString state = cellAt(row, findCol(replRes, QStringLiteral("state")));
        const QString sync = cellAt(row, findCol(replRes, QStringLiteral("sync_state")));
        const QString lag = cellAt(row, findCol(replRes, QStringLiteral("replay_lag_bytes")));
        snap.topologyRows.push_back(QStringList{app, addr, state, sync, lag.isEmpty() ? QStringLiteral("-") : lag});
        if (!addr.isEmpty())
            addEndpointIfValid(snap.discoveredEndpoints, seenEp, app, addr, serverPort, QStringLiteral("Standby"));
    }

    snap.kpis.push_back({trText(QStringLiteral("节点角色")), snap.nodeRole, currentDb});
    snap.kpis.push_back({trText(QStringLiteral("下游副本数")), QString::number(int(replRes.rows.size())),
                         replRes.rows.isEmpty() ? trText(QStringLiteral("无流复制下游")) : trText(QStringLiteral("流复制活跃"))});
    snap.kpis.push_back({trText(QStringLiteral("WAL 接收状态")),
                         walRecvRes.rows.isEmpty() ? QStringLiteral("—") : cellAt(walRecvRes.rows.first(), findCol(walRecvRes, QStringLiteral("status"))),
                         snap.nodeRole == QLatin1String("Standby") ? trText(QStringLiteral("备库同步")) : trText(QStringLiteral("主库跳过"))});
    snap.kpis.push_back({trText(QStringLiteral("数据库数量")), QString::number(int(storageRes.rows.size())), snap.clusterMode});

    if (!walRecvRes.columns.isEmpty())
        snap.detailTabs.push_back(resultToDetailTab(trText(QStringLiteral("WAL 接收器")), walRecvRes));
    if (!storageRes.columns.isEmpty())
        snap.detailTabs.push_back(resultToDetailTab(trText(QStringLiteral("数据库容量")), storageRes));
    return snap;
}

ClusterMonitorSnapshot parseMySqlClusterSnapshot(const QueryResult &identityRes,
                                                 const QueryResult &mgrMembersRes,
                                                 const QueryResult &mgrStatsRes,
                                                 const QueryResult &galeraRes,
                                                 const QueryResult &replicaRes) {
    ClusterMonitorSnapshot snap;
    snap.nodeRole = QStringLiteral("Standalone");
    snap.roleBadgeKind = QStringLiteral("info");
    snap.clusterMode = QStringLiteral("MySQL Replication");

    QString hostName;
    int port = 3306;
    bool readOnly = false;
    QString version;
    if (!identityRes.rows.isEmpty()) {
        const auto &row = identityRes.rows.first();
        hostName = cellAt(row, findCol(identityRes, QStringLiteral("host_name")));
        const int p = cellAt(row, findCol(identityRes, QStringLiteral("port"))).toInt();
        if (p > 0)
            port = p;
        readOnly = isTruthy(cellAt(row, findCol(identityRes, QStringLiteral("read_only")))) ||
                   isTruthy(cellAt(row, findCol(identityRes, QStringLiteral("super_read_only"))));
        version = cellAt(row, findCol(identityRes, QStringLiteral("version")));
        snap.nodeRole = readOnly ? QStringLiteral("Replica") : QStringLiteral("Primary");
        snap.roleBadgeKind = readOnly ? QStringLiteral("warning") : QStringLiteral("success");
    }

    QSet<QString> seenEp;
    if (!mgrMembersRes.rows.isEmpty()) {
        snap.clusterMode = QStringLiteral("MGR (Group Replication)");
        snap.topologyColumns = QStringList{
            trText(QStringLiteral("主机")), trText(QStringLiteral("端口")),
            trText(QStringLiteral("角色")), trText(QStringLiteral("状态")),
            trText(QStringLiteral("成员 ID"))};
        for (const auto &row : mgrMembersRes.rows) {
            const QString h = cellAt(row, findCol(mgrMembersRes, QStringLiteral("MEMBER_HOST")));
            const QString pStr = cellAt(row, findCol(mgrMembersRes, QStringLiteral("MEMBER_PORT")));
            const QString role = cellAt(row, findCol(mgrMembersRes, QStringLiteral("MEMBER_ROLE")));
            const QString state = cellAt(row, findCol(mgrMembersRes, QStringLiteral("MEMBER_STATE")));
            const QString mid = cellAt(row, findCol(mgrMembersRes, QStringLiteral("MEMBER_ID")));
            snap.topologyRows.push_back(QStringList{h, pStr, role, state, mid});
            const int epPort = pStr.toInt() > 0 ? pStr.toInt() : port;
            addEndpointIfValid(snap.discoveredEndpoints, seenEp, h, h, epPort, role);
            if (!hostName.isEmpty() && h.compare(hostName, Qt::CaseInsensitive) == 0 && !role.isEmpty()) {
                snap.nodeRole = role;
                snap.roleBadgeKind = role.compare(QLatin1String("PRIMARY"), Qt::CaseInsensitive) == 0
                    ? QStringLiteral("success") : QStringLiteral("warning");
            }
        }
    } else if (!galeraRes.rows.isEmpty()) {
        QString clusterSize = QStringLiteral("0");
        QString clusterStatus = QStringLiteral("—");
        QString incoming;
        for (const auto &row : galeraRes.rows) {
            const QString k = cellAt(row, 0).toLower();
            const QString v = cellAt(row, 1);
            if (k == QLatin1String("wsrep_cluster_size")) clusterSize = v;
            else if (k == QLatin1String("wsrep_cluster_status")) clusterStatus = v;
            else if (k == QLatin1String("wsrep_incoming_addresses")) incoming = v;
        }
        snap.clusterMode = QStringLiteral("Galera Cluster");
        snap.topologyColumns = QStringList{trText(QStringLiteral("状态项")), trText(QStringLiteral("值"))};
        snap.topologyRows.push_back(QStringList{QStringLiteral("wsrep_cluster_size"), clusterSize});
        snap.topologyRows.push_back(QStringList{QStringLiteral("wsrep_cluster_status"), clusterStatus});
        snap.topologyRows.push_back(QStringList{QStringLiteral("wsrep_incoming_addresses"), incoming});
        for (const auto &ep : parseClusterEndpoints(incoming, port))
            addEndpointIfValid(snap.discoveredEndpoints, seenEp, ep.host, ep.host, ep.port > 0 ? ep.port : port, QStringLiteral("Node"));
    } else if (!replicaRes.rows.isEmpty()) {
        snap.topologyColumns = QStringList{
            trText(QStringLiteral("源主机")), trText(QStringLiteral("IO 线程")),
            trText(QStringLiteral("SQL 线程")), trText(QStringLiteral("延迟(秒)"))};
        for (const auto &row : replicaRes.rows) {
            const QString src = cellAt(row, findCol(replicaRes, QStringLiteral("Source_Host")));
            const QString masterHost = src.isEmpty() ? cellAt(row, findCol(replicaRes, QStringLiteral("Master_Host"))) : src;
            const QString ioRun = cellAt(row, findCol(replicaRes, QStringLiteral("Replica_IO_Running")));
            const QString ioRunAlt = ioRun.isEmpty() ? cellAt(row, findCol(replicaRes, QStringLiteral("Slave_IO_Running"))) : ioRun;
            const QString sqlRun = cellAt(row, findCol(replicaRes, QStringLiteral("Replica_SQL_Running")));
            const QString sqlRunAlt = sqlRun.isEmpty() ? cellAt(row, findCol(replicaRes, QStringLiteral("Slave_SQL_Running"))) : sqlRun;
            const QString lag = cellAt(row, findCol(replicaRes, QStringLiteral("Seconds_Behind_Source")));
            const QString lagAlt = lag.isEmpty() ? cellAt(row, findCol(replicaRes, QStringLiteral("Seconds_Behind_Master"))) : lag;
            snap.topologyRows.push_back(QStringList{masterHost, ioRunAlt, sqlRunAlt, lagAlt});
            if (!masterHost.isEmpty())
                addEndpointIfValid(snap.discoveredEndpoints, seenEp, masterHost, masterHost, port, QStringLiteral("Primary"));
        }
    }

    snap.kpis.push_back({trText(QStringLiteral("节点角色")), snap.nodeRole, version});
    snap.kpis.push_back({trText(QStringLiteral("集群模式")), snap.clusterMode,
                         readOnly ? trText(QStringLiteral("只读")) : trText(QStringLiteral("可写"))});
    snap.kpis.push_back({trText(QStringLiteral("成员 / 拓扑行")), QString::number(int(snap.topologyRows.size())),
                         QStringLiteral("%1:%2").arg(hostName).arg(port)});
    snap.kpis.push_back({trText(QStringLiteral("已发现节点")), QString::number(int(snap.discoveredEndpoints.size())),
                         trText(QStringLiteral("可供广播"))});

    if (!mgrStatsRes.columns.isEmpty())
        snap.detailTabs.push_back(resultToDetailTab(trText(QStringLiteral("MGR 成员统计")), mgrStatsRes));
    if (!galeraRes.columns.isEmpty())
        snap.detailTabs.push_back(resultToDetailTab(trText(QStringLiteral("Galera 状态")), galeraRes));
    if (!replicaRes.columns.isEmpty())
        snap.detailTabs.push_back(resultToDetailTab(trText(QStringLiteral("复制状态")), replicaRes));
    return snap;
}

ClusterMonitorSnapshot parseOracleClusterSnapshot(const QueryResult &instRes,
                                                  const QueryResult &dgStatsRes,
                                                  const QueryResult &osStatRes,
                                                  const QueryResult &archRes) {
    ClusterMonitorSnapshot snap;
    snap.clusterMode = int(instRes.rows.size()) > 1 ? QStringLiteral("Oracle RAC") : QStringLiteral("Oracle Single / DG");
    snap.nodeRole = QStringLiteral("OPEN");
    snap.roleBadgeKind = QStringLiteral("success");

    QSet<QString> seenEp;
    snap.topologyColumns = QStringList{
        trText(QStringLiteral("实例 ID")), trText(QStringLiteral("实例名")),
        trText(QStringLiteral("主机名")), trText(QStringLiteral("状态")),
        trText(QStringLiteral("角色"))};
    for (const auto &row : instRes.rows) {
        const QString id = cellAt(row, findCol(instRes, QStringLiteral("INST_ID")));
        const QString name = cellAt(row, findCol(instRes, QStringLiteral("INSTANCE_NAME")));
        const QString host = cellAt(row, findCol(instRes, QStringLiteral("HOST_NAME")));
        const QString status = cellAt(row, findCol(instRes, QStringLiteral("STATUS")));
        const QString role = cellAt(row, findCol(instRes, QStringLiteral("INSTANCE_ROLE")));
        snap.topologyRows.push_back(QStringList{id.isEmpty() ? QStringLiteral("1") : id, name, host, status, role});
        if (!host.isEmpty())
            addEndpointIfValid(snap.discoveredEndpoints, seenEp, name, host, 1521, role.isEmpty() ? QStringLiteral("RAC Node") : role);
    }

    QString applyLag = QStringLiteral("—");
    for (const auto &row : dgStatsRes.rows) {
        if (cellAt(row, findCol(dgStatsRes, QStringLiteral("NAME"))).compare(QLatin1String("apply lag"), Qt::CaseInsensitive) == 0)
            applyLag = cellAt(row, findCol(dgStatsRes, QStringLiteral("VALUE")));
    }

    snap.kpis.push_back({trText(QStringLiteral("集群模式")), snap.clusterMode, QString{}});
    snap.kpis.push_back({trText(QStringLiteral("实例数量")), QString::number(int(instRes.rows.size())),
                         int(instRes.rows.size()) > 1 ? trText(QStringLiteral("多实例 RAC")) : trText(QStringLiteral("单实例"))});
    snap.kpis.push_back({trText(QStringLiteral("DG 应用延迟")), applyLag,
                         dgStatsRes.rows.isEmpty() ? trText(QStringLiteral("未启用备库")) : trText(QStringLiteral("ADG"))});
    snap.kpis.push_back({trText(QStringLiteral("归档目标")), QString::number(int(archRes.rows.size())),
                         trText(QStringLiteral("活跃目标"))});

    if (!dgStatsRes.columns.isEmpty())
        snap.detailTabs.push_back(resultToDetailTab(trText(QStringLiteral("Data Guard 延迟")), dgStatsRes));
    if (!osStatRes.columns.isEmpty())
        snap.detailTabs.push_back(resultToDetailTab(trText(QStringLiteral("OS 资源统计")), osStatRes));
    if (!archRes.columns.isEmpty())
        snap.detailTabs.push_back(resultToDetailTab(trText(QStringLiteral("归档目标状态")), archRes));
    return snap;
}

ClusterMonitorSnapshot parseDamengClusterSnapshot(const QueryResult &instRes,
                                                  const QueryResult &malRes,
                                                  const QueryResult &archRes,
                                                  const QueryResult &rlogRes) {
    ClusterMonitorSnapshot snap;
    snap.clusterMode = int(malRes.rows.size()) > 1 ? QStringLiteral("DM8 DW / DSC") : QStringLiteral("DM8 Standalone");
    snap.nodeRole = QStringLiteral("Unknown");
    snap.roleBadgeKind = QStringLiteral("default");

    if (!instRes.rows.isEmpty()) {
        const auto &row = instRes.rows.first();
        const QString mode = cellAt(row, findCol(instRes, QStringLiteral("MODE$")));
        const QString role = cellAt(row, findCol(instRes, QStringLiteral("ROLE$")));
        snap.nodeRole = role.isEmpty() ? mode : role;
        const QString lower = snap.nodeRole.toLower();
        snap.roleBadgeKind = lower.contains(QLatin1String("primary")) ? QStringLiteral("success")
            : lower.contains(QLatin1String("standby")) ? QStringLiteral("warning") : QStringLiteral("info");
    }

    QSet<QString> seenEp;
    snap.topologyColumns = QStringList{
        trText(QStringLiteral("实例名")), trText(QStringLiteral("MAL 主机")),
        trText(QStringLiteral("MAL 端口")), trText(QStringLiteral("业务地址")),
        trText(QStringLiteral("业务端口"))};
    for (const auto &row : malRes.rows) {
        const QString name = cellAt(row, findCol(malRes, QStringLiteral("MAL_INST_NAME")));
        const QString mh = cellAt(row, findCol(malRes, QStringLiteral("MAL_HOST")));
        const QString mp = cellAt(row, findCol(malRes, QStringLiteral("MAL_PORT")));
        const QString ih = cellAt(row, findCol(malRes, QStringLiteral("MAL_INST_HOST")));
        const QString ip = cellAt(row, findCol(malRes, QStringLiteral("MAL_INST_PORT")));
        snap.topologyRows.push_back(QStringList{name, mh, mp, ih, ip});
        const QString targetHost = ih.isEmpty() ? mh : ih;
        const int targetPort = ip.toInt() > 0 ? ip.toInt() : 5236;
        if (!targetHost.isEmpty())
            addEndpointIfValid(snap.discoveredEndpoints, seenEp, name, targetHost, targetPort, QStringLiteral("Node"));
    }

    snap.kpis.push_back({trText(QStringLiteral("节点角色")), snap.nodeRole, snap.clusterMode});
    snap.kpis.push_back({trText(QStringLiteral("MAL 成员数")), QString::number(int(malRes.rows.size())),
                         trText(QStringLiteral("数据守护成员"))});
    snap.kpis.push_back({trText(QStringLiteral("归档通道")), QString::number(int(archRes.rows.size())),
                         trText(QStringLiteral("V$ARCH_STATUS"))});
    snap.kpis.push_back({trText(QStringLiteral("Redo 日志信息")),
                         rlogRes.rows.isEmpty() ? QStringLiteral("—") : cellAt(rlogRes.rows.first(), findCol(rlogRes, QStringLiteral("CUR_FILE"))),
                         trText(QStringLiteral("当前日志"))});

    if (!instRes.columns.isEmpty())
        snap.detailTabs.push_back(resultToDetailTab(trText(QStringLiteral("实例状态")), instRes));
    if (!archRes.columns.isEmpty())
        snap.detailTabs.push_back(resultToDetailTab(trText(QStringLiteral("归档与守护状态")), archRes));
    if (!rlogRes.columns.isEmpty())
        snap.detailTabs.push_back(resultToDetailTab(trText(QStringLiteral("Redo 日志")), rlogRes));
    return snap;
}

ClusterMonitorSnapshot parseSqlServerAgSnapshot(const QueryResult &instRes,
                                                const QueryResult &replicasRes,
                                                const QueryResult &dbStatesRes,
                                                const QueryResult &listenersRes) {
    ClusterMonitorSnapshot snap;
    bool hadrEnabled = false;
    QString serverName;
    QString version;
    if (!instRes.rows.isEmpty()) {
        const auto &row = instRes.rows.first();
        serverName = cellAt(row, findCol(instRes, QStringLiteral("server_name")));
        hadrEnabled = isTruthy(cellAt(row, findCol(instRes, QStringLiteral("hadr_enabled"))));
        version = cellAt(row, findCol(instRes, QStringLiteral("version")));
    }
    snap.clusterMode = hadrEnabled ? QStringLiteral("Always On AG") : QStringLiteral("Standalone");
    snap.nodeRole = hadrEnabled ? QStringLiteral("AG Node") : QStringLiteral("Standalone");
    snap.roleBadgeKind = hadrEnabled ? QStringLiteral("info") : QStringLiteral("default");

    QSet<QString> seenEp;
    snap.topologyColumns = QStringList{
        trText(QStringLiteral("副本服务器")), trText(QStringLiteral("可用模式")),
        trText(QStringLiteral("角色")), trText(QStringLiteral("连接状态")),
        trText(QStringLiteral("同步健康度"))};
    for (const auto &row : replicasRes.rows) {
        const QString name = cellAt(row, findCol(replicasRes, QStringLiteral("replica_server_name")));
        const QString mode = cellAt(row, findCol(replicasRes, QStringLiteral("availability_mode_desc")));
        const QString role = cellAt(row, findCol(replicasRes, QStringLiteral("role_desc")));
        const QString conn = cellAt(row, findCol(replicasRes, QStringLiteral("connected_state_desc")));
        const QString health = cellAt(row, findCol(replicasRes, QStringLiteral("synchronization_health_desc")));
        snap.topologyRows.push_back(QStringList{name, mode, role, conn, health});
        if (!name.isEmpty())
            addEndpointIfValid(snap.discoveredEndpoints, seenEp, name, name.section(QLatin1Char('\\'), 0, 0), 1433, role);
        if (!serverName.isEmpty() && name.compare(serverName, Qt::CaseInsensitive) == 0 && !role.isEmpty()) {
            snap.nodeRole = role;
            snap.roleBadgeKind = role.compare(QLatin1String("PRIMARY"), Qt::CaseInsensitive) == 0
                ? QStringLiteral("success") : QStringLiteral("warning");
        }
    }

    snap.kpis.push_back({trText(QStringLiteral("节点角色")), snap.nodeRole, version});
    snap.kpis.push_back({trText(QStringLiteral("Always On 状态")),
                         hadrEnabled ? trText(QStringLiteral("已启用")) : trText(QStringLiteral("未启用")), snap.clusterMode});
    snap.kpis.push_back({trText(QStringLiteral("副本数量")), QString::number(int(replicasRes.rows.size())),
                         trText(QStringLiteral("可用性组副本"))});
    snap.kpis.push_back({trText(QStringLiteral("侦听器数量")), QString::number(int(listenersRes.rows.size())),
                         trText(QStringLiteral("多子网侦听"))});

    if (!dbStatesRes.columns.isEmpty())
        snap.detailTabs.push_back(resultToDetailTab(trText(QStringLiteral("数据库同步延迟")), dbStatesRes));
    if (!listenersRes.columns.isEmpty())
        snap.detailTabs.push_back(resultToDetailTab(trText(QStringLiteral("AG 侦听器")), listenersRes));
    return snap;
}

ClusterMonitorSnapshot parseRedisClusterNodesSnapshot(const QueryResult &infoReplRes,
                                                       const QueryResult &clusterNodesRes,
                                                       const QueryResult &infoMemRes) {
    ClusterMonitorSnapshot snap;
    snap.clusterMode = QStringLiteral("Redis Standalone");
    snap.nodeRole = QStringLiteral("master");
    snap.roleBadgeKind = QStringLiteral("success");

    auto extractText = [](const QueryResult &res) {
        QStringList lines;
        for (const auto &row : res.rows) {
            if (!row.isEmpty())
                lines.append(row.first().toString());
        }
        return lines.join(QLatin1Char('\n'));
    };

    const QString replText = extractText(infoReplRes);
    for (const QString &line : replText.split(QLatin1Char('\n'), Qt::SkipEmptyParts)) {
        const QString t = line.trimmed();
        if (t.startsWith(QLatin1String("role:"))) {
            snap.nodeRole = t.mid(5).trimmed();
            snap.roleBadgeKind = (snap.nodeRole == QLatin1String("master"))
                ? QStringLiteral("success") : QStringLiteral("warning");
            break;
        }
    }

    QString usedMem = QStringLiteral("—");
    const QString memText = extractText(infoMemRes);
    for (const QString &line : memText.split(QLatin1Char('\n'), Qt::SkipEmptyParts)) {
        const QString t = line.trimmed();
        if (t.startsWith(QLatin1String("used_memory_human:"))) {
            usedMem = t.mid(18).trimmed();
            break;
        }
    }

    QSet<QString> seen;
    snap.topologyColumns = QStringList{
        trText(QStringLiteral("节点 ID")), trText(QStringLiteral("地址")),
        trText(QStringLiteral("标志/角色")), trText(QStringLiteral("链路状态")),
        trText(QStringLiteral("槽位"))};
    const QString nodesText = extractText(clusterNodesRes);
    for (const QString &rawLine : nodesText.split(QLatin1Char('\n'), Qt::SkipEmptyParts)) {
        const QStringList parts = rawLine.trimmed().split(QLatin1Char(' '), Qt::SkipEmptyParts);
        if (int(parts.size()) < 8)
            continue;
        snap.clusterMode = QStringLiteral("Redis Cluster");
        const QString nid = parts.at(0).left(12);
        const QString addr = parts.at(1).section(QLatin1Char('@'), 0, 0);
        const QString flags = parts.at(2);
        const QString linkState = parts.at(7);
        const QString slotRanges = int(parts.size()) > 8 ? parts.mid(8).join(QLatin1Char(' ')) : QStringLiteral("-");
        snap.topologyRows.push_back(QStringList{nid, addr, flags, linkState, slotRanges});
        const QString role = flags.contains(QLatin1String("master")) ? QStringLiteral("master") : QStringLiteral("replica");
        addEndpointIfValid(snap.discoveredEndpoints, seen, nid, addr, 6379, role);
    }

    snap.kpis.push_back({trText(QStringLiteral("节点角色")), snap.nodeRole, QString{}});
    snap.kpis.push_back({trText(QStringLiteral("集群模式")), snap.clusterMode, QString{}});
    snap.kpis.push_back({trText(QStringLiteral("集群节点数")), QString::number(int(snap.topologyRows.size())), QString{}});
    snap.kpis.push_back({trText(QStringLiteral("已用内存")), usedMem, trText(QStringLiteral("INFO memory"))});
    return snap;
}

ClusterMonitorSnapshot parseGenericTableClusterSnapshot(const QString &clusterMode,
                                                        const QString &defaultRole,
                                                        const QString &roleBadgeKind,
                                                        const QString &topoTitle,
                                                        const QueryResult &topoRes,
                                                        const QVector<QPair<QString, QueryResult>> &extras) {
    ClusterMonitorSnapshot snap;
    snap.clusterMode = clusterMode;
    snap.nodeRole = defaultRole;
    snap.roleBadgeKind = roleBadgeKind;
    snap.topologyColumns = topoRes.columns;
    const int n = int(topoRes.columns.size());
    for (const auto &row : topoRes.rows)
        snap.topologyRows.push_back(rowStrings(row, n));
    snap.kpis.push_back({trText(QStringLiteral("集群模式")), clusterMode, QString{}});
    snap.kpis.push_back({trText(QStringLiteral("节点角色")), defaultRole, QString{}});
    snap.kpis.push_back({topoTitle, QString::number(int(topoRes.rows.size())), QString{}});
    snap.kpis.push_back({trText(QStringLiteral("详情视图")), QString::number(int(extras.size())), QString{}});
    for (const auto &extra : extras) {
        if (!extra.second.columns.isEmpty())
            snap.detailTabs.push_back(resultToDetailTab(extra.first, extra.second));
    }
    return snap;
}

// ---------------------------------------------------------------------------
// Live Fetcher
// ---------------------------------------------------------------------------

ClusterMonitorSnapshot fetchClusterMonitorSnapshot(const ConnectionProfile &profile,
                                                   ClusterMonitorFamily family,
                                                   const Cancellation &cancel) {
    ClusterMonitorSnapshot snap;
    if (cancel && cancel->load()) {
        snap.cancelled = true;
        return snap;
    }

    std::unique_ptr<Database> db;
    try {
        ConnectionProfile scoped = profile;
        scoped.advanced.initialSql.clear();
        db = connectDatabase(scoped);
    } catch (const std::exception &ex) {
        snap.fatalError = QString::fromUtf8(ex.what());
        return snap;
    }

    QStringList warnings;
    auto warnIfErr = [&](const QString &err) {
        if (!err.isEmpty())
            warnings.append(err);
    };

    switch (family) {
    case ClusterMonitorFamily::PostgresReplication: {
        QString e;
        auto role = runQuerySafe(db.get(), QStringLiteral(
            "SELECT pg_is_in_recovery() AS in_recovery, current_database() AS current_db, "
            "COALESCE(inet_server_addr()::text, '') AS server_addr, COALESCE(inet_server_port(), 0) AS server_port;"), cancel, &e);
        warnIfErr(e);
        e.clear();
        auto repl = runQuerySafe(db.get(), QStringLiteral(
            "SELECT application_name, COALESCE(host(client_addr), '') AS client_addr, state, sync_state, "
            "pg_wal_lsn_diff(sent_lsn, replay_lsn) AS replay_lag_bytes FROM pg_stat_replication ORDER BY pid LIMIT 100;"), cancel, &e);
        if (!repl.error.isEmpty()) {
            repl = runQuerySafe(db.get(), QStringLiteral(
                "SELECT application_name, COALESCE(host(client_addr), '') AS client_addr, state, sync_state, "
                "pg_xlog_location_diff(sent_location, replay_location) AS replay_lag_bytes FROM pg_stat_replication ORDER BY pid LIMIT 100;"), cancel, &e);
        }
        warnIfErr(e);
        e.clear();
        auto walRecv = runQuerySafe(db.get(), QStringLiteral(
            "SELECT status, received_lsn, latest_end_lsn, last_msg_receipt_time FROM pg_stat_wal_receiver;"), cancel, &e);
        warnIfErr(e);
        e.clear();
        auto storage = runQuerySafe(db.get(), QStringLiteral(
            "SELECT datname, pg_size_pretty(pg_database_size(datname)) AS size_pretty FROM pg_database WHERE NOT datistemplate ORDER BY pg_database_size(datname) DESC LIMIT 100;"), cancel, &e);
        warnIfErr(e);
        snap = parsePostgresClusterSnapshot(role, repl, walRecv, storage);
        break;
    }
    case ClusterMonitorFamily::MySqlMgrGalera: {
        QString e;
        auto id = runQuerySafe(db.get(), QStringLiteral(
            "SELECT @@hostname AS host_name, @@port AS port, @@server_id AS server_id, "
            "@@read_only AS read_only, @@super_read_only AS super_read_only, @@version AS version;"), cancel, &e);
        warnIfErr(e);
        e.clear();
        auto mgr = runQuerySafe(db.get(), QStringLiteral(
            "SELECT MEMBER_ID, MEMBER_HOST, MEMBER_PORT, MEMBER_STATE, MEMBER_ROLE "
            "FROM performance_schema.replication_group_members;"), cancel, &e);
        auto mgrStats = mgr.error.isEmpty() && !mgr.rows.isEmpty()
            ? runQuerySafe(db.get(), QStringLiteral(
                  "SELECT MEMBER_ID, COUNT_TRANSACTIONS_IN_QUEUE, COUNT_TRANSACTIONS_CHECKED, COUNT_CONFLICTS_DETECTED "
                  "FROM performance_schema.replication_group_member_stats;"), cancel)
            : QueryResult{};
        auto galera = runQuerySafe(db.get(), QStringLiteral("SHOW GLOBAL STATUS LIKE 'wsrep_%';"), cancel);
        auto replica = runQuerySafe(db.get(), QStringLiteral("SHOW REPLICA STATUS;"), cancel);
        if (!replica.error.isEmpty())
            replica = runQuerySafe(db.get(), QStringLiteral("SHOW SLAVE STATUS;"), cancel);
        snap = parseMySqlClusterSnapshot(id, mgr, mgrStats, galera, replica);
        break;
    }
    case ClusterMonitorFamily::OracleRacDg: {
        QString e;
        auto inst = runQuerySafe(db.get(), QStringLiteral(
            "SELECT INST_ID, INSTANCE_NAME, HOST_NAME, STATUS, DATABASE_STATUS, INSTANCE_ROLE FROM GV$INSTANCE ORDER BY INST_ID"), cancel, &e);
        if (!inst.error.isEmpty())
            inst = runQuerySafe(db.get(), QStringLiteral("SELECT 1 AS INST_ID, INSTANCE_NAME, HOST_NAME, STATUS, DATABASE_STATUS, INSTANCE_ROLE FROM V$INSTANCE"), cancel, &e);
        warnIfErr(e);
        auto dg = runQuerySafe(db.get(), QStringLiteral("SELECT NAME, VALUE, UNIT, TIME_COMPUTED FROM V$DATAGUARD_STATS"), cancel);
        auto os = runQuerySafe(db.get(), QStringLiteral(
            "SELECT INST_ID, STAT_NAME, VALUE, COMMENTS FROM GV$OSSTAT WHERE STAT_NAME IN ('NUM_CPUS','LOAD','PHYSICAL_MEMORY_BYTES','BUSY_TIME','IDLE_TIME')"), cancel);
        auto arch = runQuerySafe(db.get(), QStringLiteral(
            "SELECT DEST_ID, STATUS, TARGET, DESTINATION, GAP_STATUS, ERROR FROM V$ARCHIVE_DEST_STATUS WHERE STATUS <> 'INACTIVE'"), cancel);
        snap = parseOracleClusterSnapshot(inst, dg, os, arch);
        break;
    }
    case ClusterMonitorFamily::DamengDwDsc: {
        QString e;
        auto inst = runQuerySafe(db.get(), QStringLiteral("SELECT NAME, INSTANCE_NAME, STATUS$, MODE$, ROLE$, HOST_NAME FROM V$INSTANCE"), cancel, &e);
        warnIfErr(e);
        auto mal = runQuerySafe(db.get(), QStringLiteral("SELECT MAL_INST_NAME, MAL_HOST, MAL_PORT, MAL_INST_HOST, MAL_INST_PORT FROM V$MAL_INI"), cancel);
        auto arch = runQuerySafe(db.get(), QStringLiteral("SELECT ARCH_NAME, ARCH_TYPE, ARCH_DEST, ARCH_STATUS, ARCH_SEND_TIME, ARCH_LSN FROM V$ARCH_STATUS"), cancel);
        auto rlog = runQuerySafe(db.get(), QStringLiteral("SELECT CUR_FILE, CUR_OFFSET, FREE_SPACE, TOTAL_SPACE FROM V$RLOG"), cancel);
        snap = parseDamengClusterSnapshot(inst, mal, arch, rlog);
        break;
    }
    case ClusterMonitorFamily::SqlServerAg: {
        QString e;
        auto inst = runQuerySafe(db.get(), QStringLiteral(
            "SELECT @@SERVERNAME AS server_name, SERVERPROPERTY('IsHadrEnabled') AS hadr_enabled, SERVERPROPERTY('ProductVersion') AS version;"), cancel, &e);
        warnIfErr(e);
        auto rep = runQuerySafe(db.get(), QStringLiteral(
            "SELECT ar.replica_server_name, ar.availability_mode_desc, rs.role_desc, rs.connected_state_desc, rs.synchronization_health_desc "
            "FROM sys.availability_replicas ar LEFT JOIN sys.dm_hadr_availability_replica_states rs ON ar.replica_id = rs.replica_id;"), cancel);
        auto dbs = runQuerySafe(db.get(), QStringLiteral(
            "SELECT DB_NAME(database_id) AS db_name, synchronization_state_desc, synchronization_health_desc, log_send_queue_size, redo_queue_size "
            "FROM sys.dm_hadr_database_replica_states;"), cancel);
        auto lis = runQuerySafe(db.get(), QStringLiteral(
            "SELECT dns_name, port, ip_configuration_string_from_cluster FROM sys.availability_group_listeners;"), cancel);
        snap = parseSqlServerAgSnapshot(inst, rep, dbs, lis);
        break;
    }
    case ClusterMonitorFamily::OceanBaseCluster: {
        auto obs = runQuerySafe(db.get(), QStringLiteral(
            "SELECT ZONE, SVR_IP, SVR_PORT, STATUS, BUILD_VERSION FROM oceanbase.DBA_OB_SERVERS ORDER BY ZONE, SVR_IP;"), cancel);
        auto tenants = runQuerySafe(db.get(), QStringLiteral(
            "SELECT TENANT_ID, TENANT_NAME, TENANT_TYPE, STATUS FROM oceanbase.DBA_OB_TENANTS ORDER BY TENANT_ID;"), cancel);
        snap = parseGenericTableClusterSnapshot(
            QStringLiteral("OceanBase Cluster"), QStringLiteral("OBServer"), QStringLiteral("info"),
            trText(QStringLiteral("OBServer 节点")), obs,
            {{trText(QStringLiteral("租户列表")), tenants}});
        QSet<QString> seen;
        for (const auto &row : obs.rows)
            addEndpointIfValid(snap.discoveredEndpoints, seen, cellAt(row, 0), cellAt(row, 1), cellAt(row, 2).toInt(), QStringLiteral("OBServer"));
        break;
    }
    case ClusterMonitorFamily::TidbCluster: {
        auto info = runQuerySafe(db.get(), QStringLiteral(
            "SELECT TYPE, INSTANCE, STATUS_ADDRESS, VERSION, START_TIME FROM INFORMATION_SCHEMA.CLUSTER_INFO ORDER BY TYPE, INSTANCE;"), cancel);
        auto load = runQuerySafe(db.get(), QStringLiteral(
            "SELECT TYPE, INSTANCE, DEVICE_TYPE, DEVICE_NAME, NAME, VALUE FROM INFORMATION_SCHEMA.CLUSTER_LOAD LIMIT 200;"), cancel);
        snap = parseGenericTableClusterSnapshot(
            QStringLiteral("TiDB Cluster"), QStringLiteral("TiDB"), QStringLiteral("info"),
            trText(QStringLiteral("集群组件")), info,
            {{trText(QStringLiteral("节点负载")), load}});
        QSet<QString> seen;
        for (const auto &row : info.rows) {
            if (cellAt(row, 0).compare(QLatin1String("tidb"), Qt::CaseInsensitive) == 0)
                addEndpointIfValid(snap.discoveredEndpoints, seen, cellAt(row, 1), cellAt(row, 1), 4000, QStringLiteral("TiDB"));
        }
        break;
    }
    case ClusterMonitorFamily::DorisCluster: {
        auto fe = runQuerySafe(db.get(), QStringLiteral("SHOW FRONTENDS;"), cancel);
        auto be = runQuerySafe(db.get(), QStringLiteral("SHOW BACKENDS;"), cancel);
        snap = parseGenericTableClusterSnapshot(
            QStringLiteral("Doris / StarRocks"), QStringLiteral("FE"), QStringLiteral("info"),
            trText(QStringLiteral("FE 节点数")), fe,
            {{trText(QStringLiteral("BE 节点")), be}});
        QSet<QString> seen;
        const int hostIdx = findCol(fe, QStringLiteral("Host"));
        const int qPortIdx = findCol(fe, QStringLiteral("QueryPort"));
        const int roleIdx = findCol(fe, QStringLiteral("Role"));
        for (const auto &row : fe.rows)
            addEndpointIfValid(snap.discoveredEndpoints, seen, cellAt(row, hostIdx), cellAt(row, hostIdx),
                               cellAt(row, qPortIdx).toInt() > 0 ? cellAt(row, qPortIdx).toInt() : 9030, cellAt(row, roleIdx));
        break;
    }
    case ClusterMonitorFamily::ClickHouseCluster: {
        auto clusters = runQuerySafe(db.get(), QStringLiteral(
            "SELECT cluster, shard_num, replica_num, host_name, port, is_local, errors_count FROM system.clusters ORDER BY cluster, shard_num, replica_num LIMIT 200;"), cancel);
        auto replicas = runQuerySafe(db.get(), QStringLiteral(
            "SELECT database, table, is_leader, total_replicas, active_replicas, queue_size, absolute_delay FROM system.replicas LIMIT 200;"), cancel);
        snap = parseGenericTableClusterSnapshot(
            QStringLiteral("ClickHouse Cluster"), QStringLiteral("Shard/Replica"), QStringLiteral("info"),
            trText(QStringLiteral("集群分片副本")), clusters,
            {{trText(QStringLiteral("副本同步状态")), replicas}});
        QSet<QString> seen;
        const int hIdx = findCol(clusters, QStringLiteral("host_name"));
        for (const auto &row : clusters.rows)
            addEndpointIfValid(snap.discoveredEndpoints, seen, cellAt(row, hIdx), cellAt(row, hIdx),
                               profile.port > 0 ? profile.port : 8123, QStringLiteral("Replica"));
        break;
    }
    case ClusterMonitorFamily::NewSqlCluster: {
        const bool isCrdb = (profile.driver == DatabaseKind::CockroachDb);
        auto nodes = isCrdb
            ? runQuerySafe(db.get(), QStringLiteral(
                  "SELECT node_id, address, sql_address, locality, is_live FROM crdb_internal.gossip_nodes ORDER BY node_id;"), cancel)
            : runQuerySafe(db.get(), QStringLiteral(
                  "SELECT host, port, num_connections, node_type, cloud, region, zone FROM yb_servers();"), cancel);
        snap = parseGenericTableClusterSnapshot(
            isCrdb ? QStringLiteral("CockroachDB") : QStringLiteral("YugabyteDB"),
            QStringLiteral("Node"), QStringLiteral("info"),
            trText(QStringLiteral("集群节点")), nodes);
        QSet<QString> seen;
        if (isCrdb) {
            const int addrIdx = findCol(nodes, QStringLiteral("sql_address"));
            for (const auto &row : nodes.rows)
                addEndpointIfValid(snap.discoveredEndpoints, seen, cellAt(row, addrIdx), cellAt(row, addrIdx), 26257, QStringLiteral("Node"));
        } else {
            const int hIdx = findCol(nodes, QStringLiteral("host"));
            const int pIdx = findCol(nodes, QStringLiteral("port"));
            for (const auto &row : nodes.rows)
                addEndpointIfValid(snap.discoveredEndpoints, seen, cellAt(row, hIdx), cellAt(row, hIdx),
                                   cellAt(row, pIdx).toInt() > 0 ? cellAt(row, pIdx).toInt() : 5433, QStringLiteral("TServer"));
        }
        break;
    }
    case ClusterMonitorFamily::YashanCluster: {
        auto inst = runQuerySafe(db.get(), QStringLiteral("SELECT INSTANCE_NAME, HOST_NAME, STATUS, DATABASE_ROLE FROM V$INSTANCE"), cancel);
        auto arch = runQuerySafe(db.get(), QStringLiteral("SELECT DEST_ID, STATUS, DESTINATION FROM V$ARCHIVE_DEST_STATUS"), cancel);
        snap = parseGenericTableClusterSnapshot(
            QStringLiteral("YashanDB YAC / DG"), QStringLiteral("Node"), QStringLiteral("info"),
            trText(QStringLiteral("实例数")), inst,
            {{trText(QStringLiteral("归档目标")), arch}});
        break;
    }
    case ClusterMonitorFamily::Db2Hadr: {
        auto hadr = runQuerySafe(db.get(), QStringLiteral(
            "SELECT HADR_ROLE, HADR_STATE, PRIMARY_MEMBER_HOST, STANDBY_MEMBER_HOST, HADR_LOG_GAP FROM TABLE(MON_GET_HADR(NULL))"), cancel);
        auto res = runQuerySafe(db.get(), QStringLiteral(
            "SELECT HOST_NAME, OS_NAME, TOTAL_CPUS, TOTAL_MEMORY FROM TABLE(ENV_GET_SYSTEM_RESOURCES())"), cancel);
        snap = parseGenericTableClusterSnapshot(
            QStringLiteral("Db2 HADR / pureScale"), QStringLiteral("Node"), QStringLiteral("info"),
            trText(QStringLiteral("HADR 记录")), hadr,
            {{trText(QStringLiteral("主机资源")), res}});
        break;
    }
    case ClusterMonitorFamily::SapHanaReplication: {
        auto repl = runQuerySafe(db.get(), QStringLiteral(
            "SELECT SITE_NAME, SECONDARY_HOST, REPLICATION_MODE, REPLICATION_STATUS FROM M_SERVICE_REPLICATION"), cancel);
        auto hosts = runQuerySafe(db.get(), QStringLiteral(
            "SELECT HOST, HOST_ACTIVE, HOST_STATUS, INDEXSERVER_ACTUAL_ROLE FROM M_LANDSCAPE_HOST_CONFIGURATION"), cancel);
        snap = parseGenericTableClusterSnapshot(
            QStringLiteral("SAP HANA SR / Scale-Out"), QStringLiteral("Node"), QStringLiteral("info"),
            trText(QStringLiteral("复制链路")), repl,
            {{trText(QStringLiteral("主机拓扑")), hosts}});
        break;
    }
    case ClusterMonitorFamily::TdengineCluster: {
        auto dnodes = runQuerySafe(db.get(), QStringLiteral("SHOW DNODES;"), cancel);
        auto mnodes = runQuerySafe(db.get(), QStringLiteral("SHOW MNODES;"), cancel);
        auto vgroups = runQuerySafe(db.get(), QStringLiteral("SHOW VGROUPS;"), cancel);
        snap = parseGenericTableClusterSnapshot(
            QStringLiteral("TDengine Cluster"), QStringLiteral("DNode"), QStringLiteral("info"),
            trText(QStringLiteral("DNode 节点数")), dnodes,
            {{trText(QStringLiteral("MNode 节点")), mnodes},
             {trText(QStringLiteral("VGroup 分布")), vgroups}});
        break;
    }
    case ClusterMonitorFamily::TrinoCluster: {
        auto nodes = runQuerySafe(db.get(), QStringLiteral(
            "SELECT node_id, http_uri, node_version, coordinator, state FROM system.runtime.nodes"), cancel);
        auto queries = runQuerySafe(db.get(), QStringLiteral(
            "SELECT state, COUNT(*) AS cnt FROM system.runtime.queries GROUP BY state"), cancel);
        snap = parseGenericTableClusterSnapshot(
            QStringLiteral("Trino / Presto"), QStringLiteral("Coordinator/Worker"), QStringLiteral("info"),
            trText(QStringLiteral("节点数量")), nodes,
            {{trText(QStringLiteral("查询状态")), queries}});
        break;
    }
    case ClusterMonitorFamily::RisingWaveCluster: {
        auto workers = runQuerySafe(db.get(), QStringLiteral(
            "SELECT id, host, state, type, is_streaming, is_serving FROM rw_catalog.rw_worker_nodes"), cancel);
        auto mvs = runQuerySafe(db.get(), QStringLiteral(
            "SELECT name FROM rw_catalog.rw_materialized_views LIMIT 100"), cancel);
        snap = parseGenericTableClusterSnapshot(
            QStringLiteral("RisingWave Cluster"), QStringLiteral("Worker"), QStringLiteral("info"),
            trText(QStringLiteral("Worker 节点数")), workers,
            {{trText(QStringLiteral("物化视图")), mvs}});
        break;
    }
    case ClusterMonitorFamily::RedisCluster: {
        auto repl = runQuerySafe(db.get(), QStringLiteral("INFO replication"), cancel);
        auto nodes = runQuerySafe(db.get(), QStringLiteral("CLUSTER NODES"), cancel);
        auto mem = runQuerySafe(db.get(), QStringLiteral("INFO memory"), cancel);
        snap = parseRedisClusterNodesSnapshot(repl, nodes, mem);
        break;
    }
    }

    if (cancel && cancel->load())
        snap.cancelled = true;
    snap.warnings = warnings;
    return snap;
}

} // namespace quesail
