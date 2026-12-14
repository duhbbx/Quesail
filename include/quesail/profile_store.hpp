#pragma once
#include "types.hpp"

namespace quesail {
QJsonObject connectionProfileJson(const ConnectionProfile&);
ConnectionProfile connectionProfileFromJson(const QJsonObject&);
bool isRetiredDemoConnection(const QString& id);
// Run under the desktop workspace lock before opening connections.
void removeRetiredDemo(const QString& directory);

class ProfileStore {
public:
    explicit ProfileStore(QString path) : path_(std::move(path)) {}
    QVector<ConnectionProfile> load() const;
    WorkspaceProfiles loadWorkspace() const;
    void saveWorkspace(const WorkspaceProfiles&) const;
    void save(const QVector<ConnectionProfile>&) const;
private:
    QString path_;
};

QString ensureConnectionGroup(WorkspaceProfiles &workspace, const QString &groupName);
bool moveConnectionToGroup(WorkspaceProfiles &workspace, const QString &connectionId, const QString &targetGroupId);
bool renameConnectionGroup(WorkspaceProfiles &workspace, const QString &groupId, const QString &newName);
bool removeConnectionGroup(WorkspaceProfiles &workspace, const QString &groupId);
}
