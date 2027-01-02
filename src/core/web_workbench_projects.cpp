// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/web_workbench_projects.hpp"

#include "quesail/database_types.hpp"
#include "quesail/local_store.hpp"
#include "quesail/profile_store.hpp"
#include "quesail/project_scope.hpp"

namespace quesail {

QJsonObject serializeWebWorkbenchProjects(const QString &dataDirectory) {
    WorkspaceProfiles ws;
    if (!dataDirectory.trimmed().isEmpty()) {
        const ProfileStore store(localStorePath(dataDirectory));
        ws = store.loadWorkspace();
    }
    QJsonArray items;
    for (int i = 0; i < int(ws.projects.size()); ++i) {
        const auto &proj = ws.projects.at(i);
        QJsonObject obj = connectionProjectJson(proj);
        obj.insert(QStringLiteral("connectionCount"), countConnectionsInProject(ws.connections, proj.id));
        obj.insert(QStringLiteral("visibleConnectionCount"),
                   int(visibleConnectionsForProject(ws.connections, ws.projects, proj.id, true).size()));
        items.append(obj);
    }
    return QJsonObject{
        {QStringLiteral("activeProjectId"), ws.activeProjectId},
        {QStringLiteral("globalConnectionCount"), countGlobalConnections(ws.connections)},
        {QStringLiteral("totalConnectionCount"), int(ws.connections.size())},
        {QStringLiteral("projects"), items},
    };
}

QJsonArray serializeWebWorkbenchConnections(
    const QVector<ConnectionProfile> &profiles,
    const QVector<ConnectionProject> &projects,
    const QString &projectFilter,
    bool forceReadOnly) {
    const QString filter = projectFilter.trimmed();
    QString effectiveProjectId;
    bool globalOnly = false;
    if (filter == QLatin1String("__global__") || filter.compare(QLatin1String("global"), Qt::CaseInsensitive) == 0) {
        globalOnly = true;
    } else if (!filter.isEmpty()) {
        if (const auto *matched = findConnectionProjectByIdOrName(projects, filter))
            effectiveProjectId = matched->id;
        else
            return {};
    }

    QJsonArray out;
    for (int i = 0; i < int(profiles.size()); ++i) {
        const auto &profile = profiles.at(i);
        if (globalOnly) {
            if (profile.scope != ConnectionScope::Global)
                continue;
        } else if (!effectiveProjectId.isEmpty()) {
            if (!isConnectionVisibleInProject(profile, projects, effectiveProjectId, true))
                continue;
        }
        const bool effectiveRo = forceReadOnly ||
                                 isConnectionEffectivelyReadOnly(profile, projects, effectiveProjectId);
        out.append(QJsonObject{
            {QStringLiteral("id"), profile.id},
            {QStringLiteral("name"), profile.name},
            {QStringLiteral("driver"), databaseKindKey(profile.driver)},
            {QStringLiteral("host"), profile.host},
            {QStringLiteral("port"), profile.port},
            {QStringLiteral("database"), profile.database},
            {QStringLiteral("environment"), connectionEnvironmentKey(profile.environment)},
            {QStringLiteral("readOnly"), effectiveRo},
            {QStringLiteral("scope"), connectionScopeKey(profile.scope)},
            {QStringLiteral("projectId"), profile.projectId},
            {QStringLiteral("projectName"), connectionProjectDisplayName(profile, projects)},
        });
    }
    return out;
}

} // namespace quesail
