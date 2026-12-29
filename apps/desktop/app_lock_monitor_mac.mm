// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "app_lock_monitor.hpp"

#import <AppKit/AppKit.h>
#import <Foundation/Foundation.h>

#include <QCoreApplication>
#include <QMetaObject>
#include <QPointer>

namespace quesail::ui {

struct AppLockSystemMonitor::Impl {
    id screenLockObserver = nil;
    id screenSaverObserver = nil;
    id willSleepObserver = nil;
    id resignActiveObserver = nil;
};

AppLockSystemMonitor::AppLockSystemMonitor(QObject *parent)
    : QObject(parent), impl_(std::make_unique<Impl>()) {
    QPointer<AppLockSystemMonitor> guard(this);
    @autoreleasepool {
        NSDistributedNotificationCenter *dist = [NSDistributedNotificationCenter defaultCenter];
        impl_->screenLockObserver = [dist addObserverForName:@"com.apple.screenIsLocked"
                                                      object:nil
                                                       queue:[NSOperationQueue mainQueue]
                                                  usingBlock:^(NSNotification *) {
                                                      if (guard)
                                                          emit guard->screenLocked();
                                                  }];
        impl_->screenSaverObserver = [dist addObserverForName:@"com.apple.screensaver.didstart"
                                                       object:nil
                                                        queue:[NSOperationQueue mainQueue]
                                                   usingBlock:^(NSNotification *) {
                                                       if (guard)
                                                           emit guard->screenLocked();
                                                   }];

        NSNotificationCenter *wsCenter = [[NSWorkspace sharedWorkspace] notificationCenter];
        impl_->willSleepObserver = [wsCenter addObserverForName:NSWorkspaceWillSleepNotification
                                                         object:nil
                                                          queue:[NSOperationQueue mainQueue]
                                                     usingBlock:^(NSNotification *) {
                                                         if (guard)
                                                             emit guard->systemWillSleep();
                                                     }];
        impl_->resignActiveObserver = [wsCenter addObserverForName:NSWorkspaceSessionDidResignActiveNotification
                                                            object:nil
                                                             queue:[NSOperationQueue mainQueue]
                                                        usingBlock:^(NSNotification *) {
                                                            if (guard)
                                                                emit guard->screenLocked();
                                                        }];
#if !__has_feature(objc_arc)
        if (impl_->screenLockObserver) [impl_->screenLockObserver retain];
        if (impl_->screenSaverObserver) [impl_->screenSaverObserver retain];
        if (impl_->willSleepObserver) [impl_->willSleepObserver retain];
        if (impl_->resignActiveObserver) [impl_->resignActiveObserver retain];
#endif
    }
}

AppLockSystemMonitor::~AppLockSystemMonitor() {
    @autoreleasepool {
        NSDistributedNotificationCenter *dist = [NSDistributedNotificationCenter defaultCenter];
        NSNotificationCenter *wsCenter = [[NSWorkspace sharedWorkspace] notificationCenter];
        if (impl_->screenLockObserver) {
            [dist removeObserver:impl_->screenLockObserver];
#if !__has_feature(objc_arc)
            [impl_->screenLockObserver release];
#endif
        }
        if (impl_->screenSaverObserver) {
            [dist removeObserver:impl_->screenSaverObserver];
#if !__has_feature(objc_arc)
            [impl_->screenSaverObserver release];
#endif
        }
        if (impl_->willSleepObserver) {
            [wsCenter removeObserver:impl_->willSleepObserver];
#if !__has_feature(objc_arc)
            [impl_->willSleepObserver release];
#endif
        }
        if (impl_->resignActiveObserver) {
            [wsCenter removeObserver:impl_->resignActiveObserver];
#if !__has_feature(objc_arc)
            [impl_->resignActiveObserver release];
#endif
        }
    }
}

void AppLockSystemMonitor::attachWindow(QWidget *window) {
    Q_UNUSED(window);
}

} // namespace quesail::ui
