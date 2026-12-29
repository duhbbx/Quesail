// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "app_lock_controller.hpp"

#include "app_lock_monitor.hpp"
#include "app_lock_overlay.hpp"
#include "components.hpp"
#include "message_dialog.hpp"
#include "quesail/i18n.hpp"
#include "system_auth.hpp"

#include <QAction>
#include <QApplication>
#include <QCoreApplication>
#include <QDateTime>
#include <QEvent>
#include <QKeySequence>
#include <QMainWindow>
#include <QMenuBar>
#include <QMessageBox>
#include <QStackedWidget>
#include <QTimer>
#include <QWidget>

namespace quesail::ui {

namespace {
QKeySequence defaultLockShortcut() {
#ifdef Q_OS_MACOS
    return QKeySequence(Qt::CTRL | Qt::META | Qt::Key_L);
#else
    return QKeySequence(Qt::CTRL | Qt::ALT | Qt::Key_L);
#endif
}

bool isUserActivityEvent(QEvent::Type type) {
    return type == QEvent::MouseButtonPress ||
           type == QEvent::KeyPress ||
           type == QEvent::Wheel ||
           type == QEvent::TouchBegin ||
           type == QEvent::MouseMove;
}

bool isBlockedInteractionEvent(QEvent::Type type) {
    return type == QEvent::KeyPress ||
           type == QEvent::KeyRelease ||
           type == QEvent::Shortcut ||
           type == QEvent::ShortcutOverride ||
           type == QEvent::MouseButtonPress ||
           type == QEvent::MouseButtonRelease ||
           type == QEvent::MouseButtonDblClick ||
           type == QEvent::Wheel ||
           type == QEvent::ContextMenu ||
           type == QEvent::DragEnter ||
           type == QEvent::Drop;
}
} // namespace

AppLockController::AppLockController(QMainWindow *window,
                                     QString workspacePath,
                                     quesail::AppLockPolicyConfig initialConfig,
                                     QObject *parent)
    : QObject(parent),
      window_(window),
      workspacePath_(std::move(workspacePath)),
      config_(std::move(initialConfig)) {
    installOverlayStack();

    lockAction_ = new QAction(
        quickActionIcon(QuickActionIcon::Protection, false),
        quesail::trText(QStringLiteral("锁定工作区")),
        this);
    lockAction_->setObjectName(QStringLiteral("actionLockWorkspace"));
    lockAction_->setShortcut(defaultLockShortcut());
    lockAction_->setShortcutContext(Qt::ApplicationShortcut);
    lockAction_->setEnabled(config_.enabled && !config_.passcodeHashHex.isEmpty());
    connect(lockAction_, &QAction::triggered, this, [this] {
        lock(QStringLiteral("manual"), quesail::trText(QStringLiteral("工作区已手动锁定，请输入主密码解锁")));
    });
    if (window_)
        window_->addAction(lockAction_);

    activityTimer_.start();
    lastActivityMs_ = activityTimer_.elapsed();

    idleTimer_ = new QTimer(this);
    idleTimer_->setInterval(5000);
    connect(idleTimer_, &QTimer::timeout, this, &AppLockController::onIdleTick);
    idleTimer_->start();

    cooldownTimer_ = new QTimer(this);
    cooldownTimer_->setInterval(500);
    connect(cooldownTimer_, &QTimer::timeout, this, &AppLockController::onCooldownTick);

    monitor_ = new AppLockSystemMonitor(this);
    if (window_)
        monitor_->attachWindow(window_);
    connect(monitor_, &AppLockSystemMonitor::screenLocked, this, [this] {
        if (config_.enabled && config_.lockOnScreenLock)
            lock(QStringLiteral("screen_lock"), quesail::trText(QStringLiteral("检测到系统锁屏，已自动锁定工作区")));
    });
    connect(monitor_, &AppLockSystemMonitor::systemWillSleep, this, [this] {
        if (config_.enabled && config_.lockOnSystemSleep)
            lock(QStringLiteral("sleep"), quesail::trText(QStringLiteral("系统进入休眠，已自动锁定工作区")));
    });

    if (qApp)
        qApp->installEventFilter(this);
}

AppLockController::~AppLockController() {
    if (qApp)
        qApp->removeEventFilter(this);
    if (!exitedCleanly_)
        handleAppExit();
}

void AppLockController::installOverlayStack() {
    if (!window_)
        return;
    workspaceWidget_ = window_->takeCentralWidget();
    centralStack_ = new QStackedWidget(window_);
    centralStack_->setObjectName(QStringLiteral("appLockCentralStack"));
    if (workspaceWidget_) {
        workspaceWidget_->setParent(centralStack_);
        centralStack_->addWidget(workspaceWidget_);
    }
    overlay_ = new AppLockOverlay(centralStack_);
    centralStack_->addWidget(overlay_);
    centralStack_->setCurrentIndex(0);
    window_->setCentralWidget(centralStack_);
    if (window_->isVisible())
        centralStack_->show();

    connect(overlay_, &AppLockOverlay::unlockRequested,
            this, &AppLockController::onUnlockPasswordSubmitted);
    connect(overlay_, &AppLockOverlay::systemAuthRequested,
            this, &AppLockController::onSystemAuthRequested);
    connect(overlay_, &AppLockOverlay::forgotPasswordRequested,
            this, &AppLockController::onForgotPasswordRequested);
}

void AppLockController::setConfig(const quesail::AppLockPolicyConfig &config) {
    config_ = config;
    const bool ready = config_.enabled && !config_.passcodeHashHex.isEmpty();
    if (lockAction_)
        lockAction_->setEnabled(ready);
    if (!ready && locked_)
        unlock();
}

void AppLockController::setTitleRestoreCallback(std::function<void()> callback) {
    titleRestoreCallback_ = std::move(callback);
}

void AppLockController::setResetSecretsCallback(std::function<void()> callback) {
    resetSecretsCallback_ = std::move(callback);
}

void AppLockController::lock(const QString &reasonCode, const QString &reasonDisplay) {
    if (!window_ || !centralStack_ || !overlay_ || locked_)
        return;
    if (!config_.enabled || config_.passcodeHashHex.isEmpty())
        return;

    locked_ = true;

    while (QWidget *popup = QApplication::activePopupWidget())
        popup->close();

    hiddenTopLevels_.clear();
    const auto topLevels = QApplication::topLevelWidgets();
    for (int i = 0; i < int(topLevels.size()); ++i) {
        QWidget *top = topLevels.at(i);
        if (!top || top == window_ || !top->isVisible())
            continue;
        hiddenTopLevels_.append(top);
        top->hide();
    }

    if (window_->menuBar())
        window_->menuBar()->setEnabled(false);

    window_->setWindowTitle(quesail::trText(QStringLiteral("Quesail — 已锁定")));

    const SystemAuthCapabilities sysCaps = querySystemAuthCapabilities();
    overlay_->setLockContext(reasonDisplay,
                             config_.pauseMcp,
                             config_.biometricEnabled && sysCaps.available,
                             sysCaps.label);
    const int waitSec = throttle_.remainingWaitSeconds(QDateTime::currentMSecsSinceEpoch());
    overlay_->setCooldownSeconds(waitSec);
    centralStack_->setCurrentWidget(overlay_);
    overlay_->clearAndFocus();

    quesail::WorkspaceAppLockState state;
    state.locked = true;
    state.pauseMcp = config_.pauseMcp;
    state.lockOnColdStart = config_.lockOnColdStart;
    state.ownerPid = QCoreApplication::applicationPid();
    state.reason = reasonCode;
    state.lockedAtIso = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
    try {
        quesail::writeWorkspaceAppLockState(workspacePath_, state);
    } catch (const std::exception &) {
    }

    if (waitSec > 0)
        cooldownTimer_->start();

    emit lockStateChanged(true);
}

void AppLockController::unlock() {
    if (!locked_)
        return;
    locked_ = false;
    systemAuthInFlight_ = false;
    throttle_.recordSuccess();
    cooldownTimer_->stop();

    if (overlay_) {
        overlay_->setCooldownSeconds(0);
        overlay_->setErrorText({});
        overlay_->setSystemAuthBusy(false);
        overlay_->clearAndFocus();
    }
    if (centralStack_)
        centralStack_->setCurrentIndex(0);
    if (window_ && window_->menuBar())
        window_->menuBar()->setEnabled(true);

    for (int i = 0; i < int(hiddenTopLevels_.size()); ++i) {
        if (QWidget *top = hiddenTopLevels_.at(i))
            top->show();
    }
    hiddenTopLevels_.clear();

    if (titleRestoreCallback_)
        titleRestoreCallback_();

    try {
        quesail::clearWorkspaceAppLockState(workspacePath_);
    } catch (const std::exception &) {
    }

    recordUserActivity();
    emit lockStateChanged(false);
}

void AppLockController::handleAppExit() {
    exitedCleanly_ = true;
    if (idleTimer_)
        idleTimer_->stop();
    if (cooldownTimer_)
        cooldownTimer_->stop();
    if (!config_.lockOnColdStart) {
        try {
            quesail::clearWorkspaceAppLockState(workspacePath_);
        } catch (const std::exception &) {
        }
    }
}

void AppLockController::recordUserActivity() {
    if (!activityTimer_.isValid())
        activityTimer_.start();
    lastActivityMs_ = activityTimer_.elapsed();
}

void AppLockController::refreshTheme() {
    if (overlay_)
        overlay_->refreshTheme();
}

bool AppLockController::isEventAllowedWhileLocked(QObject *watched) const {
    if (!watched || !overlay_)
        return false;
    auto *widget = qobject_cast<QWidget *>(watched);
    if (!widget)
        return true;
    if (widget == overlay_ || overlay_->isAncestorOf(widget))
        return true;
    if (QWidget *modal = QApplication::activeModalWidget()) {
        if (modal == widget || modal->isAncestorOf(widget))
            return true;
    }
    return false;
}

bool AppLockController::eventFilter(QObject *watched, QEvent *event) {
    if (!event)
        return false;
    const QEvent::Type type = event->type();
    if (!locked_) {
        if (isUserActivityEvent(type)) {
            const qint64 now = activityTimer_.elapsed();
            if (type != QEvent::MouseMove || (now - lastActivityMs_) >= 1000)
                lastActivityMs_ = now;
        }
        return false;
    }

    if (isBlockedInteractionEvent(type) && !isEventAllowedWhileLocked(watched))
        return true;
    return false;
}

void AppLockController::onUnlockPasswordSubmitted(const QString &passcode) {
    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    const int waitSec = throttle_.remainingWaitSeconds(nowMs);
    if (waitSec > 0) {
        overlay_->setCooldownSeconds(waitSec);
        cooldownTimer_->start();
        return;
    }
    if (quesail::verifyMasterPasscode(config_, passcode)) {
        unlock();
        return;
    }
    const int cooldown = throttle_.recordFailure(nowMs);
    if (cooldown > 0) {
        overlay_->setCooldownSeconds(cooldown);
        cooldownTimer_->start();
    } else {
        overlay_->setErrorText(quesail::trText(QStringLiteral("主密码不正确，请重试")));
        overlay_->passwordInput()->selectAll();
        overlay_->passwordInput()->setFocus();
    }
}

void AppLockController::onSystemAuthRequested() {
    if (!locked_ || systemAuthInFlight_ || !config_.biometricEnabled)
        return;
    systemAuthInFlight_ = true;
    overlay_->setSystemAuthBusy(true);
    overlay_->setErrorText({});

    QPointer<AppLockController> guard(this);
    requestSystemAuthentication(
        window_,
        quesail::trText(QStringLiteral("解锁 Quesail 工作区")),
        [guard](bool succeeded, const QString &error) {
            if (!guard)
                return;
            guard->systemAuthInFlight_ = false;
            if (guard->overlay_)
                guard->overlay_->setSystemAuthBusy(false);
            if (!guard->locked_)
                return;
            if (succeeded) {
                guard->unlock();
            } else if (!error.isEmpty()) {
                guard->overlay_->setErrorText(error);
            }
        });
}

void AppLockController::onForgotPasswordRequested() {
    if (!locked_ || !overlay_)
        return;
    const auto first = MessageDialog::warning(
        overlay_,
        quesail::trText(QStringLiteral("重置主密码")),
        quesail::trText(QStringLiteral("忘记主密码时，重置会清空本地已保存的所有连接密码以防止未授权访问。\n连接配置结构与未保存的 SQL 草稿会保留。\n\n是否继续重置？")),
        QMessageBox::Yes | QMessageBox::Cancel,
        QMessageBox::Cancel);
    if (first != QMessageBox::Yes)
        return;

    const auto second = MessageDialog::warning(
        overlay_,
        quesail::trText(QStringLiteral("二次确认重置")),
        quesail::trText(QStringLiteral("确定要清除全部已保存的本地连接密码并关闭主密码保护吗？")),
        QMessageBox::Yes | QMessageBox::Cancel,
        QMessageBox::Cancel);
    if (second != QMessageBox::Yes)
        return;

    if (resetSecretsCallback_)
        resetSecretsCallback_();

    config_.enabled = false;
    config_.lockOnColdStart = false;
    config_.passcodeSaltHex.clear();
    config_.passcodeHashHex.clear();
    if (lockAction_)
        lockAction_->setEnabled(false);
    emit configChanged(config_);
    unlock();
}

void AppLockController::onIdleTick() {
    if (!config_.enabled || locked_)
        return;
    const qint64 idleSec = qMax<qint64>(0, (activityTimer_.elapsed() - lastActivityMs_) / 1000);
    if (quesail::shouldTriggerAppIdleLock(config_, idleSec, locked_))
        lock(QStringLiteral("idle"), quesail::trText(QStringLiteral("长时间无操作，已自动锁定工作区")));
}

void AppLockController::onCooldownTick() {
    if (!locked_ || !overlay_) {
        cooldownTimer_->stop();
        return;
    }
    const int remaining = throttle_.remainingWaitSeconds(QDateTime::currentMSecsSinceEpoch());
    overlay_->setCooldownSeconds(remaining);
    if (remaining <= 0) {
        cooldownTimer_->stop();
        overlay_->clearAndFocus();
    }
}

} // namespace quesail::ui
