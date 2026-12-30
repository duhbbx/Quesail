// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/cluster_ssh_telemetry.hpp"

#include "quesail/i18n.hpp"
#include "quesail/sftp_sync_ops.hpp"
#include "quesail/ssh_session.hpp"

#include <QSet>
#include <atomic>
#include <cstdint>
#include <exception>
#include <thread>
#include <vector>

namespace quesail {

QVector<ClusterHostOsTelemetry> fetchClusterHostsSshTelemetry(
    const ConnectionProfile &baseProfile,
    const QStringList &hosts,
    const Cancellation &cancel,
    int maxConcurrency) {
    QVector<ClusterHostOsTelemetry> out;
    if (!baseProfile.ssh.enabled) {
        ClusterHostOsTelemetry item;
        item.host = baseProfile.host;
        item.error = trText(QStringLiteral("请先在连接属性中配置 SSH 隧道凭据"));
        out.push_back(item);
        return out;
    }

    QStringList uniqueHosts;
    QSet<QString> seen;
    for (const QString &h : hosts) {
        const QString t = h.trimmed();
        if (t.isEmpty() || seen.contains(t.toLower()))
            continue;
        seen.insert(t.toLower());
        uniqueHosts.append(t);
    }
    if (uniqueHosts.isEmpty() && !baseProfile.ssh.host.trimmed().isEmpty())
        uniqueHosts.append(baseProfile.ssh.host.trimmed());
    if (uniqueHosts.isEmpty())
        return out;

    const int n = int(uniqueHosts.size());
    out.resize(n);
    std::atomic<int> nextIdx{0};
    const int workers = qBound(1, qMin(maxConcurrency, n), 6);
    const QString probeCmd = linuxTelemetryProbeCommand();

    std::vector<std::thread> pool;
    pool.reserve(std::size_t(workers));
    for (int w = 0; w < workers; ++w) {
        pool.emplace_back([&]() {
            SshSessionPool sshPool;
            while (true) {
                if (cancel && cancel->load())
                    break;
                const int idx = nextIdx.fetch_add(1);
                if (idx >= n)
                    break;
                const QString targetHost = uniqueHosts.at(idx);
                ClusterHostOsTelemetry row;
                row.host = targetHost;
                try {
                    ConnectionProfile sshProf = baseProfile;
                    sshProf.driver = DatabaseKind::Ssh;
                    sshProf.ssh.enabled = true;
                    sshProf.ssh.host = (n == 1 && !baseProfile.ssh.host.trimmed().isEmpty())
                        ? baseProfile.ssh.host.trimmed()
                        : targetHost;
                    const auto exec = sshPool.execCommand(sshProf, probeCmd, cancel, 64 * 1024);
                    if (exec.cancelled) {
                        row.error = trText(QStringLiteral("操作已取消"));
                    } else if (exec.exitStatus != 0 && exec.stdoutText.isEmpty()) {
                        row.error = exec.stderrText.trimmed();
                    } else {
                        const auto snap = parseLinuxTelemetryOutput(exec.stdoutText);
                        if (!snap.valid) {
                            row.error = trText(QStringLiteral("无法解析宿主机资源输出"));
                        } else {
                            row.succeeded = true;
                            row.cpuPercent = snap.cpuPercent;
                            if (snap.memTotalMb > 0.0) {
                                row.memUsedPct = (snap.memUsedMb / snap.memTotalMb) * 100.0;
                                row.memSummary = QStringLiteral("%1 / %2 MB (%3%)")
                                    .arg(snap.memUsedMb, 0, 'f', 0)
                                    .arg(snap.memTotalMb, 0, 'f', 0)
                                    .arg(row.memUsedPct, 0, 'f', 1);
                            }
                            if (snap.diskTotalGb > 0.0) {
                                const double pct = (snap.diskUsedGb / snap.diskTotalGb) * 100.0;
                                row.diskSummary = QStringLiteral("%1 / %2 GB (%3%)")
                                    .arg(snap.diskUsedGb, 0, 'f', 1)
                                    .arg(snap.diskTotalGb, 0, 'f', 1)
                                    .arg(pct, 0, 'f', 1);
                            }
                            row.loadSummary = QStringLiteral("%1 / %2")
                                .arg(snap.load1, 0, 'f', 2)
                                .arg(snap.load5, 0, 'f', 2);
                        }
                    }
                } catch (const std::exception &ex) {
                    row.error = QString::fromUtf8(ex.what());
                }
                out[idx] = std::move(row);
            }
        });
    }
    for (auto &t : pool)
        t.join();
    return out;
}

} // namespace quesail
