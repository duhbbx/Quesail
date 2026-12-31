// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/cluster_broadcast.hpp"

#include "quesail/cluster_endpoints.hpp"
#include "quesail/i18n.hpp"
#include "quesail/jdbc_url_parser.hpp"

#include <QElapsedTimer>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSet>
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <exception>
#include <thread>
#include <vector>

namespace quesail {
namespace {

bool isLoopbackHost(const QString &rawHost) {
    QString host = rawHost.trimmed().toLower();
    if (host.startsWith(QLatin1Char('[')) && host.endsWith(QLatin1Char(']')))
        host = host.mid(1, int(host.size()) - 2);
    return host == QLatin1String("localhost") ||
           host.startsWith(QLatin1String("127.")) ||
           host == QLatin1String("::1") ||
           host == QLatin1String("0:0:0:0:0:0:0:1");
}

QString rewriteSingleNodeUrl(const QString &rawUrl,
                             const QString &host,
                             int port,
                             const QString &database,
                             DatabaseKind kind) {
    const QString trimmed = rawUrl.trimmed();
    const int schemeSep = trimmed.indexOf(QLatin1String("://"));
    if (schemeSep < 0)
        return {};
    const QString prefix = trimmed.left(schemeSep + 3);
    const int authStart = schemeSep + 3;
    int authEnd = int(trimmed.size());
    for (int i = authStart; i < int(trimmed.size()); ++i) {
        const QChar ch = trimmed.at(i);
        if (ch == QLatin1Char('/') || ch == QLatin1Char('?') || ch == QLatin1Char(';') || ch == QLatin1Char('#')) {
            authEnd = i;
            break;
        }
    }
    const QString hostFmt = host.contains(QLatin1Char(':')) && !host.startsWith(QLatin1Char('['))
        ? (QLatin1Char('[') + host + QLatin1Char(']'))
        : host;
    const QString authority = hostFmt + QLatin1Char(':') + QString::number(port);
    QString tail = trimmed.mid(authEnd);

    const int qPos = tail.indexOf(QLatin1Char('?'));
    if (qPos >= 0) {
        const int hashPos = tail.indexOf(QLatin1Char('#'), qPos);
        const QString pathPart = tail.left(qPos);
        const QString qPart = hashPos >= 0 ? tail.mid(qPos + 1, hashPos - qPos - 1) : tail.mid(qPos + 1);
        const QString fragPart = hashPos >= 0 ? tail.mid(hashPos) : QString{};
        QStringList kept;
        for (const QString &item : qPart.split(QLatin1Char('&'), Qt::SkipEmptyParts)) {
            const QString key = item.section(QLatin1Char('='), 0, 0).trimmed();
            if (isClientSideClusterExtraOptionKey(key) ||
                key.compare(QLatin1String("target_session_attrs"), Qt::CaseInsensitive) == 0 ||
                key.compare(QLatin1String("load_balance_hosts"), Qt::CaseInsensitive) == 0)
                continue;
            kept.append(item);
        }
        tail = pathPart + (kept.isEmpty() ? QString{} : (QLatin1Char('?') + kept.join(QLatin1Char('&')))) + fragPart;
    }

    const QString rebuilt = prefix + authority + tail;
    if (!database.isEmpty() && usesPostgresCompatibleSql(kind))
        return rewritePostgresJdbcUrlDatabase(rebuilt, database);
    return rebuilt;
}

QString csvEscape(const QString &value) {
    QString out = value;
    const bool quote = out.contains(QLatin1Char(',')) || out.contains(QLatin1Char('"')) ||
                       out.contains(QLatin1Char('\n')) || out.contains(QLatin1Char('\r'));
    if (quote) {
        out.replace(QLatin1Char('"'), QStringLiteral("\"\""));
        return QLatin1Char('"') + out + QLatin1Char('"');
    }
    return out;
}

QString stripSqlComments(const QString &sql) {
    QString out;
    out.reserve(int(sql.size()));
    bool inSingle = false;
    bool inDouble = false;
    const int len = int(sql.size());
    for (int i = 0; i < len; ++i) {
        const QChar ch = sql.at(i);
        const QChar next = (i + 1 < len) ? sql.at(i + 1) : QChar();
        if (!inSingle && !inDouble && ch == QLatin1Char('-') && next == QLatin1Char('-')) {
            while (i < len && sql.at(i) != QLatin1Char('\n'))
                ++i;
            out.append(QLatin1Char(' '));
            continue;
        }
        if (!inSingle && !inDouble && ch == QLatin1Char('/') && next == QLatin1Char('*')) {
            i += 2;
            while (i + 1 < len && !(sql.at(i) == QLatin1Char('*') && sql.at(i + 1) == QLatin1Char('/')))
                ++i;
            ++i;
            out.append(QLatin1Char(' '));
            continue;
        }
        if (ch == QLatin1Char('\'') && !inDouble) {
            inSingle = !inSingle;
            out.append(QLatin1Char(' '));
            continue;
        }
        if (ch == QLatin1Char('"') && !inSingle) {
            inDouble = !inDouble;
            out.append(QLatin1Char(' '));
            continue;
        }
        out.append((inSingle || inDouble) ? QLatin1Char(' ') : ch);
    }
    return out;
}

} // namespace

bool supportsClusterBroadcast(DatabaseKind kind) {
    switch (kind) {
    case DatabaseKind::OpenGauss:
    case DatabaseKind::GaussDb:
    case DatabaseKind::MogDb:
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
    case DatabaseKind::MySQL:
    case DatabaseKind::CustomMySql:
    case DatabaseKind::MariaDB:
    case DatabaseKind::PolarDbMySql:
    case DatabaseKind::PolarDbX:
    case DatabaseKind::PolarDbXStandard:
    case DatabaseKind::GreatSql:
    case DatabaseKind::GoldenDb:
    case DatabaseKind::TdSql:
    case DatabaseKind::Dameng:
    case DatabaseKind::Oracle:
    case DatabaseKind::SQLServer:
    case DatabaseKind::OceanBase:
    case DatabaseKind::OceanBaseOracle:
    case DatabaseKind::TiDB:
    case DatabaseKind::Doris:
    case DatabaseKind::StarRocks:
    case DatabaseKind::SelectDb:
    case DatabaseKind::ClickHouse:
    case DatabaseKind::CockroachDb:
    case DatabaseKind::YugabyteDb:
    case DatabaseKind::YashanDb:
    case DatabaseKind::Db2:
    case DatabaseKind::SapHana:
    case DatabaseKind::Tdengine:
    case DatabaseKind::Trino:
    case DatabaseKind::PrestoSql:
    case DatabaseKind::RisingWave:
    case DatabaseKind::Redis:
    case DatabaseKind::Valkey:
    case DatabaseKind::AliyunTair:
        return true;
    default:
        return false;
    }
}

QVector<ClusterBroadcastPreset> clusterBroadcastPresetsFor(DatabaseKind kind) {
    switch (kind) {
    case DatabaseKind::OpenGauss:
    case DatabaseKind::GaussDb:
    case DatabaseKind::MogDb:
        return {
            {trText(QStringLiteral("角色状态")),
             QStringLiteral("SELECT pg_catalog.pg_is_in_recovery() AS in_recovery, pg_catalog.current_database() AS current_db, COALESCE(current_setting('sql_compatibility'), '') AS sql_compatibility, COALESCE(pg_catalog.inet_server_addr()::text, '') AS server_addr, COALESCE(pg_catalog.inet_server_port(), 0) AS server_port;")},
            {trText(QStringLiteral("活跃连接")),
             QStringLiteral("SELECT state, COUNT(*) AS cnt FROM pg_stat_activity GROUP BY state ORDER BY cnt DESC;")},
            {trText(QStringLiteral("关键参数")),
             QStringLiteral("SELECT name, setting FROM pg_settings WHERE name IN ('max_connections','shared_buffers','work_mem','hot_standby','sql_compatibility') ORDER BY name;")},
        };
    case DatabaseKind::MySQL:
    case DatabaseKind::CustomMySql:
    case DatabaseKind::MariaDB:
    case DatabaseKind::PolarDbMySql:
    case DatabaseKind::PolarDbX:
    case DatabaseKind::PolarDbXStandard:
    case DatabaseKind::GreatSql:
    case DatabaseKind::GoldenDb:
    case DatabaseKind::TdSql:
        return {
            {trText(QStringLiteral("节点身份与只读")),
             QStringLiteral("SELECT @@hostname AS host_name, @@port AS port, @@server_id AS server_id, @@read_only AS read_only, @@super_read_only AS super_read_only, @@version AS version;")},
            {trText(QStringLiteral("活跃线程")),
             QStringLiteral("SELECT COMMAND, COUNT(*) AS cnt FROM information_schema.processlist GROUP BY COMMAND ORDER BY cnt DESC;")},
            {trText(QStringLiteral("关键参数")),
             QStringLiteral("SHOW GLOBAL VARIABLES WHERE Variable_name IN ('max_connections','innodb_buffer_pool_size','read_only','super_read_only','gtid_mode','sync_binlog');")},
        };
    case DatabaseKind::Dameng:
        return {
            {trText(QStringLiteral("实例角色与模式")),
             QStringLiteral("SELECT NAME, INSTANCE_NAME, STATUS$, MODE$, ROLE$, HOST_NAME FROM V$INSTANCE;")},
            {trText(QStringLiteral("活跃会话")),
             QStringLiteral("SELECT STATE, COUNT(*) AS CNT FROM V$SESSIONS GROUP BY STATE;")},
            {trText(QStringLiteral("归档状态")),
             QStringLiteral("SELECT ARCH_NAME, ARCH_TYPE, ARCH_DEST, ARCH_STATUS, ARCH_SEND_TIME FROM V$ARCH_STATUS;")},
        };
    case DatabaseKind::Oracle:
        return {
            {trText(QStringLiteral("实例状态")),
             QStringLiteral("SELECT INST_ID, INSTANCE_NAME, HOST_NAME, STATUS, DATABASE_STATUS FROM GV$INSTANCE ORDER BY INST_ID")},
            {trText(QStringLiteral("活跃会话")),
             QStringLiteral("SELECT STATUS, COUNT(*) AS CNT FROM V$SESSION GROUP BY STATUS")},
            {trText(QStringLiteral("关键参数")),
             QStringLiteral("SELECT NAME, VALUE FROM V$PARAMETER WHERE NAME IN ('processes','sessions','sga_target','pga_aggregate_target','open_cursors') ORDER BY NAME")},
        };
    case DatabaseKind::SQLServer:
        return {
            {trText(QStringLiteral("实例与 AG")),
             QStringLiteral("SELECT @@SERVERNAME AS server_name, SERVERPROPERTY('IsHadrEnabled') AS hadr_enabled, SERVERPROPERTY('Edition') AS edition, SERVERPROPERTY('ProductVersion') AS version;")},
            {trText(QStringLiteral("活跃会话")),
             QStringLiteral("SELECT status, COUNT(*) AS cnt FROM sys.dm_exec_sessions WHERE is_user_process = 1 GROUP BY status ORDER BY cnt DESC;")},
            {trText(QStringLiteral("数据库状态")),
             QStringLiteral("SELECT name, state_desc, recovery_model_desc FROM sys.databases ORDER BY name;")},
        };
    case DatabaseKind::OceanBase:
    case DatabaseKind::OceanBaseOracle:
        return {
            {trText(QStringLiteral("OBServer 状态")),
             QStringLiteral("SELECT ZONE, SVR_IP, SVR_PORT, STATUS, BUILD_VERSION FROM oceanbase.DBA_OB_SERVERS ORDER BY ZONE, SVR_IP;")},
            {trText(QStringLiteral("租户概览")),
             QStringLiteral("SELECT TENANT_ID, TENANT_NAME, TENANT_TYPE, STATUS FROM oceanbase.DBA_OB_TENANTS ORDER BY TENANT_ID;")},
            {trText(QStringLiteral("活跃会话")),
             QStringLiteral("SELECT STATE, COUNT(*) AS CNT FROM oceanbase.GV$OB_PROCESSLIST GROUP BY STATE;")},
        };
    case DatabaseKind::TiDB:
        return {
            {trText(QStringLiteral("集群节点")),
             QStringLiteral("SELECT TYPE, INSTANCE, STATUS_ADDRESS, VERSION FROM INFORMATION_SCHEMA.CLUSTER_INFO ORDER BY TYPE, INSTANCE;")},
            {trText(QStringLiteral("活跃连接")),
             QStringLiteral("SELECT COMMAND, COUNT(*) AS cnt FROM INFORMATION_SCHEMA.CLUSTER_PROCESSLIST GROUP BY COMMAND ORDER BY cnt DESC;")},
            {trText(QStringLiteral("关键参数")),
             QStringLiteral("SHOW GLOBAL VARIABLES WHERE Variable_name IN ('max_connections','tidb_mem_quota_query','tidb_distsql_scan_concurrency','tidb_gc_life_time');")},
        };
    case DatabaseKind::Doris:
    case DatabaseKind::StarRocks:
    case DatabaseKind::SelectDb:
        return {
            {trText(QStringLiteral("FE 节点")), QStringLiteral("SHOW FRONTENDS;")},
            {trText(QStringLiteral("BE 节点")), QStringLiteral("SHOW BACKENDS;")},
            {trText(QStringLiteral("并发变量")), QStringLiteral("SHOW VARIABLES LIKE '%parallel%';")},
        };
    case DatabaseKind::ClickHouse:
        return {
            {trText(QStringLiteral("节点信息")),
             QStringLiteral("SELECT hostName() AS host, version() AS version, uptime() AS uptime_sec;")},
            {trText(QStringLiteral("集群拓扑")),
             QStringLiteral("SELECT cluster, shard_num, replica_num, host_name, port, is_local FROM system.clusters ORDER BY cluster, shard_num, replica_num LIMIT 200;")},
            {trText(QStringLiteral("活跃查询")),
             QStringLiteral("SELECT count() AS active_queries FROM system.processes;")},
        };
    case DatabaseKind::YashanDb:
        return {
            {trText(QStringLiteral("实例状态")),
             QStringLiteral("SELECT INSTANCE_NAME, HOST_NAME, STATUS, DATABASE_ROLE FROM V$INSTANCE;")},
            {trText(QStringLiteral("活跃会话")),
             QStringLiteral("SELECT STATUS, COUNT(*) AS CNT FROM V$SESSION GROUP BY STATUS;")},
            {trText(QStringLiteral("归档状态")),
             QStringLiteral("SELECT DEST_ID, STATUS, DESTINATION FROM V$ARCHIVE_DEST_STATUS;")},
        };
    case DatabaseKind::Db2:
        return {
            {trText(QStringLiteral("HADR 状态")),
             QStringLiteral("SELECT HADR_ROLE, HADR_STATE, PRIMARY_MEMBER_HOST, STANDBY_MEMBER_HOST, HADR_LOG_GAP FROM TABLE(MON_GET_HADR(NULL))")},
            {trText(QStringLiteral("系统信息")),
             QStringLiteral("SELECT HOST_NAME, OS_NAME, TOTAL_CPUS, TOTAL_MEMORY FROM TABLE(ENV_GET_SYSTEM_RESOURCES())")},
            {trText(QStringLiteral("活跃连接")),
             QStringLiteral("SELECT SESSION_AUTH_ID, COUNT(*) AS CNT FROM TABLE(MON_GET_CONNECTION(NULL, -2)) GROUP BY SESSION_AUTH_ID")},
        };
    case DatabaseKind::SapHana:
        return {
            {trText(QStringLiteral("系统复制")),
             QStringLiteral("SELECT SITE_NAME, SECONDARY_HOST, REPLICATION_MODE, REPLICATION_STATUS FROM M_SERVICE_REPLICATION")},
            {trText(QStringLiteral("主机拓扑")),
             QStringLiteral("SELECT HOST, HOST_ACTIVE, HOST_STATUS, INDEXSERVER_ACTUAL_ROLE FROM M_LANDSCAPE_HOST_CONFIGURATION")},
            {trText(QStringLiteral("资源使用")),
             QStringLiteral("SELECT HOST, USED_PHYSICAL_MEMORY, FREE_PHYSICAL_MEMORY, TOTAL_CPU_USER_TIME FROM M_HOST_RESOURCE_UTILIZATION")},
        };
    case DatabaseKind::Tdengine:
        return {
            {trText(QStringLiteral("DNode 列表")), QStringLiteral("SHOW DNODES;")},
            {trText(QStringLiteral("MNode 列表")), QStringLiteral("SHOW MNODES;")},
            {trText(QStringLiteral("VGroup 分布")), QStringLiteral("SHOW VGROUPS;")},
        };
    case DatabaseKind::Trino:
    case DatabaseKind::PrestoSql:
        return {
            {trText(QStringLiteral("集群节点")),
             QStringLiteral("SELECT node_id, http_uri, node_version, coordinator, state FROM system.runtime.nodes")},
            {trText(QStringLiteral("活跃查询")),
             QStringLiteral("SELECT state, COUNT(*) AS cnt FROM system.runtime.queries GROUP BY state")},
            {trText(QStringLiteral("Catalog 列表")), QStringLiteral("SHOW CATALOGS")},
        };
    case DatabaseKind::RisingWave:
        return {
            {trText(QStringLiteral("Worker 节点")),
             QStringLiteral("SELECT id, host, state, type, is_streaming, is_serving FROM rw_catalog.rw_worker_nodes")},
            {trText(QStringLiteral("物化视图")),
             QStringLiteral("SELECT name, definition FROM rw_catalog.rw_materialized_views LIMIT 100")},
        };
    case DatabaseKind::Redis:
    case DatabaseKind::Valkey:
    case DatabaseKind::AliyunTair:
        return {
            {trText(QStringLiteral("服务信息")), QStringLiteral("INFO server")},
            {trText(QStringLiteral("内存统计")), QStringLiteral("INFO memory")},
            {trText(QStringLiteral("键数量")), QStringLiteral("DBSIZE")},
            {trText(QStringLiteral("集群节点")), QStringLiteral("CLUSTER NODES")},
        };
    default:
        return {
            {trText(QStringLiteral("角色状态")),
             QStringLiteral("SELECT pg_catalog.pg_is_in_recovery() AS in_recovery, pg_catalog.current_database() AS current_db, COALESCE(pg_catalog.inet_server_addr()::text, '') AS server_addr, COALESCE(pg_catalog.inet_server_port(), 0) AS server_port;")},
            {trText(QStringLiteral("活跃连接")),
             QStringLiteral("SELECT state, COUNT(*) AS cnt FROM pg_stat_activity GROUP BY state ORDER BY cnt DESC;")},
            {trText(QStringLiteral("关键参数")),
             QStringLiteral("SELECT name, setting FROM pg_settings WHERE name IN ('max_connections','shared_buffers','work_mem','hot_standby','wal_level') ORDER BY name;")},
        };
    }
}

bool isPotentiallyDestructiveBroadcastSql(const QString &sql) {
    const QString cleaned = stripSqlComments(sql).trimmed();
    if (cleaned.isEmpty())
        return false;
    static const QRegularExpression destructiveRe(
        QStringLiteral(
            "(?:^|;)\\s*(?:INSERT|UPDATE|DELETE|MERGE|REPLACE|DROP|ALTER|TRUNCATE|CREATE|RENAME|"
            "GRANT|REVOKE|KILL|SHUTDOWN|RESTART|VACUUM\\s+FULL|REINDEX|OPTIMIZE\\s+TABLE|"
            "SET\\s+(?:GLOBAL|SYSTEM|PERSIST)|FLUSHDB|FLUSHALL|DEL\\s|UNLINK\\s|"
            "CONFIG\\s+SET|CLUSTER\\s+(?:FAILOVER|RESET))\\b"),
        QRegularExpression::CaseInsensitiveOption);
    return destructiveRe.match(cleaned).hasMatch();
}

QVector<ClusterSqlTarget> resolveGenericClusterTargets(
    const ConnectionProfile &profile,
    const QVector<ClusterMemberEndpoint> &discovered) {
    QVector<ClusterSqlTarget> targets;
    QSet<QString> seen;
    const int defaultPort = profile.port > 0 ? profile.port : defaultClusterPortFor(profile.driver);
    const QString baseDb = profile.database.isEmpty()
        ? (!profile.jdbcConnectionUrl.trimmed().isEmpty()
               ? parseJdbcConnectionUrl(profile.jdbcConnectionUrl, profile.driver).database
               : QString{})
        : profile.database;

    const auto addEndpoint = [&](const QString &rawHost, int portHint, const QString &role, const QString &labelHint) {
        const int fallback = portHint > 0 ? portHint : defaultPort;
        const auto parsed = parseClusterEndpoints(rawHost, fallback);
        if (parsed.isEmpty())
            return;
        const auto &ep = parsed.first();
        const int epPort = ep.port > 0 ? ep.port : fallback;
        const QString key = ep.host.toLower() + QLatin1Char(':') + QString::number(epPort);
        if (seen.contains(key))
            return;
        seen.insert(key);
        ClusterSqlTarget t;
        t.host = ep.host;
        t.port = epPort;
        t.role = role;
        t.label = !labelHint.isEmpty() ? labelHint : key;
        t.profile = profile;
        t.profile.host = ep.host;
        t.profile.port = epPort;
        t.profile.database = baseDb;
        t.profile.advanced.extraOptions = stripClientSideClusterOptions(profile.advanced.extraOptions);
        if (!profile.jdbcConnectionUrl.trimmed().isEmpty()) {
            const QString singleUrl = rewriteSingleNodeUrl(
                profile.jdbcConnectionUrl, ep.host, epPort, baseDb, profile.driver);
            if (!singleUrl.isEmpty())
                t.profile.jdbcConnectionUrl = singleUrl;
        }
        targets.push_back(std::move(t));
    };

    bool parsedUrlHosts = false;
    if (!profile.jdbcConnectionUrl.trimmed().isEmpty()) {
        const QString raw = profile.jdbcConnectionUrl.trimmed();
        const int schemeSep = raw.indexOf(QLatin1String("://"));
        if (schemeSep >= 0) {
            const int authStart = schemeSep + 3;
            int authEnd = int(raw.size());
            for (int i = authStart; i < int(raw.size()); ++i) {
                const QChar ch = raw.at(i);
                if (ch == QLatin1Char('/') || ch == QLatin1Char('?') || ch == QLatin1Char(';') || ch == QLatin1Char('#')) {
                    authEnd = i;
                    break;
                }
            }
            const QString authority = raw.mid(authStart, authEnd - authStart);
            const int before = int(targets.size());
            for (const QString &part : authority.split(QLatin1Char(','), Qt::SkipEmptyParts))
                addEndpoint(part, defaultPort, {}, {});
            parsedUrlHosts = int(targets.size()) > before;
        }
    }
    if (!parsedUrlHosts && !profile.host.trimmed().isEmpty()) {
        for (const auto &ep : parseClusterEndpoints(profile.host, defaultPort))
            addEndpoint(ep.host, ep.port > 0 ? ep.port : defaultPort, {}, {});
    }
    const bool allConfiguredLoopback = !targets.isEmpty() &&
        std::all_of(targets.cbegin(), targets.cend(),
                    [](const ClusterSqlTarget &t) { return isLoopbackHost(t.host); });
    for (const auto &m : discovered) {
        if (m.host.trimmed().isEmpty())
            continue;
        const int fallback = m.port > 0 ? m.port : defaultPort;
        const auto parsed = parseClusterEndpoints(m.host, fallback);
        if (parsed.isEmpty())
            continue;
        if (allConfiguredLoopback && !isLoopbackHost(parsed.first().host))
            continue;
        addEndpoint(m.host, fallback, m.role, m.nodeName);
    }
    return targets;
}

ClusterSqlBroadcastResult executeClusterSqlBroadcast(
    const QVector<ClusterSqlTarget> &targets,
    const QString &sql,
    const Cancellation &cancel,
    int maxConcurrency,
    QueryLimits perNodeLimits) {
    ClusterSqlBroadcastResult result;
    result.sql = sql.trimmed();
    if (targets.isEmpty() || result.sql.isEmpty())
        return result;

    QElapsedTimer totalTimer;
    totalTimer.start();

    const int n = int(targets.size());
    result.outcomes.resize(n);
    std::atomic<int> nextIndex{0};
    const int workers = qBound(1, qMin(maxConcurrency, n), 8);

    std::vector<std::thread> pool;
    pool.reserve(std::size_t(workers));
    for (int w = 0; w < workers; ++w) {
        pool.emplace_back([&]() {
            while (true) {
                if (cancel && cancel->load())
                    break;
                const int idx = nextIndex.fetch_add(1);
                if (idx >= n)
                    break;
                const auto &target = targets.at(idx);
                ClusterSqlNodeOutcome out;
                out.targetLabel = target.label.isEmpty()
                    ? (target.host + QLatin1Char(':') + QString::number(target.port))
                    : target.label;
                out.endpoint = target.host + QLatin1Char(':') + QString::number(target.port);
                out.role = target.role;

                QElapsedTimer nodeTimer;
                nodeTimer.start();
                try {
                    auto scoped = target.profile;
                    scoped.advanced.initialSql.clear();
                    auto db = connectDatabase(scoped);
                    const auto qres = db->execute(result.sql, perNodeLimits, cancel);
                    out.durationMs = nodeTimer.elapsed();
                    out.truncated = qres.truncated || qres.cellTruncated;
                    out.affectedRows = qres.affectedRows;
                    if (qres.cancelled || (cancel && cancel->load())) {
                        out.error = trText(QStringLiteral("操作已停止"));
                    } else if (!qres.error.isEmpty()) {
                        out.error = qres.error;
                    } else {
                        out.succeeded = true;
                        out.columns = qres.columns;
                        out.rows = qres.rows;
                    }
                } catch (const std::exception &ex) {
                    out.durationMs = nodeTimer.elapsed();
                    out.error = QString::fromUtf8(ex.what());
                }
                result.outcomes[idx] = std::move(out);
            }
        });
    }
    for (auto &t : pool)
        t.join();

    result.cancelled = cancel && cancel->load();
    result.totalDurationMs = totalTimer.elapsed();
    for (const auto &o : result.outcomes) {
        if (o.targetLabel.isEmpty() && o.endpoint.isEmpty())
            continue;
        if (o.succeeded)
            ++result.succeededCount;
        else
            ++result.failedCount;
    }
    return result;
}

QString formatClusterBroadcastCsv(const ClusterSqlBroadcastResult &result) {
    QStringList cols{QStringLiteral("_node"), QStringLiteral("_endpoint"), QStringLiteral("_role"),
                     QStringLiteral("_status"), QStringLiteral("_duration_ms"), QStringLiteral("_error")};
    QSet<QString> seenCols;
    for (const auto &o : result.outcomes) {
        for (const QString &c : o.columns) {
            if (!seenCols.contains(c)) {
                seenCols.insert(c);
                cols.append(c);
            }
        }
    }
    QStringList lines;
    lines.append(cols.join(QLatin1Char(',')));
    for (const auto &o : result.outcomes) {
        if (o.targetLabel.isEmpty() && o.endpoint.isEmpty())
            continue;
        const QString status = o.succeeded ? QStringLiteral("OK") : QStringLiteral("ERROR");
        if (o.rows.isEmpty()) {
            QStringList cells{csvEscape(o.targetLabel), csvEscape(o.endpoint), csvEscape(o.role),
                              status, QString::number(o.durationMs), csvEscape(o.error)};
            for (int i = 6; i < int(cols.size()); ++i)
                cells.append(QString{});
            lines.append(cells.join(QLatin1Char(',')));
        } else {
            for (const auto &row : o.rows) {
                QHash<QString, QString> rowMap;
                for (int c = 0; c < int(o.columns.size()) && c < int(row.size()); ++c)
                    rowMap.insert(o.columns.at(c), row.at(c).isNull() ? QString{} : row.at(c).toString());
                QStringList cells{csvEscape(o.targetLabel), csvEscape(o.endpoint), csvEscape(o.role),
                                  status, QString::number(o.durationMs), csvEscape(o.error)};
                for (int i = 6; i < int(cols.size()); ++i)
                    cells.append(csvEscape(rowMap.value(cols.at(i))));
                lines.append(cells.join(QLatin1Char(',')));
            }
        }
    }
    return lines.join(QLatin1Char('\n'));
}

QString formatClusterBroadcastJson(const ClusterSqlBroadcastResult &result) {
    QJsonObject root;
    root.insert(QStringLiteral("sql"), result.sql);
    root.insert(QStringLiteral("succeededCount"), result.succeededCount);
    root.insert(QStringLiteral("failedCount"), result.failedCount);
    root.insert(QStringLiteral("cancelled"), result.cancelled);
    root.insert(QStringLiteral("totalDurationMs"), result.totalDurationMs);
    QJsonArray arr;
    for (const auto &o : result.outcomes) {
        if (o.targetLabel.isEmpty() && o.endpoint.isEmpty())
            continue;
        QJsonObject obj;
        obj.insert(QStringLiteral("node"), o.targetLabel);
        obj.insert(QStringLiteral("endpoint"), o.endpoint);
        obj.insert(QStringLiteral("role"), o.role);
        obj.insert(QStringLiteral("succeeded"), o.succeeded);
        obj.insert(QStringLiteral("durationMs"), o.durationMs);
        obj.insert(QStringLiteral("affectedRows"), o.affectedRows);
        obj.insert(QStringLiteral("truncated"), o.truncated);
        obj.insert(QStringLiteral("error"), o.error);
        QJsonArray colArr;
        for (const QString &c : o.columns)
            colArr.append(c);
        obj.insert(QStringLiteral("columns"), colArr);
        QJsonArray rowArr;
        for (const auto &row : o.rows) {
            QJsonArray r;
            for (const auto &val : row)
                r.append(val.isNull() ? QJsonValue() : QJsonValue::fromVariant(val));
            rowArr.append(r);
        }
        obj.insert(QStringLiteral("rows"), rowArr);
        arr.append(obj);
    }
    root.insert(QStringLiteral("outcomes"), arr);
    return QString::fromUtf8(QJsonDocument(root).toJson(QJsonDocument::Indented));
}

} // namespace quesail
