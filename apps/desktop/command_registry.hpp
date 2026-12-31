// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "chrome_buttons.hpp"
#include "quesail/agent_access.hpp"

#include <QHash>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QStringList>
#include <QVector>

#include <functional>
#include <optional>

class QAction;
class QMenu;

namespace quesail {
class CapabilityCatalog;
}

namespace quesail::ui {

enum class CommandCategory {
    File,
    Edit,
    View,
    Connection,
    Table,
    Query,
    Tools,
    Governance,
    Advanced,
    Modeling,
    Help,
};

enum class CommandRiskTier {
    ReadOnly,
    Mutating,
    Destructive,
};

struct CommandDescriptor {
    QString id;
    QString actionObjectName;
    QString titleKey;
    QString categoryPath;
    QuickActionIcon icon = QuickActionIcon::Document;
    QString defaultShortcut;
    CommandCategory category = CommandCategory::Tools;
    CommandRiskTier riskTier = CommandRiskTier::ReadOnly;
    bool aiCallable = false;
    std::function<bool()> isEnabled;
    std::function<void()> execute;
};

class CommandRegistry final : public QObject {
    Q_OBJECT

public:
    explicit CommandRegistry(QObject *parent = nullptr);
    ~CommandRegistry() override;

    bool registerCommand(CommandDescriptor descriptor);
    bool unregisterCommand(const QString &id);
    bool contains(const QString &id) const;
    int count() const;

    std::optional<CommandDescriptor> descriptor(const QString &id) const;
    QVector<CommandDescriptor> allCommands() const;
    QVector<CommandDescriptor> commandsByCategory(CommandCategory category) const;
    QVector<CommandDescriptor> aiCallableCommands() const;

    bool isEnabled(const QString &id) const;
    bool execute(const QString &id);

    QAction *bindToMenu(const QString &id, QMenu &menu, QObject *owner = nullptr);
    void syncActionState(const QString &id);
    void syncActionStates();

    void attachCapabilityCatalog(quesail::CapabilityCatalog *catalog);
    quesail::CapabilityCatalog *attachedCapabilityCatalog() const { return attachedCatalog_; }
    quesail::CapabilityCatalog exportCapabilityCatalog() const;
    void exportIntoCapabilityCatalog(quesail::CapabilityCatalog &catalog) const;
    bool evaluateExecutionPolicy(const QString &id,
                                 quesail::AgentPermission permission,
                                 bool requireWriteConfirmation,
                                 bool isProductionConnection,
                                 QString *reasonOut = nullptr) const;

signals:
    void commandRegistered(const QString &id);
    void commandUnregistered(const QString &id);
    void commandExecuted(const QString &id);

private:
    QStringList order_;
    QHash<QString, CommandDescriptor> commands_;
    QHash<QString, QVector<QPointer<QAction>>> boundActions_;
    QVector<QPointer<QMenu>> connectedMenus_;
    quesail::CapabilityCatalog *attachedCatalog_ = nullptr;
};

} // namespace quesail::ui
