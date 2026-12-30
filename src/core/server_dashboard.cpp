// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "cassandra_monitor.hpp"
#include "quesail/server_dashboard.hpp"
#include "server_dashboard_firebird.hpp"
#include "quesail/db_monitor.hpp"
#include "quesail/i18n.hpp"

#include <QDateTime>
#include <QElapsedTimer>
#include <algorithm>
#include <cmath>
#include <exception>
#include <initializer_list>

namespace quesail {
namespace {

using K = DatabaseKind;

constexpr int kMaxStatusRows = 2000;
constexpr qint64 kMaxStatusBytes = 8 * 1024 * 1024;
constexpr int kMaxStatusCellBytes = 4096;

QueryLimits dashboardLimits() {
    QueryLimits limits;
    limits.maxRows = kMaxStatusRows;
    limits.maxBytes = kMaxStatusBytes;
    limits.maxCellBytes = kMaxStatusCellBytes;
    return limits;
}

double deltaRate(const ServerDashboardCounters &prev,
                 const QString &key,
                 double currentValue,
                 double dtSec,
                 bool hasPrev) {
    if (!hasPrev || dtSec <= 0.05)
        return 0.0;
    const auto it = prev.values.constFind(key);
    if (it == prev.values.constEnd())
        return 0.0;
    return computeSafeNonNegativeCounterDelta(it.value(), currentValue) / dtSec;
}

double parseDouble(const QHash<QString, QString> &map, const QString &key, double fallback = 0.0) {
    const auto it = map.constFind(key);
    if (it == map.constEnd())
        return fallback;
    bool ok = false;
    const double val = it.value().toDouble(&ok);
    return ok && std::isfinite(val) ? val : fallback;
}

QString fmtCount(double value) {
    if (!std::isfinite(value))
        return QStringLiteral("0");
    if (std::abs(value) < 10.0 && std::abs(value - std::round(value)) > 0.05)
        return QString::number(value, 'f', 1);
    return QString::number(qRound64(value));
}

QString fmtPercent(double ratio) {
    if (ratio < 0.0 || !std::isfinite(ratio))
        return QStringLiteral("--");
    return QString::number(qBound(0.0, ratio, 100.0), 'f', 2) + QLatin1Char('%');
}

QVector<DashboardStatusVariable> sortedVariables(const QHash<QString, QString> &map) {
    QVector<DashboardStatusVariable> out;
    out.reserve(qMin(map.size(), kMaxStatusRows));
    for (auto it = map.cbegin(); it != map.cend(); ++it)
        out.push_back({it.key(), it.value()});
    std::sort(out.begin(), out.end(), [](const auto &a, const auto &b) {
        return a.name.compare(b.name, Qt::CaseInsensitive) < 0;
    });
    if (out.size() > kMaxStatusRows)
        out.resize(kMaxStatusRows);
    return out;
}

QHash<QString, QString> readKeyValueRows(Database &db,
                                         const QString &sql,
                                         const Cancellation &cancel,
                                         QStringList &warnings,
                                         const QString &section,
                                         bool *cancelledOut) {
    QHash<QString, QString> map;
    if (cancel && cancel->load()) {
        if (cancelledOut)
            *cancelledOut = true;
        return map;
    }
    try {
        const auto res = db.execute(sql, dashboardLimits(), cancel);
        if (res.cancelled) {
            if (cancelledOut)
                *cancelledOut = true;
            return map;
        }
        if (!res.error.isEmpty()) {
            warnings.push_back(quesail::trText(QStringLiteral("%1 读取受限：%2")).arg(section, res.error));
            return map;
        }
        for (const auto &row : res.rows) {
            if (row.size() < 2)
                continue;
            const QString key = row[0].toString().trimmed();
            if (!key.isEmpty())
                map.insert(key, row[1].toString());
        }
    } catch (const std::exception &err) {
        warnings.push_back(quesail::trText(QStringLiteral("%1 读取失败：%2"))
                               .arg(section, QString::fromUtf8(err.what())));
    }
    return map;
}

QHash<QString, QString> readLowerKeyValueRows(Database &db,
                                              const QString &sql,
                                              const Cancellation &cancel,
                                              QStringList &warnings,
                                              const QString &section,
                                              bool *cancelledOut) {
    const auto raw = readKeyValueRows(db, sql, cancel, warnings, section, cancelledOut);
    QHash<QString, QString> lower;
    lower.reserve(raw.size());
    for (auto it = raw.cbegin(); it != raw.cend(); ++it)
        lower.insert(it.key(), it.value());
    return lower;
}

QString lookupCaseInsensitive(const QHash<QString, QString> &map, const QString &key) {
    const auto exact = map.constFind(key);
    if (exact != map.constEnd())
        return exact.value();
    for (auto it = map.cbegin(); it != map.cend(); ++it) {
        if (it.key().compare(key, Qt::CaseInsensitive) == 0)
            return it.value();
    }
    return {};
}

double lookupDoubleCI(const QHash<QString, QString> &map, const QString &key, double fallback = 0.0) {
    const QString raw = lookupCaseInsensitive(map, key);
    if (raw.isEmpty())
        return fallback;
    bool ok = false;
    const double val = raw.toDouble(&ok);
    return ok && std::isfinite(val) ? val : fallback;
}

bool isMySqlDashboardDialect(K kind) {
    return isMySqlFamily(kind) || isAnalyticalMySql(kind) ||
           kind == K::GBase8a || kind == K::SingleStore;
}

bool isPostgresDashboardDialect(K kind) {
    return usesPostgresCompatibleSql(kind) || isDistributedPostgres(kind) ||
           isStreamingSql(kind) || kind == K::Redshift || kind == K::Hologres ||
           kind == K::SpannerPostgres || kind == K::KwDb || kind == K::CustomPostgres;
}

bool isOracleDashboardDialect(K kind) {
    return usesOracleSql(kind) || kind == K::Dameng || kind == K::YashanDb ||
           kind == K::Oscar || kind == K::SunDb || kind == K::XuguDb;
}

double querySingleScalar(Database &db, const QString &sql, const Cancellation &cancel) {
    try {
        const auto res = db.execute(sql, dashboardLimits(), cancel);
        if (!res.error.isEmpty() || res.cancelled || res.rows.isEmpty() || res.rows[0].isEmpty())
            return -1.0;
        bool ok = false;
        const double v = res.rows[0][0].toDouble(&ok);
        return ok && std::isfinite(v) ? v : -1.0;
    } catch (...) {
        return -1.0;
    }
}

QString querySingleString(Database &db, const QString &sql, const Cancellation &cancel) {
    try {
        const auto res = db.execute(sql, dashboardLimits(), cancel);
        if (!res.error.isEmpty() || res.cancelled || res.rows.isEmpty() || res.rows[0].isEmpty())
            return {};
        return res.rows[0][0].toString().trimmed();
    } catch (...) {
        return {};
    }
}

} // namespace

QString formatDashboardBytes(double bytes) {
    if (!std::isfinite(bytes) || bytes < 0.0)
        return QStringLiteral("0 B");
    static const char *const kUnits[] = {"B", "KB", "MB", "GB", "TB"};
    int idx = 0;
    double val = bytes;
    while (val >= 1024.0 && idx < 4) {
        val /= 1024.0;
        ++idx;
    }
    if (idx == 0)
        return QStringLiteral("%1 B").arg(qRound64(val));
    return QStringLiteral("%1 %2").arg(QString::number(val, 'f', 1), QLatin1String(kUnits[idx]));
}

QString formatDashboardRate(double value, DashboardUnit unit) {
    if (!std::isfinite(value))
        return QStringLiteral("--");
    switch (unit) {
    case DashboardUnit::BytesPerSec:
        return formatDashboardBytes(value) + QStringLiteral("/s");
    case DashboardUnit::Bytes:
        return formatDashboardBytes(value);
    case DashboardUnit::Percent:
        return fmtPercent(value);
    case DashboardUnit::DurationSec:
        return formatDashboardUptime(qRound64(value));
    case DashboardUnit::Milliseconds:
        return QString::number(value, 'f', value < 10.0 ? 1 : 0) + QStringLiteral(" ms");
    case DashboardUnit::RatePerSec:
    case DashboardUnit::Number:
        return fmtCount(value);
    }
    return fmtCount(value);
}

QString formatDashboardUptime(qint64 seconds) {
    if (seconds < 0)
        return QStringLiteral("--");
    const qint64 days = seconds / 86400;
    const qint64 hours = (seconds % 86400) / 3600;
    const qint64 mins = (seconds % 3600) / 60;
    const qint64 secs = seconds % 60;
    if (days > 0)
        return QStringLiteral("%1d %2h %3m").arg(days).arg(hours).arg(mins);
    if (hours > 0)
        return QStringLiteral("%1h %2m").arg(hours).arg(mins);
    return QStringLiteral("%1m %2s").arg(mins).arg(secs);
}

QString buildPostgresDashboardActivitySql(DatabaseKind kind) {
    if (usesGaussCatalog(kind)) {
        return QStringLiteral(
            "SELECT COUNT(*), "
            "SUM(CASE WHEN state = 'active' THEN 1 ELSE 0 END), "
            "SUM(CASE WHEN waiting THEN 1 ELSE 0 END) "
            "FROM pg_stat_activity");
    }
    return QStringLiteral(
        "SELECT COUNT(*), "
        "SUM(CASE WHEN state = 'active' THEN 1 ELSE 0 END), "
        "SUM(CASE WHEN wait_event_type = 'Lock' THEN 1 ELSE 0 END) "
        "FROM pg_stat_activity");
}

ServerDashboardSnapshot buildMySqlDashboardSnapshot(
    const QHash<QString, QString> &statusVars,
    const QHash<QString, QString> &sysVars,
    const ServerDashboardCounters &prev,
    qint64 nowUtcMs,
    const QString &serverVersion,
    double probeLatencyMs) {
    ServerDashboardSnapshot snap;
    snap.serverVersion = serverVersion;
    snap.capturedAtUtcMs = nowUtcMs;
    snap.probeLatencyMs = probeLatencyMs;
    snap.statusSectionTitle = quesail::trText(QStringLiteral("状态变量"));
    snap.nextCounters.capturedAtUtcMs = nowUtcMs;

    const bool hasPrev = prev.capturedAtUtcMs > 0 && nowUtcMs > prev.capturedAtUtcMs;
    const double dtSec = hasPrev ? static_cast<double>(nowUtcMs - prev.capturedAtUtcMs) / 1000.0 : 0.0;

    const double queries = lookupDoubleCI(statusVars, QStringLiteral("Questions"),
                                          lookupDoubleCI(statusVars, QStringLiteral("Queries")));
    const double connections = lookupDoubleCI(statusVars, QStringLiteral("Connections"));
    const double threadsConnected = lookupDoubleCI(statusVars, QStringLiteral("Threads_connected"));
    const double threadsRunning = lookupDoubleCI(statusVars, QStringLiteral("Threads_running"));
    const double maxConnections = lookupDoubleCI(sysVars, QStringLiteral("max_connections"));
    const double bytesReceived = lookupDoubleCI(statusVars, QStringLiteral("Bytes_received"));
    const double bytesSent = lookupDoubleCI(statusVars, QStringLiteral("Bytes_sent"));
    const double slowQueries = lookupDoubleCI(statusVars, QStringLiteral("Slow_queries"));
    const qint64 uptimeSec = qRound64(lookupDoubleCI(statusVars, QStringLiteral("Uptime")));
    const double bpReads = lookupDoubleCI(statusVars, QStringLiteral("Innodb_buffer_pool_reads"));
    const double bpReqs = lookupDoubleCI(statusVars, QStringLiteral("Innodb_buffer_pool_read_requests"));
    const double comSelect = lookupDoubleCI(statusVars, QStringLiteral("Com_select"));
    const double comInsert = lookupDoubleCI(statusVars, QStringLiteral("Com_insert"));
    const double comUpdate = lookupDoubleCI(statusVars, QStringLiteral("Com_update"));
    const double comDelete = lookupDoubleCI(statusVars, QStringLiteral("Com_delete"));

    snap.nextCounters.values = {
        {QStringLiteral("queries"), queries},
        {QStringLiteral("connections"), connections},
        {QStringLiteral("bytes_in"), bytesReceived},
        {QStringLiteral("bytes_out"), bytesSent},
        {QStringLiteral("com_select"), comSelect},
        {QStringLiteral("com_insert"), comInsert},
        {QStringLiteral("com_update"), comUpdate},
        {QStringLiteral("com_delete"), comDelete},
    };

    const double qps = deltaRate(prev, QStringLiteral("queries"), queries, dtSec, hasPrev);
    const double cps = deltaRate(prev, QStringLiteral("connections"), connections, dtSec, hasPrev);
    const double inRate = deltaRate(prev, QStringLiteral("bytes_in"), bytesReceived, dtSec, hasPrev);
    const double outRate = deltaRate(prev, QStringLiteral("bytes_out"), bytesSent, dtSec, hasPrev);
    const double selRate = deltaRate(prev, QStringLiteral("com_select"), comSelect, dtSec, hasPrev);
    const double insRate = deltaRate(prev, QStringLiteral("com_insert"), comInsert, dtSec, hasPrev);
    const double updRate = deltaRate(prev, QStringLiteral("com_update"), comUpdate, dtSec, hasPrev);
    const double delRate = deltaRate(prev, QStringLiteral("com_delete"), comDelete, dtSec, hasPrev);
    const double hitRatio = bpReqs > 0.0 ? qBound(0.0, (1.0 - (bpReads / bpReqs)) * 100.0, 100.0) : -1.0;

    const QString connValue = maxConnections > 0.0
                                  ? QStringLiteral("%1 / %2").arg(qRound64(threadsConnected)).arg(qRound64(maxConnections))
                                  : QString::number(qRound64(threadsConnected));

    snap.kpiCards = {
        {QStringLiteral("qps"), quesail::trText(QStringLiteral("每秒查询数")), fmtCount(qps), {}, DashboardKpiIcon::Qps},
        {QStringLiteral("connections"), quesail::trText(QStringLiteral("连接数")), connValue, {}, DashboardKpiIcon::Connections},
        {QStringLiteral("threads"), quesail::trText(QStringLiteral("运行线程")), QString::number(qRound64(threadsRunning)), {}, DashboardKpiIcon::Threads},
        {QStringLiteral("net_in"), quesail::trText(QStringLiteral("入流量")), formatDashboardRate(inRate, DashboardUnit::BytesPerSec), {}, DashboardKpiIcon::NetworkIn},
        {QStringLiteral("net_out"), quesail::trText(QStringLiteral("出流量")), formatDashboardRate(outRate, DashboardUnit::BytesPerSec), {}, DashboardKpiIcon::NetworkOut},
        {QStringLiteral("slow"), quesail::trText(QStringLiteral("慢查询")), QString::number(qRound64(slowQueries)), {}, DashboardKpiIcon::SlowQuery},
        {QStringLiteral("uptime"), quesail::trText(QStringLiteral("运行时长")), formatDashboardUptime(uptimeSec), {}, DashboardKpiIcon::Uptime},
        {QStringLiteral("hit"), quesail::trText(QStringLiteral("InnoDB 命中率")), fmtPercent(hitRatio), {}, DashboardKpiIcon::CacheHit},
    };

    const QString wsrepOn = lookupCaseInsensitive(statusVars, QStringLiteral("wsrep_on")).trimmed().toUpper();
    const int wsrepSize = qRound(lookupDoubleCI(statusVars, QStringLiteral("wsrep_cluster_size")));
    if (wsrepOn == QLatin1String("ON") || wsrepSize > 0) {
        const QString wsrepState = lookupCaseInsensitive(statusVars, QStringLiteral("wsrep_local_state_comment")).trimmed();
        const QString galeraVal = wsrepState.isEmpty()
            ? quesail::trText(QStringLiteral("%1 节点")).arg(wsrepSize)
            : quesail::trText(QStringLiteral("%1 节点 · %2")).arg(wsrepSize).arg(wsrepState);
        snap.kpiCards.append(
            {QStringLiteral("galera"), quesail::trText(QStringLiteral("Galera 集群")), galeraVal, {}, DashboardKpiIcon::Connections});
    }
    const double ariaReads = lookupDoubleCI(statusVars, QStringLiteral("Aria_pagecache_reads"));
    const double ariaReqs = lookupDoubleCI(statusVars, QStringLiteral("Aria_pagecache_read_requests"));
    if (ariaReqs > 0.0) {
        const double ariaHit = qBound(0.0, (1.0 - (ariaReads / ariaReqs)) * 100.0, 100.0);
        snap.kpiCards.append(
            {QStringLiteral("aria_hit"), quesail::trText(QStringLiteral("Aria 缓存命中率")), fmtPercent(ariaHit), {}, DashboardKpiIcon::CacheHit});
    }
    const double poolThreads = lookupDoubleCI(statusVars, QStringLiteral("Threadpool_threads"));
    if (poolThreads > 0.0) {
        const double poolIdle = lookupDoubleCI(statusVars, QStringLiteral("Threadpool_idle_threads"));
        snap.kpiCards.append(
            {QStringLiteral("threadpool"), quesail::trText(QStringLiteral("线程池线程")),
             QStringLiteral("%1 / %2").arg(qRound64(poolThreads)).arg(qRound64(poolIdle)), {}, DashboardKpiIcon::Threads});
    }

    snap.charts = {
        {QStringLiteral("qps"), quesail::trText(QStringLiteral("每秒查询数")), DashboardUnit::RatePerSec,
         {{QStringLiteral("qps"), quesail::trText(QStringLiteral("查询/秒")), qps, 0}}},
        {QStringLiteral("cps"), quesail::trText(QStringLiteral("每秒新建会话")), DashboardUnit::RatePerSec,
         {{QStringLiteral("cps"), quesail::trText(QStringLiteral("会话/秒")), cps, 1}}},
        {QStringLiteral("net"), quesail::trText(QStringLiteral("每秒网络流量")), DashboardUnit::BytesPerSec,
         {{QStringLiteral("in"), quesail::trText(QStringLiteral("入")), inRate, 0},
          {QStringLiteral("out"), quesail::trText(QStringLiteral("出")), outRate, 2}}},
        {QStringLiteral("cmd"), quesail::trText(QStringLiteral("每秒命令数")), DashboardUnit::RatePerSec,
         {{QStringLiteral("select"), QStringLiteral("SELECT"), selRate, 0},
          {QStringLiteral("insert"), QStringLiteral("INSERT"), insRate, 1},
          {QStringLiteral("update"), QStringLiteral("UPDATE"), updRate, 3},
          {QStringLiteral("delete"), QStringLiteral("DELETE"), delRate, 4}}},
    };

    snap.statusVariables = sortedVariables(statusVars);
    return snap;
}

ServerDashboardSnapshot buildPostgresDashboardSnapshot(
    const QHash<QString, double> &counters,
    const QHash<QString, QString> &settingsVars,
    const ServerDashboardCounters &prev,
    qint64 nowUtcMs,
    const QString &serverVersion,
    double probeLatencyMs) {
    ServerDashboardSnapshot snap;
    snap.serverVersion = serverVersion;
    snap.capturedAtUtcMs = nowUtcMs;
    snap.probeLatencyMs = probeLatencyMs;
    snap.statusSectionTitle = quesail::trText(QStringLiteral("系统参数"));
    snap.nextCounters.capturedAtUtcMs = nowUtcMs;

    const bool hasPrev = prev.capturedAtUtcMs > 0 && nowUtcMs > prev.capturedAtUtcMs;
    const double dtSec = hasPrev ? static_cast<double>(nowUtcMs - prev.capturedAtUtcMs) / 1000.0 : 0.0;

    const double conns = counters.value(QStringLiteral("total_connections"));
    const double active = counters.value(QStringLiteral("active_sessions"));
    const double waiting = counters.value(QStringLiteral("waiting_sessions"));
    const double maxConns = lookupDoubleCI(settingsVars, QStringLiteral("max_connections"));
    const double xactCommit = counters.value(QStringLiteral("xact_commit"));
    const double xactRollback = counters.value(QStringLiteral("xact_rollback"));
    const double tupReturned = counters.value(QStringLiteral("tup_returned"));
    const double tupFetched = counters.value(QStringLiteral("tup_fetched"));
    const double tupInserted = counters.value(QStringLiteral("tup_inserted"));
    const double tupUpdated = counters.value(QStringLiteral("tup_updated"));
    const double tupDeleted = counters.value(QStringLiteral("tup_deleted"));
    const double blksRead = counters.value(QStringLiteral("blks_read"));
    const double blksHit = counters.value(QStringLiteral("blks_hit"));
    const double deadlocks = counters.value(QStringLiteral("deadlocks"));
    const qint64 uptimeSec = qRound64(counters.value(QStringLiteral("uptime_sec"), -1.0));

    const double xactTotal = xactCommit + xactRollback;
    const double rowsWrite = tupInserted + tupUpdated + tupDeleted;
    snap.nextCounters.values = {
        {QStringLiteral("xact"), xactTotal},
        {QStringLiteral("commit"), xactCommit},
        {QStringLiteral("rollback"), xactRollback},
        {QStringLiteral("rows_read"), tupReturned + tupFetched},
        {QStringLiteral("rows_write"), rowsWrite},
        {QStringLiteral("ins"), tupInserted},
        {QStringLiteral("upd"), tupUpdated},
        {QStringLiteral("del"), tupDeleted},
    };

    const double tps = deltaRate(prev, QStringLiteral("xact"), xactTotal, dtSec, hasPrev);
    const double readRate = deltaRate(prev, QStringLiteral("rows_read"), tupReturned + tupFetched, dtSec, hasPrev);
    const double writeRate = deltaRate(prev, QStringLiteral("rows_write"), rowsWrite, dtSec, hasPrev);
    const double insRate = deltaRate(prev, QStringLiteral("ins"), tupInserted, dtSec, hasPrev);
    const double updRate = deltaRate(prev, QStringLiteral("upd"), tupUpdated, dtSec, hasPrev);
    const double delRate = deltaRate(prev, QStringLiteral("del"), tupDeleted, dtSec, hasPrev);
    const double hitRatio = (blksHit + blksRead) > 0.0 ? qBound(0.0, (blksHit / (blksHit + blksRead)) * 100.0, 100.0) : -1.0;

    const QString connStr = maxConns > 0.0
                                ? QStringLiteral("%1 / %2").arg(qRound64(conns)).arg(qRound64(maxConns))
                                : QString::number(qRound64(conns));

    snap.kpiCards = {
        {QStringLiteral("tps"), quesail::trText(QStringLiteral("每秒事务数")), fmtCount(tps), {}, DashboardKpiIcon::Transactions},
        {QStringLiteral("connections"), quesail::trText(QStringLiteral("连接数")), connStr, {}, DashboardKpiIcon::Connections},
        {QStringLiteral("active"), quesail::trText(QStringLiteral("活跃会话")), QString::number(qRound64(active)), {}, DashboardKpiIcon::Threads},
        {QStringLiteral("read"), quesail::trText(QStringLiteral("读取行/秒")), fmtCount(readRate), {}, DashboardKpiIcon::NetworkIn},
        {QStringLiteral("write"), quesail::trText(QStringLiteral("写入行/秒")), fmtCount(writeRate), {}, DashboardKpiIcon::NetworkOut},
        {QStringLiteral("deadlocks"), quesail::trText(QStringLiteral("死锁 / 锁等待")), QStringLiteral("%1 / %2").arg(qRound64(deadlocks)).arg(qRound64(waiting)), {}, DashboardKpiIcon::Lock},
        {QStringLiteral("uptime"), quesail::trText(QStringLiteral("运行时长")), formatDashboardUptime(uptimeSec), {}, DashboardKpiIcon::Uptime},
        {QStringLiteral("hit"), quesail::trText(QStringLiteral("缓存命中率")), fmtPercent(hitRatio), {}, DashboardKpiIcon::CacheHit},
    };

    snap.charts = {
        {QStringLiteral("tps"), quesail::trText(QStringLiteral("每秒事务数")), DashboardUnit::RatePerSec,
         {{QStringLiteral("tps"), QStringLiteral("TPS"), tps, 0}}},
        {QStringLiteral("sessions"), quesail::trText(QStringLiteral("会话数量")), DashboardUnit::Number,
         {{QStringLiteral("total"), quesail::trText(QStringLiteral("总连接")), conns, 0},
          {QStringLiteral("active"), quesail::trText(QStringLiteral("活跃")), active, 1}}},
        {QStringLiteral("rows"), quesail::trText(QStringLiteral("每秒读写行数")), DashboardUnit::RatePerSec,
         {{QStringLiteral("read"), quesail::trText(QStringLiteral("读")), readRate, 0},
          {QStringLiteral("write"), quesail::trText(QStringLiteral("写")), writeRate, 2}}},
        {QStringLiteral("dml"), quesail::trText(QStringLiteral("每秒 DML 行数")), DashboardUnit::RatePerSec,
         {{QStringLiteral("ins"), QStringLiteral("INSERT"), insRate, 1},
          {QStringLiteral("upd"), QStringLiteral("UPDATE"), updRate, 3},
          {QStringLiteral("del"), QStringLiteral("DELETE"), delRate, 4}}},
    };

    snap.statusVariables = sortedVariables(settingsVars);
    return snap;
}

ServerDashboardSnapshot buildOracleDashboardSnapshot(
    const QHash<QString, double> &counters,
    const QHash<QString, QString> &params,
    const ServerDashboardCounters &prev,
    qint64 nowUtcMs,
    const QString &serverVersion,
    double probeLatencyMs) {
    ServerDashboardSnapshot snap;
    snap.serverVersion = serverVersion;
    snap.capturedAtUtcMs = nowUtcMs;
    snap.probeLatencyMs = probeLatencyMs;
    snap.statusSectionTitle = quesail::trText(QStringLiteral("状态与参数"));
    snap.nextCounters.capturedAtUtcMs = nowUtcMs;

    const bool hasPrev = prev.capturedAtUtcMs > 0 && nowUtcMs > prev.capturedAtUtcMs;
    const double dtSec = hasPrev ? static_cast<double>(nowUtcMs - prev.capturedAtUtcMs) / 1000.0 : 0.0;

    const double execs = counters.value(QStringLiteral("execute_count"));
    const double totalSess = counters.value(QStringLiteral("total_sessions"));
    const double activeSess = counters.value(QStringLiteral("active_sessions"));
    const double logicalReads = counters.value(QStringLiteral("logical_reads"));
    const double physicalReads = counters.value(QStringLiteral("physical_reads"));
    const double commits = counters.value(QStringLiteral("user_commits"));
    const double rollbacks = counters.value(QStringLiteral("user_rollbacks"));
    const qint64 uptimeSec = qRound64(counters.value(QStringLiteral("uptime_sec"), -1.0));
    const double maxSess = lookupDoubleCI(params, QStringLiteral("sessions")) > 0.0
                               ? lookupDoubleCI(params, QStringLiteral("sessions"))
                               : lookupDoubleCI(params, QStringLiteral("max_sessions"));

    snap.nextCounters.values = {
        {QStringLiteral("exec"), execs},
        {QStringLiteral("logical"), logicalReads},
        {QStringLiteral("physical"), physicalReads},
        {QStringLiteral("commits"), commits},
        {QStringLiteral("rollbacks"), rollbacks},
    };

    const double execRate = deltaRate(prev, QStringLiteral("exec"), execs, dtSec, hasPrev);
    const double logRate = deltaRate(prev, QStringLiteral("logical"), logicalReads, dtSec, hasPrev);
    const double phyRate = deltaRate(prev, QStringLiteral("physical"), physicalReads, dtSec, hasPrev);
    const double cmtRate = deltaRate(prev, QStringLiteral("commits"), commits, dtSec, hasPrev);
    const double rbkRate = deltaRate(prev, QStringLiteral("rollbacks"), rollbacks, dtSec, hasPrev);
    const double hitRatio = logicalReads > 0.0 ? qBound(0.0, (1.0 - (physicalReads / logicalReads)) * 100.0, 100.0) : -1.0;

    const QString sessStr = maxSess > 0.0
                                ? QStringLiteral("%1 / %2").arg(qRound64(totalSess)).arg(qRound64(maxSess))
                                : QString::number(qRound64(totalSess));

    snap.kpiCards = {
        {QStringLiteral("exec"), quesail::trText(QStringLiteral("每秒执行数")), fmtCount(execRate), {}, DashboardKpiIcon::Qps},
        {QStringLiteral("sessions"), quesail::trText(QStringLiteral("会话数")), sessStr, {}, DashboardKpiIcon::Connections},
        {QStringLiteral("active"), quesail::trText(QStringLiteral("活跃会话")), QString::number(qRound64(activeSess)), {}, DashboardKpiIcon::Threads},
        {QStringLiteral("logical"), quesail::trText(QStringLiteral("逻辑读/秒")), fmtCount(logRate), {}, DashboardKpiIcon::NetworkIn},
        {QStringLiteral("physical"), quesail::trText(QStringLiteral("物理读/秒")), fmtCount(phyRate), {}, DashboardKpiIcon::NetworkOut},
        {QStringLiteral("rollbacks"), quesail::trText(QStringLiteral("回滚数")), QString::number(qRound64(rollbacks)), {}, DashboardKpiIcon::SlowQuery},
        {QStringLiteral("uptime"), quesail::trText(QStringLiteral("运行时长")), formatDashboardUptime(uptimeSec), {}, DashboardKpiIcon::Uptime},
        {QStringLiteral("hit"), quesail::trText(QStringLiteral("缓存命中率")), fmtPercent(hitRatio), {}, DashboardKpiIcon::CacheHit},
    };

    snap.charts = {
        {QStringLiteral("exec"), quesail::trText(QStringLiteral("每秒执行数")), DashboardUnit::RatePerSec,
         {{QStringLiteral("exec"), quesail::trText(QStringLiteral("执行/秒")), execRate, 0}}},
        {QStringLiteral("sessions"), quesail::trText(QStringLiteral("会话数量")), DashboardUnit::Number,
         {{QStringLiteral("total"), quesail::trText(QStringLiteral("总会话")), totalSess, 0},
          {QStringLiteral("active"), quesail::trText(QStringLiteral("活跃")), activeSess, 1}}},
        {QStringLiteral("io"), quesail::trText(QStringLiteral("每秒读写块")), DashboardUnit::RatePerSec,
         {{QStringLiteral("logical"), quesail::trText(QStringLiteral("逻辑读")), logRate, 0},
          {QStringLiteral("physical"), quesail::trText(QStringLiteral("物理读")), phyRate, 2}}},
        {QStringLiteral("txn"), quesail::trText(QStringLiteral("每秒提交与回滚")), DashboardUnit::RatePerSec,
         {{QStringLiteral("commit"), quesail::trText(QStringLiteral("提交")), cmtRate, 1},
          {QStringLiteral("rollback"), quesail::trText(QStringLiteral("回滚")), rbkRate, 4}}},
    };

    snap.statusVariables = sortedVariables(params);
    return snap;
}

ServerDashboardSnapshot buildSqlServerDashboardSnapshot(
    const QHash<QString, double> &counters,
    const QHash<QString, QString> &configs,
    const ServerDashboardCounters &prev,
    qint64 nowUtcMs,
    const QString &serverVersion,
    double probeLatencyMs) {
    ServerDashboardSnapshot snap;
    snap.serverVersion = serverVersion;
    snap.capturedAtUtcMs = nowUtcMs;
    snap.probeLatencyMs = probeLatencyMs;
    snap.statusSectionTitle = quesail::trText(QStringLiteral("系统配置"));
    snap.nextCounters.capturedAtUtcMs = nowUtcMs;

    const bool hasPrev = prev.capturedAtUtcMs > 0 && nowUtcMs > prev.capturedAtUtcMs;
    const double dtSec = hasPrev ? static_cast<double>(nowUtcMs - prev.capturedAtUtcMs) / 1000.0 : 0.0;
    const qint64 uptimeSec = qRound64(counters.value(QStringLiteral("uptime_sec"), -1.0));

    if (counters.value(QStringLiteral("basic_mode")) > 0.5) {
        const double totalConns = counters.value(QStringLiteral("total_connections"));
        const double packRecv = counters.value(QStringLiteral("pack_received"));
        const double packSent = counters.value(QStringLiteral("pack_sent"));
        const double totalRead = counters.value(QStringLiteral("total_read"));
        const double totalWrite = counters.value(QStringLiteral("total_write"));
        const double totalErrors = counters.value(QStringLiteral("total_errors"));

        snap.nextCounters.values = {
            {QStringLiteral("total_connections"), totalConns},
            {QStringLiteral("pack_received"), packRecv},
            {QStringLiteral("pack_sent"), packSent},
            {QStringLiteral("total_read"), totalRead},
            {QStringLiteral("total_write"), totalWrite},
        };

        const double connRate = deltaRate(prev, QStringLiteral("total_connections"), totalConns, dtSec, hasPrev);
        const double recvRate = deltaRate(prev, QStringLiteral("pack_received"), packRecv, dtSec, hasPrev);
        const double sentRate = deltaRate(prev, QStringLiteral("pack_sent"), packSent, dtSec, hasPrev);
        const double readRate = deltaRate(prev, QStringLiteral("total_read"), totalRead, dtSec, hasPrev);
        const double writeRate = deltaRate(prev, QStringLiteral("total_write"), totalWrite, dtSec, hasPrev);

        snap.kpiCards = {
            {QStringLiteral("pack_in"), quesail::trText(QStringLiteral("每秒接收包")), fmtCount(recvRate), {}, DashboardKpiIcon::NetworkIn},
            {QStringLiteral("pack_out"), quesail::trText(QStringLiteral("每秒发送包")), fmtCount(sentRate), {}, DashboardKpiIcon::NetworkOut},
            {QStringLiteral("disk_read"), quesail::trText(QStringLiteral("每秒磁盘读")), fmtCount(readRate), {}, DashboardKpiIcon::Storage},
            {QStringLiteral("disk_write"), quesail::trText(QStringLiteral("每秒磁盘写")), fmtCount(writeRate), {}, DashboardKpiIcon::Transactions},
            {QStringLiteral("conn_rate"), quesail::trText(QStringLiteral("每秒新连接")), fmtCount(connRate), {}, DashboardKpiIcon::Connections},
            {QStringLiteral("errors"), quesail::trText(QStringLiteral("累计错误")), QString::number(qRound64(totalErrors)), {}, DashboardKpiIcon::SlowQuery},
            {QStringLiteral("uptime"), quesail::trText(QStringLiteral("运行时长")), formatDashboardUptime(uptimeSec), {}, DashboardKpiIcon::Uptime},
            {QStringLiteral("latency"), quesail::trText(QStringLiteral("探活延迟")), formatDashboardRate(probeLatencyMs, DashboardUnit::Milliseconds), {}, DashboardKpiIcon::Latency},
        };

        snap.charts = {
            {QStringLiteral("packets"), quesail::trText(QStringLiteral("每秒网络数据包")), DashboardUnit::RatePerSec,
             {{QStringLiteral("in"), quesail::trText(QStringLiteral("接收")), recvRate, 0},
              {QStringLiteral("out"), quesail::trText(QStringLiteral("发送")), sentRate, 2}}},
            {QStringLiteral("disk"), quesail::trText(QStringLiteral("每秒磁盘读写")), DashboardUnit::RatePerSec,
             {{QStringLiteral("read"), quesail::trText(QStringLiteral("读")), readRate, 0},
              {QStringLiteral("write"), quesail::trText(QStringLiteral("写")), writeRate, 3}}},
            {QStringLiteral("conns"), quesail::trText(QStringLiteral("每秒新建连接")), DashboardUnit::RatePerSec,
             {{QStringLiteral("conn"), quesail::trText(QStringLiteral("连接/秒")), connRate, 1}}},
            {QStringLiteral("latency"), quesail::trText(QStringLiteral("探活延迟")), DashboardUnit::Milliseconds,
             {{QStringLiteral("rtt"), QStringLiteral("RTT"), probeLatencyMs, 0}}},
        };

        snap.statusVariables = sortedVariables(configs);
        return snap;
    }

    const double batches = counters.value(QStringLiteral("batch_requests"));
    const double logins = counters.value(QStringLiteral("logins"));
    const double pageReads = counters.value(QStringLiteral("page_reads"));
    const double pageWrites = counters.value(QStringLiteral("page_writes"));
    const double lockWaits = counters.value(QStringLiteral("lock_waits"));
    const double userConns = counters.value(QStringLiteral("user_connections"));
    const double activeReqs = counters.value(QStringLiteral("active_requests"));
    const double hitRatio = counters.value(QStringLiteral("buffer_hit_ratio"), -1.0);

    snap.nextCounters.values = {
        {QStringLiteral("batches"), batches},
        {QStringLiteral("logins"), logins},
        {QStringLiteral("reads"), pageReads},
        {QStringLiteral("writes"), pageWrites},
    };

    const double batchRate = deltaRate(prev, QStringLiteral("batches"), batches, dtSec, hasPrev);
    const double loginRate = deltaRate(prev, QStringLiteral("logins"), logins, dtSec, hasPrev);
    const double readRate = deltaRate(prev, QStringLiteral("reads"), pageReads, dtSec, hasPrev);
    const double writeRate = deltaRate(prev, QStringLiteral("writes"), pageWrites, dtSec, hasPrev);

    snap.kpiCards = {
        {QStringLiteral("batch"), quesail::trText(QStringLiteral("每秒批处理")), fmtCount(batchRate), {}, DashboardKpiIcon::Qps},
        {QStringLiteral("conns"), quesail::trText(QStringLiteral("用户连接")), QString::number(qRound64(userConns)), {}, DashboardKpiIcon::Connections},
        {QStringLiteral("active"), quesail::trText(QStringLiteral("运行请求")), QString::number(qRound64(activeReqs)), {}, DashboardKpiIcon::Threads},
        {QStringLiteral("read"), quesail::trText(QStringLiteral("页读/秒")), fmtCount(readRate), {}, DashboardKpiIcon::NetworkIn},
        {QStringLiteral("write"), quesail::trText(QStringLiteral("页写/秒")), fmtCount(writeRate), {}, DashboardKpiIcon::NetworkOut},
        {QStringLiteral("locks"), quesail::trText(QStringLiteral("锁等待")), QString::number(qRound64(lockWaits)), {}, DashboardKpiIcon::Lock},
        {QStringLiteral("uptime"), quesail::trText(QStringLiteral("运行时长")), formatDashboardUptime(uptimeSec), {}, DashboardKpiIcon::Uptime},
        {QStringLiteral("hit"), quesail::trText(QStringLiteral("缓存命中率")), fmtPercent(hitRatio), {}, DashboardKpiIcon::CacheHit},
    };

    snap.charts = {
        {QStringLiteral("batch"), quesail::trText(QStringLiteral("每秒批处理")), DashboardUnit::RatePerSec,
         {{QStringLiteral("batch"), quesail::trText(QStringLiteral("批处理/秒")), batchRate, 0}}},
        {QStringLiteral("login"), quesail::trText(QStringLiteral("每秒登录数")), DashboardUnit::RatePerSec,
         {{QStringLiteral("login"), quesail::trText(QStringLiteral("登录/秒")), loginRate, 1}}},
        {QStringLiteral("pages"), quesail::trText(QStringLiteral("每秒页读写")), DashboardUnit::RatePerSec,
         {{QStringLiteral("read"), quesail::trText(QStringLiteral("读页")), readRate, 0},
          {QStringLiteral("write"), quesail::trText(QStringLiteral("写页")), writeRate, 2}}},
        {QStringLiteral("sess"), quesail::trText(QStringLiteral("连接与运行请求")), DashboardUnit::Number,
         {{QStringLiteral("conns"), quesail::trText(QStringLiteral("连接")), userConns, 0},
          {QStringLiteral("reqs"), quesail::trText(QStringLiteral("运行请求")), activeReqs, 3}}},
    };

    snap.statusVariables = sortedVariables(configs);
    return snap;
}

ServerDashboardSnapshot buildClickHouseDashboardSnapshot(
    const QHash<QString, double> &metrics,
    const QHash<QString, QString> &rawVars,
    const ServerDashboardCounters &prev,
    qint64 nowUtcMs,
    const QString &serverVersion,
    double probeLatencyMs) {
    ServerDashboardSnapshot snap;
    snap.serverVersion = serverVersion;
    snap.capturedAtUtcMs = nowUtcMs;
    snap.probeLatencyMs = probeLatencyMs;
    snap.statusSectionTitle = quesail::trText(QStringLiteral("系统指标"));
    snap.nextCounters.capturedAtUtcMs = nowUtcMs;

    const bool hasPrev = prev.capturedAtUtcMs > 0 && nowUtcMs > prev.capturedAtUtcMs;
    const double dtSec = hasPrev ? static_cast<double>(nowUtcMs - prev.capturedAtUtcMs) / 1000.0 : 0.0;

    const double queryCount = metrics.value(QStringLiteral("ev_Query"));
    const double readRows = metrics.value(QStringLiteral("ev_SelectedRows"));
    const double writeRows = metrics.value(QStringLiteral("ev_InsertedRows"));
    const double activeQueries = metrics.value(QStringLiteral("m_Query"));
    const double tcpConns = metrics.value(QStringLiteral("m_TCPConnection")) +
                            metrics.value(QStringLiteral("m_HTTPConnection"));
    const double memTracking = metrics.value(QStringLiteral("m_MemoryTracking"));
    const double merges = metrics.value(QStringLiteral("m_Merge"));
    const qint64 uptimeSec = qRound64(metrics.value(QStringLiteral("uptime_sec"), -1.0));

    snap.nextCounters.values = {
        {QStringLiteral("queries"), queryCount},
        {QStringLiteral("read_rows"), readRows},
        {QStringLiteral("write_rows"), writeRows},
    };
    const double qps = deltaRate(prev, QStringLiteral("queries"), queryCount, dtSec, hasPrev);
    const double readRate = deltaRate(prev, QStringLiteral("read_rows"), readRows, dtSec, hasPrev);
    const double writeRate = deltaRate(prev, QStringLiteral("write_rows"), writeRows, dtSec, hasPrev);

    snap.kpiCards = {
        {QStringLiteral("qps"), quesail::trText(QStringLiteral("每秒查询数")), fmtCount(qps), {}, DashboardKpiIcon::Qps},
        {QStringLiteral("active"), quesail::trText(QStringLiteral("运行查询")), QString::number(qRound64(activeQueries)), {}, DashboardKpiIcon::Threads},
        {QStringLiteral("conns"), quesail::trText(QStringLiteral("客户端连接")), QString::number(qRound64(tcpConns)), {}, DashboardKpiIcon::Connections},
        {QStringLiteral("mem"), quesail::trText(QStringLiteral("内存占用")), formatDashboardBytes(memTracking), {}, DashboardKpiIcon::Storage},
        {QStringLiteral("read"), quesail::trText(QStringLiteral("读取行/秒")), fmtCount(readRate), {}, DashboardKpiIcon::NetworkIn},
        {QStringLiteral("write"), quesail::trText(QStringLiteral("写入行/秒")), fmtCount(writeRate), {}, DashboardKpiIcon::NetworkOut},
        {QStringLiteral("uptime"), quesail::trText(QStringLiteral("运行时长")), formatDashboardUptime(uptimeSec), {}, DashboardKpiIcon::Uptime},
        {QStringLiteral("merge"), quesail::trText(QStringLiteral("后台合并")), QString::number(qRound64(merges)), {}, DashboardKpiIcon::Transactions},
    };
    snap.charts = {
        {QStringLiteral("qps"), quesail::trText(QStringLiteral("每秒查询数")), DashboardUnit::RatePerSec,
         {{QStringLiteral("qps"), quesail::trText(QStringLiteral("查询/秒")), qps, 0}}},
        {QStringLiteral("sess"), quesail::trText(QStringLiteral("查询与连接")), DashboardUnit::Number,
         {{QStringLiteral("queries"), quesail::trText(QStringLiteral("运行查询")), activeQueries, 1},
          {QStringLiteral("conns"), quesail::trText(QStringLiteral("连接")), tcpConns, 0}}},
        {QStringLiteral("rows"), quesail::trText(QStringLiteral("每秒读写行数")), DashboardUnit::RatePerSec,
         {{QStringLiteral("read"), quesail::trText(QStringLiteral("读")), readRate, 0},
          {QStringLiteral("write"), quesail::trText(QStringLiteral("写")), writeRate, 2}}},
        {QStringLiteral("mem"), quesail::trText(QStringLiteral("内存占用")), DashboardUnit::Bytes,
         {{QStringLiteral("mem"), quesail::trText(QStringLiteral("内存")), memTracking, 3}}},
    };
    snap.statusVariables = sortedVariables(rawVars);
    return snap;
}

ServerDashboardSnapshot collectServerDashboardSnapshot(
    const ConnectionProfile &profile,
    const ServerDashboardCounters &previousCounters,
    const Cancellation &cancel) {
    ServerDashboardSnapshot snap;
    const qint64 nowUtcMs = QDateTime::currentMSecsSinceEpoch();
    snap.capturedAtUtcMs = nowUtcMs;

    if (!supportsServerDashboard(profile.driver)) {
        snap.error = quesail::trText(QStringLiteral("当前数据库类型暂不支持服务器仪表盘。"));
        return snap;
    }
    if (cancel && cancel->load()) {
        snap.cancelled = true;
        return snap;
    }

    try {
        ConnectionProfile target = profile;
        target.advanced.initialSql.clear();
        auto db = connectDatabase(target);
        if (!db) {
            snap.error = quesail::trText(QStringLiteral("无法建立监控连接。"));
            return snap;
        }
        QString version = db->serverVersion().trimmed();
        bool cancelled = false;

        QElapsedTimer probeTimer;
        probeTimer.start();
        const QString probeSql = isOracleDashboardDialect(profile.driver)
                                     ? QStringLiteral("SELECT 1 FROM DUAL")
                                     : (profile.driver == K::Firebird
                                            ? QStringLiteral("SELECT 1 FROM RDB$DATABASE")
                                            : (isCqlFamily(profile.driver)
                                                   ? QStringLiteral("SELECT release_version FROM system.local")
                                                   : QStringLiteral("SELECT 1")));
        (void)db->execute(probeSql, dashboardLimits(), cancel);
        const double latencyMs = static_cast<double>(probeTimer.nsecsElapsed()) / 1e6;
        if (cancel && cancel->load()) {
            snap.cancelled = true;
            return snap;
        }

        if (isMySqlDashboardDialect(profile.driver)) {
            QStringList warnings;
            auto status = readLowerKeyValueRows(*db, QStringLiteral("SHOW GLOBAL STATUS"), cancel, warnings,
                                                quesail::trText(QStringLiteral("状态变量")), &cancelled);
            if (cancelled) {
                snap.cancelled = true;
                return snap;
            }
            if (status.isEmpty()) {
                warnings.clear();
                status = readLowerKeyValueRows(*db, QStringLiteral("SHOW STATUS"), cancel, warnings,
                                               quesail::trText(QStringLiteral("状态变量")), &cancelled);
            }
            auto vars = readLowerKeyValueRows(*db, QStringLiteral("SHOW GLOBAL VARIABLES"), cancel, warnings,
                                              quesail::trText(QStringLiteral("系统变量")), &cancelled);
            if (vars.isEmpty() && !cancelled) {
                warnings.clear();
                vars = readLowerKeyValueRows(*db, QStringLiteral("SHOW VARIABLES"), cancel, warnings,
                                             quesail::trText(QStringLiteral("系统变量")), &cancelled);
            }
            if (version.isEmpty())
                version = lookupCaseInsensitive(vars, QStringLiteral("version"));
            auto result = buildMySqlDashboardSnapshot(status, vars, previousCounters, nowUtcMs, version, latencyMs);
            result.warnings = warnings;
            return result;
        }

        if (isPostgresDashboardDialect(profile.driver)) {
            QStringList warnings;
            QHash<QString, double> counters;
            const auto applyActivityResult = [&](const QueryResult &act) {
                if (!act.rows.isEmpty() && act.rows[0].size() >= 3) {
                    counters.insert(QStringLiteral("total_connections"), act.rows[0][0].toDouble());
                    counters.insert(QStringLiteral("active_sessions"), act.rows[0][1].toDouble());
                    counters.insert(QStringLiteral("waiting_sessions"), act.rows[0][2].toDouble());
                }
            };
            const auto isMissingWaitEventType = [](const QString &msg) {
                return msg.contains(QStringLiteral("wait_event_type"), Qt::CaseInsensitive);
            };
            bool needWaitingFallback = false;
            QString actError;
            bool actLimited = false;
            try {
                const auto act = db->execute(
                    buildPostgresDashboardActivitySql(profile.driver),
                    dashboardLimits(), cancel);
                if (act.cancelled) { snap.cancelled = true; return snap; }
                if (!act.error.isEmpty()) {
                    if (!usesGaussCatalog(profile.driver) && isMissingWaitEventType(act.error)) {
                        needWaitingFallback = true;
                    } else {
                        actLimited = true;
                        actError = act.error;
                    }
                } else {
                    applyActivityResult(act);
                }
            } catch (const std::exception &err) {
                const QString what = QString::fromUtf8(err.what());
                if (!usesGaussCatalog(profile.driver) && isMissingWaitEventType(what)) {
                    needWaitingFallback = true;
                } else {
                    actError = what;
                }
            }
            if (needWaitingFallback) {
                actLimited = false;
                actError.clear();
                try {
                    const auto act = db->execute(
                        buildPostgresDashboardActivitySql(DatabaseKind::OpenGauss),
                        dashboardLimits(), cancel);
                    if (act.cancelled) { snap.cancelled = true; return snap; }
                    if (!act.error.isEmpty()) {
                        actLimited = true;
                        actError = act.error;
                    } else {
                        applyActivityResult(act);
                    }
                } catch (const std::exception &err) {
                    actError = QString::fromUtf8(err.what());
                }
            }
            if (!actError.isEmpty()) {
                warnings.push_back(
                    (actLimited
                         ? quesail::trText(QStringLiteral("会话统计读取受限：%1"))
                         : quesail::trText(QStringLiteral("会话统计读取失败：%1")))
                        .arg(actError));
            }
            try {
                const auto stat = db->execute(
                    QStringLiteral("SELECT COALESCE(SUM(xact_commit),0), COALESCE(SUM(xact_rollback),0), "
                                   "COALESCE(SUM(tup_returned),0), COALESCE(SUM(tup_fetched),0), "
                                   "COALESCE(SUM(tup_inserted),0), COALESCE(SUM(tup_updated),0), "
                                   "COALESCE(SUM(tup_deleted),0), COALESCE(SUM(blks_read),0), "
                                   "COALESCE(SUM(blks_hit),0), COALESCE(SUM(deadlocks),0) "
                                   "FROM pg_stat_database"),
                    dashboardLimits(), cancel);
                if (stat.cancelled) { snap.cancelled = true; return snap; }
                if (!stat.error.isEmpty())
                    warnings.push_back(quesail::trText(QStringLiteral("数据库统计读取受限：%1")).arg(stat.error));
                else if (!stat.rows.isEmpty() && stat.rows[0].size() >= 10) {
                    counters.insert(QStringLiteral("xact_commit"), stat.rows[0][0].toDouble());
                    counters.insert(QStringLiteral("xact_rollback"), stat.rows[0][1].toDouble());
                    counters.insert(QStringLiteral("tup_returned"), stat.rows[0][2].toDouble());
                    counters.insert(QStringLiteral("tup_fetched"), stat.rows[0][3].toDouble());
                    counters.insert(QStringLiteral("tup_inserted"), stat.rows[0][4].toDouble());
                    counters.insert(QStringLiteral("tup_updated"), stat.rows[0][5].toDouble());
                    counters.insert(QStringLiteral("tup_deleted"), stat.rows[0][6].toDouble());
                    counters.insert(QStringLiteral("blks_read"), stat.rows[0][7].toDouble());
                    counters.insert(QStringLiteral("blks_hit"), stat.rows[0][8].toDouble());
                    counters.insert(QStringLiteral("deadlocks"), stat.rows[0][9].toDouble());
                }
            } catch (const std::exception &err) {
                warnings.push_back(quesail::trText(QStringLiteral("数据库统计读取失败：%1")).arg(QString::fromUtf8(err.what())));
            }
            const double up = querySingleScalar(
                *db, QStringLiteral("SELECT EXTRACT(EPOCH FROM (clock_timestamp() - pg_postmaster_start_time()))"), cancel);
            counters.insert(QStringLiteral("uptime_sec"), up);
            const auto settings = readKeyValueRows(*db, QStringLiteral("SELECT name, setting FROM pg_settings"), cancel,
                                                   warnings, quesail::trText(QStringLiteral("系统参数")), &cancelled);
            if (cancelled) { snap.cancelled = true; return snap; }
            auto result = buildPostgresDashboardSnapshot(counters, settings, previousCounters, nowUtcMs, version, latencyMs);
            result.warnings = warnings;
            return result;
        }

        if (profile.driver == K::Dameng) {
            QStringList warnings;
            QHash<QString, double> counters;
            const auto sysstat = readKeyValueRows(
                *db,
                QStringLiteral("SELECT NAME, CAST(STAT_VAL AS VARCHAR(64)) FROM V$SYSSTAT"),
                cancel, warnings, QStringLiteral("V$SYSSTAT"), &cancelled);
            if (cancelled) { snap.cancelled = true; return snap; }
            const auto firstPositive = [&](std::initializer_list<const char *> keys) {
                for (const char *k : keys) {
                    const double v = lookupDoubleCI(sysstat, QString::fromLatin1(k), -1.0);
                    if (v >= 0.0)
                        return v;
                }
                return 0.0;
            };
            double execCount = lookupDoubleCI(sysstat, QStringLiteral("select statements")) +
                               lookupDoubleCI(sysstat, QStringLiteral("insert statements")) +
                               lookupDoubleCI(sysstat, QStringLiteral("update statements")) +
                               lookupDoubleCI(sysstat, QStringLiteral("delete statements")) +
                               lookupDoubleCI(sysstat, QStringLiteral("ddl statements"));
            if (execCount <= 0.0)
                execCount = firstPositive({"total statements", "sql executed", "execute count", "parse count"});
            double logicalReads = firstPositive({"logic read count", "session logical reads"});
            double physicalReads = firstPositive({"physical read count", "physical reads"});
            if (logicalReads <= 0.0 && physicalReads <= 0.0) {
                try {
                    const auto bp = db->execute(
                        QStringLiteral("SELECT COALESCE(SUM(N_LOGIC_READS), 0), COALESCE(SUM(N_PHY_READS), 0) FROM V$BUFFERPOOL"),
                        dashboardLimits(), cancel);
                    if (bp.error.isEmpty() && !bp.cancelled && !bp.rows.isEmpty() && bp.rows[0].size() >= 2) {
                        logicalReads = bp.rows[0][0].toDouble();
                        physicalReads = bp.rows[0][1].toDouble();
                    }
                } catch (...) {
                    // Optional buffer pool view; ignore permission errors silently.
                }
            }
            counters.insert(QStringLiteral("execute_count"), execCount);
            counters.insert(QStringLiteral("logical_reads"), logicalReads);
            counters.insert(QStringLiteral("physical_reads"), physicalReads);
            counters.insert(QStringLiteral("user_commits"), firstPositive({"transaction commit count", "user commits"}));
            counters.insert(QStringLiteral("user_rollbacks"), firstPositive({"transaction rollback count", "user rollbacks"}));

            QString sessError;
            bool sessOk = false;
            try {
                const auto sess = db->execute(
                    QStringLiteral("SELECT COUNT(*), SUM(CASE WHEN UPPER(STATE) = 'ACTIVE' THEN 1 ELSE 0 END) FROM V$SESSIONS"),
                    dashboardLimits(), cancel);
                if (sess.cancelled) { snap.cancelled = true; return snap; }
                if (sess.error.isEmpty() && !sess.rows.isEmpty() && sess.rows[0].size() >= 2) {
                    counters.insert(QStringLiteral("total_sessions"), sess.rows[0][0].toDouble());
                    counters.insert(QStringLiteral("active_sessions"), sess.rows[0][1].toDouble());
                    sessOk = true;
                } else {
                    sessError = sess.error;
                }
            } catch (const std::exception &err) {
                sessError = QString::fromUtf8(err.what());
            }
            if (!sessOk) {
                try {
                    const auto sessFallback = db->execute(
                        QStringLiteral("SELECT COUNT(*), SUM(CASE WHEN UPPER(STATUS) = 'ACTIVE' THEN 1 ELSE 0 END) FROM V$SESSION"),
                        dashboardLimits(), cancel);
                    if (sessFallback.cancelled) { snap.cancelled = true; return snap; }
                    if (sessFallback.error.isEmpty() && !sessFallback.rows.isEmpty() && sessFallback.rows[0].size() >= 2) {
                        counters.insert(QStringLiteral("total_sessions"), sessFallback.rows[0][0].toDouble());
                        counters.insert(QStringLiteral("active_sessions"), sessFallback.rows[0][1].toDouble());
                        sessOk = true;
                    } else if (!sessFallback.error.isEmpty()) {
                        sessError = sessFallback.error;
                    }
                } catch (const std::exception &err) {
                    sessError = QString::fromUtf8(err.what());
                }
            }
            if (!sessOk && !sessError.isEmpty())
                warnings.push_back(quesail::trText(QStringLiteral("会话视图读取受限：%1")).arg(sessError));

            double up = querySingleScalar(
                *db, QStringLiteral("SELECT DATEDIFF(SS, START_TIME, SYSDATE) FROM V$INSTANCE"), cancel);
            if (up < 0.0)
                up = querySingleScalar(
                    *db, QStringLiteral("SELECT ROUND((SYSDATE - START_TIME) * 86400) FROM V$INSTANCE"), cancel);
            if (up < 0.0)
                up = querySingleScalar(
                    *db, QStringLiteral("SELECT ROUND((SYSDATE - STARTUP_TIME) * 86400) FROM V$INSTANCE"), cancel);
            counters.insert(QStringLiteral("uptime_sec"), up);

            const auto params = readKeyValueRows(
                *db, QStringLiteral("SELECT NAME, VALUE FROM V$PARAMETER"), cancel, warnings,
                quesail::trText(QStringLiteral("系统参数")), &cancelled);
            if (cancelled) { snap.cancelled = true; return snap; }
            auto result = buildOracleDashboardSnapshot(counters, params, previousCounters, nowUtcMs, version, latencyMs);
            result.warnings = warnings;
            return result;
        }

        if (isOracleDashboardDialect(profile.driver)) {
            QStringList warnings;
            QHash<QString, double> counters;
            const auto sysstat = readKeyValueRows(
                *db,
                QStringLiteral("SELECT name, value FROM v$sysstat WHERE name IN "
                               "('execute count','session logical reads','physical reads','user commits','user rollbacks')"),
                cancel, warnings, QStringLiteral("V$SYSSTAT"), &cancelled);
            if (cancelled) { snap.cancelled = true; return snap; }
            counters.insert(QStringLiteral("execute_count"), parseDouble(sysstat, QStringLiteral("execute count")));
            counters.insert(QStringLiteral("logical_reads"), parseDouble(sysstat, QStringLiteral("session logical reads")));
            counters.insert(QStringLiteral("physical_reads"), parseDouble(sysstat, QStringLiteral("physical reads")));
            counters.insert(QStringLiteral("user_commits"), parseDouble(sysstat, QStringLiteral("user commits")));
            counters.insert(QStringLiteral("user_rollbacks"), parseDouble(sysstat, QStringLiteral("user rollbacks")));
            try {
                const auto sess = db->execute(
                    QStringLiteral("SELECT COUNT(*), SUM(CASE WHEN status = 'ACTIVE' THEN 1 ELSE 0 END) FROM v$session"),
                    dashboardLimits(), cancel);
                if (!sess.error.isEmpty())
                    warnings.push_back(quesail::trText(QStringLiteral("会话视图读取受限：%1")).arg(sess.error));
                else if (!sess.rows.isEmpty() && sess.rows[0].size() >= 2) {
                    counters.insert(QStringLiteral("total_sessions"), sess.rows[0][0].toDouble());
                    counters.insert(QStringLiteral("active_sessions"), sess.rows[0][1].toDouble());
                }
            } catch (const std::exception &err) {
                warnings.push_back(quesail::trText(QStringLiteral("会话视图读取失败：%1")).arg(QString::fromUtf8(err.what())));
            }
            const double up = querySingleScalar(
                *db, QStringLiteral("SELECT ROUND((SYSDATE - startup_time) * 86400) FROM v$instance"), cancel);
            counters.insert(QStringLiteral("uptime_sec"), up);
            const auto params = readKeyValueRows(
                *db, QStringLiteral("SELECT name, value FROM v$parameter"), cancel, warnings,
                quesail::trText(QStringLiteral("系统参数")), &cancelled);
            if (cancelled) { snap.cancelled = true; return snap; }
            auto result = buildOracleDashboardSnapshot(counters, params, previousCounters, nowUtcMs, version, latencyMs);
            result.warnings = warnings;
            return result;
        }

        if (profile.driver == K::SQLServer) {
            QStringList warnings;
            QStringList perfWarnings;
            QHash<QString, double> counters;
            const auto perf = readKeyValueRows(
                *db,
                QStringLiteral("SELECT counter_name, cntr_value FROM sys.dm_os_performance_counters "
                               "WHERE counter_name IN ('Batch Requests/sec','Logins/sec','Page reads/sec',"
                               "'Page writes/sec','Lock Waits/sec','User Connections',"
                               "'Buffer cache hit ratio','Buffer cache hit ratio base')"),
                cancel, perfWarnings, quesail::trText(QStringLiteral("性能计数器")), &cancelled);
            if (cancelled) { snap.cancelled = true; return snap; }

            const QString joinedPerfWarn = perfWarnings.join(QLatin1Char(' '));
            const bool perfPermissionDenied =
                perf.isEmpty() &&
                (joinedPerfWarn.contains(QStringLiteral("VIEW SERVER"), Qt::CaseInsensitive) ||
                 joinedPerfWarn.contains(QStringLiteral("permission was denied"), Qt::CaseInsensitive));

            bool basicMode = false;
            if (perfPermissionDenied) {
                try {
                    const auto basic = db->execute(
                        QStringLiteral("SELECT CAST(@@CONNECTIONS AS BIGINT), "
                                       "CAST(@@PACK_RECEIVED AS BIGINT), "
                                       "CAST(@@PACK_SENT AS BIGINT), "
                                       "CAST(@@TOTAL_READ AS BIGINT), "
                                       "CAST(@@TOTAL_WRITE AS BIGINT), "
                                       "CAST(@@TOTAL_ERRORS AS BIGINT), "
                                       "CAST(SERVERPROPERTY('ProductVersion') AS NVARCHAR(128)), "
                                       "CAST(SERVERPROPERTY('Edition') AS NVARCHAR(128))"),
                        dashboardLimits(), cancel);
                    if (basic.cancelled) { snap.cancelled = true; return snap; }
                    if (basic.error.isEmpty() && !basic.rows.isEmpty() && basic.rows[0].size() >= 8) {
                        basicMode = true;
                        counters.insert(QStringLiteral("basic_mode"), 1.0);
                        counters.insert(QStringLiteral("total_connections"), basic.rows[0][0].toDouble());
                        counters.insert(QStringLiteral("pack_received"), basic.rows[0][1].toDouble());
                        counters.insert(QStringLiteral("pack_sent"), basic.rows[0][2].toDouble());
                        counters.insert(QStringLiteral("total_read"), basic.rows[0][3].toDouble());
                        counters.insert(QStringLiteral("total_write"), basic.rows[0][4].toDouble());
                        counters.insert(QStringLiteral("total_errors"), basic.rows[0][5].toDouble());
                        if (version.isEmpty()) {
                            const QString prodVer = basic.rows[0][6].toString().trimmed();
                            if (!prodVer.isEmpty())
                                version = prodVer;
                        }
                        warnings.push_back(quesail::trText(QStringLiteral(
                            "当前账号缺少 VIEW SERVER PERFORMANCE STATE 权限，已切换为基础指标模式（授权后可查看批处理/缓存命中率/锁等待）。")));
                    }
                } catch (...) {
                    basicMode = false;
                }
            }

            if (!basicMode) {
                warnings.append(perfWarnings);
                counters.insert(QStringLiteral("batch_requests"), lookupDoubleCI(perf, QStringLiteral("Batch Requests/sec")));
                counters.insert(QStringLiteral("logins"), lookupDoubleCI(perf, QStringLiteral("Logins/sec")));
                counters.insert(QStringLiteral("page_reads"), lookupDoubleCI(perf, QStringLiteral("Page reads/sec")));
                counters.insert(QStringLiteral("page_writes"), lookupDoubleCI(perf, QStringLiteral("Page writes/sec")));
                counters.insert(QStringLiteral("lock_waits"), lookupDoubleCI(perf, QStringLiteral("Lock Waits/sec")));
                counters.insert(QStringLiteral("user_connections"), lookupDoubleCI(perf, QStringLiteral("User Connections")));
                const double hitNum = lookupDoubleCI(perf, QStringLiteral("Buffer cache hit ratio"));
                const double hitBase = lookupDoubleCI(perf, QStringLiteral("Buffer cache hit ratio base"));
                counters.insert(QStringLiteral("buffer_hit_ratio"), hitBase > 0.0 ? (hitNum / hitBase) * 100.0 : -1.0);
                const double activeReqs = querySingleScalar(
                    *db, QStringLiteral("SELECT COUNT(*) FROM sys.dm_exec_requests WHERE session_id > 50"), cancel);
                if (activeReqs >= 0.0)
                    counters.insert(QStringLiteral("active_requests"), activeReqs);
            }

            double up = querySingleScalar(
                *db, QStringLiteral("SELECT DATEDIFF(SECOND, sqlserver_start_time, GETDATE()) FROM sys.dm_os_sys_info"), cancel);
            if (up < 0.0)
                up = querySingleScalar(
                    *db, QStringLiteral("SELECT DATEDIFF(SECOND, create_date, GETDATE()) FROM sys.databases WHERE name = 'tempdb'"), cancel);
            counters.insert(QStringLiteral("uptime_sec"), up);

            const auto configs = readKeyValueRows(
                *db, QStringLiteral("SELECT name, CAST(value_in_use AS NVARCHAR(128)) FROM sys.configurations"),
                cancel, warnings, quesail::trText(QStringLiteral("系统配置")), &cancelled);
            if (cancelled) { snap.cancelled = true; return snap; }
            auto result = buildSqlServerDashboardSnapshot(counters, configs, previousCounters, nowUtcMs, version, latencyMs);
            result.warnings = warnings;
            return result;
        }

        if (profile.driver == K::ClickHouse) {
            QStringList warnings;
            QHash<QString, double> metrics;
            QHash<QString, QString> rawVars;
            const auto mRows = readKeyValueRows(*db, QStringLiteral("SELECT metric, toString(value) FROM system.metrics"),
                                                cancel, warnings, QStringLiteral("system.metrics"), &cancelled);
            for (auto it = mRows.cbegin(); it != mRows.cend(); ++it) {
                rawVars.insert(it.key(), it.value());
                bool ok = false;
                const double v = it.value().toDouble(&ok);
                if (ok)
                    metrics.insert(QStringLiteral("m_") + it.key(), v);
            }
            const auto eRows = readKeyValueRows(*db, QStringLiteral("SELECT event, toString(value) FROM system.events"),
                                                cancel, warnings, QStringLiteral("system.events"), &cancelled);
            for (auto it = eRows.cbegin(); it != eRows.cend(); ++it) {
                rawVars.insert(it.key(), it.value());
                bool ok = false;
                const double v = it.value().toDouble(&ok);
                if (ok)
                    metrics.insert(QStringLiteral("ev_") + it.key(), v);
            }
            metrics.insert(QStringLiteral("uptime_sec"), querySingleScalar(*db, QStringLiteral("SELECT uptime()"), cancel));
            auto result = buildClickHouseDashboardSnapshot(metrics, rawVars, previousCounters, nowUtcMs, version, latencyMs);
            result.warnings = warnings;
            return result;
        }

        if (isCqlFamily(profile.driver))
            return collectCassandraDashboardSnapshot(*db, profile, previousCounters, nowUtcMs, version, latencyMs, cancel);

        if (profile.driver == K::SQLite || usesRemoteSqliteDialect(profile.driver)) {
            QHash<QString, QString> pragmas;
            const QStringList keys = {
                QStringLiteral("page_count"), QStringLiteral("page_size"),
                QStringLiteral("freelist_count"), QStringLiteral("cache_size"),
                QStringLiteral("journal_mode"), QStringLiteral("synchronous"),
                QStringLiteral("foreign_keys"), QStringLiteral("encoding"),
                QStringLiteral("temp_store"), QStringLiteral("user_version"),
                QStringLiteral("application_id"), QStringLiteral("busy_timeout"),
                QStringLiteral("auto_vacuum"), QStringLiteral("locking_mode"),
            };
            for (const QString &k : keys) {
                const QString val = querySingleString(*db, QStringLiteral("PRAGMA ") + k, cancel);
                if (!val.isEmpty())
                    pragmas.insert(k, val);
            }
            const double pageCount = lookupDoubleCI(pragmas, QStringLiteral("page_count"));
            const double pageSize = lookupDoubleCI(pragmas, QStringLiteral("page_size"));
            const double freelist = lookupDoubleCI(pragmas, QStringLiteral("freelist_count"));
            const double dbBytes = pageCount * pageSize;
            const double tableCount = querySingleScalar(
                *db, QStringLiteral("SELECT COUNT(*) FROM sqlite_master WHERE type='table' AND name NOT LIKE 'sqlite_%'"), cancel);
            const double indexCount = querySingleScalar(
                *db, QStringLiteral("SELECT COUNT(*) FROM sqlite_master WHERE type='index'"), cancel);
            if (version.isEmpty())
                version = querySingleString(*db, QStringLiteral("SELECT sqlite_version()"), cancel);

            snap.serverVersion = version.isEmpty() ? QStringLiteral("SQLite") : (QStringLiteral("SQLite ") + version);
            snap.probeLatencyMs = latencyMs;
            snap.statusSectionTitle = quesail::trText(QStringLiteral("PRAGMA 配置"));
            snap.kpiCards = {
                {QStringLiteral("size"), quesail::trText(QStringLiteral("数据库大小")), formatDashboardBytes(dbBytes), {}, DashboardKpiIcon::Storage},
                {QStringLiteral("pages"), quesail::trText(QStringLiteral("总页数")), QString::number(qRound64(pageCount)), {}, DashboardKpiIcon::Storage},
                {QStringLiteral("free"), quesail::trText(QStringLiteral("空闲页数")), QString::number(qRound64(freelist)), {}, DashboardKpiIcon::SlowQuery},
                {QStringLiteral("cache"), quesail::trText(QStringLiteral("缓存配置")), pragmas.value(QStringLiteral("cache_size"), QStringLiteral("--")), {}, DashboardKpiIcon::CacheHit},
                {QStringLiteral("journal"), quesail::trText(QStringLiteral("日志模式")), pragmas.value(QStringLiteral("journal_mode"), QStringLiteral("--")), {}, DashboardKpiIcon::Transactions},
                {QStringLiteral("tables"), quesail::trText(QStringLiteral("用户表数")), tableCount >= 0 ? QString::number(qRound64(tableCount)) : QStringLiteral("--"), {}, DashboardKpiIcon::Qps},
                {QStringLiteral("indexes"), quesail::trText(QStringLiteral("索引数")), indexCount >= 0 ? QString::number(qRound64(indexCount)) : QStringLiteral("--"), {}, DashboardKpiIcon::Lock},
                {QStringLiteral("latency"), quesail::trText(QStringLiteral("探活延迟")), formatDashboardRate(latencyMs, DashboardUnit::Milliseconds), {}, DashboardKpiIcon::Latency},
            };
            snap.charts = {
                {QStringLiteral("latency"), quesail::trText(QStringLiteral("探活延迟")), DashboardUnit::Milliseconds,
                 {{QStringLiteral("rtt"), QStringLiteral("RTT"), latencyMs, 0}}},
                {QStringLiteral("size"), quesail::trText(QStringLiteral("数据库体积")), DashboardUnit::Bytes,
                 {{QStringLiteral("bytes"), quesail::trText(QStringLiteral("大小")), dbBytes, 1}}},
            };
            snap.statusVariables = sortedVariables(pragmas);
            snap.nextCounters.capturedAtUtcMs = nowUtcMs;
            return snap;
        }

        if (profile.driver == K::DuckDb) {
            QStringList warnings;
            const auto settings = readKeyValueRows(
                *db, QStringLiteral("SELECT name, value FROM duckdb_settings()"),
                cancel, warnings, quesail::trText(QStringLiteral("系统设置")), &cancelled);
            const double memUsed = querySingleScalar(
                *db, QStringLiteral("SELECT COALESCE(SUM(memory_usage_bytes), 0) FROM duckdb_memory()"), cancel);
            const double tblCount = querySingleScalar(
                *db, QStringLiteral("SELECT COUNT(*) FROM information_schema.tables WHERE table_schema NOT IN ('pg_catalog','information_schema')"), cancel);
            const QString dbSizeStr = querySingleString(
                *db, QStringLiteral("SELECT total_blocks * block_size FROM pragma_database_size() LIMIT 1"), cancel);
            const double dbBytes = dbSizeStr.toDouble();
            snap.serverVersion = version.isEmpty() ? QStringLiteral("DuckDB") : version;
            snap.probeLatencyMs = latencyMs;
            snap.statusSectionTitle = quesail::trText(QStringLiteral("系统设置"));
            snap.warnings = warnings;
            snap.kpiCards = {
                {QStringLiteral("mem"), quesail::trText(QStringLiteral("内存占用")), formatDashboardBytes(qMax(0.0, memUsed)), {}, DashboardKpiIcon::Storage},
                {QStringLiteral("size"), quesail::trText(QStringLiteral("数据库大小")), formatDashboardBytes(qMax(0.0, dbBytes)), {}, DashboardKpiIcon::Storage},
                {QStringLiteral("tables"), quesail::trText(QStringLiteral("用户表数")), tblCount >= 0 ? QString::number(qRound64(tblCount)) : QStringLiteral("--"), {}, DashboardKpiIcon::Qps},
                {QStringLiteral("latency"), quesail::trText(QStringLiteral("探活延迟")), formatDashboardRate(latencyMs, DashboardUnit::Milliseconds), {}, DashboardKpiIcon::Latency},
            };
            snap.charts = {
                {QStringLiteral("latency"), quesail::trText(QStringLiteral("探活延迟")), DashboardUnit::Milliseconds,
                 {{QStringLiteral("rtt"), QStringLiteral("RTT"), latencyMs, 0}}},
                {QStringLiteral("mem"), quesail::trText(QStringLiteral("内存占用")), DashboardUnit::Bytes,
                 {{QStringLiteral("mem"), quesail::trText(QStringLiteral("内存")), qMax(0.0, memUsed), 1}}},
            };
            snap.statusVariables = sortedVariables(settings);
            snap.nextCounters.capturedAtUtcMs = nowUtcMs;
            return snap;
        }

        if (profile.driver == K::Firebird) {
            return collectFirebirdServerDashboard(*db, profile, version, latencyMs, nowUtcMs, cancel);
        }

        // Generic RDBMS fallback (H2, HSQLDB, Derby, Db2, Firebird, SAP HANA, Informix, Snowflake, Trino, Presto, CustomJdbc, etc.)
        QStringList warnings;
        QHash<QString, QString> sysVars;
        double activeSessions = -1.0;
        if (isH2Family(profile.driver)) {
            sysVars = readKeyValueRows(*db, QStringLiteral("SELECT SETTING_NAME, SETTING_VALUE FROM INFORMATION_SCHEMA.SETTINGS"),
                                       cancel, warnings, quesail::trText(QStringLiteral("系统设置")), &cancelled);
            activeSessions = querySingleScalar(*db, QStringLiteral("SELECT COUNT(*) FROM INFORMATION_SCHEMA.SESSIONS"), cancel);
        } else if (profile.driver == K::Firebird) {
            activeSessions = querySingleScalar(*db, QStringLiteral("SELECT COUNT(*) FROM MON$ATTACHMENTS"), cancel);
        } else if (profile.driver == K::Db2) {
            sysVars = readKeyValueRows(*db, QStringLiteral("SELECT NAME, VALUE FROM SYSIBMADM.DBCFG"),
                                       cancel, warnings, quesail::trText(QStringLiteral("数据库配置")), &cancelled);
        }
        const double tblCount = querySingleScalar(
            *db, QStringLiteral("SELECT COUNT(*) FROM information_schema.tables"), cancel);

        snap.serverVersion = version.isEmpty() ? databaseKindName(profile.driver) : version;
        snap.probeLatencyMs = latencyMs;
        snap.warnings = warnings;
        snap.statusSectionTitle = quesail::trText(QStringLiteral("系统变量"));
        snap.kpiCards = {
            {QStringLiteral("latency"), quesail::trText(QStringLiteral("探活延迟")), formatDashboardRate(latencyMs, DashboardUnit::Milliseconds), {}, DashboardKpiIcon::Latency},
            {QStringLiteral("conns"), quesail::trText(QStringLiteral("活跃会话")), activeSessions >= 0 ? QString::number(qRound64(activeSessions)) : QStringLiteral("--"), {}, DashboardKpiIcon::Connections},
            {QStringLiteral("tables"), quesail::trText(QStringLiteral("可见表数")), tblCount >= 0 ? QString::number(qRound64(tblCount)) : QStringLiteral("--"), {}, DashboardKpiIcon::Qps},
            {QStringLiteral("vars"), quesail::trText(QStringLiteral("可读参数")), QString::number(sysVars.size()), {}, DashboardKpiIcon::Storage},
        };
        snap.charts = {
            {QStringLiteral("latency"), quesail::trText(QStringLiteral("探活延迟")), DashboardUnit::Milliseconds,
             {{QStringLiteral("rtt"), QStringLiteral("RTT"), latencyMs, 0}}},
        };
        if (activeSessions >= 0) {
            snap.charts.push_back({QStringLiteral("sess"), quesail::trText(QStringLiteral("活跃会话")), DashboardUnit::Number,
                                   {{QStringLiteral("sess"), quesail::trText(QStringLiteral("会话")), activeSessions, 1}}});
        }
        snap.statusVariables = sortedVariables(sysVars);
        snap.nextCounters.capturedAtUtcMs = nowUtcMs;
        return snap;
    } catch (const std::exception &err) {
        snap.error = QString::fromUtf8(err.what());
        return snap;
    }
}

} // namespace quesail
