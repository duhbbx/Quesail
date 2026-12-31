// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "command_registry.hpp"
#include "quesail/capability_catalog.hpp"

#include <QAction>
#include <QKeySequence>
#include <QMenu>

namespace quesail::ui {

namespace {
void exportOneCommand(const CommandDescriptor &desc, quesail::CapabilityCatalog &catalog);
} // namespace

CommandRegistry::CommandRegistry(QObject *parent)
    : QObject(parent) {}

CommandRegistry::~CommandRegistry() = default;

bool CommandRegistry::registerCommand(CommandDescriptor descriptor) {
    const QString id = descriptor.id.trimmed();
    if (id.isEmpty() || commands_.contains(id))
        return false;
    descriptor.id = id;
    order_.append(id);
    commands_.insert(id, std::move(descriptor));
    if (attachedCatalog_) {
        const auto it = commands_.constFind(id);
        if (it != commands_.constEnd())
            exportOneCommand(it.value(), *attachedCatalog_);
    }
    emit commandRegistered(id);
    return true;
}

bool CommandRegistry::unregisterCommand(const QString &id) {
    const auto it = commands_.find(id);
    if (it == commands_.end())
        return false;
    commands_.erase(it);
    boundActions_.remove(id);
    order_.removeAll(id);
    if (attachedCatalog_)
        attachedCatalog_->unregisterCapability(id);
    emit commandUnregistered(id);
    return true;
}

bool CommandRegistry::contains(const QString &id) const {
    return commands_.contains(id);
}

int CommandRegistry::count() const {
    return int(commands_.size());
}

std::optional<CommandDescriptor> CommandRegistry::descriptor(const QString &id) const {
    const auto it = commands_.constFind(id);
    if (it == commands_.constEnd())
        return std::nullopt;
    return it.value();
}

QVector<CommandDescriptor> CommandRegistry::allCommands() const {
    QVector<CommandDescriptor> result;
    result.reserve(int(order_.size()));
    for (int i = 0; i < int(order_.size()); ++i) {
        const auto it = commands_.constFind(order_.at(i));
        if (it != commands_.constEnd())
            result.append(it.value());
    }
    return result;
}

QVector<CommandDescriptor> CommandRegistry::commandsByCategory(CommandCategory category) const {
    QVector<CommandDescriptor> result;
    for (int i = 0; i < int(order_.size()); ++i) {
        const auto it = commands_.constFind(order_.at(i));
        if (it != commands_.constEnd() && it.value().category == category)
            result.append(it.value());
    }
    return result;
}

QVector<CommandDescriptor> CommandRegistry::aiCallableCommands() const {
    QVector<CommandDescriptor> result;
    for (int i = 0; i < int(order_.size()); ++i) {
        const auto it = commands_.constFind(order_.at(i));
        if (it != commands_.constEnd() && it.value().aiCallable)
            result.append(it.value());
    }
    return result;
}

bool CommandRegistry::isEnabled(const QString &id) const {
    const auto it = commands_.constFind(id);
    if (it == commands_.constEnd())
        return false;
    if (!it.value().isEnabled)
        return true;
    return it.value().isEnabled();
}

bool CommandRegistry::execute(const QString &id) {
    const auto it = commands_.constFind(id);
    if (it == commands_.constEnd() || !it.value().execute)
        return false;
    if (it.value().isEnabled && !it.value().isEnabled())
        return false;
    const auto handler = it.value().execute;
    handler();
    emit commandExecuted(id);
    return true;
}

QAction *CommandRegistry::bindToMenu(const QString &id, QMenu &menu, QObject *owner) {
    const auto it = commands_.constFind(id);
    if (it == commands_.constEnd())
        return nullptr;
    const CommandDescriptor &desc = it.value();
    QAction *action = addIconAction(menu, desc.icon, desc.titleKey);
    action->setObjectName(desc.actionObjectName.isEmpty() ? desc.id : desc.actionObjectName);
    action->setProperty("commandId", desc.id);
    if (!desc.defaultShortcut.isEmpty())
        action->setShortcut(QKeySequence(desc.defaultShortcut));
    action->setEnabled(isEnabled(desc.id));

    QPointer<CommandRegistry> self(this);
    const QString cmdId = desc.id;
    QObject *ctx = owner ? owner : static_cast<QObject *>(this);
    QObject::connect(action, &QAction::triggered, ctx, [self, cmdId] {
        if (self)
            self->execute(cmdId);
    });

    boundActions_[desc.id].append(QPointer<QAction>(action));

    bool alreadyConnected = false;
    for (int i = int(connectedMenus_.size()) - 1; i >= 0; --i) {
        if (!connectedMenus_.at(i)) {
            connectedMenus_.removeAt(i);
            continue;
        }
        if (connectedMenus_.at(i).data() == &menu)
            alreadyConnected = true;
    }
    if (!alreadyConnected) {
        connectedMenus_.append(QPointer<QMenu>(&menu));
        QObject::connect(&menu, &QMenu::aboutToShow, this, [self] {
            if (self)
                self->syncActionStates();
        });
    }

    return action;
}

void CommandRegistry::syncActionState(const QString &id) {
    const auto it = boundActions_.find(id);
    if (it == boundActions_.end())
        return;
    const bool enabled = isEnabled(id);
    auto &actions = it.value();
    for (int i = int(actions.size()) - 1; i >= 0; --i) {
        if (!actions.at(i)) {
            actions.removeAt(i);
            continue;
        }
        actions.at(i)->setEnabled(enabled);
    }
    if (actions.isEmpty())
        boundActions_.erase(it);
}

void CommandRegistry::syncActionStates() {
    const QStringList keys = boundActions_.keys();
    for (int i = 0; i < int(keys.size()); ++i)
        syncActionState(keys.at(i));
}

namespace {

QString commandCategoryKey(CommandCategory category) {
    switch (category) {
    case CommandCategory::File: return QStringLiteral("file");
    case CommandCategory::Edit: return QStringLiteral("edit");
    case CommandCategory::View: return QStringLiteral("view");
    case CommandCategory::Connection: return QStringLiteral("connection");
    case CommandCategory::Table: return QStringLiteral("table");
    case CommandCategory::Query: return QStringLiteral("query");
    case CommandCategory::Tools: return QStringLiteral("tools");
    case CommandCategory::Governance: return QStringLiteral("governance");
    case CommandCategory::Advanced: return QStringLiteral("advanced");
    case CommandCategory::Modeling: return QStringLiteral("modeling");
    case CommandCategory::Help: return QStringLiteral("help");
    }
    return QStringLiteral("tools");
}

quesail::CapabilityRiskTier mapCommandRisk(CommandRiskTier risk) {
    if (risk == CommandRiskTier::Destructive)
        return quesail::CapabilityRiskTier::Destructive;
    if (risk == CommandRiskTier::Mutating)
        return quesail::CapabilityRiskTier::Mutating;
    return quesail::CapabilityRiskTier::ReadOnly;
}

QString commandToolName(const QString &id) {
    QString out = QStringLiteral("quesail_cmd_");
    for (int i = 0; i < id.size(); ++i) {
        const QChar ch = id.at(i);
        out.append(ch.isLetterOrNumber() ? ch.toLower() : QLatin1Char('_'));
    }
    return out;
}

void exportOneCommand(const CommandDescriptor &desc, quesail::CapabilityCatalog &catalog) {
    const quint8 baseSurfaces =
        quesail::capabilitySurfaceMask(quesail::CapabilitySurface::GuiMenu) |
        quesail::capabilitySurfaceMask(quesail::CapabilitySurface::CommandPalette);
    quesail::CapabilitySpec spec;
    spec.id = desc.id;
    spec.toolName = desc.aiCallable ? commandToolName(desc.id) : QString{};
    spec.titleKey = desc.titleKey;
    spec.description = desc.categoryPath.isEmpty()
                           ? desc.titleKey
                           : (desc.categoryPath + QStringLiteral(" / ") + desc.titleKey);
    spec.category = commandCategoryKey(desc.category);
    spec.riskTier = mapCommandRisk(desc.riskTier);
    spec.supportsDryRun = (spec.riskTier == quesail::CapabilityRiskTier::ReadOnly);
    spec.requiresApproval = (spec.riskTier != quesail::CapabilityRiskTier::ReadOnly);
    spec.surfaces = baseSurfaces |
                    (desc.aiCallable
                         ? quesail::capabilitySurfaceMask(quesail::CapabilitySurface::McpAgent)
                         : quint8(0));
    catalog.upsertCapability(std::move(spec));
}

} // namespace

void CommandRegistry::attachCapabilityCatalog(quesail::CapabilityCatalog *catalog) {
    attachedCatalog_ = catalog;
    if (attachedCatalog_)
        exportIntoCapabilityCatalog(*attachedCatalog_);
}

quesail::CapabilityCatalog CommandRegistry::exportCapabilityCatalog() const {
    quesail::CapabilityCatalog catalog;
    exportIntoCapabilityCatalog(catalog);
    return catalog;
}

void CommandRegistry::exportIntoCapabilityCatalog(quesail::CapabilityCatalog &catalog) const {
    for (int i = 0; i < int(order_.size()); ++i) {
        const auto it = commands_.constFind(order_.at(i));
        if (it == commands_.constEnd())
            continue;
        exportOneCommand(it.value(), catalog);
    }
}

bool CommandRegistry::evaluateExecutionPolicy(const QString &id,
                                              quesail::AgentPermission permission,
                                              bool requireWriteConfirmation,
                                              bool isProductionConnection,
                                              QString *reasonOut) const {
    const auto it = commands_.constFind(id);
    if (it == commands_.constEnd()) {
        if (reasonOut)
            *reasonOut = QStringLiteral("Unknown command.");
        return false;
    }
    std::optional<quesail::CapabilitySpec> specOpt;
    if (attachedCatalog_)
        specOpt = attachedCatalog_->find(id);
    quesail::CapabilitySpec spec;
    if (specOpt.has_value()) {
        spec = *specOpt;
    } else {
        spec.id = it.value().id;
        spec.category = commandCategoryKey(it.value().category);
        spec.riskTier = mapCommandRisk(it.value().riskTier);
        spec.requiresApproval = (spec.riskTier != quesail::CapabilityRiskTier::ReadOnly);
    }
    const quesail::CapabilityPolicyDecision decision =
        quesail::CapabilityCatalog::evaluatePolicy(spec, permission, requireWriteConfirmation,
                                                   isProductionConnection);
    if (reasonOut)
        *reasonOut = decision.reason;
    return decision.allowed;
}

} // namespace quesail::ui
