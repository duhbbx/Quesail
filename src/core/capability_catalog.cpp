// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/capability_catalog.hpp"

namespace quesail {

namespace {

QString classifyAgentToolCategory(const QString &name) {
    if (name == QLatin1String("quesail_connections") || name == QLatin1String("quesail_server_info"))
        return QStringLiteral("connections");
    if (name == QLatin1String("quesail_catalog") || name == QLatin1String("quesail_schemas") ||
        name == QLatin1String("quesail_objects") || name == QLatin1String("quesail_context") ||
        name == QLatin1String("quesail_describe") || name == QLatin1String("quesail_table_objects") ||
        name == QLatin1String("quesail_ddl") || name == QLatin1String("quesail_dependencies") ||
        name == QLatin1String("quesail_search")) {
        return QStringLiteral("metadata");
    }
    if (name == QLatin1String("quesail_query") || name == QLatin1String("quesail_explain") ||
        name == QLatin1String("quesail_sample") || name == QLatin1String("quesail_select")) {
        return QStringLiteral("query");
    }
    if (name == QLatin1String("quesail_execute"))
        return QStringLiteral("execution");
    if (name.startsWith(QLatin1String("quesail_ssh")))
        return QStringLiteral("ssh");
    if (name.startsWith(QLatin1String("quesail_doc")) || isAgentDocumentWriteTool(name))
        return QStringLiteral("document");
    if (name.startsWith(QLatin1String("quesail_gov")) ||
        name.startsWith(QLatin1String("quesail_audit")) ||
        name.startsWith(QLatin1String("quesail_policy")) ||
        name.startsWith(QLatin1String("quesail_mask"))) {
        return QStringLiteral("governance");
    }
    return QStringLiteral("command");
}

QJsonObject defaultInputSchema() {
    QJsonObject schema;
    schema.insert(QStringLiteral("type"), QStringLiteral("object"));
    schema.insert(QStringLiteral("properties"), QJsonObject{});
    schema.insert(QStringLiteral("additionalProperties"), false);
    return schema;
}

} // namespace

QString capabilityRiskTierKey(CapabilityRiskTier tier) {
    if (tier == CapabilityRiskTier::Destructive)
        return QStringLiteral("destructive");
    if (tier == CapabilityRiskTier::Mutating)
        return QStringLiteral("mutating");
    return QStringLiteral("read_only");
}

QStringList capabilitySurfaceKeys(quint8 surfaces) {
    QStringList out;
    if ((surfaces & capabilitySurfaceMask(CapabilitySurface::GuiMenu)) != 0)
        out.append(QStringLiteral("gui_menu"));
    if ((surfaces & capabilitySurfaceMask(CapabilitySurface::CommandPalette)) != 0)
        out.append(QStringLiteral("command_palette"));
    if ((surfaces & capabilitySurfaceMask(CapabilitySurface::Cli)) != 0)
        out.append(QStringLiteral("cli"));
    if ((surfaces & capabilitySurfaceMask(CapabilitySurface::McpAgent)) != 0)
        out.append(QStringLiteral("mcp_agent"));
    if ((surfaces & capabilitySurfaceMask(CapabilitySurface::Web)) != 0)
        out.append(QStringLiteral("web"));
    return out;
}

QJsonObject CapabilitySpec::toMcpToolDefinition() const {
    QJsonObject annotations;
    annotations.insert(QStringLiteral("readOnlyHint"), riskTier == CapabilityRiskTier::ReadOnly);
    annotations.insert(QStringLiteral("destructiveHint"), riskTier == CapabilityRiskTier::Destructive);
    annotations.insert(QStringLiteral("openWorldHint"), true);

    QJsonObject def;
    def.insert(QStringLiteral("name"), toolName.isEmpty() ? id : toolName);
    def.insert(QStringLiteral("description"), description.isEmpty() ? titleKey : description);
    def.insert(QStringLiteral("annotations"), annotations);
    def.insert(QStringLiteral("inputSchema"), inputSchema.isEmpty() ? defaultInputSchema() : inputSchema);
    return def;
}

QJsonObject CapabilitySpec::toDescriptorJson() const {
    QJsonObject obj;
    obj.insert(QStringLiteral("id"), id);
    if (!toolName.isEmpty())
        obj.insert(QStringLiteral("toolName"), toolName);
    if (!titleKey.isEmpty())
        obj.insert(QStringLiteral("titleKey"), titleKey);
    if (!description.isEmpty())
        obj.insert(QStringLiteral("description"), description);
    if (!category.isEmpty())
        obj.insert(QStringLiteral("category"), category);
    obj.insert(QStringLiteral("riskTier"), capabilityRiskTierKey(riskTier));
    obj.insert(QStringLiteral("supportsDryRun"), supportsDryRun);
    obj.insert(QStringLiteral("requiresApproval"), requiresApproval);
    obj.insert(QStringLiteral("surfaces"), QJsonArray::fromStringList(capabilitySurfaceKeys(surfaces)));
    if (!inputSchema.isEmpty())
        obj.insert(QStringLiteral("inputSchema"), inputSchema);
    return obj;
}

CapabilityCatalog CapabilityCatalog::builtinAgentCatalog() {
    CapabilityCatalog catalog;
    const QJsonArray defs = agentToolDefinitions();
    const quint8 defaultSurfaces =
        capabilitySurfaceMask(CapabilitySurface::McpAgent) |
        capabilitySurfaceMask(CapabilitySurface::Cli);

    for (int i = 0; i < int(defs.size()); ++i) {
        const QJsonObject obj = defs.at(i).toObject();
        const QString name = obj.value(QStringLiteral("name")).toString().trimmed();
        if (name.isEmpty())
            continue;

        CapabilitySpec spec;
        spec.id = name;
        spec.toolName = name;
        spec.titleKey = name;
        spec.description = obj.value(QStringLiteral("description")).toString();
        spec.category = classifyAgentToolCategory(name);
        spec.inputSchema = obj.value(QStringLiteral("inputSchema")).toObject();

        const QJsonObject annotations = obj.value(QStringLiteral("annotations")).toObject();
        if (!isAgentWriteTool(name)) {
            spec.riskTier = CapabilityRiskTier::ReadOnly;
        } else if (annotations.value(QStringLiteral("destructiveHint")).toBool(false) ||
                   name == QLatin1String("quesail_execute")) {
            spec.riskTier = CapabilityRiskTier::Destructive;
        } else {
            spec.riskTier = CapabilityRiskTier::Mutating;
        }

        spec.supportsDryRun = (spec.riskTier == CapabilityRiskTier::ReadOnly ||
                               name == QLatin1String("quesail_explain") ||
                               name == QLatin1String("quesail_execute"));
        spec.requiresApproval = (spec.riskTier != CapabilityRiskTier::ReadOnly);
        spec.surfaces = defaultSurfaces;

        catalog.upsertCapability(std::move(spec));
    }
    return catalog;
}

bool CapabilityCatalog::registerCapability(CapabilitySpec spec) {
    const QString id = spec.id.trimmed();
    if (id.isEmpty() || byId_.contains(id))
        return false;
    spec.id = id;
    spec.toolName = spec.toolName.trimmed();
    order_.append(id);
    if (!spec.toolName.isEmpty())
        idByToolName_.insert(spec.toolName, id);
    byId_.insert(id, std::move(spec));
    return true;
}

bool CapabilityCatalog::upsertCapability(CapabilitySpec spec) {
    const QString id = spec.id.trimmed();
    if (id.isEmpty())
        return false;
    spec.id = id;
    spec.toolName = spec.toolName.trimmed();
    const auto existing = byId_.constFind(id);
    if (existing != byId_.constEnd()) {
        if (!existing.value().toolName.isEmpty())
            idByToolName_.remove(existing.value().toolName);
    } else {
        order_.append(id);
    }
    if (!spec.toolName.isEmpty())
        idByToolName_.insert(spec.toolName, id);
    byId_.insert(id, std::move(spec));
    return true;
}

bool CapabilityCatalog::unregisterCapability(const QString &id) {
    const auto it = byId_.find(id);
    if (it == byId_.end())
        return false;
    if (!it.value().toolName.isEmpty())
        idByToolName_.remove(it.value().toolName);
    byId_.erase(it);
    order_.removeAll(id);
    return true;
}

bool CapabilityCatalog::contains(const QString &id) const {
    return byId_.contains(id);
}

int CapabilityCatalog::count() const {
    return int(byId_.size());
}

std::optional<CapabilitySpec> CapabilityCatalog::find(const QString &id) const {
    const auto it = byId_.constFind(id);
    if (it == byId_.constEnd())
        return std::nullopt;
    return it.value();
}

std::optional<CapabilitySpec> CapabilityCatalog::findByToolName(const QString &toolName) const {
    const auto keyIt = idByToolName_.constFind(toolName.trimmed());
    if (keyIt == idByToolName_.constEnd())
        return std::nullopt;
    return find(keyIt.value());
}

QVector<CapabilitySpec> CapabilityCatalog::allCapabilities() const {
    QVector<CapabilitySpec> out;
    out.reserve(int(order_.size()));
    for (int i = 0; i < int(order_.size()); ++i) {
        const auto it = byId_.constFind(order_.at(i));
        if (it != byId_.constEnd())
            out.append(it.value());
    }
    return out;
}

QVector<CapabilitySpec> CapabilityCatalog::filterBySurface(CapabilitySurface surface) const {
    QVector<CapabilitySpec> out;
    for (int i = 0; i < int(order_.size()); ++i) {
        const auto it = byId_.constFind(order_.at(i));
        if (it != byId_.constEnd() && it.value().hasSurface(surface))
            out.append(it.value());
    }
    return out;
}

QVector<CapabilitySpec> CapabilityCatalog::filterByRisk(CapabilityRiskTier maxRisk) const {
    QVector<CapabilitySpec> out;
    for (int i = 0; i < int(order_.size()); ++i) {
        const auto it = byId_.constFind(order_.at(i));
        if (it != byId_.constEnd() && int(it.value().riskTier) <= int(maxRisk))
            out.append(it.value());
    }
    return out;
}

QVector<CapabilitySpec> CapabilityCatalog::filterByCategory(const QString &category) const {
    QVector<CapabilitySpec> out;
    const QString target = category.trimmed().toLower();
    for (int i = 0; i < int(order_.size()); ++i) {
        const auto it = byId_.constFind(order_.at(i));
        if (it != byId_.constEnd() && it.value().category.toLower() == target)
            out.append(it.value());
    }
    return out;
}

QJsonArray CapabilityCatalog::exportMcpToolDefinitions(bool includeWriteTools) const {
    QJsonArray out;
    for (int i = 0; i < int(order_.size()); ++i) {
        const auto it = byId_.constFind(order_.at(i));
        if (it == byId_.constEnd())
            continue;
        const CapabilitySpec &spec = it.value();
        if (!spec.hasSurface(CapabilitySurface::McpAgent))
            continue;
        if (!includeWriteTools && spec.riskTier != CapabilityRiskTier::ReadOnly)
            continue;
        out.append(spec.toMcpToolDefinition());
    }
    return out;
}

QJsonArray CapabilityCatalog::exportCatalogJson() const {
    QJsonArray out;
    for (int i = 0; i < int(order_.size()); ++i) {
        const auto it = byId_.constFind(order_.at(i));
        if (it != byId_.constEnd())
            out.append(it.value().toDescriptorJson());
    }
    return out;
}

CapabilityPolicyDecision CapabilityCatalog::evaluatePolicy(const CapabilitySpec &spec,
                                                           AgentPermission permission,
                                                           bool requireWriteConfirmation,
                                                           bool isProductionConnection) {
    if (permission <= AgentPermission::Disabled)
        return {false, false, QStringLiteral("Agent access is disabled for this connection.")};

    if (spec.riskTier == CapabilityRiskTier::ReadOnly) {
        const bool isMetadata = (spec.category == QLatin1String("metadata") ||
                                 spec.category == QLatin1String("connections"));
        if (isMetadata && permission >= AgentPermission::Schema)
            return {true, false, {}};
        if (permission >= AgentPermission::ReadOnly)
            return {true, false, {}};
        return {false, false, QStringLiteral("Requires ReadOnly permission or higher.")};
    }

    if (spec.riskTier == CapabilityRiskTier::Mutating) {
        if (permission < AgentPermission::DataWrite)
            return {false, false, QStringLiteral("Requires DataWrite permission or higher.")};
        const bool approval = spec.requiresApproval || requireWriteConfirmation || isProductionConnection;
        return {true, approval, {}};
    }

    if (permission < AgentPermission::FullAccess)
        return {false, false, QStringLiteral("Requires FullAccess permission.")};
    const bool approval = spec.requiresApproval || requireWriteConfirmation || isProductionConnection;
    return {true, approval, {}};
}

} // namespace quesail
