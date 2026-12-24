// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/server_accounts.hpp"

#include <QHash>
#include <QString>
#include <QStringList>
#include <QVector>
#include <functional>

class QWidget;

namespace quesail {

QString buildClonePermissionSql(const ConnectionProfile &profile,
                                const ServerPrincipal &source,
                                const QString &targetName,
                                const QStringList &permissionLines);

void openClonePermissionsDialog(QWidget *parent,
                                const ConnectionProfile &profile,
                                const ServerPrincipal &source,
                                const QVector<ServerPrincipal> &allPrincipals,
                                const QStringList &permissionLines);

using AccountDetailsLoader = std::function<void(const ServerPrincipal &, std::function<void(const QStringList &)>)>;

void openAccountPermissionDiffDialog(QWidget *parent,
                                     const ServerPrincipal &current,
                                     const QVector<ServerPrincipal> &allPrincipals,
                                     const QHash<QString, QStringList> &cachedPermissions,
                                     AccountDetailsLoader loadDetails);

using PgRlsSqlExecutor = std::function<void(const QString &sql, std::function<void(const QueryResult &)> done)>;

void openPgRlsManagerDialog(QWidget *parent,
                            const QString &databaseName,
                            const QStringList &schemas,
                            std::function<void(const QString &schema, std::function<void(const QStringList &)>)> loadTables,
                            PgRlsSqlExecutor runSql);

} // namespace quesail
