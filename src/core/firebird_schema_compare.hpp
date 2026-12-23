// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/cancellation.hpp"
#include "quesail/database.hpp"
#include "quesail/schema_compare.hpp"

#include <QStringList>

namespace quesail {

void appendFirebirdExtendedSchemaDiffs(Database &sourceDb,
                                       Database &targetDb,
                                       const SchemaCompareOptions &options,
                                       const Cancellation &cancel,
                                       SchemaCompareResult &result);

QStringList generateFirebirdExtendedSyncSql(const SchemaCompareResult &result,
                                            const QStringList &selectedObjects,
                                            bool reverseDirection = false);

} // namespace quesail
