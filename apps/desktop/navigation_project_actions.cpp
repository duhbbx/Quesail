// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "navigation_project_actions.hpp"

#include "components.hpp"
#include "navigation_pane.hpp"
#include "navigation_pane_roles.hpp"
#include "navigation_project_bar.hpp"
#include "object_tree.hpp"
#include "quesail/i18n.hpp"
#include "quesail/project_scope.hpp"
#include "quesail/query_service.hpp"

#include <QAction>
#include <QBoxLayout>
#include <QHash>
#include <QMenu>
#include <QSet>
#include <QSignalBlocker>
#include <QTreeWidgetItem>
#include <QTreeWidgetItemIterator>
#include <algorithm>

namespace {

constexpr const char *kStateObjectName = "_quesailNavigationProjectState";
constexpr const char *kGlobalSectionGroupId = "__quesail_global_section__";

struct ProjectNavOrderItem final : public QTreeWidgetItem {
    using QTreeWidgetItem::QTreeWidgetItem;
    bool operator<(const QTreeWidgetItem &other) const override {
        return data(0, NavigationOrderRole).toInt() < other.data(0, NavigationOrderRole).toInt();
    }
};

struct NavigationProjectState final : public QObject {
    QVector<quesail::ConnectionProject> projects;
    QString activeProjectId;
    bool globalSectionExpanded = true;
    bool includeOtherProjectsInSearch = false;
    NavigationProjectBar *bar = nullptr;
    QAction *includeOthersAction = nullptr;
    NavigationProjectAccess::Callbacks callbacks;

    explicit NavigationProjectState(QObject *parent) : QObject(parent) {
        setObjectName(QString::fromLatin1(kStateObjectName));
    }
};

NavigationProjectState &ensureState(const NavigationPane &pane) {
    auto *const mutablePane = const_cast<NavigationPane *>(&pane);
    if (auto *existing = dynamic_cast<NavigationProjectState *>(
            mutablePane->findChild<QObject *>(QString::fromLatin1(kStateObjectName),
                                              Qt::FindDirectChildrenOnly))) {
        return *existing;
    }
    return *new NavigationProjectState(mutablePane);
}

const quesail::ConnectionProfile *findProfile(const QVector<quesail::ConnectionProfile> &profiles,
                                              const QString &id) {
    for (int i = 0; i < int(profiles.size()); ++i) {
        if (profiles.at(i).id == id)
            return &profiles.at(i);
    }
    return nullptr;
}

bool isInsideGlobalSection(const QTreeWidgetItem *item) {
    for (const QTreeWidgetItem *cur = item; cur; cur = cur->parent()) {
        if (cur->data(0, GlobalSectionRole).toBool())
            return true;
    }
    return false;
}

void attachIncludeOthersSearchOption(NavigationPane &pane, NavigationProjectState &state) {
    if (state.includeOthersAction)
        return;
    auto *optMenu = pane.findChild<QMenu *>(QStringLiteral("navSearchOptionsMenu"));
    if (!optMenu)
        return;
    QAction *act = optMenu->addAction(quesail::trText(QStringLiteral("包含其他项目")));
    act->setObjectName(QStringLiteral("navSearchIncludeOtherProjects"));
    act->setCheckable(true);
    act->setChecked(false);
    act->setToolTip(quesail::trText(QStringLiteral("搜索时同时包含不属于当前项目的连接与对象")));
    QObject::connect(act, &QAction::toggled, &pane, [&state](bool checked) {
        state.includeOtherProjectsInSearch = checked;
    });
    state.includeOthersAction = act;
}

} // namespace

void NavigationProjectAccess::install(NavigationPane &pane) {
    auto &state = ensureState(pane);
    if (!state.bar) {
        auto *layout = qobject_cast<QBoxLayout *>(pane.layout());
        state.bar = new NavigationProjectBar(&pane);
        if (layout)
            layout->insertWidget(0, state.bar);
        QObject::connect(state.bar, &NavigationProjectBar::projectSelected, &pane,
                         [&state](const QString &projectId) {
                             if (state.callbacks.onProjectSelected)
                                 state.callbacks.onProjectSelected(projectId);
                         });
        QObject::connect(state.bar, &NavigationProjectBar::createProjectRequested, &pane,
                         [&state] {
                             if (state.callbacks.onCreateProject)
                                 state.callbacks.onCreateProject();
                         });
        QObject::connect(state.bar, &NavigationProjectBar::manageProjectsRequested, &pane,
                         [&state] {
                             if (state.callbacks.onManageProjects)
                                 state.callbacks.onManageProjects();
                         });
        QObject::connect(state.bar, &NavigationProjectBar::openProjectInNewWindowRequested, &pane,
                         [&state](const QString &projectId) {
                             if (state.callbacks.onOpenProjectInNewWindow)
                                 state.callbacks.onOpenProjectInNewWindow(projectId);
                         });
    }
    attachIncludeOthersSearchOption(pane, state);
    if (state.includeOthersAction && !state.includeOthersAction->property("_qSearchHook").toBool()) {
        state.includeOthersAction->setProperty("_qSearchHook", true);
        QObject::connect(state.includeOthersAction, &QAction::toggled, &pane, [&pane](bool) {
            if (pane.search_ && !pane.search_->text().trimmed().isEmpty())
                pane.scheduleCachedSearch();
        });
    }
    state.bar->setState(state.projects, pane.profiles_, state.activeProjectId);
}

void NavigationProjectAccess::setCallbacks(NavigationPane &pane, Callbacks callbacks) {
    ensureState(pane).callbacks = std::move(callbacks);
}

void NavigationProjectAccess::setProjectsAndActive(
    NavigationPane &pane,
    const QVector<quesail::ConnectionProject> &projects,
    const QString &activeProjectId) {
    auto &state = ensureState(pane);
    state.projects = projects;
    state.activeProjectId = quesail::findConnectionProject(projects, activeProjectId)
        ? activeProjectId : QString{};
    if (state.bar)
        state.bar->setState(state.projects, pane.profiles_, state.activeProjectId);
}

QString NavigationProjectAccess::activeProjectId(const NavigationPane &pane) {
    return ensureState(pane).activeProjectId;
}

QVector<quesail::ConnectionProject> NavigationProjectAccess::projects(const NavigationPane &pane) {
    return ensureState(pane).projects;
}

void NavigationProjectAccess::refreshBar(NavigationPane &pane) {
    auto &state = ensureState(pane);
    if (state.bar)
        state.bar->setState(state.projects, pane.profiles_, state.activeProjectId);
}

void NavigationProjectAccess::refreshTheme(NavigationPane &pane) {
    auto &state = ensureState(pane);
    if (state.bar)
        state.bar->refreshTheme();
}

void NavigationProjectAccess::openProjectSwitcher(NavigationPane &pane) {
    auto &state = ensureState(pane);
    if (state.bar)
        state.bar->openPopup();
}

bool NavigationProjectAccess::isGlobalSectionItem(const QTreeWidgetItem *item) {
    return item && item->data(0, GlobalSectionRole).toBool();
}

void NavigationProjectAccess::rebuildProjectTree(NavigationPane &pane) {
    auto &state = ensureState(pane);
    pane.cachedLocation_.reset();
    pane.countParents_.clear();
    if (pane.countPrefetch_)
        pane.countPrefetch_->stop->store(true);

    const QSignalBlocker blocker(pane.tree_);
    auto *selected = pane.tree_->currentItem();
    const QString selectedId = selected ? selected->data(0, ProfileRole).toString() : QString{};
    const QString selectedGroupId = selected ? selected->data(0, GroupRole).toString() : QString{};

    QHash<QString, QTreeWidgetItem *> items, groupItems;
    QHash<QString, bool> expandedGroups;
    for (QTreeWidgetItemIterator it(pane.tree_); *it; ++it) {
        auto *item = *it;
        if (item->data(0, GlobalSectionRole).toBool()) {
            state.globalSectionExpanded = item->isExpanded();
            continue;
        }
        const QString id = item->data(0, ProfileRole).toString();
        if (!id.isEmpty() &&
            item->data(0, CatalogRole).value<quesail::CatalogNode>().kind == QLatin1String("connection")) {
            items[id] = item;
        }
        const QString group = item->data(0, GroupRole).toString();
        if (!group.isEmpty())
            expandedGroups[group] = item->isExpanded();
    }
    for (auto *item : items) {
        if (item->parent())
            item->parent()->takeChild(item->parent()->indexOfChild(item));
        else
            pane.tree_->takeTopLevelItem(pane.tree_->indexOfTopLevelItem(item));
    }
    pane.tree_->clear();

    const QString activeProjId = state.activeProjectId;
    const auto *activeProject = quesail::findConnectionProject(state.projects, activeProjId);

    auto attachConnection = [&](QTreeWidgetItem *parent, const quesail::ConnectionProfile &profile) {
        auto *item = items.take(profile.id);
        quesail::CatalogNode node;
        node.name = profile.name;
        node.expandable = !quesail::isCommProtocol(profile.driver);
        if (item) {
            if (parent)
                parent->addChild(item);
            else
                pane.tree_->addTopLevelItem(item);
            item->setText(0, profile.name);
            item->setData(0, CatalogRole, QVariant::fromValue(node));
        } else {
            item = pane.addCatalogItem(parent, profile.id, node);
        }
        if (!node.expandable)
            item->setChildIndicatorPolicy(QTreeWidgetItem::DontShowIndicator);
        item->setIcon(0, quesail::ui::databaseIcon(profile.driver));
        item->setData(0, DatabaseArtworkRole, true);
        return item;
    };

    QSet<QString> placedIds;
    if (!activeProject) {
        // Overview mode: all groups & all connections.
        for (int i = 0; i < int(pane.groups_.size()); ++i) {
            const auto &group = pane.groups_.at(i);
            auto *gItem = new ProjectNavOrderItem(pane.tree_, {group.name});
            gItem->setData(0, GroupRole, group.id);
            gItem->setIcon(0, QIcon(QStringLiteral(":/navigation-icons/folder.png")));
            gItem->setExpanded(expandedGroups.value(group.id, true));
            groupItems[group.id] = gItem;
        }
        for (int i = 0; i < int(pane.profiles_.size()); ++i) {
            const auto &profile = pane.profiles_.at(i);
            attachConnection(groupItems.value(profile.groupId), profile);
            placedIds.insert(profile.id);
        }
    } else {
        // Project mode: zone 1 = project-scoped groups & connections.
        for (int i = 0; i < int(pane.groups_.size()); ++i) {
            const auto &group = pane.groups_.at(i);
            if (group.projectId != activeProjId)
                continue;
            auto *gItem = new ProjectNavOrderItem(pane.tree_, {group.name});
            gItem->setData(0, GroupRole, group.id);
            gItem->setIcon(0, QIcon(QStringLiteral(":/navigation-icons/folder.png")));
            gItem->setExpanded(expandedGroups.value(group.id, true));
            groupItems[group.id] = gItem;
        }
        for (int i = 0; i < int(pane.profiles_.size()); ++i) {
            const auto &profile = pane.profiles_.at(i);
            if (profile.scope == quesail::ConnectionScope::Project &&
                profile.projectId == activeProjId) {
                attachConnection(groupItems.value(profile.groupId), profile);
                placedIds.insert(profile.id);
            }
        }
        // Zone 2: collapsible "全局连接" section (if enabled for this project).
        if (activeProject->showGlobalConnections) {
            QVector<quesail::ConnectionProfile> globals;
            for (int i = 0; i < int(pane.profiles_.size()); ++i) {
                const auto &profile = pane.profiles_.at(i);
                if (profile.scope == quesail::ConnectionScope::Global)
                    globals.push_back(profile);
            }
            if (!globals.isEmpty()) {
                auto *globalSection = new ProjectNavOrderItem(pane.tree_, {quesail::trText(QStringLiteral("全局连接"))});
                globalSection->setData(0, GroupRole, QString::fromLatin1(kGlobalSectionGroupId));
                globalSection->setData(0, GlobalSectionRole, true);
                globalSection->setIcon(0, QIcon(QStringLiteral(":/navigation-icons/folder.png")));
                globalSection->setExpanded(state.globalSectionExpanded);
                QHash<QString, QTreeWidgetItem *> globalGroups;
                for (int i = 0; i < int(pane.groups_.size()); ++i) {
                    const auto &g = pane.groups_.at(i);
                    if (!g.projectId.isEmpty())
                        continue;
                    bool used = false;
                    for (int j = 0; j < int(globals.size()); ++j) {
                        if (globals.at(j).groupId == g.id) { used = true; break; }
                    }
                    if (!used)
                        continue;
                    auto *gi = new ProjectNavOrderItem(globalSection, {g.name});
                    gi->setData(0, GroupRole, g.id);
                    gi->setIcon(0, QIcon(QStringLiteral(":/navigation-icons/folder.png")));
                    gi->setExpanded(expandedGroups.value(g.id, true));
                    globalGroups[g.id] = gi;
                }
                for (int i = 0; i < int(globals.size()); ++i) {
                    const auto &gp = globals.at(i);
                    attachConnection(globalGroups.value(gp.groupId, globalSection), gp);
                    placedIds.insert(gp.id);
                }
            }
        }
    }

    qDeleteAll(items);
    if (!selectedId.isEmpty() && placedIds.contains(selectedId))
        pane.tree_->setCurrentItem(pane.connectionItem(selectedId));
    else if (!selectedGroupId.isEmpty() && groupItems.contains(selectedGroupId))
        pane.tree_->setCurrentItem(groupItems.value(selectedGroupId));
    if (state.bar)
        state.bar->setState(state.projects, pane.profiles_, state.activeProjectId);

    pane.cancelFolderNavigation();
    pane.updateTreePresentation();
    pane.scheduleCachedSearch();
    emit pane.treeRebuilt();
}

bool NavigationProjectAccess::tryHandleProjectScopeDrop(NavigationPane &pane,
                                                        QTreeWidgetItem *source,
                                                        QTreeWidgetItem *parent) {
    auto &state = ensureState(pane);
    if (state.activeProjectId.isEmpty() || !source || !state.callbacks.onScopeTransfer)
        return false;
    const QString srcId = source->data(0, ProfileRole).toString();
    if (srcId.isEmpty())
        return false;
    const auto node = source->data(0, CatalogRole).value<quesail::CatalogNode>();
    if (node.kind != QLatin1String("connection"))
        return false;
    const auto *profile = findProfile(pane.profiles_, srcId);
    if (!profile)
        return false;

    const bool dropIntoGlobal = isInsideGlobalSection(parent);
    if (dropIntoGlobal && profile->scope == quesail::ConnectionScope::Project) {
        if (quesail::isConnectionScopeTransferLocked(*profile, state.projects)) {
            if (state.callbacks.onStatusMessage)
                state.callbacks.onStatusMessage(
                    quesail::trText(QStringLiteral("所属项目已锁定连接作用域，禁止拖出（可右键复制）")));
            return true;
        }
        state.callbacks.onScopeTransfer(QStringList{srcId}, quesail::ConnectionScope::Global, {}, false, false);
        return true;
    }
    if (!dropIntoGlobal && profile->scope == quesail::ConnectionScope::Global) {
        state.callbacks.onScopeTransfer(QStringList{srcId}, quesail::ConnectionScope::Project,
                                        state.activeProjectId, false, false);
        return true;
    }
    return false;
}

void NavigationProjectAccess::appendNavigationProjectScopeMenu(
    NavigationPane &pane,
    QMenu &menu,
    QTreeWidgetItem *item,
    const QStringList &selectedProfileIds) {
    if (!item || pane.dialogOpen())
        return;
    const auto &state = ensureState(pane);
    if (!state.callbacks.onScopeTransfer)
        return;

    QStringList targetIds = selectedProfileIds;
    if (targetIds.isEmpty()) {
        const auto data = item->data(0, CatalogRole);
        if (!data.isValid())
            return;
        const auto node = data.value<quesail::CatalogNode>();
        if (node.kind != QLatin1String("connection"))
            return;
        const QString pid = item->data(0, ProfileRole).toString();
        if (!pid.isEmpty())
            targetIds.push_back(pid);
    }
    if (targetIds.isEmpty())
        return;

    bool anyProject = false;
    bool anyLocked = false;
    QSet<QString> presentProjectIds;
    for (int i = 0; i < int(targetIds.size()); ++i) {
        const auto *p = findProfile(pane.profiles_, targetIds.at(i));
        if (!p)
            continue;
        if (p->scope == quesail::ConnectionScope::Project) {
            anyProject = true;
            presentProjectIds.insert(p->projectId);
            if (quesail::isConnectionScopeTransferLocked(*p, state.projects))
                anyLocked = true;
        }
    }

    if (!menu.isEmpty())
        menu.addSeparator();
    QMenu *scopeMenu = menu.addMenu(quesail::trText(QStringLiteral("连接作用域")));
    scopeMenu->setObjectName(QStringLiteral("contextConnectionScopeMenu"));
    const bool enabled = !pane.service_.busy();
    const bool moveEnabled = enabled && !anyLocked;
    const QString lockedTip = quesail::trText(QStringLiteral("当前所属项目已锁定连接移出，仅允许复制"));

    if (anyProject) {
        auto *moveGlobal = scopeMenu->addAction(
            quesail::trText(QStringLiteral("转为全局连接")), &pane,
            [&state, targetIds] {
                if (state.callbacks.onScopeTransfer)
                    state.callbacks.onScopeTransfer(targetIds, quesail::ConnectionScope::Global, {}, false, false);
            });
        moveGlobal->setObjectName(QStringLiteral("contextMoveToGlobal"));
        moveGlobal->setEnabled(moveEnabled);
        if (anyLocked)
            moveGlobal->setToolTip(lockedTip);

        auto *copyGlobal = scopeMenu->addAction(
            quesail::trText(QStringLiteral("复制到全局")), &pane,
            [&state, targetIds] {
                if (state.callbacks.onScopeTransfer)
                    state.callbacks.onScopeTransfer(targetIds, quesail::ConnectionScope::Global, {}, true, true);
            });
        copyGlobal->setObjectName(QStringLiteral("contextCopyToGlobal"));
        copyGlobal->setEnabled(enabled);
    }

    QMenu *moveProjMenu = scopeMenu->addMenu(quesail::trText(QStringLiteral("移动到项目")));
    moveProjMenu->setObjectName(QStringLiteral("contextMoveToProjectMenu"));
    if (anyLocked)
        moveProjMenu->setToolTip(lockedTip);
    for (int i = 0; i < int(state.projects.size()); ++i) {
        const auto &proj = state.projects.at(i);
        if (targetIds.size() == 1 && presentProjectIds.size() == 1 && presentProjectIds.contains(proj.id))
            continue;
        auto *act = moveProjMenu->addAction(
            projectBadgeDotIcon(proj.badgeColorKey, 10), proj.name, &pane,
            [&state, targetIds, pid = proj.id] {
                if (state.callbacks.onScopeTransfer)
                    state.callbacks.onScopeTransfer(targetIds, quesail::ConnectionScope::Project, pid, false, false);
            });
        act->setEnabled(moveEnabled);
        if (anyLocked)
            act->setToolTip(lockedTip);
    }
    if (!moveProjMenu->isEmpty())
        moveProjMenu->addSeparator();
    auto *newAndMove = moveProjMenu->addAction(
        quesail::trText(QStringLiteral("新建项目")), &pane,
        [&state] {
            if (state.callbacks.onCreateProject)
                state.callbacks.onCreateProject();
        });
    newAndMove->setEnabled(enabled);

    if (!state.projects.isEmpty()) {
        QMenu *copyProjMenu = scopeMenu->addMenu(quesail::trText(QStringLiteral("复制到项目")));
        copyProjMenu->setObjectName(QStringLiteral("contextCopyToProjectMenu"));
        for (int i = 0; i < int(state.projects.size()); ++i) {
            const auto &proj = state.projects.at(i);
            auto *act = copyProjMenu->addAction(
                projectBadgeDotIcon(proj.badgeColorKey, 10), proj.name, &pane,
                [&state, targetIds, pid = proj.id] {
                    if (state.callbacks.onScopeTransfer)
                        state.callbacks.onScopeTransfer(targetIds, quesail::ConnectionScope::Project, pid, true, true);
                });
            act->setEnabled(enabled);
        }
    }
}

void NavigationProjectAccess::applyProjectConnectionAnnotation(
    const NavigationPane &pane,
    QTreeWidgetItem *item,
    QString &comment) {
    if (!item)
        return;
    const auto data = item->data(0, CatalogRole);
    if (!data.isValid())
        return;
    const auto node = data.value<quesail::CatalogNode>();
    if (node.kind != QLatin1String("connection"))
        return;
    const QString profileId = item->data(0, ProfileRole).toString();
    const auto *profile = findProfile(pane.profiles_, profileId);
    if (!profile)
        return;
    const auto &state = ensureState(pane);
    if (state.activeProjectId.isEmpty()) {
        const QString projName = quesail::connectionProjectDisplayName(*profile, state.projects);
        if (!projName.isEmpty()) {
            const QString tag = QStringLiteral("[%1]").arg(projName);
            comment = comment.isEmpty() ? tag : (comment + QStringLiteral(" · ") + tag);
        }
    } else if (profile->scope == quesail::ConnectionScope::Global) {
        const QString tag = quesail::trText(QStringLiteral("全局"));
        comment = comment.isEmpty() ? tag : (comment + QStringLiteral(" · ") + tag);
    }
}

bool NavigationProjectAccess::isProfileAllowedInNavigationSearch(const NavigationPane &pane,
                                                                 const QString &profileId) {
    const auto &state = ensureState(pane);
    if (state.activeProjectId.isEmpty() || state.includeOtherProjectsInSearch)
        return true;
    const auto *profile = findProfile(pane.profiles_, profileId);
    if (!profile)
        return false;
    return quesail::isConnectionVisibleInProject(*profile, state.projects, state.activeProjectId, true);
}
