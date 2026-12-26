// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once
#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/compiler/ir_statement_types.hpp"

namespace quesail::sql::compiler {

struct Statement {
  StatementKind kind = StatementKind::Select;
  IndirectOptional<ModelDdl> ddl;
  IndirectOptional<ModelInspection> inspection;
  std::shared_ptr<const BasicIoTDbTreeCommand<std::string>> iotDbCommand;
  std::shared_ptr<const std::vector<BasicManticoreQueryOption<std::string>>> manticoreOptions;
  IndirectOptional<IoTDbTreeRead> iotDbRead;
  bool iotDbAlignedWrite = false;
  IndirectOptional<ModelTiDbRecovery> tiDbRecovery = {};
  IndirectOptional<ModelPragma> pragma;
  IndirectOptional<ModelSqliteMaintenance> sqliteMaintenance;
  IndirectOptional<ModelSqlServerUpdateStatistics> sqlServerUpdateStatistics;
  std::shared_ptr<const ModelSqlServerPartition> sqlServerPartitionDdl;
  IndirectOptional<ModelSqlServerCreateStatistics> sqlServerCreateStatistics;
  std::vector<ModelSqlServerStatisticsTarget> sqlServerDropStatistics;
  IndirectOptional<ModelPostgresStatistics> postgresStatistics;
  std::shared_ptr<const ModelVacuum> vacuum;
  std::shared_ptr<const ModelTableLock> tableLock;
  std::shared_ptr<const ModelMySqlHandler> mysqlHandler;
  std::shared_ptr<const ModelRowPolicy> rowPolicy;
  std::optional<H2ExplainMode> h2Explain = {};
  ColdOptional<H2ModeSetting> h2SetMode;
  ColdOptional<SourceRange> h2Replace;
  std::optional<SqlExtension> h2ActiveMode;
  std::shared_ptr<const BasicMySqlNdbDiskCommand<std::string>> mysqlNdbDisk;
  IndirectOptional<Db2Explain> db2Explain;
  IndirectOptional<MySqlExplain> mysqlExplain = {};
  IndirectOptional<TiDbExplain> tiDbExplain;
  IndirectOptional<BasicOceanBaseExplain<std::vector<std::string>>> oceanBaseExplain;
  IndirectOptional<BasicDamengExplain<std::string>> damengExplain;
  IndirectOptional<TrinoExplain> trinoExplain;
  ColdOptional<SourceRange> damengReadOnly;
  IndirectOptional<CockroachExplain> cockroachExplain;
  std::shared_ptr<const TiDbIndexAdvisor> tiDbIndexAdvisor;
  bool h2TableCall = false;
  std::shared_ptr<const PostgresExplain> postgresExplain; // source owns the statement being planned.
  std::shared_ptr<const ModelPgCursor> postgresCursor;
  std::shared_ptr<const ModelSqlServerCursor> sqlServerCursor;
  IndirectOptional<ModelCurrentOf> currentOf;
  std::shared_ptr<const ModelOracleMultiInsert> oracleMultiInsert;
  IndirectOptional<DruidIngestion> druidIngestion;
  std::shared_ptr<const ModelTrigger> trigger;
  std::shared_ptr<const ModelPackage> package;
  std::shared_ptr<const ModelCopy> copy;
  std::shared_ptr<const BasicSqlServerBulkInsert<std::string>> sqlServerBulkInsert;
  IndirectOptional<ModelTransaction> transaction;
  std::shared_ptr<const std::vector<OracleSessionSetting>> oracleSession;
  std::shared_ptr<const OracleDatabaseLinkReference> oracleCloseLink = {};
  std::shared_ptr<const Db2SchemaSetting> db2Schema;
  std::shared_ptr<const Db2zStorageCommand> db2zStorage = {};
  std::shared_ptr<const ModelDb2iLabel> db2iLabel = {};
  IndirectOptional<BasicTrinoSession<std::vector<std::string>>> trinoSession;
  IndirectOptional<BasicDamengIdentityInsert<std::vector<std::string>>> damengIdentityInsert;
  std::shared_ptr<const PgSearchPath> postgresSearchPath = {};
  std::shared_ptr<const OlapNamespace> olapNamespace = {};
  std::shared_ptr<const BasicDorisIndexPolicy<std::string>> dorisIndexPolicy = {};
  std::shared_ptr<const BasicDorisIndexBuild<std::string>> dorisIndexBuild = {};
  std::shared_ptr<const BasicOlapRefresh<std::vector<std::string>>> olapRefresh = {};
  ColdOptional<NamePart> useSchema;
  std::shared_ptr<const InformixDatabaseSession> informixDatabaseSession = {};
  std::shared_ptr<const VitessRoutingTarget> vitessTarget;
  std::shared_ptr<const ModelVitessVSchema> vitessVSchema;
  std::shared_ptr<const ModelVitessShow> vitessShow;
  std::shared_ptr<const VitessExplain> vitessExplain;
  std::shared_ptr<const VitessSequenceRead> vitessSequence;
  ExprId vitessRows = 0;
  std::shared_ptr<const PgRuntimeSetting> postgresRuntimeSetting = {};
  std::shared_ptr<const BasicPgNotification<std::string>> postgresNotification = {};
  std::shared_ptr<const ModelPgRole> postgresRole = {};
  std::shared_ptr<const ModelOracleSynonym> oracleSynonym = {};
  std::shared_ptr<const ModelOracleDatabaseLink> oracleDatabaseLink = {};
  std::shared_ptr<const OracleDatabaseLinkReference> oracleRoutineLink = {};
  IndirectOptional<DamengCallSyntax> damengCall = {};
  std::shared_ptr<const ModelPgForeignData> postgresForeignData = {};
  std::shared_ptr<const ModelPgEventTrigger> postgresEventTrigger = {};
  std::shared_ptr<const ModelOracleStorage> oracleStorage = {};
  std::shared_ptr<const PgWalWait> postgresWalWait = {};
  std::shared_ptr<const ModelPgRepack> postgresRepack = {};
  std::shared_ptr<const ModelPgReindex> postgresReindex = {};
  std::shared_ptr<const ModelPgCluster> postgresCluster = {};
  std::shared_ptr<const ModelPgPublication> postgresPublication = {};
  std::shared_ptr<const ModelSpannerStream> spannerChangeStream = {};
  std::shared_ptr<const ModelPgSubscription> postgresSubscription = {};
  std::shared_ptr<const BasicPgPrivilegeChange<std::string, std::vector<std::string>>> postgresPrivilege = {};
  std::shared_ptr<const BasicOraclePrivilegeChange<std::string, std::vector<std::string>>> oraclePrivilege = {};
  std::shared_ptr<const BasicMySqlPrivilegeChange<std::string, std::vector<std::string>>> mySqlPrivilege = {};
  std::shared_ptr<const MySqlAccountManagement> mySqlAccount = {};
  std::shared_ptr<const MySqlReplication> mySqlReplication = {};
  std::shared_ptr<const ModelSqlServerPermission> sqlServerPermission = {};
  std::shared_ptr<const SqlServerSet> sqlServerSet = {};
  std::shared_ptr<const std::vector<ModelSqlServerScalarDeclaration>> sqlServerScalarDeclarations = {};
  IndirectOptional<BasicDrillCommand<std::vector<std::string>>> drillCommand;
  IndirectOptional<BasicYdbDeclaration<std::vector<std::string>>> ydbDeclaration;
  IndirectOptional<SqlAnywhereSetting> sqlAnywhereSetting;
  IndirectOptional<BasicSqlAnywhereVariable<std::vector<std::string>>> sqlAnywhereVariable;
  std::shared_ptr<const ModelSqlServerScalarAssignment> sqlServerScalarAssignment = {};
  std::shared_ptr<const ModelPgExtension> postgresExtension = {};
  std::shared_ptr<const MySqlSignalSpec> mysqlSignal = {}; // Values are in arguments.
  std::shared_ptr<const std::vector<MySqlSetTarget>> mysqlSetTargets = {}; // Values are in arguments. Zero means DEFAULT.
  std::shared_ptr<const MySqlLoadData> mysqlLoadData = {};
  std::shared_ptr<const MySqlFileOutput> mysqlFileOutput = {};
  std::shared_ptr<const MySqlSelectInto> mysqlSelectInto = {};
  ColdOptional<SourceRange> mariaDbDual;
  std::shared_ptr<const Db2PathSetting> db2SetPath = {};
  IndirectOptional<ModelOracleRoutineAlter> oracleRoutineAlter;
  IndirectOptional<BasicSqlServerTriggerMode<std::vector<std::string>>> sqlServerTriggerMode = {};
  IndirectOptional<ModelPrepared> prepared;
  IndirectOptional<RoleControl> role;
  QualifiedName routine;
  IndirectOptional<SqlServerExecute> sqlServerExecute;
  std::vector<ExprId> arguments;
  ExprId mergeOn=0;
  std::vector<MergeClause> mergeClauses;
  ColdOptional<SourceRange> db2MergeElseIgnore;
  IndirectOptional<BasicOracleErrorLogging<NamePart>> oracleErrorLogging = {};
  IndirectOptional<std::vector<NamePart>> h2MergeKeys;
  IndirectOptional<ModelTable> target;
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
  std::vector<ModelProjection> returning;
  std::vector<ExprId> returningInto;
  bool oracleBulkReturning = false;
  std::vector<ExprId> oracleBulkSelectInto;
  IndirectOptional<PostgresReturning<NamePart>> postgresReturning;
  ColdOptional<SourceRange> firebirdReturning;
  IndirectOptional<BasicOutputInto<QualifiedName,NamePart,ModelProjection>> outputInto;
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
  std::vector<ModelProjection> projections;
  std::vector<ModelTable> tables;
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
  std::vector<ModelRowLock> rowLocks;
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
  std::vector<ModelStatement::CTE> ctes;
  ClickHouseScalars clickHouseScalars;
  bool recursiveWith = false;
  TableQuerySyntax tableQuery = TableQuerySyntax::None;
  bool valuesQuery = false;
  bool sqlServerValueConstructor = false;
  std::vector<ModelStatement::NamedWindow> namedWindows;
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
  ExprId add(ModelExpression node);
  const ModelExpression &expression(ExprId id) const;
  QueryId addQuery(SelectStatement query);
  const SelectStatement &query(QueryId id) const;
  std::size_t queryCount() const { return queries_.size(); }
  std::size_t size() const { return expressions_.size() - 1; }
  ModelExpression &mutableExpression(ExprId);
  std::vector<ModelExpression> expressions_;
  std::vector<SelectStatement> queries_;
  std::vector<SelectStatement> statements;
};

ParseArena &ensureParseArena(Compilation &c);
const ParseArena *tryParseArena(const Compilation &c) noexcept;
const ParseArena &requireParseArena(const Compilation &c);
void releaseParseArena(Compilation &c) noexcept;

namespace model_detail {
inline const ModelExpression &syntaxExpr(const Compilation &c, ExprId id) {
  return requireParseArena(c).expression(id);
}
inline const SelectStatement &syntaxQuery(const Compilation &c, QueryId id) {
  return requireParseArena(c).query(id);
}
} // namespace model_detail

} // namespace quesail::sql::compiler
