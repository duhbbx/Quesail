// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "background_tasks.hpp"
#include "catalog.hpp"

namespace quesail {
QString exportDuckDbSchemaSql(const ConnectionProfile&, const CatalogNode&, const QString& destination,
                              const TaskContext&, bool withData = false);

struct DuckDbS3EndpointSpec {
    QString secretName;
    QString endpoint;
    QString region;
    bool useSsl = true;
    bool pathStyle = true;
    bool useCredentialChain = true;
};

QString buildDuckDbS3SecretSql(const DuckDbS3EndpointSpec& spec);
bool isDuckDbSpatialGeometryType(const QString& columnTypeName);
QString buildDuckDbGeometryWktProjectionExpr(const QString& columnName,
                                             const QString& columnTypeName);

bool isDuckDbNestedDisplayType(const QString& columnType);
QString buildDuckDbBlobHexProjectionExpr(const QString& columnName,
                                         const QString& columnType);
QString buildDuckDbBulkCopyFromSql(const QString& tableName,
                                   const QString& filePath,
                                   const QString& format = QStringLiteral("auto"));
QString formatDuckDbTimestamptzWithUtcOffset(const QString& rawTimestamp);
bool shouldCloseDuckDbHandleOnDisconnect(const QString& filePath);
QString buildDuckDbAllSchemasCatalogSql(bool includeInternal = false);
QString buildDuckDbGeometryWktAliasedProjectionExpr(const QString& columnName,
                                                  const QString& columnType);
QString buildDuckDbImportParquetSql(const QString& targetTable,
                                    const QString& parquetFilePath,
                                    bool createNewTable = true);
bool shouldResetDuckDbConnectionAfterCancel(const QString& errorText);
QString applyDuckDbDefaultDataViewLimit(const QString& selectSql, int defaultLimit = 1000);
struct DuckDbVersionCapabilities {
    int majorVersion = 0;
    int minorVersion = 0;
    bool isV2OrNewer = false;
    bool supportsVariantType = false;
    bool supportsDuckLake = false;
};
DuckDbVersionCapabilities detectDuckDbVersionCapabilities(const QString& versionString);
bool isDuckDbVariantType(const QString& columnType);
QString buildDuckDbTableCreationFallbackSql(const QString& schema, const QString& tableName);
bool shouldIssueDuckDbInterrupt(bool cancelRequested, qint64 elapsedMs, qint64 timeoutMs);
}
