// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "cancellation.hpp"
#include "database_types.hpp"
#include "types.hpp"

#include <QString>

namespace quesail {

enum class ExpiredPasswordStrategy {
    Unsupported = 0,
    Handshake = 1,
    SandboxSql = 2
};

struct ExpiredPasswordSupport {
    bool supported = false;
    ExpiredPasswordStrategy strategy = ExpiredPasswordStrategy::Unsupported;
    QString reason;
};

struct PasswordChangeResult {
    bool succeeded = false;
    bool cancelled = false;
    QString error;
};

bool validateExpiredPasswordInputs(const QString &oldPassword,
                                   const QString &newPassword,
                                   const QString &confirmPassword,
                                   QString *errorOut = nullptr);

ExpiredPasswordSupport detectExpiredPasswordSupport(const ConnectionProfile &profile,
                                                    const QString &errorMessage);

QString buildSandboxExpiredPasswordSql(DatabaseKind kind,
                                       const QString &userName,
                                       const QString &oldPassword,
                                       const QString &newPassword);

PasswordChangeResult changeExpiredDatabasePassword(const ConnectionProfile &profile,
                                                   const QString &oldPassword,
                                                   const QString &newPassword,
                                                   const Cancellation &cancel);

} // namespace quesail
