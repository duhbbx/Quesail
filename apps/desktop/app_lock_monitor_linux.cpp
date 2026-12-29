// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "app_lock_monitor.hpp"

#include <QWidget>

namespace quesail::ui {

struct AppLockSystemMonitor::Impl {};

AppLockSystemMonitor::AppLockSystemMonitor(QObject *parent)
    : QObject(parent), impl_(std::make_unique<Impl>()) {}

AppLockSystemMonitor::~AppLockSystemMonitor() = default;

void AppLockSystemMonitor::attachWindow(QWidget *window) {
    Q_UNUSED(window);
}

} // namespace quesail::ui
