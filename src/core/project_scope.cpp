// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/project_scope.hpp"

#include <QDateTime>
#include <QSet>
#include <QUuid>
#include <algorithm>

namespace quesail {
namespace {

QString normalizedBadgeColorKey(const QString &key) {
    const QString lowered = key.trimmed().toLower();
    const QStringList allowed = availableProjectBadgeColorKeys();
    for (int i = 0; i < int(allowed.size()); ++i) {
        if (allowed.at(i) == lowered)
            return lowered;
    }
    return QStringLiteral("accent");
}

QString groupProjectId(const QVector<ConnectionGroup> &groups, const QString &groupId) {
    if (groupId.isEmpty())
        return {};
    for (int i = 0; i < int(groups.size()); ++i) {
        if (groups.at(i).id == groupId)
            return groups.at(i).projectId;
    }
    return {};
}

QString uniqueConnectionName(const QVector<ConnectionProfile> &all, const QString &baseName) {
    const QString clean = baseName.trimmed().isEmpty() ? QStringLiteral("连接") : baseName.trimmed();
    auto exists = [&all](const QString &candidate) {
        return std::any_of(all.cbegin(), all.cend(), [&](const auto &p) {
            return p.name.compare(candidate, Qt::CaseInsensitive) == 0;
        });
    };
    if (!exists(clean))
        return clean;
    int suffix = 2;
    QString candidate = clean + QStringLiteral(" (") + QString::number(suffix) + QLatin1Char(')');
    while (exists(candidate)) {
        ++suffix;
        candidate = clean + QStringLiteral(" (") + QString::number(suffix) + QLatin1Char(')');
    }
    return candidate;
}

} // namespace

QString connectionScopeKey(ConnectionScope scope) {
    return scope == ConnectionScope::Project ? QStringLiteral("project") : QStringLiteral("global");
}

ConnectionScope connectionScopeFromKey(const QString &key) {
    return key.trimmed().compare(QLatin1String("project"), Qt::CaseInsensitive) == 0
        ? ConnectionScope::Project
        : ConnectionScope::Global;
}

QStringList availableProjectBadgeColorKeys() {
    return QStringList{
        QStringLiteral("accent"),
        QStringLiteral("dev"),
        QStringLiteral("test"),
        QStringLiteral("prod"),
        QStringLiteral("info"),
        QStringLiteral("neutral")
    };
}

QJsonObject connectionProjectJson(const ConnectionProject &project) {
    QJsonObject obj;
    obj.insert(QStringLiteral("id"), project.id);
    obj.insert(QStringLiteral("name"), project.name);
    if (!project.description.isEmpty())
        obj.insert(QStringLiteral("description"), project.description);
    obj.insert(QStringLiteral("badgeColorKey"), normalizedBadgeColorKey(project.badgeColorKey));
    if (!project.linkedRepoPath.isEmpty())
        obj.insert(QStringLiteral("linkedRepoPath"), project.linkedRepoPath);
    obj.insert(QStringLiteral("showGlobalConnections"), project.showGlobalConnections);
    obj.insert(QStringLiteral("defaultReadOnly"), project.defaultReadOnly);
    obj.insert(QStringLiteral("lockScopeTransfer"), project.lockScopeTransfer);
    obj.insert(QStringLiteral("highlightWindowAccent"), project.highlightWindowAccent);
    obj.insert(QStringLiteral("createdMs"), project.createdMs);
    obj.insert(QStringLiteral("lastOpenedMs"), project.lastOpenedMs);
    return obj;
}

ConnectionProject connectionProjectFromJson(const QJsonObject &obj) {
    ConnectionProject p;
    p.id = obj.value(QStringLiteral("id")).toString().trimmed();
    p.name = obj.value(QStringLiteral("name")).toString().trimmed();
    p.description = obj.value(QStringLiteral("description")).toString();
    p.badgeColorKey = normalizedBadgeColorKey(obj.value(QStringLiteral("badgeColorKey")).toString());
    p.linkedRepoPath = obj.value(QStringLiteral("linkedRepoPath")).toString();
    p.showGlobalConnections = obj.value(QStringLiteral("showGlobalConnections")).toBool(true);
    p.defaultReadOnly = obj.value(QStringLiteral("defaultReadOnly")).toBool(false);
    p.lockScopeTransfer = obj.value(QStringLiteral("lockScopeTransfer")).toBool(false);
    p.highlightWindowAccent = obj.value(QStringLiteral("highlightWindowAccent")).toBool(false);
    p.createdMs = obj.value(QStringLiteral("createdMs")).toVariant().toLongLong();
    p.lastOpenedMs = obj.value(QStringLiteral("lastOpenedMs")).toVariant().toLongLong();
    return p;
}

const ConnectionProject *findConnectionProject(const QVector<ConnectionProject> &projects,
                                               const QString &projectId) {
    if (projectId.isEmpty())
        return nullptr;
    for (int i = 0; i < int(projects.size()); ++i) {
        if (projects.at(i).id == projectId)
            return &projects.at(i);
    }
    return nullptr;
}

const ConnectionProject *findConnectionProjectByIdOrName(const QVector<ConnectionProject> &projects,
                                                       const QString &token) {
    const QString trimmed = token.trimmed();
    if (trimmed.isEmpty())
        return nullptr;
    if (const auto *byId = findConnectionProject(projects, trimmed))
        return byId;
    for (int i = 0; i < int(projects.size()); ++i) {
        if (projects.at(i).name.compare(trimmed, Qt::CaseInsensitive) == 0)
            return &projects.at(i);
    }
    return nullptr;
}

ConnectionProject *findConnectionProjectMutable(QVector<ConnectionProject> &projects,
                                                const QString &projectId) {
    if (projectId.isEmpty())
        return nullptr;
    for (int i = 0; i < int(projects.size()); ++i) {
        if (projects.at(i).id == projectId)
            return &projects[i];
    }
    return nullptr;
}

void normalizeProfileScope(ConnectionProfile &profile,
                           const QVector<ConnectionProject> &projects) {
    if (profile.scope == ConnectionScope::Project) {
        if (profile.projectId.isEmpty() || !findConnectionProject(projects, profile.projectId)) {
            profile.scope = ConnectionScope::Global;
            profile.projectId.clear();
        }
    } else {
        profile.projectId.clear();
    }
}

void normalizeWorkspaceProjectScopes(WorkspaceProfiles &workspace) {
    if (!workspace.activeProjectId.isEmpty() &&
        !findConnectionProject(workspace.projects, workspace.activeProjectId)) {
        workspace.activeProjectId.clear();
    }
    for (int i = 0; i < int(workspace.groups.size()); ++i) {
        auto &g = workspace.groups[i];
        if (!g.projectId.isEmpty() && !findConnectionProject(workspace.projects, g.projectId))
            g.projectId.clear();
    }
    for (int i = 0; i < int(workspace.connections.size()); ++i) {
        auto &c = workspace.connections[i];
        normalizeProfileScope(c, workspace.projects);
        if (!c.groupId.isEmpty()) {
            const QString gProj = groupProjectId(workspace.groups, c.groupId);
            if ((c.scope == ConnectionScope::Global && !gProj.isEmpty()) ||
                (c.scope == ConnectionScope::Project && !gProj.isEmpty() && gProj != c.projectId)) {
                c.groupId.clear();
            }
        }
    }
}

bool isConnectionVisibleInProject(const ConnectionProfile &profile,
                                  const QVector<ConnectionProject> &projects,
                                  const QString &activeProjectId,
                                  bool includeGlobalOverride) {
    if (activeProjectId.isEmpty())
        return true;
    const auto *project = findConnectionProject(projects, activeProjectId);
    if (!project)
        return true;
    if (profile.scope == ConnectionScope::Project)
        return profile.projectId == activeProjectId;
    return includeGlobalOverride && project->showGlobalConnections;
}

QVector<ConnectionProfile> visibleConnectionsForProject(
    const QVector<ConnectionProfile> &all,
    const QVector<ConnectionProject> &projects,
    const QString &activeProjectId,
    bool includeGlobalOverride) {
    QVector<ConnectionProfile> out;
    out.reserve(int(all.size()));
    for (int i = 0; i < int(all.size()); ++i) {
        if (isConnectionVisibleInProject(all.at(i), projects, activeProjectId, includeGlobalOverride))
            out.push_back(all.at(i));
    }
    return out;
}

QVector<ConnectionGroup> visibleGroupsForProject(const QVector<ConnectionGroup> &all,
                                                 const QString &activeProjectId) {
    QVector<ConnectionGroup> out;
    out.reserve(int(all.size()));
    for (int i = 0; i < int(all.size()); ++i) {
        const auto &g = all.at(i);
        if (activeProjectId.isEmpty() || g.projectId == activeProjectId)
            out.push_back(g);
    }
    return out;
}

int countConnectionsInProject(const QVector<ConnectionProfile> &all,
                              const QString &projectId) {
    if (projectId.isEmpty())
        return 0;
    int count = 0;
    for (int i = 0; i < int(all.size()); ++i) {
        const auto &p = all.at(i);
        if (p.scope == ConnectionScope::Project && p.projectId == projectId)
            ++count;
    }
    return count;
}

int countGlobalConnections(const QVector<ConnectionProfile> &all) {
    int count = 0;
    for (int i = 0; i < int(all.size()); ++i) {
        if (all.at(i).scope == ConnectionScope::Global)
            ++count;
    }
    return count;
}

QString connectionProjectDisplayName(const ConnectionProfile &profile,
                                     const QVector<ConnectionProject> &projects) {
    if (profile.scope != ConnectionScope::Project || profile.projectId.isEmpty())
        return {};
    const auto *proj = findConnectionProject(projects, profile.projectId);
    return proj ? proj->name : QString{};
}

bool isConnectionEffectivelyReadOnly(const ConnectionProfile &profile,
                                     const QVector<ConnectionProject> &projects,
                                     const QString &activeProjectId) {
    if (profile.readOnly)
        return true;
    if (profile.scope == ConnectionScope::Project && !profile.projectId.isEmpty()) {
        if (const auto *ownerProj = findConnectionProject(projects, profile.projectId);
            ownerProj && ownerProj->defaultReadOnly) {
            return true;
        }
    }
    if (!activeProjectId.isEmpty()) {
        if (const auto *activeProj = findConnectionProject(projects, activeProjectId);
            activeProj && activeProj->defaultReadOnly) {
            return true;
        }
    }
    return false;
}

bool isConnectionScopeTransferLocked(const ConnectionProfile &profile,
                                     const QVector<ConnectionProject> &projects) {
    if (profile.scope != ConnectionScope::Project || profile.projectId.isEmpty())
        return false;
    const auto *ownerProj = findConnectionProject(projects, profile.projectId);
    return ownerProj && ownerProj->lockScopeTransfer;
}

ConnectionProject createConnectionProject(WorkspaceProfiles &workspace,
                                          const QString &name,
                                          const QString &description,
                                          const QString &badgeColorKey,
                                          const QString &linkedRepoPath,
                                          bool showGlobal) {
    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    ConnectionProject project;
    project.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    project.name = name.trimmed().isEmpty() ? QStringLiteral("新项目") : name.trimmed();
    project.description = description.trimmed();
    project.badgeColorKey = normalizedBadgeColorKey(badgeColorKey);
    project.linkedRepoPath = linkedRepoPath.trimmed();
    project.showGlobalConnections = showGlobal;
    project.createdMs = nowMs;
    project.lastOpenedMs = nowMs;
    workspace.projects.push_back(project);
    workspace.hasProjectMetadata = true;
    return project;
}

bool updateConnectionProject(WorkspaceProfiles &workspace,
                             const ConnectionProject &updated) {
    ConnectionProject *target = findConnectionProjectMutable(workspace.projects, updated.id);
    if (!target || updated.name.trimmed().isEmpty())
        return false;
    target->name = updated.name.trimmed();
    target->description = updated.description.trimmed();
    target->badgeColorKey = normalizedBadgeColorKey(updated.badgeColorKey);
    target->linkedRepoPath = updated.linkedRepoPath.trimmed();
    target->showGlobalConnections = updated.showGlobalConnections;
    target->defaultReadOnly = updated.defaultReadOnly;
    target->lockScopeTransfer = updated.lockScopeTransfer;
    target->highlightWindowAccent = updated.highlightWindowAccent;
    target->lastOpenedMs = updated.lastOpenedMs;
    workspace.hasProjectMetadata = true;
    return true;
}

QStringList deleteConnectionProject(WorkspaceProfiles &workspace,
                                    const QString &projectId,
                                    DeleteProjectMode mode,
                                    const QString &targetProjectId) {
    QStringList deletedIds;
    if (!findConnectionProject(workspace.projects, projectId))
        return deletedIds;

    const bool validTarget = mode == DeleteProjectMode::MoveToAnotherProject &&
                             targetProjectId != projectId &&
                             findConnectionProject(workspace.projects, targetProjectId) != nullptr;
    const DeleteProjectMode effectiveMode =
        (mode == DeleteProjectMode::MoveToAnotherProject && !validTarget)
            ? DeleteProjectMode::MoveToGlobal
            : mode;

    QSet<QString> projectGroupIds;
    for (int i = 0; i < int(workspace.groups.size()); ++i) {
        if (workspace.groups.at(i).projectId == projectId)
            projectGroupIds.insert(workspace.groups.at(i).id);
    }

    if (effectiveMode == DeleteProjectMode::DeleteConnections) {
        QVector<ConnectionProfile> kept;
        kept.reserve(int(workspace.connections.size()));
        for (int i = 0; i < int(workspace.connections.size()); ++i) {
            const auto &c = workspace.connections.at(i);
            if (c.scope == ConnectionScope::Project && c.projectId == projectId) {
                deletedIds.push_back(c.id);
            } else {
                kept.push_back(c);
            }
        }
        workspace.connections = std::move(kept);
        workspace.groups.erase(
            std::remove_if(workspace.groups.begin(), workspace.groups.end(),
                           [&](const ConnectionGroup &g) { return g.projectId == projectId; }),
            workspace.groups.end());
    } else if (effectiveMode == DeleteProjectMode::MoveToAnotherProject) {
        for (int i = 0; i < int(workspace.groups.size()); ++i) {
            if (workspace.groups.at(i).projectId == projectId)
                workspace.groups[i].projectId = targetProjectId;
        }
        for (int i = 0; i < int(workspace.connections.size()); ++i) {
            auto &c = workspace.connections[i];
            if (c.scope == ConnectionScope::Project && c.projectId == projectId)
                c.projectId = targetProjectId;
        }
    } else {
        for (int i = 0; i < int(workspace.connections.size()); ++i) {
            auto &c = workspace.connections[i];
            if (c.scope == ConnectionScope::Project && c.projectId == projectId) {
                c.scope = ConnectionScope::Global;
                c.projectId.clear();
                if (projectGroupIds.contains(c.groupId))
                    c.groupId.clear();
            }
        }
        workspace.groups.erase(
            std::remove_if(workspace.groups.begin(), workspace.groups.end(),
                           [&](const ConnectionGroup &g) { return g.projectId == projectId; }),
            workspace.groups.end());
    }

    workspace.projects.erase(
        std::remove_if(workspace.projects.begin(), workspace.projects.end(),
                       [&](const ConnectionProject &p) { return p.id == projectId; }),
        workspace.projects.end());
    if (workspace.activeProjectId == projectId)
        workspace.activeProjectId.clear();
    workspace.hasProjectMetadata = true;
    return deletedIds;
}

bool moveConnectionToScope(WorkspaceProfiles &workspace,
                           const QString &connectionId,
                           ConnectionScope targetScope,
                           const QString &targetProjectId,
                           bool allowLockedOverride) {
    if (targetScope == ConnectionScope::Project &&
        !findConnectionProject(workspace.projects, targetProjectId)) {
        return false;
    }
    for (int i = 0; i < int(workspace.connections.size()); ++i) {
        auto &c = workspace.connections[i];
        if (c.id != connectionId)
            continue;
        const QString desiredProject =
            targetScope == ConnectionScope::Project ? targetProjectId : QString{};
        if (c.scope == targetScope && c.projectId == desiredProject)
            return false;
        if (!allowLockedOverride && isConnectionScopeTransferLocked(c, workspace.projects))
            return false;
        const QString currentGroupProj = groupProjectId(workspace.groups, c.groupId);
        if (!c.groupId.isEmpty() && currentGroupProj != desiredProject)
            c.groupId.clear();
        c.scope = targetScope;
        c.projectId = desiredProject;
        workspace.hasProjectMetadata = true;
        return true;
    }
    return false;
}

std::optional<ConnectionProfile> duplicateConnectionToScope(
    WorkspaceProfiles &workspace,
    const QString &sourceConnectionId,
    ConnectionScope targetScope,
    const QString &targetProjectId,
    const QString &newId) {
    if (targetScope == ConnectionScope::Project &&
        !findConnectionProject(workspace.projects, targetProjectId)) {
        return std::nullopt;
    }
    const ConnectionProfile *source = nullptr;
    for (int i = 0; i < int(workspace.connections.size()); ++i) {
        if (workspace.connections.at(i).id == sourceConnectionId) {
            source = &workspace.connections.at(i);
            break;
        }
    }
    if (!source)
        return std::nullopt;

    ConnectionProfile copy = *source;
    copy.id = newId.trimmed().isEmpty()
        ? QUuid::createUuid().toString(QUuid::Id128)
        : newId.trimmed();
    copy.scope = targetScope;
    copy.projectId = targetScope == ConnectionScope::Project ? targetProjectId : QString{};
    copy.name = uniqueConnectionName(workspace.connections, copy.name);
    const QString srcGroupProj = groupProjectId(workspace.groups, copy.groupId);
    if (!copy.groupId.isEmpty() && srcGroupProj != copy.projectId)
        copy.groupId.clear();
    copy.password.clear();
    copy.ssh.password.clear();
    copy.ssh.passphrase.clear();
    copy.http.password.clear();
    copy.http.proxyPassword.clear();
    copy.proxy.password.clear();
    copy.ssl.damengKeystorePassword.clear();
    copy.secretReference.vaultAuthSecret.clear();
    copy.savePassword = false;
    copy.ssh.savePassword = false;
    copy.ssh.savePassphrase = false;
    copy.http.savePassword = false;
    copy.proxy.savePassword = false;
    copy.ssl.saveDamengKeystorePassword = false;
    copy.secretReference.saveVaultAuthSecret = false;
    if (copy.credentialSource != CredentialSource::Passwordless)
        copy.credentialSource = CredentialSource::Prompt;
    copy.secretsLoaded = false;

    workspace.connections.push_back(copy);
    workspace.hasProjectMetadata = true;
    return copy;
}

} // namespace quesail
