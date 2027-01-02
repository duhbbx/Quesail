// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "connection_dialog.hpp"
#include "connection_dialog_scope.hpp"
#include "navigation_pane.hpp"
#include "navigation_pane_roles.hpp"
#include "navigation_project_actions.hpp"
#include "navigation_project_bar.hpp"
#include "project_manager_dialog.hpp"
#include "project_scope_controller.hpp"
#include "query_history_pane.hpp"
#include "quesail/profile_store.hpp"
#include "quesail/project_scope.hpp"
#include "quesail/query_history.hpp"
#include "quesail/query_service.hpp"
#include "tool_pane_project_scope.hpp"
#include "workspace_session_store.hpp"

#include <QCheckBox>
#include <QComboBox>
#include <QCoreApplication>
#include <QDateTime>
#include <QMainWindow>
#include <QMenu>
#include <QTabWidget>
#include <QTableView>
#include <QTemporaryDir>
#include <QToolButton>
#include <QTreeWidget>
#include <QtTest>

using namespace quesail;

class ProjectScopeDesktopTest final : public QObject {
    Q_OBJECT

private slots:
    void navigationDualZoneContextMenuAndDragDrop() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString metaPath = dir.filePath(QStringLiteral("meta.sqlite"));
        ProfileStore store(dir.filePath(QStringLiteral("profiles.sqlite")));

        WorkspaceProfiles ws;
        const auto projA = createConnectionProject(ws, QStringLiteral("项目 A"), {}, QStringLiteral("dev"), {}, true);
        const auto projB = createConnectionProject(ws, QStringLiteral("项目 B"), {}, QStringLiteral("prod"), {}, false);

        ConnectionProfile cGlobal;
        cGlobal.id = QStringLiteral("g-1");
        cGlobal.name = QStringLiteral("Global DB");
        cGlobal.driver = DatabaseKind::Ssh;

        ConnectionProfile cA;
        cA.id = QStringLiteral("a-1");
        cA.name = QStringLiteral("A MySQL");
        cA.driver = DatabaseKind::Ssh;
        cA.scope = ConnectionScope::Project;
        cA.projectId = projA.id;

        ConnectionProfile cB;
        cB.id = QStringLiteral("b-1");
        cB.name = QStringLiteral("B PG");
        cB.driver = DatabaseKind::Ssh;
        cB.scope = ConnectionScope::Project;
        cB.projectId = projB.id;

        QVector<ConnectionProfile> profiles{cGlobal, cA, cB};
        QJsonObject tableSettings;
        QueryService service;
        NavigationPane pane(service, profiles, store, metaPath,
                            tableSettings, [](const QJsonObject &) { return true; },
                            [](ConnectionProfile &) { return false; });
        NavigationProjectAccess::install(pane);

        QStringList lastTransferIds;
        ConnectionScope lastScope = ConnectionScope::Global;
        QString lastTargetProj;
        bool lastCopy = false;
        NavigationProjectAccess::setCallbacks(pane, {
            {}, {}, {},
            [&](const QStringList &ids, ConnectionScope sc, const QString &pid, bool copy, bool) {
                lastTransferIds = ids;
                lastScope = sc;
                lastTargetProj = pid;
                lastCopy = copy;
            }
        });

        auto *tree = pane.findChild<QTreeWidget *>(QStringLiteral("connectionTree"));
        QVERIFY(tree != nullptr);
        auto *switcherBtn = pane.findChild<QToolButton *>(QStringLiteral("navProjectSwitcherBtn"));
        QVERIFY(switcherBtn != nullptr);

        // Overview mode: 3 top-level connections.
        NavigationProjectAccess::setProjectsAndActive(pane, ws.projects, {});
        pane.rebuild();
        QCOMPARE(tree->topLevelItemCount(), 3);
        QVERIFY(switcherBtn->text().contains(QStringLiteral("3")));

        // Project A (showGlobal=true): Zone 1 has a-1, Zone 2 is collapsible Global section with g-1.
        NavigationProjectAccess::setProjectsAndActive(pane, ws.projects, projA.id);
        pane.rebuild();
        QCOMPARE(tree->topLevelItemCount(), 2);
        auto *globalSection = tree->topLevelItem(1);
        QVERIFY(NavigationProjectAccess::isGlobalSectionItem(globalSection));
        QCOMPARE(globalSection->childCount(), 1);
        QCOMPARE(globalSection->child(0)->data(0, ProfileRole).toString(), QStringLiteral("g-1"));

        // Dragging a-1 into Global section triggers move to Global.
        auto *itemA = tree->topLevelItem(0);
        QVERIFY(NavigationProjectAccess::tryHandleProjectScopeDrop(pane, itemA, globalSection));
        QCOMPARE(lastTransferIds, QStringList{QStringLiteral("a-1")});
        QCOMPARE(lastScope, ConnectionScope::Global);
        QCOMPARE(lastCopy, false);

        // Context menu shows scope transfer actions for project connection.
        QMenu menu;
        NavigationProjectAccess::appendNavigationProjectScopeMenu(pane, menu, itemA, {QStringLiteral("a-1")});
        QVERIFY(menu.findChild<QAction *>(QStringLiteral("contextMoveToGlobal")) != nullptr);
        QVERIFY(menu.findChild<QAction *>(QStringLiteral("contextCopyToGlobal")) != nullptr);
        QVERIFY(menu.findChild<QMenu *>(QStringLiteral("contextMoveToProjectMenu")) != nullptr);
        QVERIFY(menu.findChild<QMenu *>(QStringLiteral("contextCopyToProjectMenu")) != nullptr);

        // Project B (showGlobal=false): only b-1 visible, NO Global section.
        NavigationProjectAccess::setProjectsAndActive(pane, ws.projects, projB.id);
        pane.rebuild();
        QCOMPARE(tree->topLevelItemCount(), 1);
        QCOMPARE(tree->topLevelItem(0)->data(0, ProfileRole).toString(), QStringLiteral("b-1"));
    }

    void connectionDialogScopeSelectFiltersGroupsAndApplies() {
        QueryService service;
        WorkspaceProfiles ws;
        const auto projA = createConnectionProject(ws, QStringLiteral("Alpha"));
        QVector<ConnectionGroup> groups{
            {QStringLiteral("g-global"), QStringLiteral("Global Grp"), {}},
            {QStringLiteral("g-a"), QStringLiteral("Alpha Grp"), projA.id}
        };
        ConnectionProfile draft;
        draft.driver = DatabaseKind::PostgreSQL;
        draft.name = QStringLiteral("New PG");

        ConnectionDialog dlg(draft, false, groups, service, nullptr, false);
        ConnectionDialogScopeAccess::setProjects(dlg, ws.projects, projA.id);

        auto *scopeSel = dlg.findChild<QComboBox *>(QStringLiteral("connectionScopeSelect"));
        auto *groupSel = dlg.findChild<QComboBox *>(QStringLiteral("connectionGroup"));
        QVERIFY(scopeSel != nullptr && groupSel != nullptr);
        QCOMPARE(scopeSel->currentData().toString(), projA.id);
        QVERIFY(groupSel->findData(QStringLiteral("g-a")) >= 0);
        QVERIFY(groupSel->findData(QStringLiteral("g-global")) < 0);

        const auto savedA = dlg.profile();
        QCOMPARE(savedA.scope, ConnectionScope::Project);
        QCOMPARE(savedA.projectId, projA.id);

        // Switch to Global scope -> only global group available.
        scopeSel->setCurrentIndex(scopeSel->findData(QString{}));
        QVERIFY(groupSel->findData(QStringLiteral("g-global")) >= 0);
        QVERIFY(groupSel->findData(QStringLiteral("g-a")) < 0);
        const auto savedGlobal = dlg.profile();
        QCOMPARE(savedGlobal.scope, ConnectionScope::Global);
        QVERIFY(savedGlobal.projectId.isEmpty());
    }

    void workspaceSessionSlotsAreIsolatedPerProject() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QMainWindow win;
        QTabWidget tabs;
        WorkspaceSessionStore store(dir.path());

        store.save(win, tabs, true, false, QJsonObject{{QStringLiteral("marker"), QStringLiteral("global")}}, false, {});
        store.save(win, tabs, false, false, QJsonObject{{QStringLiteral("marker"), QStringLiteral("projA")}}, false, QStringLiteral("proj-a"));
        store.save(win, tabs, true, false, QJsonObject{{QStringLiteral("marker"), QStringLiteral("projB")}}, false, QStringLiteral("proj-b"));

        const auto sGlobal = store.load({});
        const auto sA = store.load(QStringLiteral("proj-a"));
        const auto sB = store.load(QStringLiteral("proj-b"));
        QVERIFY(sGlobal && sA && sB);
        QCOMPARE(sGlobal->navigationState.value(QStringLiteral("marker")).toString(), QStringLiteral("global"));
        QCOMPARE(sA->navigationState.value(QStringLiteral("marker")).toString(), QStringLiteral("projA"));
        QCOMPARE(sA->sidebarVisible, false);
        QCOMPARE(sB->navigationState.value(QStringLiteral("marker")).toString(), QStringLiteral("projB"));

        store.removeProjectSession(QStringLiteral("proj-a"));
        const auto sAAfter = store.load(QStringLiteral("proj-a"));
        QVERIFY(sAAfter.has_value());
        QVERIFY(sAAfter->navigationState.isEmpty());
    }

    void guardrailUiBadgesAndLockBlocking() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString metaPath = dir.filePath(QStringLiteral("meta.sqlite"));
        ProfileStore store(dir.filePath(QStringLiteral("profiles.sqlite")));

        WorkspaceProfiles ws;
        auto prod = createConnectionProject(ws, QStringLiteral("Prod"), {}, QStringLiteral("prod"), {}, true);
        prod.defaultReadOnly = true;
        prod.lockScopeTransfer = true;
        prod.highlightWindowAccent = true;
        QVERIFY(updateConnectionProject(ws, prod));
        ws.activeProjectId = prod.id;

        ConnectionProfile cProd;
        cProd.id = QStringLiteral("p-1");
        cProd.name = QStringLiteral("Prod DB");
        cProd.driver = DatabaseKind::Ssh;
        cProd.scope = ConnectionScope::Project;
        cProd.projectId = prod.id;

        ConnectionProfile cGlobal;
        cGlobal.id = QStringLiteral("g-1");
        cGlobal.name = QStringLiteral("Global DB");
        cGlobal.driver = DatabaseKind::Ssh;

        QVector<ConnectionProfile> profiles{cProd, cGlobal};
        QJsonObject tableSettings;
        QueryService service;
        NavigationPane pane(service, profiles, store, metaPath,
                            tableSettings, [](const QJsonObject &) { return true; },
                            [](ConnectionProfile &) { return false; });
        NavigationProjectAccess::install(pane);

        QString statusMsg;
        bool transferCalled = false;
        NavigationProjectAccess::setCallbacks(pane, {
            {}, {}, {},
            [&](const QStringList &, ConnectionScope, const QString &, bool, bool) { transferCalled = true; },
            {},
            [&](const QString &msg) { statusMsg = msg; }
        });
        NavigationProjectAccess::setProjectsAndActive(pane, ws.projects, prod.id);
        pane.rebuild();

        auto *switcherBtn = pane.findChild<QToolButton *>(QStringLiteral("navProjectSwitcherBtn"));
        QVERIFY(switcherBtn != nullptr);
        QVERIFY(switcherBtn->text().contains(QStringLiteral("只读")));
        QVERIFY(switcherBtn->text().contains(QStringLiteral("锁定")));

        auto *tree = pane.findChild<QTreeWidget *>(QStringLiteral("connectionTree"));
        QVERIFY(tree != nullptr);
        auto *itemProd = tree->topLevelItem(0);
        auto *globalSection = tree->topLevelItem(1);
        QVERIFY(NavigationProjectAccess::tryHandleProjectScopeDrop(pane, itemProd, globalSection));
        QCOMPARE(transferCalled, false);
        QVERIFY(!statusMsg.isEmpty());

        QMenu menu;
        NavigationProjectAccess::appendNavigationProjectScopeMenu(pane, menu, itemProd, {QStringLiteral("p-1")});
        auto *moveGlobal = menu.findChild<QAction *>(QStringLiteral("contextMoveToGlobal"));
        auto *copyGlobal = menu.findChild<QAction *>(QStringLiteral("contextCopyToGlobal"));
        QVERIFY(moveGlobal != nullptr && !moveGlobal->isEnabled());
        QVERIFY(copyGlobal != nullptr && copyGlobal->isEnabled());

        // ProjectManagerDialog loads and saves all 3 guardrail checkboxes.
        ProjectManagerDialog dlg(ws, dir.path());
        auto *roChk = dlg.findChild<QCheckBox *>(QStringLiteral("projectDefaultReadOnlyCheck"));
        auto *lockChk = dlg.findChild<QCheckBox *>(QStringLiteral("projectLockScopeTransferCheck"));
        auto *hlChk = dlg.findChild<QCheckBox *>(QStringLiteral("projectHighlightWindowAccentCheck"));
        QVERIFY(roChk && lockChk && hlChk);
        QVERIFY(roChk->isChecked());
        QVERIFY(lockChk->isChecked());
        QVERIFY(hlChk->isChecked());
        roChk->setChecked(false);
        auto *saveBtn = dlg.findChild<QAbstractButton *>(QStringLiteral("projectManagerSaveBtn"));
        QVERIFY(saveBtn != nullptr);
        saveBtn->click();
        QCOMPARE(dlg.updatedWorkspace().projects.at(0).defaultReadOnly, false);
    }

    void toolPaneCrossProjectToggleAndQueryHistoryFilter() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        ProfileStore store(dir.filePath(QStringLiteral("profiles.sqlite")));

        WorkspaceProfiles ws;
        const auto projA = createConnectionProject(ws, QStringLiteral("Project A"), {}, QStringLiteral("dev"), {}, false);
        const auto projB = createConnectionProject(ws, QStringLiteral("Project B"), {}, QStringLiteral("prod"), {}, false);
        ws.activeProjectId = projA.id;

        ConnectionProfile cA;
        cA.id = QStringLiteral("a1");
        cA.name = QStringLiteral("A DB");
        cA.driver = DatabaseKind::PostgreSQL;
        cA.scope = ConnectionScope::Project;
        cA.projectId = projA.id;

        ConnectionProfile cB;
        cB.id = QStringLiteral("b1");
        cB.name = QStringLiteral("B DB");
        cB.driver = DatabaseKind::PostgreSQL;
        cB.scope = ConnectionScope::Project;
        cB.projectId = projB.id;

        QVector<ConnectionProfile> profiles{cA, cB};
        ws.connections = profiles;
        ws.hasProjectMetadata = true;
        store.saveWorkspace(ws);

        QMainWindow win;
        ProjectScopeController::Host host;
        host.window = &win;
        host.dataDirectory = dir.path();
        host.store = &store;
        host.profiles = &profiles;
        auto *ctrl = ProjectScopeController::install(std::move(host));
        ctrl->initializeFromWorkspace(ws);

        // resolveToolPaneProfiles respects active project + alwaysIncludeIds + includeOtherProjects
        QCOMPARE(int(resolveToolPaneProfiles(&win, &profiles, false).size()), 1);
        QCOMPARE(int(resolveToolPaneProfiles(&win, &profiles, false, QStringList{QStringLiteral("b1")}).size()), 2);
        QCOMPARE(int(resolveToolPaneProfiles(&win, &profiles, true).size()), 2);

        // Seed history for both profiles and check QueryHistoryPane filtering
        QueryHistoryStore hstore(queryHistoryPath(dir.path()));
        for (const QString &pid : {QStringLiteral("a1"), QStringLiteral("b1")}) {
            QueryHistoryEntry e;
            e.executedAtUtcMs = QDateTime::currentMSecsSinceEpoch();
            e.profileId = pid;
            e.connectionName = pid;
            e.driver = DatabaseKind::PostgreSQL;
            e.sql = QStringLiteral("SELECT 1");
            hstore.record(std::move(e));
        }

        bool rec = true;
        auto *histPane = new QueryHistoryPane(dir.path(), &profiles, &rec, &win);
        win.setCentralWidget(histPane);
        auto *table = histPane->findChild<QTableView *>();
        auto *crossChk = histPane->findChild<QCheckBox *>(QStringLiteral("queryHistoryCrossProjectCheck"));
        QVERIFY(table && table->model() && crossChk);
        QTRY_COMPARE(table->model()->rowCount(), 1);
        crossChk->setChecked(true);
        QTRY_COMPARE(table->model()->rowCount(), 2);
    }

    void pinnedLaunchProjectAndEffectiveReadOnly() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        ProfileStore store(dir.filePath(QStringLiteral("profiles.sqlite")));

        WorkspaceProfiles ws;
        const auto projA = createConnectionProject(ws, QStringLiteral("Project A"));
        auto projB = createConnectionProject(ws, QStringLiteral("Project B"));
        projB.defaultReadOnly = true;
        projB.lockScopeTransfer = true;
        QVERIFY(updateConnectionProject(ws, projB));
        ws.activeProjectId = projA.id;

        ConnectionProfile cB;
        cB.id = QStringLiteral("b1");
        cB.name = QStringLiteral("B DB");
        cB.driver = DatabaseKind::PostgreSQL;
        cB.scope = ConnectionScope::Project;
        cB.projectId = projB.id;
        ws.connections = {cB};
        ws.hasProjectMetadata = true;
        store.saveWorkspace(ws);

        QCoreApplication::instance()->setProperty("quesailLaunchProject", QStringLiteral("Project B"));
        QMainWindow win;
        QString statusMsg;
        ProjectScopeController::Host host;
        host.window = &win;
        host.dataDirectory = dir.path();
        host.store = &store;
        host.profiles = &ws.connections;
        host.setStatus = [&](const QString &m) { statusMsg = m; };
        auto *ctrl = ProjectScopeController::install(std::move(host));
        ctrl->initializeFromWorkspace(ws);

        QCOMPARE(ctrl->isWindowProjectPinned(), true);
        QCOMPARE(ctrl->activeProjectId(), projB.id);
        QVERIFY(win.windowTitle().contains(QStringLiteral("只读")));
        QVERIFY(ctrl->isEffectivelyReadOnly(cB));

        // Switching inside a pinned window does not clobber persisted activeProjectId on disk
        ctrl->switchToProject(projA.id);
        QCOMPARE(store.loadWorkspace().activeProjectId, projA.id);

        // transferConnectionsToScope blocks moving locked connection
        ctrl->transferConnectionsToScope({QStringLiteral("b1")}, ConnectionScope::Global, {}, false, false);
        QCOMPARE(ws.connections.at(0).scope, ConnectionScope::Project);
        QVERIFY(!statusMsg.isEmpty());
    }
};

QTEST_MAIN(ProjectScopeDesktopTest)
#include "project_scope_desktop_test.moc"
