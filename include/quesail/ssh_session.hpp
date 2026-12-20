// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "ssh_tunnel.hpp"
#include <QDateTime>
#include <QHash>
#include <chrono>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>

namespace quesail {

struct SftpEntry {
    QString name;
    bool directory = false;
    bool symlink = false;
    qint64 size = -1;
    QDateTime modified;
    int permissions = -1;
};

struct SftpFileSnapshot {
    QByteArray content;
    qint64 modified = -1;
    int permissions = -1;
};

struct SftpDirectory {
    QString path;
    QVector<SftpEntry> entries;
    bool truncated = false;
};

struct SshShellOutput {
    QByteArray bytes;
    bool finished = false;
    int exitStatus = 0;
};

struct SshExecResult {
    QString stdoutText;
    QString stderrText;
    int exitStatus = -1;
    bool truncated = false;
    bool cancelled = false;
};

using SftpProgress = std::function<void(qint64)>;

class SshSession {
public:
    virtual ~SshSession() = default;
    virtual QString serverBanner() const = 0;
    virtual bool x11ForwardingActive() const { return false; }
    virtual QString x11StatusMessage() const { return {}; }
    virtual void openShell(int columns, int rows, const QString &startupCommand = {}) = 0;
    virtual void keepAlive() = 0;
    virtual void resizeShell(int columns, int rows) = 0;
    virtual void sendShell(QByteArray bytes) = 0;
    virtual SshShellOutput pollShell() = 0;
    virtual SftpDirectory list(const QString &path) = 0;
    virtual void mkdir(const QString &path) = 0;
    virtual void rename(const QString &path, const QString &destination) = 0;
    virtual void remove(const QString &path, bool directory) = 0;
    virtual void download(const QString &remote, const QString &local, const Cancellation &,
                          const SftpProgress & = {}, bool overwrite = true) = 0;
    virtual void upload(const QString &local, const QString &remote, const Cancellation &,
                        const SftpProgress & = {}) = 0;
    virtual void setPermissions(const QString &remote, int expected, int permissions) = 0;
    virtual SftpFileSnapshot readFile(const QString &remote) = 0;
    // Returns the current remote version when a concurrent edit prevents saving.
    virtual std::optional<SftpFileSnapshot> saveFile(const QString &remote, const QByteArray &content,
                                                     const std::optional<SftpFileSnapshot> &expected,
                                                     SftpFileSnapshot *savedVersion = nullptr) = 0;
    virtual bool authorizePublicKey(const QByteArray &publicKey) = 0;
    virtual void transferFile(bool upload, const QString &local, const QString &remote, bool overwrite,
                              const QString &checkpointDirectory, bool restart,
                              const Cancellation &, const SftpProgress &) = 0;
    virtual SshExecResult execCommand(const QString &command, const Cancellation &cancel,
                                      qint64 maxBytes = 1024 * 1024) = 0;
};

QString sshPublicKeyFingerprint(const QByteArray &publicKey);
bool hasSshKeychainPassphrase(const QString &privateKey);
void setSshKeychainPassphrase(const QString &privateKey, const QString &passphrase);

std::unique_ptr<SshSession> openSshSession(const ConnectionProfile &, const Cancellation &cancel = {},
                                          const std::function<void(int)> &connecting = {});

struct SshSessionPoolOptions {
    int maxIdlePerHost = 2;
    int maxTotalIdle = 16;
    int idleTimeoutMs = 180000;
    int keepAliveIntervalMs = 30000;
    using SessionFactory = std::function<std::unique_ptr<SshSession>(const ConnectionProfile &, const Cancellation &)>;
    SessionFactory factory;
};

struct SshSessionPoolStats {
    int idleSessions = 0;
    int activeLeases = 0;
    qint64 hits = 0;
    qint64 misses = 0;
    qint64 reconnects = 0;
    qint64 evictions = 0;
};

QString sshSessionPoolKey(const ConnectionProfile &profile);

class SshSessionPool final {
public:
    class Lease final {
    public:
        Lease() = default;
        Lease(const Lease &) = delete;
        Lease &operator=(const Lease &) = delete;
        Lease(Lease &&other) noexcept;
        Lease &operator=(Lease &&other) noexcept;
        ~Lease();

        SshSession *operator->() const { return session_.get(); }
        SshSession &operator*() const { return *session_; }
        explicit operator bool() const { return session_ != nullptr; }
        bool reused() const { return reused_; }
        void discard() { tainted_ = true; }

    private:
        friend class SshSessionPool;
        Lease(SshSessionPool *pool,
              QString profileId,
              QString key,
              std::unique_ptr<SshSession> session,
              std::chrono::steady_clock::time_point lastKeepAlive,
              quint64 clearGeneration,
              quint64 profileGeneration,
              bool reused);

        SshSessionPool *pool_ = nullptr;
        QString profileId_;
        QString key_;
        std::unique_ptr<SshSession> session_;
        std::chrono::steady_clock::time_point lastKeepAlive_;
        quint64 clearGeneration_ = 0;
        quint64 profileGeneration_ = 0;
        bool reused_ = false;
        bool tainted_ = false;
    };

    explicit SshSessionPool(SshSessionPoolOptions options = {});
    ~SshSessionPool();

    SshSessionPool(const SshSessionPool &) = delete;
    SshSessionPool &operator=(const SshSessionPool &) = delete;

    Lease acquire(const ConnectionProfile &profile, const Cancellation &cancel = {});
    SshExecResult execCommand(const ConnectionProfile &profile,
                              const QString &command,
                              const Cancellation &cancel = {},
                              qint64 maxBytes = 1024 * 1024);
    SftpFileSnapshot readFile(const ConnectionProfile &profile,
                              const QString &remote,
                              const Cancellation &cancel = {});
    std::optional<SftpFileSnapshot> saveFile(const ConnectionProfile &profile,
                                             const QString &remote,
                                             const QByteArray &content,
                                             const std::optional<SftpFileSnapshot> &expected = std::nullopt,
                                             SftpFileSnapshot *savedVersion = nullptr,
                                             const Cancellation &cancel = {});

    void invalidateProfile(const QString &profileId);
    void pruneIdle();
    void clear();
    SshSessionPoolStats stats() const;

private:
    struct IdleEntry {
        QString profileId;
        QString key;
        std::unique_ptr<SshSession> session;
        std::chrono::steady_clock::time_point lastUsed;
        std::chrono::steady_clock::time_point lastKeepAlive;
    };

    Lease openFresh(const ConnectionProfile &profile,
                    const QString &key,
                    const Cancellation &cancel);
    void pruneLocked(std::chrono::steady_clock::time_point now,
                     std::vector<std::unique_ptr<SshSession>> &dispose);
    void release(QString profileId,
                 QString key,
                 std::unique_ptr<SshSession> session,
                 std::chrono::steady_clock::time_point lastKeepAlive,
                 quint64 clearGeneration,
                 quint64 profileGeneration,
                 bool tainted);

    SshSessionPoolOptions options_;
    mutable std::mutex mutex_;
    std::deque<IdleEntry> idle_;
    QHash<QString, quint64> profileGenerations_;
    quint64 clearGeneration_ = 0;
    int activeLeases_ = 0;
    qint64 hits_ = 0;
    qint64 misses_ = 0;
    qint64 reconnects_ = 0;
    qint64 evictions_ = 0;
};

SshSessionPool &sharedSshSessionPool();

struct TerminalSessionDescriptor {
    QString sessionId;
    QString displayName;
    bool selectedForBroadcast = false;
};
bool syncRenamedTerminalSessionLabel(QVector<TerminalSessionDescriptor> &broadcastTargets,
                                     const QString &sessionId,
                                     const QString &newDisplayName);

}
