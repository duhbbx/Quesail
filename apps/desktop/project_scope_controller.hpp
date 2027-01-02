// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/types.hpp"
#include "workspace_session_store.hpp"
#include <QList>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QVector>
#include <functional>

class QComboBox;
class QMainWindow;
namespace quesail {
class ProfileStore;
struct QuerySnippetLibrary;
struct QuickJumpEntry;
} // namespace quesail

class ProjectScopeController final : public QObject {
    Q_OBJECT

public:
    struct Host {
        QMainWindow *window = nullptr;
        QString dataDirectory;
        quesail::ProfileStore *store = nullptr;
        QVector<quesail::ConnectionProfile> *profiles = nullptr;
        std::function<QVector<quesail::ConnectionGroup>()> groups;
        std::function<void(QVector<quesail::ConnectionGroup>)> setGroups;
        std::function<bool()> switchProjectSessionsEnabled;
        std::function<bool()> disconnectPrivateOnSwitchEnabled;
        std::function<bool(const QString &projectId)> hasActiveProjectTransaction;
        std::function<void(const QString &projectId)> saveCurrentSessionForProject;
        std::function<void()> closeTabsForProjectSwitch;
        std::function<void(const QString &projectId)> restoreSessionForProject;
        std::function<void(const QString &projectId)> disconnectPrivateConnectionsOfProject;
        std::function<void(const QStringList &deletedConnectionIds)> cleanupDeletedConnections;
        std::function<void()> syncAllViews;
        std::function<void(const QString &message)> setStatus;
        std::function<void(const QString &title, const QString &detail)> showError;
    };

    static ProjectScopeController *install(Host host);
    static ProjectScopeController *findOn(const QWidget *window);
    static QString activeProjectIdFor(const QWidget *window);

    void initializeFromWorkspace(const quesail::WorkspaceProfiles &workspace);
    const QVector<quesail::ConnectionProject> &projects() const { return projects_; }
    QString activeProjectId() const { return activeProjectId_; }
    QVector<quesail::ConnectionProfile> visibleProfiles() const;
    QStringList startupAutoConnectIds(bool autoConnectEnabled) const;
    QString windowTitleForActiveProject() const;
    bool isEffectivelyReadOnly(const quesail::ConnectionProfile &profile) const;
    bool isScopeTransferLocked(const quesail::ConnectionProfile &profile) const;
    bool isWindowProjectPinned() const { return pinnedWindowProject_; }

    void switchToProject(const QString &targetProjectId);
    void openProjectInNewWindow(const QString &projectId) const;
    void openProjectManager();
    void quickCreateProject();
    void runTeamSyncDialog(const quesail::QuerySnippetLibrary &snippetLibrary,
                           const std::function<void()> &onSaved);
    void transferConnectionsToScope(const QStringList &ids,
                                    quesail::ConnectionScope targetScope,
                                    const QString &targetProjectId,
                                    bool copy,
                                    bool promptSecretCopy = true);

    void populateConnectionCombo(QComboBox *combo,
                                 const QString &preserveProfileId = {},
                                 bool databaseOnly = true,
                                 bool includeIcons = true) const;
    void augmentQuickJumpEntries(QList<quesail::QuickJumpEntry> &entries,
                                 std::function<void(const QString &projectId)> onSwitchProject) const;

private:
    explicit ProjectScopeController(Host host, QObject *parent);
    void persistProjectsOnly() const;
    void linkActiveProjectRepoIfNeeded() const;

    Host host_;
    QVector<quesail::ConnectionProject> projects_;
    QString activeProjectId_;
    bool pinnedWindowProject_ = false;
};
