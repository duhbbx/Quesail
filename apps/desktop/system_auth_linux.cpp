// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "system_auth.hpp"
#include "quesail/i18n.hpp"

namespace quesail::ui {

SystemAuthCapabilities querySystemAuthCapabilities() {
    SystemAuthCapabilities caps;
    caps.available = false;
    caps.biometric = false;
    return caps;
}

void requestSystemAuthentication(
    QWidget *parentWindow,
    const QString &reason,
    std::function<void(bool succeeded, const QString &error)> callback) {
    Q_UNUSED(parentWindow);
    Q_UNUSED(reason);
    if (callback)
        callback(false, quesail::trText(QStringLiteral("当前平台未提供系统快捷认证，请使用主密码解锁")));
}

} // namespace quesail::ui
