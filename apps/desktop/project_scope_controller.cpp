// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "project_scope_controller.hpp"

#include "components.hpp"
#include "git_repo_registry.hpp"
#include "message_dialog.hpp"
#include "navigation_project_bar.hpp"
#include "project_manager_dialog.hpp"
#include "quesail/credentials.hpp"
#include "quesail/database_types.hpp"
#include "quesail/i18n.hpp"
#include "quesail/profile_store.hpp"
#include "quesail/project_scope.hpp"
#include "quesail/query_snippets.hpp"
#include "quesail/secret_store.hpp"
#include "quesail/team_sync.hpp"
#include "quick_jump_dialog.hpp"
#include "team_sync_dialog.hpp"

#include <QComboBox>
#include <QCoreApplication>
#include <QDateTime>
#include <QFileInfo>
#include <QMainWindow>
#include <QProcess>
#include <QSignalBlocker>
#include <QUuid>
#include <algorithm>

namespace {
constexpr const char *kControllerName = "_quesailProjectScopeController";
} // namespace

ProjectScopeController::ProjectScopeController(Host host, QObject *parent)
    : QObject(parent), host_(std::move(host)) {
    setObjectName(QString::fromLatin1(kControllerName));
}

ProjectScopeController *ProjectScopeController::install(Host host) {
    if (!host.window)
        return nullptr;
    if (auto *existing = findOn(host.window))
        return existing;
    return new ProjectScopeController(std::move(host), host.window);
}

ProjectScopeController *ProjectScopeController::findOn(const QWidget *window) {
    if (!window)
        return nullptr;
    return window->findChild<ProjectScopeController *>(QString::fromLatin1(kControllerName),
                                                       Qt::FindDirectChildrenOnly);
}

QString ProjectScopeController::activeProjectIdFor(const QWidget *window) {
    const auto *ctrl = findOn(window);
    return ctrl ? ctrl->activeProjectId() : QString{};
}

void ProjectScopeController::initializeFromWorkspace(const quesail::WorkspaceProfiles &workspace) {
    projects_ = workspace.projects;
    activeProjectId_ = quesail::findConnectionProject(projects_, workspace.activeProjectId)
        ? workspace.activeProjectId
        : QString{};
    pinnedWindowProject_ = false;
    if (auto *app = QCoreApplication::instance()) {
        const QString launchProject = app->property("quesailLaunchProject").toString().trimmed();
        if (!launchProject.isEmpty()) {
            app->setProperty("quesailLaunchProject", QString{});
            if (const auto *matched = quesail::findConnectionProjectByIdOrName(projects_, launchProject)) {
                activeProjectId_ = matched->id;
                pinnedWindowProject_ = true;
            }
        }
    }
    if (host_.window)
        host_.window->setWindowTitle(windowTitleForActiveProject());
}

QVector<quesail::ConnectionProfile> ProjectScopeController::visibleProfiles() const {
    if (!host_.profiles)
        return {};
    return quesail::visibleConnectionsForProject(*host_.profiles, projects_, activeProjectId_, true);
}

QStringList ProjectScopeController::startupAutoConnectIds(bool autoConnectEnabled) const {
    QStringList ids;
    if (!autoConnectEnabled || !host_.profiles)
        return ids;
    const auto visible = visibleProfiles();
    for (int i = 0; i < int(visible.size()); ++i) {
        const auto &p = visible.at(i);
        if (p.advanced.autoConnect && !quesail::isNonDatabaseConnection(p.driver))
            ids.push_back(p.id);
    }
    return ids;
}

QString ProjectScopeController::windowTitleForActiveProject() const {
    const auto *proj = quesail::findConnectionProject(projects_, activeProjectId_);
    if (!proj)
        return QStringLiteral("Quesail");
    if (proj->defaultReadOnly)
        return quesail::trText(QStringLiteral("Quesail — %1 [只读]")).arg(proj->name);
    return quesail::trText(QStringLiteral("Quesail — %1")).arg(proj->name);
}

bool ProjectScopeController::isEffectivelyReadOnly(const quesail::ConnectionProfile &profile) const {
    return quesail::isConnectionEffectivelyReadOnly(profile, projects_, activeProjectId_);
}

bool ProjectScopeController::isScopeTransferLocked(const quesail::ConnectionProfile &profile) const {
    return quesail::isConnectionScopeTransferLocked(profile, projects_);
}

void ProjectScopeController::openProjectInNewWindow(const QString &projectId) const {
    if (projectId.trimmed().isEmpty())
        return;
    QStringList args;
    if (!host_.dataDirectory.isEmpty()) {
        args.push_back(QStringLiteral("--data-dir"));
        args.push_back(host_.dataDirectory);
    }
    args.push_back(QStringLiteral("--project"));
    args.push_back(projectId);
    QProcess::startDetached(QCoreApplication::applicationFilePath(), args);
}

void ProjectScopeController::persistProjectsOnly() const {
    if (!host_.store)
        return;
    quesail::ProfileStore::ProjectRegistry reg;
    reg.projects = projects_;
    reg.activeProjectId = activeProjectId_;
    host_.store->saveProjects(reg);
}

void ProjectScopeController::linkActiveProjectRepoIfNeeded() const {
    const auto *proj = quesail::findConnectionProject(projects_, activeProjectId_);
    if (!proj || proj->linkedRepoPath.isEmpty())
        return;
    if (!QFileInfo(proj->linkedRepoPath).isDir())
        return;
    addMountedGitRepo(host_.dataDirectory, proj->linkedRepoPath, proj->name);
    setActiveGitRepoPath(host_.dataDirectory, proj->linkedRepoPath);
}

void ProjectScopeController::switchToProject(const QString &targetProjectId) {
    const QString normalizedTarget = targetProjectId.isEmpty()
        ? QString{}
        : (quesail::findConnectionProject(projects_, targetProjectId) ? targetProjectId : QString{});
    if (normalizedTarget == activeProjectId_)
        return;

    const bool switchSessions = host_.switchProjectSessionsEnabled && host_.switchProjectSessionsEnabled();
    const bool disconnectPriv = host_.disconnectPrivateOnSwitchEnabled && host_.disconnectPrivateOnSwitchEnabled();

    if ((switchSessions || disconnectPriv) && host_.hasActiveProjectTransaction &&
        host_.hasActiveProjectTransaction(activeProjectId_)) {
        const auto choice = quesail::ui::MessageDialog::question(
            host_.window,
            quesail::trText(QStringLiteral("切换项目")),
            quesail::trText(QStringLiteral("当前项目仍有未提交的事务，切换项目后相关连接可能保留在后台或需要重新确认。继续切换？")),
            QMessageBox::Yes | QMessageBox::Cancel,
            QMessageBox::Cancel);
        if (choice != QMessageBox::Yes)
            return;
    }

    const QString prevProjectId = activeProjectId_;
    if (switchSessions && host_.saveCurrentSessionForProject)
        host_.saveCurrentSessionForProject(prevProjectId);
    if (switchSessions && host_.closeTabsForProjectSwitch)
        host_.closeTabsForProjectSwitch();

    activeProjectId_ = normalizedTarget;
    if (auto *targetProj = quesail::findConnectionProjectMutable(projects_, activeProjectId_))
        targetProj->lastOpenedMs = QDateTime::currentMSecsSinceEpoch();
    if (!pinnedWindowProject_) {
        try {
            persistProjectsOnly();
        } catch (const std::exception &e) {
            if (host_.showError)
                host_.showError(quesail::trText(QStringLiteral("无法保存项目状态")), QString::fromUtf8(e.what()));
        }
    }

    if (disconnectPriv && !prevProjectId.isEmpty() && host_.disconnectPrivateConnectionsOfProject)
        host_.disconnectPrivateConnectionsOfProject(prevProjectId);

    linkActiveProjectRepoIfNeeded();
    if (host_.window)
        host_.window->setWindowTitle(windowTitleForActiveProject());
    if (host_.syncAllViews)
        host_.syncAllViews();
    if (switchSessions && host_.restoreSessionForProject)
        host_.restoreSessionForProject(activeProjectId_);

    if (host_.setStatus) {
        if (const auto *proj = quesail::findConnectionProject(projects_, activeProjectId_)) {
            host_.setStatus(
                quesail::trText(QStringLiteral("已切换到项目「%1」（%2 个可见连接）"))
                    .arg(proj->name)
                    .arg(int(visibleProfiles().size())));
        } else {
            host_.setStatus(
                quesail::trText(QStringLiteral("已切换到全部连接（共 %1 个）"))
                    .arg(host_.profiles ? int(host_.profiles->size()) : 0));
        }
    }
}

void ProjectScopeController::openProjectManager() {
    if (!host_.profiles || !host_.store)
        return;
    quesail::WorkspaceProfiles ws;
    ws.connections = *host_.profiles;
    ws.groups = host_.groups ? host_.groups() : QVector<quesail::ConnectionGroup>{};
    ws.projects = projects_;
    ws.activeProjectId = activeProjectId_;
    ws.hasProjectMetadata = true;

    ProjectManagerDialog dlg(ws, host_.dataDirectory, host_.window);
    if (dlg.exec() != QDialog::Accepted)
        return;
    auto updated = dlg.updatedWorkspace();
    updated.hasProjectMetadata = true;
    quesail::normalizeWorkspaceProjectScopes(updated);
    try {
        host_.store->saveWorkspace(updated);
    } catch (const std::exception &e) {
        if (host_.showError)
            host_.showError(quesail::trText(QStringLiteral("无法保存项目配置")), QString::fromUtf8(e.what()));
        return;
    }

    const QStringList deletedIds = dlg.deletedConnectionIds();
    *host_.profiles = std::move(updated.connections);
    projects_ = std::move(updated.projects);
    activeProjectId_ = std::move(updated.activeProjectId);
    if (host_.setGroups)
        host_.setGroups(std::move(updated.groups));
    if (!deletedIds.isEmpty() && host_.cleanupDeletedConnections)
        host_.cleanupDeletedConnections(deletedIds);
    if (host_.window)
        host_.window->setWindowTitle(windowTitleForActiveProject());
    if (host_.syncAllViews)
        host_.syncAllViews();
    if (host_.setStatus)
        host_.setStatus(quesail::trText(QStringLiteral("项目配置已更新")));
}

void ProjectScopeController::quickCreateProject() {
    if (!host_.profiles || !host_.store)
        return;
    quesail::WorkspaceProfiles ws;
    ws.connections = *host_.profiles;
    ws.groups = host_.groups ? host_.groups() : QVector<quesail::ConnectionGroup>{};
    ws.projects = projects_;
    ws.activeProjectId = activeProjectId_;
    ws.hasProjectMetadata = true;

    quesail::ConnectionProject created;
    if (!promptQuickCreateProject(host_.window, host_.dataDirectory, ws, &created))
        return;
    try {
        host_.store->saveWorkspace(ws);
    } catch (const std::exception &e) {
        if (host_.showError)
            host_.showError(quesail::trText(QStringLiteral("无法创建项目")), QString::fromUtf8(e.what()));
        return;
    }
    projects_ = std::move(ws.projects);
    if (host_.syncAllViews)
        host_.syncAllViews();
    switchToProject(created.id);
}

void ProjectScopeController::runTeamSyncDialog(const quesail::QuerySnippetLibrary &lib,
                                               const std::function<void()> &onSaved) {
    if (!host_.profiles || !host_.store)
        return;
    QVector<quesail::TeamSnippetSpec> snippets;
    snippets.reserve(lib.snippets.size());
    for (int i = 0; i < int(lib.snippets.size()); ++i) {
        const auto &s = lib.snippets.at(i);
        quesail::TeamSnippetSpec item;
        item.id = s.id;
        item.name = s.name;
        item.sql = s.sql;
        item.category = lib.groupPath(s.groupId);
        snippets.push_back(std::move(item));
    }
    TeamSyncDialog dialog(*host_.profiles, snippets, projects_, activeProjectId_, host_.window);
    if (dialog.exec() != QDialog::Accepted)
        return;
    const auto res = quesail::applyTeamSyncImportWithProjectTarget(
        *host_.profiles, projects_, dialog.mergedBundle(),
        dialog.importTargetMode(), dialog.importTargetProjectId());
    if (res.addedConnections == 0 && res.createdProjects == 0)
        return;
    try {
        quesail::WorkspaceProfiles ws;
        ws.connections = res.profiles;
        ws.groups = host_.groups ? host_.groups() : QVector<quesail::ConnectionGroup>{};
        ws.projects = res.projects;
        ws.activeProjectId = activeProjectId_;
        ws.hasProjectMetadata = true;
        host_.store->saveWorkspace(ws);
    } catch (const std::exception &e) {
        if (host_.showError)
            host_.showError(quesail::trText(QStringLiteral("保存同步连接失败")), QString::fromUtf8(e.what()));
        return;
    }
    *host_.profiles = res.profiles;
    projects_ = res.projects;
    if (onSaved)
        onSaved();
    if (host_.syncAllViews)
        host_.syncAllViews();
    if (host_.setStatus)
        host_.setStatus(quesail::trText(QStringLiteral("已导入团队连接配置（凭据需按本地提示输入）")));
}

void ProjectScopeController::transferConnectionsToScope(const QStringList &ids,
                                                        quesail::ConnectionScope targetScope,
                                                        const QString &targetProjectId,
                                                        bool copy,
                                                        bool promptSecretCopy) {
    if (ids.isEmpty() || !host_.profiles || !host_.store)
        return;
    quesail::WorkspaceProfiles ws;
    ws.connections = *host_.profiles;
    ws.groups = host_.groups ? host_.groups() : QVector<quesail::ConnectionGroup>{};
    ws.projects = projects_;
    ws.activeProjectId = activeProjectId_;
    ws.hasProjectMetadata = true;

    bool copySecrets = false;
    if (copy && promptSecretCopy) {
        bool anyHasSecrets = false;
        for (int i = 0; i < int(ids.size()); ++i) {
            for (int j = 0; j < int(ws.connections.size()); ++j) {
                if (ws.connections.at(j).id == ids.at(i) &&
                    quesail::hasRememberedSecrets(ws.connections.at(j))) {
                    anyHasSecrets = true;
                    break;
                }
            }
        }
        if (anyHasSecrets) {
            copySecrets = quesail::ui::MessageDialog::question(
                host_.window,
                quesail::trText(QStringLiteral("复制已保存密码")),
                quesail::trText(QStringLiteral("是否同时加密复制所选连接的已保存密码到新连接？")),
                QMessageBox::Yes | QMessageBox::No,
                QMessageBox::Yes) == QMessageBox::Yes;
        }
    }

    if (!copy) {
        const QString desiredProject = targetScope == quesail::ConnectionScope::Project
            ? targetProjectId
            : QString{};
        for (int i = 0; i < int(ids.size()); ++i) {
            const QString &id = ids.at(i);
            for (int j = 0; j < int(ws.connections.size()); ++j) {
                const auto &c = ws.connections.at(j);
                if (c.id != id)
                    continue;
                if (isScopeTransferLocked(c) && (c.scope != targetScope || c.projectId != desiredProject)) {
                    if (host_.setStatus) {
                        host_.setStatus(quesail::trText(
                            QStringLiteral("所属项目已锁定连接作用域，禁止移出（可使用复制）")));
                    }
                    return;
                }
            }
        }
    }

    int changedCount = 0;
    QVector<QPair<QString, QString>> secretCopies;
    for (int i = 0; i < int(ids.size()); ++i) {
        const QString &id = ids.at(i);
        if (copy) {
            if (const auto duplicated = quesail::duplicateConnectionToScope(
                    ws, id, targetScope, targetProjectId)) {
                ++changedCount;
                if (copySecrets)
                    secretCopies.push_back({id, duplicated->id});
            }
        } else {
            if (quesail::moveConnectionToScope(ws, id, targetScope, targetProjectId))
                ++changedCount;
        }
    }
    if (changedCount <= 0)
        return;

    try {
        host_.store->saveWorkspace(ws);
        for (int i = 0; i < int(secretCopies.size()); ++i)
            host_.store->copyProfileSecrets(secretCopies.at(i).first, secretCopies.at(i).second);
        if (!secretCopies.isEmpty())
            ws.connections = host_.store->load();
    } catch (const std::exception &e) {
        if (host_.showError)
            host_.showError(quesail::trText(QStringLiteral("更新连接作用域失败")), QString::fromUtf8(e.what()));
        return;
    }

    *host_.profiles = std::move(ws.connections);
    projects_ = std::move(ws.projects);
    if (host_.setGroups)
        host_.setGroups(std::move(ws.groups));
    if (host_.syncAllViews)
        host_.syncAllViews();

    const QString targetName = targetScope == quesail::ConnectionScope::Global
        ? quesail::trText(QStringLiteral("全局连接"))
        : (quesail::findConnectionProject(projects_, targetProjectId)
               ? quesail::findConnectionProject(projects_, targetProjectId)->name
               : targetProjectId);
    if (host_.setStatus) {
        host_.setStatus(
            copy
                ? quesail::trText(QStringLiteral("已复制 %1 个连接到「%2」")).arg(changedCount).arg(targetName)
                : quesail::trText(QStringLiteral("已移动 %1 个连接到「%2」")).arg(changedCount).arg(targetName));
    }
}

void ProjectScopeController::populateConnectionCombo(QComboBox *combo,
                                                     const QString &preserveProfileId,
                                                     bool databaseOnly,
                                                     bool includeIcons) const {
    if (!combo || !host_.profiles)
        return;
    const QString desiredId = preserveProfileId.isEmpty() ? combo->currentData().toString() : preserveProfileId;
    const QSignalBlocker block(combo);
    combo->clear();

    const auto visible = visibleProfiles();
    bool sawDesired = false;
    for (int i = 0; i < int(visible.size()); ++i) {
        const auto &p = visible.at(i);
        if (databaseOnly && quesail::isNonDatabaseConnection(p.driver))
            continue;
        QString label = p.name;
        if (activeProjectId_.isEmpty()) {
            const QString pn = quesail::connectionProjectDisplayName(p, projects_);
            if (!pn.isEmpty())
                label = p.name + QStringLiteral(" [") + pn + QLatin1Char(']');
        }
        if (includeIcons)
            combo->addItem(quesail::ui::connectionListIcon(p.driver), label, p.id);
        else
            combo->addItem(label, p.id);
        if (p.id == desiredId)
            sawDesired = true;
    }

    if (!desiredId.isEmpty() && !sawDesired) {
        for (int i = 0; i < int(host_.profiles->size()); ++i) {
            const auto &p = host_.profiles->at(i);
            if (p.id != desiredId)
                continue;
            const QString pn = quesail::connectionProjectDisplayName(p, projects_);
            const QString label = pn.isEmpty()
                ? p.name
                : (p.name + QStringLiteral(" [") + pn + QLatin1Char(']'));
            if (includeIcons)
                combo->addItem(quesail::ui::connectionListIcon(p.driver), label, p.id);
            else
                combo->addItem(label, p.id);
            break;
        }
    }
    const int idx = combo->findData(desiredId);
    combo->setCurrentIndex(idx >= 0 ? idx : (combo->count() > 0 ? 0 : -1));
}

void ProjectScopeController::augmentQuickJumpEntries(
    QList<quesail::QuickJumpEntry> &entries,
    std::function<void(const QString &projectId)> onSwitchProject) const {
    if (!host_.profiles)
        return;

    // Tag out-of-project entries with [projectName] so cross-project jumps are obvious.
    QHash<QString, QString> profileProjectNames;
    QSet<QString> visibleIds;
    const auto visible = visibleProfiles();
    for (int i = 0; i < int(visible.size()); ++i)
        visibleIds.insert(visible.at(i).id);
    for (int i = 0; i < int(host_.profiles->size()); ++i) {
        const auto &p = host_.profiles->at(i);
        const QString pn = quesail::connectionProjectDisplayName(p, projects_);
        if (!pn.isEmpty())
            profileProjectNames.insert(p.id, pn);
    }

    for (int i = 0; i < int(entries.size()); ++i) {
        auto &e = entries[i];
        if (!e.connectionId.isEmpty() && !visibleIds.contains(e.connectionId)) {
            const QString pn = profileProjectNames.value(e.connectionId);
            if (!pn.isEmpty()) {
                const QString tag = QStringLiteral("[%1]").arg(pn);
                e.subtitle = e.subtitle.isEmpty() ? tag : (tag + QStringLiteral(" · ") + e.subtitle);
            }
        }
    }

    // Add quick project-switch command actions.
    if (!projects_.isEmpty() && onSwitchProject) {
        quesail::QuickJumpEntry allEntry;
        allEntry.kind = quesail::QuickJumpKind::Action;
        allEntry.id = QStringLiteral("project:all");
        allEntry.title = quesail::trText(QStringLiteral("切换项目：全部连接"));
        allEntry.subtitle = activeProjectId_.isEmpty()
            ? quesail::trText(QStringLiteral("当前"))
            : quesail::trText(QStringLiteral("项目视图"));
        allEntry.callback = [onSwitchProject] { onSwitchProject(QString{}); };
        entries.push_back(std::move(allEntry));

        for (int i = 0; i < int(projects_.size()); ++i) {
            const auto &proj = projects_.at(i);
            quesail::QuickJumpEntry pe;
            pe.kind = quesail::QuickJumpKind::Action;
            pe.id = QStringLiteral("project:") + proj.id;
            pe.title = quesail::trText(QStringLiteral("切换项目：%1")).arg(proj.name);
            pe.subtitle = proj.id == activeProjectId_
                ? quesail::trText(QStringLiteral("当前"))
                : quesail::trText(QStringLiteral("项目视图"));
            pe.callback = [onSwitchProject, pid = proj.id] { onSwitchProject(pid); };
            entries.push_back(std::move(pe));
        }
    }
}
