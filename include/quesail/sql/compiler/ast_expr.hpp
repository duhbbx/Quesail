// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once
#include "dialect.hpp"
#include "ir_box.hpp"
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <variant>
#include <vector>
namespace quesail::sql::compiler {

enum class GroupingQuantifier { All, Distinct };
struct GroupingSetQuantifier {
  GroupingQuantifier value;
  SourceRange origin;
};
struct NamePart {
  IdentifierId identifier = 0;
  bool quoted = false;
  SourceRange range;
};
using QualifiedName = std::vector<NamePart>;
enum class ExprKind {
  Name,
  Number,
  String,
  Null,
  Boolean,
  Parameter,
  Star,
  Unary,
  Binary,
  Call,
  NamedArgument,
  OutputArgument,
  BinaryLiteral,
  Cast,
  Between,
  In,
  IsNull,
  Case,
  Subquery,
  Exists,
  Default,
  Row,
  Quantified,
  Variable,
  Window,
  AggregateFilter, // operands: [aggregate call, boolean predicate].
  TypedLiteral, // Structured source type plus decoded literal, no raw SQL.
  Interval,
  Extract,
  TruthTest,
  ArrayConstructor,
  Subscript,
  MergeAction,
  LikeEscape, // operands: [value, pattern, explicit escape expression].
  Convert, // SQL Server CONVERT/TRY_CONVERT/TRY_CAST; value + optional style, castType owns the target.
  HierarchyValue, // Oracle LEVEL, CONNECT_BY_ISLEAF, and CONNECT_BY_ISCYCLE.
  OracleCursorAttribute,
  OracleSequenceValue, // Bound only after checking whether a column or PL/SQL symbol shadows it.
  PostgresMultiUnnest, // A FROM invocation with an output member for each array.
  PostgresSubstring,
  Collate, // one scalar operand and the name of the explicitly selected collation.
  DuckDbLambda,
  PostgresJsonPredicate,
  Db2SpecialRegister,
  SqlTrim, // source, optional trim character/set. Value is BOTH, LEADING or TRAILING.
  PostgresCompositeField, // one composite operand and an unqualified field name
  PostgresCompositeWildcard, // one composite operand expanded by the source server
  SqlServerTypeMethod, // :: includes the type name; . takes a receiver as its first operand.
  SequenceValue,
  AtTimeZone, // Value and written zone, or just value for AT LOCAL.
  MySqlUserVariableAssignment, // Canonical @variable in value and one scalar right-hand operand.
  OracleAssociativeChoice, // Key and value operands in a PL/SQL qualified expression.
  OracleExceptionStatus, // SQLCODE or SQLERRM bound to the implicit STANDARD package.
  OracleRecordField, // One record operand and the selected member name.
  OracleNestedCollectionElement, // A collection-valued expression and one parenthesized index.
  OracleReturningColumn, // One SQL column with an explicit OLD or NEW row version.
  MariaDbTriggerPredicate, // Native INSERTING, UPDATING or DELETING in a trigger body.
  OracleAssociativeIterator,
  OracleIteratorQuery,
  OracleIteratorDynamicQuery, // SQL text followed by positional input binds.
  CouchbaseMissing,
  CouchbaseObject, // Alternating key and value expressions in source order.
  CouchbaseField, // The first operand is the receiver and name is the field.
  CouchbaseSlice, // Receiver and written bounds. The value records which bounds are present.
  CouchbasePresenceTest,
  OracleIteratorCursor,
  VitessOffset,
  VitessSequenceValue,
  Db2iRelativeRecordNumber,
  TrinoRowField, TrinoRowWildcard, TrinoRelationOrRowWildcard,
  HsqlDbPeriodPredicate, // Four bounds, or two bounds and a point for CONTAINS.
  HsqlDbRowOverlaps, // SQL row form also permits an interval as the second value.
  CubridCollection, // Kind in value, plus scalar elements or a query whose cells become elements.
  CubridCollectionPredicate, // Native membership and set comparisons, with two operands.
  CrateObject, // The written keys are names, in the same order as the value operands.
  SqlServerPartitionValue, // [database.]$PARTITION.function(value).
  DatePart, // A validated unit keyword. Not a column reference or string literal.
  OracleRemoteCall, // Never bind a remote routine to a same-named local builtin, package or collection.
  Db2OrderOf, // Table designator in a sort list. rowBinding points to the ordered source, not a value.
  TypeAnnotation, // CockroachDB ::: or ANNOTATE_TYPE. One operand constrained by castType, no conversion.
  ClickHouseMap, // Alternating keys and values in source order. Duplicate keys are significant.
  ClickHouseTupleElement, // Receiver, ordinal/name and optional fallback. Value distinguishes dot from call.
  ClickHouseArrayElementOrNull, // Unlike bracket access, out-of-range scalar reads return NULL.
  ClickHouseMapFromArrays, // Two collections, unlike alternating keys and values in map(...).
  ClickHouseMapProjection, // mapKeys / mapValues, preserving duplicate entries and input order.
  Error, // Syntax-error recovery placeholder produced when recovery keeps parsing.
};
// Subscript.value stores one kind per bracket pair. Operands start with the
// base expression, followed by the indices and written slice bounds in order.
enum class SubscriptKind : char { Index='i', Range='b', Lower='l', Upper='u', Full='s' };
// Window operands are [function, partition keys, order keys, frame offsets].
// Counts and bound kinds describe the owning operand vector in AST and IR.
enum class WindowBound {
  None,
  UnboundedPreceding,
  Preceding,
  CurrentRow,
  Following,
  UnboundedFollowing
};
enum class WindowExclusion { None, NoOthers, CurrentRow, Group, Ties };
const char *windowExclusionName(WindowExclusion);
enum class WindowNullTreatment { Respect, Ignore };
struct WindowNullTreatmentSyntax {
  WindowNullTreatment mode;
  SourceRange origin;
  // Preserve the Db2 final literal spelling without adding a value operand.
  bool db2StringArgument = false;
};
std::string_view windowNullTreatmentName(WindowNullTreatment);
enum class WindowValuePosition { First, Last };
struct WindowValuePositionSyntax {
  WindowValuePosition direction;
  SourceRange origin;
};
std::string_view windowValuePositionName(WindowValuePosition);
struct WindowOrdering {
  bool descending = false;
  std::string nulls;
  bool explicitAscending = false;
};
enum class AggregateOrderPlacement { ArgumentList, WithinGroup };
struct AggregateInputOrder {
  std::size_t arguments = 0; // Remaining operands are row ordering keys.
  std::vector<WindowOrdering> ordering;
  AggregateOrderPlacement placement = AggregateOrderPlacement::ArgumentList;
};
enum class ListAggOverflow { Default, Error, Truncate };
enum class ListAggOverflowCount { Default, WithCount, WithoutCount };
struct OracleListAgg {
  std::size_t arguments = 1;
  bool indicator = false;
  ListAggOverflow overflow = ListAggOverflow::Default;
  ListAggOverflowCount count = ListAggOverflowCount::Default;
  std::vector<WindowOrdering> ordering;
  SourceRange overflowRange;
};
enum class GroupConcatSeparator { Default, Text, Hexadecimal };
enum class GroupConcatLimit { None, Count, CountOffset, OffsetCount };
struct GroupConcatOrdering {
  bool descending = false;
  bool explicitAscending = false;
  bool parenthesizedLiteral = false;
};
struct MySqlGroupConcat {
  std::size_t arguments = 0;
  std::vector<GroupConcatOrdering> ordering;
  GroupConcatSeparator separator = GroupConcatSeparator::Default;
  std::string hexSeparator;
  SourceRange separatorKeyword;
  GroupConcatLimit limit = GroupConcatLimit::None;
  // MariaDB JSON_ARRAYAGG shares the ordered, limited aggregate layout
  // with GROUP_CONCAT, but has one value and no separator.
  bool jsonArray = false;
  std::size_t limitOperandCount() const {
    return limit == GroupConcatLimit::None ? 0 : limit == GroupConcatLimit::Count ? 1 : 2;
  }
};
struct WindowSpec {
  std::size_t partitions = 0;
  std::vector<WindowOrdering> ordering;
  std::string frameUnit;
  bool between = false;
  WindowBound start = WindowBound::None, end = WindowBound::None;
  WindowExclusion exclusion = WindowExclusion::None;
};
// Original PostgreSQL spelling, separate from the resolved semantic window.
// Local keys are a suffix of the resolved operands; no borrowed arena IDs.
struct WindowSource {
  std::string reference;
  bool bare = false;
  WindowSpec specification;
  std::size_t keys = 0;
};
struct NamedWindowDefinition {
  NamePart name;
  WindowSpec specification;
  std::vector<ExprId> keys;
  std::optional<WindowSource> source = {};
};
struct IntervalSpec {
  IntervalField leading=IntervalField::None,trailing=IntervalField::None;
  IntervalUnit mysqlUnit=IntervalUnit::None;
  std::optional<int> leadingPrecision,fractionalPrecision;
  bool prefixPrecision=false; // PostgreSQL INTERVAL(p) 'value'.
};
enum class JsonNullPolicy { Default, NullOnNull, AbsentOnNull };
// ISJSON's optional second argument is a grammar token, never a column.
// These are grammar clauses, never positional arguments or column references.
// For RETURNING the structured result type lives in the expression's castType.
struct SqlServerJsonClause {
  enum class Kind { Value, Array, Object, Scalar, Returning, ArrayWrapper };
  Kind kind = Kind::Value;
  SourceRange origin;
  const char *keyword() const {
    switch (kind) {
    case Kind::Value: return "VALUE";
    case Kind::Array: return "ARRAY";
    case Kind::Object: return "OBJECT";
    case Kind::Scalar: return "SCALAR";
    case Kind::Returning: return "RETURNING";
    case Kind::ArrayWrapper: return "WITH ARRAY WRAPPER";
    }
    return "";
  }
  bool requiresJsonInput() const { return kind == Kind::Returning || kind == Kind::ArrayWrapper; }
  bool appliesTo(std::string_view function) const {
    if (kind == Kind::Returning) return function == "JSON_VALUE";
    if (kind == Kind::ArrayWrapper) return function == "JSON_QUERY";
    return function == "ISJSON";
  }
};
struct JsonConstructorSpec {
  JsonNullPolicy nullPolicy=JsonNullPolicy::Default;
  bool returningJson=false; // SQL Server 2025 RETURNING JSON; otherwise nvarchar(max).
  bool aggregate=false;
  std::shared_ptr<const std::vector<WindowOrdering>> ordering = {};
};
struct FirebirdLiteralCharset {
  std::string name;
  SourceRange origin;
};
enum class SqlServerFullTextTarget { Column, Columns, AllColumns, Property };
struct SqlServerFullTextProperty {
  std::string name;
  SourceRange origin;
  bool unicodeString = false;
};
// UPDATE takes a column of the trigger subject, not a value expression
// in the surrounding query. COLUMNS_UPDATED reads the whole change mask.
struct SqlServerTriggerTest {
  std::optional<std::string> column;
  SourceRange columnOrigin;
  std::optional<std::size_t> subjectColumn; // Bound shape index, never a bit position.
};
struct SqlServerFullTextPredicate {
  SqlServerFullTextTarget target = SqlServerFullTextTarget::Column;
  std::optional<SqlServerFullTextProperty> property;
};
std::string validateIntervalSpec(const IntervalSpec &,Dialect);
bool validExtractField(std::string_view,Dialect);
const char *intervalFieldName(IntervalField);
const char *intervalUnitName(IntervalUnit);
template<class Qualified> struct BasicTypeSpec;
struct OracleAssociativeIteration;
struct OracleIteratorCursorBinding;
struct Projection;
struct ModelProjection;
enum class DuckDbColumnSelectionKind { Star, Names, Regex, Computed, Lambda };
struct DuckDbColumnLiteral {
  std::string value;
  SourceRange origin;
};
template<class Wildcard> struct DuckDbColumnSelection {
  DuckDbColumnSelectionKind kind = DuckDbColumnSelectionKind::Star;
  std::vector<DuckDbColumnLiteral> literals;
  std::shared_ptr<const Wildcard> wildcard;
  std::vector<std::string> qualifierSpelling;
};
enum class JsonValueResponse { Unspecified, Null, Error, Default };
struct MySqlJsonValueSpec {
  std::string pathIntroducer;
  std::string characterSet;
  JsonValueResponse onEmpty = JsonValueResponse::Unspecified;
  JsonValueResponse onError = JsonValueResponse::Unspecified;
};
enum class PostgresJsonFunction { Exists, Value, Query };
enum class PostgresJsonPredicateKind { Default, Value, Scalar, Array, Object };
enum class PostgresJsonKeys { Default, WithUnique, WithoutUnique };
struct PostgresJsonPredicate {
  PostgresJsonPredicateKind kind = PostgresJsonPredicateKind::Default;
  PostgresJsonKeys keys = PostgresJsonKeys::Default;
  bool negated = false;
};
std::string_view postgresJsonPredicateKindName(PostgresJsonPredicateKind);
enum class PostgresJsonFormat { Default, Json, JsonUtf8 };
enum class PostgresJsonWrapper { Default, Without, Conditional, Unconditional };
enum class PostgresJsonQuotes { Default, Keep, Omit };
enum class PostgresJsonResponse { Unspecified, Null, Error, Default, True, False, Unknown, EmptyArray, EmptyObject };
template<class Name> struct BasicPostgresJsonArgument {
  Name name;
  PostgresJsonFormat format = PostgresJsonFormat::Default;
};
template<class Name> struct BasicPostgresJsonCall {
  PostgresJsonFunction function = PostgresJsonFunction::Exists;
  PostgresJsonFormat inputFormat = PostgresJsonFormat::Default;
  PostgresJsonFormat outputFormat = PostgresJsonFormat::Default;
  PostgresJsonWrapper wrapper = PostgresJsonWrapper::Default;
  PostgresJsonQuotes quotes = PostgresJsonQuotes::Default;
  PostgresJsonResponse onEmpty = PostgresJsonResponse::Unspecified;
  PostgresJsonResponse onError = PostgresJsonResponse::Unspecified;
  // Operands are context, path, PASSING values, and the explicit DEFAULT values
  // for ON EMPTY and ON ERROR, in that order.
  std::vector<BasicPostgresJsonArgument<Name>> passing;
};
enum class DuckDbLambdaFunction { Transform, Filter, Reduce };
std::optional<DuckDbLambdaFunction> duckDbLambdaFunction(const std::vector<std::string> &);
template<class Name> struct DuckDbLambdaParameter {
  Name name;
  std::uint32_t symbol = 0;
};
enum class MySqlFullTextMode { Default, NaturalLanguage, Boolean, QueryExpansion, NaturalLanguageExpansion };
std::string_view mySqlFullTextModeName(MySqlFullTextMode);

template <class Name> struct BasicInformixRelationLocation {
  std::optional<Name> database, server;
  SourceRange origin;
};

enum class InformixDatabaseScope { Inherited, Local, Remote, Closed };
struct InformixDatabaseSession {
  bool close = false, exclusive = false;
  bool quoted = false, path = false;
  std::string database, server;
  SourceRange origin, nameOrigin;
};

struct OracleDatabaseLinkReference;

struct ClickHouseSubstitution;
struct Expr {
  ExprKind kind = ExprKind::Null;
  SourceRange range;
  std::string value; // Original numeric spelling; decoded string; canonical operator.
  QualifiedName name;
  std::vector<ExprId> operands;
  // MATCH columns followed by the AGAINST search expression.
  std::optional<MySqlFullTextMode> mySqlFullText = {};
  std::optional<PostgresJsonPredicate> postgresJsonPredicate;
  QueryId query = 0;
  std::uint32_t duckDbLambdaSymbol = 0;
  std::uint32_t oracleIteratorSymbol = 0;
  bool distinct = false, explicitElse = false;
  bool duckDbLambdaBodyName = false;
  bool openGaussIncomingValue = false;
  bool h2IncomingValue = false;
  ColdOptional<WindowSpec> window = {};
  // Belongs to this window invocation, independently of any named window.
  ColdOptional<WindowNullTreatmentSyntax> windowNullTreatment = {};
  ColdOptional<WindowValuePositionSyntax> windowValuePosition = {};
  std::shared_ptr<const BasicTypeSpec<QualifiedName>> castType = {};
  std::shared_ptr<const IntervalSpec> interval = {};
  // Last operand is the per-row ordering argument for WITHIN GROUP.
  std::shared_ptr<const WindowOrdering> withinGroup = {};
  // JSON_OBJECT operands alternate key/value; JSON_ARRAY operands are elements.
  // Syntax policy is structured separately from the owning argument expressions.
  ColdOptional<JsonConstructorSpec> jsonConstructor = {};
  ColdOptional<WindowSource> windowSource = {};
  std::shared_ptr<const OracleListAgg> oracleListAgg = {};
  std::shared_ptr<const MySqlGroupConcat> mysqlGroupConcat = {};
  std::shared_ptr<const AggregateInputOrder> aggregateInputOrder = {};
  std::shared_ptr<const SqlServerFullTextPredicate> sqlServerFullText = {};
  std::shared_ptr<const SqlServerTriggerTest> sqlServerTriggerTest = {};
  std::shared_ptr<const DuckDbColumnSelection<Projection>> duckDbColumns = {};
  std::shared_ptr<const std::vector<DuckDbLambdaParameter<NamePart>>> duckDbLambda;
  std::shared_ptr<const MySqlJsonValueSpec> mySqlJsonValue = {};
  std::shared_ptr<const BasicPostgresJsonCall<NamePart>> postgresJson = {};
  std::string mySqlLiteralIntroducer = {};
  std::shared_ptr<const FirebirdLiteralCharset> firebirdLiteralCharset = {};
  std::shared_ptr<const QualifiedName> oracleSequenceDatabaseLink = {};
  std::shared_ptr<const OracleAssociativeIteration> oracleAssociativeIteration = {};
  std::shared_ptr<const OracleIteratorCursorBinding> oracleIteratorCursor = {};
  std::shared_ptr<const BasicInformixRelationLocation<NamePart>> informixLocation;
  ColdOptional<SourceRange> exasolLocalAlias;
  std::shared_ptr<const SqlServerJsonClause> sqlServerJsonClause = {};
  std::shared_ptr<const OracleDatabaseLinkReference> oracleRoutineLink = {};
  std::shared_ptr<const ClickHouseSubstitution> clickHouseSubstitution = {};
};
template<class Name> struct WildcardReplacement {
  ExprId expression = 0;
  Name target;
  SourceRange targetOrigin;
};
template<class Qualified, class Name> struct WildcardRename {
  Qualified source;
  Name target;
  SourceRange origin;
};
struct SqlServerScalarName {
  std::string name;
  SourceRange origin;
};
enum class SqlServerScalarOperator { Assign, Add, Subtract, Multiply, Divide, Modulo, BitAnd, BitXor, BitOr, XmlModify };
struct SqlServerScalarAssignment {
  SqlServerScalarName variable;
  SqlServerScalarOperator operation = SqlServerScalarOperator::Assign;
};
struct Projection {
  ExprId expression = 0;
  std::optional<NamePart> alias;
  std::vector<QualifiedName> excludedColumns = {};
  SourceRange exclusionKeyword = {};
  std::vector<WildcardReplacement<NamePart>> replacements = {};
  SourceRange replacementKeyword = {};
  std::vector<WildcardRename<QualifiedName, NamePart>> renames = {};
  SourceRange renameKeyword = {};
  std::shared_ptr<const SqlServerScalarAssignment> sqlServerAssignment = {};
  std::vector<NamePart> trinoWildcardAliases;
};
enum class JoinKind { First, Cross, Inner, Left, Right, Full };
enum class SetKind { Union, Intersect, Except };
enum class TableQuerySyntax { None, Table, Only, IncludeDescendants };
using RelationId = std::uint32_t;
struct SetOperation {
  SetKind kind = SetKind::Union;
  QueryId left = 0, right = 0;
  bool all = false, byName = false;
  SourceRange origin;
  bool recursive = false; // Bound seed/step union; syntax records WITH RECURSIVE separately.
  // These clauses occur after the compound query's order, limit and optional
  // INTO, but bind against the final operand's relations. Count the suffix of
  // that operand's rowLocks owned by this set expression.
  std::size_t mySqlTrailingRowLocks = 0;
  bool mySqlSharedCtes = false;
};
struct MySqlQueryGroup {
  SourceRange origin;
  std::size_t trailingRowLocks = 0;
  bool layeredTail = true;
};
template<class Query> QueryId mySqlRowLockInput(const Query &query) {
  if (query.setOperation) return query.setOperation->right;
  if (query.mySqlQueryGroup && query.tables.size() == 1) return query.tables.front().query;
  return 0;
}
template<class Query> std::size_t mySqlRowLockSuffixCount(const Query &query) {
  if (query.setOperation) return query.setOperation->mySqlTrailingRowLocks;
  return query.mySqlQueryGroup ? query.mySqlQueryGroup->trailingRowLocks : 0;
}
enum class TableInheritance { Default, Only, IncludeDescendants };
template<class Name, class Qualified> struct BasicJsonTable;
using JsonTableSyntax = BasicJsonTable<NamePart, QualifiedName>;
using ModelJsonTable = BasicJsonTable<std::string, std::vector<std::string>>;
template<class Name, class Qualified> struct BasicPostgresJsonTable;
using PostgresJsonTableSyntax = BasicPostgresJsonTable<NamePart, QualifiedName>;
using ModelPostgresJsonTable = BasicPostgresJsonTable<std::string, std::vector<std::string>>;
template<class Name> struct BasicPivotBucket {
  // SQL Server names output columns. Oracle and Calcite bind static values.
  std::optional<Name> name;
  std::vector<ExprId> values;
  SourceRange origin;
};
template<class Name, class QName> struct BasicPivot {
  std::string aggregate;
  QName argument, axes;
  std::optional<Name> aggregateAlias, relationAlias, inputAlias;
  std::vector<BasicPivotBucket<Name>> buckets;
  SourceRange origin, argumentOrigin, axisOrigin;
};
using PivotSyntax = BasicPivot<NamePart, QualifiedName>;
struct ModelPivot : BasicPivot<std::string, std::vector<std::string>> {
  std::optional<std::size_t> argumentOrdinal;
  std::vector<std::size_t> axisOrdinals, groupingOrdinals;
};
template<class Name> struct BasicUnpivot {
  struct Input {
    std::vector<Name> columns;
    std::vector<ExprId> labels;
    SourceRange origin;
  };
  std::vector<Name> measures, descriptors;
  std::optional<Name> inputAlias, relationAlias;
  std::vector<Input> inputs;
  std::optional<bool> includeNulls;
  SourceRange origin;
};
using UnpivotSyntax=BasicUnpivot<NamePart>;
struct ModelUnpivot : BasicUnpivot<std::string> {
  std::vector<std::size_t> retainedOrdinals;
  std::vector<std::vector<std::size_t>> inputOrdinals;
};
std::string unpivotDefaultLabel(const std::vector<std::string> &columns);
enum class TableSamplingMethod { Bernoulli, System };
struct TableSampling {
  static constexpr std::uint32_t full=100000;
  std::uint32_t milliPercent=0;
  std::optional<std::int64_t> repeatable;
  TableSamplingMethod method = TableSamplingMethod::Bernoulli;
};
constexpr const char *tableSamplingMethodName(TableSamplingMethod method) {
  return method == TableSamplingMethod::System ? "system" : "bernoulli";
}
struct ClickHouseSampleRatio {
  std::string numerator, denominator;
  SourceRange origin;
};
struct ClickHouseMergeSource {
  ExprId database = 0, tablePattern = 0;
  SourceRange origin;
};
struct ClickHouseSampling {
  ClickHouseSampleRatio size;
  std::optional<ClickHouseSampleRatio> offset;
};
std::string tableSamplePercent(std::uint32_t milliPercent);
template<class Name>
struct BasicRowMatch {
  std::optional<Name> partition;
  Name order, measure, variable, testColumn;
  std::string comparison, nullOrdering;
  std::int64_t threshold=0;
  bool descending=false;
  SourceRange origin;
};
using RowMatchSyntax=BasicRowMatch<NamePart>;
using ModelRowMatch=BasicRowMatch<std::string>;
enum class PostgresRowFunction { None, Unnest, GenerateSeries };
enum class SqlServerRowFunction { UserDefined, OpenJson, StringSplit, GenerateSeries, ContainsTable, FreeTextTable, XmlNodes };
std::string_view sqlServerRowFunctionName(SqlServerRowFunction);
constexpr bool sqlServerRankedFullText(SqlServerRowFunction kind) {
  return kind == SqlServerRowFunction::ContainsTable || kind == SqlServerRowFunction::FreeTextTable;
}
struct SqlServerTableFunctionSyntax;
struct PostgresTableFunctionSyntax;
enum class IndexHintKind { IndexedBy, NotIndexed, Use, Force, Ignore };
enum class IndexHintScope { Default, Join, OrderBy, GroupBy };
template<class Name>
struct BasicIndexHint {
  IndexHintKind kind;
  IndexHintScope scope = IndexHintScope::Default;
  std::vector<Name> indexes;
  SourceRange origin;
};
// CockroachDB's @ hint is attached before the alias. Preserve the distinction
// between an index name (including a quoted numeric name) and a descriptor ID.
enum class CockroachHintKind {
  ForceIndex, Asc, Desc, NoIndexJoin, NoZigzagJoin, NoFullScan, AvoidFullScan,
  IgnoreForeignKeys, ForceInvertedIndex, ForceZigzag
};
template<class Name> struct BasicCockroachTableHint {
  CockroachHintKind kind = CockroachHintKind::ForceIndex;
  std::variant<std::monostate, Name, std::uint32_t> index;
  SourceRange origin{}, indexOrigin{};
};
template<class Name> struct BasicCockroachTableHints {
  bool shorthand = false;
  std::vector<BasicCockroachTableHint<Name>> items;
  SourceRange origin{};
};
enum class SqlServerQueryHintKind {
  Recompile, ForceOrder, KeepPlan, KeepFixedPlan, OptimizeUnknown, MaxDop, MaxRecursion,
  Fast, HashJoin, MergeJoin, LoopJoin, HashGroup, OrderGroup, HashUnion, MergeUnion, ConcatUnion, UseHint
};
struct SqlServerQueryHint {
  SqlServerQueryHintKind kind;
  std::optional<std::uint32_t> argument;
  std::vector<std::string> names;
  SourceRange origin;
};
enum class SqlServerTableHintKind {
  NoExpand, Index, ForceSeek, ForceScan, HoldLock, NoLock, NoWait, PageLock,
  ReadCommitted, ReadCommittedLock, ReadPast, ReadUncommitted, RepeatableRead,
  RowLock, Serializable, Snapshot, SpatialWindowMaxCells, TableLock, TableLockX,
  UpdateLock, ExclusiveLock, KeepIdentity, KeepDefaults, IgnoreConstraints, IgnoreTriggers
};
std::string_view sqlServerTableHintName(SqlServerTableHintKind);
template<class Name>
struct BasicSqlServerTableHint {
  SqlServerTableHintKind kind;
  std::vector<std::variant<Name, std::uint32_t>> indexes;
  std::vector<Name> seekColumns;
  std::optional<std::uint32_t> spatialCells;
  SourceRange origin;
};
enum class H2RowFunctionKind { SystemRange, GenerateSeries, Unnest, Table, TableDistinct };
const char *h2RowFunctionName(H2RowFunctionKind);
constexpr bool h2TypedTable(H2RowFunctionKind kind) {
  return kind == H2RowFunctionKind::Table || kind == H2RowFunctionKind::TableDistinct;
}
template<class Name, class Qualified> struct BasicH2TableColumn {
  Name name;
  std::shared_ptr<const BasicTypeSpec<Qualified>> type;
  SourceRange origin;
};
template<class Name, class Qualified> struct BasicH2RowFunction {
  H2RowFunctionKind kind = H2RowFunctionKind::SystemRange;
  std::vector<ExprId> arguments;
  // Typed table sources have one declaration per input argument.
  std::vector<BasicH2TableColumn<Name, Qualified>> columns;
  bool withOrdinality = false;
  std::optional<std::string> rangeSchema = {};
  SourceRange origin;
};
using H2RowFunctionSyntax = BasicH2RowFunction<NamePart, QualifiedName>;
using ModelH2RowFunction = BasicH2RowFunction<std::string, std::vector<std::string>>;
enum class OracleFlashbackUnit { Scn, Timestamp };
struct OracleFlashbackPoint {
  OracleFlashbackUnit unit = OracleFlashbackUnit::Scn;
  ExprId value = 0;
  SourceRange origin;
};
struct OracleVersionRange {
  OracleFlashbackUnit unit = OracleFlashbackUnit::Scn;
  ExprId lower = 0; // Omitted expression represents MINVALUE.
  ExprId upper = 0; // Omitted expression represents MAXVALUE.
  SourceRange origin;
};
enum class NetezzaTimeMode { AsOf, Before, Between, FromTo };
struct NetezzaTimeTravel {
  NetezzaTimeMode mode = NetezzaTimeMode::AsOf;
  ExprId lower = 0, upper = 0;
  bool retentionStart = false;
  SourceRange origin;
};
enum class SnowflakeSnapshotKind { Timestamp, Offset, Statement, VersionTag, VersionReference, Version };
struct SnowflakeTimeTravel {
  SnowflakeSnapshotKind kind = SnowflakeSnapshotKind::Timestamp;
  ExprId value = 0;
  bool before = false;
  SourceRange origin;
};
template<class Qualified> struct BasicSnowflakeClone {
  Qualified source;
  std::optional<SnowflakeTimeTravel> snapshot;
  bool ignoreRetention = false;
  bool ignoreHybridTables = false;
  bool includeInternalStages = false;
  bool copyGrants = false;
  bool copyTags = false;
  bool copyComments = false;
  SourceRange origin;
};

struct TiDbSnapshot {
  ExprId timestamp = 0;
  SourceRange origin;
};
struct OracleFlashback {
  std::optional<OracleFlashbackPoint> asOf;
  std::optional<OracleVersionRange> versions;
  SourceRange origin;
};
enum class SqliteJsonWalkKind { Each, Tree, BinaryEach, BinaryTree };
struct SqliteJsonWalk {
  SqliteJsonWalkKind kind = SqliteJsonWalkKind::Each;
  std::vector<ExprId> arguments;
  bool explicitCall = true;
  SourceRange origin;
};
struct DamengCallSyntax {
  bool explicitCall = true;
  bool parenthesized = true;
};
struct OracleDatabaseLinkReference {
  std::string name;
  SourceRange origin;
};
struct OracleRowSource {
  enum class Form { Function, Collection };
  Form form = Form::Function;
  ExprId value = 0;
  SourceRange origin;
};
struct TrinoUnnest {
  std::vector<ExprId> arguments;
  bool withOrdinality = false;
  SourceRange origin;
};
template<class Name> struct BasicGoogleSqlUnnest {
  ExprId expression = 0;
  bool withOffset = false, implicit = false;
  std::optional<Name> offsetAlias;
  SourceRange origin;
};
enum class SparkGeneratorKind { Custom, Explode, PosExplode, Inline, JsonTuple, Stack, ParseUrlTuple, Range };
enum class SparkGeneratorSite { LateralView, TableReference };
template<class Qualified> struct BasicSparkGenerator {
  Qualified function;
  SparkGeneratorKind kind = SparkGeneratorKind::Custom;
  SparkGeneratorSite site = SparkGeneratorSite::LateralView;
  std::vector<ExprId> arguments;
  bool outer = false, outerFunction = false;
  SourceRange origin;
};
struct FirebirdProcedureSource {
  std::vector<ExprId> arguments;
  SourceRange origin;
};
struct DoltTableRevision {
  ExprId expression = 0;
  SourceRange origin;
  bool ignoredOnCte = false;
  bool explicitSystemTime = false;
};
template <class Name> struct BasicIoTDbPath {
  std::vector<Name> parts;
  std::vector<std::size_t> wildcards; // Part indices, excluding quoted wildcard-shaped names.
};
enum class IoTDbTreeCommandKind { ShowDatabases, ShowDevices, ShowTimeseries, DeleteDatabases, DeleteTimeseries, DeleteData };
template <class Name> struct BasicIoTDbTreeCommand {
  IoTDbTreeCommandKind kind = IoTDbTreeCommandKind::ShowTimeseries;
  std::vector<BasicIoTDbPath<Name>> paths;
  bool withDatabase = false;
};
enum class IoTDbTreeAlignment { Default, Time, Device };
struct IoTDbTreeRead {
  bool last = false;
  IoTDbTreeAlignment alignment = IoTDbTreeAlignment::Default;
  std::optional<std::uint64_t> seriesLimit, seriesOffset;
};
enum class CouchbaseSourceKind { Keyspace, Expression, Unnest };
enum class CouchbaseIndexEngine : std::uint8_t { ImplicitGsi, Gsi, Fts };
template<class Name>
struct BasicCouchbaseIndexHint {
  std::optional<Name> name;
  CouchbaseIndexEngine engine;
  SourceRange origin;
};
template<class Name> struct BasicCouchbaseSource {
  CouchbaseSourceKind kind = CouchbaseSourceKind::Keyspace;
  std::optional<Name> nameSpace;
  ExprId expression = 0, keys = 0;
  bool flatten = false, primaryKeysKeyword = false;
  std::optional<std::vector<BasicCouchbaseIndexHint<Name>>> indexes;
  SourceRange origin;
};

enum class RedshiftSuperSourceKind { Unnest, ArrayPath, ObjectUnpivot };
template<class Name> struct BasicRedshiftSuperSource {
  RedshiftSuperSourceKind kind = RedshiftSuperSourceKind::Unnest;
  ExprId input = 0;
  std::optional<Name> valueName, keyName;
  bool withOffset = false;
  SourceRange origin;
};
struct ModelRedshiftSuperSource {
  BasicRedshiftSuperSource<std::string> syntax;
  std::vector<std::size_t> argumentTables;
};

enum class SnowflakeFlattenMode { Object, Array, Both };
struct SnowflakeFlattenSyntax {
  ExprId input = 0;
  ExprId path = 0;
  std::optional<bool> outer;
  std::optional<bool> recursive;
  std::optional<SnowflakeFlattenMode> mode;
  SourceRange origin;
};
struct ModelSnowflakeFlatten {
  SnowflakeFlattenSyntax syntax;
  std::vector<std::size_t> argumentTables;
};

enum class SpannerReadArgument { StartTimestamp, EndTimestamp, PartitionToken, HeartbeatMilliseconds, ReadOptions };
std::string_view spannerReadArgumentName(SpannerReadArgument);
struct SpannerChangeRead {
  struct Argument {
    SpannerReadArgument slot;
    ExprId expression;
    SourceRange origin;
    std::string association;
  };
  std::string stream;
  std::vector<Argument> arguments;
  SourceRange origin;
  bool streamKnown = false;
};
enum class HsqlDbHistoricalReadMode { AsOf, FromTo, Between };
struct HsqlDbHistoricalRead {
  HsqlDbHistoricalReadMode mode = HsqlDbHistoricalReadMode::AsOf;
  ExprId lower = 0, upper = 0;
  SourceRange origin;
};

struct DrillFileRead {
  enum class SchemaKind { None, Inline, Path };
  struct Option {
    std::string name, value;
    TokenKind kind = TokenKind::String;
    SourceRange origin, valueOrigin;
  };
  struct Field {
    std::string name;
    std::shared_ptr<const BasicTypeSpec<std::vector<std::string>>> type;
    bool notNull = false;
    std::optional<std::string> format, defaultValue;
    std::vector<Option> properties;
    SourceRange origin;
  };
  std::vector<Option> options, schemaProperties;
  SchemaKind schemaKind = SchemaKind::None;
  std::vector<Field> fields;
  bool strict = false;
  SourceRange origin;
};

template <class Name> struct BasicYdbIndexView {
  std::optional<Name> index; // An absent name selects the primary key.
  SourceRange origin, nameOrigin;
};

template<class Name> struct BasicQuestDbTimestampOverride {
  Name column;
  SourceRange origin, columnOrigin;
};

struct TableSource {
  QualifiedName name;
  bool xuguSubpartition = false;
  std::vector<std::size_t> iotDbWildcards;
  bool sqlServerTableVariable = false;
  std::optional<NamePart> alias;
  JoinKind join = JoinKind::First;
  ExprId condition = 0;
  SourceRange range;
  QueryId query = 0;
  RelationId lateralLeft = 0;
  RelationId lateralOuter = 0; // Earlier PostgreSQL FROM list items.
  TableInheritance inheritance = TableInheritance::Default;
  IndirectOptional<TableSampling> sampling = {};
  IndirectOptional<OracleFlashback> oracleFlashback = {};
  IndirectOptional<SqliteJsonWalk> sqliteJsonWalk = {};
  std::optional<TiDbSnapshot> tiDbSnapshot;
  IndirectOptional<NetezzaTimeTravel> netezzaTimeTravel;
  std::shared_ptr<const HsqlDbHistoricalRead> hsqlDbHistory;
  IndirectOptional<SnowflakeTimeTravel> snowflakeTimeTravel;
  IndirectOptional<DoltTableRevision> doltRevision;
  bool finalRead = false;
  IndirectOptional<ClickHouseSampling> clickHouseSampling = {};
  std::optional<ClickHouseMergeSource> clickHouseMerge = {};
  std::shared_ptr<const JsonTableSyntax> jsonTable;
  std::shared_ptr<const PostgresJsonTableSyntax> postgresJsonTable = {};
  std::vector<NamePart> columnAliases = {};
  std::shared_ptr<const PivotSyntax> pivot;
  std::shared_ptr<const UnpivotSyntax> unpivot;
  IndirectOptional<RowMatchSyntax> rowMatch = {};
  PostgresRowFunction postgresFunction=PostgresRowFunction::None;
  std::optional<NamePart> ordinalityColumn = {};
  bool inferredFunctionAlias = false;
  std::size_t functionColumnAliases = 0;
  std::shared_ptr<const SqlServerTableFunctionSyntax> sqlServerFunction;
  std::shared_ptr<const PostgresTableFunctionSyntax> postgresTableFunction;
  std::shared_ptr<const SpannerChangeRead> spannerChangeRead;
  bool sourceLateralKeyword = false;
  IndirectOptional<H2RowFunctionSyntax> h2RowFunction = {};
  std::shared_ptr<const SnowflakeFlattenSyntax> snowflakeFlatten;
  std::shared_ptr<const BasicRedshiftSuperSource<NamePart>> redshiftSuperSource;
  std::vector<NamePart> partitionSelection;
  SourceRange partitionSelectionRange;
  std::vector<BasicIndexHint<NamePart>> indexHints;
  std::shared_ptr<const BasicCockroachTableHints<NamePart>> cockroachHints = {};
  std::vector<BasicSqlServerTableHint<NamePart>> sqlServerHints;
  IndirectOptional<OracleDatabaseLinkReference> oracleDatabaseLink = {};
  std::optional<OracleRowSource> oracleRowSource = {};
  IndirectOptional<TrinoUnnest> trinoUnnest = {};
  std::shared_ptr<const BasicGoogleSqlUnnest<NamePart>> googleSqlUnnest = {};
  std::shared_ptr<const BasicSparkGenerator<QualifiedName>> sparkGenerator = {};
  IndirectOptional<BasicCouchbaseSource<NamePart>> couchbaseSource;
  IndirectOptional<FirebirdProcedureSource> firebirdProcedure = {};
  ExprId derbyTableFunction = 0;
  std::shared_ptr<const DrillFileRead> drillFileRead;
  std::shared_ptr<const BasicInformixRelationLocation<NamePart>> informixLocation;
  IndirectOptional<BasicYdbIndexView<NamePart>> ydbIndexView;
  IndirectOptional<BasicQuestDbTimestampOverride<NamePart>> questDbTimestampOverride;
};
struct ClickHouseOrderFill {
  ExprId from = 0, to = 0, step = 0, staleness = 0;
  SourceRange origin, fillKeyword, fromKeyword, toKeyword, stepKeyword, stalenessKeyword;
};
struct ClickHouseInterpolationItem {
  ExprId target = 0, expression = 0;
  SourceRange origin;
};
struct ClickHouseInterpolation {
  bool explicitList = false;
  std::vector<ClickHouseInterpolationItem> items;
  SourceRange origin;
};
struct OrderItem {
  ExprId expression = 0;
  bool descending = false;
  std::string nulls;
  bool explicitAscending = false;
  std::shared_ptr<const ClickHouseOrderFill> clickHouseFill = {};
};
struct SparkPartitioning {
  std::vector<ExprId> keys;
  std::vector<OrderItem> localOrder;
  bool cluster = false;
  SourceRange origin;
};
struct GroupedRowLimit {
  ExprId count = 0, offset = 0;
  std::vector<ExprId> keys;
  bool all = false;
  std::vector<OrderItem> order;
  SourceRange origin;
};
enum class CouchbaseProjectionMode { Raw, Value, Element };
struct CouchbaseInsert {
  ExprId key = 0, value = 0, options = 0;
  bool upsert = false, primaryKeyword = false, valuesRolesWritten = false, valuesOptionsWritten = false;
  SourceRange origin;
};
enum class CouchbaseUpdateKind : std::uint8_t { Set, Unset, SetExpiration };
struct CouchbaseUpdateIterator {
  std::size_t item;
  std::optional<std::size_t> position;
  ExprId input;
  bool within, startsGroup;
  SourceRange origin;
};
struct CouchbaseUpdateTerm {
  CouchbaseUpdateKind kind;
  ExprId target, value = 0;
  SourceRange origin;
  std::vector<CouchbaseUpdateIterator> iterators;
  ExprId when = 0;
};
enum class CouchbaseBindingKind : std::uint8_t { Let, GroupKey, GroupRows, Letting, IterationItem, IterationPosition };
template<class Name>
struct BasicCouchbaseBinding {
  CouchbaseBindingKind kind;
  Name name;
  ExprId value = 0;
  SourceRange origin;
};
enum class LimitSyntax { None, LimitOffset, CommaLimit, Fetch, Top, FirebirdFirstSkip, FirebirdRows, InformixProjection, HsqlPrefix, SqlAnywhereFirst, SqlAnywhereTop, TimesTenFirst, TimesTenRows, SapAseRows };
struct TdengineDuration {
  std::uint64_t amount;
  char unit;
  SourceRange origin;
};
struct TdengineWindow {
  std::optional<TdengineDuration> interval, offset, sliding;
  std::vector<ExprId> keys, fillValues;
  std::string fillMode;
  SourceRange origin;
};
struct QuestDbLatest {
  ExprId timestamp = 0;
  std::vector<ExprId> keys;
  SourceRange origin;
};
enum class QuestDbFillKind { None, Null, Previous, Linear, Value };
enum class QuestDbSampleAlignment { Calendar, FirstObservation };
struct QuestDbFill {
  QuestDbFillKind kind;
  ExprId value;
  SourceRange origin;
};
struct QuestDbSample {
  std::uint64_t amount = 1;
  char unit = 0;
  std::optional<QuestDbSampleAlignment> alignment;
  std::vector<QuestDbFill> fill;
  SourceRange origin;
};
struct RowNumberRange {
  ExprId first = 0, last = 0;
  SourceRange origin;
};
enum class RowLimitUnit { Rows, Percent };
struct RowLimit {
  ExprId count = 0, offset = 0;
  LimitSyntax syntax = LimitSyntax::None;
  bool withTies = false;
  RowLimitUnit unit = RowLimitUnit::Rows;
  std::optional<RowNumberRange> rowNumberRange;
};
enum class RowLockStrength { Update, Share, NoKeyUpdate, KeyShare };
std::string_view rowLockStrengthName(RowLockStrength);
enum class RowLockWait { Wait, NoWait, SkipLocked, Forever };
std::string_view rowLockWaitName(RowLockWait);
enum class RowLockWaitUnit { Seconds, Milliseconds, Microseconds };
std::string_view rowLockWaitUnitName(RowLockWaitUnit);
struct RowLockDuration {
  std::string interval;
  RowLockWaitUnit unit;
};
template<class Name> struct BasicRowLock {
  RowLockStrength strength = RowLockStrength::Update;
  RowLockWait wait = RowLockWait::Wait;
  std::vector<Name> targets;
  bool legacyShare = false;
  SourceRange origin;
  std::optional<std::string> waitSeconds = {}; // Native numeric spelling, including fractional waits.
  std::optional<RowLockDuration> explicitWait = {};
  bool checkAtCommit = false;
};
using RowLockSyntax = BasicRowLock<QualifiedName>;
using ModelRowLock = BasicRowLock<std::vector<std::string>>;
enum class Db2Isolation { UncommittedRead, CursorStability, ReadStability, RepeatableRead };
enum class Db2KeepLocks { Share, Update, Exclusive };
enum class DerbyCursorMode { ReadOnly, FetchOnly, Update };
template<class Name> struct BasicDerbyCursorClause {
  std::optional<DerbyCursorMode> mode;
  std::optional<Db2Isolation> isolation;
  std::vector<Name> columns;
  SourceRange origin;
};
struct Db2IsolationSetting {
  std::optional<Db2Isolation> level;
  SourceRange origin;
};
struct Db2BusinessPortion {
  ExprId from = 0, to = 0;
  SourceRange origin;
};
template<class Name> struct BasicDb2BusinessPeriod {
  Name start, end;
  SourceRange origin;
};
struct Db2LockTimeoutSetting {
  std::optional<int> seconds; // -1 waits indefinitely, 0 returns immediately.
  std::string hostVariable; // An empty value with no seconds uses the database default.
  SourceRange origin;
};

enum class FirebirdDecFloatRounding { Ceiling, Up, HalfUp, HalfEven, HalfDown, Down, Floor, Reround };
struct FirebirdDecFloatTraps {
  std::uint8_t mask = 0;
};
struct FirebirdSessionReset {};
struct FirebirdTimeZoneSetting {
  std::optional<std::string> zone; // LOCAL restores the attachment's original zone.
  SourceRange origin;
  std::shared_ptr<const FirebirdLiteralCharset> charset;
  bool binary = false;
};
struct FirebirdSessionSyntax {
  std::variant<FirebirdSessionReset, FirebirdDecFloatRounding, FirebirdDecFloatTraps, FirebirdTimeZoneSetting> action;
  SourceRange origin;
};
struct FirebirdDecFloatContext {
  std::optional<FirebirdDecFloatRounding> rounding;
  std::optional<FirebirdDecFloatTraps> traps;
};

struct SapAseIsolation {
  std::uint8_t level = 0;
  bool numeric = false;
  SourceRange origin;
};
enum class SapAseLockScheme { AllPages, DataPages, DataRows };
struct SapAseTableLock {
  SapAseLockScheme scheme;
  SourceRange origin;
};
enum class SapAseDmlLogging { Full, Minimal };
template<class Name> struct BasicSapAseSelectInto {
  std::optional<Name> segment;
  std::optional<SapAseDmlLogging> logging;
  SourceRange origin;
};

struct Db2ReadOptions {
  SourceRange origin;
  std::optional<Db2Isolation> isolation;
  std::optional<Db2KeepLocks> keepLocks;
  std::optional<std::uint32_t> optimizeForRows;
  bool readOnly = false;
};
std::string_view db2IsolationName(Db2Isolation);
std::string_view db2KeepLocksName(Db2KeepLocks);

enum class SqlServerOutputMode { Browse, JsonAuto, JsonPath, XmlRaw, XmlAuto, XmlExplicit, XmlPath };
enum class XmlElementPolicy { None, Default, Absent, XsiNil };
constexpr bool isSqlServerJsonOutput(SqlServerOutputMode mode) {
  return mode == SqlServerOutputMode::JsonAuto || mode == SqlServerOutputMode::JsonPath;
}
std::string_view sqlServerOutputName(SqlServerOutputMode);
enum class ExasolPreferenceKind { Predicate, High, Low, Group, Inverse, Plus, PriorTo };
enum class TeradataSampleAmountKind { Count, Fraction };
struct TeradataSample {
  struct Amount {
    std::string spelling;
    SourceRange origin;
  };
  struct Group {
    ExprId predicate = 0; // Zero identifies an unconditional sample or the ELSE stratum.
    TeradataSampleAmountKind kind = TeradataSampleAmountKind::Count;
    std::vector<Amount> amounts;
    SourceRange origin;
  };
  bool withReplacement = false, randomizedAllocation = false, stratified = false;
  std::vector<Group> groups;
  SourceRange origin;
};

struct ExasolSkyline {
  struct Term {
    ExasolPreferenceKind kind;
    ExprId expression = 0;
    // One-based indices into terms. Children precede the parent.
    std::size_t left = 0, right = 0;
    SourceRange origin;
  };
  std::vector<Term> terms;
  std::vector<ExprId> partitionBy;
  std::size_t root = 0;
  SourceRange origin;
};
struct OracleHierarchy {
  ExprId startWith = 0, connectBy = 0;
  bool noCycle = false;
  SourceRange startWithRange, connectByRange, orderSiblingsRange;
};
struct SqlServerOutput {
  SqlServerOutputMode mode = SqlServerOutputMode::Browse;
  ExprId rowName = 0, rootName = 0, schemaNamespace = 0;
  bool root = false, includeNullValues = false, withoutArrayWrapper = false;
  bool typedXml = false, binaryBase64 = false, xmlData = false, xmlSchema = false;
  XmlElementPolicy elements = XmlElementPolicy::None;
  SourceRange origin;
};
enum class SelectIntoMode { FirstRowOrNull, ExactlyOne, SingleRowOrUnchanged };
struct SelectIntoAssignment {
  SourceRange origin;
  std::vector<std::uint32_t> targets;
  SelectIntoMode mode = SelectIntoMode::FirstRowOrNull;
  bool recordTarget = false;
  struct Field {
    std::size_t target;
    std::vector<std::string> path;
    SourceRange origin;
  };
  std::vector<Field> fields = {};
  bool mariaDbRecordFieldWidth = false; // MariaDB 13.0 checks the parent row width for a sole field destination.
};
enum class CteMaterialization { Default, Materialized, NotMaterialized };
enum class CteSearchOrder { DepthFirst, BreadthFirst };
template<class Name>
struct BasicCteSearch {
  CteSearchOrder order;
  std::vector<Name> keys;
  Name sequenceColumn;
  SourceRange origin;
};
template<class Name>
struct BasicCteCycle {
  std::vector<Name> keys;
  Name markColumn, pathColumn;
  ExprId markValue = 0, defaultValue = 0;
  SourceRange origin;
};
template<class Name> struct BasicClickHouseScalar {
  Name name;
  ExprId expression;
  SourceRange origin;
};
using ClickHouseScalars = std::vector<BasicClickHouseScalar<NamePart>>;
struct ClickHouseScalarReference {
  QueryId scope = 0;
  ExprId expression = 0;
};
struct CommonTableExpression {
  NamePart name;
  std::vector<NamePart> columns;
  QueryId query = 0;
  SourceRange range;
  CteMaterialization materialization = CteMaterialization::Default;
  std::optional<BasicCteSearch<NamePart>> search;
  std::optional<BasicCteCycle<NamePart>> cycle;
};
enum class VitessDestination : std::uint8_t { Default, Shard, KeyspaceId, KeyRange };
enum class VitessTablet : std::uint8_t { Default, Unknown, Primary, Replica, RdOnly, Spare, Experimental, Backup, Restore, Drained };
struct VitessRoutingTarget {
  std::string written, keyspace;
  VitessDestination destination = VitessDestination::Default;
  std::string shard, keyspaceId, low, high;
  VitessTablet tablet = VitessTablet::Default;
  std::optional<std::string> tabletCell;
  std::uint32_t tabletUid = 0;
  SourceRange origin;
};
enum class VitessVSchemaAction : std::uint8_t {
  CreateVindex, DropVindex, AddTable, DropTable, AddSequence, DropSequence,
  AttachVindex, DetachVindex, AddAutoIncrement, DropAutoIncrement
};
enum class VitessVindexValueKind : std::uint8_t { Identifier, String, Integer };
template<class Name, class Qualified> struct BasicVitessVindexParameter {
  Name name;
  VitessVindexValueKind kind = VitessVindexValueKind::Identifier;
  Qualified identifier;
  std::string literal;
  SourceRange origin;
};
template<class Name, class Qualified> struct BasicVitessVSchema {
  VitessVSchemaAction action = VitessVSchemaAction::AddTable;
  Qualified object, sequence;
  std::optional<Name> indexName, indexType;
  std::vector<std::pair<Name, SourceRange>> columns;
  std::vector<BasicVitessVindexParameter<Name, Qualified>> parameters;
  SourceRange origin;
};
using VitessVSchemaSyntax = BasicVitessVSchema<NamePart, QualifiedName>;
using ModelVitessVSchema = BasicVitessVSchema<std::string, std::vector<std::string>>;
enum class VitessShowKind : std::uint8_t {
  Keyspaces, Shards, Tablets, Target, ReplicationStatus, MetadataVariables,
  VSchemaTables, VSchemaKeyspaces, VSchemaVindexes, Migrations, MigrationLogs,
  ThrottledApps, ThrottlerStatus, GlobalGtid, GlobalVGtid
};
template<class Qualified> struct BasicVitessShow {
  VitessShowKind kind = VitessShowKind::Keyspaces;
  Qualified table;
  std::shared_ptr<const VitessRoutingTarget> route;
  std::optional<std::string> migrationId;
  ExprId pattern = 0, filter = 0;
  bool filterIgnored = false;
  SourceRange origin;
};
using VitessShowSyntax = BasicVitessShow<QualifiedName>;
using ModelVitessShow = BasicVitessShow<std::vector<std::string>>;
enum class VitessExplainMode : std::uint8_t { Plan, Queries, All, Trace, Keys };
struct VitessExplain {
  VitessExplainMode mode = VitessExplainMode::Plan;
  std::optional<SourceRange> executeDmlDirective;
  bool allowDml = false;
  bool executes() const {
    return mode == VitessExplainMode::Queries || mode == VitessExplainMode::All || mode == VitessExplainMode::Trace;
  }
  SourceRange origin;
};
enum class VitessSequenceCache : std::uint8_t { Default, Cache, NoCache };
struct VitessSequenceRead {
  ExprId count = 0;
  VitessSequenceCache cache = VitessSequenceCache::Default;
  bool implicitCount = false, forSpelling = false;
  SourceRange origin;
};

} // namespace quesail::sql::compiler
