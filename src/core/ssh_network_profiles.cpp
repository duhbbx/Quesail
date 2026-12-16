#include "quesail/ssh_network_profiles.hpp"
#include "quesail/i18n.hpp"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSaveFile>

#include <algorithm>
#include <mutex>
#include <tuple>
#include <vector>

namespace quesail {
namespace {

constexpr qint64 kMaxNetworkProfilesFileBytes = 8 * 1024 * 1024;
constexpr int kMaxLoadedNetworkProfiles = 2000;

QString authModeToKey(SshAuthentication mode) {
    switch (mode) {
    case SshAuthentication::Password: return QStringLiteral("password");
    case SshAuthentication::PublicKey: return QStringLiteral("publicKey");
    case SshAuthentication::PasswordAndKey: return QStringLiteral("passwordAndKey");
    case SshAuthentication::Agent: return QStringLiteral("agent");
    }
    return QStringLiteral("publicKey");
}

SshAuthentication authModeFromJson(const QJsonValue &val) {
    if (val.isString()) {
        const QString key = val.toString().trimmed().toLower();
        if (key == QLatin1String("password"))
            return SshAuthentication::Password;
        if (key == QLatin1String("passwordandkey") || key == QLatin1String("password_and_key"))
            return SshAuthentication::PasswordAndKey;
        if (key == QLatin1String("agent"))
            return SshAuthentication::Agent;
        return SshAuthentication::PublicKey;
    }
    const int idx = val.toInt(static_cast<int>(SshAuthentication::PublicKey));
    if (idx >= static_cast<int>(SshAuthentication::Password) &&
        idx <= static_cast<int>(SshAuthentication::Agent)) {
        return static_cast<SshAuthentication>(idx);
    }
    return SshAuthentication::PublicKey;
}

QString scopeToKey(SshProfileScope scope) {
    switch (scope) {
    case SshProfileScope::Global: return QStringLiteral("global");
    case SshProfileScope::WorkspaceProject: return QStringLiteral("workspaceProject");
    }
    return QStringLiteral("global");
}

SshProfileScope scopeFromJson(const QJsonValue &val) {
    if (val.isString()) {
        const QString key = val.toString().trimmed().toLower();
        if (key == QLatin1String("workspaceproject") ||
            key == QLatin1String("workspace_project") ||
            key == QLatin1String("workspace")) {
            return SshProfileScope::WorkspaceProject;
        }
        return SshProfileScope::Global;
    }
    const int idx = val.toInt(static_cast<int>(SshProfileScope::Global));
    return idx == static_cast<int>(SshProfileScope::WorkspaceProject)
               ? SshProfileScope::WorkspaceProject
               : SshProfileScope::Global;
}

QString stripNullChars(QString value) {
    value.remove(QChar::Null);
    return value;
}

struct AppliedNetMeta {
    QString proxyCommand;
    quint16 fixedLocalPort = 0;
    bool bypassHostKeyVerification = false;
};

QString encodeAppliedNetMeta(const SshNetworkProfile &netProfile) {
    const QJsonObject obj{
        {QStringLiteral("quesailSshNetMeta"), 1},
        {QStringLiteral("proxyCommand"), netProfile.proxyCommand.trimmed()},
        {QStringLiteral("fixedLocalPort"), static_cast<int>(netProfile.fixedLocalPort)},
        {QStringLiteral("bypassHostKeyVerification"), netProfile.bypassHostKeyVerification},
    };
    return QString::fromUtf8(QJsonDocument(obj).toJson(QJsonDocument::Compact));
}

AppliedNetMeta decodeAppliedNetMeta(const ConnectionProfile &profile) {
    AppliedNetMeta meta;
    const QString raw = profile.ssh.hopProfileId.trimmed();
    if (!raw.startsWith(QLatin1Char('{')))
        return meta;
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(raw.toUtf8(), &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject())
        return meta;
    const QJsonObject obj = doc.object();
    if (obj.value(QStringLiteral("quesailSshNetMeta")).toInt(0) != 1)
        return meta;
    meta.proxyCommand = obj.value(QStringLiteral("proxyCommand")).toString().trimmed();
    const int fixed = qBound(0, obj.value(QStringLiteral("fixedLocalPort")).toInt(0), 65535);
    meta.fixedLocalPort = static_cast<quint16>(fixed);
    meta.bypassHostKeyVerification = obj.value(QStringLiteral("bypassHostKeyVerification")).toBool(false);
    return meta;
}

void feedHashField(QCryptographicHash &hash, const QByteArray &label, const QString &value) {
    const QByteArray utf8 = value.toUtf8();
    hash.addData(label);
    hash.addData(QByteArrayLiteral("="));
    hash.addData(QByteArray::number(utf8.size()));
    hash.addData(QByteArrayLiteral(":"));
    hash.addData(utf8);
    hash.addData(QByteArrayLiteral(";"));
}

bool containsAnyToken(const QString &lowerText, const QStringList &tokens) {
    for (const QString &tok : tokens) {
        if (lowerText.contains(tok))
            return true;
    }
    return false;
}

bool isSafeSshHostOrUser(const QString &value) {
    const QString trimmed = value.trimmed();
    if (trimmed.isEmpty() || trimmed.size() > 255)
        return false;
    if (trimmed.startsWith(QLatin1Char('-')))
        return false;
    static const QRegularExpression safeRe(QStringLiteral("^[A-Za-z0-9._:@\\[\\]-]+$"));
    return safeRe.match(trimmed).hasMatch();
}

bool isSafeRemoteSftpPath(const QString &path, QString *reasonOut = nullptr) {
    const QString trimmed = path.trimmed();
    if (trimmed.isEmpty()) {
        if (reasonOut)
            *reasonOut = QStringLiteral("源路径与目标路径不能为空。");
        return false;
    }
    if (trimmed.size() > 1024) {
        if (reasonOut)
            *reasonOut = QStringLiteral("远程路径长度超出 1024 字符安全限制。");
        return false;
    }
    if (trimmed.startsWith(QLatin1Char('-'))) {
        if (reasonOut)
            *reasonOut = QStringLiteral("远程路径不能以连字符 '-' 开头。");
        return false;
    }
    static const QRegularExpression unsafeCharsRe(
        QStringLiteral("[\\x00-\\x1f\\x7f;&|`$()<>'\"\\\\*?\\[\\]{}~\\s]"));
    if (unsafeCharsRe.match(trimmed).hasMatch()) {
        if (reasonOut)
            *reasonOut = QStringLiteral("远程路径包含空白、控制字符或潜在 Shell 元字符。");
        return false;
    }
    const QStringList segments = trimmed.split(QLatin1Char('/'));
    for (const QString &seg : segments) {
        if (seg == QLatin1String("..")) {
            if (reasonOut)
                *reasonOut = QStringLiteral("远程路径不允许包含 '..' 目录穿越片段。");
            return false;
        }
    }
    return true;
}

} // namespace

bool SshNetworkProfile::operator==(const SshNetworkProfile &other) const {
    return std::tie(id,
                    name,
                    sshHost,
                    sshPort,
                    sshUser,
                    authMode,
                    privateKeyPath,
                    jumpHosts,
                    proxyCommand,
                    fixedLocalPort,
                    useCompression,
                    keepAliveIntervalSec,
                    connectTimeoutSec,
                    bypassHostKeyVerification,
                    scope,
                    updatedAtUtcIso) ==
           std::tie(other.id,
                    other.name,
                    other.sshHost,
                    other.sshPort,
                    other.sshUser,
                    other.authMode,
                    other.privateKeyPath,
                    other.jumpHosts,
                    other.proxyCommand,
                    other.fixedLocalPort,
                    other.useCompression,
                    other.keepAliveIntervalSec,
                    other.connectTimeoutSec,
                    other.bypassHostKeyVerification,
                    other.scope,
                    other.updatedAtUtcIso);
}

QJsonObject serializeSshNetworkProfile(const SshNetworkProfile &profile) {
    QJsonObject obj{
        {QStringLiteral("id"), stripNullChars(profile.id.trimmed())},
        {QStringLiteral("name"), stripNullChars(profile.name.trimmed())},
        {QStringLiteral("sshHost"), stripNullChars(profile.sshHost.trimmed())},
        {QStringLiteral("sshPort"), qBound(1, profile.sshPort, 65535)},
        {QStringLiteral("sshUser"), stripNullChars(profile.sshUser.trimmed())},
        {QStringLiteral("authMode"), authModeToKey(profile.authMode)},
        {QStringLiteral("privateKeyPath"), stripNullChars(profile.privateKeyPath.trimmed())},
        {QStringLiteral("jumpHosts"), stripNullChars(profile.jumpHosts.trimmed())},
        {QStringLiteral("proxyCommand"), stripNullChars(profile.proxyCommand.trimmed())},
        {QStringLiteral("fixedLocalPort"), static_cast<int>(profile.fixedLocalPort)},
        {QStringLiteral("useCompression"), profile.useCompression},
        {QStringLiteral("keepAliveIntervalSec"), qBound(0, profile.keepAliveIntervalSec, 3600)},
        {QStringLiteral("connectTimeoutSec"), qBound(1, profile.connectTimeoutSec, 300)},
        {QStringLiteral("bypassHostKeyVerification"), profile.bypassHostKeyVerification},
        {QStringLiteral("scope"), scopeToKey(profile.scope)},
        {QStringLiteral("updatedAtUtcIso"), stripNullChars(profile.updatedAtUtcIso.trimmed())},
    };
    // Defensive scrub ensuring secret fields can never be emitted.
    for (const QString &forbidden : {QStringLiteral("password"),
                                     QStringLiteral("passphrase"),
                                     QStringLiteral("sshPassword"),
                                     QStringLiteral("sshPassphrase"),
                                     QStringLiteral("privateKeyPassphrase"),
                                     QStringLiteral("secret"),
                                     QStringLiteral("token")}) {
        obj.remove(forbidden);
    }
    return obj;
}

SshNetworkProfile parseSshNetworkProfile(const QJsonObject &obj, QString *error) {
    if (error)
        error->clear();

    SshNetworkProfile profile;
    profile.id = stripNullChars(obj.value(QStringLiteral("id")).toString()).trimmed();
    profile.name = stripNullChars(obj.value(QStringLiteral("name")).toString()).trimmed();
    profile.sshHost = stripNullChars(obj.value(QStringLiteral("sshHost")).toString()).trimmed();
    profile.sshPort = qBound(1, obj.value(QStringLiteral("sshPort")).toInt(22), 65535);
    profile.sshUser = stripNullChars(obj.value(QStringLiteral("sshUser")).toString()).trimmed();
    profile.authMode = authModeFromJson(obj.value(QStringLiteral("authMode")));
    profile.privateKeyPath = stripNullChars(obj.value(QStringLiteral("privateKeyPath")).toString()).trimmed();
    profile.jumpHosts = stripNullChars(obj.value(QStringLiteral("jumpHosts")).toString()).trimmed();
    profile.proxyCommand = stripNullChars(obj.value(QStringLiteral("proxyCommand")).toString()).trimmed();
    profile.fixedLocalPort =
        static_cast<quint16>(qBound(0, obj.value(QStringLiteral("fixedLocalPort")).toInt(0), 65535));
    profile.useCompression = obj.value(QStringLiteral("useCompression")).toBool(false);
    profile.keepAliveIntervalSec =
        qBound(0, obj.value(QStringLiteral("keepAliveIntervalSec")).toInt(15), 3600);
    profile.connectTimeoutSec =
        qBound(1, obj.value(QStringLiteral("connectTimeoutSec")).toInt(15), 300);
    profile.bypassHostKeyVerification =
        obj.value(QStringLiteral("bypassHostKeyVerification")).toBool(false);
    profile.scope = scopeFromJson(obj.value(QStringLiteral("scope")));
    profile.updatedAtUtcIso =
        stripNullChars(obj.value(QStringLiteral("updatedAtUtcIso")).toString()).trimmed();
    // Intentionally ignore any password/passphrase/secret/token keys if present in input JSON.
    return profile;
}

bool loadSshNetworkProfiles(const QString &filePath,
                            QVector<SshNetworkProfile> &out,
                            QString *error) {
    out.clear();
    if (error)
        error->clear();

    if (filePath.trimmed().isEmpty()) {
        if (error)
            *error = QStringLiteral("SSH 网络配置文件路径为空。");
        return false;
    }

    const QFileInfo info(filePath);
    if (info.isSymLink()) {
        if (error)
            *error = QStringLiteral("拒绝读取符号链接 SSH 网络配置文件。");
        return false;
    }
    if (!info.exists())
        return true;

    QFile file(filePath);
    if (!file.open(QIODevice::ReadOnly)) {
        if (error)
            *error = file.errorString();
        return false;
    }
    if (file.size() > kMaxNetworkProfilesFileBytes) {
        if (error)
            *error = QStringLiteral("SSH 网络配置文件超过 8 MiB 安全上限。");
        return false;
    }

    const QByteArray bytes = file.readAll();
    QJsonParseError parseErr;
    const QJsonDocument doc = QJsonDocument::fromJson(bytes, &parseErr);
    if (parseErr.error != QJsonParseError::NoError) {
        if (error)
            *error = parseErr.errorString();
        return false;
    }

    QJsonArray array;
    if (doc.isArray()) {
        array = doc.array();
    } else if (doc.isObject()) {
        const QJsonObject root = doc.object();
        if (!root.value(QStringLiteral("profiles")).isArray()) {
            if (error)
                *error = QStringLiteral("SSH 网络配置文件缺少 profiles 数组。");
            return false;
        }
        array = root.value(QStringLiteral("profiles")).toArray();
    } else {
        if (error)
            *error = QStringLiteral("SSH 网络配置文件 JSON 根类型无效。");
        return false;
    }

    const int count = qMin(array.size(), kMaxLoadedNetworkProfiles);
    out.reserve(count);
    for (int i = 0; i < count; ++i) {
        if (!array.at(i).isObject())
            continue;
        QString entryErr;
        out.push_back(parseSshNetworkProfile(array.at(i).toObject(), &entryErr));
    }
    return true;
}

bool saveSshNetworkProfiles(const QString &filePath,
                            const QVector<SshNetworkProfile> &profiles,
                            QString *error) {
    if (error)
        error->clear();

    if (filePath.trimmed().isEmpty()) {
        if (error)
            *error = QStringLiteral("SSH 网络配置文件路径为空。");
        return false;
    }

    const QFileInfo info(filePath);
    if (info.isSymLink()) {
        if (error)
            *error = QStringLiteral("拒绝写入符号链接 SSH 网络配置文件。");
        return false;
    }

    const QString dirPath = info.absolutePath();
    if (!dirPath.isEmpty() && !QDir().mkpath(dirPath)) {
        if (error)
            *error = QStringLiteral("无法创建 SSH 网络配置目录。");
        return false;
    }

    QJsonArray array;
    for (const SshNetworkProfile &profile : profiles)
        array.append(serializeSshNetworkProfile(profile));

    const QJsonObject root{
        {QStringLiteral("version"), 1},
        {QStringLiteral("profiles"), array},
    };
    const QByteArray payload = QJsonDocument(root).toJson(QJsonDocument::Indented);

    QSaveFile saveFile(filePath);
    if (!saveFile.open(QIODevice::WriteOnly) ||
        saveFile.write(payload) != payload.size() ||
        !saveFile.commit()) {
        if (error)
            *error = saveFile.errorString();
        return false;
    }
    return true;
}

ConnectionProfile applySshNetworkProfile(const SshNetworkProfile &netProfile,
                                           ConnectionProfile connection) {
    connection.ssh.enabled = true;
    connection.ssh.host = netProfile.sshHost.trimmed();
    connection.ssh.port = qBound(1, netProfile.sshPort, 65535);
    connection.ssh.user = netProfile.sshUser.trimmed();
    connection.ssh.authentication = netProfile.authMode;
    connection.ssh.keyFile = netProfile.privateKeyPath.trimmed();

    connection.ssh.jumpIds.clear();
    connection.sshJumps.clear();
    const QStringList rawJumps = netProfile.jumpHosts.split(QLatin1Char(','), Qt::SkipEmptyParts);
    for (const QString &item : rawJumps) {
        const QString trimmed = item.trimmed();
        if (!trimmed.isEmpty())
            connection.ssh.jumpIds.append(trimmed);
    }
    const QVector<SshJumpHostHop> parsedHops = parseSshProxyJumpChain(netProfile.jumpHosts);
    for (const SshJumpHostHop &hop : parsedHops) {
        SshConnectionOptions hopOpts;
        hopOpts.enabled = true;
        hopOpts.host = hop.host.trimmed();
        hopOpts.port = qBound(1, hop.port, 65535);
        hopOpts.user = hop.user.trimmed();
        hopOpts.authentication = netProfile.authMode;
        hopOpts.keyFile = netProfile.privateKeyPath.trimmed();
        connection.sshJumps.push_back(std::move(hopOpts));
    }

    SshSessionOptions sessionOpts = connection.ssh.sessionOptions.value_or(SshSessionOptions{});
    sessionOpts.keepAliveSeconds = qBound(0, netProfile.keepAliveIntervalSec, 3600);
    sessionOpts.connectTimeout = qBound(1, netProfile.connectTimeoutSec, 300);
    sessionOpts.compression = netProfile.useCompression;
    connection.ssh.sessionOptions = sessionOpts;

    connection.ssh.hopProfileId = encodeAppliedNetMeta(netProfile);
    return connection;
}

SshTunnelShareKey computeSshTunnelShareKey(const ConnectionProfile &profile) {
    const AppliedNetMeta meta = decodeAppliedNetMeta(profile);
    const SshSessionOptions sessionOpts = effectiveSshSessionOptions(profile);
    const QPair<QString, int> target =
        resolveSshTunnelTargetHostPort(profile.driver, profile.host, profile.port);

    QCryptographicHash digest(QCryptographicHash::Sha256);
    feedHashField(digest, QByteArrayLiteral("sshEnabled"),
                  profile.ssh.enabled ? QStringLiteral("1") : QStringLiteral("0"));
    feedHashField(digest, QByteArrayLiteral("sshHost"), profile.ssh.host.trimmed().toLower());
    feedHashField(digest, QByteArrayLiteral("sshPort"),
                  QString::number(qBound(1, profile.ssh.port, 65535)));
    feedHashField(digest, QByteArrayLiteral("sshUser"), profile.ssh.user.trimmed());
    feedHashField(digest, QByteArrayLiteral("sshAuth"),
                  QString::number(static_cast<int>(profile.ssh.authentication)));
    feedHashField(digest, QByteArrayLiteral("sshKey"), profile.ssh.keyFile.trimmed());
    feedHashField(digest, QByteArrayLiteral("sshHostKey"), profile.ssh.hostKey.trimmed());
    feedHashField(digest, QByteArrayLiteral("sshKnownHosts"), profile.ssh.knownHostsFile.trimmed());
    feedHashField(digest, QByteArrayLiteral("bypassHostKey"),
                  meta.bypassHostKeyVerification ? QStringLiteral("1") : QStringLiteral("0"));
    feedHashField(digest, QByteArrayLiteral("compression"),
                  sessionOpts.compression ? QStringLiteral("1") : QStringLiteral("0"));
    feedHashField(digest, QByteArrayLiteral("proxyCommand"), meta.proxyCommand);

    QStringList normalizedJumpIds;
    for (const QString &jumpId : profile.ssh.jumpIds) {
        const QString trimmed = jumpId.trimmed();
        if (!trimmed.isEmpty())
            normalizedJumpIds.append(trimmed);
    }
    feedHashField(digest, QByteArrayLiteral("jumpIds"), normalizedJumpIds.join(QLatin1Char(',')));
    feedHashField(digest, QByteArrayLiteral("jumpCount"), QString::number(profile.sshJumps.size()));
    for (int i = 0; i < profile.sshJumps.size(); ++i) {
        const SshConnectionOptions &hop = profile.sshJumps.at(i);
        feedHashField(digest, QByteArrayLiteral("hopHost"), hop.host.trimmed().toLower());
        feedHashField(digest, QByteArrayLiteral("hopPort"), QString::number(qBound(1, hop.port, 65535)));
        feedHashField(digest, QByteArrayLiteral("hopUser"), hop.user.trimmed());
        feedHashField(digest, QByteArrayLiteral("hopAuth"),
                      QString::number(static_cast<int>(hop.authentication)));
        feedHashField(digest, QByteArrayLiteral("hopKey"), hop.keyFile.trimmed());
        feedHashField(digest, QByteArrayLiteral("hopHostKey"), hop.hostKey.trimmed());
        feedHashField(digest, QByteArrayLiteral("hopPassword"), hop.password);
        feedHashField(digest, QByteArrayLiteral("hopPassphrase"), hop.passphrase);
    }

    // Never share across distinct credentials.
    feedHashField(digest, QByteArrayLiteral("sshPassword"), profile.ssh.password);
    feedHashField(digest, QByteArrayLiteral("sshPassphrase"), profile.ssh.passphrase);

    // Network proxy configuration on the profile.
    feedHashField(digest, QByteArrayLiteral("netProxyType"),
                  QString::number(static_cast<int>(profile.proxy.type)));
    if (profile.proxy.type != ConnectionProxyType::None) {
        feedHashField(digest, QByteArrayLiteral("netProxyHost"), profile.proxy.host.trimmed().toLower());
        feedHashField(digest, QByteArrayLiteral("netProxyPort"), QString::number(profile.proxy.port));
        feedHashField(digest, QByteArrayLiteral("netProxyUser"), profile.proxy.user);
        feedHashField(digest, QByteArrayLiteral("netProxyPassword"), profile.proxy.password);
    }

    // Target endpoint isolation.
    feedHashField(digest, QByteArrayLiteral("targetHost"), target.first.trimmed().toLower());
    feedHashField(digest, QByteArrayLiteral("targetPort"), QString::number(target.second));

    SshTunnelShareKey key;
    key.canonicalKey = QStringLiteral("ssh-tunnel-v1:") + QString::fromLatin1(digest.result().toHex());
    return key;
}

struct SshSharedTunnelPool::Impl {
    struct Entry {
        QString key;
        std::unique_ptr<SshTunnel> tunnel;
        int localPort = 0;
        quint64 refCount = 0;
        bool invalidated = false;
    };

    explicit Impl(TunnelOpener customOpener)
        : opener(std::move(customOpener)) {
        if (!opener) {
            opener = [](const ConnectionProfile &profile, int localPort) {
                return quesail::openSshTunnel(profile, localPort);
            };
        }
    }

    std::mutex mutex;
    TunnelOpener opener;
    std::vector<std::shared_ptr<Entry>> entries;
    quint64 generation = 0;
    quint64 totalAcquires = 0;
    quint64 reusedHits = 0;
};

struct SshSharedTunnelPool::Lease::State {
    std::weak_ptr<SshSharedTunnelPool::Impl> pool;
    std::shared_ptr<SshSharedTunnelPool::Impl::Entry> entry;
};

SshSharedTunnelPool::Lease::Lease(std::shared_ptr<State> state, int localPort, bool reused)
    : state_(std::move(state)), localPort_(localPort), reused_(reused) {}

SshSharedTunnelPool::Lease::~Lease() {
    if (!state_)
        return;
    const std::shared_ptr<Impl> pool = state_->pool.lock();
    const std::shared_ptr<Impl::Entry> entry = state_->entry;
    if (!pool || !entry)
        return;

    std::unique_ptr<SshTunnel> dispose;
    {
        std::lock_guard<std::mutex> lock(pool->mutex);
        if (entry->refCount > 0)
            --entry->refCount;
        if (entry->refCount == 0) {
            entry->invalidated = true;
            auto it = std::find(pool->entries.begin(), pool->entries.end(), entry);
            if (it != pool->entries.end())
                pool->entries.erase(it);
            dispose = std::move(entry->tunnel);
        }
    }
}

int SshSharedTunnelPool::Lease::localPort() const {
    return localPort_;
}

bool SshSharedTunnelPool::Lease::isReused() const {
    return reused_;
}

bool SshSharedTunnelPool::Lease::active() const {
    if (!state_ || !state_->entry)
        return false;
    const std::shared_ptr<Impl> pool = state_->pool.lock();
    if (!pool)
        return false;
    std::lock_guard<std::mutex> lock(pool->mutex);
    const auto &entry = state_->entry;
    return !entry->invalidated && entry->tunnel && entry->tunnel->active();
}

SshSharedTunnelPool::SshSharedTunnelPool(TunnelOpener opener)
    : impl_(std::make_shared<Impl>(std::move(opener))) {}

SshSharedTunnelPool::~SshSharedTunnelPool() {
    clear();
}

std::shared_ptr<SshSharedTunnelPool::Lease> SshSharedTunnelPool::acquire(
    const ConnectionProfile &profile,
    int requestedLocalPort,
    QString *error) {
    if (error)
        error->clear();

    QString conflictMessage;
    if (hasSshAndHttpTunnelConflict(profile, &conflictMessage)) {
        if (error)
            *error = conflictMessage;
        return nullptr;
    }

    if (requestedLocalPort < 0 || requestedLocalPort > 65535) {
        if (error)
            *error = QStringLiteral("请求的本地转发端口必须在 0 至 65535 之间。");
        return nullptr;
    }

    const AppliedNetMeta meta = decodeAppliedNetMeta(profile);
    const int effectiveRequestedPort =
        requestedLocalPort > 0 ? requestedLocalPort : static_cast<int>(meta.fixedLocalPort);
    const QString key = computeSshTunnelShareKey(profile).canonicalKey;

    quint64 openGeneration = 0;
    {
        std::vector<std::unique_ptr<SshTunnel>> staleDispose;
        std::lock_guard<std::mutex> lock(impl_->mutex);
        openGeneration = impl_->generation;

        for (auto it = impl_->entries.begin(); it != impl_->entries.end();) {
            const std::shared_ptr<Impl::Entry> &entry = *it;
            if (entry->invalidated || !entry->tunnel || !entry->tunnel->active()) {
                entry->invalidated = true;
                staleDispose.push_back(std::move(entry->tunnel));
                it = impl_->entries.erase(it);
                continue;
            }
            if (entry->key == key &&
                (effectiveRequestedPort == 0 || entry->localPort == effectiveRequestedPort)) {
                ++entry->refCount;
                ++impl_->totalAcquires;
                ++impl_->reusedHits;
                auto state = std::make_shared<Lease::State>();
                state->pool = impl_;
                state->entry = entry;
                return std::shared_ptr<Lease>(new Lease(std::move(state), entry->localPort, true));
            }
            ++it;
        }
    }

    std::unique_ptr<SshTunnel> opened;
    try {
        opened = impl_->opener(profile, effectiveRequestedPort);
    } catch (const std::exception &ex) {
        if (error) {
            const QString msg = QString::fromUtf8(ex.what());
            *error = msg.isEmpty() ? QStringLiteral("建立共享 SSH 隧道失败。") : msg;
        }
        return nullptr;
    } catch (...) {
        if (error)
            *error = QStringLiteral("建立共享 SSH 隧道时发生未知错误。");
        return nullptr;
    }

    if (!opened || !opened->active() || opened->port() <= 0) {
        if (error)
            *error = QStringLiteral("SSH 隧道已创建但未处于有效监听状态。");
        return nullptr;
    }

    std::unique_ptr<SshTunnel> redundantDispose;
    std::shared_ptr<Impl::Entry> chosenEntry;
    bool reusedWinner = false;
    {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        if (impl_->generation != openGeneration) {
            redundantDispose = std::move(opened);
            if (error)
                *error = QStringLiteral("共享 SSH 隧道池已重置，请重试连接。");
            return nullptr;
        }

        for (const auto &existing : impl_->entries) {
            if (!existing->invalidated &&
                existing->tunnel &&
                existing->tunnel->active() &&
                existing->key == key &&
                (effectiveRequestedPort == 0 || existing->localPort == effectiveRequestedPort)) {
                chosenEntry = existing;
                ++chosenEntry->refCount;
                ++impl_->totalAcquires;
                ++impl_->reusedHits;
                reusedWinner = true;
                redundantDispose = std::move(opened);
                break;
            }
        }

        if (!chosenEntry) {
            chosenEntry = std::make_shared<Impl::Entry>();
            chosenEntry->key = key;
            chosenEntry->localPort = opened->port();
            chosenEntry->tunnel = std::move(opened);
            chosenEntry->refCount = 1;
            impl_->entries.push_back(chosenEntry);
            ++impl_->totalAcquires;
        }
    }

    auto state = std::make_shared<Lease::State>();
    state->pool = impl_;
    state->entry = chosenEntry;
    return std::shared_ptr<Lease>(
        new Lease(std::move(state), chosenEntry->localPort, reusedWinner));
}

int SshSharedTunnelPool::activeTunnelCount() const {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    int count = 0;
    for (const auto &entry : impl_->entries) {
        if (!entry->invalidated && entry->refCount > 0 && entry->tunnel && entry->tunnel->active())
            ++count;
    }
    return count;
}

quint64 SshSharedTunnelPool::totalAcquireCount() const {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    return impl_->totalAcquires;
}

quint64 SshSharedTunnelPool::reusedHitCount() const {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    return impl_->reusedHits;
}

void SshSharedTunnelPool::clear() {
    std::vector<std::shared_ptr<Impl::Entry>> swapped;
    {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        ++impl_->generation;
        for (const auto &entry : impl_->entries)
            entry->invalidated = true;
        swapped.swap(impl_->entries);
    }
    for (auto &entry : swapped)
        entry->tunnel.reset();
}

SshTunnelFailureDiagnosis diagnoseSshTunnelFailure(const QString &rawError,
                                                   bool shellLoginSucceeded,
                                                   int localPort) {
    SshTunnelFailureDiagnosis diag;
    const QString trimmed = rawError.trimmed();
    const QString lower = trimmed.toLower();

    if (trimmed.isEmpty() && !shellLoginSucceeded)
        return diag;

    if (containsAnyToken(lower, {
            QStringLiteral("allowtcpforwarding"),
            QStringLiteral("administratively prohibited"),
            QStringLiteral("open failed: administratively prohibited"),
            QStringLiteral("forwarding request failed"),
            QStringLiteral("tcpip-forward"),
            QStringLiteral("direct-tcpip"),
            QStringLiteral("portforwarding"),
            QStringLiteral("port forwarding disabled"),
            QStringLiteral("port forwarding is disabled"),
            QStringLiteral("port forwarding not permitted"),
            QStringLiteral("channel open failed"),
        })) {
        diag.kind = SshTunnelFailureKind::TcpForwardingDisabled;
        diag.title = QStringLiteral("服务端已禁用 SSH TCP 端口转发（AllowTcpForwarding=no）");
        diag.rootCause = shellLoginSucceeded
            ? QStringLiteral("SSH 交互式 Shell 登录已成功，但 direct-tcpip 端口转发通道被服务端策略拒绝（常见于 sshd_config 设置 AllowTcpForwarding no 或 PermitOpen 限制）。")
            : QStringLiteral("SSH 服务端拒绝了 TCP 端口转发请求（administratively prohibited），通常由 AllowTcpForwarding no 或 PermitOpen 白名单策略导致。");
        diag.actionSteps = QStringList{
            QStringLiteral("检查服务端 /etc/ssh/sshd_config 及 /etc/ssh/sshd_config.d/*.conf 中的 AllowTcpForwarding 配置。"),
            QStringLiteral("将 AllowTcpForwarding 修改为 yes（或 local），若存在 PermitOpen 限制请补充目标数据库主机与端口。"),
            QStringLiteral("在服务端执行 sshd -t 校验语法后重载 sshd 服务（如 systemctl reload sshd）。"),
        };
        diag.serverCheckCommand = QStringLiteral(
            "sudo sshd -T | grep -iE 'allowtcpforwarding|permitopen' && "
            "grep -rnE 'AllowTcpForwarding|PermitOpen' /etc/ssh/sshd_config /etc/ssh/sshd_config.d/");
        return diag;
    }

    if (containsAnyToken(lower, {
            QStringLiteral("ssh 和 http 隧道不能同时启用"),
            QStringLiteral("ssh and http"),
            QStringLiteral("tunnel mode conflict"),
            QStringLiteral("http tunnel"),
        })) {
        diag.kind = SshTunnelFailureKind::TunnelModeConflict;
        diag.title = QStringLiteral("SSH 隧道与 HTTP 隧道存在互斥冲突");
        diag.rootCause = QStringLiteral("同一数据库连接同时启用了 SSH 隧道与 HTTP 隧道，二者无法叠加转发。");
        diag.actionSteps = QStringList{
            QStringLiteral("在连接配置中仅保留一种隧道模式（关闭 HTTP 隧道或关闭 SSH 隧道）。"),
            QStringLiteral("若需经 HTTP/SOCKS 代理连接跳板机，请在 SSH 网络配置中使用 ProxyCommand。"),
        };
        return diag;
    }

    if (containsAnyToken(lower, {
            QStringLiteral("proxycommand"),
            QStringLiteral("proxy command"),
            QStringLiteral("kex_exchange_identification"),
            QStringLiteral("connection closed by proxy"),
            QStringLiteral("cloudflared"),
            QStringLiteral("nc: command not found"),
            QStringLiteral("stdio forwarding"),
        })) {
        diag.kind = SshTunnelFailureKind::ProxyCommandMissingOrFailed;
        diag.title = QStringLiteral("ProxyCommand 代理命令缺失或握手失败");
        diag.rootCause = QStringLiteral("指定的 ProxyCommand 子进程未能正常启动或提前关闭标准输入输出流，导致 SSH 无法完成连接。");
        diag.actionSteps = QStringList{
            QStringLiteral("确认本机已安装并可在 PATH 中找到对应代理工具（如 nc、socat、cloudflared）。"),
            QStringLiteral("核对 ProxyCommand 中的 %h、%p、%r 占位符及目标主机名是否正确。"),
            QStringLiteral("先在本地终端手动测试 ProxyCommand 连接，排查企业代理或 Zero Trust 登录状态。"),
        };
        diag.serverCheckCommand = QStringLiteral("which nc cloudflared socat ssh");
        return diag;
    }

    if (containsAnyToken(lower, {
            QStringLiteral("address already in use"),
            QStringLiteral("eaddrinuse"),
            QStringLiteral("bind failed"),
            QStringLiteral("cannot assign requested address"),
            QStringLiteral("端口已被占用"),
        })) {
        diag.kind = SshTunnelFailureKind::LocalPortAlreadyInUse;
        diag.title = QStringLiteral("本地转发端口已被占用");
        diag.rootCause = localPort > 0
            ? quesail::trText(QStringLiteral("本地监听端口 %1 已被其他进程或已有隧道占用，无法重复绑定。")).arg(localPort)
            : QStringLiteral("指定的本地固定端口已被其他进程占用，无法绑定转发监听。");
        diag.actionSteps = QStringList{
            QStringLiteral("将 SSH 网络配置中的“固定本地端口”设为 0（自动分配空闲端口）。"),
            QStringLiteral("或排查并释放当前占用该端口的本地进程后重试。"),
        };
        diag.serverCheckCommand = localPort > 0
            ? QStringLiteral("lsof -nP -iTCP:%1 -sTCP:LISTEN || ss -tulnp | grep :%1").arg(localPort)
            : QStringLiteral("ss -tulnp");
        return diag;
    }

    if (containsAnyToken(lower, {
            QStringLiteral("host key"),
            QStringLiteral("known_hosts"),
            QStringLiteral("remote host identification has changed"),
            QStringLiteral("offending"),
            QStringLiteral("fingerprint"),
            QStringLiteral("untrusted"),
            QStringLiteral("主机密钥"),
            QStringLiteral("指纹不匹配"),
        })) {
        diag.kind = SshTunnelFailureKind::HostKeyMismatchOrUntrusted;
        diag.title = QStringLiteral("SSH 主机密钥不匹配或尚未受信任");
        diag.rootCause = QStringLiteral("目标 SSH 服务器的公钥指纹与本地 known_hosts 记录不一致，或尚未加入信任列表。");
        diag.actionSteps = QStringList{
            QStringLiteral("联系运维确认跳板机/数据库主机是否重装或轮换了 SSH 主机密钥（防范中间人攻击）。"),
            QStringLiteral("确认可信后更新本地 known_hosts 记录，或仅在受控内网临时启用“跳过主机密钥校验”。"),
        };
        diag.serverCheckCommand = QStringLiteral("ssh-keygen -lf /etc/ssh/ssh_host_ed25519_key.pub");
        return diag;
    }

    if (!diagnoseAlgorithmNegotiationFailure(trimmed).isEmpty() ||
        containsAnyToken(lower, {
            QStringLiteral("algorithm negotiation"),
            QStringLiteral("no matching key exchange"),
            QStringLiteral("no matching host key"),
            QStringLiteral("no matching cipher"),
            QStringLiteral("no matching mac"),
            QStringLiteral("算法协商失败"),
        })) {
        diag.kind = SshTunnelFailureKind::AlgorithmNegotiationFailed;
        diag.title = QStringLiteral("SSH 密钥交换或加密算法协商失败");
        diag.rootCause = QStringLiteral("客户端与服务端在 KEX、HostKey 或加密算法套件上没有交集（常见于老旧 OpenSSH 仅启用 ssh-rsa）。");
        diag.actionSteps = QStringList{
            QStringLiteral("优先升级服务端 OpenSSH，启用 curve25519-sha256 与 ssh-ed25519 等现代算法。"),
            QStringLiteral("检查服务端 /etc/ssh/sshd_config 中的 KexAlgorithms、HostKeyAlgorithms 与 Ciphers 配置。"),
        };
        diag.serverCheckCommand = QStringLiteral("sshd -T | grep -iE 'kexalgorithms|hostkeyalgorithms|ciphers'");
        return diag;
    }

    if (containsAnyToken(lower, {
            QStringLiteral("permission denied"),
            QStringLiteral("authentication failed"),
            QStringLiteral("auth fail"),
            QStringLiteral("publickey"),
            QStringLiteral("passphrase"),
            QStringLiteral("invalid key"),
            QStringLiteral("认证失败"),
            QStringLiteral("私钥"),
        })) {
        diag.kind = SshTunnelFailureKind::AuthenticationFailed;
        diag.title = QStringLiteral("SSH 身份认证失败");
        diag.rootCause = QStringLiteral("SSH 用户名、私钥文件、私钥口令、SSH Agent 或密码未被服务端接受。");
        diag.actionSteps = QStringList{
            QStringLiteral("核对 SSH 用户名与认证方式（PublicKey / Agent / Password）是否匹配服务端要求。"),
            QStringLiteral("检查私钥文件格式（需 OpenSSH/PEM，非 .ppk）及远端 ~/.ssh/authorized_keys 权限（0600）。"),
        };
        diag.serverCheckCommand = QStringLiteral("ls -ld ~/.ssh && ls -l ~/.ssh/authorized_keys");
        return diag;
    }

    if (shellLoginSucceeded) {
        diag.kind = SshTunnelFailureKind::TcpForwardingDisabled;
        diag.title = QStringLiteral("Shell 可登录但隧道不通（疑似 AllowTcpForwarding 受限）");
        diag.rootCause = QStringLiteral("既然交互式 Shell 已可登录，说明网络连通、主机密钥与身份认证均正常；隧道失败多由服务端 AllowTcpForwarding=no 或 PermitOpen 禁止目标端口转发所致。");
        diag.actionSteps = QStringList{
            QStringLiteral("在服务端检查 /etc/ssh/sshd_config 中的 AllowTcpForwarding 与 PermitOpen 设置。"),
            QStringLiteral("同时确认跳板机能够解析并访问目标数据库主机与端口。"),
        };
        diag.serverCheckCommand = QStringLiteral(
            "sudo sshd -T | grep -iE 'allowtcpforwarding|permitopen' && "
            "grep -rnE 'AllowTcpForwarding|PermitOpen' /etc/ssh/sshd_config /etc/ssh/sshd_config.d/");
        return diag;
    }

    diag.kind = SshTunnelFailureKind::TimeoutOrUnreachable;
    diag.title = QStringLiteral("SSH 主机不可达或连接超时");
    diag.rootCause = trimmed.isEmpty()
        ? QStringLiteral("未能建立到 SSH 跳板机或目标主机的 TCP 连接。")
        : quesail::trText(QStringLiteral("连接失败或超时：%1")).arg(trimmed);
    diag.actionSteps = QStringList{
        QStringLiteral("检查 SSH 主机地址、端口、安全组防火墙与 VPN/专线连通性。"),
        QStringLiteral("若需经过跳板机或企业代理访问，请补充多跳 Jump Hosts 或 ProxyCommand 配置。"),
    };
    return diag;
}

bool hasSshAndHttpTunnelConflict(const ConnectionProfile &profile, QString *explanation) {
    if (profile.ssh.enabled && profile.http.enabled) {
        if (explanation) {
            *explanation = QStringLiteral(
                "检测到当前连接同时启用了 SSH 隧道与 HTTP 隧道，二者存在传输层互斥冲突，请仅启用其中一种隧道模式。");
        }
        return true;
    }
    if (explanation)
        explanation->clear();
    return false;
}

ZmodemDetection detectZmodemSequence(const QByteArray &chunk) {
    ZmodemDetection result;
    if (chunk.isEmpty())
        return result;

    struct PatternSpec {
        ZmodemFrameKind kind;
        QByteArray prefix;
        const char *description;
    };
    static const QByteArray kZrqInitPrefix = QByteArray::fromHex("2a2a18423030"); // **\x18B00
    static const QByteArray kZrInitPrefix = QByteArray::fromHex("2a2a18423031");  // **\x18B01
    static const QByteArray kZfinPrefix = QByteArray::fromHex("2a2a18423038");    // **\x18B08

    const PatternSpec patterns[] = {
        {ZmodemFrameKind::ReceiveInitZrqInit, kZrqInitPrefix, "检测到 ZMODEM 接收请求帧 (ZRQINIT，远端 sz 准备发送文件)"},
        {ZmodemFrameKind::SendInitZrInit, kZrInitPrefix, "检测到 ZMODEM 发送就绪帧 (ZRINIT，远端 rz 准备接收文件)"},
        {ZmodemFrameKind::FinishZfin, kZfinPrefix, "检测到 ZMODEM 传输结束帧 (ZFIN)"},
    };

    int bestOffset = -1;
    for (const PatternSpec &pat : patterns) {
        const int idx = chunk.indexOf(pat.prefix);
        if (idx >= 0 && (bestOffset < 0 || idx < bestOffset)) {
            bestOffset = idx;
            result.kind = pat.kind;
            result.offset = idx;
            result.description = QString::fromUtf8(pat.description);
        }
    }
    return result;
}

CrossServerSftpTransferPlan buildCrossServerSftpTransferPlan(const SshNetworkProfile &source,
                                                             const QString &sourcePath,
                                                             const SshNetworkProfile &target,
                                                             const QString &targetPath,
                                                             bool verifySha256) {
    CrossServerSftpTransferPlan plan;
    const QString srcHost = source.sshHost.trimmed();
    const QString srcUser = source.sshUser.trimmed();
    const QString dstHost = target.sshHost.trimmed();
    const QString dstUser = target.sshUser.trimmed();
    const QString srcPath = sourcePath.trimmed();
    const QString dstPath = targetPath.trimmed();

    if (!isSafeSshHostOrUser(srcHost) || !isSafeSshHostOrUser(srcUser)) {
        plan.error = QStringLiteral("源主机或源 SSH 用户名无效或包含不安全字符。");
        return plan;
    }
    if (!isSafeSshHostOrUser(dstHost) || !isSafeSshHostOrUser(dstUser)) {
        plan.error = QStringLiteral("目标主机或目标 SSH 用户名无效或包含不安全字符。");
        return plan;
    }
    if (source.sshPort < 1 || source.sshPort > 65535 ||
        target.sshPort < 1 || target.sshPort > 65535) {
        plan.error = QStringLiteral("源或目标 SSH 端口必须在 1 至 65535 之间。");
        return plan;
    }

    QString pathReason;
    if (!isSafeRemoteSftpPath(srcPath, &pathReason)) {
        plan.error = quesail::trText(QStringLiteral("源文件路径校验失败：%1")).arg(pathReason);
        return plan;
    }
    if (!isSafeRemoteSftpPath(dstPath, &pathReason)) {
        plan.error = quesail::trText(QStringLiteral("目标文件路径校验失败：%1")).arg(pathReason);
        return plan;
    }

    plan.valid = true;
    plan.preflightChecks = QStringList{
        quesail::trText(QStringLiteral("校验源端 SSH 连通性与认证方式（%1@%2:%3）"))
            .arg(srcUser, srcHost)
            .arg(source.sshPort),
        quesail::trText(QStringLiteral("校验目标端 SSH 连通性与目录写入权限（%1@%2:%3）"))
            .arg(dstUser, dstHost)
            .arg(target.sshPort),
        quesail::trText(QStringLiteral("检查源端文件 %1 是否可读及目标磁盘可用空间"))
            .arg(srcPath),
    };
    if (source.bypassHostKeyVerification || target.bypassHostKeyVerification) {
        plan.preflightChecks.append(
            QStringLiteral("安全提示：传输链路中存在已跳过主机密钥校验的配置，建议仅在受控内网使用。"));
    }

    plan.transferSummary = quesail::trText(
        QStringLiteral("通过 Quesail SFTP 流式桥接从 %1@%2:%3 (%4) 直传至 %5@%6:%7 (%8)（凭据仅内存使用，不落盘）"))
                               .arg(srcUser, srcHost)
                               .arg(source.sshPort)
                               .arg(srcPath, dstUser, dstHost)
                               .arg(target.sshPort)
                               .arg(dstPath);

    if (verifySha256) {
        plan.verifyHashCommand = QStringLiteral("sha256sum -- '%1' && sha256sum -- '%2'")
                                     .arg(srcPath, dstPath);
    }
    return plan;
}

} // namespace quesail
