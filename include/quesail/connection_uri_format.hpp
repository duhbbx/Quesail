// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/types.hpp"

namespace quesail {

struct CatalogNode;

enum class ConnectionCopyKind {
    ConnectionUrl,
    ConnectionUrlWithPassword,
    JdbcUrl,
    JdbcUrlWithCredentials,
    HostPort,
    PasswordPlaintext,
};

struct ConnectionCopyScope {
    QString database;
    QString schema;
};

struct ConnectionCopyText {
    QString text;
    bool available = false;
    bool requiresSecret = false;
};

ConnectionCopyScope connectionCopyScopeForNode(const ConnectionProfile &profile, const CatalogNode &node);
bool connectionSupportsJdbcUrl(const ConnectionProfile &profile);
QString formatConnectionHostPort(const ConnectionProfile &profile);
QString formatConnectionUrl(const ConnectionProfile &profile, bool includePassword,
                            const ConnectionCopyScope &scope = {});
QString formatConnectionJdbcUrl(const ConnectionProfile &profile, bool includeCredentials,
                                const ConnectionCopyScope &scope = {});
ConnectionCopyText formatConnectionCopyText(const ConnectionProfile &profile, ConnectionCopyKind kind,
                                            const ConnectionCopyScope &scope = {});

} // namespace quesail
