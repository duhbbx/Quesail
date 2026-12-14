#pragma once
#include "table_design.hpp"
#include <QSet>
namespace quesail {
enum class DataFilter { None, Equal, NotEqual, Contains, Less, Greater, IsNull, IsNotNull, AtMost, AtLeast, StartsWith };
enum class DataRowState { Clean, Inserted, Modified, Deleted };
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
enum class TablePkSortPolicy { None, Ascending, Descending };
QVector<DataSortTerm> defaultPrimaryKeyOrder(const TableDefinition &schema, TablePkSortPolicy policy);
QVector<DataSortTerm> normalizeDataSortTerms(const QVector<DataSortTerm> &terms,
                                             int maxTerms = maxDataSortTerms);
QString buildRevertRowUpdateSql(DatabaseKind kind, const TableDefinition &schema,
                                const DataRowChange &savedChange);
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
inline constexpr int maxDataFilterTerms = 32, maxDataSortTerms = 12, maxCqlDeleteRows = 25;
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
};
struct DataRowChange {
    DataRowState state=DataRowState::Clean;
    QVector<QVariant> original,values;
    QSet<int> touched;
    QString version;
    QSet<int> defaulted;
};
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
}
Q_DECLARE_METATYPE(quesail::DataPageResult)
Q_DECLARE_METATYPE(quesail::DataCommitResult)
