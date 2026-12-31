// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "agent_access.hpp"

#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <QVector>

#include <optional>

namespace quesail {

enum class CapabilityRiskTier : quint8 {
    ReadOnly = 0,
    Mutating = 1,
    Destructive = 2,
};

enum class CapabilitySurface : quint8 {
    None = 0,
    GuiMenu = 1 << 0,
    CommandPalette = 1 << 1,
    Cli = 1 << 2,
    McpAgent = 1 << 3,
    Web = 1 << 4,
};

constexpr quint8 capabilitySurfaceMask(CapabilitySurface surface) {
    return static_cast<quint8>(surface);
}

QString capabilityRiskTierKey(CapabilityRiskTier tier);
QStringList capabilitySurfaceKeys(quint8 surfaces);

struct CapabilitySpec {
    QString id;
    QString toolName;
    QString titleKey;
    QString description;
    QString category;
    CapabilityRiskTier riskTier = CapabilityRiskTier::ReadOnly;
    bool supportsDryRun = false;
    bool requiresApproval = false;
    quint8 surfaces = 0;
    QJsonObject inputSchema;

    bool hasSurface(CapabilitySurface surface) const {
        return (surfaces & capabilitySurfaceMask(surface)) != 0;
    }
    QJsonObject toMcpToolDefinition() const;
    QJsonObject toDescriptorJson() const;
};

struct CapabilityPolicyDecision {
    bool allowed = false;
    bool requiresApproval = false;
    QString reason;
};

class CapabilityCatalog {
public:
    CapabilityCatalog() = default;

    static CapabilityCatalog builtinAgentCatalog();

    bool registerCapability(CapabilitySpec spec);
    bool upsertCapability(CapabilitySpec spec);
    bool unregisterCapability(const QString &id);
    bool contains(const QString &id) const;
    int count() const;

    std::optional<CapabilitySpec> find(const QString &id) const;
    std::optional<CapabilitySpec> findByToolName(const QString &toolName) const;
    QVector<CapabilitySpec> allCapabilities() const;
    QVector<CapabilitySpec> filterBySurface(CapabilitySurface surface) const;
    QVector<CapabilitySpec> filterByRisk(CapabilityRiskTier maxRisk) const;
    QVector<CapabilitySpec> filterByCategory(const QString &category) const;

    QJsonArray exportMcpToolDefinitions(bool includeWriteTools = true) const;
    QJsonArray exportCatalogJson() const;

    static CapabilityPolicyDecision evaluatePolicy(const CapabilitySpec &spec,
                                                   AgentPermission permission,
                                                   bool requireWriteConfirmation,
                                                   bool isProductionConnection = false);

private:
    QStringList order_;
    QHash<QString, CapabilitySpec> byId_;
    QHash<QString, QString> idByToolName_;
};

} // namespace quesail
