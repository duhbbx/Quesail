// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once
#include "table_design.hpp"
#include <QSet>
#include <QVariantList>
#include <optional>
namespace quesail {
enum class DataFilter { None, Equal, NotEqual, Contains, Less, Greater, IsNull, IsNotNull, AtMost, AtLeast, StartsWith };
enum class DataRowState { Clean, Inserted, Modified, Deleted };
enum class DataRowIdentityMode { None, OracleRowId, DamengRowId, SqliteRowId, DuckDbRowId, PostgresCtid, InterSystemsId };
struct DataFilterTerm {
    QString column;
    DataFilter operation = DataFilter::Equal;
    QVariant value;
    bool operator==(const DataFilterTerm& other) const {
        return column == other.column && operation == other.operation && value == other.value;
    }
};
struct DataSortTerm {
    QString column;
    bool descending = false;
};
inline constexpr int maxDataFilterTerms = 32, maxDataSortTerms = 12, maxCqlDeleteRows = 25;
enum class TablePkSortPolicy { None, Ascending, Descending };
struct DataRowChange;
QVector<DataSortTerm> defaultPrimaryKeyOrder(const TableDefinition &schema, TablePkSortPolicy policy);
QString formatQualifiedPreviewTableName(DatabaseKind kind, const CatalogNode &node);
bool containsScriptVariableDeclarations(DatabaseKind kind, const QString &sql);
bool canInlineEditQueryResult(DatabaseKind kind, const QString &sql, int resultSetCount,
                              QString *reason = nullptr);
QString formatSqlServerDateTimeKeyPredicate(const QString &quotedColumn,
                                          const QString &isoTimestamp,
                                          const QString &columnType = QStringLiteral("DATETIME"));
QString diagnoseQueryResultNotEditableReason(bool hasSingleSourceTable,
                                             bool hasPrimaryKeyOrRowId,
                                             bool isReadOnlyConnection,
                                             bool hasAggregatesOrJoins);
QString buildPartitionedTablePreviewSql(DatabaseKind kind,
                                        const CatalogNode &table,
                                        const QString &initialWhereFilter,
                                        int limit = 100);
QStringList extractNamedBindParameters(DatabaseKind kind, const QString &sql);
QStringList buildRowEditSuggestions(const QString &columnType,
                                    const QStringList &foreignKeySampleValues,
                                    const QString &filterPrefix = {},
                                    int maxSuggestions = 50);
struct CellEditValueSpec {
    QVariant value;
    bool isRawSqlExpression = false;
};
QString formatDataEditCellRhsSql(DatabaseKind kind,
                                 const CellEditValueSpec &spec,
                                 QString *errorReason = nullptr);
QString buildTablePartitionDataQuerySql(DatabaseKind kind,
                                        const CatalogNode &table,
                                        const QString &partitionName,
                                        int limit = 100);
QString buildSafeSelectRowCountSql(DatabaseKind kind,
                                   const QString &selectSql,
                                   QString *blockedReason = nullptr);
struct DataPageRequest {
    CatalogNode node;
    int pageSize=100,filterColumn=-1,sortColumn=-1;
    qint64 offset=0;
    DataFilter filter=DataFilter::None;
    QVariant filterValue;
    bool descending=false, refreshSchema=false;
    QVector<QVariant> afterKey;
    QVector<DataFilterTerm> filters;
    QString filterExpression;
    QVector<DataSortTerm> order;
    bool matchAny = false;
    QByteArray cqlCursor;
    QString partitionName, partitionSchema, sqlServerPartitionFunction, sqlServerPartitionKey;
    QStringList partitionNames;
    bool isSubpartition = false;
    int partitionNumber = 0;
};
struct DataRowChange {
    DataRowState state=DataRowState::Clean;
    QVector<QVariant> original,values;
    QSet<int> touched;
    QString version;
    QSet<int> defaulted;
    std::optional<int> cqlTtlSeconds;
};
QVector<DataSortTerm> normalizeDataSortTerms(const QVector<DataSortTerm> &terms,
                                             int maxTerms = maxDataSortTerms);
QString buildRevertRowUpdateSql(DatabaseKind kind, const TableDefinition &schema,
                                const DataRowChange &savedChange);
struct DataPageResult {
    TableDefinition schema;
    DataPageRequest request;
    QueryResult result;
    QVector<QString> versions;
    bool hasMore=false,editable=false,keyset=false;
    QString readOnlyReason,error;
    bool cancelled=false;
    QByteArray nextCqlCursor;
    bool canInsertSingleRow = false, canModifyCqlRow = false, canUpdateSingleRow = false;
};
struct DataCommitResult {
    QString error;
    int inserted=0,updated=0,deleted=0;
    bool cancelled=false,rolledBack=false,commitUnknown=false;
};
bool supportsDataEditing(DatabaseKind);
bool supportsDataBrowsing(DatabaseKind);
DataRowIdentityMode dataEditNoPkRowIdentityMode(DatabaseKind);
bool supportsDataEditDefaultOnUpdate(DatabaseKind);
bool isValidPhysicalRowIdentity(DataRowIdentityMode mode, const QString &rowId);
QString bindDataColumn(QVector<QVariant>&, const QVariant&, DatabaseKind, const TableColumn&);
QString formatBinaryUuidWhereLiteral(const QVariant &value, const QString &columnType, DatabaseKind kind);
bool isUuidColumnType(const QString &columnType);
QString formatUuidPrimaryKeyPredicate(const TableColumn &column, const QVariant &value, DatabaseKind kind);
QString clickHouseTypedFilterExpression(const QString& columnType,
                                        const QString& placeholderSql,
                                        const QString& typePlaceholderSql);
TableDefinition readCqlDataSchema(Database&, const ConnectionProfile&, const CatalogNode&, const Cancellation&);
DataCommitResult appendCqlRows(Database&, const ConnectionProfile&, const TableDefinition&,
                               const QVector<DataRowChange>&, const Cancellation&);
bool cqlDataFilterColumn(const TableDefinition&, const QString&);
bool cqlDataSortColumn(const TableDefinition&, const QString&);
bool canModifyCqlDataRow(const TableDefinition&, const QVector<QVariant>&);
bool cqlDataRowsSharePartition(const TableDefinition&, const QVector<QVector<QVariant>>&);
DataCommitResult appendBigQueryRows(Database&,const ConnectionProfile&,const TableDefinition&,const QVector<int>&,const QVector<QVector<QVariant>>&,const Cancellation&);
QString bigQueryDataPageSql(const ConnectionProfile&,const TableDefinition&,const DataPageRequest&,QVector<QVariant>&);
DataCommitResult writeBigQueryRows(Database&,const ConnectionProfile&,const TableDefinition&,const QVector<DataRowChange>&,const Cancellation&);
QString accessDataPageSql(const TableDefinition&, const DataPageRequest&, QVector<QVariant>&);
DataCommitResult writeAccessRows(Database&, const TableDefinition&, const QVector<DataRowChange>&, const Cancellation&);
QString manticoreDataPageSql(const TableDefinition&, const DataPageRequest&);
DataCommitResult writeManticoreRows(Database&, const TableDefinition&, const QVector<DataRowChange>&, const Cancellation&);
QString dataWhereExpression(DatabaseKind, const QString&, bool iotdbTable = true);
QString buildTableSelectQuerySql(DatabaseKind driver, const CatalogNode &node,
                                 const QString &filterExpression = {}, int limit = 100);
struct RowDeleteSafetyCheck {
    bool allowed = false;
    QString error;
    QVector<int> identifyingColumns;
};
RowDeleteSafetyCheck validateRowDeleteSafety(DatabaseKind kind, const TableDefinition &schema,
                                             const DataRowChange &change, bool hasTruncatedCells);
QString buildSafeRowDeleteSql(DatabaseKind kind, const TableDefinition &schema,
                              const DataRowChange &change, bool hasTruncatedCells);
bool isOracleUnsupportedObjectColumnType(const QString &typeName);
QString oracleSafeSelectColumnExpression(const TableColumn &column, DatabaseKind kind);
QVector<int> primaryKeyColumns(const TableDefinition&);
class DataPageReader {
public:
    DataPageReader();
    ~DataPageReader();
    DataPageResult read(const ConnectionProfile &, const DataPageRequest &, const Cancellation &);
    void invalidate(const QString &profileId, const QString &database, bool disconnect);
private:
    struct Cache;
    std::unique_ptr<Cache> cache_;
};
QVector<int> dataPageCursorColumns(const TableDefinition &, const DataPageRequest &);
DataPageResult readDataPage(const ConnectionProfile&,const DataPageRequest&,const Cancellation&);
DataCommitResult commitDataChanges(const ConnectionProfile&,const TableDefinition&,const QVector<DataRowChange>&,const Cancellation&);

struct PostgresUpdateFromResult {
    QString sql;
    bool hasExplicitKey = false;
    QString warning;
};
PostgresUpdateFromResult buildPostgresUpdateFromSql(const QString &schema,
                                                    const QString &targetTable,
                                                    const QString &sourceTable,
                                                    const QStringList &allColumns,
                                                    const QStringList &keyColumns = {});
QString normalizeEditableColumnLookupName(const QString &rawColumnName);
int resolveEditableTableColumnIndex(const TableDefinition &schema,
                                    const QString &resultColumnName,
                                    DatabaseKind kind = DatabaseKind::Unknown);

std::optional<QByteArray> parsePastedBinaryHex(const QString &rawText);
QString formatBinarySqlLiteral(const QByteArray &bytes, DatabaseKind kind);
QString formatOracleRawDisplay(const QByteArray &bytes, bool asGuidWhen16Bytes = false);

struct InsertColumnSelection {
    QVector<int> includedColumnIndices;
    QStringList omittedAutoColumns;
};
InsertColumnSelection selectInsertableColumns(DatabaseKind kind,
                                              const TableDefinition &schema,
                                              const QVector<QVariant> &rowValues);

struct CellSqlExpressionEvaluation {
    bool isExpression = false;
    bool valid = true;
    QString sqlExpression;
    QString error;
};
CellSqlExpressionEvaluation evaluateCellSqlExpressionEdit(const QString &rawInput,
                                                          DatabaseKind kind);

struct MoneyEditParseResult {
    bool valid = false;
    QString normalizedDecimal;
    bool isNegative = false;
    QString sqlLiteral;
    QString error;
};

MoneyEditParseResult parseMoneyColumnEditValue(const QString &rawInput,
                                               int maxFractionDigits = 4);

struct BatchDeleteChunkPlan {
    int totalKeys = 0;
    int chunkCount = 0;
    int chunkSize = 500;
    QStringList statements;
};

BatchDeleteChunkPlan buildChunkedBatchDeleteSql(DatabaseKind kind,
                                                const QString &qualifiedTable,
                                                const QString &pkColumn,
                                                const QVector<QVariant> &pkValues,
                                                int chunkSize = 500);

struct ViewEditabilityCapability {
    bool canInsert = false;
    bool canUpdate = false;
    bool canDelete = false;
    bool editableViaInsteadOfTrigger = false;
    QString reason;
};

ViewEditabilityCapability evaluatePostgresViewEditability(bool isAutoUpdatable,
                                                          const QStringList &insteadOfEvents);

struct CellEditUndoEntry {
    int row = 0;
    int column = 0;
    QVariant beforeValue;
    QVariant afterValue;
};

class CellEditUndoStack {
public:
    explicit CellEditUndoStack(int maxEntries = 1000);
    void push(const CellEditUndoEntry &entry);
    bool canUndo() const;
    bool canRedo() const;
    std::optional<CellEditUndoEntry> undo();
    std::optional<CellEditUndoEntry> redo();
    void clear();
    int undoDepth() const;
    int redoDepth() const;

private:
    int maxEntries_ = 1000;
    QVector<CellEditUndoEntry> undoStack_;
    QVector<CellEditUndoEntry> redoStack_;
};

struct JsonCellUpdateFormat {
    bool valid = false;
    QString canonicalJson;
    QString sqlValueExpr;
    QString error;
};

JsonCellUpdateFormat formatJsonCellUpdateLiteral(DatabaseKind kind,
                                                 const QString &rawJsonInput,
                                                 bool isJsonb = false);

QString formatDmlValueRespectingType(DatabaseKind kind,
                                     const QVariant &value,
                                     const QString &columnTypeName);

QString buildUpsertFromRowSql(DatabaseKind kind,
                              const QString &qualifiedTable,
                              const QStringList &columns,
                              const QVector<QVariant> &values,
                              const QStringList &conflictKeyColumns);

struct RowUpdateSafetyGuard {
    bool safe = true;
    bool requiresUniqueKeyWarning = false;
    QString safeWhereSupplement;
    QString warning;
};

RowUpdateSafetyGuard evaluateRowUpdateDuplicateSafety(DatabaseKind kind,
                                                      bool hasPrimaryOrUniqueKey,
                                                      const QString &rowIdOrCtid = {});

QString buildQuickTableSelectSql(DatabaseKind kind,
                                 const QString &schema,
                                 const QString &tableName,
                                 const QStringList &columns = {},
                                 int limitRows = 1000,
                                 bool lowercaseKeywords = false);

struct QueryResultTableTarget {
    bool editable = false;
    QString schema;
    QString table;
    QString reason;
};

QueryResultTableTarget detectEditableSingleTableFromSelect(const QString &sql);
std::optional<qint64> coerceIntegerCellSafely(const QVariant &value);

QString formatBinaryPrimaryKeyPredicate(DatabaseKind kind,
                                        const QString &pkColumn,
                                        const QByteArray &rawBytes);
QString buildPrimaryKeyChangeUpdateSql(DatabaseKind kind,
                                       const QString &qualifiedTable,
                                       const QString &pkColumn,
                                       const QVariant &oldPkValue,
                                       const QVariant &newPkValue,
                                       const QString &pkColumnType = {});
QString formatPostgresCompositeTypeLiteral(const QStringList &fieldValues,
                                           const QString &compositeTypeName = {});

QString buildClickHouseAlterUpdateSql(const QString &database,
                                      const QString &tableName,
                                      const QVector<QPair<QString, QString>> &assignmentsSql,
                                      const QString &wherePredicateSql);
bool isGridCellValueModified(const QVariant &originalValue,
                             const QVariant &editedValue,
                             const QString &columnTypeName = {});
QString normalizeClickHouseDateLiteral(const QString &rawDateOrTimestamp,
                                      const QString &clickHouseTypeName);

QString formatJsonCellForGridDisplay(const QVariant &value, bool isNull);
QString formatSqliteJsonbSqlLiteral(const QString &jsonText);
QString stripLeadingSqlCommentsForEditCheck(const QString &sql);
QString buildSanitizedServerSideTableFilterWhere(const QString &rawFilterClause);

QString buildCompositeFkLookupWhereSql(DatabaseKind kind,
                                       const QStringList &refColumns,
                                       const QStringList &literalValues);
QString formatPostgresEnumArrayLiteral(const QStringList &enumValues,
                                       const QString &enumTypeName);
QString preserveSmallDecimalPrecisionText(const QString &rawNumericText, int maxScale = 18);
QString formatUuidFilterLiteralForDialect(DatabaseKind kind, const QString &rawUuid);
QStringList filterInsertableNonGeneratedColumns(const QVector<TableColumn> &columns);

QString formatOracleTimestampWithTimeZoneLiteral(const QString &isoTimestampWithTz);
QString buildSafeTotalRowCountSql(DatabaseKind kind, const QString &baseSelectSql);
bool canEditNotNullColumnWithNonEmptyInput(bool columnNotNull, const QVariant &newValue);
QString defaultInsertLiteralForColumnType(DatabaseKind kind, const QString &columnType, bool nullable);
QString formatJsonbCellUpdateLiteral(DatabaseKind kind, const QString &jsonText);
qint64 safeBlobByteLength(const QVariant &cellValue);
QString normalizeClickHouseTimestampInputForWrite(const QString &rawOrFormattedValue);
QString formatSqlServerBitLiteral(const QVariant &value);
QString formatLocaleIndependentBinaryPkLiteral(DatabaseKind kind, const QByteArray &bytes);
struct BulkCellUpdateEntry {
    QString rowKeyPredicateSql;
    QString columnName;
    QString valueLiteralSql;
};
QStringList buildBulkCellUpdateStatements(DatabaseKind kind,
                                          const QString &qualifiedTableSql,
                                          const QVector<BulkCellUpdateEntry> &entries);
QStringList resolveEditableRowKeyColumns(DatabaseKind kind,
                                         const QStringList &primaryKeyCols,
                                         const QStringList &uniqueKeyCols,
                                         const QStringList &availableResultCols);
QString buildSetNullColumnAssignmentSql(DatabaseKind kind,
                                        const QString &columnName,
                                        bool columnNullable);
QStringList resolveUpdatableColumnsForQueryResult(const QStringList &resultColumns,
                                                  const QStringList &tableBaseColumns,
                                                  const QSet<QString> &computedExpressionColumns);
QString formatSqlDurationValue(const QVariant &value, const QString &columnTypeName);
bool validateSingleRowMutationSafety(const QStringList &primaryKeyColumns,
                                     const QVariantList &keyValues,
                                     int expectedAffectedRows = 1,
                                     QString *errorOut = nullptr);
}
Q_DECLARE_METATYPE(quesail::DataPageResult)
Q_DECLARE_METATYPE(quesail::DataCommitResult)
