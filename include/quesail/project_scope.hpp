// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/types.hpp"
#include <QJsonObject>
#include <QStringList>
#include <optional>

namespace quesail {

enum class DeleteProjectMode {
    MoveToGlobal = 0,
    MoveToAnotherProject = 1,
    DeleteConnections = 2
};

QString connectionScopeKey(ConnectionScope scope);
ConnectionScope connectionScopeFromKey(const QString &key);
QStringList availableProjectBadgeColorKeys();

QJsonObject connectionProjectJson(const ConnectionProject &project);
ConnectionProject connectionProjectFromJson(const QJsonObject &obj);

const ConnectionProject *findConnectionProject(const QVector<ConnectionProject> &projects,
                                               const QString &projectId);
const ConnectionProject *findConnectionProjectByIdOrName(const QVector<ConnectionProject> &projects,
                                                       const QString &token);
ConnectionProject *findConnectionProjectMutable(QVector<ConnectionProject> &projects,
                                                const QString &projectId);

void normalizeProfileScope(ConnectionProfile &profile,
                           const QVector<ConnectionProject> &projects);
void normalizeWorkspaceProjectScopes(WorkspaceProfiles &workspace);

bool isConnectionVisibleInProject(const ConnectionProfile &profile,
                                  const QVector<ConnectionProject> &projects,
                                  const QString &activeProjectId,
                                  bool includeGlobalOverride = true);

QVector<ConnectionProfile> visibleConnectionsForProject(
    const QVector<ConnectionProfile> &all,
    const QVector<ConnectionProject> &projects,
    const QString &activeProjectId,
    bool includeGlobalOverride = true);

QVector<ConnectionGroup> visibleGroupsForProject(const QVector<ConnectionGroup> &all,
                                                 const QString &activeProjectId);

int countConnectionsInProject(const QVector<ConnectionProfile> &all,
                              const QString &projectId);
int countGlobalConnections(const QVector<ConnectionProfile> &all);

QString connectionProjectDisplayName(const ConnectionProfile &profile,
                                     const QVector<ConnectionProject> &projects);

bool isConnectionEffectivelyReadOnly(const ConnectionProfile &profile,
                                     const QVector<ConnectionProject> &projects,
                                     const QString &activeProjectId);

bool isConnectionScopeTransferLocked(const ConnectionProfile &profile,
                                     const QVector<ConnectionProject> &projects);

ConnectionProject createConnectionProject(WorkspaceProfiles &workspace,
                                          const QString &name,
                                          const QString &description = {},
                                          const QString &badgeColorKey = {},
                                          const QString &linkedRepoPath = {},
                                          bool showGlobal = true);

bool updateConnectionProject(WorkspaceProfiles &workspace,
                             const ConnectionProject &updated);

QStringList deleteConnectionProject(WorkspaceProfiles &workspace,
                                    const QString &projectId,
                                    DeleteProjectMode mode,
                                    const QString &targetProjectId = {});

bool moveConnectionToScope(WorkspaceProfiles &workspace,
                           const QString &connectionId,
                           ConnectionScope targetScope,
                           const QString &targetProjectId = {},
                           bool allowLockedOverride = false);

std::optional<ConnectionProfile> duplicateConnectionToScope(
    WorkspaceProfiles &workspace,
    const QString &sourceConnectionId,
    ConnectionScope targetScope,
    const QString &targetProjectId = {},
    const QString &newId = {});

} // namespace quesail
