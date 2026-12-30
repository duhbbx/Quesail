// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/cancellation.hpp"

#include <QJsonObject>
#include <QPair>
#include <QString>
#include <QStringList>
#include <QVector>

namespace quesail {

enum class CloudAuthProvider {
    None,
    AwsIamRds,
    AwsSso,
    AzureEntraId,
    GcpAdcOAuth2,
    KerberosGssapi,
};

enum class SecretManagerKind {
    None,
    HashiCorpVault,
    OnePasswordCli,
    BitwardenCli,
};

enum class VaultTransportMode {
    HttpApi,
    Cli,
};

enum class VaultAuthMethod {
    Token,
    AppRole,
    Userpass,
};

/// Non-secret connection metadata describing a cloud-native auth provider.
struct CloudAuthSpec {
    CloudAuthProvider provider = CloudAuthProvider::None;
    QString profileName;
    QString region;
    QString endpointHost;
    int endpointPort = 0;
    QString dbUser;
    QString tenantId;
    QString resourceScope;
    QString krb5ConfigPath;
    QString kerberosPrincipal;
    QString kerberosKeytabPath;
    QString kerberosServiceName;
    bool kerberosUseTicketCache = true;

    bool operator==(const CloudAuthSpec &other) const;
    bool operator!=(const CloudAuthSpec &other) const { return !(*this == other); }
};

/// Ephemeral in-memory credential token returned at runtime. Scrubbed on destruction.
struct CloudAuthToken {
    QString username;
    QString secretToken;
    qint64 expiresAtEpochSec = 0;
    QString providerSummary;
    QString error;

    CloudAuthToken() = default;
    CloudAuthToken(const CloudAuthToken &) = default;
    CloudAuthToken &operator=(const CloudAuthToken &) = default;
    CloudAuthToken(CloudAuthToken &&other) noexcept;
    CloudAuthToken &operator=(CloudAuthToken &&other) noexcept;
    ~CloudAuthToken();

    void scrub() noexcept;
};

/// Non-secret reference pointing to an external secret manager entry.
/// Note: `vaultAuthSecret` is session-only and MUST NEVER be serialized to JSON;
/// it is persisted solely via encrypted `secret_store` when `saveVaultAuthSecret` is true.
struct SecretReference {
    SecretManagerKind kind = SecretManagerKind::None;
    QString referenceUri;
    QString vaultAddress;
    QString fieldName;
    VaultTransportMode vaultTransport = VaultTransportMode::HttpApi;
    VaultAuthMethod vaultAuthMethod = VaultAuthMethod::Token;
    QString vaultNamespace;
    QString vaultAuthMount;
    QString vaultAuthId;
    QString vaultCaFile;
    bool vaultInsecureSkipVerify = false;
    QString usernameField;
    bool saveVaultAuthSecret = false;
    QString vaultAuthSecret;

    bool operator==(const SecretReference &other) const;
    bool operator!=(const SecretReference &other) const { return !(*this == other); }
};

/// Ephemeral in-memory resolved secret value. Scrubbed on destruction.
struct SecretResolutionResult {
    bool ok = false;
    QString value;
    QString username;
    QString leaseId;
    qint64 leaseDurationSec = 0;
    qint64 expiresAtEpochSec = 0;
    bool renewable = false;
    bool fromCache = false;
    bool isDynamicCredential = false;
    QString error;
    QString sourceLabel;

    SecretResolutionResult() = default;
    SecretResolutionResult(const SecretResolutionResult &) = default;
    SecretResolutionResult &operator=(const SecretResolutionResult &) = default;
    SecretResolutionResult(SecretResolutionResult &&other) noexcept;
    SecretResolutionResult &operator=(SecretResolutionResult &&other) noexcept;
    ~SecretResolutionResult();

    void scrub() noexcept;
};

QString cloudAuthProviderKey(CloudAuthProvider provider);
CloudAuthProvider cloudAuthProviderFromKey(const QString &key);
QString cloudAuthProviderLabel(CloudAuthProvider provider);

QString secretManagerKindKey(SecretManagerKind kind);
SecretManagerKind secretManagerKindFromKey(const QString &key);
QString secretManagerKindLabel(SecretManagerKind kind);

QString vaultTransportModeKey(VaultTransportMode mode);
VaultTransportMode vaultTransportModeFromKey(const QString &key);
QString vaultTransportModeLabel(VaultTransportMode mode);

QString vaultAuthMethodKey(VaultAuthMethod method);
VaultAuthMethod vaultAuthMethodFromKey(const QString &key);
QString vaultAuthMethodLabel(VaultAuthMethod method);

/// Safe non-secret preview string describing the planned Vault HTTP request(s).
QString formatVaultHttpPreview(const SecretReference &ref);

/// Serializes non-secret cloud auth metadata to JSON (never stores tokens or passwords).
QJsonObject cloudAuthSpecToJson(const CloudAuthSpec &spec);
CloudAuthSpec cloudAuthSpecFromJson(const QJsonObject &obj);

/// Serializes external secret reference metadata to JSON (never stores secret values).
QJsonObject secretReferenceToJson(const SecretReference &ref);
SecretReference secretReferenceFromJson(const QJsonObject &obj);

/// Parses `op://vault/item/field`, `vault://kv/data/path#field`, or `bw://item-id#field`.
SecretReference parseSecretReferenceUri(const QString &uri);

/// Safe discrete CLI argument list builders (never invokes a shell).
QStringList buildAwsRdsTokenArgs(const CloudAuthSpec &spec);
QStringList buildAzureTokenArgs(const CloudAuthSpec &spec);
QStringList buildGcpAdcTokenArgs(const CloudAuthSpec &spec);
QStringList buildKerberosInitArgs(const CloudAuthSpec &spec);
QStringList buildKerberosListArgs(const CloudAuthSpec &spec);
QStringList buildOnePasswordArgs(const SecretReference &ref);
QStringList buildBitwardenArgs(const SecretReference &ref);
QStringList buildVaultArgs(const SecretReference &ref);

/// Resolves a short-lived cloud auth token using safe QProcess argument lists.
CloudAuthToken resolveCloudAuthToken(const CloudAuthSpec &spec,
                                     const Cancellation &cancel = cancellation(),
                                     int timeoutMs = 10000);

/// Resolves an external secret value into ephemeral memory using safe QProcess argument lists.
SecretResolutionResult resolveExternalSecret(const SecretReference &ref,
                                             const Cancellation &cancel = cancellation(),
                                             int timeoutMs = 10000);

struct GcpAdcDiscoveryResult {
    bool found = false;
    QString resolvedPath;
    QString credentialType;
    QString projectId;
    QString clientEmail;
    QString error;
};
GcpAdcDiscoveryResult discoverGcpAdcCredentials(const QString &overridePath = {});

struct AwsRdsIamValidation {
    bool valid = false;
    QString inferredRegion;
    QString error;
};
AwsRdsIamValidation validateAwsRdsIamTarget(const QString &host,
                                            int port,
                                            const QString &username,
                                            const QString &region = {});

struct SafeExternalCommandSpec {
    bool valid = false;
    QString program;
    QStringList arguments;
    bool shouldMaskInputUi = true;
    QString error;
};

SafeExternalCommandSpec parseSafePasswordExecCommand(const QString &commandLine,
                                                     bool isIamCommandAuth = true);

struct AwsSsmPortForwardSpec {
    QString instanceId;
    QString region;
    QString profileName;
    QString remoteHost;
    int remotePort = 5432;
    int localPort = 15432;
};

QStringList buildAwsSsmPortForwardArgs(const AwsSsmPortForwardSpec &spec);

enum class CloudAuthPromptKind {
    DatabasePassword = 0,
    AwsProfileOrIam,
    OAuthBrowser,
    ClientCertificate
};

CloudAuthPromptKind resolveCloudAuthPromptKind(bool useAwsIam,
                                               bool useOAuth,
                                               bool useClientCert);
QString diagnoseAwsRdsPgHbaNoEncryptionError(const QString &serverError,
                                             const QString &host);
QStringList parseAwsCredentialsProfileNames(const QString &iniContent);
QStringList buildAwsSsmPortForwardCommandArgs(const QString &targetInstanceId,
                                              const QString &remoteHost,
                                              int remotePort,
                                              int localPort,
                                              const QString &awsProfile = {},
                                              const QString &region = {});
struct CloudSqlPostgresTarget {
    bool valid = false;
    bool isInstanceConnectionName = false;
    QString project;
    QString region;
    QString instance;
    QString host;
    int port = 5432;
};
CloudSqlPostgresTarget normalizeCloudSqlPostgresTarget(const QString &hostOrInstanceName,
                                                       int port = 5432);
QVector<QPair<QString, QString>> buildPostgresKerberosGssOptions(
    const QString &gssEncMode = QStringLiteral("prefer"),
    const QString &krbSrvName = QStringLiteral("postgres"));
struct AwsSsoRoleCredentialsCheck {
    bool ok = false;
    bool timedOut = false;
    bool tokenExpired = false;
    int effectiveTimeoutMs = 15000;
    QString diagnostic;
};
AwsSsoRoleCredentialsCheck evaluateAwsSsoGetRoleCredentialsResult(
    int httpStatus,
    const QString &errorText,
    int configuredTimeoutMs = 15000);

} // namespace quesail
