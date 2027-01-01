// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/connection_options.hpp"
#include "quesail/database.hpp"

#include <QString>
#include <memory>

namespace quesail {

bool hasPostgresNativeDriver();
bool hasMySqlNativeDriver();
bool hasSqlServerNativeDriver();
bool hasRedisNativeDriver();
bool hasOracleNativeDriver();

QString resolveMicrosoftOdbcDriver(SqlServerOdbcDriver preferred);

std::unique_ptr<Database> openPostgresNative(const ConnectionProfile &profile);
std::unique_ptr<Database> openMySqlNative(const ConnectionProfile &profile);
std::unique_ptr<Database> openSqlServerNative(const ConnectionProfile &profile);
std::unique_ptr<Database> openRedisNative(const ConnectionProfile &profile);
std::unique_ptr<Database> openOracleNative(const ConnectionProfile &profile);

void changeSqlServerExpiredPasswordDispatch(const ConnectionProfile &profile,
                                            const QString &oldPassword,
                                            const QString &newPassword);
void changeMySqlExpiredPasswordDispatch(const ConnectionProfile &profile,
                                        const QString &oldPassword,
                                        const QString &newPassword);
void changeOracleExpiredPasswordDispatch(const ConnectionProfile &profile,
                                         const QString &oldPassword,
                                         const QString &newPassword);

} // namespace quesail
