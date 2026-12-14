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
}
