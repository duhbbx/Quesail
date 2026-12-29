// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

class MainWindow;
class QMenu;

namespace quesail::ui {
class AppLockController;

AppLockController *installMainWindowAppLock(MainWindow *window);
void syncMainWindowAppLock(MainWindow *window);
void appendAppLockMenuActions(QMenu *toolsMenu, MainWindow *window);
void handleMainWindowAppLockShutdown(MainWindow *window);

} // namespace quesail::ui
