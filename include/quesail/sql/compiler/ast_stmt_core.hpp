// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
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
  DorisBuildIndex, DorisCancelBuildIndex, DorisCreateIndexPolicy, DorisDropIndexPolicy,
  DialectAdminDdl, DialectGrant, DialectMaintenance, DialectSession,
  DialectDataTransfer, DialectDml, DialectDynamicExec, DialectExplain, RoutineBlock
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
struct PgRuntimeSettingIvoryCompatibility {
  std::optional<IvorySqlMode> value;
  bool valid = true;
};
struct PgRuntimeSetting {
  struct SystemOptions {
    SourceRange origin;
    std::optional<SourceRange> cluster, reload, force;
  };
  struct RoutineNamePolicy {
    std::optional<LocalNamePolicy> value; // DEFAULT or RESET restores the starting policy.
  };
  using IvoryCompatibility = PgRuntimeSettingIvoryCompatibility;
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
enum class TiDbExplainFormat { Row, Brief, Traditional, Verbose, CostTrace, Dot, Hint, Binary, TiDbJson, PlanTree, TrueCardCost };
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

} // namespace quesail::sql::compiler
