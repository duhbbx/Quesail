// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "cancellation.hpp"
#include "database.hpp"

#include <QString>
#include <QStringList>
#include <QVector>

namespace quesail {

struct MariaDbRoleInfo {
    QString roleName;
    QStringList adminGrantees;
    QStringList memberGrantees;
    QStringList grants;
};

struct MariaDbAuthBranch {
    QString plugin;
    bool hasAuthString = false;
    QString detail;
};

struct MariaDbGlobalPrivInfo {
    QString user;
    QString host;
    bool accountLocked = false;
    int passwordLifetimeDays = -1;
    double maxStatementTimeSec = 0.0;
    QVector<MariaDbAuthBranch> authBranches;
};

MariaDbGlobalPrivInfo parseMariaDbGlobalPrivJson(const QString &user,
                                                 const QString &host,
                                                 const QString &privJson);

QString buildMariaDbRoleCreateSql(const QString &roleName,
                                  const QString &adminSpec = {});
QString buildMariaDbDropRoleSql(const QString &roleName);
QString buildMariaDbGrantRoleSql(const QString &roleName,
                                 const QString &granteeUser,
                                 const QString &granteeHost,
                                 bool withAdminOption = false,
                                 bool revoke = false);
QString buildMariaDbSetDefaultRoleSql(const QString &roleNameOrNone,
                                      const QString &user,
                                      const QString &host);
QString buildMariaDbCompositeAuthUserSql(const QString &user,
                                         const QString &host,
                                         const QStringList &plugins,
                                         double maxStatementTimeSec = 0.0,
                                         bool accountLocked = false);

QVector<MariaDbRoleInfo> inspectMariaDbRoles(const ConnectionProfile &profile,
                                             const Cancellation &cancel);
QVector<MariaDbGlobalPrivInfo> inspectMariaDbGlobalPrivAccounts(const ConnectionProfile &profile,
                                                                const Cancellation &cancel);

} // namespace quesail
