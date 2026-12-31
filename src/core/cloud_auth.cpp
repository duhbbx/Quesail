#include "quesail/cloud_auth.hpp"
#include "quesail/i18n.hpp"
#include "quesail/vault_secret_client.hpp"

#include <QDateTime>
#include <QDeadlineTimer>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonValue>
#include <QProcess>
#include <QProcessEnvironment>
#include <QRegularExpression>
#include <QStandardPaths>

#include <cstdio>
#include <tuple>
#include <utility>

namespace quesail {
namespace {

constexpr qint64 kMaxCliOutputBytes = 256 * 1024;
constexpr int kMinTimeoutMs = 200;
constexpr int kMaxTimeoutMs = 120000;
constexpr int kPollSliceMs = 25;

void scrubSensitiveString(QString &s) noexcept {
    if (!s.isEmpty() && s.isDetached()) {
        volatile ushort *ptr = reinterpret_cast<volatile ushort *>(s.data());
        const int len = s.size();
        for (int i = 0; i < len; ++i)
            ptr[i] = 0;
    }
    s.clear();
}

void scrubSensitiveBytes(QByteArray &bytes) noexcept {
    if (!bytes.isEmpty() && bytes.isDetached()) {
        volatile char *ptr = reinterpret_cast<volatile char *>(bytes.data());
        const int len = bytes.size();
        for (int i = 0; i < len; ++i)
            ptr[i] = '\0';
    }
    bytes.clear();
}

bool hasUnsafeControlChars(const QString &value) {
    for (const QChar ch : value) {
        const ushort code = ch.unicode();
        if (code < 0x20 || code == 0x7f)
            return true;
    }
    return false;
}

QString sanitizeSpecField(const QString &value) {
    const QString trimmed = value.trimmed();
    return hasUnsafeControlChars(trimmed) ? QString{} : trimmed;
}

bool specHasUnsafeControlChars(const CloudAuthSpec &spec) {
    return hasUnsafeControlChars(spec.profileName) || hasUnsafeControlChars(spec.region) ||
           hasUnsafeControlChars(spec.endpointHost) || hasUnsafeControlChars(spec.dbUser) ||
           hasUnsafeControlChars(spec.tenantId) || hasUnsafeControlChars(spec.resourceScope) ||
           hasUnsafeControlChars(spec.krb5ConfigPath) || hasUnsafeControlChars(spec.kerberosPrincipal) ||
           hasUnsafeControlChars(spec.kerberosKeytabPath) || hasUnsafeControlChars(spec.kerberosServiceName);
}

bool refHasUnsafeControlChars(const SecretReference &ref) {
    return hasUnsafeControlChars(ref.referenceUri) || hasUnsafeControlChars(ref.vaultAddress) ||
           hasUnsafeControlChars(ref.fieldName) || hasUnsafeControlChars(ref.vaultNamespace) ||
           hasUnsafeControlChars(ref.vaultAuthMount) || hasUnsafeControlChars(ref.vaultAuthId) ||
           hasUnsafeControlChars(ref.vaultCaFile) || hasUnsafeControlChars(ref.usernameField);
}

QString effectiveAzureResourceScope(const CloudAuthSpec &spec) {
    const QString scope = spec.resourceScope.trimmed();
    if (!scope.isEmpty())
        return scope;
    const QString host = spec.endpointHost.trimmed().toLower();
    if (host.endsWith(QLatin1String(".database.azure.com")))
        return QStringLiteral("https://ossrdbms-aad.database.windows.net");
    if (host.endsWith(QLatin1String(".database.windows.net")))
        return QStringLiteral("https://database.windows.net/");
    return {};
}

QString stripSchemeBody(const QString &uri, const QLatin1String &schemePrefix) {
    const QString trimmed = uri.trimmed();
    if (!trimmed.startsWith(schemePrefix, Qt::CaseInsensitive))
        return {};
    return trimmed.mid(schemePrefix.size());
}

void splitPathAndFragment(const QString &body, QString &pathOut, QString &fragmentOut) {
    const int hashIdx = body.indexOf(QLatin1Char('#'));
    if (hashIdx >= 0) {
        pathOut = body.left(hashIdx).trimmed();
        fragmentOut = body.mid(hashIdx + 1).trimmed();
    } else {
        pathOut = body.trimmed();
        fragmentOut.clear();
    }
}

struct ProcessCapture {
    bool ok = false;
    bool cancelled = false;
    bool timedOut = false;
    int exitCode = -1;
    QByteArray stdoutBytes;
    QString error;

    ~ProcessCapture() { scrubSensitiveBytes(stdoutBytes); }
};

ProcessCapture runSafeCli(const QString &cliName,
                          const QStringList &args,
                          const QProcessEnvironment &env,
                          const Cancellation &cancel,
                          int timeoutMs) {
    ProcessCapture capture;
    if (cancel && cancel->load()) {
        capture.cancelled = true;
        capture.error = QStringLiteral("操作已取消。");
        return capture;
    }

    const QString executable = QStandardPaths::findExecutable(cliName);
    if (executable.isEmpty()) {
        capture.error = quesail::trText(QStringLiteral("未在本机 PATH 中找到 %1 CLI 工具，无法执行认证或密钥解析。")).arg(cliName);
        return capture;
    }

    QProcess process;
    process.setProcessEnvironment(env);
    process.setStandardInputFile(QProcess::nullDevice());
    process.start(executable, args);

    if (!process.waitForStarted(qMin(3000, qMax(kMinTimeoutMs, timeoutMs)))) {
        capture.error = quesail::trText(QStringLiteral("无法启动 %1 CLI 进程: %2")).arg(cliName, process.errorString());
        return capture;
    }

    QByteArray stderrBytes;
    const int boundedMs = qBound(kMinTimeoutMs, timeoutMs, kMaxTimeoutMs);
    QDeadlineTimer deadline(boundedMs);
    bool outputExceeded = false;

    auto drain = [&]() {
        capture.stdoutBytes += process.readAllStandardOutput();
        stderrBytes += process.readAllStandardError();
        if (capture.stdoutBytes.size() > kMaxCliOutputBytes || stderrBytes.size() > kMaxCliOutputBytes)
            outputExceeded = true;
    };

    while (process.state() != QProcess::NotRunning) {
        if (cancel && cancel->load()) {
            process.kill();
            process.waitForFinished(1000);
            capture.cancelled = true;
            scrubSensitiveBytes(capture.stdoutBytes);
            capture.error = QStringLiteral("操作已取消。");
            return capture;
        }
        if (deadline.hasExpired()) {
            process.kill();
            process.waitForFinished(1000);
            capture.timedOut = true;
            scrubSensitiveBytes(capture.stdoutBytes);
            char msgBuf[128] = {};
            std::snprintf(msgBuf, sizeof(msgBuf), "执行超时（超过 %d ms）。", boundedMs);
            capture.error = QStringLiteral("%1 %2").arg(cliName, QString::fromUtf8(msgBuf));
            return capture;
        }
        const int slice = static_cast<int>(qMin<qint64>(kPollSliceMs, qMax<qint64>(1, deadline.remainingTime())));
        process.waitForReadyRead(slice);
        drain();
        if (outputExceeded) {
            process.kill();
            process.waitForFinished(1000);
            scrubSensitiveBytes(capture.stdoutBytes);
            capture.error = quesail::trText(QStringLiteral("%1 输出超过最大限制 (%2 字节)。")).arg(cliName).arg(kMaxCliOutputBytes);
            return capture;
        }
    }

    drain();
    capture.exitCode = process.exitCode();
    if (process.exitStatus() != QProcess::NormalExit || process.exitCode() != 0) {
        scrubSensitiveBytes(capture.stdoutBytes);
        const QString errText = QString::fromUtf8(stderrBytes).trimmed();
        if (!errText.isEmpty()) {
            capture.error = quesail::trText(QStringLiteral("%1 执行失败: %2")).arg(cliName, errText.left(512));
        } else {
            char codeBuf[64] = {};
            std::snprintf(codeBuf, sizeof(codeBuf), "退出码 %d", capture.exitCode);
            capture.error = quesail::trText(QStringLiteral("%1 执行失败 (%2)。")).arg(cliName, QString::fromUtf8(codeBuf));
        }
        return capture;
    }

    capture.ok = true;
    return capture;
}

QString extractBitwardenField(const QJsonObject &item, const QString &fieldName) {
    const QString target = fieldName.trimmed();
    const QJsonObject loginObj = item.value(QStringLiteral("login")).toObject();
    if (target.isEmpty() || target == QLatin1String("password"))
        return loginObj.value(QStringLiteral("password")).toString();
    if (target == QLatin1String("username"))
        return loginObj.value(QStringLiteral("username")).toString();
    if (target == QLatin1String("notes"))
        return item.value(QStringLiteral("notes")).toString();

    const QJsonArray fields = item.value(QStringLiteral("fields")).toArray();
    for (const QJsonValue &entry : fields) {
        const QJsonObject fieldObj = entry.toObject();
        if (fieldObj.value(QStringLiteral("name")).toString() == target)
            return fieldObj.value(QStringLiteral("value")).toString();
    }
    return {};
}

QString extractVaultField(const QJsonObject &root, const QString &fieldName) {
    const QJsonObject outerData = root.value(QStringLiteral("data")).toObject();
    const QJsonObject kvData = outerData.contains(QStringLiteral("data")) && outerData.value(QStringLiteral("data")).isObject()
                                   ? outerData.value(QStringLiteral("data")).toObject()
                                   : outerData;
    const QString target = fieldName.trimmed();
    if (!target.isEmpty())
        return kvData.value(target).toString();
    if (kvData.contains(QStringLiteral("password")))
        return kvData.value(QStringLiteral("password")).toString();
    if (kvData.contains(QStringLiteral("value")))
        return kvData.value(QStringLiteral("value")).toString();
    return {};
}

} // namespace

bool CloudAuthSpec::operator==(const CloudAuthSpec &other) const {
    return std::tie(provider, profileName, region, endpointHost, endpointPort, dbUser, tenantId, resourceScope,
                    krb5ConfigPath, kerberosPrincipal, kerberosKeytabPath, kerberosServiceName,
                    kerberosUseTicketCache) ==
           std::tie(other.provider, other.profileName, other.region, other.endpointHost, other.endpointPort,
                    other.dbUser, other.tenantId, other.resourceScope,
                    other.krb5ConfigPath, other.kerberosPrincipal, other.kerberosKeytabPath,
                    other.kerberosServiceName, other.kerberosUseTicketCache);
}

CloudAuthToken::CloudAuthToken(CloudAuthToken &&other) noexcept
    : username(std::move(other.username)),
      secretToken(std::move(other.secretToken)),
      expiresAtEpochSec(other.expiresAtEpochSec),
      providerSummary(std::move(other.providerSummary)),
      error(std::move(other.error)) {
    other.expiresAtEpochSec = 0;
    other.scrub();
}

CloudAuthToken &CloudAuthToken::operator=(CloudAuthToken &&other) noexcept {
    if (this != &other) {
        scrub();
        username = std::move(other.username);
        secretToken = std::move(other.secretToken);
        expiresAtEpochSec = other.expiresAtEpochSec;
        providerSummary = std::move(other.providerSummary);
        error = std::move(other.error);
        other.expiresAtEpochSec = 0;
        other.scrub();
    }
    return *this;
}

CloudAuthToken::~CloudAuthToken() {
    scrub();
}

void CloudAuthToken::scrub() noexcept {
    scrubSensitiveString(secretToken);
}

bool SecretReference::operator==(const SecretReference &other) const {
    return std::tie(kind, referenceUri, vaultAddress, fieldName, vaultTransport, vaultAuthMethod,
                    vaultNamespace, vaultAuthMount, vaultAuthId, vaultCaFile,
                    vaultInsecureSkipVerify, usernameField, saveVaultAuthSecret, vaultAuthSecret) ==
           std::tie(other.kind, other.referenceUri, other.vaultAddress, other.fieldName,
                    other.vaultTransport, other.vaultAuthMethod, other.vaultNamespace,
                    other.vaultAuthMount, other.vaultAuthId, other.vaultCaFile,
                    other.vaultInsecureSkipVerify, other.usernameField, other.saveVaultAuthSecret,
                    other.vaultAuthSecret);
}

SecretResolutionResult::SecretResolutionResult(SecretResolutionResult &&other) noexcept
    : ok(other.ok),
      value(std::move(other.value)),
      username(std::move(other.username)),
      leaseId(std::move(other.leaseId)),
      leaseDurationSec(other.leaseDurationSec),
      expiresAtEpochSec(other.expiresAtEpochSec),
      renewable(other.renewable),
      fromCache(other.fromCache),
      isDynamicCredential(other.isDynamicCredential),
      error(std::move(other.error)),
      sourceLabel(std::move(other.sourceLabel)) {
    other.ok = false;
    other.leaseDurationSec = 0;
    other.expiresAtEpochSec = 0;
    other.renewable = false;
    other.fromCache = false;
    other.isDynamicCredential = false;
    other.scrub();
}

SecretResolutionResult &SecretResolutionResult::operator=(SecretResolutionResult &&other) noexcept {
    if (this != &other) {
        scrub();
        ok = other.ok;
        value = std::move(other.value);
        username = std::move(other.username);
        leaseId = std::move(other.leaseId);
        leaseDurationSec = other.leaseDurationSec;
        expiresAtEpochSec = other.expiresAtEpochSec;
        renewable = other.renewable;
        fromCache = other.fromCache;
        isDynamicCredential = other.isDynamicCredential;
        error = std::move(other.error);
        sourceLabel = std::move(other.sourceLabel);
        other.ok = false;
        other.leaseDurationSec = 0;
        other.expiresAtEpochSec = 0;
        other.renewable = false;
        other.fromCache = false;
        other.isDynamicCredential = false;
        other.scrub();
    }
    return *this;
}

SecretResolutionResult::~SecretResolutionResult() {
    scrub();
}

void SecretResolutionResult::scrub() noexcept {
    scrubSensitiveString(value);
    scrubSensitiveString(username);
    scrubSensitiveString(leaseId);
}

QString cloudAuthProviderKey(CloudAuthProvider provider) {
    switch (provider) {
    case CloudAuthProvider::None: return QStringLiteral("none");
    case CloudAuthProvider::AwsIamRds: return QStringLiteral("aws-iam-rds");
    case CloudAuthProvider::AwsSso: return QStringLiteral("aws-sso");
    case CloudAuthProvider::AzureEntraId: return QStringLiteral("azure-entra-id");
    case CloudAuthProvider::GcpAdcOAuth2: return QStringLiteral("gcp-adc-oauth2");
    case CloudAuthProvider::KerberosGssapi: return QStringLiteral("kerberos-gssapi");
    }
    return QStringLiteral("none");
}

CloudAuthProvider cloudAuthProviderFromKey(const QString &key) {
    const QString k = key.trimmed().toLower();
    if (k == QLatin1String("aws-iam-rds") || k == QLatin1String("aws_iam_rds") || k == QLatin1String("aws-iam"))
        return CloudAuthProvider::AwsIamRds;
    if (k == QLatin1String("aws-sso") || k == QLatin1String("aws_sso"))
        return CloudAuthProvider::AwsSso;
    if (k == QLatin1String("azure-entra-id") || k == QLatin1String("azure_entra_id") || k == QLatin1String("azure"))
        return CloudAuthProvider::AzureEntraId;
    if (k == QLatin1String("gcp-adc-oauth2") || k == QLatin1String("gcp_adc_oauth2") || k == QLatin1String("gcp"))
        return CloudAuthProvider::GcpAdcOAuth2;
    if (k == QLatin1String("kerberos-gssapi") || k == QLatin1String("kerberos_gssapi") || k == QLatin1String("kerberos"))
        return CloudAuthProvider::KerberosGssapi;
    return CloudAuthProvider::None;
}

QString cloudAuthProviderLabel(CloudAuthProvider provider) {
    switch (provider) {
    case CloudAuthProvider::None: return QStringLiteral("不使用云原生认证");
    case CloudAuthProvider::AwsIamRds: return QStringLiteral("AWS IAM RDS 临时令牌");
    case CloudAuthProvider::AwsSso: return QStringLiteral("AWS IAM Identity Center (SSO)");
    case CloudAuthProvider::AzureEntraId: return QStringLiteral("Azure Entra ID (AAD)");
    case CloudAuthProvider::GcpAdcOAuth2: return QStringLiteral("GCP ADC OAuth2 令牌");
    case CloudAuthProvider::KerberosGssapi: return QStringLiteral("Kerberos / GSSAPI");
    }
    return QStringLiteral("不使用云原生认证");
}

struct SecretManagerKindMeta {
    SecretManagerKind kind;
    const char *key;
    const char *label;
};

constexpr SecretManagerKindMeta kSecretManagerKindMeta[] = {
    {SecretManagerKind::None, "none", "不使用外部密钥管理"},
    {SecretManagerKind::HashiCorpVault, "hashicorp-vault", "HashiCorp Vault"},
    {SecretManagerKind::OnePasswordCli, "1password-cli", "1Password CLI (op)"},
    {SecretManagerKind::BitwardenCli, "bitwarden-cli", "Bitwarden CLI (bw)"},
};

const SecretManagerKindMeta &findSecretManagerKindMeta(SecretManagerKind kind) {
    for (int i = 0; i < int(sizeof(kSecretManagerKindMeta) / sizeof(kSecretManagerKindMeta[0])); ++i) {
        if (kSecretManagerKindMeta[i].kind == kind)
            return kSecretManagerKindMeta[i];
    }
    return kSecretManagerKindMeta[0];
}

QString secretManagerKindKey(SecretManagerKind kind) {
    return QString::fromLatin1(findSecretManagerKindMeta(kind).key);
}

SecretManagerKind secretManagerKindFromKey(const QString &key) {
    const QString k = key.trimmed().toLower();
    if (k == QLatin1String("hashicorp-vault") || k == QLatin1String("hashicorp_vault") || k == QLatin1String("vault"))
        return SecretManagerKind::HashiCorpVault;
    if (k == QLatin1String("1password-cli") || k == QLatin1String("1password_cli") || k == QLatin1String("op") ||
        k == QLatin1String("1password"))
        return SecretManagerKind::OnePasswordCli;
    if (k == QLatin1String("bitwarden-cli") || k == QLatin1String("bitwarden_cli") || k == QLatin1String("bw") ||
        k == QLatin1String("bitwarden"))
        return SecretManagerKind::BitwardenCli;
    return SecretManagerKind::None;
}

QString secretManagerKindLabel(SecretManagerKind kind) {
    return QString::fromUtf8(findSecretManagerKindMeta(kind).label);
}

QString vaultTransportModeKey(VaultTransportMode mode) {
    return mode == VaultTransportMode::Cli ? QStringLiteral("cli") : QStringLiteral("http-api");
}

VaultTransportMode vaultTransportModeFromKey(const QString &key) {
    const QString k = key.trimmed().toLower();
    if (k == QLatin1String("cli"))
        return VaultTransportMode::Cli;
    return VaultTransportMode::HttpApi;
}

QString vaultTransportModeLabel(VaultTransportMode mode) {
    return mode == VaultTransportMode::Cli
        ? QStringLiteral("Vault CLI 命令行")
        : QStringLiteral("原生 HTTP API（免装 CLI）");
}

QString vaultAuthMethodKey(VaultAuthMethod method) {
    switch (method) {
    case VaultAuthMethod::Token: return QStringLiteral("token");
    case VaultAuthMethod::AppRole: return QStringLiteral("approle");
    case VaultAuthMethod::Userpass: return QStringLiteral("userpass");
    }
    return QStringLiteral("token");
}

VaultAuthMethod vaultAuthMethodFromKey(const QString &key) {
    const QString k = key.trimmed().toLower();
    if (k == QLatin1String("approle") || k == QLatin1String("app_role"))
        return VaultAuthMethod::AppRole;
    if (k == QLatin1String("userpass") || k == QLatin1String("user_pass"))
        return VaultAuthMethod::Userpass;
    return VaultAuthMethod::Token;
}

QString vaultAuthMethodLabel(VaultAuthMethod method) {
    switch (method) {
    case VaultAuthMethod::Token: return QStringLiteral("Token 令牌");
    case VaultAuthMethod::AppRole: return QStringLiteral("AppRole (Role ID / Secret ID)");
    case VaultAuthMethod::Userpass: return QStringLiteral("Userpass (用户名 / 密码)");
    }
    return QStringLiteral("Token 令牌");
}

QString formatVaultHttpPreview(const SecretReference &ref) {
    const QString addr = !ref.vaultAddress.trimmed().isEmpty()
        ? ref.vaultAddress.trimmed()
        : QStringLiteral("<VAULT_ADDR>");
    QString path;
    QString uriField;
    splitPathAndFragment(stripSchemeBody(ref.referenceUri, QLatin1String("vault://")), path, uriField);
    while (path.startsWith(QLatin1Char('/')))
        path.remove(0, 1);
    const QString effectiveAddr = addr.endsWith(QLatin1Char('/')) ? addr.left(int(addr.size()) - 1) : addr;
    QStringList lines;
    const QString nsSuffix = ref.vaultNamespace.trimmed().isEmpty()
        ? QString{}
        : QStringLiteral(" [X-Vault-Namespace: %1]").arg(ref.vaultNamespace.trimmed());
    if (ref.vaultAuthMethod == VaultAuthMethod::AppRole) {
        const QString mount = ref.vaultAuthMount.trimmed().isEmpty() ? QStringLiteral("approle") : ref.vaultAuthMount.trimmed();
        lines << QStringLiteral("POST %1/v1/auth/%2/login (role_id=%3, secret_id=***)%4")
                     .arg(effectiveAddr, mount, ref.vaultAuthId.trimmed().isEmpty() ? QStringLiteral("<role_id>") : ref.vaultAuthId.trimmed(), nsSuffix);
    } else if (ref.vaultAuthMethod == VaultAuthMethod::Userpass) {
        const QString mount = ref.vaultAuthMount.trimmed().isEmpty() ? QStringLiteral("userpass") : ref.vaultAuthMount.trimmed();
        lines << QStringLiteral("POST %1/v1/auth/%2/login/%3 (password=***)%4")
                     .arg(effectiveAddr, mount, ref.vaultAuthId.trimmed().isEmpty() ? QStringLiteral("<username>") : ref.vaultAuthId.trimmed(), nsSuffix);
    }
    lines << QStringLiteral("GET %1/v1/%2%3")
                 .arg(effectiveAddr, path.isEmpty() ? QStringLiteral("<path>") : path, nsSuffix);
    if (isVaultDatabaseCredsPath(path))
        lines << QStringLiteral("(Database Secrets Engine: username + password + lease cache)");
    return lines.join(QLatin1Char('\n'));
}

QJsonObject cloudAuthSpecToJson(const CloudAuthSpec &spec) {
    QJsonObject obj;
    obj.insert(QStringLiteral("provider"), cloudAuthProviderKey(spec.provider));
    obj.insert(QStringLiteral("profileName"), sanitizeSpecField(spec.profileName));
    obj.insert(QStringLiteral("region"), sanitizeSpecField(spec.region));
    obj.insert(QStringLiteral("endpointHost"), sanitizeSpecField(spec.endpointHost));
    obj.insert(QStringLiteral("endpointPort"), spec.endpointPort);
    obj.insert(QStringLiteral("dbUser"), sanitizeSpecField(spec.dbUser));
    obj.insert(QStringLiteral("tenantId"), sanitizeSpecField(spec.tenantId));
    obj.insert(QStringLiteral("resourceScope"), sanitizeSpecField(spec.resourceScope));
    obj.insert(QStringLiteral("krb5ConfigPath"), sanitizeSpecField(spec.krb5ConfigPath));
    obj.insert(QStringLiteral("kerberosPrincipal"), sanitizeSpecField(spec.kerberosPrincipal));
    obj.insert(QStringLiteral("kerberosKeytabPath"), sanitizeSpecField(spec.kerberosKeytabPath));
    obj.insert(QStringLiteral("kerberosServiceName"), sanitizeSpecField(spec.kerberosServiceName));
    obj.insert(QStringLiteral("kerberosUseTicketCache"), spec.kerberosUseTicketCache);
    return obj;
}

CloudAuthSpec cloudAuthSpecFromJson(const QJsonObject &obj) {
    CloudAuthSpec spec;
    spec.provider = cloudAuthProviderFromKey(obj.value(QStringLiteral("provider")).toString());
    spec.profileName = sanitizeSpecField(obj.value(QStringLiteral("profileName")).toString());
    spec.region = sanitizeSpecField(obj.value(QStringLiteral("region")).toString());
    spec.endpointHost = sanitizeSpecField(obj.value(QStringLiteral("endpointHost")).toString());
    spec.endpointPort = obj.value(QStringLiteral("endpointPort")).toInt(0);
    spec.dbUser = sanitizeSpecField(obj.value(QStringLiteral("dbUser")).toString());
    spec.tenantId = sanitizeSpecField(obj.value(QStringLiteral("tenantId")).toString());
    spec.resourceScope = sanitizeSpecField(obj.value(QStringLiteral("resourceScope")).toString());
    spec.krb5ConfigPath = sanitizeSpecField(obj.value(QStringLiteral("krb5ConfigPath")).toString());
    spec.kerberosPrincipal = sanitizeSpecField(obj.value(QStringLiteral("kerberosPrincipal")).toString());
    spec.kerberosKeytabPath = sanitizeSpecField(obj.value(QStringLiteral("kerberosKeytabPath")).toString());
    spec.kerberosServiceName = sanitizeSpecField(obj.value(QStringLiteral("kerberosServiceName")).toString());
    spec.kerberosUseTicketCache = obj.value(QStringLiteral("kerberosUseTicketCache")).toBool(true);
    return spec;
}

QJsonObject secretReferenceToJson(const SecretReference &ref) {
    QJsonObject obj;
    obj.insert(QStringLiteral("kind"), secretManagerKindKey(ref.kind));
    obj.insert(QStringLiteral("referenceUri"), ref.referenceUri.trimmed());
    obj.insert(QStringLiteral("vaultAddress"), ref.vaultAddress.trimmed());
    obj.insert(QStringLiteral("fieldName"), ref.fieldName.trimmed());
    obj.insert(QStringLiteral("vaultTransport"), vaultTransportModeKey(ref.vaultTransport));
    obj.insert(QStringLiteral("vaultAuthMethod"), vaultAuthMethodKey(ref.vaultAuthMethod));
    obj.insert(QStringLiteral("vaultNamespace"), ref.vaultNamespace.trimmed());
    obj.insert(QStringLiteral("vaultAuthMount"), ref.vaultAuthMount.trimmed());
    obj.insert(QStringLiteral("vaultAuthId"), ref.vaultAuthId.trimmed());
    obj.insert(QStringLiteral("vaultCaFile"), ref.vaultCaFile.trimmed());
    obj.insert(QStringLiteral("vaultInsecureSkipVerify"), ref.vaultInsecureSkipVerify);
    obj.insert(QStringLiteral("usernameField"), ref.usernameField.trimmed());
    obj.insert(QStringLiteral("saveVaultAuthSecret"), ref.saveVaultAuthSecret);
    return obj;
}

SecretReference secretReferenceFromJson(const QJsonObject &obj) {
    SecretReference ref;
    ref.kind = secretManagerKindFromKey(obj.value(QStringLiteral("kind")).toString());
    ref.referenceUri = obj.value(QStringLiteral("referenceUri")).toString().trimmed();
    ref.vaultAddress = obj.value(QStringLiteral("vaultAddress")).toString().trimmed();
    ref.fieldName = obj.value(QStringLiteral("fieldName")).toString().trimmed();
    ref.vaultTransport = vaultTransportModeFromKey(obj.value(QStringLiteral("vaultTransport")).toString());
    ref.vaultAuthMethod = vaultAuthMethodFromKey(obj.value(QStringLiteral("vaultAuthMethod")).toString());
    ref.vaultNamespace = obj.value(QStringLiteral("vaultNamespace")).toString().trimmed();
    ref.vaultAuthMount = obj.value(QStringLiteral("vaultAuthMount")).toString().trimmed();
    ref.vaultAuthId = obj.value(QStringLiteral("vaultAuthId")).toString().trimmed();
    ref.vaultCaFile = obj.value(QStringLiteral("vaultCaFile")).toString().trimmed();
    ref.vaultInsecureSkipVerify = obj.value(QStringLiteral("vaultInsecureSkipVerify")).toBool(false);
    ref.usernameField = obj.value(QStringLiteral("usernameField")).toString().trimmed();
    ref.saveVaultAuthSecret = obj.value(QStringLiteral("saveVaultAuthSecret")).toBool(false);
    return ref;
}

SecretReference parseSecretReferenceUri(const QString &uri) {
    SecretReference ref;
    const QString trimmed = uri.trimmed();
    if (trimmed.isEmpty())
        return ref;

    ref.referenceUri = trimmed;
    if (trimmed.startsWith(QLatin1String("op://"), Qt::CaseInsensitive)) {
        ref.kind = SecretManagerKind::OnePasswordCli;
        const QString body = stripSchemeBody(trimmed, QLatin1String("op://"));
        const QStringList segments = body.split(QLatin1Char('/'), Qt::SkipEmptyParts);
        if (segments.size() >= 3)
            ref.fieldName = segments.last().trimmed();
        return ref;
    }

    if (trimmed.startsWith(QLatin1String("vault://"), Qt::CaseInsensitive)) {
        ref.kind = SecretManagerKind::HashiCorpVault;
        const QString body = stripSchemeBody(trimmed, QLatin1String("vault://"));
        QString secretPath;
        splitPathAndFragment(body, secretPath, ref.fieldName);
        return ref;
    }

    if (trimmed.startsWith(QLatin1String("bw://"), Qt::CaseInsensitive)) {
        ref.kind = SecretManagerKind::BitwardenCli;
        const QString body = stripSchemeBody(trimmed, QLatin1String("bw://"));
        QString itemId;
        splitPathAndFragment(body, itemId, ref.fieldName);
        return ref;
    }

    ref.kind = SecretManagerKind::None;
    return ref;
}

QStringList buildAwsRdsTokenArgs(const CloudAuthSpec &spec) {
    if (specHasUnsafeControlChars(spec))
        return {};
    QStringList args{QStringLiteral("rds"), QStringLiteral("generate-db-auth-token")};
    if (!spec.endpointHost.trimmed().isEmpty())
        args << QStringLiteral("--hostname") << spec.endpointHost.trimmed();
    if (spec.endpointPort > 0)
        args << QStringLiteral("--port") << QString::number(spec.endpointPort);
    if (!spec.region.trimmed().isEmpty())
        args << QStringLiteral("--region") << spec.region.trimmed();
    if (!spec.dbUser.trimmed().isEmpty())
        args << QStringLiteral("--username") << spec.dbUser.trimmed();
    if (!spec.profileName.trimmed().isEmpty())
        args << QStringLiteral("--profile") << spec.profileName.trimmed();
    return args;
}

QStringList buildAzureTokenArgs(const CloudAuthSpec &spec) {
    if (specHasUnsafeControlChars(spec))
        return {};
    QStringList args{QStringLiteral("account"), QStringLiteral("get-access-token"),
                     QStringLiteral("--output"), QStringLiteral("json")};
    const QString scope = effectiveAzureResourceScope(spec);
    if (!scope.isEmpty())
        args << QStringLiteral("--resource") << scope;
    if (!spec.tenantId.trimmed().isEmpty())
        args << QStringLiteral("--tenant") << spec.tenantId.trimmed();
    return args;
}

QStringList buildGcpAdcTokenArgs(const CloudAuthSpec &spec) {
    if (specHasUnsafeControlChars(spec))
        return {};
    QStringList args{QStringLiteral("auth"), QStringLiteral("application-default"),
                     QStringLiteral("print-access-token")};
    if (!spec.resourceScope.trimmed().isEmpty())
        args << QStringLiteral("--scopes") << spec.resourceScope.trimmed();
    if (!spec.profileName.trimmed().isEmpty())
        args << QStringLiteral("--impersonate-service-account") << spec.profileName.trimmed();
    return args;
}

QStringList buildKerberosInitArgs(const CloudAuthSpec &spec) {
    if (specHasUnsafeControlChars(spec))
        return {};
    const QString keytab = spec.kerberosKeytabPath.trimmed();
    const QString principal = spec.kerberosPrincipal.trimmed();
    if (keytab.isEmpty() || principal.isEmpty() ||
        keytab.startsWith(QLatin1Char('-')) || principal.startsWith(QLatin1Char('-')))
        return {};
    return {QStringLiteral("-kt"), keytab, principal};
}

QStringList buildKerberosListArgs(const CloudAuthSpec &spec) {
    if (specHasUnsafeControlChars(spec))
        return {};
    return {QStringLiteral("-s")};
}

QStringList buildOnePasswordArgs(const SecretReference &ref) {
    if (refHasUnsafeControlChars(ref))
        return {};
    const QString body = stripSchemeBody(ref.referenceUri, QLatin1String("op://"));
    if (body.isEmpty())
        return {};
    QString effectiveUri = ref.referenceUri.trimmed();
    const QStringList segments = body.split(QLatin1Char('/'), Qt::SkipEmptyParts);
    if (segments.size() == 2 && !ref.fieldName.trimmed().isEmpty()) {
        if (!effectiveUri.endsWith(QLatin1Char('/')))
            effectiveUri.append(QLatin1Char('/'));
        effectiveUri.append(ref.fieldName.trimmed());
    }
    QStringList args{QStringLiteral("read"), QStringLiteral("--no-newline")};
    if (!ref.vaultAddress.trimmed().isEmpty())
        args << QStringLiteral("--account") << ref.vaultAddress.trimmed();
    args << effectiveUri;
    return args;
}

QStringList buildBitwardenArgs(const SecretReference &ref) {
    if (refHasUnsafeControlChars(ref))
        return {};
    const QString body = stripSchemeBody(ref.referenceUri, QLatin1String("bw://"));
    if (body.isEmpty())
        return {};
    QString itemId;
    QString uriField;
    splitPathAndFragment(body, itemId, uriField);
    if (itemId.isEmpty() || itemId.startsWith(QLatin1Char('-')))
        return {};

    const QString field = !ref.fieldName.trimmed().isEmpty() ? ref.fieldName.trimmed() : uriField;
    if (field.isEmpty() || field == QLatin1String("password"))
        return {QStringLiteral("get"), QStringLiteral("password"), itemId};
    if (field == QLatin1String("username"))
        return {QStringLiteral("get"), QStringLiteral("username"), itemId};
    return {QStringLiteral("get"), QStringLiteral("item"), itemId};
}

QStringList buildVaultArgs(const SecretReference &ref) {
    if (refHasUnsafeControlChars(ref))
        return {};
    const QString body = stripSchemeBody(ref.referenceUri, QLatin1String("vault://"));
    if (body.isEmpty())
        return {};
    QString secretPath;
    QString uriField;
    splitPathAndFragment(body, secretPath, uriField);
    if (secretPath.isEmpty() || secretPath.startsWith(QLatin1Char('-')))
        return {};

    const QString field = !ref.fieldName.trimmed().isEmpty() ? ref.fieldName.trimmed() : uriField;
    QStringList args{QStringLiteral("kv"), QStringLiteral("get")};
    if (!ref.vaultAddress.trimmed().isEmpty())
        args << QStringLiteral("-address=%1").arg(ref.vaultAddress.trimmed());
    if (!field.isEmpty())
        args << QStringLiteral("-field=%1").arg(field);
    else
        args << QStringLiteral("-format=json");
    args << secretPath;
    return args;
}

CloudAuthToken resolveCloudAuthToken(const CloudAuthSpec &spec, const Cancellation &cancel, int timeoutMs) {
    CloudAuthToken token;
    if (cancel && cancel->load()) {
        token.error = QStringLiteral("云认证已取消。");
        return token;
    }

    if (specHasUnsafeControlChars(spec)) {
        token.error = QStringLiteral("云认证参数包含非法控制字符，已拒绝执行。");
        return token;
    }

    const QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    const qint64 nowSec = QDateTime::currentSecsSinceEpoch();

    switch (spec.provider) {
    case CloudAuthProvider::None:
        token.error = QStringLiteral("未配置云原生认证提供方。");
        return token;

    case CloudAuthProvider::AwsIamRds: {
        if (spec.endpointHost.trimmed().isEmpty()) {
            token.error = QStringLiteral("AWS IAM RDS 认证需要填写目标主机地址 (endpointHost)。");
            return token;
        }
        if (spec.region.trimmed().isEmpty()) {
            token.error = QStringLiteral("AWS IAM RDS 认证需要填写 AWS 区域 (region)。");
            return token;
        }
        if (spec.dbUser.trimmed().isEmpty()) {
            token.error = QStringLiteral("AWS IAM RDS 认证需要填写数据库用户名 (dbUser)。");
            return token;
        }
        const QStringList args = buildAwsRdsTokenArgs(spec);
        if (args.isEmpty()) {
            token.error = QStringLiteral("AWS IAM RDS 参数无效，无法构建 CLI 命令。");
            return token;
        }
        ProcessCapture cap = runSafeCli(QStringLiteral("aws"), args, env, cancel, timeoutMs);
        if (!cap.ok) {
            token.error = cap.error;
            return token;
        }
        token.secretToken = QString::fromUtf8(cap.stdoutBytes).trimmed();
        scrubSensitiveBytes(cap.stdoutBytes);
        if (token.secretToken.isEmpty()) {
            token.error = QStringLiteral("aws rds generate-db-auth-token 返回了空令牌。");
            return token;
        }
        token.username = spec.dbUser.trimmed();
        constexpr int kAwsRdsTokenTtlSec = 900;
        token.expiresAtEpochSec = nowSec + kAwsRdsTokenTtlSec;
        char summaryBuf[128] = {};
        std::snprintf(summaryBuf, sizeof(summaryBuf), "AWS IAM RDS 临时令牌 (%d 秒有效期)", kAwsRdsTokenTtlSec);
        token.providerSummary = QString::fromUtf8(summaryBuf);
        return token;
    }

    case CloudAuthProvider::AwsSso: {
        if (spec.profileName.trimmed().isEmpty()) {
            token.error = QStringLiteral("AWS SSO 认证需要填写 AWS Profile 名称。");
            return token;
        }
        if (!spec.endpointHost.trimmed().isEmpty() && !spec.region.trimmed().isEmpty() &&
            !spec.dbUser.trimmed().isEmpty()) {
            const QStringList args = buildAwsRdsTokenArgs(spec);
            ProcessCapture cap = runSafeCli(QStringLiteral("aws"), args, env, cancel, timeoutMs);
            if (!cap.ok) {
                token.error = cap.error;
                return token;
            }
            token.secretToken = QString::fromUtf8(cap.stdoutBytes).trimmed();
            scrubSensitiveBytes(cap.stdoutBytes);
            if (token.secretToken.isEmpty()) {
                token.error = QStringLiteral("AWS SSO 未能生成数据库认证令牌。");
                return token;
            }
            token.username = spec.dbUser.trimmed();
            token.expiresAtEpochSec = nowSec + 900;
            token.providerSummary = QStringLiteral("AWS SSO -> IAM RDS 临时令牌");
            return token;
        }

        const QStringList args{QStringLiteral("configure"), QStringLiteral("export-credentials"),
                               QStringLiteral("--profile"), spec.profileName.trimmed(),
                               QStringLiteral("--format"), QStringLiteral("process")};
        ProcessCapture cap = runSafeCli(QStringLiteral("aws"), args, env, cancel, timeoutMs);
        if (!cap.ok) {
            token.error = cap.error;
            return token;
        }
        const QJsonObject obj = QJsonDocument::fromJson(cap.stdoutBytes).object();
        scrubSensitiveBytes(cap.stdoutBytes);
        token.secretToken = obj.value(QStringLiteral("SessionToken")).toString();
        if (token.secretToken.isEmpty())
            token.secretToken = obj.value(QStringLiteral("SecretAccessKey")).toString();
        if (token.secretToken.isEmpty()) {
            token.error = QStringLiteral("AWS SSO 凭据导出结果中缺少 SessionToken。");
            return token;
        }
        token.username = !spec.dbUser.trimmed().isEmpty() ? spec.dbUser.trimmed() : spec.profileName.trimmed();
        const QString expIso = obj.value(QStringLiteral("Expiration")).toString();
        const QDateTime expDt = QDateTime::fromString(expIso, Qt::ISODate);
        token.expiresAtEpochSec = expDt.isValid() ? expDt.toSecsSinceEpoch() : (nowSec + 3600);
        token.providerSummary = QStringLiteral("AWS IAM Identity Center (SSO)");
        return token;
    }

    case CloudAuthProvider::AzureEntraId: {
        const QString scope = effectiveAzureResourceScope(spec);
        if (scope.isEmpty()) {
            token.error = QStringLiteral("Azure Entra ID 认证需要填写 Resource Scope 或目标主机地址。");
            return token;
        }
        const QStringList args = buildAzureTokenArgs(spec);
        if (args.isEmpty()) {
            token.error = QStringLiteral("Azure Entra ID 参数无效，无法构建 CLI 命令。");
            return token;
        }
        ProcessCapture cap = runSafeCli(QStringLiteral("az"), args, env, cancel, timeoutMs);
        if (!cap.ok) {
            token.error = cap.error;
            return token;
        }
        const QJsonObject obj = QJsonDocument::fromJson(cap.stdoutBytes).object();
        scrubSensitiveBytes(cap.stdoutBytes);
        token.secretToken = obj.value(QStringLiteral("accessToken")).toString();
        if (token.secretToken.isEmpty()) {
            token.error = QStringLiteral("az account get-access-token 未返回 accessToken。");
            return token;
        }
        token.username = spec.dbUser.trimmed();
        const qint64 expiresOn = obj.value(QStringLiteral("expires_on")).toVariant().toLongLong();
        if (expiresOn > 0) {
            token.expiresAtEpochSec = expiresOn;
        } else {
            const QDateTime expDt = QDateTime::fromString(obj.value(QStringLiteral("expiresOn")).toString(), Qt::ISODate);
            token.expiresAtEpochSec = expDt.isValid() ? expDt.toSecsSinceEpoch() : (nowSec + 3600);
        }
        token.providerSummary = QStringLiteral("Azure Entra ID OAuth2 令牌");
        return token;
    }

    case CloudAuthProvider::GcpAdcOAuth2: {
        const QStringList args = buildGcpAdcTokenArgs(spec);
        if (args.isEmpty()) {
            token.error = QStringLiteral("GCP ADC 参数无效，无法构建 CLI 命令。");
            return token;
        }
        ProcessCapture cap = runSafeCli(QStringLiteral("gcloud"), args, env, cancel, timeoutMs);
        if (!cap.ok) {
            token.error = cap.error;
            return token;
        }
        token.secretToken = QString::fromUtf8(cap.stdoutBytes).trimmed();
        scrubSensitiveBytes(cap.stdoutBytes);
        if (token.secretToken.isEmpty()) {
            token.error = QStringLiteral("gcloud ADC 未返回有效 OAuth2 访问令牌。");
            return token;
        }
        token.username = spec.dbUser.trimmed();
        token.expiresAtEpochSec = nowSec + 3600;
        token.providerSummary = QStringLiteral("GCP Application Default Credentials OAuth2");
        return token;
    }

    case CloudAuthProvider::KerberosGssapi: {
        const QString keytab = spec.kerberosKeytabPath.trimmed();
        const QString principal = spec.kerberosPrincipal.trimmed();
        const QString krb5Conf = spec.krb5ConfigPath.trimmed();
        if (!spec.kerberosUseTicketCache && keytab.isEmpty()) {
            token.error = QStringLiteral("已禁用 Kerberos 票据缓存且未配置 Keytab 文件路径。");
            return token;
        }
        if (!keytab.isEmpty() && principal.isEmpty()) {
            token.error = QStringLiteral("Kerberos Keytab 认证需要填写主体名称 (kerberosPrincipal)。");
            return token;
        }

        QProcessEnvironment krbEnv = env;
        if (!krb5Conf.isEmpty())
            krbEnv.insert(QStringLiteral("KRB5_CONFIG"), krb5Conf);

        if (!keytab.isEmpty() && !principal.isEmpty()) {
            const QStringList initArgs = buildKerberosInitArgs(spec);
            if (initArgs.isEmpty()) {
                token.error = QStringLiteral("Kerberos Keytab 参数无效，无法构建 kinit 命令。");
                return token;
            }
            ProcessCapture cap = runSafeCli(QStringLiteral("kinit"), initArgs, krbEnv, cancel, timeoutMs);
            if (!cap.ok) {
                token.error = cap.error;
                return token;
            }
            scrubSensitiveBytes(cap.stdoutBytes);
            token.username = !spec.dbUser.trimmed().isEmpty() ? spec.dbUser.trimmed() : principal;
            token.expiresAtEpochSec = nowSec + 3600;
            token.providerSummary = QStringLiteral("Kerberos / GSSAPI Keytab 票据已就绪");
            return token;
        }

        if (principal.isEmpty() && spec.profileName.trimmed().isEmpty() &&
            spec.endpointHost.trimmed().isEmpty() && spec.dbUser.trimmed().isEmpty()) {
            token.error = QStringLiteral("Kerberos / GSSAPI 认证需要填写主体名称 (Principal/Profile) 或目标主机地址。");
            return token;
        }

        const QStringList listArgs = buildKerberosListArgs(spec);
        if (listArgs.isEmpty()) {
            token.error = QStringLiteral("Kerberos 参数无效，无法构建 klist 命令。");
            return token;
        }
        ProcessCapture cap = runSafeCli(QStringLiteral("klist"), listArgs, krbEnv, cancel, timeoutMs);
        if (!cap.ok) {
            token.error = cap.error;
            return token;
        }
        scrubSensitiveBytes(cap.stdoutBytes);
        token.username = !spec.dbUser.trimmed().isEmpty()
                             ? spec.dbUser.trimmed()
                             : (!principal.isEmpty() ? principal : spec.profileName.trimmed());
        token.expiresAtEpochSec = nowSec + 3600;
        token.providerSummary = QStringLiteral("Kerberos / GSSAPI 票据缓存已就绪");
        return token;
    }
    }

    token.error = QStringLiteral("不支持的云认证提供方。");
    return token;
}

SecretResolutionResult resolveExternalSecret(const SecretReference &ref, const Cancellation &cancel, int timeoutMs) {
    SecretResolutionResult result;
    if (cancel && cancel->load()) {
        result.error = QStringLiteral("外部密钥解析已取消。");
        return result;
    }

    if (refHasUnsafeControlChars(ref)) {
        result.error = QStringLiteral("外部密钥引用包含非法控制字符，已拒绝执行。");
        return result;
    }

    SecretReference effective = ref;
    if (effective.kind == SecretManagerKind::None && !effective.referenceUri.trimmed().isEmpty()) {
        const SecretReference parsed = parseSecretReferenceUri(effective.referenceUri);
        effective.kind = parsed.kind;
        if (effective.fieldName.trimmed().isEmpty())
            effective.fieldName = parsed.fieldName;
    }

    if (effective.kind == SecretManagerKind::None) {
        result.error = QStringLiteral("未配置有效的外部密钥管理器类型或参考 URI。");
        return result;
    }

    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();

    switch (effective.kind) {
    case SecretManagerKind::None:
        result.error = QStringLiteral("未配置外部密钥管理器。");
        return result;

    case SecretManagerKind::OnePasswordCli: {
        const QStringList args = buildOnePasswordArgs(effective);
        if (args.isEmpty()) {
            result.error = QStringLiteral("1Password CLI 引用 URI 格式无效，应为 op://vault/item/field。");
            return result;
        }
        ProcessCapture cap = runSafeCli(QStringLiteral("op"), args, env, cancel, timeoutMs);
        if (!cap.ok) {
            result.error = cap.error;
            return result;
        }
        result.value = QString::fromUtf8(cap.stdoutBytes);
        while (result.value.endsWith(QLatin1Char('\n')) || result.value.endsWith(QLatin1Char('\r')))
            result.value.chop(1);
        scrubSensitiveBytes(cap.stdoutBytes);
        if (result.value.isEmpty()) {
            result.error = QStringLiteral("1Password CLI 返回了空密钥值。");
            return result;
        }
        result.ok = true;
        result.sourceLabel = secretManagerKindLabel(SecretManagerKind::OnePasswordCli);
        return result;
    }

    case SecretManagerKind::BitwardenCli: {
        const QStringList args = buildBitwardenArgs(effective);
        if (args.isEmpty()) {
            result.error = QStringLiteral("Bitwarden CLI 引用 URI 格式无效，应为 bw://item-id#field。");
            return result;
        }
        ProcessCapture cap = runSafeCli(QStringLiteral("bw"), args, env, cancel, timeoutMs);
        if (!cap.ok) {
            result.error = cap.error;
            return result;
        }
        if (args.size() >= 2 && args.at(1) == QLatin1String("item")) {
            const QJsonObject item = QJsonDocument::fromJson(cap.stdoutBytes).object();
            scrubSensitiveBytes(cap.stdoutBytes);
            QString path;
            QString uriField;
            splitPathAndFragment(stripSchemeBody(effective.referenceUri, QLatin1String("bw://")), path, uriField);
            const QString field = !effective.fieldName.trimmed().isEmpty() ? effective.fieldName.trimmed() : uriField;
            result.value = extractBitwardenField(item, field);
        } else {
            result.value = QString::fromUtf8(cap.stdoutBytes);
            while (result.value.endsWith(QLatin1Char('\n')) || result.value.endsWith(QLatin1Char('\r')))
                result.value.chop(1);
            scrubSensitiveBytes(cap.stdoutBytes);
        }
        if (result.value.isEmpty()) {
            result.error = QStringLiteral("Bitwarden CLI 未返回对应字段的密钥值。");
            return result;
        }
        result.ok = true;
        result.sourceLabel = secretManagerKindLabel(SecretManagerKind::BitwardenCli);
        return result;
    }

    case SecretManagerKind::HashiCorpVault: {
        if (effective.vaultTransport == VaultTransportMode::HttpApi)
            return resolveVaultSecretHttp(effective, cancel, timeoutMs, true);
        const QStringList args = buildVaultArgs(effective);
        if (args.isEmpty()) {
            result.error = QStringLiteral("HashiCorp Vault 引用 URI 格式无效，应为 vault://kv/data/path#field。");
            return result;
        }
        if (!effective.vaultAddress.trimmed().isEmpty())
            env.insert(QStringLiteral("VAULT_ADDR"), effective.vaultAddress.trimmed());
        if (!effective.vaultNamespace.trimmed().isEmpty())
            env.insert(QStringLiteral("VAULT_NAMESPACE"), effective.vaultNamespace.trimmed());
        if (effective.vaultAuthMethod == VaultAuthMethod::Token && !effective.vaultAuthSecret.trimmed().isEmpty())
            env.insert(QStringLiteral("VAULT_TOKEN"), effective.vaultAuthSecret.trimmed());
        ProcessCapture cap = runSafeCli(QStringLiteral("vault"), args, env, cancel, timeoutMs);
        if (!cap.ok) {
            result.error = cap.error;
            return result;
        }
        QString path;
        QString uriField;
        splitPathAndFragment(stripSchemeBody(effective.referenceUri, QLatin1String("vault://")), path, uriField);
        const QString field = !effective.fieldName.trimmed().isEmpty() ? effective.fieldName.trimmed() : uriField;
        if (!field.isEmpty()) {
            result.value = QString::fromUtf8(cap.stdoutBytes);
            while (result.value.endsWith(QLatin1Char('\n')) || result.value.endsWith(QLatin1Char('\r')))
                result.value.chop(1);
            scrubSensitiveBytes(cap.stdoutBytes);
        } else {
            const QJsonObject root = QJsonDocument::fromJson(cap.stdoutBytes).object();
            scrubSensitiveBytes(cap.stdoutBytes);
            result.value = extractVaultField(root, field);
        }
        if (result.value.isEmpty()) {
            result.error = QStringLiteral("HashiCorp Vault 未返回对应字段的密钥值。");
            return result;
        }
        result.ok = true;
        result.sourceLabel = secretManagerKindLabel(SecretManagerKind::HashiCorpVault);
        return result;
    }
    }

    result.error = QStringLiteral("不支持的外部密钥管理器类型。");
    return result;
}

GcpAdcDiscoveryResult discoverGcpAdcCredentials(const QString &overridePath) {
    GcpAdcDiscoveryResult out;
    QString path = overridePath.trimmed();
    if (path.isEmpty())
        path = qEnvironmentVariable("GOOGLE_APPLICATION_CREDENTIALS").trimmed();
    if (path.isEmpty())
        path = QDir::home().filePath(QStringLiteral(".config/gcloud/application_default_credentials.json"));

    out.resolvedPath = path;
    const QFileInfo info(path);
    if (!info.exists() || !info.isFile()) {
        out.error = QStringLiteral("未找到 GCP ADC 凭据文件");
        return out;
    }
    if (info.size() <= 0 || info.size() > 1024 * 1024) {
        out.error = QStringLiteral("GCP ADC 凭据文件大小无效");
        return out;
    }

    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        out.error = quesail::trText(QStringLiteral("无法读取 GCP ADC 凭据文件：%1")).arg(file.errorString());
        return out;
    }

    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(file.readAll(), &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) {
        out.error = QStringLiteral("GCP ADC 凭据文件 JSON 格式无效");
        return out;
    }

    const QJsonObject obj = doc.object();
    out.credentialType = obj.value(QStringLiteral("type")).toString().trimmed();
    if (out.credentialType.isEmpty()) {
        out.error = QStringLiteral("GCP ADC 文件缺少 type 字段");
        return out;
    }
    out.projectId = obj.value(QStringLiteral("quota_project_id")).toString().trimmed();
    if (out.projectId.isEmpty())
        out.projectId = obj.value(QStringLiteral("project_id")).toString().trimmed();
    out.clientEmail = obj.value(QStringLiteral("client_email")).toString().trimmed();
    out.found = true;
    return out;
}

AwsRdsIamValidation validateAwsRdsIamTarget(const QString &host,
                                            int port,
                                            const QString &username,
                                            const QString &region) {
    AwsRdsIamValidation out;
    const QString h = host.trimmed();
    const QString u = username.trimmed();
    if (h.isEmpty()) {
        out.error = QStringLiteral("RDS endpoint host must not be empty.");
        return out;
    }
    if (port < 1 || port > 65535) {
        out.error = QStringLiteral("RDS port must be between 1 and 65535.");
        return out;
    }
    if (u.isEmpty()) {
        out.error = QStringLiteral("IAM database username must not be empty.");
        return out;
    }

    QString resolvedRegion = region.trimmed().toLower();
    if (resolvedRegion.isEmpty()) {
        static const QRegularExpression rdsHostRe(
            QStringLiteral("\\.([a-z]{2}(?:-[a-z]+)+-\\d+)\\.rds\\.amazonaws\\.com(?:\\.cn)?\\z"),
            QRegularExpression::CaseInsensitiveOption);
        const auto m = rdsHostRe.match(h);
        if (m.hasMatch())
            resolvedRegion = m.captured(1).toLower();
    }

    static const QRegularExpression regionRe(QStringLiteral("\\A[a-z]{2}(?:-[a-z]+)+-\\d+\\z"));
    if (resolvedRegion.isEmpty() || !regionRe.match(resolvedRegion).hasMatch()) {
        out.error = QStringLiteral("Valid AWS region is required (could not infer from hostname).");
        return out;
    }

    out.valid = true;
    out.inferredRegion = resolvedRegion;
    return out;
}

SafeExternalCommandSpec parseSafePasswordExecCommand(const QString &commandLine,
                                                     bool isIamCommandAuth) {
    SafeExternalCommandSpec spec;
    spec.shouldMaskInputUi = !isIamCommandAuth;

    const QString trimmed = commandLine.trimmed();
    if (trimmed.isEmpty() || trimmed.contains(QChar::Null) ||
        trimmed.contains(QLatin1Char('\n')) || trimmed.contains(QLatin1Char('\r'))) {
        spec.error = QStringLiteral("外部认证命令不能为空，且不能包含控制或换行字符。");
        return spec;
    }

    QStringList tokens;
    QString current;
    bool inSingle = false;
    bool inDouble = false;
    bool hasToken = false;

    for (int i = 0; i < trimmed.size(); ++i) {
        const QChar ch = trimmed.at(i);
        if (ch == QLatin1Char('\\') && !inSingle && i + 1 < trimmed.size()) {
            const QChar next = trimmed.at(i + 1);
            if (next.isSpace() || next == QLatin1Char('"') || next == QLatin1Char('\'') || next == QLatin1Char('\\')) {
                current.append(next);
                hasToken = true;
                ++i;
                continue;
            }
        }
        if (ch == QLatin1Char('\'') && !inDouble) {
            inSingle = !inSingle;
            hasToken = true;
            continue;
        }
        if (ch == QLatin1Char('"') && !inSingle) {
            inDouble = !inDouble;
            hasToken = true;
            continue;
        }
        if (!inSingle && !inDouble) {
            if (ch == QLatin1Char(';') || ch == QLatin1Char('|') || ch == QLatin1Char('&') ||
                ch == QLatin1Char('`') || ch == QLatin1Char('>') || ch == QLatin1Char('<') ||
                (ch == QLatin1Char('$') && i + 1 < trimmed.size() && trimmed.at(i + 1) == QLatin1Char('('))) {
                spec.error = QStringLiteral("外部认证命令禁止使用管道、重定向或命令替换等 Shell 语法。");
                return spec;
            }
            if (ch.isSpace()) {
                if (hasToken) {
                    tokens.append(current);
                    current.clear();
                    hasToken = false;
                }
                continue;
            }
        }
        current.append(ch);
        hasToken = true;
    }
    if (inSingle || inDouble) {
        spec.error = QStringLiteral("外部认证命令引号未闭合。");
        return spec;
    }
    if (hasToken)
        tokens.append(current);

    if (tokens.isEmpty() || tokens.first().trimmed().isEmpty()) {
        spec.error = QStringLiteral("缺少外部认证可执行程序名称。");
        return spec;
    }

    spec.valid = true;
    spec.program = tokens.first();
    spec.arguments = tokens.mid(1);
    return spec;
}

QStringList buildAwsSsmPortForwardArgs(const AwsSsmPortForwardSpec &spec) {
    const QString instanceId = spec.instanceId.trimmed();
    const QString region = spec.region.trimmed().toLower();
    const QString profile = spec.profileName.trimmed();
    const QString remoteHost = spec.remoteHost.trimmed();

    static const QRegularExpression kInstanceRe(QStringLiteral("^(?:i|mi)-[0-9a-fA-F]{8,32}$"));
    static const QRegularExpression kRegionRe(QStringLiteral("^[a-z]{2}(?:-[a-z]+)+-\\d+$"));
    if (!kInstanceRe.match(instanceId).hasMatch())
        throw std::runtime_error("AWS SSM 实例 ID 格式无效（需为 i-... 或 mi-...）。");
    if (!kRegionRe.match(region).hasMatch())
        throw std::runtime_error("AWS SSM 区域标识格式无效。");
    if (spec.remotePort < 1 || spec.remotePort > 65535 ||
        spec.localPort < 1 || spec.localPort > 65535) {
        throw std::runtime_error("AWS SSM 端口转发端口号必须在 1 到 65535 之间。");
    }

    auto safeToken = [](const QString &tok) {
        if (tok.contains(QChar::Null))
            return false;
        for (const QChar ch : tok) {
            if (ch.isSpace() || ch == QLatin1Char(';') || ch == QLatin1Char('&') ||
                ch == QLatin1Char('|') || ch == QLatin1Char('$') || ch == QLatin1Char('`')) {
                return false;
            }
        }
        return true;
    };
    if (!remoteHost.isEmpty() && !safeToken(remoteHost))
        throw std::runtime_error("AWS SSM 远端数据库主机名包含非法字符。");
    if (!profile.isEmpty() && !safeToken(profile))
        throw std::runtime_error("AWS SSM Profile 名称包含非法字符。");

    QJsonObject params;
    params.insert(QStringLiteral("portNumber"), QJsonArray{QString::number(spec.remotePort)});
    params.insert(QStringLiteral("localPortNumber"), QJsonArray{QString::number(spec.localPort)});
    QString docName = QStringLiteral("AWS-StartPortForwardingSession");
    if (!remoteHost.isEmpty()) {
        docName = QStringLiteral("AWS-StartPortForwardingSessionToRemoteHost");
        params.insert(QStringLiteral("host"), QJsonArray{remoteHost});
    }

    QStringList args;
    args << QStringLiteral("ssm") << QStringLiteral("start-session")
         << QStringLiteral("--target") << instanceId
         << QStringLiteral("--document-name") << docName
         << QStringLiteral("--parameters")
         << QString::fromUtf8(QJsonDocument(params).toJson(QJsonDocument::Compact))
         << QStringLiteral("--region") << region;
    if (!profile.isEmpty())
        args << QStringLiteral("--profile") << profile;
    return args;
}

CloudAuthPromptKind resolveCloudAuthPromptKind(bool useAwsIam,
                                               bool useOAuth,
                                               bool useClientCert) {
    if (useAwsIam)
        return CloudAuthPromptKind::AwsProfileOrIam;
    if (useOAuth)
        return CloudAuthPromptKind::OAuthBrowser;
    if (useClientCert)
        return CloudAuthPromptKind::ClientCertificate;
    return CloudAuthPromptKind::DatabasePassword;
}

QString diagnoseAwsRdsPgHbaNoEncryptionError(const QString &serverError,
                                             const QString &host) {
    const QString err = serverError.trimmed();
    if (err.contains(QLatin1String("pg_hba.conf"), Qt::CaseInsensitive) &&
        err.contains(QLatin1String("no encryption"), Qt::CaseInsensitive)) {
        const bool isRds = host.trimmed().toLower().endsWith(QLatin1String(".rds.amazonaws.com"));
        if (isRds) {
            return QStringLiteral("AWS RDS PostgreSQL 要求启用 SSL/TLS 加密连接，请在连接设置中将 SSL 模式设为 require 或 verify-full。");
        }
        return QStringLiteral("服务端 pg_hba.conf 拒绝非加密连接，请在连接设置中启用 SSL（require 或 verify-ca）。");
    }
    return {};
}

QStringList parseAwsCredentialsProfileNames(const QString &iniContent) {
    QStringList profiles;
    QSet<QString> seen;
    const QStringList lines = iniContent.split(QLatin1Char('\n'));
    static const QRegularExpression sectionRe(QStringLiteral("^\\s*\\[([^\\]]+)\\]\\s*(?:#.*)?$"));
    for (const QString &line : lines) {
        const auto m = sectionRe.match(line);
        if (!m.hasMatch())
            continue;
        QString name = m.captured(1).trimmed();
        if (name.startsWith(QLatin1String("profile "), Qt::CaseInsensitive))
            name = name.mid(8).trimmed();
        if (!name.isEmpty() && !seen.contains(name)) {
            seen.insert(name);
            profiles.append(name);
        }
    }
    return profiles;
}

QStringList buildAwsSsmPortForwardCommandArgs(const QString &targetInstanceId,
                                              const QString &remoteHost,
                                              int remotePort,
                                              int localPort,
                                              const QString &awsProfile,
                                              const QString &region) {
    const QString instance = targetInstanceId.trimmed();
    const QString rHost = remoteHost.trimmed();
    if (instance.isEmpty() || rHost.isEmpty() ||
        remotePort <= 0 || remotePort > 65535 ||
        localPort <= 0 || localPort > 65535)
        return {};
    const QString paramsJson = QStringLiteral("{\"host\":[\"%1\"],\"portNumber\":[\"%2\"],\"localPortNumber\":[\"%3\"]}")
                                   .arg(rHost)
                                   .arg(remotePort)
                                   .arg(localPort);
    QStringList args{
        QStringLiteral("ssm"),
        QStringLiteral("start-session"),
        QStringLiteral("--target"), instance,
        QStringLiteral("--document-name"), QStringLiteral("AWS-StartPortForwardingSessionToRemoteHost"),
        QStringLiteral("--parameters"), paramsJson,
    };
    const QString prof = awsProfile.trimmed();
    if (!prof.isEmpty())
        args << QStringLiteral("--profile") << prof;
    const QString reg = region.trimmed();
    if (!reg.isEmpty())
        args << QStringLiteral("--region") << reg;
    return args;
}

CloudSqlPostgresTarget normalizeCloudSqlPostgresTarget(const QString &hostOrInstanceName,
                                                       int port) {
    CloudSqlPostgresTarget out;
    const QString raw = hostOrInstanceName.trimmed();
    if (raw.isEmpty() || raw.contains(QChar::Null))
        return out;
    out.port = (port > 0 && port <= 65535) ? port : 5432;
    const QStringList parts = raw.split(QLatin1Char(':'), Qt::SkipEmptyParts);
    if (parts.size() == 3 && !raw.contains(QLatin1Char('/'))) {
        out.valid = true;
        out.isInstanceConnectionName = true;
        out.project = parts.at(0);
        out.region = parts.at(1);
        out.instance = parts.at(2);
        return out;
    }
    out.valid = true;
    out.host = raw;
    return out;
}

QVector<QPair<QString, QString>> buildPostgresKerberosGssOptions(const QString &gssEncMode,
                                                                 const QString &krbSrvName) {
    const QString mode = gssEncMode.trimmed().toLower();
    const QString effMode = (mode == QLatin1String("disable") || mode == QLatin1String("require"))
        ? mode
        : QStringLiteral("prefer");
    const QString srv = krbSrvName.trimmed().isEmpty() ? QStringLiteral("postgres") : krbSrvName.trimmed();
    return {
        {QStringLiteral("gssencmode"), effMode},
        {QStringLiteral("krbsrvname"), srv},
    };
}

AwsSsoRoleCredentialsCheck evaluateAwsSsoGetRoleCredentialsResult(
    int httpStatus,
    const QString &errorText,
    int configuredTimeoutMs) {
    AwsSsoRoleCredentialsCheck res;
    res.effectiveTimeoutMs = (configuredTimeoutMs <= 0)
        ? 15000
        : qBound(5000, configuredTimeoutMs, 60000);
    const QString lower = errorText.trimmed().toLower();
    if (httpStatus >= 200 && httpStatus < 300 && lower.isEmpty()) {
        res.ok = true;
        return res;
    }
    if (lower.contains(QLatin1String("timed out")) || lower.contains(QLatin1String("timeout"))) {
        res.timedOut = true;
        res.diagnostic = quesail::trText(QStringLiteral("AWS IAM Identity Center GetRoleCredentials 请求超时（当前超时阈值 %1 ms），请检查网络或代理设置后重试。"))
            .arg(res.effectiveTimeoutMs);
        return res;
    }
    if (httpStatus == 401 || httpStatus == 403 ||
        lower.contains(QLatin1String("expired")) ||
        lower.contains(QLatin1String("unauthorized"))) {
        res.tokenExpired = true;
        res.diagnostic = QStringLiteral("AWS SSO 访谈令牌已过期或未授权，请重新执行 SSO 登录授权。");
        return res;
    }
    res.diagnostic = errorText.trimmed().isEmpty()
        ? quesail::trText(QStringLiteral("AWS SSO 获取角色凭据失败（HTTP %1）。")).arg(httpStatus)
        : errorText.trimmed();
    return res;
}

} // namespace quesail
