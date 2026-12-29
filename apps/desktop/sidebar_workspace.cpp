// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "sidebar_workspace.hpp"

#include "components.hpp"
#include "navigation_pane.hpp"
#include "quesail/i18n.hpp"
#include "script_repo_sidebar.hpp"

#include <QHBoxLayout>
#include <QStackedWidget>
#include <QToolButton>
#include <QVBoxLayout>

SidebarWorkspace::SidebarWorkspace(NavigationPane *navigation, const QString &dataDirectory, QWidget *parent)
    : QWidget(parent), navigation_(navigation) {
    setObjectName(QStringLiteral("workspaceSidebar"));
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);

    auto *bar = new QWidget(this);
    bar->setObjectName(QStringLiteral("sidebarModeBar"));
    auto *barLayout = new QHBoxLayout(bar);
    barLayout->setContentsMargins(6, 4, 6, 2);
    barLayout->setSpacing(4);

    connectionsBtn_ = new quesail::ui::Button(quesail::trText(QStringLiteral("连接")), QStringLiteral("sidebarTabConnections"), bar);
    connectionsBtn_->setCheckable(true);
    connectionsBtn_->setChecked(true);
    reposBtn_ = new quesail::ui::Button(quesail::trText(QStringLiteral("脚本仓库")), QStringLiteral("sidebarTabScriptRepos"), bar);
    reposBtn_->setCheckable(true);

    barLayout->addWidget(connectionsBtn_, 1);
    barLayout->addWidget(reposBtn_, 1);
    root->addWidget(bar);

    stack_ = new QStackedWidget(this);
    stack_->addWidget(navigation_);
    scriptRepos_ = new ScriptRepoSidebar(dataDirectory, stack_);
    stack_->addWidget(scriptRepos_);
    root->addWidget(stack_, 1);

    connect(connectionsBtn_, &QToolButton::clicked, this, &SidebarWorkspace::showConnections);
    connect(reposBtn_, &QToolButton::clicked, this, &SidebarWorkspace::showScriptRepos);
}

void SidebarWorkspace::showConnections() {
    connectionsBtn_->setChecked(true);
    reposBtn_->setChecked(false);
    stack_->setCurrentIndex(0);
}

void SidebarWorkspace::showScriptRepos() {
    connectionsBtn_->setChecked(false);
    reposBtn_->setChecked(true);
    stack_->setCurrentIndex(1);
    if (scriptRepos_)
        scriptRepos_->refreshCurrentRepo();
}

bool SidebarWorkspace::isShowingScriptRepos() const {
    return stack_->currentIndex() == 1;
}
