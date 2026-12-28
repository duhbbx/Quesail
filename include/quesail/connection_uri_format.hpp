// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/types.hpp"

namespace quesail {

enum class ConnectionCopyKind {
    ConnectionUrl,
    ConnectionUrlWithPassword,
    JdbcUrl,
    JdbcUrlWithCredentials,
    HostPort,
    PasswordPlaintext,
};

struct ConnectionCopyText {
    QString text;
    bool available = false;
    bool requiresSecret = false;
};

bool connectionSupportsJdbcUrl(const ConnectionProfile &profile);
QString formatConnectionHostPort(const ConnectionProfile &profile);
QString formatConnectionUrl(const ConnectionProfile &profile, bool includePassword);
QString formatConnectionJdbcUrl(const ConnectionProfile &profile, bool includeCredentials);
ConnectionCopyText formatConnectionCopyText(const ConnectionProfile &profile, ConnectionCopyKind kind);

} // namespace quesail
