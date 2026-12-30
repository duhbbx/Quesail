// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "cancellation.hpp"
#include "types.hpp"

#include <QString>
#include <QStringList>

namespace quesail {

enum class TransportTestKind {
    Ssh,
    Ssl,
    HttpTunnel,
    HttpTunnelProxy,
    NetworkProxy
};

enum class TlsProbeMode {
    DirectTls,
    PostgresStartTls,
    MySqlStartTls,
    LocalPreflightOnly
};

struct SslLocalCheckResult {
    bool ok = true;
    QString summary;
    QStringList details;
    QStringList warnings;
    QString error;
};

struct TransportTestResult {
    bool ok = false;
    bool cancelled = false;
    qint64 elapsedMs = 0;
    QString summary;
    QString detail;
    QString error;
    QString sshHostKey;
    QString sshFingerprint;
    bool sshHostKeyMismatch = false;
    int sshHostKeyHop = -1;
};

TlsProbeMode resolveTlsProbeMode(const ConnectionProfile &profile);
SslLocalCheckResult inspectLocalSslConfiguration(const ConnectionProfile &profile);
TransportTestResult testSshTransport(const ConnectionProfile &profile,
                                     const Cancellation &cancel,
                                     bool probeTargetEndpoint = true);
TransportTestResult testSslTransport(const ConnectionProfile &profile,
                                     const Cancellation &cancel);
TransportTestResult testHttpTunnelTransport(const ConnectionProfile &profile,
                                            const Cancellation &cancel);
TransportTestResult testHttpTunnelProxyTransport(const ConnectionProfile &profile,
                                                 const Cancellation &cancel);
TransportTestResult testNetworkProxyTransport(const ConnectionProfile &profile,
                                              const Cancellation &cancel);

} // namespace quesail
