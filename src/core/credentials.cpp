#include "quesail/credentials.hpp"
#include "quesail/i18n.hpp"
#include "quesail/cloud_auth.hpp"
#include "quesail/secret_store.hpp"
#include "quesail/vault_secret_client.hpp"
#include <QProcess>
#include <QStandardPaths>
#include <QJsonDocument>
#include <QJsonObject>
#include <QFileInfo>
#include <QRegularExpression>
#include <stdexcept>
namespace quesail {
namespace {
[[noreturn]] void fail(const QString& message) { throw std::runtime_error(message.toUtf8().constData()); }
QByteArray docker(const QStringList& arguments) {
    auto executable=QStandardPaths::findExecutable("docker");
    if(executable.isEmpty()) for(const auto& path:{"/usr/local/bin/docker","/opt/homebrew/bin/docker"}) if(QFileInfo::exists(path)){executable=path;break;}
    if(executable.isEmpty()) fail("无法找到本机 Docker，请启动容器运行环境或改用手动密码。");
    QProcess process; process.start(executable,arguments);
    if(!process.waitForFinished(5000)) { process.kill(); process.waitForFinished(1000); fail("本机 Docker 请求超时，请确认容器运行环境已启动。"); }
    if(process.exitCode()!=0 || process.exitStatus()!=QProcess::NormalExit) fail("无法读取本机 Docker 容器，请确认容器存在并且正在运行。");
    return process.readAllStandardOutput();
}
void requireLocalDocker() {
    auto contexts=QJsonDocument::fromJson(docker({"context","inspect"})).array();
    if(contexts.isEmpty() || !contexts[0].toObject()["Endpoints"].toObject()["docker"].toObject()["Host"].toString().startsWith("unix://")) fail("仅支持本机 Unix socket Docker context，不能从远程 Docker 读取密码。");
    // Environment overrides could otherwise route inspect to an unrelated daemon.
    if(!qEnvironmentVariableIsEmpty("DOCKER_HOST") && !qEnvironmentVariable("DOCKER_HOST").startsWith("unix://")) fail("当前 DOCKER_HOST 指向远程端点，不读取凭据。");
}
}
QJsonArray localDockerContainers() {
    requireLocalDocker(); auto ids=QString::fromUtf8(docker({"ps","-q"})).split('\n',Qt::SkipEmptyParts);
    if(ids.isEmpty()) return {};
    QStringList args{"inspect"}; args.append(ids); return QJsonDocument::fromJson(docker(args)).array();
}
bool useSessionCredentialsOnly(ConnectionProfile& p) {
    if(hasRememberedSecrets(p))return false;
    const bool changed=p.savePassword || p.ssh.savePassword || p.ssh.savePassphrase || p.http.savePassword || p.proxy.savePassword || p.ssl.saveDamengKeystorePassword || p.secretReference.saveVaultAuthSecret || p.credentialSource==CredentialSource::SystemStore;
    p.savePassword=p.ssh.savePassword=p.ssh.savePassphrase=p.http.savePassword=p.proxy.savePassword=p.ssl.saveDamengKeystorePassword=p.secretReference.saveVaultAuthSecret=false;
    if(p.credentialSource==CredentialSource::SystemStore)p.credentialSource=CredentialSource::Prompt;
    return changed;
}
bool tryPrepareSilentCredentials(ConnectionProfile& p, const QString& storePath) {
    useSessionCredentialsOnly(p);
    if (p.credentialStorePath.isEmpty() && !storePath.isEmpty())
        p.credentialStorePath = storePath;
    if (hasRememberedSecrets(p) && !p.secretsLoaded) {
        try {
            loadConnectionSecrets(p);
        } catch (...) {
            return false;
        }
    }
    if (p.credentialSource == CredentialSource::LocalDocker)
        return false;
    if (p.ssh.enabled && p.ssh.password.isEmpty() &&
        (p.ssh.authentication == SshAuthentication::Password ||
         p.ssh.authentication == SshAuthentication::PasswordAndKey))
        return false;
    if (p.http.enabled && p.http.authentication && p.http.password.isEmpty())
        return false;
    if (p.proxy.type != ConnectionProxyType::None &&
        !p.proxy.user.trimmed().isEmpty() && p.proxy.password.isEmpty())
        return false;
    if (p.driver == DatabaseKind::Dameng && p.tls && p.ssl.damengKeystorePassword.isEmpty())
        return false;
    if (isRedisFamily(p.driver) && p.redis.mode == RedisMode::Sentinel &&
        p.redis.sentinelAuthentication && p.redis.sentinelPassword.isEmpty())
        return false;
    return isFileDatabase(p.driver) ||
        p.driver == DatabaseKind::Kubernetes ||
        (p.driver == DatabaseKind::Ldap && p.user.trimmed().isEmpty()) ||
        p.credentialSource == CredentialSource::Passwordless ||
        usesExternalDatabaseAuth(p) ||
        !p.password.isEmpty();
}
ConnectionProfile resolveCredentials(const ConnectionProfile& original) {
    auto profile=original;
    const bool legacy=profile.credentialSource==CredentialSource::SystemStore;
    useSessionCredentialsOnly(profile);
    if(legacy && profile.password.isEmpty())fail("系统钥匙串已停用，请重新输入数据库密码");
    if(hasRememberedSecrets(profile) && !profile.secretsLoaded &&
       ((profile.savePassword && profile.password.isEmpty()) || (profile.ssh.savePassword && profile.ssh.password.isEmpty()) || (profile.ssh.savePassphrase && profile.ssh.passphrase.isEmpty()) || (profile.http.savePassword && profile.http.password.isEmpty()) || (profile.proxy.savePassword && profile.proxy.password.isEmpty()) || (profile.ssl.saveDamengKeystorePassword && profile.ssl.damengKeystorePassword.isEmpty()) || (profile.secretReference.saveVaultAuthSecret && profile.secretReference.vaultAuthSecret.isEmpty())))loadConnectionSecrets(profile);
    resolveTransportExternalSecrets(profile);
    if(profile.cloudAuth.provider != CloudAuthProvider::None) {
        CloudAuthSpec spec = profile.cloudAuth;
        if (spec.endpointHost.trimmed().isEmpty())
            spec.endpointHost = profile.transportHost.isEmpty() ? profile.host : profile.transportHost;
        if (spec.endpointPort <= 0)
            spec.endpointPort = profile.transportPort ? profile.transportPort : profile.port;
        if (spec.dbUser.trimmed().isEmpty())
            spec.dbUser = profile.user;
        auto token = resolveCloudAuthToken(spec);
        const bool allowEmptySecret = spec.provider == CloudAuthProvider::KerberosGssapi;
        if (!token.error.isEmpty() || (!allowEmptySecret && token.secretToken.isEmpty()))
            fail(quesail::trText(QStringLiteral("云认证令牌获取失败：%1")).arg(token.error));
        if (!token.secretToken.isEmpty())
            profile.password = token.secretToken;
        if (profile.user.trimmed().isEmpty() && !token.username.trimmed().isEmpty())
            profile.user = token.username.trimmed();
        return profile;
    }
    if(profile.secretReference.kind != SecretManagerKind::None) {
        auto resolved = resolveExternalSecret(profile.secretReference);
        if (!resolved.ok || resolved.value.isEmpty())
            fail(quesail::trText(QStringLiteral("外部密钥库读取失败：%1")).arg(resolved.error));
        profile.password = resolved.value;
        if (!resolved.username.trimmed().isEmpty())
            profile.user = resolved.username.trimmed();
        return profile;
    }
    if(profile.credentialSource==CredentialSource::Passwordless) profile.password.clear();
    if(profile.credentialSource!=CredentialSource::LocalDocker) return profile;
    if(profile.host!="127.0.0.1" && profile.host!="::1" && profile.host!="localhost") fail("Docker 密码来源仅可用于本机数据库连接。");
    if(!QRegularExpression("^[A-Za-z0-9][A-Za-z0-9_.-]*$").match(profile.credentialContainer).hasMatch() || profile.credentialVariable.isEmpty()) fail("本机容器密码来源配置不完整。");
    requireLocalDocker(); auto list=QJsonDocument::fromJson(docker({"inspect",profile.credentialContainer})).array();
    if(list.isEmpty() || !list[0].toObject()["State"].toObject()["Running"].toBool()) fail("对应数据库容器未运行，请先启动容器。");
    for(auto value:list[0].toObject()["Config"].toObject()["Env"].toArray()) {
        auto entry=value.toString(); const auto prefix=profile.credentialVariable+"=";
        if(entry.startsWith(prefix)) { profile.password=entry.mid(prefix.size()); return profile; }
    }
    fail("容器中找不到已配置的密码环境变量，请改用手动密码。");
}

bool verifyMasterPasswordRotation(bool oldPasswordVerified,
                                  const QString& newPassword,
                                  const QString& confirmPassword,
                                  QString* errorOut) {
    if (!oldPasswordVerified) {
        if (errorOut) *errorOut = QStringLiteral("旧主密码验证未通过，无法更改主密码。");
        return false;
    }
    if (newPassword.trimmed().isEmpty()) {
        if (errorOut) *errorOut = QStringLiteral("新主密码不能为空。");
        return false;
    }
    if (newPassword != confirmPassword) {
        if (errorOut) *errorOut = QStringLiteral("两次输入的新主密码不一致。");
        return false;
    }
    return true;
}

QString selectPlatformSecretBackend(const QString& platformName, bool hasLibSecretDbus) {
    const QString os = platformName.trimmed().toLower();
    if (os.contains(QLatin1String("mac")) || os.contains(QLatin1String("darwin")))
        return QStringLiteral("macos-keychain");
    if (os.contains(QLatin1String("win")))
        return QStringLiteral("windows-credential-manager");
    return hasLibSecretDbus ? QStringLiteral("linux-secret-service")
                              : QStringLiteral("encrypted-local-vault");
}

bool resolveSharedServerPassfilePolicy(bool isSharedServer,
                                      bool isServerOwner,
                                      bool allowOwnerPassfile) {
    if (!isSharedServer)
        return true;
    return isServerOwner && allowOwnerPassfile;
}
}
