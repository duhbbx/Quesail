#pragma once
#include "types.hpp"
#include "connection_options.hpp"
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

struct SshPrivateKeyInspection {
    bool validPem = false;
    bool encrypted = false;
    QString formatName;
    QString error;
};

SshPrivateKeyInspection inspectSshPrivateKeyPem(const QString &pemText);
bool knownHostsContainsServerEntry(const QString &knownHostsContent,
                                   const QString &host,
                                   int port = 22);

QStringList appendSshPkcs11ProviderArgs(const QStringList &baseArgs,
                                        const QString &pkcs11LibraryPath,
                                        QString *error = nullptr);

bool shouldParsePrivateKeyForSshAuth(SshAuthentication authMode);

struct SshConfigHostMatch {
    QString hostName;
    QString user;
    int port = 0;
    QString identityFile;
    QString proxyJump;
    bool matched = false;
};

SshConfigHostMatch resolveSshConfigForHostAlias(const QString &sshConfigContent,
                                                const QString &hostAlias);
QString resolveEffectiveSshUsername(const QString &explicitSshUser,
                                    const QString &sshConfigUser,
                                    const QString &osLocalUser);

struct SshReconnectBackoffPlan {
    bool shouldRetry = false;
    int delayMs = 0;
    int nextAttempt = 0;
};

SshReconnectBackoffPlan computeSshTunnelReconnectPlan(int attemptCount,
                                                      int maxAttempts = 5,
                                                      int baseDelayMs = 1000);
int resolveEffectiveSshPort(int explicitProfilePort,
                            int sshConfigPort,
                            int defaultPort = 22);
struct SshAgentSocketResolution {
    QString socketPath;
    bool isCustomOverride = false;
    bool valid = false;
    QString warning;
};
SshAgentSocketResolution resolveSshAgentSocketPath(const QString& customSocketPath,
                                                   const QString& envSshAuthSock);
struct SshJumpHostHop {
    QString user;
    QString host;
    int port = 22;
};
QVector<SshJumpHostHop> parseSshProxyJumpChain(const QString& proxyJumpSpec);
QStringList expandSshProxyCommandTokens(const QString& rawProxyCommand,
                                        const QString& host,
                                        int port,
                                        const QString& user = {});
QString resolveSshConfigHostnameAlias(const QString& sshConfigText,
                                      const QString& hostAlias);
QString resolveSshTunnelLocalEndpointHost(const QString& configuredHost,
                                          bool preserveLiteralLocalhost = false);
bool sshPrivateKeyRequiresPassphrasePrompt(const QString& pemText);
QString resolveEffectiveSshUsername(const QString& storedDatasourceSshUser,
                                    const QString& sshConfigUser,
                                    const QString& systemUser);
QString formatWallixBastionSshUsername(const QString& targetUser,
                                       const QString& targetHost,
                                       const QString& bastionUser);
struct CliSshTunnelFlags {
    QString sshHost;
    int sshPort = 22;
    QString sshUser;
    QString sshKeyPath;
    bool passwordFlagRedacted = false;
};
CliSshTunnelFlags parseCliSshTunnelFlags(const QStringList& args);
struct SshPrivateKeyValidation {
    bool valid = false;
    QString format;
    bool encrypted = false;
    bool requiresPassphrase = false;
    QString error;
};
SshPrivateKeyValidation validateSshPrivateKeyContent(const QByteArray& pemOrKeyBytes,
                                                     bool hasPassphrase);
bool isSshAgentSocketUsable(const QString& sshAuthSockEnv, bool isWindowsPlatform = false);
QString normalizeSshTunnelBindHost(const QString& requestedBindHost, bool isLinuxPlatform);
QString normalizeRemoteSqlitePathOverSsh(const QString& rawPath);
QString diagnoseAlgorithmNegotiationFailure(const QString& errorText);
QPair<QString, int> resolveSshTunnelTargetHostPort(DatabaseKind kind,
                                                   const QString& targetHost,
                                                   int targetPort);
}
