// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "system_auth.hpp"
#include "quesail/i18n.hpp"

#import <Foundation/Foundation.h>
#import <LocalAuthentication/LocalAuthentication.h>

#include <QCoreApplication>
#include <QMetaObject>
#include <memory>

namespace quesail::ui {
namespace {

bool canUsePolicy(LAContext *context, LAPolicy policy) {
    NSError *error = nil;
    return [context canEvaluatePolicy:policy error:&error];
}

void dispatchResult(std::function<void(bool, const QString &)> cb,
                    bool succeeded,
                    const QString &error) {
    if (!qApp || !cb)
        return;
    QMetaObject::invokeMethod(qApp, [cb = std::move(cb), succeeded, error]() mutable {
        cb(succeeded, error);
    }, Qt::QueuedConnection);
}

} // namespace

SystemAuthCapabilities querySystemAuthCapabilities() {
    SystemAuthCapabilities caps;
    @autoreleasepool {
        LAContext *context = [[LAContext alloc] init];
        if (canUsePolicy(context, LAPolicyDeviceOwnerAuthenticationWithBiometrics)) {
            caps.available = true;
            caps.biometric = true;
            caps.label = quesail::trText(QStringLiteral("Touch ID 或系统密码"));
        } else if (canUsePolicy(context, LAPolicyDeviceOwnerAuthentication)) {
            caps.available = true;
            caps.biometric = false;
            caps.label = quesail::trText(QStringLiteral("macOS 系统密码"));
        }
#if !__has_feature(objc_arc)
        [context release];
#endif
    }
    return caps;
}

void requestSystemAuthentication(
    QWidget *parentWindow,
    const QString &reason,
    std::function<void(bool succeeded, const QString &error)> callback) {
    Q_UNUSED(parentWindow);
    if (!callback)
        return;

    auto sharedCb = std::make_shared<std::function<void(bool, const QString &)>>(std::move(callback));
    @autoreleasepool {
        LAContext *context = [[LAContext alloc] init];
        LAPolicy policy = LAPolicyDeviceOwnerAuthentication;
        if (!canUsePolicy(context, policy)) {
#if !__has_feature(objc_arc)
            [context release];
#endif
            dispatchResult(*sharedCb, false,
                           quesail::trText(QStringLiteral("当前系统认证不可用，请使用主密码解锁")));
            return;
        }
        NSString *nsReason = [NSString stringWithUTF8String:reason.toUtf8().constData()];
        if (!nsReason)
            nsReason = @"Unlock Quesail";
        [context evaluatePolicy:policy
                localizedReason:nsReason
                          reply:^(BOOL success, NSError *error) {
                              QString errText;
                              if (!success && error) {
                                  if (error.code == LAErrorUserCancel ||
                                      error.code == LAErrorAppCancel ||
                                      error.code == LAErrorSystemCancel) {
                                      errText = quesail::trText(QStringLiteral("已取消系统认证"));
                                  } else {
                                      const char *desc = error.localizedDescription.UTF8String;
                                      errText = desc ? QString::fromUtf8(desc)
                                                     : quesail::trText(QStringLiteral("系统认证未通过"));
                                  }
                              }
                              dispatchResult(*sharedCb, success == YES, errText);
                          }];
#if !__has_feature(objc_arc)
        [context release];
#endif
    }
}

} // namespace quesail::ui
