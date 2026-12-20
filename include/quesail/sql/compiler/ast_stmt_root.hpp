// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "ast_stmt_ddl_dialects_b.hpp"

namespace quesail::sql::compiler {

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
