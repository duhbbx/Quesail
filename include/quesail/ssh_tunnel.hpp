#pragma once
#include "types.hpp"
#include <stdexcept>
namespace quesail {
class SshHostKeyError final:public std::runtime_error {
public:
    QString publicKey,fingerprint;
    bool mismatch;
    int hop=-1;
    SshHostKeyError(QString key,QString fingerprint,bool mismatch);
};
class SshTunnel {
public:
    virtual ~SshTunnel()=default;
    virtual int port()const=0;
    virtual bool active() const = 0;
};
class SshPortForwardHandle {
public:
    virtual ~SshPortForwardHandle() = default;
    virtual int localPort() const = 0;
    virtual bool active() const = 0;
    virtual QString statusText() const = 0;
    virtual QString errorText() const = 0;
};
class SshWorkerChannel {
public:
    virtual ~SshWorkerChannel()=default;
    virtual QByteArray exchange(const QByteArray &request,const QByteArray &cancelRequest,
                                const Cancellation &,int timeoutMs)=0;
};
bool sshAvailable();
std::unique_ptr<SshWorkerChannel> openSshSqliteWorker(const ConnectionProfile &);
// A zero local port lets the OS pick a free loopback port.
std::unique_ptr<SshTunnel> openSshTunnel(const ConnectionProfile&, int localPort = 0);
std::unique_ptr<SshPortForwardHandle> openSshPortForward(const ConnectionProfile &,
                                                          const SshPortForwardRule &);

struct OpenSshHostEntry {
    QString alias;
    QString hostName;
    QString user;
    int port = 22;
    QString identityFile;
    QString proxyJump;
};
QVector<OpenSshHostEntry> parseOpenSshConfigHosts(const QString &configText, const QString &baseDir = {});
QVector<OpenSshHostEntry> listOpenSshConfigHosts(const QString &configPath = {});

enum class SshKeyDiagnosticCode {
    Ok,
    EmptyPath,
    NotFound,
    NotAFile,
    EmptyFile,
    PuttyPpkUnsupported,
    PassphraseRequired,
    WeakPermissions,
    UnrecognizedFormat
};
struct SshKeyDiagnostic {
    SshKeyDiagnosticCode code = SshKeyDiagnosticCode::Ok;
    bool usable = true;
    QString message;
};
SshKeyDiagnostic diagnoseSshPrivateKeyFile(const QString &keyPath, bool hasPassphrase = false);
SshKeyDiagnostic validateInlineSshPrivateKeyText(const QString &keyText,
                                                 bool hasPassphrase = false,
                                                 QString *normalizedOut = nullptr);

struct SshConfigHostEntry {
    QString alias;
    QString hostName;
    QString user;
    int port = 22;
    QString identityFile;
    QString proxyJump;
};
QVector<SshConfigHostEntry> parseOpenSshConfigText(const QString &configText);
QString resolveSshAgentSocketPath(const QString &configuredSocketPath,
                                  const QString &envSshAuthSock = {});
QString normalizeSshTunnelTargetHost(const QString &dbHost, bool preferIpv4Loopback = true);
struct ResolvedCliEndpoint {
    QString host;
    int port = 0;
    bool viaTunnel = false;
};
ResolvedCliEndpoint resolveDumpRestoreEndpoint(const ConnectionProfile &profile,
                                               const QString &localTunnelBindHost,
                                               int localTunnelPort);
bool isSafeSshTunnelLocalPort(int localPort,
                              int remoteDbPort,
                              const QString &remoteDbHost,
                              QString *warning = nullptr);

struct SshJumpHop {
    QString user;
    QString host;
    int port = 22;
};

struct SshJumpChainResult {
    bool valid = false;
    QVector<SshJumpHop> hops;
    QString proxyJumpSpec;
    QString error;
};

SshJumpChainResult parseSshJumpHostChain(const QString &rawJumpSpec, int maxHops = 5);

struct SshCliTunnelSpec {
    QString sshUser;
    QString sshHost;
    int sshPort = 22;
    int localPort = 0;
    QString remoteHost;
    int remotePort = 0;
    QString remoteUnixSocketPath;
    QString identityFile;
    bool enableGssapiKerberos = false;
    bool batchMode = true;
};

QStringList buildNativeSshCliTunnelArgs(const SshCliTunnelSpec &spec);
bool isTailscaleSshHost(const QString &host);
}
