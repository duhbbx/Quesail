// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "ast_stmt_dml.hpp"

namespace quesail::sql::compiler {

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
  bool isQuoted(std::size_t index) const noexcept {
    return index < nameQuoted.size() && nameQuoted[index];
  }
};
template<class QName> struct BasicDorisFunctionSignature {
  DorisFunctionScope scope = DorisFunctionScope::Default;
  std::vector<BasicTypeSpec<std::vector<std::string>>> arguments;
  QName owner;
  SourceRange origin;
};
enum class OracleIteratorAssociation { IterandIndex, ExplicitIndex, Sequence };
enum class OracleIteratorSource { Scalar, Values, Indices, Pairs };
struct OracleAssociativeIterationIterand {
  std::uint32_t symbol = 0;
  std::string name;
  SourceRange origin;
  std::optional<bool> writable;
  std::shared_ptr<const BasicTypeSpec<std::vector<std::string>>> declaredType = {};
};
struct OracleAssociativeIteration {
  using Iterand = OracleAssociativeIterationIterand;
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
  BasicTypeSpec<std::vector<std::string>> type;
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
    BasicTypeSpec<std::vector<std::string>> type;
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
    BasicTypeSpec<std::vector<std::string>> type;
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
  SourceRange receiverOrigin = {};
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
  BasicTypeSpec<std::vector<std::string>> type;
  ParameterMode mode=ParameterMode::In;
  bool noCopy=false;
  ExprId defaultValue=0;
  SourceRange origin;
};
template <class Name, class Qualified> struct BasicPackageRecordField {
  Name name;
  BasicTypeSpec<std::vector<std::string>> type;
  ExprId initializer = 0;
  bool notNull = false;
  bool catalogDefault = false; // The initializer belongs to a separate stored package specification.
  SourceRange origin;
};
template <class Name, class Qualified> struct BasicPackageDeclaration {
  PackageDeclarationKind kind=PackageDeclarationKind::Variable;
  Name name;
  BasicTypeSpec<std::vector<std::string>> type; // Return type for a function.
  std::vector<BasicPackageParameter<Name, Qualified>> parameters;
  ExprId initializer=0;
  bool deterministic=false;
  SourceRange origin;
  std::optional<OracleSqlMacro> oracleSqlMacro;
  std::vector<BasicPackageRecordField<Name, Qualified>> recordFields;
  std::optional<BasicTypeSpec<std::vector<std::string>>> cursorResult;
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
  std::vector<SourceRange> columnOrigins = {};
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
  BasicTypeSpec<std::vector<std::string>> type;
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
  BasicTypeSpec<std::vector<std::string>> type;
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
  SourceRange logicalNameOrigin = {};
  bool logicalNameQuoted = false;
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
  BasicTypeSpec<std::vector<std::string>> type;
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

} // namespace quesail::sql::compiler
