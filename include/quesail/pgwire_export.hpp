// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once
#include "background_tasks.hpp"
#include "catalog.hpp"
#include <optional>

class QIODevice;

namespace quesail {
struct PostgresLogicalExportOptions {
    bool includeSequences = true;
    bool includeViews = true;
    bool includeFunctions = true;
};
QStringList pgwireDumpArguments(DatabaseKind, const CatalogNode& scope, bool withData);
QString buildPostgresSequenceDdl(const QString& schema, const QString& name,
                                 qint64 startValue, qint64 incrementBy,
                                 std::optional<qint64> minValue, std::optional<qint64> maxValue,
                                 qint64 cacheSize, bool cycle);
QString exportPostgresSchemaObjectsSql(Database& db, const QString& schema,
                                       const PostgresLogicalExportOptions& options,
                                       const Cancellation& cancel);
QString exportPgwireSql(const ConnectionProfile&, const CatalogNode&, const QString& destination,
                        const TaskContext&, bool withData);
QString exportTimescaleSql(const ConnectionProfile&, const CatalogNode&, const QString& destination,
                            const TaskContext&, bool withData);
QString normalizePgGetTabledefDdl(const QString& rawDdl);
QString buildPgwirePureSqlHeader(DatabaseKind driver, const CatalogNode& scope, bool withData,
                                 const QString& fallbackReason = {});
bool shouldFallbackToPgwirePureSql(const ConnectionProfile& profile, const QString& cliExecutable,
                                   const QString& configuredEnvVarValue, QString* reasonOut = nullptr);
QString exportPgwirePureSql(Database& db, const ConnectionProfile& profile, const CatalogNode& scope,
                            QIODevice& out, const TaskContext& task, bool withData,
                            const QString& fallbackReason = {});
QString exportPgwirePureSqlToFile(const ConnectionProfile& profile, const CatalogNode& scope,
                                  const QString& destination, const TaskContext& task, bool withData,
                                  const QString& fallbackReason = {});
QString sanitizePgDumpForOpenGauss(const QString& pgDumpSql, QStringList* notes = nullptr);
bool isTdsqlPgServerVersion(const QString& serverVersion);
QString pgwirePrimaryKeyColumnsQuerySql(const QString& schema,
                                         const QString& table,
                                         bool pg10Compatible = true);
struct DumpBinaryCheck {
    bool executable = false;
    QString resolvedPath;
    QString error;
};
DumpBinaryCheck validateDumpExecutablePath(const QString& binaryPath);
QString buildPostgresCopyFromStdinSql(const QString& schema,
                                    const QString& tableName,
                                    const QStringList& mappedColumns,
                                    bool csvFormat = true,
                                    bool header = false,
                                    QChar delimiter = QLatin1Char(','));
struct PostgresCopyJsonPlan {
    bool supported = false;
    QString sql;
    QString error;
};
PostgresCopyJsonPlan buildPostgresCopyToJsonSql(const QString& schema,
                                                const QString& tableName,
                                                int pgMajorVersion = 19,
                                                bool forceArray = false,
                                                const QStringList& columns = {});

QStringList buildPgDumpSelectedTableArgs(const QStringList& qualifiedTables,
                                         const QStringList& excludedTables = {});

struct SeparateDumpFileEntry {
    QString tableName;
    QString filePath;
};

QVector<SeparateDumpFileEntry> planSeparateTableDumpFiles(const QString& outputDir,
                                                          const QStringList& tableNames,
                                                          const QString& extension = QStringLiteral("sql"));

struct PgDumpVersionCompatibility {
    bool compatible = false;
    bool warningOnly = false;
    QString message;
};

PgDumpVersionCompatibility validatePgDumpVersionCompatibility(int clientMajor, int serverMajor);
QStringList candidateLocalClientBinaryDirs(const QString& toolName,
                                         const QString& osFamily = {},
                                         const QString& cpuArch = {});

QString buildPostgresUniqueConstraintDdl(const QString& schema,
                                         const QString& tableName,
                                         const QString& constraintName,
                                         const QStringList& columns);
QStringList buildPgDumpWholeDatabaseArgs(const QString& databaseName,
                                         const QString& formatFlag = QStringLiteral("c"),
                                         bool cleanBeforeRestore = false);
QString buildDeterministicPagedExportOrderBy(const QStringList& primaryKeyColumns,
                                             const QString& fallbackOrderColumn = {});
QString buildPostgresTableConstraintsCatalogSql(const QString& schemaName, const QString& tableName);
QString quoteKingbaseQualifiedObjectName(const QString& schemaName, const QString& objectName);
QString formatKingbaseExtendedTypeName(const QString& rawTypeName);
QString buildKingbaseV8R6SchemaObjectsUnionSql(const QString& schemaName);
bool isPgVectorExtensionType(const QString& typeName);
QString formatPostgresTablePrivilegeGrantDdl(const QString& schema,
                                             const QString& table,
                                             const QString& grantee,
                                             const QStringList& privileges,
                                             int serverMajorVersion = 17,
                                             bool withGrantOption = false);
QString formatPostgresRoleConnectionLimitClause(int connectionLimit);
QString formatPostgresDefaultPrivilegesDdl(const QString& forRole,
                                           const QString& schema,
                                           const QString& objectClass,
                                           const QStringList& privileges,
                                           const QString& grantee);
QString buildPostgresPartitionListRefreshSql(const QString& schema,
                                             const QString& parentTable,
                                             bool tolerantOfMissingParent = true);
QString buildGaussDbColumnMetadataFallbackSql(const QString& schema, const QString& tableName);
QString buildKingbaseTableAndColumnCommentsSql(const QString& schema,
                                             const QString& tableName,
                                             bool preferSysCatalog = false);
}
