// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include <QObject>
#include <memory>

class QWidget;

namespace quesail::ui {

/**
 * Listens for OS-level screen lock, screensaver start, session resign, and system sleep/lid-close
 * events and emits Qt signals on the GUI thread.
 */
class AppLockSystemMonitor final : public QObject {
    Q_OBJECT

public:
    explicit AppLockSystemMonitor(QObject *parent = nullptr);
    ~AppLockSystemMonitor() override;

    void attachWindow(QWidget *window);

signals:
    void screenLocked();
    void systemWillSleep();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace quesail::ui
