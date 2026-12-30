// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once
#include <cstdint>
#include "catalog.hpp"
namespace quesail::sql::compiler {

template <>
struct DialectExtTag<BasicNetezzaMaintenance<std::vector<std::string>, std::string>> {
  static constexpr std::string_view key = "netezza.model.maintenance";
  static constexpr std::uint64_t hash = dialectExtHash(key);
  static constexpr Dialect ownerDialect = Dialect::Netezza;
};
template <>
struct DialectExtTag<BasicAthenaUnload<std::string>> {
  static constexpr std::string_view key = "athena.model.unload";
  static constexpr std::uint64_t hash = dialectExtHash(key);
  static constexpr Dialect ownerDialect = Dialect::Trino;
};
template <>
struct DialectExtTag<BasicFabricCopy<std::string>> {
  static constexpr std::string_view key = "fabric.model.copy";
  static constexpr std::uint64_t hash = dialectExtHash(key);
  static constexpr Dialect ownerDialect = Dialect::SQLServer;
};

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
struct ModelProjection;
enum class ExprDialectPayload : std::uint32_t {
  None = 0,
  Oracle = 1u << 0,
  Postgres = 1u << 1,
  OpenGauss = 1u << 2,
  MySql = 1u << 3,
  SqlServer = 1u << 4,
  ClickHouse = 1u << 5,
  DuckDb = 1u << 6,
  Redshift = 1u << 7,
  Trino = 1u << 8,
  Couchbase = 1u << 9,
  Firebird = 1u << 10,
  H2 = 1u << 11,
  Informix = 1u << 12,
  Exasol = 1u << 13,
};
inline constexpr std::uint32_t operator|(ExprDialectPayload a, ExprDialectPayload b) noexcept {
  return static_cast<std::uint32_t>(a) | static_cast<std::uint32_t>(b);
}
inline constexpr std::uint32_t operator|(std::uint32_t a, ExprDialectPayload b) noexcept {
  return a | static_cast<std::uint32_t>(b);
}
inline constexpr std::uint32_t operator~(ExprDialectPayload a) noexcept {
  return ~static_cast<std::uint32_t>(a);
}
inline constexpr std::uint32_t &operator|=(std::uint32_t &a, ExprDialectPayload b) noexcept {
  return a |= static_cast<std::uint32_t>(b);
}
inline constexpr std::uint32_t operator&(std::uint32_t a, ExprDialectPayload b) noexcept {
  return a & static_cast<std::uint32_t>(b);
}
struct OracleExprPayload {
  std::uint32_t recordConstructor = 0;
  std::uint32_t associativeConstructor = 0;
  std::shared_ptr<const SqlType> associativeIndex = {};
  bool collectionSubscript = false;
  std::shared_ptr<const OracleCollectionBinding> subscriptReceiver = {};
  std::shared_ptr<const OracleCollectionBinding> collectionValue = {};
  std::shared_ptr<const TableDefinition> iteratorRow = {};
  bool proceduralIndex = false; // A name resolved inside a PL/SQL collection subscript.
  std::optional<OracleCollectionMethod> collectionMethod;
  bool recordOthers = false;
  std::optional<OracleSqlMacroKind> macroExpansion;
  std::shared_ptr<const OracleMacroOperand> macroOperand;
  std::shared_ptr<const OracleListAgg> listAgg = {};
  bool versionColumn = false;
  std::shared_ptr<const std::vector<std::string>> sequenceDatabaseLink = {};
  std::shared_ptr<const OracleAssociativeIteration> associativeIteration = {};
  std::shared_ptr<const OracleIteratorCursorBinding> iteratorCursor = {};
  std::uint32_t iteratorSymbol = 0;
  std::shared_ptr<const OracleDatabaseLinkReference> routineLink = {};
  bool anyActive() const noexcept {
    return recordConstructor || associativeConstructor || associativeIndex || collectionSubscript ||
           subscriptReceiver || collectionValue || iteratorRow || proceduralIndex ||
           collectionMethod || recordOthers || macroExpansion || macroOperand ||
           listAgg || versionColumn || sequenceDatabaseLink || associativeIteration ||
           iteratorCursor || iteratorSymbol || routineLink;
  }
};
struct PostgresExprPayload {
  bool compositeArray = false; // The descriptor represents an array element.
  std::shared_ptr<const TableDefinition> compositeResult = {};
  std::shared_ptr<const BasicPostgresJsonCall<std::string>> json = {};
  std::optional<PostgresJsonPredicate> jsonPredicate;
  bool openGaussIncomingValue = false;
  bool anyPostgresActive() const noexcept {
    return compositeArray || compositeResult || json || jsonPredicate;
  }
};
struct MySqlExprPayload {
  std::shared_ptr<const MySqlGroupConcat> groupConcat = {};
  // MATCH columns followed by the AGAINST search expression.
  std::optional<MySqlFullTextMode> fullText = {};
  std::shared_ptr<const MySqlJsonValueSpec> jsonValue = {};
  std::string literalIntroducer = {};
  bool anyActive() const noexcept {
    return groupConcat || fullText || jsonValue || !literalIntroducer.empty();
  }
};
struct SqlServerExprPayload {
  std::optional<std::size_t> scalar; // Index into the statement's batch scope.
  std::shared_ptr<const SqlServerFullTextPredicate> fullText = {};
  std::shared_ptr<const SqlServerTriggerTest> triggerTest = {};
  std::shared_ptr<const SqlServerJsonClause> jsonClause = {};
  bool anyActive() const noexcept {
    return scalar || fullText || triggerTest || jsonClause;
  }
};
struct ClickHouseExprPayload {
  std::shared_ptr<const ClickHouseSubstitution> substitution = {};
  ClickHouseScalarReference scalar;
  std::uint8_t tupleColumnParts = 0; // Leading identifiers resolve the receiver, remaining ones select fields.
  std::shared_ptr<const std::vector<SourceRange>> nameRanges;
  TypeId tupleReceiver = 0; // Type before selecting the last member, including on failed lookup.
  bool anyActive() const noexcept {
    return substitution || scalar.scope || scalar.expression || tupleColumnParts || nameRanges || tupleReceiver;
  }
};
struct DuckDbExprPayload {
  std::shared_ptr<const DuckDbColumnSelection<ModelProjection>> columns = {};
  std::shared_ptr<const std::vector<DuckDbLambdaParameter<std::string>>> lambda;
  std::uint32_t lambdaSymbol = 0;
  bool lambdaBodyName = false;
  bool anyActive() const noexcept { return columns || lambda || lambdaSymbol; }
};
struct DialectMiscExprPayload {
  std::uint8_t redshiftSuperColumnParts = 0; // Remaining name parts access attributes of the bound SUPER column.
  std::shared_ptr<const std::vector<std::string>> redshiftSourcePath;
  std::uint8_t trinoRowColumnParts = 0; // Longer dotted names can start with a qualified ROW column.
  std::shared_ptr<const std::vector<SourceRange>> trinoNameRanges;
  std::optional<CouchbaseNameBinding> couchbaseName;
  std::shared_ptr<const FirebirdLiteralCharset> firebirdLiteralCharset = {};
  bool h2IncomingValue = false;
  std::shared_ptr<const BasicInformixRelationLocation<std::string>> informixLocation;
  std::optional<SourceRange> exasolLocalAlias;
};
struct ModelExpressionExt {
  bool unicodeString = false;
  bool unresolvedBooleanName = false; // SQLite TRUE/FALSE may name a column.
  bool expandsComposite = false; // Native wildcard is used as a projection.
  bool implicitCaseElse = false;
  bool localRecordMember = false;
  std::uint8_t localRecordMembers = 0; // Trailing name components owned by the record, excluding its qualifier.
  std::shared_ptr<const TableDefinition> localRecord = {}; // Bound record shape for a field or .* expression.
  std::uint32_t expandedOutputField = 0; // One-based field of an expanded projection.
  std::optional<RowBinding> rowBinding;
  std::vector<ColumnBinding> coalescedBindings;
  std::shared_ptr<const SqlType> routineType = {};
  std::string routineSchema;
  IndirectOptional<WindowSpec> window = {};
  // Belongs to this window invocation, independently of any named window.
  IndirectOptional<WindowNullTreatmentSyntax> windowNullTreatment = {};
  IndirectOptional<WindowValuePositionSyntax> windowValuePosition = {};
  IndirectOptional<WindowSource> windowSource = {};
  std::shared_ptr<const WindowOrdering> withinGroup = {};
  std::shared_ptr<const AggregateInputOrder> aggregateInputOrder = {};
  IndirectOptional<JsonConstructorSpec> jsonConstructor = {};
  TypeId castInputHint = 0; // Suggested binding domain, distinct from an inferred expression type.
  // A unique written table qualifier may be known even without its column
  // metadata. This source-only link is never evidence of a column or row.
  SourceRange qualifierDeclaration = {};
  std::shared_ptr<const std::vector<SourceRange>> parseNameRanges = {};
  CopyableBox<OracleExprPayload> oracle;
  CopyableBox<PostgresExprPayload> postgres;
  CopyableBox<MySqlExprPayload> mysql;
  CopyableBox<SqlServerExprPayload> sqlServer;
  CopyableBox<ClickHouseExprPayload> clickHouse;
  CopyableBox<DuckDbExprPayload> duckDb;
  CopyableBox<DialectMiscExprPayload> dialect;
  CopyableBox<DialectExtBag> extBag;
};
struct ModelExpression {
  ModelExprKind kind = ModelExprKind::Null;
  SourceRange origin;
  std::string value;
  std::vector<std::string> name;
  std::vector<bool> nameQuoted;
  std::vector<ExprId> operands;
  ValueType type = ValueType::Unknown;
  TypeId sqlType = 0;
  QueryId query = 0;
  std::uint32_t localSymbol = 0;
  bool distinct = false;
  // Resolved source routine facts. Unknown is not synonymous with scalar.
  bool routineResolved = false;
  RoutineKind routineKind = RoutineKind::Unknown;
  FunctionVolatility routineVolatility = FunctionVolatility::Unknown;
  std::optional<ColumnBinding> binding;
  std::optional<std::size_t> outputColumn; // Resolved SELECT output alias / positional reference.
  // Immutable source type for Cast and TypedLiteral. Shared by model copies.
  std::shared_ptr<const BasicTypeSpec<std::vector<std::string>>> castType = {};
  std::shared_ptr<const IntervalSpec> interval = {};
  CopyableBox<ModelExpressionExt> ext;

  const ModelExpressionExt *extra() const noexcept { return ext.get(); }
  const ModelExpressionExt &extraOrEmpty() const noexcept {
    static const ModelExpressionExt empty{};
    return ext ? *ext : empty;
  }
  ModelExpressionExt &extraMut() { return ext.ensure(); }
  SourceRange nameRange(std::size_t i) const noexcept { return (ext && ext->parseNameRanges && i < ext->parseNameRanges->size()) ? (*ext->parseNameRanges)[i] : origin; }
  const OracleExprPayload *oracle() const noexcept { return ext ? ext->oracle.get() : nullptr; }
  const OracleExprPayload &oracleOrEmpty() const noexcept { static const OracleExprPayload empty{}; return (ext && ext->oracle) ? *ext->oracle : empty; }
  OracleExprPayload &oracleMut() { return ext.ensure().oracle.ensure(); }
  const PostgresExprPayload *postgres() const noexcept { return ext ? ext->postgres.get() : nullptr; }
  const PostgresExprPayload &postgresOrEmpty() const noexcept { static const PostgresExprPayload empty{}; return (ext && ext->postgres) ? *ext->postgres : empty; }
  PostgresExprPayload &postgresMut() { return ext.ensure().postgres.ensure(); }

  const MySqlExprPayload *mysql() const noexcept { return ext ? ext->mysql.get() : nullptr; }
  const MySqlExprPayload &mysqlOrEmpty() const noexcept {
    static const MySqlExprPayload empty{};
    return (ext && ext->mysql) ? *ext->mysql : empty;
  }
  MySqlExprPayload &mysqlMut() { return ext.ensure().mysql.ensure(); }

  const SqlServerExprPayload *sqlServer() const noexcept { return ext ? ext->sqlServer.get() : nullptr; }
  const SqlServerExprPayload &sqlServerOrEmpty() const noexcept {
    static const SqlServerExprPayload empty{};
    return (ext && ext->sqlServer) ? *ext->sqlServer : empty;
  }
  SqlServerExprPayload &sqlServerMut() { return ext.ensure().sqlServer.ensure(); }

  const ClickHouseExprPayload *clickHouse() const noexcept { return ext ? ext->clickHouse.get() : nullptr; }
  const ClickHouseExprPayload &clickHouseOrEmpty() const noexcept {
    static const ClickHouseExprPayload empty{};
    return (ext && ext->clickHouse) ? *ext->clickHouse : empty;
  }
  ClickHouseExprPayload &clickHouseMut() { return ext.ensure().clickHouse.ensure(); }

  const DuckDbExprPayload *duckDb() const noexcept { return ext ? ext->duckDb.get() : nullptr; }
  const DuckDbExprPayload &duckDbOrEmpty() const noexcept {
    static const DuckDbExprPayload empty{};
    return (ext && ext->duckDb) ? *ext->duckDb : empty;
  }
  DuckDbExprPayload &duckDbMut() { return ext.ensure().duckDb.ensure(); }

  const DialectMiscExprPayload *dialectExt() const noexcept { return ext ? ext->dialect.get() : nullptr; }
  const DialectMiscExprPayload &dialectOrEmpty() const noexcept {
    static const DialectMiscExprPayload empty{};
    return (ext && ext->dialect) ? *ext->dialect : empty;
  }
  DialectMiscExprPayload &dialectMut() { return ext.ensure().dialect.ensure(); }

  template <class T>
  const std::decay_t<T> *getExt() const noexcept {
    return (ext && ext->extBag) ? ext->extBag->get<T>() : nullptr;
  }
  template <class T>
  std::decay_t<T> &ensureExt() {
    return ext.ensure().extBag.ensure().ensure<T>();
  }
  template <class T>
  void setExt(T value) {
    ext.ensure().extBag.ensure().set<T>(std::move(value));
  }
  template <class T, class... Args>
  std::decay_t<T> &emplaceExt(Args &&...args) {
    return ext.ensure().extBag.ensure().emplace<T>(std::forward<Args>(args)...);
  }
  template <class T>
  bool hasExt() const noexcept {
    return ext && ext->extBag && ext->extBag->has<T>();
  }
  template <class T>
  bool eraseExt() noexcept {
    return ext && ext->extBag && ext->extBag->erase<T>();
  }

  std::size_t argumentCount() const {
    if (!ext) return operands.size();
    if (ext->mysql && ext->mysql->groupConcat && ext->mysql->groupConcat->jsonArray)
      return ext->mysql->groupConcat->arguments;
    if ((ext->mysql && ext->mysql->jsonValue) || (ext->postgres && ext->postgres->json))
      return 2;
    if (ext->jsonConstructor && ext->jsonConstructor->ordering)
      return operands.size() >= ext->jsonConstructor->ordering->size()
          ? operands.size() - ext->jsonConstructor->ordering->size() : 0;
    return ext->aggregateInputOrder ? ext->aggregateInputOrder->arguments : operands.size();
  }

  std::uint32_t dialectPayloadMask() const noexcept {
    if (!ext) return 0;
    std::uint32_t mask = 0;
    if (ext->oracle && ext->oracle->anyActive()) mask |= ExprDialectPayload::Oracle;
    if (ext->postgres) {
      if (ext->postgres->anyPostgresActive()) mask |= ExprDialectPayload::Postgres;
      if (ext->postgres->openGaussIncomingValue) mask |= ExprDialectPayload::OpenGauss;
    }
    if (ext->mysql && ext->mysql->anyActive()) mask |= ExprDialectPayload::MySql;
    if (ext->sqlServer && ext->sqlServer->anyActive()) mask |= ExprDialectPayload::SqlServer;
    if (ext->clickHouse && ext->clickHouse->anyActive()) mask |= ExprDialectPayload::ClickHouse;
    if (ext->duckDb && ext->duckDb->anyActive()) mask |= ExprDialectPayload::DuckDb;
    if (ext->dialect) {
      const auto &d = *ext->dialect;
      if (d.redshiftSuperColumnParts || d.redshiftSourcePath) mask |= ExprDialectPayload::Redshift;
      if (d.trinoRowColumnParts || d.trinoNameRanges) mask |= ExprDialectPayload::Trino;
      if (d.couchbaseName) mask |= ExprDialectPayload::Couchbase;
      if (d.firebirdLiteralCharset) mask |= ExprDialectPayload::Firebird;
      if (d.h2IncomingValue) mask |= ExprDialectPayload::H2;
      if (d.informixLocation) mask |= ExprDialectPayload::Informix;
      if (d.exasolLocalAlias) mask |= ExprDialectPayload::Exasol;
    }
    return mask;
  }
  bool hasDialectPayload() const noexcept { return dialectPayloadMask() != 0; }
  bool hasDialectPayloadOutside(std::uint32_t allowedMask) const noexcept {
    return (dialectPayloadMask() & ~allowedMask) != 0;
  }
  bool hasDialectPayloadOutside(ExprDialectPayload allowed) const noexcept {
    return hasDialectPayloadOutside(static_cast<std::uint32_t>(allowed));
  }
  static const char *dialectPayloadName(ExprDialectPayload bit) noexcept {
    switch (bit) {
    case ExprDialectPayload::Oracle: return "oracle";
    case ExprDialectPayload::Postgres: return "postgres";
    case ExprDialectPayload::OpenGauss: return "opengauss";
    case ExprDialectPayload::MySql: return "mysql";
    case ExprDialectPayload::SqlServer: return "sqlserver";
    case ExprDialectPayload::ClickHouse: return "clickhouse";
    case ExprDialectPayload::DuckDb: return "duckdb";
    case ExprDialectPayload::Redshift: return "redshift";
    case ExprDialectPayload::Trino: return "trino";
    case ExprDialectPayload::Couchbase: return "couchbase";
    case ExprDialectPayload::Firebird: return "firebird";
    case ExprDialectPayload::H2: return "h2";
    case ExprDialectPayload::Informix: return "informix";
    case ExprDialectPayload::Exasol: return "exasol";
    case ExprDialectPayload::None: return "none";
    }
    return "unknown";
  }
  const char *firstDialectPayloadName(std::uint32_t excludedMask = 0) const noexcept {
    const std::uint32_t mask = dialectPayloadMask() & ~excludedMask;
    if (!mask) return nullptr;
    for (unsigned shift = 0; shift < 14; ++shift) {
      const std::uint32_t bit = 1u << shift;
      if (mask & bit) return dialectPayloadName(static_cast<ExprDialectPayload>(bit));
    }
    return nullptr;
  }
  const char *firstDialectPayloadName(ExprDialectPayload excluded) const noexcept {
    return firstDialectPayloadName(static_cast<std::uint32_t>(excluded));
  }
  template <class Fn>
  void forEachDialectPayload(Fn &&fn) const {
    const std::uint32_t mask = dialectPayloadMask();
    if (!mask) return;
    for (unsigned shift = 0; shift < 14; ++shift) {
      const std::uint32_t bit = 1u << shift;
      if (mask & bit) fn(static_cast<ExprDialectPayload>(bit));
    }
  }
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
  bool aliasQuoted = false;
  struct ExcludedColumn {
    std::vector<std::string> name;
    SourceRange origin;
  };
  std::vector<ExcludedColumn> excludedColumns = {};
  std::vector<WildcardReplacement<std::string>> replacements = {};
  std::vector<WildcardRename<std::vector<std::string>, std::string>> renames = {};
  std::shared_ptr<const TableDefinition> duckDbExpanded = {};
  std::shared_ptr<const ModelSqlServerScalarAssignment> sqlServerAssignment = {};
  std::vector<std::string> trinoWildcardAliases = {};
  std::vector<std::size_t> trinoWildcardRelations = {};
  std::vector<ColumnBinding> trinoWildcardColumns = {};
  std::shared_ptr<const TableDefinition> compositeFields = {};
  SourceRange aliasOrigin = {}, exclusionKeyword = {}, replacementKeyword = {}, renameKeyword = {}; // Only written ranges.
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
  bool xuguSubpartition = false, nameFrontQuoted = false;
  std::vector<std::size_t> iotDbWildcards;
  std::string alias;
  JoinKind join = JoinKind::First;
  ExprId condition = 0;
  std::shared_ptr<const TableDefinition> definition;
  QueryId query = 0;   // Derived query or CTE definition, if present.
  RelationId lateralLeft = 0, lateralOuter = 0;
  bool pseudo = false, mysqlDual = false, sqlServerTableVariable = false;
  QueryId workingTableOf = 0; // Owning recursive union; query points at the seed for typing.
  CteMaterialization cteMaterialization = CteMaterialization::Default;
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
  std::shared_ptr<const ModelJsonTable> jsonTable;
  std::shared_ptr<const ModelPostgresJsonTable> postgresJsonTable = {};
  std::vector<std::string> columnAliases = {};
  std::shared_ptr<const ModelPivot> pivot;
  std::shared_ptr<const ModelUnpivot> unpivot;
  std::shared_ptr<const TableDefinition> pivotInput, unpivotInput;
  IndirectOptional<ModelRowMatch> rowMatch = {};
  std::shared_ptr<const TableDefinition> matchInput = {};
  PostgresRowFunction postgresFunction=PostgresRowFunction::None;
  IndirectOptional<ModelIntegerSeries> integerSeries; // Explicit arguments proved portable by conversion.
  std::optional<std::string> ordinalityColumn = {};
  SourceRange sourceNameOrigin;
  bool inferredFunctionAlias = false;
  std::optional<std::size_t> sourceFunctionColumnAliases = {};
  std::shared_ptr<const ModelSqlServerTableFunction> sqlServerFunction;
  std::shared_ptr<const ModelPostgresTableFunction> postgresTableFunction;
  std::shared_ptr<const SpannerChangeRead> spannerChangeRead;
  bool sourceLateralKeyword = false;
  IndirectOptional<ModelH2RowFunction> h2RowFunction = {};
  std::shared_ptr<const ModelSnowflakeFlatten> snowflakeFlatten;
  std::shared_ptr<const ModelRedshiftSuperSource> redshiftSuperSource;
  std::optional<DmlRowVersion> rowVersion;
  std::vector<std::string> partitionSelection;
  SourceRange partitionSelectionRange;
  std::vector<BasicIndexHint<std::string>> indexHints;
  std::shared_ptr<const BasicCockroachTableHints<std::string>> cockroachHints = {};
  std::vector<BasicSqlServerTableHint<std::string>> sqlServerHints;
  OracleSynonymResolution oracleSynonym = OracleSynonymResolution::None;
  IndirectOptional<OracleDatabaseLinkReference> oracleDatabaseLink = {};
  std::shared_ptr<const ModelOracleRowSource> oracleRowSource = {};
  std::shared_ptr<const ModelTrinoUnnest> trinoUnnest = {};
  std::shared_ptr<const ModelGoogleSqlUnnest> googleSqlUnnest = {};
  std::shared_ptr<const ModelSparkGenerator> sparkGenerator = {};
  IndirectOptional<BasicCouchbaseSource<std::string>> couchbaseSource;
  IndirectOptional<FirebirdProcedureSource> firebirdProcedure = {};
  ExprId derbyTableFunction = 0;
  std::shared_ptr<const DrillFileRead> drillFileRead;
  std::shared_ptr<const BasicInformixRelationLocation<std::string>> informixLocation;
  IndirectOptional<BasicYdbIndexView<std::string>> ydbIndexView;
  IndirectOptional<BasicQuestDbTimestampOverride<std::string>> questDbTimestampOverride;
  // Unlike implicit OUTPUT symbols these rowsets occur in the written FROM clause.
  bool sqlServerTriggerRowset = false;
  SourceRange sourceRange = {}, aliasOrigin = {}; // Only an explicitly written relation alias.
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
  SourceRange range = {}; bool explicitLateral = false; std::vector<SourceRange> usingOrigins = {};
};
struct ModelConflict { using Action = ConflictAction; ConflictAction action = ConflictAction::None;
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
// Cold dialect-specific statement extensions (behind ColdOptional, 8B inline).
struct ModelStatementDialectExt {
  std::shared_ptr<const std::vector<SpannerViewReference>> spannerViewReferences; std::shared_ptr<const BasicIoTDbTreeCommand<std::string>> iotDbCommand; std::shared_ptr<const std::vector<BasicManticoreQueryOption<std::string>>> manticoreOptions;
  IndirectOptional<IoTDbTreeRead> iotDbRead; bool iotDbAlignedWrite = false; IndirectOptional<ModelTiDbRecovery> tiDbRecovery = {};
  IndirectOptional<ModelSqliteMaintenance> sqliteMaintenance; IndirectOptional<ModelSqlServerUpdateStatistics> sqlServerUpdateStatistics; std::shared_ptr<const ModelSqlServerPartition> sqlServerPartitionDdl;
  IndirectOptional<ModelSqlServerCreateStatistics> sqlServerCreateStatistics; std::vector<ModelSqlServerStatisticsTarget> sqlServerDropStatistics; IndirectOptional<ModelPostgresStatistics> postgresStatistics;
  std::shared_ptr<const ModelMySqlHandler> mysqlHandler; std::optional<H2ExplainMode> h2Explain = {}; std::optional<H2ModeSetting> h2SetMode;
  std::optional<SourceRange> h2Replace; std::optional<SqlExtension> h2ActiveMode; std::shared_ptr<const BasicMySqlNdbDiskCommand<std::string>> mysqlNdbDisk;
  IndirectOptional<Db2Explain> db2Explain; IndirectOptional<MySqlExplain> mysqlExplain = {}; IndirectOptional<TiDbExplain> tiDbExplain;
  IndirectOptional<BasicOceanBaseExplain<std::vector<std::string>>> oceanBaseExplain; IndirectOptional<BasicDamengExplain<std::string>> damengExplain; IndirectOptional<TrinoExplain> trinoExplain;
  std::optional<SourceRange> damengReadOnly; IndirectOptional<CockroachExplain> cockroachExplain; std::shared_ptr<const TiDbIndexAdvisor> tiDbIndexAdvisor;
  bool h2TableCall = false; std::shared_ptr<const PostgresExplain> postgresExplain; std::shared_ptr<const ModelPgCursor> postgresCursor;
  std::shared_ptr<const ModelSqlServerCursor> sqlServerCursor; IndirectOptional<ModelCurrentOf> currentOf; std::shared_ptr<const ModelOracleMultiInsert> oracleMultiInsert;
  IndirectOptional<DruidIngestion> druidIngestion; std::shared_ptr<const PinotQueryOptions> pinotEffectiveOptions; std::optional<bool> pinotMultiStage;
  std::shared_ptr<const BasicSqlServerBulkInsert<std::string>> sqlServerBulkInsert; std::shared_ptr<const std::vector<OracleSessionSetting>> oracleSession; std::shared_ptr<const OracleDatabaseLinkReference> oracleCloseLink = {};
  std::shared_ptr<const Db2SchemaSetting> db2Schema; std::shared_ptr<const Db2zStorageCommand> db2zStorage = {}; std::shared_ptr<const ModelDb2iLabel> db2iLabel = {};
  IndirectOptional<BasicTrinoSession<std::vector<std::string>>> trinoSession; IndirectOptional<BasicDamengIdentityInsert<std::vector<std::string>>> damengIdentityInsert; std::shared_ptr<const PgSearchPath> postgresSearchPath = {};
  std::shared_ptr<const OlapNamespace> olapNamespace = {}; std::shared_ptr<const ModelDorisIndexPolicy> dorisIndexPolicy = {}; std::shared_ptr<const ModelDorisIndexBuild> dorisIndexBuild = {};
  std::shared_ptr<const BasicOlapRefresh<std::vector<std::string>>> olapRefresh = {}; std::shared_ptr<const InformixDatabaseSession> informixDatabaseSession = {}; std::shared_ptr<const VitessRoutingTarget> vitessTarget;
  std::shared_ptr<const ModelVitessVSchema> vitessVSchema; std::shared_ptr<const ModelVitessShow> vitessShow; std::shared_ptr<const VitessExplain> vitessExplain;
  std::shared_ptr<const VitessSequenceRead> vitessSequence; ExprId vitessRows = 0; std::shared_ptr<const PgRuntimeSetting> postgresRuntimeSetting = {};
  std::shared_ptr<const BasicPgNotification<std::string>> postgresNotification = {}; std::shared_ptr<const ModelPgRole> postgresRole = {}; std::shared_ptr<const ModelOracleSynonym> oracleSynonym = {};
  std::shared_ptr<const ModelOracleDatabaseLink> oracleDatabaseLink = {}; std::shared_ptr<const OracleDatabaseLinkReference> oracleRoutineLink = {}; IndirectOptional<DamengCallSyntax> damengCall = {};
  std::shared_ptr<const ModelPgForeignData> postgresForeignData = {}; std::shared_ptr<const ModelPgEventTrigger> postgresEventTrigger = {}; std::shared_ptr<const ModelOracleStorage> oracleStorage = {};
  std::shared_ptr<const PgWalWait> postgresWalWait = {}; std::shared_ptr<const ModelPgRepack> postgresRepack = {}; std::shared_ptr<const ModelPgReindex> postgresReindex = {};
  std::shared_ptr<const ModelPgCluster> postgresCluster = {}; std::shared_ptr<const ModelPgPublication> postgresPublication = {}; std::shared_ptr<const ModelSpannerStream> spannerChangeStream = {};
  std::shared_ptr<const ModelPgSubscription> postgresSubscription = {}; std::shared_ptr<const BasicPgPrivilegeChange<std::string, std::vector<std::string>>> postgresPrivilege = {}; std::shared_ptr<const BasicOraclePrivilegeChange<std::string, std::vector<std::string>>> oraclePrivilege = {};
  std::shared_ptr<const BasicMySqlPrivilegeChange<std::string, std::vector<std::string>>> mySqlPrivilege = {}; std::shared_ptr<const MySqlAccountManagement> mySqlAccount = {}; std::shared_ptr<const MySqlReplication> mySqlReplication = {};
  std::shared_ptr<const ModelSqlServerPermission> sqlServerPermission = {}; std::shared_ptr<const SqlServerSet> sqlServerSet = {}; std::shared_ptr<const std::vector<ModelSqlServerScalarDeclaration>> sqlServerScalarDeclarations = {};
  IndirectOptional<BasicDrillCommand<std::vector<std::string>>> drillCommand; IndirectOptional<BasicYdbDeclaration<std::vector<std::string>>> ydbDeclaration; IndirectOptional<SqlAnywhereSetting> sqlAnywhereSetting;
  IndirectOptional<BasicSqlAnywhereVariable<std::vector<std::string>>> sqlAnywhereVariable; std::shared_ptr<const ModelSqlServerScalarAssignment> sqlServerScalarAssignment = {}; std::shared_ptr<const ModelPgExtension> postgresExtension = {};
  std::shared_ptr<const MySqlSignalSpec> mysqlSignal = {}; std::shared_ptr<const std::vector<MySqlSetTarget>> mysqlSetTargets = {}; std::shared_ptr<const MySqlLoadData> mysqlLoadData = {};
  std::shared_ptr<const MySqlFileOutput> mysqlFileOutput = {}; std::shared_ptr<const MySqlSelectInto> mysqlSelectInto = {}; std::optional<SourceRange> mariaDbDual;
  std::shared_ptr<const std::vector<MySqlExpressionWrite>> mysqlExpressionWrites = {}; std::shared_ptr<const Db2PathSetting> db2SetPath = {}; IndirectOptional<ModelOracleRoutineAlter> oracleRoutineAlter;
  IndirectOptional<BasicSqlServerTriggerMode<std::vector<std::string>>> sqlServerTriggerMode = {}; IndirectOptional<OracleCollectionProcedure> oracleCollectionProcedure; IndirectOptional<SqlServerExecute> sqlServerExecute;
  std::vector<std::string> oracleMergeOnColumns; std::optional<SourceRange> db2MergeElseIgnore; IndirectOptional<BasicOracleErrorLogging<std::string>> oracleErrorLogging = {};
  IndirectOptional<std::vector<std::string>> h2MergeKeys; IndirectOptional<BasicFirebirdUpsert<std::string>> firebirdUpsert = {}; std::optional<SourceRange> mySqlDelayed = {};
  std::optional<SourceRange> cockroachUpsert = {}, cockroachReturningNothing = {}; bool oracleBulkReturning = false; std::vector<ExprId> oracleBulkSelectInto;
  IndirectOptional<PostgresReturning<std::string>> postgresReturning; std::optional<SourceRange> firebirdReturning; IndirectOptional<BasicOutputInto<std::vector<std::string>,std::string,ModelProjection>> outputInto;
  std::optional<CouchbaseProjectionMode> couchbaseProjection; std::vector<BasicCouchbaseBinding<std::string>> couchbaseBindings; std::vector<CouchbaseUpdateTerm> couchbaseUpdates;
  IndirectOptional<CouchbaseInsert> couchbaseInsert; std::optional<CouchbaseProjectionMode> couchbaseReturning; std::shared_ptr<const ModelGoogleSqlValueTable> googleSqlValueTable;
  bool accessDistinctRow = false; std::optional<SourceRange> irisDistinctBy; std::optional<SourceRange> irisNoLock;
  ExprId verticaProjectionSegmentation = 0; IndirectOptional<CqlReadOptions> cqlRead; IndirectOptional<CqlWriteOptions> cqlWrite;
  IndirectOptional<QuestDbLatest> questDbLatest; IndirectOptional<QuestDbSample> questDbSample; IndirectOptional<TdengineWindow> tdengineWindow;
  std::optional<SourceRange> fabricWarehouseFromFirst; IndirectOptional<FabricWarehouseOrderAll> fabricWarehouseOrderAll; std::shared_ptr<const FabricWarehouseSnapshot> fabricWarehouseSnapshot;
  bool oracleGroupingKeysResolved = false; std::shared_ptr<const ClickHouseInterpolation> clickHouseInterpolation; std::shared_ptr<const ClickHouseSettings> clickHouseSettings;
  std::shared_ptr<const ClickHouseOutput> clickHouseOutput; std::shared_ptr<const SparkPartitioning> sparkPartitioning; ExprId sqlAnywhereStartAt = 0;
  IndirectOptional<BasicSqlAnywhereCursor<std::string>> sqlAnywhereCursor; IndirectOptional<KsqlQuery> ksqlQuery; ExprId cubridOrderFilter = 0;
  IndirectOptional<BasicCubridIndexHints<std::vector<std::string>>> cubridIndexHints; IndirectOptional<Db2ReadOptions> db2Read; IndirectOptional<BasicDerbyCursorClause<std::string>> derbyCursor;
  IndirectOptional<SapAseIsolation> sapAseIsolation; IndirectOptional<Db2IsolationSetting> db2WriteIsolation; IndirectOptional<Db2BusinessPortion> db2BusinessPortion;
  IndirectOptional<Db2IsolationSetting> db2SetIsolation; IndirectOptional<Db2LockTimeoutSetting> db2SetLockTimeout; IndirectOptional<FirebirdSessionSyntax> firebirdSession;
  IndirectOptional<SqlServerOutput> sqlServerOutput; std::vector<SqlServerQueryHint> sqlServerQueryHints; std::shared_ptr<const ExasolSkyline> exasolSkyline;
  std::shared_ptr<const TeradataSample> teradataSample; std::vector<BasicClickHouseScalar<std::string>> clickHouseScalars; IndirectOptional<MySqlQueryGroup> mySqlQueryGroup = {};
  std::map<QueryId, std::string> postgresScalarLabels = {};
};
struct ModelStatement {
  StatementKind kind = StatementKind::Select;
  IndirectOptional<ModelDdl> ddl;
  std::shared_ptr<const TableDefinition> derivedTableDefinition;
  IndirectOptional<ModelInspection> inspection;
  IndirectOptional<ModelPragma> pragma;
  std::shared_ptr<const ModelVacuum> vacuum;
  std::shared_ptr<const ModelTableLock> tableLock;
  std::shared_ptr<const ModelRowPolicy> rowPolicy;
  std::shared_ptr<const ModelTrigger> trigger;
  std::shared_ptr<const ModelPackage> package;
  std::shared_ptr<const ModelCopy> copy;
  IndirectOptional<ModelTransaction> transaction;
  std::optional<std::string> useSchema;
  IndirectOptional<ModelPrepared> prepared;
  IndirectOptional<RoleControl> role;
  std::vector<std::string> routine;
  std::vector<ExprId> arguments;
  ExprId mergeOn=0;
  // Bound target columns that cannot appear on the left of Oracle MERGE SET.
  std::vector<ModelMergeClause> mergeClauses;
  std::string sourceFile;
  TransactionEffect transactionEffect = TransactionEffect::PreservesTransaction;
  SourceRange origin;
  IndirectOptional<ModelTable> target, targetReference;
  std::optional<std::size_t> targetTable; struct ParseOrigins { std::vector<SourceRange> columns, deleteTargets; }; ColdOptional<ParseOrigins> parseOrigins;
  std::vector<std::string> columns, modifiers;
  InsertSource insertSource = InsertSource::None;
  IdentityOverride identityOverride = IdentityOverride::None;
  bool replaceExisting = false;
  IndirectOptional<NativeUpsert> nativeUpsert;
  std::vector<std::vector<ExprId>> rows;
  std::vector<Assignment> assignments;
  QueryId source = 0;
  std::vector<ModelProjection> returning;
  std::vector<ExprId> returningInto;
  std::vector<std::vector<std::string>> deleteTargets;
  std::vector<ModelConflict> conflicts;
  std::vector<ModelRelation> relations;
  RelationId from = 0, sourceFrom = 0;

  QueryId id = 0;
  NameResolutionContext context;
  bool distinct = false;
  std::vector<ExprId> distinctOn;
  std::shared_ptr<const DistinctSelectionRewrite> distinctSelection;
  bool fixedJoinOrder = false;
  std::vector<ModelExpression> expressions; // ID 0 reserved.
  std::vector<ModelProjection> projections;
  std::vector<ModelTable> tables;
  ExprId where = 0, having = 0, prewhere = 0, qualify = 0, systemTime = 0;
  IndirectOptional<GroupedRowLimit> limitBy;
  bool groupByAll = false;
  std::optional<GroupingSetQuantifier> groupQuantifier;
  bool groupingSetMultiplicityResolved = false;
  std::vector<ExprId> groupBy;
  // A member empty vector is the explicit grand-total grouping set.
  // DISTINCT removes duplicate sets when their bound column identities are known.
  std::vector<std::vector<ExprId>> groupingSets;
  std::vector<OrderItem> orderBy;
  ExprId limit = 0, offset = 0;
  LimitSyntax limitSyntax = LimitSyntax::None;
  bool limitWithTies = false;
  RowLimitUnit limitUnit = RowLimitUnit::Rows;
  IndirectOptional<RowNumberRange> rowNumberRange;
  std::vector<ModelRowLock> rowLocks;
  IndirectOptional<OracleHierarchy> hierarchy;
  IndirectOptional<SelectIntoAssignment> selectInto; // Bound routine symbols, never table creation.
  QueryScope scope;
  bool catalogChecked = false;
  bool hasCompositeExpansion = false;
  struct CTE {
    std::string name;
    std::vector<std::string> columns;
    QueryId query = 0;
    SourceRange origin = {};
    std::shared_ptr<const TableDefinition> definition;
    CteMaterialization materialization = CteMaterialization::Default;
    std::optional<BasicCteSearch<std::string>> search;
    std::optional<BasicCteCycle<std::string>> cycle;
    std::vector<SourceRange> columnOrigins = {};
  };
  std::vector<CTE> ctes;
  bool recursiveWith = false, valuesQuery = false, sqlServerValueConstructor = false, targetInTables = false, recovered = false;
  TableQuerySyntax tableQuery = TableQuerySyntax::None;
  struct NamedWindow { std::string name; WindowSpec specification; std::vector<ExprId> keys; SourceRange origin; std::optional<WindowSource> source = {}; };
  std::vector<NamedWindow> namedWindows;
  IndirectOptional<SetOperation> setOperation;
  // Nested scalar output names belong to this query, not to the spelling
  // of a Subquery expression. Indexed only for native PostgreSQL.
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
  bool sqlServerAssignsFromSelect() const {
    // The parser requires every item in this SELECT list to be an assignment.
    return kind == StatementKind::Select && !projections.empty() && projections.front().sqlServerAssignment;
  }
  ColdOptional<ModelStatementDialectExt> dialectExt;
  const ModelStatementDialectExt &ext() const noexcept {
    static const ModelStatementDialectExt kEmpty{};
    return dialectExt ? *dialectExt : kEmpty;
  }
  ModelStatementDialectExt &mutExt() { return dialectExt.ensure(); }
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
    return {sourceDialect, statement.ext().h2ActiveMode.value_or(sourceExtension)};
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
