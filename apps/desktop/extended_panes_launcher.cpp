// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "extended_panes_launcher.hpp"
#include "api_client_pane.hpp"
#include "docker_browser_pane.hpp"
#include "remote_desktop_pane.hpp"
#include "workspace_pane.hpp"

#include <QTabWidget>
#include <QVBoxLayout>

namespace {
class ExtendedClientWorkspacePane final : public WorkspacePane {
public:
    ExtendedClientWorkspacePane(const quesail::ConnectionProfile &profile, QWidget *inner, QWidget *parent)
        : WorkspacePane(parent) {
        kind = quesail::WorkspaceTabKind::Ssh;
        profileId = profile.id;
        setProperty("extendedClientProfileId", profile.id);
        auto *lay = new QVBoxLayout(this);
        lay->setContentsMargins(0, 0, 0, 0);
        lay->addWidget(inner);
    }
    QJsonObject sessionState() const override { return {}; }
};
} // namespace

namespace quesail::ui {

bool tryOpenExtendedClientPane(const quesail::ConnectionProfile &profile,
                               QTabWidget *tabs,
                               const std::function<int(WorkspacePane *, const QString &)> &addTab) {
    if (!tabs || !addTab) return false;
    const QString key = profile.id;
    for (int i = 0; i < tabs->count(); ++i) {
        if (QWidget *w = tabs->widget(i); w && w->property("extendedClientProfileId").toString() == key) {
            tabs->setCurrentIndex(i);
            return true;
        }
    }
    QWidget *pane = nullptr;
    if (profile.driver == quesail::DatabaseKind::Docker) {
        pane = new DockerBrowserPane(profile, tabs);
    } else if (quesail::isApiDebugProtocol(profile.driver)) {
        pane = new ApiClientPane(profile, tabs);
    } else if (quesail::isRemoteDesktop(profile.driver)) {
        pane = new RemoteDesktopPane(profile, tabs);
    } else {
        return false;
    }
    auto *wrapper = new ExtendedClientWorkspacePane(profile, pane, tabs);
    const int idx = addTab(wrapper, profile.name);
    tabs->setCurrentIndex(idx);
    return true;
}

} // namespace quesail::ui
