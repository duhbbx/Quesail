// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "extended_panes_launcher.hpp"
#include "api_client_pane.hpp"
#include "cloud_table_workbench_pane.hpp"
#include "data_folder_workbench_pane.hpp"
#include "docker_browser_pane.hpp"
#include "lakehouse_ai_workbench_pane.hpp"
#include "memcached_browser_pane.hpp"
#include "observability_workbench_pane.hpp"
#include "oci_registry_pane.hpp"
#include "remote_desktop_pane.hpp"
#include "remote_fs_browser_pane.hpp"
#include "schema_registry_pane.hpp"
#include "tracing_workbench_pane.hpp"
#include "workflow_scheduler_pane.hpp"
#include "unity_catalog_pane.hpp"
#include "cloud_platform_workbench_pane.hpp"
#include "obs_ops_workbench_pane.hpp"
#include "api_gateway_workbench_pane.hpp"
#include "devops_platform_workbench_pane.hpp"
#include "vespa_workbench_pane.hpp"
#include "dgraph_workbench_pane.hpp"
#include "tikv_pd_workbench_pane.hpp"
#include "emqx_workbench_pane.hpp"
#include "jenkins_workbench_pane.hpp"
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

bool hasDedicatedExtendedWorkbench(quesail::DatabaseKind driver, bool includeOptionalWorkbenches) {
    if (driver == quesail::DatabaseKind::Memcached || driver == quesail::DatabaseKind::LanceDb) return true;
    if (!includeOptionalWorkbenches) return false;
    return driver == quesail::DatabaseKind::Prometheus ||
           driver == quesail::DatabaseKind::GrafanaLoki ||
           driver == quesail::DatabaseKind::VictoriaLogs ||
           driver == quesail::DatabaseKind::DataFiles ||
           quesail::isTracingService(driver) ||
           driver == quesail::DatabaseKind::SchemaRegistry ||
           driver == quesail::DatabaseKind::DockerRegistry ||
           driver == quesail::DatabaseKind::Nessie ||
           quesail::isCloudTableSource(driver) ||
           quesail::isWorkflowScheduler(driver) ||
           driver == quesail::DatabaseKind::UnityCatalog ||
           quesail::isBaaSPlatform(driver) ||
           quesail::isObsOpsService(driver) ||
           quesail::isApiGatewayService(driver) ||
           quesail::isDevOpsService(driver) ||
           driver == quesail::DatabaseKind::Vespa ||
           driver == quesail::DatabaseKind::Dgraph ||
           driver == quesail::DatabaseKind::TiKvPd ||
           driver == quesail::DatabaseKind::Emqx ||
           driver == quesail::DatabaseKind::Jenkins;
}

bool extendedWorkbenchRequiresAuth(quesail::DatabaseKind driver) {
    return driver != quesail::DatabaseKind::DataFiles &&
           driver != quesail::DatabaseKind::LanceDb &&
           driver != quesail::DatabaseKind::Docker &&
           !quesail::isApiDebugProtocol(driver) &&
           !quesail::isRemoteDesktop(driver);
}

bool tryOpenExtendedClientPane(const quesail::ConnectionProfile &profile,
                               QTabWidget *tabs,
                               const std::function<int(WorkspacePane *, const QString &)> &addTab,
                               const std::function<void(const quesail::ConnectionProfile &)> &onCreateDraft) {
    if (!tabs || !addTab) return false;
    const QString key = profile.id;
    for (int i = 0; i < tabs->count(); ++i) {
        if (QWidget *w = tabs->widget(i); w && w->property("extendedClientProfileId").toString() == key) {
            tabs->setCurrentIndex(i);
            return true;
        }
    }
    QWidget *pane = nullptr;
    const auto d = profile.driver;
    if (d == quesail::DatabaseKind::Docker) {
        auto *dockerPane = new DockerBrowserPane(profile, tabs);
        if (onCreateDraft) {
            QObject::connect(dockerPane, &DockerBrowserPane::createConnectionDraftRequested,
                             tabs, onCreateDraft);
        }
        pane = dockerPane;
    } else if (d == quesail::DatabaseKind::Prometheus ||
               d == quesail::DatabaseKind::GrafanaLoki ||
               d == quesail::DatabaseKind::VictoriaLogs) {
        pane = new ObservabilityWorkbenchPane(profile, tabs);
    } else if (d == quesail::DatabaseKind::DataFiles) {
        pane = new DataFolderWorkbenchPane(profile, tabs);
    } else if (d == quesail::DatabaseKind::Memcached) {
        pane = new MemcachedBrowserPane(profile, tabs);
    } else if (d == quesail::DatabaseKind::Smb ||
               d == quesail::DatabaseKind::Sftp ||
               d == quesail::DatabaseKind::WebHdfs ||
               d == quesail::DatabaseKind::Ftp) {
        pane = new RemoteFsBrowserPane(profile, tabs);
    } else if (quesail::isTracingService(d)) {
        pane = new TracingWorkbenchPane(profile, tabs);
    } else if (d == quesail::DatabaseKind::SchemaRegistry) {
        pane = new SchemaRegistryPane(profile, tabs);
    } else if (d == quesail::DatabaseKind::DockerRegistry) {
        pane = new OciRegistryPane(profile, tabs);
    } else if (d == quesail::DatabaseKind::Nessie || d == quesail::DatabaseKind::LanceDb) {
        pane = new LakehouseAiWorkbenchPane(profile, tabs);
    } else if (quesail::isCloudTableSource(d)) {
        pane = new CloudTableWorkbenchPane(profile, tabs);
    } else if (quesail::isWorkflowScheduler(d)) {
        pane = new WorkflowSchedulerPane(profile, tabs);
    } else if (d == quesail::DatabaseKind::UnityCatalog) {
        pane = new UnityCatalogPane(profile, tabs);
    } else if (quesail::isBaaSPlatform(d)) {
        auto *cpPane = new CloudPlatformWorkbenchPane(profile, tabs);
        if (onCreateDraft) {
            QObject::connect(cpPane, &CloudPlatformWorkbenchPane::createConnectionDraftRequested,
                             tabs, onCreateDraft);
        }
        pane = cpPane;
    } else if (quesail::isObsOpsService(d)) {
        pane = new ObsOpsWorkbenchPane(profile, tabs);
    } else if (quesail::isApiGatewayService(d)) {
        auto *gwPane = new ApiGatewayWorkbenchPane(profile, tabs);
        gwPane->refreshAll();
        pane = gwPane;
    } else if (quesail::isDevOpsService(d)) {
        pane = new DevopsPlatformWorkbenchPane(profile, tabs);
    } else if (d == quesail::DatabaseKind::Vespa) {
        auto *vp = new VespaWorkbenchPane(profile, tabs);
        vp->refreshAll();
        pane = vp;
    } else if (d == quesail::DatabaseKind::Dgraph) {
        auto *dp = new DgraphWorkbenchPane(profile, tabs);
        dp->refreshAll();
        pane = dp;
    } else if (d == quesail::DatabaseKind::TiKvPd) {
        auto *tp = new TiKvPdWorkbenchPane(profile, tabs);
        tp->refreshAll();
        pane = tp;
    } else if (d == quesail::DatabaseKind::Emqx) {
        auto *ep = new EmqxWorkbenchPane(profile, tabs);
        ep->refreshAll();
        pane = ep;
    } else if (d == quesail::DatabaseKind::Jenkins) {
        auto *jp = new JenkinsWorkbenchPane(profile, tabs);
        jp->refreshAll();
        pane = jp;
    } else if (quesail::isApiDebugProtocol(d)) {
        pane = new ApiClientPane(profile, tabs);
    } else if (quesail::isRemoteDesktop(d)) {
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
