// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include <QtTest>

#include "quesail/capability_catalog.hpp"

using namespace quesail;

class CapabilityCatalogTest final : public QObject {
    Q_OBJECT

private slots:
    void builtinAgentCatalogCoversAllAgentToolDefinitions() {
        const QJsonArray rawTools = agentToolDefinitions();
        const CapabilityCatalog catalog = CapabilityCatalog::builtinAgentCatalog();
        QCOMPARE(catalog.count(), int(rawTools.size()));
        QVERIFY(catalog.count() > 15);

        const auto query = catalog.find(QStringLiteral("quesail_query"));
        QVERIFY(query.has_value());
        QCOMPARE(query->riskTier, CapabilityRiskTier::ReadOnly);
        QCOMPARE(query->category, QStringLiteral("query"));
        QVERIFY(query->supportsDryRun);
        QVERIFY(!query->requiresApproval);
        QVERIFY(query->hasSurface(CapabilitySurface::McpAgent));
        QVERIFY(query->hasSurface(CapabilitySurface::Cli));
        QVERIFY(!query->inputSchema.isEmpty());

        const auto exec = catalog.find(QStringLiteral("quesail_execute"));
        QVERIFY(exec.has_value());
        QCOMPARE(exec->riskTier, CapabilityRiskTier::Destructive);
        QVERIFY(exec->requiresApproval);
        QVERIFY(exec->supportsDryRun);

        const QJsonArray readOnlyMcp = catalog.exportMcpToolDefinitions(false);
        const QJsonArray allMcp = catalog.exportMcpToolDefinitions(true);
        QVERIFY(int(readOnlyMcp.size()) > 0);
        QVERIFY(int(allMcp.size()) > int(readOnlyMcp.size()));
        for (int i = 0; i < int(readOnlyMcp.size()); ++i) {
            const QString name = readOnlyMcp.at(i).toObject().value(QStringLiteral("name")).toString();
            QVERIFY(!isAgentWriteTool(name));
        }
    }

    void registerUpsertFilterAndUnregister() {
        CapabilityCatalog catalog;
        CapabilitySpec a;
        a.id = QStringLiteral("tools.storage");
        a.toolName = QStringLiteral("quesail_cmd_tools_storage");
        a.titleKey = QStringLiteral("storage");
        a.category = QStringLiteral("governance");
        a.riskTier = CapabilityRiskTier::ReadOnly;
        a.surfaces = capabilitySurfaceMask(CapabilitySurface::GuiMenu) |
                     capabilitySurfaceMask(CapabilitySurface::McpAgent);

        QVERIFY(catalog.registerCapability(a));
        QVERIFY(!catalog.registerCapability(a));
        QCOMPARE(catalog.count(), 1);
        QVERIFY(catalog.findByToolName(QStringLiteral("quesail_cmd_tools_storage")).has_value());

        a.riskTier = CapabilityRiskTier::Mutating;
        a.toolName = QStringLiteral("quesail_cmd_tools_storage_v2");
        QVERIFY(catalog.upsertCapability(a));
        QCOMPARE(catalog.count(), 1);
        QVERIFY(!catalog.findByToolName(QStringLiteral("quesail_cmd_tools_storage")).has_value());
        QVERIFY(catalog.findByToolName(QStringLiteral("quesail_cmd_tools_storage_v2")).has_value());

        QCOMPARE(int(catalog.filterBySurface(CapabilitySurface::McpAgent).size()), 1);
        QCOMPARE(int(catalog.filterBySurface(CapabilitySurface::Web).size()), 0);
        QCOMPARE(int(catalog.filterByRisk(CapabilityRiskTier::ReadOnly).size()), 0);
        QCOMPARE(int(catalog.filterByRisk(CapabilityRiskTier::Mutating).size()), 1);
        QCOMPARE(int(catalog.filterByCategory(QStringLiteral("governance")).size()), 1);
        QCOMPARE(int(catalog.exportCatalogJson().size()), 1);

        QVERIFY(catalog.unregisterCapability(QStringLiteral("tools.storage")));
        QVERIFY(!catalog.unregisterCapability(QStringLiteral("tools.storage")));
        QCOMPARE(catalog.count(), 0);
    }

    void policyEvaluationEnforcesPermissionsAndApproval() {
        CapabilitySpec meta;
        meta.id = QStringLiteral("quesail_objects");
        meta.category = QStringLiteral("metadata");
        meta.riskTier = CapabilityRiskTier::ReadOnly;

        CapabilitySpec query;
        query.id = QStringLiteral("quesail_query");
        query.category = QStringLiteral("query");
        query.riskTier = CapabilityRiskTier::ReadOnly;

        CapabilitySpec mutating;
        mutating.id = QStringLiteral("quesail_insert");
        mutating.category = QStringLiteral("execution");
        mutating.riskTier = CapabilityRiskTier::Mutating;

        CapabilitySpec destructive;
        destructive.id = QStringLiteral("quesail_execute");
        destructive.category = QStringLiteral("execution");
        destructive.riskTier = CapabilityRiskTier::Destructive;
        destructive.requiresApproval = true;

        QVERIFY(!CapabilityCatalog::evaluatePolicy(meta, AgentPermission::Disabled, false).allowed);
        QVERIFY(CapabilityCatalog::evaluatePolicy(meta, AgentPermission::Schema, false).allowed);
        QVERIFY(!CapabilityCatalog::evaluatePolicy(query, AgentPermission::Schema, false).allowed);
        QVERIFY(CapabilityCatalog::evaluatePolicy(query, AgentPermission::ReadOnly, false).allowed);

        QVERIFY(!CapabilityCatalog::evaluatePolicy(mutating, AgentPermission::ReadOnly, false).allowed);
        const auto dwDev = CapabilityCatalog::evaluatePolicy(mutating, AgentPermission::DataWrite, false, false);
        QVERIFY(dwDev.allowed);
        QVERIFY(!dwDev.requiresApproval);
        const auto dwProd = CapabilityCatalog::evaluatePolicy(mutating, AgentPermission::DataWrite, false, true);
        QVERIFY(dwProd.allowed);
        QVERIFY(dwProd.requiresApproval);

        QVERIFY(!CapabilityCatalog::evaluatePolicy(destructive, AgentPermission::DataWrite, false).allowed);
        const auto full = CapabilityCatalog::evaluatePolicy(destructive, AgentPermission::FullAccess, false, false);
        QVERIFY(full.allowed);
        QVERIFY(full.requiresApproval);
    }
};

QTEST_MAIN(CapabilityCatalogTest)
#include "capability_catalog_test.moc"
