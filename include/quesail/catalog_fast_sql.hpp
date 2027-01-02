// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/database_types.hpp"
#include <QString>

namespace quesail {

struct CatalogFastSqlRequest {
    DatabaseKind driver = DatabaseKind::Unknown;
    QString kind;
    QString databaseLiteral;
    QString schemaLiteral;
    QString extraWhere;
    QString cursorName;
    QString prefixFilter;
    int limit = 1000;
    bool lightweight = false;
    bool includeTableStats = false;
    bool pgTimescaleHypertable = false;
    bool pgExcludeChildPartitions = false;
    bool pgDistinctHighGo = false;
    bool oracleIncludeObjectId = false;
    bool oracleIncludeStatus = false;
    QString oracleExtraWhere;
};

QString buildFastMySqlTablesSql(const CatalogFastSqlRequest &req);
QString buildFastPostgresRelationsSql(const CatalogFastSqlRequest &req);
QString buildFastSqlServerTablesSql(const CatalogFastSqlRequest &req);
QString buildFastOracleRelationsSql(const CatalogFastSqlRequest &req);
bool supportsFastCatalogPrefixPushdown(DatabaseKind driver, const QString &folderKind);

} // namespace quesail
