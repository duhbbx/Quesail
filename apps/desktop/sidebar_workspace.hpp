// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include <QWidget>

class NavigationPane;
class QStackedWidget;
class QToolButton;
class ScriptRepoSidebar;

class SidebarWorkspace final : public QWidget {
    Q_OBJECT

public:
    SidebarWorkspace(NavigationPane *navigation, const QString &dataDirectory, QWidget *parent = nullptr);

    NavigationPane *navigation() const { return navigation_; }
    ScriptRepoSidebar *scriptRepos() const { return scriptRepos_; }

    void showConnections();
    void showScriptRepos();
    bool isShowingScriptRepos() const;

private:
    NavigationPane *navigation_ = nullptr;
    ScriptRepoSidebar *scriptRepos_ = nullptr;
    QToolButton *connectionsBtn_ = nullptr;
    QToolButton *reposBtn_ = nullptr;
    QStackedWidget *stack_ = nullptr;
};
