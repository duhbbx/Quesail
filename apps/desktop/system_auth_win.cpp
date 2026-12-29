// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "system_auth.hpp"
#include "quesail/i18n.hpp"

#include <QCoreApplication>
#include <QMetaObject>
#include <QWidget>
#include <thread>

#include <windows.h>
#include <wincred.h>

namespace quesail::ui {

SystemAuthCapabilities querySystemAuthCapabilities() {
    SystemAuthCapabilities caps;
    caps.available = true;
    caps.biometric = false;
    caps.label = quesail::trText(QStringLiteral("Windows 系统认证"));
    return caps;
}

void requestSystemAuthentication(
    QWidget *parentWindow,
    const QString &reason,
    std::function<void(bool succeeded, const QString &error)> callback) {
    if (!callback)
        return;

    const HWND hwnd = parentWindow ? reinterpret_cast<HWND>(parentWindow->winId()) : nullptr; // native-widget-allow: OS parent HWND required for CredUIPromptForWindowsCredentialsW
    const QString caption = quesail::trText(QStringLiteral("解锁 Quesail"));
    std::thread([hwnd, caption, reason, cb = std::move(callback)]() mutable {
        CREDUI_INFOW info{};
        info.cbSize = sizeof(info);
        info.hwndParent = hwnd;
        info.pszCaptionText = reinterpret_cast<PCWSTR>(caption.utf16());
        info.pszMessageText = reinterpret_cast<PCWSTR>(reason.utf16());

        ULONG authPackage = 0;
        LPVOID outAuthBuffer = nullptr;
        ULONG outAuthBufferSize = 0;
        BOOL save = FALSE;
        const DWORD flags = CREDUIWIN_GENERIC | CREDUIWIN_ENUMERATE_CURRENT_USER;
        const DWORD status = CredUIPromptForWindowsCredentialsW(
            &info, 0, &authPackage, nullptr, 0, &outAuthBuffer, &outAuthBufferSize, &save, flags);

        bool succeeded = false;
        QString errMsg;
        if (status == ERROR_SUCCESS && outAuthBuffer && outAuthBufferSize > 0) {
            WCHAR userBuf[CREDUI_MAX_USERNAME_LENGTH + 1] = {};
            WCHAR domainBuf[CREDUI_MAX_DOMAIN_TARGET_LENGTH + 1] = {};
            WCHAR passBuf[CREDUI_MAX_PASSWORD_LENGTH + 1] = {};
            DWORD userLen = CREDUI_MAX_USERNAME_LENGTH + 1;
            DWORD domainLen = CREDUI_MAX_DOMAIN_TARGET_LENGTH + 1;
            DWORD passLen = CREDUI_MAX_PASSWORD_LENGTH + 1;
            if (CredUnPackAuthenticationBufferW(
                    0, outAuthBuffer, outAuthBufferSize,
                    userBuf, &userLen, domainBuf, &domainLen, passBuf, &passLen)) {
                HANDLE token = nullptr;
                if (LogonUserW(userBuf, domainBuf[0] ? domainBuf : L".", passBuf,
                               LOGON32_LOGON_INTERACTIVE, LOGON32_PROVIDER_DEFAULT, &token)) {
                    succeeded = true;
                    if (token)
                        CloseHandle(token);
                } else {
                    errMsg = quesail::trText(QStringLiteral("系统认证未通过"));
                }
            } else {
                errMsg = quesail::trText(QStringLiteral("无法解析系统凭据"));
            }
            SecureZeroMemory(passBuf, sizeof(passBuf));
            SecureZeroMemory(outAuthBuffer, outAuthBufferSize);
            CoTaskMemFree(outAuthBuffer);
        } else if (status == ERROR_CANCELLED) {
            errMsg = quesail::trText(QStringLiteral("已取消系统认证"));
        } else {
            errMsg = quesail::trText(QStringLiteral("系统认证不可用，请使用主密码解锁"));
        }

        if (qApp) {
            QMetaObject::invokeMethod(qApp, [cb = std::move(cb), succeeded, errMsg]() mutable {
                cb(succeeded, errMsg);
            }, Qt::QueuedConnection);
        }
    }).detach();
}

} // namespace quesail::ui
