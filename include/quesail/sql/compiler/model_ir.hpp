#pragma once

#include "catalog.hpp"

namespace quesail::sql::compiler {

struct ColumnBinding {
  std::size_t table = 0, column = 0;
  QueryId scope = 0;
};
struct CouchbaseNameBinding {
  enum class Kind : std::uint8_t { Document, Variable };
  std::size_t index, firstField;
  QueryId scope;
  Kind kind;
};
struct RowBinding {
  std::size_t table = 0;
  QueryId scope = 0;
};
// Owning, dialect-neutral model: no references into parser/AST/source storage.
struct OracleMacroOperand {
  OracleMacroOperandKind kind;
  // A descriptor names a catalog relation or CTE independently of SQL column scope.
  std::shared_ptr<const TableDefinition> relation;
};
struct ModelExpression {
  ExprKind kind = ExprKind::Null;
  SourceRange origin;
  std::string value;
  std::vector<std::string> name;
  std::vector<bool> nameQuoted;
  bool unicodeString = false;
  bool unresolvedBooleanName = false; // SQLite TRUE/FALSE may name a column.
  bool expandsComposite = false; // Native wildcard is used as a projection.
  bool postgresCompositeArray = false; // The descriptor represents an array element.
  std::uint32_t localSymbol = 0;
  std::optional<std::size_t> sqlServerScalar; // Index into the statement's batch scope.
  bool localRecordMember = false;
  std::uint32_t oracleRecordConstructor = 0;
  std::uint32_t oracleAssociativeConstructor = 0;
  std::shared_ptr<const SqlType> oracleAssociativeIndex = {};
  bool oracleCollectionSubscript = false;
  std::shared_ptr<const OracleCollectionBinding> oracleSubscriptReceiver = {};
  std::shared_ptr<const OracleCollectionBinding> oracleCollectionValue = {};
  std::shared_ptr<const TableDefinition> oracleIteratorRow = {};
  bool oracleProceduralIndex = false; // A name resolved inside a PL/SQL collection subscript.
  std::optional<OracleCollectionMethod> oracleCollectionMethod;
  bool oracleRecordOthers = false;
  std::uint8_t localRecordMembers = 0; // Trailing name components owned by the record, excluding its qualifier.
  std::shared_ptr<const TableDefinition> localRecord = {}; // Bound record shape for a field or .* expression.
  std::shared_ptr<const TableDefinition> postgresCompositeResult = {};
  std::optional<std::size_t> outputColumn; // Resolved SELECT output alias / positional reference.
  std::uint32_t expandedOutputField = 0; // One-based field of an expanded projection.
  std::vector<ExprId> operands;
  ValueType type = ValueType::Unknown;
  TypeId sqlType = 0;
  // Immutable source type for Cast and TypedLiteral. Shared by model copies.
  std::shared_ptr<const BasicTypeSpec<std::vector<std::string>>> castType = {};
  std::shared_ptr<const IntervalSpec> interval = {};
  std::optional<ColumnBinding> binding;
  std::optional<RowBinding> rowBinding;
  std::uint8_t redshiftSuperColumnParts = 0; // Remaining name parts access attributes of the bound SUPER column.
  std::shared_ptr<const std::vector<std::string>> redshiftSourcePath;
  std::uint8_t trinoRowColumnParts = 0; // Longer dotted names can start with a qualified ROW column.
  std::shared_ptr<const std::vector<SourceRange>> trinoNameRanges;
  std::optional<CouchbaseNameBinding> couchbaseName;
  std::vector<ColumnBinding> coalescedBindings;
  QueryId query = 0;
  bool distinct = false;
  std::optional<WindowSpec> window = {};
  // Belongs to this window invocation, independently of any named window.
  std::optional<WindowNullTreatmentSyntax> windowNullTreatment = {};
  std::optional<WindowValuePositionSyntax> windowValuePosition = {};
  // Resolved source routine facts. Unknown is not synonymous with scalar.
  bool routineResolved = false;
  std::optional<OracleSqlMacroKind> oracleMacroExpansion;
  std::shared_ptr<const OracleMacroOperand> oracleMacroOperand;
  std::shared_ptr<const SqlType> routineType = {};
  RoutineKind routineKind = RoutineKind::Unknown;
  FunctionVolatility routineVolatility = FunctionVolatility::Unknown;
  std::string routineSchema;
  std::shared_ptr<const WindowOrdering> withinGroup = {};
  std::optional<JsonConstructorSpec> jsonConstructor = {};
  std::optional<WindowSource> windowSource = {};
  bool implicitCaseElse = false;
  std::shared_ptr<const OracleListAgg> oracleListAgg = {};
  std::shared_ptr<const MySqlGroupConcat> mysqlGroupConcat = {};
  std::shared_ptr<const AggregateInputOrder> aggregateInputOrder = {};
  std::shared_ptr<const SqlServerFullTextPredicate> sqlServerFullText = {};
  std::shared_ptr<const SqlServerTriggerTest> sqlServerTriggerTest = {};
  // MATCH columns followed by the AGAINST search expression.
  std::optional<MySqlFullTextMode> mySqlFullText = {};
  std::shared_ptr<const DuckDbColumnSelection<ModelProjection>> duckDbColumns = {};
  std::shared_ptr<const std::vector<DuckDbLambdaParameter<std::string>>> duckDbLambda;
  std::uint32_t duckDbLambdaSymbol = 0;
  std::shared_ptr<const MySqlJsonValueSpec> mySqlJsonValue = {};
  std::shared_ptr<const BasicPostgresJsonCall<std::string>> postgresJson = {};
  std::optional<PostgresJsonPredicate> postgresJsonPredicate;
  std::string mySqlLiteralIntroducer = {};
  std::shared_ptr<const FirebirdLiteralCharset> firebirdLiteralCharset = {};
  bool oracleVersionColumn = false;
  std::shared_ptr<const std::vector<std::string>> oracleSequenceDatabaseLink = {};
  bool openGaussIncomingValue = false;
  bool h2IncomingValue = false;
  std::shared_ptr<const OracleAssociativeIteration> oracleAssociativeIteration = {};
  std::shared_ptr<const OracleIteratorCursorBinding> oracleIteratorCursor = {};
  std::uint32_t oracleIteratorSymbol = 0;
  std::size_t argumentCount() const {
    if (mysqlGroupConcat && mysqlGroupConcat->jsonArray) return mysqlGroupConcat->arguments;
    if (mySqlJsonValue || postgresJson) return 2;
    if (jsonConstructor && jsonConstructor->ordering)
      return operands.size() >= jsonConstructor->ordering->size()
          ? operands.size() - jsonConstructor->ordering->size() : 0;
    return aggregateInputOrder ? aggregateInputOrder->arguments : operands.size();
  }
  std::shared_ptr<const BasicInformixRelationLocation<std::string>> informixLocation;
  std::optional<SourceRange> exasolLocalAlias;
  std::shared_ptr<const SqlServerJsonClause> sqlServerJsonClause = {};
  std::shared_ptr<const OracleDatabaseLinkReference> oracleRoutineLink = {};
  std::shared_ptr<const ClickHouseSubstitution> clickHouseSubstitution = {};
  ClickHouseScalarReference clickHouseScalar;
  std::uint8_t clickHouseTupleColumnParts = 0; // Leading identifiers resolve the receiver, remaining ones select fields.
  std::shared_ptr<const std::vector<SourceRange>> clickHouseNameRanges;
  TypeId castInputHint = 0; // Suggested binding domain, distinct from an inferred expression type.
  TypeId clickHouseTupleReceiver = 0; // Type before selecting the last member, including on failed lookup.
  // A unique written table qualifier may be known even without its column
  // metadata. This source-only link is never evidence of a column or row.
  SourceRange qualifierDeclaration = {};
};
struct ModelSqlServerScalarAssignment : SqlServerScalarAssignment {
  std::uint32_t localSymbol = 0;
};
struct DistinctSelectionRewrite {
  // ORDER BY output aliases and ordinals are resolved to input expressions.
  std::vector<ExprId> partitionKeys, orderKeys;
};
struct ModelProjection {
  ExprId expression = 0;
  std::string alias;
  bool implicitAlias = false; // Binding/output name inferred without source AS.
  struct ExcludedColumn {
    std::vector<std::string> name;
    SourceRange origin;
  };
  std::vector<ExcludedColumn> excludedColumns = {};
  std::vector<WildcardReplacement<std::string>> replacements = {};
  std::vector<WildcardRename<std::vector<std::string>, std::string>> renames = {};
  std::shared_ptr<const TableDefinition> duckDbExpanded = {};
  std::shared_ptr<const ModelSqlServerScalarAssignment> sqlServerAssignment = {};
  std::vector<std::string> trinoWildcardAliases;
  std::vector<std::size_t> trinoWildcardRelations;
  std::vector<ColumnBinding> trinoWildcardColumns;
  std::shared_ptr<const TableDefinition> compositeFields = {};
  SourceRange aliasOrigin = {}; // Only a written alias has a source range.
};
enum class OracleSynonymResolution { None, Resolved, Provisional, Unresolved, Remote, Broken, Cycle, DepthLimit };
struct ModelIntegerSeries {
  // An absent value denotes a typed NULL argument.
  std::optional<std::int64_t> start, stop, step;
  int bits = 0;
};
struct ModelOracleRowSource {
  OracleRowSource syntax;
  std::vector<std::size_t> argumentTables;
};
struct ModelTrinoUnnest {
  TrinoUnnest syntax;
  std::vector<std::size_t> argumentTables;
  std::vector<std::string> postgresElementTypes; // Present only on a verified lowering to PostgreSQL.
};
struct ModelGoogleSqlUnnest {
  BasicGoogleSqlUnnest<std::string> syntax;
  std::vector<std::size_t> argumentTables;
  std::optional<std::size_t> offsetColumn;
  bool structElement = false;
};
struct ModelSparkGenerator {
  BasicSparkGenerator<std::vector<std::string>> syntax;
  std::vector<std::size_t> argumentTables;
};
struct ModelTable {
  std::vector<std::string> name;
  bool xuguSubpartition = false;
  std::vector<std::size_t> iotDbWildcards;
  std::string alias;
  JoinKind join = JoinKind::First;
  ExprId condition = 0;
  std::shared_ptr<const TableDefinition> definition;
  QueryId query = 0;   // Derived query or CTE definition, if present.
  bool pseudo = false; // excluded / inserted / deleted, not a catalog table.
  bool mysqlDual = false; // DUAL keyword in a MySQL event schedule.
  bool sqlServerTableVariable = false;
  QueryId workingTableOf = 0; // Owning recursive union; query points at the seed for typing.
  CteMaterialization cteMaterialization = CteMaterialization::Default;
  TableInheritance inheritance = TableInheritance::Default;
  std::optional<TableSampling> sampling = {};
  std::optional<OracleFlashback> oracleFlashback = {};
  std::optional<SqliteJsonWalk> sqliteJsonWalk = {};
  std::optional<TiDbSnapshot> tiDbSnapshot;
  std::optional<NetezzaTimeTravel> netezzaTimeTravel;
  std::shared_ptr<const HsqlDbHistoricalRead> hsqlDbHistory;
  std::optional<SnowflakeTimeTravel> snowflakeTimeTravel;
  std::optional<DoltTableRevision> doltRevision;
  bool finalRead = false;
  std::optional<ClickHouseSampling> clickHouseSampling = {};
  std::optional<ClickHouseMergeSource> clickHouseMerge = {};
  std::shared_ptr<const ModelJsonTable> jsonTable;
  std::shared_ptr<const ModelPostgresJsonTable> postgresJsonTable = {};
  std::vector<std::string> columnAliases = {};
  std::shared_ptr<const ModelPivot> pivot;
  std::shared_ptr<const ModelUnpivot> unpivot;
  std::shared_ptr<const TableDefinition> pivotInput, unpivotInput;
  std::optional<ModelRowMatch> rowMatch = {};
  std::shared_ptr<const TableDefinition> matchInput = {};
  PostgresRowFunction postgresFunction=PostgresRowFunction::None;
  std::optional<ModelIntegerSeries> integerSeries; // Explicit arguments proved portable by conversion.
  std::optional<std::string> ordinalityColumn = {};
  SourceRange sourceNameOrigin;
  bool inferredFunctionAlias = false;
  std::optional<std::size_t> sourceFunctionColumnAliases = {};
  std::shared_ptr<const ModelSqlServerTableFunction> sqlServerFunction;
  std::shared_ptr<const ModelPostgresTableFunction> postgresTableFunction;
  std::shared_ptr<const SpannerChangeRead> spannerChangeRead;
  bool sourceLateralKeyword = false;
  std::optional<ModelH2RowFunction> h2RowFunction = {};
  std::shared_ptr<const ModelSnowflakeFlatten> snowflakeFlatten;
  std::shared_ptr<const ModelRedshiftSuperSource> redshiftSuperSource;
  std::optional<DmlRowVersion> rowVersion;
  std::vector<std::string> partitionSelection;
  SourceRange partitionSelectionRange;
  std::vector<BasicIndexHint<std::string>> indexHints;
  std::shared_ptr<const BasicCockroachTableHints<std::string>> cockroachHints = {};
  std::vector<BasicSqlServerTableHint<std::string>> sqlServerHints;
  OracleSynonymResolution oracleSynonym = OracleSynonymResolution::None;
  std::optional<OracleDatabaseLinkReference> oracleDatabaseLink = {};
  std::shared_ptr<const ModelOracleRowSource> oracleRowSource = {};
  std::shared_ptr<const ModelTrinoUnnest> trinoUnnest = {};
  std::shared_ptr<const ModelGoogleSqlUnnest> googleSqlUnnest = {};
  std::shared_ptr<const ModelSparkGenerator> sparkGenerator = {};
  std::optional<BasicCouchbaseSource<std::string>> couchbaseSource;
  std::optional<FirebirdProcedureSource> firebirdProcedure = {};
  ExprId derbyTableFunction = 0;
  std::shared_ptr<const DrillFileRead> drillFileRead;
  std::shared_ptr<const BasicInformixRelationLocation<std::string>> informixLocation;
  std::optional<BasicYdbIndexView<std::string>> ydbIndexView;
  std::optional<BasicQuestDbTimestampOverride<std::string>> questDbTimestampOverride;
  // Unlike implicit OUTPUT symbols these rowsets occur in the written FROM clause.
  bool sqlServerTriggerRowset = false;
  SourceRange aliasOrigin = {}; // Only an explicitly written relation alias.
  std::vector<SourceRange> columnAliasOrigins = {}; // Written positional column aliases.
};
struct ScopeSymbol {
  std::string name;
  std::size_t table = 0;
};
struct QueryScope {
  std::optional<std::size_t> parent;
  std::optional<std::vector<std::size_t>> parentTables;
  std::vector<ScopeSymbol> tables;
};
struct ModelQuestDbTimeJoin : BasicQuestDbTimeJoin<std::string> {
  // Each proven key resolves independently on both sides of the temporal join.
  std::vector<std::pair<ColumnBinding, ColumnBinding>> boundKeys;
};
struct ModelRelation {
  RelationId left = 0, right = 0;
  std::size_t table = 0;
  JoinKind join = JoinKind::First;
  ExprId condition = 0;
  bool natural = false;
  bool lateral = false;
  bool implicitLateral = false;
  bool fixedOrder = false;
  std::vector<std::string> usingColumns;
  bool comma = false;
  std::optional<bool> sourceLateralKeyword = {};
  std::optional<JoinKind> sourceJoinKind = {};
  std::shared_ptr<const KsqlJoinWindow> ksqlJoinWindow;
  std::shared_ptr<const ModelQuestDbTimeJoin> questDbTimeJoin;
  std::optional<ClickHouseJoinModifiers> clickHouseJoin;
};
struct ModelConflict {
  ConflictClause::Action action = ConflictClause::Action::None;
  std::vector<ConflictTarget<std::vector<std::string>>> targets;
  std::string constraint;
  ExprId targetWhere = 0, where = 0;
  std::vector<Assignment> assignments;
  std::string rowAlias;
  std::vector<std::string> columnAliases;
  std::optional<std::size_t> incomingTable; // Pseudo relation visible in this UPSERT branch.
  std::optional<RowLockStrength> selectLock;
  SourceRange origin, actionRange;
};
struct ModelGoogleSqlValueTable {
  GoogleSqlValueTableSyntax syntax;
  struct Field {
    std::string name;
    ExprId expression = 0;
    std::vector<ColumnBinding> bindings;
  };
  std::vector<Field> fields;
  TypeId rowType = 0;
  bool arityKnown = true;
};
struct ModelStatement {
  StatementKind kind = StatementKind::Select;
  std::optional<ModelDdl> ddl;
  std::shared_ptr<const TableDefinition> derivedTableDefinition;
  std::shared_ptr<const std::vector<SpannerViewReference>> spannerViewReferences;
  std::optional<ModelInspection> inspection;
  std::shared_ptr<const BasicIoTDbTreeCommand<std::string>> iotDbCommand;
  std::shared_ptr<const std::vector<BasicManticoreQueryOption<std::string>>> manticoreOptions;
  std::optional<IoTDbTreeRead> iotDbRead;
  bool iotDbAlignedWrite = false;
  std::optional<ModelTiDbRecovery> tiDbRecovery = {};
  std::optional<ModelPragma> pragma;
  std::optional<ModelSqliteMaintenance> sqliteMaintenance;
  std::optional<ModelSqlServerUpdateStatistics> sqlServerUpdateStatistics;
  std::shared_ptr<const ModelSqlServerPartition> sqlServerPartitionDdl;
  std::optional<ModelSqlServerCreateStatistics> sqlServerCreateStatistics;
  std::vector<ModelSqlServerStatisticsTarget> sqlServerDropStatistics;
  std::optional<ModelPostgresStatistics> postgresStatistics;
  std::shared_ptr<const ModelVacuum> vacuum;
  std::shared_ptr<const ModelTableLock> tableLock;
  std::shared_ptr<const ModelMySqlHandler> mysqlHandler;
  std::shared_ptr<const ModelRowPolicy> rowPolicy;
  std::optional<H2ExplainMode> h2Explain = {};
  std::optional<H2ModeSetting> h2SetMode;
  std::optional<SourceRange> h2Replace;
  std::optional<SqlExtension> h2ActiveMode;
  std::shared_ptr<const BasicMySqlNdbDiskCommand<std::string>> mysqlNdbDisk;
  std::optional<Db2Explain> db2Explain;
  std::optional<MySqlExplain> mysqlExplain = {};
  std::optional<TiDbExplain> tiDbExplain;
  std::optional<BasicOceanBaseExplain<std::vector<std::string>>> oceanBaseExplain;
  std::optional<BasicDamengExplain<std::string>> damengExplain;
  std::optional<TrinoExplain> trinoExplain;
  std::optional<SourceRange> damengReadOnly;
  std::optional<CockroachExplain> cockroachExplain;
  std::shared_ptr<const TiDbIndexAdvisor> tiDbIndexAdvisor;
  bool h2TableCall = false;
  std::shared_ptr<const PostgresExplain> postgresExplain;
  std::shared_ptr<const ModelPgCursor> postgresCursor;
  std::shared_ptr<const ModelSqlServerCursor> sqlServerCursor;
  std::optional<ModelCurrentOf> currentOf;
  std::shared_ptr<const ModelOracleMultiInsert> oracleMultiInsert;
  std::optional<DruidIngestion> druidIngestion;
  std::shared_ptr<const PinotQueryOptions> pinotOptions;
  std::shared_ptr<const PinotQueryOptions> pinotEffectiveOptions;
  std::optional<bool> pinotMultiStage;
  std::shared_ptr<const ModelTrigger> trigger;
  std::shared_ptr<const ModelPackage> package;
  std::shared_ptr<const ModelCopy> copy;
  std::shared_ptr<const BasicFabricCopy<std::string>> fabricCopy;
  std::shared_ptr<const BasicSqlServerBulkInsert<std::string>> sqlServerBulkInsert;
  std::optional<ModelTransaction> transaction;
  std::shared_ptr<const std::vector<OracleSessionSetting>> oracleSession;
  std::shared_ptr<const OracleDatabaseLinkReference> oracleCloseLink = {};
  std::shared_ptr<const Db2SchemaSetting> db2Schema;
  std::shared_ptr<const Db2zStorageCommand> db2zStorage = {};
  std::shared_ptr<const ModelDb2iLabel> db2iLabel = {};
  std::optional<BasicTrinoSession<std::vector<std::string>>> trinoSession;
  std::shared_ptr<const BasicAthenaUnload<std::string>> athenaUnload;
  std::optional<BasicDamengIdentityInsert<std::vector<std::string>>> damengIdentityInsert;
  std::shared_ptr<const PgSearchPath> postgresSearchPath = {};
  std::shared_ptr<const OlapNamespace> olapNamespace = {};
  std::shared_ptr<const ModelDorisIndexPolicy> dorisIndexPolicy = {};
  std::shared_ptr<const ModelDorisIndexBuild> dorisIndexBuild = {};
  std::shared_ptr<const BasicOlapRefresh<std::vector<std::string>>> olapRefresh = {};
  std::optional<std::string> useSchema;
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
  std::optional<DamengCallSyntax> damengCall = {};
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
  std::optional<BasicDrillCommand<std::vector<std::string>>> drillCommand;
  std::optional<SynapseCompatibility> synapseCompatibility;
  std::optional<BasicYdbDeclaration<std::vector<std::string>>> ydbDeclaration;
  std::optional<SqlAnywhereSetting> sqlAnywhereSetting;
  std::optional<BasicSqlAnywhereVariable<std::vector<std::string>>> sqlAnywhereVariable;
  std::optional<BasicNetezzaMaintenance<std::vector<std::string>, std::string>> netezzaMaintenance;
  std::shared_ptr<const ModelSqlServerScalarAssignment> sqlServerScalarAssignment = {};
  std::shared_ptr<const ModelPgExtension> postgresExtension = {};
  std::shared_ptr<const MySqlSignalSpec> mysqlSignal = {}; // Values are in arguments.
  std::shared_ptr<const std::vector<MySqlSetTarget>> mysqlSetTargets = {};
  std::shared_ptr<const MySqlLoadData> mysqlLoadData = {};
  std::shared_ptr<const MySqlFileOutput> mysqlFileOutput = {};
  std::shared_ptr<const MySqlSelectInto> mysqlSelectInto = {};
  std::optional<SourceRange> mariaDbDual;
  std::shared_ptr<const std::vector<MySqlExpressionWrite>> mysqlExpressionWrites = {};
  std::shared_ptr<const Db2PathSetting> db2SetPath = {};
  std::optional<ModelOracleRoutineAlter> oracleRoutineAlter;
  std::optional<BasicSqlServerTriggerMode<std::vector<std::string>>> sqlServerTriggerMode = {};
  std::optional<ModelPrepared> prepared;
  std::optional<RoleControl> role;
  std::vector<std::string> routine;
  std::optional<OracleCollectionProcedure> oracleCollectionProcedure;
  std::optional<SqlServerExecute> sqlServerExecute;
  std::vector<ExprId> arguments;
  ExprId mergeOn=0;
  // Bound target columns that cannot appear on the left of Oracle MERGE SET.
  std::vector<std::string> oracleMergeOnColumns;
  std::vector<ModelMergeClause> mergeClauses;
  std::optional<SourceRange> db2MergeElseIgnore;
  std::optional<BasicOracleErrorLogging<std::string>> oracleErrorLogging = {};
  std::optional<std::vector<std::string>> h2MergeKeys;
  std::string sourceFile;
  TransactionEffect transactionEffect = TransactionEffect::PreservesTransaction;
  SourceRange origin;
  std::optional<ModelTable> target, targetReference;
  std::optional<std::size_t> targetTable;
  std::vector<std::string> columns, modifiers;
  InsertSource insertSource = InsertSource::None;
  IdentityOverride identityOverride = IdentityOverride::None;
  bool replaceExisting = false;
  std::optional<BasicFirebirdUpsert<std::string>> firebirdUpsert = {};
  std::optional<SourceRange> mySqlDelayed = {};
  std::optional<SourceRange> cockroachUpsert = {}, cockroachReturningNothing = {};
  std::optional<NativeUpsert> nativeUpsert;
  std::vector<std::vector<ExprId>> rows;
  std::vector<Assignment> assignments;
  QueryId source = 0;
  std::vector<ModelProjection> returning;
  std::vector<ExprId> returningInto;
  bool oracleBulkReturning = false;
  std::vector<ExprId> oracleBulkSelectInto;
  std::optional<PostgresReturning<std::string>> postgresReturning;
  std::optional<SourceRange> firebirdReturning;
  std::optional<BasicOutputInto<std::vector<std::string>,std::string,ModelProjection>> outputInto;
  std::vector<std::vector<std::string>> deleteTargets;
  std::vector<ModelConflict> conflicts;
  std::vector<ModelRelation> relations;
  RelationId from = 0, sourceFrom = 0;

  QueryId id = 0;
  NameResolutionContext context;
  std::optional<CouchbaseProjectionMode> couchbaseProjection;
  std::vector<BasicCouchbaseBinding<std::string>> couchbaseBindings;
  std::vector<CouchbaseUpdateTerm> couchbaseUpdates;
  std::optional<CouchbaseInsert> couchbaseInsert;
  std::optional<CouchbaseProjectionMode> couchbaseReturning;
  bool distinct = false;
  std::shared_ptr<const ModelGoogleSqlValueTable> googleSqlValueTable;
  bool accessDistinctRow = false;
  std::optional<SourceRange> irisDistinctBy;
  std::optional<SourceRange> irisNoLock;
  std::vector<ExprId> distinctOn;
  std::shared_ptr<const DistinctSelectionRewrite> distinctSelection;
  bool fixedJoinOrder = false;
  std::vector<ModelExpression> expressions; // ID 0 reserved.
  std::vector<ModelProjection> projections;
  std::vector<ModelTable> tables;
  ExprId where = 0, having = 0, prewhere = 0, qualify = 0, systemTime = 0;
  std::optional<GroupedRowLimit> limitBy;
  ExprId verticaProjectionSegmentation = 0;
  std::optional<CqlReadOptions> cqlRead;
  std::optional<CqlWriteOptions> cqlWrite;
  std::optional<QuestDbLatest> questDbLatest;
  std::optional<QuestDbSample> questDbSample;
  std::optional<TdengineWindow> tdengineWindow;
  std::optional<SourceRange> fabricWarehouseFromFirst;
  std::optional<FabricWarehouseOrderAll> fabricWarehouseOrderAll;
  std::shared_ptr<const FabricWarehouseSnapshot> fabricWarehouseSnapshot;
  bool groupByAll = false;
  std::optional<GroupingSetQuantifier> groupQuantifier;
  bool groupingSetMultiplicityResolved = false;
  bool oracleGroupingKeysResolved = false;
  std::vector<ExprId> groupBy;
  // A member empty vector is the explicit grand-total grouping set.
  // DISTINCT removes duplicate sets when their bound column identities are known.
  std::vector<std::vector<ExprId>> groupingSets;
  std::vector<OrderItem> orderBy;
  std::shared_ptr<const ClickHouseInterpolation> clickHouseInterpolation;
  std::shared_ptr<const ClickHouseSettings> clickHouseSettings;
  std::shared_ptr<const ClickHouseOutput> clickHouseOutput;
  std::shared_ptr<const SparkPartitioning> sparkPartitioning;
  ExprId limit = 0, offset = 0;
  LimitSyntax limitSyntax = LimitSyntax::None;
  bool limitWithTies = false;
  RowLimitUnit limitUnit = RowLimitUnit::Rows;
  std::optional<RowNumberRange> rowNumberRange;
  std::vector<ModelRowLock> rowLocks;
  ExprId sqlAnywhereStartAt = 0;
  std::optional<BasicSqlAnywhereCursor<std::string>> sqlAnywhereCursor;
  std::optional<KsqlQuery> ksqlQuery;
  ExprId cubridOrderFilter = 0;
  std::optional<BasicCubridIndexHints<std::vector<std::string>>> cubridIndexHints;
  std::optional<Db2ReadOptions> db2Read;
  std::optional<BasicDerbyCursorClause<std::string>> derbyCursor;
  std::optional<SapAseIsolation> sapAseIsolation;
  std::optional<Db2IsolationSetting> db2WriteIsolation;
  std::optional<Db2BusinessPortion> db2BusinessPortion;
  std::optional<Db2IsolationSetting> db2SetIsolation;
  std::optional<Db2LockTimeoutSetting> db2SetLockTimeout;
  std::optional<FirebirdSessionSyntax> firebirdSession;
  std::optional<SqlServerOutput> sqlServerOutput;
  std::vector<SqlServerQueryHint> sqlServerQueryHints;
  std::optional<OracleHierarchy> hierarchy;
  std::shared_ptr<const ExasolSkyline> exasolSkyline;
  std::shared_ptr<const TeradataSample> teradataSample;
  std::optional<SelectIntoAssignment> selectInto; // Bound routine symbols, never table creation.
  QueryScope scope;
  bool catalogChecked = false;
  bool hasCompositeExpansion = false;
  struct CTE {
    std::string name;
    std::vector<std::string> columns;
    QueryId query = 0;
    std::shared_ptr<const TableDefinition> definition;
    CteMaterialization materialization = CteMaterialization::Default;
    std::optional<BasicCteSearch<std::string>> search;
    std::optional<BasicCteCycle<std::string>> cycle;
    std::vector<SourceRange> columnOrigins = {};
  };
  std::vector<CTE> ctes;
  std::vector<BasicClickHouseScalar<std::string>> clickHouseScalars;
  bool recursiveWith = false;
  TableQuerySyntax tableQuery = TableQuerySyntax::None;
  bool valuesQuery = false;
  bool sqlServerValueConstructor = false;
  struct NamedWindow { std::string name; WindowSpec specification; std::vector<ExprId> keys; SourceRange origin; std::optional<WindowSource> source = {}; };
  std::vector<NamedWindow> namedWindows;
  std::optional<SetOperation> setOperation;
  std::optional<MySqlQueryGroup> mySqlQueryGroup = {};
  // Nested scalar output names belong to this query, not to the spelling
  // of a Subquery expression. Indexed only for native PostgreSQL.
  std::map<QueryId, std::string> postgresScalarLabels = {};
  bool sqlServerAssignsFromSelect() const {
    // The parser requires every item in this SELECT list to be an assignment.
    return kind == StatementKind::Select && !projections.empty() && projections.front().sqlServerAssignment;
  }
};
using ModelSelect = ModelStatement;
struct QueryFeatures {
  bool aggregate=false,window=false;
  bool uncertainRoutine=false,tableFunction=false;
};
// Query-block properties; never descend into a subquery's independent block.
// Nullopt means cancellation, invalid references or the explicit visit cap.
std::optional<QueryFeatures> inspectQueryFeatures(const ModelStatement &,Dialect,
    std::size_t maxVisits=250000,std::function<bool()> shouldStop={});
// A flat owning arena: nested queries/parent scopes refer to 1-based IDs. Copy
// this entire program when retaining nested/correlated queries beyond
// Compilation.
struct ModelProgram {
  static constexpr std::uint32_t formatVersion = 1;
  Dialect sourceDialect = Dialect::PostgreSQL;
  bool mysqlNoBackslashEscapes = false, mysqlPipesAsConcat = false;
  TypeContext types;
  std::vector<ModelSelect> queries;
  std::vector<QueryId> roots;
  SqlExtension sourceExtension = SqlExtension::None;
  // PolarDB for PostgreSQL interprets /*+ ... */ on the server. Ranges
  // refer to the original source; canonical emitters must not drop them.
  std::vector<SourceRange> polarDbHints;
  DialectProfile sourceProfile() const { return {sourceDialect, sourceExtension}; }
  DialectProfile sourceProfile(const ModelStatement &statement) const {
    return {sourceDialect, statement.h2ActiveMode.value_or(sourceExtension)};
  }
  bool empty() const { return queries.empty(); }
  std::size_t size() const { return queries.size(); }
  const ModelSelect &at(std::size_t i) const { return queries.at(i); }
  const ModelSelect &operator[](std::size_t i) const { return queries[i]; }
  const ModelSelect &front() const { return queries.front(); }
  auto begin() const { return queries.begin(); }
  auto end() const { return queries.end(); }
};

} // namespace quesail::sql::compiler
