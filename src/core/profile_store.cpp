#include "quesail/profile_store.hpp"
#include "quesail/credentials.hpp"
#include "quesail/local_store.hpp"
#include "quesail/project_scope.hpp"
#include "quesail/secret_store.hpp"
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QUuid>
#include <algorithm>
#include <memory>
#include <sqlite3.h>
#include <stdexcept>

namespace quesail {
namespace {
constexpr auto retiredDemoId = "harbor-demo";
}

bool isRetiredDemoConnection(const QString& id) {
    // The old release used this fixed ID for its built-in SQLite profile.
    return id == QLatin1String(retiredDemoId);
}

namespace {
bool isOwnedDemoFile(const QFileInfo& file) {
    if (!file.isFile() || file.isSymLink())
        return false;
    // Leave files with active or uncheckpointed SQLite sidecars alone.
    for (const auto* suffix : {"-journal", "-wal", "-shm"}) {
        const QFileInfo sidecar(file.filePath() + QString::fromLatin1(suffix));
        if (sidecar.exists() || sidecar.isSymLink())
            return false;
    }
    sqlite3* handle = nullptr;
    const auto path = file.absoluteFilePath().toUtf8();
    const int opened = sqlite3_open_v2(path.constData(), &handle, SQLITE_OPEN_READONLY, nullptr);
    const std::unique_ptr<sqlite3, decltype(&sqlite3_close)> db(handle, sqlite3_close);
    if (opened != SQLITE_OK)
        return false;
    sqlite3_stmt* statement = nullptr;
    const int prepared = sqlite3_prepare_v2(db.get(),
        "SELECT value FROM main.harbor_meta WHERE key='owner'", -1, &statement, nullptr);
    const std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> query(statement, sqlite3_finalize);
    return prepared == SQLITE_OK && sqlite3_step(query.get()) == SQLITE_ROW &&
        QByteArray(reinterpret_cast<const char*>(sqlite3_column_text(query.get(), 0))) == "harbor-demo-v1";
}

QJsonDocument withoutRetiredProfile(const QByteArray& bytes, const QString& canonicalFile,
                                    bool& referenced) {
    const auto document = QJsonDocument::fromJson(bytes);
    if (!document.isArray() && !document.isObject()) {
        referenced = true;
        return {};
    }
    auto root = document.object();
    const auto connections = document.isArray() ? document.array() : root["connections"].toArray();
    QJsonArray retained;
    for (const auto& entry : connections) {
        const auto profile = entry.toObject();
        if (isRetiredDemoConnection(profile["id"].toString()))
            continue;
        const auto database = profile["database"].toString();
        if (!canonicalFile.isEmpty() && !database.isEmpty() &&
            QFileInfo(database).canonicalFilePath() == canonicalFile)
            referenced = true;
        retained.append(entry);
    }
    if (retained.size() == connections.size())
        return {};
    if (document.isArray())
        return QJsonDocument(retained);
    root["connections"] = retained;
    return QJsonDocument(root);
}

void cleanLegacyProfiles(const QFileInfo& legacy, const QString& canonicalFile, bool& referenced) {
    if (legacy.isSymLink()) {
        referenced = true;
        return;
    }
    if (!legacy.exists())
        return;
    QFile source(legacy.filePath());
    constexpr auto maxBytes = 8 * 1024 * 1024;
    if (!source.open(QIODevice::ReadOnly) || source.size() > maxBytes) {
        referenced = true;
        return;
    }
    const auto updated = withoutRetiredProfile(source.read(maxBytes), canonicalFile, referenced);
    source.close();
    if (updated.isNull())
        return;
    QSaveFile output(legacy.filePath());
    const auto bytes = updated.toJson();
    if (!output.open(QIODevice::WriteOnly) || output.write(bytes) != bytes.size() || !output.commit())
        referenced = true;
}
} // namespace

void removeRetiredDemo(const QString& directory) {
    const QDir workspace(directory);
    const auto path = localStorePath(directory);
    const QFileInfo file(workspace.filePath("harbor-demo.db"));
    const auto canonicalFile = file.canonicalFilePath();
    const auto legacy = workspace.filePath("connections.json");
    if (!QFileInfo::exists(path) && !QFileInfo::exists(legacy) && canonicalFile.isEmpty())
        return;

    localDocument(path, "connections", legacy);
    LocalStore db(path);
    bool referenced = false;
    db.transaction([&] {
        const auto bytes = db.document("connections");
        if (!bytes)
            return;
        const auto updated = withoutRetiredProfile(*bytes, canonicalFile, referenced);
        if (updated.isNull())
            return;
        db.putDocument("connections", updated.toJson(QJsonDocument::Compact));
        db.removeSecret(QLatin1String(retiredDemoId));
    });
    cleanLegacyProfiles(QFileInfo(legacy), canonicalFile, referenced);
    if (!referenced && isOwnedDemoFile(file))
        QFile::remove(file.absoluteFilePath());
}

ConnectionProfile connectionProfileFromJson(const QJsonObject& o) {
    ConnectionProfile p;
    p.groupId = o["groupId"].toString();
    p.scope = connectionScopeFromKey(o["scope"].toString());
    p.projectId = p.scope == ConnectionScope::Project ? o["projectId"].toString().trimmed() : QString{};
    p.id = o["id"].toString();
    p.name = o["name"].toString();
    p.driver = databaseKindFromKey(o["driver"].toString());
    p.version = versionFromKey(o["targetVersion"].toString());
    if (!versionBelongsTo(p.version, p.driver))
        p.version = DatabaseVersion::Auto;
    p.detectedVersion =
        versionFromKey(o["detectedVersion"].toString("unknown"));
    p.serverVersion = o["serverVersion"].toString();
    p.credentialSource =
        o["credentialSource"].toString() == "localEncrypted"
            ? CredentialSource::LocalEncrypted
        : o["credentialSource"].toString() == "system"
            ? CredentialSource::SystemStore
        : o["credentialSource"].toString() == "localDocker"
            ? CredentialSource::LocalDocker
        : o["credentialSource"].toString() == "passwordless"
            ? CredentialSource::Passwordless
            : CredentialSource::Prompt;
    p.credentialContainer = o["credentialContainer"].toString();
    p.credentialVariable = o["credentialVariable"].toString();
    p.host = o["host"].toString();
    p.database = o["database"].toString();
    p.user = o["user"].toString();
    p.port = o["port"].toInt();
    p.environment = connectionEnvironmentFromKey(o["environment"].toString());
    p.readOnly = o["readOnly"].toBool(p.driver==DatabaseKind::Access);
    p.tls = o["tls"].toBool(true);
    readConnectionOptions(p, o["options"].toObject());
    return p;
}

QJsonObject connectionProfileJson(const ConnectionProfile& p) {
    QJsonObject obj{
        {"groupId", p.groupId},
        {"scope", connectionScopeKey(p.scope)},
        {"id", p.id},
        {"name", p.name},
        {"driver", databaseKindKey(p.driver)},
        {"targetVersion", versionKey(p.version)},
        {"detectedVersion", versionKey(p.detectedVersion)},
        {"serverVersion", p.serverVersion},
        {"credentialSource",
         p.credentialSource == CredentialSource::LocalEncrypted
             ? "localEncrypted"
         : p.credentialSource == CredentialSource::SystemStore ? "system"
         : p.credentialSource == CredentialSource::LocalDocker
             ? "localDocker"
         : p.credentialSource == CredentialSource::Passwordless
             ? "passwordless"
             : "prompt"},
        {"credentialContainer", p.credentialContainer},
        {"credentialVariable", p.credentialVariable},
        {"host", p.host},
        {"database", p.database},
        {"user", p.user},
        {"port", p.port},
        {"environment", connectionEnvironmentKey(p.environment)},
        {"readOnly", p.readOnly},
        {"tls", p.tls},
        {"options", connectionOptionsJson(p)}};
    if (p.scope == ConnectionScope::Project && !p.projectId.isEmpty())
        obj.insert(QStringLiteral("projectId"), p.projectId);
    return obj;
}

QVector<ConnectionProfile> ProfileStore::load() const {
    return loadWorkspace().connections;
}
WorkspaceProfiles ProfileStore::loadWorkspace() const {
    QByteArray bytes;
    const bool sqlite = path_.endsWith(".sqlite");
    if (sqlite) {
        auto value =
            localDocument(path_, "connections",
                          QFileInfo(path_).dir().filePath("connections.json"));
        if (!value)
            return {};
        bytes = *value;
    } else {
        QFile file(path_);
        if (!file.exists())
            return {};
        if (!file.open(QIODevice::ReadOnly) || file.size() > 8 * 1024 * 1024)
            throw std::runtime_error("无法读取连接配置");
        bytes = file.readAll();
    }
    QJsonParseError error;
    auto doc = QJsonDocument::fromJson(bytes, &error);
    if (error.error != QJsonParseError::NoError ||
        (!doc.isArray() && !doc.isObject()))
        throw std::runtime_error("连接配置损坏，请备份后检查 JSON 文件");
    WorkspaceProfiles workspace;
    const auto array =
        doc.isArray() ? doc.array() : doc.object()["connections"].toArray();
    for (auto entry : doc.object()["groups"].toArray()) {
        auto o = entry.toObject();
        auto id = o["id"].toString(), name = o["name"].toString();
        if (!id.isEmpty() && !name.isEmpty())
            workspace.groups.push_back({id, name, o["projectId"].toString().trimmed()});
    }
    if (sqlite) {
        const auto reg = loadProjects();
        workspace.projects = reg.projects;
        workspace.activeProjectId = reg.activeProjectId;
    } else if (doc.isObject()) {
        for (const auto &entry : doc.object()["projects"].toArray()) {
            const auto proj = connectionProjectFromJson(entry.toObject());
            if (!proj.id.isEmpty() && !proj.name.isEmpty())
                workspace.projects.push_back(proj);
        }
        workspace.activeProjectId = doc.object()["activeProjectId"].toString().trimmed();
    }
    workspace.hasProjectMetadata = true;
    for (auto entry : array) {
        auto o = entry.toObject();
        auto p = connectionProfileFromJson(o);
        p.credentialStorePath = sqlite ? path_ : QString{};
        if (!p.id.isEmpty() && !p.name.isEmpty() && !isRetiredDemoConnection(p.id) &&
            (p.driver != DatabaseKind::SQLite || !p.database.isEmpty()))
            workspace.connections.push_back(p);
    }
    normalizeWorkspaceProjectScopes(workspace);
    return workspace;
}
void ProfileStore::save(const QVector<ConnectionProfile> &profiles) const {
    auto workspace = loadWorkspace();
    workspace.connections = profiles;
    saveWorkspace(workspace);
}
ProfileStore::ProjectRegistry ProfileStore::loadProjects() const {
    ProjectRegistry reg;
    QByteArray bytes;
    if (path_.endsWith(QLatin1String(".sqlite"))) {
        if (!QFileInfo::exists(path_))
            return reg;
        LocalStore db(path_);
        const auto doc = db.document(QStringLiteral("connection_projects"));
        if (!doc)
            return reg;
        bytes = *doc;
    } else {
        QFile file(path_);
        if (!file.exists() || !file.open(QIODevice::ReadOnly) || file.size() > 8 * 1024 * 1024)
            return reg;
        bytes = file.readAll();
    }
    const auto obj = QJsonDocument::fromJson(bytes).object();
    for (const auto &entry : obj.value(QStringLiteral("projects")).toArray()) {
        const auto proj = connectionProjectFromJson(entry.toObject());
        if (!proj.id.isEmpty() && !proj.name.isEmpty())
            reg.projects.push_back(proj);
    }
    reg.activeProjectId = obj.value(QStringLiteral("activeProjectId")).toString().trimmed();
    if (!reg.activeProjectId.isEmpty() && !findConnectionProject(reg.projects, reg.activeProjectId))
        reg.activeProjectId.clear();
    return reg;
}
void ProfileStore::saveProjects(const ProjectRegistry &registry) const {
    if (!QDir().mkpath(QFileInfo(path_).absolutePath()))
        throw std::runtime_error("无法创建配置目录");
    QJsonArray projectsArr;
    for (const auto &p : registry.projects) {
        if (!p.id.isEmpty() && !p.name.isEmpty())
            projectsArr.append(connectionProjectJson(p));
    }
    const QJsonObject payload{
        {QStringLiteral("version"), 1},
        {QStringLiteral("projects"), projectsArr},
        {QStringLiteral("activeProjectId"), registry.activeProjectId}
    };
    if (path_.endsWith(QLatin1String(".sqlite"))) {
        LocalStore db(path_);
        db.putDocument(QStringLiteral("connection_projects"), QJsonDocument(payload).toJson(QJsonDocument::Compact));
        return;
    }
    auto workspace = loadWorkspace();
    workspace.projects = registry.projects;
    workspace.activeProjectId = registry.activeProjectId;
    workspace.hasProjectMetadata = true;
    saveWorkspace(workspace);
}
bool ProfileStore::copyProfileSecrets(const QString &sourceProfileId,
                                      const QString &targetProfileId) const {
    if (sourceProfileId.isEmpty() || targetProfileId.isEmpty() ||
        sourceProfileId == targetProfileId || !path_.endsWith(QLatin1String(".sqlite"))) {
        return false;
    }
    std::optional<ConnectionProfile> src, dst;
    {
        LocalStore readDb(path_);
        const auto raw = readDb.document("connections");
        if (!raw)
            return false;
        const auto doc = QJsonDocument::fromJson(*raw);
        if (!doc.isObject() && !doc.isArray())
            return false;
        const QJsonArray arr = doc.isArray() ? doc.array() : doc.object()["connections"].toArray();
        for (const auto &entry : arr) {
            const auto o = entry.toObject();
            const QString id = o["id"].toString();
            if (id == sourceProfileId)
                src = connectionProfileFromJson(o);
            else if (id == targetProfileId)
                dst = connectionProfileFromJson(o);
        }
    }
    if (!src || !dst)
        return false;
    src->credentialStorePath = path_;
    dst->credentialStorePath = path_;
    loadConnectionSecrets(*src);
    if (!src->secretsLoaded && !hasRememberedSecrets(*src))
        return false;
    dst->password = src->password;
    dst->ssh.password = src->ssh.password;
    dst->ssh.passphrase = src->ssh.passphrase;
    dst->http.password = src->http.password;
    dst->http.proxyPassword = src->http.proxyPassword;
    dst->proxy.password = src->proxy.password;
    dst->ssl.damengKeystorePassword = src->ssl.damengKeystorePassword;
    dst->secretReference.vaultAuthSecret = src->secretReference.vaultAuthSecret;
    dst->savePassword = src->savePassword;
    dst->ssh.savePassword = src->ssh.savePassword;
    dst->ssh.savePassphrase = src->ssh.savePassphrase;
    dst->http.savePassword = src->http.savePassword;
    dst->proxy.savePassword = src->proxy.savePassword;
    dst->ssl.saveDamengKeystorePassword = src->ssl.saveDamengKeystorePassword;
    dst->secretReference.saveVaultAuthSecret = src->secretReference.saveVaultAuthSecret;
    dst->credentialSource = src->credentialSource;
    dst->secretsLoaded = true;
    useSessionCredentialsOnly(*dst);
    LocalStore db(path_);
    db.transaction([&] {
        saveConnectionSecrets(*dst, &db);
        const auto raw = db.document("connections");
        if (!raw)
            return;
        const auto doc = QJsonDocument::fromJson(*raw);
        if (!doc.isObject())
            return;
        QJsonObject root = doc.object();
        QJsonArray arr = root["connections"].toArray();
        for (int i = 0; i < arr.size(); ++i) {
            if (arr.at(i).toObject()["id"].toString() == targetProfileId) {
                arr[i] = connectionProfileJson(*dst);
                root["connections"] = arr;
                db.putDocument("connections", QJsonDocument(root).toJson());
                break;
            }
        }
    });
    return true;
}
void ProfileStore::saveWorkspace(const WorkspaceProfiles &workspace) const {
    ProjectRegistry preservedProjects;
    if (!workspace.hasProjectMetadata)
        preservedProjects = loadProjects();
    const auto &effectiveProjects = workspace.hasProjectMetadata ? workspace.projects : preservedProjects.projects;
    const auto &effectiveActiveProject = workspace.hasProjectMetadata ? workspace.activeProjectId : preservedProjects.activeProjectId;

    QJsonArray array;
    for (auto p : workspace.connections) {
        useSessionCredentialsOnly(p);
        array.append(connectionProfileJson(p));
    }
    if (!QDir().mkpath(QFileInfo(path_).absolutePath()))
        throw std::runtime_error("无法创建配置目录");

    QJsonArray groups;
    for (const auto &group : workspace.groups) {
        QJsonObject gobj{{"id", group.id}, {"name", group.name}};
        if (!group.projectId.isEmpty())
            gobj.insert(QStringLiteral("projectId"), group.projectId);
        groups.append(gobj);
    }
    QJsonObject root{{"version", 3}, {"connections", array}, {"groups", groups}};
    QJsonArray projectsArr;
    for (const auto &proj : effectiveProjects) {
        if (!proj.id.isEmpty() && !proj.name.isEmpty())
            projectsArr.append(connectionProjectJson(proj));
    }
    if (!path_.endsWith(".sqlite")) {
        root.insert(QStringLiteral("projects"), projectsArr);
        if (!effectiveActiveProject.isEmpty())
            root.insert(QStringLiteral("activeProjectId"), effectiveActiveProject);
    }
    auto bytes = QJsonDocument(root).toJson();
    if (path_.endsWith(".sqlite")) {
        LocalStore db(path_);
        db.transaction([&] {
            db.putDocument("connections", bytes);
            if (workspace.hasProjectMetadata) {
                const QJsonObject projPayload{
                    {QStringLiteral("version"), 1},
                    {QStringLiteral("projects"), projectsArr},
                    {QStringLiteral("activeProjectId"), effectiveActiveProject}
                };
                db.putDocument(QStringLiteral("connection_projects"),
                               QJsonDocument(projPayload).toJson(QJsonDocument::Compact));
            }
            QStringList ids;
            for (auto p : workspace.connections) {
                p.credentialStorePath = path_;
                useSessionCredentialsOnly(p);
                saveConnectionSecrets(p, &db);
                ids << p.id;
            }
            db.retainSecrets(ids);
        });
        return;
    }
    QSaveFile file(path_);
    if (!file.open(QIODevice::WriteOnly))
        throw std::runtime_error("无法保存连接配置");
    file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    if (file.write(bytes) != bytes.size() || !file.commit())
        throw std::runtime_error("连接配置保存失败");
}

bool ProfileStore::saveProfileCredentials(const ConnectionProfile &profile) const {
    if (profile.id.isEmpty() || !path_.endsWith(QLatin1String(".sqlite")))
        return false;
    LocalStore db(path_);
    bool updated = false;
    db.transaction([&] {
        const auto raw = db.document("connections");
        if (!raw)
            return;
        QJsonParseError err;
        const auto doc = QJsonDocument::fromJson(*raw, &err);
        if (err.error != QJsonParseError::NoError || (!doc.isArray() && !doc.isObject()))
            throw std::runtime_error("连接配置损坏，请备份后检查 JSON 文件");
        QJsonObject root = doc.isObject() ? doc.object() : QJsonObject{{"version", 3}, {"groups", QJsonArray{}}};
        QJsonArray connections = doc.isArray() ? doc.array() : root["connections"].toArray();
        for (int i = 0; i < connections.size(); ++i) {
            const auto entryObj = connections.at(i).toObject();
            if (entryObj["id"].toString() != profile.id)
                continue;
            ConnectionProfile diskProfile = connectionProfileFromJson(entryObj);
            diskProfile.credentialStorePath = path_;
            diskProfile.credentialSource = profile.credentialSource;
            diskProfile.savePassword = profile.savePassword;
            diskProfile.ssh.savePassword = profile.ssh.savePassword;
            diskProfile.ssh.savePassphrase = profile.ssh.savePassphrase;
            diskProfile.http.savePassword = profile.http.savePassword;
            diskProfile.proxy.savePassword = profile.proxy.savePassword;
            diskProfile.ssl.saveDamengKeystorePassword = profile.ssl.saveDamengKeystorePassword;
            diskProfile.password = profile.password;
            diskProfile.ssh.password = profile.ssh.password;
            diskProfile.ssh.passphrase = profile.ssh.passphrase;
            diskProfile.http.password = profile.http.password;
            diskProfile.http.proxyPassword = profile.http.proxyPassword;
            diskProfile.proxy.password = profile.proxy.password;
            diskProfile.ssl.damengKeystorePassword = profile.ssl.damengKeystorePassword;
            diskProfile.secretsLoaded = profile.secretsLoaded;
            useSessionCredentialsOnly(diskProfile);
            saveConnectionSecrets(diskProfile, &db);
            connections[i] = connectionProfileJson(diskProfile);
            root["version"] = 3;
            root["connections"] = connections;
            db.putDocument("connections", QJsonDocument(root).toJson());
            updated = true;
            return;
        }
    });
    return updated;
}

bool ProfileStore::updateProfileMetadata(const QString &profileId,
                                         const std::function<bool(ConnectionProfile &)> &mutate) const {
    if (profileId.isEmpty() || !mutate)
        return false;
    if (!path_.endsWith(QLatin1String(".sqlite"))) {
        auto workspace = loadWorkspace();
        for (auto &entry : workspace.connections) {
            if (entry.id != profileId)
                continue;
            if (!mutate(entry))
                return false;
            saveWorkspace(workspace);
            return true;
        }
        return false;
    }
    LocalStore db(path_);
    bool updated = false;
    db.transaction([&] {
        const auto raw = db.document("connections");
        if (!raw)
            return;
        QJsonParseError err;
        const auto doc = QJsonDocument::fromJson(*raw, &err);
        if (err.error != QJsonParseError::NoError || (!doc.isArray() && !doc.isObject()))
            throw std::runtime_error("连接配置损坏，请备份后检查 JSON 文件");
        QJsonObject root = doc.isObject() ? doc.object() : QJsonObject{{"version", 3}, {"groups", QJsonArray{}}};
        QJsonArray connections = doc.isArray() ? doc.array() : root["connections"].toArray();
        for (int i = 0; i < connections.size(); ++i) {
            const auto entryObj = connections.at(i).toObject();
            if (entryObj["id"].toString() != profileId)
                continue;
            ConnectionProfile diskProfile = connectionProfileFromJson(entryObj);
            diskProfile.credentialStorePath = path_;
            if (!mutate(diskProfile))
                return;
            connections[i] = connectionProfileJson(diskProfile);
            root["version"] = 3;
            root["connections"] = connections;
            db.putDocument("connections", QJsonDocument(root).toJson());
            updated = true;
            return;
        }
    });
    return updated;
}

QString ensureConnectionGroup(WorkspaceProfiles &workspace, const QString &groupName) {
    const QString cleaned = groupName.trimmed();
    if (cleaned.isEmpty())
        return {};
    for (const auto &g : workspace.groups) {
        if (g.name.trimmed().compare(cleaned, Qt::CaseInsensitive) == 0)
            return g.id;
    }
    ConnectionGroup created;
    created.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    created.name = cleaned;
    workspace.groups.push_back(created);
    return created.id;
}

bool moveConnectionToGroup(WorkspaceProfiles &workspace, const QString &connectionId, const QString &targetGroupId) {
    if (!targetGroupId.trimmed().isEmpty()) {
        const bool groupExists = std::any_of(workspace.groups.cbegin(), workspace.groups.cend(), [&](const auto &g) {
            return g.id == targetGroupId;
        });
        if (!groupExists)
            return false;
    }
    for (auto &conn : workspace.connections) {
        if (conn.id == connectionId) {
            conn.groupId = targetGroupId.trimmed();
            return true;
        }
    }
    return false;
}

bool renameConnectionGroup(WorkspaceProfiles &workspace, const QString &groupId, const QString &newName) {
    const QString cleaned = newName.trimmed();
    if (groupId.trimmed().isEmpty() || cleaned.isEmpty())
        return false;
    for (auto &g : workspace.groups) {
        if (g.id == groupId) {
            g.name = cleaned;
            return true;
        }
    }
    return false;
}

bool removeConnectionGroup(WorkspaceProfiles &workspace, const QString &groupId) {
    const int before = workspace.groups.size();
    workspace.groups.erase(
        std::remove_if(workspace.groups.begin(), workspace.groups.end(),
                       [&](const ConnectionGroup &g) { return g.id == groupId; }),
        workspace.groups.end());
    if (workspace.groups.size() == before)
        return false;
    for (auto &conn : workspace.connections) {
        if (conn.groupId == groupId)
            conn.groupId.clear();
    }
    return true;
}

QJsonArray serializeConnectionAccountPresets(const QVector<ConnectionAccountPreset> &presets) {
    QJsonArray arr;
    for (const auto &p : presets) {
        if (arr.size() >= 32)
            break;
        const QString user = p.username.trimmed();
        if (user.isEmpty() && !p.passwordless)
            continue;
        QJsonObject obj;
        obj.insert(QStringLiteral("label"), p.label.trimmed());
        obj.insert(QStringLiteral("username"), user);
        obj.insert(QStringLiteral("role"), p.role.trimmed());
        obj.insert(QStringLiteral("passwordless"), p.passwordless);
        arr.append(obj);
    }
    return arr;
}

QVector<ConnectionAccountPreset> parseConnectionAccountPresets(const QJsonArray &array,
                                                               QString *warning) {
    QVector<ConnectionAccountPreset> out;
    bool strippedSecret = false;
    for (const QJsonValue &val : array) {
        if (out.size() >= 32)
            break;
        if (!val.isObject())
            continue;
        const QJsonObject obj = val.toObject();
        for (auto it = obj.constBegin(); it != obj.constEnd(); ++it) {
            const QString k = it.key().toLower();
            if (k == QLatin1String("passwordless"))
                continue;
            if (k.contains(QLatin1String("password")) || k.contains(QLatin1String("passwd")) ||
                k.contains(QLatin1String("secret")) || k.contains(QLatin1String("token"))) {
                strippedSecret = true;
            }
        }
        ConnectionAccountPreset p;
        p.label = obj.value(QStringLiteral("label")).toString().trimmed();
        p.username = obj.value(QStringLiteral("username")).toString().trimmed();
        p.role = obj.value(QStringLiteral("role")).toString().trimmed();
        p.passwordless = obj.value(QStringLiteral("passwordless")).toBool(false);
        if (p.username.isEmpty() && !p.passwordless)
            continue;
        out.append(std::move(p));
    }
    if (warning && strippedSecret) {
        *warning = QStringLiteral("账号预设中的嵌入密码或密钥字段已被自动剥离，仅保留无密账号元数据。");
    }
    return out;
}

QVector<ConnectionProfile> sortSavedConnectionsByName(QVector<ConnectionProfile> profiles,
                                                      bool ascending,
                                                      bool groupByFolder) {
    std::stable_sort(profiles.begin(), profiles.end(),
                     [ascending, groupByFolder](const ConnectionProfile &a, const ConnectionProfile &b) {
                         if (groupByFolder) {
                             const int gc = QString::compare(a.groupId, b.groupId, Qt::CaseInsensitive);
                             if (gc != 0)
                                 return gc < 0;
                         }
                         const int nc = QString::compare(a.name, b.name, Qt::CaseInsensitive);
                         if (nc != 0)
                             return ascending ? (nc < 0) : (nc > 0);
                         return ascending ? (a.name < b.name) : (a.name > b.name);
                     });
    return profiles;
}
} // namespace quesail
