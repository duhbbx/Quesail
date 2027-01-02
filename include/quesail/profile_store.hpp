// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once
#include "types.hpp"
#include <QJsonArray>
#include <functional>

namespace quesail {
QJsonObject connectionProfileJson(const ConnectionProfile&);
ConnectionProfile connectionProfileFromJson(const QJsonObject&);
bool isRetiredDemoConnection(const QString& id);
// Run under the desktop workspace lock before opening connections.
void removeRetiredDemo(const QString& directory);

class ProfileStore {
public:
    struct ProjectRegistry {
        QVector<ConnectionProject> projects;
        QString activeProjectId;
    };

    explicit ProfileStore(QString path) : path_(std::move(path)) {}
    QVector<ConnectionProfile> load() const;
    WorkspaceProfiles loadWorkspace() const;
    void saveWorkspace(const WorkspaceProfiles&) const;
    void save(const QVector<ConnectionProfile>&) const;
    ProjectRegistry loadProjects() const;
    void saveProjects(const ProjectRegistry &registry) const;
    bool copyProfileSecrets(const QString &sourceProfileId, const QString &targetProfileId) const;
    bool saveProfileCredentials(const ConnectionProfile &profile) const;
    bool updateProfileMetadata(const QString &profileId,
                               const std::function<bool(ConnectionProfile &)> &mutate) const;
private:
    QString path_;
};

QString ensureConnectionGroup(WorkspaceProfiles &workspace, const QString &groupName);
bool moveConnectionToGroup(WorkspaceProfiles &workspace, const QString &connectionId, const QString &targetGroupId);
bool renameConnectionGroup(WorkspaceProfiles &workspace, const QString &groupId, const QString &newName);
bool removeConnectionGroup(WorkspaceProfiles &workspace, const QString &groupId);

struct ConnectionAccountPreset {
    QString label;
    QString username;
    QString role;
    bool passwordless = false;
};
QJsonArray serializeConnectionAccountPresets(const QVector<ConnectionAccountPreset> &presets);
QVector<ConnectionAccountPreset> parseConnectionAccountPresets(const QJsonArray &array,
                                                               QString *warning = nullptr);
QVector<ConnectionProfile> sortSavedConnectionsByName(QVector<ConnectionProfile> profiles,
                                                      bool ascending = true,
                                                      bool groupByFolder = true);
}
