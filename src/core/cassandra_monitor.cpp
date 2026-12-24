// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "cassandra_monitor.hpp"

#include "quesail/i18n.hpp"

#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>
#include <algorithm>

namespace quesail {
namespace {

QueryLimits monitorLimits(int maxRows = 500) {
    QueryLimits limits;
    limits.maxRows = maxRows;
    limits.maxBytes = 4 * 1024 * 1024;
    limits.maxCellBytes = 16 * 1024;
    return limits;
}

bool isMissingVirtualTableError(const QString &error) {
    const QString lower = error.toLower();
    return lower.contains(QStringLiteral("unconfigured table")) ||
           lower.contains(QStringLiteral("does not exist")) ||
           lower.contains(QStringLiteral("unknown table")) ||
           lower.contains(QStringLiteral("keyspace system_views does not exist"));
}

QHash<QString, QString> readSingleJsonRow(Database &db, const QString &sql,
                                          const Cancellation &cancel,
                                          bool *cancelled, QString *errorOut = nullptr) {
    QHash<QString, QString> out;
    const auto res = db.execute(sql, monitorLimits(2), cancel);
    if (res.cancelled || (cancel && cancel->load())) {
        if (cancelled) *cancelled = true;
        return out;
    }
    if (!res.error.isEmpty()) {
        if (errorOut) *errorOut = res.error;
        return out;
    }
    if (res.rows.isEmpty())
        return out;
    const QJsonObject obj = QJsonDocument::fromJson(res.rows.front().value(0).toString().toUtf8()).object();
    for (auto it = obj.constBegin(); it != obj.constEnd(); ++it)
        out.insert(it.key(), it.value().toVariant().toString());
    return out;
}

QVector<QHash<QString, QString>> readJsonRows(Database &db, const QString &sql,
                                              int maxRows, const Cancellation &cancel,
                                              bool *cancelled, QString *errorOut = nullptr) {
    QVector<QHash<QString, QString>> out;
    const auto res = db.execute(sql, monitorLimits(maxRows), cancel);
    if (res.cancelled || (cancel && cancel->load())) {
        if (cancelled) *cancelled = true;
        return out;
    }
    if (!res.error.isEmpty()) {
        if (errorOut) *errorOut = res.error;
        return out;
    }
    for (const auto &row : res.rows) {
        const QJsonObject obj = QJsonDocument::fromJson(row.value(0).toString().toUtf8()).object();
        QHash<QString, QString> map;
        for (auto it = obj.constBegin(); it != obj.constEnd(); ++it)
            map.insert(it.key(), it.value().toVariant().toString());
        out.append(std::move(map));
    }
    return out;
}

QVector<QHash<QString, QString>> readCassandraPeers(Database &db, const Cancellation &cancel,
                                                    bool *cancelled, QStringList &warnings) {
    QString err;
    auto peers = readJsonRows(
        db,
        QStringLiteral("SELECT JSON peer,data_center,rack,release_version,schema_version,native_address FROM system.peers_v2"),
        200, cancel, cancelled, &err);
    if (*cancelled)
        return {};
    if (!err.isEmpty()) {
        err.clear();
        peers = readJsonRows(
            db,
            QStringLiteral("SELECT JSON peer,data_center,rack,release_version,schema_version,rpc_address FROM system.peers"),
            200, cancel, cancelled, &err);
        if (!err.isEmpty() && !*cancelled)
            warnings << quesail::trText(QStringLiteral("读取节点列表失败: %1")).arg(err);
    }
    return peers;
}

QString formatSchemaConsistency(const QHash<QString, QString> &localInfo,
                                const QVector<QHash<QString, QString>> &peers,
                                QStringList *warnings = nullptr) {
    QSet<QString> versions;
    const QString localVer = localInfo.value(QStringLiteral("schema_version"));
    if (!localVer.isEmpty())
        versions.insert(localVer);
    for (const auto &peer : peers) {
        const QString v = peer.value(QStringLiteral("schema_version"));
        if (!v.isEmpty())
            versions.insert(v);
    }
    if (versions.size() > 1) {
        if (warnings) {
            *warnings << quesail::trText(QStringLiteral("检测到集群存在 %1 个不同的 Schema 版本，节点间可能正在同步或存在分歧。"))
                             .arg(int(versions.size()));
        }
        return quesail::trText(QStringLiteral("不一致 (%1)")).arg(int(versions.size()));
    }
    return versions.isEmpty() ? QStringLiteral("未知") : QStringLiteral("一致");
}

} // namespace

void collectCassandraMonitorSnapshot(Database &db, const ConnectionProfile &,
                                     const Cancellation &cancel, DbMonitorSnapshot &snapshot) {
    QString err;
    const auto local = readSingleJsonRow(
        db,
        QStringLiteral("SELECT JSON cluster_name,data_center,rack,release_version,schema_version,rpc_address,listen_address FROM system.local"),
        cancel, &snapshot.cancelled, &err);
    if (snapshot.cancelled)
        return;
    if (!err.isEmpty())
        snapshot.warnings << quesail::trText(QStringLiteral("读取 system.local 失败: %1")).arg(err);

    const auto peers = readCassandraPeers(db, cancel, &snapshot.cancelled, snapshot.warnings);
    if (snapshot.cancelled)
        return;
    formatSchemaConsistency(local, peers, &snapshot.warnings);

    // 1. system_views.clients (Cassandra 4.0+/5.0+)
    err.clear();
    const auto clients = readJsonRows(
        db,
        QStringLiteral("SELECT JSON address,port,username,driver_name,driver_version,connection_stage,request_count,ssl_enabled FROM system_views.clients"),
        500, cancel, &snapshot.cancelled, &err);
    if (snapshot.cancelled)
        return;
    if (!err.isEmpty()) {
        if (!isMissingVirtualTableError(err))
            snapshot.warnings << quesail::trText(QStringLiteral("读取 system_views.clients 失败: %1")).arg(err);
        else
            snapshot.warnings << QStringLiteral("当前节点未暴露 system_views.clients 虚拟表（需 Cassandra 4.0+），已降级展示节点信息。");
    } else {
        for (const auto &c : clients) {
            DbSessionInfo row;
            const QString addr = c.value(QStringLiteral("address"));
            const QString port = c.value(QStringLiteral("port"));
            row.sessionId = port.isEmpty() ? addr : QStringLiteral("%1:%2").arg(addr, port);
            row.user = c.value(QStringLiteral("username"));
            row.host = row.sessionId;
            const QString drv = c.value(QStringLiteral("driver_name"));
            const QString drvVer = c.value(QStringLiteral("driver_version"));
            row.command = drvVer.isEmpty() ? drv : QStringLiteral("%1 %2").arg(drv, drvVer);
            row.state = c.value(QStringLiteral("connection_stage"));
            if (row.state.isEmpty())
                row.state = QStringLiteral("READY");
            row.sqlText = quesail::trText(QStringLiteral("请求数: %1 · TLS: %2"))
                              .arg(c.value(QStringLiteral("request_count"), QStringLiteral("0")),
                                   c.value(QStringLiteral("ssl_enabled")));
            snapshot.sessions.append(std::move(row));
        }
        snapshot.metrics.activeConnections = int(clients.size());
    }

    // 2. system_views.sstable_tasks (active compaction / repair / streaming)
    err.clear();
    const auto tasks = readJsonRows(
        db,
        QStringLiteral("SELECT JSON keyspace_name,table_name,kind,progress,total,task_id,unit FROM system_views.sstable_tasks"),
        200, cancel, &snapshot.cancelled, &err);
    if (snapshot.cancelled)
        return;
    if (err.isEmpty() && !tasks.isEmpty()) {
        snapshot.metrics.activeQueries = int(tasks.size());
        snapshot.warnings << quesail::trText(QStringLiteral("当前有 %1 个活跃 SSTable / 压缩任务。")).arg(int(tasks.size()));
        for (const auto &t : tasks) {
            DbSessionInfo row;
            row.sessionId = t.value(QStringLiteral("task_id"));
            row.user = QStringLiteral("system");
            row.database = t.value(QStringLiteral("keyspace_name"));
            row.command = t.value(QStringLiteral("kind"));
            row.state = QStringLiteral("RUNNING");
            row.sqlText = QStringLiteral("%1.%2 (%3/%4 %5)")
                              .arg(t.value(QStringLiteral("keyspace_name")),
                                   t.value(QStringLiteral("table_name")),
                                   t.value(QStringLiteral("progress")),
                                   t.value(QStringLiteral("total")),
                                   t.value(QStringLiteral("unit")));
            snapshot.sessions.append(std::move(row));
        }
    }

    // 3. Best-effort tombstone / read latency virtual tables
    err.clear();
    const auto tombstones = readJsonRows(
        db,
        QStringLiteral("SELECT JSON count,p99th,max FROM system_views.tombstones_per_read"),
        10, cancel, &snapshot.cancelled, &err);
    if (!snapshot.cancelled && err.isEmpty() && !tombstones.isEmpty()) {
        const auto &t = tombstones.front();
        DbSlowQueryEntry entry;
        entry.sqlDigest = QStringLiteral("tombstones_per_read (virtual table)");
        entry.execCount = t.value(QStringLiteral("count")).toLongLong();
        entry.maxTimeMs = t.value(QStringLiteral("max")).toDouble();
        entry.rowsExamined = t.value(QStringLiteral("p99th")).toLongLong();
        snapshot.slowQueries.append(std::move(entry));
    }

    if (snapshot.metrics.activeConnections == 0 && !snapshot.sessions.isEmpty())
        snapshot.metrics.activeConnections = int(snapshot.sessions.size());
    if (snapshot.sessions.isEmpty() && !local.isEmpty()) {
        DbSessionInfo nodeRow;
        nodeRow.sessionId = local.value(QStringLiteral("rpc_address"), local.value(QStringLiteral("listen_address"), QStringLiteral("local")));
        nodeRow.user = local.value(QStringLiteral("cluster_name"));
        nodeRow.host = QStringLiteral("%1/%2").arg(local.value(QStringLiteral("data_center")), local.value(QStringLiteral("rack")));
        nodeRow.command = QStringLiteral("Cassandra %1").arg(local.value(QStringLiteral("release_version")));
        nodeRow.state = QStringLiteral("UP");
        snapshot.sessions.append(std::move(nodeRow));
    }
}

ServerDashboardSnapshot buildCassandraDashboardSnapshot(
    const QHash<QString, QString> &localInfo,
    const QVector<QHash<QString, QString>> &peers,
    const QHash<QString, double> &metrics,
    const QHash<QString, QString> &settings,
    const ServerDashboardCounters &,
    qint64 nowUtcMs,
    const QString &version,
    double latencyMs) {
    ServerDashboardSnapshot snap;
    snap.serverVersion = version.isEmpty() ? localInfo.value(QStringLiteral("release_version")) : version;
    snap.capturedAtUtcMs = nowUtcMs;
    snap.probeLatencyMs = latencyMs;
    snap.statusSectionTitle = QStringLiteral("集群节点与系统参数");

    const int nodeCount = (localInfo.isEmpty() ? 0 : 1) + int(peers.size());
    const double clientCount = metrics.value(QStringLiteral("clients"), 0.0);
    const double activeTasks = metrics.value(QStringLiteral("sstable_tasks"), 0.0);
    const double pendingPool = metrics.value(QStringLiteral("pool_pending"), 0.0);
    const double blockedPool = metrics.value(QStringLiteral("pool_blocked"), 0.0);
    const double activePool = metrics.value(QStringLiteral("pool_active"), 0.0);
    const double readP99Ms = metrics.value(QStringLiteral("read_p99_ms"), -1.0);
    const QString schemaStatus = formatSchemaConsistency(localInfo, peers, &snap.warnings);

    snap.kpiCards = {
        {QStringLiteral("nodes"), QStringLiteral("集群节点"), QString::number(nodeCount),
         localInfo.value(QStringLiteral("data_center")), DashboardKpiIcon::Storage},
        {QStringLiteral("clients"), QStringLiteral("客户端连接"), QString::number(qint64(clientCount)),
         QStringLiteral("system_views.clients"), DashboardKpiIcon::Connections},
        {QStringLiteral("tasks"), QStringLiteral("活跃 SSTable 任务"), QString::number(qint64(activeTasks)),
         QStringLiteral("compaction / streaming"), DashboardKpiIcon::Threads},
        {QStringLiteral("latency"), readP99Ms >= 0.0 ? QStringLiteral("协调读 P99") : QStringLiteral("探测延迟"),
         readP99Ms >= 0.0 ? QStringLiteral("%1 ms").arg(readP99Ms, 0, 'f', 2)
                          : QStringLiteral("%1 ms").arg(latencyMs, 0, 'f', 1),
         QStringLiteral("Zero-JMX"), DashboardKpiIcon::Latency},
        {QStringLiteral("pending"), QStringLiteral("线程池待处理"), QString::number(qint64(pendingPool)),
         quesail::trText(QStringLiteral("阻塞: %1")).arg(qint64(blockedPool)), DashboardKpiIcon::Qps},
        {QStringLiteral("schema"), QStringLiteral("Schema 一致性"), schemaStatus,
         localInfo.value(QStringLiteral("schema_version")).left(13), DashboardKpiIcon::Lock},
    };

    snap.charts.append(DashboardChartSpec{
        QStringLiteral("activity"), QStringLiteral("客户端与 SSTable 活动"), DashboardUnit::Number,
        {
            {QStringLiteral("clients"), QStringLiteral("客户端连接"), clientCount, 0},
            {QStringLiteral("tasks"), QStringLiteral("活跃任务"), activeTasks, 1},
        },
    });
    snap.charts.append(DashboardChartSpec{
        QStringLiteral("thread_pools"), QStringLiteral("线程池状态"), DashboardUnit::Number,
        {
            {QStringLiteral("active"), QStringLiteral("运行中"), activePool, 0},
            {QStringLiteral("pending"), QStringLiteral("待处理"), pendingPool, 1},
            {QStringLiteral("blocked"), QStringLiteral("阻塞"), blockedPool, 2},
        },
    });

    const auto addVar = [&](const QString &k, const QString &v) {
        if (!v.isEmpty())
            snap.statusVariables.append({k, v});
    };
    addVar(QStringLiteral("cluster_name"), localInfo.value(QStringLiteral("cluster_name")));
    addVar(QStringLiteral("data_center"), localInfo.value(QStringLiteral("data_center")));
    addVar(QStringLiteral("rack"), localInfo.value(QStringLiteral("rack")));
    addVar(QStringLiteral("release_version"), localInfo.value(QStringLiteral("release_version")));
    addVar(QStringLiteral("schema_version"), localInfo.value(QStringLiteral("schema_version")));
    addVar(QStringLiteral("rpc_address"), localInfo.value(QStringLiteral("rpc_address")));
    for (int i = 0; i < peers.size(); ++i) {
        const auto &p = peers[i];
        const QString addr = p.value(QStringLiteral("native_address"), p.value(QStringLiteral("rpc_address"), p.value(QStringLiteral("peer"))));
        addVar(QStringLiteral("peer.%1").arg(i + 1),
               QStringLiteral("%1 (%2/%3 · v%4)").arg(addr, p.value(QStringLiteral("data_center")),
                                                       p.value(QStringLiteral("rack")), p.value(QStringLiteral("release_version"))));
    }
    QStringList settingKeys = settings.keys();
    settingKeys.sort();
    for (const QString &key : settingKeys)
        snap.statusVariables.append({key, settings.value(key)});
    return snap;
}

ServerDashboardSnapshot collectCassandraDashboardSnapshot(
    Database &db, const ConnectionProfile &,
    const ServerDashboardCounters &previousCounters,
    qint64 nowUtcMs, const QString &version, double latencyMs,
    const Cancellation &cancel) {
    bool cancelled = false;
    QStringList warnings;
    QString err;

    const auto local = readSingleJsonRow(
        db,
        QStringLiteral("SELECT JSON cluster_name,data_center,rack,release_version,schema_version,rpc_address,listen_address FROM system.local"),
        cancel, &cancelled, &err);
    if (cancelled) {
        ServerDashboardSnapshot s;
        s.cancelled = true;
        return s;
    }
    if (!err.isEmpty())
        warnings << err;

    const auto peers = readCassandraPeers(db, cancel, &cancelled, warnings);
    if (cancelled) {
        ServerDashboardSnapshot s;
        s.cancelled = true;
        return s;
    }

    QHash<QString, double> metrics;
    err.clear();
    const auto clients = readJsonRows(db, QStringLiteral("SELECT JSON address FROM system_views.clients"), 500, cancel, &cancelled, &err);
    if (!cancelled && err.isEmpty())
        metrics.insert(QStringLiteral("clients"), double(clients.size()));
    else if (!err.isEmpty() && isMissingVirtualTableError(err))
        warnings << QStringLiteral("当前节点未暴露 system_views 虚拟表，已显示基础集群信息。");

    err.clear();
    const auto tasks = readJsonRows(db, QStringLiteral("SELECT JSON kind FROM system_views.sstable_tasks"), 200, cancel, &cancelled, &err);
    if (!cancelled && err.isEmpty())
        metrics.insert(QStringLiteral("sstable_tasks"), double(tasks.size()));

    err.clear();
    const auto pools = readJsonRows(
        db,
        QStringLiteral("SELECT JSON active_tasks,pending_tasks,blocked_tasks FROM system_views.thread_pools"),
        200, cancel, &cancelled, &err);
    if (!cancelled && err.isEmpty()) {
        double active = 0.0, pending = 0.0, blocked = 0.0;
        for (const auto &p : pools) {
            active += p.value(QStringLiteral("active_tasks")).toDouble();
            pending += p.value(QStringLiteral("pending_tasks")).toDouble();
            blocked += p.value(QStringLiteral("blocked_tasks")).toDouble();
        }
        metrics.insert(QStringLiteral("pool_active"), active);
        metrics.insert(QStringLiteral("pool_pending"), pending);
        metrics.insert(QStringLiteral("pool_blocked"), blocked);
    }

    err.clear();
    const auto readLatency = readJsonRows(
        db,
        QStringLiteral("SELECT JSON p99th_ms FROM system_views.coordinator_read_latency"),
        5, cancel, &cancelled, &err);
    if (!cancelled && err.isEmpty() && !readLatency.isEmpty())
        metrics.insert(QStringLiteral("read_p99_ms"), readLatency.front().value(QStringLiteral("p99th_ms")).toDouble());

    QHash<QString, QString> settings;
    err.clear();
    const auto settingRows = readJsonRows(
        db,
        QStringLiteral("SELECT JSON name,value FROM system_views.settings"),
        500, cancel, &cancelled, &err);
    if (!cancelled && err.isEmpty()) {
        for (const auto &row : settingRows) {
            const QString k = row.value(QStringLiteral("name"));
            if (!k.isEmpty())
                settings.insert(k, row.value(QStringLiteral("value")));
        }
    }

    auto snap = buildCassandraDashboardSnapshot(local, peers, metrics, settings,
                                                previousCounters, nowUtcMs, version, latencyMs);
    snap.warnings.append(warnings);
    return snap;
}

} // namespace quesail
