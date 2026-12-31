// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

class MainWindow;
class QMenu;

namespace quesail::ui {
class AppLockController;

struct MainWindowAppLockBridge {
    static AppLockController *install(MainWindow *window);
    static void sync(MainWindow *window);
    static void appendMenuActions(QMenu *toolsMenu, MainWindow *window);
    static void handleShutdown(MainWindow *window);
};

AppLockController *installMainWindowAppLock(MainWindow *window);
void syncMainWindowAppLock(MainWindow *window);
void appendAppLockMenuActions(QMenu *toolsMenu, MainWindow *window);
void handleMainWindowAppLockShutdown(MainWindow *window);

} // namespace quesail::ui
