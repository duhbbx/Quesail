// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "background_tasks.hpp"
#include "catalog.hpp"

class QIODevice;

namespace quesail {
struct TableDefinition;
QStringList readOracleTableDdl(Database&, const TableDefinition&, const Cancellation&);
void writeOracleSchemaSql(Database&, const QString& owner, QIODevice&, const TaskContext&, bool withData);
qint64 writeOracleTableInsertSql(Database&, const QString& owner, const QString& table, const TaskContext&,
                                const std::function<void(const QByteArray&)>& write);
QString exportOracleSchemaSql(const ConnectionProfile&, const CatalogNode&, const QString& destination,
                              const TaskContext&, bool withData = false);
QStringList buildOracleExpdpArguments(const QString& schema,
                                      const QString& directoryObject,
                                      const QString& dumpFile,
                                      const QString& logFile = {},
                                      int parallel = 1,
                                      bool compressAll = true,
                                      const QString& flashbackTime = {});

struct OracleDdlDisplayOptions {
    bool includeStorage = true;
    bool includeTablespace = true;
    bool includeSegmentAttributes = true;
    bool includeSchemaPrefix = true;
};
QString formatOracleDdlForDisplay(const QString& rawDdl,
                                  const OracleDdlDisplayOptions& options = {});
QString oracleViewSourceFallbackSql(const QString& owner, const QString& viewName);
QString oracleDbmsOutputEnableSql(int bufferBytes = 1000000);
QString oracleDbmsOutputFetchSql(int maxLines = 200);
QString oracleSequencesCatalogSql(const QString& owner, bool fallbackToUserSequences = true);
QString oracleSafeSelectColumnExpr(const QString& quotedColumn,
                                   const QString& columnType,
                                   int maxPreviewChars = 4000);
QString oracleObjectGrantsCatalogSql(const QString& owner, const QString& objectName);
QString buildOracleObjectGrantDdl(const QString& owner,
                                  const QString& objectName,
                                  const QString& grantee,
                                  const QString& privilege,
                                  bool grantable = false,
                                  bool includeSchemaPrefix = true);

struct OracleDbLinkTableRef {
    QString schema;
    QString table;
    QString dbLink;
    bool hasDbLink = false;
    bool valid = false;
};

OracleDbLinkTableRef parseOracleDbLinkTableRef(const QString& rawIdentifier);
QString buildOracleFastObjectsCatalogSql(const QString& owner,
                                         const QString& objectType,
                                         bool currentUserOnly = false);

QStringList splitOracleScriptPreservingSlashBlocks(const QString& scriptSql);
QString buildOracleCreateSequenceDdl(const QString& schema,
                                     const QString& sequenceName,
                                     qint64 minValue,
                                     qint64 incrementBy,
                                     qint64 startWith,
                                     qint64 cacheSize = 0,
                                     bool cycle = false);
bool isOracleSystemSchemaName(const QString& schemaName);
QString buildOracleSchemasCatalogSql(bool includeSystemSchemas = false);
QVector<QStringList> splitOracleWideTableColumnsForSafeFetch(const QStringList& allColumns,
                                                             int maxColumnsPerBatch = 128);
QString wrapOracleProcedureCallWithSavepoint(const QString& callPlSql,
                                             const QString& savepointName = QStringLiteral("quesail_sp_call"));
bool isOraclePackageBodyEditable(const QString& ownerSchema,
                                 const QString& sourceText,
                                 bool isReadOnlyConnection);
QString buildOracleUniqueConstraintDdl(const QString& schema,
                                     const QString& tableName,
                                     const QString& constraintName,
                                     const QStringList& columns,
                                     bool dropExisting = false);
bool isOracle23cNativeJsonType(const QString& typeName);
QString buildOracleJsonColumnDdl(const QString& columnName,
                                 int oracleMajorVersion = 23,
                                 bool strictCheckConstraint = false);
QString formatOracleRaw16Global(const QByteArray& raw16Bytes,
                                bool asUuidHyphenated = true,
                                bool uppercase = false);
QString buildOracleSafeSpatialColumnExpr(const QString& columnName, const QString& typeName);
QString formatOracleDateTimeCopyLiteral(const QString& isoDateTime,
                                        bool includeFractionalSeconds = false);
QString buildOracleAnalyzeObjectSql(const QString& owner,
                                    const QString& objectName,
                                    bool isIndex,
                                    bool useDbmsStats = true,
                                    int estimatePercent = 0);
QString buildOracleTriggersMetadataSql(const QString& owner, const QString& tableName = {});
QString formatOracleTriggerCreateDdl(const QString& owner,
                                     const QString& triggerName,
                                     const QString& description,
                                     const QString& whenClause,
                                     const QString& triggerBody);
QString buildOracleObjectTypeResolveSql(const QString& owner, const QString& objectName);
QString resolveOracleDdlObjectType(const QString& reportedObjectType);
QString formatOracleTemporalExportLiteral(const QString& typeName,
                                          const QString& rawValue,
                                          bool forSqlInsert = true);
QString diagnoseOracleCharsetOrEmptyCatalog(const QString& errorOrCharset);
}
