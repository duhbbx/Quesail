#pragma once
#include <QHash>
#include "catalog.hpp"
#include <QJsonObject>
#include <QPair>
#include <optional>
namespace quesail {
enum class WorkspaceTabKind { Query, Preview, Definition, CreateTable, AlterTable, TableData, ErModel, DriverManager, Ssh, RedisBrowser, RedisConsole };
struct TableColumn {
    QString originalName, name, type, defaultExpression, attributes, protectedReason;
    QString comment, generatedExpression, generation, collation, defaultConstraint;
    bool autoIncrement=false;
    bool nullable=true;
    int primaryKey=0;
    bool operator==(const TableColumn& c)const{return std::tie(originalName,name,type,defaultExpression,attributes,protectedReason,comment,generatedExpression,generation,collation,defaultConstraint,autoIncrement,nullable,primaryKey)==std::tie(c.originalName,c.name,c.type,c.defaultExpression,c.attributes,c.protectedReason,c.comment,c.generatedExpression,c.generation,c.collation,c.defaultConstraint,c.autoIncrement,c.nullable,c.primaryKey);}
    bool operator!=(const TableColumn& c)const{return !(*this==c);}
};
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
    bool operator==(const TableObject& o)const {
        return std::tie(kind,originalName,name,expression,method,predicate,comment,columns,referenceColumns,referenceDatabase,referenceSchema,referenceTable,onDelete,onUpdate,sql,sqlMode,protectedReason,unique,constraint,deferrable,initiallyDeferred,enabled,tablespace,tablespaceMovable,migrationIssue)==std::tie(o.kind,o.originalName,o.name,o.expression,o.method,o.predicate,o.comment,o.columns,o.referenceColumns,o.referenceDatabase,o.referenceSchema,o.referenceTable,o.onDelete,o.onUpdate,o.sql,o.sqlMode,o.protectedReason,o.unique,o.constraint,o.deferrable,o.initiallyDeferred,o.enabled,o.tablespace,o.tablespaceMovable,o.migrationIssue);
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
struct TableDefinition {
    CatalogNode node;
    QVector<TableColumn> columns;
    QVector<TableObject> objects;
    QVector<TablePartitionInfo> partitions;
    QString comment,primaryKeyName,engine,charset,collation,rowFormat,tablespace,rawSql,sqlMode;
    QString tdSqlLayout, tdSqlShardKey;
    QString goldenDbPlacement, timescaleTimeColumn, timescaleChunkInterval;
    QString cloudberryDistribution;
    QString damengVarcharUnit = QStringLiteral("auto");
    QStringList goldenDbShardKeys, goldenDbGroups;
    bool exists=false,withoutRowid=false,strict=false,detailsLoaded=false;
};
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
}
Q_DECLARE_METATYPE(quesail::TableDesignResult)
