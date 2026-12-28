// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/types.hpp"

#include <QString>
#include <QVector>

namespace quesail {

struct SqlDialectChoice {
    QString key;   // Empty means "auto / from URL".
    QString label; // Source Simplified Chinese or proper dialect name.
};

// Returns true for gateway/multi-dialect database kinds that allow users to
// choose the effective SQL dialect on connection settings and query toolbars.
bool supportsUserDialectSelection(DatabaseKind kind);

// Available dialect choices for a multi-dialect kind, starting with empty "auto".
QVector<SqlDialectChoice> availableDialectChoices(DatabaseKind kind);

// Display label for a dialect override key (empty returns the auto label).
QString dialectChoiceLabel(DatabaseKind kind, const QString &key);

// Maps a canonical dialect override key (e.g. "sparksql", "doris") to the
// Kyuubi engine name ("SPARK_SQL", "HIVE_SQL", "FLINK_SQL", "TRINO", "JDBC").
QString kyuubiEngineForDialectOverride(const QString &overrideKey);

// Maps a Kyuubi engine type (+ optional jdbc type) to a canonical override key.
QString kyuubiDialectKeyFromEngine(const QString &engineType, const QString &jdbcType = {});

// Effective display label for the connection's SQL dialect.
QString resolvedDialectLabel(const ConnectionProfile &profile);

// Returns a copy of profile with sqlDialectOverride applied when non-empty.
ConnectionProfile profileWithSqlDialectOverride(const ConnectionProfile &profile,
                                                  const QString &overrideKey);

} // namespace quesail
