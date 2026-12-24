// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "database_types.hpp"

#include <QString>
#include <QVector>

namespace quesail {

struct MariaDbOracleMigrationFinding {
    QString category; // "native", "convertible", "manual"
    QString severity; // "info", "warning", "error"
    QString construct;
    QString recommendation;
};

struct MariaDbOracleMigrationReport {
    int compatibilityScore = 100;
    int nativeCount = 0;
    int convertibleCount = 0;
    int manualReviewCount = 0;
    QVector<MariaDbOracleMigrationFinding> findings;
    QString rewrittenSql;
};

struct MariaDbTypeMappingResult {
    QString targetType;
    QString note;
    bool lossless = true;
};

MariaDbOracleMigrationReport assessOracleToMariaDbOracleMode(const QString &oracleSql);
MariaDbOracleMigrationReport assessMySql8ToMariaDbCompatibility(const QString &sql);

MariaDbTypeMappingResult mapTypeToMariaDb(DatabaseKind sourceKind,
                                          const QString &sourceType,
                                          int mariaDbMajor = 11,
                                          int mariaDbMinor = 8);
MariaDbTypeMappingResult mapMariaDbTypeToTarget(const QString &mariaDbType,
                                                DatabaseKind targetKind);

QString rewriteSqlForMariaDbTarget(DatabaseKind sourceKind, const QString &sql);

} // namespace quesail
