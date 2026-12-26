// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "ast_stmt_core.hpp"

namespace quesail::sql::compiler {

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
  std::vector<BasicTypeSpec<std::vector<std::string>>> parameterTypes;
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
  SourceRange origin, tableOrigin = {};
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
  IntentShare, IntentExclusive, ShareIntentExclusive,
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
template<class Name> struct BasicOracleDatabaseLinkOwner {
  EdbDatabaseLinkOwnerKind kind = EdbDatabaseLinkOwnerKind::Named;
  std::optional<Name> name;
  SourceRange origin;
};
template<class Name, class Qualified> struct BasicOracleDatabaseLink : OracleDatabaseLinkOptions {
  using Identity = BasicOracleDatabaseLinkIdentity<Name, Qualified>;
  std::optional<Identity> connection, authentication;
  using Owner = BasicOracleDatabaseLinkOwner<Name>;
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
  SourceRange nameOrigin = {};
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
enum class ConstraintKind { PrimaryKey, Unique, ForeignKey, Check, Exclude };
enum class PgForeignKeyMatch { Default, Simple, Full };
template<class Name> struct BasicPgConstraintDetails {
  std::optional<SourceRange> withoutOverlaps, period, referencedPeriod, noInherit;
  std::optional<std::string> excludeClause;
  std::vector<Name> includedColumns;
  std::optional<bool> nullsNotDistinct;
  PgForeignKeyMatch match = PgForeignKeyMatch::Default;
  bool temporal() const { return withoutOverlaps || period || referencedPeriod; }
};

} // namespace quesail::sql::compiler
