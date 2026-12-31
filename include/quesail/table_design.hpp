// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once
#include <QHash>
#include "catalog.hpp"
#include <QJsonObject>
#include <QPair>
#include <QVector>
#include <optional>
namespace quesail {
enum class WorkspaceTabKind { Query, Preview, Definition, CreateTable, AlterTable, TableData, ErModel, DriverManager, Ssh, RedisBrowser, RedisConsole };
struct TableColumnCompositeField {
    QString name;
    QString type;
    bool nullable = true;
    QString resolvedBaseType;
    QStringList enumValues;
};
struct TableColumn {
    QString originalName, name, type, defaultExpression, attributes, protectedReason;
    QString comment, generatedExpression, generation, collation, defaultConstraint;
    bool autoIncrement=false;
    bool nullable=true;
    int primaryKey=0;
    // Read-only catalog metadata for data generation (excluded from DDL diff equality).
    QString resolvedBaseType;
    QStringList enumValues;
    QString domainCheckExpression;
    QVector<TableColumnCompositeField> compositeFields;
    QString catalogTypeCastName;
    bool operator==(const TableColumn& c)const{return std::tie(originalName,name,type,defaultExpression,attributes,protectedReason,comment,generatedExpression,generation,collation,defaultConstraint,autoIncrement,nullable,primaryKey)==std::tie(c.originalName,c.name,c.type,c.defaultExpression,c.attributes,c.protectedReason,c.comment,c.generatedExpression,c.generation,c.collation,c.defaultConstraint,c.autoIncrement,c.nullable,c.primaryKey);}
    bool operator!=(const TableColumn& c)const{return !(*this==c);}
};
// Column dimension normalization lives in column_type_spec.hpp.
QString normalizeMySqlColumnDimensions(const QString& type);

enum class TableObjectKind { Index, ForeignKey, Check, Trigger };
struct TableObject {
    TableObjectKind kind=TableObjectKind::Index;
    QString originalName,name,expression,method,predicate,comment;
    QStringList columns,referenceColumns;
    QString referenceDatabase,referenceSchema,referenceTable,onDelete="NO ACTION",onUpdate="NO ACTION";
    QString sql,sqlMode,protectedReason;
    bool unique=false,constraint=false,deferrable=false,initiallyDeferred=false,enabled=true;
    QString tablespace;
    bool tablespaceMovable=true;
    QString migrationIssue;
    // PostgreSQL non-key columns are not part of uniqueness or key order.
    QStringList includedColumns;
    QString indexStorageParameters;
    QString indexPartitionScope;
    bool nullsNotDistinct = false;
    bool systemGenerated = false;
    // Read-only catalog metadata (excluded from DDL diff equality).
    std::optional<double> indexStatistics;
    QString matchOption;
    bool operator==(const TableObject& o)const {
        return std::tie(kind,originalName,name,expression,method,predicate,comment,columns,referenceColumns,referenceDatabase,referenceSchema,referenceTable,onDelete,onUpdate,sql,sqlMode,protectedReason,unique,constraint,deferrable,initiallyDeferred,enabled,tablespace,tablespaceMovable,migrationIssue,includedColumns,indexStorageParameters,indexPartitionScope,nullsNotDistinct,systemGenerated)==std::tie(o.kind,o.originalName,o.name,o.expression,o.method,o.predicate,o.comment,o.columns,o.referenceColumns,o.referenceDatabase,o.referenceSchema,o.referenceTable,o.onDelete,o.onUpdate,o.sql,o.sqlMode,o.protectedReason,o.unique,o.constraint,o.deferrable,o.initiallyDeferred,o.enabled,o.tablespace,o.tablespaceMovable,o.migrationIssue,o.includedColumns,o.indexStorageParameters,o.indexPartitionScope,o.nullsNotDistinct,o.systemGenerated);
    }
    bool operator!=(const TableObject& o)const{return !(*this==o);}
};
struct TablePartitionInfo {
    QString name;
    QString partitioningType;
    QString subpartitioningType;
    QString highValue;
    QString tablespace;
    qint64 numRows = -1;
    int position = 0;
    bool operator==(const TablePartitionInfo& p) const {
        return std::tie(name, partitioningType, subpartitioningType, highValue, tablespace, numRows, position) ==
               std::tie(p.name, p.partitioningType, p.subpartitioningType, p.highValue, p.tablespace, p.numRows, p.position);
    }
    bool operator!=(const TablePartitionInfo& p) const { return !(*this == p); }
};
enum class PartitionStrategy {
    None,
    Range,
    RangeColumns,
    List,
    ListColumns,
    Hash,
    LinearHash,
    Key,
    LinearKey,
    Interval,
    System,
    Reference,
    CustomRaw
};
enum class PartitionBoundKind {
    None,
    LessThan,
    RangeFromTo,
    ListValues,
    HashModulus,
    Default,
    AutoHash,
    Raw
};
enum class SqlServerRangeSide {
    Left,
    Right
};
struct TablePartitionItem {
    QString originalName;
    QString name;
    QString schema;
    PartitionBoundKind boundKind = PartitionBoundKind::None;
    QString lowerBound;
    QString upperBound;
    QString listValues;
    int modulus = 0;
    int remainder = 0;
    QString rawBoundExpr;
    QString tablespace;
    QString comment;
    bool isSubpartitioned = false;
    QVector<TablePartitionItem> subpartitions;
    int ordinalPosition = 0;
    qint64 estimatedRows = -1;
    qint64 dataBytes = -1;
    qint64 indexBytes = -1;
    bool operator==(const TablePartitionItem& o) const {
        return std::tie(originalName, name, schema, boundKind, lowerBound, upperBound, listValues,
                        modulus, remainder, rawBoundExpr, tablespace, comment, isSubpartitioned,
                        subpartitions, ordinalPosition, estimatedRows, dataBytes, indexBytes) ==
               std::tie(o.originalName, o.name, o.schema, o.boundKind, o.lowerBound, o.upperBound, o.listValues,
                        o.modulus, o.remainder, o.rawBoundExpr, o.tablespace, o.comment, o.isSubpartitioned,
                        o.subpartitions, o.ordinalPosition, o.estimatedRows, o.dataBytes, o.indexBytes);
    }
    bool operator!=(const TablePartitionItem& o) const { return !(*this == o); }
};
struct TablePartitionSpec {
    bool enabled = false;
    PartitionStrategy strategy = PartitionStrategy::None;
    QStringList keyColumns;
    QString keyExpression;
    int hashPartitionCount = 0;
    QString intervalExpression;
    PartitionStrategy subpartitionStrategy = PartitionStrategy::None;
    QStringList subpartitionColumns;
    QString subpartitionExpression;
    int subpartitionCount = 0;
    QString sqlServerFunctionName;
    QString sqlServerSchemeName;
    SqlServerRangeSide sqlServerRangeSide = SqlServerRangeSide::Right;
    QString sqlServerBoundaryType;
    QStringList sqlServerFilegroups;
    QString rawPartitionClause;
    QVector<TablePartitionItem> partitions;
    bool operator==(const TablePartitionSpec& o) const {
        return std::tie(enabled, strategy, keyColumns, keyExpression, hashPartitionCount,
                        intervalExpression, subpartitionStrategy, subpartitionColumns,
                        subpartitionExpression, subpartitionCount, sqlServerFunctionName,
                        sqlServerSchemeName, sqlServerRangeSide, sqlServerBoundaryType,
                        sqlServerFilegroups, rawPartitionClause, partitions) ==
               std::tie(o.enabled, o.strategy, o.keyColumns, o.keyExpression, o.hashPartitionCount,
                        o.intervalExpression, o.subpartitionStrategy, o.subpartitionColumns,
                        o.subpartitionExpression, o.subpartitionCount, o.sqlServerFunctionName,
                        o.sqlServerSchemeName, o.sqlServerRangeSide, o.sqlServerBoundaryType,
                        o.sqlServerFilegroups, o.rawPartitionClause, o.partitions);
    }
    bool operator!=(const TablePartitionSpec& o) const { return !(*this == o); }
};
struct TableDefinition {
    CatalogNode node;
    QVector<TableColumn> columns;
    QVector<TableObject> objects;
    QVector<TablePartitionInfo> partitions;
    TablePartitionSpec partitionSpec;
    QString comment,primaryKeyName,engine,charset,collation,rowFormat,tablespace,rawSql,sqlMode;
    QString tdSqlLayout, tdSqlShardKey;
    QString goldenDbPlacement, timescaleTimeColumn, timescaleChunkInterval;
    QString cloudberryDistribution;
    QString damengVarcharUnit = QStringLiteral("auto");
    QStringList goldenDbShardKeys, goldenDbGroups;
    bool exists=false,withoutRowid=false,strict=false,detailsLoaded=false;
    bool primaryKeySystemGenerated=false;
};
bool isSystemGeneratedConstraintName(DatabaseKind kind, const QString& name);
struct EditableQuerySnapshot {
    TableDefinition table;
    QVector<QString> versions;
};
QHash<QString, QString> oceanBaseMaterializedContainers(Database&, const QString& database, const Cancellation&,
                                                        const QString& table = {});
// Base table -> materialized views whose queries depend on it. OceanBase
// accepts DROP TABLE for such tables and only breaks the views later.
QHash<QString, QStringList> oceanBaseMaterializedDependents(Database&, const QString& database,
                                                            const Cancellation&);
QStringList oceanBaseMaterializedDependents(Database&, const QString& database, const QString& table,
                                            const Cancellation&);
bool sameTableStructure(const TableDefinition&,const TableDefinition&);
void readTableDetails(Database&,const ConnectionProfile&,TableDefinition&,const Cancellation&);
QStringList tableObjectDrops(const ConnectionProfile&,const TableDefinition&,const TableDefinition&);
QStringList tableObjectCreates(const ConnectionProfile&,const TableDefinition&,const TableDefinition&);
QString tableObjectAlterSql(const ConnectionProfile&,const TableDefinition&,const TableObject&);
QString tableObjectDropPreviewSql(const ConnectionProfile&,const CatalogNode& node);
QStringList tableConstraints(const ConnectionProfile&,const TableDefinition&);
QStringList tablePropertySql(const ConnectionProfile&,const TableDefinition&,const TableDefinition&);
QString tableOptionsSql(const ConnectionProfile&,const TableDefinition&);
bool readsEnforcedMySqlChecks(Database&, const Cancellation&);
bool supportsTableTablespace(DatabaseKind, bool existing = false);
bool supportsIndexTablespace(DatabaseKind);
QString createTableSql(const ConnectionProfile&,const TableDefinition&);
QStringList sqliteRebuildSql(const ConnectionProfile&,const TableDefinition&,const TableDefinition&);
bool requiresSqliteRebuild(const TableDefinition&,const TableDefinition&);
QString tableObjectKindKey(TableObjectKind);
QString tableObjectKindName(TableObjectKind);
QStringList parseIdentifierList(const QString&, DatabaseKind dialect=DatabaseKind::SQLServer);
QString formatIdentifierList(const QStringList&,DatabaseKind);
bool tableColumnsCaseInsensitive(DatabaseKind kind);
QString findDuplicateColumnName(const QStringList& columns, DatabaseKind kind);
QStringList extractIndexKeyColumnNames(const QString& expression, DatabaseKind kind);
QJsonObject tableDefinitionJson(const TableDefinition&);
TableDefinition tableDefinitionFromJson(const QJsonObject&);
struct TableDesignResult {
    TableDefinition definition;
    QString error,refreshError;
    int appliedStatements=0;
    bool cancelled=false, rolledBack=false, partial=false;
};
TableDefinition readTableDefinition(Database&,const ConnectionProfile&,const CatalogNode&,const Cancellation&,bool details=true);
DatabaseKind genericJdbcTableDesignDialect(const CatalogNode&);
QStringList tableChangeSql(const ConnectionProfile&,const TableDefinition& before,const TableDefinition& after);
// Uses a separate connection so DDL cannot commit/roll back a query tab's transaction.
TableDesignResult applyTableChanges(const ConnectionProfile&,const TableDefinition&,const TableDefinition&,const Cancellation&);
QString tableQualifiedName(const ConnectionProfile&,const CatalogNode&);
QString normalizeDamengCharacterType(const QString &rawType, const QString &charUsed,
                                     int charLength, int byteLength,
                                     const QString &preferredUnit = QStringLiteral("auto"));
QString applyDamengVarcharUnitPreference(const QString &columnType, const QString &preferredUnit);
bool isValidOracleRowId(const QString &rowId);
QString oracleIndexMetadataSql(const QString &ownerLiteral, const QString &tableLiteral,
                               bool includeVisibility = true);
QString normalizeMariaDbColumnDefault(const QString &rawDefault, bool noBackslashEscapes,
                                      QString &protectedReason);
void normalizeTableCharsetCollation(TableDefinition &definition, const QString &previousCharset);
QString oceanBaseOraclePartitionMetadataSql(const QString &ownerLiteral,
                                            const QString &tableLiteral);
void readOraclePartitionDetails(Database &db, const ConnectionProfile &profile,
                                TableDefinition &definition, const Cancellation &cancel);
QString mysqlPartitionMetadataSql(const QString &schemaLiteral,
                                  const QString &tableLiteral);
void readMySqlPartitionDetails(Database &db, const ConnectionProfile &profile,
                               TableDefinition &definition, const Cancellation &cancel);
QString extractMySqlPartitionClause(const QString &showCreateTableDdl);
QString buildMySqlPartitionClauseFallback(const QVector<TablePartitionInfo> &partitions,
                                          const QString &expression = {});
QString ensureMySqlPartitionClauseInDdl(const QString &ddl, const QString &rawShowCreateDdl,
                                        const QVector<TablePartitionInfo> &partitions,
                                        const QString &expression = {});
void parseIndexDefinition(TableObject &object, const QString &ddl, DatabaseKind kind);

struct CheckConstraintSummary {
    QString name;
    QString expression;
    bool enabled = true;
    QString alterAddSql;
};
QVector<CheckConstraintSummary> extractCheckConstraintSummaries(
    const ConnectionProfile &profile, const TableDefinition &table);
QString oracleCommentDdl(const ConnectionProfile &profile, const CatalogNode &tableNode,
                         const QString &columnName, const QString &comment);
QString formatOracleCharacterType(const QString &baseType, int length, const QString &charUsed);
struct ColumnReorderPlan {
    bool supportedInPlace = false;
    bool requiresTableRebuild = false;
    QString sql;
    QString notice;
};
bool reorderTableColumns(TableDefinition &table, int fromIndex, int toIndex);
ColumnReorderPlan buildColumnReorderSql(const ConnectionProfile &profile,
                                        const TableDefinition &table,
                                        int fromIndex, int toIndex);
TableDefinition relaxTextNotNullForOracle(const TableDefinition &source,
                                          QStringList *relaxedColumns = nullptr);
enum class GeneratedColumnStorage { Virtual, Stored };
QString formatGeneratedColumnClause(DatabaseKind kind, const QString &expression,
                                    GeneratedColumnStorage storage = GeneratedColumnStorage::Virtual);
QString autoIncrementValueQuerySql(DatabaseKind kind, const CatalogNode &table);
QString adaptNationalVarcharType(DatabaseKind sourceKind, DatabaseKind targetKind,
                                 const QString &columnType);
QString sqliteSafeRebuildTempTableName(const QString &baseTable, const QStringList &existingTables = {});
QString sqliteRebuildCleanupSql(const QString &tempTableName);
QString formatIdentifierWithQuotingPolicy(DatabaseKind kind, const QString &identifier, bool quoteIdentifiers);
enum class DdlQualificationMode { Unqualified, SchemaOnly, Full };
QString formatDdlObjectName(DatabaseKind kind, const CatalogNode &node,
                            DdlQualificationMode mode = DdlQualificationMode::SchemaOnly);
QString formatIndexKeyItem(DatabaseKind kind, const QString &rawKeyExpr);
QString buildToggleConstraintSql(DatabaseKind kind,
                                 const CatalogNode &table,
                                 const QString &constraintName,
                                 TableObjectKind constraintKind,
                                 bool enable);
QStringList parseEnumOrSetColumnValues(const QString &columnType);
QString formatBoundedEnumTypePreview(const QString &columnType,
                                     int maxPreviewValues = 8,
                                     int maxChars = 120);
bool moveTableColumnByOffset(QVector<TableColumn> &columns, int fromIndex, int delta);
bool isMysqlIndexUniqueFromNonUniqueFlag(const QVariant &nonUniqueColumnValue);
QString buildCreateIndexDdl(DatabaseKind kind,
                            const CatalogNode &table,
                            const QString &indexName,
                            const QStringList &keyItems,
                            bool unique = false,
                            DdlQualificationMode mode = DdlQualificationMode::SchemaOnly);
bool isFunctionalIndexExpression(const QString &rawKeyExpr);
QStringList validateMysqlAutoIncrementDefinition(DatabaseKind kind, const TableDefinition &table);
QString buildSqlServerDropDefaultConstraintSql(const QString &qualifiedTable,
                                               const QString &columnName);
QString formatPostgresTableStorageOptionsClause(const QStringList &rawRelOptions);
struct MysqlVectorTypeInfo {
    bool isVectorType = false;
    bool valid = false;
    int dimensions = 0;
    QString normalizedType;
    QString error;
};
MysqlVectorTypeInfo inspectMysqlVectorColumnType(const QString &columnType,
                                                 int mysqlMajorVersion = 9);
QString formatMysqlIndexKeyPart(DatabaseKind kind,
                                const QString &columnName,
                                const QString &functionalExpression,
                                const QVariant &subPart = {},
                                const QString &collation = {});
QStringList mergeSingleTableAlterStatements(DatabaseKind kind,
                                            const QStringList &statements);
QString damengTablePartitionsMetadataSql(const QString &ownerSchema,
                                         const QString &tableName,
                                         bool includeSubpartitions = true);
struct CreatedTableTarget {
    QString schema;
    QString table;
};
std::optional<CreatedTableTarget> extractCreatedTableFromDdl(DatabaseKind kind,
                                                             const QString &sql);
QStringList buildTableCommentDdlStatements(DatabaseKind kind,
                                           const QString &schema,
                                           const QString &tableName,
                                           const QString &tableComment,
                                           const QVector<QPair<QString, QString>> &columnComments,
                                           bool qualifySchema = true);
int normalizeSqlServerCharacterMaxLength(const QString &dataTypeName, int rawByteMaxLength);

QString buildPostgresPartitionTreeMetadataSql(const QString &schema,
                                              const QString &parentTable);

enum class MysqlPartitionOperation {
    AddRange = 0,
    AddList,
    Drop,
    Truncate,
    Coalesce,
    Reorganize
};

QString buildMysqlAlterPartitionSql(const QString &schema,
                                    const QString &table,
                                    MysqlPartitionOperation op,
                                    const QString &partitionName,
                                    const QString &boundOrTargetSpec = {});

bool isColumnGeneratedReadOnly(const TableColumn &col);
QString appendSqliteStrictTableOption(const QString &createTableSql,
                                      bool strict,
                                      bool withoutRowid = false);
QString buildPostgresConstraintsPropertiesSql(const QString &schema,
                                              const QString &tableName);

QString buildPostgresEnumValuesCatalogSql(const QString &schema,
                                          const QString &enumTypeName = {});
QString buildPostgresAddEnumValueSql(const QString &schema,
                                     const QString &enumTypeName,
                                     const QString &newValue,
                                     const QString &afterValue = {},
                                     bool ifNotExists = true);

bool isColumnMarkedInvisible(const QString &columnExtraOrAttributes);
QString buildMariaDbTablesExcludingSequencesSql(const QString &schema);
QString buildSqlServerTablesVersionSafeSql(const QString &schema, int serverMajorVersion = 15);

enum class TableDesignerColumnSortKey { OriginalOrder = 0, Name, DataType };
QVector<int> sortTableDesignerColumnIndices(const QVector<TableColumn> &columns,
                                            TableDesignerColumnSortKey sortKey,
                                            bool ascending = true);
QString buildMysqlTablePartitionsMetadataSql(const QString &schema, const QString &tableName);
struct PostgresVersionCapabilities {
    bool supportsIdentityColumns = true;
    bool supportsPartitionedTables = true;
    bool supportsGeneratedStored = true;
};
PostgresVersionCapabilities detectPostgresDdlCapabilities(int majorVersion, int minorVersion = 0);
QStringList buildKingbaseAddColumnStatements(const QString &schema,
                                             const QString &tableName,
                                             const TableColumn &column);

enum class PostgresToastStorage { Plain = 0, External, Extended, Main, Default };
QString buildPostgresAlterColumnStorageSql(const QString &schema,
                                           const QString &tableName,
                                           const QString &columnName,
                                           PostgresToastStorage storage);

struct SqliteForeignKeyPragmaRow {
    int id = 0;
    int seq = 0;
    QString table;
    QString fromColumn;
    QString toColumn;
    QString onUpdate;
    QString onDelete;
};
QVector<TableObject> assembleSqliteCompositeForeignKeys(
    const QVector<SqliteForeignKeyPragmaRow> &pragmaRows);

QString buildSqliteSafePrimaryKeyClause(const QVector<TableColumn> &columns,
                                        bool *emitInlineOnSinglePkColumn = nullptr);

struct MysqlIndexColumnSpec {
    QString columnName;
    bool descending = false;
};
QString buildMysql8CreateIndexSql(const QString &schema,
                                  const QString &tableName,
                                  const QString &indexName,
                                  const QVector<MysqlIndexColumnSpec> &columns,
                                  bool unique = false);

bool isMariaDbVectorColumnType(const QString &typeName, int *outDimensions = nullptr);
bool isTableOrViewLikeObjectKind(const QString &objectKindOrRelkind);

enum class ForeignKeyReferenceScope {
    SameScopeOnly,        // Current database/schema only (SQLite, DuckDB, Firebird, Access)
    CrossSchema,          // Cross-schema within current database (PostgreSQL, SQL Server, Oracle, Dameng, Db2, etc.)
    CrossDatabase,        // Cross-database where database is the schema container (MySQL/MariaDB/TiDB/OceanBase MySQL, Teradata, Hive/Transwarp, BigQuery)
    CrossCatalogAndSchema // 3-level catalog/database + schema (Snowflake, Databricks SQL)
};
struct ForeignKeyReferenceCapabilities {
    ForeignKeyReferenceScope scope = ForeignKeyReferenceScope::CrossSchema;
    bool allowCrossDatabase = false;
    bool allowCrossSchema = false;
    QString databaseColumnLabel; // Non-empty for CrossCatalogAndSchema
    QString schemaColumnLabel;   // Non-empty when column 2 is shown
};
ForeignKeyReferenceCapabilities foreignKeyReferenceCapabilities(DatabaseKind kind);
QString normalizeOracleTriggerQualifiedName(const QString &schema, const QString &rawTriggerName);
QString formatCrossDatabaseForeignKeyTarget(DatabaseKind kind,
                                            const QString &refDatabase,
                                            const QString &refSchema,
                                            const QString &refTable);
QString buildSqlServerDropTriggerSql(const QString &schema,
                                     const QString &triggerName,
                                     bool databaseScoped = false);
QString buildOracleRangePartitionClause(const QString &partitionColumn,
                                        const QVector<QPair<QString, QString>> &partitionBounds);
QString buildDorisAlterColumnCommentSql(const QString &database,
                                        const QString &tableName,
                                        const QString &columnName,
                                        const QString &columnType,
                                        const QString &newComment);
QString buildDorisCreateIndexSql(const QString &database,
                                 const QString &tableName,
                                 const QString &indexName,
                                 const QStringList &columns,
                                 const QString &indexType = QStringLiteral("INVERTED"));
QString buildInformixOrGbaseCommentSql(const QString &tableName,
                                       const QString &columnName,
                                       const QString &comment);

QString buildMariaDbCheckConstraintsCatalogSql(const QString &schema, const QString &tableName);
QString formatMysqlFunctionalIndexExpression(const QString &rawExpression);
bool supportsPostgresGeneratedColumnsForEngine(DatabaseKind kind, int serverMajorVersion = 15);
QString normalizeDamengNvarcharColumnTypeDdl(const QString &rawType, int charLength);
QString deduplicateSqliteTablePrimaryKeyDdl(const QString &createTableSql);
QString buildMariaDbSystemVersioningClause(bool enabled,
                                            const QString &rowStartCol = QStringLiteral("row_start"),
                                            const QString &rowEndCol = QStringLiteral("row_end"));
QString buildMariaDbSystemTimeAsOfQuery(const QString &tableSql, const QString &isoTimestamp);
QString appendMariaDbCompressedColumnAttribute(const QString &columnDdl, bool compressed);
QString preventDuplicateMysqlPrimaryKeyDdl(const QString &createTableSql);
QString buildScopedMariaDbCheckConstraintsSql(const QString &schema, const QString &tableName);
QString buildPostgresPartitionsCatalogSql(const QString &schema, const QString &parentTable);
bool isPostgresUnloggedPersistenceFlag(const QString &relPersistence);
QString buildMysqlPartitionsCatalogSql(const QString &schema, const QString &tableName);
bool isSafeToReplaceMysqlRoutineBody(const QString &newRoutineDdl, QString *errorOut = nullptr);
QString stripMysqlDelimiterDirectivesForWireExec(const QString &scriptSql);
QString appendPostgresUniqueConstraintsToCreateTableDdl(
    const QString &createTableSql,
    const QVector<QPair<QString, QStringList>> &uniqueConstraints);
QString buildPostgresUniqueNullsDistinctClause(const QString &constraintName,
                                               const QStringList &columns,
                                               bool nullsNotDistinct = true);
QString buildDropForeignKeyDdl(DatabaseKind kind,
                               const QString &schema,
                               const QString &tableName,
                               const QString &constraintName);
QString buildPostgresDropIndexOrConstraintDdl(const QString &schema,
                                              const QString &tableName,
                                              const QString &objectName,
                                              bool isConstraintBacked);
QString buildMariaDbVersionAwareColumnsCatalogSql(const QString &schema,
                                                  const QString &tableName,
                                                  int majorVersion,
                                                  int minorVersion,
                                                  int patchVersion = 0);
QString buildSqlServerAlterColumnDdl(const QString &schema,
                                     const QString &tableName,
                                     const QString &columnName,
                                     const QString &dataType,
                                     bool nullable);
QString rewriteCreateTableDdlTargetSchema(const QString &createTableDdl,
                                          const QString &targetSchema,
                                          DatabaseKind kind);
QString buildCompositeIndexCreateDdl(DatabaseKind kind,
                                     const QString &schema,
                                     const QString &tableName,
                                     const QString &indexName,
                                     const QStringList &columns,
                                     bool unique = false,
                                     const QString &pgMethod = QStringLiteral("btree"));
QStringList extractSqliteCheckConstraintsFromDdl(const QString &createTableSql);
QString buildTableIndexSizesCatalogSql(DatabaseKind kind,
                                       const QString &schema,
                                       const QString &tableName);
QString buildPostgresMergeIntoSql(const QString &targetTable,
                                  const QString &targetAlias,
                                  const QString &sourceSql,
                                  const QString &sourceAlias,
                                  const QString &onCondition,
                                  const QStringList &updateAssignments);
QString formatColumnDefaultValueDdl(DatabaseKind kind,
                                    const QString &columnType,
                                    const QString &rawDefault);
QString buildObjectCommentDdl(DatabaseKind kind,
                              const QString &objectKind,
                              const QString &schema,
                              const QString &objectName,
                              const QString &comment);
QString buildPostgresRenameConstraintDdl(const QString &schema,
                                         const QString &tableName,
                                         const QString &oldConstraintName,
                                         const QString &newConstraintName);
QString formatMySqlGeneratedColumnExpression(const QString &rawExpression, bool stored);
QString normalizeMySqlCheckConstraintExpression(const QString &rawCheckExpr);
QString formatFloatDefaultLiteralExact(const QString &rawDefault);
QString buildChineseRdbmsAlterColumnSql(DatabaseKind kind,
                                      const QString &schema,
                                      const QString &tableName,
                                      const QString &columnName,
                                      const QString &newTypeExpr,
                                      bool nullable,
                                      const QString &defaultExpr = {});
QStringList parseDorisMultiColumnUniqueKey(const QString &createTableDdl);
struct SqliteInlineForeignKey {
    QString columnName;
    QString referencedTable;
    QString referencedColumn;
};
QVector<SqliteInlineForeignKey> parseSqliteShorthandForeignKeys(const QString &createTableSql);
QString buildSqlServerDropForeignKeySql(const QString &schema,
                                        const QString &tableName,
                                        const QString &fkConstraintName);
QString mapSqlServerTypeToMySql(const QString &mssqlType);
}
Q_DECLARE_METATYPE(quesail::TableDesignResult)
