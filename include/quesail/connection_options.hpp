// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once
#include "database_types.hpp"
#include <QHash>
#include <QPair>
#include <QString>
#include <QStringList>
#include <QJsonObject>
class QJsonArray;
#include <QVector>
#include <optional>
#include <tuple>
namespace quesail {
enum class SslVerification { Encryption, CertificateAuthority, Identity };
enum class SshAuthentication { Password, PublicKey, PasswordAndKey, Agent };
enum class SshEnvironment { Inherit, Development, Test, Production };
constexpr int maxSshJumpHosts = 8;
constexpr int maxSshStartupCommand = 4096;
QString sshEnvironmentLabel(SshEnvironment environment);
struct SshSessionOptions {
    int keepAliveSeconds=30, connectTimeout=5, operationTimeout=30;
    bool compression=false;
    bool operator==(const SshSessionOptions &p) const {
        return std::tie(keepAliveSeconds,connectTimeout,operationTimeout,compression)==
               std::tie(p.keepAliveSeconds,p.connectTimeout,p.operationTimeout,p.compression);
    }
};
QJsonObject sshSessionOptionsJson(const SshSessionOptions &);
SshSessionOptions readSshSessionOptions(const QJsonObject &);
enum class RedisMode { Standalone, Sentinel, Cluster };
struct RedisConnectionOptions {
    RedisMode mode = RedisMode::Standalone;
    QStringList extraSeeds;
    QString sentinelMaster, sentinelUser;
    QString sentinelPassword; // Session-only, omitted from saved connections and exports.
    bool sentinelAuthentication = false;
    bool operator==(const RedisConnectionOptions &other) const {
        return std::tie(mode, extraSeeds, sentinelMaster, sentinelUser, sentinelPassword, sentinelAuthentication)
            == std::tie(other.mode, other.extraSeeds, other.sentinelMaster, other.sentinelUser,
                        other.sentinelPassword, other.sentinelAuthentication);
    }
};
enum class OracleAddressKind { ServiceName, SID, TNS };
enum class OracleDriverMode { Thin, Oci };
enum class OracleRole { Normal, SysDBA, SysOPER };
enum class SqlServerDriverMode { Automatic, JdbcThin, Odbc };
enum class SqlServerOdbcDriver { Automatic, Driver18, Driver17 };
enum class SqlServerAuthMode {
    SqlPassword,
    WindowsIntegrated,
    AzureEntraPassword,
    AzureEntraInteractive,
    AzureEntraDefault,
};
enum class SnowflakeAuthMode {
    Password,
    ExternalBrowserSso,
    KeyPair,
};
enum class ConnectionProxyType {
    None,
    Http,
    Socks5,
};
struct ConnectionProxyOptions {
    ConnectionProxyType type = ConnectionProxyType::None;
    QString host;
    int port = 8080;
    QString user, password; // password is session-only; persisted only via secret_store when savePassword=true.
    bool savePassword = false;
    bool operator==(const ConnectionProxyOptions &p) const {
        return std::tie(type, host, port, user, password, savePassword) ==
               std::tie(p.type, p.host, p.port, p.user, p.password, p.savePassword);
    }
};
enum class CatalogLoadMode { Auto = 0, Standard = 1, Large = 2 };
inline QString catalogLoadModeKey(CatalogLoadMode mode) {
    switch (mode) {
    case CatalogLoadMode::Standard: return QStringLiteral("standard");
    case CatalogLoadMode::Large: return QStringLiteral("large");
    case CatalogLoadMode::Auto: break;
    }
    return QStringLiteral("auto");
}
inline CatalogLoadMode catalogLoadModeFromKey(const QString &key) {
    const QString k = key.trimmed().toLower();
    if (k == QLatin1String("standard")) return CatalogLoadMode::Standard;
    if (k == QLatin1String("large")) return CatalogLoadMode::Large;
    return CatalogLoadMode::Auto;
}
struct AdvancedConnectionOptions {
    int connectTimeout=10,readTimeout=0,writeTimeout=30,keepAliveSeconds=60,maxSessions=0,idleSessionTimeoutMinutes=-1;
    bool keepAlive=true,compression=false,autoConnect=false;
    QString charset,socketFile,initialSql,applicationName="Quesail",extraOptions;
    SqlServerDriverMode sqlServerDriverMode=SqlServerDriverMode::Automatic;
    SqlServerOdbcDriver sqlServerOdbcDriver=SqlServerOdbcDriver::Automatic;
    SqlServerAuthMode sqlServerAuthMode=SqlServerAuthMode::SqlPassword;
    SnowflakeAuthMode snowflakeAuthMode=SnowflakeAuthMode::Password;
    QString snowflakePrivateKeyFile;
    QString clientTextEncoding;
    bool restrictDdl = false;
    int catalogObjectLimit = 0;
    CatalogLoadMode catalogLoadMode = CatalogLoadMode::Auto;
    bool operator==(const AdvancedConnectionOptions& p)const{return std::tie(connectTimeout,readTimeout,writeTimeout,keepAliveSeconds,maxSessions,idleSessionTimeoutMinutes,keepAlive,compression,autoConnect,charset,socketFile,initialSql,applicationName,extraOptions,sqlServerDriverMode,sqlServerOdbcDriver,sqlServerAuthMode,snowflakeAuthMode,snowflakePrivateKeyFile,clientTextEncoding,restrictDdl,catalogObjectLimit,catalogLoadMode)==std::tie(p.connectTimeout,p.readTimeout,p.writeTimeout,p.keepAliveSeconds,p.maxSessions,p.idleSessionTimeoutMinutes,p.keepAlive,p.compression,p.autoConnect,p.charset,p.socketFile,p.initialSql,p.applicationName,p.extraOptions,p.sqlServerDriverMode,p.sqlServerOdbcDriver,p.sqlServerAuthMode,p.snowflakeAuthMode,p.snowflakePrivateKeyFile,p.clientTextEncoding,p.restrictDdl,p.catalogObjectLimit,p.catalogLoadMode);}
};
struct SslConnectionOptions {
    SslVerification verification=SslVerification::Encryption;
    QString caFile,certificateFile,keyFile,ciphers,tlsVersions,serverName,walletDirectory,serverDN;
    QString damengKeystoreDirectory,damengKeystorePassword,keystoreSecretUri;
    bool saveDamengKeystorePassword=false;
    bool operator==(const SslConnectionOptions& p)const{return std::tie(verification,caFile,certificateFile,keyFile,ciphers,tlsVersions,serverName,walletDirectory,serverDN,damengKeystoreDirectory,damengKeystorePassword,keystoreSecretUri,saveDamengKeystorePassword)==std::tie(p.verification,p.caFile,p.certificateFile,p.keyFile,p.ciphers,p.tlsVersions,p.serverName,p.walletDirectory,p.serverDN,p.damengKeystoreDirectory,p.damengKeystorePassword,p.keystoreSecretUri,p.saveDamengKeystorePassword);}
};
enum class SshForwardMode { Local, Remote, Dynamic };
inline QString sshForwardModeLabel(SshForwardMode mode) {
    switch (mode) {
    case SshForwardMode::Local: return QStringLiteral("本地转发 (-L)");
    case SshForwardMode::Remote: return QStringLiteral("远程转发 (-R)");
    case SshForwardMode::Dynamic: return QStringLiteral("动态代理 (-D)");
    }
    return QStringLiteral("本地转发 (-L)");
}
struct SshPortForwardRule {
    QString id;
    QString name;
    SshForwardMode mode = SshForwardMode::Local;
    QString bindHost = QStringLiteral("127.0.0.1");
    int bindPort = 0;
    QString targetHost = QStringLiteral("127.0.0.1");
    int targetPort = 0;
    bool autoStart = false;
    bool operator==(const SshPortForwardRule &other) const {
        return std::tie(id, name, mode, bindHost, bindPort, targetHost, targetPort, autoStart) ==
               std::tie(other.id, other.name, other.mode, other.bindHost, other.bindPort,
                        other.targetHost, other.targetPort, other.autoStart);
    }
};
inline const QString &sshInlineJumpIdPrefix() {
    static const QString prefix = QStringLiteral("inline:");
    return prefix;
}
inline bool isSshInlineJumpId(const QString &id) {
    const auto &prefix = sshInlineJumpIdPrefix();
    return id.startsWith(prefix) && id.size() > prefix.size();
}
struct SshInlineJumpHop {
    QString id;
    QString name;
    QString host;
    int port = 22;
    QString user;
    SshAuthentication authentication = SshAuthentication::Password;
    QString keyFile;
    QString knownHostsFile;
    QString hostKey;
    QString password;   // Session-only, never persisted to JSON.
    QString passphrase; // Session-only, never persisted to JSON.
    QString passwordSecretUri;
    QString passphraseSecretUri;
    bool operator==(const SshInlineJumpHop &other) const {
        return std::tie(id, name, host, port, user, authentication, keyFile, knownHostsFile,
                        hostKey, password, passphrase, passwordSecretUri, passphraseSecretUri) ==
               std::tie(other.id, other.name, other.host, other.port, other.user,
                        other.authentication, other.keyFile, other.knownHostsFile, other.hostKey,
                        other.password, other.passphrase, other.passwordSecretUri, other.passphraseSecretUri);
    }
};
struct SshConnectionOptions {
    bool enabled=false,savePassword=false,savePassphrase=false;
    QString host,user,password,keyFile,passphrase,knownHostsFile,hostKey;
    QString passwordSecretUri,passphraseSecretUri;
    int port=22;
    SshAuthentication authentication=SshAuthentication::Password;
    QStringList jumpIds;
    QVector<SshInlineJumpHop> inlineJumps;
    SshEnvironment environment=SshEnvironment::Inherit;
    std::optional<SshSessionOptions> sessionOptions;
    QString startupCommand;
    bool runStartupCommand=false;
    bool x11Forwarding = false;
    int x11Screen = 0;
    QString x11Display;
    bool x11SingleConnection = false;
    QVector<SshPortForwardRule> portForwards;
    QString hopProfileId; // Runtime-only jump hop profile id; omitted from JSON and ==.
    bool operator==(const SshConnectionOptions& p)const{return std::tie(enabled,savePassword,savePassphrase,host,user,password,keyFile,passphrase,knownHostsFile,hostKey,passwordSecretUri,passphraseSecretUri,port,authentication,jumpIds,inlineJumps,environment,sessionOptions,startupCommand,runStartupCommand,x11Forwarding,x11Screen,x11Display,x11SingleConnection,portForwards)==std::tie(p.enabled,p.savePassword,p.savePassphrase,p.host,p.user,p.password,p.keyFile,p.passphrase,p.knownHostsFile,p.hostKey,p.passwordSecretUri,p.passphraseSecretUri,p.port,p.authentication,p.jumpIds,p.inlineJumps,p.environment,p.sessionOptions,p.startupCommand,p.runStartupCommand,p.x11Forwarding,p.x11Screen,p.x11Display,p.x11SingleConnection,p.portForwards);}
};
struct HttpConnectionOptions {
    bool enabled=false,authentication=false,savePassword=false,base64=false,proxyEnabled=false;
    QString url,user,password,proxyHost,proxyUser,proxyPassword;
    int proxyPort=8080;
    bool operator==(const HttpConnectionOptions& p)const{return std::tie(enabled,authentication,savePassword,base64,proxyEnabled,url,user,password,proxyHost,proxyUser,proxyPassword,proxyPort)==std::tie(p.enabled,p.authentication,p.savePassword,p.base64,p.proxyEnabled,p.url,p.user,p.password,p.proxyHost,p.proxyUser,p.proxyPassword,p.proxyPort);}
};
struct OracleConnectionOptions {
    OracleAddressKind addressKind=OracleAddressKind::ServiceName;
    OracleDriverMode driverMode=OracleDriverMode::Thin;
    OracleRole role=OracleRole::Normal;
    QString clientDirectory,configDirectory;
    bool externalAuthentication=false;
    bool operator==(const OracleConnectionOptions& p)const{return std::tie(addressKind,driverMode,role,clientDirectory,configDirectory,externalAuthentication)==std::tie(p.addressKind,p.driverMode,p.role,p.clientDirectory,p.configDirectory,p.externalAuthentication);}
};
struct SqliteConnectionOptions {
    int busyTimeoutMs = 5000;
    bool foreignKeys = true;
    bool immutable = false;
    bool inMemory = false;
    QString journalMode;
    QStringList extensionPaths;
    QVector<QPair<QString, QString>> attachedDatabases;
    bool sqlCipherEnabled = false;
    int sqlCipherCompatibility = 4;
    int sqlCipherKdfIter = 0;
    int sqlCipherPageSize = 0;
    QString sqlCipherLibraryPath;
    bool operator==(const SqliteConnectionOptions& o) const {
        return std::tie(busyTimeoutMs, foreignKeys, immutable, inMemory, journalMode, extensionPaths,
                        attachedDatabases, sqlCipherEnabled, sqlCipherCompatibility, sqlCipherKdfIter,
                        sqlCipherPageSize, sqlCipherLibraryPath) ==
               std::tie(o.busyTimeoutMs, o.foreignKeys, o.immutable, o.inMemory, o.journalMode, o.extensionPaths,
                        o.attachedDatabases, o.sqlCipherEnabled, o.sqlCipherCompatibility, o.sqlCipherKdfIter,
                        o.sqlCipherPageSize, o.sqlCipherLibraryPath);
    }
};
struct DuckDbConnectionOptions {
    bool inMemory = false;
    bool motherDuck = false;
    bool encrypted = false;
    QString memoryLimit;
    int threads = 0;
    QString tempDirectory;
    bool preserveInsertionOrder = true;
    bool autoLoadExtensions = true;
    bool autoInstallExtensions = false;
    bool allowUnsignedExtensions = false;
    QStringList preloadExtensions;
    QVector<QPair<QString, QString>> attachedDatabases;
    bool operator==(const DuckDbConnectionOptions& o) const {
        return std::tie(inMemory, motherDuck, encrypted, memoryLimit, threads, tempDirectory,
                        preserveInsertionOrder, autoLoadExtensions, autoInstallExtensions,
                        allowUnsignedExtensions, preloadExtensions, attachedDatabases) ==
               std::tie(o.inMemory, o.motherDuck, o.encrypted, o.memoryLimit, o.threads, o.tempDirectory,
                        o.preserveInsertionOrder, o.autoLoadExtensions, o.autoInstallExtensions,
                        o.allowUnsignedExtensions, o.preloadExtensions, o.attachedDatabases);
    }
};
struct ObjectStorageConnectionOptions {
    QString region;
    QString bucket;
    QString customDomain;
    bool pathStyle = false;
    bool ignoreSslErrors = false;
    bool operator==(const ObjectStorageConnectionOptions &o) const {
        return std::tie(region, bucket, customDomain, pathStyle, ignoreSslErrors) ==
               std::tie(o.region, o.bucket, o.customDomain, o.pathStyle, o.ignoreSslErrors);
    }
};
struct CommConnectionOptions {
    QString mode = QStringLiteral("client"); // "client" or "server" for TcpSocket
    int baudRate = 115200;
    int dataBits = 8;
    int stopBits = 1;
    QString parity = QStringLiteral("N"); // "N", "E", "O"
    int lineEnding = 1; // 0=None, 1=LF, 2=CRLF
    bool hexDisplay = false;
    bool operator==(const CommConnectionOptions &o) const {
        return std::tie(mode, baudRate, dataBits, stopBits, parity, lineEnding, hexDisplay) ==
               std::tie(o.mode, o.baudRate, o.dataBits, o.stopBits, o.parity, o.lineEnding, o.hexDisplay);
    }
};
struct KubernetesConnectionOptions {
    QString kubeconfigPath;
    QString context;
    QString defaultNamespace = QStringLiteral("default");
    bool insecureSkipTlsVerify = false;
    bool operator==(const KubernetesConnectionOptions &o) const {
        return std::tie(kubeconfigPath, context, defaultNamespace, insecureSkipTlsVerify) ==
               std::tie(o.kubeconfigPath, o.context, o.defaultNamespace, o.insecureSkipTlsVerify);
    }
};
struct LdapConnectionOptions {
    QString baseDn;
    QString defaultFilter = QStringLiteral("(objectClass=*)");
    bool startTls = false;
    bool maskSecrets = true;
    bool operator==(const LdapConnectionOptions &o) const {
        return std::tie(baseDn, defaultFilter, startTls, maskSecrets) ==
               std::tie(o.baseDn, o.defaultFilter, o.startTls, o.maskSecrets);
    }
};
struct ConnectionProfile;
SshSessionOptions effectiveSshSessionOptions(const ConnectionProfile &);
QVector<QPair<QString, QString>> parseConnectionExtraOptions(const QString &text);
QJsonObject connectionOptionsJson(const ConnectionProfile&);
void readConnectionOptions(ConnectionProfile&,const QJsonObject&);
void validateConnectionOptions(const ConnectionProfile&);
QString connectionCharset(const ConnectionProfile&);
QString effectiveMySqlTextCodecName(const ConnectionProfile&);
QString oracleConnectDescriptor(const ConnectionProfile&);
bool oracleUsesJdbcThin(const ConnectionProfile &profile);
bool sqlServerUsesJdbcThin(const ConnectionProfile &profile);
QString buildOracleJdbcUrl(const ConnectionProfile &profile);
QString buildSqlServerJdbcUrl(const ConnectionProfile &profile);
bool sqlServerUsesExternalAuth(const ConnectionProfile &profile);
QString buildSqlServerOdbcConnectionString(const ConnectionProfile &profile, const QString &driver);
bool usesDynamicCredentials(const ConnectionProfile &profile);
bool snowflakeUsesExternalAuth(const ConnectionProfile &profile);
bool usesExternalDatabaseAuth(const ConnectionProfile &profile);
QVector<QPair<QString, QString>> buildSnowflakeJdbcAuthProperties(const ConnectionProfile &profile);
bool supportsConnectionProxy(DatabaseKind kind);
void validateConnectionProxy(const ConnectionProfile &profile);
QString normalizeSqliteDatabasePath(const QString &rawPath);
bool inspectJdbcUrlSecurity(const QString &jdbcUrl, QStringList *findings = nullptr);
QString effectiveTlsSniHost(const QString &host, const QString &configuredSni = {});
int effectiveConnectionMaxSessions(const ConnectionProfile &profile, int hardCap = 32);
bool allowsConcurrentReadOnlyQueries(const ConnectionProfile &profile, int activeSessions = 0);
struct AthenaQueryResultsConfig {
    bool managedQueryResults = false;
    QString workgroup;
    QString s3OutputLocation;
};
bool validateAthenaQueryResultsConfig(const AthenaQueryResultsConfig &config,
                                      QString *errorReason = nullptr);
struct PgServiceEntry {
    QString serviceName;
    QString host;
    int port = 5432;
    QString dbname;
    QString user;
    QString sslMode;
    QString sslNegotiation;
};
QVector<PgServiceEntry> parsePgServiceConfigText(const QString &iniText);
QString formatPostgresSslNegotiationOption(bool directSslNegotiation, int serverMajorVersion = 17);
int recommendedIdleDisconnectSeconds(DatabaseKind kind, int configuredIdleSeconds = 0);
struct WindowsDomainCredential {
    QString domain;
    QString username;
};
WindowsDomainCredential splitWindowsDomainUser(const QString &rawUser);
bool isSqlServerUntrustedDomainError(const QString &errorMessage);
bool allowsPasswordlessIntegratedAuth(const ConnectionProfile &profile, QString *hint = nullptr);
struct MysqlCleartextAuthCheck {
    bool allowed = false;
    QString warning;
};
MysqlCleartextAuthCheck validateMysqlCleartextAuth(const ConnectionProfile &profile,
                                                   bool enableCleartextPlugin);
bool validateSqlServerAzureEntraAuth(const ConnectionProfile &profile, QString *errorReason = nullptr);
bool requiresSeparateConnectionPerDatabase(DatabaseKind kind, const QString &host = {});
bool isAzureSqlUseDatabaseUnsupportedError(const QString &errorMessage);
QPair<QString, QString> clientApplicationNameProperty(
    DatabaseKind kind, const QString &appName = QStringLiteral("Quesail"));
QString rewritePostgresUrlDatabase(const QString &rawUrl,
                                   const QString &targetDatabase,
                                   QString *error = nullptr);
struct StaleConnectionDiagnosis {
    bool isStaleConnection = false;
    bool shouldInvalidateMetadata = false;
    QString category; // "server_gone", "idle_timeout", "network_reset", "tunnel_closed"
    QString suggestedAction;
};
StaleConnectionDiagnosis diagnoseStaleConnectionError(DatabaseKind kind,
                                                      const QString &sqlState,
                                                      const QString &errorMessage);
struct OracleNlsMapping {
    QString nlsLanguage;
    QString nlsTerritory;
    QString nlsLangEnv;
};
OracleNlsMapping mapUiLocaleToOracleNls(const QString &uiLocale);

struct ConnectionEnvVarParseResult {
    QVector<QPair<QString, QString>> entries;
    QStringList blockedKeys;
    QStringList warnings;
};
ConnectionEnvVarParseResult parseConnectionEnvVars(const QString &rawText);

QString extractPostgresSchemaFromUrl(const QString &rawUrl);
QString rewritePostgresUrlSchema(const QString &rawUrl,
                                 const QString &targetSchema,
                                 QString *error = nullptr);

struct OracleTcpsConfig {
    QString host;
    int port = 2484;
    QString serviceName;
    QString sid;
    QString serverCertDn;
    bool matchServerDn = false;
};
QString buildOracleTcpsDescriptor(const OracleTcpsConfig &config, QString *error = nullptr);
QString diagnoseOracleTcpsError(const QString &errorMessage);

bool shouldEnumerateSqlServerLinkedServers(const ConnectionProfile &profile,
                                           bool skipLinkedServersSetting);

bool canAutoConnectProfileOnStartup(const ConnectionProfile &profile,
                                    bool autoConnectEnabled,
                                    bool hasStoredOrSessionCredential);
struct TimeoutEscalationAdvice {
    bool isTimeoutError = false;
    int currentTimeoutSeconds = 0;
    int recommendedTimeoutSeconds = 0;
    QString guidance;
};
TimeoutEscalationAdvice recommendTimeoutAdjustment(int currentTimeoutSeconds,
                                                   const QString &errorMessage);

QString formatHostPortAuthority(const QString &host, int port);
bool parseHostPortAuthority(const QString &authority,
                            QString &hostOut,
                            int &portOut,
                            int defaultPort = 0);

struct CliConnectTarget {
    bool valid = false;
    DatabaseKind driver = DatabaseKind::Unknown;
    QString host;
    int port = 0;
    QString database;
    QString schema;
    QString username;
    bool readOnly = false;
    bool strippedEmbeddedPassword = false;
    QString error;
};
CliConnectTarget parseCliConnectArguments(const QStringList &arguments);

enum class SupavisorPoolMode {
    None = 0,
    Transaction,
    Session
};

struct SupavisorPoolCheckResult {
    bool isSupabasePooler = false;
    SupavisorPoolMode mode = SupavisorPoolMode::None;
    int recommendedPort = 5432;
    bool usernameHasProjectRef = true;
    QStringList warnings;
};

SupavisorPoolCheckResult evaluateSupabaseSupavisorPooler(
    const QString &host,
    int port,
    const QString &username,
    SupavisorPoolMode configuredMode = SupavisorPoolMode::None);

struct CleartextAuthGuardResult {
    bool allowed = false;
    bool requiresTls = true;
    QString warning;
};

CleartextAuthGuardResult evaluateMysqlCleartextAuthPlugin(bool enableCleartextPlugin,
                                                          bool tlsEnabled,
                                                          bool isLoopbackHost);

struct TlsProtocolAudit {
    bool secure = true;
    QString normalizedMinVersion;
    QString warning;
};

TlsProtocolAudit auditConnectionTlsMinVersion(DatabaseKind kind,
                                              const QString &minTlsVersion);

struct ConnectionTimeoutBounds {
    int connectTimeoutMs = 10000;
    int socketTimeoutMs = 30000;
    bool clamped = false;
};

ConnectionTimeoutBounds normalizeDriverTimeoutBounds(DatabaseKind kind,
                                                     int connectTimeoutMs,
                                                     int socketTimeoutMs);

bool shouldPreserveLocalhostHost(DatabaseKind kind,
                                 const QString &host,
                                 bool useUnixSocket);

struct SnowflakeParamsValidation {
    bool valid = false;
    QString normalizedAccount;
    QString normalizedHost;
    QStringList warnings;
    QString error;
};

SnowflakeParamsValidation validateSnowflakeConnectionParams(const QString &accountOrHost,
                                                            const QString &warehouse,
                                                            const QString &role,
                                                            const QString &database,
                                                            const QString &schema = {});

struct PgPassMatchResult {
    bool matched = false;
    QString matchedHost;
    QString matchedPort;
    QString matchedDatabase;
    QString matchedUsername;
    int matchedLine = 0;
};

PgPassMatchResult matchPgPassRuleMetadata(const QString &pgPassContent,
                                          const QString &host,
                                          int port,
                                          const QString &database,
                                          const QString &username);

struct SqlServerAuthPlan {
    bool requiresUserPassword = true;
    bool requiresExplicitPort = true;
    bool reuseMfaBrowserTokenCache = false;
    QStringList hints;
};

SqlServerAuthPlan evaluateSqlServerAuthOptions(bool windowsIntegratedAuth,
                                                 bool azureEntraMfa,
                                                 const QString &instanceName = {},
                                                 int serverMajorVersion = 16);

QString expandConnectionTemplateVariables(const QString &templateText,
                                          const QString &host,
                                          int port,
                                          const QString &database,
                                          const QString &schema,
                                          const QString &username);
bool isValidIanaTimezoneSetting(const QString &tzId);
QString diagnoseOracleConnectionDescriptorError(const QString &errorMessage);

QByteArray extractPemCertificateDerBytes(const QString &pemText, QString *error = nullptr);
QString normalizePostgresSslMode(const QString &rawMode);

struct LocalSocketEndpointCheck {
    bool valid = false;
    bool passwordlessAllowed = true;
    QString normalizedSocketPath;
    QString error;
};

LocalSocketEndpointCheck validateMysqlUnixSocketEndpoint(const QString &socketPath,
                                                          bool allowEmptyPassword = true);
QStringList defaultMysqlUnixSocketCandidates();
QString buildMongoTlsCaUriQuery(const QString &caFilePath,
                                bool allowInvalidHostnames = false,
                                QString *error = nullptr);

struct SnowflakeKeyPairValidation {
    bool valid = false;
    QString authenticator;
    QString error;
};

SnowflakeKeyPairValidation validateSnowflakeKeyPairAuthOptions(const QString &account,
                                                                 const QString &username,
                                                                 const QString &privateKeyPath);
int normalizeKeepAliveIntervalSeconds(int rawSeconds);
QHash<QString, QString> parseEscapedCliConnectionParams(const QString &rawParamString);
QString formatEscapedCliConnectionParamValue(const QString &rawValue);

struct SqlServerEncryptionConfig {
    QString encryptMode;
    bool trustServerCertificate = false;
    QString hostNameInCertificate;
};

SqlServerEncryptionConfig normalizeSqlServerEncryptionConfig(const QString &rawEncryptMode,
                                                             bool trustServerCert,
                                                             const QString &hostNameInCert = {});
bool needsLegacyMysqlNativeAuthFallback(const QString &serverVersionOrError);

struct CliDatabaseFileOpenPlan {
    bool delegateToExistingInstance = false;
    QString normalizedFilePath;
    DatabaseKind inferredKind = DatabaseKind::Unknown;
};

CliDatabaseFileOpenPlan planCliDatabaseFileOpen(const QString &filePath,
                                                 bool anotherInstanceRunning);

QVector<QByteArray> extractAllPemCertificatesDer(const QString &pemBundleText,
                                                 QString *error = nullptr);
QStringList orderDualStackConnectAddresses(const QStringList &resolvedAddresses,
                                           bool preferIpv4Fallback = true);
bool isAzureMysqlFlexibleServerHost(const QString &host);
QString recommendedAzureMysqlSslMode(const QString &host);
QString formatConnectionTimeoutDiagnostic(const QString &host,
                                          int port,
                                          int timeoutSeconds);

QString formatOceanBaseUserWithTenant(const QString &username,
                                      const QString &tenant,
                                      const QString &cluster = {});
bool requiresGaussDbSm3AuthDriver(const QString &serverErrorOrMethod);
bool isValidSnowflakeOktaAuthenticatorUrl(const QString &authenticator);
struct CassandraSocketOptions {
    int connectTimeoutMs = 5000;
    int readTimeoutMs = 12000;
    bool keepAlive = true;
    bool tcpNoDelay = true;
};
CassandraSocketOptions normalizeCassandraSocketOptions(const CassandraSocketOptions &raw);
QString buildPostgresUtf8ClientEncodingSql();
QString diagnoseSqliteDatabaseLockedError(const QString &errorText,
                                          const QString &dbPath);

QString redactCliConnectionArgForLogging(const QString &rawCliArg);
int requiredPrivateKeyFilePosixMode();
bool shouldMaskPasswordFieldInput(bool isCommandLinePasswordSource);
QString normalizeWindowsUncProfilePath(const QString &rawPath);
bool supportsSocksProxyForDatabase(DatabaseKind kind);
QString formatSocks5ProxyEndpoint(const QString &host, int port);
QString resolvePostgresDefaultSslMode(DatabaseKind kind, const QString &configuredSslMode);
struct SqlServerReconnectDecision {
    bool shouldReconnect = false;
    int delayMs = 0;
    QString reason;
};
SqlServerReconnectDecision evaluateSqlServerAutoReconnect(const QString &errorText,
                                                          int attemptCount,
                                                          int maxAttempts = 3);
bool shouldOverrideMysqlGroupConcatMaxLen(int userRequestedBytes);
QString buildIsolatedConnectionPoolKey(const QString &profileId,
                                       const QString &host,
                                       int port,
                                       const QString &user,
                                       const QString &database,
                                       const QString &credentialFingerprint);
struct TlsProfileValidation {
    bool valid = false;
    bool legacyProtocolWarning = false;
    QString error;
    QString warning;
};
TlsProfileValidation validateTlsCertificateAndProtocol(const QString &sslMode,
                                                       const QString &caOrTruststorePath,
                                                       const QString &minTlsVersion = QStringLiteral("TLSv1.2"));
QJsonObject redactSensitiveFieldsFromJsonObject(const QJsonObject &obj);
bool clickHouseRequiresExternalBrowserAuth(const QString &authMethod);
QString normalizeServerImportSslMode(const QString &rawSslMode);
QStringList addSchemaIncludeFilterRule(QStringList existingRules,
                                       const QString &newRule,
                                       int maxRules = 500);
QString encodePostgresConnStringComponent(const QString &rawComponent);
struct MysqlSocketUriParts {
    bool valid = false;
    QString user;
    QString database;
    QString socketPath;
};
MysqlSocketUriParts parseMysqlSocketUri(const QString &rawUri);
QString diagnoseDockerPostgresConnectionError(const QString &errorText,
                                              const QString &host,
                                              int port);
QString quoteSqlServerIdentifierAlways(const QString &identifier);
QString keepAlivePingQueryForKind(DatabaseKind kind);
QString buildGaussDbMultiNodeJdbcParams(const QStringList &hostPorts,
                                        const QString &database,
                                        bool mCompatibilityMode = false,
                                        const QString &targetServerType = QStringLiteral("master"));
QVector<QPair<QString, QString>> normalizeMariaDb106SslOptions(const QString &serverVersion,
                                                             const QString &sslMode,
                                                             bool allowSelfSigned);
struct ParsedMySqlConnectionUrl {
    bool valid = false;
    QString host;
    int port = 3306;
    QString database;
    QHash<QString, QString> queryParams;
    QString error;
};
ParsedMySqlConnectionUrl parseMySqlConnectionUrlSafe(const QString &url);
bool evaluateConnectionHealthAfterResume(qint64 idleSecondsSinceLastQuery,
                                         bool systemSlept,
                                         int serverWaitTimeoutSec = 300);
bool canForceCloseUnreachableConnection(bool isConnecting, bool isUnreachable, qint64 waitMs);
QString diagnoseMalformedPacketError(DatabaseKind kind, const QString &errorText);
bool validatePreConnectCommandHook(const QString &commandLine, QString *warningOut = nullptr);
QString formatCopyableRedactedConnectionUrl(DatabaseKind kind,
                                            const QString &host,
                                            int port,
                                            const QString &database,
                                            const QString &username);
QString formatMissingDriverLibraryHint(DatabaseKind kind);
QJsonArray sshInlineJumpsToJson(const QVector<SshInlineJumpHop> &hops);
QVector<SshInlineJumpHop> readSshInlineJumps(const QJsonArray &array);
void validateSshInlineJumps(const SshConnectionOptions &ssh, const QString &profileId);
QString expandLocalPath(const QString &path);
}
