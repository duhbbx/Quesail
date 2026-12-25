// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once
#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/compiler/ir_statement_types.hpp"

namespace quesail::sql::compiler {

struct NamedWindowDefinition {
  NamePart name;
  WindowSpec specification;
  std::vector<ExprId> keys;
  std::optional<WindowSource> source = {};
};

struct Projection;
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

struct CommonTableExpression {
  NamePart name;
  std::vector<NamePart> columns;
  QueryId query = 0;
  SourceRange range;
  CteMaterialization materialization = CteMaterialization::Default;
  std::optional<BasicCteSearch<NamePart>> search;
  std::optional<BasicCteCycle<NamePart>> cycle;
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
  ColdOptional<H2ModeSetting> h2SetMode;
  ColdOptional<SourceRange> h2Replace;
  std::optional<SqlExtension> h2ActiveMode;
  std::shared_ptr<const BasicMySqlNdbDiskCommand<NamePart>> mysqlNdbDisk;
  IndirectOptional<Db2Explain> db2Explain;
  IndirectOptional<MySqlExplain> mysqlExplain = {};
  IndirectOptional<TiDbExplain> tiDbExplain;
  IndirectOptional<BasicOceanBaseExplain<QualifiedName>> oceanBaseExplain;
  IndirectOptional<BasicDamengExplain<NamePart>> damengExplain;
  IndirectOptional<TrinoExplain> trinoExplain;
  ColdOptional<SourceRange> damengReadOnly;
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
  ColdOptional<NamePart> useSchema;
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
  ColdOptional<SourceRange> mariaDbDual;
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
  ColdOptional<SourceRange> db2MergeElseIgnore;
  IndirectOptional<BasicOracleErrorLogging<NamePart>> oracleErrorLogging = {};
  IndirectOptional<std::vector<NamePart>> h2MergeKeys;
  IndirectOptional<TableSource> target;
  bool targetInTables = false;
  std::vector<NamePart> columns;
  InsertSource insertSource = InsertSource::None;
  IdentityOverride identityOverride = IdentityOverride::None;
  bool replaceExisting = false; // MySQL REPLACE applies delete/insert semantics.
  IndirectOptional<BasicFirebirdUpsert<NamePart>> firebirdUpsert = {};
  ColdOptional<SourceRange> mySqlDelayed = {};
  ColdOptional<SourceRange> cockroachUpsert = {}, cockroachReturningNothing = {};
  IndirectOptional<NativeUpsert> nativeUpsert;
  std::vector<std::vector<ExprId>> rows;
  std::vector<Assignment> assignments;
  QueryId source = 0;
  std::vector<Projection> returning;
  std::vector<ExprId> returningInto;
  bool oracleBulkReturning = false;
  std::vector<ExprId> oracleBulkSelectInto;
  IndirectOptional<PostgresReturning<NamePart>> postgresReturning;
  ColdOptional<SourceRange> firebirdReturning;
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
  ColdOptional<GoogleSqlValueTableSyntax> googleSqlValueTable;
  bool accessDistinctRow = false;
  ColdOptional<SourceRange> irisDistinctBy;
  ColdOptional<SourceRange> irisNoLock;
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
  ColdOptional<SourceRange> fabricWarehouseFromFirst;
  IndirectOptional<FabricWarehouseOrderAll> fabricWarehouseOrderAll;
  std::shared_ptr<const FabricWarehouseSnapshot> fabricWarehouseSnapshot;
  bool groupByAll = false;
  ColdOptional<GroupingSetQuantifier> groupQuantifier;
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

struct ParseArena {
  ParseArena();
  IdentifierId intern(std::string value);
  const std::string &identifier(IdentifierId id) const;
  ExprId add(Expr node);
  const Expr &expression(ExprId id) const;
  QueryId addQuery(SelectStatement query);
  const SelectStatement &query(QueryId id) const;
  std::size_t queryCount() const { return queries_.size(); }
  std::size_t size() const { return expressions_.size() - 1; }
  Expr &mutableExpression(ExprId);
  std::vector<std::string> identifiers_;
  std::unordered_map<std::string, IdentifierId> identifierIds_;
  std::vector<Expr> expressions_;
  std::vector<SelectStatement> queries_;
  std::vector<SelectStatement> statements;
};

ParseArena &ensureParseArena(Compilation &c);
const ParseArena *tryParseArena(const Compilation &c) noexcept;
const ParseArena &requireParseArena(const Compilation &c);
void releaseParseArena(Compilation &c) noexcept;

namespace model_detail {
inline const std::string &syntaxIdent(const Compilation &c, IdentifierId id) {
  return requireParseArena(c).identifier(id);
}
inline const Expr &syntaxExpr(const Compilation &c, ExprId id) {
  return requireParseArena(c).expression(id);
}
inline const SelectStatement &syntaxQuery(const Compilation &c, QueryId id) {
  return requireParseArena(c).query(id);
}
} // namespace model_detail

} // namespace quesail::sql::compiler
