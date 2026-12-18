#pragma once

#include "ast_expr.hpp"
#include "dialect_ext.hpp"

namespace quesail::sql::compiler {

enum class StatementKind {
  Select,
  Insert,
  Update,
  Delete,
  Create,
  Alter,
  Drop,
  Truncate,
  Rename,
  Comment,
  Call,
  Merge,
  Inspect,
  Transaction,
  Prepared,
  Role,
  Pragma,
  Vacuum,
  Trigger,
  TriggerSet,
  Package,
  Copy,
  SqliteMaintenance,
  LockTable,
  RowPolicy,
  Explain,
  Cursor,
  MultiInsert,
  DeclareTableVariable,
  UnlockTables,
  MySqlHandler,
  SqlServerUpdateStatistics,
  PostgresStatistics,
  SqlServerCreateStatistics,
  SqlServerDropStatistics,
  TiDbRecovery,
  OracleSession,
  TiDbIndexAdvisor,
  Db2SetSchema,
  Db2SetIsolation,
  Db2SetPath,
  Db2SetLockTimeout,
  FirebirdSession,
  PostgresSearchPath,
  MySqlSetVariables,
  MySqlSignal,
  RefreshMaterializedView,
  PostgresExtension,
  PostgresRuntimeSetting,
  Grant,
  Revoke,
  PostgresRepack,
  PostgresWalWait,
  Deny,
  SqlServerSet,
  PostgresListen,
  PostgresNotify,
  PostgresUnlisten,
  MySqlLoadData,
  SqlServerDeclareScalar,
  SqlServerAssignScalar,
  PostgresRole,
  OracleSynonym, MySqlAccount, MySqlReplication, OracleStorage, PostgresReindex, PostgresPublication, PostgresSubscription,
  OracleDatabaseLink, PostgresForeignData, PostgresEventTrigger, TrinoSession, DamengIdentityInsert,
  MySqlDo,
  UseSchema,
  YdbDeclare,
  DrillCommand, PinotSetOption, SqlAnywhereSetOption, SqlAnywhereVariable, NetezzaMaintenance, AthenaUnload, AthenaRepairTable, H2SetMode, MySqlNdbStorage,
  SpannerChangeStream, InformixDatabaseSession, PostgresAnalyze, PostgresCheckpoint, PostgresCluster,
  ClickHouseSet,
  OlapMetadataRefresh,
  DorisBuildIndex, DorisCancelBuildIndex, DorisCreateIndexPolicy, DorisDropIndexPolicy
};

enum class SqlServerSetOption {
  AnsiDefaults, AnsiNullDfltOff, AnsiNullDfltOn, AnsiNulls, AnsiPadding, AnsiWarnings,
  ArithAbort, ArithIgnore, ConcatNullYieldsNull, CursorCloseOnCommit, FmtOnly, ForcePlan,
  ImplicitTransactions, NoCount, NumericRoundAbort, QuotedIdentifier, RemoteProcTransactions,
  XactAbort, StatisticsIo, StatisticsProfile, StatisticsTime, StatisticsXml,
  BabelfishShowplanAll, BabelfishStatisticsProfile
};
struct SqlServerSet {
  std::vector<SqlServerSetOption> options;
  bool enabled = false;
};

enum class PgWalWaitMode { StandbyReplay, StandbyWrite, StandbyFlush, PrimaryFlush };
std::string_view pgWalWaitModeName(PgWalWaitMode);
struct PgWalWait {
  std::uint64_t lsn = 0;
  SourceRange lsnOrigin;
  std::optional<PgWalWaitMode> mode;
  std::optional<int> timeoutMilliseconds;
  std::optional<bool> noThrow;
};
enum class PgRepackOption { Verbose, Analyze, Concurrently };
std::string_view pgRepackOptionName(PgRepackOption);
struct PgRepackSettings {
  std::optional<bool> verbose, analyze, concurrently;
};
template<class Name, class Qualified> struct BasicPgRepack {
  PgRepackSettings settings;
  Qualified table;
  SourceRange tableOrigin;
  std::vector<Name> columns;
  std::vector<SourceRange> columnOrigins;
  bool usingIndex = false;
  std::optional<Name> index;
  SourceRange indexOrigin;
  bool partitionedTarget = false;
};
using PgRepackSyntax = BasicPgRepack<NamePart, QualifiedName>;
using ModelPgRepack = BasicPgRepack<std::string, std::vector<std::string>>;

enum class PgReindexTarget { Index, Table, Schema, Database, System };
std::string_view pgReindexTargetName(PgReindexTarget);
template<class Name, class Qualified> struct BasicPgReindex {
  PgReindexTarget target = PgReindexTarget::Index;
  Qualified name;
  SourceRange targetOrigin, nameOrigin;
  std::optional<bool> verbose, concurrently;
  std::optional<Name> tablespace;
  bool concurrentlyKeyword = false;
  bool partitionedTarget = false;
  bool usesConcurrentRebuild() const { return concurrentlyKeyword || concurrently.value_or(false); }
};
using PgReindexSyntax = BasicPgReindex<NamePart, QualifiedName>;
using ModelPgReindex = BasicPgReindex<std::string, std::vector<std::string>>;
template<class Name, class Qualified> struct BasicPgCluster {
  Qualified table;
  std::optional<Name> index;
  std::optional<bool> verbose;
  bool parenthesizedOptions = false;
  bool partitioned = false;
  SourceRange tableOrigin;
};
using PgClusterSyntax = BasicPgCluster<NamePart, QualifiedName>;
using ModelPgCluster = BasicPgCluster<std::string, std::vector<std::string>>;

enum class SqlServerSecurable {
  Implicit, Object, Schema, Database, Type, User, Role, ApplicationRole, Login, ServerRole, Assembly, Endpoint,
  Certificate, AsymmetricKey, SymmetricKey, FullTextCatalog, FullTextStoplist, SearchPropertyList,
  DatabaseScopedCredential, XmlSchemaCollection, MessageType, Contract, Service, RemoteServiceBinding, Route
};
enum class SqlServerPrincipalKind { Named, Public, Null };
template<class Name, class Qualified> struct BasicSqlServerPermissionChange {
  struct Permission {
    std::string name;
    std::vector<Name> columns;
    std::vector<SourceRange> columnOrigins;
    SourceRange origin;
    bool privilegesSpelling = false;
  };
  struct Principal {
    SqlServerPrincipalKind kind = SqlServerPrincipalKind::Named;
    std::optional<Name> name;
    SourceRange origin;
  };
  std::vector<Permission> permissions;
  SqlServerSecurable securable = SqlServerSecurable::Implicit;
  bool explicitSecurable = false;
  Qualified target;
  SourceRange targetOrigin;
  std::vector<Name> targetColumns;
  std::vector<SourceRange> targetColumnOrigins;
  std::vector<Principal> principals;
  std::optional<Name> asPrincipal;
  bool grantOption = false, grantOptionFor = false, cascade = false, revokeTo = false;
};
using SqlServerPermissionSyntax = BasicSqlServerPermissionChange<NamePart, QualifiedName>;
using ModelSqlServerPermission = BasicSqlServerPermissionChange<std::string, std::vector<std::string>>;
enum class MySqlDiagnosticField {
  ClassOrigin, SubclassOrigin, MessageText, ErrorNumber, ConstraintCatalog,
  ConstraintSchema, ConstraintName, CatalogName, SchemaName, TableName, ColumnName, CursorName,
  ReturnedSqlstate, RowNumber, Number, RowCount
};
struct MySqlSignalSpec {
  struct Assignment {
    MySqlDiagnosticField field = MySqlDiagnosticField::MessageText;
    SourceRange origin;
  };
  std::string sqlState;
  std::optional<std::string> conditionName;
  std::vector<Assignment> assignments;
  SourceRange stateOrigin, origin;
  bool resignal = false;
};
enum class MySqlSetTargetKind { UserVariable, SystemVariable, DoubleAtSystemVariable };
enum class MySqlSetScope { Implicit, Session, Global, Persist, PersistOnly };
struct MySqlSetTarget {
  MySqlSetTargetKind kind = MySqlSetTargetKind::SystemVariable;
  MySqlSetScope scope = MySqlSetScope::Implicit;
  std::vector<std::string> name;
  SourceRange origin;
};
enum class MySqlFileDelimiterKind { FieldTerminated, FieldEnclosed, FieldOptionallyEnclosed, FieldEscaped, LineStarting, LineTerminated };
struct MySqlFileDelimiter {
  MySqlFileDelimiterKind kind;
  std::string value;
  SourceRange origin;
};
struct MySqlFileFormat {
  std::optional<std::string> characterSet;
  std::vector<MySqlFileDelimiter> delimiters;
};
enum class MySqlIntoPlacement { Projection, BeforeLock, Trailing };
using MySqlFileOutputPlacement = MySqlIntoPlacement;
struct MySqlFileOutput {
  MySqlFileOutputPlacement placement = MySqlFileOutputPlacement::Trailing;
  bool dumpFile = false;
  std::string filePath;
  MySqlFileFormat format;
  SourceRange origin;
};
struct MySqlSelectInto {
  struct Target {
    std::string name; // Canonical local name or a quoted or unquoted @variable.
    SourceRange origin;
    bool userVariable = false;
    std::uint32_t localSymbol = 0; // Bound by lowering in the enclosing routine.
  };
  MySqlIntoPlacement placement = MySqlIntoPlacement::Trailing;
  std::vector<Target> targets;
  SourceRange origin;
};
struct MySqlExpressionWrite {
  std::string userVariable;
  SourceRange origin;
};
enum class MySqlLoadPriority { Default, Low, Concurrent };
enum class MySqlLoadDuplicates { Default, Replace, Ignore };
struct MySqlLoadField {
  std::optional<std::size_t> column; // Index in the statement's list of target columns.
  std::string userVariable;
};
struct MySqlLoadData {
  MySqlLoadPriority priority = MySqlLoadPriority::Default;
  MySqlLoadDuplicates duplicates = MySqlLoadDuplicates::Default;
  bool local = false;
  std::string filePath;
  SourceRange fileOrigin;
  MySqlFileFormat format;
  std::optional<std::uint64_t> skipRows;
  std::optional<std::vector<MySqlLoadField>> inputFields;
};
enum class PgSearchPathAction { Set, SetLocal, Reset, Show };
struct PgSearchPathEntry {
  std::string name;
  bool numeric = false;
};
struct PgSearchPath {
  PgSearchPathAction action = PgSearchPathAction::Set;
  bool useDefault = false;
  std::vector<PgSearchPathEntry> schemas;
};
enum class IvorySqlMode { PostgreSQL, Oracle };
enum class EdbCompatibilitySetting { Date, Strings, GreatestLeast, DefaultWithRowIds };
struct EdbCompatibility {
  bool dateColumnsTimestamp = false;
  bool concatenateNullAsEmpty = false;
  bool greatestLeastPropagateNull = true;
  bool defaultWithRowIds = false;
  bool &value(EdbCompatibilitySetting setting) {
    switch (setting) {
    case EdbCompatibilitySetting::Date: return dateColumnsTimestamp;
    case EdbCompatibilitySetting::Strings: return concatenateNullAsEmpty;
    case EdbCompatibilitySetting::GreatestLeast: return greatestLeastPropagateNull;
    case EdbCompatibilitySetting::DefaultWithRowIds: return defaultWithRowIds;
    }
    return dateColumnsTimestamp;
  }
};
enum class PgSettingAction { Set, SetLocal, Reset, Show };
enum class PgSettingForm { Parameter, All, TimeZone };
enum class LocalNamePolicy { PreferLocals, PreferColumns, ErrorOnConflict };
enum class PgSettingValueKind { Text, Number, Interval, Default, EmptyList };
enum class PgSettingIntervalFields { Unspecified, Hour, HourToMinute };
struct PgSettingValue {
  PgSettingValueKind kind = PgSettingValueKind::Text;
  std::string value;
  SourceRange origin;
  PgSettingIntervalFields intervalFields = PgSettingIntervalFields::Unspecified;
  std::optional<int> intervalPrecision = {};
};
enum class RedshiftSuperOption { CaseSensitiveAttributes, CaseSensitiveIdentifiers, NullOnNavigationError,
                                 NullOnCastError, NullOnParseError };
struct RedshiftSuperSettings {
  bool caseSensitiveAttributes = false;
  bool caseSensitiveIdentifiers = false;
  bool nullOnNavigationError = true;
  bool nullOnCastError = true;
  bool nullOnParseError = false;
  bool &value(RedshiftSuperOption);
};
struct PgRuntimeSetting {
  struct SystemOptions {
    SourceRange origin;
    std::optional<SourceRange> cluster, reload, force;
  };
  struct RoutineNamePolicy {
    std::optional<LocalNamePolicy> value; // DEFAULT or RESET restores the starting policy.
  };
  struct IvoryCompatibility {
    std::optional<IvorySqlMode> value;
    bool valid = true;
  };
  struct PolarPartitionValidation {
    std::optional<bool> skip; // DEFAULT, RESET and SHOW carry no Boolean assignment.
  };
  struct EdbAssignment {
    EdbCompatibilitySetting setting;
    std::optional<bool> enabled;
  };
  PgSettingAction action = PgSettingAction::Set;
  PgSettingForm form = PgSettingForm::Parameter;
  std::vector<std::string> parameter;
  SourceRange parameterOrigin;
  std::vector<PgSettingValue> values;
  std::optional<RoutineNamePolicy> routineNamePolicy;
  std::optional<PolarPartitionValidation> polarPartitionValidation;
  std::optional<IvoryCompatibility> ivoryCompatibility;
  std::optional<EdbAssignment> edbAssignment;
  struct RedshiftAssignment {
    RedshiftSuperOption option;
    std::optional<bool> enabled;
  };
  std::optional<RedshiftAssignment> redshiftAssignment;
  struct CrateObjectKeyPolicy { std::optional<bool> errorOnUnknownKey; };
  std::optional<CrateObjectKeyPolicy> crateObjectKeyPolicy;
  std::optional<SystemOptions> system;
};
template <class Name> struct BasicPgNotification {
  std::optional<Name> channel; // Absent for UNLISTEN *.
  std::optional<std::string> payload;
  SourceRange payloadOrigin;
};
struct Db2zIdentifier {
  std::string name;
  SourceRange origin;
};
enum class Db2zEncoding : std::uint8_t { Ascii, Ebcdic, Unicode };
struct Db2zEncodingClause {
  Db2zEncoding scheme;
  SourceRange origin;
};
struct Db2zCodePage {
  std::uint64_t number;
  SourceRange origin;
};
struct Db2zDatabaseOptions {
  std::optional<Db2zIdentifier> storageGroup, bufferPool, indexBufferPool, member;
  std::optional<Db2zEncodingClause> encoding;
  std::optional<Db2zCodePage> ccsid;
  std::optional<SourceRange> workFile;
};
struct Db2zStorageGroupOptions {
  std::vector<Db2zIdentifier> volumes, addVolumes, removeVolumes;
  std::optional<Db2zIdentifier> catalog, dataClass, managementClass, storageClass;
  // An empty identifier name represents explicit NO KEY LABEL.
  std::optional<Db2zIdentifier> keyLabel;
};
template<class T> struct Db2zSpaceValue {
  T value;
  SourceRange origin;
};
enum class Db2zStorageOwner : std::uint8_t { Db2, User };
enum class Db2zSpaceLayout : std::uint8_t { Growth, Range };
enum class Db2zPageNumbering : std::uint8_t { Absolute, Relative };
enum class Db2zCompression : std::uint8_t { None, Default, FixedLength, Huffman };
enum class Db2zGroupCache : std::uint8_t { Changed, All, System, None };
enum class Db2zLockSize : std::uint8_t { Any, Space, Page, Row, Table };
enum class Db2zWorkUse : std::uint8_t { Sort, DeclaredTemporaryTable };
struct Db2zSpaceAllocation {
  Db2zStorageOwner owner;
  Db2zIdentifier target;
};
struct Db2zSpaceTuning {
  std::optional<Db2zSpaceAllocation> allocation;
  std::optional<Db2zSpaceValue<std::int64_t>> primaryKilobytes, secondaryKilobytes, updateFreePercent;
  std::optional<Db2zSpaceValue<std::uint64_t>> dataSetGigabytes, freePage, freePercent;
  std::optional<Db2zSpaceValue<bool>> erase, trackMod;
  std::optional<Db2zSpaceValue<Db2zCompression>> compression;
  std::optional<Db2zSpaceValue<Db2zGroupCache>> groupCache;
};
struct Db2zSpacePartition {
  Db2zSpaceValue<std::uint64_t> number;
  Db2zSpaceTuning tuning;
};
struct Db2zTableSpaceOptions {
  std::optional<Db2zIdentifier> database, bufferPool;
  std::optional<Db2zSpaceLayout> layout;
  std::optional<Db2zSpaceValue<Db2zPageNumbering>> pageNumbering;
  std::optional<Db2zSpaceValue<std::uint64_t>> initialPartitions, maxPartitions, segmentPages, maxRows, insertAlgorithm;
  std::optional<Db2zSpaceValue<std::optional<std::uint64_t>>> lockMax; // Empty value denotes SYSTEM.
  std::optional<Db2zSpaceValue<Db2zLockSize>> lockSize;
  std::optional<Db2zEncodingClause> encoding;
  std::optional<Db2zCodePage> ccsid;
  std::optional<Db2zSpaceValue<bool>> close, define, logged, lockPart;
  std::optional<Db2zSpaceValue<Db2zWorkUse>> workUse;
  std::optional<SourceRange> memberCluster, dropPendingChanges;
  Db2zSpaceTuning tuning;
  std::vector<Db2zSpacePartition> partitions;
};
struct Db2zStorageCommand {
  Db2zIdentifier name;
  std::variant<Db2zDatabaseOptions, Db2zStorageGroupOptions, Db2zTableSpaceOptions> options;
  SourceRange origin;
};
struct Db2zTableLocation {
  enum class Kind : std::uint8_t { Unqualified, Database, TableSpace };
  Kind kind;
  std::optional<Db2zIdentifier> database, target;
  SourceRange origin;
};
enum class Db2zTableAudit : std::uint8_t { None, Changes, All };
struct Db2zEditProcedure {
  Db2zIdentifier program;
  std::optional<Db2zSpaceValue<bool>> rowAttributes;
};
struct Db2zTableOptions {
  std::optional<Db2zTableLocation> location;
  std::optional<Db2zEncodingClause> encoding;
  std::optional<Db2zEditProcedure> editProcedure;
  std::optional<Db2zIdentifier> validationProcedure;
  std::optional<Db2zSpaceValue<std::uint64_t>> obid;
  std::optional<Db2zSpaceValue<Db2zTableAudit>> audit;
  std::optional<Db2zSpaceValue<bool>> restrictOnDrop, dataCapture, logged, volatileTable, append;
};
enum class Db2iLabelStyle : std::uint8_t { ObjectText, ColumnText, ColumnHeading };
template<class Name> struct BasicDb2iLabelEntry {
  std::optional<Name> column, resolvedColumn;
  Db2iLabelStyle style = Db2iLabelStyle::ObjectText;
  std::string text;
  SourceRange columnOrigin, textOrigin;
};
template<class Name, class Qualified> struct BasicDb2iLabel {
  Qualified table;
  std::vector<BasicDb2iLabelEntry<Name>> entries;
  SourceRange origin, tableOrigin;
};
using Db2iLabelSyntax = BasicDb2iLabel<NamePart, QualifiedName>;
using ModelDb2iLabel = BasicDb2iLabel<std::string, std::vector<std::string>>;

enum class Db2SchemaValueKind { Identifier, String, Authorization, HostVariable, Default };
struct Db2SchemaSetting {
  Db2SchemaValueKind kind = Db2SchemaValueKind::Identifier;
  std::string value;
  SourceRange origin;
};
enum class Db2PathTermKind { Identifier, String, HostVariable, SystemPath, CurrentPath, PackagePath, User };
struct Db2PathTerm {
  Db2PathTermKind kind = Db2PathTermKind::Identifier;
  std::string value;
  SourceRange origin;
};
struct Db2PathSetting {
  std::vector<Db2PathTerm> terms;
  SourceRange origin;
};
enum class OracleSessionValueKind { Identifier, String, Keyword, Number };
struct OracleSessionSetting {
  std::string parameter, value;
  OracleSessionValueKind kind = OracleSessionValueKind::String;
  SourceRange origin, valueOrigin;
};
const char *statementKindName(StatementKind);
enum class SqlServerStatisticsOptionKind {
  FullScan, Sample, Resample, All, Columns, Index, NoRecompute, PersistSamplePercent,
  Incremental, MaxDop, AutoDrop
};
std::string_view sqlServerStatisticsOptionName(SqlServerStatisticsOptionKind);
struct SqlServerStatisticsSample {
  std::uint64_t size = 0;
  bool percent = false;
};
using SqlServerStatisticsPartitions = std::vector<std::pair<std::uint64_t, std::optional<std::uint64_t>>>;
struct SqlServerStatisticsOption {
  SqlServerStatisticsOptionKind kind = SqlServerStatisticsOptionKind::FullScan;
  std::variant<std::monostate, SqlServerStatisticsSample, SqlServerStatisticsPartitions, bool, std::uint64_t> value;
  SourceRange origin;
};
template<class Name, class Qualified> struct BasicSqlServerUpdateStatistics {
  Qualified table;
  std::vector<Name> statistics;
  bool parenthesized = false;
  std::vector<SqlServerStatisticsOption> options;
  SourceRange tableOrigin;
};
using SqlServerUpdateStatisticsSyntax = BasicSqlServerUpdateStatistics<NamePart, QualifiedName>;
using ModelSqlServerUpdateStatistics = BasicSqlServerUpdateStatistics<std::string, std::vector<std::string>>;
template<class Name, class Qualified> struct BasicSqlServerCreateStatistics {
  Name name;
  Qualified table;
  SourceRange tableOrigin;
  std::vector<Name> columns;
  ExprId filter = 0;
  std::vector<SqlServerStatisticsOption> options;
};
using SqlServerCreateStatisticsSyntax = BasicSqlServerCreateStatistics<NamePart, QualifiedName>;
using ModelSqlServerCreateStatistics = BasicSqlServerCreateStatistics<std::string, std::vector<std::string>>;
template<class Name, class Qualified> struct BasicSqlServerStatisticsTarget {
  Qualified table;
  Name name;
  SourceRange origin, nameOrigin;
};
using SqlServerStatisticsTarget = BasicSqlServerStatisticsTarget<NamePart, QualifiedName>;
using ModelSqlServerStatisticsTarget = BasicSqlServerStatisticsTarget<std::string, std::vector<std::string>>;
enum class MySqlHandlerAction { Open, Read, Close };
enum class MySqlHandlerAccess { First, Next, Prev, Last, Equal, Less, LessEqual, Greater, GreaterEqual };
const char *mysqlHandlerAccess(MySqlHandlerAccess);
template<class Name, class QualifiedNameT> struct BasicMySqlHandler {
  MySqlHandlerAction action = MySqlHandlerAction::Open;
  QualifiedNameT name;
  std::optional<Name> alias, index;
  MySqlHandlerAccess access = MySqlHandlerAccess::Next;
  SourceRange nameOrigin, indexOrigin;
};
using MySqlHandlerSyntax = BasicMySqlHandler<NamePart, QualifiedName>;
using ModelMySqlHandler = BasicMySqlHandler<std::string, std::vector<std::string>>;
enum class PgExplainOptionKind { Analyze, Verbose, Costs, Settings, GenericPlan, Buffers,
                                 Serialize, Wal, Timing, Summary, Memory, Format, Io,
                                 Dist, Debug, QueryIdentifier, PlanIdentifier };
enum class PgExplainFormat { Text, Xml, Json, Yaml };
enum class PgExplainSerialize { None, Text, Binary };
struct PgExplainOption {
  PgExplainOptionKind kind = PgExplainOptionKind::Analyze;
  std::variant<bool, PgExplainFormat, PgExplainSerialize> value = true;
  SourceRange origin;
};
enum class PgCursorAction { Declare, Fetch, Move, Close };
enum class PgCursorSensitivity { Default, Asensitive, Insensitive };
enum class PgCursorScroll { Default, No, Yes };
enum class PgCursorDirection { Next, Prior, First, Last, Absolute, Relative, Forward, Backward };
const char *pgCursorDirectionName(PgCursorDirection);
template<class Name> struct BasicPgCursor {
  PgCursorAction action = PgCursorAction::Declare;
  Name name = {};
  PgCursorSensitivity sensitivity = PgCursorSensitivity::Default;
  PgCursorScroll scroll = PgCursorScroll::Default;
  PgCursorDirection direction = PgCursorDirection::Next;
  std::optional<bool> hold;
  std::optional<std::int64_t> count;
  bool binary = false, all = false;
};
using PgCursorSyntax = BasicPgCursor<NamePart>;
using ModelPgCursor = BasicPgCursor<std::string>;
enum class CursorReferenceKind { Named, Global, Variable };
enum class SqlServerCursorAction { Declare, DeclareVariable, Assign, Open, Fetch, Close, Deallocate };
enum class SqlServerCursorScope { Default, Local, Global };
enum class SqlServerCursorScroll { Default, ForwardOnly, Scroll };
enum class SqlServerCursorStorage { Default, Static, Keyset, Dynamic, FastForward };
enum class SqlServerCursorAccess { Default, ReadOnly, ScrollLocks, Optimistic };
enum class SqlServerCursorTail { Default, ReadOnly, Update };
template<class Name, class QName> struct BasicSqlServerCursor {
  SqlServerCursorAction action = SqlServerCursorAction::Declare;
  CursorReferenceKind reference = CursorReferenceKind::Named;
  Name name;
  SqlServerCursorScope scope = SqlServerCursorScope::Default;
  SqlServerCursorScroll scroll = SqlServerCursorScroll::Default;
  SqlServerCursorStorage storage = SqlServerCursorStorage::Default;
  SqlServerCursorAccess access = SqlServerCursorAccess::Default;
  SqlServerCursorTail tail = SqlServerCursorTail::Default;
  bool insensitive = false, isoScroll = false, typeWarning = false;
  std::optional<PgCursorDirection> fetch;
  std::optional<std::int64_t> offset;
  std::optional<Name> offsetVariable;
  std::vector<Name> destinations;
  std::vector<QName> updateColumns;
};
using SqlServerCursorSyntax = BasicSqlServerCursor<NamePart, QualifiedName>;
struct ModelSqlServerCursor : BasicSqlServerCursor<std::string, std::vector<std::string>> {
  std::uint32_t localSymbol = 0, offsetSymbol = 0;
  SourceRange nameOrigin, offsetOrigin;
  std::vector<std::uint32_t> destinationSymbols;
  std::vector<SourceRange> destinationOrigins, updateOrigins;
};
template<class Name> struct BasicCurrentOf {
  Name name;
  CursorReferenceKind kind = CursorReferenceKind::Named;
  SourceRange origin, nameOrigin;
};
using CurrentOfSyntax = BasicCurrentOf<NamePart>;
struct ModelCurrentOf : BasicCurrentOf<std::string> {
  std::uint32_t localSymbol = 0;
};

template<class Column, class Name> struct BasicOracleMultiInsert {
  struct Target {
    Name table;
    std::vector<Column> columns;
    std::vector<ExprId> values;
    SourceRange origin, tableOrigin;
  };
  struct Branch {
    ExprId condition = 0;
    bool fallback = false;
    std::vector<Target> targets;
    SourceRange origin;
  };
  bool first = false;
  std::vector<Branch> branches;
};
using OracleMultiInsert = BasicOracleMultiInsert<NamePart, QualifiedName>;
using ModelOracleMultiInsert = BasicOracleMultiInsert<std::string, std::vector<std::string>>;

enum class H2ExplainMode { Plain, PlanFor, Analyze };
std::optional<SqlExtension> h2ModeExtension(std::string_view name);
std::string_view h2ModeName(SqlExtension);
struct H2ModeSetting {
  SqlExtension extension = SqlExtension::None;
  SourceRange origin;
};
enum class Db2ExplainPlan { Selection, All, Plan };
enum class Db2ExplainSnapshot { None, Include, Only };
struct Db2Explain {
  Db2ExplainPlan plan = Db2ExplainPlan::Selection;
  Db2ExplainSnapshot snapshot = Db2ExplainSnapshot::None;
  bool reoptOnce = false;
  std::optional<std::uint32_t> queryNumber;
  std::optional<std::string> queryTag;
  SourceRange origin;
};
enum class MySqlExplainFormat { Traditional, Json, Tree };
std::string_view mySqlExplainFormatName(MySqlExplainFormat);
// A planner stage is not an output format. In particular, Doris ANALYZED
// PLAN inspects a logical plan; only StarRocks ANALYZE executes the input.
enum class OlapExplainMode {
  Default, Verbose, Logical, Costs, Scheduler, Analyze,
  Tree, Graph, Plan, Parsed, Analyzed, Rewritten, Optimized, Physical, Shape, Memo, Distributed, All
};
struct OlapExplain {
  OlapExplainMode mode = OlapExplainMode::Default;
  bool process = false;
  SourceRange prefix;
};
struct MySqlExplain {
  bool analyze = false;
  std::optional<MySqlExplainFormat> format;
  std::optional<std::uint64_t> connection;
  std::optional<std::string> intoVariable, schema;
  SourceRange origin;
  std::optional<OlapExplain> olap = {};
};
enum class TiDbExplainFormat { Row, Brief, Traditional, Verbose, CostTrace, Dot, Hint, Binary, TiDbJson };
std::string_view tiDbExplainFormatName(TiDbExplainFormat);
struct TiDbExplain {
  bool analyze = false;
  std::optional<TiDbExplainFormat> format;
  std::optional<std::uint64_t> connection;
  SourceRange origin;
};
enum class TiDbAdvisorAction { Run, Show, Set };
enum class TiDbAdvisorOptionKind { MaxIndexCount, MaxIndexColumns, MaxQueryCount, Timeout };
std::string_view tiDbAdvisorActionName(TiDbAdvisorAction);
std::string_view tiDbAdvisorOptionName(TiDbAdvisorOptionKind);
struct TiDbAdvisorOption {
  TiDbAdvisorOptionKind kind;
  std::variant<std::uint64_t, std::string> value;
  SourceRange origin;
};
struct TiDbIndexAdvisor {
  TiDbAdvisorAction action = TiDbAdvisorAction::Run;
  ExprId queryText = 0;
  std::vector<TiDbAdvisorOption> options;
};
enum class OceanBaseExplainMode { Default, Basic, Extended, ExtendedNoAddress, Outline, Partitions, Traditional, Json };
enum class OceanBaseExplainPretty { Default, Pretty, Color };
std::string_view oceanBaseExplainModeName(OceanBaseExplainMode);
std::string_view oceanBaseExplainPrettyName(OceanBaseExplainPretty);
template <class Name> struct BasicOceanBaseExplain {
  OceanBaseExplainMode mode = OceanBaseExplainMode::Default;
  OceanBaseExplainPretty pretty = OceanBaseExplainPretty::Default;
  Name into;
  std::optional<std::string> statementId;
  SourceRange origin;
};
template <class Name> struct BasicDamengExplain {
  bool structured = false;
  std::optional<Name> planName;
  SourceRange origin;
};
enum class TrinoExplainType { Logical, Distributed, Validate, Io };
enum class TrinoExplainFormat { Text, Graphviz, Json };
using TrinoExplainOptionValue = std::variant<TrinoExplainType, TrinoExplainFormat>;
struct TrinoExplainOption {
  TrinoExplainOptionValue value;
  SourceRange origin;
};
struct TrinoExplain {
  bool analyze = false;
  bool verbose = false;
  std::vector<TrinoExplainOption> options;
  SourceRange origin;
};
std::string_view trinoExplainOptionName(TrinoExplainOptionValue);
std::string_view trinoExplainError(const TrinoExplain &, SqlExtension = SqlExtension::None);
enum class CockroachExplainMode { Default, Plan, DistSql, Optimizer, Vectorized, Debug, Ddl, Gist, Fingerprint };
enum class CockroachExplainFlag : std::uint16_t {
  Verbose = 1, Types = 2, Environment = 4, Catalog = 8, Json = 16,
  Memo = 32, Shape = 64, Visualize = 128, Redact = 256
};
struct CockroachExplain {
  CockroachExplainMode mode = CockroachExplainMode::Default;
  // A fingerprint is defined by the source statement's syntax and spelling.
  std::shared_ptr<const std::string> fingerprintSource;
  std::uint16_t flags = 0;
  bool analyze = false;
  bool has(CockroachExplainFlag flag) const {
    return (flags & static_cast<std::uint16_t>(flag)) != 0;
  }
};
struct PostgresExplain {
  std::vector<PgExplainOption> options;
  std::shared_ptr<const std::string> sourceForIdentifiers;
  bool enabled(PgExplainOptionKind) const;
  bool analyze() const { return enabled(PgExplainOptionKind::Analyze); }
};
enum class TransactionAction {
  Begin, Commit, Rollback, Savepoint, RollbackTo, Release, NamedRollback, SetSnapshot, OracleSet, SetCharacteristics,
  SetConstraintTiming
};
enum class TransactionStartMode { Default, Deferred, Immediate, Exclusive };
enum class TransactionIsolation { Default, ReadUncommitted, ReadCommitted, RepeatableRead, Serializable, Snapshot };
enum class TransactionAccess { Default, ReadOnly, ReadWrite };
enum class TransactionPriority { Default, Low, Normal, High };
enum class TransactionEndOption { Default, Yes, No };
template<class Name> struct BasicTransaction {
  TransactionAction action = TransactionAction::Begin;
  TransactionStartMode mode = TransactionStartMode::Default;
  TransactionIsolation isolation = TransactionIsolation::Default;
  TransactionAccess access = TransactionAccess::Default;
  TransactionEndOption chain = TransactionEndOption::Default, release = TransactionEndOption::Default;
  std::optional<bool> deferrable;
  std::optional<Name> name;
  bool consistentSnapshot = false;
  bool snapshotAtBegin = false;
  std::optional<bool> constraintsDeferred;
  std::vector<std::vector<Name>> constraintNames;
  std::optional<TiDbSnapshot> tiDbSnapshot;
  bool tiDbExplicitSession = false;
  TransactionPriority cockroachPriority = TransactionPriority::Default;
  ExprId cockroachTimestamp = 0;
  SourceRange cockroachSnapshotOrigin;
  std::optional<Name> oracleRollbackSegment;
  std::optional<std::string> oracleTransactionName;
  bool oracleNationalName = false;
  SourceRange oracleOptionsRange, oracleTransactionNameRange;
};
using TransactionSyntax = BasicTransaction<NamePart>;
using ModelTransaction = BasicTransaction<std::string>;
enum class PreparedAction { Prepare, Execute, Deallocate, DescribeInput, DescribeOutput, ExecuteImmediate };
template<class Name> struct BasicPreparedStatement {
  PreparedAction action = PreparedAction::Prepare;
  Name name;
  ExprId source = 0;
  std::vector<ExprId> arguments;
  std::vector<BasicTypeSpec<std::vector<Name>>> parameterTypes;
  std::optional<std::size_t> parameterCount;
  bool all = false;
};
using PreparedSyntax = BasicPreparedStatement<NamePart>;
struct ModelPrepared : BasicPreparedStatement<std::string> {
  bool preservesHandles = false;
};
enum class RoleScope { Session, AccountDefault };
enum class RoleMode { Default, None, All, AllExcept, Named };
struct RoleAccount {
  std::string name;
  std::optional<std::string> host;
  SourceRange range;
  bool currentUser = false;
};
struct RoleControl {
  RoleScope scope = RoleScope::Session;
  RoleMode mode = RoleMode::Named;
  std::vector<RoleAccount> roles, recipients;
};
enum class MySqlAccountAction { CreateUser, AlterUser, DropUser, RenameUser, CreateRole, DropRole, SetPassword };
enum class MySqlAuthenticationMethod {
  Plugin, Password, RandomPassword, PluginCredential, LegacyHash, DiscardOldPassword, LegacyPasswordFunction
};
struct MySqlAuthentication {
  MySqlAuthenticationMethod method = MySqlAuthenticationMethod::Plugin;
  std::optional<std::string> plugin, credential, priorPassword;
  SourceRange origin, pluginOrigin;
  bool binaryCredential = false, retainPassword = false;
};
enum class MySqlTlsRequirement { None, Ssl, X509, Cipher, Issuer, Subject };
enum class MySqlAccountResource { QueriesPerHour, UpdatesPerHour, ConnectionsPerHour, UserConnections };
enum class MySqlPasswordPolicy { Expire, History, ReuseInterval, RequireCurrent, FailedLoginAttempts, LockTime, AccountLock };
enum class MySqlPolicyValue { Unspecified, Count, Default, Never, Optional, Unbounded, Lock, Unlock };
enum class MySqlFactorAction { Add, Modify, Drop, InitiateRegistration, FinishRegistration, Unregister };
struct MySqlFactorChange {
  MySqlFactorAction action;
  unsigned factor;
  std::optional<MySqlAuthentication> authentication;
  std::optional<std::string> challengeResponse;
  bool binaryChallenge = false;
};
struct MySqlAccountManagement {
  struct Target {
    RoleAccount account;
    std::optional<RoleAccount> renameTo;
    std::vector<MySqlAuthentication> authentication;
    std::optional<MySqlAuthentication> initialAuthentication;
    std::vector<MySqlFactorChange> factorChanges;
    bool currentSessionFunction = false;
  };
  struct TlsRule {
    MySqlTlsRequirement kind;
    std::string value;
  };
  struct ResourceRule {
    MySqlAccountResource kind;
    std::uint64_t count;
  };
  struct PolicyRule {
    MySqlPasswordPolicy kind;
    MySqlPolicyValue value = MySqlPolicyValue::Unspecified;
    std::uint64_t count = 0;
  };
  MySqlAccountAction action = MySqlAccountAction::CreateUser;
  bool guarded = false;
  bool explicitPasswordAccount = false;
  bool atomic = true;
  std::vector<Target> targets;
  std::optional<RoleMode> defaultRoleMode;
  std::vector<RoleAccount> defaultRoles;
  std::vector<TlsRule> tls;
  std::vector<ResourceRule> resources;
  std::vector<PolicyRule> passwordPolicy;
  std::optional<std::string> comment, attribute;
};
enum class MySqlReplicationAction { Start, Stop, Reset, PurgeBinaryLogs, ChangeSource, FlushPrivileges };
enum class MySqlReplicationStopAt { None, SourcePosition, RelayPosition, BeforeGtid, AfterGtid, AfterParallelGaps };
struct MySqlReplicationOption {
  using Value = std::variant<std::monostate, std::string, std::uint64_t, std::vector<std::uint64_t>, RoleAccount>;
  std::string name;
  Value value;
  SourceRange origin;
  bool legacy = false, quotedValue = false;
};
struct MySqlReplication {
  struct Reset {
    bool binaryLogs = false, legacy = false, all = false;
    std::optional<std::uint64_t> nextLogIndex;
    std::optional<std::string> channel;
  };
  MySqlReplicationAction action = MySqlReplicationAction::Start;
  bool legacy = false, ioThread = false, sqlThread = false, local = false;
  MySqlReplicationStopAt until = MySqlReplicationStopAt::None;
  std::vector<Reset> resets;
  std::vector<MySqlReplicationOption> options;
  std::optional<std::string> channel, logFile, gtidSet;
};
enum class MySqlPrivilegeScope { CurrentDatabase, Database, Global, Table, Function, Procedure };
enum class MySqlPrivilegeForm { Objects, Roles, Proxy, RevokeAll };
template <class Name, class Qualified> struct BasicMySqlPrivilegeChange {
  struct Item {
    std::string privilege;
    std::vector<Name> columns;
    std::vector<SourceRange> columnOrigins;
    SourceRange origin;
  };
  MySqlPrivilegeForm form = MySqlPrivilegeForm::Objects;
  MySqlPrivilegeScope scope = MySqlPrivilegeScope::Table;
  Qualified target;
  SourceRange targetOrigin;
  std::vector<Item> items;
  std::vector<RoleAccount> grantees, roles;
  std::optional<RoleAccount> proxyTarget = {}, grantor = {};
  std::optional<RoleMode> grantorRoleMode = {};
  std::vector<RoleAccount> grantorRoles;
  bool ifExists = false, ignoreUnknownUser = false, grantOption = false, adminOption = false;
};
// Administrative inspection is a distinct statement family, not a SELECT over
// a guessed information_schema view. Its output/privilege semantics are vendor-specific.
enum class InspectionKind { Databases, Tables, Columns, Indexes, TableStatus,
                            Variables, Status, ProcessList, CreateDefinition, Describe,
                            TableGroups, DdlStatus, DdlJobs, ReplicaStatus, Replicas,
                            BinaryLogStatus, BinaryLogs, Warnings, Errors,
                            Catalogs, Schemas, Functions, SessionProperties, TableStatistics,
                            Roles, CurrentRoles, RoleGrants, Grants, ManticoreMeta, ManticoreVersion, CnosDbQueries, OceanBaseRecycleBin,
                            StarRocksMaterializedViews, StarRocksMaterializedViewJobs,
                            OlapColumnJobs, OlapRollupJobs, StarRocksOptimizeJobs, DorisMaterializedViewJobs,
                            DorisCatalog, OlapPartitions, OlapTemporaryPartitions, DorisIndexBuildJobs,
                            DorisAnalyzers, DorisTokenizers, DorisTokenFilters, DorisCharFilters, DorisNormalizers,
                            DuckDbSummarize };
constexpr bool dorisIndexPolicyListing(InspectionKind kind) {
  return kind == InspectionKind::DorisAnalyzers || kind == InspectionKind::DorisTokenizers ||
         kind == InspectionKind::DorisTokenFilters || kind == InspectionKind::DorisCharFilters ||
         kind == InspectionKind::DorisNormalizers;
}
constexpr bool dorisBuildFilterColumn(std::string_view upper) {
  return upper == "TABLENAME" || upper == "PARTITIONNAME" || upper == "STATE" ||
         upper == "CREATETIME" || upper == "FINISHTIME";
}
constexpr bool olapTableJobs(InspectionKind kind) {
  return kind == InspectionKind::OlapColumnJobs || kind == InspectionKind::OlapRollupJobs ||
         kind == InspectionKind::StarRocksOptimizeJobs || kind == InspectionKind::DorisMaterializedViewJobs ||
         kind == InspectionKind::DorisIndexBuildJobs;
}
constexpr bool olapPartitionListing(InspectionKind kind) {
  return kind == InspectionKind::OlapPartitions || kind == InspectionKind::OlapTemporaryPartitions;
}
constexpr bool olapShowListing(InspectionKind kind, SqlExtension extension) {
  return isOlapExtension(extension) && (kind == InspectionKind::Catalogs || kind == InspectionKind::Databases ||
         kind == InspectionKind::Tables || kind == InspectionKind::Columns || kind == InspectionKind::Indexes ||
         olapPartitionListing(kind) || kind == InspectionKind::OlapColumnJobs || kind == InspectionKind::OlapRollupJobs ||
         (isDorisGrammar(extension) && (dorisIndexPolicyListing(kind) || kind == InspectionKind::DorisCatalog ||
                                       kind == InspectionKind::DorisMaterializedViewJobs ||
                                       kind == InspectionKind::DorisIndexBuildJobs)) ||
         (extension == SqlExtension::StarRocks && (kind == InspectionKind::TableStatus || kind == InspectionKind::StarRocksOptimizeJobs)));
}
enum class InspectionObject { Table, View, Database, Function, Procedure, Trigger, Event, TableGroup, Sequence,
                              Schema, MaterializedView, Catalog };
enum class InspectionScope { Default, Session, Global };
enum class PinotTableType { Offline, Realtime };
struct DiagnosticInspectionOptions {
  bool countOnly = false;
  std::optional<std::uint64_t> count, offset;
};
const char *inspectionKindName(InspectionKind);
const char *mysqlReplicationInspectionName(InspectionKind, bool legacy);
const char *inspectionObjectName(InspectionObject);
enum class DorisFunctionScope { Default, Global, Session, Local };
constexpr const char *dorisFunctionScopeName(DorisFunctionScope scope) {
  switch (scope) {
  case DorisFunctionScope::Global: return "GLOBAL";
  case DorisFunctionScope::Session: return "SESSION";
  case DorisFunctionScope::Local: return "LOCAL";
  case DorisFunctionScope::Default: return "";
  }
  return "";
}
template<class QName> struct BasicDorisFunctionSignature;
template<class Name, class QName> struct BasicInspection {
  InspectionKind kind = InspectionKind::Tables;
  InspectionObject object = InspectionObject::Table;
  InspectionScope scope = InspectionScope::Default;
  QName target;
  std::optional<Name> database, column;
  ExprId pattern = 0, escape = 0;
  std::optional<std::uint64_t> jobCount;
  std::optional<DiagnosticInspectionOptions> diagnosticOptions = {};
  std::optional<DoltTableRevision> doltRevision;
  std::optional<PinotTableType> pinotTableType;
  bool full = false, extended = false, ifNotExists = false;
  bool legacyReplicationTerminology = false;
  std::optional<std::string> replicationChannel = {};
  // SHOW COLUMNS/INDEX FROM t FROM catalog.db keeps the owner separate
  // from the table path so it can be bound and reprinted in source order.
  std::optional<Name> catalog = {};
  bool catalogLiteral = false, describeAll = false;
  // SHOW BRIEF CREATE TABLE and SHOW CREATE MATERIALIZED VIEW mv ON t.
  std::optional<SourceRange> dorisBrief = {};
  QName dorisBaseTable = {};
  // A present signature with zero arguments is distinct from a bare name.
  std::shared_ptr<const BasicDorisFunctionSignature<QName>> dorisFunction = {};
};
using InspectionSyntax = BasicInspection<NamePart, QualifiedName>;
using ModelInspection = BasicInspection<std::string, std::vector<std::string>>;

template<class QName> struct BasicDamengIdentityInsert {
  QName table;
  bool enabled = false, replaceNull = false;
  SourceRange origin;
};

enum class TrinoSessionAction { Use, SetProperty, ResetProperty, SetPath, SetRole, SetTimeZone };
enum class TrinoRoleSelection { Named, All, None };
std::string_view trinoSessionActionName(TrinoSessionAction);
template<class QName> struct BasicTrinoSession {
  TrinoSessionAction action = TrinoSessionAction::Use;
  QName name;
  ExprId value = 0;
  SourceRange origin;
  std::vector<QName> path;
  QName roleCatalog;
  TrinoRoleSelection role = TrinoRoleSelection::Named;
};

// SQLite's optional PRAGMA argument is a signed number or a name/string.
// Argument spelling alone does not establish whether the command is read-only.
enum class PragmaArgumentStyle { None, Assignment, Parenthesized };
template<class QName> struct BasicPragma {
  QName name;
  PragmaArgumentStyle style = PragmaArgumentStyle::None;
  ExprId argument = 0;
};
using PragmaSyntax = BasicPragma<QualifiedName>;
using ModelPragma = BasicPragma<std::vector<std::string>>;

enum class SqliteMaintenanceAction { Vacuum, Analyze, Reindex };
const char *sqliteMaintenanceName(SqliteMaintenanceAction);
template<class QName> struct BasicSqliteMaintenance {
  SqliteMaintenanceAction action = SqliteMaintenanceAction::Vacuum;
  QName target;
  ExprId filename = 0;
  SourceRange targetRange;
};
using SqliteMaintenanceSyntax = BasicSqliteMaintenance<QualifiedName>;
using ModelSqliteMaintenance = BasicSqliteMaintenance<std::vector<std::string>>;

enum class VacuumOptionKind { Full, Freeze, Verbose, Analyze, DisablePageSkipping,
                              SkipLocked, IndexCleanup, ProcessToast, Truncate, Parallel, BufferUsageLimit };
enum class VacuumIndexCleanup { Auto, Enabled, Disabled };
const char *vacuumOptionName(VacuumOptionKind);
const char *vacuumIndexCleanupName(VacuumIndexCleanup);
struct VacuumOption {
  VacuumOptionKind kind;
  std::variant<std::monostate, bool, VacuumIndexCleanup, int, std::string> argument;
  SourceRange origin;
};
template<class Name, class QName> struct BasicVacuumTarget {
  QName name;
  std::vector<Name> columns;
  SourceRange origin;
  bool only = false, descendants = false;
};
template<class Name, class QName> struct BasicVacuum {
  std::vector<VacuumOption> options;
  std::vector<BasicVacuumTarget<Name, QName>> targets;
  bool legacyAnalyzeOptions = false;
};
using VacuumSyntax = BasicVacuum<NamePart, QualifiedName>;
using ModelVacuum = BasicVacuum<std::string, std::vector<std::string>>;

enum class TableLockMode {
  AccessShare, RowShare, RowExclusive, ShareUpdateExclusive, Share,
  ShareRowExclusive, Exclusive, AccessExclusive, ShareUpdate,
  Read, ReadLocal, Write, LowPriorityWrite, WriteConcurrent
};
std::string_view tableLockModeName(TableLockMode);
template<class Name, class QName> struct BasicTableLockTarget {
  QName name;
  std::optional<Name> partition;
  TableInheritance inheritance = TableInheritance::Default;
  bool subpartition = false;
  SourceRange origin;
  std::optional<Name> alias;
  std::optional<TableLockMode> sessionMode;
};
template<class Name, class QName> struct BasicTableLock {
  std::vector<BasicTableLockTarget<Name, QName>> targets;
  std::optional<TableLockMode> mode;
  std::optional<std::uint64_t> waitSeconds;
  bool nowait = false;
  std::optional<std::string> decimalWaitSeconds;
};
using TableLockSyntax = BasicTableLock<NamePart, QualifiedName>;
using ModelTableLock = BasicTableLock<std::string, std::vector<std::string>>;

enum class TriggerEvent { Insert, Update, Delete, Truncate };
constexpr unsigned triggerEventBit(TriggerEvent event) { return 1u << static_cast<unsigned>(event); }
enum class TriggerTiming { Default, Before, After, InsteadOf };
enum class TriggerOrder { None, Follows, Precedes };
struct TriggerDefiner {
  bool currentUser=false;
  std::string user, host;
};
const char *triggerEventName(TriggerEvent);
std::string_view mariaDbTriggerPredicateName(TriggerEvent);
const char *triggerTimingName(TriggerTiming);
template<class Name, class QName> struct BasicPostgresTrigger {
  struct Transition {
    bool oldRow = false;
    Name name;
  };
  std::vector<TriggerEvent> events;
  QName function, referencedTable;
  SourceRange functionOrigin, referencedTableOrigin;
  std::vector<std::string> arguments;
  std::vector<Transition> transitionTables;
  bool replace = false, constraint = false, useProcedureKeyword = false;
  std::optional<bool> deferrable, initiallyDeferred, cascade;
};
template<class Name> struct BasicDerbyTrigger {
  struct Transition {
    Name name;
    bool oldValue = false, table = false;
    SourceRange origin;
  };
  std::vector<Transition> transitions;
  bool explicitStatement = false, db2SqlMode = false;
};
template<class Name, class QName> struct BasicTrigger {
  QName name, target;
  SourceRange targetOrigin;
  TriggerEvent event = TriggerEvent::Insert;
  TriggerTiming timing = TriggerTiming::Default;
  bool drop = false, temporary = false, ifGuard = false, explicitRow = false;
  bool compound = false;
  std::optional<TriggerDefiner> definer;
  TriggerOrder order = TriggerOrder::None;
  std::optional<Name> relativeTrigger;
  std::vector<Name> updateColumns;
  ExprId when = 0;
  std::vector<QueryId> body;
  std::shared_ptr<const BasicPostgresTrigger<Name, QName>> postgres;
  std::shared_ptr<const BasicDerbyTrigger<Name>> derby;
  std::vector<TriggerEvent> additionalEvents; // MariaDB's additional event arms, in source order.

  unsigned eventMask() const {
    auto mask = triggerEventBit(event);
    for (const auto additional : additionalEvents) mask |= triggerEventBit(additional);
    return mask;
  }
};
using TriggerSyntax = BasicTrigger<NamePart, QualifiedName>;
using ModelTrigger = BasicTrigger<std::string, std::vector<std::string>>;

enum class CopyDirection { From, To };
enum class CopyFormat { Text, Csv, Binary, Json };
enum class CopyHeader { Disabled, Enabled, Match };
const char *copyFormatName(CopyFormat);
const char *copyHeaderName(CopyHeader);
struct CopyOptions {
  CopyDirection direction = CopyDirection::From;
  std::optional<CopyFormat> format;
  std::optional<CopyHeader> header;
  std::optional<bool> freeze, forceArray;
  std::optional<std::string> delimiter, nullMarker, quote, escape, encoding;
  bool forceQuoteAll = false;
  SourceRange formatOrigin, forceArrayOrigin;
};
template<class Name> struct BasicCopy : CopyOptions {
  std::vector<Name> columns, forceQuote, forceNotNull, forceNull;
};
using CopySyntax = BasicCopy<NamePart>;
using ModelCopy = BasicCopy<std::string>;

struct Assignment {
  std::vector<ExprId> targets;
  ExprId value = 0;
  // With a column target, this variable receives the assigned column value.
  // With no column target, the operation assigns the variable itself.
  ExprId sqlServerVariable = 0;
  SqlServerScalarOperator sqlServerOperation = SqlServerScalarOperator::Assign;
};
template <class Name> struct BasicOracleErrorLogging {
  std::vector<Name> table; // Empty selects the database's default error table.
  ExprId tag = 0;
  std::optional<std::uint64_t> rejectLimit;
  bool unlimited = false;
  SourceRange origin, tableOrigin;
};
enum class MergeMatch { Matched, NotMatchedTarget, NotMatchedSource };
enum class MergeAction { Update, Delete, Insert, Nothing, Signal };
enum class IdentityOverride { None, System, User };
struct Db2MergeSignal {
  std::string sqlState;
  SourceRange stateOrigin;
  ExprId message = 0;
};
template <class Name> struct BasicFirebirdUpsert {
  std::vector<Name> matching;
  SourceRange origin, matchingOrigin;
};
template<class Name>struct BasicMergeClause {
  MergeMatch match=MergeMatch::Matched;
  MergeAction action=MergeAction::Nothing;
  ExprId condition=0,deleteWhere=0; // Oracle deleteWhere runs after UPDATE.
  std::vector<Assignment> assignments;
  std::vector<Name> columns;
  std::vector<ExprId> values;
  bool defaultValues=false;
  IdentityOverride identityOverride = IdentityOverride::None;
  std::optional<Db2MergeSignal> db2Signal;
  std::optional<Db2BusinessPortion> db2BusinessPortion;
  SourceRange origin;
};
using MergeClause=BasicMergeClause<NamePart>;
using ModelMergeClause=BasicMergeClause<std::string>;
enum class InsertSource { None, Values, Query, DefaultValues, Assignments };
enum class ConflictSort { Unspecified, Ascending, Descending };
template<class Name> struct ConflictTarget {
  struct Option { Name name; Token argument; };
  ExprId expression = 0;
  Name collation;
  ConflictSort sort = ConflictSort::Unspecified;
  bool parenthesized = false;
  Name operatorClass;
  std::vector<Option> operatorClassOptions;
};
enum class NativeUpsertMode { Hana, HanaPrimaryKey, HanaPredicate, Phoenix, YdbUpsert, YdbReplace };
struct NativeUpsert {
  NativeUpsertMode mode;
  SourceRange origin;
  std::optional<std::uint64_t> partition;
};
struct ConflictClause {
  enum class Action { None, Nothing, Update, DuplicateKey, Select, DuplicateKeyNothing };
  Action action = Action::None;
  std::vector<ConflictTarget<QualifiedName>> targets;
  std::optional<NamePart> constraint;
  ExprId targetWhere = 0, where = 0;
  std::vector<Assignment> assignments;
  std::optional<NamePart> rowAlias; // MySQL VALUES / SET AS new.
  std::vector<NamePart> columnAliases;
  std::optional<RowLockStrength> selectLock;
  SourceRange origin, actionRange;
};
constexpr bool isDuplicateKeyAction(ConflictClause::Action action) {
  return action == ConflictClause::Action::DuplicateKey || action == ConflictClause::Action::DuplicateKeyNothing;
}
// Explicit binary relation tree; table indices refer to the statement's leaf
// pool.
struct ClickHouseSettings {
  enum class Kind {
    Number, String, Boolean, Null, Default, Identifier, Array, Tuple, Map,
    MapConstructor, Substitution, ParameterType
  };
  // Collection children retain source order, including repeated map keys.
  // A substitution carries its bare name and a type tree, not an SQL expression.
  struct Value {
    Kind kind = Kind::String;
    std::string text;
    SourceRange origin;
    std::vector<Value> children;
    std::string fieldName = {}; // Only for named Tuple arguments.
    SourceRange fieldRange = {};
  };
  struct Entry {
    std::string name, value;
    Kind kind = Kind::String;
    SourceRange nameRange, valueRange;
    std::vector<Value> children;
    bool queryParameter = false;
  };
  SourceRange origin;
  std::vector<Entry> entries;
  bool standalone = false;
};
struct ClickHouseSubstitution {
  std::string name;
  SourceRange nameRange;
  ClickHouseSettings::Value type;
};
struct ClickHouseOutput {
  std::string format;
  SourceRange origin, formatRange;
  std::shared_ptr<const ClickHouseSettings> settings;
};
// UTF-8 insertion boundaries for a single parsed ClickHouse SELECT.
// bodyEnd precedes output clauses, semicolons and trailing comments.
struct ClickHouseSelectTail {
  std::size_t bodyEnd = 0;
  std::optional<std::size_t> settingsEnd;
  bool limited = false;
  bool joinUseNulls = false;
};
std::optional<ClickHouseSelectTail> clickHouseSelectTail(std::string_view sql);

struct ClickHouseJoinModifiers {
  enum class Strictness { Default, Any, All };
  Strictness strictness = Strictness::Default;
  bool global = false;
  SourceRange origin;
};
struct KsqlJoinWindow;
enum class QuestDbTimeJoinKind { AsOf, LessThan, Splice };
struct QuestDbJoinTolerance {
  std::uint32_t amount = 0;
  char unit = 0;
  SourceRange origin;
};
template<class Name> struct BasicQuestDbTimeJoin {
  struct Key {
    Name name;
    SourceRange origin;
  };
  QuestDbTimeJoinKind kind = QuestDbTimeJoinKind::AsOf;
  std::vector<Key> sameNameKeys;
  std::optional<QuestDbJoinTolerance> tolerance;
  SourceRange origin;
};
struct Relation {
  RelationId left = 0, right = 0;
  std::size_t table = 0;
  JoinKind join = JoinKind::First;
  ExprId condition = 0;
  bool natural = false;
  bool lateral = false;
  bool implicitLateral = false;
  bool fixedOrder = false;
  std::vector<NamePart> usingColumns;
  SourceRange range;
  bool comma = false;
  bool explicitLateral = false;
  std::shared_ptr<const KsqlJoinWindow> ksqlJoinWindow;
  std::optional<BasicQuestDbTimeJoin<NamePart>> questDbTimeJoin;
  std::optional<ClickHouseJoinModifiers> clickHouseJoin;
};
enum class ObjectKind {
  Table, View, Index, Schema, Database, Sequence, MaterializedView, TableGroup,
  LoadableFunction, Column, Function, Procedure, Routine, Macro, Type, Timeseries, IgniteZone, Projection, Tablespace
};
enum class OracleRoutineObject { Function, Procedure, Package, Trigger };
enum class OraclePackageCompilePart { Default, Package, Specification, Body };
template<class Qualified> struct BasicOracleRoutineAlter {
  OracleRoutineObject object = OracleRoutineObject::Function;
  Qualified name;
  SourceRange nameOrigin;
  bool ifExists = false, compile = false, debug = false, reuseSettings = false;
  OraclePackageCompilePart part = OraclePackageCompilePart::Default;
  std::optional<bool> editionable;
  std::optional<bool> triggerEnabled = {};
  std::vector<OracleSessionSetting> settings;
};
using OracleRoutineAlterSyntax = BasicOracleRoutineAlter<QualifiedName>;
using ModelOracleRoutineAlter = BasicOracleRoutineAlter<std::vector<std::string>>;
enum class SqlServerTriggerScope { Relation, Database, Server };
template<class QName> struct BasicSqlServerTriggerMode {
  bool enabled = false;
  SqlServerTriggerScope scope = SqlServerTriggerScope::Relation;
  std::vector<QName> names; // Empty denotes ALL.
  QName relation;
};
enum class OracleSynonymAction { Create, Compile, SetEditionable, Drop, SetOwner };
enum class OracleSynonymSharing { Default, Metadata, None };
template<class Qualified> struct BasicOracleSynonym {
  OracleSynonymAction action = OracleSynonymAction::Create;
  Qualified name, target, databaseLink;
  SourceRange nameOrigin, targetOrigin;
  OracleSynonymSharing sharing = OracleSynonymSharing::Default;
  std::optional<bool> editionable;
  bool publicSynonym = false, replace = false, guarded = false, force = false;
  Qualified newOwner;
};
using OracleSynonymSyntax = BasicOracleSynonym<QualifiedName>;
using ModelOracleSynonym = BasicOracleSynonym<std::vector<std::string>>;

enum class OracleDatabaseLinkAction { Create, Alter, Drop };
enum class OracleDatabaseLinkMode { ConnectedUser, CurrentUser, FixedUser, Credential };
enum class EdbDatabaseLinkConnector { Oci, PostgresFdw };
enum class EdbDatabaseLinkOwnerKind { Named, CurrentRole, CurrentUser, SessionUser };
struct OracleDatabaseLinkPassword {
  std::string value;
  bool quoted = false;
  SourceRange origin;
};
template<class Name, class Qualified> struct BasicOracleDatabaseLinkIdentity {
  Name user;
  std::optional<OracleDatabaseLinkPassword> password;
  Qualified credential;
  SourceRange origin;
};
struct OracleDatabaseLinkOptions {
  OracleDatabaseLinkAction action = OracleDatabaseLinkAction::Create;
  OracleDatabaseLinkMode mode = OracleDatabaseLinkMode::ConnectedUser;
  std::string name;
  SourceRange nameOrigin;
  bool shared = false, publicLink = false, guarded = false;
  std::optional<std::string> service;
  std::optional<EdbDatabaseLinkConnector> edbConnector;
};
template<class Name, class Qualified> struct BasicOracleDatabaseLink : OracleDatabaseLinkOptions {
  using Identity = BasicOracleDatabaseLinkIdentity<Name, Qualified>;
  std::optional<Identity> connection, authentication;
  struct Owner {
    EdbDatabaseLinkOwnerKind kind = EdbDatabaseLinkOwnerKind::Named;
    std::optional<Name> name;
    SourceRange origin;
  };
  std::optional<Owner> edbOwner;
};
using OracleDatabaseLinkSyntax = BasicOracleDatabaseLink<NamePart, QualifiedName>;
using ModelOracleDatabaseLink = BasicOracleDatabaseLink<std::string, std::vector<std::string>>;
enum class OracleStorageAction { Create, Drop, AddFile, DropFile, Rename, Resize, Autoextend, Shrink, Coalesce,
                                 Group, Retention, Logging, Status, DatabaseFileResize, DatabaseFileAutoextend,
                                 DefaultPermanent, DefaultTemporary };
enum class OracleStorageKind { Permanent, Temporary, Undo };
enum class OracleExtentManagement { Default, Local, Autoallocate, Uniform, Dictionary };
enum class OracleStorageState { Default, Online, Offline, OfflineNormal, OfflineTemporary, OfflineImmediate,
                                ReadOnly, ReadWrite };
struct OracleStorageSize {
  std::uint64_t amount = 0;
  unsigned unit = 0; // Powers of 1024. Zero denotes bytes.
  std::uint64_t bytes() const { return unit <= 6 ? amount << (10 * unit) : 0; }
};
struct OracleFileAutoextend {
  bool enabled = false, unlimited = false;
  std::optional<OracleStorageSize> next, maximum;
};
struct OracleStorageFile {
  std::optional<std::string> name;
  std::optional<OracleStorageSize> size;
  bool reuse = false;
  std::optional<OracleFileAutoextend> autoextend;
};
using OracleFileReference = std::variant<std::string, std::uint64_t>;
struct OracleStorageOptions {
  OracleStorageAction action = OracleStorageAction::Create;
  OracleStorageKind kind = OracleStorageKind::Permanent;
  OracleExtentManagement extents = OracleExtentManagement::Default;
  OracleStorageState state = OracleStorageState::Default;
  std::optional<bool> bigfile, logging, segmentAuto, flashback, retention, removeFiles;
  bool guarded = false, tempfile = false, clearGroup = false, forceLogging = false;
  bool includingContents = false, cascadeConstraints = false;
  std::vector<OracleStorageFile> files;
  std::optional<OracleFileReference> reference;
  std::optional<OracleStorageSize> size, minimumExtent, uniformSize, blockSize;
  std::optional<OracleFileAutoextend> autoextend;
  SourceRange origin;
};
template<class Name> struct BasicOracleStorage : OracleStorageOptions {
  std::optional<Name> name, rename, group;
};
using OracleStorageSyntax = BasicOracleStorage<NamePart>;
using ModelOracleStorage = BasicOracleStorage<std::string>;
std::string oracleStorageSizeText(const OracleStorageSize &);
std::string_view oracleRoutineObjectName(OracleRoutineObject);
std::string_view oraclePackageCompilePartName(OraclePackageCompilePart);
enum class TransactionEffect {
  PreservesTransaction,
  TransactionalDdl,
  ImplicitCommit,
  NonTransactionalWithoutCommit,
  ForbiddenInTransaction,
  ExplicitControl,
  Dynamic
};
const char *transactionEffectName(TransactionEffect);
const char *objectKindName(ObjectKind);
enum class ConstraintKind { PrimaryKey, Unique, ForeignKey, Check };
enum class PgForeignKeyMatch { Default, Simple, Full };
template<class Name> struct BasicPgConstraintDetails {
  std::optional<SourceRange> withoutOverlaps, period, referencedPeriod;
  std::vector<Name> includedColumns;
  std::optional<bool> nullsNotDistinct;
  PgForeignKeyMatch match = PgForeignKeyMatch::Default;
  bool temporal() const { return withoutOverlaps || period || referencedPeriod; }
};
enum class ReferenceAction {
  None,
  NoAction,
  Restrict,
  Cascade,
  SetNull,
  SetDefault
};
enum class IdentityKind {
  None,
  AutoIncrement,
  Identity,
  GeneratedAlways,
  GeneratedByDefault
};
enum class AlterKind {
  AddColumn,
  DropColumn,
  RenameColumn,
  AlterType,
  SetDefault,
  DropDefault,
  SetNotNull,
  DropNotNull,
  AddConstraint,
  DropConstraint,
  RenameTable,
  ModifyColumn,
  ChangeColumn,
  EnableRowSecurity,
  DisableRowSecurity,
  ForceRowSecurity,
  NoForceRowSecurity,
  AddIndex,
  DropIndex,
  RenameIndex,
  SetIndexVisibility,
  SetGenerationExpression,
  DropGenerationExpression,
  PostgresTriggerMode,
  PostgresRuleMode,
  PostgresReplicaIdentity, PostgresForeignOptions, SetColumnVisibility,
  ValidateConstraint, RenameConstraint, SetConstraintTiming, SetColumnStorage, CnosDbSetCodec,
  MySqlSetCheckEnforcement, MySqlDropCheck, MySqlSetConstraintEnforcement, TableTriggerMode,
  TableConstraintMode, MySqlIndexKeysMode, PostgresClusterIndex, PostgresSetLogged, PostgresSetUnlogged,
  MySqlTableRebuild, MySqlTableCharacterSet, ModifyConstraint, PostgresSetAccessMethod, PostgresSetTablespace, MySqlSetTablespace,
  DorisColumnOrder
};
enum class PgTableFireMode { Origin, Disabled, Replica, Always };
enum class PgTriggerSelector { Named, All, User };
enum class PgReplicaIdentity { Default, Index, Full, Nothing };
enum class PgAlterTableScope { Implicit, Only, Descendants };
enum class DropBehavior { Default, Cascade, Restrict, CascadeConstraints };
enum class ConstraintIndexDrop { Default, Keep, Drop };
enum class RowPolicyAction { Create, Alter, Rename, Drop };
enum class RowPolicyBehavior { Permissive, Restrictive };
enum class RowPolicyCommand { All, Select, Insert, Update, Delete };
enum class RowPolicyRoleKind { Named, Public, CurrentRole, CurrentUser, SessionUser };
std::string_view rowPolicyCommandName(RowPolicyCommand);
std::string_view rowPolicyRoleName(RowPolicyRoleKind);
template<class Name> struct BasicRowPolicyRole {
  RowPolicyRoleKind kind = RowPolicyRoleKind::Named;
  std::optional<Name> name;
};
template<class Name> struct BasicRowPolicy {
  RowPolicyAction action = RowPolicyAction::Create;
  Name name;
  std::optional<Name> newName;
  std::optional<RowPolicyBehavior> behavior;
  std::optional<RowPolicyCommand> command;
  std::vector<BasicRowPolicyRole<Name>> roles;
  bool ifExists = false;
  DropBehavior dropBehavior = DropBehavior::Default;
  ExprId check = 0;
};
using RowPolicySyntax = BasicRowPolicy<NamePart>;
using ModelRowPolicy = BasicRowPolicy<std::string>;
enum class PostgresStatisticsAction { Create, Target, Rename, SetSchema, Owner, Drop };
enum class PostgresStatisticsKind { Distinct, Dependencies, MostCommonValues };
std::string_view postgresStatisticsKindName(PostgresStatisticsKind);
struct PostgresStatisticsElement {
  ExprId expression = 0;
  bool parenthesized = false;
  SourceRange origin;
};
template<class Name, class Qualified> struct BasicPostgresStatistics {
  PostgresStatisticsAction action = PostgresStatisticsAction::Create;
  std::vector<Qualified> names;
  std::vector<PostgresStatisticsKind> kinds;
  std::vector<PostgresStatisticsElement> elements;
  std::optional<Name> newName, relationAlias;
  BasicRowPolicyRole<Name> owner;
  std::optional<int> target;
  bool ifExists = false, ifNotExists = false;
  DropBehavior dropBehavior = DropBehavior::Default;
  SourceRange targetOrigin;
};
using PostgresStatisticsSyntax = BasicPostgresStatistics<NamePart, QualifiedName>;
using ModelPostgresStatistics = BasicPostgresStatistics<std::string, std::vector<std::string>>;
enum class SequenceOptionKind {
  Start,
  Increment,
  Minimum,
  Maximum,
  Cache,
  Cycle,
  NoMinimum,
  NoMaximum,
  NoCache,
  NoCycle,
  Restart,
  Order,
  NoOrder
};
using SequenceOptions = std::vector<std::pair<SequenceOptionKind, ExprId>>;

template <class Qualified> struct BasicAuroraDsqlSequence {
  std::optional<SourceRange> explicitBigint;
  // An empty name denotes OWNED BY NONE. Disengaged means no owner option.
  std::optional<Qualified> ownedBy;
  Qualified identitySequenceName;
  SequenceOptions identityOptions;
  SourceRange origin;
};

struct TypeArgument {
  TokenKind kind = TokenKind::Number;
  std::string value;
};
enum class TypeAnchor { None, Type, RowType };
enum class SqlServerXmlMode { DefaultContent, Content, Document };
template <class Qualified> struct BasicSqlServerXmlType {
  SqlServerXmlMode mode = SqlServerXmlMode::DefaultContent;
  Qualified collection;
};
template <class Qualified> struct BasicTypeSpec {
  Qualified name;
  std::vector<bool> nameQuoted;
  std::vector<TypeArgument> arguments;
  std::vector<std::string> modifiers;
  std::optional<std::string> lengthSemantics;
  std::shared_ptr<const IntervalSpec> intervalType = {};
  int arrayDimensions = 0;
  std::vector<std::optional<std::uint64_t>> h2ArrayCardinalities = {};
  std::vector<std::pair<std::int32_t, std::int32_t>> firebirdArrayBounds = {};
  SourceRange origin;
  TypeAnchor anchor = TypeAnchor::None;
  std::shared_ptr<const BasicSqlServerXmlType<Qualified>> sqlServerXml = {};
  struct Structured {
    StructuredTypeKind kind;
    std::vector<Qualified> names;
    std::vector<BasicTypeSpec<Qualified>> fields;
    SqlExtension olapDialect = SqlExtension::None;
    // Indexed by field position through the last explicit COMMENT. Preserve
    // an empty comment separately from a missing one in native SQL output.
    std::vector<std::optional<std::string>> fieldComments;
  };
  std::shared_ptr<const Structured> structured = {};
  // Firebird 3 measures FLOAT(p) in decimal digits, Firebird 4 in binary digits.
  bool firebirdLegacyFloatPrecision = false;
};
template<class QName> struct BasicDorisFunctionSignature {
  DorisFunctionScope scope = DorisFunctionScope::Default;
  std::vector<BasicTypeSpec<QName>> arguments;
  QName owner;
  SourceRange origin;
};
enum class OracleIteratorAssociation { IterandIndex, ExplicitIndex, Sequence };
enum class OracleIteratorSource { Scalar, Values, Indices, Pairs };
struct OracleAssociativeIteration {
  struct Iterand {
    std::uint32_t symbol = 0;
    std::string name;
    SourceRange origin;
    std::optional<bool> writable;
    std::shared_ptr<const BasicTypeSpec<std::vector<std::string>>> declaredType = {};
  };
  struct Control {
    OracleIteratorSource source = OracleIteratorSource::Scalar;
    std::size_t first = 0; // Positions in the choice's operand vector.
    std::optional<std::size_t> upper, step, stoppingPredicate, filter;
    bool reverse = false, repeat = false;
  };
  Iterand iterand;
  std::optional<Iterand> valueIterand;
  OracleIteratorAssociation association = OracleIteratorAssociation::IterandIndex;
  std::vector<Control> controls;
  std::optional<std::size_t> index;
};
struct SqlServerLocalScalar {
  SqlServerScalarName variable;
  std::shared_ptr<const SqlType> type;
};
struct SqlServerScalarDeclaration {
  SqlServerScalarName variable;
  BasicTypeSpec<QualifiedName> type;
};
struct TableDefinition;
struct ModelSqlServerScalarDeclaration {
  SqlServerLocalScalar binding;
  BasicTypeSpec<std::vector<std::string>> type;
  std::shared_ptr<const TableDefinition> tableType = {};
};
template<class Name, class Qualified> struct BasicPostgresTableFunction {
  struct Column {
    Name name;
    BasicTypeSpec<Qualified> type;
    SourceRange origin;
  };
  struct Member {
    ExprId call = 0;
    std::vector<Column> columns;
  };
  std::vector<Member> members;
  bool rowsFrom = false;
  bool withOrdinality = false;
};
struct PostgresTableFunctionSyntax : BasicPostgresTableFunction<NamePart, QualifiedName> {};
struct ModelPostgresTableFunction : BasicPostgresTableFunction<std::string, std::vector<std::string>> {
  std::vector<std::size_t> argumentTables;
  std::vector<std::pair<std::size_t, ExprId>> arrayOutputArguments;
};
template<class Name, class Qualified> struct BasicSqlServerFullTextTable {
  struct Column {
    Name name;
    SourceRange origin;
  };
  Qualified relation;
  SourceRange relationOrigin;
  SqlServerFullTextPredicate target;
  std::vector<Column> columns;
  bool language = false;
  bool limit = false;
};
template<class Name, class Qualified> struct BasicSqlServerTableFunction {
  struct Column {
    Name name;
    BasicTypeSpec<Qualified> type;
    ExprId path = 0;
    bool asJson = false;
    SourceRange origin;
  };
  SqlServerRowFunction kind = SqlServerRowFunction::UserDefined;
  // Ranked full-text arguments are search, optional LANGUAGE, optional rank limit.
  std::vector<ExprId> arguments;
  std::vector<Column> columns;
  std::optional<BasicSqlServerFullTextTable<Name, Qualified>> fullText;
  ExprId xmlReceiver = 0;
};
struct SqlServerTableFunctionSyntax : BasicSqlServerTableFunction<NamePart, QualifiedName> {};
struct ModelSqlServerTableFunction : BasicSqlServerTableFunction<std::string, std::vector<std::string>> {
  std::vector<std::size_t> argumentTables;
};
enum class ParameterMode { In, Out, InOut };
enum class PackageEdition { Default, Editionable, NonEditionable };
enum class PackageAuth { Default, Definer, CurrentUser };
enum class PackageDeclarationKind { Procedure, Function, Variable, Constant, Exception, RecordType, RefCursorType };
enum class OracleSqlMacroKind { Table, Scalar };
struct OracleSqlMacro {
  OracleSqlMacroKind kind = OracleSqlMacroKind::Table;
  bool explicitKind = false;
  SourceRange origin;
};
template <class Name, class Qualified> struct BasicPackageParameter {
  Name name;
  BasicTypeSpec<Qualified> type;
  ParameterMode mode=ParameterMode::In;
  bool noCopy=false;
  ExprId defaultValue=0;
  SourceRange origin;
};
template <class Name, class Qualified> struct BasicPackageRecordField {
  Name name;
  BasicTypeSpec<Qualified> type;
  ExprId initializer = 0;
  bool notNull = false;
  bool catalogDefault = false; // The initializer belongs to a separate stored package specification.
  SourceRange origin;
};
template <class Name, class Qualified> struct BasicPackageDeclaration {
  PackageDeclarationKind kind=PackageDeclarationKind::Variable;
  Name name;
  BasicTypeSpec<Qualified> type; // Return type for a function.
  std::vector<BasicPackageParameter<Name, Qualified>> parameters;
  ExprId initializer=0;
  bool deterministic=false;
  SourceRange origin;
  std::optional<OracleSqlMacro> oracleSqlMacro;
  std::vector<BasicPackageRecordField<Name, Qualified>> recordFields;
  std::optional<BasicTypeSpec<Qualified>> cursorResult;
};
template<class Name> struct BasicPackageRestriction {
  Name routine;
  std::vector<std::string> flags;
  SourceRange origin;
};
template <class Name, class Qualified> struct BasicPackageSpec {
  Qualified name;
  std::optional<Name> endName;
  std::vector<BasicPackageDeclaration<Name, Qualified>> declarations;
  std::vector<BasicPackageRestriction<Name>> edbRestrictions;
  PackageAuth auth=PackageAuth::Default;
  PackageEdition edition=PackageEdition::Default;
  bool drop=false, replace=false, bodyOnly=false;
};
using PackageSyntax=BasicPackageSpec<NamePart, QualifiedName>;
using ModelPackage=BasicPackageSpec<std::string, std::vector<std::string>>;
using PackageTypeDefinition = BasicPackageDeclaration<std::string, std::vector<std::string>>;
struct PackageVariableDefinition {
  std::string name;
  BasicTypeSpec<std::vector<std::string>> type;
  bool constant = false;
};
// Conservative owning payload accounting for bounded consumers of ModelProgram.
std::size_t typeSyntaxBytes(const BasicTypeSpec<std::vector<std::string>> &);
enum class PrimaryKeyClustering { Unspecified, Clustered, Nonclustered };
enum class IndexScope { Unspecified, Local, Global };
enum class DistributionOptionKind { ShardRowIdBits, PreSplitRegions, AutoRandomBase,
                                    PlacementPolicy, TableGroup, Sharding };
const char *distributionOptionName(DistributionOptionKind);
struct DistributionOption {
  DistributionOptionKind kind;
  std::variant<std::monostate, std::uint64_t, std::string> value;
  SourceRange origin;
};
template<class Name> struct BasicTiDbTtl {
  struct Rule {
    Name column;
    SourceRange columnOrigin;
    ExprId amount = 0;
    IntervalUnit unit = IntervalUnit::None;
  };
  std::optional<Rule> rule;
  std::optional<bool> enabled;
  ExprId jobInterval = 0;
  bool remove = false;
  SourceRange origin;
};
struct AutoRandom {
  std::optional<std::uint64_t> shardBits, rangeBits;
  SourceRange origin;
};
enum class YugabyteIndexOrder { Implicit, Hash, Ascending, Descending };
struct YugabytePrimaryKeyPart {
  YugabyteIndexOrder order = YugabyteIndexOrder::Implicit;
  std::string nulls;
  SourceRange origin;
  std::size_t hashGroupSize = 0;
};
struct SqlServerHashBuckets {
  std::uint64_t count = 0;
  SourceRange origin;
};
enum class IgnitePrimaryIndex { Hash, Sorted };
struct IgnitePrimaryKey {
  IgnitePrimaryIndex method = IgnitePrimaryIndex::Hash;
  std::vector<std::optional<bool>> descending;
  SourceRange origin;
};
template <class Name> struct BasicAuroraDsqlConstraint {
  std::optional<SourceRange> notValid;
  std::optional<Name> usingIndex;
  std::vector<Name> deleteActionColumns;
};

template <class Name, class Qualified> struct BasicConstraint {
  ConstraintKind kind = ConstraintKind::Check;
  std::optional<Name> name;
  std::vector<Name> columns, referencedColumns;
  Qualified referencedTable;
  ExprId check = 0;
  ReferenceAction onDelete = ReferenceAction::None,
                  onUpdate = ReferenceAction::None;
  std::optional<bool> deferrable, initiallyDeferred;
  bool notEnforced = false;
  std::optional<std::size_t> cqlPartitionCount;
  PrimaryKeyClustering clustering = PrimaryKeyClustering::Unspecified;
  SourceRange origin;
  std::vector<YugabytePrimaryKeyPart> yugabyteKeyOrder = {};
  std::shared_ptr<const BasicPgConstraintDetails<Name>> postgres = {};
  std::vector<std::optional<bool>> sqlServerKeyDescending = {};
  std::optional<SqlServerHashBuckets> sqlServerHashBuckets = {};
  std::optional<bool> sqlServerIgnoreDuplicateKeys = {};
  std::optional<IgnitePrimaryKey> ignitePrimaryKey = {};
  bool voltAssumeUnique = false;
  std::shared_ptr<const BasicAuroraDsqlConstraint<Name>> auroraDsql;
  std::vector<std::optional<bool>> spannerKeyDescending = {};
};
enum class JsonTableColumnKind { Path, Exists, Ordinality, Nested };
enum class JsonTableResponseKind { Unspecified, Null, Error, Default };
struct JsonTableResponse {
  JsonTableResponseKind kind = JsonTableResponseKind::Unspecified;
  std::string json;
};
template<class Name, class Qualified> struct BasicJsonTableColumn {
  JsonTableColumnKind kind = JsonTableColumnKind::Path;
  std::optional<Name> name;
  BasicTypeSpec<Qualified> type;
  std::string path;
  JsonTableResponse onEmpty, onError;
  std::vector<BasicJsonTableColumn> children;
  SourceRange origin;
};
template<class Name, class Qualified> struct BasicJsonTable {
  ExprId document = 0;
  std::string path;
  std::vector<std::size_t> documentTables;
  std::vector<BasicJsonTableColumn<Name,Qualified>> columns;
};
struct PostgresJsonBehavior {
  PostgresJsonResponse response = PostgresJsonResponse::Unspecified;
  ExprId fallback = 0;
  SourceRange origin;
};
template<class Name, class Qualified> struct BasicPostgresJsonTableColumn {
  JsonTableColumnKind kind = JsonTableColumnKind::Path;
  std::optional<Name> name;
  std::optional<Name> pathName;
  std::optional<std::string> path;
  BasicTypeSpec<Qualified> type;
  PostgresJsonFormat format = PostgresJsonFormat::Default;
  PostgresJsonWrapper wrapper = PostgresJsonWrapper::Default;
  PostgresJsonQuotes quotes = PostgresJsonQuotes::Default;
  PostgresJsonBehavior onEmpty, onError;
  std::vector<BasicPostgresJsonTableColumn> children;
  SourceRange origin;
};
template<class Name, class Qualified> struct BasicPostgresJsonTable {
  struct Argument {
    BasicPostgresJsonArgument<Name> declaration;
    ExprId value = 0;
  };
  ExprId document = 0;
  PostgresJsonFormat format = PostgresJsonFormat::Default;
  std::string path;
  std::optional<Name> pathName;
  std::vector<Argument> passing;
  std::vector<BasicPostgresJsonTableColumn<Name, Qualified>> columns;
  std::vector<std::size_t> argumentTables;
  PostgresJsonBehavior onError;
};
enum class PgForeignOptionAction { Implicit, Add, Set, Drop };
struct PgForeignOption {
  PgForeignOptionAction action = PgForeignOptionAction::Implicit;
  std::string name;
  std::optional<std::string> value;
  SourceRange origin;
};
struct ColumnVisibility { bool visible; SourceRange origin; };
struct CodecOption { std::string name; SourceRange origin; };
enum class CnosDbColumnRole { Time, Tag, Field };
enum class CnosDbPrecision { Millisecond = 3, Microsecond = 6, Nanosecond = 9 };
enum class CnosDbDatabaseOptionKind {
  Ttl, Shard, VnodeDuration, Replica, Precision, MaxMemcacheSize, MemcachePartitions,
  WalMaxFileSize, WalSync, StrictWrite, MaxCacheReaders
};
struct CnosDbDuration {
  std::uint64_t seconds = 0;
  std::uint32_t nanoseconds = 0;
  bool unlimited = false;
};
struct CnosDbDatabaseOption {
  CnosDbDatabaseOptionKind kind;
  std::variant<CnosDbDuration, std::uint64_t, CnosDbPrecision, bool, std::string> value;
  std::string spelling;
  SourceRange origin, valueOrigin;
};
const char *cnosDbDatabaseOptionName(CnosDbDatabaseOptionKind);
enum class IoTDbColumnRole { Time, Tag, Attribute, Field };
struct ManticoreTextProperties {
  bool indexed = false, stored = false, attribute = false;
};
enum class VastbaseColumnCompression { Delta, Prefix, Dictionary, Numstr, None };
struct FlinkMetadataColumn {
  std::optional<std::string> key;
  bool virtualColumn = false;
};
enum class CrateColumnIndexKind { Off, Plain, FullText };
struct CrateColumnIndex {
  CrateColumnIndexKind kind = CrateColumnIndexKind::Off;
  std::optional<std::string> analyzer;
  SourceRange origin;
};
enum class MppStorageOrientation { Row, Column };
enum class MppCompressionMethod { None, Zlib, Zstd, RunLength };
struct MppColumnEncoding {
  std::optional<MppCompressionMethod> compression;
  std::optional<std::uint32_t> compressionLevel, blockSize;
  SourceRange origin;
};
struct FireboltColumnCompression {
  std::optional<std::string> codec;
  std::optional<std::uint64_t> level;
  SourceRange origin;
};
enum class PinotColumnRole { Dimension, Metric, DateTime };
struct PinotColumnSyntax {
  PinotColumnRole role = PinotColumnRole::Dimension;
  bool explicitRole = false, multiValue = false;
  std::optional<std::string> format, granularity;
  SourceRange origin, formatOrigin, granularityOrigin;
};
enum class KsqlColumnRole { Value, Key, PrimaryKey, Header, Headers };
struct KsqlColumn {
  KsqlColumnRole role = KsqlColumnRole::Value;
  std::string header;
  SourceRange origin;
};

enum class SqlAnywhereNumberingMode { Identity, AutoIncrement, GlobalAutoIncrement };
struct SqlAnywhereNumbering {
  SqlAnywhereNumberingMode mode;
  std::optional<std::uint64_t> partitionSize;
  SourceRange origin;
};
struct SapIqCardinality {
  std::uint64_t distinctValues = 0;
  SourceRange origin;
};

enum class AuroraDsqlStorageMode { Plain, External, Extended, Main, Default };
struct AuroraDsqlColumnStorage {
  AuroraDsqlStorageMode mode;
  SourceRange origin;
};

enum class MySqlNdbPartitionBalance {
  PrimaryByNode, AnyByNode, PrimaryByLdm, AnyByLdm, AnyByLdm2, AnyByLdm3, AnyByLdm4
};
struct MySqlNdbTableOptions {
  std::optional<bool> noLogging, readBackup, fullyReplicated;
  std::optional<MySqlNdbPartitionBalance> partitionBalance;
  SourceRange origin;
  bool deprecatedPartitioning = false;
};
enum class MySqlNdbStorageMedium { Default, Disk, Memory };
std::string_view mySqlNdbStorageMediumName(MySqlNdbStorageMedium);
struct MySqlNdbStorageSelection {
  MySqlNdbStorageMedium medium;
  SourceRange origin;
};
template<class Name> struct BasicMySqlNdbTableStorage {
  std::optional<Name> tablespace;
  std::optional<MySqlNdbStorageSelection> storage;
  SourceRange tablespaceOrigin;
};
template<class Name> struct BasicMySqlInnoDbTablespace {
  bool undo = false, engineWritten = false, waitWritten = false;
  std::optional<Name> renamed;
  std::optional<std::string> file, comment, engineAttribute;
  std::optional<std::uint64_t> autoextend, blockSize;
  std::optional<bool> encrypted, active;
  SourceRange origin;
};
enum class MySqlNdbStorageObject { LogfileGroup, Tablespace, UndoFile, DataFile };
enum class MySqlNdbStorageOption { InitialSize, UndoBufferSize, RedoBufferSize, ExtentSize, NodeGroup };
std::string_view mySqlNdbStorageOptionName(MySqlNdbStorageOption);
struct MySqlNdbStorageParameter {
  MySqlNdbStorageOption kind;
  std::uint64_t value;
  SourceRange origin;
};
template<class Name> struct BasicMySqlNdbDiskCommand {
  MySqlNdbStorageObject object = MySqlNdbStorageObject::LogfileGroup;
  StatementKind operation = StatementKind::Create;
  Name name;
  std::optional<Name> logfileGroup;
  std::optional<std::string> file, engine, comment;
  std::vector<MySqlNdbStorageParameter> parameters;
  bool dropFile = false, wait = false;
  SourceRange nameOrigin, fileOrigin, logfileGroupOrigin;
};
struct MySqlNdbBlobOptions {
  std::optional<std::uint32_t> inlineBytes; // Zero selects the column type's native default.
  std::optional<bool> maximumPartSize;
  SourceRange origin;
};

struct Db2iPhysicalName {
  std::string name;
  SourceRange origin;
  bool delimited = false;
};
struct Db2iObjectOptions {
  std::optional<Db2iPhysicalName> systemName, recordFormat;
  std::optional<bool> volatileTable;
};

enum class HsqlDbRowBoundary { Start, End };
struct HsqlDbGeneratedBoundary {
  HsqlDbRowBoundary role;
  SourceRange origin;
};

// An aggregate-model value column has a storage operation, not a scalar
// function call or a SQL constraint. KEY marks a key column.
enum class DorisColumnRole { Key, Sum, Min, Max, Replace, ReplaceIfNotNull, HllUnion, BitmapUnion };
struct DorisColumnAttribute {
  DorisColumnRole role;
  SourceRange origin;
};
template <class Name> struct BasicDorisColumnChange {
  // First/last member offsets keep a grouped ADD intact after lowering.
  std::optional<SourceRange> group;
  bool first = false;
  std::vector<Name> order;
  std::optional<Name> after, rollup;
  std::vector<std::pair<std::string, std::string>> properties;
  SourceRange origin;
};
template <class Name, class Qualified> struct BasicColumnSpec {
  std::optional<SourceRange> singleStoreSeriesTimestamp;
  Name name;
  BasicTypeSpec<Qualified> type;
  std::optional<bool> nullable;
  ExprId defaultValue = 0, generated = 0, identityStart = 0,
         identityIncrement = 0;
  IdentityKind identity = IdentityKind::None;
  std::optional<AutoRandom> autoRandom;
  bool stored = false, defaultParenthesized = false;
  Qualified collation, characterSet;
  std::vector<PgForeignOption> postgresForeignOptions;
  std::optional<std::string> comment;
  std::vector<BasicConstraint<Name, Qualified>> constraints;
  SourceRange origin;
  SourceRange nullabilityOrigin;
  std::optional<ColumnVisibility> visibility = {};
  std::optional<CodecOption> cnosDbCodec;
  std::optional<CnosDbColumnRole> cnosDbRole;
  std::optional<IoTDbColumnRole> iotDbRole;
  std::optional<bool> identityCycle;
  std::optional<ManticoreTextProperties> manticoreText;
  std::optional<VastbaseColumnCompression> vastbaseCompression;
  std::optional<FlinkMetadataColumn> flinkMetadata;
  std::optional<CrateColumnIndex> crateIndex;
  std::optional<PinotColumnSyntax> pinot;
  std::optional<SqlAnywhereNumbering> sqlAnywhereNumbering;
  std::optional<SapIqCardinality> sapIqCardinality;
  std::shared_ptr<const Db2iPhysicalName> db2iSystemColumn = {};
  std::optional<AuroraDsqlColumnStorage> auroraDsqlStorage;
  std::shared_ptr<const BasicAuroraDsqlSequence<Qualified>> auroraDsqlIdentity;
  std::optional<KsqlColumn> ksqlColumn;
  std::optional<MppColumnEncoding> mppEncoding;
  std::optional<FireboltColumnCompression> fireboltCompression;
  bool cqlStatic = false;
  SourceRange commentOrigin;
  std::shared_ptr<const MySqlNdbBlobOptions> mysqlNdbBlob;
  std::optional<MySqlNdbStorageSelection> mysqlNdbStorage;
  std::optional<HsqlDbGeneratedBoundary> hsqlDbBoundary;
  std::optional<DorisColumnAttribute> dorisRole = {};
  std::optional<SourceRange> mariaDbPersistent = {}; // Native spelling of STORED.
};
// ARRAY expands one row into many index entries. Its element type is
// the root CAST target, never a general SQL array column or scalar cast.
struct MySqlArrayIndexPart {
  SourceRange keyword;
  bool explicitInteger = false;
};
struct MySqlFunctionalInputs {
  std::vector<ExprId> columns; // Name expressions, in lexical operand order.
  bool resolved = true;
};
struct IndexElement {
  ExprId expression = 0, prefixLength = 0;
  bool descending = false;
  std::string nulls;
  bool mysqlExpressionKey = false;
  ExprId mysqlNdbIgnoredPrefix = 0;
  bool mysqlExplicitAsc = false;
  std::shared_ptr<const MySqlFunctionalInputs> mysqlFunctionalInputs = {};
  SourceRange mysqlKeyRange = {};
  std::shared_ptr<const MySqlArrayIndexPart> mysqlArray = {};
};
enum class TableIndexMethod { Default, Btree, Hash };
enum class DamengIndexKind { Spatial, Bitmap };
template <class Name> struct BasicDamengStorage {
  std::optional<std::uint64_t> initial;
  std::optional<std::uint64_t> next;
  std::optional<std::uint64_t> minExtents;
  std::optional<Name> tablespace;
  std::optional<std::uint64_t> fillFactor;
  std::optional<std::pair<std::uint64_t, std::uint64_t>> branch;
  bool noBranch = false;
  bool clusterBtr = false;
  std::optional<bool> withCounter;
  std::optional<bool> usingLongRow;
  std::optional<std::uint64_t> section;
  std::optional<std::uint64_t> fileSize;
  std::optional<std::uint64_t> hashPartMap;
  std::optional<std::uint64_t> cache;
  bool statNone = false;
  SourceRange origin;
};
enum class MySqlIndexKind { FullText, Spatial };
struct MySqlIndexVisibility {
  bool visible;
  SourceRange origin;
};
template <class Name> struct BasicMySqlSpecialIndex {
  MySqlIndexKind kind;
  std::optional<Name> parser;
  SourceRange origin;
};
template <class Name> struct BasicPolarDbXIndex;
template <class Name> struct BasicYdbIndexOptions {
  bool asynchronous = false;
  SourceRange nameOrigin;
  std::vector<Name> keyColumns, coveredColumns;
  std::vector<SourceRange> keyOrigins, coveredOrigins;
};

struct DorisIndexOptions;
struct StarRocksIndexOptions;
template <class Name> struct BasicTableIndex {
  std::optional<Name> name;
  std::vector<IndexElement> keys;
  TableIndexMethod method = TableIndexMethod::Default;
  bool unique = false, global = false;
  std::shared_ptr<const BasicPolarDbXIndex<Name>> polarDbX = {};
  std::optional<BasicMySqlSpecialIndex<Name>> mysqlSpecialIndex;
  std::optional<MySqlIndexVisibility> visibility;
  ExprId predicate = 0; // TiDB partial index on CREATE TABLE or ALTER TABLE.
  std::optional<std::string> comment;
  SourceRange origin;
  std::shared_ptr<const BasicYdbIndexOptions<Name>> ydb;
  std::shared_ptr<const StarRocksIndexOptions> starRocks = {};
  std::shared_ptr<const DorisIndexOptions> doris = {};
  bool mysqlConstraint = false, mysqlNameFromConstraint = false;
  std::optional<Name> mysqlConstraintName = {};
};
template<class Name> struct BasicTableTriggerMode {
  bool enabled = false;
  std::vector<Name> names; // Empty denotes ALL.
};
template<class Name> struct BasicTableConstraintMode {
  std::vector<Name> names; // SQL Server can select ALL without listing names.
  bool enabled = false;
  std::optional<bool> validateExisting;
};
struct ConstraintModification {
  std::optional<bool> initiallyDeferred, rely, enabled, validateExisting;
};
template<class Name> struct BasicMySqlTableCharacterSet {
  std::optional<Name> characterSet, collation;
  bool convertsColumns = false, databaseDefault = false;
};
// Unspecified placement is distinct from an explicit FIRST.
enum class MySqlColumnPosition { First, After, Before };
template<class Name> struct BasicMySqlColumnPlacement {
  MySqlColumnPosition kind = MySqlColumnPosition::First;
  std::optional<Name> anchor;
  SourceRange origin;
};
template <class Name, class Qualified> struct BasicAlterAction {
  AlterKind kind = AlterKind::AddColumn;
  std::optional<Name> name, newName;
  std::optional<BasicColumnSpec<Name, Qualified>> column;
  std::optional<BasicConstraint<Name, Qualified>> constraint;
  std::optional<BasicTableIndex<Name>> index;
  std::optional<MySqlIndexVisibility> indexVisibility;
  std::optional<bool> checkEnforced;
  std::optional<BasicTableTriggerMode<Name>> tableTriggerMode;
  std::optional<BasicTableConstraintMode<Name>> tableConstraintMode;
  std::optional<ConstraintModification> constraintModification;
  std::optional<bool> mysqlIndexKeysEnabled;
  std::optional<BasicMySqlTableCharacterSet<Name>> mysqlTableCharacterSet;
  std::optional<SourceRange> postgresNotValid;
  PgTableFireMode fireMode = PgTableFireMode::Origin;
  PgTriggerSelector triggerSelector = PgTriggerSelector::Named;
  PgReplicaIdentity replicaIdentity = PgReplicaIdentity::Default;
  std::vector<PgForeignOption> postgresForeignOptions;
  std::optional<BasicTypeSpec<Qualified>> type;
  ExprId value = 0;
  bool defaultParenthesized = false;
  bool defaultOnNull = false;
  std::optional<bool> nullable;
  bool ifExists = false, ifNotExists = false;
  bool indexCreationSkipped = false;
  DropBehavior dropBehavior = DropBehavior::Default;
  ConstraintIndexDrop constraintIndexDrop = ConstraintIndexDrop::Default;
  bool oracleConstraintDropOnline = false;
  SourceRange origin;
  std::optional<ColumnVisibility> columnVisibility = {};
  std::optional<AuroraDsqlColumnStorage> auroraDsqlStorage;
  std::optional<bool> auroraDsqlDeferrable, auroraDsqlInitiallyDeferred;
  std::optional<CodecOption> cnosDbCodec;
  std::optional<BasicMySqlColumnPlacement<Name>> mysqlPlacement = {};
  std::shared_ptr<const BasicDorisColumnChange<Name>> dorisChange = {};
};
enum class YugabyteSplitBoundKind { Expression, Minimum, Maximum };
struct YugabyteSplitBound {
  YugabyteSplitBoundKind kind = YugabyteSplitBoundKind::Expression;
  ExprId expression = 0;
  SourceRange origin;
};
struct YugabyteSplitPoint {
  std::vector<YugabyteSplitBound> bounds;
  SourceRange origin;
};
// Standalone index keys have optional physical index attributes.
template<class Qualified> struct StandaloneIndexElement : IndexElement {
  Qualified collation, operatorClass;
  std::vector<typename ConflictTarget<Qualified>::Option> operatorClassOptions;
  SourceRange collationOrigin;
  YugabyteIndexOrder yugabyteOrder = YugabyteIndexOrder::Implicit;
  SourceRange yugabyteOrderOrigin;
  std::size_t yugabyteHashGroupSize = 0; // Present on the first key of the group.
};
template <class Qualified> struct BasicTruncateTarget {
  Qualified name;
  bool only = false, descendants = false;
};
enum class PartitionMethod { Hash, Key, Range, List };
struct PartitionValue {
  ExprId expression = 0;
  bool maximum = false;
  SourceRange origin;
};
template <class Name> struct SubpartitionDefinition {
  Name name;
  std::optional<Name> engine;
  std::optional<std::string> comment;
  SourceRange origin;
};
template <class Name> struct BasicSubpartition {
  PartitionMethod method = PartitionMethod::Hash;
  bool linear = false;
  ExprId keyExpression = 0;
  std::vector<Name> columns;
  std::optional<std::uint32_t> count, algorithm;
  SourceRange origin;
};
template <class Name> struct PartitionDefinition {
  Name name;
  std::vector<std::vector<PartitionValue>> values;
  std::optional<Name> engine;
  std::optional<std::string> comment;
  std::vector<SubpartitionDefinition<Name>> subpartitions;
  SourceRange origin;
};
template <class Name> struct BasicTablePartition {
  PartitionMethod method = PartitionMethod::Hash;
  bool linear = false, columnList = false;
  ExprId keyExpression = 0;
  std::vector<Name> columns;
  std::optional<std::uint32_t> count, algorithm;
  std::optional<BasicSubpartition<Name>> subpartition;
  std::vector<PartitionDefinition<Name>> definitions;
  SourceRange origin;
};
enum class PartitionOperationKind {
  Remove, Add, Reorganize, Coalesce, Drop, Truncate, Analyze, Check, Optimize,
  Rebuild, Repair, Exchange, DiscardTablespace, ImportTablespace
};
const char *partitionOperationName(PartitionOperationKind);
template <class Name, class Qualified> struct BasicPartitionOperation {
  PartitionOperationKind kind = PartitionOperationKind::Remove;
  bool all = false;
  std::vector<Name> targets;
  std::optional<std::uint32_t> count;
  std::optional<PartitionMethod> partitionMethod;
  std::vector<PartitionDefinition<Name>> definitions;
  Qualified exchangeTable;
  std::optional<bool> validation;
  SourceRange origin;
};
struct VirtualTableArgument {
  std::string payload;
  SourceRange origin;
};
template <class Name> struct BasicVirtualTable {
  Name module;
  bool argumentList = false;
  std::vector<VirtualTableArgument> arguments;
};
enum class MySqlViewAlgorithm { Unspecified, Undefined, Merge, TempTable };
enum class MySqlViewSecurity { Unspecified, Definer, Invoker };
enum class SqlServerViewAttribute { Encryption, SchemaBinding, ViewMetadata };
const char *sqlServerViewAttributeName(SqlServerViewAttribute);
struct MySqlViewOptions {
  MySqlViewAlgorithm algorithm = MySqlViewAlgorithm::Unspecified;
  MySqlViewSecurity security = MySqlViewSecurity::Unspecified;
  std::optional<TriggerDefiner> definer;
};
const char *mysqlViewAlgorithmName(MySqlViewAlgorithm);
const char *mysqlViewSecurityName(MySqlViewSecurity);
enum class MySqlLoadableResult { String, Integer, Real, Decimal };
struct MySqlLoadableFunction {
  MySqlLoadableResult result=MySqlLoadableResult::String;
  std::string library;
  bool aggregate=false;
};
const char *mysqlLoadableResultName(MySqlLoadableResult);
enum class OlapKeyKind { Unspecified, Duplicate, Aggregate, Unique, Primary };
enum class OlapDistribution { Unspecified, Hash, Random };
enum class OlapRefreshMode { Unspecified, Async, Manual, Schedule, OnChange };
enum class StarRocksViewAction {
  Definition, ChangeRefresh, Activate, Deactivate, Rename, Swap, SetProperties,
  Refresh, CancelRefresh, ForceDrop
};
enum class StarRocksRefreshWait { Unspecified, Sync, Async };
// The refresh policy persisted with a view is independent of how a single
// REFRESH command waits for completion. A legacy ASYNC EVERY spelling and
// SCHEDULE share the same interval semantics but retain the source keyword.
struct StarRocksSchedule {
  std::string startTime;
  std::uint64_t interval = 0;
  std::string unit;
  SourceRange startRange, intervalRange, unitRange;
};
struct StarRocksRefreshRequest {
  struct PartitionValue {
    std::optional<std::string> value; // SQL NULL has no value.
    SourceRange origin;
  };
  std::vector<std::vector<PartitionValue>> keys;
  bool compositeKeys = false;
  std::string lower, upper;
  SourceRange lowerRange, upperRange;
  bool force = false;
  StarRocksRefreshWait wait = StarRocksRefreshWait::Unspecified;
  std::optional<std::uint32_t> priority;
  SourceRange priorityRange;
};
enum class OlapRefreshStart { Unspecified, Immediate, Deferred };
struct StarRocksViewColumnComment {
  std::size_t index = 0;
  std::string text;
  SourceRange origin;
};
// Keep omitted USING distinct from an explicit method. Doris index options
// use a separate PROPERTIES clause even when the engine chooses the method.
enum class DorisIndexType { Implicit, Inverted, NgramBf, Ann, Bitmap };
inline const char *dorisIndexTypeName(DorisIndexType type) {
  switch (type) {
  case DorisIndexType::Inverted: return "INVERTED";
  case DorisIndexType::NgramBf: return "NGRAM_BF";
  case DorisIndexType::Ann: return "ANN";
  case DorisIndexType::Bitmap: return "BITMAP";
  case DorisIndexType::Implicit: return "";
  }
  return "";
}
struct DorisIndexOptions {
  DorisIndexType type = DorisIndexType::Implicit;
  std::vector<std::pair<std::string, std::string>> properties;
  std::optional<std::string> comment;
  SourceRange nameRange, columnRange, typeRange, propertiesRange, commentRange;
  std::vector<SourceRange> propertyRanges;
  bool ifNotExists = false; // INDEX in the column list or ADD INDEX.
};
enum class StarRocksIndexType { Implicit, Bitmap, Gin, NgramBf, Vector };
inline const char *starRocksIndexTypeName(StarRocksIndexType type) {
  switch (type) {
  case StarRocksIndexType::Bitmap: return "BITMAP";
  case StarRocksIndexType::Gin: return "GIN";
  case StarRocksIndexType::NgramBf: return "NGRAMBF";
  case StarRocksIndexType::Vector: return "VECTOR";
  case StarRocksIndexType::Implicit: return "";
  }
  return "";
}
// USING owns the property list. Keep it separate from table/view PROPERTIES
// and from MySQL access methods, even when the index type was omitted.
struct StarRocksIndexOptions {
  StarRocksIndexType type = StarRocksIndexType::Implicit;
  std::vector<std::pair<std::string, std::string>> properties;
  std::optional<std::string> comment;
  SourceRange nameRange, columnRange, typeRange, commentRange;
};
template <class Name> struct StarRocksViewIndex : StarRocksIndexOptions {
  Name name, column;
  SourceRange origin;
};
template <class Name> struct OlapViewOptions {
  std::optional<Name> partitionColumn;
  std::string dateTruncUnit;
  OlapRefreshMode refresh = OlapRefreshMode::Unspecified;
  OlapRefreshStart start = OlapRefreshStart::Unspecified;
  SourceRange partitionOrigin, refreshOrigin;
  StarRocksViewAction action = StarRocksViewAction::Definition;
  SourceRange actionOrigin;
  std::optional<StarRocksSchedule> schedule;
  std::optional<StarRocksRefreshRequest> request;
  std::vector<Name> swapTarget;
  std::vector<StarRocksViewIndex<Name>> indexes;
  std::vector<StarRocksViewColumnComment> columnComments;
  std::vector<Name> additionalPartitionColumns;
  std::vector<SourceRange> partitionColumnRanges;
  std::string str2dateFormat;
};
template <class Name> struct BasicOlapLayout {
  OlapKeyKind key = OlapKeyKind::Unspecified;
  OlapDistribution distribution = OlapDistribution::Unspecified;
  std::vector<Name> keyColumns, distributionColumns, sortColumns;
  SourceRange keyOrigin, distributionOrigin, sortOrigin;
  std::optional<std::uint32_t> buckets;
  bool automaticBuckets = false;
  std::shared_ptr<const OlapViewOptions<Name>> view;
  std::vector<std::pair<std::string,std::string>> properties;
};
enum class RoutineIdentityMode { Implicit, In, Out, InOut, Variadic };
template <class Name, class Qualified> struct BasicRoutineIdentity {
  struct Argument {
    RoutineIdentityMode mode = RoutineIdentityMode::Implicit;
    std::optional<Name> name;
    BasicTypeSpec<Qualified> type;
  };
  std::vector<Argument> arguments;
};
enum class PgExtensionAction { Create, Drop, Update, SetSchema, AddMember, DropMember };
enum class PgExtensionMemberKind {
  AccessMethod, Cast, Collation, Conversion, Domain, EventTrigger, ForeignDataWrapper, ForeignTable,
  Function, Language, MaterializedView, OperatorClass, OperatorFamily, Procedure, Routine, Schema,
  Sequence, Server, Table, TextSearchConfiguration, TextSearchDictionary, TextSearchParser,
  TextSearchTemplate, Transform, Type, View
};
std::string_view postgresExtensionMemberName(PgExtensionMemberKind);
std::string_view postgresExtensionActionName(PgExtensionAction);
template<class Name, class Qualified> struct BasicPgExtension {
  struct Member {
    PgExtensionMemberKind kind = PgExtensionMemberKind::Table;
    Qualified name;
    std::optional<Name> accessMethod, language;
    std::optional<BasicTypeSpec<Qualified>> sourceType, targetType;
    std::optional<BasicRoutineIdentity<Name, Qualified>> signature;
    SourceRange origin;
  };
  PgExtensionAction action = PgExtensionAction::Create;
  std::vector<Name> names;
  std::optional<Name> schema;
  std::optional<std::string> version;
  std::optional<Member> member;
  DropBehavior dropBehavior = DropBehavior::Default;
  bool hasExistenceGuard = false, cascade = false;
  SourceRange origin;
};
using PgExtensionSyntax = BasicPgExtension<NamePart, QualifiedName>;
using ModelPgExtension = BasicPgExtension<std::string, std::vector<std::string>>;
enum class PgPrivilege { All, Select, Insert, Update, Delete, Truncate, References, Trigger, Maintain,
                         Usage, Create, Connect, Temporary, Execute, Set, AlterSystem };
enum class PgPrivilegeObject { Table, Sequence, Database, Domain, ForeignDataWrapper, ForeignServer,
                               Function, Procedure, Routine, Language, LargeObject, Parameter, Schema,
                               Tablespace, Type };
enum class PgPrivilegeOption { Grant, Admin, Inherit, Set };
enum class PgRoleReferenceKind { Named, Public, CurrentRole, CurrentUser, SessionUser };
template<class Name> struct BasicPgRoleReference {
  PgRoleReferenceKind kind = PgRoleReferenceKind::Named;
  std::optional<Name> name;
  SourceRange origin;
};
enum class PgEventTriggerEvent { DdlStart, DdlEnd, SqlDrop, TableRewrite, Login };
enum class PgEventTriggerAction { Create, Drop, FireMode, Rename, Owner, Comment };
struct PgEventTriggerOptions {
  PgEventTriggerAction action = PgEventTriggerAction::Create;
  PgEventTriggerEvent event = PgEventTriggerEvent::DdlStart;
  PgTableFireMode fireMode = PgTableFireMode::Origin;
  DropBehavior dropBehavior = DropBehavior::Default;
  bool guarded = false, executeProcedure = false;
  std::vector<std::string> tags;
  std::optional<std::string> comment;
  SourceRange functionOrigin;
};
template<class Name, class Qualified> struct BasicPgEventTrigger : PgEventTriggerOptions {
  Name name;
  Qualified function;
  std::optional<Name> rename;
  std::optional<BasicPgRoleReference<Name>> owner;
};
using PgEventTriggerSyntax = BasicPgEventTrigger<NamePart, QualifiedName>;
using ModelPgEventTrigger = BasicPgEventTrigger<std::string, std::vector<std::string>>;
std::string_view postgresEventTriggerEventName(PgEventTriggerEvent);
enum class PgForeignDataAction { Create, Alter, Drop, Import };
enum class PgForeignDataObject { Wrapper, Server, UserMapping, Schema };
enum class PgForeignTableFilter { All, Limit, Exclude };
struct PgForeignDataOptions {
  PgForeignDataAction action = PgForeignDataAction::Create;
  PgForeignDataObject object = PgForeignDataObject::Wrapper;
  bool guarded = false, setVersion = false;
  DropBehavior dropBehavior = DropBehavior::Default;
  PgForeignTableFilter filter = PgForeignTableFilter::All;
  std::optional<std::string> serverType, serverVersion;
  std::vector<PgForeignOption> options;
};
template<class Name, class Qualified> struct BasicPgForeignData : PgForeignDataOptions {
  std::optional<Name> name, server, wrapper, namespaceTarget, rename;
  std::optional<BasicPgRoleReference<Name>> principal, owner;
  std::vector<Name> tables;
  std::optional<Qualified> handler, validator, connection;
};
using PgForeignDataSyntax = BasicPgForeignData<NamePart, QualifiedName>;
using ModelPgForeignData = BasicPgForeignData<std::string, std::vector<std::string>>;
template<class Name, class Qualified> struct BasicPgForeignTable {
  std::optional<Name> server; // DROP FOREIGN TABLE has no server clause.
  std::vector<Qualified> parents;
  std::vector<PgForeignOption> options;
};
enum class PgPublicationAction { Create, Add, SetMembers, Remove, SetOptions, Owner, Rename, Drop };
enum class PgPublicationMemberKind { Table, Schema, CurrentSchema };
enum class PgPublicationGeneratedColumns { None, Stored };
struct PgPublicationOperations {
  bool insert = false, update = false, remove = false, truncate = false;
};
struct PgPublicationOptions {
  std::optional<PgPublicationOperations> publish;
  std::optional<bool> viaPartitionRoot;
  std::optional<PgPublicationGeneratedColumns> generatedColumns;
};
std::string_view pgPublicationActionName(PgPublicationAction);
std::string pgPublicationOperationsText(const PgPublicationOperations &);
struct ModelPgPublicationPredicate {
  QueryId scope = 0;
  ExprId expression = 0;
};
template<class Name, class Qualified, class Predicate> struct BasicPgPublication {
  struct Member {
    PgPublicationMemberKind kind = PgPublicationMemberKind::Table;
    Qualified name;
    std::vector<Name> columns;
    SourceRange origin, nameOrigin;
    std::vector<SourceRange> columnOrigins;
    std::optional<Predicate> filter;
    TableInheritance inheritance = TableInheritance::Default;
  };
  PgPublicationAction action = PgPublicationAction::Create;
  std::vector<Name> names;
  std::vector<SourceRange> nameOrigins;
  std::vector<Member> members, exclusions;
  bool allTables = false, allSequences = false;
  std::optional<PgPublicationOptions> options;
  std::optional<BasicPgRoleReference<Name>> owner;
  std::optional<Name> rename;
  bool ifExists = false;
  DropBehavior dropBehavior = DropBehavior::Default;
  SourceRange origin;
};
using PgPublicationSyntax = BasicPgPublication<NamePart, QualifiedName, ExprId>;
using ModelPgPublication = BasicPgPublication<std::string, std::vector<std::string>, ModelPgPublicationPredicate>;
enum class PgSubscriptionAction {
  Create, Drop, Connection, Server, SetPublications, AddPublications, DropPublications,
  RefreshPublications, RefreshSequences, SetOptions, Enable, Disable, Skip, Owner, Rename
};
enum class PgSubscriptionOption {
  Connect, CreateSlot, Enabled, CopyData, SlotName, SynchronousCommit, Binary, Streaming, TwoPhase,
  DisableOnError, PasswordRequired, RunAsOwner, Origin, Failover, RetainDeadTuples, MaxRetentionDuration,
  WalReceiverTimeout, Refresh
};
struct PgSubscriptionDuration {
  std::string setting;
  std::int32_t milliseconds;
};
struct PgSubscriptionSetting {
  PgSubscriptionOption option;
  std::variant<bool, std::int32_t, std::string, PgSubscriptionDuration> value;
  SourceRange origin;
};
std::string_view pgSubscriptionOptionName(PgSubscriptionOption);
std::string_view pgSubscriptionActionName(PgSubscriptionAction);
template<class Name> struct BasicPgSubscription {
  PgSubscriptionAction action = PgSubscriptionAction::Create;
  Name name;
  SourceRange origin, nameOrigin, connectionOrigin;
  std::optional<Name> server, rename;
  std::optional<std::string> connection; // May contain credentials. AST and IR dumps redact this field.
  std::vector<Name> publications;
  std::vector<SourceRange> publicationOrigins;
  std::vector<PgSubscriptionSetting> settings;
  std::optional<std::uint64_t> skipLsn; // An absent LSN clears the skip position.
  std::optional<BasicPgRoleReference<Name>> owner;
  bool ifExists = false;
  DropBehavior dropBehavior = DropBehavior::Default;
};
using PgSubscriptionSyntax = BasicPgSubscription<NamePart>;
using ModelPgSubscription = BasicPgSubscription<std::string>;
enum class PgRoleAction { Create, Alter, Rename, Drop, Configure, AddMembers, DropMembers };
enum class PgRoleSpelling { Role, User, Group };
enum class PgRoleAttribute { Superuser, CreateDb, CreateRole, Inherit, Login, Replication, BypassRls };
enum class PgRoleMembership { InRole, Members, Administrators };
struct PgRolePassword {
  std::optional<std::string> value; // Disengaged for an explicit PASSWORD NULL.
  bool encrypted = false;
};
struct PgRoleSettingFromCurrent {
  std::vector<std::string> parameter;
};
using PgRoleSetting = std::variant<PgRuntimeSetting, PgSearchPath, PgRoleSettingFromCurrent>;
enum class PgNamespaceAction { Define, Options, Rename, Owner, Tablespace, RefreshCollation, Configure, ForceDrop };
enum class PgDatabaseOptionKind {
  Owner, Template, Encoding, Strategy, Locale, LcCollate, LcCtype, BuiltinLocale,
  IcuLocale, IcuRules, LocaleProvider, CollationVersion, Tablespace, AllowConnections,
  ConnectionLimit, IsTemplate, Oid, OpenGaussCompatibility
};
template<class Name> struct PgDatabaseNameValue { Name name; };
template<class Name> struct BasicPgTablespaceMove {
  Name from, to;
  std::vector<BasicPgRoleReference<Name>> owners;
  bool nowait = false;
  SourceRange origin;
};
template<class Name> struct BasicPgNamespace {
  struct Option {
    PgDatabaseOptionKind kind;
    std::variant<std::monostate, PgDatabaseNameValue<Name>, std::string, std::int64_t, bool, OpenGaussMode> value;
    SourceRange origin;
  };
  PgNamespaceAction action = PgNamespaceAction::Define;
  std::vector<Option> options;
  std::optional<BasicPgRoleReference<Name>> owner;
  bool inferredSchemaName = false;
  std::optional<Name> newName, tablespace;
  std::optional<PgRoleSetting> setting;
  std::vector<QueryId> elements;
  SourceRange origin;
};
using PgNamespaceSyntax = BasicPgNamespace<NamePart>;
using ModelPgNamespace = BasicPgNamespace<std::string>;

template<class Name> struct BasicPgRole {
  using Reference = BasicPgRoleReference<Name>;
  struct Membership {
    PgRoleMembership kind = PgRoleMembership::InRole;
    std::vector<Reference> roles;
  };
  PgRoleAction action = PgRoleAction::Create;
  PgRoleSpelling spelling = PgRoleSpelling::Role;
  std::vector<Reference> targets, members;
  std::vector<std::pair<PgRoleAttribute, bool>> flags;
  std::vector<Membership> membership;
  std::optional<Name> newName, database;
  std::optional<std::int32_t> connectionLimit, sysid;
  std::optional<PgRolePassword> password;
  std::optional<std::string> validUntil;
  std::optional<PgRoleSetting> setting;
  bool all = false, ifExists = false;
  SourceRange origin;
};
using PgRoleSyntax = BasicPgRole<NamePart>;
using ModelPgRole = BasicPgRole<std::string>;
template <class Name, class Qualified> struct BasicPgPrivilegeChange {
  struct Privilege {
    PgPrivilege kind = PgPrivilege::All;
    std::vector<Name> columns;
    SourceRange origin;
    std::vector<SourceRange> columnOrigins;
  };
  struct Object {
    Qualified name;
    std::optional<std::uint32_t> oid = {};
    std::optional<BasicRoutineIdentity<Name, Qualified>> signature = {};
    SourceRange origin;
  };
  using Principal = BasicPgRoleReference<Name>;
  std::optional<PgPrivilegeObject> objectKind = {};
  bool allInSchema = false;
  std::vector<Privilege> privileges;
  std::vector<Name> roles;
  std::vector<Object> objects;
  std::vector<Principal> grantees;
  std::optional<Principal> grantor = {};
  std::vector<std::pair<PgPrivilegeOption, bool>> options;
  std::optional<PgPrivilegeOption> revokeOption = {};
  DropBehavior behavior = DropBehavior::Default;
};
enum class OraclePrivilegeTarget { Named, Schema, User, Directory, Edition, MiningModel,
                                   JavaSource, JavaResource, TranslationProfile };
enum class OraclePrivilegeDelegation { None, Grant, Admin, Delegate };
enum class OraclePrivilegeContainer { Default, Current, All };
template <class Name, class Qualified> struct BasicOraclePrivilegeChange {
  struct Item {
    std::string keyword;
    std::optional<Name> role = {};
    std::vector<Name> columns;
    std::vector<SourceRange> columnOrigins;
    SourceRange origin;
  };
  struct Grantee {
    std::optional<Name> name = {}; // An absent name represents PUBLIC.
    SourceRange origin;
  };
  std::optional<OraclePrivilegeTarget> targetKind = {};
  Qualified target;
  SourceRange targetOrigin;
  std::vector<Item> items;
  std::vector<Grantee> grantees;
  OraclePrivilegeDelegation delegation = OraclePrivilegeDelegation::None;
  OraclePrivilegeContainer container = OraclePrivilegeContainer::Default;
  bool hierarchy = false, cascadeConstraints = false, force = false;
};
enum class SqlServerIndexAction { Rebuild, Reorganize, Disable, Set, Resume, Pause, Abort };
enum class SqlServerIndexOptionKind {
  PadIndex, FillFactor, SortInTempdb, IgnoreDupKey, StatisticsNoRecompute, StatisticsIncremental,
  Online, Resumable, MaxDuration, AllowRowLocks, AllowPageLocks, MaxDop, DataCompression,
  XmlCompression, LobCompaction, CompressAllRowGroups, OptimizeForSequentialKey, CompressionDelay,
  WaitAtLowPriority
};
enum class SqlServerIndexCompression { None, Row, Page, Columnstore, ColumnstoreArchive };
enum class SqlServerIndexWaitAbort { None, Self, Blockers };
struct SqlServerIndexWait {
  unsigned duration = 0;
  bool minutes = false;
  SqlServerIndexWaitAbort abort = SqlServerIndexWaitAbort::None;
};
enum class SqlServerPartitionAction {
  CreateFunction, SplitFunction, MergeFunction, DropFunction, CreateScheme, NextUsed, DropScheme
};
template<class Name, class Qualified> struct BasicSqlServerPartitionCommand {
  SqlServerPartitionAction action;
  Name name;
  std::optional<Name> function, collation;
  std::optional<BasicTypeSpec<Qualified>> parameterType;
  std::optional<bool> rangeRight;
  std::vector<ExprId> boundaries;
  std::vector<Name> filegroups;
  bool allFilegroups = false;
  SourceRange origin, nameOrigin;
};
using SqlServerPartitionSyntax = BasicSqlServerPartitionCommand<NamePart, QualifiedName>;
using ModelSqlServerPartition = BasicSqlServerPartitionCommand<std::string, std::vector<std::string>>;
template<class Name> struct BasicSqlServerTablePlacement {
  Name dataSpace;
  std::optional<Name> partitionColumn;
  SourceRange origin;
};
template<class Qualified> struct BasicSqlServerTableSwitch {
  Qualified target;
  ExprId sourcePartition = 0, targetPartition = 0;
  std::optional<SqlServerIndexWait> wait;
  SourceRange origin, targetOrigin;
};
struct SqlServerIndexOption {
  SqlServerIndexOptionKind kind = SqlServerIndexOptionKind::PadIndex;
  std::variant<bool, unsigned, SqlServerIndexCompression> value = false;
  bool minutes = false;
  std::optional<SqlServerIndexWait> wait;
  std::vector<std::pair<unsigned, std::optional<unsigned>>> partitions;
  SourceRange origin;
};
struct SqlServerAlterIndex {
  SqlServerIndexAction action = SqlServerIndexAction::Rebuild;
  bool allPartitions = false, resumable = false;
  ExprId partition = 0;
  std::vector<SqlServerIndexOption> options;
  SourceRange origin;
};
enum class MySqlAlterAlgorithm { Default, Copy, Inplace, Instant, Nocopy };
enum class MySqlAlterLock { Default, None, Shared, Exclusive };
struct MySqlAlterDirective {
  std::variant<MySqlAlterAlgorithm, MySqlAlterLock> value;
  SourceRange origin;
};
enum class OracleIndexParallelism { Unspecified, Serial, DefaultDegree, ExplicitDegree };
enum class OracleIndexOperation { Create, Rebuild, Rename, Attributes, Unusable, Coalesce, Monitor, Unmonitor, Enable, Disable, Drop };
enum class OracleIndexOptionKind {
  Tablespace, Reverse, Sort, Parallel, Compression, Logging, Visibility, FullIndexing, Local, Online,
  Unusable, PctFree, IniTrans, ComputeStatistics, Force
};
enum class OracleIndexCompressionMode { Disabled, Prefix, AdvancedDefault, AdvancedLow, AdvancedHigh };
struct OracleIndexCompression {
  OracleIndexCompressionMode mode;
  std::optional<unsigned> prefix;
};
struct OracleIndexParallel {
  OracleIndexParallelism mode;
  unsigned degree = 0;
};
std::string_view oracleIndexOperationName(OracleIndexOperation);
std::string_view oracleIndexOptionName(OracleIndexOptionKind);
std::string_view oracleIndexCompressionName(OracleIndexCompressionMode);
template<class Name> struct BasicOracleIndex {
  struct Option {
    OracleIndexOptionKind kind;
    std::variant<std::monostate, bool, unsigned, Name, OracleIndexParallel, OracleIndexCompression> value;
    SourceRange origin;
  };
  OracleIndexOperation operation = OracleIndexOperation::Create;
  bool bitmap = false, subpartition = false;
  std::optional<Name> partition, rename;
  std::vector<Option> options;
  SourceRange origin;
};
using OracleIndexSyntax = BasicOracleIndex<NamePart>;
using ModelOracleIndex = BasicOracleIndex<std::string>;
enum class OracleViewRestriction { ReadOnly, CheckOption };
enum class OracleViewAction { Definition, Compile, ReadOnly, ReadWrite, ModifyMaterialized, ConsiderFresh, PreserveTable,
                              AddKey, ModifyReliance, DropNamed, DropPrimary, DropUnique, Editionable, Noneditionable };
enum class OracleMaterializedBuild { Immediate, Deferred, Prebuilt };
enum class OracleMaterializedRefresh { Fast, Complete, Force, Never };
enum class OracleRefreshTiming { Commit, Demand, Statement };
enum class OracleMaterializedIdentity { PrimaryKey, RowId };
std::string_view oracleViewActionName(OracleViewAction);
std::string_view oracleMaterializedBuildName(OracleMaterializedBuild);
std::string_view oracleMaterializedRefreshName(OracleMaterializedRefresh);
std::string_view oracleRefreshTimingName(OracleRefreshTiming);
// View keys describe unenforced metadata only. aliasesBefore preserves
// their position among column aliases without injecting phantom columns.
template<class Name> struct BasicOracleViewKey {
  ConstraintKind kind = ConstraintKind::PrimaryKey;
  std::optional<Name> name;
  std::vector<Name> columns, referencedTable, referencedColumns;
  std::size_t aliasesBefore = 0;
  bool inlineColumn = false, explicitNovalidate = false;
  std::optional<bool> rely;
  SourceRange origin;
};
template<class Name> struct BasicOracleView {
  OracleViewAction action = OracleViewAction::Definition;
  std::vector<std::pair<std::size_t, ColumnVisibility>> visibility;
  std::optional<bool> alteredReliance;
  std::vector<Name> uniqueColumns;
  std::vector<BasicOracleViewKey<Name>> keys;
  std::optional<bool> force, editionable, bequeathCurrentUser;
  bool editioning = false;
  std::optional<OracleViewRestriction> restriction;
  std::optional<Name> constraint;
  std::optional<OracleMaterializedBuild> build;
  std::optional<Name> tablespace;
  std::optional<bool> reducedPrecision, usingIndex, queryRewrite;
  bool refreshClause = false;
  std::optional<OracleMaterializedRefresh> refresh;
  std::optional<OracleRefreshTiming> timing;
  std::optional<OracleMaterializedIdentity> refreshIdentity;
  // FORCE permits these source-binding failures and creates an invalid view.
  std::vector<Diagnostic> deferredDiagnostics;
  SourceRange origin;
};
using OracleViewSyntax = BasicOracleView<NamePart>;
using ModelOracleView = BasicOracleView<std::string>;

template <class Name, class Qualified> struct BasicOracleDomainIndex {
  struct Partition {
    Name name;
    std::optional<std::string> parameters = {};
    SourceRange origin;
  };
  struct OrderColumn {
    ExprId column = 0;
    bool descending = false;
  };
  Qualified type;
  std::optional<std::string> parameters = {};
  std::vector<Partition> partitions;
  std::vector<ExprId> filterColumns;
  std::vector<OrderColumn> orderColumns;
  OracleIndexParallelism parallelism = OracleIndexParallelism::Unspecified;
  unsigned degree = 0;
  bool local = false, online = false, unusable = false;
  SourceRange origin;
};
enum class OraclePartitionMethod { Range, List, Hash, System, Unpartitioned };
std::string_view oraclePartitionMethodName(OraclePartitionMethod);
struct OraclePartitionBound {
  ExprId expression = 0;
  bool maximum = false;
  SourceRange origin;
};
template<class Name> struct OraclePartitionQuantity {
  std::uint32_t count = 0;
  std::vector<Name> tablespaces;
};
template<class Name> struct OraclePartitionDescriptor {
  std::optional<Name> name, tablespace;
  std::vector<std::vector<OraclePartitionBound>> bounds;
  bool defaultPartition = false, groupedValues = false, rangeUpperBound = false;
  SourceRange origin;
};
template<class Name> struct OracleTablePartitionDescriptor : OraclePartitionDescriptor<Name> {
  std::optional<OraclePartitionQuantity<Name>> subpartitionQuantity;
  std::vector<OraclePartitionDescriptor<Name>> subpartitions;
};
template<class Name> struct OraclePartitionKey {
  OraclePartitionMethod method = OraclePartitionMethod::Range;
  std::vector<Name> columns;
  SourceRange origin;
};
template<class Name> struct BasicOraclePartitionSpec {
  OraclePartitionKey<Name> key;
  std::optional<OraclePartitionKey<Name>> subpartitionKey;
  ExprId interval = 0;
  bool automaticList = false, subpartitionQuantityIsTemplate = false;
  std::vector<Name> tablespaces;
  std::optional<OraclePartitionQuantity<Name>> quantity, subpartitionQuantity;
  std::vector<OraclePartitionDescriptor<Name>> subpartitionTemplate;
  std::vector<OracleTablePartitionDescriptor<Name>> partitions;
  std::optional<bool> rowMovement;
  SourceRange origin;
};
enum class OraclePartitionOperationKind { Add, Drop, Truncate, Exchange, Rename, Move, Split, Merge, Coalesce };
std::string_view oraclePartitionOperationName(OraclePartitionOperationKind);
enum class OraclePartitionStorage { Default, Drop, DropAll, Reuse };
enum class OraclePartitionIndexes { Default, All, Global };
enum class OraclePartitionSplitKind { At, List, Into };
template<class Name> struct OraclePartitionTarget {
  std::optional<Name> name;
  std::vector<OraclePartitionBound> keyValues;
  SourceRange origin;
};
template<class Name, class Qualified> struct BasicOraclePartitionOperation {
  OraclePartitionOperationKind kind = OraclePartitionOperationKind::Drop;
  OraclePartitionStorage storage = OraclePartitionStorage::Default;
  OraclePartitionIndexes indexes = OraclePartitionIndexes::Default;
  OraclePartitionSplitKind splitKind = OraclePartitionSplitKind::At;
  std::optional<OraclePartitionMethod> addMethod;
  std::optional<Name> renamed, tablespace;
  std::optional<bool> includeIndexes, validate;
  std::optional<std::uint32_t> parallel;
  Qualified exchangeTable;
  std::vector<OraclePartitionTarget<Name>> targets;
  std::vector<OraclePartitionDescriptor<Name>> definitions;
  std::vector<std::vector<OraclePartitionBound>> splitValues;
  bool subpartition = false, plural = false, mergeThrough = false, splitGroupedValues = false;
  bool cascade = false, online = false;
  SourceRange origin;
};
struct PgRefreshMaterializedViewOptions {
  bool concurrently = false;
  std::optional<bool> withData;
  SourceRange origin;
};
template<class Qualified> struct BasicPgInheritance {
  struct Parent {
    Qualified name;
    SourceRange origin;
  };
  std::vector<Parent> parents;
  SourceRange origin;
};
enum class PgPartitionStrategy { Range, List, Hash, Unpartitioned };
std::string_view pgPartitionStrategyName(PgPartitionStrategy);
template <class Name, class Qualified> struct BasicPgPartitionSpec {
  struct Key {
    std::optional<Name> column;
    ExprId expression = 0;
    Qualified collation, operatorClass;
    SourceRange origin;
  };
  PgPartitionStrategy strategy = PgPartitionStrategy::Range;
  std::vector<Key> keys;
  SourceRange origin;
};
enum class PgPartitionLinkAction { CreateChild, Attach, Detach, DetachConcurrently, FinalizeDetach };
enum class PgPartitionBoundKind { Default, List, Range, Hash };
enum class PgPartitionDatumKind { Expression, Minimum, Maximum };
struct PgPartitionDatum {
  PgPartitionDatumKind kind = PgPartitionDatumKind::Expression;
  ExprId expression = 0;
  SourceRange origin;
};
struct PgPartitionBounds {
  PgPartitionBoundKind kind = PgPartitionBoundKind::Default;
  std::vector<PgPartitionDatum> lower, upper;
  std::uint32_t modulus = 0, remainder = 0;
  SourceRange origin;
};
template<class Qualified> struct BasicPgPartitionLink {
  PgPartitionLinkAction action = PgPartitionLinkAction::CreateChild;
  Qualified relation;
  SourceRange relationOrigin;
  std::optional<PgPartitionBounds> bounds;
  std::optional<SourceRange> polarSkipConstraintValidation;
};
template<class Name, class Qualified> struct BasicDuckDbMacro {
  struct Parameter {
    Name name;
    SourceRange origin;
    std::optional<BasicTypeSpec<Qualified>> type;
    ExprId defaultValue = 0;
  };
  std::vector<Parameter> parameters;
  bool table = false;
  bool functionKeyword = false;
};
struct PostgresEnumLabel {
  std::string value;
  SourceRange origin;
};
enum class PgTypeAttributeAction { Add, Drop, Retype, Rename };
template<class Name, class Qualified> struct BasicPgTypeAttributeAlter {
  PgTypeAttributeAction action;
  Name attribute;
  std::optional<Name> newName;
  std::optional<BasicTypeSpec<Qualified>> type;
  Qualified collation;
  DropBehavior behavior = DropBehavior::Default;
  bool ifExists = false;
  SourceRange origin, attributeOrigin;
};
enum class PgEnumValueAction { Append, InsertBefore, InsertAfter, Rename };
struct PgEnumAlter {
  PgEnumValueAction action;
  PostgresEnumLabel label; // New label.
  std::optional<PostgresEnumLabel> existing;
  bool ifNotExists = false;
};
template<class Name> struct PgTypeRename { Name newName; };
template<class Name> struct PgTypeSetSchema { Name schema; };
template<class Name, class Qualified>
using BasicPgTypeAlter = std::variant<PgTypeRename<Name>, PgTypeSetSchema<Name>,
    BasicPgRoleReference<Name>, std::vector<BasicPgTypeAttributeAlter<Name, Qualified>>, PgEnumAlter>;
enum class TrinoPrincipalKind { Unspecified, User, Role };
enum class TrinoViewSecurity { Definer, Invoker };
enum class TrinoStaleViewAction { Inline, Fail };
template<class Name> struct BasicTrinoProperty {
  Name name;
  ExprId value = 0; // DEFAULT when no expression is written.
  SourceRange origin;
};
template<class Name> struct BasicAthenaUnload {
  std::string destination;
  SourceRange destinationOrigin, origin;
  std::vector<BasicTrinoProperty<Name>> properties;
};
struct AthenaTextProperty {
  std::string key, value;
  SourceRange origin, valueOrigin;
};
enum class AthenaRowFormat { Default, Delimited, Serde };
enum class AthenaTransformKind { Identity, Year, Month, Day, Hour, Bucket, Truncate };
template<class Name> struct BasicAthenaTable {
  struct Partition {
    Name column;
    AthenaTransformKind transform = AthenaTransformKind::Identity;
    std::optional<std::uint32_t> width;
    SourceRange origin;
  };
  bool external = false;
  std::size_t dataColumns = 0;
  std::vector<Partition> partitions;
  std::vector<Name> bucketColumns;
  std::optional<std::uint32_t> bucketCount;
  AthenaRowFormat rowFormat = AthenaRowFormat::Default;
  std::optional<std::string> serde, storageFormat, inputFormat, outputFormat, location;
  std::vector<AthenaTextProperty> delimiters, serdeProperties, tableProperties;
  SourceRange origin, locationOrigin;
};
enum class AthenaPartitionAction { Add, Drop, Repair };
template<class Name> struct BasicAthenaPartitionChange {
  struct Key {
    Name column;
    ExprId value = 0;
    SourceRange origin;
  };
  struct Partition {
    std::vector<Key> keys;
    std::optional<std::string> location;
    SourceRange origin, locationOrigin;
  };
  AthenaPartitionAction action = AthenaPartitionAction::Add;
  bool guarded = false;
  std::vector<Partition> partitions;
  SourceRange origin;
};
struct AthenaCatalogLayout {
  bool iceberg = false;
  std::vector<std::string> partitionColumns;
};
template<class Qualified> struct BasicTrinoTableLike {
  Qualified table;
  std::size_t beforeColumn = 0;
  std::optional<bool> including;
  SourceRange origin;
};
template<class Name, class Qualified> struct BasicTrinoDdl {
  struct Principal {
    TrinoPrincipalKind kind = TrinoPrincipalKind::Unspecified;
    Name name;
  };
  std::optional<Principal> authorization;
  std::optional<TrinoViewSecurity> viewSecurity;
  ExprId gracePeriod = 0;
  std::optional<TrinoStaleViewAction> whenStale;
  std::optional<bool> withData;
  std::vector<BasicTrinoProperty<Name>> properties;
  std::vector<std::pair<std::size_t, std::vector<BasicTrinoProperty<Name>>>> columnProperties;
  std::vector<BasicTrinoTableLike<Qualified>> likes;
};
template <class Qualified> struct BasicTableGroupMember {
  Qualified table;
  SourceRange origin;
};
template <class Name> struct BasicSqlServerLocalIndex {
  struct Column {
    Name name;
    std::optional<bool> descending;
    SourceRange origin;
  };
  Name name;
  PrimaryKeyClustering clustering = PrimaryKeyClustering::Unspecified;
  bool unique = false, explicitKeys = true;
  std::optional<std::size_t> inlineColumn; // Ordinal in the owning table definition.
  std::vector<Column> keys, included;
  std::optional<SqlServerHashBuckets> hashBuckets = {};
  SourceRange origin, nameOrigin;
};
struct SqlServerMemoryOptimization {
  bool enabled = false;
  SourceRange origin;
};
struct TimescaleContinuousAggregate {
  std::optional<bool> materializedOnly;
  std::optional<bool> createGroupIndexes;
  SourceRange origin;
};
enum class RedshiftDistribution { Auto, Even, Key, All };
enum class RedshiftSortStyle { Auto, Compound, Interleaved };
template <class Name> struct BasicRedshiftLayout {
  std::optional<RedshiftDistribution> distribution;
  std::optional<RedshiftSortStyle> sortStyle;
  std::optional<Name> distributionKey;
  std::vector<Name> sortKeys;
  std::optional<bool> backup;
  bool automaticEncoding = false;
  SourceRange origin;
};
template <class Qualified> struct BasicSpannerInterleave {
  Qualified parent;
  bool enforceParent = false;
  std::optional<ReferenceAction> onDelete;
  SourceRange origin;
};
enum class SpannerTtlAction { Create, Add, Alter, Drop };
enum class SpannerStreamAction { Create, Drop, SetTracking, DropTracking, SetOptions, ResetOptions };
enum class SpannerStreamTracking { None, All, Tables };
enum class SpannerStreamOptionKind {
  RetentionPeriod, ValueCaptureType, ExcludeTtlDeletes, ExcludeInsert, ExcludeUpdate, ExcludeDelete, AllowTxnExclusion
};
enum class SpannerStreamCapture { OldAndNewValues, NewRow, NewValues, NewRowAndOldValues };
struct SpannerStreamDuration {
  std::string spelling;
  std::uint32_t seconds = 0;
};
struct SpannerStreamOption {
  SpannerStreamOptionKind kind = SpannerStreamOptionKind::RetentionPeriod;
  std::variant<std::monostate, SpannerStreamDuration, SpannerStreamCapture, bool> value;
  SourceRange origin;
};
template<class Name, class Qualified> struct BasicSpannerStream {
  struct Target {
    Qualified table;
    std::optional<std::vector<Name>> columns;
    SourceRange origin;
  };
  SpannerStreamAction action = SpannerStreamAction::Create;
  SpannerStreamTracking tracking = SpannerStreamTracking::None;
  Qualified name;
  std::vector<Target> targets;
  std::vector<SpannerStreamOption> options;
  bool guarded = false;
  SourceRange origin;
};
using SpannerStreamSyntax = BasicSpannerStream<NamePart, QualifiedName>;
using ModelSpannerStream = BasicSpannerStream<std::string, std::vector<std::string>>;
struct SpannerViewReference {
  std::string database, schema, relation;
  std::vector<std::string> columns, projectedColumns;
  SourceRange origin;
};
enum class SpannerViewSecurityMode { Invoker, Definer };
struct SpannerViewSecurity {
  SpannerViewSecurityMode mode = SpannerViewSecurityMode::Invoker;
  bool explicitClause = false;
  std::optional<bool> postgresInvokerOption;
  SourceRange origin;
};
template<class Name> struct BasicSpannerTtl {
  SpannerTtlAction action = SpannerTtlAction::Create;
  std::optional<Name> column;
  std::string interval;
  std::optional<std::int64_t> days;
  SourceRange origin, columnOrigin, intervalOrigin;
};
enum class LakehouseTransform { Identity, Year, Month, Day, Hour, Bucket, Truncate };
enum class LakehouseClustering { Linear, Hilbert };
template <class Name> struct BasicLakehousePartition {
  Name column;
  LakehouseTransform transform = LakehouseTransform::Identity;
  std::optional<std::uint32_t> size;
  SourceRange origin;
};
template <class Name> struct BasicLakehouseLayout {
  std::vector<BasicLakehousePartition<Name>> partitions;
  std::vector<Name> localSort;
  std::vector<ExprId> clustering, partitionExpressions;
  std::optional<LakehouseClustering> clusteringMethod;
  std::string fileFormat;
  std::optional<std::string> location;
  SourceRange origin;
};
enum class HanaTableStore { Row, Column };
enum class HanaLoadUnit { Default, Column, Page };
struct HanaTableStorage {
  std::optional<HanaTableStore> store;
  std::optional<HanaLoadUnit> loadUnit;
};
struct PhoenixTableLayout {
  std::optional<std::uint64_t> saltBuckets;
  std::optional<bool> immutableRows;
  std::vector<ExprId> splitPoints;
  SourceRange origin;
};
enum class QuestDbPartition { None, Hour, Day, Week, Month, Year };
template <class Name> struct BasicQuestDbTable {
  std::optional<Name> timestamp;
  std::optional<QuestDbPartition> partition;
  SourceRange partitionRange;
};
enum class TeradataPrimaryIndex { None, NonUnique, Unique };
enum class MppPlacement { Hash, Random, Replicated, Modulo };
template<class Name> struct BasicYellowbrickLayout {
  struct Partition {
    Name column;
    std::optional<std::uint64_t> buckets;
    ExprId start = 0, end = 0, step = 0;
    bool outside = false, nulls = false;
    SourceRange origin;
  };
  std::optional<MppPlacement> placement;
  std::optional<Name> distributionColumn;
  std::vector<Name> orderColumns;
  bool clustered = false;
  std::optional<bool> withData;
  std::vector<Partition> partitions;
  SourceRange distributionOrigin, orderOrigin, partitionOrigin;
};
enum class RisingWaveEmit { OnUpdate, OnWindowClose };
template <class Name> struct BasicRisingWaveWatermark {
  Name column;
  ExprId expression = 0;
  bool withTtl = false;
  SourceRange columnOrigin, origin;
};
template <class Name> struct BasicMaterializeView {
  std::optional<Name> cluster;
  struct Column {
    Name name;
    SourceRange origin;
  };
  std::vector<Column> assertNotNull, partitionBy;
};
template <class Name, class Qualified> struct BasicMppTableStorage {
  struct ColumnEncoding { Name column; MppColumnEncoding encoding; };
  Qualified accessMethod;
  std::optional<MppStorageOrientation> orientation;
  std::optional<bool> appendOptimized, checksum;
  std::optional<MppColumnEncoding> encoding;
  std::vector<ColumnEncoding> columnEncodings;
  std::vector<typename ConflictTarget<Qualified>::Option> relOptions;
  SourceRange origin;
};
enum class TeradataCtasStatistics { Default, Omit, Copy, EmptyHistograms };
struct TeradataCtas {
  bool tableSource = false;
  TeradataCtasStatistics statistics = TeradataCtasStatistics::Default;
  SourceRange origin, sourceOrigin, dataOrigin, statisticsOrigin;
};
template <class Name> struct BasicMppTableLayout {
  std::vector<Name> distributionColumns, partitionColumns, sortColumns;
  ExprId segmentation = 0;
  bool replicated = false;
  std::optional<TeradataPrimaryIndex> primaryIndex;
  std::optional<MppPlacement> placement;
  std::optional<Name> targetGroup;
  std::vector<Name> targetNodes;
  std::vector<std::vector<Name>> distributionOperatorClasses;
  std::optional<Name> primaryIndexName;
  SourceRange origin;
};
template <class Name> struct BasicTdengineSubtable {
  std::vector<Name> columns;
  std::vector<ExprId> values;
  SourceRange origin;
};
enum class IoTDbTtlKind { Default, Milliseconds };
struct IoTDbTtl {
  IoTDbTtlKind kind = IoTDbTtlKind::Default;
  std::uint64_t milliseconds = 0;
  SourceRange origin;
};
struct IgniteCacheOption {
  std::string name, value;
  SourceRange origin;
};
template <class Name> struct BasicIgniteTable {
  std::vector<IgniteCacheOption> cacheOptions;
  std::vector<Name> colocation;
  std::vector<SourceRange> colocationOrigins;
  std::optional<Name> zone;
  std::optional<std::string> storageProfile;
};
enum class IgniteSecondaryIndexKind { Sorted, Hash, Spatial };
struct IgniteSecondaryIndex {
  IgniteSecondaryIndexKind kind = IgniteSecondaryIndexKind::Sorted;
  std::optional<std::uint32_t> inlineSize, parallel;
  SourceRange origin;
};
enum class IgniteZoneParameter { Partitions, Replicas, NodesFilter, ScaleUp, ScaleDown, Consistency, Quorum };
enum class IgniteZoneKeywordValue { All, Off };
const char *igniteZoneParameterName(IgniteZoneParameter);
struct IgniteZoneOption {
  IgniteZoneParameter kind;
  std::variant<std::int64_t, std::string, IgniteZoneKeywordValue> value;
  SourceRange origin;
};
struct IgniteStorageProfile {
  std::string name;
  SourceRange origin;
};
template <class Name> struct BasicIgniteZone {
  std::vector<IgniteZoneOption> options;
  std::vector<IgniteStorageProfile> storageProfiles;
  std::optional<Name> renameTo;
  bool makeDefault = false, legacySyntax = false;
  SourceRange origin;
};
enum class HsqlTableStorage { Memory, Cached, Text };
struct DerbyTemporaryTable {
  // Both clauses delete rows by default. The optional commit value records an explicit clause.
  std::optional<bool> preserveRowsOnCommit;
  bool explicitRollback = false;
  SourceRange origin;
};
enum class YashanTableOrganization { Heap, Tac, Lsc };
enum class YashanMaintenance { Transform, Compact, BuildAc, Mcol };
struct YashanMaintenanceOption {
  YashanMaintenance action;
  bool enable;
  SourceRange origin;
};
template <class Name> struct BasicYashanTable {
  std::optional<YashanTableOrganization> organization;
  SourceRange organizationOrigin;
  std::vector<Name> sortColumns;
  std::vector<SourceRange> sortColumnOrigins;
  std::optional<bool> sortDescending, sortNullsFirst;
  bool sortScol = false;
  SourceRange sortOrigin;
  std::vector<YashanMaintenanceOption> maintenance;
};
enum class KwDbRetentionUnit { Second, Minute, Hour, Day, Week, Month, Year };
struct KwDbRetention {
  std::uint64_t amount;
  KwDbRetentionUnit unit;
  SourceRange origin;
};
struct KwDbTimeSeriesDatabase {
  std::optional<KwDbRetention> retention, partitionInterval;
  SourceRange origin;
};
template <class Name, class Qualified> struct BasicKwDbTimeSeriesTable {
  std::vector<BasicColumnSpec<Name, Qualified>> tags;
  std::vector<Name> primaryTags;
  std::vector<SourceRange> primaryTagOrigins;
  std::optional<KwDbRetention> retention;
  std::optional<std::uint64_t> hashSize;
  SourceRange origin;
};
enum class ShardPlacement { Default, Hash, Broadcast, Single, Shard };
template <class Name> struct BasicShardLayout {
  ShardPlacement placement = ShardPlacement::Default;
  std::optional<Name> key, group;
  SourceRange origin, keyOrigin;
};
template <class Name> struct BasicDrdsPartitionRule {
  std::string algorithm;
  std::vector<Name> columns;
  std::vector<SourceRange> columnOrigins;
  std::optional<std::uint64_t> argument;
  SourceRange origin;
};
template <class Name> struct BasicDrdsLayout {
  std::optional<BasicDrdsPartitionRule<Name>> database, table;
  std::optional<std::uint64_t> tablePartitions;
  std::optional<std::string> locality;
};
template <class Name> struct BasicSingleStoreKey {
  std::optional<Name> name;
  std::vector<Name> columns;
  std::vector<SourceRange> columnOrigins;
  std::vector<std::optional<bool>> descending;
  std::optional<TableIndexMethod> method;
  bool metadataOnly = false;
  SourceRange origin;
};
enum class SingleStoreTableOptionKind { Cardinality, Histogram, Sampling, SqlMode };
struct SingleStoreTableOption {
  SingleStoreTableOptionKind kind;
  std::string value;
  SourceRange origin;
};
template <class Name> struct BasicSingleStoreLayout {
  bool rowstore = false, reference = false;
  SourceRange prefix;
  std::optional<BasicSingleStoreKey<Name>> shard, sort;
  std::optional<Name> columnGroupName;
  std::optional<SourceRange> columnGroup;
  std::vector<SingleStoreTableOption> options;
};
enum class DrillCommandKind { Use, ShowFiles, ShowTables, ShowSchemas, Quoting };
template <class Qualified> struct BasicDrillCommand {
  DrillCommandKind kind = DrillCommandKind::Use;
  Qualified workspace;
  std::optional<std::string> pattern;
  SourceRange origin;
  std::optional<DrillQuotingChange> quoting;
};
enum class FireboltTableKind { Fact, Dimension };
enum class FireboltPrimaryIndexAction { None, Define, Replace, Drop };
struct FireboltTableOption {
  std::string name;
  ExprId expression = 0;
  SourceRange origin;
};
template <class Name> struct BasicFireboltTable {
  FireboltTableKind kind = FireboltTableKind::Fact;
  std::optional<SourceRange> kindOrigin;
  FireboltPrimaryIndexAction primaryIndexAction = FireboltPrimaryIndexAction::None;
  bool clone = false;
  std::vector<Name> primaryIndex;
  std::vector<SourceRange> primaryOrigins;
  std::vector<ExprId> partitions;
  std::vector<FireboltTableOption> options;
  std::optional<SourceRange> primaryOrigin, partitionOrigin, optionsOrigin;
};
enum class SynapseDistribution { Default, RoundRobin, Hash, Replicate };
enum class SynapseStorage { Default, Heap, ClusteredIndex, Columnstore };
template <class Name> struct BasicSynapseIndexKey {
  Name column;
  std::optional<bool> descending;
  SourceRange origin;
};
template <class Name> struct BasicSynapsePartition {
  Name column;
  bool right = false;
  std::vector<ExprId> boundaries;
  SourceRange columnOrigin, origin;
};
template <class Name> struct BasicSynapseTable {
  SynapseDistribution distribution = SynapseDistribution::Default;
  SynapseStorage storage = SynapseStorage::Default;
  std::vector<Name> distributionKeys;
  std::vector<SourceRange> distributionOrigins;
  std::vector<BasicSynapseIndexKey<Name>> indexKeys;
  std::optional<BasicSynapsePartition<Name>> partition;
  std::optional<std::uint32_t> maxDop;
  std::optional<SourceRange> maxDopOrigin;
  SourceRange origin;
};
enum class FabricWarehouseTableStorage { Warehouse, LocalTemporary, DistributedTemporary };
template<class Name> struct BasicFabricWarehouseTable {
  FabricWarehouseTableStorage storage = FabricWarehouseTableStorage::Warehouse;
  std::vector<Name> clusteringColumns;
  std::vector<SourceRange> clusteringOrigins;
  SourceRange options;
  std::optional<SourceRange> selectInto;
};
enum class SqlServerBulkSource { ServerPath, StorageUri, ExternalDataSource };
enum class SqlServerBulkFormat { Text, Csv, Parquet };
enum class SqlServerBulkOptionKind {
  DataSource, CodePage, DataFileType, RowTerminator, FieldTerminator, Format, FieldQuote,
  FirstRow, LastRow, FormatFile, FormatFileDataSource, MaxErrors, ErrorFile, ErrorFileDataSource,
  KeepIdentity, KeepNulls, FireTriggers, CheckConstraints, TableLock, Order, RowsPerBatch,
  KilobytesPerBatch, BatchSize
};
const char *sqlServerBulkOptionName(SqlServerBulkOptionKind);

template<class Name> struct BasicSqlServerBulkOrder {
  Name column;
  bool descending = false;
  SourceRange origin;
};
template<class Name> struct BasicSqlServerBulkOption {
  SqlServerBulkOptionKind kind;
  std::variant<bool, std::uint64_t, std::string, SqlServerBulkFormat, SourceRange,
               std::vector<BasicSqlServerBulkOrder<Name>>> value;
  bool ignored = false;
  SourceRange origin;
};
template<class Name> struct BasicSqlServerBulkInsert {
  SqlServerBulkSource sourceKind = SqlServerBulkSource::ServerPath;
  SqlServerBulkFormat format = SqlServerBulkFormat::Text;
  SourceRange sourceLocation;
  std::vector<BasicSqlServerBulkOption<Name>> options;
};

enum class FabricCopyFormat { Csv, JsonLines, Parquet };
enum class FabricCopySourceKind { AzureBlob, AzureDataLake, OneLake };
enum class FabricCopyAuthentication { SharedAccessSignature, StorageAccountKey, WorkspaceIdentity };
enum class FabricCopyOptionKind {
  FileType, Credential, ErrorFile, ErrorFileCredential, MaxErrors, Compression,
  FieldQuote, FieldTerminator, RowTerminator, FirstRow, DateFormat, Encoding,
  ParserVersion, MatchColumnCount, IdentityInsert
};
struct FabricCopySource {
  FabricCopySourceKind kind;
  SourceRange origin; // Locations can contain credentials, so the model retains only their ranges.
};
struct FabricCopyOption {
  FabricCopyOptionKind kind;
  std::variant<FabricCopyFormat, FabricCopyAuthentication, std::uint64_t, std::string, bool, SourceRange> value;
  SourceRange origin;
};
const char *fabricCopyOptionName(FabricCopyOptionKind);

template <class Name> struct BasicFabricCopyMapping {
  Name target;
  ExprId defaultValue = 0;
  std::variant<std::monostate, std::uint64_t, std::string> sourceField;
  SourceRange origin;
};
template <class Name> struct BasicFabricCopy {
  FabricCopyFormat format = FabricCopyFormat::Csv;
  std::vector<FabricCopySource> sources;
  std::vector<BasicFabricCopyMapping<Name>> columns;
  std::vector<FabricCopyOption> options;
};

struct FabricWarehouseSnapshot {
  std::string utcTimestamp;
  SourceRange origin, timestampOrigin;
};
struct FabricWarehouseOrderAll {
  std::optional<bool> descending;
  SourceRange origin;
};
struct FabricWarehouseKey {
  ConstraintKind kind;
  std::string name;
  std::vector<std::string> columns, referencedTable, referencedColumns;
};
struct FabricWarehouseTableCatalog {
  BasicFabricWarehouseTable<std::string> layout;
  std::optional<std::string> identity;
  std::vector<FabricWarehouseKey> advisoryKeys;
  bool keysComplete = false;
};
struct SynapseCompatibility {
  std::uint16_t level = 0; // AUTO is stored as zero in the server catalog.
  SourceRange origin;
};
struct PinotTableProperty {
  std::string key, value;
  SourceRange origin, valueOrigin;
};
struct PinotTableSyntax {
  std::optional<PinotTableType> type;
  bool externalOptions = false;
  std::vector<PinotTableProperty> properties;
};
template <class Name> struct BasicDrillTable {
  std::vector<Name> partitions;
  std::vector<SourceRange> partitionOrigins;
};
template <class Qualified> struct BasicYdbDeclaration {
  std::string name;
  BasicTypeSpec<Qualified> type;
  bool optional = false;
  SourceRange origin, nameOrigin;
};
enum class YdbStorage { Row, Column };
enum class YdbTtlUnit { Seconds, Milliseconds, Microseconds, Nanoseconds };
struct YdbTableSetting {
  std::string name, value;
  std::optional<std::uint64_t> integer;
  std::optional<bool> enabled;
  bool reset = false;
  ExprId expression = 0;
  SourceRange origin;
};
template <class Qualified> struct BasicYdbTtlTier {
  std::string duration;
  std::optional<std::uint64_t> microseconds;
  Qualified externalSource;
  SourceRange origin;
};
template <class Name, class Qualified> struct BasicYdbTtl {
  Name column;
  std::vector<BasicYdbTtlTier<Qualified>> tiers;
  std::optional<YdbTtlUnit> unit;
  SourceRange origin, columnOrigin;
};
template <class Name, class Qualified> struct BasicYdbTable {
  std::optional<YdbStorage> storage;
  std::vector<Name> partitions;
  std::vector<SourceRange> partitionOrigins;
  std::vector<YdbTableSetting> settings;
  std::optional<SourceRange> settingsOrigin;
  std::optional<BasicYdbTtl<Name, Qualified>> ttl;
  bool resetTtl = false;
};
template <class Name> struct BasicCrateColumnPath {
  Name column;
  std::vector<std::string> fields;
  SourceRange origin;
};
template <class Name> struct BasicCrateFullText {
  Name name;
  std::vector<BasicCrateColumnPath<Name>> columns;
  std::optional<std::string> analyzer;
  SourceRange nameOrigin, origin;
};
struct CrateTableSetting {
  std::string name;
  ExprId expression = 0;
  bool reset = false;
  SourceRange origin;
};
template <class Name> struct BasicCrateTable {
  std::vector<BasicCrateColumnPath<Name>> partitions;
  std::optional<BasicCrateColumnPath<Name>> routing;
  std::optional<std::uint64_t> shards;
  std::optional<SourceRange> clusterOrigin, settingsOrigin;
  std::vector<BasicCrateFullText<Name>> fullTextIndexes;
  std::vector<CrateTableSetting> settings;
};
enum class MonetDbTableKind { Regular, Merge, Replica };
enum class MonetDbIndexKind { Declared, Imprints, Ordered };
enum class MonetDbAccessMode { ReadWrite, ReadOnly, InsertOnly };
struct MonetDbIndexSyntax {
  MonetDbIndexKind kind = MonetDbIndexKind::Declared;
  // A written UNIQUE marker does not create a SQL uniqueness constraint.
  bool uniqueSpelling = false;
  SourceRange origin, tableOrigin;
};
struct MonetDbTableAccess {
  MonetDbAccessMode mode;
  SourceRange origin;
};
enum class MonetDbPartitionStrategy { None, Range, Values };
enum class MonetDbPartitionBound { None, Range, Values, NullOnly };
enum class MonetDbTableAction { Add, Set, Drop };
struct MonetDbTableLayout {
  MonetDbTableKind kind = MonetDbTableKind::Regular;
  MonetDbPartitionStrategy strategy = MonetDbPartitionStrategy::None;
  ExprId key = 0;
  bool namedColumn = false;
  SourceRange origin;
};
template <class Qualified> struct BasicMonetDbTableLink {
  MonetDbTableAction action = MonetDbTableAction::Add;
  Qualified relation;
  MonetDbPartitionBound bound = MonetDbPartitionBound::None;
  ExprId lower = 0, upper = 0;
  std::vector<ExprId> values;
  bool withNullValues = false, cascade = false, restrict = false;
  SourceRange origin, relationOrigin;
};
enum class HologresPropertyKind {
  Other, Orientation, Distribution, Clustering, EventTime, Bitmap, Dictionary, TableGroup, Ttl, StorageMode
};
enum class HologresColumnMode { Default, Ascending, Descending, On, Off, Auto };
enum class HologresOrientation { Row, Column, Hybrid };
struct HologresPropertyColumn {
  std::string name;
  HologresColumnMode mode = HologresColumnMode::Default;
};
struct HologresProperty {
  HologresPropertyKind kind = HologresPropertyKind::Other;
  std::string name, value;
  SourceRange origin, valueOrigin;
  std::vector<HologresPropertyColumn> columns;
  std::optional<HologresOrientation> orientation;
  std::optional<std::uint64_t> ttlSeconds;
};
enum class PolarDbXDatabaseMode { Auto, Drds };
struct PolarDbXDatabaseOptions {
  std::optional<PolarDbXDatabaseMode> mode;
  std::optional<bool> defaultSingle;
  std::optional<std::string> locality;
  SourceRange modeOrigin, defaultSingleOrigin, localityOrigin;
};
enum class PolarDbXIndexKind { Local, Global, Clustered };
template <class Name> struct BasicPolarDbXIndex {
  PolarDbXIndexKind kind = PolarDbXIndexKind::Local;
  std::vector<Name> coveringColumns;
  std::vector<SourceRange> coveringOrigins;
  std::optional<BasicTablePartition<Name>> partition;
  std::optional<BasicDrdsLayout<Name>> drds;
  SourceRange origin;
};
enum class GBase8sTableKind { Raw, Standard };
enum class GBase8sDatabaseLogging { Unbuffered, Buffered, Ansi };
enum class GBase8sLockMode { Row, Page };
template <class Name> struct BasicGBase8sFragmentEntry {
  std::optional<Name> name;
  Name dbspace;
  ExprId predicate = 0;
  bool remainder = false;
  SourceRange origin;
};
template <class Name> struct BasicGBase8sFragmentation {
  bool roundRobin = false;
  std::vector<BasicGBase8sFragmentEntry<Name>> entries;
  SourceRange origin;
};
template <class Name> struct BasicGBase8sLayout {
  std::optional<GBase8sTableKind> tableKind;
  std::optional<GBase8sDatabaseLogging> logging;
  std::optional<bool> nlsCaseInsensitive;
  std::optional<Name> dbspace;
  std::optional<GBase8sLockMode> lockMode;
  std::optional<BasicGBase8sFragmentation<Name>> fragmentation;
};
template <class Name> struct BasicIoTDbMeasurement {
  Name name;
  std::optional<Name> alias;
  std::string type;
  std::optional<std::string> encoding, compressor;
  std::vector<std::pair<std::string, std::string>> tags, attributes;
  SourceRange origin;
};
template <class Name> struct BasicIoTDbTreeDdl {
  bool aligned = false;
  std::vector<BasicIoTDbMeasurement<Name>> measurements;
};
enum class XuguPartitionBoundary { Values, Maximum, OtherValues };
struct XuguPartitionInterval {
  std::uint64_t amount;
  IntervalUnit unit;
};
template <class Name> struct BasicXuguPartitionEntry {
  std::optional<Name> name;
  XuguPartitionBoundary boundary = XuguPartitionBoundary::Values;
  std::vector<ExprId> values;
  SourceRange origin;
};
template <class Name> struct BasicXuguPartitionLevel {
  PartitionMethod method = PartitionMethod::Hash;
  std::vector<Name> keys;
  std::vector<SourceRange> keyOrigins;
  std::vector<BasicXuguPartitionEntry<Name>> entries;
  std::optional<std::uint64_t> count;
  std::optional<XuguPartitionInterval> interval;
  SourceRange origin;
};
template <class Name> struct BasicXuguPartitionLayout {
  BasicXuguPartitionLevel<Name> primary;
  std::optional<BasicXuguPartitionLevel<Name>> secondary;
};
enum class GBase8cOrientation { Row, Column };
struct GBase8cStorage {
  std::optional<GBase8cOrientation> orientation;
  std::optional<bool> compressed;
  std::optional<std::uint64_t> fillFactor;
  SourceRange origin;
};
template <class Name> struct BasicGoldenShard {
  Name group;
  bool maximum = false;
  std::vector<ExprId> bound;
  SourceRange origin;
};
template <class Name> struct BasicGoldenDistribution {
  bool range = false;
  std::vector<Name> keys;
  std::vector<SourceRange> keyOrigins;
  std::vector<BasicGoldenShard<Name>> shards;
  SourceRange origin;
};
struct ManticoreTableOption {
  std::string name, value;
  SourceRange origin;
};
template <class Name> struct BasicManticoreQueryOption {
  Name name;
  ExprId value = 0;
  std::vector<std::pair<Name, std::uint64_t>> weights;
  SourceRange origin;
};
struct TranswarpTableProperty {
  std::string name, value;
  SourceRange origin;
};
template <class Name> struct BasicTranswarpSort {
  Name column;
  bool descending = false;
  SourceRange origin;
};
template <class Name> struct BasicTranswarpSecondaryIndex {
  Name column;
  bool add = true;
  SourceRange origin;
};
template <class Name, class Qualified> struct BasicTranswarpLayout {
  std::optional<std::string> format, location;
  bool external = false;
  std::optional<std::uint64_t> bucketCount;
  std::vector<Name> bucketColumns;
  std::vector<SourceRange> bucketColumnOrigins;
  std::vector<BasicTranswarpSort<Name>> order;
  std::vector<BasicColumnSpec<Name, Qualified>> partitionColumns;
  std::vector<TranswarpTableProperty> properties;
  std::vector<std::string> rowKey;
  SourceRange origin;
};
enum class SunDbPlacement { Cloned, Hash, Range, List, Rebalance };
enum class SunDbBoundary { Values, Maximum, Default };
template <class Name> struct BasicSunDbShard {
  Name name;
  std::optional<Name> group;
  SunDbBoundary boundary = SunDbBoundary::Values;
  std::vector<ExprId> values;
  SourceRange origin;
};
template <class Name> struct BasicSunDbLayout {
  SunDbPlacement placement = SunDbPlacement::Cloned;
  std::vector<Name> keys, groups;
  std::vector<SourceRange> keyOrigins, groupOrigins;
  std::optional<std::uint64_t> count;
  bool clusterWide = false;
  std::vector<BasicSunDbShard<Name>> shards;
  SourceRange origin;
};

enum class TableStorageOrientation { Row, Column };
struct VastbaseStorageParameter {
  std::string name;
  TokenKind kind;
  std::string value;
  SourceRange origin;
};
template<class Name> struct BasicVastbaseLayout {
  std::optional<TableStorageOrientation> orientation;
  std::optional<bool> compressed;
  std::vector<VastbaseStorageParameter> parameters;
  std::vector<Name> clusterKey;
  std::vector<SourceRange> clusterKeyOrigins;
  SourceRange clusterOrigin;
};
struct FlinkTableOption {
  std::string key, value;
  SourceRange origin;
};
template<class Name> struct BasicFlinkLayout {
  struct Watermark {
    Name column;
    ExprId expression;
    SourceRange columnOrigin;
  };
  std::optional<Watermark> watermark;
  std::vector<Name> partitionColumns;
  std::vector<SourceRange> partitionOrigins;
  std::vector<FlinkTableOption> options;
};
struct CqlOptionEntry {
  std::string name;
  Token value;
  SourceRange origin;
};
enum class CqlReplicationStrategy { Default, Simple, NetworkTopology, Local, Custom };
struct CqlReplicationPolicy {
  CqlReplicationStrategy strategy = CqlReplicationStrategy::Default;
  std::optional<std::string> className;
  std::vector<CqlOptionEntry> options;
  SourceRange origin;
};
struct CqlTabletPolicy {
  std::optional<bool> enabled;
  std::optional<std::int64_t> initial;
  SourceRange origin;
};
struct CqlKeyspaceSpec {
  std::optional<CqlReplicationPolicy> replication;
  std::optional<CqlTabletPolicy> tablets;
  std::optional<bool> durableWrites;
  SourceRange origin;
};
enum class CqlIndexSelector { Column, Keys, Values, Entries, Full };
enum class CqlIndexImplementation { Default, LocalTable, StorageAttached, Custom };
template<class Name> struct BasicCqlIndex {
  struct Target { Name column; CqlIndexSelector selector; SourceRange origin; };
  std::vector<Name> localPartition;
  std::vector<Target> targets;
  std::vector<CqlOptionEntry> options;
  std::optional<std::string> className;
  CqlIndexImplementation implementation = CqlIndexImplementation::Default;
  bool custom = false, optionsSpecified = false;
  SourceRange origin;
};
template<class Name> struct BasicCqlLayout {
  struct OrderColumn {
    Name name;
    bool descending;
    SourceRange origin;
  };
  std::vector<OrderColumn> clusteringOrder;
  std::optional<std::uint64_t> defaultTtl;
  SourceRange origin;
};
struct CqlReadOptions {
  ExprId perPartitionLimit = 0;
  bool allowFiltering = false, bypassCache = false;
};
struct CqlWriteOptions {
  ExprId ttl = 0, timestamp = 0;
  bool ifNotExists = false;
};
enum class VoltExportEvent { Insert, Delete, UpdateOld, UpdateNew };
template <class Name> struct BasicVoltRoute {
  Name target;
  bool migrate = false, topic = false;
  std::vector<VoltExportEvent> events;
  std::vector<Name> key, value;
  SourceRange origin;
};
template <class Name> struct BasicVoltTtl {
  Name column;
  std::uint64_t value = 0;
  IntervalUnit unit = IntervalUnit::Second;
  std::optional<std::uint64_t> batchSize, maxFrequency;
  SourceRange origin;
};
template <class Name> struct BasicVoltTable {
  std::optional<Name> partition;
  std::optional<SourceRange> partitionOrigin;
  std::optional<BasicVoltRoute<Name>> route;
  std::optional<BasicVoltTtl<Name>> ttl;
  bool stream = false, dropTtl = false;
  SourceRange origin;
};
struct VoltDbCatalog {
  struct Key {
    std::vector<std::string> columns;
    bool assumed = false;
  };
  std::vector<Key> keys;
  std::optional<std::string> partition;
  std::optional<bool> ttlPresent;
  bool stream = false;
};

enum class NetezzaBackup { On, Off, DataOff };
enum class NetezzaStorage { Block, Object };
enum class TimesTenDistribution { Hash, Reference, Duplicate };
struct TimesTenAgingPeriod {
  std::uint64_t amount = 0;
  IntervalUnit unit = IntervalUnit::None;
  SourceRange origin;
};
template<class Name> struct BasicTimesTenAging {
  std::optional<Name> column;
  std::optional<TimesTenAgingPeriod> lifetime, cycle;
  bool enabled = true;
};
template<class Name> struct BasicTimesTenTable {
  std::vector<Name> hashColumns, distributionColumns;
  std::optional<std::uint64_t> hashPages;
  std::optional<TimesTenDistribution> distribution;
  std::optional<Name> foreignKey;
  std::optional<BasicTimesTenAging<Name>> aging;
  SourceRange origin;
};
struct NetezzaTableOptions {
  std::optional<NetezzaBackup> backup;
  std::optional<NetezzaStorage> storage;
  std::optional<std::uint64_t> retentionDays;
  bool organizeNone = false, rowSecurity = false;
  SourceRange origin;
};

enum class AlloyDbDistance { L2, DotProduct, Cosine };
enum class AlloyDbScannMode { Auto, Manual };
enum class AlloyDbQuantizer { Flat, Sq8, Ah };
enum class AlloyDbScannOptimization { Balanced, Search };
struct AlloyDbScannIndex {
  std::optional<AlloyDbDistance> distance;
  std::optional<AlloyDbScannMode> mode;
  std::optional<AlloyDbQuantizer> quantizer;
  std::optional<AlloyDbScannOptimization> optimization;
  std::optional<std::uint64_t> dimensions, leaves, levels;
  std::optional<bool> pca, autoMaintenance;
  SourceRange origin;
};

enum class KsqlSourceKind { Stream, Table };
struct KsqlSourceCatalog {
  KsqlSourceKind kind = KsqlSourceKind::Stream;
  bool readOnly = false, derived = false;
};
struct KsqlProperty {
  std::string name;
  TokenKind valueKind;
  std::string value;
  SourceRange origin, valueOrigin;
};
struct KsqlSource : KsqlSourceCatalog {
  bool deleteTopic = false;
  std::vector<KsqlProperty> properties;
  SourceRange origin;
};

enum class SqlAnywhereTemporaryScope { Global, Local, DeclaredLocal, HashLocal };
enum class SqlAnywhereCommitRows { Delete, Preserve, NonTransactional };
struct SqlAnywhereTemporaryTable {
  SqlAnywhereTemporaryScope scope;
  std::optional<SqlAnywhereCommitRows> writtenCommit;
  bool shared = false;
  SourceRange origin;
  bool local() const { return scope != SqlAnywhereTemporaryScope::Global; }
  SqlAnywhereCommitRows commitRows() const {
    return writtenCommit.value_or(scope == SqlAnywhereTemporaryScope::HashLocal
        ? SqlAnywhereCommitRows::Preserve : SqlAnywhereCommitRows::Delete);
  }
};
enum class SapIqIndexKind { Compare, Date, DateTime, HighGroup, HighNonGroup, LowFast, Text, Time, Word };
std::string_view sapIqIndexKindName(SapIqIndexKind);
struct SapIqIndex {
  SapIqIndexKind kind = SapIqIndexKind::HighGroup;
  bool explicitKind = false;
  std::optional<std::uint64_t> notifyRows;
  std::optional<std::string> delimiters;
  std::optional<std::uint16_t> wordLimit;
  SourceRange origin;
};

enum class CouchbaseNamespaceObject : std::uint8_t { Scope, Collection };
enum class CouchbaseExistencePlacement : std::uint8_t { None, Prefix, Suffix };
template<class Name>
struct BasicCouchbaseNamespace {
  CouchbaseNamespaceObject object;
  CouchbaseExistencePlacement guard = CouchbaseExistencePlacement::None;
  std::optional<Name> nameSpace;
  ExprId options = 0;
  SourceRange nameOrigin, origin;
};
enum class CouchbaseIndexAction : std::uint8_t { Create, Build, Drop };
template<class Name>
struct BasicCouchbaseIndexRequest {
  std::variant<Name, ExprId> value;
  SourceRange origin;
};
template<class Name>
struct BasicCouchbaseIndex {
  CouchbaseIndexAction action;
  CouchbaseIndexEngine engine = CouchbaseIndexEngine::ImplicitGsi;
  CouchbaseExistencePlacement guard = CouchbaseExistencePlacement::None;
  bool primary = false, legacyDropTarget = false;
  std::optional<Name> nameSpace;
  ExprId options = 0;
  std::vector<ExprId> hashPartitionKeys;
  std::vector<BasicCouchbaseIndexRequest<Name>> build;
  std::vector<std::pair<std::size_t, SourceRange>> includeMissing;
  SourceRange origin;
};
enum class SnowflakeDynamicAction { Define, Drop, Suspend, Resume, Refresh, Rename, Set };
enum class SnowflakeDynamicRefresh { Auto, Full, Incremental, Adaptive };
enum class SnowflakeDynamicInitialize { OnCreate, OnSchedule };
struct SnowflakeDynamicLag {
  std::optional<std::uint64_t> seconds; // Empty denotes DOWNSTREAM.
  SourceRange origin;
};
template<class Name> struct BasicSnowflakeDynamicTable {
  SnowflakeDynamicAction action = SnowflakeDynamicAction::Define;
  bool transient = false, copySession = false;
  std::optional<SnowflakeDynamicLag> lag;
  std::optional<Name> warehouse, initializationWarehouse;
  std::optional<SnowflakeDynamicRefresh> refresh;
  std::optional<SnowflakeDynamicInitialize> initialize;
  std::optional<bool> schedulerEnabled;
  std::optional<std::uint64_t> retentionDays, extensionDays;
  std::vector<std::optional<std::string>> columnComments;
  SourceRange origin;
};
struct SnowflakeDynamicTableCatalog {
  std::optional<SnowflakeDynamicLag> lag;
  std::optional<std::string> warehouse;
  bool schedulerEnabled = true, suspended = false, transient = false;
};

struct EdbTableRowIds {
  bool enabled;
  std::optional<SourceRange> origin; // Omitted for a session default in the model.
};

enum class HsqlDbTemporalOperation { Define, AddPeriod, DropPeriod, EnableVersioning, DisableVersioning };
template <class Name> struct BasicHsqlDbPeriod {
  Name start, end;
  SourceRange startOrigin, endOrigin, origin;
};
template <class Name> struct BasicHsqlDbTemporal {
  HsqlDbTemporalOperation operation = HsqlDbTemporalOperation::Define;
  std::optional<BasicHsqlDbPeriod<Name>> period;
  bool versioned = false;
  DropBehavior dropBehavior = DropBehavior::Default;
  SourceRange origin, versioningOrigin;
};
struct HsqlDbTemporalCatalog {
  bool periodKnown = false;
  std::optional<BasicHsqlDbPeriod<std::string>> period;
  std::optional<bool> versioned;
};

enum class VerticaProjectionAction { Create, Drop, Rename, Enable, Disable, SetRange, RemoveRange };
enum class VerticaProjectionKind { Standard, LiveAggregate, TopK };
enum class VerticaSegmentation { Default, Hash, Unsegmented };
template<class Name> struct BasicVerticaProjection {
  struct Column {
    Name name;
    std::optional<std::string> encoding;
    std::optional<std::uint64_t> accessRank;
    std::size_t storageGroup = 0;
    SourceRange origin;
  };
  VerticaProjectionAction action = VerticaProjectionAction::Create;
  VerticaProjectionKind kind = VerticaProjectionKind::Standard;
  VerticaSegmentation segmentation = VerticaSegmentation::Default;
  std::vector<Column> columns;
  std::optional<Name> rename;
  std::optional<std::uint64_t> offset, ksafe;
  bool ksafeWritten = false;
  ExprId lower = 0, upper = 0;
  SourceRange origin;
};

struct MySqlTableStorageOption {
  std::string name;
  TokenKind kind;
  std::string value;
};
enum class CockroachIndexPrefix { Ordinary, Inverted, Vector };
enum class CockroachStoredColumns { None, Storing, Covering, Include };
enum class CockroachVisibility { Default, Visible, NotVisible, Invisible, Fraction };
struct CockroachIndexSyntax {
  CockroachIndexPrefix prefix = CockroachIndexPrefix::Ordinary;
  CockroachStoredColumns stored = CockroachStoredColumns::None;
  CockroachVisibility visibility = CockroachVisibility::Default;
  std::string fraction;
  bool hashSharded = false;
  bool legacyBucketCount = false;
  std::optional<std::uint32_t> bucketCount;
  // Canonical SQL identifiers, never raw SQL. Keep offsets for each prefix mismatch.
  std::vector<std::string> shardColumns;
  std::vector<SourceRange> shardOrigins;
  // One owner slot per DROP name, or one for ALTER. An empty owner
  // denotes a standalone index reference instead of table@index.
  struct Target {
    std::vector<std::string> owner;
    SourceRange origin{};
  };
  std::vector<Target> targets;
  std::optional<std::string> renameTo;
  SourceRange renameOrigin{};
  SourceRange origin{}, hashOrigin{}, bucketOrigin{}, visibilityOrigin{};
};

enum class PgViewOptionKey { Barrier, Invoker, Check };
constexpr std::string_view pgViewOptionName(PgViewOptionKey key) {
  switch (key) {
  case PgViewOptionKey::Barrier: return "security_barrier";
  case PgViewOptionKey::Invoker: return "security_invoker";
  case PgViewOptionKey::Check: return "check_option";
  }
  return {};
}
enum class PgViewCheck { Local, Cascaded };
struct PgViewOptions {
  SourceRange origin{};
  std::optional<bool> securityBarrier, securityInvoker;
  std::vector<PgViewOptionKey> reset;
  std::optional<PgViewCheck> check;
};

template <class Name, class Qualified> struct BasicDdl {
  std::shared_ptr<const BasicHsqlDbTemporal<Name>> hsqlDbTemporal;
  std::shared_ptr<const BasicVerticaProjection<Name>> verticaProjection;
  std::optional<EdbTableRowIds> edbTableRowIds;
  std::shared_ptr<const BasicSnowflakeDynamicTable<Name>> snowflakeDynamicTable;
  std::shared_ptr<const BasicSnowflakeClone<Qualified>> snowflakeClone;
  std::shared_ptr<const Db2iObjectOptions> db2iObject = {};
  std::shared_ptr<const Db2zTableOptions> db2zTable = {};
  std::optional<BasicDb2BusinessPeriod<Name>> db2BusinessPeriod;
  std::optional<BasicCouchbaseNamespace<Name>> couchbaseNamespace;
  std::optional<BasicCouchbaseIndex<Name>> couchbaseIndex;
  std::optional<BasicCqlLayout<Name>> cqlLayout;
  std::optional<CqlKeyspaceSpec> cqlKeyspace;
  std::optional<BasicCqlIndex<Name>> cqlIndex;
  std::optional<BasicFlinkLayout<Name>> flinkLayout;
  std::optional<BasicVastbaseLayout<Name>> vastbaseLayout;
  std::optional<BasicSunDbLayout<Name>> sunDbLayout;
  std::optional<BasicTranswarpLayout<Name, Qualified>> transwarpLayout;
  std::optional<BasicTranswarpSecondaryIndex<Name>> transwarpSecondaryIndex;
  std::optional<BasicGoldenDistribution<Name>> goldenDistribution;
  std::vector<ManticoreTableOption> manticoreTableOptions;
  bool globalIndex = false;
  std::optional<BasicXuguPartitionLayout<Name>> xuguPartitions;
  std::optional<GBase8cStorage> gbase8cStorage;
  std::optional<BasicIoTDbTreeDdl<Name>> iotDbTree;
  std::optional<BasicGBase8sLayout<Name>> gbase8sLayout;
  std::optional<BasicShardLayout<Name>> sharding;
  std::optional<BasicDrdsLayout<Name>> drdsLayout;
  std::optional<SourceRange> polarDbXPartitionPrefix;
  std::shared_ptr<const BasicSingleStoreLayout<Name>> singleStoreLayout = {};
  std::shared_ptr<const std::vector<HologresProperty>> hologresProperties = {};
  std::optional<BasicYdbTable<Name, Qualified>> ydbTable;
  std::optional<BasicDrillTable<Name>> drillTable;
  std::shared_ptr<const PinotTableSyntax> pinotTable;
  std::optional<BasicSynapseTable<Name>> synapseTable;
  std::shared_ptr<const BasicFabricWarehouseTable<Name>> fabricWarehouseTable;
  std::optional<BasicFireboltTable<Name>> fireboltTable;
  std::optional<BasicCrateTable<Name>> crateTable;
  std::optional<MonetDbTableLayout> monetDbTable;
  std::optional<MonetDbIndexSyntax> monetDbIndex;
  std::optional<MonetDbTableAccess> monetDbTableAccess;
  std::optional<BasicMonetDbTableLink<Qualified>> monetDbLink;
  std::shared_ptr<const PolarDbXDatabaseOptions> polarDbXDatabase = {};
  std::shared_ptr<const BasicPolarDbXIndex<Name>> polarDbXIndex = {};
  std::optional<BasicYashanTable<Name>> yashanTable;
  std::optional<KwDbTimeSeriesDatabase> kwDbTimeSeriesDatabase;
  std::optional<BasicKwDbTimeSeriesTable<Name, Qualified>> kwDbTimeSeriesTable;
  std::optional<HsqlTableStorage> hsqlTableStorage;
  std::optional<DerbyTemporaryTable> derbyTemporaryTable;
  std::optional<BasicIgniteTable<Name>> igniteTable;
  std::shared_ptr<const BasicIgniteZone<Name>> igniteZone = {};
  std::optional<IgniteSecondaryIndex> igniteIndex;
  bool tdengineSuperTable = false;
  std::vector<BasicColumnSpec<Name, Qualified>> tdengineTags;
  std::optional<BasicTdengineSubtable<Name>> tdengineSubtable;
  std::optional<IoTDbTtl> iotDbTtl;
  std::optional<BasicMppTableLayout<Name>> mppLayout;
  std::optional<BasicMppTableStorage<Name, Qualified>> mppStorage;
  std::optional<BasicRisingWaveWatermark<Name>> risingWaveWatermark;
  std::optional<RisingWaveEmit> risingWaveEmit;
  bool risingWaveAppendOnly = false;
  std::optional<BasicMaterializeView<Name>> materializeView;
  std::optional<BasicQuestDbTable<Name>> questDbTable;
  std::vector<Name> cnosDbTags;
  std::vector<CnosDbDatabaseOption> cnosDbDatabaseOptions;
  std::optional<bool> teradataMultiset;
  std::optional<TeradataCtas> teradataCtas;
  std::optional<SourceRange> informixNoLog;
  std::optional<HanaTableStorage> hanaStorage;
  std::optional<PhoenixTableLayout> phoenixLayout;
  ObjectKind object = ObjectKind::Table;
  Qualified name, indexedTable, likeTable, indexMethod;
  std::vector<Qualified> names;
  std::vector<std::pair<Qualified, Qualified>> renames;
  std::vector<Name> columns, includeColumns;
  std::vector<BasicColumnSpec<Name, Qualified>> definitions;
  std::vector<BasicConstraint<Name, Qualified>> constraints;
  std::vector<BasicAlterAction<Name, Qualified>> actions;
  PgAlterTableScope postgresAlterScope = PgAlterTableScope::Implicit;
  std::vector<MySqlAlterDirective> mysqlAlterDirectives;
  std::vector<StandaloneIndexElement<Qualified>> keys;
  std::vector<typename ConflictTarget<Qualified>::Option> postgresIndexStorage;
  std::shared_ptr<const CockroachIndexSyntax> cockroachIndex;
  std::optional<bool> postgresIndexNullsDistinct;
  std::shared_ptr<const BasicOracleIndex<Name>> oracleIndex = {};
  std::shared_ptr<const BasicOracleDomainIndex<Name, Qualified>> oracleDomainIndex = {};
  bool postgresIndexConcurrently = false, postgresIndexOnly = false, postgresIndexDescendants = false;
  std::optional<BasicMySqlSpecialIndex<Name>> mysqlSpecialIndex;
  std::optional<MySqlIndexVisibility> mysqlIndexVisibility;
  TableIndexMethod mysqlIndexMethod = TableIndexMethod::Default;
  std::optional<std::string> mysqlIndexComment;
  std::vector<BasicTableIndex<Name>> tableIndexes;
  std::vector<BasicSqlServerLocalIndex<Name>> sqlServerLocalIndexes;
  std::optional<SqlServerMemoryOptimization> sqlServerMemoryOptimization = {};
  std::vector<BasicTruncateTarget<Qualified>> truncateTargets;
  ExprId predicate = 0, commentValue = 0;
  std::optional<Name> commentColumn;
  // One signature slot per DROP target, or one for a routine COMMENT target.
  // A missing signature differs from an explicit empty argument list.
  std::vector<std::optional<BasicRoutineIdentity<Name, Qualified>>> routineIdentities;
  bool ifExists = false, ifNotExists = false, orReplace = false,
       temporary = false, globalTemporary = false, unlogged = false,
       unique = false, withNoData = false;
  bool purge = false, truncateOnly = false, truncateDescendants = false;
  std::optional<bool> restartIdentity, reuseStorage;
  DropBehavior dropBehavior = DropBehavior::Default;
  std::string engine, characterSet, collation, tablespace, onCommit, viewCheck;
  std::shared_ptr<const BasicPgRoleReference<Name>> postgresViewOwner;
  std::optional<Name> postgresViewSchema;
  // The view header supplies an implicit recursive CTE. The source query
  // retains its own WITH clause and only written tokens have source ranges.
  std::optional<SourceRange> postgresRecursiveView;
  std::shared_ptr<const PgViewOptions> postgresViewOptions;
  std::string postgresAccessMethod;
  std::optional<MySqlViewOptions> mysqlViewOptions;
  std::shared_ptr<const BasicOracleView<Name>> oracleView;
  std::shared_ptr<const TimescaleContinuousAggregate> timescaleContinuousAggregate;
  std::shared_ptr<const BasicPgNamespace<Name>> postgresNamespace;
  std::shared_ptr<const BasicPgTablespaceMove<Name>> postgresTablespaceMove;
  std::shared_ptr<const std::vector<PostgresEnumLabel>> postgresEnumLabels;
  std::shared_ptr<const BasicPgTypeAlter<Name, Qualified>> postgresTypeAlter;
  std::shared_ptr<const BasicPgForeignTable<Name, Qualified>> postgresForeignTable;
  std::shared_ptr<const BasicPgInheritance<Qualified>> postgresInheritance;
  std::vector<SqlServerViewAttribute> sqlServerViewAttributes;
  bool sqlServerCreateOrAlter = false;
  std::optional<MySqlLoadableFunction> mysqlLoadableFunction;
  std::shared_ptr<const BasicDuckDbMacro<Name, Qualified>> duckDbMacro;
  std::vector<MySqlTableStorageOption> mysqlStorageOptions;
  std::optional<std::string> tableComment;
  SourceRange tableCommentOrigin;
  std::shared_ptr<const MySqlNdbTableOptions> mysqlNdbTable;
  std::shared_ptr<const BasicMySqlNdbTableStorage<Name>> mysqlNdbStorage;
  std::shared_ptr<const BasicMySqlInnoDbTablespace<Name>> mySqlTablespace;
  std::optional<std::uint64_t> damengAutoIncrementStart = {};
  std::optional<DamengIndexKind> damengIndexKind;
  std::shared_ptr<const BasicDamengStorage<Name>> damengStorage;
  std::shared_ptr<const BasicTrinoDdl<Name, Qualified>> trino;
  std::shared_ptr<const BasicAthenaTable<Name>> athenaTable;
  std::shared_ptr<const BasicAthenaPartitionChange<Name>> athenaPartitionChange;
  std::optional<SapAseTableLock> sapAseTableLock;
  std::optional<bool> sapIqRlvStore;
  std::optional<SapIqIndex> sapIqIndex;
  std::optional<SourceRange> auroraDsqlAsync;
  std::optional<SourceRange> sqlServerSelectInto;
  std::optional<BasicSapAseSelectInto<Name>> sapAseSelectInto;
  std::shared_ptr<const BasicYellowbrickLayout<Name>> yellowbrickLayout;
  std::optional<BasicOlapLayout<Name>> olap;
  std::shared_ptr<const BasicRedshiftLayout<Name>> redshiftLayout;
  std::optional<BasicSpannerInterleave<Qualified>> spannerInterleave, spannerIndexInterleave;
  std::optional<BasicSpannerTtl<Name>> spannerTtl;
  std::optional<SpannerViewSecurity> spannerViewSecurity;
  std::optional<BasicLakehouseLayout<Name>> lakehouseLayout;
  std::optional<std::uint32_t> tabletCount;
  std::vector<YugabyteSplitPoint> yugabyteSplitPoints;
  SourceRange yugabyteSplitOrigin;
  bool yugabyteIndexNonconcurrently = false;
  bool yugabyteIndexHasRangePrefix() const {
    return !keys.empty() && (keys.front().yugabyteOrder == YugabyteIndexOrder::Ascending ||
                            keys.front().yugabyteOrder == YugabyteIndexOrder::Descending);
  }
  const BasicConstraint<Name, Qualified> *yugabyteTablePrimaryKey() const {
    for (const auto &constraint : constraints)
      if (constraint.kind == ConstraintKind::PrimaryKey) return &constraint;
    for (const auto &column : definitions)
      for (const auto &constraint : column.constraints)
        if (constraint.kind == ConstraintKind::PrimaryKey) return &constraint;
    return nullptr;
  }
  bool yugabyteTableHasRangePrefix() const {
    const auto *primary = yugabyteTablePrimaryKey();
    if (!primary || primary->yugabyteKeyOrder.empty()) return false;
    const auto first = primary->yugabyteKeyOrder.front().order;
    return first == YugabyteIndexOrder::Ascending || first == YugabyteIndexOrder::Descending;
  }
  std::vector<DistributionOption> distribution;
  std::vector<BasicTableGroupMember<Qualified>> oceanBaseTableGroupMembers;
  std::shared_ptr<const BasicTiDbTtl<Name>> tiDbTtl = {};
  IndexScope indexScope = IndexScope::Unspecified;
  std::optional<BasicTablePartition<Name>> partition;
  std::shared_ptr<const BasicOraclePartitionSpec<Name>> oraclePartition = {};
  std::shared_ptr<const BasicOraclePartitionOperation<Name, Qualified>> oraclePartitionOperation = {};
  std::optional<PgRefreshMaterializedViewOptions> postgresRefresh = {};
  std::shared_ptr<const BasicPgPartitionSpec<Name, Qualified>> postgresPartition = {};
  std::shared_ptr<const BasicPgPartitionLink<Qualified>> postgresPartitionLink = {};
  std::optional<BasicPartitionOperation<Name, Qualified>> partitionOperation;
  std::shared_ptr<const BasicVirtualTable<Name>> virtualTable;
  std::shared_ptr<const SqlServerAlterIndex> sqlServerAlterIndex;
  std::shared_ptr<const BasicSqlServerTableSwitch<Qualified>> sqlServerTableSwitch;
  std::optional<BasicSqlServerTablePlacement<Name>> sqlServerTablePlacement;
  SequenceOptions sequenceOptions;
  std::string postgresSequenceType;
  std::shared_ptr<const BasicAuroraDsqlSequence<Qualified>> auroraDsqlSequence;
  std::optional<SourceRange> cubridSerial;
  std::optional<Name> cubridSerialOwner;
  std::optional<SqlAnywhereTemporaryTable> sqlAnywhereTemporaryTable;
  std::optional<KsqlSource> ksqlSource;
  std::optional<AlloyDbScannIndex> alloyDbScann;
  std::optional<NetezzaTableOptions> netezzaTable;
  std::optional<BasicTimesTenTable<Name>> timesTenTable;
  std::optional<BasicVoltTable<Name>> voltDbTable;
  std::shared_ptr<const BasicTypeSpec<Qualified>> mariaDbSequenceType = {};
  std::shared_ptr<const BasicTypeSpec<Qualified>> h2SequenceType = {};
  std::shared_ptr<const StarRocksIndexOptions> starRocksIndex = {};
  std::shared_ptr<const DorisIndexOptions> dorisIndex = {};
};
using DdlSyntax = BasicDdl<NamePart, QualifiedName>;
using ModelDdl = BasicDdl<std::string, std::vector<std::string>>;
enum class TypeUse { Declaration, Cast, Catalog, Signature, Literal };
const std::vector<std::string> &mysqlCastTypeNames();
struct TypeResolution { SqlType type; std::string error; };
std::optional<TypeResolution> resolveIvorySqlType(const BasicTypeSpec<std::vector<std::string>> &,
                                                 IvorySqlMode, TypeUse);
TypeResolution resolveDeclaredType(const BasicTypeSpec<std::vector<std::string>> &, Dialect,
                                   TypeUse = TypeUse::Declaration);
TypeResolution resolveDeclaredType(const BasicTypeSpec<std::vector<std::string>> &, DialectProfile,
                                   TypeUse = TypeUse::Declaration);
std::optional<SqlType> catalogTypeFromText(Dialect,std::string);
std::optional<SqlType> catalogTypeFromText(DialectProfile, std::string);

template<class Qualified,class Column,class OutputProjection> struct BasicOutputInto {
  Qualified table;
  std::string tableVariable;
  std::vector<Column> columns;
  std::vector<OutputProjection> projections;
  SourceRange origin, tableOrigin;
};
enum class DmlRowVersion { Old, New };
template<class Name> struct PostgresReturning {
  struct Alias {
    DmlRowVersion version;
    Name name;
    SourceRange origin;
  };
  std::vector<Alias> aliases;
  SourceRange origin;
};
enum class SqlServerResultSets { Default, None, Undefined, Defined };
struct SqlServerResultColumn {
  std::string name;
  BasicTypeSpec<std::vector<std::string>> type;
  std::optional<std::string> collation;
  std::optional<bool> nullable;
  SourceRange origin;
};
struct SqlServerResultReference {
  enum class Kind { Object, TableType };
  Kind kind = Kind::Object;
  std::vector<std::string> name;
  SourceRange origin;
};
struct SqlServerResultXml {};
struct SqlServerResultDefinition {
  std::variant<std::vector<SqlServerResultColumn>, SqlServerResultReference, SqlServerResultXml> shape;
  SourceRange origin;
};
enum class SqlServerExecutionPrincipal { None, Login, User };
struct SqlServerDynamicExecute {
  std::vector<ExprId> command;
  SqlServerExecutionPrincipal principalKind = SqlServerExecutionPrincipal::None;
  ExprId principal = 0;
  std::optional<std::string> linkedServer;
};
struct SqlServerDynamicParameter {
  std::string name, typeName;
  std::shared_ptr<const SqlType> type;
  bool output = false, readOnly = false, hasDefault = false;
  SourceRange origin;
  std::vector<std::string> typeParts = {};
};
struct SqlServerDynamicBinding {
  std::size_t parameter = 0; // Index into the formal parameter list.
  ExprId value = 0;
  bool output = false;
};
struct SqlServerSpExecuteSql {
  ExprId statement = 0, declarations = 0;
  std::vector<SqlServerDynamicParameter> parameters;
  std::vector<SqlServerDynamicBinding> bindings;
  bool parametersKnown = false;
};
struct SqlServerBatchAnalysis;
struct BabelfishRowversionSetting {
  BabelfishRowversionMode mode;
  bool serverScope = false;
  SourceRange origin;
};
struct SqlServerExecute {
  ExprId returnStatus = 0, moduleVariable = 0;
  std::optional<SqlServerDynamicExecute> dynamic;
  std::optional<SqlServerSpExecuteSql> spExecuteSql;
  std::optional<BabelfishRowversionSetting> babelfishRowversion;
  bool recompile = false;
  SqlServerResultSets resultSets = SqlServerResultSets::Default;
  std::shared_ptr<const std::vector<SqlServerResultDefinition>> resultDefinitions;
  SourceRange resultSetsOrigin;
  std::shared_ptr<const SqlServerBatchAnalysis> embeddedBatch;
};
enum class TiDbRecoveryAction { RecoverTable, RecoverJob, FlashbackTable, FlashbackDatabase };
const char *tiDbRecoveryName(TiDbRecoveryAction);
template<class Names, class Name> struct BasicTiDbRecovery {
  TiDbRecoveryAction action = TiDbRecoveryAction::RecoverTable;
  Names historicalName;
  std::optional<Name> newName;
  std::optional<std::uint64_t> job; // Job ID after BY JOB, or count after a table name.
  SourceRange origin;
};
using TiDbRecoverySyntax = BasicTiDbRecovery<QualifiedName, NamePart>;
using ModelTiDbRecovery = BasicTiDbRecovery<std::vector<std::string>, std::string>;
enum class PinotOptionValue { Boolean, Number, String, Legacy };
struct PinotQueryOption {
  std::string name, value;
  PinotOptionValue kind = PinotOptionValue::String;
  SourceRange origin, valueOrigin;
};
using PinotQueryOptions = std::vector<PinotQueryOption>;
enum class NetezzaGroomMode { Default, RecordsReady, RecordsAll, PagesAll, PagesStart, Versions };
enum class NetezzaReclaimMode { None, Default, Named };
template <class Qualified, class Name> struct BasicNetezzaMaintenance {
  Qualified table;
  std::vector<Name> columns;
  std::optional<NetezzaGroomMode> groom;
  std::optional<NetezzaReclaimMode> reclaim;
  std::string backupSet;
  SourceRange origin;
};

QUESAIL_DECLARE_DIALECT_EXT(SynapseCompatibility, "synapse.compatibility", Dialect::SQLServer);
QUESAIL_DECLARE_DIALECT_EXT(PinotQueryOptions, "pinot.options", Dialect::Pinot);
template <>
struct DialectExtTag<BasicNetezzaMaintenance<QualifiedName, NamePart>> {
  static constexpr std::string_view key = "netezza.ast.maintenance";
  static constexpr std::uint64_t hash = dialectExtHash(key);
  static constexpr Dialect ownerDialect = Dialect::Netezza;
};
template <>
struct DialectExtTag<BasicAthenaUnload<NamePart>> {
  static constexpr std::string_view key = "athena.ast.unload";
  static constexpr std::uint64_t hash = dialectExtHash(key);
  static constexpr Dialect ownerDialect = Dialect::Trino;
};
template <>
struct DialectExtTag<BasicFabricCopy<NamePart>> {
  static constexpr std::string_view key = "fabric.ast.copy";
  static constexpr std::uint64_t hash = dialectExtHash(key);
  static constexpr Dialect ownerDialect = Dialect::SQLServer;
};

enum class KsqlTimeUnit { Millisecond, Second, Minute, Hour, Day };
struct KsqlDuration {
  std::uint64_t value;
  KsqlTimeUnit unit;
  SourceRange origin;
};
struct KsqlJoinWindow {
  KsqlDuration before, after;
  std::optional<KsqlDuration> grace;
  bool asymmetric = false;
  SourceRange origin;
};
struct KsqlPartition {
  std::vector<ExprId> keys;
  SourceRange origin;
};
enum class KsqlWindowKind { Tumbling, Hopping, Session };
struct KsqlWindow {
  KsqlWindowKind kind;
  std::optional<std::string> name;
  KsqlDuration size;
  std::optional<KsqlDuration> advance, retention, grace;
  SourceRange origin;
};
enum class KsqlEmitMode { Pull, Changes, Final };
struct KsqlQuery {
  std::optional<KsqlWindow> window;
  std::optional<KsqlPartition> partition;
  KsqlEmitMode emission = KsqlEmitMode::Pull;
  SourceRange emitOrigin;
};

enum class SqlAnywhereOptionKind { QuotedIdentifier, ReservedKeywords, NonKeywords };
struct SqlAnywhereSetting {
  SqlAnywhereOptionKind kind;
  bool temporary = false, publicScope = false;
  std::optional<std::string> value;
  SourceRange origin;
};
enum class SqlAnywhereCursorMode { ReadOnly, Update, Lock, Values, Timestamp, Columns };
template<class Name> struct BasicSqlAnywhereCursor {
  SqlAnywhereCursorMode mode;
  std::vector<Name> columns;
  SourceRange origin;
};
enum class SqlAnywhereVariableAction { Create, Drop, Assign };
template<class Qualified> struct BasicSqlAnywhereVariable {
  SqlAnywhereVariableAction action;
  Qualified name;
  std::shared_ptr<const BasicTypeSpec<Qualified>> type;
  bool database = false, replace = false, existenceGuard = false;
  SourceRange origin, nameOrigin;
};
enum class CubridIndexDisposition { Use, Force, Ignore, NoTableIndex };
enum class CubridIndexMode { Named, None, AllExcept };
template<class Qualified> struct BasicCubridIndexHint {
  Qualified name;
  CubridIndexDisposition disposition = CubridIndexDisposition::Use;
  RowLimit keyLimit;
  SourceRange origin;
};
template<class Qualified> struct BasicCubridIndexHints {
  CubridIndexMode mode = CubridIndexMode::Named;
  std::vector<BasicCubridIndexHint<Qualified>> indexes;
  SourceRange origin;
};
enum class DruidOverwriteMode { Append, All, Filter };
enum class DruidGranularitySyntax { Identifier, Literal, Floor, TimeFloor };
struct DruidTimeInterval {
  std::int64_t startMillis, endMillis;
};
struct DruidIngestion {
  DruidOverwriteMode overwrite = DruidOverwriteMode::Append;
  DruidGranularitySyntax granularitySyntax = DruidGranularitySyntax::Identifier;
  std::string granularity;
  ExprId overwriteWhere = 0;
  std::optional<std::vector<DruidTimeInterval>> overwriteIntervals;
  std::vector<OrderItem> clusteredBy;
  SourceRange origin, partitionOrigin, overwriteOrigin, clusterOrigin;
};
enum class GoogleSqlSelectAs { Struct, Value };
struct GoogleSqlValueTableSyntax {
  GoogleSqlSelectAs mode;
  SourceRange origin;
};
enum class OlapRefreshKind { Table, Database, Catalog };
constexpr const char *olapRefreshObjectName(OlapRefreshKind kind) {
  switch (kind) {
  case OlapRefreshKind::Table: return "TABLE";
  case OlapRefreshKind::Database: return "DATABASE";
  case OlapRefreshKind::Catalog: return "CATALOG";
  }
  return "";
}
struct OlapPartitionName {
  std::string value;
  SourceRange origin;
};
// Each server-wide object has exactly one corresponding SHOW listing.
// A policy reference is a property value, never a database-qualified name.
struct DorisPolicyReference {
  InspectionKind listing;
  std::string name;
  SourceRange origin;
};
template<class Name> struct BasicDorisIndexPolicy {
  InspectionKind listing = InspectionKind::Indexes;
  Name name{};
  bool guarded = false;
  std::vector<std::pair<std::string, std::string>> properties;
  std::vector<SourceRange> propertyRanges;
  SourceRange origin, kindRange, nameRange, propertiesRange;
  bool validFor(StatementKind kind, SqlExtension extension) const {
    if (!isDorisGrammar(extension) || !dorisIndexPolicyListing(listing)) return false;
    if (kind == StatementKind::DorisDropIndexPolicy) return properties.empty();
    return kind == StatementKind::DorisCreateIndexPolicy && !properties.empty();
  }
};
struct ModelDorisIndexPolicy : BasicDorisIndexPolicy<std::string> {
  // Keep filter order and repetitions. Each step consumes the previous step's output.
  std::vector<DorisPolicyReference> references;
};
struct DorisIndexJob {
  std::uint64_t id = 0;
  SourceRange origin;
};
template<class Name> struct BasicDorisIndexBuild {
  std::vector<Name> table;
  std::optional<Name> index;
  std::vector<OlapPartitionName> partitions;
  std::vector<DorisIndexJob> jobs;
  bool temporary = false;
  SourceRange origin, indexRange, tableRange, selectorRange;
  bool validFor(StatementKind kind, SqlExtension extension) const {
    if (!isDorisGrammar(extension) || table.empty() || table.size() > 3) return false;
    if (kind == StatementKind::DorisCancelBuildIndex) return !index && partitions.empty() && !temporary;
    return kind == StatementKind::DorisBuildIndex && jobs.empty() && (!temporary || !partitions.empty());
  }
};
struct ModelDorisIndexBuild : BasicDorisIndexBuild<std::string> {
  std::vector<std::string> keyColumns; // Optional catalog evidence, not printed as SQL.
};
template<class QName> struct BasicOlapRefresh {
  OlapRefreshKind kind = OlapRefreshKind::Table;
  QName target;
  std::vector<OlapPartitionName> partitions;
  std::optional<bool> invalidCache;
  SourceRange origin, policyRange;
  bool validFor(SqlExtension extension) const {
    if (!isOlapExtension(extension) || target.empty()) return false;
    if (kind == OlapRefreshKind::Table)
      return target.size() <= 3 && !invalidCache && (partitions.empty() || extension == SqlExtension::StarRocks);
    return isDorisGrammar(extension) && partitions.empty() &&
           ((kind == OlapRefreshKind::Catalog && target.size() == 1) ||
            (kind == OlapRefreshKind::Database && target.size() <= 2));
  }
};

enum class OlapNamespaceKind { UseDatabase, UseCatalog, SetCatalog, SwitchCatalog };
struct OlapNamespace {
  OlapNamespaceKind kind = OlapNamespaceKind::UseDatabase;
  std::optional<std::string> catalog;
  bool catalogLiteral = false;
  SourceRange origin, catalogRange;
};

struct Statement {
  StatementKind kind = StatementKind::Select;
  IndirectOptional<DdlSyntax> ddl;
  IndirectOptional<InspectionSyntax> inspection;
  std::shared_ptr<const BasicIoTDbTreeCommand<NamePart>> iotDbCommand;
  std::shared_ptr<const std::vector<BasicManticoreQueryOption<NamePart>>> manticoreOptions;
  IndirectOptional<IoTDbTreeRead> iotDbRead;
  bool iotDbAlignedWrite = false;
  IndirectOptional<TiDbRecoverySyntax> tiDbRecovery = {};
  IndirectOptional<PragmaSyntax> pragma;
  IndirectOptional<SqliteMaintenanceSyntax> sqliteMaintenance;
  IndirectOptional<SqlServerUpdateStatisticsSyntax> sqlServerUpdateStatistics;
  std::shared_ptr<const SqlServerPartitionSyntax> sqlServerPartitionDdl;
  IndirectOptional<SqlServerCreateStatisticsSyntax> sqlServerCreateStatistics;
  std::vector<SqlServerStatisticsTarget> sqlServerDropStatistics;
  IndirectOptional<PostgresStatisticsSyntax> postgresStatistics;
  std::shared_ptr<const VacuumSyntax> vacuum;
  std::shared_ptr<const TableLockSyntax> tableLock;
  std::shared_ptr<const MySqlHandlerSyntax> mysqlHandler;
  std::shared_ptr<const RowPolicySyntax> rowPolicy;
  std::optional<H2ExplainMode> h2Explain = {};
  std::optional<H2ModeSetting> h2SetMode;
  std::optional<SourceRange> h2Replace;
  std::optional<SqlExtension> h2ActiveMode;
  std::shared_ptr<const BasicMySqlNdbDiskCommand<NamePart>> mysqlNdbDisk;
  IndirectOptional<Db2Explain> db2Explain;
  IndirectOptional<MySqlExplain> mysqlExplain = {};
  IndirectOptional<TiDbExplain> tiDbExplain;
  IndirectOptional<BasicOceanBaseExplain<QualifiedName>> oceanBaseExplain;
  IndirectOptional<BasicDamengExplain<NamePart>> damengExplain;
  IndirectOptional<TrinoExplain> trinoExplain;
  std::optional<SourceRange> damengReadOnly;
  IndirectOptional<CockroachExplain> cockroachExplain;
  std::shared_ptr<const TiDbIndexAdvisor> tiDbIndexAdvisor;
  bool h2TableCall = false;
  std::shared_ptr<const PostgresExplain> postgresExplain; // source owns the statement being planned.
  std::shared_ptr<const PgCursorSyntax> postgresCursor;
  std::shared_ptr<const SqlServerCursorSyntax> sqlServerCursor;
  IndirectOptional<CurrentOfSyntax> currentOf;
  std::shared_ptr<const OracleMultiInsert> oracleMultiInsert;
  IndirectOptional<DruidIngestion> druidIngestion;
  std::shared_ptr<const TriggerSyntax> trigger;
  std::shared_ptr<const PackageSyntax> package;
  std::shared_ptr<const CopySyntax> copy;
  std::shared_ptr<const BasicSqlServerBulkInsert<NamePart>> sqlServerBulkInsert;
  IndirectOptional<TransactionSyntax> transaction;
  std::shared_ptr<const std::vector<OracleSessionSetting>> oracleSession;
  std::shared_ptr<const OracleDatabaseLinkReference> oracleCloseLink = {};
  std::shared_ptr<const Db2SchemaSetting> db2Schema;
  std::shared_ptr<const Db2zStorageCommand> db2zStorage = {};
  std::shared_ptr<const Db2iLabelSyntax> db2iLabel = {};
  IndirectOptional<BasicTrinoSession<QualifiedName>> trinoSession;
  IndirectOptional<BasicDamengIdentityInsert<QualifiedName>> damengIdentityInsert;
  std::shared_ptr<const PgSearchPath> postgresSearchPath = {};
  std::shared_ptr<const OlapNamespace> olapNamespace = {};
  std::shared_ptr<const BasicDorisIndexPolicy<NamePart>> dorisIndexPolicy = {};
  std::shared_ptr<const BasicDorisIndexBuild<NamePart>> dorisIndexBuild = {};
  std::shared_ptr<const BasicOlapRefresh<QualifiedName>> olapRefresh = {};
  std::optional<NamePart> useSchema;
  std::shared_ptr<const InformixDatabaseSession> informixDatabaseSession = {};
  std::shared_ptr<const VitessRoutingTarget> vitessTarget;
  std::shared_ptr<const VitessVSchemaSyntax> vitessVSchema;
  std::shared_ptr<const VitessShowSyntax> vitessShow;
  std::shared_ptr<const VitessExplain> vitessExplain;
  std::shared_ptr<const VitessSequenceRead> vitessSequence;
  ExprId vitessRows = 0;
  std::shared_ptr<const PgRuntimeSetting> postgresRuntimeSetting = {};
  std::shared_ptr<const BasicPgNotification<NamePart>> postgresNotification = {};
  std::shared_ptr<const PgRoleSyntax> postgresRole = {};
  std::shared_ptr<const OracleSynonymSyntax> oracleSynonym = {};
  std::shared_ptr<const OracleDatabaseLinkSyntax> oracleDatabaseLink = {};
  std::shared_ptr<const OracleDatabaseLinkReference> oracleRoutineLink = {};
  IndirectOptional<DamengCallSyntax> damengCall = {};
  std::shared_ptr<const PgForeignDataSyntax> postgresForeignData = {};
  std::shared_ptr<const PgEventTriggerSyntax> postgresEventTrigger = {};
  std::shared_ptr<const OracleStorageSyntax> oracleStorage = {};
  std::shared_ptr<const PgWalWait> postgresWalWait = {};
  std::shared_ptr<const PgRepackSyntax> postgresRepack = {};
  std::shared_ptr<const PgReindexSyntax> postgresReindex = {};
  std::shared_ptr<const PgClusterSyntax> postgresCluster = {};
  std::shared_ptr<const PgPublicationSyntax> postgresPublication = {};
  std::shared_ptr<const SpannerStreamSyntax> spannerChangeStream = {};
  std::shared_ptr<const PgSubscriptionSyntax> postgresSubscription = {};
  std::shared_ptr<const BasicPgPrivilegeChange<NamePart, QualifiedName>> postgresPrivilege = {};
  std::shared_ptr<const BasicOraclePrivilegeChange<NamePart, QualifiedName>> oraclePrivilege = {};
  std::shared_ptr<const BasicMySqlPrivilegeChange<NamePart, QualifiedName>> mySqlPrivilege = {};
  std::shared_ptr<const MySqlAccountManagement> mySqlAccount = {};
  std::shared_ptr<const MySqlReplication> mySqlReplication = {};
  std::shared_ptr<const SqlServerPermissionSyntax> sqlServerPermission = {};
  std::shared_ptr<const SqlServerSet> sqlServerSet = {};
  std::shared_ptr<const std::vector<SqlServerScalarDeclaration>> sqlServerScalarDeclarations = {};
  IndirectOptional<BasicDrillCommand<QualifiedName>> drillCommand;
  IndirectOptional<BasicYdbDeclaration<QualifiedName>> ydbDeclaration;
  IndirectOptional<SqlAnywhereSetting> sqlAnywhereSetting;
  IndirectOptional<BasicSqlAnywhereVariable<QualifiedName>> sqlAnywhereVariable;
  std::shared_ptr<const SqlServerScalarAssignment> sqlServerScalarAssignment = {};
  std::shared_ptr<const PgExtensionSyntax> postgresExtension = {};
  std::shared_ptr<const MySqlSignalSpec> mysqlSignal = {}; // Values are in arguments.
  std::shared_ptr<const std::vector<MySqlSetTarget>> mysqlSetTargets = {}; // Values are in arguments. Zero means DEFAULT.
  std::shared_ptr<const MySqlLoadData> mysqlLoadData = {};
  std::shared_ptr<const MySqlFileOutput> mysqlFileOutput = {};
  std::shared_ptr<const MySqlSelectInto> mysqlSelectInto = {};
  std::optional<SourceRange> mariaDbDual;
  std::shared_ptr<const Db2PathSetting> db2SetPath = {};
  IndirectOptional<OracleRoutineAlterSyntax> oracleRoutineAlter;
  IndirectOptional<BasicSqlServerTriggerMode<QualifiedName>> sqlServerTriggerMode = {};
  IndirectOptional<PreparedSyntax> prepared;
  IndirectOptional<RoleControl> role;
  QualifiedName routine;
  IndirectOptional<SqlServerExecute> sqlServerExecute;
  std::vector<ExprId> arguments;
  ExprId mergeOn=0;
  std::vector<MergeClause> mergeClauses;
  std::optional<SourceRange> db2MergeElseIgnore;
  IndirectOptional<BasicOracleErrorLogging<NamePart>> oracleErrorLogging = {};
  IndirectOptional<std::vector<NamePart>> h2MergeKeys;
  IndirectOptional<TableSource> target;
  bool targetInTables = false;
  std::vector<NamePart> columns;
  InsertSource insertSource = InsertSource::None;
  IdentityOverride identityOverride = IdentityOverride::None;
  bool replaceExisting = false; // MySQL REPLACE applies delete/insert semantics.
  IndirectOptional<BasicFirebirdUpsert<NamePart>> firebirdUpsert = {};
  std::optional<SourceRange> mySqlDelayed = {};
  std::optional<SourceRange> cockroachUpsert = {}, cockroachReturningNothing = {};
  IndirectOptional<NativeUpsert> nativeUpsert;
  std::vector<std::vector<ExprId>> rows;
  std::vector<Assignment> assignments;
  QueryId source = 0;
  std::vector<Projection> returning;
  std::vector<ExprId> returningInto;
  bool oracleBulkReturning = false;
  std::vector<ExprId> oracleBulkSelectInto;
  IndirectOptional<PostgresReturning<NamePart>> postgresReturning;
  std::optional<SourceRange> firebirdReturning;
  IndirectOptional<BasicOutputInto<QualifiedName,NamePart,Projection>> outputInto;
  std::vector<QualifiedName> deleteTargets;
  std::vector<std::string> modifiers;
  std::vector<ConflictClause> conflicts;
  std::vector<Relation> relations;
  RelationId from = 0;

  SourceRange range;
  std::optional<CouchbaseProjectionMode> couchbaseProjection;
  std::vector<BasicCouchbaseBinding<NamePart>> couchbaseBindings;
  std::vector<CouchbaseUpdateTerm> couchbaseUpdates;
  IndirectOptional<CouchbaseInsert> couchbaseInsert;
  std::optional<CouchbaseProjectionMode> couchbaseReturning;
  bool distinct = false;
  std::optional<GoogleSqlValueTableSyntax> googleSqlValueTable;
  bool accessDistinctRow = false;
  std::optional<SourceRange> irisDistinctBy;
  std::optional<SourceRange> irisNoLock;
  std::vector<ExprId> distinctOn;
  bool fixedJoinOrder = false;
  std::vector<Projection> projections;
  std::vector<TableSource> tables;
  ExprId where = 0, having = 0, prewhere = 0, qualify = 0, systemTime = 0;
  IndirectOptional<GroupedRowLimit> limitBy;
  ExprId verticaProjectionSegmentation = 0;
  IndirectOptional<CqlReadOptions> cqlRead;
  IndirectOptional<CqlWriteOptions> cqlWrite;
  IndirectOptional<QuestDbLatest> questDbLatest;
  IndirectOptional<QuestDbSample> questDbSample;
  IndirectOptional<TdengineWindow> tdengineWindow;
  std::optional<SourceRange> fabricWarehouseFromFirst;
  IndirectOptional<FabricWarehouseOrderAll> fabricWarehouseOrderAll;
  std::shared_ptr<const FabricWarehouseSnapshot> fabricWarehouseSnapshot;
  bool groupByAll = false;
  std::optional<GroupingSetQuantifier> groupQuantifier;
  std::vector<ExprId> groupBy;
  // Empty vector: ordinary GROUP BY / no explicit grouping. A member empty
  // vector is the explicit grand-total grouping set; duplicates are retained.
  std::vector<std::vector<ExprId>> groupingSets;
  std::vector<OrderItem> orderBy;
  std::shared_ptr<const ClickHouseInterpolation> clickHouseInterpolation;
  std::shared_ptr<const ClickHouseSettings> clickHouseSettings;
  std::shared_ptr<const ClickHouseOutput> clickHouseOutput;
  std::shared_ptr<const SparkPartitioning> sparkPartitioning;
  RowLimit limit;
  std::vector<RowLockSyntax> rowLocks;
  ExprId sqlAnywhereStartAt = 0;
  IndirectOptional<BasicSqlAnywhereCursor<NamePart>> sqlAnywhereCursor;
  IndirectOptional<KsqlQuery> ksqlQuery;
  ExprId cubridOrderFilter = 0;
  IndirectOptional<BasicCubridIndexHints<QualifiedName>> cubridIndexHints;
  IndirectOptional<Db2ReadOptions> db2Read;
  IndirectOptional<BasicDerbyCursorClause<NamePart>> derbyCursor;
  IndirectOptional<SapAseIsolation> sapAseIsolation;
  IndirectOptional<Db2IsolationSetting> db2WriteIsolation;
  IndirectOptional<Db2BusinessPortion> db2BusinessPortion;
  IndirectOptional<Db2IsolationSetting> db2SetIsolation;
  IndirectOptional<Db2LockTimeoutSetting> db2SetLockTimeout;
  IndirectOptional<FirebirdSessionSyntax> firebirdSession;
  IndirectOptional<SqlServerOutput> sqlServerOutput;
  std::vector<SqlServerQueryHint> sqlServerQueryHints;
  IndirectOptional<OracleHierarchy> hierarchy;
  std::shared_ptr<const ExasolSkyline> exasolSkyline;
  std::shared_ptr<const TeradataSample> teradataSample;
  std::vector<CommonTableExpression> ctes;
  ClickHouseScalars clickHouseScalars;
  bool recursiveWith = false;
  TableQuerySyntax tableQuery = TableQuerySyntax::None;
  bool valuesQuery = false;
  bool sqlServerValueConstructor = false;
  std::vector<NamedWindowDefinition> namedWindows;
  IndirectOptional<SetOperation> setOperation;
  // A separate query tail over the first (derived) table's output.
  IndirectOptional<MySqlQueryGroup> mySqlQueryGroup = {};
  bool recovered = false;
  CopyableBox<DialectExtBag> dialectExts;

  template <class T>
  const std::decay_t<T> *ext() const noexcept {
    return dialectExts ? dialectExts->get<T>() : nullptr;
  }
  template <class T>
  const std::decay_t<T> *getExt() const noexcept {
    return ext<T>();
  }
  template <class T>
  std::decay_t<T> &extMut() {
    return dialectExts.ensure().ensure<T>();
  }
  template <class T>
  std::decay_t<T> &ensureExt() {
    return extMut<T>();
  }
  template <class T>
  void setExt(T value) {
    dialectExts.ensure().set<T>(std::move(value));
  }
  template <class T, class... Args>
  std::decay_t<T> &emplaceExt(Args &&...args) {
    return dialectExts.ensure().emplace<T>(std::forward<Args>(args)...);
  }
  template <class T>
  bool hasExt() const noexcept {
    return dialectExts && dialectExts->has<T>();
  }
  template <class T>
  bool eraseExt() noexcept {
    return dialectExts && dialectExts->erase<T>();
  }
};

using SelectStatement =
    Statement; // Source compatibility with the first SELECT-only API.

class ASTContext {
public:
  ASTContext();
  IdentifierId intern(std::string value);
  const std::string &identifier(IdentifierId id) const;
  ExprId add(Expr node);
  const Expr &expression(ExprId id) const;
  QueryId addQuery(SelectStatement query);
  const SelectStatement &query(QueryId id) const;
  std::size_t queryCount() const { return queries_.size(); }
  std::size_t size() const { return expressions_.size() - 1; }

private:
  friend class Parser;
  Expr &mutableExpression(ExprId);
  std::vector<std::string> identifiers_;
  std::unordered_map<std::string, IdentifierId> identifierIds_;
  std::vector<Expr> expressions_;
  std::vector<SelectStatement> queries_;
};

} // namespace quesail::sql::compiler
