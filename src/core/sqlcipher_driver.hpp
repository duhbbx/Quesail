// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/database.hpp"
#include "quesail/types.hpp"
#include <QString>
#include <memory>

namespace quesail {

QString probeSqlCipherLibraryPath(const QString &customPath = {});
void createSqlCipherDatabaseFile(const QString &absPath,
                                 const QString &passphrase,
                                 int cipherCompatibility,
                                 int kdfIter,
                                 int cipherPageSize,
                                 bool walJournalMode,
                                 bool foreignKeys,
                                 const QString &customLibraryPath = {});
std::unique_ptr<Database> openSqlCipherDatabase(const ConnectionProfile &profile);
QString sqlCipherRekey(const ConnectionProfile &profile,
                       const QString &newPassphrase,
                       const Cancellation &cancel);

} // namespace quesail
