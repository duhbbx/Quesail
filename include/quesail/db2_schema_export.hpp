// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "background_tasks.hpp"
#include "catalog.hpp"
#include <QPair>
#include <QVector>

namespace quesail {
QString exportDb2SchemaSql(const ConnectionProfile&, const CatalogNode&, const QString& destination,
                           const TaskContext&);
QString db2UserFunctionsCatalogSql(const QString& schema);
struct Db2AuthErrorHint {
    bool nonRetryable = false;
    QString suggestedSecurityMechanism;
    QString remediation;
};
Db2AuthErrorHint diagnoseDb2SecurityServiceError(const QString& errorMessage);
QString formatDb2TimestampValue(const QString& rawTimestamp, int fractionalScale = 6);
QString buildDb2SystemShortNamesCatalogSql(const QString& schema,
                                           const QString& tableName = {});
QString normalizeDb2DecimalColumnType(int precision, int scale);
QVector<QPair<QString, QString>> buildDb2ApplicationNameProperties(
    const QString& appName = QStringLiteral("Quesail"));
QString normalizeDb2JdbcUrl(const QString& rawUrl);
QString buildDb2DirectCatalogSearchSql(const QString& schemaPattern,
                                       const QString& namePattern,
                                       bool includeRoutines = true);
}
