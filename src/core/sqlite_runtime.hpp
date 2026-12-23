// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/types.hpp"
#include <QString>

struct sqlite3;

namespace quesail {

QString resolveSqliteOpenTarget(const ConnectionProfile &profile, int *outFlags);
void checkUnencryptedHeaderOrThrow(const ConnectionProfile &profile);
void configureSqliteConnectionSession(sqlite3 *db, const ConnectionProfile &profile);

} // namespace quesail
