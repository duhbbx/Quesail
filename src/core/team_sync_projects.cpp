// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/team_sync.hpp"

#include "quesail/project_scope.hpp"

#include <QJsonObject>

namespace quesail {

QVector<TeamConnectionSpec> buildTeamConnectionSpecsWithProjects(
    const QVector<ConnectionProfile> &profiles,
    const QVector<ConnectionProject> &projects,
    const QString &filterProjectId,
    bool globalOnly) {
    QVector<TeamConnectionSpec> out;
    out.reserve(int(profiles.size()));
    for (int i = 0; i < int(profiles.size()); ++i) {
        const auto &profile = profiles.at(i);
        if (globalOnly) {
            if (profile.scope != ConnectionScope::Global)
                continue;
        } else if (!filterProjectId.isEmpty()) {
            if (!isConnectionVisibleInProject(profile, projects, filterProjectId, true))
                continue;
        }
        TeamConnectionSpec spec = toTeamConnectionSpec(profile);
        spec.scope = profile.scope;
        spec.projectName = connectionProjectDisplayName(profile, projects);
        out.push_back(std::move(spec));
    }
    return out;
}

void serializeTeamConnectionScopeFields(const TeamConnectionSpec &spec, QJsonObject &obj) {
    obj.insert(QStringLiteral("scope"), connectionScopeKey(spec.scope));
    if (!spec.projectName.trimmed().isEmpty())
        obj.insert(QStringLiteral("projectName"), spec.projectName.trimmed());
}

void deserializeTeamConnectionScopeFields(const QJsonObject &obj, TeamConnectionSpec &spec) {
    if (obj.contains(QStringLiteral("scope")))
        spec.scope = connectionScopeFromKey(obj.value(QStringLiteral("scope")).toString());
    else
        spec.scope = ConnectionScope::Global;
    spec.projectName = obj.value(QStringLiteral("projectName")).toString().trimmed();
    if (spec.scope != ConnectionScope::Project && !spec.projectName.isEmpty())
        spec.scope = ConnectionScope::Project;
}

TeamProjectImportResult applyTeamSyncImportWithProjectTarget(
    const QVector<ConnectionProfile> &existingProfiles,
    const QVector<ConnectionProject> &existingProjects,
    const TeamWorkspaceBundle &mergedBundle,
    const QString &targetMode,
    const QString &targetProjectId) {
    TeamProjectImportResult result;
    result.profiles = existingProfiles;
    result.projects = existingProjects;

    const QString mode = targetMode.trimmed().toLower();
    auto findOrCreateProject = [&](const QString &name) -> QString {
        const QString clean = name.trimmed();
        if (clean.isEmpty())
            return {};
        if (const auto *existing = findConnectionProjectByIdOrName(result.projects, clean))
            return existing->id;
        WorkspaceProfiles tmp;
        tmp.projects = result.projects;
        const auto created = createConnectionProject(tmp, clean);
        result.projects = std::move(tmp.projects);
        ++result.createdProjects;
        return created.id;
    };

    for (int i = 0; i < int(mergedBundle.connections.size()); ++i) {
        const auto &spec = mergedBundle.connections.at(i);
        bool exists = false;
        for (int j = 0; j < int(result.profiles.size()); ++j) {
            if (result.profiles.at(j).id == spec.id) {
                exists = true;
                break;
            }
        }
        if (exists)
            continue;

        ConnectionProfile profile = toLocalConnectionProfile(spec);
        profile.credentialSource = CredentialSource::Prompt;
        profile.savePassword = false;

        if (mode == QLatin1String("global")) {
            profile.scope = ConnectionScope::Global;
            profile.projectId.clear();
        } else if (mode == QLatin1String("project") &&
                   findConnectionProject(result.projects, targetProjectId) != nullptr) {
            profile.scope = ConnectionScope::Project;
            profile.projectId = targetProjectId;
        } else {
            // preserve
            const QString desiredName = spec.projectName.trimmed().isEmpty()
                ? mergedBundle.projectName.trimmed()
                : spec.projectName.trimmed();
            if (spec.scope == ConnectionScope::Project && !desiredName.isEmpty()) {
                profile.scope = ConnectionScope::Project;
                profile.projectId = findOrCreateProject(desiredName);
            } else {
                profile.scope = ConnectionScope::Global;
                profile.projectId.clear();
            }
        }

        result.profiles.push_back(std::move(profile));
        ++result.addedConnections;
    }
    return result;
}

} // namespace quesail
