// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once
#include "source_design.hpp"

namespace quesail {
QString redshiftCurrentDatabase(Database&, const QString& expected, const Cancellation&);
CatalogResult loadRedshiftRelations(Database&, const CatalogNode&, const Cancellation&);
SourceDefinition readRedshiftView(Database&, const ConnectionProfile&, const CatalogNode&, const Cancellation&);
QString buildRedshiftExternalSchemasSql(const QString& database = {});
QString buildRedshiftExternalTablesSql(const QString& schemaName);
QString buildRedshiftDatasharesCatalogSql(bool inboundOnly = false);
QString buildRedshiftTablesFallbackSql(const QString& schemaName,
                                       bool hasSvvTableInfoPrivilege = false);
QString buildRedshiftExternalColumnsSql(const QString& schemaName,
                                        const QString& tableName);
QString buildRedshiftSetDefaultSchemaSql(const QString& schemaName,
                                         bool includePublicFallback = true);
QString buildRedshiftExternalTablesTreeSql(const QString& schemaName = {});
QString buildRedshiftMaterializedViewsSql(const QString& schemaName);
QString buildRedshiftDropMaterializedViewSql(const QString& schemaName,
                                             const QString& viewName,
                                             bool ifExists = true,
                                             bool cascade = false);
QString formatRedshiftExtendedColumnType(const QString& rawTypeName);
QString buildRedshiftDatabaseIsolatedSchemasSql(const QString& databaseName = {});
bool isRedshiftSvvTableInfoPermissionError(const QString& errorText);
QString buildRedshiftTableInfoFallbackSql(const QString& schema);
QString buildRedshiftTableCreateFallbackSql(const QString& schema, const QString& tableName);
QString validateRedshiftAuthOptions(const QString& authMode,
                                    const QString& region,
                                    const QString& clusterOrWorkgroup);
}
