// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/ssh_tunnel.hpp"

#include <QByteArray>
#include <QJsonObject>
#include <QMetaType>
#include <QString>
#include <QStringList>
#include <QVector>
#include <functional>
#include <memory>

namespace quesail {

/// Visibility scope for a reusable SSH network profile.
enum class SshProfileScope {
    Global,
    WorkspaceProject
};

/// Non-secret, reusable SSH tunnel and bastion configuration profile.
struct SshNetworkProfile {
    QString id;
    QString name;
    QString sshHost;
    int sshPort = 22;
    QString sshUser;
    SshAuthentication authMode = SshAuthentication::PublicKey;
    QString privateKeyPath;
    QString jumpHosts;
    QString proxyCommand;
    quint16 fixedLocalPort = 0;
    bool useCompression = false;
    int keepAliveIntervalSec = 15;
    int connectTimeoutSec = 15;
    bool bypassHostKeyVerification = false;
    SshProfileScope scope = SshProfileScope::Global;
    QString updatedAtUtcIso;

    bool operator==(const SshNetworkProfile &other) const;
    bool operator!=(const SshNetworkProfile &other) const { return !(*this == other); }
};

/// Serializes an SSH network profile to JSON, explicitly omitting any secret keys.
QJsonObject serializeSshNetworkProfile(const SshNetworkProfile &profile);

/// Parses an SSH network profile from JSON, ignoring any password or passphrase fields.
SshNetworkProfile parseSshNetworkProfile(const QJsonObject &obj, QString *error = nullptr);

/// Loads SSH network profiles from a JSON file (missing file yields empty list and true).
bool loadSshNetworkProfiles(const QString &filePath,
                            QVector<SshNetworkProfile> &out,
                            QString *error = nullptr);

/// Atomically persists SSH network profiles to a JSON file without storing any secrets.
bool saveSshNetworkProfiles(const QString &filePath,
                            const QVector<SshNetworkProfile> &profiles,
                            QString *error = nullptr);

/// Applies a reusable SSH network profile onto a target database ConnectionProfile.
ConnectionProfile applySshNetworkProfile(const SshNetworkProfile &netProfile,
                                           ConnectionProfile connection);

/// Canonical isolation key governing whether two connections may share one SSH tunnel.
struct SshTunnelShareKey {
    QString canonicalKey;
};

/// Computes the strict tunnel share key for a connection profile.
/// Tunnels are shared only when SSH host/port/user/auth/key/credentials/jumps/proxyCommand/
/// compression/host-key policy and target host/port all match identically.
SshTunnelShareKey computeSshTunnelShareKey(const ConnectionProfile &profile);

/// Reference-counted, thread-safe pool of shared SSH port-forwarding tunnels.
class SshSharedTunnelPool {
public:
    using TunnelOpener =
        std::function<std::unique_ptr<SshTunnel>(const ConnectionProfile &, int localPort)>;

    /// RAII lease holding one reference to a pooled tunnel; releases the slot on destruction.
    class Lease {
    public:
        Lease(const Lease &) = delete;
        Lease &operator=(const Lease &) = delete;
        ~Lease();

        int localPort() const;
        bool isReused() const;
        bool active() const;

    private:
        friend class SshSharedTunnelPool;
        struct State;
        Lease(std::shared_ptr<State> state, int localPort, bool reused);
        std::shared_ptr<State> state_;
        int localPort_ = 0;
        bool reused_ = false;
    };

    explicit SshSharedTunnelPool(TunnelOpener opener = {});
    ~SshSharedTunnelPool();

    SshSharedTunnelPool(const SshSharedTunnelPool &) = delete;
    SshSharedTunnelPool &operator=(const SshSharedTunnelPool &) = delete;

    std::shared_ptr<Lease> acquire(const ConnectionProfile &profile,
                                   int requestedLocalPort = 0,
                                   QString *error = nullptr);

    int activeTunnelCount() const;
    quint64 totalAcquireCount() const;
    quint64 reusedHitCount() const;
    void clear();

private:
    struct Impl;
    std::shared_ptr<Impl> impl_;
};

/// Categorized root-cause classification for SSH tunnel connection failures.
enum class SshTunnelFailureKind {
    None,
    TcpForwardingDisabled,
    ProxyCommandMissingOrFailed,
    LocalPortAlreadyInUse,
    HostKeyMismatchOrUntrusted,
    TunnelModeConflict,
    AlgorithmNegotiationFailed,
    AuthenticationFailed,
    TimeoutOrUnreachable
};

/// Structured SSH tunnel failure diagnosis with actionable remediation steps.
struct SshTunnelFailureDiagnosis {
    SshTunnelFailureKind kind = SshTunnelFailureKind::None;
    QString title;
    QString rootCause;
    QStringList actionSteps;
    QString serverCheckCommand;
};

/// Diagnoses an SSH tunnel error, including AllowTcpForwarding=no when shell login works.
SshTunnelFailureDiagnosis diagnoseSshTunnelFailure(const QString &rawError,
                                                   bool shellLoginSucceeded = false,
                                                   int localPort = 0);

/// Returns true when both SSH tunnel and HTTP tunnel are enabled on the same connection.
bool hasSshAndHttpTunnelConflict(const ConnectionProfile &profile,
                                 QString *explanation = nullptr);

/// Recognized ZMODEM header frame kinds in interactive SSH terminal streams.
enum class ZmodemFrameKind {
    None,
    ReceiveInitZrqInit,
    SendInitZrInit,
    FinishZfin
};

/// Result of scanning a terminal byte chunk for standard ZMODEM header prefixes.
struct ZmodemDetection {
    ZmodemFrameKind kind = ZmodemFrameKind::None;
    int offset = -1;
    QString description;
};

/// Scans `chunk` for standard ZMODEM `**\x18B00`, `**\x18B01`, and `**\x18B08` prefixes.
ZmodemDetection detectZmodemSequence(const QByteArray &chunk);

/// Validated plan for streaming a file between two SSH hosts via SFTP.
struct CrossServerSftpTransferPlan {
    bool valid = false;
    QStringList preflightChecks;
    QString transferSummary;
    QString verifyHashCommand;
    QString error;
};

/// Validates endpoints and paths and builds a preflight + verification plan for cross-server SFTP.
CrossServerSftpTransferPlan buildCrossServerSftpTransferPlan(const SshNetworkProfile &source,
                                                             const QString &sourcePath,
                                                             const SshNetworkProfile &target,
                                                             const QString &targetPath,
                                                             bool verifySha256 = true);

} // namespace quesail

Q_DECLARE_METATYPE(quesail::SshProfileScope)
Q_DECLARE_METATYPE(quesail::SshNetworkProfile)
Q_DECLARE_METATYPE(quesail::SshTunnelFailureKind)
Q_DECLARE_METATYPE(quesail::ZmodemFrameKind)
