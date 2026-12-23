// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/connection_options.hpp"
#include "quesail/types.hpp"
#include <QJsonObject>
#include <QString>

namespace quesail {

QJsonObject sqliteConnectionOptionsToJson(const SqliteConnectionOptions &opt);
void readSqliteConnectionOptions(SqliteConnectionOptions &opt, const QJsonObject &obj);
QString validateSqliteConnectionOptions(const ConnectionProfile &profile);
bool sqliteAllowsWalReadConcurrency(const ConnectionProfile &profile);

} // namespace quesail
