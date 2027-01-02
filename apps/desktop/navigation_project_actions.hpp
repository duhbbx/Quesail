// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/types.hpp"
#include <QString>
#include <QStringList>
#include <QVector>
#include <functional>

class NavigationPane;
class QMenu;
class QTreeWidgetItem;

struct NavigationProjectAccess {
    struct Callbacks {
        std::function<void(const QString &)> onProjectSelected;
        std::function<void()> onCreateProject;
        std::function<void()> onManageProjects;
        std::function<void(const QStringList &, quesail::ConnectionScope, const QString &, bool, bool)> onScopeTransfer;
        std::function<void(const QString &)> onOpenProjectInNewWindow;
        std::function<void(const QString &)> onStatusMessage;
    };

    static void install(NavigationPane &pane);
    static void setCallbacks(NavigationPane &pane, Callbacks callbacks);
    static void setProjectsAndActive(NavigationPane &pane,
                                     const QVector<quesail::ConnectionProject> &projects,
                                     const QString &activeProjectId);
    static QString activeProjectId(const NavigationPane &pane);
    static QVector<quesail::ConnectionProject> projects(const NavigationPane &pane);
    static void refreshBar(NavigationPane &pane);
    static void refreshTheme(NavigationPane &pane);
    static void openProjectSwitcher(NavigationPane &pane);
    static void rebuildProjectTree(NavigationPane &pane);
    static bool tryHandleProjectScopeDrop(NavigationPane &pane,
                                          QTreeWidgetItem *source,
                                          QTreeWidgetItem *parent);
    static void appendNavigationProjectScopeMenu(NavigationPane &pane,
                                                 QMenu &menu,
                                                 QTreeWidgetItem *item,
                                                 const QStringList &selectedProfileIds);
    static void applyProjectConnectionAnnotation(const NavigationPane &pane,
                                                 QTreeWidgetItem *item,
                                                 QString &comment);
    static bool isProfileAllowedInNavigationSearch(const NavigationPane &pane,
                                                   const QString &profileId);
    static bool isGlobalSectionItem(const QTreeWidgetItem *item);
};
