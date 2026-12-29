// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include <QString>
#include <functional>

class QWidget;

namespace quesail::ui {

struct SystemAuthCapabilities {
    bool available = false;
    bool biometric = false;
    QString label;
};

SystemAuthCapabilities querySystemAuthCapabilities();

/**
 * Prompts the OS owner authentication mechanism (Touch ID / macOS login password,
 * Windows Hello / Windows credentials) asynchronously and invokes `callback` on the
 * Qt GUI thread.
 */
void requestSystemAuthentication(
    QWidget *parentWindow,
    const QString &reason,
    std::function<void(bool succeeded, const QString &error)> callback);

} // namespace quesail::ui
