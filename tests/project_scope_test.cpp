// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/credentials.hpp"
#include "quesail/keymap_presets.hpp"
#include "quesail/local_store.hpp"
#include "quesail/profile_store.hpp"
#include "quesail/project_scope.hpp"
#include "quesail/query_history.hpp"
#include "quesail/secret_store.hpp"
#include "quesail/team_sync.hpp"
#include "quesail/web_workbench_projects.hpp"

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QtTest>

using namespace quesail;

class ProjectScopeTest final : public QObject {
    Q_OBJECT

private slots:
    void legacyProfileDefaultsToGlobalScope() {
        QJsonObject legacy{
            {QStringLiteral("id"), QStringLiteral("legacy-1")},
            {QStringLiteral("name"), QStringLiteral("Legacy PG")},
            {QStringLiteral("driver"), QStringLiteral("postgresql")},
            {QStringLiteral("host"), QStringLiteral("127.0.0.1")},
            {QStringLiteral("port"), 5432}
        };
        const auto p = connectionProfileFromJson(legacy);
        QCOMPARE(p.scope, ConnectionScope::Global);
        QVERIFY(p.projectId.isEmpty());
    }

    void profileStoreRoundTripAndLegacyPreserveProjects() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString sqlitePath = dir.filePath(QStringLiteral("store.sqlite"));
        ProfileStore store(sqlitePath);

        WorkspaceProfiles ws;
        const auto projA = createConnectionProject(ws, QStringLiteral("项目 A"), QStringLiteral("核心业务"),
                                                   QStringLiteral("dev"), QStringLiteral("/tmp/repo-a"), true);
        const auto projB = createConnectionProject(ws, QStringLiteral("项目 B"), {}, QStringLiteral("prod"), {}, false);
        ws.activeProjectId = projA.id;

        ConnectionGroup gGlobal{QStringLiteral("g-global"), QStringLiteral("公共组"), {}};
        ConnectionGroup gA{QStringLiteral("g-a"), QStringLiteral("A 开发组"), projA.id};
        ws.groups = {gGlobal, gA};

        ConnectionProfile cGlobal;
        cGlobal.id = QStringLiteral("c-global");
        cGlobal.name = QStringLiteral("Global Redis");
        cGlobal.driver = DatabaseKind::Redis;
        cGlobal.scope = ConnectionScope::Global;
        cGlobal.groupId = gGlobal.id;

        ConnectionProfile cA;
        cA.id = QStringLiteral("c-a");
        cA.name = QStringLiteral("Project A MySQL");
        cA.driver = DatabaseKind::MySQL;
        cA.scope = ConnectionScope::Project;
        cA.projectId = projA.id;
        cA.groupId = gA.id;
        cA.savePassword = true;
        cA.credentialSource = CredentialSource::LocalEncrypted;
        cA.password = QStringLiteral("secret-pw-123");
        cA.secretsLoaded = true;

        ConnectionProfile cB;
        cB.id = QStringLiteral("c-b");
        cB.name = QStringLiteral("Project B PG");
        cB.driver = DatabaseKind::PostgreSQL;
        cB.scope = ConnectionScope::Project;
        cB.projectId = projB.id;

        ws.connections = {cGlobal, cA, cB};
        ws.hasProjectMetadata = true;
        store.saveWorkspace(ws);

        // Reload and verify everything persisted cleanly.
        const auto loaded = store.loadWorkspace();
        QCOMPARE(int(loaded.projects.size()), 2);
        QCOMPARE(loaded.activeProjectId, projA.id);
        QCOMPARE(int(loaded.groups.size()), 2);
        QCOMPARE(loaded.groups.at(1).projectId, projA.id);
        QCOMPARE(int(loaded.connections.size()), 3);
        QCOMPARE(loaded.connections.at(0).scope, ConnectionScope::Global);
        QCOMPARE(loaded.connections.at(1).scope, ConnectionScope::Project);
        QCOMPARE(loaded.connections.at(1).projectId, projA.id);
        QCOMPARE(loaded.connections.at(1).groupId, gA.id);

        // Legacy 2-field saveWorkspace (hasProjectMetadata = false) MUST preserve projects!
        WorkspaceProfiles legacyWrite;
        legacyWrite.connections = loaded.connections;
        legacyWrite.groups = loaded.groups;
        QCOMPARE(legacyWrite.hasProjectMetadata, false);
        store.saveWorkspace(legacyWrite);
        const auto afterLegacy = store.loadWorkspace();
        QCOMPARE(int(afterLegacy.projects.size()), 2);
        QCOMPARE(afterLegacy.activeProjectId, projA.id);

        // Verify JSON file round-trip as well.
        const QString jsonPath = dir.filePath(QStringLiteral("profiles.json"));
        ProfileStore jsonStore(jsonPath);
        jsonStore.saveWorkspace(ws);
        const auto jsonLoaded = jsonStore.loadWorkspace();
        QCOMPARE(int(jsonLoaded.projects.size()), 2);
        QCOMPARE(jsonLoaded.activeProjectId, projA.id);
        QCOMPARE(jsonLoaded.connections.at(2).projectId, projB.id);
    }

    void visibilityMoveDuplicateSecretCopyAndDeleteProject() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString sqlitePath = dir.filePath(QStringLiteral("ops.sqlite"));
        ProfileStore store(sqlitePath);

        WorkspaceProfiles ws;
        const auto projA = createConnectionProject(ws, QStringLiteral("Project A"), {}, QStringLiteral("dev"), {}, true);
        const auto projB = createConnectionProject(ws, QStringLiteral("Project B"), {}, QStringLiteral("prod"), {}, false);
        ws.activeProjectId = projA.id;

        ConnectionGroup gA{QStringLiteral("g-a"), QStringLiteral("A Group"), projA.id};
        ws.groups = {gA};

        ConnectionProfile cGlobal;
        cGlobal.id = QStringLiteral("g1");
        cGlobal.name = QStringLiteral("Shared DB");
        cGlobal.driver = DatabaseKind::PostgreSQL;

        ConnectionProfile cA;
        cA.id = QStringLiteral("a1");
        cA.name = QStringLiteral("A DB");
        cA.driver = DatabaseKind::MySQL;
        cA.scope = ConnectionScope::Project;
        cA.projectId = projA.id;
        cA.groupId = gA.id;
        cA.savePassword = true;
        cA.credentialSource = CredentialSource::LocalEncrypted;
        cA.password = QStringLiteral("s3cr3t!");
        cA.secretsLoaded = true;

        ConnectionProfile cB;
        cB.id = QStringLiteral("b1");
        cB.name = QStringLiteral("B DB");
        cB.driver = DatabaseKind::PostgreSQL;
        cB.scope = ConnectionScope::Project;
        cB.projectId = projB.id;

        ws.connections = {cGlobal, cA, cB};
        ws.hasProjectMetadata = true;
        store.saveWorkspace(ws);

        // Visibility: All sees 3; A (showGlobal=true) sees 2 (a1, g1); B (showGlobal=false) sees 1 (b1).
        QCOMPARE(int(visibleConnectionsForProject(ws.connections, ws.projects, {}).size()), 3);
        QCOMPARE(int(visibleConnectionsForProject(ws.connections, ws.projects, projA.id).size()), 2);
        QCOMPARE(int(visibleConnectionsForProject(ws.connections, ws.projects, projB.id).size()), 1);
        QCOMPARE(countConnectionsInProject(ws.connections, projA.id), 1);
        QCOMPARE(countGlobalConnections(ws.connections), 1);

        // Duplicate cA to Global with encrypted secret copy.
        const auto dup = duplicateConnectionToScope(ws, cA.id, ConnectionScope::Global);
        QVERIFY(dup.has_value());
        QVERIFY(dup->id != cA.id);
        QCOMPARE(dup->scope, ConnectionScope::Global);
        QVERIFY(dup->projectId.isEmpty());
        QVERIFY(dup->groupId.isEmpty()); // Incompatible project group cleared.
        QVERIFY(dup->password.isEmpty()); // No plaintext password in profile struct.
        QVERIFY(dup->name != cA.name);
        store.saveWorkspace(ws);
        QVERIFY(store.copyProfileSecrets(cA.id, dup->id));

        ConnectionProfile checkSecret = *dup;
        for (const auto &entry : store.load()) {
            if (entry.id == dup->id)
                checkSecret = entry;
        }
        QCOMPARE(checkSecret.credentialSource, CredentialSource::LocalEncrypted);
        checkSecret.credentialStorePath = sqlitePath;
        loadConnectionSecrets(checkSecret);
        QCOMPARE(checkSecret.password, QStringLiteral("s3cr3t!"));

        // Move cA to Project B -> id preserved, incompatible group cleared.
        QVERIFY(moveConnectionToScope(ws, cA.id, ConnectionScope::Project, projB.id));
        QCOMPARE(ws.connections.at(1).id, QStringLiteral("a1"));
        QCOMPARE(ws.connections.at(1).projectId, projB.id);
        QVERIFY(ws.connections.at(1).groupId.isEmpty());

        // Delete Project B -> MoveToGlobal converts both b1 and a1 to Global.
        const auto deletedGlobal = deleteConnectionProject(ws, projB.id, DeleteProjectMode::MoveToGlobal);
        QVERIFY(deletedGlobal.isEmpty());
        QCOMPARE(countConnectionsInProject(ws.connections, projB.id), 0);
        QCOMPARE(countGlobalConnections(ws.connections), 4);

        // Delete Project A (with a moved connection) -> DeleteConnections returns removed id and clears activeProjectId.
        QVERIFY(moveConnectionToScope(ws, QStringLiteral("b1"), ConnectionScope::Project, projA.id));
        const auto deletedIds = deleteConnectionProject(ws, projA.id, DeleteProjectMode::DeleteConnections);
        QCOMPARE(deletedIds, QStringList{QStringLiteral("b1")});
        QVERIFY(ws.activeProjectId.isEmpty());
    }

    void safetyGuardrailsRoundTripAndEnforcement() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        ProfileStore store(dir.filePath(QStringLiteral("guard.sqlite")));

        WorkspaceProfiles ws;
        auto prod = createConnectionProject(ws, QStringLiteral("Prod Core"), {}, QStringLiteral("prod"), {}, true);
        prod.defaultReadOnly = true;
        prod.lockScopeTransfer = true;
        prod.highlightWindowAccent = true;
        QVERIFY(updateConnectionProject(ws, prod));
        const auto dev = createConnectionProject(ws, QStringLiteral("Dev Sandbox"), {}, QStringLiteral("dev"), {}, true);

        ConnectionProfile cGlobal;
        cGlobal.id = QStringLiteral("g1");
        cGlobal.name = QStringLiteral("Global");
        cGlobal.driver = DatabaseKind::PostgreSQL;

        ConnectionProfile cProd;
        cProd.id = QStringLiteral("p1");
        cProd.name = QStringLiteral("Prod DB");
        cProd.driver = DatabaseKind::MySQL;
        cProd.scope = ConnectionScope::Project;
        cProd.projectId = prod.id;

        ConnectionProfile cDev;
        cDev.id = QStringLiteral("d1");
        cDev.name = QStringLiteral("Dev DB");
        cDev.driver = DatabaseKind::PostgreSQL;
        cDev.scope = ConnectionScope::Project;
        cDev.projectId = dev.id;

        ws.connections = {cGlobal, cProd, cDev};
        ws.activeProjectId = prod.id;
        ws.hasProjectMetadata = true;
        store.saveWorkspace(ws);

        const auto loaded = store.loadWorkspace();
        const auto *matched = findConnectionProjectByIdOrName(loaded.projects, QStringLiteral("prod core"));
        QVERIFY(matched != nullptr);
        QCOMPARE(matched->id, prod.id);
        QCOMPARE(matched->defaultReadOnly, true);
        QCOMPARE(matched->lockScopeTransfer, true);
        QCOMPARE(matched->highlightWindowAccent, true);

        // JSON direct round-trip
        const auto parsedProj = connectionProjectFromJson(connectionProjectJson(*matched));
        QCOMPARE(parsedProj, *matched);

        // Effective read-only: owning project read-only OR active project read-only
        QVERIFY(isConnectionEffectivelyReadOnly(cProd, loaded.projects, {}));
        QVERIFY(isConnectionEffectivelyReadOnly(cGlobal, loaded.projects, prod.id));
        QVERIFY(!isConnectionEffectivelyReadOnly(cGlobal, loaded.projects, dev.id));
        QVERIFY(!isConnectionEffectivelyReadOnly(cDev, loaded.projects, dev.id));

        // Scope transfer lock: move blocked unless override, duplicate always allowed
        QVERIFY(isConnectionScopeTransferLocked(cProd, loaded.projects));
        QVERIFY(!isConnectionScopeTransferLocked(cDev, loaded.projects));
        auto copyWs = loaded;
        QVERIFY(!moveConnectionToScope(copyWs, cProd.id, ConnectionScope::Global));
        QCOMPARE(copyWs.connections.at(1).scope, ConnectionScope::Project);
        const auto dup = duplicateConnectionToScope(copyWs, cProd.id, ConnectionScope::Global);
        QVERIFY(dup.has_value());
        QVERIFY(moveConnectionToScope(copyWs, cProd.id, ConnectionScope::Global, {}, true));
        QCOMPARE(copyWs.connections.at(1).scope, ConnectionScope::Global);
    }

    void teamSyncProjectExportAndImportTargetModes() {
        WorkspaceProfiles ws;
        const auto projA = createConnectionProject(ws, QStringLiteral("Alpha"));
        const auto projB = createConnectionProject(ws, QStringLiteral("Beta"));

        ConnectionProfile cGlobal;
        cGlobal.id = QStringLiteral("g1");
        cGlobal.name = QStringLiteral("Shared");
        cGlobal.driver = DatabaseKind::PostgreSQL;

        ConnectionProfile cA;
        cA.id = QStringLiteral("a1");
        cA.name = QStringLiteral("Alpha DB");
        cA.driver = DatabaseKind::MySQL;
        cA.scope = ConnectionScope::Project;
        cA.projectId = projA.id;

        ConnectionProfile cB;
        cB.id = QStringLiteral("b1");
        cB.name = QStringLiteral("Beta DB");
        cB.driver = DatabaseKind::PostgreSQL;
        cB.scope = ConnectionScope::Project;
        cB.projectId = projB.id;

        ws.connections = {cGlobal, cA, cB};

        QCOMPARE(int(buildTeamConnectionSpecsWithProjects(ws.connections, ws.projects, {}, false).size()), 3);
        QCOMPARE(int(buildTeamConnectionSpecsWithProjects(ws.connections, ws.projects, {}, true).size()), 1);
        const auto specsA = buildTeamConnectionSpecsWithProjects(ws.connections, ws.projects, projA.id, false);
        QCOMPARE(int(specsA.size()), 2);

        TeamWorkspaceBundle bundle;
        bundle.formatVersion = 1;
        bundle.workspaceName = QStringLiteral("Team");
        bundle.projectName = projA.name;
        bundle.connections = specsA;
        const QByteArray bytes = exportTeamBundleJson(bundle);
        QString err;
        const auto decoded = importTeamBundleJson(bytes, &err);
        QVERIFY2(err.isEmpty(), qPrintable(err));
        QCOMPARE(decoded.projectName, projA.name);
        bool sawAlphaSpec = false;
        for (const auto &s : decoded.connections) {
            if (s.id == QLatin1String("a1")) {
                sawAlphaSpec = true;
                QCOMPARE(s.scope, ConnectionScope::Project);
                QCOMPARE(s.projectName, QStringLiteral("Alpha"));
            }
        }
        QVERIFY(sawAlphaSpec);

        // Preserve mode auto-creates missing project "Alpha"
        const auto preserveRes = applyTeamSyncImportWithProjectTarget({}, {}, decoded, QStringLiteral("preserve"));
        QCOMPARE(preserveRes.addedConnections, 2);
        QCOMPARE(preserveRes.createdProjects, 1);
        QCOMPARE(int(preserveRes.projects.size()), 1);
        QCOMPARE(preserveRes.projects.at(0).name, QStringLiteral("Alpha"));

        // Global mode forces all imported connections to Global
        const auto globalRes = applyTeamSyncImportWithProjectTarget({}, {}, decoded, QStringLiteral("global"));
        QCOMPARE(globalRes.addedConnections, 2);
        QCOMPARE(globalRes.createdProjects, 0);
        for (const auto &p : globalRes.profiles) {
            QCOMPARE(p.scope, ConnectionScope::Global);
            QCOMPARE(p.credentialSource, CredentialSource::Prompt);
            QCOMPARE(p.savePassword, false);
        }

        // Explicit target project mode assigns all imported connections to Beta
        const auto targetRes = applyTeamSyncImportWithProjectTarget({}, ws.projects, decoded,
                                                                    QStringLiteral("project"), projB.id);
        QCOMPARE(targetRes.addedConnections, 2);
        for (const auto &p : targetRes.profiles) {
            QCOMPARE(p.scope, ConnectionScope::Project);
            QCOMPARE(p.projectId, projB.id);
        }
    }

    void webWorkbenchProjectEndpointsSerialization() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        ProfileStore store(localStorePath(dir.path()));

        WorkspaceProfiles ws;
        auto projProd = createConnectionProject(ws, QStringLiteral("Prod"), {}, QStringLiteral("prod"), {}, false);
        projProd.defaultReadOnly = true;
        QVERIFY(updateConnectionProject(ws, projProd));
        ws.activeProjectId = projProd.id;

        ConnectionProfile cGlobal;
        cGlobal.id = QStringLiteral("g1");
        cGlobal.name = QStringLiteral("Global");
        cGlobal.driver = DatabaseKind::PostgreSQL;

        ConnectionProfile cProd;
        cProd.id = QStringLiteral("p1");
        cProd.name = QStringLiteral("Prod DB");
        cProd.driver = DatabaseKind::MySQL;
        cProd.scope = ConnectionScope::Project;
        cProd.projectId = projProd.id;

        ws.connections = {cGlobal, cProd};
        ws.hasProjectMetadata = true;
        store.saveWorkspace(ws);

        const QJsonObject summary = serializeWebWorkbenchProjects(dir.path());
        QCOMPARE(summary.value(QStringLiteral("activeProjectId")).toString(), projProd.id);
        QCOMPARE(summary.value(QStringLiteral("globalConnectionCount")).toInt(), 1);
        QCOMPARE(summary.value(QStringLiteral("totalConnectionCount")).toInt(), 2);
        QCOMPARE(summary.value(QStringLiteral("projects")).toArray().size(), 1);

        QCOMPARE(serializeWebWorkbenchConnections(ws.connections, ws.projects, {}, false).size(), 2);
        const auto globalOnly = serializeWebWorkbenchConnections(ws.connections, ws.projects, QStringLiteral("__global__"), false);
        QCOMPARE(globalOnly.size(), 1);
        QCOMPARE(globalOnly.at(0).toObject().value(QStringLiteral("id")).toString(), QStringLiteral("g1"));
        const auto prodOnly = serializeWebWorkbenchConnections(ws.connections, ws.projects, QStringLiteral("Prod"), false);
        QCOMPARE(prodOnly.size(), 1);
        QCOMPARE(prodOnly.at(0).toObject().value(QStringLiteral("id")).toString(), QStringLiteral("p1"));
        QCOMPARE(prodOnly.at(0).toObject().value(QStringLiteral("readOnly")).toBool(), true);
        QCOMPARE(prodOnly.at(0).toObject().value(QStringLiteral("scope")).toString(), QStringLiteral("project"));
        QCOMPARE(prodOnly.at(0).toObject().value(QStringLiteral("projectName")).toString(), QStringLiteral("Prod"));
    }

    void queryHistoryProfileIdsAllowlistFilter() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QueryHistoryStore store(queryHistoryPath(dir.path()));

        auto recordFor = [&](const QString &pid, const QString &sql) {
            QueryHistoryEntry e;
            e.executedAtUtcMs = QDateTime::currentMSecsSinceEpoch();
            e.profileId = pid;
            e.connectionName = pid;
            e.driver = DatabaseKind::PostgreSQL;
            e.sql = sql;
            store.record(std::move(e));
        };
        recordFor(QStringLiteral("p1"), QStringLiteral("SELECT 1"));
        recordFor(QStringLiteral("p2"), QStringLiteral("SELECT 2"));
        recordFor(QStringLiteral("p3"), QStringLiteral("SELECT 3"));

        QueryHistoryFilter emptyAllow;
        emptyAllow.filterByProfileIds = true;
        QVERIFY(store.query(emptyAllow).isEmpty());

        QueryHistoryFilter subset;
        subset.filterByProfileIds = true;
        subset.profileIds = QStringList{QStringLiteral("p1"), QStringLiteral("p3")};
        const auto rows = store.query(subset);
        QCOMPARE(int(rows.size()), 2);
        for (const auto &r : rows)
            QVERIFY(r.profileId == QLatin1String("p1") || r.profileId == QLatin1String("p3"));
    }

    void keymapSwitchProjectHasNoConflicts() {
        for (const auto preset : {KeymapPreset::Default, KeymapPreset::DataGrip, KeymapPreset::VSCode,
                                  KeymapPreset::Navicat, KeymapPreset::Emacs, KeymapPreset::DBeaver}) {
            const auto profile = builtinKeymapProfile(preset);
            bool found = false;
            for (const auto &b : profile.bindings) {
                if (b.actionId == QLatin1String("switchProject")) {
                    found = true;
                    QCOMPARE(b.sequence, QStringLiteral("Ctrl+Shift+P"));
                }
            }
            QVERIFY(found);
            QVERIFY(findShortcutConflicts(profile).isEmpty());
        }
    }
};

QTEST_MAIN(ProjectScopeTest)
#include "project_scope_test.moc"
