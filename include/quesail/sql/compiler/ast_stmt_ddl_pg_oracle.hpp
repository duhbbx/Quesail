// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "ast_stmt_ddl_common.hpp"

namespace quesail::sql::compiler {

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
  std::optional<BasicTypeSpec<std::vector<std::string>>> type;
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
  std::vector<SourceRange> columnOrigins = {};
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
  SourceRange targetsRange = {};
  std::optional<std::uint32_t> count;
  std::optional<PartitionMethod> partitionMethod;
  std::vector<PartitionDefinition<Name>> definitions;
  Qualified exchangeTable;
  std::optional<bool> validation;
  SourceRange origin;
  SourceRange exchangeTableOrigin = {};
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
    BasicTypeSpec<std::vector<std::string>> type;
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
    std::optional<BasicTypeSpec<std::vector<std::string>>> sourceType, targetType;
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
  std::optional<BasicTypeSpec<std::vector<std::string>>> parameterType;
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
  SourceRange nameOrigin = {};
  std::vector<SourceRange> columnOrigins = {}, referencedColumnOrigins = {};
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
  std::vector<SourceRange> uniqueColumnOrigins = {};
};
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

} // namespace quesail::sql::compiler
