// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "background_tasks.hpp"
#include "table_design.hpp"
#include <QPair>
#include <QVector>

namespace quesail {
struct MetadataSnapshot;
struct SourceDefinition;
QString hiveSqlLiteral(QString);
SourceDefinition readHiveSource(Database&, const ConnectionProfile&, const CatalogNode&, const Cancellation&);
QString hiveDefinitionText(Database&, const ConnectionProfile&, const CatalogNode&, const Cancellation&);
TableDefinition readHiveTable(Database&, const ConnectionProfile&, const CatalogNode&, const Cancellation&, bool details);
CatalogResult loadHiveObjectCatalog(Database&, const ConnectionProfile&, const CatalogNode&, const Cancellation&);
MetadataSnapshot collectHiveMetadata(Database&, const ConnectionProfile&, const QString&, const Cancellation&, bool definitions);
QString exportHiveSchema(const ConnectionProfile&, const CatalogNode&, const QString&, const TaskContext&);
QString formatHiveBinaryEditLiteral(const QByteArray& bytes, bool hive4UnhexStyle = true);
QStringList buildHiveAndInceptorRoutineCatalogSqls(const QString& databaseName, bool isInceptor = false);
bool isHiveJdbcUnsupportedOperationError(const QString& errorMessage);
QString buildSparkSql3CatalogTablesSql(const QString& catalogName, const QString& namespaceName);
QVector<QPair<QString, QString>> buildHiveKerberosJdbcOptions(
    const QString& servicePrincipal,
    const QString& krbRealm = {},
    const QString& qop = QStringLiteral("auth"));
QString applyHiveSparkFetchLimitSql(const QString& selectSql, int fetchLimit);
}
