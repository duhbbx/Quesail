// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "main_window_app_lock.hpp"

#include "ai_assistant.hpp"
#include "app_lock_controller.hpp"
#include "components.hpp"
#include "main_window.hpp"
#include "quesail/i18n.hpp"
#include "quesail/local_store.hpp"
#include "quesail/secret_store.hpp"

#include <QAction>
#include <QMenu>
#include <QStatusBar>
#include <QToolButton>

namespace quesail::ui {

namespace {
constexpr auto kStatusBtnName = "statusAppLockButton";
}

AppLockController *MainWindowAppLockBridge::install(MainWindow *window) {
    if (!window)
        return nullptr;

    const QString workspace = quesail::localStorePath(window->dataDirectory_);
    auto *controller = new AppLockController(
        window, workspace, toAppLockPolicyConfig(window->preferences_), window);

    controller->setTitleRestoreCallback([window] {
        window->updateWindowTitle();
    });

    controller->setResetSecretsCallback([window, workspace] {
        for (int i = 0; i < int(window->profiles_.size()); ++i) {
            quesail::ConnectionProfile &p = window->profiles_[i];
            if (!p.id.isEmpty())
                quesail::removeConnectionSecrets(p.id);
            p.savePassword = false;
            if (p.credentialSource == quesail::CredentialSource::LocalEncrypted)
                p.credentialSource = quesail::CredentialSource::Prompt;
        }
        try {
            window->store_.save(window->profiles_);
        } catch (const std::exception &) {
        }
        window->aiSessionSecrets_.clear();
        window->preferences_.appLockEnabled = false;
        window->preferences_.appLockOnColdStart = false;
        window->preferences_.appLockSaltHex.clear();
        window->preferences_.appLockHashHex.clear();
        try {
            saveApplicationSettings(workspace, window->preferences_);
        } catch (const std::exception &) {
        }
    });

    QObject::connect(controller, &AppLockController::lockStateChanged, window, [window](bool locked) {
        if (window->aiAssistant_)
            window->aiAssistant_->setAppLocked(locked);
        if (window->status_) {
            if (locked)
                window->status_->setText(quesail::trText(QStringLiteral("工作区已锁定")));
            else
                window->status_->setText(quesail::trText(QStringLiteral("工作区已解锁")));
        }
    });

    if (window->statusBar()) {
        auto *lockBtn = new QToolButton(window->statusBar());
        lockBtn->setObjectName(QLatin1String(kStatusBtnName));
        lockBtn->setAutoRaise(true);
        lockBtn->setDefaultAction(controller->lockAction());
        lockBtn->setVisible(window->preferences_.appLockEnabled &&
                            !window->preferences_.appLockHashHex.isEmpty());
        window->statusBar()->addPermanentWidget(lockBtn);
    }

    if (window->preferences_.appLockEnabled &&
        window->preferences_.appLockOnColdStart &&
        !window->preferences_.appLockHashHex.isEmpty()) {
        controller->lock(QStringLiteral("cold_start"),
                         quesail::trText(QStringLiteral("启动锁定已开启，请输入主密码解锁")));
    }

    return controller;
}

void MainWindowAppLockBridge::sync(MainWindow *window) {
    if (!window || !window->appLock_)
        return;
    window->appLock_->setConfig(toAppLockPolicyConfig(window->preferences_));
    if (window->statusBar()) {
        if (auto *btn = window->statusBar()->findChild<QToolButton *>(QLatin1String(kStatusBtnName))) {
            btn->setVisible(window->preferences_.appLockEnabled &&
                            !window->preferences_.appLockHashHex.isEmpty());
        }
    }
}

void MainWindowAppLockBridge::appendMenuActions(QMenu *toolsMenu, MainWindow *window) {
    if (!toolsMenu || !window || !window->appLock_ || !window->appLock_->lockAction())
        return;
    toolsMenu->addSeparator();
    toolsMenu->addAction(window->appLock_->lockAction());
}

void MainWindowAppLockBridge::handleShutdown(MainWindow *window) {
    if (!window || !window->appLock_)
        return;
    window->appLock_->handleAppExit();
}

AppLockController *installMainWindowAppLock(MainWindow *window) {
    return MainWindowAppLockBridge::install(window);
}
void syncMainWindowAppLock(MainWindow *window) {
    MainWindowAppLockBridge::sync(window);
}
void appendAppLockMenuActions(QMenu *toolsMenu, MainWindow *window) {
    MainWindowAppLockBridge::appendMenuActions(toolsMenu, window);
}
void handleMainWindowAppLockShutdown(MainWindow *window) {
    MainWindowAppLockBridge::handleShutdown(window);
}

} // namespace quesail::ui
