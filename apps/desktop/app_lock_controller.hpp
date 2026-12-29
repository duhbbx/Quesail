// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/app_lock.hpp"

#include <QElapsedTimer>
#include <QObject>
#include <QPointer>
#include <QVector>
#include <functional>

class QAction;
class QMainWindow;
class QStackedWidget;
class QTimer;
class QWidget;

namespace quesail::ui {

class AppLockOverlay;
class AppLockSystemMonitor;

/**
 * Coordinates workspace locking across all top-level windows, idle detection, OS screen-lock
 * and sleep triggers, brute-force backoff, biometric/system authentication, cross-process MCP
 * pause state, and forgot-password reset.
 */
class AppLockController final : public QObject {
    Q_OBJECT

public:
    AppLockController(QMainWindow *window,
                      QString workspacePath,
                      quesail::AppLockPolicyConfig initialConfig,
                      QObject *parent = nullptr);
    ~AppLockController() override;

    void setConfig(const quesail::AppLockPolicyConfig &config);
    const quesail::AppLockPolicyConfig &config() const { return config_; }

    void setTitleRestoreCallback(std::function<void()> callback);
    void setResetSecretsCallback(std::function<void()> callback);

    bool isLocked() const { return locked_; }
    QAction *lockAction() const { return lockAction_; }
    AppLockOverlay *overlay() const { return overlay_; }

    void lock(const QString &reasonCode = QStringLiteral("manual"),
              const QString &reasonDisplay = {});
    void unlock();
    void handleAppExit();
    void recordUserActivity();
    void refreshTheme();

signals:
    void lockStateChanged(bool locked);
    void configChanged(const quesail::AppLockPolicyConfig &config);

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    void installOverlayStack();
    void onUnlockPasswordSubmitted(const QString &passcode);
    void onSystemAuthRequested();
    void onForgotPasswordRequested();
    void onIdleTick();
    void onCooldownTick();
    bool isEventAllowedWhileLocked(QObject *watched) const;

    QPointer<QMainWindow> window_;
    QString workspacePath_;
    quesail::AppLockPolicyConfig config_;
    quesail::AppLockThrottle throttle_;
    QStackedWidget *centralStack_ = nullptr;
    QWidget *workspaceWidget_ = nullptr;
    AppLockOverlay *overlay_ = nullptr;
    AppLockSystemMonitor *monitor_ = nullptr;
    QAction *lockAction_ = nullptr;
    QTimer *idleTimer_ = nullptr;
    QTimer *cooldownTimer_ = nullptr;
    QElapsedTimer activityTimer_;
    qint64 lastActivityMs_ = 0;
    bool locked_ = false;
    bool systemAuthInFlight_ = false;
    bool exitedCleanly_ = false;
    QVector<QPointer<QWidget>> hiddenTopLevels_;
    std::function<void()> titleRestoreCallback_;
    std::function<void()> resetSecretsCallback_;
};

} // namespace quesail::ui
