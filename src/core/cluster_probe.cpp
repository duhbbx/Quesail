// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/cluster_probe.hpp"

#include "quesail/cluster_broadcast.hpp"
#include "quesail/i18n.hpp"

#include <QElapsedTimer>
#include <QStringList>
#include <atomic>
#include <cstdint>
#include <exception>
#include <thread>
#include <vector>

namespace quesail {
namespace {

bool isTrueText(const QString &v) {
    const QString l = v.trimmed().toLower();
    return l == QLatin1String("t") || l == QLatin1String("true") || l == QLatin1String("1") || l == QLatin1String("yes");
}

} // namespace

QString buildQuickRoleProbeSql(DatabaseKind kind) {
    switch (kind) {
    case DatabaseKind::MySQL:
    case DatabaseKind::CustomMySql:
    case DatabaseKind::MariaDB:
    case DatabaseKind::PolarDbMySql:
    case DatabaseKind::PolarDbX:
    case DatabaseKind::PolarDbXStandard:
    case DatabaseKind::GreatSql:
    case DatabaseKind::GoldenDb:
    case DatabaseKind::TdSql:
        return QStringLiteral("SELECT @@read_only, @@super_read_only");
    case DatabaseKind::Dameng:
        return QStringLiteral("SELECT ROLE$, MODE$ FROM V$INSTANCE");
    case DatabaseKind::Oracle:
    case DatabaseKind::YashanDb:
        return QStringLiteral("SELECT DATABASE_ROLE FROM V$DATABASE");
    case DatabaseKind::SQLServer:
        return QStringLiteral("SELECT SERVERPROPERTY('IsHadrEnabled'), DATABASEPROPERTYEX(DB_NAME(), 'Updateability')");
    case DatabaseKind::Redis:
    case DatabaseKind::Valkey:
    case DatabaseKind::AliyunTair:
        return QStringLiteral("INFO replication");
    case DatabaseKind::ClickHouse:
        return QStringLiteral("SELECT version()");
    case DatabaseKind::Doris:
    case DatabaseKind::StarRocks:
    case DatabaseKind::SelectDb:
        return QStringLiteral("SELECT 1");
    case DatabaseKind::OceanBase:
    case DatabaseKind::OceanBaseOracle:
        return QStringLiteral("SELECT 1");
    case DatabaseKind::TiDB:
        return QStringLiteral("SELECT TIDB_VERSION()");
    default:
        return QStringLiteral("SELECT pg_is_in_recovery()");
    }
}

QString parseQuickRoleProbeResult(DatabaseKind kind, const QueryResult &res) {
    if (res.rows.isEmpty() || res.rows.first().isEmpty())
        return QStringLiteral("Online");
    const auto &row = res.rows.first();
    switch (kind) {
    case DatabaseKind::MySQL:
    case DatabaseKind::CustomMySql:
    case DatabaseKind::MariaDB:
    case DatabaseKind::PolarDbMySql:
    case DatabaseKind::PolarDbX:
    case DatabaseKind::PolarDbXStandard:
    case DatabaseKind::GreatSql:
    case DatabaseKind::GoldenDb:
    case DatabaseKind::TdSql: {
        const bool ro = isTrueText(row.value(0).toString()) ||
                        (int(row.size()) > 1 && isTrueText(row.value(1).toString()));
        return ro ? QStringLiteral("Replica (Read-Only)") : QStringLiteral("Primary (Writable)");
    }
    case DatabaseKind::Dameng: {
        const QString role = row.value(0).toString().trimmed();
        const QString mode = int(row.size()) > 1 ? row.value(1).toString().trimmed() : QString{};
        return role.isEmpty() ? mode : role;
    }
    case DatabaseKind::Oracle:
    case DatabaseKind::YashanDb:
        return row.value(0).toString().trimmed();
    case DatabaseKind::SQLServer: {
        const bool hadr = isTrueText(row.value(0).toString());
        const QString upd = int(row.size()) > 1 ? row.value(1).toString().trimmed() : QString{};
        if (hadr)
            return upd.compare(QLatin1String("READ_ONLY"), Qt::CaseInsensitive) == 0
                ? QStringLiteral("AG Secondary") : QStringLiteral("AG Primary");
        return upd.isEmpty() ? QStringLiteral("Standalone") : upd;
    }
    case DatabaseKind::Redis:
    case DatabaseKind::Valkey:
    case DatabaseKind::AliyunTair: {
        for (const auto &r : res.rows) {
            const QString txt = r.value(0).toString();
            for (const QString &line : txt.split(QLatin1Char('\n'), Qt::SkipEmptyParts)) {
                const QString t = line.trimmed();
                if (t.startsWith(QLatin1String("role:")))
                    return t.mid(5).trimmed();
            }
        }
        return QStringLiteral("Online");
    }
    case DatabaseKind::ClickHouse:
    case DatabaseKind::Doris:
    case DatabaseKind::StarRocks:
    case DatabaseKind::SelectDb:
    case DatabaseKind::OceanBase:
    case DatabaseKind::OceanBaseOracle:
    case DatabaseKind::TiDB:
        return QStringLiteral("Online");
    default:
        return isTrueText(row.value(0).toString()) ? QStringLiteral("Standby") : QStringLiteral("Primary");
    }
}

ClusterSeedProbeSummary probeClusterSeeds(const ConnectionProfile &profile,
                                          const Cancellation &cancel,
                                          int maxConcurrency) {
    ClusterSeedProbeSummary summary;
    const auto targets = resolveGenericClusterTargets(profile);
    if (targets.isEmpty())
        return summary;

    QElapsedTimer totalTimer;
    totalTimer.start();
    const int n = int(targets.size());
    summary.nodes.resize(n);
    std::atomic<int> nextIdx{0};
    const int workers = qBound(1, qMin(maxConcurrency, n), 8);
    const QString roleSql = buildQuickRoleProbeSql(profile.driver);

    std::vector<std::thread> pool;
    pool.reserve(std::size_t(workers));
    for (int w = 0; w < workers; ++w) {
        pool.emplace_back([&]() {
            while (true) {
                if (cancel && cancel->load())
                    break;
                const int idx = nextIdx.fetch_add(1);
                if (idx >= n)
                    break;
                const auto &target = targets.at(idx);
                ClusterSeedProbeOutcome out;
                out.label = target.label;
                out.endpoint = target.host + QLatin1Char(':') + QString::number(target.port);

                QElapsedTimer timer;
                timer.start();
                try {
                    auto scoped = target.profile;
                    scoped.advanced.initialSql.clear();
                    scoped.advanced.connectTimeout = qBound(1, scoped.advanced.connectTimeout, 10);
                    auto db = connectDatabase(scoped);
                    out.latencyMs = timer.elapsed();
                    out.online = true;
                    out.version = db->serverVersion();
                    const auto qres = db->execute(roleSql, {8, 64 * 1024, 2048}, cancel);
                    if (qres.error.isEmpty())
                        out.role = parseQuickRoleProbeResult(profile.driver, qres);
                    else
                        out.role = QStringLiteral("Online");
                } catch (const std::exception &ex) {
                    out.latencyMs = timer.elapsed();
                    out.online = false;
                    out.error = QString::fromUtf8(ex.what());
                }
                summary.nodes[idx] = std::move(out);
            }
        });
    }
    for (auto &t : pool)
        t.join();

    summary.cancelled = cancel && cancel->load();
    summary.totalDurationMs = totalTimer.elapsed();
    for (const auto &node : summary.nodes) {
        if (node.endpoint.isEmpty())
            continue;
        if (node.online)
            ++summary.onlineCount;
        else
            ++summary.offlineCount;
    }
    return summary;
}

QString formatClusterProbeReport(const ClusterSeedProbeSummary &summary) {
    QStringList lines;
    lines.append(trText(QStringLiteral("集群种子探测结果（在线 %1 / 离线 %2 · 总耗时 %3 ms）"))
                     .arg(summary.onlineCount).arg(summary.offlineCount).arg(summary.totalDurationMs));
    for (const auto &n : summary.nodes) {
        if (n.endpoint.isEmpty())
            continue;
        if (n.online)
            lines.append(QStringLiteral("  [OK] %1 | %2 | %3 ms | %4").arg(n.endpoint, n.role).arg(n.latencyMs).arg(n.version));
        else
            lines.append(QStringLiteral("  [FAIL] %1 | %2 ms | %3").arg(n.endpoint).arg(n.latencyMs).arg(n.error));
    }
    return lines.join(QLatin1Char('\n'));
}

} // namespace quesail
