// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/quesail_engine.hpp"

#include <QObject>
#include <QPointer>
#include <QString>

#include <memory>

class QWidget;

namespace quesail::ui {

class CommandRegistry;

/**
 * In-process desktop host converging MainWindow's shared SemanticGraph,
 * CapabilityCatalog (bound to CommandRegistry), ChangePlan pipeline, and
 * structured EngineEvent bus under one QuesailEngine facade.
 *
 * Zero changes to MainWindow header (ADR-0007): attached as a QObject child
 * and discovered via DesktopEngineHost::forWindow(widget).
 */
class DesktopEngineHost final : public QObject {
    Q_OBJECT

public:
    explicit DesktopEngineHost(QObject *parent = nullptr);
    ~DesktopEngineHost() override;

    quesail::QuesailEngine &engine() { return *engine_; }
    const quesail::QuesailEngine &engine() const { return *engine_; }

    void attachCommandRegistry(CommandRegistry *registry);
    bool startDaemonIfConfigured(QString *errorOut = nullptr);

    static DesktopEngineHost *ensureForParent(QObject *parent);
    static DesktopEngineHost *forWindow(const QWidget *widget);
    static quesail::QuesailEngine *engineForWindow(const QWidget *widget);

    static constexpr const char *kObjectName = "desktopQuesailEngineHost";

private:
    std::unique_ptr<quesail::QuesailEngine> engine_;
    QPointer<QObject> attachedRegistry_;
};

} // namespace quesail::ui
