// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/database_types.hpp"

#include <QString>
#include <optional>

namespace quesail::er {

struct ExtReverseQueries {
    QString objects;
    QString columns;
    QString foreignKeys;
    QString indexes;
    QString checks;
    QString viewBodies;
    QString name;
    bool fetchFirst = false;
    bool checksPartial = false;
};

bool supportsExtendedBatchReverse(DatabaseKind kind);

// Returns batched catalog SQL definitions for engines outside the original
// MySQL/PG/Oracle/Dameng/SQLServer/SQLite set.
std::optional<ExtReverseQueries> extendedBatchReverseQueries(DatabaseKind kind,
                                                             const QString &scope,
                                                             bool views);

} // namespace quesail::er
