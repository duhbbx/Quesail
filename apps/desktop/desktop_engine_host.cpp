// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "desktop_engine_host.hpp"

#include "command_registry.hpp"

#include <QWidget>

namespace quesail::ui {

DesktopEngineHost::DesktopEngineHost(QObject *parent)
    : QObject(parent),
      engine_(std::make_unique<quesail::QuesailEngine>(quesail::EngineConfig{}, nullptr)) {
    setObjectName(QString::fromLatin1(kObjectName));
}

DesktopEngineHost::~DesktopEngineHost() {
    if (auto *reg = qobject_cast<CommandRegistry *>(attachedRegistry_.data());
        reg && engine_ && reg->attachedCapabilityCatalog() == &engine_->capabilityCatalog()) {
        reg->attachCapabilityCatalog(nullptr);
    }
    if (engine_)
        engine_->stopDaemon();
}

void DesktopEngineHost::attachCommandRegistry(CommandRegistry *registry) {
    if (!registry || attachedRegistry_.data() == registry)
        return;
    attachedRegistry_ = registry;
    registry->attachCapabilityCatalog(&engine_->capabilityCatalog());
}

bool DesktopEngineHost::startDaemonIfConfigured(QString *errorOut) {
    const QString socketPath = qEnvironmentVariable("QUESAIL_DESKTOP_DAEMON_SOCKET").trimmed();
    if (socketPath.isEmpty())
        return true;
    return engine_->startDaemon(socketPath, errorOut);
}

DesktopEngineHost *DesktopEngineHost::ensureForParent(QObject *parent) {
    if (!parent)
        return nullptr;
    if (auto *existing = parent->findChild<DesktopEngineHost *>(QString::fromLatin1(kObjectName)))
        return existing;
    return new DesktopEngineHost(parent);
}

DesktopEngineHost *DesktopEngineHost::forWindow(const QWidget *widget) {
    if (!widget)
        return nullptr;
    const QWidget *cur = widget;
    for (int depth = 0; cur && depth < 8; ++depth) {
        QWidget *top = cur->window();
        if (!top)
            break;
        if (auto *host = top->findChild<DesktopEngineHost *>(QString::fromLatin1(kObjectName)))
            return host;
        cur = top->parentWidget();
    }
    return nullptr;
}

quesail::QuesailEngine *DesktopEngineHost::engineForWindow(const QWidget *widget) {
    DesktopEngineHost *host = forWindow(widget);
    return host ? &host->engine() : nullptr;
}

} // namespace quesail::ui
