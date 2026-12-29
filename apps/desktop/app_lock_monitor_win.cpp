// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "app_lock_monitor.hpp"

#include <QAbstractNativeEventFilter>
#include <QCoreApplication>
#include <QPointer>
#include <QWidget>

#include <windows.h>
#include <wtsapi32.h>

namespace quesail::ui {

namespace {
class WinLockEventFilter final : public QAbstractNativeEventFilter {
public:
    explicit WinLockEventFilter(AppLockSystemMonitor *owner) : owner_(owner) {}

#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    bool nativeEventFilter(const QByteArray &eventType, void *message, qintptr *) override {
#else
    bool nativeEventFilter(const QByteArray &eventType, void *message, long *) override {
#endif
        if (!owner_ || (eventType != "windows_generic_MSG" && eventType != "windows_dispatcher_MSG"))
            return false;
        const auto *msg = static_cast<const MSG *>(message);
        if (!msg)
            return false;
        if (msg->message == WM_WTSSESSION_CHANGE) {
            if (msg->wParam == WTS_SESSION_LOCK || msg->wParam == WTS_CONSOLE_DISCONNECT)
                emit owner_->screenLocked();
        } else if (msg->message == WM_POWERBROADCAST) {
            if (msg->wParam == PBT_APMSUSPEND)
                emit owner_->systemWillSleep();
        }
        return false;
    }

private:
    QPointer<AppLockSystemMonitor> owner_;
};
} // namespace

struct AppLockSystemMonitor::Impl {
    std::unique_ptr<WinLockEventFilter> filter;
    HWND registeredHwnd = nullptr;
};

AppLockSystemMonitor::AppLockSystemMonitor(QObject *parent)
    : QObject(parent), impl_(std::make_unique<Impl>()) {
    impl_->filter = std::make_unique<WinLockEventFilter>(this);
    if (qApp)
        qApp->installNativeEventFilter(impl_->filter.get());
}

AppLockSystemMonitor::~AppLockSystemMonitor() {
    if (impl_->registeredHwnd)
        WTSUnRegisterSessionNotification(impl_->registeredHwnd);
    if (qApp && impl_->filter)
        qApp->removeNativeEventFilter(impl_->filter.get());
}

void AppLockSystemMonitor::attachWindow(QWidget *window) {
    if (!window)
        return;
    const HWND hwnd = reinterpret_cast<HWND>(window->winId()); // native-widget-allow: OS HWND required for WTSRegisterSessionNotification
    if (impl_->registeredHwnd == hwnd)
        return;
    if (impl_->registeredHwnd)
        WTSUnRegisterSessionNotification(impl_->registeredHwnd);
    if (WTSRegisterSessionNotification(hwnd, NOTIFY_FOR_THIS_SESSION))
        impl_->registeredHwnd = hwnd;
    else
        impl_->registeredHwnd = nullptr;
}

} // namespace quesail::ui
